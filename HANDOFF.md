# Prompt for Claude Code — Superstage

I'm building **Superstage**, an alternative firmware voice for Mutable Instruments **Stages**. It is a JP-8000-style supersaw with a chord knob, a filter, an ADSR envelope, sidechain ducking and a stereo chorus. I want to test it first as a **VCV Rack plugin** that copies the Stages panel and I/O, and only after that port it to the real module. Work in this folder, `superstage/`.

## What already exists (keep it; it compiles and its tests pass)

- `src/dsp/superstage_engine.h` is the whole DSP engine. It is header-only C++11 with no heap use and no Rack or stmlib dependencies, so the same file can go into the Stages firmware. Its I/O mirrors the Stages firmware:
  - 6 channels, rendered in blocks of 8 samples at 31.25 kHz.
  - CV arrives in ADC units, where 1.0 = 8 V.
  - Outputs are in DAC units, where 1.0 = 8 V.
  - The API is `Engine::Init(sr, seed)` and `Process(const Controls&, float out[6][8])`, plus LED getters and a `PersistentState` with octave, filter mode and chorus mode.
- `src/Superstage.cpp` is the Rack module (14 HP). It emulates the Stages front end:
  - The one-pole smoothing coefficients are copied from `stages/cv_reader.cc`.
  - Controls are read once per 8-sample block.
  - The engine runs at 31.25 kHz and is linearly resampled to Rack's rate. A menu toggle switches it to native rate.
  - LEDs are tri-colour (green, red, yellow) and the sliders have LEDs.
  - Labels are drawn with NanoVG, plus a status line that exists only in the sandbox.
  - There are menu items for raw (aliasing) saws, octave, filter slope and chorus mode.
- `src/plugin.cpp`, `src/plugin.hpp`, `plugin.json`, `Makefile`, `res/Superstage.svg` (the panel).
- `test/render_test.cpp` is an offline test harness.
  - Build and run it with `g++ -std=c++11 -O2 -Isrc test/render_test.cpp -o render_test && ./render_test .`
  - It checks chord intervals with Goertzel analysis, chord-pot hysteresis, attack timing, release, drone mode, sidechain ducking, stereo width, a stress run with random controls at maximum resonance (no NaN, stays within the DAC range), and output level. It also writes `superstage_demo.wav`. All checks currently pass.

## Control map (as I specified it)

| Column | Slider (+CV unless noted) | Top knob | CV / "time-level" input | Button | Output |
|---|---|---|---|---|---|
| 1 | Detune (JP curve) | Stereo spread | **V/oct** (does not add to the slider) | Octave 0/−1/−2/+1 | **Mono mult (L+R)** |
| 2 | Filter cutoff | Filter env amount | adds to slider | 24/12 dB | – |
| 3 | Resonance | **Chord** (Mono, Maj, Min, Dim, 5th, m2+tritone cluster, chromatic cluster) | adds to slider | (LED shows chord) | – |
| 4 | Attack | Attack curve lin→exp | adds to slider | – | – |
| 5 | Decay/Release | Sustain | adds to slider | – | **Left** |
| 6 | Volume | Sidechain depth | **Sidechain** input (envelope follower ducks output; does not add to the slider) | Chorus off/I/II | **Right** |

Gates: any patched gate input fires the envelope and randomises the saw phases (the JP note-on behaviour). If no gate is patched, the voice drones with the envelope held at 1, following the convention of Stages' Ouroboros mode. 0 V = C4.

## DSP sources (do not use Roland ROM code)

- **Detune table** `{0, 128, -128, 816, -824, 1408, -1440}`: reverse-engineered from the JP-8000 DSP (Giulioz, 39C3). Taken via ÜBERSAW, MIT licence, github.com/house-of-houses/ubersaw.
- **Detune knob curve**: Adam Szabo's 11th-order polynomial from his thesis "How to Emulate the Super Saw". The widest saw sits at about ±11%.
- **Oscillators and mixing**: the centre saw plays at full level and the side saws at a fixed 0.8. Saws are PolyBLEP by default because Stages runs at 31.25 kHz rather than the JP's 88.2 kHz. A pitch-tracked one-pole HPF sits at the root.
- **Filters**: a TPT 4-pole ladder for 24 dB and a TPT SVF for 12 dB.
- **Chorus**: a JP-*style* approximation, not a measured emulation. It has one modulated tap per side, triangle LFOs in anti-phase, and 16-bit delay storage.
- **Stages facts**: from github.com/pichenettes/eurorack, `stages/`. These are `kSampleRate = 31250`, `kBlockSize = 8`, DAC default scale −32263 with offset 32768, and `ProcessOuroboros` as the model for an audio-rate mode.

## Measured so far

- About 70 ns per sample on an x86 desktop.
- My rough estimate is that a 3-note chord (21 saws) needs about 25–40% of Stages' 72 MHz Cortex-M4. This is an estimate only and must be measured on the hardware.
- Engine RAM is about 2.5 KB with the hardware chorus buffer (512); the Rack build uses 2048.
- Full-volume output is about 1.5 V RMS and ±5 V peak.

## Tasks for you, in order

1. **Build against the real Rack SDK.** Set `RACK_DIR=<sdk> make install`. My compile check used stub GL and jansson headers, so fix anything the real SDK flags. Load the module in Rack and check the panel visually: labels must not collide with widgets, and the LEDs must show the right colours.
2. **Write `README.md`**: the control map, LED meanings, build steps and credits. Add `LICENSE` (MIT) that credits ÜBERSAW and Szabo.
3. **Listen to it and tune.** Check `kSideLevel`, `kOutputGain`, the chorus rates and depths, and the resonance ceiling.
4. **Port to Stages firmware** in a fork of `pichenettes/eurorack`:
   - Add `ProcessSupersaw` to `stages/stages.cc`, using `superstage_engine.h` unchanged.
   - Read CV and slider *separately* for columns 1 and 6. The other columns use the summed `cv_slider`.
   - Choose a safe way to enter the mode, such as a button combination at boot, saved in settings.
   - Map the LEDs.
   - Measure CPU with a GPIO toggle or the DWT cycle counter. If the load is too high, drop to 5 saws per note when 3 notes are active.
   - Build with the repo's toolchain.
5. **Flashing.** Before I reflash, write exact steps for (a) backing up and restoring the stock firmware and (b) flashing via the audio bootloader WAV or an ST-Link. **Don't flash anything yourself; I'll do it.**

## Open decisions to confirm with me (I assumed these)

- Knob 6 is sidechain depth.
- Outputs 2–4 are unused.
- The octave button exists because there is no coarse-tune control.
- Any gate input triggers the envelope.
- Unpatched gates mean drone.
- Side-saw mix is fixed rather than exposed.
