// Offline tests for the Superstage engine. No Rack needed:
//   g++ -std=c++11 -O2 -I../src test/render_test.cpp -o render_test && ./render_test out_dir
// Drives the engine exactly like the Stages firmware would (31.25 kHz,
// 8-sample blocks, controls once per block) and writes WAV files.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "dsp/superstage_engine.h"

using namespace superstage;

static const float kSr = kHardwareSampleRate;
static int failures = 0;

#define CHECK(cond, ...) do { \
  if (!(cond)) { ++failures; std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); } \
  else { std::printf("ok:   "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Stereo { std::vector<float> l, r, mono; };

static void WriteWav(const std::string& path, const Stereo& s, float sr) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) { std::perror(path.c_str()); return; }
  const uint32_t n = static_cast<uint32_t>(s.l.size());
  const uint32_t data_bytes = n * 4;
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fwrite("RIFF", 1, 4, f); u32(36 + data_bytes); std::fwrite("WAVE", 1, 4, f);
  std::fwrite("fmt ", 1, 4, f); u32(16); u16(1); u16(2);
  u32(static_cast<uint32_t>(sr)); u32(static_cast<uint32_t>(sr) * 4); u16(4); u16(16);
  std::fwrite("data", 1, 4, f); u32(data_bytes);
  for (uint32_t i = 0; i < n; ++i) {
    // DAC units -> volts -> 16-bit with +/-10 V full scale
    int16_t a = static_cast<int16_t>(Clamp(s.l[i] * 8.0f / 10.0f, -1.0f, 1.0f) * 32767.0f);
    int16_t b = static_cast<int16_t>(Clamp(s.r[i] * 8.0f / 10.0f, -1.0f, 1.0f) * 32767.0f);
    std::fwrite(&a, 2, 1, f); std::fwrite(&b, 2, 1, f);
  }
  std::fclose(f);
}

// V/oct for C4: 0 V is C2, so the Hz checks below add this.
static const float kC4 = 2.0f / 8.0f;

static Controls Defaults() {
  Controls c;
  std::memset(&c, 0, sizeof(c));
  c.cv[0] = kC4;
  c.pot[0] = 0.5f;   // tune: centre (0 semitones)
  c.pot[1] = 0.5f;   // env amount: centre = none (bipolar)
  c.pot[2] = 0.5f / kNumChords;  // chord: mono
  c.pot[3] = 0.8f;   // mix (side saws)
  c.pot[4] = 1.0f;   // sustain
  c.pot[5] = 0.0f;   // sidechain depth
  c.slider[0] = 0.5f;  // detune
  c.slider[1] = 1.0f;  // cutoff (open)
  c.slider[2] = 0.0f;  // resonance
  c.slider[3] = 0.0f;  // attack
  c.slider[4] = 0.3f;  // decay/release
  c.slider[5] = 0.8f;  // volume
  return c;
}

// Renders `seconds`, calling `update(c, t)` before each block.
template <typename F>
static void Render(Engine& e, Controls c, float seconds, Stereo& out, F update) {
  const size_t blocks = static_cast<size_t>(seconds * kSr / kBlockSize);
  float buf[kNumChannels][kBlockSize];
  bool gate_was = false;
  for (size_t b = 0; b < blocks; ++b) {
    const float t = static_cast<float>(b * kBlockSize) / kSr;
    update(c, t);
    for (size_t i = 0; i < kNumChannels; ++i) {
      c.gate_rising[i] = c.gate_patched[i] && c.gate_high[i] && !gate_was;
    }
    gate_was = c.gate_high[0];
    e.Process(c, buf);
    for (size_t s = 0; s < kBlockSize; ++s) {
      out.mono.push_back(buf[0][s]);
      out.l.push_back(buf[4][s]);
      out.r.push_back(buf[5][s]);
    }
  }
}

static float Rms(const std::vector<float>& x, size_t a, size_t b) {
  double s = 0.0;
  for (size_t i = a; i < b; ++i) s += x[i] * x[i];
  return static_cast<float>(std::sqrt(s / static_cast<double>(b - a)));
}

static float Peak(const std::vector<float>& x) {
  float p = 0.0f;
  for (float v : x) p = std::max(p, std::fabs(v));
  return p;
}

static bool Finite(const std::vector<float>& x) {
  for (float v : x) if (!std::isfinite(v)) return false;
  return true;
}

// Goertzel magnitude at frequency hz over [a, b).
static float ToneMag(const std::vector<float>& x, size_t a, size_t b, float hz) {
  const float w = 2.0f * 3.14159265f * hz / kSr;
  const float coeff = 2.0f * std::cos(w);
  float s1 = 0.0f, s2 = 0.0f;
  for (size_t i = a; i < b; ++i) {
    // Hann window
    const float win = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f *
        static_cast<float>(i - a) / static_cast<float>(b - a - 1));
    const float s0 = x[i] * win + coeff * s1 - s2;
    s2 = s1; s1 = s0;
  }
  return std::sqrt(s1 * s1 + s2 * s2 - coeff * s1 * s2) /
      static_cast<float>(b - a);
}

int main(int argc, char** argv) {
  const std::string dir = argc > 1 ? argv[1] : ".";

  // ------------------------------------------------------------------ exp2
  {
    // The engine's libm-free Exp2 must be pitch-accurate (well under 0.01
    // cent) over the whole range it is used for, and exact at octaves.
    double worst = 0.0;
    for (float x = -12.0f; x <= 20.0f; x += 0.000731f) {
      const double rel = std::fabs(Exp2(x) / std::exp2(double(x)) - 1.0);
      worst = std::max(worst, rel);
    }
    bool octaves = true;
    for (int k = -12; k <= 20; ++k) octaves = octaves && Exp2(float(k)) == std::exp2(float(k));
    CHECK(worst < 6e-6 && octaves, "Exp2 max error %.2e (%.4f cent), exact at octaves",
          worst, 1200.0 * std::log2(1.0 + worst));
  }

  // ------------------------------------------------------- detune curve
  {
    // JP-8080 ROM table: knob steps land exactly on table entries, the top
    // detunes the widest saw by 0.110, and Szabo's fit of the same knob
    // agrees within 0.01 below the steep last steps.
    bool steps = true;
    for (int k = 0; k < 128; ++k) {
      steps = steps && std::fabs(DetuneCurve(k / 127.0f) - kJpDetuneTable[k] / 642.0f) < 1e-4f;
    }
    const float mid = DetuneCurve(0.5f), szabo_mid = 0.0980f;
    CHECK(steps && std::fabs(DetuneCurve(1.0f) - 1.0f) < 1e-6f &&
          std::fabs(Engine::kMaxDetuneRatio - 0.1102f) < 1e-4f &&
          std::fabs(mid - szabo_mid) < 0.01f,
          "detune curve: ROM steps exact, top 1.0 (widest saw %.4f), mid %.4f (Szabo %.4f)",
          Engine::kMaxDetuneRatio, mid, szabo_mid);
  }

  // ------------------------------------------------------- root high-pass
  {
    // The pitch-tracked high-pass is set to the root, as the engine does it
    // (tan series): JP-8080 measured about -2 dB at f0 and -15 dB at f0/2.
    const float fs = 31250.0f, f0 = 220.0f;
    const float w = 3.14159265f * f0 / fs, w2 = w * w;
    float gain[3];
    const float ratio[3] = {0.5f, 1.0f, 4.0f};
    for (int k = 0; k < 3; ++k) {
      HighPass hp;
      hp.Init();
      hp.Set(w * (1.0f + w2 * (1.0f / 3.0f + w2 * (2.0f / 15.0f))));
      double peak = 0.0;
      for (int t = 0; t < 40000; ++t) {
        const float y = hp.Process(std::sin(6.2831853f * f0 * ratio[k] * t / fs));
        if (t > 20000) peak = std::max(peak, double(std::fabs(y)));
      }
      gain[k] = 20.0f * std::log10(float(peak));
    }
    CHECK(gain[0] < -11.0f && gain[1] > -3.5f && gain[1] < -2.5f && gain[2] > -0.1f,
          "root high-pass: f0/2 %.1f dB, f0 %.1f dB, 4 f0 %.2f dB", gain[0], gain[1], gain[2]);
  }

  // ---------------------------------------------------------------- chords
  std::printf("\n== Chord intervals (detune 0, filter open, chorus off) ==\n");
  const float root = 130.8128f;  // C3 (-1 V)
  for (int k = 0; k < kNumChords; ++k) {
    Engine e;
    e.Init(kSr, 1234);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
    Controls c = Defaults();
    c.slider[0] = 0.0f;
    c.cv[0] = -1.0f / 8.0f + kC4;
    c.pot[2] = (k + 0.5f) / kNumChords;
    Stereo s;
    Render(e, c, 1.0f, s, [](Controls&, float) {});
    CHECK(e.chord() == k, "chord pot zone %d selects '%s'", k, kChords[k].name);

    // Each chord note must be a strong spectral peak; the semitone halfway
    // between notes (not in any chord) must be much weaker.
    const size_t a = s.mono.size() / 2, b = s.mono.size();
    for (int n = 0; n < kChords[k].num_notes; ++n) {
      const float hz = root * std::exp2(kChords[k].intervals[n] / 12.0f);
      const float on = ToneMag(s.mono, a, b, hz);
      const float off = ToneMag(s.mono, a, b, hz * std::exp2(0.5f / 12.0f));
      CHECK(on > 8.0f * off, "  %-18s note %d (%.1f Hz) peak/off-peak = %.0f",
            kChords[k].name, n, hz, on / (off + 1e-9f));
    }
  }

  // ---------------------------------------------------------- chord hysteresis
  {
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    c.pot[2] = 1.5f / kNumChords; e.Process(c, buf);              // Major
    c.pot[2] = 2.0f / kNumChords + 0.01f; e.Process(c, buf);      // just past edge
    CHECK(e.chord() == 1, "hysteresis holds chord near a zone edge (got %d)", e.chord());
    c.pot[2] = 2.5f / kNumChords; e.Process(c, buf);
    CHECK(e.chord() == 2, "moving well into next zone switches chord (got %d)", e.chord());
  }

  // ------------------------------------------------------------- envelope
  std::printf("\n== Envelope ==\n");
  for (float x : {0.0f, 0.3f, 0.6f}) {
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.slider[3] = x;
    c.gate_patched[0] = true;
    const float expected = JpAttackSeconds(x);
    float reached = -1.0f;
    float buf[kNumChannels][kBlockSize];
    bool gate_was = false;
    for (int b = 0; b < static_cast<int>(kSr * 2.0f / kBlockSize); ++b) {
      c.gate_high[0] = true;
      c.gate_rising[0] = !gate_was; gate_was = true;
      e.Process(c, buf);
      if (reached < 0.0f && e.envelope() >= 0.999f)
        reached = static_cast<float>((b + 1) * kBlockSize) / kSr;
    }
    CHECK(std::fabs(reached - expected) < 0.002f + expected * 0.02f,
          "attack slider %.1f: peak after %.4f s (expected %.4f s)", x, reached, expected);
  }
  {
    // Sustain level and release to silence.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.pot[4] = 0.4f; c.slider[4] = 0.2f;
    c.gate_patched[0] = true;
    Stereo s;
    Render(e, c, 1.5f, s, [](Controls& cc, float t) { cc.gate_high[0] = t < 1.0f; });
    float buf[kNumChannels][kBlockSize];
    (void)buf;
    // JP-8000 decay/release law: time constants measured from its audio
    const float k16 = JpDecayTau(16.0f / 127.0f), k64 = JpDecayTau(64.0f / 127.0f),
                k112 = JpDecayTau(112.0f / 127.0f);
    CHECK(std::fabs(k16 / 0.019f - 1.0f) < 0.02f && std::fabs(k64 / 0.321f - 1.0f) < 0.02f &&
          std::fabs(k112 / 2.956f - 1.0f) < 0.02f,
          "decay/release time constant at JP knob 16 / 64 / 112: %.3f / %.3f / %.2f s (JP 0.019 / 0.32 / 2.96)",
          k16, k64, k112);
    const size_t n = s.mono.size();
    const float sustained = Rms(s.mono, n / 2, n / 2 + 3000);
    const float tail = Rms(s.mono, n - 2000, n);
    CHECK(tail < sustained * 0.01f, "release decays to silence (tail/sustain = %.4f)", tail / sustained);
    CHECK(e.envelope() < 0.001f, "envelope idle after release (%.5f)", e.envelope());
  }
  {
    // No gate patched = drone at full level.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    Stereo s;
    Render(e, c, 0.3f, s, [](Controls&, float) {});
    CHECK(e.envelope() == 1.0f && Rms(s.mono, 2000, s.mono.size()) > 0.05f,
          "unpatched gates = drone (env %.2f)", e.envelope());
  }

  // ------------------------------------------------------------ sidechain
  std::printf("\n== Detune CV, bipolar filter env, voicing, loop, outputs 2-3 ==\n");
  {
    // CV 3 adds to the detune slider: slider 0.1 + 4 V (0.5) sounds exactly
    // like slider 0.6.
    Stereo a, b;
    for (int pass = 0; pass < 2; ++pass) {
      Engine e; e.Init(kSr, 21);
      Controls c = Defaults();
      c.slider[0] = pass ? 0.1f : 0.6f;
      c.cv[2] = pass ? 0.5f : 0.0f;
      Render(e, c, 0.3f, pass ? b : a, [](Controls&, float) {});
    }
    float diff = 0.0f;
    for (size_t i = 0; i < a.mono.size(); ++i) diff = std::max(diff, std::fabs(a.mono[i] - b.mono[i]));
    CHECK(diff < 1e-5f, "CV 3 is detune CV, adding to slider 1 (max diff %.1e)", diff);
  }
  {
    // Bipolar env amount: right of centre opens the filter, left closes it,
    // centre leaves it alone. Brightness = level of the 8th harmonic.
    float bright[3];
    const float pots[3] = { 0.0f, 0.5f, 1.0f };
    for (int k = 0; k < 3; ++k) {
      Engine e; e.Init(kSr, 8);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
      Controls c = Defaults();
      c.slider[0] = 0.0f;
      c.slider[1] = 0.45f;  // cutoff ~450 Hz
      c.cv[0] = -1.0f / 8.0f + kC4;
      c.pot[1] = pots[k];
      c.pot[3] = 0.0f;      // mix 0: the filter alone, not the side saws' beating
      Stereo s;
      Render(e, c, 0.6f, s, [](Controls&, float) {});  // drone: env = 1
      const size_t a = s.mono.size() / 2, b = s.mono.size();
      bright[k] = ToneMag(s.mono, a, b, 8.0f * 130.8128f) / ToneMag(s.mono, a, b, 130.8128f);
    }
    CHECK(bright[0] < 0.2f * bright[1] && bright[2] > 5.0f * bright[1],
          "env amount is bipolar: left closes, right opens (H8/H1 %.4f / %.4f / %.4f)",
          bright[0], bright[1], bright[2]);
  }
  {
    // Voicing (button 4): 1st inversion moves the root up an octave, so the
    // low root disappears and its octave appears; the 5th stays.
    float root[2], octave[2];
    int voicing = -1;
    for (int pass = 0; pass < 2; ++pass) {
      Engine e; e.Init(kSr, 31);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
      Controls c = Defaults();
      c.slider[0] = 0.0f;
      c.pot[3] = 0.0f;  // centre saws only: cleaner spectrum
      c.cv[0] = -1.0f / 8.0f + kC4;
      c.pot[2] = 1.5f / kNumChords;  // major
      float buf[kNumChannels][kBlockSize];
      if (pass) {  // a short press: the voicing steps on release
        c.button_pressed[3] = true; e.Process(c, buf);
        c.button_pressed[3] = false; e.Process(c, buf);
      }
      voicing = e.voicing();
      Stereo s;
      Render(e, c, 1.0f, s, [](Controls&, float) {});
      const size_t a = s.mono.size() / 2, b = s.mono.size();
      root[pass] = ToneMag(s.mono, a, b, 130.8128f);
      octave[pass] = ToneMag(s.mono, a, b, 261.6256f);
    }
    CHECK(voicing == 1 && root[1] < 0.2f * root[0] && octave[1] > 1.5f * octave[0],
          "button 4 voicing: 1st inversion moves the root up an octave (root x%.2f, octave x%.1f)",
          root[1] / root[0], octave[1] / octave[0]);
  }
  {
    // Loop (button 5) with no gate: the envelope cycles like an LFO and
    // output 3 sends an end-of-cycle trigger each time.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.slider[3] = 0.3f;  // ~9 ms attack
    c.slider[4] = 0.1f;  // JP decay ~12: tau ~11 ms
    float buf[kNumChannels][kBlockSize];
    c.button_pressed[4] = true; e.Process(c, buf); c.button_pressed[4] = false;
    float lo = 1.0f, hi = 0.0f;
    int triggers = 0;
    bool was = false;
    for (int b = 0; b < int(kSr / kBlockSize); ++b) {  // 1 s
      e.Process(c, buf);
      for (size_t t = 0; t < kBlockSize; ++t) {
        lo = std::min(lo, buf[3][t]);
        hi = std::max(hi, buf[3][t]);
        const bool on = buf[2][t] > 0.5f;
        if (on && !was) ++triggers;
        was = on;
      }
    }
    CHECK(e.loop() && lo < 0.02f && hi > 0.98f && triggers >= 5 && triggers <= 20,
          "loop: the envelope cycles with no gate (%.2f..%.2f) with %d end-of-cycle triggers in 1 s",
          lo, hi, triggers);
  }
  {
    // End-of-envelope trigger after a normal release, and the pitch output.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.gate_patched[0] = true;
    c.cv[0] = 1.0f / 8.0f;            // +1 V
    c.pot[0] = 0.5f + 7.0f / 24.0f;   // +7 semitones
    c.slider[4] = 0.15f;              // JP release ~19: tau ~25 ms
    float buf[kNumChannels][kBlockSize];
    int trigger_block = -1;
    float trigger_volts = 0.0f;
    for (int b = 0; b < 4000; ++b) {
      c.gate_high[0] = b < 1000;
      c.gate_rising[0] = b == 0;
      e.Process(c, buf);
      if (trigger_block < 0 && buf[2][0] > 0.1f) { trigger_block = b; trigger_volts = buf[2][0] * 8.0f; }
    }
    const float pitch_volts = buf[1][0] * 8.0f;
    CHECK(trigger_block > 1000 && trigger_block < 4000 && std::fabs(trigger_volts - 5.0f) < 0.01f,
          "output 3: %.1f V end-of-envelope trigger after the release (block %d)",
          trigger_volts, trigger_block);
    CHECK(std::fabs(pitch_volts - 19.0f / 12.0f) < 1e-4f,
          "output 2: pitch out %.4f V = +1 V CV + 7 semitones", pitch_volts);
  }

  // ------------------------------------------------------------- stereo
  std::printf("\n== Stereo / chorus (mono voice, chorus makes the stereo) ==\n");
  float rms_off = 0.0f;
  for (int mode = 0; mode < kNumChorusModes; ++mode) {
    Engine e; e.Init(kSr, 99);
    PersistentState st = e.state(); st.chorus_mode = mode; e.set_state(st);
    Controls c = Defaults();
    Stereo s;
    Render(e, c, 1.0f, s, [](Controls&, float) {});
    double diff = 0.0, sum = 0.0, power = 0.0;
    for (size_t i = 5000; i < s.l.size(); ++i) {
      diff += (s.l[i] - s.r[i]) * (s.l[i] - s.r[i]);
      sum += (s.l[i] + s.r[i]) * (s.l[i] + s.r[i]);
      power += 0.5 * (s.l[i] * s.l[i] + s.r[i] * s.r[i]);
    }
    const float width = static_cast<float>(std::sqrt(diff / sum));
    static const char* const names[kNumChorusModes] = {"off", "Slow", "Mid", "Fast", "Clear"};
    // total (L, R) power: the cross-panned taps move energy into the side
    const float rms = static_cast<float>(std::sqrt(power / static_cast<double>(s.l.size() - 5000)));
    if (mode == 0) {
      rms_off = rms;
      CHECK(width < 1e-6f, "chorus off is mono (side/mid %.6f)", width);
    } else {
      const float db = 20.0f * std::log10(rms / rms_off);
      // the JP keeps the dry at unity and adds the taps: ~+2.5 dB on a supersaw
      CHECK(width > 0.05f && db > 0.0f && db < 5.0f,
            "chorus %s widens the image (side/mid %.3f), level %+.1f dB vs off", names[mode], width, db);
    }
  }
  {
    // JP-8000 Super Chorus Slow, measured: with the LFO at its midpoint the
    // taps sit at 17.5 ms (A: L -0.651, R +0.925) and 26.2 ms (B: L +0.926,
    // R -0.651) relative to dry.
    Chorus ch; ch.Init(kSr);
    std::vector<float> in(kBlockSize, 0.0f), l(kBlockSize), r(kBlockSize);
    const int quarter = static_cast<int>(kSr / (4.0f * 0.1267f)) / static_cast<int>(kBlockSize);
    for (int b = 0; b < quarter; ++b) ch.Process(CHORUS_SLOW, in.data(), l.data(), r.data(), kBlockSize);
    std::vector<float> outl, outr;
    for (int b = 0; b < 200; ++b) {
      std::fill(in.begin(), in.end(), 0.0f);
      if (b == 0) in[0] = 1.0f;
      ch.Process(CHORUS_SLOW, in.data(), l.data(), r.data(), kBlockSize);
      outl.insert(outl.end(), l.begin(), l.end());
      outr.insert(outr.end(), r.begin(), r.end());
    }
    const auto tap = [&](float ms, const std::vector<float>& v) {
      const int c = static_cast<int>(ms * 0.001f * kSr);
      float g = 0.0f;
      for (int k = c - 3; k <= c + 3; ++k) g += v[k];
      return g / outl[0];  // relative to dry
    };
    const float al = tap(17.505f, outl), ar = tap(17.505f, outr);
    const float bl = tap(26.235f, outl), br = tap(26.235f, outr);
    CHECK(std::fabs(al + 0.651f) < 0.05f && std::fabs(ar - 0.925f) < 0.05f &&
          std::fabs(bl - 0.926f) < 0.05f && std::fabs(br + 0.651f) < 0.05f,
          "Super Chorus Slow taps: A %.3f/%.3f at 17.5 ms, B %.3f/%.3f at 26.2 ms (JP: -0.651/+0.925, +0.926/-0.651)",
          al, ar, bl, br);
    // Clear's feedback decays
    Chorus cl; cl.Init(kSr);
    float late = 0.0f;
    for (int b = 0; b < 4000; ++b) {
      std::fill(in.begin(), in.end(), 0.0f);
      if (b == 0) in[0] = 1.0f;
      cl.Process(CHORUS_CLEAR, in.data(), l.data(), r.data(), kBlockSize);
      if (b > 3000) for (size_t k = 0; k < kBlockSize; ++k) late = std::max(late, std::fabs(l[k]));
    }
    CHECK(late < 1e-3f, "Super Chorus Clear feedback decays (peak after 0.8 s %.1e)", late);
  }

  // ----------------------------------------------------- tune / octave / morph
  std::printf("\n== Tune, octave buttons, morph, envelope output ==\n");
  {
    // Tune knob: semitone steps over +/-12, with hysteresis.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    c.pot[0] = 0.5f + 7.0f / 24.0f; e.Process(c, buf);
    const int up7 = e.tune();
    c.pot[0] = 0.5f + 7.4f / 24.0f; e.Process(c, buf);
    const int held = e.tune();
    c.pot[0] = 0.0f; e.Process(c, buf);
    const int low = e.tune();
    CHECK(up7 == 7 && held == 7 && low == -12,
          "tune knob steps semitones with hysteresis (+7, held %d, min %d)", held, low);
    {
      // LED 1 shows the tune step for a moment: green on C, yellow on F / G.
      uint8_t led[3];
      const float pos[3] = { 0.5f + 7.0f / 24.0f, 0.5f + 3.0f / 24.0f, 0.5f };
      for (int i = 0; i < 3; ++i) {
        c.pot[0] = pos[i];
        for (int b = 0; b < 40; ++b) e.Process(c, buf);
        led[i] = e.button_led(0);
      }
      for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
      CHECK(led[0] == LED_YELLOW && led[1] == LED_RED && led[2] == LED_GREEN &&
            e.button_led(0) == LED_OFF,
            "LED 1 after a tune step: G yellow, D# red, C green, then back to the octave");
    }

    // Octave button (1): every short press steps 0, +1, +2, -2, -1 and
    // round again; a long press toggles scale mode and leaves the octave.
    c.pot[0] = 0.5f; e.Process(c, buf);
    auto idle = [&](float seconds) {
      c.button_pressed[0] = false;
      for (int b = 0; b < int(seconds * kSr / kBlockSize); ++b) e.Process(c, buf);
    };
    auto tap = [&]() {
      c.button_pressed[0] = true; e.Process(c, buf); e.Process(c, buf);
      idle(0.02f);
    };
    auto hold = [&]() {
      c.button_pressed[0] = true;
      for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
      idle(0.02f);
    };
    int seq[6];
    for (int i = 0; i < 6; ++i) { tap(); seq[i] = e.octave(); }      // quick taps
    hold();
    const int after_hold = e.octave();
    const bool scale_on = e.scale_mode();
    hold();
    CHECK(seq[0] == 1 && seq[1] == 2 && seq[2] == -2 && seq[3] == -1 && seq[4] == 0 &&
          seq[5] == 1 && after_hold == 1 && scale_on && !e.scale_mode(),
          "octave: quick taps cycle %+d %+d %+d %+d %+d %+d; hold toggles scale mode, octave stays %+d",
          seq[0], seq[1], seq[2], seq[3], seq[4], seq[5], after_hold);
  }
  {
    // Pitch: tune +7 and octave +1 land on the expected frequency.
    Engine e; e.Init(kSr, 5);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; st.octave_index = 3;
    e.set_state(st);
    Controls c = Defaults();
    c.slider[0] = 0.0f;
    c.cv[0] = -2.0f / 8.0f + kC4;  // -2 V from C4 = C2, +1 octave = C3, +7 = G3
    c.pot[0] = 0.5f + 7.0f / 24.0f;
    Stereo s;
    Render(e, c, 1.0f, s, [](Controls&, float) {});
    const size_t a = s.mono.size() / 2, b = s.mono.size();
    const float hz = 195.9977f;
    const float on = ToneMag(s.mono, a, b, hz);
    const float off = ToneMag(s.mono, a, b, hz * std::exp2(0.5f / 12.0f));
    CHECK(on > 8.0f * off, "C2 + octave + tune 7 = G3 (%.1f Hz, peak/off %.0f)", hz, on / off);
  }
  {
    // Morph: the square has (almost) no even harmonics; level stays put.
    float even[2], rms[2];
    for (int w = 0; w < 2; ++w) {
      Engine e; e.Init(kSr, 11);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF;
      st.wave = w ? WAVE_SQUARE : WAVE_SAW;
      e.set_state(st);
      Controls c = Defaults();
      c.slider[0] = 0.0f;
      c.pot[3] = 0.0f;  // mix 0: the centre wave alone, for a clean spectrum
      c.cv[0] = -1.0f / 8.0f + kC4;
      Stereo s;
      Render(e, c, 1.0f, s, [](Controls&, float) {});
      const size_t a = s.mono.size() / 2, b = s.mono.size();
      const float f0 = 130.8128f;
      even[w] = ToneMag(s.mono, a, b, 2.0f * f0) / ToneMag(s.mono, a, b, 3.0f * f0);
      rms[w] = Rms(s.mono, a, b);
    }
    CHECK(even[0] > 0.5f && even[1] < 0.05f,
          "square button removes even harmonics (H2/H3 saw %.2f, square %.3f)", even[0], even[1]);
    CHECK(rms[1] / rms[0] > 0.7f && rms[1] / rms[0] < 1.4f,
          "saw and square play at a similar level (square/saw RMS %.2f)", rms[1] / rms[0]);
  }
  {
    // Wave button cycles saw+saw -> saw+square -> square+square; all three
    // play at a similar level with the full supersaw (mix up, detuned).
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    int seen[3];
    for (int k = 0; k < 3; ++k) {
      c.button_pressed[2] = true; e.Process(c, buf);
      c.button_pressed[2] = false; e.Process(c, buf);
      seen[k] = e.state().wave;
    }
    CHECK(seen[0] == WAVE_SAW_SQUARE && seen[1] == WAVE_SQUARE && seen[2] == WAVE_SAW,
          "wave button cycles saw+square, square+square, saw+saw (%d %d %d)",
          seen[0], seen[1], seen[2]);
    float rms[3], pos[3];
    for (int w = 0; w < 3; ++w) {
      Engine f; f.Init(kSr, 5);
      PersistentState st = f.state(); st.chorus_mode = CHORUS_OFF; st.wave = w;
      f.set_state(st);
      Controls d = Defaults();
      d.pot[3] = 1.0f;
      d.slider[0] = 0.5f;
      Stereo s;
      Render(f, d, 1.0f, s, [](Controls&, float) {});
      rms[w] = Rms(s.mono, s.mono.size() / 2, s.mono.size());
      pos[w] = f.wave_position();
    }
    CHECK(pos[0] == 0.0f && pos[1] == 1.0f && pos[2] == 2.0f,
          "wave positions 0, 1, 2 (%.2f %.2f %.2f)", pos[0], pos[1], pos[2]);
    CHECK(rms[1] / rms[0] > 0.7f && rms[1] / rms[0] < 1.4f &&
          rms[2] / rms[0] > 0.7f && rms[2] / rms[0] < 1.4f,
          "the three waves play at a similar level (x%.2f, x%.2f)",
          rms[1] / rms[0], rms[2] / rms[0]);
  }
  {
    // CV 6 adds to the volume slider: slider 0.3 + 4 V (0.5) sounds exactly
    // like slider 0.8, and with the slider down 8 V opens it fully (a VCA).
    Stereo a, b;
    for (int pass = 0; pass < 2; ++pass) {
      Engine e; e.Init(kSr, 21);
      Controls c = Defaults();
      c.slider[5] = pass ? 0.3f : 0.8f;
      c.cv[5] = pass ? 0.5f : 0.0f;
      Render(e, c, 0.3f, pass ? b : a, [](Controls&, float) {});
    }
    float diff = 0.0f;
    for (size_t i = 0; i < a.mono.size(); ++i) diff = std::max(diff, std::fabs(a.mono[i] - b.mono[i]));
    Stereo shut, open;
    for (int pass = 0; pass < 2; ++pass) {
      Engine e; e.Init(kSr, 21);
      Controls c = Defaults();
      c.slider[5] = 0.0f;
      c.cv[5] = pass ? 1.0f : 0.0f;
      Render(e, c, 0.3f, pass ? open : shut, [](Controls&, float) {});
    }
    CHECK(diff < 1e-5f && Rms(shut.mono, 2000, shut.mono.size()) == 0.0f &&
          Rms(open.mono, 2000, open.mono.size()) > 0.05f,
          "CV 6 is volume CV, adding to slider 6 (diff %.1e); slider down + 8 V = full", diff);
  }
  {
    // Envelope output (out 4) carries the envelope, 1.0 = 8 V.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.gate_patched[0] = true;
    c.slider[3] = 0.3f;
    float buf[kNumChannels][kBlockSize];
    float peak = 0.0f, end = 1.0f;
    for (int b = 0; b < 3000; ++b) {
      c.gate_high[0] = b < 1500;
      c.gate_rising[0] = b == 0;
      e.Process(c, buf);
      peak = std::max(peak, buf[3][kBlockSize - 1]);
      end = buf[3][kBlockSize - 1];
    }
    CHECK(peak > 0.99f && end < 0.01f, "envelope output peaks at 8 V and returns to 0 (%.2f V, %.3f V)",
          peak * 8.0f, end * 8.0f);
  }

  // ---------------------------------------------------------------- gates
  std::printf("\n== Gates 2, 4 and 6: accent, inversion, legato; knob 6 high-pass ==\n");
  {
    // Gates 2-6 alone don't play the voice: gate 1 unpatched = drone.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    for (int i = 1; i < 6; ++i) c.gate_patched[i] = true;
    for (int b = 0; b < 10; ++b) e.Process(c, buf);
    CHECK(e.envelope() == 1.0f, "only gate 1 plays notes; with it unpatched the voice drones");
  }
  {
    // Accent: gate 2 high at note-on makes that note louder; the next
    // unaccented note is back to normal.
    Engine e; e.Init(kSr, 3);
    e.set_drift(false);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
    Controls c = Defaults();
    c.gate_patched[0] = c.gate_patched[1] = true;
    c.pot[4] = 1.0f;  // full sustain
    c.pot[3] = 0.0f;  // centre saw only: no beating between the free-running saws
    float buf[kNumChannels][kBlockSize];
    float level[3];
    bool flags[3];
    for (int note = 0; note < 3; ++note) {
      c.gate_high[1] = note == 1;
      double sum = 0.0;
      for (int b = 0; b < 2000; ++b) {
        c.gate_high[0] = b < 1500;
        c.gate_rising[0] = b == 0;
        e.Process(c, buf);
        if (b == 10) flags[note] = e.accent();
        if (b >= 700 && b < 1400) for (size_t t = 0; t < kBlockSize; ++t) sum += buf[0][t] * buf[0][t];
      }
      level[note] = static_cast<float>(std::sqrt(sum));
    }
    CHECK(!flags[0] && flags[1] && !flags[2] && level[1] > 1.2f * level[0] &&
          std::fabs(level[2] / level[0] - 1.0f) < 0.1f,
          "accent on gate 2 lifts only its own note (x%.2f, then x%.2f)",
          level[1] / level[0], level[2] / level[0]);
  }
  {
    // Legato: with gate 6 high, a new note doesn't restart the attack and the
    // pitch glides; without it the pitch jumps.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.gate_patched[0] = c.gate_patched[5] = true;
    c.slider[3] = 0.4f;   // ~20 ms attack
    c.slider[4] = 0.5f;   // ~60 ms decay/release
    c.pot[4] = 0.6f;      // sustain
    c.cv[0] = 0.0f;
    float buf[kNumChannels][kBlockSize];
    c.gate_high[0] = true; c.gate_rising[0] = true; e.Process(c, buf);
    c.gate_rising[0] = false;
    for (int b = 0; b < 2000; ++b) e.Process(c, buf);  // in sustain
    const float before = e.envelope();
    c.gate_high[5] = true;
    c.cv[0] = 1.0f / 8.0f;  // +12 semitones
    c.gate_high[0] = false; e.Process(c, buf);
    c.gate_high[0] = true; c.gate_rising[0] = true; e.Process(c, buf);
    c.gate_rising[0] = false;
    const float right_after = e.pitch();
    // 5 ms later: a retrigger would be climbing towards 1 (20 ms attack); a
    // tie stays at the sustain level.
    for (int b = 0; b < 20; ++b) e.Process(c, buf);
    const float env_after = e.envelope();
    for (int b = 0; b < 2000; ++b) e.Process(c, buf);
    const float settled = e.pitch();
    c.gate_high[5] = false;
    c.cv[0] = 0.0f; e.Process(c, buf);
    CHECK(right_after > 0.05f && right_after < 6.0f && std::fabs(settled - 12.0f) < 0.05f &&
          std::fabs(env_after - before) < 0.02f && e.pitch() == 0.0f,
          "gate 6 legato: pitch glides (%.1f st after one block, %.2f settled), envelope "
          "not retriggered (%.2f -> %.2f), jumps when low (%.2f)", right_after, settled,
          before, env_after, e.pitch());
  }
  {
    // Gate 4: each trigger steps the voicing, wrapping after "open"; nothing
    // happens unpatched.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    int v[5];
    c.gate_patched[3] = true;
    for (int i = 0; i < 5; ++i) {
      c.gate_high[3] = c.gate_rising[3] = true; e.Process(c, buf);
      c.gate_high[3] = c.gate_rising[3] = false; e.Process(c, buf);
      v[i] = e.voicing();
    }
    c.gate_patched[3] = false; c.gate_rising[3] = true; e.Process(c, buf);
    CHECK(v[0] == 1 && v[1] == 2 && v[2] == 3 && v[3] == 0 && v[4] == 1 && e.voicing() == 1,
          "gate 4 inversion: triggers step the voicing %d %d %d %d %d; unpatched ignored",
          v[0], v[1], v[2], v[3], v[4]);
  }
  {
    // High-pass (knob 6): at zero it is bypassed (bit-identical); turned up
    // it cuts the fundamental and keeps the upper harmonics.
    float fund[3], high[3];
    std::vector<float> zero_out, bypass_out;
    const float pots[3] = { 0.0f, 0.6f, 1.0f };
    for (int k = 0; k < 3; ++k) {
      Engine e; e.Init(kSr, 12);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
      Controls c = Defaults();
      c.slider[0] = 0.0f;
      c.pot[3] = 0.0f;
      c.cv[0] = -1.0f / 8.0f + kC4;   // C3
      c.pot[5] = pots[k];
      Stereo s;
      Render(e, c, 0.6f, s, [](Controls&, float) {});
      const size_t a = s.mono.size() / 2, b = s.mono.size();
      fund[k] = ToneMag(s.mono, a, b, 130.8128f);
      high[k] = ToneMag(s.mono, a, b, 16.0f * 130.8128f);
      if (k == 0) zero_out = s.mono;
    }
    {
      Engine e; e.Init(kSr, 12);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
      Controls c = Defaults();
      c.slider[0] = 0.0f;
      c.pot[3] = 0.0f;
      c.cv[0] = -1.0f / 8.0f + kC4;
      c.pot[5] = 0.005f;  // below the "off" threshold
      Stereo s;
      Render(e, c, 0.6f, s, [](Controls&, float) {});
      bypass_out = s.mono;
    }
    CHECK(zero_out == bypass_out, "high-pass knob at zero is bypassed (identical output)");
    CHECK(fund[1] < 0.25f * fund[0] && high[1] > 0.8f * high[0] && fund[2] < 0.1f * fund[1],
          "knob 6 high-pass: fundamental x%.3f at ~320 Hz, x%.4f at 2 kHz; 16th harmonic x%.2f",
          fund[1] / fund[0], fund[2] / fund[0], high[1] / high[0]);
  }

  // ------------------------------------------------------------ scale mode
  std::printf("\n== Pump (gate 3), pitch hold (gate 5), detune drift ==\n");
  {
    // Pump: a trigger on gate 3 ducks the drone to 0 within a few ms, then
    // it swells back over 3/4 of the trigger spacing; the note itself is
    // not retriggered. First trigger: 0.5 s default period.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    for (int b = 0; b < 20; ++b) e.Process(c, buf);
    const float unpatched = e.pump();
    c.gate_patched[2] = true;
    auto kick = [&]() {
      c.gate_rising[2] = true; e.Process(c, buf);
      c.gate_rising[2] = false;
    };
    // Recovery time after a kick, in seconds; ducked/env out are minima.
    auto measure = [&](float* ducked, float* env_out) {
      *ducked = 1.0f; *env_out = 1.0f;
      int blocks = 1;
      for (int b = 0; b < 16; ++b, ++blocks) {  // ~4 ms
        e.Process(c, buf);
        *ducked = std::min(*ducked, e.pump());
        for (size_t t = 0; t < kBlockSize; ++t) *env_out = std::min(*env_out, buf[3][t]);
      }
      while (e.pump() < 1.0f && blocks < 40000) { e.Process(c, buf); ++blocks; }
      return blocks * kBlockSize / kSr;
    };
    float ducked, env_out, d2, o2;
    kick();
    const float first_s = measure(&ducked, &env_out);
    const float drone_env = e.envelope();
    // Kicks at 120 BPM (0.5 s) then 150 BPM (0.4 s): recovery follows.
    const int beat120 = static_cast<int>(0.5f * kSr / kBlockSize);
    const int beat150 = static_cast<int>(0.4f * kSr / kBlockSize);
    for (int b = 0; b < beat120 * 2; ++b) { if (b % beat120 == 0) kick(); else e.Process(c, buf); }
    kick();
    const float s120 = measure(&d2, &o2);
    for (int b = 0; b < beat150 * 2; ++b) { if (b % beat150 == 0) kick(); else e.Process(c, buf); }
    // Halfway through the recovery the S-curve is still well down.
    kick();
    for (int b = 0; b < beat150 * 3 / 8; ++b) e.Process(c, buf);
    const float mid = e.pump();
    const float s150 = measure(&d2, &o2) + beat150 * 3 / 8 * kBlockSize / kSr;
    CHECK(unpatched == 1.0f && ducked < 0.01f && env_out < 0.01f && drone_env == 1.0f &&
          std::fabs(first_s - 0.375f) < 0.02f && std::fabs(s120 - 0.375f) < 0.02f &&
          std::fabs(s150 - 0.30f) < 0.02f && mid > 0.3f && mid < 0.7f,
          "gate 3 pump ducks to %.3f (env out %.3f, drone kept); recovers in %.3f s "
          "(first), %.3f s at 120 BPM, %.3f s at 150 BPM (gain %.2f halfway)",
          ducked, env_out, first_s, s120, s150, mid);
  }
  {
    // Pitch hold: with gate 5 patched, V/oct only changes ~1 ms after a
    // trigger.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    c.gate_patched[4] = true;
    c.cv[0] = 0.0f; e.Process(c, buf);
    c.cv[0] = 1.0f / 8.0f;
    for (int b = 0; b < 20; ++b) e.Process(c, buf);
    const float held = e.pitch();
    c.gate_rising[4] = true; e.Process(c, buf);
    c.gate_rising[4] = false;
    const float at_edge = e.pitch();
    for (int b = 0; b < 5; ++b) e.Process(c, buf);
    const float sampled = e.pitch();
    c.gate_patched[4] = false; c.cv[0] = 2.0f / 8.0f; e.Process(c, buf);
    CHECK(held == 0.0f && at_edge == 0.0f && sampled == 12.0f && e.pitch() == 24.0f,
          "gate 5 holds V/oct (%.1f), samples it after a trigger (%.1f -> %.1f); unpatched follows (%.1f)",
          held, at_edge, sampled, e.pitch());
  }
  {
    // Drift scales each saw's detune offset, so it is tiny at the slider's
    // minimum (the JP curve leaves a little detune there) and clear above.
    float diff[2];
    for (int k = 0; k < 2; ++k) {
      Engine a; a.Init(kSr, 9);
      Engine b; b.Init(kSr, 9); b.set_drift(false);
      Controls c = Defaults();
      c.slider[0] = k ? 0.6f : 0.0f;
      float ba[kNumChannels][kBlockSize], bb[kNumChannels][kBlockSize];
      double d = 0.0;
      for (int n = 0; n < 8000; ++n) {
        a.Process(c, ba); b.Process(c, bb);
        for (size_t t = 0; t < kBlockSize; ++t) d += std::fabs(ba[0][t] - bb[0][t]);
      }
      diff[k] = static_cast<float>(d / (8000.0 * kBlockSize));
    }
    CHECK(diff[1] > 10.0f * diff[0] && diff[1] > 0.01f,
          "detune drift: tiny at minimum detune (%.4f), clear with detune (%.4f)", diff[0], diff[1]);
  }

  {
    // Free-running saws: a new note-on does not reset the counters. With
    // sustain at full the envelope stays at 1, so a retriggered voice must
    // match one that was never retriggered, sample for sample.
    Engine a; a.Init(kSr, 21);
    Engine b; b.Init(kSr, 21);
    Controls c = Defaults();
    c.gate_patched[0] = true;
    c.gate_high[0] = true;
    c.pot[4] = 1.0f;
    c.slider[3] = 0.0f;
    float ba[kNumChannels][kBlockSize], bb[kNumChannels][kBlockSize];
    float diff = 0.0f;
    for (int n = 0; n < 400; ++n) {
      c.gate_rising[0] = n == 0;
      b.Process(c, bb);
      c.gate_rising[0] = n == 0 || n == 200;  // a second note-on for a
      a.Process(c, ba);
      if (n > 200) for (size_t t = 0; t < kBlockSize; ++t) diff = std::max(diff, std::fabs(ba[0][t] - bb[0][t]));
    }
    CHECK(diff < 1e-6f, "note-on keeps the saw counters running (max difference %.2g)", diff);
  }

  std::printf("\n== Long presses: raw saws (button 3), reverb (button 6) ==\n");
  {
    // Holding a button for the long-press time toggles its hidden mode and
    // leaves the short-press setting alone.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    const int hold = static_cast<int>(1.0f * kSr / kBlockSize);
    auto long_press = [&](int b) {
      for (int n = 0; n < hold; ++n) { c.button_held[b] = true; e.Process(c, buf); }
      c.button_held[b] = false; e.Process(c, buf);
    };
    auto press_for = [&](int b, float seconds) {
      for (int n = 0; n < int(seconds * kSr / kBlockSize); ++n) { c.button_held[b] = true; e.Process(c, buf); }
      c.button_held[b] = false; e.Process(c, buf);
    };
    long_press(2);
    const bool raw = e.raw_saws();
    const int wave = e.state().wave;
    long_press(5);
    const int room = e.reverb();
    long_press(5);
    const int off1 = e.reverb();
    press_for(5, 2.0f);
    const int hall = e.reverb();
    const int chorus = e.state().chorus_mode;
    long_press(5);
    CHECK(raw && wave == WAVE_SAW && room == REVERB_ROOM && off1 == REVERB_OFF &&
          hall == REVERB_HALL && e.reverb() == REVERB_OFF && chorus == CHORUS_SLOW,
          "long press: button 3 raw saws (%d); button 6 reverb on (room), off, held longer hall, off; "
          "wave and chorus kept", raw);
  }
  {
    // Reverb: a short note leaves a tail that decays; the hall is longer,
    // and nothing overloads.
    float tail[3], late[3], peak[3];
    for (int mode = 0; mode < 3; ++mode) {
      static uint16_t memory[kReverbBufferSize];
      Engine e; e.Init(kSr, 4);
      e.set_reverb_buffer(memory);
      e.set_reverb(mode);
      Controls c = Defaults();
      c.gate_patched[0] = true;
      c.slider[4] = 0.1f;  // short release (JP ~12: tau ~11 ms)
      float buf[kNumChannels][kBlockSize];
      double t_sum = 0.0, l_sum = 0.0;
      peak[mode] = 0.0f;
      const int on = static_cast<int>(0.3f * kSr / kBlockSize);
      const int total = static_cast<int>(3.0f * kSr / kBlockSize);
      for (int b = 0; b < total; ++b) {
        c.gate_high[0] = b < on;
        c.gate_rising[0] = b == 0;
        e.Process(c, buf);
        for (size_t t = 0; t < kBlockSize; ++t) {
          const float x = buf[4][t];
          peak[mode] = std::max(peak[mode], std::fabs(x));
          const float sec = (b * kBlockSize + t) / kSr;
          if (sec > 0.6f && sec < 1.0f) t_sum += x * x;
          if (sec > 2.5f) l_sum += x * x;
        }
      }
      tail[mode] = static_cast<float>(std::sqrt(t_sum));
      late[mode] = static_cast<float>(std::sqrt(l_sum));
    }
    CHECK(tail[0] < 1e-3f && tail[1] > 0.3f && tail[2] > tail[1] &&
          late[2] < 0.5f * tail[2] && peak[2] <= 1.0f,
          "reverb tail after the note: off %.4f, room %.2f, hall %.2f; hall decays (%.2f late), peak %.2f",
          tail[0], tail[1], tail[2], late[2], peak[2]);
  }

  std::printf("\n== Shift layer: button + slider = CV amount ==\n");
  {
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    auto blocks = [&](float seconds) {
      for (int b = 0; b < int(seconds * kSr / kBlockSize); ++b) e.Process(c, buf);
    };
    c.slider[1] = 0.5f;  // cutoff
    blocks(0.05f);
    const int filter = e.state().filter_mode;
    // Hold button 2, pull slider 2 down to 30 %: cutoff CV amount ~0.29, no
    // filter toggle, no long press, cutoff itself unchanged.
    c.button_pressed[1] = c.button_held[1] = true; e.Process(c, buf);
    c.button_pressed[1] = false;
    for (int i = 0; i <= 20; ++i) { c.slider[1] = 0.5f - 0.01f * i; e.Process(c, buf); }
    const bool shifting = e.shift(1);
    blocks(1.2f);  // past the long-press time
    c.button_held[1] = false; e.Process(c, buf);
    const float amount = e.cv_amount(1);
    const bool no_toggle = e.state().filter_mode == filter && !e.shift(1);
    // Cutoff CV of +1 V now opens the filter only by ~0.3 V worth.
    CHECK(shifting && no_toggle && std::fabs(amount - (0.30f - 0.02f) / 0.95f) < 0.01f,
          "button 2 + slider 2 sets the cutoff CV amount (%.2f) without toggling the filter", amount);

    // Pickup: the cutoff stays at 0.5 until the slider comes back past it.
    // Compared with an untouched engine (both droning, same seed).
    float rbuf[kNumChannels][kBlockSize];
    float diff_frozen = 0.0f;
    Engine a; a.Init(kSr); Engine b; b.Init(kSr);
    Controls ca = Defaults(), cb = Defaults();
    ca.slider[1] = cb.slider[1] = 0.5f;
    for (int n = 0; n < 50; ++n) { a.Process(ca, buf); b.Process(cb, rbuf); }
    // a: shift slider 2 down to 0.2 and release; b: untouched at 0.5.
    ca.button_pressed[1] = ca.button_held[1] = true; a.Process(ca, buf); b.Process(cb, rbuf);
    ca.button_pressed[1] = false;
    for (int i = 0; i <= 30; ++i) { ca.slider[1] = 0.5f - 0.01f * i; a.Process(ca, buf); b.Process(cb, rbuf); }
    ca.button_held[1] = false;
    for (int n = 0; n < 400; ++n) {
      a.Process(ca, buf); b.Process(cb, rbuf);
      for (int t = 0; t < kBlockSize; ++t) diff_frozen = std::max(diff_frozen, std::fabs(buf[4][t] - rbuf[4][t]));
    }
    // Moving the slider up past 0.5 catches it: from then on it follows.
    ca.slider[1] = 0.45f; a.Process(ca, buf); b.Process(cb, rbuf);
    ca.slider[1] = 0.55f; cb.slider[1] = 0.55f;
    float diff_caught = 0.0f;
    for (int n = 0; n < 400; ++n) {
      a.Process(ca, buf); b.Process(cb, rbuf);
      if (n > 200) for (int t = 0; t < kBlockSize; ++t) diff_caught = std::max(diff_caught, std::fabs(buf[4][t] - rbuf[4][t]));
    }
    CHECK(diff_frozen < 1e-6f && diff_caught < 1e-6f,
          "slider pickup: cutoff holds its old value after the shift (diff %.2g) and follows once caught (diff %.2g)",
          diff_frozen, diff_caught);

    // A plain short press still toggles; a hold without moving the slider
    // is still a long press (button 1: scale mode).
    Engine f; f.Init(kSr);
    Controls d = Defaults();
    d.button_pressed[1] = d.button_held[1] = true; f.Process(d, buf);
    d.button_pressed[1] = d.button_held[1] = false; f.Process(d, buf);
    const bool toggled = f.state().filter_mode != filter;
    for (int n = 0; n < int(1.0f * kSr / kBlockSize); ++n) { d.button_held[0] = true; f.Process(d, buf); }
    d.button_held[0] = false; f.Process(d, buf);
    CHECK(toggled && f.scale_mode() && f.cv_amount(3) == 1.0f,
          "short press still toggles the filter; holding button 1 is still scale mode");
  }

  std::printf("\n== CPU economy (firmware overload guard) ==\n");
  {
    // Economy 1 and 2 drop saw pairs from chords but keep the loudness;
    // mono is untouched.
    float rms[3], mono[2];
    for (int level = 0; level < 3; ++level) {
      Engine e; e.Init(kSr, 9);
      PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
      e.set_economy(level);
      Controls c = Defaults();
      c.pot[2] = 1.5f / kNumChords;  // Major
      Stereo s;
      Render(e, c, 1.0f, s, [](Controls&, float) {});
      rms[level] = Rms(s.mono, s.mono.size() / 2, s.mono.size());
    }
    for (int level = 0; level < 2; ++level) {
      Engine e; e.Init(kSr, 9);
      e.set_economy(level * 2);
      Controls c = Defaults();
      Stereo s;
      Render(e, c, 0.5f, s, [](Controls&, float) {});
      mono[level] = Rms(s.mono, s.mono.size() / 2, s.mono.size());
    }
    const float db1 = 20.0f * std::log10(rms[1] / rms[0]);
    const float db2 = 20.0f * std::log10(rms[2] / rms[0]);
    CHECK(std::fabs(db1) < 1.5f && std::fabs(db2) < 1.5f && mono[0] == mono[1],
          "economy keeps chord level (%+.2f dB, %+.2f dB) and leaves mono identical", db1, db2);
  }

  {
    // Slow hands: hold button 2 for 1.5 s before moving the slider. The CV
    // amount is still set; a 1.5 s hold without the slider still toggles
    // the filter on release.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    c.slider[1] = 0.5f;
    for (int b = 0; b < 50; ++b) e.Process(c, buf);
    c.button_pressed[1] = c.button_held[1] = true; e.Process(c, buf);
    c.button_pressed[1] = false;
    for (int b = 0; b < int(1.5f * kSr / kBlockSize); ++b) e.Process(c, buf);
    for (int i = 0; i <= 30; ++i) { c.slider[1] = 0.5f - 0.01f * i; e.Process(c, buf); }
    c.button_held[1] = false; e.Process(c, buf);
    const float amount = e.cv_amount(1);
    const int filter = e.state().filter_mode;
    c.button_pressed[1] = c.button_held[1] = true; e.Process(c, buf);
    c.button_pressed[1] = false;
    for (int b = 0; b < int(1.5f * kSr / kBlockSize); ++b) e.Process(c, buf);
    c.button_held[1] = false; e.Process(c, buf);
    CHECK(amount < 0.25f && e.state().filter_mode != filter,
          "slow hold on button 2: CV amount set after 1.5 s (%.2f); a long plain hold still toggles", amount);
  }

  std::printf("\n== Mono output, LED 4 patterns, CV amount blip ==\n");
  {
    // Output 1 = left with the chorus on (the JP chorus cancels in L + R),
    // the L/R average with it off.
    float buf[kNumChannels][kBlockSize];
    bool left_ok = true, avg_ok = true;
    for (int chorus = 0; chorus < 2; ++chorus) {
      Engine e; e.Init(kSr, 5);
      PersistentState st = e.state(); st.chorus_mode = chorus ? CHORUS_MID : CHORUS_OFF; e.set_state(st);
      Controls c = Defaults();
      for (int b = 0; b < 400; ++b) {
        e.Process(c, buf);
        for (int t = 0; t < kBlockSize; ++t) {
          if (chorus) left_ok = left_ok && buf[0][t] == buf[4][t];
          else avg_ok = avg_ok && std::fabs(buf[0][t] - 0.5f * (buf[4][t] + buf[5][t])) < 1e-7f;
        }
      }
    }
    CHECK(left_ok && avg_ok, "output 1 carries the left channel with the chorus on, L+R average off");
  }
  {
    // LED 4: Major steady green; 5th alternates green / yellow; scale mode
    // adds a green-yellow-red sweep every 2 s.
    float buf[kNumChannels][kBlockSize];
    auto colours = [&](Engine& e, Controls& c, float seconds) {
      int seen = 0;
      for (int b = 0; b < int(seconds * kSr / kBlockSize); ++b) {
        e.Process(c, buf);
        seen |= 1 << e.button_led(3);
      }
      return seen;
    };
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    c.pot[2] = 1.5f / kNumChords;
    const int major = colours(e, c, 2.0f);
    c.pot[2] = 4.5f / kNumChords;
    const int fifth = colours(e, c, 2.0f);
    c.pot[2] = 1.5f / kNumChords;
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) { c.button_held[0] = true; e.Process(c, buf); }
    c.button_held[0] = false;
    colours(e, c, 1.2f);  // past the toggle flicker
    const int scale = colours(e, c, 2.1f);
    CHECK(major == (1 << LED_GREEN) && fifth == ((1 << LED_GREEN) | (1 << LED_YELLOW)) &&
          scale == ((1 << LED_GREEN) | (1 << LED_YELLOW) | (1 << LED_RED)),
          "LED 4: Major steady (%x), 5th green/yellow (%x), scale mode sweeps (%x)",
          major, fifth, scale);
  }
  {
    // A CV amount below full makes its slider LED blip every 2 s.
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    int on_full = 0, on_cut = 0;
    for (int b = 0; b < int(2.1f * kSr / kBlockSize); ++b) { e.Process(c, buf); on_full += e.slider_led(1); }
    e.set_cv_amount(1, 0.5f);
    for (int b = 0; b < int(2.1f * kSr / kBlockSize); ++b) { e.Process(c, buf); on_cut += e.slider_led(1); }
    CHECK(on_full == 0 && on_cut > 0 && on_cut < int(0.2f * kSr / kBlockSize),
          "cutoff CV at half: slider LED 2 blips (%d blocks lit in 2 s)", on_cut);
  }

  std::printf("\n== Scale mode (long press button 1) ==\n");
  {
    Engine e; e.Init(kSr);
    Controls c = Defaults();
    float buf[kNumChannels][kBlockSize];
    // Long press toggles scale mode and does not step the octave.
    c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
    c.button_pressed[0] = false;
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
    c.button_held[0] = false; e.Process(c, buf);
    const bool on = e.scale_mode();
    const int octave_after_long = e.octave();
    // Short press still steps the octave; a long hold on button 4 (no
    // long-press function) is just a press: it steps the voicing.
    c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
    c.button_pressed[0] = c.button_held[0] = false; e.Process(c, buf);
    const int octave_after_tap = e.octave();
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) { c.button_held[3] = true; e.Process(c, buf); }
    c.button_held[3] = false; e.Process(c, buf);
    CHECK(on && octave_after_long == 0 && octave_after_tap == 1 && e.scale_mode() &&
          e.voicing() == 1,
          "button 1: long press toggles scale mode, short press steps the octave; a long hold on 4 steps the voicing");
    for (int i = 0; i < 4; ++i) {  // tap round to octave 0 for the tests below
      c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
      c.button_pressed[0] = c.button_held[0] = false; e.Process(c, buf);
    }

    // LED 1 confirms each toggle: flickers for a second when scale mode
    // turns on, dark for a second when it turns off.
    {
      Engine f; f.Init(kSr);
      Controls d = Defaults();
      d.pot[2] = 4.5f / kNumChords;  // 5th
      const int hold = int(0.9f * kSr / kBlockSize);
      auto toggle_and_watch = [&](int* lit, int* dark) {
        for (int n = 0; n < hold; ++n) { d.button_held[0] = true; f.Process(d, buf); }
        d.button_held[0] = false;
        *lit = *dark = 0;
        for (int n = 0; n < int(0.8f * kSr / kBlockSize); ++n) {
          f.Process(d, buf);
          (f.button_led(0) == LED_OFF ? *dark : *lit) += 1;
        }
      };
      int on_lit, on_dark, off_lit, off_dark;
      toggle_and_watch(&on_lit, &on_dark);
      const bool now_on = f.scale_mode();
      toggle_and_watch(&off_lit, &off_dark);
      CHECK(now_on && !f.scale_mode() && on_lit > 0 && on_dark > 0 && off_lit == 0,
            "toggle feedback on LED 1: on = flicker (%d lit / %d dark), off = dark (%d lit)",
            on_lit, on_dark, off_lit);
    }

    // C minor (chord knob on Minor, C playing when scale mode goes on):
    // every scale degree gets its diatonic triad, and the pitch follows the
    // input note.
    e.Init(kSr);
    c = Defaults();
    c.pot[2] = 2.5f / kNumChords;  // Minor
    c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
    c.button_pressed[0] = false;
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
    c.button_held[0] = false; e.Process(c, buf);
    const int notes[7] = { 0, 2, 3, 5, 7, 8, 10 };
    const ChordQuality expect[7] = { QUALITY_MINOR, QUALITY_DIMINISHED, QUALITY_MAJOR,
        QUALITY_MINOR, QUALITY_MINOR, QUALITY_MAJOR, QUALITY_MAJOR };
    bool ok = e.scale() == 1;
    for (int i = 0; i < 7; ++i) {
      c.cv[0] = notes[i] / 96.0f; e.Process(c, buf);
      ok = ok && e.quality() == expect[i] && std::fabs(e.pitch() - notes[i]) < 1e-4f;
    }
    CHECK(ok, "C minor: i ii° III iv v VI VII on C D Eb F G Ab Bb, pitch follows the input");

    // Off-scale notes snap down: C# plays C minor on C, E plays Eb major.
    c.cv[0] = 1.0f / 96.0f; e.Process(c, buf);
    const float snap1 = e.pitch(); const ChordQuality q1 = e.quality();
    c.cv[0] = 4.0f / 96.0f; e.Process(c, buf);
    CHECK(snap1 == 0.0f && q1 == QUALITY_MINOR && e.pitch() == 3.0f && e.quality() == QUALITY_MAJOR,
          "off-scale notes snap down (C# -> Cm, E -> Eb)");

    // The key is the note playing when scale mode goes on: leave it, drone
    // on A, switch it on again -> A minor. The v chord (E) is minor;
    // switching the chord knob to Diminished (harmonic minor) makes it E major.
    auto hold4 = [&]() {
      for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) { c.button_held[0] = true; e.Process(c, buf); }
      c.button_held[0] = false; e.Process(c, buf);
    };
    hold4();
    const bool left = !e.scale_mode();
    c.cv[0] = 9.0f / 96.0f;  // A
    hold4();
    const int key_a = e.key();
    c.cv[0] = 4.0f / 96.0f; e.Process(c, buf);
    const ChordQuality natural_v = e.quality();
    const float e_pitch = e.pitch();
    c.pot[2] = 3.5f / kNumChords; e.Process(c, buf);
    CHECK(left && key_a == 9 && natural_v == QUALITY_MINOR && e_pitch == 4.0f &&
          e.quality() == QUALITY_MAJOR,
          "key = note playing when switched on (A, key %d): E is v (minor), harmonic minor makes it V (major)",
          key_a);

    // Chord settings without a scale (5th) keep their shape and quantize the
    // root to the last key (A harmonic minor): C# -> C.
    c.pot[2] = 4.5f / kNumChords; c.cv[0] = 1.0f / 96.0f; e.Process(c, buf);
    CHECK(e.scale() == 2 && !e.scale_triads() && std::fabs(e.pitch()) < 1e-4f,
          "5th quantizes its root to the last key (pitch %.2f)", e.pitch());

    // The tune knob transposes by scale degrees and leaves the key alone:
    // in A minor, C# snaps to C (III) and +2 degrees makes it E minor (v);
    // +7 degrees is the same chord an octave up, -1 is B (ii°).
    c.pot[2] = 2.5f / kNumChords;
    c.pot[0] = 0.5f + 2.0f / 24.0f; c.cv[0] = 1.0f / 96.0f; e.Process(c, buf);
    const float up2 = e.pitch(); const ChordQuality q2 = e.quality();
    for (int b = 0; b < int(0.3f * kSr / kBlockSize); ++b) e.Process(c, buf);
    const uint8_t led_off_tonic = e.button_led(0);
    c.pot[0] = 0.5f + 7.0f / 24.0f; e.Process(c, buf);
    const float up7 = e.pitch();
    const uint8_t led_tonic = e.button_led(0);
    c.pot[0] = 0.5f - 1.0f / 24.0f; e.Process(c, buf);
    const float down1 = e.pitch(); const ChordQuality qd = e.quality();
    CHECK(e.key() == 9 && up2 == 4.0f && q2 == QUALITY_MINOR && up7 == 12.0f &&
          down1 == -1.0f && qd == QUALITY_DIMINISHED &&
          led_off_tonic == LED_RED && led_tonic == LED_GREEN,
          "tune knob = diatonic transpose in A minor: C +2 = Em (%.0f), +7 = C an octave up (%.0f), "
          "-1 = B dim (%.0f); key stays A; LED 1 green on the tonic degree",
          up2, up7, down1);

    // Mono (default chord): scale mode still quantizes, to the major scale
    // until a key is chosen, on the note playing (C). C# -> C, F# -> F, Bb -> A.
    e.Init(kSr);
    c = Defaults();
    c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
    c.button_pressed[0] = false;
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
    c.button_held[0] = false; e.Process(c, buf);
    float mono[3];
    const int in[3] = { 1, 6, 10 };
    for (int i = 0; i < 3; ++i) { c.cv[0] = in[i] / 96.0f; e.Process(c, buf); mono[i] = e.pitch(); }
    for (int b = 0; b < int(0.5f * kSr / kBlockSize); ++b) e.Process(c, buf);
    CHECK(e.scale_mode() && e.scale() == 0 && mono[0] == 0.0f && mono[1] == 5.0f && mono[2] == 9.0f &&
          e.button_led(3) == LED_GREEN,
          "mono quantizes to C major (C# %.0f, F# %.0f, Bb %.0f) and the LED shows it (%d)",
          mono[0], mono[1], mono[2], e.button_led(3));
  }
  {
    // What it sounds like: D in C minor is the diminished degree: D, F and
    // D an octave up (no Ab, whose tritone beats harshly).
    Engine e; e.Init(kSr, 41);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_OFF; e.set_state(st);
    Controls c = Defaults();
    c.slider[0] = 0.0f;
    c.pot[3] = 0.0f;
    c.pot[2] = 2.5f / kNumChords;  // Minor, C playing: C minor
    float buf[kNumChannels][kBlockSize];
    c.button_pressed[0] = c.button_held[0] = true; e.Process(c, buf);
    c.button_pressed[0] = false;
    for (int b = 0; b < int(1.0f * kSr / kBlockSize); ++b) e.Process(c, buf);
    c.button_held[0] = false;
    c.cv[0] = (2.0f - 12.0f) / 96.0f + kC4;  // D3
    Stereo s;
    Render(e, c, 1.0f, s, [](Controls&, float) {});
    const size_t a = s.mono.size() / 2, b = s.mono.size();
    const float d3 = 146.8324f, f3 = 174.6141f, ab3 = 207.6523f, a3 = 220.0f;
    const float on_ab = ToneMag(s.mono, a, b, ab3), on_a = ToneMag(s.mono, a, b, a3);
    const float on_g = ToneMag(s.mono, a, b, 195.9977f);
    CHECK(ToneMag(s.mono, a, b, d3) > 0.0f && ToneMag(s.mono, a, b, f3) > 4.0f * ToneMag(s.mono, a, b, f3 * 1.0293f) &&
          on_ab < 2.0f * on_a && on_ab < 0.25f * on_g + 0.25f * ToneMag(s.mono, a, b, f3),
          "D in C minor sounds D-F-D, no Ab (Ab/A = %.1f)", on_ab / on_a);
  }

  // -------------------------------------------------------------- stress
  std::printf("\n== Stress (random controls, extreme resonance, both filters) ==\n");
  {
    Engine e; e.Init(kSr, 7);
    Controls c = Defaults();
    c.gate_patched[0] = true;
    Stereo s;
    uint32_t rng = 42;
    auto rnd = [&]() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0f; };
    float buf[kNumChannels][kBlockSize];
    bool finite = true;
    float peak = 0.0f;
    for (int b = 0; b < 40000; ++b) {
      if (b % 300 == 0) {
        for (int i = 0; i < 6; ++i) { c.pot[i] = rnd(); c.slider[i] = rnd(); c.cv[i] = rnd() * 2.0f - 1.0f; }
        c.slider[2] = 1.0f;  // max resonance
        c.cv[2] = 1.0f;
        for (int i = 1; i < 6; ++i) c.button_pressed[i] = rnd() < 0.4f;
      } else {
        for (int i = 0; i < 6; ++i) c.button_pressed[i] = false;
      }
      c.gate_high[0] = (b / 500) % 2 == 0;
      c.gate_rising[0] = b % 1000 == 0;
      e.Process(c, buf);
      for (size_t ch = 0; ch < kNumChannels; ++ch)
        for (size_t t = 0; t < kBlockSize; ++t) {
          finite = finite && std::isfinite(buf[ch][t]);
          peak = std::max(peak, std::fabs(buf[ch][t]));
        }
    }
    CHECK(finite, "no NaN/inf over %d random blocks", 40000);
    CHECK(peak <= 1.0f, "output stays within the Stages DAC range (peak %.3f = %.2f V)", peak, peak * 8.0f);
  }

  // ---------------------------------------------------------------- level
  {
    Engine e; e.Init(kSr, 5);
    Controls c = Defaults();
    c.slider[5] = 1.0f;
    c.slider[1] = 0.75f;
    Stereo s;
    Render(e, c, 1.0f, s, [](Controls&, float) {});
    const float rms = Rms(s.mono, 5000, s.mono.size());
    std::printf("\n");
    CHECK(Finite(s.mono) && Peak(s.mono) * 8.0f < 8.1f,
          "full volume mono: %.2f V RMS, %.2f V peak", rms * 8.0f, Peak(s.mono) * 8.0f);
  }

  // ------------------------------------------------------------------ CPU
  std::printf("\n== CPU (this machine, worst case: 3-note chord, 24 dB, chorus Mid) ==\n");
  for (int pass = 0; pass < 2; ++pass) {
    Engine e; e.Init(kSr);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_MID; e.set_state(st);
    Controls c0 = Defaults();
    c0.cv[2] = pass ? 2.5f / 8.0f : 0.0f;  // half-way morph = worst case
    Controls c = c0;
    c.pot[2] = 1.5f / kNumChords;
    float buf[kNumChannels][kBlockSize];
    const int blocks = 400000;
    auto t0 = std::chrono::high_resolution_clock::now();
    for (int b = 0; b < blocks; ++b) { c.slider[1] = 0.5f + 0.3f * ((b & 1023) / 1024.0f); e.Process(c, buf); }
    auto t1 = std::chrono::high_resolution_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() /
        (static_cast<double>(blocks) * kBlockSize);
    std::printf("info: %s %.1f ns per sample here = %.2f%% of one core at 31.25 kHz\n",
                pass ? "morphing:" : "saw:     ", ns, ns * kSr / 1e7);
  }

  // --------------------------------------------------------------- demo
  {
    Engine e; e.Init(kSr, 2026);
    PersistentState st = e.state(); st.chorus_mode = CHORUS_SLOW; e.set_state(st);
    Controls c = Defaults();
    c.gate_patched[0] = true;
    c.pot[1] = 0.72f;  // env amount (+0.44)
    c.pot[4] = 0.55f;  // sustain
    c.slider[0] = 0.62f;
    c.slider[1] = 0.45f;
    c.slider[2] = 0.35f;
    c.slider[3] = 0.05f;
    c.slider[4] = 0.55f;
    c.slider[5] = 0.85f;
    // Progression: Am F C G, then cycle through every chord type on C.
    struct Step { float semis; int chord; };
    const Step prog[] = {
      {-3, 2}, {-7, 1}, {0, 1}, {-5, 1},
      {-12, 0}, {-12, 1}, {-12, 2}, {-12, 3}, {-12, 4}, {-12, 5}, {-12, 6},
    };
    const int steps = sizeof(prog) / sizeof(prog[0]);
    const float step_len = 1.6f;
    Stereo s;
    Render(e, c, steps * step_len + 1.5f, s, [&](Controls& cc, float t) {
      const int i = static_cast<int>(t / step_len);
      const float in_step = std::fmod(t, step_len);
      if (i < steps) {
        cc.cv[0] = prog[i].semis / 96.0f;
        cc.pot[2] = (prog[i].chord + 0.5f) / kNumChords;
        cc.gate_high[0] = in_step < step_len * 0.7f;
        if (i == 4) { PersistentState ss = e.state(); ss.chorus_mode = CHORUS_MID; e.set_state(ss); }
      } else {
        cc.gate_high[0] = false;
      }
    });
    WriteWav(dir + "/superstage_demo.wav", s, kSr);
    std::printf("\nwrote %s/superstage_demo.wav (%.1f s)\n", dir.c_str(), s.l.size() / kSr);
  }

  std::printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED", failures,
              failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}
