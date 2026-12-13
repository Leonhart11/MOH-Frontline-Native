/* Medal of Honor: Frontline support: find an install, and pull the launcher's art from the player's own disc files.
 * Disc formats: *.viv = 0xC0FB archive (u16 header size, u16 count, then per file a 3-byte offset, 3-byte size and a
 * NUL-terminated name, all big-endian); *.gsh = "SHPG" image container (big-endian count and offsets), whose records
 * are type 0x1E (GameCube CMPR) or 0x16 (GameCube RGBA8) with a 16-byte record header. */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *readall(const char *path, long *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc(*n); if (fread(d, 1, *n, f) != (size_t)*n) { free(d); d = NULL; } fclose(f); return d;
}
static unsigned be16(const unsigned char *p) { return p[0] << 8 | p[1]; }
static unsigned be24(const unsigned char *p) { return p[0] << 16 | p[1] << 8 | p[2]; }
static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

int mohf_find_install(const char *folder) {
    char p[PATHMAX + 64];
    snprintf(p, sizeof p, "%s/game/files/DATA/SHELL/shell.viv", folder);
    if (!plat_exists(p)) return 0;
    snprintf(p, sizeof p, "%s/mohf_native.exe", folder);
    return plat_exists(p);
}

/* find a file in a VIV archive */
static const unsigned char *viv_find(const unsigned char *d, long n, const char *name, long *size) {
    if (n < 6 || d[0] != 0xC0 || d[1] != 0xFB) return NULL;
    unsigned hl = be16(d + 2), cnt = be16(d + 4); const unsigned char *p = d + 6;
    for (unsigned i = 0; i < cnt && p < d + hl; i++) {
        unsigned off = be24(p), sz = be24(p + 3); const char *nm = (const char *)p + 6; size_t L = strlen(nm);
        if (!strcmp(nm, name) && off + sz <= (unsigned long)n) { *size = sz; return d + off; }
        p += 6 + L + 1;
    }
    return NULL;
}

static uint32_t c565(unsigned c) { return RGBA(((c >> 11) & 31) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31, 255); }
static uint32_t mix(uint32_t a, uint32_t b, int wa, int wb) {
    int t = wa + wb;
    return RGBA((((a >> 16) & 255) * wa + ((b >> 16) & 255) * wb) / t, (((a >> 8) & 255) * wa + ((b >> 8) & 255) * wb) / t, ((a & 255) * wa + (b & 255) * wb) / t, 255);
}

/* first image of a SHPG container */
static Image gsh_decode(const unsigned char *d, long n) {
    Image im = { 0 };
    if (n < 32 || memcmp(d, "SHPG", 4)) return im;
    unsigned off = be32(d + 20); if (off + 16 > (unsigned long)n) return im;
    const unsigned char *r = d + off; int type = r[0] & 0x7F, w = be16(r + 4), h = be16(r + 6);
    const unsigned char *b = r + 16; long avail = n - (off + 16);
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return im;
    if (type == 0x1E) {
        if (avail < (long)w * h / 2) return im;
        im = img_new(w, h);
        for (int ty = 0; ty < h; ty += 8) for (int tx = 0; tx < w; tx += 8) for (int sb = 0; sb < 4; sb++) {
            int bx = tx + (sb & 1) * 4, by = ty + (sb >> 1) * 4;
            unsigned c0 = be16(b), c1 = be16(b + 2); uint32_t pal[4] = { c565(c0), c565(c1) };
            if (c0 > c1) { pal[2] = mix(pal[0], pal[1], 2, 1); pal[3] = mix(pal[0], pal[1], 1, 2); }
            else { pal[2] = mix(pal[0], pal[1], 1, 1); pal[3] = 0; }
            for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
                int v = (b[4 + y] >> (6 - 2 * x)) & 3;
                if (bx + x < w && by + y < h) im.px[(by + y) * w + bx + x] = pal[v];
            }
            b += 8;
        }
    } else if (type == 0x16) {
        if (avail < (long)w * h * 4) return im;
        im = img_new(w, h);
        for (int ty = 0; ty < h; ty += 4) for (int tx = 0; tx < w; tx += 4) {
            for (int k = 0; k < 16; k++) { int x = tx + (k & 3), y = ty + (k >> 2);
                if (x < w && y < h) im.px[y * w + x] = RGBA(b[2 * k + 1], b[32 + 2 * k], b[32 + 2 * k + 1], b[2 * k]); }
            b += 64;
        }
    }
    return im;
}

static Image crop(const Image *s, int x, int y, int w, int h) {
    Image d = img_new(w, h);
    for (int j = 0; j < h; j++) memcpy(d.px + j * w, s->px + (y + j) * s->w + x, (size_t)w * 4);
    return d;
}

static int save(Image *im, const char *dir, const char *name) {
    char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/%s", dir, name);
    int ok = im->w && img_save_png(im, p); img_free(im); return ok;
}

int mohf_extract_art(const char *install, const char *out, char *err, int errcap) {
    char p[PATHMAX + 64]; long n = 0, sz;
    snprintf(p, sizeof p, "%s/game/files/DATA/SHELL/shell.viv", install);
    unsigned char *shell = readall(p, &n);
    if (!shell) { snprintf(err, errcap, "Can't read %s", p); return 0; }
    const unsigned char *f;
    /* background: the main menu's OSS desk, without the Begin sign at the top, softened */
    if ((f = viv_find(shell, n, "Main_Master.gsh", &sz))) {
        Image m = gsh_decode(f, sz);
        if (m.w) { Image c = crop(&m, 0, 120, m.w, m.h - 120); img_free(&m);
            Image big = img_scaled(&c, 1380, 1380 * c.h / c.w); img_free(&c); img_blur(&big, 3);
            for (int i = 0; i < big.w * big.h; i++) { uint32_t q = big.px[i]; big.px[i] = RGBA(((q >> 16) & 255) * 3 / 4, ((q >> 8) & 255) * 3 / 4, (q & 255) * 3 / 4, 255); }
            save(&big, out, "bg.png"); }
    }
    if ((f = viv_find(shell, n, "Logo_walpha.gsh", &sz))) { Image m = gsh_decode(f, sz); if (m.w) { Image b = img_scaled(&m, m.w * 2, m.h * 2); img_free(&m); save(&b, out, "logo.png"); } }
    free(shell);

    /* mission photos: the loading screen and briefing slides */
    FILE *caps; snprintf(p, sizeof p, "%s/shots.ini", out); caps = fopen(p, "wb");
    if (caps) fputs("[Captions]\r\n", caps);
    int shot = 0;
    snprintf(p, sizeof p, "%s/game/files/DATA/LOADING/load1_1.gsh", install);
    unsigned char *ld = readall(p, &n);
    if (ld) { Image m = gsh_decode(ld, n); free(ld);
        if (m.w >= 640) { Image c = crop(&m, 0, 70, 640, 290); img_free(&m); char nm[32]; snprintf(nm, sizeof nm, "shot%d.png", shot);
            if (save(&c, out, nm) && caps) fprintf(caps, "%d=Mission 1 - Seaside Stowaway\r\n", shot); shot++; } else img_free(&m); }
    snprintf(p, sizeof p, "%s/game/files/DATA/SHELL/slides.viv", install);
    unsigned char *sl = readall(p, &n);
    static const char *picks[] = { "slide33.gsh", "slide45.gsh", "slide52.gsh", "slide21.gsh" };
    static const char *pcap[] = { "Mission 3", "Mission 4", "Mission 5", "Mission 2" };
    if (sl) {
        for (int i = 0; i < 4; i++) if ((f = viv_find(sl, n, picks[i], &sz))) {
            Image m = gsh_decode(f, sz); if (m.w < 570 || m.h < 380) { img_free(&m); continue; }
            Image c = crop(&m, 70, 50, 500, 330); img_free(&m);
            if (i == 3) { Image t = img_scaled(&c, 300, 198); save(&t, out, "tile.png"); }
            char nm[32]; snprintf(nm, sizeof nm, "shot%d.png", shot);
            if (save(&c, out, nm) && caps) fprintf(caps, "%d=%s\r\n", shot, pcap[i]); shot++;
        }
        free(sl);
    }
    if (caps) fclose(caps);
    snprintf(p, sizeof p, "%s/done.txt", out);
    FILE *d = fopen(p, "wb"); if (d) { fputs("art v2\n", d); fclose(d); }
    return 1;
}
