# Superstage on Stages hardware

The port lives on branch `superstage` of a clone of
[pichenettes/eurorack](https://github.com/pichenettes/eurorack) in
`../../eurorack` (relative to this file). `superstage.patch` here is the same
change as a patch against upstream `f4cfa76`, so it can be applied to a fresh
fork:

```bash
git clone --recurse-submodules https://github.com/pichenettes/eurorack && cd eurorack && git checkout -b superstage && git apply /path/to/superstage/firmware/superstage.patch
```

> **Status:** the firmware builds and links (`-Wall -Werror`, Arm GNU
> Toolchain 13.3). Flash use is 114 KB of 224 KB. Static RAM is 25.3 KB of
> 32 KB (the engine itself is 1.3 KB), leaving ~6 KB for the stack (worst
> case measured at 576 B). The update WAVs decode byte-for-byte with the
> bootloader's own demodulator (see *Verifying a WAV*). Nothing has been
> tried on hardware. CPU load is an emulator estimate (see *CPU*) until
> measured on the module.
>
> **Behringer Steps:** it is sold as a Stages clone, but nothing public
> confirms it uses the same STM32F373, bootloader and flash layout. Check
> the chip marking and that button 6 at power-on starts the audio updater
> before flashing (see FLASHING.md).

## Ready-made images (`build_output/`)

| File | What |
|---|---|
| `superstage_profile.wav` / `.bin` | **Flash this first.** Superstage with CPU load on outputs 2–3 (replacing the pitch and end-of-envelope outputs in this build only). |
| `superstage.wav` / `.bin` / `.hex` | Superstage release build. |
| `stages_stock_restore.wav` / `stages_stock.bin` | Stock Stages from upstream `master` (`f4cfa76`), for going back. |

All WAVs are 48 kHz mono, about 70 s long.

## What changed

| File | Change |
|---|---|
| `stages/superstage_engine.h` | Byte-for-byte copy of `src/dsp/superstage_engine.h` (check with `cmp`). |
| `stages/stages.cc` | `ProcessSupersaw()`, `InitSuperstage()`, deferred settings save, DWT profiling, mode dispatch in `main()`. |
| `stages/io_buffer.h`, `stages/cv_reader.cc` | `Block` also carries the calibrated CV (`cv[]`) and smoothed slider (`slider[]`) separately. `cv_slider[]` is unchanged. |
| `stages/drivers/switches.h` | `held()`: closed at least once in the last 8 ms. A Superstage hold starts on a debounced press and lasts until the switch has been open 8 ms, so contact bounce can't turn a long press into a short one. |
| `stages/settings.h/.cc` | The spare `State::padding` byte becomes `State::superstage`: bit 7 mode flag, bits 0–3 octave × wave (0–14), bit 4 filter, bits 5–6 chorus. `State` stays 8 bytes, so flash written by the stock firmware still loads. |
| `stages/ui.h/.cc` | Boot combo, button-press counting and LED output in Superstage mode. |
| `stages/makefile` | `CPPFLAGS += -std=gnu++11` (the engine is C++11; GCC ≥ 11 defaults to C++17, which rejects `register` in CMSIS). |

**Reverb memory:** the segment generators (18.6 KB, the biggest RAM user)
never run in Superstage mode, which is chosen at power-on, so `stages.cc`
hands their storage to the engine as the reverb's 16 KB delay buffer
(`set_reverb_buffer`, with a `static_assert` that it fits). The engine
clears it in slices before the reverb first sounds.

`stages.cc` also defines `__errno()`: the engine is the first Stages code to
call `expf`/`powf`, whose newlib wrappers need it, and the stock link line
doesn't provide it.

### Inputs

- Columns 1, 3 and 6 read CV and slider **separately**: CV 1 = V/oct,
  slider 1 = detune; CV 3 = morph, slider 3 = resonance; CV 6 = detune CV
  (the engine adds it to slider 1), slider 6 = volume.
- Columns 2, 4 and 5 use the stock summed `cv_slider` (passed as the slider,
  with CV = 0), so the engine sees the same thing as in Rack.
- Gates: `GATE_FLAG_RISING` anywhere in the block = rising edge; the last
  sample's `GATE_FLAG_HIGH` = gate level, for all six gate jacks (gate 1
  plays notes, 2 accent, 3 pump, 4 inversion trigger, 5 pitch hold, 6 legato). Unpatched jacks are ignored; gate 1 unpatched = drone.
- Buttons are counted in the 1 kHz SysTick (`just_pressed`) and consumed once
  per audio block, so presses are never lost or doubled.

### Outputs

`settings.dac_code(channel, value)` with each channel's own calibration
(1.0 = 8 V). Output 2 is pitch, 3 end-of-envelope, 4 envelope; the profile
build replaces outputs 2 and 3 with the CPU load.

### Entering and leaving the mode

**Hold buttons 2 and 5 while powering on** to toggle Superstage on/off. The
choice is saved in flash. Why this combo:

- Button 6 at power-on is the **audio bootloader** (`stages/bootloader`).
- Button 1 at power-on toggles the stock colour-blind mode.
- Only buttons 1 and 6 have `pressed_immediate()`, so the UI runs the
  debouncer 16 times at boot (~2 ms) to read buttons 2–5. The combo is ignored
  if 1, 3, 4 or 6 are also held.

Side effect: when toggling back to stock Stages, releasing buttons 2 and 5
counts as a press in stock mode and advances those two segments' type. Press
them again to restore it.

In Superstage mode the chain links stay idle: **unplug the chaining ribbon**
from this module.

### LEDs

Same as the Rack sandbox (see the main README): button 1 octave, button 2
filter slope, button 3 wave (green saw+saw, yellow saw+square, red square+square), button 4 voicing (LED shows the chord,
blinking for the 5th/cluster chords), button 5 envelope loop, button 6
chorus; slider LEDs show gate, filter
envelope, attack, decay/release and high-pass on. Colour-blind mode is not applied in Superstage mode.

### Flashing over other firmware (Qiemem)

Settings live in flash at `0x08004000` as a calibration chunk followed by a
`State` chunk. Stock Stages and Superstage use an 8-byte `State`; **Qiemem
v1.3 uses 14 bytes** (16-bit segment settings plus a multimode byte). When the
`State` chunk has the wrong size, stmlib's `ChunkStorage` reformats the
settings pages (writing the calibration it has just read back) and reports
failure. Stock firmware then starts **factory-test mode** on that first boot,
as if the module were new.

Superstage's `Settings::Init` checks for that case: if the calibration differs
from the factory defaults, the module has been calibrated, so it boots
normally. `tools/settings_test/` runs the real `settings.cc` in the ARM
emulator against simulated flash to prove it:

| Flash before first boot | Stock code | Superstage |
|---|---|---|
| Blank (new module) | factory test, defaults | factory test, defaults |
| Stock / Superstage settings | normal, calibration kept | normal, calibration kept |
| Qiemem v1.3 settings | **factory test** once, calibration kept | normal, calibration kept |

Calibration survives in every case. To rerun the test:

```bash
../toolchain/pyenv/bin/python ../superstage/firmware/tools/settings_test/settings_test.py ../superstage/firmware/tools/settings_test/settings_test.elf
```

(Build `settings_test.elf` first; the compile line is in the header of
`settings_test.cc`.)

The settings the other firmware stored (segment types, Qiemem's multimode)
reset to defaults in the process. Superstage starts with its mode off, so the
module comes up as stock Stages until you hold buttons 2 + 5 at power-on.

### Settings writes

Octave / filter / wave / chorus are written to flash about one second after the last
change, from the main loop. A flash write stalls the CPU for a few ms, so
expect one short audio glitch per save. The stock firmware has the same
behaviour when it saves segment types.

## Building

Toolchain: the repo targets `arm-none-eabi-gcc` 4.8.3 at
`/usr/local/arm-4.8.3/`. I used the official Arm GNU Toolchain 13.3.Rel1
(`arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi`), unpacked at
`../../toolchain/`. From the `eurorack/` folder:

```bash
make -f stages/makefile TOOLCHAIN_PATH=$PWD/../toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/ -j8 bin
```

Builds `build/stages/stages.bin` / `.hex` / `.elf`. Check RAM/flash with
`arm-none-eabi-size build/stages/stages.elf` (limits: 32 KB RAM, 224 KB
application flash).

For the audio-bootloader file, skip the makefile's `wav` target: the repo's
encoder (`stm_audio_bootloader/qpsk/encoder.py`) only runs under
**Python 2**. Use the Python 3 port in `tools/` instead, with numpy installed
(a venv is at `../../toolchain/pyenv`):

```bash
../toolchain/pyenv/bin/python ../superstage/firmware/tools/qpsk_encoder_py3.py -t stm32f3 -k -s 48000 -b 12000 -c 6000 -p 256 build/stages/stages.bin
```

The arguments are the same ones the makefile's `wav` target uses, and the
output is `build/stages/stages.wav`.

### Verifying a WAV

`tools/verify_wav.cc` decodes a WAV with the bootloader's own
`demodulator.cc` and `packet_decoder.cc`, using the same receive loop as
`stages/bootloader/bootloader.cc`. It then compares the result with the
`.bin`. Build and run it from `eurorack/` (the build command is also in the
file's header):

```bash
c++ -std=c++11 -O2 -I. -o /tmp/verify_wav ../superstage/firmware/tools/verify_wav.cc stm_audio_bootloader/qpsk/demodulator.cc stm_audio_bootloader/qpsk/packet_decoder.cc
```

```bash
/tmp/verify_wav build/stages/stages.wav build/stages/stages.bin 0.5
```

The last argument is the input gain. Every shipped WAV matches at 0.25×,
0.5×, 1× and 2×, and a 1-byte corruption is reported as a mismatch.

### Build options

Pass with `PROJECT_CONFIGURATION="..."`:

- `-DSUPERSTAGE_PROFILE`: CPU load as DC voltages, **1 V = 10 %** of the cycles
  available per 8-sample block (18,432 cycles at 72 MHz). Output 2 = average
  (~0.25 s smoothing), output 3 = peak hold (decays with a ~2.5 s time
  constant).

## Measuring CPU (do this first)

1. Build with `PROJECT_CONFIGURATION="-DSUPERSTAGE_PROFILE"` and flash.
2. Enter Superstage mode, select a 3-note chord (major), 24 dB, chorus Mid,
   drone (no gates), and sweep cutoff and resonance.
3. Read outputs 2 and 3 with a multimeter or scope.
4. Then repeat with square+square, and with ~3.75 V into the morph input
   (both oscillator groups part-way, the most expensive setting), and at a
   high pitch.
5. What the reading means: the main loop also has to share the CPU with the
   DAC/ADC interrupt and the 1 kHz UI tick, which are not counted. Treat **peak
   ≤ 7 V (70 %)** as safe. Above that, the next levers are chorus off and a
   pitch-dependent reduction of the side saws.

### CPU estimate without hardware

`tools/cpu_bench/` builds the engine bare-metal with the firmware's exact
flags, runs `Engine::Process` in the Unicorn ARM emulator, counts every
executed instruction and weights it with Cortex-M4 cycle costs. The high
figure adds 30 % for the F373's 2 flash wait states. Engine only, per
8-sample block (budget 18,432 cycles):

| Case | Load |
|---|---|
| Mono (7 saws), 24 dB, chorus Mid | 43–56 % |
| Major chord (21 saws), saw+saw, 24 dB, chorus Mid | 52–68 % |
| Major chord, 12 dB, chorus off | 44–58 % |
| Major chord, raw saws | 51–66 % |
| Major chord, saw+square | 56–73 % |
| Major chord, square+square | 61–79 % |
| Major chord, morph CV mid-way | 61–79 % |
| Major chord + hall reverb | 61–79 % |
| Major chord, square+square + hall reverb | 70–91 % |
| Major chord at C7 (root 2 kHz) | 67–87 % |
| Major chord at C7, saw+square | 78–101 % (tight) |
| Major chord at C7, morph CV mid-way | 93–121 % (may glitch) |

Before optimisation the same chord measured 122–159 %. The fixes were:
whole-block rendering per oscillator, a branch-free path for blocks without
a wrap, summing into per-note buses, a libm-free `Exp2`, no `memset`, a mono
filter path, a one-phase square, and (2026-11-08) oscillator blocks without
an edge added to the bus as one polynomial (k0 + k1 u + k2 u²) instead of
eight samples, with 1/dt computed only in blocks that have an edge. To rerun it:

```bash
../toolchain/pyenv/bin/python ../superstage/firmware/tools/cpu_bench/cpu_bench.py ../superstage/firmware/tools/cpu_bench/bench.elf ../toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/bin/arm-none-eabi-objdump
```

(Build `bench.elf` first; the compile line is in `bench.cc`'s header.)
Add a case label substring as a third argument (for example
`"sq+sq, chorus Mid + hall"`) to run only that case and list its cycles by
source line; `CPU_BENCH_LINES=N` sets how many lines are listed.

## Flashing

See [FLASHING.md](FLASHING.md). Back up before flashing anything.
