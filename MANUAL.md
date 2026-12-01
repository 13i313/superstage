# Superstage manual

A JP-8000 supersaw voice on the Stages / Steps panel: seven detuned saws per note, chords of up to three notes, the JP's filter, envelope and Super Chorus, plus a scale mode that turns one bass line into a chord progression.

There is also an **[illustrated version of this manual](https://13i313.github.io/superstage/)**, with drawings of each button gesture. It prints on two A4 pages.

- **Pitch:** 0 V = C2.
- **Full build only:** hold buttons 2 + 5 at power-on to switch between Superstage and stock Stages. The module remembers which one.
- **Button timing:** all buttons act when you let go. A *hold* is about 0.8 s.

<img src="docs/panel.svg" alt="Superstage panel layout" width="320">

## The panel

| Column | Knob | Button (tap / hold) | Slider | CV in | Gate in | Output |
|---|---|---|---|---|---|---|
| **1 Pitch** | **Tune** ±12 semitones, stepped | **Octave**: 0 → +1 → +2 → −2 → −1 / hold: **scale mode** | **Detune** | **V/oct** (0 V = C2) | **Gate** (unpatched: the voice drones) | **Mono** |
| **2 Filter** | **Env amount**: centre none, right opens, left closes | **24 / 12 dB** | **Cutoff** | Cutoff | **Accent** | **Pitch** (V/oct) |
| **3 Chord / wave** | **Chord** | **Wave**: saw+saw → saw+square → square+square / hold: **raw saws** | **Resonance** | **Detune** (adds to slider 1) | **Pump** | **End of envelope** |
| **4 Attack / voicing** | **Mix** (side saws) | **Voicing**: root → 1st inv → 2nd inv → open | **Attack** | Attack | **Invert** | **Envelope** 0–8 V |
| **5 Decay** | **Sustain** | **Loop** | **Decay / release** | Decay | **Pitch hold** | **Left** |
| **6 Output / FX** | **High-pass** (off, then 20 Hz–2 kHz) | **Chorus**: off → Slow → Mid → Fast → Clear / hold: **reverb** | **Volume** | **VCA** (adds to volume) | **Legato** | **Right** |

CV inputs add to their slider: 8 V sweeps the full range.

### Column details

**1. Pitch**
- **Tune** moves in semitones. For 0.6 s after each step, LED 1 shows where you are: green on C, yellow on F or G, red elsewhere.
- **Octave:** each tap steps 0 → +1 → +2 → −2 (LED blinks) → −1, then back to 0. At 0 V this covers C0 to C4.
- **Detune** follows the JP-8080's own curve. A slow random drift keeps chords and pads moving.
- **Gate 1** fires the envelope. With nothing patched, the voice drones.
- **Output 1 (mono)** is the sum of L and R with the chorus off. With the chorus on, it carries the left channel, because the chorus taps would cancel in a mono sum.

**2. Filter**
- **Cutoff** and **24 / 12 dB** low-pass. Both are the JP-8000's curves.
- **Env amount** is bipolar. At the centre the envelope doesn't touch the cutoff; turn right to open the filter, left to close it. A small dead zone makes the centre easy to find.
- **Gate 2, accent:** checked at each note-on. If high, that note gets +35 % filter envelope and +3 dB.
- **Output 2, pitch:** the root's V/oct after tune, octave and glide. Use it to make another oscillator follow.

**3. Chord and wave**
- **Chord:** Mono, Major, Minor, Diminished, 5th, m2 + tritone cluster, chromatic cluster.
- **Wave:** saw+saw, saw+square or square+square, all at the same level. **Hold** to turn off anti-aliasing for gritty raw saws. LED 3 then has a short gap once a second.
- **Gate 3, pump:** patch a kick trigger here. Each kick ducks the sound in about 3 ms, and it swells back over 3/4 of the time between kicks, so it follows the tempo by itself. The filter envelope and output 4 duck with it.
- **Output 3:** a 5 V, 5 ms trigger at the end of the release, and at every cycle in loop mode.

**4. Attack and voicing**
- **Mix** sets the level of the side saws, from 0.02× to 1.22× the centre saw (the JP curve). It gets louder as you turn it up, as on the JP.
- **Voicing:** root → 1st inversion → 2nd inversion → open (middle note up an octave). After a tap, LED 4 blinks yellow 1–4 times to show which.
- **Gate 4, invert:** each trigger steps the voicing, like a tap of button 4.
- **Output 4:** the envelope, 0–8 V.

**5. Decay**
- **Loop** (LED green): the envelope repeats, so it becomes an LFO set by attack and decay. With gate 1 patched, it loops while the gate is high.
- **Gate 5, pitch hold:** while this is patched, V/oct is read 1 ms after each trigger and held until the next one. A random CV into V/oct plus a clock here gives stepped notes.
- **Output 5:** left.

**6. Output and effects**
- **High-pass:** fully left is off. From there it sweeps 20 Hz to about 2 kHz.
- **Chorus:** the JP-8000 Super Chorus, measured from the real unit.
- **Reverb:** a dark, grainy lo-fi plate. **Hold** button 6 for 0.8 s for room, or keep holding to 1.6 s for hall. Hold again to turn it off.
- **CV 6, VCA:** adds to the volume slider. Set the slider down and 8 V opens it fully, an extra VCA for an envelope or LFO.
- **Gate 6, legato:** while it's high, pitch glides (~60 ms) and new notes don't restart the envelope.
- **Output 6:** right.

## CV amounts: hold a button and move its slider

Hold button 2–6 and move the slider in the same column. That sets how much the column's CV jack does: **bottom = off, top = full** (the default).

- On buttons 2, 4 and 5 take your time. On buttons 3 and 6, which have a hold function, start moving the slider within about 0.8 s.
- While you set the amount, the slider LED's brightness shows it. The button's own action is skipped.
- The slider's normal setting stays where it was. After you let go of the button, the slider takes over again once it passes back through its old position, so nothing jumps.
- Any jack set below full flips its slider LED briefly every 2 s, so you can see which ones are turned down.
- The amounts are saved on the module.

The amount only matters when a cable is patched into that CV jack. V/oct (column 1) is always at full.

## Scale mode

Play one V/oct line and get a chord progression in a key.

1. Set the chord knob to **Major** (major key), **Minor** (natural minor) or **Dim** (harmonic minor).
2. Play the key's root note: let it drone, or hold it on V/oct.
3. **Hold button 1** until LED 1 flickers for a second. The key is now locked to that note.
4. Play a line into V/oct. Each note snaps into the key and plays its own chord.

**Example:** drone on D, chord knob on Minor.

| Note in | D | E | F | G | A | B♭ | C |
|---|---|---|---|---|---|---|---|
| Chord | Dm | E° | F | Gm | Am | B♭ | C |

| Chord knob | Chords on degrees 1–7 |
|---|---|
| Major | I ii iii IV V vi vii° |
| Minor | i ii° III iv v VI VII |
| Dim | i ii° III+ iv **V** VI vii° (harmonic minor) |

- Notes outside the key snap down to the nearest scale note.
- Diminished (°) and augmented (+) chords play root, third and octave, because their tritone beats harshly across seven detuned saws.
- The **tune knob** now moves by scale degree (7 steps = an octave) and can't leave the key. In D minor, one step up turns Dm into E°, then F, then Gm.
- While scale mode is on, LED 4 shows the chord playing, with a quick green → yellow → red sweep every 2 s.
- **To change key:** hold button 1 (LED 1 goes dark for a second), play the new root, then hold button 1 again.
- Mono, 5th and the clusters keep their own shape and just snap the root into the key.

## Lights

| LED | Shows | Brief flashes |
|---|---|---|
| 1 Octave | off 0 · green +1 · yellow +2 · red −1 · blinking red −2 | Scale mode on: 1 s flicker; off: 1 s dark. After a tune step: green C, yellow F / G, red elsewhere |
| 2 Filter | green 24 dB · yellow 12 dB | |
| 3 Wave | green saw+saw · yellow saw+square · red square+square | Gap once a second: raw saws |
| 4 Chord | off Mono · green Major · red Minor · yellow Dim · green/yellow 5th · red/yellow m2 + tritone · red/green chromatic | 1–4 yellow blinks after a tap: the voicing. Scale mode: green → yellow → red sweep every 2 s |
| 5 Loop | green: on | |
| 6 Chorus | off · green Slow · yellow Mid · red Fast · green/yellow Clear | Reverb on: 1 red flash a second = room, 2 = hall (yellow on Fast) |
| Sliders | 1 gate · 2 filter env moving · 3 accented note · 4 attack or pump · 5 decay / release · 6 high-pass on | While setting a CV amount: brightness = amount. Below full: a quick flip every 2 s |

## Patch ideas

| Patch | Try |
|---|---|
| **Supersaw lead:** V/oct → CV 1, gate → gate 1, outputs 5 + 6 → mixer | Detune at half, mix up, chorus Mid |
| **Pluck:** same patch | Sustain 0, decay low, cutoff low, env knob right, 24 dB. Gate 2 for accents |
| **Chord progression:** bass line V/oct → CV 1, clock → gate 5 | Chord knob Minor, drone the root, hold button 1 |
| **Trance pump:** kick trigger → gate 3 | It follows the kick tempo by itself |
| **Extra VCA:** envelope or LFO → CV 6 | Volume slider down |
| **Moving inversions:** trigger track → gate 4 | Each pulse steps root → 1st → 2nd → open |

## Reference

- **Saved at power-off:** octave, filter slope, wave, chorus (Clear comes back as Slow) and CV amounts.
- **Reset at power-on:** voicing, loop, scale mode, raw saws and reverb. Rack saves everything with the patch.
- **Output level:** about 5–6 V peak with the chorus on, soft-limited above ±4 V.
- **CPU:** if the processor runs short of time (for example, very high chords with square waves and hall reverb), Superstage drops some of the detuned saws (keeping the level the same) and, as a last step, fades out the reverb, instead of crackling.

How close it is to a real JP-8000, and how that was measured: [docs/TECHNICAL.md](docs/TECHNICAL.md).
