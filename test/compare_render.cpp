// Renders Superstage for comparison with the real JP-8000 (JE8086 tools).
//   g++ -std=c++11 -O2 -Isrc test/compare_render.cpp -o compare_render
//   ./compare_render DETUNE MIX RAW SECONDS OUT.f32 [CUTOFF RESO ENVAMT DECAY]
// DETUNE and MIX are JP knob values 0..127. Plays C3 (gate held, sustain
// full, chorus and drift off) and writes mono float32 at 31.25 kHz.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "dsp/superstage_engine.h"

using namespace superstage;

int main(int argc, char** argv) {
  if (argc < 6) {
    std::fprintf(stderr, "compare_render DETUNE MIX RAW SECONDS OUT.f32 [CUTOFF RESO ENVAMT DECAY]\n");
    return 1;
  }
  const float detune = std::atof(argv[1]) / 127.0f;
  const float mix = std::atof(argv[2]) / 127.0f;
  const bool raw = std::atoi(argv[3]) != 0;
  const float seconds = std::atof(argv[4]);
  const float sr = 31250.0f;

  Engine e;
  e.Init(sr, std::getenv("SS_SEED") ? std::atoi(std::getenv("SS_SEED")) : 1);
  e.set_drift(false);
  e.set_raw_saws(raw);
  PersistentState st = e.state();
  // SS_CHORUS: 0 off, 1 Slow, 2 Mid, 3 Fast, 4 Clear
  st.chorus_mode = std::getenv("SS_CHORUS") ? std::atoi(std::getenv("SS_CHORUS")) : CHORUS_OFF;
  if (std::getenv("SS_12DB")) st.filter_mode = FILTER_12DB;
  e.set_state(st);

  Controls c;
  std::memset(&c, 0, sizeof(c));
  c.pot[0] = 0.5f;                     // tune: centre
  c.pot[1] = argc > 8 ? std::atof(argv[8]) : 0.5f;  // env amount (0.5 = none)
  c.pot[2] = 0.5f / kNumChords;        // mono
  c.pot[3] = mix;
  c.pot[4] = std::getenv("SS_SUSTAIN") ? std::atof(std::getenv("SS_SUSTAIN")) : 1.0f;  // sustain
  c.slider[0] = detune;
  c.slider[1] = argc > 6 ? std::atof(argv[6]) : 1.0f;  // cutoff
  c.slider[2] = argc > 7 ? std::atof(argv[7]) : 0.0f;  // resonance
  c.slider[3] = 0.0f;                  // attack
  c.slider[4] = argc > 9 ? std::atof(argv[9]) : 0.3f; // decay/release
  c.slider[5] = std::getenv("SS_VOLUME") ? std::atof(std::getenv("SS_VOLUME")) : 0.8f;  // volume
  c.cv[0] = std::getenv("SS_CV") ? std::atof(std::getenv("SS_CV")) : 1.0f / 8.0f;  // +1 V: C3 (0 V = C2)
  c.gate_patched[0] = true;

  FILE* f = std::fopen(argv[5], "wb");
  if (!f) return 1;
  float buf[kNumChannels][kBlockSize];
  const size_t blocks = static_cast<size_t>(seconds * sr / kBlockSize);
  // SS_PREROLL: seconds with the gate low first (the counters keep running,
  // like the JP's idle time before a note); not written to the output.
  const size_t pre = std::getenv("SS_PREROLL")
      ? static_cast<size_t>(std::atof(std::getenv("SS_PREROLL")) * sr / kBlockSize) : 0;
  for (size_t b = 0; b < pre; ++b) {
    c.gate_high[0] = false;
    c.gate_rising[0] = false;
    e.Process(c, buf);
  }
  for (size_t b = 0; b < blocks; ++b) {
    c.gate_high[0] = true;
    c.gate_rising[0] = b == 0;
    e.Process(c, buf);
    if (std::getenv("SS_STEREO")) {
      // interleaved left / right
      for (size_t i = 0; i < kBlockSize; ++i) {
        std::fwrite(&buf[4][i], sizeof(float), 1, f);
        std::fwrite(&buf[5][i], sizeof(float), 1, f);
      }
    } else {
      // SS_CHANNEL: which output to write (default 4, left audio; 3 = envelope)
      const int ch = std::getenv("SS_CHANNEL") ? std::atoi(std::getenv("SS_CHANNEL")) : 4;
      std::fwrite(buf[ch], sizeof(float), kBlockSize, f);
    }
  }
  std::fclose(f);
  return 0;
}
