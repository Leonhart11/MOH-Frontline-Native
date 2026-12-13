"""Build the HQ music data for the module (kit/module-src/mod/mohf_music.c).

For every game music piece that match.py found in the soundtrack:
  - line the soundtrack up with the game's piece to the sample (22050 Hz, the game's stream rate),
  - match its level, and keep the game's own audio where the soundtrack doesn't have that part
    (crossfaded), so the module can replace the whole piece,
  - write <out>/<name>.pcm (16-bit stereo, 22050 Hz, same length as the game's piece).
Then write <out>/index.bin: the first 32 bytes of every block's channel data (what the game's decoder is
handed) -> piece, channel and sample position, so the module can recognise the music as it is decoded.

usage: build_hq.py <game DATA dir> <soundtrack dir> <work dir with gc/*.wav, gc_index.txt, match_*.json> <out dir>"""
import sys, os, glob, json, struct, subprocess, collections, time
import numpy as np

DATA, HQ, W, OUT = sys.argv[1:5]
BUDGET = float(sys.argv[5]) if len(sys.argv) > 5 else 1e9   # seconds; run again to continue
T0 = time.time()
os.makedirs(OUT, exist_ok=True)
SR = 22050

def fnv64(b):
    h = 0xcbf29ce484222325
    for x in b:
        h ^= x; h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h

def blocks(path, start):
    """(sample start, n, [channel data offsets + 4]) for the SCHl stream at file offset start"""
    d = open(path, 'rb').read()
    hs = struct.unpack('<I', d[start + 4:start + 8])[0]
    p = start + 12; ch = 1
    while p < start + hs:
        t = d[p]; p += 1
        if t == 0xFF: break
        if t in (0xFC, 0xFD, 0xFE): continue
        l = d[p]; v = int.from_bytes(d[p + 1:p + 1 + l], 'big'); p += 1 + l
        if t == 0x82: ch = v
    i = start + hs; pos = 0; out = []
    while i + 8 < len(d):
        tag = d[i:i + 4]; bs = struct.unpack('<I', d[i + 4:i + 8])[0]
        if tag == b'SCEl': break
        if tag == b'SCDl':
            n = struct.unpack('>I', d[i + 8:i + 12])[0]
            offs = [i + 12 + ch * 4 + struct.unpack('>I', d[i + 12 + 4 * k:i + 16 + 4 * k])[0] + 4 for k in range(ch)]
            out.append((pos, n, [d[o:o + 32] for o in offs]))
            pos += n
        i += bs
    return out

def load_wav(p):
    import wave
    w = wave.open(p)
    return np.frombuffer(w.readframes(w.getnframes()), '<i2').reshape(-1, 2).astype(np.float32)

_trk = {}
def track(name):
    if name not in _trk:
        _trk.clear()
        raw = subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', '-i', os.path.join(HQ, name + '.mp3'),
                              '-ac', '2', '-ar', str(SR), '-f', 'f32le', '-'], capture_output=True, check=True).stdout
        _trk[name] = np.frombuffer(raw, '<f4').reshape(-1, 2) * 32768.0
    return _trk[name]

def lag_corr(a, b):
    """best lag of b against a (b[i+lag] ~ a[i]) and normalised correlation; a, b mono, len(b) > len(a)"""
    n = 1 << int(np.ceil(np.log2(len(a) + len(b))))
    c = np.fft.irfft(np.fft.rfft(b, n) * np.conj(np.fft.rfft(a, n)), n)[:len(b) - len(a) + 1]
    cs = np.concatenate([[0], np.cumsum(b.astype(np.float64) ** 2)])
    en = np.sqrt(np.maximum(cs[len(a):] - cs[:len(b) - len(a) + 1], 1e-9))
    z = c / (en * (np.sqrt((a.astype(np.float64) ** 2).sum()) + 1e-9))
    i = int(np.argmax(z)); return i, float(z[i])

match = {}
for f in glob.glob(os.path.join(W, 'match_*.json')): match.update(json.load(open(f)))
segs = []
for l in open(os.path.join(W, 'gc_index.txt')):
    p = l.split(); lv, idx = p[0], int(p[1]); off = int(p[2].split('=')[1], 16)
    path = os.path.join(DATA, 'SHELL', lv[6:] + '.asf') if lv.startswith('SHELL_') else os.path.join(DATA, lv[0], lv, 'main.mus')
    segs.append((lv, idx, off, path, 'gc_%s_%02d.wav' % (lv, idx)))
segs.sort(key=lambda s: (str(match.get(s[4]) and collections.Counter(x[1] for x in match[s[4]]).most_common(1)[0][0]), s[0], s[1]))

files = []; entries = []; report = []; done_hash = {}; unfinished = False
WIN, HOP, SEARCH = SR, SR // 2, SR // 4
for lv, idx, off, path, wavname in segs:
    r = match.get(wavname)
    bl = blocks(path, off)
    key = fnv64(b''.join(b''.join(c) for _, _, c in bl[:4]))
    cache = os.path.join(OUT, '%s_%02d.json' % (lv, idx))
    if key in done_hash:   # same piece in another level (6_1 = 1_1 ...): index it to the same file
        fid = done_hash[key]
    elif os.path.exists(cache):
        c = json.load(open(cache)); fid = None
        if c.get('line'): report.append(c['line'])
        if c.get('frames'): fid = len(files); files.append((c['name'], c['frames']))
        done_hash[key] = fid
    elif time.time() - T0 > BUDGET:
        unfinished = True; continue
    else:
        fid = None; line = None
        good = [x for x in (r or []) if x[0] >= 0.45]
        if good and len(good) >= max(1, len(r) * 0.6):
            tname = collections.Counter(x[1] for x in good).most_common(1)[0][0]
            offs = sorted(x[2] for x in good if x[1] == tname); coarse = int(round(offs[len(offs) // 2] * SR))
            g = load_wav(os.path.join(W, 'gc', wavname)); t = track(tname)
            gm, tm = g.mean(1), t.mean(1)
            lags = []; cors = []
            for s0 in range(0, max(1, len(g) - WIN), HOP):
                a = gm[s0:s0 + WIN]
                b0 = s0 + coarse - SEARCH; b1 = s0 + coarse + WIN + SEARCH
                if b0 < 0 or b1 > len(tm) or np.abs(a).mean() < 30: lags.append(None); cors.append(0); continue
                i, z = lag_corr(a, tm[b0:b1]); lags.append(b0 + i - s0); cors.append(z)
            ok = [l for l, z in zip(lags, cors) if l is not None and z >= 0.6]
            if ok:
                lag = int(np.median(ok))
                spread = max(ok) - min(ok)
                # windows where the soundtrack, at that lag (+-10 samples of MP3/resampling jitter), is the same music
                def zfix(s0):
                    a = gm[s0:s0 + WIN]; ea = np.sqrt((a.astype(np.float64) ** 2).sum()) + 1e-9
                    if s0 + lag - 10 < 0 or s0 + lag + 10 + WIN > len(tm) or np.abs(a).mean() < 30: return 0.0
                    best = 0.0
                    for d in range(-10, 11):
                        b = tm[s0 + lag + d:s0 + lag + d + WIN]
                        best = max(best, float(np.dot(a, b) / (ea * (np.sqrt(np.dot(b, b)) + 1e-9))))
                    return best
                zf = [zfix(s0) for s0 in range(0, max(1, len(g) - WIN), HOP)]
                win_ok = np.array([z >= 0.55 for z in zf])
                mask = np.zeros(len(g), bool)
                for k, v in enumerate(win_ok):
                    if v: mask[k * HOP:k * HOP + WIN] = True
                mask[:max(0, -lag)] = False; mask[max(0, len(t) - lag):] = False
                # quiet stretches between good windows (fades, rests) take the soundtrack too
                if mask.any():
                    nz = np.flatnonzero(mask)
                    gaps = np.flatnonzero(np.diff(nz) > 1)
                    for gi in gaps:
                        if nz[gi + 1] - nz[gi] < 2 * SR: mask[nz[gi]:nz[gi + 1]] = True
                    mask[:max(0, -lag)] = False; mask[max(0, len(t) - lag):] = False
                h = np.zeros_like(g)
                lo, hi = max(0, -lag), min(len(g), len(t) - lag)
                h[lo:hi] = t[lo + lag:hi + lag]
                m = mask
                # level: match loudness (RMS) to the game's piece; a least-squares fit would come out quieter
                # because the two masters only partly correlate
                gain = [float(np.sqrt((g[m, c].astype(np.float64) ** 2).sum() / max((h[m, c].astype(np.float64) ** 2).sum(), 1e-9)))
                        if m.any() else 0.0 for c in range(2)]
                zmean = float(np.mean([z for z, o in zip(zf, win_ok) if o])) if win_ok.any() else 0.0
                h *= np.array(gain, np.float32)
                cs = np.concatenate([[0.0], np.cumsum(mask.astype(np.float64))])   # 20 ms crossfades
                ii = np.arange(len(mask)); a0 = np.clip(ii - 220, 0, len(mask)); a1 = np.clip(ii + 221, 0, len(mask))
                fade = ((cs[a1] - cs[a0]) / 441.0).astype(np.float32)
                y = g * (1 - fade[:, None]) + h * fade[:, None]
                cover = float(mask.mean())
                if cover > 0.05:
                    name = '%s_%02d' % (lv, idx)
                    # soft limiter: the game's own pieces peak at full scale, and the level match can push the
                    # soundtrack's peaks a little over; round them off instead of clipping
                    T = 26000.0; ay = np.abs(y); over = ay > T
                    y[over] = np.sign(y[over]) * (T + (32767.0 - T) * np.tanh((ay[over] - T) / (32767.0 - T)))
                    np.clip(np.round(y), -32768, 32767).astype('<i2').tofile(os.path.join(OUT, name + '.pcm'))
                    fid = len(files); files.append((name, len(g)))
                line = '%-10s %-28s lag %+9d corr %.2f gain %.2f/%.2f cover %3.0f%%  %s' % (
                    '%s_%02d' % (lv, idx), tname, lag, zmean, gain[0], gain[1], 100 * cover, '' if fid is not None else 'SKIPPED')
            else:
                line = '%s_%02d  no alignment' % (lv, idx)
        if line: report.append(line)
        json.dump({'line': line, 'name': files[fid][0] if fid is not None else None,
                   'frames': files[fid][1] if fid is not None else 0}, open(cache, 'w'))
        done_hash[key] = fid
    if fid is None: continue
    for pos, n, chans in bl:
        for c, b in enumerate(chans):
            entries.append((fnv64(b), fid, c, pos, n))

if unfinished:
    print('UNFINISHED: run again'); sys.exit(0)
same = collections.defaultdict(set)
for e in entries: same[e[0]].add((e[1], e[2], e[3]))
ents = {}
for e in entries:
    if e[0] not in ents: ents[e[0]] = (e[1], e[2], 1 if len(same[e[0]]) > 1 else 0, e[3], e[4])
with open(os.path.join(OUT, 'index.bin'), 'wb') as f:
    f.write(b'MOHQ' + struct.pack('<III', 1, len(files), len(ents)))
    for name, n in files: f.write(name.encode().ljust(32, b'\0') + struct.pack('<I', n))
    for h in sorted(ents):
        fid, c, amb, pos, n = ents[h]
        f.write(struct.pack('<QHBBII', h, fid, c, amb, pos, n))
open(os.path.join(OUT, 'report.txt'), 'w').write('\n'.join(report) + '\n')
print('files', len(files), 'blocks', len(ents), 'ambiguous', sum(1 for v in ents.values() if v[2]))
