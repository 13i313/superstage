# JP-8000 comparison bench

`bench.py` compares Superstage with real JP-8000 renders (OS 1.05 in the
JE-8086 emulator, made with `Modules/JE8086/build/espdump/espdump` and
sysex-built test patches, see `Modules/JE8086/FINDINGS.md`).

```bash
g++ -std=c++11 -O2 -Isrc test/compare_render.cpp -o /tmp/compare_render
```

```bash
python compare/bench.py JP_RENDER_DIR OUT_DIR /tmp/compare_render
```

Instruments (`instruments.py`): Welch spectrum, octave smoothing, a cutoff
tracker (fits the low-pass corner every 10 ms) and harmonic levels.
Sections: static cutoff, filter-envelope sweeps, resonance responses
(dense supersaw on C1), supersaw ensembles (six notes per setting, started
at different times, averaged; single notes depend on where the slow beats
are), and the spectra of the listening pairs. Superstage renders get a
3 s pre-roll (`SS_PREROLL`), like the JP's idle time before each note. Compare spectra with equal window *times* at both
sample rates, and judge single-saw (detune 0) spectra loosely: their quiet
side saws make them vary ±2 dB with note timing on both instruments.

## Chorus

`chorus_cmp.py` compares the JP's Super Chorus types with Superstage's
chorus modes on stereo output: left/right correlation, level against chorus
off, side/mid per octave and the mid's tone change against dry.

JP renders (JE8086 folder; `mk` builds the sysex list for patch indices as in
the main bench, with chorus type `3d` = 00..03 and level `3e` = 7f, or
`3e=00` for off) go to `off.wav` and `t0.wav`..`t3.wav`, 12 s at C3 with
detune/mix 64. Superstage renders are interleaved stereo:

```bash
for t in 0 1 2 3 4; do SS_STEREO=1 SS_CHORUS=$t SS_PREROLL=2 /tmp/compare_render 64 64 0 12 OUT/c$t.f32; done
```

```bash
python compare/chorus_cmp.py JP_CHORUS_DIR OUT
```

The "wobble" rate is dominated by the supersaw's own beating and is not a
reliable LFO reading; the chorus LFO rates come from the effects program.

## Notes on single notes

The JP's own harmonic levels vary by up to ~3 dB per harmonic between
renders with equivalent settings, even at mix 0 (the quiet side saws still
beat against the centre). A single pluck's low-band tilt is therefore not
a model error by itself; compare ensembles or steady sweeps.
