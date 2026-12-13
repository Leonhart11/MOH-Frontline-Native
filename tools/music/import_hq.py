#!/usr/bin/env python3
"""Import HQ music for Medal of Honor: Frontline from soundtrack files you own.

The game streams its music at reduced quality. This tool takes a soundtrack folder you supply (a CD rip or a
purchased album, in any format ffmpeg reads), finds where each of the game's music pieces sits in it, lines the
soundtrack up with the game's piece to the sample, matches its level, and writes the set the game expects:

    <out>/<piece>.pcm   16-bit stereo, 22050 Hz, exactly as long as the game's own piece
    <out>/<piece>.p32   the same piece at 32000 Hz (16-bit stereo): the game plays its music at 32 kHz after a
                        straight-line conversion that dulls the treble; the native build plays this one instead
    <out>/index.bin     block fingerprints -> piece, channel, position (read by kit/module-src/mod/mohf_music.c)
    <out>/report.txt    which soundtrack track each piece came from, how well it matched, how much was covered

Nothing is downloaded and nothing from the soundtrack leaves your machine. Where the soundtrack doesn't have a
part of a piece, the game's own audio is kept there (crossfaded), so every piece stays complete.

Needs Python 3.8+, numpy and ffmpeg (on PATH, or pass --ffmpeg). It is resumable: work files go in --work, and
with --budget it stops after that many seconds; run it again with the same arguments to continue.

usage:
    python import_hq.py --game <game folder or its DATA folder> --soundtrack <folder> --out <hqmusic folder>
                        [--work <folder>] [--budget <seconds>] [--ffmpeg <path>] [--recursive] [--force]

Exit codes: 0 done, 2 bad arguments or missing tools, 3 unfinished (budget hit; run again), 4 nothing matched.
Progress lines start with a step tag ([scan] [decode] [ost] [match] [build] [done]) so a launcher can show them.
"""
import argparse, collections, glob, json, os, re, shutil, struct, subprocess, sys, time

try:
    import numpy as np
except ImportError:
    print('error: numpy is missing. Install it with:  python -m pip install numpy', file=sys.stderr)
    sys.exit(2)

SR = 22050          # the game's music stream rate
P32 = 32000         # the rate the game mixes at (the .p32 pieces)
R = 4000            # rate for the coarse search
AUDIO_EXT = ('.mp3', '.flac', '.wav', '.ogg', '.oga', '.opus', '.m4a', '.aac', '.wma', '.ape', '.wv', '.aiff', '.aif', '.alac', '.mka')
EAXA = np.array([[0, 0], [240, 0], [460, -208], [392, -220]], np.int64)
T0 = time.time()


def log(tag, msg):
    print('[%s] %s' % (tag, msg), flush=True)


def fnv64(b):
    h = 0xcbf29ce484222325
    for x in b:
        h ^= x; h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


# ---------------------------------------------------------------- game side: EA SCHl / EA-XA streams

def be32(d, i): return int.from_bytes(d[i:i + 4], 'big')
def le32(d, i): return int.from_bytes(d[i:i + 4], 'little')


def find_streams(d):
    """file offsets of every SCHl stream header (same walk as the original eamus_decode.c)"""
    out = []; i = 0; n = len(d)
    while i + 8 < n:
        if d[i:i + 4] != b'SCHl':
            i += 4; continue
        out.append(i)
        i += le32(d, i + 4)
        while i + 8 < n:
            bs = le32(d, i + 4)
            if d[i:i + 4] == b'SCEl': i += bs; break
            if bs == 0: break
            i += bs
        while i < n and d[i:i + 4] != b'SCHl': i += 4
    return out


def header(d, start):
    hs = le32(d, start + 4); p = start + 8
    if d[p:p + 2] == b'PT': p += 4
    ch, rate = 1, 22050
    while p < start + hs:
        t = d[p]; p += 1
        if t == 0xFF: break
        if t in (0xFC, 0xFD, 0xFE): continue
        l = d[p]; v = int.from_bytes(d[p + 1:p + 1 + l], 'big'); p += 1 + l
        if t == 0x82: ch = v
        elif t == 0x84: rate = v
    return hs, ch, rate


def blocks(d, start):
    """[(sample pos, n, [offset of each channel's data])] for the stream at start"""
    hs, ch, _ = header(d, start)
    i = start + hs; pos = 0; out = []
    while i + 8 < len(d):
        tag = d[i:i + 4]; bs = le32(d, i + 4)
        if tag == b'SCEl' or bs == 0: break
        if tag == b'SCDl':
            n = be32(d, i + 8)
            offs = [i + 12 + ch * 4 + be32(d, i + 12 + 4 * k) for k in range(ch)]
            out.append((pos, n, offs)); pos += n
        i += bs
    return ch, out


def decode(d, start):
    """EA-XA decode of one stream -> int16 array (frames, 2). Every block/channel starts from its own stored
    history, so all of them are decoded side by side, one sample step at a time."""
    ch, bl = blocks(d, start)
    if not bl: return np.zeros((0, 2), np.int16)
    a = np.frombuffer(d, np.uint8)
    rows = [(pos, n, k, o) for pos, n, offs in bl for k, o in enumerate(offs)]
    M = len(rows); F = max((n + 27) // 28 for _, n, _, _ in rows)
    base = np.array([o for _, _, _, o in rows], np.int64)
    nn = np.array([n for _, n, _, _ in rows], np.int64)
    h1 = ((a[base].astype(np.int64) << 8) | a[base + 1]).astype(np.int16).astype(np.int64)
    h2 = ((a[base + 2].astype(np.int64) << 8) | a[base + 3]).astype(np.int16).astype(np.int64)
    fo = base[:, None] + 4 + 15 * np.arange(F)[None, :]                 # frame offsets (M, F)
    fo = np.minimum(fo, len(a) - 15)
    fi = a[fo].astype(np.int64)
    c1 = EAXA[(fi >> 4) & 3, 0]; c2 = EAXA[(fi >> 4) & 3, 1]; sh = (fi & 15) + 8
    by = a[fo[:, :, None] + 1 + np.arange(14)[None, None, :]].astype(np.int64)   # (M, F, 14)
    nib = np.stack([by >> 4, by & 15], -1).reshape(M, F, 28)
    nib = np.where(nib >= 8, nib - 16, nib)
    x = nib << np.maximum(28 - sh, 0)[:, :, None] >> np.maximum(sh - 28, 0)[:, :, None]
    out = np.zeros((M, F * 28), np.int16)
    for f in range(F):
        cf1, cf2 = c1[:, f], c2[:, f]
        for s in range(28):
            y = np.clip((x[:, f, s] + cf1 * h1 + cf2 * h2 + 128) >> 8, -32768, 32767)
            h2 = h1; h1 = y; out[:, f * 28 + s] = y
    total = bl[-1][0] + bl[-1][1]
    pcm = np.zeros((total, max(ch, 1)), np.int16)
    for r, (pos, n, k, _) in enumerate(rows):
        pcm[pos:pos + n, k] = out[r, :n]
    if ch == 1: pcm = np.repeat(pcm, 2, 1)
    return pcm[:, :2]


def find_data(game):
    for c in (game, os.path.join(game, 'DATA'), os.path.join(game, 'files', 'DATA'), os.path.join(game, 'game', 'files', 'DATA')):
        if os.path.isdir(os.path.join(c, 'SHELL')) and os.path.isdir(os.path.join(c, '1')): return c
    return None


def scan_game(data, work):
    """list every music piece: (piece name, level, index, file, offset); cached in work/pieces.json"""
    cache = os.path.join(work, 'pieces.json')
    if os.path.exists(cache): return json.load(open(cache))
    files = sorted(glob.glob(os.path.join(data, '[0-9]', '*', 'main.mus'))) + sorted(glob.glob(os.path.join(data, 'SHELL', '*.asf')))
    pieces = []
    for p in files:
        rel = os.path.relpath(p, data).replace('\\', '/')
        lv = os.path.basename(os.path.dirname(p)) if p.endswith('main.mus') else 'SHELL_' + os.path.splitext(os.path.basename(p))[0]
        d = open(p, 'rb').read()
        for idx, off in enumerate(find_streams(d)):
            pieces.append(['%s_%02d' % (lv, idx), lv, idx, rel, off])
    json.dump(pieces, open(cache, 'w'), indent=0)
    return pieces


_rates = {}
def piece_rate(data, piece):
    """the stream's sample rate (the music is 22050 Hz; the main menu's is 48000)"""
    name, lv, idx, rel, off = piece
    if name not in _rates:
        with open(os.path.join(data, rel), 'rb') as f: f.seek(off); d = f.read(4096)
        _rates[name] = header(d, 0)[2]
    return _rates[name]


def game_piece(data, work, piece):
    """the decoded game piece (frames, 2) int16, cached as work/gc/<name>.npy"""
    name, lv, idx, rel, off = piece
    p = os.path.join(work, 'gc', name + '.npy')
    if not os.path.exists(p):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        np.save(p, decode(open(os.path.join(data, rel), 'rb').read(), off))
    return np.load(p)


# ---------------------------------------------------------------- soundtrack side

FFMPEG = 'ffmpeg'


RESAMPLE = None     # ffmpeg's best resampler here: soxr when this ffmpeg has it, else its own with a longer filter

def resample_args(rate):
    global RESAMPLE
    if RESAMPLE is None:
        r = subprocess.run([FFMPEG, '-nostdin', '-v', 'error', '-f', 'lavfi', '-i', 'anullsrc=r=44100:cl=stereo', '-t', '0.1',
                            '-af', 'aresample=32000:resampler=soxr:precision=28', '-f', 'null', '-'], capture_output=True)
        RESAMPLE = 'resampler=soxr:precision=28' if r.returncode == 0 else 'filter_size=64:cutoff=0.97'
    return ['-af', 'aresample=%d:%s' % (rate, RESAMPLE)]

def ffmpeg_pcm(path, ch, rate, hq=False):
    r = subprocess.run([FFMPEG, '-nostdin', '-v', 'error', '-i', path, '-vn', '-ac', str(ch)] + (resample_args(rate) if hq else []) +
                       ['-ar', str(rate), '-f', 'f32le', '-'], capture_output=True)
    if r.returncode != 0:
        raise RuntimeError('ffmpeg could not read %s: %s' % (path, r.stderr.decode(errors='replace').strip()[:300]))
    return np.frombuffer(r.stdout, '<f4').reshape(-1, ch) * 32768.0

def ffmpeg_resample(x, rate_in, rate_out):
    """(frames, 2) float array at rate_in -> rate_out, through ffmpeg's resampler"""
    r = subprocess.run([FFMPEG, '-nostdin', '-v', 'error', '-f', 'f32le', '-ar', str(rate_in), '-ac', '2', '-i', '-'] +
                       resample_args(rate_out) + ['-ar', str(rate_out), '-f', 'f32le', '-'],
                       input=(np.asarray(x, np.float32) / 32768.0).astype('<f4').tobytes(), capture_output=True)
    if r.returncode != 0:
        raise RuntimeError('ffmpeg could not resample: %s' % r.stderr.decode(errors='replace').strip()[:300])
    return np.frombuffer(r.stdout, '<f4').reshape(-1, 2) * 32768.0


LOSSLESS = ('.flac', '.wav', '.aiff', '.aif', '.alac', '.ape', '.wv')

def song_key(stem):
    """the song a file name means, whatever the naming style: '01 - U-4902', 'Track 3 U4902', 'u4902' -> 'u4902'"""
    s = stem.lower()
    s = re.sub(r'^\s*(track|disc\s*\d+)?\s*\d{1,3}\s*[-._)]*\s*', '', s)      # leading track number
    s = re.sub(r'[\(\[].*?[\)\]]', '', s)                                      # (remastered), [flac] ...
    return re.sub(r'[^a-z0-9]', '', s) or re.sub(r'[^a-z0-9]', '', stem.lower())

def scan_soundtrack(folder, recursive):
    """the soundtrack files, one per song: when a song is there more than once (an MP3 and a FLAC, say), the best copy
    is used (lossless first, then the bigger file)"""
    cands = collections.defaultdict(list)
    walk = os.walk(folder) if recursive else [(folder, [], os.listdir(folder))]
    for root, _, names in walk:
        for f in sorted(names):
            if f.lower().endswith(AUDIO_EXT):
                path = os.path.join(root, f)
                cands[song_key(os.path.splitext(f)[0])].append(path)
    found = {}
    for key, paths in sorted(cands.items()):
        best = max(paths, key=lambda q: (q.lower().endswith(LOSSLESS), os.path.getsize(q)))
        stem = os.path.splitext(os.path.basename(best))[0]
        if stem in found: stem = os.path.relpath(os.path.splitext(best)[0], folder).replace('\\', '/')
        found[stem] = best
        if len(paths) > 1:
            log('scan', 'using %s (also there: %s)' % (os.path.basename(best), ', '.join(os.path.basename(q) for q in paths if q != best)))
    return found


def coarse_tracks(tracks, work):
    """every soundtrack track at 4 kHz mono, cached in work/ost/"""
    out = {}
    os.makedirs(os.path.join(work, 'ost'), exist_ok=True)
    for k, (name, path) in enumerate(sorted(tracks.items())):
        st = os.stat(path)
        p = os.path.join(work, 'ost', '%08x_%d.npy' % (fnv64(name.encode()) & 0xFFFFFFFF, st.st_size))
        if not os.path.exists(p):
            log('ost', '%d/%d %s' % (k + 1, len(tracks), name))
            np.save(p, ffmpeg_pcm(path, 1, R)[:, 0].astype(np.float32))
        out[name] = np.load(p)
    return out


# ---------------------------------------------------------------- matching

def to_coarse(g, sr=SR):
    a = g.astype(np.float32).mean(1) if g.ndim > 1 else g.astype(np.float32)
    k = max(1, int(sr / R))
    a = np.convolve(a, np.ones(k * 2) / (k * 2), 'same')
    t = np.arange(0, len(a) / sr, 1 / R)
    return np.interp(t, np.arange(len(a)) / sr, a).astype(np.float32)


class Coarse:
    """where in the soundtrack a game piece is: several 3 s probes, each correlated against every track"""
    def __init__(self, tracks):
        self.tracks = tracks
        self.N = 1 << int(np.ceil(np.log2(max(len(a) for a in tracks.values()) + 4 * R)))
        self.F = {k: np.fft.rfft(a, self.N) for k, a in tracks.items()}
        self.C2 = {k: np.concatenate([[0], np.cumsum(a.astype(np.float64) ** 2)]) for k, a in tracks.items()}

    def find(self, g, sr=SR):
        s = to_coarse(g, sr); L = 3 * R; N = self.N
        if len(s) < L + R:          # a short piece (a sting): one probe, the whole of it
            L = len(s) - R // 10
            if L < 3 * R // 4: return None
            probes = [R // 20]
        else:
            probes = [int(x) for x in np.linspace(R // 2, len(s) - L - 1, min(5, max(1, len(s) // (6 * R))))]
        res = []
        for q in probes:
            pr = s[q:q + L] - s[q:q + L].mean(); e = np.sqrt((pr ** 2).sum()) + 1e-9
            if e < 1e3: continue
            Pf = np.conj(np.fft.rfft(pr, N))
            best = (0.0, None, 0.0)
            for k, a in self.tracks.items():
                if len(a) <= L: continue
                c = np.fft.irfft(self.F[k] * Pf, N)[:len(a) - L]
                en = np.sqrt(np.maximum(self.C2[k][L:L + len(c)] - self.C2[k][:len(c)], 0)); en = np.maximum(en, 0.2 * np.median(en) + 1.0)
                z = c / (en * e); i = int(np.argmax(z))
                if z[i] > best[0]: best = (float(z[i]), k, (i - q) / R)
            res.append(best)
        return res


def lag_corr(a, b):
    """best lag of b against a (b[i+lag] ~ a[i]) and normalised correlation; a, b mono, len(b) > len(a)"""
    n = 1 << int(np.ceil(np.log2(len(a) + len(b))))
    c = np.fft.irfft(np.fft.rfft(b, n) * np.conj(np.fft.rfft(a, n)), n)[:len(b) - len(a) + 1]
    cs = np.concatenate([[0], np.cumsum(b.astype(np.float64) ** 2)])
    en = np.sqrt(np.maximum(cs[len(a):] - cs[:len(b) - len(a) + 1], 1e-9))
    z = c / (en * (np.sqrt((a.astype(np.float64) ** 2).sum()) + 1e-9))
    i = int(np.argmax(z)); return i, float(z[i])


def build_piece(name, g, sr, r, track, coarse):
    """line the soundtrack up with game piece g (at the stream's rate sr), level-match it, crossfade with the game where
    it doesn't match. A piece can be put together from several stretches of the soundtrack (or of several tracks): every
    1 s window is checked at the last lag that worked, then at the lags found so far, then searched for anew in the
    candidate tracks. Returns (pcm int16 (frames, 2) or None, report line, info for the 32 kHz copy)."""
    g = g.astype(np.float32)
    votes = collections.Counter(); offs = collections.defaultdict(list)
    for z, t, o in (r or []):     # weaker probes only make a track a candidate for the window search
        if t is not None and z >= 0.35: votes[t] += z
        if t is not None and z >= 0.45: offs[t].append(o)
    if not votes:
        return None, '%-10s not found in the soundtrack' % name, None
    cands = [t for t, _ in votes.most_common(3)]
    WIN = min(sr, len(g)); HOP = max(1, WIN // 2)
    gm = g.mean(1)
    tm = {t: track(t, sr).mean(1) for t in cands}
    tried = []                                   # (track, lag) found so far, best first
    for t in cands:
        for o in sorted(set(int(round(x * sr)) for x in offs[t])): tried.append((t, o, True))

    def score(a, ea, t, lag, jit):
        """best normalised correlation of window a with track t at lag (+-jit samples) -> (z, exact lag)"""
        b0 = s0 + lag - jit; b1 = s0 + lag + jit + len(a); x = tm[t]
        if b0 < 0 or b1 > len(x): return 0.0, lag
        i, z = lag_corr(a, x[b0:b1]); return z, b0 + i - s0

    wins = []                                    # per window: (track, lag) or None
    last = None; skip = 0
    starts = list(range(0, max(1, len(g) - WIN + 1), HOP))
    for s0 in starts:
        a = gm[s0:s0 + WIN]; ea = np.sqrt((a.astype(np.float64) ** 2).sum())
        if np.abs(a).mean() < 30: wins.append(None); continue
        got = None
        # the same music at a known lag: either a good correlation, or (a different mix of it in the game) the best lag
        # within +-0.1 s still landing on that lag, which chance doesn't do
        if last:
            z, l = score(a, ea, last[0], last[1], sr // 10)
            if z >= 0.55 or (z >= 0.3 and abs(l - last[1]) <= 10): got = (last[0], l)
        if not got:
            best = (0.0, None)
            for t, lag, rough in tried[:12]:
                z, l = score(a, ea, t, lag, sr // 4 if rough else sr // 10)
                if not rough and z >= 0.3 and abs(l - lag) <= 10: z = max(z, 0.6)
                if rough and z >= 0.4: z = max(z, 0.6)      # near where a probe found the piece: a weaker match will do
                if z > best[0]: best = (z, (t, l))
            if best[0] >= 0.6: got = best[1]
        if not got and not skip:                 # search the candidate tracks for this window (coarse, then exact)
            pr = to_coarse(a, sr); pr = pr - pr.mean(); e = np.sqrt((pr ** 2).sum()) + 1e-9
            best = (0.0, None)
            if len(pr) > R // 2 and e > 1e3:
                Pf = np.conj(np.fft.rfft(pr, coarse.N))
                for t in cands:
                    c = np.fft.irfft(coarse.F[t] * Pf, coarse.N)[:max(1, len(coarse.tracks[t]) - len(pr))]
                    for i in np.argsort(c)[-3:]:
                        z, l = score(a, ea, t, int(round(i * sr / R)) - s0, sr // 100)
                        if z > best[0]: best = (z, (t, l))
            if best[0] >= 0.6: got = best[1]
            else: skip = 1                       # nothing here: don't search the next window again
        else:
            skip = 0
        if got:
            skip = 0
            if not any(t == got[0] and abs(l - got[1]) <= 10 for t, l, _ in tried): tried.insert(0, (got[0], got[1], False))
        last = got; wins.append(got)

    # every sample takes the stretch of the nearest matching window (windows overlap by half)
    n = len(g); gid = np.full(n, -1, np.int32); groups = []
    for k, w in enumerate(wins):
        if not w: continue
        key = next((q for q, (t, l) in enumerate(groups) if t == w[0] and abs(l - w[1]) <= 10), None)
        if key is None: key = len(groups); groups.append(w)
        s0 = starts[k]
        lo = s0 if k == 0 or not wins[k - 1] else s0 + HOP // 2
        hi = s0 + WIN if k + 1 >= len(wins) or not wins[k + 1] else s0 + HOP + HOP // 2
        gid[lo:min(hi, n)] = key
    if (gid >= 0).any():   # quiet stretches (fades, rests) between two windows of the same stretch take it too
        nz = np.flatnonzero(gid >= 0)
        for gi in np.flatnonzero(np.diff(nz) > 1):
            a0, a1 = nz[gi], nz[gi + 1]
            if gid[a0] == gid[a1] and a1 - a0 < 2 * sr: gid[a0:a1] = gid[a0]
    for q, (t, l) in enumerate(groups):          # nothing past either end of the track
        x = len(tm[t]); idx = np.flatnonzero(gid == q); bad = idx[(idx + l < 0) | (idx + l >= x)]; gid[bad] = -1
    mask = gid >= 0
    cover = float(mask.mean())
    if cover <= 0.03 or not groups:
        return None, '%-10s %-28s no alignment' % (name, cands[0]), None
    # level: match loudness (RMS) to the game's piece, per track (masters differ)
    gains = {}
    for t in set(t for t, _ in groups):
        sel = np.zeros(n, bool)
        for q, (tt, l) in enumerate(groups):
            if tt == t: sel |= gid == q
        h = np.zeros((int(sel.sum()), 2), np.float32); k0 = 0
        for q, (tt, l) in enumerate(groups):
            if tt != t: continue
            idx = np.flatnonzero(gid == q); h[k0:k0 + len(idx)] = track(t, sr)[idx + l]; k0 += len(idx)
        gsel = np.concatenate([g[np.flatnonzero(gid == q)] for q, (tt, l) in enumerate(groups) if tt == t])
        gains[t] = [float(np.sqrt((gsel[:, c].astype(np.float64) ** 2).sum() / max((h[:, c].astype(np.float64) ** 2).sum(), 1e-9))) for c in range(2)]
    info = dict(groups=[(t, int(l)) for t, l in groups], gains=gains, gid=gid, sr=sr)
    y = assemble(g, info, sr, lambda t: track(t, sr))
    pcm = soft_limit(y)
    main = collections.Counter(groups[q][0] for q in gid[mask]).most_common(1)[0][0]
    line = '%-10s %-28s lag %+9d parts %2d gain %.2f/%.2f cover %3.0f%%  %s' % (
        name, main[:28], next(l for t, l in groups if t == main), len(groups), gains[main][0], gains[main][1], 100 * cover,
        '' if sr == SR else '(%d Hz)' % sr)
    return pcm, line, info


def assemble(g, info, rate, trk):
    """the soundtrack stretches (info) laid over the game piece g (at rate), with 20 ms crossfades between stretches and
    to the game's own audio where nothing matched; at rate (the piece's own, or 32 kHz for the .p32 copy)"""
    gid0, sr0 = info['gid'], info['sr']
    n = int(np.ceil(len(gid0) * rate / sr0)) + (8 if rate != sr0 else 0)
    gid = gid0 if rate == sr0 else gid0[np.minimum((np.arange(n) * sr0 / rate).astype(np.int64), len(gid0) - 1)]
    if rate != sr0: gid[int(len(gid0) * rate / sr0):] = -1
    F = int(0.02 * rate) | 1                          # 20 ms
    def smooth(m):
        cs = np.concatenate([[0.0], np.cumsum(m.astype(np.float64))]); ii = np.arange(n)
        a0 = np.clip(ii - F // 2, 0, n); a1 = np.clip(ii + F // 2 + 1, 0, n)
        return ((cs[a1] - cs[a0]) / F).astype(np.float32)
    num = np.zeros((n, 2), np.float32); den = np.zeros(n, np.float32)
    for q, (t, l) in enumerate(info['groups']):
        w = smooth(gid == q); idx = np.flatnonzero(w > 0)
        if not len(idx): continue
        x = trk(t); lr = int(round(l * rate / sr0)); src = idx + lr
        ok = (src >= 0) & (src < len(x)); idx = idx[ok]; src = src[ok]
        num[idx] += x[src] * np.array(info['gains'][t], np.float32) * w[idx, None]; den[idx] += w[idx]
    h = num / np.maximum(den, 1e-6)[:, None]
    fade = np.minimum(smooth(gid >= 0), den)
    if rate == sr0: gg = g.astype(np.float32)
    else:
        gg = ffmpeg_resample(g.astype(np.float32), sr0, rate)[:n] if (fade < 1).any() else np.zeros((n, 2), np.float32)
        if len(gg) < n: gg = np.concatenate([gg, np.zeros((n - len(gg), 2), np.float32)])
    return gg * (1 - fade[:, None]) + h * fade[:, None]


def soft_limit(y):
    """round off peaks the level match pushes over full scale instead of clipping; -> int16"""
    y = y.copy(); T = 26000.0; ay = np.abs(y); over = ay > T
    y[over] = np.sign(y[over]) * (T + (32767.0 - T) * np.tanh((ay[over] - T) / (32767.0 - T)))
    return np.clip(np.round(y), -32768, 32767).astype('<i2')

def build_p32(g, info, track32):
    """the piece at 32 kHz: the soundtrack resampled once, properly, from its own rate, with the same stretches, levels and
    crossfades as the piece at its own rate (the game's own audio, resampled the same way, where nothing matched)"""
    return soft_limit(assemble(g, info, P32, track32))


# ---------------------------------------------------------------- main

def main():
    global FFMPEG
    ap = argparse.ArgumentParser(description='Import HQ music for MOH: Frontline from soundtrack files you own.')
    ap.add_argument('--game', required=True, help='the extracted game (folder that holds DATA, or DATA itself)')
    ap.add_argument('--soundtrack', required=True, help='folder with your soundtrack files (mp3, flac, wav, ogg, m4a, ...)')
    ap.add_argument('--out', required=True, help='where to write the HQ set (the game reads runtime/hqmusic or hqmusic/)')
    ap.add_argument('--work', help='work/cache folder (default: <out>.work); delete it when you are done')
    ap.add_argument('--budget', type=float, default=0, help='stop after this many seconds; run again to continue')
    ap.add_argument('--ffmpeg', default=None, help='path to ffmpeg (default: ffmpeg on PATH or beside this script)')
    ap.add_argument('--recursive', action='store_true', help='also look in subfolders of --soundtrack')
    ap.add_argument('--force', action='store_true', help='forget earlier matches and start over (keeps decoded audio)')
    a = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    FFMPEG = a.ffmpeg or shutil.which('ffmpeg') or next((p for p in (os.path.join(here, 'ffmpeg.exe'), os.path.join(here, 'ffmpeg')) if os.path.isfile(p)), None)
    if not FFMPEG:
        print('error: ffmpeg not found. Install it (Windows: winget install Gyan.FFmpeg) or pass --ffmpeg <path>.', file=sys.stderr); return 2
    data = find_data(os.path.abspath(a.game))
    if not data:
        print('error: no game DATA folder (with SHELL and 1..7) under %s' % a.game, file=sys.stderr); return 2
    if not os.path.isdir(a.soundtrack):
        print('error: soundtrack folder %s does not exist' % a.soundtrack, file=sys.stderr); return 2
    out = os.path.abspath(a.out); work = os.path.abspath(a.work or out.rstrip('/\\') + '.work')
    os.makedirs(out, exist_ok=True); os.makedirs(work, exist_ok=True)
    budget = a.budget if a.budget > 0 else 1e18
    over = lambda: time.time() - T0 > budget

    tracks = scan_soundtrack(a.soundtrack, a.recursive)
    if not tracks:
        print('error: no audio files in %s' % a.soundtrack, file=sys.stderr); return 2
    log('scan', 'game data %s; soundtrack: %d files' % (data, len(tracks)))
    pieces = scan_game(data, work)
    log('scan', '%d music pieces in the game' % len(pieces))

    # 1. the game's pieces (decoded once, cached)
    for k, pc in enumerate(pieces):
        if not os.path.exists(os.path.join(work, 'gc', pc[0] + '.npy')):
            if over(): log('done', 'UNFINISHED: time budget reached; run again to continue'); return 3
            if k % 20 == 0: log('decode', '%d/%d' % (k + 1, len(pieces)))
            game_piece(data, work, pc)

    # 2. where each piece is in the soundtrack (coarse, 4 kHz)
    mpath = os.path.join(work, 'match.json')
    sig = sorted([n, os.path.getsize(p)] for n, p in tracks.items())
    match = {}
    if os.path.exists(mpath) and not a.force:
        j = json.load(open(mpath))
        if j.get('tracks') == sig and j.get('v') == 2: match = j['match']
        else: log('match', 'soundtrack folder changed: matching again')
    todo = [pc for pc in pieces if pc[0] not in match]
    if todo:
        co = Coarse(coarse_tracks(tracks, work))
        for k, pc in enumerate(todo):
            if over(): break
            match[pc[0]] = co.find(game_piece(data, work, pc), piece_rate(data, pc))
            r = match[pc[0]]
            best = collections.Counter(x[1] for x in r).most_common(1)[0][0] if r else '-'
            log('match', '%d/%d %s -> %s' % (len(match), len(pieces), pc[0], best))
            if k % 5 == 4: json.dump({'tracks': sig, 'v': 2, 'match': match}, open(mpath, 'w'))
        json.dump({'tracks': sig, 'v': 2, 'match': match}, open(mpath, 'w'))
        if len(match) < len(pieces): log('done', 'UNFINISHED: time budget reached; run again to continue'); return 3

    # 3. align, level-match and write each piece (grouped by track so each track is decoded once)
    bdir = os.path.join(work, 'built'); os.makedirs(bdir, exist_ok=True)
    if a.force:
        for f in glob.glob(os.path.join(bdir, '*.json')): os.remove(f)
    _trk = collections.OrderedDict()
    def track(name, rate):      # a soundtrack track at a rate (the few most recent ones are kept)
        k = (name, rate)
        if k not in _trk:
            while len(_trk) >= 4: _trk.popitem(last=False)
            if rate == SR: log('build', 'reading %s' % name)
            _trk[k] = ffmpeg_pcm(tracks[name], 2, rate, hq=rate != SR).astype(np.float32)
        return _trk[k]
    track32 = lambda name: track(name, P32)
    co = None
    def top(name):
        r = match.get(name)
        return collections.Counter(x[1] for x in r).most_common(1)[0][0] if r else ''
    order = sorted(pieces, key=lambda pc: (top(pc[0]), pc[1], pc[2]))
    files = []; entries = []; report = []; done_hash = {}; unfinished = False
    datacache = {}
    for pc in order:
        name, lv, idx, rel, off = pc
        if rel not in datacache: datacache.clear(); datacache[rel] = open(os.path.join(data, rel), 'rb').read()
        _, bl = blocks(datacache[rel], off)
        chans = [(pos, n, [datacache[rel][o + 4:o + 36] for o in offs]) for pos, n, offs in bl]
        key = fnv64(b''.join(b''.join(c) for _, _, c in chans[:4]))
        cpath = os.path.join(bdir, name + '.json')
        if key in done_hash:      # the same piece in another level (6_1 = 1_1 ...): index it to the same file
            fid = done_hash[key]
        elif os.path.exists(cpath) and json.load(open(cpath)).get('v') == 2 and (json.load(open(cpath)).get('name') is None or
                                        (os.path.exists(os.path.join(out, name + '.pcm')) and os.path.exists(os.path.join(out, name + '.p32')))):
            c = json.load(open(cpath)); fid = None
            if c.get('line'): report.append(c['line'])
            if c.get('frames'): fid = len(files); files.append((c['name'], c['frames'], c.get('rate', SR)))
            done_hash[key] = fid
        elif over():
            unfinished = True; continue
        else:
            g = game_piece(data, work, pc); sr = piece_rate(data, pc)
            if co is None: co = Coarse(coarse_tracks(tracks, work))
            pcm, line, info = build_piece(name, g, sr, match.get(name), track, co)
            fid = None
            if pcm is not None:
                pcm.tofile(os.path.join(out, name + '.pcm'))
                build_p32(g, info, track32).tofile(os.path.join(out, name + '.p32'))
                fid = len(files); files.append((name, len(pcm), sr))
            report.append(line); log('build', line.rstrip())
            json.dump({'v': 2, 'line': line, 'name': name if fid is not None else None, 'frames': len(pcm) if pcm is not None else 0, 'rate': sr}, open(cpath, 'w'))
            done_hash[key] = fid
        if fid is None: continue
        for pos, n, cs in chans:
            for c, b in enumerate(cs):
                entries.append((fnv64(b), fid, c, pos, n))
    if unfinished:
        log('done', 'UNFINISHED: time budget reached; run again to continue'); return 3
    if not files:
        log('done', 'no game music was found in these soundtrack files; nothing written'); return 4

    # 4. index.bin (format read by mohf_music.c)
    same = collections.defaultdict(set)
    for e in entries: same[e[0]].add((e[1], e[2], e[3]))
    ents = {}
    for e in entries:
        if e[0] not in ents: ents[e[0]] = (e[1], e[2], 1 if len(same[e[0]]) > 1 else 0, e[3], e[4])
    with open(os.path.join(out, 'index.bin.tmp'), 'wb') as f:
        f.write(b'MOHQ' + struct.pack('<III', 2, len(files), len(ents)))     # version 2: each piece has its rate
        for nm, n, sr in files: f.write(nm.encode().ljust(32, b'\0') + struct.pack('<II', n, sr))
        for h in sorted(ents):
            fid, c, amb, pos, n = ents[h]
            f.write(struct.pack('<QHBBII', h, fid, c, amb, pos, n))
    os.replace(os.path.join(out, 'index.bin.tmp'), os.path.join(out, 'index.bin'))
    open(os.path.join(out, 'report.txt'), 'w').write('\n'.join(sorted(report)) + '\n')
    log('done', '%d pieces written to %s (%d blocks indexed); details in report.txt. You can delete %s.' % (len(files), out, len(ents), work))
    return 0


if __name__ == '__main__':
    sys.exit(main())
