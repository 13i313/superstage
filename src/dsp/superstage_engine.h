// Superstage — JP-8000-style supersaw voice for Mutable Instruments Stages.
//
// Hardware-agnostic engine. No VCV Rack or stmlib dependencies, C++11, no
// heap allocation, so the same file can be compiled into the Stages firmware
// (pichenettes/eurorack, stages/) or into the VCV Rack sandbox module.
//
// I/O deliberately mirrors the Stages firmware:
//   * 6 channels, rendered in blocks of kBlockSize = 8 samples
//   * hardware sample rate 31.25 kHz (stages/segment_generator.h)
//   * CV in "ADC units": 1.0 = 8 V (see ProcessOuroboros in stages/stages.cc)
//   * outputs in DAC units: 1.0 = 8 V (Settings::dac_code)
//
// Supersaw algorithm references:
//   * Detune table {0, 127, -127, 408, -412, 704, -720}: measured by
//     stepping the JP-8080 v1.04 voice DSP program in an emulator (see
//     Modules/JE8086/FINDINGS.md). The outer pairs equal the published
//     table {0, 128, -128, 816, -824, 1408, -1440} (Giulioz, 39C3; ÜBERSAW)
//     at half scale; the inner pair is twice as wide relative to them.
//   * Detune and mix knob curves: from the JP-8080 v1.04 H8 code (0x2B306):
//     detune = ROM table 0xCEE0A (kJpDetuneTable, widest saw 0.110 at the
//     top, which Adam Szabo's "How to Emulate the Super Saw" (2010) fitted),
//     mix = 64 * knob + 400, linear.
//   * Mix and high-pass: measured from the same JP-8080 voice program. The
//     DSP sums centre x 50/128 + each side x ~2m, then scales by (1 - 2m);
//     with the H8's mix values that is side/centre 0.0225 .. 1.22. The sum
//     then goes through a high-pass whose
//     coefficients follow the oscillator pitch: corner at the fundamental,
//     about 12 dB/oct below it (-2 dB at f0, -15 dB at f0/2).
//   * Free-running integer saw counters, no phase reset at note-on: per
//     Giulioz's reverse engineering of the JP-8000 ESP code (39C3 talk
//     "From Silicon to Darude Sand-storm", 2025: "seven counters", "no
//     phase trick").
//   * Saw+saw, saw+square and square+square combinations with a morph CV
//     (each square is the saw minus the same saw half a cycle later,
//     computed from one phase), inspired by Acid Rain Technology Chainsaw.
// The voice is mono up to the chorus, which makes the stereo image, like
// the JP-8000. The saws are PolyBLEP band-limited by default because Stages
// runs at 31.25 kHz rather than the JP-8000's 88.2 kHz; set_raw_saws(true)
// gives the naive saws for comparison. The chorus is the JP-8000's Super
// Chorus Slow/Mid/Fast/Clear, measured from its effects program.
//
// MIT License — see LICENSE.

#ifndef SUPERSTAGE_ENGINE_H_
#define SUPERSTAGE_ENGINE_H_

#include <cmath>
#include <cstddef>
#include <cstdint>

#ifndef SUPERSTAGE_CHORUS_DELAY_SIZE
// 1024 holds the longest JP-8000 chorus tap (Clear, 32 ms) at 31.25 kHz.
// The Rack build raises it so native-rate mode works at higher rates.
#define SUPERSTAGE_CHORUS_DELAY_SIZE 1024
#endif

// Stops GCC from turning short buffer loops into calls to memset, which is
// byte-wise and slow in newlib-nano (the Stages build). Clang ignores it.
#if defined(__GNUC__) && !defined(__clang__)
#define SUPERSTAGE_NO_LIBCALLS \
    __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define SUPERSTAGE_NO_LIBCALLS
#endif

// Small hot helpers are forced inline. One oscillator's block (RenderSaw)
// is not: inlined 21 times in four variants it took 62 KB of flash, for a
// call overhead of about 1.5 % CPU.
#if defined(__GNUC__)
#define SUPERSTAGE_INLINE inline __attribute__((always_inline))
#define SUPERSTAGE_NOINLINE __attribute__((noinline))
#else
#define SUPERSTAGE_INLINE inline
#define SUPERSTAGE_NOINLINE
#endif

namespace superstage {

const size_t kNumChannels = 6;
const size_t kBlockSize = 8;
const float kHardwareSampleRate = 31250.0f;
const int kSawsPerNote = 7;
const int kMaxNotes = 3;
const int kMaxSaws = kSawsPerNote * kMaxNotes;
const size_t kChorusDelaySize = SUPERSTAGE_CHORUS_DELAY_SIZE;

// 0 V on the V/oct input. Matches Ouroboros and the VCV Rack convention.
const float kRootFrequency = 65.40639f;  // C2 (0 V)

enum LedColor { LED_OFF = 0, LED_GREEN = 1, LED_RED = 2, LED_YELLOW = 3 };

// Column roles (0-based):
//   pot:    0 tune (+/-12 semitones, stepped), 1 filter env amount
//           (bipolar, centre = 0), 2 chord, 3 mix (side saws), 4 sustain,
//           5 high-pass cutoff (off at zero, up to ~2 kHz)
//   slider: 0 detune, 1 cutoff, 2 resonance, 3 attack, 4 decay/release,
//           5 volume
//   cv:     0 V/oct, 1 cutoff (+slider), 2 detune (adds to slider 0),
//           3 attack (+slider), 4 decay/release (+slider), 5 volume
//           (adds to slider 5: an extra VCA)
//   gate:   0 gate (envelope + JP note-on), 1 accent, 2 pump (kick
//           trigger ducks the envelope), 3 inversion (trigger steps the
//           voicing, like button 4), 4 pitch hold (samples V/oct),
//           5 legato/glide
//   out:    0 mono (L+R), 1 pitch (V/oct of the root, 0 V = C2),
//           2 end-of-envelope trigger (5 V, 5 ms), 3 envelope (0-8 V),
//           4 left, 5 right
//   button: 0 octave (each press steps 0, +1, +2, -2, -1 and round again;
//           long press = scale mode), 1 filter 24/12 dB, 2 wave (saw+saw,
//           saw+square, square+square), 3 chord voicing (LED shows the
//           chord), 4 envelope loop,
//           5 chorus off/Slow/Mid/Fast/Clear (long press = reverb
//           on (room) / off; hold twice as long for hall); long
//           press on 2 = raw (aliasing) saws
//
// Scale mode: the Major / Minor / Diminished chord settings become a key
// (major, natural minor, harmonic minor). Its tonic is the note playing
// when scale mode is switched on (drone on D + Minor -> D minor); the tune
// knob then transposes by scale degrees, so it stays in the key. Each V/oct note is quantized to the scale
// and gets its diatonic
// triad, so a bass line plays a chord progression (diminished and
// augmented degrees swap the fifth for the octave). The other chord
// settings (mono, 5th, clusters) keep their own shape and quantize the
// root to the last key chosen (major until one is).
enum Column { kCol1 = 0, kCol2, kCol3, kCol4, kCol5, kCol6 };

struct Controls {
  float pot[kNumChannels];             // 0..1
  float slider[kNumChannels];          // 0..1
  float cv[kNumChannels];              // volts / 8
  bool gate_patched[kNumChannels];
  bool gate_high[kNumChannels];
  bool gate_rising[kNumChannels];      // rising edge somewhere in this block
  bool button_pressed[kNumChannels];   // press edge somewhere in this block
  bool button_held[kNumChannels];      // button is down (for long presses)
};

struct ChordType {
  const char* name;
  int num_notes;
  float intervals[kMaxNotes];  // semitones above the root
  uint8_t color;
  uint8_t alt_color;  // LED alternates color / alt_color (same = steady)
};

static const int kNumChords = 7;
static const ChordType kChords[kNumChords] = {
  { "Mono",              1, { 0.0f, 0.0f, 0.0f }, LED_OFF,    LED_OFF    },
  { "Major",             3, { 0.0f, 4.0f, 7.0f }, LED_GREEN,  LED_GREEN  },
  { "Minor",             3, { 0.0f, 3.0f, 7.0f }, LED_RED,    LED_RED    },
  { "Diminished",        3, { 0.0f, 3.0f, 6.0f }, LED_YELLOW, LED_YELLOW },
  { "Perfect 5th",       2, { 0.0f, 7.0f, 0.0f }, LED_GREEN,  LED_YELLOW },
  { "Cluster m2+tritone",3, { 0.0f, 1.0f, 6.0f }, LED_RED,    LED_YELLOW },
  { "Chromatic cluster", 3, { 0.0f, 1.0f, 2.0f }, LED_RED,    LED_GREEN  },
};

// Octave index 0..4 = -2..+2 octaves. Button 1 cycles 0, +1, +2, -2, -1.
static const int kNumOctaves = 5;
static const int kCentreOctave = 2;
// Holding a button this long fires its long-press function.
static const float kLongPressSeconds = 0.8f;

// Scale mode: scale degrees (semitones above the tonic). Chord settings
// Major, Minor and Diminished select these; the others ignore scale mode.
static const int kNumScales = 3;
static const int8_t kScales[kNumScales][7] = {
  { 0, 2, 4, 5, 7, 9, 11 },  // major (Major chord setting)
  { 0, 2, 3, 5, 7, 8, 10 },  // natural minor (Minor)
  { 0, 2, 3, 5, 7, 8, 11 },  // harmonic minor (Diminished): major V in minor
};
static const char* const kScaleNames[kNumScales] = {
  "major", "minor", "harmonic minor"
};
static const char* const kNoteNames[12] = {
  "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"
};

enum ChordQuality { QUALITY_MAJOR, QUALITY_MINOR, QUALITY_DIMINISHED,
                    QUALITY_AUGMENTED };
static const int kTuneRange = 12;  // semitones either side on the tune knob

enum FilterMode { FILTER_24DB = 0, FILTER_12DB = 1 };
// The JP-8000's four Super Chorus types (measured, see ChorusPreset).
enum ChorusMode {
  CHORUS_OFF = 0, CHORUS_SLOW = 1, CHORUS_MID = 2, CHORUS_FAST = 3,
  CHORUS_CLEAR = 4
};
const int kNumChorusModes = 5;
// Each note's saws come in two groups: A = the centre saw plus one saw of
// each detuned pair, B = the other saw of each pair. The wave setting picks
// what each group plays.
enum Wave { WAVE_SAW = 0, WAVE_SAW_SQUARE = 1, WAVE_SQUARE = 2 };
const int kNumWaves = 3;

struct PersistentState {
  uint8_t octave_index;  // 0..4, 2 = no shift
  uint8_t filter_mode;
  uint8_t chorus_mode;
  uint8_t wave;
};

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

// Written as two ifs so GCC emits conditional moves rather than branches on
// the Cortex-M4 (FPv4 has no vmin/vmax).
inline float Clamp(float x, float lo, float hi) {
  if (x < lo) x = lo;
  if (x > hi) x = hi;
  return x;
}

// Rational tanh approximation, exact at 0 and smooth to +/-1 at |x| = 3.
inline float SoftClip(float x) {
  x = Clamp(x, -3.0f, 3.0f);
  const float x2 = x * x;
  return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// Output limiter: exactly linear up to half scale (+/-4 V), then a soft knee
// (SoftClip, slope 1 at the knee) that approaches the DAC limit (+/-8 V).
// The JP-8000's output is clean, so normal levels must not be shaped.
inline float OutputLimit(float x) {
  const float a = std::fabs(x);
  if (a <= 0.5f) return x;
  const float y = 0.5f + 0.5f * SoftClip(2.0f * (a - 0.5f));
  return x < 0.0f ? -y : y;
}

// 2^x for |x| < 126 without libm (newlib's exp2f goes through powf, ~900
// instructions on a Cortex-M4). Round-to-nearest range reduction and a
// 5th-order Taylor series on [-0.5, 0.5]: max relative error 2.4e-6
// (0.004 cent), exact at integers.
inline float Exp2(float x) {
  const float rounded = x + (x >= 0.0f ? 0.5f : -0.5f);
  const int32_t integral = static_cast<int32_t>(rounded);
  const float f = (x - static_cast<float>(integral)) * 0.69314718f;
  const float poly = 1.0f + f * (1.0f + f * (0.5f + f * (1.0f / 6.0f +
      f * (1.0f / 24.0f + f * (1.0f / 120.0f)))));
  union { float f; uint32_t u; } scale;
  scale.u = static_cast<uint32_t>(integral + 127) << 23;
  return poly * scale.f;
}

inline float Exp(float x) { return Exp2(x * 1.44269504f); }

// log2(x) for x > 0 without libm: exponent bits plus a 4th-order fit of
// log2 on the mantissa [1, 2) (max error 1e-4, used per block only).
inline float Log2(float x) {
  union { float f; uint32_t u; } v;
  v.f = x;
  const float e = static_cast<float>(static_cast<int32_t>((v.u >> 23) & 0xff) - 127);
  v.u = (v.u & 0x007fffff) | 0x3f800000;
  const float m = v.f - 1.0f;
  return e + m * (1.4425449f + m * (-0.7181452f + m * (0.4575485f +
      m * -0.1820259f)));
}

// Detune amount per OSC1 CTRL1 step, from the JP-8080 v1.04 ROM (table at
// 0xCEE0A, halved plus 2 by the H8 at 0x2B37C): the DSP target is v / 32768,
// so 642 detunes the widest saw by 5.625 * 642 / 32768 = 0.110. Index 103 is
// Roland's own (a dip, kept as is).
const uint16_t kJpDetuneTable[128] = {
  2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17,
  18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33,
  34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49,
  50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65,
  66, 68, 70, 72, 74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94, 96,
  98, 102, 106, 110, 114, 118, 122, 126, 130, 134, 138, 142, 146, 150, 154, 158,
  162, 166, 170, 174, 178, 182, 186, 158, 194, 198, 202, 206, 210, 214, 218, 222,
  226, 230, 234, 238, 242, 246, 250, 254, 258, 274, 290, 306, 338, 386, 450, 642
};

// Detune knob 0..1 -> fraction of the maximum detune, interpolating the
// JP-8080 table between its 128 knob steps.
inline float DetuneCurve(float x) {
  x = Clamp(x, 0.0f, 1.0f) * 127.0f;
  int i = static_cast<int>(x);
  if (i > 126) i = 126;
  const float f = x - static_cast<float>(i);
  const float a = kJpDetuneTable[i], b = kJpDetuneTable[i + 1];
  return (a + (b - a) * f) * (1.0f / 642.0f);
}

// Interpolates a table given at knob values 0..127 (x = knob / 127),
// extrapolating past the ends with the end slopes.
inline float KnobTable(const float* knob, const float* value, int n, float x) {
  const float k = x * 127.0f;
  int i = 0;
  while (i < n - 2 && k > knob[i + 1]) ++i;
  const float f = (k - knob[i]) / (knob[i + 1] - knob[i]);
  return value[i] + (value[i + 1] - value[i]) * f;
}

// JP-8000 filter, measured from its audio (dense supersaw through the
// filter, fitted with 2-pole sections to 0.3-0.5 dB): cutoff knob -> Hz
// (log2), resonance knob -> Q per section (log2), and the 12 dB mode's
// level drop at high resonance (dB). The 24 dB mode's level is 1/Q.
inline float JpCutoffHz(float x) {
  static const float knob[9] = {0, 16, 32, 48, 64, 80, 96, 112, 127};
  static const float log2_hz[9] = {4.2f, 5.56f, 6.90f, 8.28f, 9.62f, 10.98f,
                                   12.50f, 14.0f, 15.0f};
  return Exp2(KnobTable(knob, log2_hz, 9, x));
}
// Above 112 the JP's peak keeps narrowing and rising while the rest of the
// response holds (12 dB) or falls (24 dB); fitted from peak height against
// passband level, then matched to the JP's total level (the ringing energy
// grows with Q): Q 42/73/108 (24 dB) and 43/79/89 (12 dB) at 112/120/127.
inline float JpFilterQ(float x, bool four_pole) {
  static const float knob[10] = {0, 16, 32, 48, 64, 80, 96, 112, 120, 127};
  static const float log2_q24[10] = {-0.074f, 0.151f, 0.614f, 1.138f, 1.770f,
                                     2.635f, 3.732f, 5.39f, 6.18f, 6.75f};
  static const float log2_q12[10] = {-0.074f, 0.151f, 0.614f, 1.138f, 1.770f,
                                     2.635f, 3.732f, 5.43f, 6.30f, 6.47f};
  return Exp2(KnobTable(knob, four_pole ? log2_q24 : log2_q12, 10,
                        Clamp(x, 0.0f, 1.0f)));
}
inline float JpFilter12Gain(float x) {
  static const float knob[7] = {0, 64, 80, 96, 112, 120, 127};
  static const float db[7] = {0.0f, 0.0f, -1.2f, -3.1f, -4.9f, -6.3f, -6.2f};
  return Exp2(KnobTable(knob, db, 7, Clamp(x, 0.0f, 1.0f)) * (1.0f / 6.0206f));
}
// 24 dB mode: above resonance 96 the JP's level falls a little more than 1/Q.
inline float JpFilter24ExtraGain(float x) {
  static const float knob[5] = {0, 96, 112, 120, 127};
  static const float db[5] = {0.0f, 0.0f, -1.7f, -6.2f, -12.9f};
  return Exp2(KnobTable(knob, db, 5, Clamp(x, 0.0f, 1.0f)) * (1.0f / 6.0206f));
}

// 24 dB mode with resonance: the JP's passband level also depends on the
// cutoff. Measured against resonance 0 on a dense C1 supersaw, at
// resonance 16-64 alike, relative to Superstage's 1/Q: +0.35 dB at 311 Hz,
// +0.3 at 840 Hz, +0.2 at 2.1 kHz, -0.25 at 5.8 kHz and -0.9 dB from
// 9.5 kHz up. Returns that trim in dB for log2(cutoff Hz).
inline float JpFilter24CutoffTrimDb(float log2_hz) {
  static const float knob[6] = {0.0f, 8.28f, 9.71f, 11.0f, 12.5f, 13.2f};
  static const float db[6] = {0.35f, 0.35f, 0.3f, 0.2f, -0.25f, -0.9f};
  if (log2_hz >= knob[5]) return db[5];
  int i = 0;
  while (i < 4 && log2_hz > knob[i + 1]) ++i;
  const float f = (log2_hz - knob[i]) / (knob[i + 1] - knob[i]);
  return db[i] + (db[i + 1] - db[i]) * Clamp(f, 0.0f, 1.0f);
}

// JP-8000 filter envelope depth: octaves of cutoff at full envelope for an
// amount -1..1 (= depth knob -63..+63 around its centre), measured from its
// audio with the envelope held at full: +0.27 / +0.94 / +1.95 / +3.32 /
// +4.97 / +7.10 octaves at +8 / 16 / 24 / 32 / 40 / 48 (then the cutoff
// ceiling; the top is extrapolated along the same ~1.85 power curve).
// Negative depths measured 70 % as strong (-0.66 octaves at -16).
inline float JpEnvOctaves(float amount) {
  static const float steps[9] = {0, 8, 16, 24, 32, 40, 48, 56, 63};
  static const float octaves[9] = {0.0f, 0.27f, 0.94f, 1.95f, 3.32f, 4.97f,
                                   7.10f, 9.56f, 11.9f};
  const float n = Clamp(std::fabs(amount), 0.0f, 1.0f) * 63.0f;
  int i = 0;
  while (i < 7 && n > steps[i + 1]) ++i;
  const float f = (n - steps[i]) / (steps[i + 1] - steps[i]);
  const float o = octaves[i] + (octaves[i + 1] - octaves[i]) * f;
  return amount < 0.0f ? -0.70f * o : o;
}

// JP-8000 attack time (seconds for the full, roughly linear rise), measured
// from its audio (10-90 % time / 0.8) at knob values 0..127.
inline float JpAttackSeconds(float x) {
  static const float knob[9] = {0, 16, 32, 48, 64, 80, 96, 112, 127};
  static const float log2_s[9] = {-7.97f, -5.18f, -3.64f, -2.47f, -1.36f,
                                  -0.51f, 0.38f, 1.96f, 2.98f};
  return Exp2(KnobTable(knob, log2_s, 9, Clamp(x, 0.0f, 1.0f)));
}

// JP-8000 decay/release time constant (seconds, exponential), measured from
// real JP-8000 audio at knob values 0..127 (decay and release share it).
// Stored as log2(tau), interpolated linearly in the knob.
inline float JpDecayTau(float x) {
  static const float knob[13] = {0, 16, 32, 48, 64, 72, 80, 88, 96, 104, 112,
                                 120, 127};
  static const float log2_tau[13] = {-9.59f, -5.718f, -4.146f, -2.786f,
                                     -1.639f, -1.204f, -0.662f, -0.267f,
                                     0.303f, 0.938f, 1.564f, 3.138f, 4.044f};
  const float k = Clamp(x, 0.0f, 1.0f) * 127.0f;
  int i = 0;
  while (i < 11 && k > knob[i + 1]) ++i;
  const float f = (k - knob[i]) / (knob[i + 1] - knob[i]);
  return Exp2(log2_tau[i] + (log2_tau[i + 1] - log2_tau[i]) * f);
}

// The JP-8000's filter envelope has its own decay, close to the amp's but
// not equal: measured from cutoff sweeps (depth +48, cutoff 32) its time
// constant is ~1.1x the amp's up to decay 64 and ~0.8x at 96 and above.
// Superstage drives both from one envelope, so the filter uses env^k with
// k = amp tau / filter tau (an exponential raised to k decays k times
// faster). Returns k for the decay knob.
inline float JpFilterEnvPower(float x) {
  static const float knob[10] = {0, 56, 64, 72, 80, 88, 96, 104, 112, 127};
  static const float k[10] = {0.91f, 0.91f, 0.95f, 1.03f, 1.10f, 1.14f,
                              1.22f, 1.27f, 1.27f, 1.27f};
  return KnobTable(knob, k, 10, Clamp(x, 0.0f, 1.0f));
}

// ---------------------------------------------------------------------------
// Filters
// ---------------------------------------------------------------------------

// Magnitude-matched 2-pole low-pass (M. Vicanek, "Matched Second Order
// Digital Filters", 2016): its magnitude follows the analog prototype up to
// near Nyquist (within 0.4 dB to 11 kHz at 31.25 kHz), where a bilinear /
// TPT design rolls off far too early. The JP-8000 runs at 88.2 kHz, so its
// filter is close to analog over the whole audible band. Coefficients are
// set once per block; Direct Form II transposed.
// sin(y) for 0 <= y <= pi / 2, odd Taylor series to y^11 (error < 6e-8);
// libm's sinf / cosf cost far more on the Cortex-M4.
inline float SinHalfRange(float y) {
  const float y2 = y * y;
  return y * (1.0f + y2 * (-1.0f / 6.0f + y2 * (1.0f / 120.0f + y2 *
      (-1.0f / 5040.0f + y2 * (1.0f / 362880.0f + y2 * (-1.0f / 39916800.0f))))));
}

class MatchedLowPass {
 public:
  void Init() { z1_ = z2_ = 0.0f; }

  // w0 = 2 pi fc / fs (below pi), q = Q
  void Set(float w0, float q) {
    const float h = 0.5f / q;  // damping (< 1 here: Q >= 0.95)
    const float r = Exp(-h * w0);
    const float sh = SinHalfRange(0.5f * std::sqrt(1.0f - h * h) * w0);
    a1_ = -2.0f * r * (1.0f - 2.0f * sh * sh);  // cos(sqrt(1 - h^2) w0)
    a2_ = r * r;
    const float A0 = (1.0f + a1_ + a2_) * (1.0f + a1_ + a2_);
    const float A1 = (1.0f - a1_ + a2_) * (1.0f - a1_ + a2_);
    const float A2 = -4.0f * a2_;
    const float sw = SinHalfRange(0.5f * w0);
    const float p1 = sw * sw;  // sin^2(w0 / 2)
    const float p0 = 1.0f - p1;
    const float p2 = 4.0f * p0 * p1;
    const float R1 = (A0 * p0 + A1 * p1 + A2 * p2) * q * q;
    float B1 = (R1 - A0 * p0) / p1;
    if (B1 < 0.0f) B1 = 0.0f;
    const float s0 = std::sqrt(A0), s1 = std::sqrt(B1);
    b0_ = 0.5f * (s0 + s1);
    b1_ = s0 - b0_;
  }

  void CopyCoefficients(const MatchedLowPass& o) {
    b0_ = o.b0_; b1_ = o.b1_; a1_ = o.a1_; a2_ = o.a2_;
  }

  inline float Process(float in) {
    const float y = b0_ * in + z1_;
    z1_ = b1_ * in - a1_ * y + z2_;
    z2_ = -a2_ * y;
    return y;
  }

 private:
  float z1_, z2_, b0_, b1_, a1_, a2_;
};

// Clean 12 dB/oct high-pass (TPT state-variable, Butterworth Q, no
// saturation): the pitch-tracked high-pass at the root, and the knob 6
// high-pass for thinning out the low end (skipped when the knob is at zero).
// About a dozen operations per sample.
class HighPass {
 public:
  void Init() { ic1_ = ic2_ = 0.0f; }

  // k = 1 / Q; the default is Butterworth.
  void Set(float g, float k = 1.41421356f) {
    a1_ = 1.0f / (1.0f + g * (g + k));
    a2_ = g * a1_;
    a3_ = g * a2_;
    k_ = k;
  }

  inline float Process(float in) {
    const float v3 = in - ic2_;
    const float v1 = a1_ * ic1_ + a2_ * v3;
    const float v2 = ic2_ + a2_ * ic1_ + a3_ * v3;
    ic1_ = 2.0f * v1 - ic1_;
    ic2_ = 2.0f * v2 - ic2_;
    return in - k_ * v1 - v2;
  }

 private:
  float ic1_, ic2_, a1_, a2_, a3_, k_;
};

// ---------------------------------------------------------------------------
// JP-8000 Super Chorus, mono in / stereo out. Measured from the JP-8000 OS
// 1.05 effects program running in an emulator, with Roland's own settings
// per type (Modules/JE8086/FINDINGS.md, "JP-8000 chorus, measured"): one
// delay line read by two taps whose delays follow one triangle LFO in
// anti-phase (A = centre + depth * tri, B = centre - depth * tri). Each tap
// goes to both channels, strong on one side and inverted, weaker, on the
// other; Clear also feeds the taps back into the line. The line is 16-bit
// (the JP's delay RAM is 14-bit mantissa plus exponent).
// ---------------------------------------------------------------------------

struct ChorusPreset {
  float rate_hz;
  float a_centre_ms, a_depth_ms, b_centre_ms, b_depth_ms;
  float a_left, a_right, b_left, b_right;  // tap gains relative to dry
  float feedback;                          // (A + B) back into the line
  float wet_highpass_hz;                   // one-pole high-pass into the line (0: none)
};

class Chorus {
 public:
  void Init(float sample_rate) {
    sample_rate_ = sample_rate;
    for (size_t i = 0; i < kChorusDelaySize; ++i) line_[i] = 0;
    write_ = 0;
    lfo_ = 0.0f;
    highpass_lp_ = 0.0f;
  }

  static const ChorusPreset& Preset(ChorusMode mode) {
    // Clear's wet path is high-passed: measured on the JP's output, its side
    // signal falls 15 / 9 / 3.4 dB at 141 / 283 / 566 Hz, a first-order
    // corner near 800 Hz, so the bass stays mono. Its taps are 2.7 dB above
    // the ESP readout, matching the side level measured on the output.
    // Mid's tap A gains are its mirror of tap B (the two taps overlap in
    // time there, so they were not separable by the measurement).
    static const ChorusPreset presets[kNumChorusModes - 1] = {
      // Slow
      { 0.1267f, 17.505f, 4.345f, 26.235f, 4.325f,
        -0.651f, 0.925f, 0.926f, -0.651f, 0.0f, 0.0f },
      // Mid
      { 0.828f, 6.54f, 0.66f, 7.885f, 0.625f,
        -0.647f, 0.931f, 0.931f, -0.647f, 0.0f, 0.0f },
      // Fast
      { 2.69f, 14.735f, 0.105f, 14.98f, 0.08f,
        0.821f, -0.577f, -0.663f, 0.883f, 0.0f, 0.0f },
      // Clear
      { 0.1682f, 21.12f, 3.55f, 28.38f, 3.57f,
        1.029f, -0.723f, -0.723f, 1.029f, 0.25f, 800.0f },
    };
    return presets[(mode - 1) % (kNumChorusModes - 1)];
  }

  // Reads mono `in`, writes `left` / `right`.
  void Process(ChorusMode mode, const float* in, float* left, float* right,
               size_t size) {
    if (mode == CHORUS_OFF) {
      for (size_t i = 0; i < size; ++i) left[i] = right[i] = in[i];
      return;
    }
    const ChorusPreset& p = Preset(mode);
    const float ms_to_samples = sample_rate_ * 0.001f;
    const float max_delay = static_cast<float>(kChorusDelaySize - 3);

    // Delay times at the block edges, ramped linearly in between (exact
    // except at the triangle's corners, where the error is a fraction of a
    // sample).
    const float tri_from = 4.0f * std::fabs(lfo_ - 0.5f) - 1.0f;
    lfo_ += p.rate_hz / sample_rate_ * static_cast<float>(size);
    if (lfo_ >= 1.0f) lfo_ -= 1.0f;
    const float tri_to = 4.0f * std::fabs(lfo_ - 0.5f) - 1.0f;
    const float da_from = Clamp((p.a_centre_ms + p.a_depth_ms * tri_from) *
                                ms_to_samples, 1.0f, max_delay);
    const float db_from = Clamp((p.b_centre_ms - p.b_depth_ms * tri_from) *
                                ms_to_samples, 1.0f, max_delay);
    const float da_to = Clamp((p.a_centre_ms + p.a_depth_ms * tri_to) *
                              ms_to_samples, 1.0f, max_delay);
    const float db_to = Clamp((p.b_centre_ms - p.b_depth_ms * tri_to) *
                              ms_to_samples, 1.0f, max_delay);
    const float inv_size = 1.0f / static_cast<float>(size);
    const float da_step = (da_to - da_from) * inv_size;
    const float db_step = (db_to - db_from) * inv_size;
    float da = da_from, db = db_from;
    const float hp = p.wet_highpass_hz > 0.0f
        ? 1.0f - std::exp(-6.2831853f * p.wet_highpass_hz / sample_rate_) : 0.0f;

    for (size_t i = 0; i < size; ++i) {
      da += da_step;
      db += db_step;
      const float a = Read(da);
      const float b = Read(db);
      highpass_lp_ += hp * (in[i] - highpass_lp_);
      const float wet_in = hp > 0.0f ? in[i] - highpass_lp_ : in[i];
      line_[write_] = static_cast<int16_t>(
          Clamp(wet_in + p.feedback * (a + b), -1.99f, 1.99f) * 16384.0f);
      left[i] = (in[i] + p.a_left * a + p.b_left * b) * kChorusGain;
      right[i] = (in[i] + p.a_right * a + p.b_right * b) * kChorusGain;
      write_ = (write_ + 1) % kChorusDelaySize;
    }
  }

 private:
  // The JP keeps the dry signal at unity and adds the taps on top (measured:
  // the mid is unchanged, the stereo output ~2.5 dB louder than chorus off).
  static constexpr float kChorusGain = 1.0f;

  inline float Read(float delay) const {
    const float pos = static_cast<float>(write_) - delay +
        static_cast<float>(kChorusDelaySize);
    const size_t i0 = static_cast<size_t>(pos);
    const float frac = pos - static_cast<float>(i0);
    const float a = line_[i0 % kChorusDelaySize];
    const float b = line_[(i0 + 1) % kChorusDelaySize];
    return (a + (b - a) * frac) * (1.0f / 16384.0f);
  }

  float sample_rate_;
  int16_t line_[kChorusDelaySize];
  size_t write_;
  float lfo_;
  float highpass_lp_;
};

// ---------------------------------------------------------------------------
// Lo-fi plate reverb
// ---------------------------------------------------------------------------

// The Griesinger topology from Dattorro's paper (4 input allpasses, then a
// loop of 2 x (2 allpasses + 1 delay)), as in Mutable Instruments Clouds'
// reverb (clouds/dsp/fx/reverb.h and fx_engine.h, Emilie Gillet, MIT): same
// structure, coefficients and 12-bit sample storage, with the delay lengths
// halved. The engine runs it at half the sample rate (15.6 kHz on Stages),
// so the room keeps Clouds' size while the tail is dark and grainy, like a
// 90s rack unit. The host supplies the buffer (kReverbBufferSize words).
const size_t kReverbBufferSize = 8192;

class Reverb {
 public:
  void Init(uint16_t* buffer) {
    buffer_ = buffer;
    write_ptr_ = 0;
    lp_1_ = lp_2_ = 0.0f;
    lfo_phase_[0] = 0.0f;
    lfo_phase_[1] = 0.25f;
    lfo_value_[0] = lfo_value_[1] = 0.0f;
  }

  // Clears the delay memory in slices, so a block never stalls the CPU.
  // Returns true once the whole buffer is clear.
  bool Clear(size_t* position, size_t count) {
    size_t p = *position;
    const size_t end = p + count < kReverbBufferSize ? p + count
        : kReverbBufferSize;
    for (; p < end; ++p) buffer_[p] = 0;
    *position = p;
    return p >= kReverbBufferSize;
  }

  // One sample at the reverb's rate. lfo_increment: LFO_1 phase increment
  // per 32 samples (LFO_2 runs at 0.6 times that).
  SUPERSTAGE_INLINE void Process(float in, float time, float lp,
                                 float lfo_increment,
                                 float* left, float* right) {
    const float kap = 0.625f;  // diffusion
    if (--write_ptr_ < 0) write_ptr_ += kReverbBufferSize;
    if ((write_ptr_ & 31) == 0) {
      lfo_phase_[0] += lfo_increment;
      lfo_phase_[1] += lfo_increment * 0.6f;
      for (int i = 0; i < 2; ++i) {
        if (lfo_phase_[i] >= 1.0f) lfo_phase_[i] -= 1.0f;
        // Parabolic sine, -1..1.
        const float x = lfo_phase_[i] < 0.5f ? lfo_phase_[i] : 1.0f - lfo_phase_[i];
        lfo_value_[i] = 16.0f * x * (0.5f - x) * 2.0f - 1.0f;
      }
    }
    // Smear AP1 inside the loop.
    float acc = Interpolate(kAp1, 20.0f + 15.0f * lfo_value_[0]);
    Write(kAp1, 50, acc);

    acc = in * 0.2f;
    acc = AllPass(kAp1, 56, acc, kap);
    acc = AllPass(kAp2, 81, acc, kap);
    acc = AllPass(kAp3, 120, acc, kap);
    acc = AllPass(kAp4, 199, acc, kap);
    const float apout = acc;

    acc = apout + Interpolate(kDel2, 2330.0f + 50.0f * lfo_value_[1]) * time;
    lp_1_ += lp * (acc - lp_1_);
    acc = AllPass(kDap1a, 826, lp_1_, -kap);
    acc = AllPass(kDap1b, 1019, acc, kap);
    Write(kDel1, 0, acc);
    *left = 2.0f * acc;

    acc = apout + Read(kDel1, 1704) * time;
    lp_2_ += lp * (acc - lp_2_);
    acc = AllPass(kDap2a, 956, lp_2_, kap);
    acc = AllPass(kDap2b, 831, acc, -kap);
    Write(kDel2, 0, acc);
    *right = 2.0f * acc;
  }

 private:
  static const int32_t kMask = kReverbBufferSize - 1;
  // Clouds' delay lengths halved (ap1-4 56, 81, 120, 199; dap1a/b 826,
  // 1019; del1 1705; dap2a/b 956, 831; del2 2389). Each line's base is the
  // previous base + length + 1.
  enum {
    kAp1 = 0,
    kAp2 = kAp1 + 56 + 1,
    kAp3 = kAp2 + 81 + 1,
    kAp4 = kAp3 + 120 + 1,
    kDap1a = kAp4 + 199 + 1,
    kDap1b = kDap1a + 826 + 1,
    kDel1 = kDap1b + 1019 + 1,
    kDap2a = kDel1 + 1705 + 1,
    kDap2b = kDap2a + 956 + 1,
    kDel2 = kDap2b + 831 + 1,
    kEnd = kDel2 + 2389 + 1
  };
  static_assert(kEnd <= static_cast<int>(kReverbBufferSize),
                "reverb lines must fit the buffer");

  // 12-bit storage, as Clouds: 1.0 = 4096, clipped to 16 bits.
  SUPERSTAGE_INLINE float Read(int32_t base, int32_t offset) const {
    return static_cast<float>(static_cast<int16_t>(
        buffer_[(write_ptr_ + base + offset) & kMask])) * (1.0f / 4096.0f);
  }
  SUPERSTAGE_INLINE void Write(int32_t base, int32_t offset, float value) {
    int32_t x = static_cast<int32_t>(value * 4096.0f);
    x = x < -32768 ? -32768 : (x > 32767 ? 32767 : x);
    buffer_[(write_ptr_ + base + offset) & kMask] =
        static_cast<uint16_t>(static_cast<int16_t>(x));
  }
  SUPERSTAGE_INLINE float Interpolate(int32_t base, float offset) const {
    const int32_t i = static_cast<int32_t>(offset);
    const float f = offset - static_cast<float>(i);
    const float a = Read(base, i);
    return a + (Read(base, i + 1) - a) * f;
  }
  // Clouds' Read(TAIL, g) + WriteAllPass(-g).
  SUPERSTAGE_INLINE float AllPass(int32_t base, int32_t length, float acc,
                                  float g) {
    const float r = Read(base, length - 1);
    acc += r * g;
    Write(base, 0, acc);
    return r - acc * g;
  }

  uint16_t* buffer_;
  int32_t write_ptr_;
  float lp_1_, lp_2_;
  float lfo_phase_[2];
  float lfo_value_[2];
};

// ---------------------------------------------------------------------------
// The voice
// ---------------------------------------------------------------------------

enum ReverbMode { REVERB_OFF = 0, REVERB_ROOM = 1, REVERB_HALL = 2 };
const int kNumReverbModes = 3;

class Engine {
 public:
  Engine() : reverb_buffer_(nullptr) { }

  // Delay memory for the reverb (kReverbBufferSize words). Without it the
  // reverb stays silent.
  void set_reverb_buffer(uint16_t* buffer) {
    reverb_buffer_ = buffer;
    reverb_.Init(buffer);
    reverb_clear_ = 0;
  }
  void set_reverb(int mode) {
    if (reverb_mode_ == REVERB_OFF && mode != REVERB_OFF) reverb_clear_ = 0;
    reverb_mode_ = mode % kNumReverbModes;
  }
  int reverb() const { return reverb_mode_; }
  // Relative detune per saw, measured from the JP-8080 v1.04 voice program
  // (counter step = F * (1 + d * c_k), c_k in 1/128 units), normalised to
  // its widest entry. Index 0 = centre.
  static const float* DetuneTable() {
    static const float table[kSawsPerNote] = {
      0.0f / 720.0f, 127.0f / 720.0f, -127.0f / 720.0f,
      408.0f / 720.0f, -412.0f / 720.0f,
      704.0f / 720.0f, -720.0f / 720.0f
    };
    return table;
  }

  // Frequency ratio of the widest saw at full detune (JP-8080: table top
  // 642 / 32768 times the widest coefficient 5.625 = 0.110).
  static constexpr float kFilterDrive = 0.25f;
  static constexpr float kBlepCompensation = 0.12f;
  static constexpr float kMixLoudnessDb = 3.0f;
  static constexpr float kMaxDetuneRatio = 5.625f * 642.0f / 32768.0f;
  // Side/centre level over the Mix knob: the H8 sends 64 * CTRL2 + 400
  // (0x2B394), which the DSP mix law turns into side/centre 0.0225 at the
  // bottom and 1.22 at the top, linear in between (see the header).
  static constexpr float kMinSideLevel = 0.0225f;
  static constexpr float kMaxSideLevel = 1.22f;
  static constexpr float kOutputGain = 0.16f;
  // 5 V on the morph input sweeps from the selected wave to the far end
  // (saw+saw or square+square), through saw+square.
  // Accent (gate 2, sampled at note-on): extra filter envelope and level.
  static constexpr float kAccentEnvAmount = 0.35f;
  static constexpr float kAccentGain = 1.4f;
  // Legato (gate 6): portamento time constant in seconds.
  static constexpr float kGlideTime = 0.06f;
  // High-pass knob: 20 Hz at the bottom of its range, ~2 kHz at the top;
  // below kHighPassOff it is bypassed.
  static constexpr float kHighPassMinHz = 20.0f;
  static constexpr float kHighPassOctaves = 6.64f;
  static constexpr float kHighPassOff = 0.01f;
  // End-of-envelope trigger on output 3: 5 V for 5 ms.
  static constexpr float kEoeLevel = 5.0f / 8.0f;
  static constexpr float kEoeSeconds = 0.005f;
  // Pump (gate 3): each trigger pulls the envelope down to 0 in
  // kPumpFallSeconds, then it swells back up (S-curve) over kPumpRecovery
  // of the time between the last two triggers, so it breathes in time with
  // the kick. Before two triggers have been seen (or when they are further
  // apart than kPumpMaxPeriod) the period is kPumpDefaultPeriod.
  static constexpr float kPumpFallSeconds = 0.003f;
  static constexpr float kPumpRecovery = 0.75f;
  static constexpr float kPumpMinPeriod = 0.06f;
  static constexpr float kPumpMaxPeriod = 2.0f;
  static constexpr float kPumpDefaultPeriod = 0.5f;
  // Pitch hold (gate 5): V/oct is sampled this long after the trigger, so a
  // sequencer whose CV changes together with its gate is read settled.
  static constexpr float kHoldDelaySeconds = 0.001f;
  // Detune drift: each side saw's detune wanders slowly by up to this
  // fraction of its offset (so at zero detune there is none).
  static constexpr float kDriftDepth = 0.08f;
  static constexpr float kDriftSeconds = 0.6f;  // slew time constant
  // Reverb (long press on button 6): wet level and loop gain per mode, and
  // the damping low-pass in the loop (Clouds uses 0.7; lower is darker).
  static constexpr float kReverbRoomMix = 0.6f;
  static constexpr float kReverbRoomTime = 0.5f;
  static constexpr float kReverbHallMix = 0.9f;
  static constexpr float kReverbHallTime = 0.8f;
  static constexpr float kReverbDamping = 0.6f;
  // Bipolar env amount: dead zone around the knob's centre.
  static constexpr float kEnvAmountDeadZone = 0.03f;
  // Chord voicings on button 4: root, 1st inversion, 2nd inversion, open.
  static const int kNumVoicings = 4;

  void Init(float sample_rate, uint32_t seed = 0x5eed1234u) {
    rng_ = seed ? seed : 1u;
    SetSampleRate(sample_rate);
    // The saw counters all start together and then run freely, with no
    // phase reset at note-on ("seven counters", "no phase trick"): on the
    // JP-8000 they start when the voice program loads, so at any later
    // note the detuned pairs sit symmetrically around the centre saw, which
    // gives its stronger, steadier beating (measured over many JP notes;
    // independent random phases beat about half as much at 2-5 Hz).
    const uint32_t start = static_cast<uint32_t>(Random01() * 4294967040.0f);
    for (int i = 0; i < kMaxSaws; ++i) {
      counter_[i] = start;
    }
    for (int n = 0; n < kMaxNotes; ++n) {
      note_gain_[n] = centre_gain_[n] = side_gain_[n] = 0.0f;
      last_interval_[n] = 0.0f;
    }
    morph_a_ = morph_b_ = 0.0f;
    root_high_pass_.Init();
    blep_x1_ = blep_x2_ = 0.0f;
    lpf_.Init();
    lpf2_.Init();
    env_ = 0.0f;
    env_stage_ = ENV_IDLE;
    attack_phase_ = 0.0f;
    attack_start_ = 0.0f;
    gate_was_high_ = false;
    voicing_ = 0;
    for (size_t i = 0; i < kNumChannels; ++i) {
      hold_blocks_[i] = 0;
      hold_long_[i] = false;
      cv_amount_[i] = 1.0f;
      shift_[i] = shift_down_[i] = pickup_[i] = pickup_above_[i] = false;
      shift_ref_[i] = frozen_slider_[i] = 0.0f;
    }
    reverb_mode_ = REVERB_OFF;
    reverb_shown_at_ = 0;
    reverb_hold_on_ = false;
    reverb_clear_ = 0;
    reverb_wet_ = 0.0f;
    reverb_last_l_ = reverb_last_r_ = 0.0f;
    if (reverb_buffer_) reverb_.Init(reverb_buffer_);
    scale_mode_ = false;
    economy_ = 0;
    last_scale_ = 0;
    input_note_ = 0;
    key_note_ = 0;
    key_tune_ = 0;
    key_pending_ = false;
    quality_ = QUALITY_MAJOR;
    voicing_shown_at_ = 0;
    scale_shown_at_ = 0;
    tune_shown_at_ = 0;
    loop_ = false;
    eoe_samples_ = 0;
    high_pass_.Init();
    high_pass_on_ = false;
    vca_gain_ = 0.0f;
    pump_ = 1.0f;
    pump_falling_ = false;
    pump_phase_ = 1.0f;
    pump_count_ = 0;
    pump_period_ = 0;
    hold_was_patched_ = false;
    held_voct_ = 0.0f;
    hold_countdown_ = 0;
    drift_enabled_ = true;
    for (int s = 0; s < kSawsPerNote; ++s) drift_[s] = drift_target_[s] = 0.0f;
    chord_ = 0;
    tune_ = 0;
    accent_ = false;
    glide_semitones_ = 0.0f;
    block_counter_ = 0;
    raw_saws_ = false;
    state_.octave_index = kCentreOctave;
    state_.filter_mode = FILTER_24DB;
    state_.chorus_mode = CHORUS_SLOW;
    state_.wave = WAVE_SAW;
    for (size_t i = 0; i < kNumChannels; ++i) {
      button_led_[i] = LED_OFF;
      slider_led_[i] = false;
    }
  }

  void SetSampleRate(float sample_rate) {
    sample_rate_ = sample_rate;
    inv_sample_rate_ = 1.0f / sample_rate;
    chorus_.Init(sample_rate);
  }

  float sample_rate() const { return sample_rate_; }

  const PersistentState& state() const { return state_; }
  void set_state(const PersistentState& s) {
    state_.octave_index = s.octave_index < kNumOctaves
        ? s.octave_index : kCentreOctave;
    state_.filter_mode = s.filter_mode % 2;
    state_.chorus_mode = s.chorus_mode % kNumChorusModes;
    state_.wave = s.wave % kNumWaves;
  }

  void set_raw_saws(bool raw) { raw_saws_ = raw; }
  void set_drift(bool on) { drift_enabled_ = on; }
  bool drift() const { return drift_enabled_; }
  // Pump gain applied to the envelope (1 = no ducking).
  float pump() const { return pump_; }
  bool raw_saws() const { return raw_saws_; }

  int chord() const { return chord_; }
  bool accent() const { return accent_; }
  int voicing() const { return voicing_; }
  bool scale_mode() const { return scale_mode_; }
  // Scale in use (index into kScales), or -1 when scale mode is off. Chord
  // settings without a scale use the last one chosen.
  int scale() const {
    if (!scale_mode_) return -1;
    return scale_triads() ? chord_ - 1 : last_scale_;
  }
  // Scale mode tonic in semitones from C: the pitch class playing when
  // scale mode was switched on. The tune knob does not move it.
  int key() const { return key_note_; }
  // Scale mode: scale degrees the tune knob has moved since scale mode was
  // switched on (diatonic transpose: every position stays in the key).
  int degree_shift() const { return tune_ - key_tune_; }
  // Scale mode on a Major / Minor / Diminished setting: diatonic triads.
  bool scale_triads() const {
    return scale_mode_ && chord_ >= 1 && chord_ <= kNumScales;
  }
  ChordQuality quality() const { return quality_; }
  bool loop() const { return loop_; }
  // Root pitch in semitones from C2 (after glide).
  float pitch() const { return glide_semitones_; }
  int tune() const { return tune_; }
  int octave() const { return state_.octave_index - kCentreOctave; }
  // Wave position: 0 = saw+saw, 1 = saw+square, 2 = square+square, in
  // between while the morph CV moves it.
  float wave_position() const { return morph_a_ + morph_b_; }
  float envelope() const { return env_; }
  uint8_t button_led(size_t i) const { return button_led_[i]; }
  bool slider_led(size_t i) const { return slider_led_[i]; }

  // CV amount of a column's CV jack (0..1, set by holding its button and
  // moving its slider). Column 1 (V/oct) is always 1.
  float cv_amount(size_t i) const { return cv_amount_[i]; }
  void set_cv_amount(size_t i, float amount) {
    if (i > kCol1 && i < kNumChannels) cv_amount_[i] = Clamp(amount, 0.0f, 1.0f);
  }
  // CPU economy, 0 (full) .. 3: chords drop saw pairs (see Process); level
  // 3 also drops mono's inner pair and fades the reverb out. The firmware
  // raises it when a block runs close to its time budget.
  int economy() const { return economy_; }
  void set_economy(int level) { economy_ = level < 0 ? 0 : (level > 3 ? 3 : level); }
  // True while a held button and its slider are setting the CV amount.
  bool shift(size_t i) const { return shift_[i]; }

  // Renders one block. out[channel][sample] in DAC units (1.0 = 8 V).
  SUPERSTAGE_NO_LIBCALLS
  void Process(const Controls& c, float out[kNumChannels][kBlockSize]) {
    const size_t size = kBlockSize;
    const float inv_size = 1.0f / static_cast<float>(size);
    ApplyShift(c);  // fills slider_ and cv_
    HandleButtons(c);

    // --- Gates ---
    // Gate 1 plays the note; unpatched = drone (env at 1, Ouroboros-style).
    // Gates 2-6 are modifiers and do nothing unless patched.
    const bool gate_patched = c.gate_patched[kCol1];
    const bool gate_high = gate_patched && c.gate_high[kCol1];
    const bool note_on = gate_patched &&
        (c.gate_rising[kCol1] || (gate_high && !gate_was_high_));
    const bool legato = c.gate_patched[kCol6] && c.gate_high[kCol6];
    // Gate 4: each trigger steps the voicing (before this block's notes are
    // built, so a trigger with a note-on voices that note).
    if (c.gate_patched[kCol4] && c.gate_rising[kCol4]) {
      voicing_ = (voicing_ + 1) % kNumVoicings;
    }
    // Legato: a new note while the voice still sounds keeps the envelope
    // going (no attack); only the pitch glides.
    const bool tie = note_on && legato &&
        env_stage_ != ENV_IDLE && env_stage_ != ENV_DRONE;
    if (note_on) accent_ = c.gate_patched[kCol2] && c.gate_high[kCol2];

    // --- Stepped controls with hysteresis (Stages pots have no detents) ---
    {
      const float x = Clamp(c.pot[kCol3], 0.0f, 1.0f) *
          static_cast<float>(kNumChords);
      const float lo = static_cast<float>(chord_) - 0.15f;
      const float hi = static_cast<float>(chord_ + 1) + 0.15f;
      if (x < lo || x > hi) {
        const int index = static_cast<int>(x);
        chord_ = index < 0 ? 0 : (index >= kNumChords ? kNumChords - 1 : index);
      }
    }
    {
      const float x = (Clamp(c.pot[kCol1], 0.0f, 1.0f) - 0.5f) *
          static_cast<float>(2 * kTuneRange);
      if (std::fabs(x - static_cast<float>(tune_)) > 0.65f) {
        const int t = static_cast<int>(x + (x >= 0.0f ? 0.5f : -0.5f));
        tune_ = t < -kTuneRange ? -kTuneRange : (t > kTuneRange ? kTuneRange : t);
        tune_shown_at_ = block_counter_;
      }
    }
    const ChordType& chord = kChords[chord_];
    if (chord_ >= 1 && chord_ <= kNumScales) last_scale_ = chord_ - 1;

    // --- Pitch hold (gate 5): V/oct sampled shortly after each trigger ---
    float voct = cv_[kCol1];
    if (c.gate_patched[kCol5]) {
      if (!hold_was_patched_) held_voct_ = voct;
      if (c.gate_rising[kCol5]) {
        hold_countdown_ = static_cast<int>(
            kHoldDelaySeconds * sample_rate_ / static_cast<float>(size)) + 1;
      }
      if (hold_countdown_ > 0 && --hold_countdown_ == 0) held_voct_ = voct;
      voct = held_voct_;
    } else {
      hold_countdown_ = 0;
    }
    hold_was_patched_ = c.gate_patched[kCol5];

    // --- Scale mode: quantize V/oct to the key, build the diatonic triad ---
    const int scale_index = scale();
    float chord_intervals[kMaxNotes] = {
      chord.intervals[0], chord.intervals[1], chord.intervals[2]
    };
    float note_semitones = voct * 96.0f + static_cast<float>(tune_);
    if (scale_index >= 0) {
      const int8_t* degrees = kScales[scale_index];
      // Input notes keep their own pitch; the tune knob transposes by
      // scale degrees.
      if (key_pending_) {
        // Just switched on: the note now playing (V/oct + tune) is the tonic.
        const float n = voct * 96.0f + static_cast<float>(tune_);
        const int r = static_cast<int>(n + (n >= 0.0f ? 0.5f : -0.5f));
        key_note_ = ((r % 12) + 12) % 12;
        key_tune_ = tune_;
        input_note_ = 1000;  // force the hysteresis below to re-read
        key_pending_ = false;
      }
      const int tonic = key();
      const float x = voct * 96.0f - static_cast<float>(tonic);
      if (std::fabs(x - static_cast<float>(input_note_)) > 0.6f) {
        input_note_ = static_cast<int>(x + (x >= 0.0f ? 0.5f : -0.5f));
      }
      int octave = input_note_ >= 0
          ? input_note_ / 12 : -((11 - input_note_) / 12);
      const int pitch_class = input_note_ - 12 * octave;
      int d = 6;
      while (d > 0 && degrees[d] > pitch_class) --d;  // off-scale: snap down
      {
        const int shifted = d + degree_shift();
        const int octaves = shifted >= 0 ? shifted / 7 : -((6 - shifted) / 7);
        octave += octaves;
        d = shifted - 7 * octaves;
      }
      if (scale_triads()) {
        const int third = degrees[(d + 2) % 7] + (d + 2 >= 7 ? 12 : 0) - degrees[d];
        const int fifth = degrees[(d + 4) % 7] + (d + 4 >= 7 ? 12 : 0) - degrees[d];
        chord_intervals[1] = static_cast<float>(third);
        // Diminished / augmented fifths beat harshly across 7 detuned saws:
        // those degrees play root, third and the root an octave up instead.
        chord_intervals[2] = fifth == 7 ? 7.0f : 12.0f;
        quality_ = third == 4 ? (fifth == 8 ? QUALITY_AUGMENTED : QUALITY_MAJOR)
            : (fifth == 6 ? QUALITY_DIMINISHED : QUALITY_MINOR);
      }
      note_semitones = static_cast<float>(tonic + 12 * octave + degrees[d]);
    }

    // --- Pitch, gliding while gate 6 (legato) is high ---
    const float semitones = note_semitones +
        12.0f * static_cast<float>(state_.octave_index - kCentreOctave);
    if (legato) {
      const float glide_coeff = 1.0f - Exp(
          -static_cast<float>(size) * inv_sample_rate_ / kGlideTime);
      glide_semitones_ += (semitones - glide_semitones_) * glide_coeff;
    } else {
      glide_semitones_ = semitones;
    }
    const float root_hz = kRootFrequency * Exp2(glide_semitones_ / 12.0f);
    const float nyquist_guard = sample_rate_ * 0.45f;

    // --- Wave: the button picks a position on saw+saw (0) .. saw+square
    // (1) .. square+square (2): group B turns square first, then group A.
    const float position = static_cast<float>(state_.wave);
    const float morph_a_from = morph_a_;
    const float morph_b_from = morph_b_;
    const float morph_a_to = Clamp(position - 1.0f, 0.0f, 1.0f);
    const float morph_b_to = Clamp(position, 0.0f, 1.0f);
    morph_a_ = morph_a_to;
    morph_b_ = morph_b_to;

    // --- Saw increments and note levels (per block) ---
    const float detune = DetuneCurve(slider_[kCol1] + cv_[kCol3]) *
        kMaxDetuneRatio;
    const float side_level = kMinSideLevel +
        Clamp(c.pot[kCol4], 0.0f, 1.0f) * (kMaxSideLevel - kMinSideLevel);
    // Constant loudness over chord size and wave (a square has 3x the
    // power of a saw: (1 + m + m^2) / 3 relative). Group A is the centre
    // saw and 3 side saws, group B the other 3 side saws.
    const float power_a = 1.0f + morph_a_to + morph_a_to * morph_a_to;
    const float power_b = 1.0f + morph_b_to + morph_b_to * morph_b_to;
    // ...then the JP-8000's own loudness rise with the Mix knob, measured
    // from its audio: +2.4 dB at half mix, +3 dB at full (detuned).
    const float mix_knob = Clamp(c.pot[kCol4], 0.0f, 1.0f);
    const float mix_loudness = Exp2(kMixLoudnessDb / 6.0206f *
                                    mix_knob * (2.0f - mix_knob));
    const float note_norm = mix_loudness /
        std::sqrt((power_a + 3.0f * side_level * side_level *
                   (power_a + power_b)) *
                  static_cast<float>(chord.num_notes));
    const float* table = DetuneTable();
    // Economy (set by the firmware when the CPU runs short): chords drop the
    // inner +/-127 pair (level 1), then the +/-410 pair too (level 2); at
    // level 3 mono drops its inner pair as well. The remaining side saws are
    // raised to keep the side power: 6 / kept.
    const int skip = chord.num_notes > 1 ? (economy_ > 2 ? 2 : economy_)
        : (economy_ > 2 ? 1 : 0);
    const float side_boost = skip == 0 ? 1.0f
        : (skip == 1 ? 1.2247449f : 1.7320508f);

    // Detune drift: a slow random walk per side-saw slot (shared by the
    // notes of a chord), scaling that saw's detune offset.
    float drift_scale[kSawsPerNote];
    {
      const float k = static_cast<float>(size) * inv_sample_rate_ / kDriftSeconds;
      for (int s = 0; s < kSawsPerNote; ++s) {
        if (s == 0 || !drift_enabled_) {
          drift_scale[s] = 1.0f;
          continue;
        }
        drift_[s] += (drift_target_[s] - drift_[s]) * k;
        if (std::fabs(drift_target_[s] - drift_[s]) < 0.1f) {
          drift_target_[s] = Random01() * 2.0f - 1.0f;
        }
        drift_scale[s] = 1.0f + kDriftDepth * drift_[s];
      }
    }

    float inc[kMaxSaws];
    uint32_t step[kMaxSaws];
    bool note_active[kMaxNotes];
    // Voicing: inversions move the lowest k notes up an octave; "open" moves
    // the middle note (or a 5th's top note) up an octave. Mono is unaffected.
    float voiced[kMaxNotes];
    {
      const int notes = chord.num_notes;
      const int k = voicing_ == 3 || notes < 2 ? 0
          : (voicing_ < notes ? voicing_ : notes - 1);
      const int open_note = notes >= 2 && voicing_ == 3 ? 1 : -1;
      for (int n = 0; n < kMaxNotes; ++n) {
        voiced[n] = chord_intervals[n] +
            ((n < k || n == open_note) ? 12.0f : 0.0f);
      }
    }
    for (int n = 0; n < kMaxNotes; ++n) {
      const bool active = n < chord.num_notes;
      // ~5 ms crossfade when the chord changes, so voices don't click.
      note_gain_[n] += ((active ? 1.0f : 0.0f) - note_gain_[n]) * 0.05f;
      if (!active && note_gain_[n] < 1e-4f) note_gain_[n] = 0.0f;
      note_active[n] = note_gain_[n] > 0.0f;

      const float interval = active ? voiced[n] : last_interval_[n];
      if (active) last_interval_[n] = interval;
      const float note_hz = root_hz * Exp2(interval / 12.0f);
      for (int s = 0; s < kSawsPerNote; ++s) {
        const int i = n * kSawsPerNote + s;
        const float hz = Clamp(note_hz * (1.0f + table[s] * detune * drift_scale[s]),
                               1.0f, nyquist_guard);
        // Integer counter step (1 cycle = 2^32); the float increment used to
        // render the block is that same step, exactly.
        step[i] = static_cast<uint32_t>(hz * inv_sample_rate_ * 4294967296.0f);
        inc[i] = static_cast<float>(step[i]) * (1.0f / 4294967296.0f);
      }
    }

    // --- Oscillators: per note, a centre bus and a side bus ---
    // The first contributor writes a buffer instead of adding to a zeroed
    // one: GCC turns zeroing loops into calls to newlib-nano's slow memset.
    float mix[kBlockSize];
    bool mix_empty = true;
    const bool morphing_a = morph_a_from > 0.0f || morph_a_to > 0.0f;
    const bool morphing_b = morph_b_from > 0.0f || morph_b_to > 0.0f;
    const float morph_a_step = (morph_a_to - morph_a_from) * inv_size;
    const float morph_b_step = (morph_b_to - morph_b_from) * inv_size;
    for (int n = 0; n < kMaxNotes; ++n) {
      if (!note_active[n]) {
        centre_gain_[n] = side_gain_[n] = 0.0f;
        continue;
      }
      Bus bus_c, bus_s;
      bus_c.Clear();
      bus_s.Clear();
      const int i = n * kSawsPerNote;
      // Group A: saws 0 (centre), 1, 4, 5. Group B: saws 2, 3, 6.
      RenderGroup(i, inc, morphing_a, morph_a_from, morph_a_step,
                  &bus_c, &bus_s, skip);
      RenderGroup(i, inc, morphing_b, morph_b_from, morph_b_step,
                  nullptr, &bus_s, skip);
      bus_c.Flush();
      bus_s.Flush();
      // The counters advance by whole steps; the float phase inside a block
      // is only used for rendering.
      for (int s = 0; s < kSawsPerNote; ++s) {
        counter_[i + s] += step[i + s] * static_cast<uint32_t>(kBlockSize);
      }
      float gc = centre_gain_[n];
      float gs = side_gain_[n];
      const float gc_to = note_norm * note_gain_[n];
      const float gs_to = side_level * side_boost * gc_to;
      const float gc_step = (gc_to - gc) * inv_size;
      const float gs_step = (gs_to - gs) * inv_size;
      for (size_t t = 0; t < size; ++t) {
        gc += gc_step;
        gs += gs_step;
        const float x = gc * bus_c.data[t] + gs * bus_s.data[t];
        mix[t] = mix_empty ? x : mix[t] + x;
      }
      mix_empty = false;
      centre_gain_[n] = gc_to;
      side_gain_[n] = gs_to;
    }

    // --- Pitch-tracked 12 dB/oct high-pass at the root (JP-8080 style) ---
    {
      // tan() by its series; w is at most 0.2 * pi, where the error is 0.3 %.
      const float w = 3.14159265f *
          Clamp(root_hz, 5.0f, sample_rate_ * 0.2f) * inv_sample_rate_;
      const float w2 = w * w;
      // Q 0.9 at the root: fitted to real JP-8000 supersaw audio over
      // detune/mix (-0.9 dB at f0, -11 dB at f0/2, +0.6 dB at 2 f0).
      root_high_pass_.Set(w * (1.0f + w2 * (1.0f / 3.0f + w2 * (2.0f / 15.0f))),
                          1.0f / 0.9f);
    }

    // --- Envelope (linear attack, exponential decay / release) ---
    const float attack_s = JpAttackSeconds(slider_[kCol4] + cv_[kCol4]);
    const float attack_inc = inv_sample_rate_ / attack_s;
    // JP-8000 decay/release law (measured time constant per knob step).
    const float dr_tau = JpDecayTau(slider_[kCol5] + cv_[kCol5]);
    const float dr_coeff = 1.0f - Exp(-inv_sample_rate_ / dr_tau);
    const float sustain = Clamp(c.pot[kCol5], 0.0f, 1.0f);

    if (gate_patched) {
      if (tie) {
        if (env_stage_ == ENV_RELEASE) env_stage_ = ENV_DECAY;
      } else if (note_on) {
        env_stage_ = ENV_ATTACK;
        attack_phase_ = 0.0f;
        attack_start_ = env_;
      } else if (!gate_high && env_stage_ != ENV_IDLE) {
        env_stage_ = ENV_RELEASE;
      }
    } else if (loop_) {
      // No gate + loop: the envelope cycles on its own, like an LFO.
      if (env_stage_ == ENV_DRONE || env_stage_ == ENV_IDLE ||
          env_stage_ == ENV_RELEASE) {
        env_stage_ = ENV_ATTACK;
        attack_phase_ = 0.0f;
        attack_start_ = env_;
      }
    } else {
      env_stage_ = ENV_DRONE;
    }
    gate_was_high_ = gate_high;

    // Pump (gate 3): a trigger ducks the envelope's output without touching
    // the note; it falls to 0 in ~3 ms, then swells back in time with the
    // triggers (kPumpRecovery of their spacing).
    const bool pump_patched = c.gate_patched[kCol3];
    if (pump_patched && c.gate_rising[kCol3]) {
      const float since = pump_count_ * inv_sample_rate_;
      if (since >= kPumpMinPeriod && since <= kPumpMaxPeriod) {
        pump_period_ = pump_count_;
      } else if (since > kPumpMaxPeriod) {
        pump_period_ = 0;
      }
      pump_count_ = 0;
      pump_falling_ = true;
    }
    if (!pump_patched) {
      pump_ = 1.0f;
      pump_phase_ = 1.0f;
      pump_falling_ = false;
      pump_period_ = 0;
    }
    if (pump_count_ < 0x40000000u) pump_count_ += size;
    const float pump_fall = inv_sample_rate_ / kPumpFallSeconds;
    const float pump_period_s = pump_period_
        ? pump_period_ * inv_sample_rate_ : kPumpDefaultPeriod;
    const float pump_rise =
        inv_sample_rate_ / (kPumpRecovery * pump_period_s);
    const int eoe_length = static_cast<int>(kEoeSeconds * sample_rate_);

    // --- Filter (cutoff from slider/CV + envelope, set once per block) ---
    const float cutoff_x = slider_[kCol2] + cv_[kCol2];
    // Bipolar: right of centre opens the filter with the envelope, left of
    // centre closes it. Accent pushes further in the same direction.
    float env_amount = (Clamp(c.pot[kCol2], 0.0f, 1.0f) - 0.5f) * 2.0f;
    if (std::fabs(env_amount) < kEnvAmountDeadZone) {
      env_amount = 0.0f;
    } else {
      env_amount = (env_amount - (env_amount > 0.0f ? kEnvAmountDeadZone
                                                    : -kEnvAmountDeadZone)) /
          (1.0f - kEnvAmountDeadZone);
    }
    if (accent_) {
      env_amount += env_amount < 0.0f ? -kAccentEnvAmount : kAccentEnvAmount;
      env_amount = Clamp(env_amount, -1.0f, 1.0f);
    }
    // JP-8000 cutoff curve, then the envelope in octaves (JP depth curve).
    const float env_octaves = JpEnvOctaves(env_amount);
    const float filter_env = env_ > 1e-6f
        ? Exp2(JpFilterEnvPower(slider_[kCol5] + cv_[kCol5]) * Log2(env_))
        : 0.0f;
    const float cutoff_hz = Clamp(
        JpCutoffHz(Clamp(cutoff_x, 0.0f, 1.2f)) *
            Exp2(env_octaves * filter_env * pump_),
        10.0f, sample_rate_ * 0.48f);
    const float resonance = Clamp(slider_[kCol3], 0.0f, 1.0f);
    const bool four_pole = state_.filter_mode == FILTER_24DB;
    const float q = JpFilterQ(resonance, four_pole);
    lpf_.Set(6.2831853f * cutoff_hz * inv_sample_rate_, q);
    lpf2_.CopyCoefficients(lpf_);
    // 24 dB: the 1/Q level goes between the sections (same response), so the
    // level inside stays moderate at high resonance.
    const float section_gain = 1.0f / q;
    // (the cutoff trim fades in over resonance 0..16, where it is reached)
    const float trim_db = four_pole
        ? JpFilter24CutoffTrimDb(Log2(cutoff_hz)) *
              Clamp(resonance * (127.0f / 16.0f), 0.0f, 1.0f)
        : 0.0f;
    const float filter_gain = (four_pole ? JpFilter24ExtraGain(resonance)
                                         : JpFilter12Gain(resonance)) *
        Exp2(trim_db * (1.0f / 6.0206f)) / kFilterDrive;

    // --- High-pass (knob 6), set once per block ---
    {
      const float x = Clamp(c.pot[kCol6], 0.0f, 1.0f);
      const bool on = x >= kHighPassOff;
      if (on) {
        // tan() by its series: pi * f / fs is at most ~0.2 here, where three
        // terms are accurate to 1e-5 and no libm call is needed.
        const float w = 3.14159265f * kHighPassMinHz *
            Exp2(x * kHighPassOctaves) * inv_sample_rate_;
        const float w2 = w * w;
        high_pass_.Set(w * (1.0f + w2 * (1.0f / 3.0f + w2 * (2.0f / 15.0f))));
      } else if (high_pass_on_) {
        high_pass_.Init();  // start clean the next time it is turned on
      }
      high_pass_on_ = on;
    }

    // Volume CV (jack 6) adds to the slider: with the slider down it is an
    // extra VCA (8 V = full).
    const float volume = Clamp(slider_[kCol6] + cv_[kCol6], 0.0f, 1.0f);
    const float out_gain = volume * volume * kOutputGain *
        (accent_ ? kAccentGain : 1.0f);

    // --- High-pass, low-pass, envelope, VCA (mono) ---
    float voice[kBlockSize], envelope[kBlockSize], eoe[kBlockSize];
    for (size_t t = 0; t < size; ++t) {
      // Note 0 always sounds, so mix[] is always written; guard anyway.
      float x = mix_empty ? 0.0f : mix[t];
      if (!raw_saws_) {
        // Undo PolyBLEP's high-frequency loss (measured against a naive
        // saw: -1 dB at 6 kHz, -2.4 dB at 9 kHz at 31.25 kHz; the JP's naive
        // saws at 88.2 kHz have none): zero-phase 3-tap boost, one sample late.
        const float y = (1.0f + 2.0f * kBlepCompensation) * blep_x1_ -
            kBlepCompensation * (x + blep_x2_);
        blep_x2_ = blep_x1_;
        blep_x1_ = x;
        x = y;
      }
      float h = root_high_pass_.Process(x);
      if (high_pass_on_) h = high_pass_.Process(h);
      // The filters saturate (SoftClip) inside; driving them at a quarter
      // of the voice level keeps the open filter clean, like the JP-8000's
      // saw (measured flat to 0.5 dB of an ideal saw), and leaves the
      // saturation to the resonance.
      h = lpf_.Process(SoftClip(h * kFilterDrive));
      if (four_pole) h = lpf2_.Process(h * section_gain);
      h *= filter_gain;

      switch (env_stage_) {
        case ENV_ATTACK:
          attack_phase_ += attack_inc;
          if (attack_phase_ >= 1.0f) {
            attack_phase_ = 1.0f;
            env_stage_ = ENV_DECAY;
          }
          env_ = attack_start_ + (1.0f - attack_start_) * attack_phase_;
          break;
        case ENV_DECAY:
          if (loop_) {
            // Looping: decay all the way down, then attack again.
            env_ -= env_ * dr_coeff;
            if (env_ < 0.01f) {
              env_stage_ = ENV_ATTACK;
              attack_phase_ = 0.0f;
              attack_start_ = env_;
              eoe_samples_ = eoe_length;
            }
          } else {
            env_ += (sustain - env_) * dr_coeff;
          }
          break;
        case ENV_RELEASE:
          env_ -= env_ * dr_coeff;
          if (env_ < 1e-5f) {
            env_ = 0.0f;
            env_stage_ = ENV_IDLE;
            eoe_samples_ = eoe_length;
          }
          break;
        case ENV_DRONE:
          env_ = 1.0f;
          break;
        case ENV_IDLE:
        default:
          env_ = 0.0f;
          break;
      }
      if (pump_falling_) {
        pump_ -= pump_fall;
        if (pump_ <= 0.0f) {
          pump_ = 0.0f;
          pump_phase_ = 0.0f;
          pump_falling_ = false;
        }
      } else if (pump_phase_ < 1.0f) {
        pump_phase_ += pump_rise;
        if (pump_phase_ > 1.0f) pump_phase_ = 1.0f;
        // S-curve: stays down a moment, then swells back like a sidechain
        // compressor's release.
        pump_ = pump_phase_ * pump_phase_ * (3.0f - 2.0f * pump_phase_);
      }
      const float env_out = env_ * pump_;
      envelope[t] = env_out;
      eoe[t] = eoe_samples_ > 0 ? kEoeLevel : 0.0f;
      if (eoe_samples_ > 0) --eoe_samples_;

      vca_gain_ += (env_out * out_gain - vca_gain_) * 0.2f;  // de-click
      voice[t] = h * vca_gain_;
    }

    // --- Chorus makes the stereo image ---
    float left[kBlockSize], right[kBlockSize];
    chorus_.Process(static_cast<ChorusMode>(state_.chorus_mode), voice,
                    left, right, size);
    ProcessReverb(voice, left, right);

    // Root pitch after tune, octave and glide: 96 semitones = 1.0 = 8 V.
    const float pitch_out = Clamp(glide_semitones_ / 96.0f, -1.0f, 1.0f);
    const bool mono_left = state_.chorus_mode != CHORUS_OFF;
    for (size_t t = 0; t < size; ++t) {
      const float l = OutputLimit(left[t]);
      const float r = OutputLimit(right[t]);
      // The JP chorus leaves L + R almost dry (its taps cancel in the mid),
      // so with the chorus on the mono output carries the left channel.
      out[0][t] = mono_left ? l : 0.5f * (l + r);
      out[1][t] = pitch_out;
      out[2][t] = eoe[t];
      out[3][t] = envelope[t];
      out[4][t] = l;
      out[5][t] = r;
    }

    UpdateLeds(chord, gate_high, env_amount);
    ++block_counter_;
  }

 private:
  enum EnvStage { ENV_IDLE, ENV_ATTACK, ENV_DECAY, ENV_RELEASE, ENV_DRONE };

  // A note's bus: the samples written by oscillators whose block holds an
  // edge, plus k0 + k1 u + k2 u^2 (u = 1..8) summed over the oscillators
  // whose block is one straight (or, with morph moving, slightly curved)
  // segment. Most oscillators in most blocks are segments, so they cost a
  // few operations instead of eight samples each.
  struct Bus {
    float data[kBlockSize];
    bool written;
    float k0, k1, k2;
    void Clear() {
      written = false;
      k0 = k1 = k2 = 0.0f;
    }
    // Adds next() for each sample, in order.
    template <typename F>
    SUPERSTAGE_INLINE void Render(F next) {
      if (written) {
        for (size_t t = 0; t < kBlockSize; ++t) data[t] += next();
      } else {
        for (size_t t = 0; t < kBlockSize; ++t) data[t] = next();
        written = true;
      }
    }
    // Adds the segments to the samples (forward differences).
    SUPERSTAGE_INLINE void Flush() {
      float y = k0 + k1 + k2;
      float d = k1 + 3.0f * k2;
      const float dd = 2.0f * k2;
      if (written) {
        for (size_t t = 0; t < kBlockSize; ++t) {
          data[t] += y;
          y += d;
          d += dd;
        }
      } else {
        for (size_t t = 0; t < kBlockSize; ++t) {
          data[t] = y;
          y += d;
          d += dd;
        }
      }
    }
  };

  // Renders one saw group of the note starting at oscillator i. With bus_c,
  // group A: saw 0 goes to the centre bus, saws 1, 4, 5 to the side bus.
  // Without, group B: saws 2, 3, 6 to the side bus.
  void RenderGroup(int i, const float* inc,
                   bool morphing, float morph, float morph_step,
                   Bus* bus_c, Bus* bus_s, int skip) {
    if (raw_saws_) {
      if (morphing) RenderSaws<false, true>(i, inc, morph, morph_step, bus_c, bus_s, skip);
      else RenderSaws<false, false>(i, inc, 0.0f, 0.0f, bus_c, bus_s, skip);
    } else {
      if (morphing) RenderSaws<true, true>(i, inc, morph, morph_step, bus_c, bus_s, skip);
      else RenderSaws<true, false>(i, inc, 0.0f, 0.0f, bus_c, bus_s, skip);
    }
  }

  template <bool kBandLimited, bool kMorph>
  SUPERSTAGE_INLINE void RenderSaws(int i, const float* inc,
                         float morph, float morph_step,
                         Bus* bus_c, Bus* bus_s, int skip) {
    if (bus_c) {
      RenderSaw<kBandLimited, kMorph>(
          i, inc[i], morph, morph_step, bus_c);
      if (skip < 1) RenderSaw<kBandLimited, kMorph>(
          i + 1, inc[i + 1], morph, morph_step, bus_s);
      if (skip < 2) RenderSaw<kBandLimited, kMorph>(
          i + 4, inc[i + 4], morph, morph_step, bus_s);
      RenderSaw<kBandLimited, kMorph>(
          i + 5, inc[i + 5], morph, morph_step, bus_s);
    } else {
      if (skip < 1) RenderSaw<kBandLimited, kMorph>(
          i + 2, inc[i + 2], morph, morph_step, bus_s);
      if (skip < 2) RenderSaw<kBandLimited, kMorph>(
          i + 3, inc[i + 3], morph, morph_step, bus_s);
      RenderSaw<kBandLimited, kMorph>(
          i + 6, inc[i + 6], morph, morph_step, bus_s);
    }
  }

  // One band-limited saw sample: advances p by dt and applies the PolyBLEP
  // correction next to the wrap (which the wrap test already detects).
  template <bool kBandLimited>
  static inline float NextSaw(float& p, float dt, float inv_dt,
                              float one_minus_dt) {
    p += dt;
    if (p >= 1.0f) {
      p -= 1.0f;
      float y = 2.0f * p - 1.0f;
      if (kBandLimited) {
        const float x = p * inv_dt;
        y -= x + x - x * x - 1.0f;
      }
      return y;
    }
    float y = 2.0f * p - 1.0f;
    if (kBandLimited && p > one_minus_dt) {
      const float x = (p - 1.0f) * inv_dt;
      y -= x * x + x + x + 1.0f;
    }
    return y;
  }

  // Adds one block of oscillator `i` to `bus`.
  //
  // Morph m blends saw into square: saw(p) - m * saw(p + 1/2). That equals
  // (1 - m) * saw(p) - m for p < 1/2 and (1 - m) * saw(p) + m above, so one
  // phase is enough: the wrap keeps the saw's full -2 step (one BLEP, as for
  // the saw) and the square adds a +2m step at p = 1/2 (a second BLEP).
  template <bool kBandLimited, bool kMorph>
  SUPERSTAGE_NOINLINE void RenderSaw(int i, float dt, float morph,
                        float morph_step, Bus* bus) {
    float p = static_cast<float>(counter_[i]) * (1.0f / 4294967296.0f);
    const float span = dt * static_cast<float>(kBlockSize + 1);
    if (!kMorph) {
      if (p + span < 1.0f) {
        // Fast path: no wrap and no BLEP region anywhere in this block,
        // which is most blocks below a few hundred Hz: y = 2 (p + u dt) - 1.
        bus->k0 += 2.0f * p - 1.0f;
        bus->k1 += 2.0f * dt;
      } else {
        const float one_minus_dt = 1.0f - dt;
        const float inv_dt = kBandLimited ? 1.0f / dt : 0.0f;  // edge blocks only
        bus->Render([&]() {
          return NextSaw<kBandLimited>(p, dt, inv_dt, one_minus_dt);
        });
      }
      return;
    }

    const bool first_half = p + span < 0.5f;
    if (first_half || (p >= 0.5f && p + span < 1.0f)) {
      // Fast path: no wrap and no half-cycle edge in this block, so the
      // square part is a constant -m or +m and y = a * p + b, with a and b
      // ramping linearly along with m. At sample u (1..8), m = morph + u ms
      // and p = p0 + u dt, which expands to k0 + k1 u + k2 u^2.
      const float s1 = first_half ? 0.0f : 2.0f;  // sign + 1
      const float a0 = 2.0f - 2.0f * morph;
      bus->k0 += a0 * p + s1 * morph - 1.0f;
      bus->k1 += a0 * dt - 2.0f * morph_step * p + s1 * morph_step;
      bus->k2 -= 2.0f * morph_step * dt;
      return;
    }
    const float inv_dt = kBandLimited ? 1.0f / dt : 0.0f;  // edge blocks only
    if (dt < 0.11f) {
      // A wrap or a half-cycle edge falls in this block. With 9 * dt < 1 a
      // block holds at most one BLEP pair of each kind. The naive shape is rendered without
      // branches, then the BLEP pairs are added at the samples found on
      // the way: the same corrections as the per-sample loop below.
      float ps[kBlockSize];
      int wrap_at = -1;
      int half_at = -1;
      int t = 0;
      float m = morph;
      float prev = p;
      bus->Render([&]() {
        p += dt;
        if (p >= 1.0f) {
          p -= 1.0f;
          wrap_at = t;
        }
        m += morph_step;
        const bool high = p >= 0.5f;
        if (high && prev < 0.5f) half_at = t;
        prev = p;
        ps[t++] = p;
        return (1.0f - m) * (2.0f * p - 1.0f) + (high ? m : -m);
      });
      float* ys = bus->data;
      if (kBandLimited) {
        const int last = static_cast<int>(kBlockSize) - 1;
        // the sample before the edge (in the previous block for t = 0)
        const int pre_wrap = wrap_at < 0 ? last : wrap_at - 1;
        const int pre_half = half_at < 0 ? last : half_at - 1;
        if (wrap_at >= 0) {
          const float x = ps[wrap_at] * inv_dt;
          ys[wrap_at] -= x + x - x * x - 1.0f;
        }
        if (pre_wrap >= 0 && ps[pre_wrap] > 1.0f - dt) {
          const float x = (ps[pre_wrap] - 1.0f) * inv_dt;
          ys[pre_wrap] -= x * x + x + x + 1.0f;
        }
        if (half_at >= 0) {
          const float h = ps[half_at] - 0.5f;
          if (h < dt) {
            const float x = h * inv_dt;
            const float mt = morph + static_cast<float>(half_at + 1) * morph_step;
            ys[half_at] += mt * (x + x - x * x - 1.0f);
          }
        }
        if (pre_half >= 0) {
          const float h = ps[pre_half] - 0.5f;
          if (h < 0.0f && h > -dt) {
            const float x = h * inv_dt;
            const float mt = morph + static_cast<float>(pre_half + 1) * morph_step;
            ys[pre_half] += mt * (x * x + x + x + 1.0f);
          }
        }
      }
      return;
    }
    bus->Render([&]() {
      p += dt;
      const bool wrapped = p >= 1.0f;
      if (wrapped) p -= 1.0f;
      morph += morph_step;
      const float h = p - 0.5f;
      float y = (1.0f - morph) * (2.0f * p - 1.0f) +
          (h < 0.0f ? -morph : morph);
      if (kBandLimited) {
        if (wrapped) {
          const float x = p * inv_dt;
          y -= x + x - x * x - 1.0f;
        } else if (p > 1.0f - dt) {
          const float x = (p - 1.0f) * inv_dt;
          y -= x * x + x + x + 1.0f;
        }
        if (h >= 0.0f && h < dt) {
          const float x = h * inv_dt;
          y += morph * (x + x - x * x - 1.0f);
        } else if (h < 0.0f && h > -dt) {
          const float x = h * inv_dt;
          y += morph * (x * x + x + x + 1.0f);
        }
      }
      return y;
    });
  }

  void HandleButtons(const Controls& c) {
    // Buttons 2 and 5 act on release too, so a hold that sets a CV amount
    // (shift) does not also toggle them.
    if (ReadPress(c, kCol2) == PRESS_SHORT) {
      state_.filter_mode = state_.filter_mode == FILTER_24DB
          ? FILTER_12DB : FILTER_24DB;
    }
    // Button 3: short press steps the wave, long press toggles raw saws.
    {
      const int press = ReadPress(c, kCol3);
      if (press == PRESS_SHORT) state_.wave = (state_.wave + 1) % kNumWaves;
      if (press == PRESS_LONG) raw_saws_ = !raw_saws_;
    }
    // Button 1: short press steps 0, +1, +2, -2, -1 and round again (every
    // press counts, so tapping on gets back to 0); long press toggles scale
    // mode.
    {
      const int press = ReadPress(c, kCol1);
      if (press == PRESS_SHORT) {
        state_.octave_index = (state_.octave_index + 1) % kNumOctaves;
      }
      if (press == PRESS_LONG) {
        scale_mode_ = !scale_mode_;
        key_pending_ = scale_mode_;
        scale_shown_at_ = block_counter_;
      }
    }
    // Button 4: steps the voicing.
    if (ReadPress(c, kCol4) == PRESS_SHORT) {
      voicing_ = (voicing_ + 1) % kNumVoicings;
      voicing_shown_at_ = block_counter_;
    }
    if (ReadPress(c, kCol5) == PRESS_SHORT) {
      loop_ = !loop_;
    }
    // Button 6: short press steps the chorus. Long press turns the reverb
    // on (room) or off; held on for twice as long, it turns it on as hall.
    {
      const int press = ReadPress(c, kCol6);
      if (press == PRESS_SHORT) {
        state_.chorus_mode = (state_.chorus_mode + 1) % kNumChorusModes;
      }
      if (press == PRESS_LONG) {
        reverb_hold_on_ = reverb_mode_ == REVERB_OFF;
        set_reverb(reverb_hold_on_ ? REVERB_ROOM : REVERB_OFF);
        reverb_shown_at_ = block_counter_;
      }
      if (reverb_hold_on_ && hold_blocks_[kCol6] == 2 * LongPressBlocks()) {
        set_reverb(REVERB_HALL);
        reverb_shown_at_ = block_counter_;
      }
    }
  }

  // Lo-fi reverb send: the mono voice, decimated 2:1 by averaging pairs
  // (no proper anti-aliasing: part of the grit), through the reverb at half
  // rate, back up by linear interpolation, added to the chorus output.
  void ProcessReverb(const float* voice, float* left, float* right) {
    if (!reverb_buffer_) return;
    // Economy level 3 fades the reverb out until the CPU has room again.
    const bool on = reverb_mode_ != REVERB_OFF && economy_ < 3;
    if (on && reverb_clear_ < kReverbBufferSize) {
      reverb_.Clear(&reverb_clear_, kReverbBufferSize / 4);
      return;  // ~1 ms of silence while the memory is cleared
    }
    // Room: shorter, drier. Hall: long tail, more of it.
    const float target = reverb_mode_ == REVERB_ROOM ? kReverbRoomMix
        : (reverb_mode_ == REVERB_HALL ? kReverbHallMix : 0.0f);
    reverb_wet_ += (target - reverb_wet_) * 0.05f;  // ~5 ms fade
    if (!on && reverb_wet_ < 1e-3f) {
      reverb_wet_ = 0.0f;
      return;  // off: no CPU
    }
    const float time = reverb_mode_ == REVERB_HALL ? kReverbHallTime
        : kReverbRoomTime;
    // LFOs at ~0.5 and 0.3 Hz, updated every 32 reverb samples.
    const float lfo_increment = 0.5f * 32.0f * 2.0f * inv_sample_rate_;
    for (size_t t = 0; t < kBlockSize; t += 2) {
      float l, r;
      reverb_.Process(0.5f * (voice[t] + voice[t + 1]), time, kReverbDamping,
                      lfo_increment, &l, &r);
      l *= reverb_wet_;
      r *= reverb_wet_;
      left[t] += 0.5f * (reverb_last_l_ + l);
      right[t] += 0.5f * (reverb_last_r_ + r);
      left[t + 1] += l;
      right[t + 1] += r;
      reverb_last_l_ = l;
      reverb_last_r_ = r;
    }
  }

  enum PressType { PRESS_NONE, PRESS_SHORT, PRESS_LONG };

  // For buttons with a long-press function: a short press counts when the
  // button is released before kLongPressSeconds; a long press fires once,
  // while the button is still held.
  uint32_t LongPressBlocks() const {
    return static_cast<uint32_t>(
        kLongPressSeconds * sample_rate_ / static_cast<float>(kBlockSize));
  }

  // A hold that moved the slider (shift) is neither a short nor a long press.
  // Buttons without a long-press function (2, 4, 5) never time out: however
  // long the hold, letting go is a press, and the slider may be moved to set
  // the CV amount at any time.
  static bool HasLongPress(int i) {
    return i == kCol1 || i == kCol3 || i == kCol6;
  }

  int ReadPress(const Controls& c, int i) {
    if (c.button_held[i] || c.button_pressed[i]) {
      const uint32_t long_press = LongPressBlocks();
      ++hold_blocks_[i];
      if (HasLongPress(i) && !hold_long_[i] && !shift_[i] &&
          hold_blocks_[i] >= long_press) {
        hold_long_[i] = true;
        return PRESS_LONG;
      }
      return PRESS_NONE;
    }
    if (hold_blocks_[i] == 0) return PRESS_NONE;
    const bool was_long = hold_long_[i] || shift_[i];
    hold_blocks_[i] = 0;
    hold_long_[i] = false;
    shift_[i] = false;
    return was_long ? PRESS_NONE : PRESS_SHORT;
  }

  // Shift layer: hold button 2-6 and move the slider of the same column
  // (on buttons 3 and 6, before their long press fires) to set that column's CV amount (slider
  // bottom = off, top = full). The slider's own parameter stays where it
  // was and, once the button is released, picks up again only when the
  // slider comes back to that value, so nothing jumps. (A slider is frozen
  // for as long as its button is held, shift or not.)
  void ApplyShift(const Controls& c) {
    slider_[kCol1] = c.slider[kCol1];
    cv_[kCol1] = c.cv[kCol1];
    for (size_t i = kCol2; i < kNumChannels; ++i) {
      const float slider = c.slider[i];
      const bool down = c.button_held[i] || c.button_pressed[i];
      if (down && !shift_down_[i]) shift_ref_[i] = slider;
      shift_down_[i] = down;
      if (down && !shift_[i] && !hold_long_[i] &&
          std::fabs(slider - shift_ref_[i]) > kShiftThreshold) {
        shift_[i] = true;
        if (!pickup_[i]) frozen_slider_[i] = shift_ref_[i];
        pickup_[i] = true;
      }
      if (shift_[i]) {
        cv_amount_[i] = Clamp((slider - 0.02f) * (1.0f / 0.95f), 0.0f, 1.0f);
        // Released this block: remember which side of the old value the
        // slider is on, to catch it when it crosses back.
        if (!down) pickup_above_[i] = slider > frozen_slider_[i];
      } else if (pickup_[i]) {
        const bool above = slider > frozen_slider_[i];
        if (above != pickup_above_[i] ||
            std::fabs(slider - frozen_slider_[i]) < kPickupWindow) {
          pickup_[i] = false;
        }
      }
      // While the button is down the slider is frozen at its press value,
      // so the travel that engages the shift doesn't leak through.
      slider_[i] = pickup_[i] ? frozen_slider_[i] : (down ? shift_ref_[i] : slider);
      cv_[i] = c.cv[i] * cv_amount_[i];
    }
  }

  void UpdateLeds(const ChordType& chord, bool gate_high, float env_amount) {
    // ~2 Hz blink independent of sample rate.
    const float blocks_per_half_period =
        sample_rate_ / static_cast<float>(kBlockSize) * 0.25f;
    const bool blink_on = static_cast<uint32_t>(
        static_cast<float>(block_counter_) / blocks_per_half_period) % 2 == 0;
    const int octave = state_.octave_index - kCentreOctave;

    // Octave: off at 0, green +1, yellow +2, red -1, blinking red -2.
    button_led_[0] = octave == 0 ? LED_OFF
        : (octave == 1 ? LED_GREEN
        : (octave == 2 ? LED_YELLOW
        : (octave == -1 || blink_on ? LED_RED : LED_OFF)));
    // Scale mode just toggled (hold button 1): fast flicker in the key's
    // colour for a second when it turns on, dark for a second when it
    // turns off. A tune step after it shows instead.
    const float blocks_per_second = sample_rate_ / static_cast<float>(kBlockSize);
    const uint32_t since_scale = block_counter_ - scale_shown_at_;
    if (scale_shown_at_ != 0 && since_scale < static_cast<uint32_t>(blocks_per_second)) {
      const uint32_t flicker = static_cast<uint32_t>(0.1f * blocks_per_second);
      button_led_[0] = scale_mode_ && (since_scale % flicker) < flicker / 2
          ? kChords[scale() + 1].color : static_cast<uint8_t>(LED_OFF);
    }
    // For ~0.6 s after the tune knob steps, LED 1 shows where it is: green
    // on C (0, +/-12; in scale mode, the key's tonic degree), yellow on F / G
    // (the 4th / 5th degree), red elsewhere.
    if (tune_shown_at_ != 0 && tune_shown_at_ >= scale_shown_at_ &&
        block_counter_ - tune_shown_at_ <
        static_cast<uint32_t>(0.6f * blocks_per_second)) {
      int pos, fourth, fifth, period;
      if (scale_mode_) {
        pos = degree_shift(); fourth = 3; fifth = 4; period = 7;
      } else {
        pos = tune_; fourth = 5; fifth = 7; period = 12;
      }
      pos = ((pos % period) + period) % period;
      button_led_[0] = pos == 0 ? LED_GREEN
          : (pos == fourth || pos == fifth ? LED_YELLOW : LED_RED);
    }
    button_led_[1] = state_.filter_mode == FILTER_24DB ? LED_GREEN : LED_YELLOW;
    // A short gap once a second marks raw saws.
    const uint32_t in_second = block_counter_ %
        static_cast<uint32_t>(blocks_per_second);
    const bool second_gap =
        in_second < static_cast<uint32_t>(0.12f * blocks_per_second);
    // Wave: saw+saw green, saw+square yellow, square+square red; gap = raw
    // saws.
    button_led_[2] = raw_saws_ && second_gap ? static_cast<uint8_t>(LED_OFF)
        : (state_.wave == WAVE_SAW ? LED_GREEN
        : (state_.wave == WAVE_SAW_SQUARE ? LED_YELLOW : LED_RED));
    // Button 4: the chord, except for ~1.2 s after a press, when it blinks
    // yellow once per voicing step (1 = root ... 4 = open).
    const uint32_t since = block_counter_ - voicing_shown_at_;
    const uint32_t blink = static_cast<uint32_t>(0.3f * blocks_per_second);
    if (voicing_shown_at_ != 0 && since < blink * kNumVoicings) {
      const bool on = since / blink <= static_cast<uint32_t>(voicing_) &&
          (since % blink) < blink / 2;
      button_led_[3] = on ? LED_YELLOW : LED_OFF;
    } else {
      // The chord: steady green Major, red Minor, yellow Diminished; the
      // 5th and clusters alternate two colours (green/yellow, red/yellow,
      // red/green). In scale mode: the colour of the chord now playing
      // (green major, red minor, yellow diminished / augmented; mono shows
      // the key: green major, red minor, yellow harmonic minor), with a
      // quick green-yellow-red sweep every 2 s to mark the mode.
      uint8_t led = blink_on ? chord.color : chord.alt_color;
      if (scale_triads()) {
        led = quality_ == QUALITY_MAJOR ? LED_GREEN
            : (quality_ == QUALITY_MINOR ? LED_RED : LED_YELLOW);
      } else if (scale_mode_ && chord_ == 0) {
        led = kChords[last_scale_ + 1].color;
      }
      if (scale_mode_) {
        const uint32_t step = static_cast<uint32_t>(0.1f * blocks_per_second);
        const uint32_t in_two = block_counter_ %
            static_cast<uint32_t>(2.0f * blocks_per_second);
        if (in_two < 3 * step) {
          led = in_two < step ? LED_GREEN
              : (in_two < 2 * step ? LED_YELLOW : LED_RED);
        }
      }
      button_led_[3] = led;
    }
    button_led_[4] = loop_ ? LED_GREEN : LED_OFF;
    // Chorus off / green Slow / yellow Mid / red Fast / green-yellow
    // alternating Clear; reverb flashes red (yellow over red Fast) once a
    // second (room) or twice (hall). Right after a long press it shows the
    // new reverb for ~1.2 s instead: one slow flash room, two hall, dark off.
    {
      static const uint8_t chorus_led[kNumChorusModes] = {
        LED_OFF, LED_GREEN, LED_YELLOW, LED_RED, LED_GREEN
      };
      const uint8_t flash_led = state_.chorus_mode == CHORUS_FAST
          ? LED_YELLOW : LED_RED;
      const uint32_t since_reverb = block_counter_ - reverb_shown_at_;
      if (reverb_shown_at_ != 0 && since_reverb < 4 * blink) {
        const bool on = since_reverb / blink < static_cast<uint32_t>(reverb_mode_) &&
            (since_reverb % blink) < blink / 2;
        button_led_[5] = on ? flash_led : static_cast<uint8_t>(LED_OFF);
      } else {
        const uint32_t flash = static_cast<uint32_t>(0.1f * blocks_per_second);
        const bool red = reverb_mode_ != REVERB_OFF &&
            (in_second < flash ||
             (reverb_mode_ == REVERB_HALL && in_second >= 2 * flash &&
              in_second < 3 * flash));
        uint8_t led = chorus_led[state_.chorus_mode];
        if (state_.chorus_mode == CHORUS_CLEAR && in_second >= 2 * flash &&
            (in_second / (2 * flash)) % 2) {
          led = LED_YELLOW;
        }
        button_led_[5] = red ? flash_led : led;
      }
    }

    slider_led_[0] = gate_high;
    slider_led_[1] = std::fabs(env_amount) * env_ > 0.05f;
    slider_led_[2] = accent_ && env_ > 0.01f && env_stage_ != ENV_DRONE;
    slider_led_[3] = env_stage_ == ENV_ATTACK || pump_ < 1.0f;
    slider_led_[4] = (env_stage_ == ENV_DECAY || env_stage_ == ENV_RELEASE) &&
        env_ > 0.01f;
    slider_led_[5] = high_pass_on_;
    // CV amounts on the slider LEDs: while one is being set, its LED's
    // brightness shows it (PWM over 32 blocks, ~120 Hz). A jack turned down
    // from full inverts its slider LED for a moment every 2 s.
    {
      const uint32_t pwm = block_counter_ % 32;
      const bool blip = block_counter_ %
          static_cast<uint32_t>(2.0f * blocks_per_second) <
          static_cast<uint32_t>(0.08f * blocks_per_second);
      for (size_t i = kCol2; i < kNumChannels; ++i) {
        if (shift_[i]) {
          slider_led_[i] = static_cast<float>(pwm) < cv_amount_[i] * 32.0f;
        } else if (blip && cv_amount_[i] < 0.99f) {
          slider_led_[i] = !slider_led_[i];
        }
      }
    }
  }

  inline float Random01() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return static_cast<float>(rng_ >> 8) * (1.0f / 16777216.0f);
  }

  float sample_rate_;
  float inv_sample_rate_;
  uint32_t rng_;

  uint32_t counter_[kMaxSaws];  // saw phase counters, 2^32 = one cycle
  float centre_gain_[kMaxNotes];
  float side_gain_[kMaxNotes];
  float note_gain_[kMaxNotes];
  float last_interval_[kMaxNotes];
  float morph_a_;  // group A's square amount (0 = saw, 1 = square)
  float morph_b_;

  HighPass root_high_pass_;
  float blep_x1_, blep_x2_;
  MatchedLowPass lpf_, lpf2_;
  Chorus chorus_;

  EnvStage env_stage_;
  float env_;
  float attack_phase_;
  float attack_start_;
  bool gate_was_high_;

  int voicing_;
  uint32_t hold_blocks_[kNumChannels];
  bool hold_long_[kNumChannels];
  // Shift layer (button + slider = CV amount).
  static constexpr float kShiftThreshold = 0.04f;  // slider travel to engage
  static constexpr float kPickupWindow = 0.015f;
  float cv_amount_[kNumChannels];
  bool shift_[kNumChannels];       // this hold is setting the CV amount
  bool shift_down_[kNumChannels];  // button was down last block
  float shift_ref_[kNumChannels];  // slider when the button went down
  bool pickup_[kNumChannels];      // slider parameter frozen until caught
  bool pickup_above_[kNumChannels];
  float frozen_slider_[kNumChannels];
  float slider_[kNumChannels];  // this block's sliders and CVs after the shift
  float cv_[kNumChannels];      // layer (frozen sliders, CV amounts)
  uint16_t* reverb_buffer_;
  Reverb reverb_;
  int reverb_mode_;
  uint32_t reverb_shown_at_;
  bool reverb_hold_on_;  // this hold turned the reverb on (may go on to hall)
  size_t reverb_clear_;  // clearing position; kReverbBufferSize = done
  float reverb_wet_;
  float reverb_last_l_, reverb_last_r_;
  bool scale_mode_;
  int economy_;
  int last_scale_;
  int key_note_;     // tonic pitch class latched when scale mode turned on
  int key_tune_;     // tune knob at that moment
  bool key_pending_;
  int input_note_;
  ChordQuality quality_;
  uint32_t voicing_shown_at_;
  uint32_t scale_shown_at_;
  uint32_t tune_shown_at_;
  bool loop_;
  int eoe_samples_;
  HighPass high_pass_;
  bool high_pass_on_;
  float vca_gain_;
  float pump_;
  bool pump_falling_;
  float pump_phase_;
  uint32_t pump_count_;
  uint32_t pump_period_;
  bool hold_was_patched_;
  float held_voct_;
  int hold_countdown_;
  bool drift_enabled_;
  float drift_[kSawsPerNote];
  float drift_target_[kSawsPerNote];

  int chord_;
  int tune_;
  bool accent_;
  float glide_semitones_;
  uint32_t block_counter_;
  bool raw_saws_;
  PersistentState state_;
  uint8_t button_led_[kNumChannels];
  bool slider_led_[kNumChannels];
};

}  // namespace superstage

#endif  // SUPERSTAGE_ENGINE_H_
