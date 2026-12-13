/* HQ music: the game's music, replaced with the soundtrack as the game decodes it.
 *
 * The game decodes its EA-XA music streams on the CPU (80168A60 decodes one channel into floats; 80168A28
 * hands the decoder each block's channel data). tools/music/build_hq.py lines the soundtrack up with
 * every music piece, sample for sample at the game's 22050 Hz, and writes hqmusic/<piece>.pcm plus
 * hqmusic/index.bin: the first 32 bytes of each block's channel data -> piece, channel, sample position (at the stream's rate: 22050 Hz, 48000 for the main menu).
 * Here: when a block is handed to the decoder, look its bytes up; when the decoder returns, overwrite
 * what it produced with the soundtrack's samples for the same position. The game's own volume, fades,
 * pausing and music changes all still apply, because they act on what comes out of the decoder.
 * Pieces the soundtrack doesn't have aren't in the index, so they play as before.
 * launcher.ini [Launcher] HQMusic=0 turns it off. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#pragma pack(push, 1)
typedef struct { uint64_t hash; uint16_t file; uint8_t ch, amb; uint32_t pos, n; } Entry;
#pragma pack(pop)
typedef struct { char name[32]; uint32_t frames, rate; const int16_t *pcm; int tried; const int16_t *p32; uint32_t frames32; int tried32; } File;
typedef struct { uint32_t state; int file, ch; uint32_t start, n; uint32_t out, pos; int pending, fixok; uint32_t pre[2]; } Slot;

static int g_on = -1;
static File *g_files; static uint32_t g_nfiles;
static Entry *g_ent; static uint32_t g_nent;
static Slot g_slot[64];
static float g_buf[8192];
static FILE *g_log;
/* diagnostics (mohf_music.log, every 5 s of decoding): how many decoder calls got the soundtrack, and why the others didn't */
static unsigned long long d_calls, d_hq, d_noslot, d_nopend, d_left, d_range, d_jump, d_blk, d_blkmiss, d_blkamb, d_nmis; static uint32_t d_lastend[64]; static int d_lastfile[64];
static void diag(void)
{
    if (d_calls < 2000) return;
    if (g_log) { fprintf(g_log, "calls %llu: soundtrack %llu | kept original: no slot %llu, not set up %llu (left>n %llu), past end %llu | position jumps %llu | blocks %llu: not found %llu, ambiguous %llu, length mismatch %llu\n",
                         d_calls, d_hq, d_noslot, d_nopend, d_left, d_range, d_jump, d_blk, d_blkmiss, d_blkamb, d_nmis); fflush(g_log); }
    d_calls = d_hq = d_noslot = d_nopend = d_left = d_range = d_jump = d_blk = d_blkmiss = d_blkamb = d_nmis = 0;
}

static void logf_(const char *fmt, ...)
{
    if (!g_log) return;
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap); fflush(g_log);
}

static char g_dir[1024];
static void init(void)
{
    g_on = 0;
#ifdef _WIN32
    const char *e = getenv("MOHF_HQMUSIC");
    const char *ini = getenv("MOHF_LAUNCHER_INI");
    int want = 1;
    if (e && e[0]) want = e[0] != '0';
    else if (ini && ini[0]) want = GetPrivateProfileIntA("Launcher", "HQMusic", 1, ini) != 0;
    if (!want) return;
#endif
    /* the folder: MOHF_HQMUSIC_DIR (the native runtime sets it), else hqmusic\ beside the running program */
    { const char *d = getenv("MOHF_HQMUSIC_DIR"); snprintf(g_dir, sizeof g_dir, "%s", d && d[0] ? d : "hqmusic"); }
    char ip[1100]; snprintf(ip, sizeof ip, "%s/index.bin", g_dir);
    FILE *f = fopen(ip, "rb");
    if (!f) return;
    { const char *l = getenv("MOHF_LOG"); g_log = l && l[0] == '1' ? fopen("mohf_music.log", "w") : NULL; }   /* only with logs on */
    char magic[4]; uint32_t ver, nf, ne;
    if (fread(magic, 4, 1, f) != 1 || memcmp(magic, "MOHQ", 4) || fread(&ver, 4, 1, f) != 1 || fread(&nf, 4, 1, f) != 1 ||
        fread(&ne, 4, 1, f) != 1 || (ver != 1 && ver != 2)) { fclose(f); logf_("bad index\n"); return; }
    g_files = calloc(nf, sizeof(File)); g_ent = malloc((size_t)ne * sizeof(Entry));
    for (uint32_t i = 0; i < nf; i++)
    {   /* version 2 has each piece's sample rate (the main menu's stream is 48000 Hz); version 1 pieces are all 22050 */
        g_files[i].rate = 22050;
        if (fread(g_files[i].name, 32, 1, f) != 1 || fread(&g_files[i].frames, 4, 1, f) != 1 || (ver == 2 && fread(&g_files[i].rate, 4, 1, f) != 1)) { fclose(f); return; }
        if (g_files[i].rate < 8000 || g_files[i].rate > 96000) g_files[i].rate = 22050;
    }
    if (fread(g_ent, sizeof(Entry), ne, f) != ne) { fclose(f); logf_("short index\n"); return; }
    fclose(f);
    g_nfiles = nf; g_nent = ne; g_on = 1;
    logf_("HQ music: %u pieces, %u blocks\n", nf, ne);
}

/* map a piece file read-only; *bytes = its size */
static const int16_t *map_file(const char *path, uint64_t *bytes)
{
    *bytes = 0;
#ifdef _WIN32
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz; GetFileSizeEx(h, &sz);
    const int16_t *p = NULL;
    HANDLE m = sz.QuadPart ? CreateFileMappingA(h, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    if (m) { p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); CloseHandle(m); }
    CloseHandle(h);
    if (p) *bytes = (uint64_t)sz.QuadPart;
    return p;
#else
    int fd = open(path, O_RDONLY); if (fd < 0) return NULL;
    struct stat st; const int16_t *p = NULL;
    if (fstat(fd, &st) == 0 && st.st_size > 0) { void *v = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0); if (v != MAP_FAILED) { p = v; *bytes = (uint64_t)st.st_size; } }
    close(fd);
    return p;
#endif
}

static const int16_t *pcm(int fid)
{
    File *fl = &g_files[fid];
    if (fl->pcm || fl->tried) return fl->pcm;
    fl->tried = 1;
    char path[1100]; snprintf(path, sizeof path, "%s/%.31s.pcm", g_dir, fl->name);
    uint64_t sz; const int16_t *p = map_file(path, &sz);
    if (!p) { logf_("missing %s\n", path); return NULL; }
    if (sz < (uint64_t)fl->frames * 4) { logf_("short %s\n", path); return NULL; }
    fl->pcm = p;
    logf_("playing %s\n", fl->name);
    return fl->pcm;
}

/* the piece at 32 kHz (<piece>.p32, from the importer), or NULL (older HQ sets: the game's own conversion then) */
static const int16_t *pcm32(int fid)
{
    File *fl = &g_files[fid];
    if (fl->p32 || fl->tried32) return fl->p32;
    fl->tried32 = 1;
    char path[1100]; snprintf(path, sizeof path, "%s/%.31s.p32", g_dir, fl->name);
    uint64_t sz; const int16_t *p = map_file(path, &sz);
    if (!p) { logf_("no 32 kHz copy of %s (run the importer again for it)\n", fl->name); return NULL; }
    if (sz < (uint64_t)fl->frames * 4 * 32000 / fl->rate) { logf_("short %s\n", path); return NULL; }
    fl->p32 = p; fl->frames32 = (uint32_t)(sz / 4);
    logf_("32 kHz copy of %s\n", fl->name);
    return fl->p32;
}

static const Entry *find(uint64_t h)
{
    uint32_t lo = 0, hi = g_nent;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (g_ent[mid].hash < h) lo = mid + 1; else hi = mid; }
    return lo < g_nent && g_ent[lo].hash == h ? &g_ent[lo] : NULL;
}

static Slot *slot(uint32_t state, int make)
{
    for (int i = 0; i < 64; i++) if (g_slot[i].state == state) return &g_slot[i];
    if (!make) return NULL;
    for (int i = 0; i < 64; i++) if (!g_slot[i].state) { memset(&g_slot[i], 0, sizeof(Slot)); g_slot[i].state = state; g_slot[i].file = -1; return &g_slot[i]; }
    return NULL;
}

/* 80168A28: the decoder is handed a block. w = the first 32 bytes of its channel data, n = its samples. */
void mohf_music_block(uint32_t state, const uint32_t *w, uint32_t n)
{
    if (g_on < 0) init();
    if (!g_on) return;
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 8; i++)
        for (int k = 3; k >= 0; k--) { h ^= (w[i] >> (8 * k)) & 0xFF; h *= 0x100000001b3ull; }
    const Entry *e = find(h);
    d_blk++; if (!e) d_blkmiss++; else if (e->amb) d_blkamb++; else if (e->n != n) d_nmis++;
    Slot *s = slot(state, e != NULL);
    if (!s) return;
    if (e && !e->amb && e->n == n) { s->file = e->file; s->ch = e->ch; s->start = e->pos; s->n = n; return; }
    /* the same bytes in several places (silence): carry on from the block before, if it was music */
    if (e && e->amb && s->file >= 0 && s->start + s->n + n <= g_files[s->file].frames) { s->start += s->n; s->n = n; return; }
    s->file = -1;
}

/* What the last few decoder calls wrote where (all music and sound streams decode into the same buffer, which the
 * resampler reads right after): address, length, and the piece position when it was the soundtrack (file >= 0). */
typedef struct { uint32_t addr, n, pos; int file, ch; } Seg;
static Seg g_seg[8]; static int g_nseg; static uint32_t g_cur_out;
static void seg_add(uint32_t addr, uint32_t n, int file, int ch, uint32_t pos)
{
    if (g_nseg == 8) { memmove(g_seg, g_seg + 1, 7 * sizeof(Seg)); g_nseg = 7; }
    Seg *q = &g_seg[g_nseg++]; q->addr = addr; q->n = n; q->file = file; q->ch = ch; q->pos = pos;
}

/* 80168A60: the decoder is asked for samples into out; left = samples of the block not yet decoded. */
void mohf_music_dec_begin(uint32_t state, uint32_t out, uint32_t left)
{
    g_cur_out = out;
    if (g_on <= 0) return;
    Slot *s = slot(state, 0);
    if (s && s->file >= 0 && left > s->n) d_left++;
    if (!s || s->file < 0 || left > s->n) { if (s) s->pending = s->fixok = 0; return; }
    s->out = out; s->pos = s->start + (s->n - left); s->pending = s->fixok = 1;
}

/* The decoder (80168828) puts its predictor history, its last two decoded samples, in front of where it
 * decodes whole frames: out[-2] and out[-1] when it starts on a fresh frame. The resampler that called it
 * keeps its own last input samples there (801671B8), here the soundtrack's, so the game's own samples got
 * back into the music once every few frames: the crackle. Native hooks (inject_native.txt) note those two
 * words when the decoder starts (mohf_music_pre) and, when it returns, put back any it changed while the
 * soundtrack plays for that stream (mohf_music_fixpre gives the addresses and the words noted). */
void mohf_music_pre(uint32_t state, uint32_t m2, uint32_t m1)
{
    if (g_on <= 0) return;
    Slot *s = slot(state, 0);
    if (s) { s->pre[0] = m2; s->pre[1] = m1; }
}

int mohf_music_fixpre(uint32_t state, uint32_t *addr, uint32_t *old)
{
    if (g_on <= 0) return 0;
    Slot *s = slot(state, 0);
    if (!s || !s->fixok) return 0;
    s->fixok = 0;
    for (int k = 0; k < 2; k++) { addr[k] = s->out - 8 + 4 * k; old[k] = s->pre[k]; }
    return 2;
}

/* the decoder returns n samples: the soundtrack's samples to write over them (floats as bits), or NULL */
const uint32_t *mohf_music_dec_end(uint32_t state, uint32_t n, uint32_t *out)
{
    if (g_on <= 0) return NULL;
    Slot *s = slot(state, 0);
    d_calls++; diag();
    if (!s || !s->pending || n == 0 || n > 8192 || !pcm(s->file) || s->pos + n > g_files[s->file].frames) seg_add(g_cur_out, n, -1, 0, 0);
    if (!s) { d_noslot++; return NULL; }
    if (!s->pending) { d_nopend++; return NULL; }
    s->pending = 0;
    if (n == 0 || n > 8192) return NULL;
    const int16_t *p = pcm(s->file);
    if (!p || s->pos + n > g_files[s->file].frames) { d_range++; return NULL; }
    seg_add(s->out, n, s->file, s->ch, s->pos);
    { int si = (int)(s - g_slot); if (d_lastfile[si] == s->file + 1 && d_lastend[si] != s->pos) d_jump++; d_lastfile[si] = s->file + 1; d_lastend[si] = s->pos + n; }
    d_hq++;
    for (uint32_t i = 0; i < n; i++) g_buf[i] = (float)p[2 * (s->pos + i) + s->ch];
    *out = s->out;
    return (const uint32_t *)g_buf;
}

/* 80167510 (rsflc, the game's resampler: 22050 Hz streams to the 32000 Hz mix by drawing straight lines between the
 * samples, which dulls everything above ~5 kHz, 8-11 kHz by about 5 dB, and leaves faint mirror images above 11 kHz).
 * The native hook hands over what rsflc would read: n output samples from input in[] (at address in_addr, bits of the
 * floats in inb[0..cnt)), starting at input sample ip0 + fr0/65536 and moving step/65536 per output sample. When every
 * input sample it would read is the soundtrack we put there (the same piece, channel and positions), write the
 * soundtrack's 32 kHz copy (<piece>.p32) at the same moments into out instead, through a proper windowed-sinc
 * interpolator, and return 1; the hook then does rsflc's position bookkeeping itself. Else 0: rsflc runs as before.
 * MOHF_HQ32=0 turns it off. */
#define HQ_TAPS 32
#define HQ_PH 512
static float hq_tab[HQ_PH + 1][HQ_TAPS];
static unsigned long long r_calls, r_hq, r_noseg, r_mis, r_nop32;
int mohf_music_rsf(uint32_t n, uint32_t in_addr, uint32_t ip0, uint32_t fr0, uint32_t step, const uint32_t *inb, uint32_t cnt, float *out)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MOHF_HQ32"); on = !(e && e[0] == '0');
        if (on) for (int p = 0; p <= HQ_PH; p++) {     /* Blackman-windowed sinc, cut-off at 0.47 of 32 kHz */
            double fr = (double)p / HQ_PH, sum = 0, c = 0.47;
            for (int k = 0; k < HQ_TAPS; k++) {
                double x = (k - (HQ_TAPS / 2 - 1)) - fr, t = 2 * c * x;
                double sn = fabs(t) < 1e-9 ? 1.0 : sin(3.14159265358979 * t) / (3.14159265358979 * t);
                double w = fabs(x) >= HQ_TAPS / 2 ? 0 : 0.42 + 0.5 * cos(3.14159265358979 * x / (HQ_TAPS / 2)) + 0.08 * cos(2 * 3.14159265358979 * x / (HQ_TAPS / 2));
                hq_tab[p][k] = (float)(sn * w); sum += hq_tab[p][k];
            }
            for (int k = 0; k < HQ_TAPS; k++) hq_tab[p][k] = (float)(hq_tab[p][k] / sum);
        }
    }
    if (!on || g_on <= 0 || !n || !cnt) return 0;
    r_calls++;
    if ((r_calls & 8191) == 0 && g_log) { logf_("32 kHz music: resampler calls %llu: soundtrack 32k %llu | game's own: not the soundtrack %llu, mismatch %llu, no 32k copy %llu\n", r_calls, r_hq, r_noseg, r_mis, r_nop32); r_calls = r_hq = r_noseg = r_mis = r_nop32 = 0; }
    /* the newest decode that holds the last input sample read */
    uint32_t a_last = in_addr + 4u * (ip0 + cnt - 1);
    const Seg *q = NULL;
    for (int i = g_nseg - 1; i >= 0; i--) if (a_last >= g_seg[i].addr && a_last < g_seg[i].addr + 4u * g_seg[i].n) { q = &g_seg[i]; break; }
    if (!q || q->file < 0) { r_noseg++; return 0; }
    /* piece position of input sample ip0 (earlier samples are the resampler's saved ones, just before in memory) */
    int64_t p0 = (int64_t)q->pos + ((int64_t)(in_addr + 4u * ip0) - (int64_t)q->addr) / 4;
    const File *fl = &g_files[q->file];
    if (p0 < 0 || p0 + cnt > fl->frames || !fl->pcm) { r_mis++; return 0; }
    for (uint32_t i = 0; i < cnt; i++) {          /* every sample it reads must be ours, at those positions */
        float f = (float)fl->pcm[2 * (p0 + i) + q->ch]; uint32_t b; memcpy(&b, &f, 4);
        if (b != inb[i]) { r_mis++; return 0; }
    }
    const int16_t *h = pcm32(q->file);
    if (!h) { r_nop32++; return 0; }
    const int64_t N = fl->frames32; const int ch = q->ch;
    for (uint32_t k = 0; k < n; k++) {
        double p = (double)p0 + ((double)fr0 + (double)k * step) / 65536.0;     /* in the stream's samples */
        double t = p * (32000.0 / (double)fl->rate);
        int64_t i = (int64_t)floor(t); double fr = t - (double)i;
        int ph = (int)(fr * HQ_PH + 0.5); if (ph > HQ_PH) ph = HQ_PH;
        const float *kt = hq_tab[ph]; float acc = 0;
        int64_t j0 = i - (HQ_TAPS / 2 - 1);         /* tap k at input j0 + k (x = k - 15 - fr from t) */
        if (j0 >= 0 && j0 + HQ_TAPS <= N) { const int16_t *src = h + 2 * j0 + ch; for (int m = 0; m < HQ_TAPS; m++) acc += kt[m] * src[2 * m]; }
        else for (int m = 0; m < HQ_TAPS; m++) { int64_t j = j0 + m; if (j >= 0 && j < N) acc += kt[m] * h[2 * j + ch]; }
        out[k] = acc;
    }
    r_hq++;
    return 1;
}
