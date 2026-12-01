# Superstage: technical notes

Design details, measurements and build instructions. For installing and playing, see the [README](../README.md) and the [manual](../MANUAL.md).

A JP-8000-style supersaw voice for Mutable Instruments **Stages** (and the
Behringer Steps clone, if its hardware matches): 7 detuned saws per note, a
chord knob (up to 3 notes, 21 saws), three wave combinations (saw+saw,
saw+square, square+square), a 24/12 dB
low-pass filter with a bipolar envelope, an ADSR envelope (with loop mode)
and its own output, a 12 dB high-pass and
the JP-8000's Super Chorus (Slow, Mid, Fast, Clear), measured from the real
effects program.

The voice is mono up to the chorus, which makes the stereo image, as on the
JP-8000. That keeps it light enough for the Stages' 72 MHz Cortex-M4. The
lean, mostly one-control-per-job layout takes its cue from Acid Rain
Technology's Chainsaw.

It is written as an alternative firmware mode for Stages. This folder holds:

- `src/dsp/superstage_engine.h` – the whole DSP engine. Header-only C++11, no
  heap, no Rack/stmlib dependencies; the same file builds into the firmware.
- A **VCV Rack 2 plugin** (14 HP) that copies the Stages panel and I/O and
  emulates its front end (31.25 kHz, 8-sample blocks, the CV smoothing from
  `stages/cv_reader.cc`, tri-colour LEDs), so you can play it before flashing.
- `test/render_test.cpp` – an offline test harness.
- `firmware/` – the Stages port (`stages.cc` patch, notes, flashing guide).

## Control map

| Column | Slider | Top knob | CV input | Button | Gate input | Output |
|---|---|---|---|---|---|---|
| 1 | Detune (JP curve) | **Tune** ±12 semitones, stepped | **V/oct** | **Octave** (cycles); hold = **scale mode** | **Gate** | **Mono** (L+R) |
| 2 | Filter cutoff | **Env amount ±** (centre = 0) | cutoff (adds to slider) | 24 / 12 dB | **Accent** | **Pitch** (V/oct) |
| 3 | Resonance | **Chord** | **Detune CV** (adds to slider 1) | **Wave** (saw+saw / saw+square / square+square); hold = **raw saws** | **Pump** | **End of envelope** (5 V trigger) |
| 4 | Attack | **Mix** (side saws) | attack (adds to slider) | **Voicing** (LED shows chord) | **Inversion** (trigger) | **Envelope** 0–8 V |
| 5 | Decay / release | Sustain | decay/release (adds to slider) | **Envelope loop** | **Pitch hold** | **Left** |
| 6 | Volume | **High-pass** (off → ~2 kHz) | **Volume CV** (adds to slider 6: extra VCA) | Chorus off / Slow / Mid / Fast / Clear; hold = **reverb** on / off (hold longer = hall) | **Legato / glide** | **Right** |

- **Gate 1** plays the note: it fires the envelope. The saws are
  free-running counters that are never reset, as on the JP-8000 (see
  *Authenticity*). Unpatched, the voice drones with the envelope held at 1
  (same convention as Stages' Ouroboros mode).
- **Long presses:** all buttons act when released; buttons 1, 3 and 6
  held for ~0.8 s do something else instead (scale mode, raw saws,
  reverb).
- **CV amounts (hold button 2–6 + move its slider):** sets how much that
  column's CV jack does: slider bottom = off, top = full (the default).
  Cutoff CV (2), detune CV (3), attack CV (4), decay CV (5) and volume CV (6).
  On buttons 2, 4 and 5 take your time; on 3 and 6 (which have long
  presses) start moving the slider within ~0.8 s. While you
  do, the slider LED's brightness shows the amount and the button's own
  press / long press is skipped. Afterwards, every jack set below full
  briefly flips its slider LED once every 2 s, so you can see which are
  turned down. The slider's normal parameter stays where it was; after you let
  go of the button it picks up again once the slider passes back through
  its old position, so nothing jumps. V/oct (column 1) is always full.
  Saved: on hardware in their own small record log in the last 1 KB of
  flash (never the settings area, so the calibration is never rewritten;
  the store turns itself off on a chip with less than 256 KB of flash); in
  Rack with the patch.
- **Raw saws (hold button 3):** turns off the anti-aliasing for a grittier,
  lo-fi sound. Clean is the default and is the closer match to a JP-8000,
  which runs naive saws at 88.2 kHz where most aliasing lands above
  hearing; at Stages' 31.25 kHz naive saws alias much more. LED 3 shows a
  short gap once a second while raw is on.
- **Reverb (hold button 6):** a lo-fi plate (the Griesinger / Dattorro loop
  of Mutable Instruments Clouds, MIT) at half the sample rate with 12-bit
  delay memory: dark and grainy, like a 90s rack unit. Hold (~0.8 s) turns it
  on as room, or off if it is on; keep holding to ~1.6 s and it switches to
  hall. Right after each change LED 6 confirms: one slow flash room, two
  hall, dark off. After that it flashes red once a second for room, twice
  for hall (yellow when the chorus is on Fast, whose LED is already red).
  On hardware it reuses RAM that only stock Stages mode needs.
- **Gate 2, accent:** sampled at each note-on. If high, that note gets +35 %
  filter envelope amount and +3 dB level (303-style accent track).
- **Gate 6, legato:** while high, pitch glides (~60 ms) and a new gate 1 note
  that arrives while the voice is still sounding doesn't restart the attack
  or the saw phases. Low = pitch jumps, notes retrigger.
- **Gate 3, pump:** patch the kick's trigger here for sidechain pumping.
  Each trigger pulls the envelope down to 0 in about 3 ms without
  retriggering the note, then it swells back (S-curve, like a sidechain
  compressor's release) over 3/4 of the time between the last two kicks,
  so it breathes in tempo by itself. Until two kicks have arrived (or if
  they are more than 2 s apart) it assumes 0.5 s. Everything the envelope
  drives ducks with it: the level, the filter envelope (env amount right =
  the filter closes on the kick too) and output 4. It works on droning
  (gate 1 unpatched), gated and looping voices.
- **Gate 5, pitch hold:** while patched, V/oct is sample-and-held: it is read
  1 ms after each trigger (so a sequencer's CV has settled) and held until
  the next. Random CV or an LFO into V/oct plus a clock here gives stepped
  notes; with scale mode, a clocked chord progression. Unpatched, V/oct
  tracks as usual.
- **Gate 4, inversion:** each trigger steps the voicing root → 1st inversion
  → 2nd inversion → open → root, like a press of button 4. A trigger that
  arrives with a note voices that note. The gate jacks are on/off only, so
  this can't pick an inversion by voltage; clock it, or use a trigger
  sequencer track, to move the voicing in time.
- **High-pass (knob 6):** a clean 12 dB/oct filter before the low-pass, for
  thinning out the low end. Fully left = off (bypassed, no CPU); from there it
  sweeps 20 Hz to about 2 kHz.
- Gates 2–5 do nothing unless patched.
- **Detune drift (always on):** each detuned saw's offset wanders slowly
  (~0.6 s) and randomly by up to ±8 %, so long chords and pads keep moving
  the way a hardware supersaw seems to. It scales with the detune slider,
  so the centre saw and a minimal detune stay put. Rack's menu can switch it
  off for comparison.
- **Pitch:** 0 V = C2 (two octaves below the usual Eurorack C4, for low chords and bass), 1 V/oct, plus the tune knob (semitone steps with
  hysteresis; LED 1 flashes green when it lands on C, yellow on F / G) and
  the octave button.
- **Octave button (1):** each press steps 0 → +1 → +2 → −2 → −1 → 0 and
  round again (every press counts, however quick); tapping on always gets back to 0. Hold (~0.8 s) = scale mode. 0 V = C2 at octave 0, so the
  range at 0 V is C0 … C4.
- **Wave (button 3):** each press steps saw+saw → saw+square → square+square.
  Each note's 7 oscillators come in two groups: the centre saw plus one of
  each detuned pair, and the other one of each pair. Saw+square turns the
  second group into squares, so both waves are spread across the full
  detune. Level stays the same in all three.
- **Mix:** the JP-8080's own mix curve (from its ROM): the 6 detuned saws go
  linearly from 0.0225× the centre saw (a faint shimmer, as on the JP) to
  1.22× at full. Like the real JP-8000, the sound also gets louder as you
  turn it up (+2.4 dB at half, +3 dB at full, measured from its audio).
- **Env amount (knob 2) is bipolar:** centre = no envelope on the cutoff,
  right opens the filter, left closes it, along the JP-8000's own depth curve
  (gentle near the centre: +0.9 octaves at a quarter, +3.3 at half, +7.1 at
  three quarters, about +12 at full; closing is 70 % as strong). A small dead zone
  makes the centre easy to find. Accent pushes further in whichever direction.
- **Detune CV (jack 3):** adds to the detune slider, 8 V = full range.
- **Volume CV (jack 6):** adds to the volume slider, 8 V = full: with the
  slider down it is an extra VCA (e.g. an envelope or LFO on top of the
  built-in one).
- **Output 1 (mono):** the L/R average with the chorus off. With the chorus
  on it carries the left channel instead: the JP chorus is very wide, but
  its taps cancel when L and R are summed, so an L + R mono would sound
  almost dry. For the full effect, use outputs 5 and 6 in stereo.
- **Voicing (button 4):** cycles root position → 1st inversion → 2nd inversion
  → open (middle note up an octave). It steps when the button is released.
  After a press the LED blinks yellow 1–4 times to show which, then goes back
  to showing the chord. Mono is unaffected.
- **Scale mode (hold button 1 for ~1 s):** play chord progressions from a
  single V/oct line. The chord knob's Major, Minor and Diminished settings
  become a key, and each incoming note gets the chord that belongs to it in
  that key:

  | Chord knob | Key | Chords on degrees 1–7 |
  |---|---|---|
  | Major | major | I ii iii IV V vi vii° |
  | Minor | natural minor | i ii° III iv v VI VII |
  | Diminished | harmonic minor | i ii° III+ iv **V** VI vii° |

  The diminished (°) and augmented (+) degrees play root, third and the root
  an octave up: their tritone / augmented fifth beats harshly across seven
  detuned saws. The scale must match the music, or notes snap to the wrong
  degrees and the chords clash.

  The **key's tonic is the note playing when you switch scale mode on**: drone
  on D with the chord knob on Minor, hold button 1, and the key is D minor
  (D gives Dm, F gives F, G gives Gm, and so on). To change key, switch scale
  mode off, move to the new tonic and switch it on again. In scale mode the
  **tune knob transposes by scale degrees** and never changes the key: in D
  minor, one step up turns Dm into Em, then F, then Gm, so every position is
  in key (7 steps = an octave). Incoming notes keep their own pitch: on the scale they play
  as-is, off the scale they snap down to the nearest scale note. Voicing,
  glide (gate 6) and the octave button work on top. Mono, 5th and the clusters
  keep their own shape and just quantize the root, to the last key the chord
  knob chose (major until it has chosen one): mono in scale mode is a plain
  quantizer. Hold button 1 again to leave it. Each toggle is confirmed on
  LED 1: a second of fast flicker when it turns on, a second dark when it
  turns off. While it is on, LED 4 shows the chord now playing (green
  major, red minor, yellow diminished or augmented; on mono, the key: green
  major, red minor, yellow harmonic minor; 5th and clusters their usual
  colours), with a quick green → yellow → red sweep every 2 s that marks
  scale mode.
- **Envelope loop (button 5, LED green):** decay runs all the way down, then
  the attack starts again, so the envelope (and output 4) becomes an LFO set by
  the attack and decay sliders. With gate 1 patched it loops while the gate is
  high; unpatched it loops freely instead of droning.
- **Pitch out (output 2):** the root's V/oct after tune, octave and glide
  (0 V = C2), to make another oscillator follow.
- **End-of-envelope out (output 3):** a 5 V, 5 ms trigger when the release
  finishes, and at the end of every cycle in loop mode.
- **CV scaling:** 8 V on an "adds to slider" input sweeps the full slider range.
- **Chords:** Mono, Major, Minor, Diminished, Perfect 5th, m2 + tritone
  cluster, chromatic cluster. The pot has hysteresis because Stages pots have
  no detents.

## LEDs

Button LEDs:

| Button | Off | Green | Yellow | Red |
|---|---|---|---|---|
| 1 Octave | 0 | +1 | +2 | −1 (blinking: −2); 1 s flicker / dark when scale mode turns on / off; for 0.6 s after a tune step: green on C (scale mode: the tonic degree), yellow on F / G (4th / 5th degree), red elsewhere |
| 2 Filter | – | 24 dB | 12 dB | – |
| 3 Wave | – | saw+saw | saw+square | square+square (gap once a second: raw saws) |
| 4 Chord | Mono | Major | Diminished | Minor (other chords alternate two colours, see below) |
| 5 Loop | off | on | – | – |
| 6 Chorus | off | Slow | Mid | Fast = red; Clear = green/yellow alternating; reverb: 1 red flash a second = room, 2 = hall (yellow on Fast) |

Button 4 briefly blinks yellow 1–4 times after a press to show the voicing.
Its chord colours: Mono off, Major green, Minor red, Diminished yellow (all
steady); the others alternate two colours: 5th green/yellow, m2 + tritone
cluster red/yellow, chromatic cluster red/green. Scale mode adds a quick
green → yellow → red sweep every 2 s.

Slider LEDs: 1 = gate high, 2 = filter envelope is moving the cutoff,
3 = accented note sounding, 4 = attack stage or pump recovering, 5 = decay or release stage,
6 = high-pass on. A slider LED also blinks briefly every 2 s when its
column's CV amount is below full.

Octave, filter slope, wave and chorus mode (Clear comes back as Slow on hardware, 2 bits only) are persistent (saved in the patch
in Rack; in flash settings on hardware). CV amounts are saved separately
(see above). Voicing, loop, scale mode, raw saws
and reverb are not on hardware: there is no room left in the settings byte,
and they reset to root / off at power-up (Rack saves them with the patch).

## Rack sandbox extras

Right-click menu: run at the Stages rate (31.25 kHz, default) or at Rack's
native rate, raw saws, reverb, detune drift on/off, and direct octave / filter /
wave / chorus selection. The status line under the jacks exists only in Rack.

## Building

### VCV Rack plugin

1. Download the Rack SDK for your platform from
   <https://vcvrack.com/manual/Building#Building-Rack-plugins>
   (tested with `Rack-SDK-2.4.1-mac-arm64`, against VCV Rack 2.4.1 Free).
2. Build and install:

   ```bash
   RACK_DIR=/path/to/Rack-SDK make install
   ```

   `make install` packs a `.vcvplugin` with `zstd`. If `zstd` is not
   installed, run `make` and copy the unpacked plugin instead:

   ```bash
   RACK_DIR=/path/to/Rack-SDK make dist; cp -R dist/Superstage ~/Documents/Rack2/plugins-mac-arm64/
   ```

   (`make dist` stops at the zstd step, but `dist/Superstage/` is complete by
   then.) Restart Rack; the module is under **Superstage**.

### Tests

```bash
g++ -std=c++11 -O2 -Isrc test/render_test.cpp -o render_test && ./render_test .
```

Checks the libm-free `Exp2`, chord intervals (Goertzel), chord-pot
hysteresis, envelope timing, drone mode, chorus width, tune
steps, octave buttons, pitch, the square's missing even harmonics, saw/square
level match, the morph CV, the envelope output, the gate roles, the high-pass, detune
CV, bipolar env amount, the three wave combinations, pump, pitch hold, detune drift, voicing, loop mode, the pitch and end-of-envelope
outputs, a random-control stress run at
maximum resonance (no NaN, stays inside the DAC range) and output level.
Writes `superstage_demo.wav`.

### Stages firmware

See [`firmware/README.md`](../firmware/README.md) for the port and
[`firmware/FLASHING.md`](../firmware/FLASHING.md) for backup, restore and
flashing.

## Authenticity

What is known about the real JP-8000 supersaw comes from the team that
reverse-engineered its DSP chips for the JE-8086 emulator (Giulioz, 39C3
talk "From Silicon to Darude Sand-storm", 2025): seven naive saws generated
by integer counters, tuned by an integer coefficient table, summed and
high-passed, with no modulation, no phase tricks and no chorus inside the
oscillator, at 88.2 kHz. Superstage follows that where it can:

- Saws are free-running 32-bit integer counters, never reset at note-on.
  They all start together at power-up, like the JP's counters when its voice
  program loads, so at any note the detuned pairs sit symmetrically around
  the centre saw. That gives the JP's stronger, steadier beating; with
  independent random phases, Superstage beat about half as much at 2–5 Hz.
- The detune ratios, mix law and high-pass were **measured from the JP-8080
  v1.04 voice DSP program**, run in an emulator (notes not included in this repository):
  - Detune: saw k steps by F·(1 + d·c_k) with c_k ×128 = 0, ±127, +408,
    −412, +704, −720. The outer pairs equal the published table (`{0, 128,
    -128, 816, -824, 1408, -1440}`) at half scale; the inner pair is twice
    as wide relative to them. Superstage uses the measured ratios.
  - Detune knob: the main CPU looks CTRL1 up in a 128-step ROM table
    (0xCEE0A). Superstage uses that table, interpolated, including one dip
    Roland left at step 103. At the top the widest saw is detuned by 0.110
    (Szabo measured 0.11; his polynomial is a fit of this table).
  - Mix: centre ×50/128 plus each side ×~2m, all scaled by (1 − 2m). The main
    CPU sends m = (64 × CTRL2 + 400) / 32768, so side/centre runs linearly
    from 0.0225 to 1.22.
  - High-pass: after the sum, with coefficients that follow the oscillator
    pitch. Superstage uses a 2-pole high-pass at the chord root with Q 0.9,
    fitted to real JP-8000 audio (−0.9 dB at f0, −11 dB at f0/2).
- **Checked against real JP-8000 audio** (OS 1.05 running in the emulator,
  rendered over a detune × mix grid, plucks and filter sweeps):
  - Supersaw harmonics 1–24 within about 0.5 dB at detuned settings, the
    detune lines at the same frequencies, loudness against Mix within 0.5 dB.
  - Filter: measured as a 2-pole low-pass with Q ≈ 1 at zero resonance;
    24 dB = two identical sections scaled by 1/Q (so resonance drains the
    bass, −21 dB at resonance 96), 12 dB = one section. Cutoff curve,
    resonance → Q and the 12 dB level drop are the JP's tables. The JP runs
    at 88.2 kHz, so its filter is nearly analog up to 15 kHz; at 31.25 kHz an
    ordinary digital filter rolls off far too early near the top (it read up
    to half an octave low at 2–10 kHz), so Superstage uses magnitude-matched
    biquads (Vicanek 2016) that follow the analog response to within 0.4 dB
    up to 11 kHz. Above resonance 112 the JP's peak keeps narrowing while its
    24 dB mode gets thinner and quieter (−9.6 dB at 127); Superstage follows
    that within 0.1 dB of level on both slopes. In 24 dB mode the JP's
    resonance drain also depends on the cutoff (0.35 dB less than 1/Q at
    300 Hz, 0.9 dB more from 9.5 kHz up, the same at resonance 16–64);
    Superstage applies that as a per-block trim and matches within 0.1 dB.
  - The comparison bench (`compare/bench.py`) re-renders Superstage for
    every measured JP case. Current mean differences: static cutoff 0.04
    octaves, filter-envelope sweeps 0.26 octaves (decays 32–104), resonance response 0.49
    dB, high-resonance level 0.04 dB, supersaw harmonics 0.55 dB (six-note
    ensembles), loudness against detune/mix 0.5 dB, and third-octave spectra
    of the listening pairs 0.7 dB.
  - Envelopes: the JP's decay/release is exponential with a time constant
    from 19 ms (knob 16) through 0.32 s (64) to ~16 s (127); attack is a
    near-linear rise of 4 ms to 7.9 s. Superstage uses those tables (its
    envelope used to be up to 20× faster). The JP's filter envelope decays
    at its own rate: tracked on cutoff sweeps at decay 32–104, its time
    constant is ~1.1× the amp's up to decay 64 and ~0.8× from 96 up.
    Superstage has one envelope, so the cutoff uses env^k (k 0.91–1.27 by
    decay knob, `JpFilterEnvPower`), which brought the sweep error from
    0.39 to 0.26 octaves over the ten measured decays.
- The chorus is separate, after the voice, as on the JP, and is the
  JP-8000's own Super Chorus: measured from its effects program (OS 1.05,
  run in the emulator with Roland's settings per type). Two taps on one
  delay line follow a triangle LFO in anti-phase; each tap is strong on one
  side and inverted, weaker, on the other:

  | Type | LFO | Tap A | Tap B | Gains A (L/R), B (L/R) |
  |---|---|---|---|---|
  | Slow | 0.127 Hz | 17.5 ± 4.3 ms | 26.2 ± 4.3 ms | −0.65/+0.93, +0.93/−0.65 |
  | Mid | 0.83 Hz | 6.5 ± 0.7 ms | 7.9 ± 0.6 ms | −0.65/+0.93, +0.93/−0.65 |
  | Fast | 2.69 Hz | 14.7 ± 0.1 ms | 15.0 ± 0.1 ms | +0.82/−0.58, −0.66/+0.88 |
  | Clear | 0.168 Hz | 21.1 ± 3.6 ms | 28.4 ± 3.6 ms | +1.03/−0.72, −0.72/+1.03, feedback, wet high-passed at 800 Hz |

  Checked on the JP's stereo output (`compare/chorus_cmp.py`, detune/mix 64,
  C3): the dry signal stays at unity and the taps add on top, so chorus on
  is about 2.5 dB louder than off, as on the JP. Clear keeps the bass mono
  (side 15 dB down at 141 Hz, a first-order corner near 800 Hz), and its
  taps are 2.7 dB stronger than the effects-program readout. With those,
  left/right correlation matches the JP within 0.1 for every type (Slow
  0.05/0.03, Mid 0.13/0.20, Fast 0.66/0.76, Clear 0.65/0.65), and the
  side/mid balance is within about 1 dB above 300 Hz.

Differences: Stages runs at 31.25 kHz, so the saws are band-limited by
default (closest to how an 88.2 kHz naive saw sounds once its ultrasonic
aliasing is filtered by the DAC and your ears); the JP's 24-bit sum
saturates at high mix and Superstage's doesn't; Superstage has one envelope
for filter and amp (the JP has two with the same timing law); the filter's
self-oscillation at full resonance is not modelled; the chorus runs at 31.25 kHz with a 16-bit line (JP: 88.2
kHz, 14-bit + exponent), Mid's tap A gains are assumed mirrored (its taps
overlap) and Clear's feedback amount (0.25) is estimated from its echoes;
the detune/mix tables were decoded from the JP-8080 firmware (the JP-8000
runs identical supersaw code).

## Levels and tuning

At full volume with default settings the output is about 1.0 V RMS
(Eurorack audio level; a supersaw without resonance peaks just under
±4 V at the default volume). The output is exactly linear up to ±4 V, then a soft
knee keeps it inside the Stages DAC range (±8 V); the JP-8000's output is
clean, and an always-on clipper had been dulling the saw. Tunable constants
in `superstage_engine.h`: `kOutputGain` (0.16: chorus peaks stay under the 4 V limiter knee at the default volume), `kMaxDetuneRatio` (0.110,
from the ROM), `kMixLoudnessDb` (3, measured), `kFilterDrive` (0.25),
and the measured tables `JpCutoffHz`,
`JpFilterQ`, `JpEnvOctaves`, `JpAttackSeconds`, `JpDecayTau` and
`Chorus::Preset`.

## Credits

- **Detune ratios, knob curves, mix law, high-pass:** decoded and measured from the JP-8080 v1.04
  firmware, run in [gearmulator](https://github.com/dsp56300/gearmulator)'s
  JE-8086 emulator (GPL-3; used as a measuring tool only, no code taken).
  The published table `{0, 128, -128, 816, -824, 1408, -1440}` (Giulioz,
  39C3, via [ÜBERSAW](https://github.com/house-of-houses/ubersaw)) was the
  starting point.
- **Supersaw analysis:** Adam Szabo, *How to Emulate the Super Saw* (KTH,
  2010), used to check the ROM-derived curves.
- **Stages** hardware facts and the Ouroboros convention:
  [pichenettes/eurorack](https://github.com/pichenettes/eurorack) by Emilie
  Gillet (MIT).
- **Morph** to "super square": inspired by Acid Rain Technology Chainsaw.
- **Chorus:** measured from the JP-8000 OS 1.05 effects program (Roland's
  free OS update files, run in gearmulator's JE-8086 as a measuring tool).
  No Roland ROM code or data is included; only measured times and gains.

MIT licensed – see [LICENSE](../LICENSE).
