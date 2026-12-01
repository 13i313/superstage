# JP-8000 vs Superstage comparison bench.
#   python bench.py JP_DIR SCRATCH_DIR RENDERER
# JP_DIR: the JP-8000 renders (made with JE8086/build/espdump, see FINDINGS);
# RENDERER: the compiled test/compare_render. Re-renders Superstage for each
# case and prints the differences measured by the instruments.
import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
from instruments import read_audio, onset, psd, smooth_oct, track_cutoff  # noqa: E402

JP, OUT, REN = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(OUT, exist_ok=True)
CUT = [4.2, 5.56, 6.90, 8.28, 9.62, 10.98, 12.50, 14.0, 15.0]
KNOB = [0, 16, 32, 48, 64, 80, 96, 112, 127]


def ss(name, detune, mix, seconds, cutoff=1.0, reso=0.0, env=0.5, decay=0.5, **env_vars):
    path = os.path.join(OUT, name + '.f32')
    env_all = dict(os.environ)
    # the JP's counters have run for seconds before every measured note
    env_all.setdefault('SS_PREROLL', '3')
    env_all.update({k: str(v) for k, v in env_vars.items()})
    subprocess.run([REN, str(detune), str(mix), '0', str(seconds), path, str(cutoff), str(reso), str(env), str(decay)],
                   check=True, env=env_all)
    return read_audio(path)


def harmonics(x, sr, f0, n=24):
    X = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2; f = np.fft.rfftfreq(len(x), 1 / sr)
    b = np.array([X[(f > (h - .5) * f0) & (f < (h + .5) * f0)].sum() for h in range(1, n + 1)])
    return 10 * np.log10(b / b[0] + 1e-30), 10 * np.log10(b.sum())


summary = []
C1 = dict(SS_CV=-0.125)  # -1 V from C2

# 1. static cutoff (12 dB, dense supersaw on C1)
xj, srj = read_audio(JP + '/ftrack/open.wav'); jf, jP = psd(xj[srj:3 * srj], srj, int(0.03 * srj))
xs, srs = ss('open12', 127, 127, 4, SS_12DB=1, **C1); sf, sP = psd(xs[srs:3 * srs], srs, int(0.03 * srs))
print('1. static cutoff (12 dB): knob, JP Hz, Superstage Hz, diff (oct)')
errs = []
for c in (64, 80, 96, 104, 112):
    y, _ = read_audio(JP + '/ftrack/st%d.wav' % c)
    _, lj = track_cutoff(y, srj, jf, jP, onset(y) + srj // 2, dur=0.3)
    z, _ = ss('st%d' % c, 127, 127, 2, cutoff=c / 127, SS_12DB=1, **C1)
    _, ls = track_cutoff(z, srs, sf, sP, onset(z) + srs // 2, dur=0.3)
    d = np.median(ls) - np.median(lj); errs.append(abs(d))
    print('   %3d  %6.0f  %6.0f  %+.2f' % (c, 2 ** np.median(lj), 2 ** np.median(ls), d))
summary.append(('static cutoff, mean |oct|', np.mean(errs)))

# 2. filter envelope sweeps (decay 32..104, depth +48, cutoff 32). Scored
# where the JP's sweep is above 2.2 octaves, before it first falls into the
# tracker's noise floor near the base cutoff.
print('2. filter envelope sweep: octaves above base at 0.02/0.05/0.1/0.2/0.3/0.5/0.8 s')
errs = []
ts = (0.02, 0.05, 0.1, 0.2, 0.3, 0.5, 0.8)
b = np.log2(120)
for dk in (32, 40, 48, 56, 64, 72, 80, 88, 96, 104):
    y, _ = read_audio(JP + '/ftrack/fd%d.wav' % dk); _, lj = track_cutoff(y, srj, jf, jP, onset(y), dur=1.0)
    z, _ = ss('fd%d' % dk, 127, 127, 2, cutoff=32 / 127, env=0.8845, decay=dk / 127, SS_12DB=1, SS_SUSTAIN=0, **C1)
    _, ls = track_cutoff(z, srs, sf, sP, onset(z), dur=1.0)
    lj = np.array(lj) - b; ls = np.array(ls) - b
    end = int(np.argmax(lj < 2.2)) or len(lj)
    e = np.abs(ls[:end] - lj[:end]); errs.append(e.mean())
    a = [lj[int(t / 0.01)] for t in ts]; s_ = [ls[int(t / 0.01)] for t in ts]
    print('   decay %3d JP ' % dk + ' '.join('%5.2f' % v for v in a) + '   mean |diff| %.2f' % e.mean())
    print('             SS ' + ' '.join('%5.2f' % v for v in s_))
summary.append(('filter env sweep, mean |oct|', np.mean(errs)))

# 3. resonance responses (dense, cutoff 64)
print('3. resonance response at 200/400/800/1600/3200/6400 Hz (dB re open)')
def mid(x, sr):  # the sustained part only (no onset, no note-off click)
    return x[int(0.3 * sr):int(3.9 * sr)]
fj8, rj8 = psd(mid(read_audio(JP + '/dense/open.wav')[0], 88200), 88200, 8192)
xo, _ = ss('dopen', 127, 127, 4, SS_VOLUME=0.1, **C1); fo, ro = psd(mid(xo, 31250), 31250, 2048)
errs = []
for slope in ('24', '12'):
    for r in (0, 32, 64, 96, 112):
        _, pj = psd(mid(read_audio(JP + '/dense/r%s_%d.wav' % (slope, r))[0], 88200), 88200, 8192)
        Hj = 10 * np.log10(smooth_oct(fj8, pj / rj8, 1 / 6))
        kw = dict(SS_VOLUME=0.1, **C1)
        if slope == '12': kw['SS_12DB'] = 1
        zs, _ = ss('r%s_%d' % (slope, r), 127, 127, 4, cutoff=64 / 127, reso=r / 127, **kw)
        _, ps = psd(mid(zs, 31250), 31250, 2048); Hs = 10 * np.log10(smooth_oct(fo, ps / ro, 1 / 6))
        pts = (200, 400, 800, 1600, 3200, 6400)
        a = [Hj[np.argmin(abs(fj8 - q))] for q in pts]; s_ = [Hs[np.argmin(abs(fo - q))] for q in pts]
        errs += [abs(p - q) for p, q in zip(a, s_) if p > -40]
        print('   %s dB r%3d JP ' % (slope, r) + ' '.join('%+6.1f' % v for v in a))
        print('              SS ' + ' '.join('%+6.1f' % v for v in s_))
summary.append(('resonance response, mean |dB|', np.mean(errs)))

# 3b. high resonance, total level re the open filter (narrow peaks hide in
# smoothed spectra; the ringing energy shows in the level)
print('3b. high resonance: output level re open filter (JP / SS)')
errs = []
ro_j = np.sqrt((mid(read_audio(JP + '/dense/open.wav')[0], 88200) ** 2).mean())
ro_s = np.sqrt((mid(xo, 31250) ** 2).mean())
for slope in ('24', '12'):
    for r in (112, 120, 127):
        xj = mid(read_audio(JP + '/dense/r%s_%d.wav' % (slope, r))[0], 88200)
        kw = dict(SS_VOLUME=0.1, **C1)
        if slope == '12': kw['SS_12DB'] = 1
        zs, _ = ss('hr%s_%d' % (slope, r), 127, 127, 4, cutoff=64 / 127, reso=r / 127, **kw)
        lj = 20 * np.log10(np.sqrt((xj ** 2).mean()) / ro_j); ls = 20 * np.log10(np.sqrt((mid(zs, 31250) ** 2).mean()) / ro_s)
        errs.append(abs(ls - lj))
        print('   %s dB r%3d  %+5.1f / %+5.1f' % (slope, r, lj, ls))
summary.append(('high-resonance level, mean |dB|', np.mean(errs)))

# 4. supersaw ensembles (open filter, C3): six JP notes started at different
# times vs six Superstage notes with different idle times; harmonic levels
# and loudness averaged over 4.5 s per note and over the notes (single notes
# depend on where the slow beats happen to be).
print('4. supersaw ensembles: mean |dB| harmonics 2-12 / 13-24, loudness re detune/mix 64 (JP / SS)')
errs = []; loud = []; ref = None
for v in (64, 96, 127):
    hj_all, hs_all, lj_all, ls_all = [], [], [], []
    for i in range(6):
        jp, sr = read_audio(JP + '/motion/m%d_%d.wav' % (v, i)); o = onset(jp); x = jp[o + int(0.3 * sr):o + int(4.8 * sr)]
        z, _ = ss('ens_%d_%d' % (v, i), v, v, 5, SS_SEED=i * 7 + 3, SS_PREROLL=1.0 + 0.37 * i)
        o = onset(z); y = z[o + int(0.3 * 31250):o + int(4.8 * 31250)]
        hj, lj = harmonics(x, sr, 130.8128); hs, ls = harmonics(y, 31250, 130.8128)
        hj_all.append(hj); hs_all.append(hs); lj_all.append(lj); ls_all.append(ls)
    hj = np.mean(hj_all, 0); hs = np.mean(hs_all, 0); lj = np.mean(lj_all); ls = np.mean(ls_all)
    if ref is None: ref = (lj, ls)
    e1 = np.abs(hs[1:12] - hj[1:12]).mean(); e2 = np.abs(hs[12:24] - hj[12:24]).mean()
    errs += [e1, e2]; loud.append(abs((ls - ref[1]) - (lj - ref[0])))
    print('   %3d  %.2f / %.2f   loud %+.1f / %+.1f' % (v, e1, e2, lj - ref[0], ls - ref[1]))
summary.append(('supersaw harmonics (ensembles), mean |dB|', np.mean(errs)))
summary.append(('loudness 64->96->127, mean |dB|', np.mean(loud)))

# 5. long-term spectra of the listening pairs
print('5. third-octave spectra, listening pairs (mean |dB| <1k / 1-5k / 5-11k)')
errs = []
pairs = (('pad', JP + '/saw/d64m64.wav', dict(d=64, m=64, s=1.6), {}),
         ('wide', JP + '/saw/d127m127.wav', dict(d=127, m=127, s=1.6), {}),
         ('pluck', JP + '/pluck/pluck.wav', dict(d=64, m=64, s=2, cutoff=32 / 127, reso=32 / 127, env=0.8845, decay=64 / 127), dict(SS_SUSTAIN=0)),
         ('pluck1', JP + '/pluck/pluck1.wav', dict(d=0, m=0, s=2, cutoff=32 / 127, reso=32 / 127, env=0.8845, decay=64 / 127), dict(SS_SUSTAIN=0)))
for name, jpath, p, ev in pairs:
    jp, sr = read_audio(jpath); o = onset(jp); jp = jp[o:o + int(1.4 * sr)]
    z, _ = ss('ab_' + name, p['d'], p['m'], p['s'], cutoff=p.get('cutoff', 1.0), reso=p.get('reso', 0.0),
              env=p.get('env', 0.5), decay=p.get('decay', 0.5), **ev)
    o = onset(z); z = z[o:o + int(1.4 * 31250)]
    fa, Pa = psd(jp, sr, int(0.1 * sr)); fb, Pb = psd(z, 31250, int(0.1 * 31250))  # equal window time
    edges = 2 ** np.arange(np.log2(100), np.log2(11500), 1 / 3)
    la = np.array([Pa[(fa >= a) & (fa < b)].sum() / max(1, ((fa >= a) & (fa < b)).sum()) for a, b in zip(edges[:-1], edges[1:])])
    lb = np.array([Pb[(fb >= a) & (fb < b)].sum() / max(1, ((fb >= a) & (fb < b)).sum()) for a, b in zip(edges[:-1], edges[1:])])
    cen = np.sqrt(edges[:-1] * edges[1:])
    dd = 10 * np.log10(lb / la); dd -= np.median(dd)
    e = (np.abs(dd[cen < 1000]).mean(), np.abs(dd[(cen >= 1000) & (cen < 5000)]).mean(), np.abs(dd[cen >= 5000]).mean())
    errs += list(e)
    print('   %-6s %.2f / %.2f / %.2f   (5-11k: %s)' % (name, e[0], e[1], e[2], ' '.join('%+.1f' % v for v in dd[cen >= 5000])))
summary.append(('listening pairs spectra, mean |dB|', np.mean(errs)))

print('\nSUMMARY')
for k, v in summary:
    print('  %-42s %.2f' % (k, v))
