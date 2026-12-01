# Superstage

**A Roland JP-8000-style supersaw voice for the Mutable Instruments Stages and the Behringer Steps**, as alternative firmware, plus a VCV Rack plugin so you can try it first.

<img src="docs/panel.svg" alt="Superstage panel layout on a Behringer Steps" width="260" align="right">

- 7 detuned saws per note, with chords of up to 3 notes (21 saws). The detune and mix curves come from the JP-8080's own ROM.
- Three wave combinations: saw+saw, saw+square and square+square. Raw, aliasing saws are optional.
- The JP-8000's 24/12 dB low-pass filter with a bipolar envelope amount, plus a 12 dB high-pass.
- An ADSR envelope with loop mode, an accent input and its own output.
- The JP-8000 Super Chorus (Slow, Mid, Fast, Clear), measured from the real effects program, plus a lo-fi room or hall reverb.
- **Scale mode:** play one bass line into V/oct and it plays the chord progression of a key.
- Gate inputs for pump (sidechain from a kick), inversions, pitch sample-and-hold and legato.
- Hold a button and move its slider to set how much that column's CV input does. The amount is saved.

📖 **[Read the manual](MANUAL.md)**. There is also an [illustrated version](https://13i313.github.io/superstage/) that prints on two A4 pages.

<br clear="right">

## Download

Get the latest files from **[Releases](https://github.com/13i313/superstage/releases/latest)**:

| File | What it is |
|---|---|
| `superstage.wav` | Firmware: Superstage only. The module boots straight into it. |
| `superstage_full.wav` | Firmware: Superstage plus the stock Stages firmware. Hold buttons 2 + 5 at power-on to switch between them. |
| `superstage_<date>.zip` | Both WAVs, the VCV Rack plugin (Mac, Apple Silicon) and the manual. |

## Installing the firmware

Stages and Steps update over audio, so no programmer is needed. The update only rewrites the application. **Your module's calibration is kept.**

1. Power off the case. If a chaining ribbon is fitted between modules, unplug it.
2. **Hold button 6** while you power on, then let go. Slider LED 6 blinks green while the bootloader waits for the file.
3. Patch your computer's headphone or line output (one channel is enough) into **CV input 6**, the rightmost CV jack.
4. Turn the computer's volume up, switch off any audio effects or enhancements, and mute other sounds.
5. Play the WAV from start to finish. On a Mac, you can run this in Terminal:
   ```bash
   afplay ~/Downloads/superstage.wav
   ```
   While it plays, raise **slider 6** until the button LEDs light up to the yellow one (button 4) but not the red ones. The slider LEDs chase while data arrives.
6. When the file ends, the module restarts into Superstage. With nothing patched, outputs 5 and 6 play a droning supersaw.

**If every button LED blinks red,** the data didn't decode. Press button 6, adjust slider 6, and play the file again from the start. If it keeps failing, try another audio output, or check the cable and the volume.

**To go back to stock Stages,** flash an official Stages firmware WAV the same way. The full build can also switch at power-on: hold buttons 2 + 5.

For backups, SWD flashing and troubleshooting, see [firmware/FLASHING.md](firmware/FLASHING.md).

> Superstage has been run on a Behringer Steps. It should run on an original Mutable Instruments Stages, since the Steps is built to the same open-source design. Flashing alternative firmware is at your own risk.

## Installing the VCV Rack plugin

The Rack module copies the Stages panel, so you can learn the controls before flashing, or just use it in Rack.

**Mac (Apple Silicon):**
1. Unzip the release zip. In it, rename the folder `VCV_Rack_plugin_mac-arm64` to `Superstage`.
2. Move that folder into `~/Documents/Rack2/plugins-mac-arm64/`.
3. Restart Rack. The module is listed under **Superstage**.

The first time Rack loads the plugin, macOS may block it because it isn't signed. If that happens, go to **System Settings → Privacy & Security** and click **Allow Anyway**.

**Windows, Linux and Intel Macs:** build it from source with the Rack SDK. See [docs/TECHNICAL.md](docs/TECHNICAL.md#building).

## Quick start

| Patch | Settings |
|---|---|
| Sequencer V/oct → CV 1, gate → gate 1, outputs 5 + 6 → mixer | Detune at half, mix up, chorus Mid: the classic supersaw lead |
| Same patch | Sustain at 0, decay low, cutoff low, env knob right: a pluck |
| Bass line V/oct → CV 1 | Chord knob on Minor. Drone the root and hold button 1 for scale mode: the line now plays the chords of that key |
| Kick trigger → gate 3 | Sidechain pump that swells back in time with the kicks |

Use outputs 5 and 6 in stereo. The chorus is very wide, and its stereo taps cancel when summed to mono.

## More

- [MANUAL.md](MANUAL.md): every control, the lights and scale mode.
- [docs/TECHNICAL.md](docs/TECHNICAL.md): how close it is to a real JP-8000 and how that was measured, plus building and tests.
- [firmware/README.md](firmware/README.md): the Stages firmware port. The changes to Mutable's code are in [firmware/superstage.patch](firmware/superstage.patch).

## Credits and license

Built on Emilie Gillet's open-source [Mutable Instruments Stages firmware](https://github.com/pichenettes/eurorack) (MIT). The supersaw detune and mix curves, the filter, envelopes and chorus were measured from the JP-8000/JP-8080 firmware running in [gearmulator](https://github.com/dsp56300/gearmulator)'s JE-8086 emulator. That was used as a measuring tool only, and no Roland code or data is included. The reverb is the Clouds plate by Mutable Instruments (MIT). For full credits, see [docs/TECHNICAL.md](docs/TECHNICAL.md#credits).

MIT licensed, see [LICENSE](LICENSE). This is an unofficial project and isn't affiliated with Mutable Instruments, Behringer or Roland.
