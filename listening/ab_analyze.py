# Objective A/B comparison of the listening pairs (A = JP-8000, B = Superstage).
#   python ab_analyze.py            (run from superstage/listening)
# Writes analysis/<pair>.png and prints the numbers.
import glob
import os
import struct

import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

FMAX = 15000.0           # Superstage's band (31.25 kHz rate)
F0 = 130.8128            # C3


def read_wav(path):
    b = open(path, 'rb').read()
    pos = 12
    while pos < len(b) - 8:
        cid, size = b[pos:pos + 4], struct.unpack('<I', b[pos + 4:pos + 8])[0]
        if cid == b'fmt ': fmt = struct.unpack('<HHIIHH', b[pos + 8:pos + 24])
        if cid == b'data': data = b[pos + 8:pos + 8 + size]
        pos += 8 + size + (size & 1)
    x = np.frombuffer(data, dtype='<i2').astype(float) / 32768.0
    return x.reshape(-1, fmt[1]).mean(1), fmt[2]


def stft_db(x, sr, win_s=0.046, hop_s=0.01):
    n = int(win_s * sr); hop = int(hop_s * sr); w = np.hanning(n)  # same window time for both rates
    frames = [x[i:i + n] * w for i in range(0, len(x) - n, hop)]
    S = np.abs(np.fft.rfft(frames, axis=1)) ** 2
    f = np.fft.rfftfreq(n, 1 / sr)
    return f, np.arange(len(frames)) * hop_s, S


def bands(f, P):
    edges = 2 ** np.arange(np.log2(40), np.log2(FMAX), 1 / 3)
    out = []
    for lo, hi in zip(edges[:-1], edges[1:]):
        m = (f >= lo) & (f < hi)
        out.append(P[..., m].sum(-1))
    return np.sqrt(edges[:-1] * edges[1:]), np.array(out).T


def one_cycle(x, sr, t=0.5, n=256):
    # average of 8 consecutive periods, phase-aligned at the saw's reset
    per = sr / F0
    i0 = int(t * sr)
    seg = x[i0:i0 + int(per * 12)]
    d = np.diff(seg)
    start = int(np.argmin(d[:int(per) + 2])) + 1     # the falling edge
    cyc = []
    for k in range(8):
        a = start + k * per
        idx = a + np.arange(n) * per / n
        cyc.append(np.interp(idx, np.arange(len(seg)), seg))
    c = np.mean(cyc, 0)
    c -= c.mean()
    return c / (np.abs(c).max() + 1e-12)


os.makedirs('analysis', exist_ok=True)
for a_path in sorted(glob.glob('*_A_JP8000.wav')):
    name = a_path.replace('_A_JP8000.wav', '')
    a, sra = read_wav(a_path)
    b, srb = read_wav(name + '_B_Superstage.wav')
    fa, ta, Sa = stft_db(a, sra); fb, tb, Sb = stft_db(b, srb)
    n = min(len(ta), len(tb)); Sa, Sb, t = Sa[:n], Sb[:n], ta[:n]
    # long-term third-octave spectra (pads: steady part; plucks: whole note)
    cb, Ba = bands(fa, Sa); _, Bb = bands(fb, Sb)
    la = 10 * np.log10(Ba.mean(0) + 1e-20); lb = 10 * np.log10(Bb.mean(0) + 1e-20)
    off = np.median(lb - la)          # overall level offset
    d = lb - la - off
    # level and brightness over time
    ea = 10 * np.log10(Sa.sum(1) + 1e-20); eb = 10 * np.log10(Sb.sum(1) + 1e-20)
    ea -= ea.max(); eb -= eb.max()
    ma = fa <= FMAX; mb = fb <= FMAX
    ca = (Sa[:, ma] * fa[ma]).sum(1) / (Sa[:, ma].sum(1) + 1e-20)
    cbr = (Sb[:, mb] * fb[mb]).sum(1) / (Sb[:, mb].sum(1) + 1e-20)
    live = (ea > -30) & (eb > -30)
    # motion: level fluctuation in the steady part (pads) at 2-20 Hz
    def motion(e):
        seg = e[int(0.2 / 0.01):]
        seg = seg - np.convolve(seg, np.ones(25) / 25, mode='same')
        sp = np.abs(np.fft.rfft(seg[12:-12])); fr = np.fft.rfftfreq(len(seg[12:-12]), 0.01)
        m = (fr > 1) & (fr < 20)
        return seg[12:-12].std(), fr[m][np.argmax(sp[m])]
    pad = 'pad' in name or 'wide' in name
    print('== ' + name)
    print('  third-octave spectrum B-A (after %.1f dB level offset):' % off)
    print('   ' + ' '.join('%5.0f' % c for c in cb))
    print('   ' + ' '.join('%+5.1f' % v for v in d))
    print('  mean |diff| below 1 kHz %.2f dB, 1-5 kHz %.2f dB, 5-15 kHz %.2f dB' % (
        np.abs(d[cb < 1000]).mean(), np.abs(d[(cb >= 1000) & (cb < 5000)]).mean(), np.abs(d[cb >= 5000]).mean()))
    print('  level envelope |B-A| %.2f dB (rms over the note), brightness: A %.0f Hz vs B %.0f Hz (median), rms diff %.0f Hz' % (
        np.sqrt(((eb - ea)[live] ** 2).mean()), np.median(ca[live]), np.median(cbr[live]),
        np.sqrt(((cbr - ca)[live] ** 2).mean())))
    if pad:
        sa, fa_m = motion(ea); sb, fb_m = motion(eb)
        print('  motion (level wobble from beating): A %.2f dB @ %.1f Hz, B %.2f dB @ %.1f Hz' % (sa, fa_m, sb, fb_m))
    else:
        for tt in (0.05, 0.2, 0.5):
            k = int(tt / 0.01)
            print('  at %.2f s: level A %+.1f B %+.1f dB, brightness A %.0f B %.0f Hz' % (tt, ea[k], eb[k], ca[k], cbr[k]))
    wa = one_cycle(a, sra); wb = one_cycle(b, srb)
    corr = np.corrcoef(wa, wb)[0, 1]
    crest = lambda x: 20 * np.log10(np.abs(x).max() / np.sqrt((x ** 2).mean()))
    print('  waveform: one-cycle correlation %.3f, crest factor A %.1f dB, B %.1f dB' % (
        corr, crest(a[int(0.2 * sra):int(1.0 * sra)]), crest(b[int(0.2 * srb):int(1.0 * srb)])))

    fig, ax = plt.subplots(3, 2, figsize=(13, 11))
    for k, (S, f, title) in enumerate(((Sa, fa, 'A  JP-8000'), (Sb, fb, 'B  Superstage'))):
        m = f <= FMAX
        img = 10 * np.log10(S[:, m].T + 1e-20)
        img -= img.max()
        ax[0, k].imshow(img, origin='lower', aspect='auto', vmin=-80, vmax=0, cmap='magma',
                        extent=[0, t[-1], 0, f[m][-1] / 1000])
        ax[0, k].set_title(title + ' spectrogram'); ax[0, k].set_xlabel('s'); ax[0, k].set_ylabel('kHz')
        ax[0, k].set_ylim(0, 8)
    ax[1, 0].semilogx(cb, la - la.max(), label='A JP-8000'); ax[1, 0].semilogx(cb, lb - off - la.max(), '--', label='B Superstage')
    ax[1, 0].set_title('Long-term spectrum (third octaves, level-matched)'); ax[1, 0].set_xlabel('Hz'); ax[1, 0].set_ylabel('dB'); ax[1, 0].legend()
    ax[1, 1].semilogx(cb, d); ax[1, 1].axhline(0, color='k', lw=0.5)
    ax[1, 1].set_title('Difference B - A'); ax[1, 1].set_xlabel('Hz'); ax[1, 1].set_ylabel('dB'); ax[1, 1].set_ylim(-6, 6)
    ax[2, 0].plot(t, ea, label='A level'); ax[2, 0].plot(t, eb, '--', label='B level')
    ax2 = ax[2, 0].twinx(); ax2.plot(t, ca, color='C2', alpha=0.6, label='A brightness'); ax2.plot(t, cbr, '--', color='C3', alpha=0.6, label='B brightness')
    ax2.set_ylabel('centroid Hz'); ax[2, 0].set_ylabel('dB'); ax[2, 0].set_xlabel('s'); ax[2, 0].set_title('Level and brightness over time')
    ax[2, 0].legend(loc='lower left'); ax2.legend(loc='upper right')
    ph = np.arange(len(wa)) / len(wa)
    ax[2, 1].plot(ph, wa, label='A'); ax[2, 1].plot(ph, wb, '--', label='B')
    ax[2, 1].set_title('One cycle at 0.5 s (corr %.3f)' % corr); ax[2, 1].legend()
    fig.suptitle(name); fig.tight_layout()
    fig.savefig('analysis/%s.png' % name, dpi=90); plt.close(fig)
