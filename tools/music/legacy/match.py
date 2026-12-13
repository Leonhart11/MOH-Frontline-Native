"""Find where each decoded game music segment sits in the soundtrack tracks.
Takes several 3 s probes per segment, correlates each against every track (4 kHz mono),
and reports the best track, offset and a consistency score."""
import numpy as np, wave, glob, os, sys, json
R = 4000
W = os.path.expanduser('~/w')
tracks = {}
for p in sorted(glob.glob(W + '/ost/*.raw')):
    a = np.fromfile(p, '<i2').astype(np.float32)
    tracks[os.path.basename(p)[:-4]] = a
N = 1 << int(np.ceil(np.log2(max(len(a) for a in tracks.values()) + 3 * R)))
F = {k: np.fft.rfft(a, N) for k, a in tracks.items()}
C2 = {k: np.concatenate([[0], np.cumsum(a.astype(np.float64) ** 2)]) for k, a in tracks.items()}
def load(p):
    w = wave.open(p); ch = w.getnchannels(); sr = w.getframerate()
    a = np.frombuffer(w.readframes(w.getnframes()), '<i2').astype(np.float32).reshape(-1, ch).mean(1)
    # resample sr -> 4000 by FFT-free linear interp after a crude lowpass (box)
    k = max(1, int(sr / R / 1.0))
    a = np.convolve(a, np.ones(k * 2) / (k * 2), 'same')
    t = np.arange(0, len(a) / sr, 1 / R)
    return np.interp(t, np.arange(len(a)) / sr, a).astype(np.float32)
out = {}
files = sorted(glob.glob(W + '/gc/*.wav'))
lo, hi = int(sys.argv[1]), int(sys.argv[2])
for n, p in enumerate(files):
    if not (lo <= n < hi): continue
    s = load(p); L = 3 * R
    if len(s) < L + R: out[os.path.basename(p)] = None; continue
    probes = [int(x) for x in np.linspace(R // 2, len(s) - L - 1, min(5, max(1, len(s) // (6 * R))))]
    res = []
    for q in probes:
        pr = s[q:q + L] - s[q:q + L].mean(); e = np.sqrt((pr ** 2).sum()) + 1e-9
        if e < 1e3: continue
        Pf = np.conj(np.fft.rfft(pr, N))
        best = (0, None, 0)
        for k in tracks:
            c = np.fft.irfft(F[k] * Pf, N)[:len(tracks[k]) - L]
            en = np.sqrt(np.maximum(C2[k][L:L + len(c)] - C2[k][:len(c)], 0)); en = np.maximum(en, 0.2 * np.median(en) + 1.0)
            z = c / (en * e); i = int(np.argmax(z))
            if z[i] > best[0]: best = (float(z[i]), k, (i - q) / R)
        res.append(best)
    out[os.path.basename(p)] = res
    print(n, os.path.basename(p), [(round(a, 2), b, round(c, 2)) for a, b, c in res], flush=True)
json.dump(out, open(W + '/match_%d.json' % lo, 'w'), indent=1)
print('DONE')
