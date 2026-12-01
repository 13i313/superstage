# Backing up, restoring and flashing Stages

These steps are written for you to carry out. Nothing here has been flashed or
tested on hardware.

## Behringer Steps: check the hardware first

Steps is sold as a Stages clone, but nothing public confirms it uses the same
chip, bootloader and flash layout. **If Qiemem (or another Stages firmware)
is already running on your Steps via the audio WAV, steps 1–2 are effectively
confirmed** and the audio route below works on it. Otherwise, before flashing
anything:

1. **Chip:** open the module and read the large chip's marking. Stages uses
   an `STM32F373CCT6`. A different chip means this firmware does not apply.
2. **Bootloader:** hold button 6 and power on. Mutable's updater blinks slider
   LED 6 green, and the button LEDs act as a level meter when audio goes into
   CV input 6. Press nothing else; power off to leave it.
3. With an ST-Link, `st-info --probe` should report an STM32F37x and
   256 KB of flash.

If all three match, everything below applies unchanged.

**Coming from Qiemem v1.3:** it stores a larger settings block. Superstage
detects this and boots normally, keeping your calibration (see
`firmware/README.md`, *Flashing over other firmware*). Your Qiemem settings
(segment types, multimode) reset. Restoring **stock** Stages over Qiemem
starts factory-test mode once (cycling LEDs); calibration is kept, so power
off and on again and it boots normally.

## Flash layout (STM32F373, 256 KB flash, 32 KB RAM)

| Address | Size | Contents | Written by the audio bootloader? |
|---|---|---|---|
| `0x08000000` | 16 KB | Audio bootloader | no |
| `0x08004000` | 16 KB | Calibration + settings (`Settings`, ChunkStorage) | no |
| `0x08008000` | 224 KB | Application (stock Stages or Superstage) | **yes** |
| last 1 KB of the chip (`0x0803FC00` on 256 KB) | 1 KB | Superstage CV amounts (record log, found from the flash-size register) | only if an image ever grew that far |

The audio bootloader only rewrites the application area, so **calibration and
settings survive an audio update**. A full-chip erase over SWD destroys the
calibration, which is unique to each module. Avoid it.

Sources: `stages/bootloader/bootloader.cc` (`kStartAddress = 0x08008000`),
`stages/settings.h` (`ChunkStorage<0x08004000, 0x08008000, ...>`),
`stmlib/linker_scripts/stm32f373x_flash_application_large.ld`.

---

## (a) Backing up and restoring the stock firmware

### Without an ST-Link: stock restore WAV (already built)

`build_output/stages_stock_restore.wav` is stock Stages built from upstream
`master` (`f4cfa76`) with GCC 13. It was built in a separate worktree,
`../../eurorack-stock`, and verified with `tools/verify_wav.cc`. Copy it
somewhere safe.

It is the same open-source code, but **not necessarily bit-identical to what
your module shipped with**: it has a different compiler, and `master` may be
newer than the factory version. If the official Mutable Instruments update WAV
for Stages is still available from the archived Mutable Instruments site,
keep that too. It is the only true factory image without an ST-Link backup.

To rebuild it, run this from `eurorack-stock/`:

```bash
make -f stages/makefile TOOLCHAIN_PATH=$PWD/../toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/ CPPFLAGS="-fno-exceptions -fno-rtti -std=gnu++11" bin
```

Then encode it with `tools/qpsk_encoder_py3.py`.

**To restore:** play `stages_stock_restore.wav` with the audio procedure in
(b). Calibration is untouched. Stock Stages ignores the byte Superstage
stores (it was padding), so no settings reset is needed.

### With an ST-Link (optional, full image)

Stages has an SWD programming header on the back of the PCB. Check the pinout
against `stages/hardware_design/pcb/stages_v70.sch` before connecting. Power the
module from the case as usual. The ST-Link only carries the signals.

Install the tools (macOS: `brew install stlink open-ocd`), then:

1. Check that the chip answers and is not read-protected:

   ```bash
   st-info --probe
   ```

2. Back up the **whole** flash (256 KB):

   ```bash
   st-flash read ~/stages_full_backup.bin 0x08000000 0x40000
   ```

3. Back up the calibration/settings area separately:

   ```bash
   st-flash read ~/stages_calibration_backup.bin 0x08004000 0x4000
   ```

4. Check the backup is not blank. Most of it should **not** be `ff` or `00`:

   ```bash
   hexdump -C ~/stages_full_backup.bin | head -40
   ```

If the read fails or returns all zeros, readout protection is on. **Stop
there.** Removing it mass-erases the chip, including calibration. Use the WAV
route only.

**To restore the full image** (bootloader, calibration and stock app):

```bash
st-flash write ~/stages_full_backup.bin 0x08000000
```

`st-flash write` erases only the pages it writes. Do **not** use
`make upload` / `upload_combo_jtag_erase_first`: that target erases the whole
chip first.

---

## (b) Flashing Superstage

### Option 1: audio bootloader (recommended, no extra hardware)

1. Use `build_output/superstage.wav` (or `superstage_profile.wav` to
   measure CPU load on outputs 2–3). Both are **Superstage-only** builds
   (`PROJECT_CONFIGURATION="-DSUPERSTAGE_ONLY"`): 58 KB, smaller than stock
   Stages and Qiemem, and they boot straight into Superstage, so no button
   combination is needed afterwards.
2. Power the case off. **Unplug the Stages chaining ribbon** if one is fitted.
3. **Hold button 6** and power on. Release it. Slider LED 6 blinks green:
   the bootloader is waiting.
4. Patch the computer's audio output (one channel, or a mono cable) into
   **CV input 6** (the rightmost CV jack).
5. Set the computer volume high, turn off any effects or sound enhancement,
   and keep other system sounds muted. Raise **slider 6** (bootloader input
   gain) until, during playback, the button LEDs show a bar graph reaching the
   **yellow** LED (button 4) without lighting the red ones (buttons 5–6).
6. Play the WAV from start to finish (about 50 s). The slider LEDs chase while data
   arrives and all light up while a page is written. At the end the module
   restarts on its own.
7. **If every button LED blinks red** there was a decoding error: press
   button 6, check the level, and play the WAV again from the start.
8. The module restarts straight into Superstage: button 2 green (24 dB),
   button 3 green (saw+saw), button 6 green (chorus Slow), and with gate 1
   unpatched outputs 5–6 drone a supersaw. If it still behaves like Stages,
   the flash did not take: see *If it doesn't take* below.
9. Profile build only: the **slider LEDs are a CPU bar** (peak load, one
   LED per 20 %; LED 6 lit = over 100 %, which crackles), and outputs 2 and
   3 show the average and peak (1 V = 10 %). The profile build has no
   overload guard, so it shows the real load. Then flash `superstage.wav`.

The 1.5x DAC rate option (`-DSUPERSTAGE_DAC_UPSAMPLE`: 46.875 kHz, cubic
upsampling of outputs 1, 5, 6) sounded more lo-fi on the Steps, not less,
so it is no longer built; it stays in the source and in the archive
(`firmware/archive/2026-11-12_2030_…`).

Every build can be kept as a version: commit the source in `superstage/`
and `eurorack/`, then run `firmware/archive.sh "description"`, which copies
the WAVs into `firmware/archive/<date>_<description>/` with the commits in
`VERSION.txt`. `firmware/tools/build_all.sh` rebuilds every image.

The normal build has an **overload guard**: it times every audio block
with the chip's cycle counter, and when a block uses more than 85 % of its
time, chords drop their inner detuned saw pair (then a second pair) until
there is room again. Mono keeps all seven saws. `superstage_full.wav` is
the same firmware with stock Stages included (hold 2 + 5 at power-on to
switch).

Going back: flash `stages_stock_restore.wav` (stock Stages) or your Qiemem
WAV the same way. (A full build with both modes, switched by holding
buttons 2 + 5 at power-on, is still available without `-DSUPERSTAGE_ONLY`,
but at 103 KB it is larger than anything known to work on the Steps.)

#### If it doesn't take

Watch the **slider LEDs** during playback:

| Slider LEDs | Means | Do |
|---|---|---|
| Only LED 6 blinks, the whole time | No packet decoded: it never locked on | Check the cable is in CV input 6, raise the level (meter into yellow), try another audio output or player |
| Running light, and all six flash together every few seconds | Receiving and writing pages | Let it finish; it restarts by itself |
| All button LEDs blink red | Decoding error | Press button 6, then play again from the start |

The first Superstage WAV (2 min 10 s, 158 KB) never took on the Steps,
although Qiemem (84 KB) does. The cause is not confirmed; a 128 KB chip
(application area 96 KB) would explain it, which is why the image is now
58 KB and the CV-amount store follows the chip's real flash size.

### Option 2: ST-Link (application only, keeps bootloader and calibration)

After backing up as in (a):

```bash
st-flash --reset write build_output/superstage_profile.bin 0x08008000
```

Use `superstage.bin` for the release build. The `.bin` files are linked at `0x08008000`. Writing it anywhere else will brick
the module until you restore the backup. Never write the `_combo` image, and
never mass-erase, unless you are restoring your own full backup.
