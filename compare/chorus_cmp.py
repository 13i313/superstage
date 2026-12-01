# Chorus comparison: JP-8000 Super Chorus types vs Superstage chorus modes.
#   python chorus_cmp.py JP_CHORUS_DIR SS_CHORUS_DIR
# JP: off.wav, t0..t3.wav (stereo float, 88.2 kHz, detune/mix 64, C3, 12 s)
# SS: c0..c4.f32 (interleaved stereo, 31.25 kHz)
import struct
import sys

import numpy as np


def read_stereo(path):
    if path.endswith('.f32'):
        return np.fromfile(path, dtype=np.float32).astype(float).reshape(-1, 2), 31250
    b = open(path, 'rb').read(); pos = 12
    while pos < len(b) - 8:
        cid, size = b[pos:pos + 4], struct.unpack('<I', b[pos + 4:pos + 8])[0]
        if cid == b'fmt ': fmt = struct.unpack('<HHIIHH', b[pos + 8:pos + 24])
        if cid == b'data': data = b[pos + 8:pos + 8 + size]
        pos += 8 + size + (size & 1)
    return np.frombuffer(data, dtype=np.float32).astype(float).reshape(-1, fmt[1]), fmt[2]


def measure(x, sr):
    o = int(np.nonzero(np.abs(x[:, 0]) > np.abs(x[:, 0]).max() * 0.02)[0][0])
    x = x[o + sr:o + 11 * sr]
    m = (x[:, 0] + x[:, 1]) / 2; s = (x[:, 0] - x[:, 1]) / 2
    corr = np.corrcoef(x[:, 0], x[:, 1])[0, 1]
    lvl = 10 * np.log10((x ** 2).mean())
    # side / mid per third octave
    n = int(0.1 * sr); w = np.hanning(n)
    fr = np.fft.rfftfreq(n, 1 / sr)
    Fm = np.abs(np.fft.rfft([m[i:i + n] * w for i in range(0, len(m) - n, n // 2)], axis=1)) ** 2
    Fs = np.abs(np.fft.rfft([s[i:i + n] * w for i in range(0, len(s) - n, n // 2)], axis=1)) ** 2
    edges = 2 ** np.arange(np.log2(100), np.log2(12000), 1)
    sm = []
    for a, b in zip(edges[:-1], edges[1:]):
        k = (fr >= a) & (fr < b)
        sm.append(10 * np.log10(Fs[:, k].sum() / Fm[:, k].sum() + 1e-12))
    # modulation: side energy 1-4 kHz over time (hop 50 ms), its strongest rate
    k = (fr >= 1000) & (fr < 4000)
    e = 10 * np.log10(Fs[:, k].sum(1) / (Fm[:, k].sum(1) + 1e-20) + 1e-12)
    e -= np.convolve(e, np.ones(41) / 41, mode='same')
    e = e[20:-20]
    sp = np.abs(np.fft.rfft(e * np.hanning(len(e)))); mf = np.fft.rfftfreq(len(e), 0.05)
    q = (mf > 0.1) & (mf < 9)
    # mid spectrum, for the tone change of the effect
    Pm = Fm.mean(0)
    return dict(corr=corr, lvl=lvl, sm=np.array(sm), rate=mf[q][np.argmax(sp[q])], wob=e.std(),
                fr=fr, Pm=Pm, cen=np.sqrt(edges[:-1] * edges[1:]))


jd, sd = sys.argv[1], sys.argv[2]
J = {'off': measure(*read_stereo(jd + '/off.wav'))}
S = {'off': measure(*read_stereo(sd + '/c0.f32'))}
names = ['Slow', 'Mid', 'Fast', 'Clear']
for t in range(4):
    J[names[t]] = measure(*read_stereo(jd + '/t%d.wav' % t))
    S[names[t]] = measure(*read_stereo(sd + '/c%d.f32' % (t + 1)))
print('octave centres  ' + ' '.join('%6.0f' % c for c in J['off']['cen']))
for k in ['off'] + names:
    j, s = J[k], S[k]
    print('%-5s JP corr %+.2f  level %+5.1f dB  side/mid wobble %.2f dB @ %.2f Hz' % (
        k, j['corr'], j['lvl'] - J['off']['lvl'], j['wob'], j['rate']))
    print('      SS corr %+.2f  level %+5.1f dB  side/mid wobble %.2f dB @ %.2f Hz' % (
        s['corr'], s['lvl'] - S['off']['lvl'], s['wob'], s['rate']))
    print('      side/mid JP ' + ' '.join('%+6.1f' % v for v in j['sm']))
    print('      side/mid SS ' + ' '.join('%+6.1f' % v for v in s['sm']))
    if k != 'off':
        # mid tone change re dry, octave bands
        def band(d, ref):
            return np.array([10 * np.log10(d['Pm'][(d['fr'] >= a) & (d['fr'] < b)].sum() /
                                            ref['Pm'][(ref['fr'] >= a) & (ref['fr'] < b)].sum())
                             for a, b in zip(2 ** np.arange(np.log2(100), np.log2(12000), 1)[:-1],
                                             2 ** np.arange(np.log2(100), np.log2(12000), 1)[1:])])
        bj = band(j, J['off']); bs = band(s, S['off'])
        print('      mid re dry JP ' + ' '.join('%+6.1f' % v for v in bj))
        print('      mid re dry SS ' + ' '.join('%+6.1f' % v for v in bs))
