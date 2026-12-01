# Measuring instruments shared by the JP-8000 / Superstage comparison bench.
import struct
import numpy as np

def read_audio(path):
    """WAV (espdump float or 16-bit) or Superstage .f32 (mono 31.25 kHz)."""
    if path.endswith('.f32'):
        return np.fromfile(path, dtype=np.float32).astype(float), 31250
    b = open(path, 'rb').read(); pos = 12
    while pos < len(b) - 8:
        cid, size = b[pos:pos + 4], struct.unpack('<I', b[pos + 4:pos + 8])[0]
        if cid == b'fmt ': fmt = struct.unpack('<HHIIHH', b[pos + 8:pos + 24])
        if cid == b'data': data = b[pos + 8:pos + 8 + size]
        pos += 8 + size + (size & 1)
    dt = np.float32 if fmt[5] == 32 else np.int16
    x = np.frombuffer(data, dtype=dt).astype(float)
    if dt == np.int16: x /= 32768.0
    return x.reshape(-1, fmt[1]).mean(1), fmt[2]

def onset(x, frac=0.02):
    return int(np.nonzero(np.abs(x) > np.abs(x).max() * frac)[0][0])

def psd(x, sr, n):
    w = np.hanning(n); segs = [x[i:i + n] * w for i in range(0, len(x) - n, n // 2)]
    return np.fft.rfftfreq(n, 1 / sr), np.mean([np.abs(np.fft.rfft(s)) ** 2 for s in segs], 0)

def smooth_oct(f, P, oct=1 / 6):
    out = np.empty_like(P); lf = np.log2(np.maximum(f, 1e-9))
    for i in range(len(f)):
        m = np.abs(lf - lf[i]) <= oct / 2
        out[i] = P[m].mean()
    return out

def lp2_db(f, fc, Q):
    r = f / fc
    return -10 * np.log10((1 - r ** 2) ** 2 + (r / Q) ** 2)

def track_cutoff(x, sr, ref_f, ref_P, start, win=0.03, hop=0.01, dur=2.0, Q=0.95, fmax=14000, sections=1):
    """Fits the corner of a low-pass (sections x 2-pole, Q) every hop."""
    n = int(win * sr); out = []
    fgrid = np.fft.rfftfreq(n, 1 / sr)
    ref = np.interp(fgrid, ref_f, ref_P)
    sel = (fgrid > 60) & (fgrid < fmax)
    lfc_grid = np.arange(5.0, np.log2(fmax), 0.01)
    for k in range(int(dur / hop)):
        i = start + int(k * hop * sr)
        seg = x[i:i + n]
        if len(seg) < n: break
        P = np.abs(np.fft.rfft(seg * np.hanning(n))) ** 2
        H = 10 * np.log10(smooth_oct(fgrid, P / (ref + 1e-30), 1 / 3)[sel] + 1e-30)
        best = None
        for lfc in lfc_grid:
            pred = sections * lp2_db(fgrid[sel], 2 ** lfc, Q)
            g = np.median(H - pred)
            ok = (pred + g) > -45
            e = ((pred[ok] + g - H[ok]) ** 2).mean()
            if best is None or e < best[0]: best = (e, lfc)
        out.append(best[1])
    return np.arange(len(out)) * hop, np.array(out)

def band_envelope_db(x, sr, lo=None, hi=None, hop_s=0.005, win_s=0.02):
    """Level (dB) every hop of the whole signal, or of one band [lo, hi] Hz."""
    if lo is not None:
        X = np.fft.rfft(x); f = np.fft.rfftfreq(len(x), 1 / sr)
        X[(f < lo) | (f > hi)] = 0
        x = np.fft.irfft(X, len(x))
    n = int(win_s * sr); hop = int(hop_s * sr)
    e = np.array([np.sqrt((x[i:i + n] ** 2).mean()) for i in range(0, len(x) - n, hop)])
    return 20 * np.log10(e + 1e-12)

def modulation(e_db, hop_s=0.005):
    """Std of the level (dB, slow trend removed) and its spectrum 0.3-30 Hz."""
    k = int(0.5 / hop_s)
    trend = np.convolve(e_db, np.ones(k) / k, mode='same')
    d = (e_db - trend)[k:-k]
    sp = np.abs(np.fft.rfft(d * np.hanning(len(d)))) ** 2
    f = np.fft.rfftfreq(len(d), hop_s)
    return d.std(), f, sp
