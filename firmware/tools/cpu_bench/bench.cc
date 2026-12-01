// Bare-metal build of the Superstage engine for instruction counting in an
// emulator (see cpu_bench.py). Same compiler flags as the Stages firmware.
// Build from the eurorack/ folder (TC = the toolchain's bin/ directory):
//   $TC/arm-none-eabi-g++ -std=gnu++11 -g -O2 -Wall -Werror -fasm -finline
//     -finline-functions-called-once -fdata-sections -ffunction-sections
//     -fshort-enums -fno-move-loop-invariants -fno-unwind-tables
//     -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16
//     -funroll-loops --specs=nano.specs --specs=nosys.specs -fno-exceptions
//     -fno-rtti -I. -nostartfiles -T $B/bench.ld -Wl,--gc-sections
//     -Wl,-u,bench_init -Wl,-u,bench_block $B/bench.cc -o $B/bench.elf -lm
// where B = ../superstage/firmware/tools/cpu_bench.
#include "stages/superstage_engine.h"

using namespace superstage;

Engine engine;
uint16_t reverb_memory[kReverbBufferSize];
Controls controls;
float out[kNumChannels][kBlockSize];

extern "C" {

int* __errno() { static int e; return &e; }

// chord: low byte = chord index, bits 8+ = octave above C4 for the root.
// chorus: bits 0-1 chorus mode, bits 4-5 reverb mode. filter: bit 0 slope,
// bit 4 raw saws.
void bench_init(int chord, int morph, int chorus, int filter) {
  const int reverb = (chorus >> 4) & 3;
  const bool raw = filter & 0x10;
  chorus &= 3;
  filter &= 1;
  const int octave = chord >> 8;
  chord &= 0xff;
  engine.Init(31250.0f);
  // morph: 0-2 = wave (saw+saw, saw+square, square+square)
  // holding both groups part-way (position 1.5, the most expensive).
  PersistentState s = { kCentreOctave, uint8_t(filter), uint8_t(chorus),
                        uint8_t(morph < 3 ? morph : WAVE_SAW) };
  engine.set_state(s);
  engine.set_reverb_buffer(reverb_memory);
  engine.set_reverb(reverb);
  engine.set_raw_saws(raw);
  for (size_t i = 0; i < kNumChannels; ++i) {
    controls.pot[i] = 0.5f;
    controls.slider[i] = 0.5f;
    controls.cv[i] = i == 0 ? float(octave + 2) / 8.0f : 0.0f;  // 0 V = C2
    controls.gate_patched[i] = controls.gate_high[i] = false;
    controls.gate_rising[i] = controls.button_pressed[i] = false;
  }
  controls.pot[2] = (chord + 0.5f) / kNumChords;
  controls.pot[3] = 0.8f;  // mix
  controls.slider[2] = 0.8f;  // resonance
  controls.slider[5] = 1.0f;  // volume
}

void bench_block(int n) {
  // Move the cutoff so the per-block filter maths really runs.
  controls.slider[1] = 0.3f + 0.4f * float(n & 63) / 64.0f;
  engine.Process(controls, out);
}

void _start() { while (1) { } }

}
