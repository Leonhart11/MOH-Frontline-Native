/* Honor Launcher: software renderer. Shapes use a signed-distance coverage test per pixel (anti-aliased). */
#include "gfx.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "../third_party/stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../third_party/stb_image_write.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb_truetype.h"

static int cx0, cy0, cx1, cy1;   /* clip, exclusive max */

Image img_new(int w, int h) { Image im = { w, h, calloc((size_t)w * h, 4) }; return im; }
void img_free(Image *im) { free(im->px); im->px = NULL; im->w = im->h = 0; }

Image img_load(const char *path) {
    Image im = { 0 }; int w, h, n;
    unsigned char *d = stbi_load(path, &w, &h, &n, 4);
    if (!d) return im;
    im = img_new(w, h);
    for (int i = 0; i < w * h; i++) im.px[i] = RGBA(d[i * 4], d[i * 4 + 1], d[i * 4 + 2], d[i * 4 + 3]);
    stbi_image_free(d);
    return im;
}

int img_save_png(const Image *im, const char *path) {
    unsigned char *d = malloc((size_t)im->w * im->h * 4);
    for (int i = 0; i < im->w * im->h; i++) { uint32_t p = im->px[i]; d[i*4] = p >> 16; d[i*4+1] = p >> 8; d[i*4+2] = p; d[i*4+3] = p >> 24; }
    int ok = stbi_write_png(path, im->w, im->h, 4, d, im->w * 4);
    free(d); return ok;
}

static inline uint32_t sample(const Image *im, float u, float v) {   /* bilinear, u,v in source pixels */
    u -= .5f; v -= .5f;
    int x = (int)floorf(u), y = (int)floorf(v); float fx = u - x, fy = v - y;
    int x1 = x + 1, y1 = y + 1;
    if (x < 0) x = 0; if (y < 0) y = 0; if (x1 >= im->w) x1 = im->w - 1; if (y1 >= im->h) y1 = im->h - 1;
    if (x1 < 0) x1 = 0; if (y1 < 0) y1 = 0;      /* (a tilted photo's soft edge reaches more than a pixel outside: this read before the picture and could crash) */
    if (x >= im->w) x = im->w - 1; if (y >= im->h) y = im->h - 1;
    uint32_t p[4] = { im->px[y * im->w + x], im->px[y * im->w + x1], im->px[y1 * im->w + x], im->px[y1 * im->w + x1] };
    float wt[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
    float a = 0, r = 0, g = 0, b = 0;
    for (int k = 0; k < 4; k++) { float pa = (p[k] >> 24) * wt[k]; a += pa; r += ((p[k] >> 16) & 255) * pa; g += ((p[k] >> 8) & 255) * pa; b += (p[k] & 255) * pa; }
    if (a < 1e-3f) return 0;
    return RGBA((int)(r / a + .5f), (int)(g / a + .5f), (int)(b / a + .5f), (int)(a + .5f));
}

Image img_scaled(const Image *src, int w, int h) {
    Image d = img_new(w, h);
    /* box-prefilter when shrinking a lot */
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
        d.px[y * w + x] = sample(src, (x + .5f) * src->w / w, (y + .5f) * src->h / h);
    return d;
}

static void blur_pass(uint32_t *px, int w, int h, int r, int stride, int step, int lines, int len) {
    uint32_t *tmp = malloc(sizeof(uint32_t) * len);
    (void)w; (void)h;
    for (int l = 0; l < lines; l++) {
        uint32_t *row = px + l * stride;
        int s[4] = { 0 }; int n = 2 * r + 1;
        for (int i = -r; i <= r; i++) { int j = i < 0 ? 0 : i >= len ? len - 1 : i; uint32_t p = row[j * step]; s[0] += p >> 24; s[1] += (p >> 16) & 255; s[2] += (p >> 8) & 255; s[3] += p & 255; }
        for (int i = 0; i < len; i++) {
            tmp[i] = RGBA(s[1] / n, s[2] / n, s[3] / n, s[0] / n);
            int a = i - r < 0 ? 0 : i - r, b = i + r + 1 >= len ? len - 1 : i + r + 1;
            uint32_t pa = row[a * step], pb = row[b * step];
            s[0] += (pb >> 24) - (pa >> 24); s[1] += ((pb >> 16) & 255) - ((pa >> 16) & 255); s[2] += ((pb >> 8) & 255) - ((pa >> 8) & 255); s[3] += (pb & 255) - (pa & 255);
        }
        for (int i = 0; i < len; i++) row[i * step] = tmp[i];
    }
    free(tmp);
}
void img_blur(Image *im, int radius) {
    if (radius < 1) return;
    for (int k = 0; k < 3; k++) {
        blur_pass(im->px, im->w, im->h, radius, im->w, 1, im->h, im->w);
        blur_pass(im->px, im->w, im->h, radius, 1, im->w, im->w, im->h);
    }
}

void gfx_clip(int x, int y, int w, int h) { cx0 = x; cy0 = y; cx1 = x + w; cy1 = y + h; }
void gfx_noclip(Image *c) { cx0 = cy0 = 0; cx1 = c->w; cy1 = c->h; }
void gfx_clear(Image *c, Color col) { for (int i = 0; i < c->w * c->h; i++) c->px[i] = col; gfx_noclip(c); }

static inline void blend(uint32_t *d, Color s, float cov) {
    int a = (int)((s >> 24) * cov + .5f);
    if (a <= 0) return;
    if (a >= 255) { *d = s | 0xFF000000u; return; }
    uint32_t p = *d; int ia = 255 - a;
    int r = (((s >> 16) & 255) * a + ((p >> 16) & 255) * ia) / 255;
    int g = (((s >> 8) & 255) * a + ((p >> 8) & 255) * ia) / 255;
    int b = ((s & 255) * a + (p & 255) * ia) / 255;
    int da = a + ((p >> 24) * ia) / 255;
    *d = RGBA(r, g, b, da);
}

static void bounds(Image *c, float x, float y, float w, float h, int *x0, int *y0, int *x1, int *y1) {
    (void)c;
    *x0 = (int)floorf(x); *y0 = (int)floorf(y); *x1 = (int)ceilf(x + w); *y1 = (int)ceilf(y + h);
    if (*x0 < cx0) *x0 = cx0; if (*y0 < cy0) *y0 = cy0; if (*x1 > cx1) *x1 = cx1; if (*y1 > cy1) *y1 = cy1;
}

/* signed distance to a rounded rect, negative inside */
static inline float rr_dist(float px, float py, float x, float y, float w, float h, float r) {
    float hx = w * .5f, hy = h * .5f; float qx = fabsf(px - (x + hx)) - (hx - r), qy = fabsf(py - (y + hy)) - (hy - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy; if (in > 0) in = 0;
    return sqrtf(ox * ox + oy * oy) + in - r;
}

static void rect_fill(Image *c, float x, float y, float w, float h, float r, Color a, Color b, int mode) {
    int x0, y0, x1, y1; bounds(c, x, y, w, h, &x0, &y0, &x1, &y1);
    if (r > w * .5f) r = w * .5f; if (r > h * .5f) r = h * .5f;
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        float d = rr_dist(px + .5f, py + .5f, x, y, w, h, r), cov = .5f - d;
        if (cov <= 0) continue; if (cov > 1) cov = 1;
        Color col = a;
        if (mode) {
            float t = mode == 1 ? (py + .5f - y) / h : (px + .5f - x) / w; if (t < 0) t = 0; if (t > 1) t = 1;
            int ca = (int)((a >> 24) + (((int)(b >> 24)) - (int)(a >> 24)) * t), cr = (int)(((a >> 16) & 255) + (((int)((b >> 16) & 255)) - (int)((a >> 16) & 255)) * t);
            int cg = (int)(((a >> 8) & 255) + (((int)((b >> 8) & 255)) - (int)((a >> 8) & 255)) * t), cb = (int)((a & 255) + (((int)(b & 255)) - (int)(a & 255)) * t);
            col = RGBA(cr, cg, cb, ca);
        }
        blend(&c->px[py * c->w + px], col, cov);
    }
}
void gfx_rect(Image *c, float x, float y, float w, float h, float r, Color col) { rect_fill(c, x, y, w, h, r, col, col, 0); }
void gfx_rect_vgrad(Image *c, float x, float y, float w, float h, float r, Color t, Color b) { rect_fill(c, x, y, w, h, r, t, b, 1); }
void gfx_rect_hgrad(Image *c, float x, float y, float w, float h, float r, Color l, Color rr) { rect_fill(c, x, y, w, h, r, l, rr, 2); }

void gfx_frame(Image *c, float x, float y, float w, float h, float r, float t, Color col) {
    int x0, y0, x1, y1; bounds(c, x - 1, y - 1, w + 2, h + 2, &x0, &y0, &x1, &y1);
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        float d = rr_dist(px + .5f, py + .5f, x, y, w, h, r);
        float cov = (.5f - d) < 1 ? (.5f - d) : 1; float ci = (d + t + .5f) < 1 ? (d + t + .5f) : 1;
        if (cov <= 0 || ci <= 0) continue;
        blend(&c->px[py * c->w + px], col, cov * ci);
    }
}

void gfx_shadow(Image *c, float x, float y, float w, float h, float r, float blur, Color col) {
    int x0, y0, x1, y1; bounds(c, x - blur, y - blur, w + 2 * blur, h + 2 * blur, &x0, &y0, &x1, &y1);
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        float d = rr_dist(px + .5f, py + .5f, x, y, w, h, r);
        float t = d <= 0 ? 1 : 1 - d / blur; if (t <= 0) continue;
        blend(&c->px[py * c->w + px], col, t * t * (3 - 2 * t));
    }
}

void gfx_circle(Image *c, float cx, float cy, float r, Color col) { gfx_rect(c, cx - r, cy - r, 2 * r, 2 * r, r, col); }

void gfx_line(Image *c, float ax, float ay, float bx, float by, float t, Color col) {
    int x0, y0, x1, y1;
    float lx = ax < bx ? ax : bx, ly = ay < by ? ay : by;
    bounds(c, lx - t, ly - t, fabsf(bx - ax) + 2 * t, fabsf(by - ay) + 2 * t, &x0, &y0, &x1, &y1);
    float dx = bx - ax, dy = by - ay, L2 = dx * dx + dy * dy; if (L2 < 1e-6f) L2 = 1e-6f;
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        float qx = px + .5f - ax, qy = py + .5f - ay, s = (qx * dx + qy * dy) / L2; if (s < 0) s = 0; if (s > 1) s = 1;
        float ex = qx - s * dx, ey = qy - s * dy, d = sqrtf(ex * ex + ey * ey) - t * .5f;
        float cov = .5f - d; if (cov <= 0) continue; if (cov > 1) cov = 1;
        blend(&c->px[py * c->w + px], col, cov);
    }
}

void gfx_image(Image *c, const Image *im, float x, float y, float w, float h, float op) {
    if (!im || !im->w) return;
    int x0, y0, x1, y1; bounds(c, x, y, w, h, &x0, &y0, &x1, &y1);
    float sx = im->w / w, sy = im->h / h;
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        uint32_t s = sample(im, (px + .5f - x) * sx, (py + .5f - y) * sy);
        blend(&c->px[py * c->w + px], s, op);
    }
}

void gfx_image_cover(Image *c, const Image *im, float x, float y, float w, float h, float op) {
    if (!im || !im->w) return;
    float s = w / im->w > h / im->h ? w / im->w : h / im->h, dw = im->w * s, dh = im->h * s;
    int ox0 = cx0, oy0 = cy0, ox1 = cx1, oy1 = cy1;
    int nx0 = (int)x > cx0 ? (int)x : cx0, ny0 = (int)y > cy0 ? (int)y : cy0, nx1 = (int)(x + w) < cx1 ? (int)(x + w) : cx1, ny1 = (int)(y + h) < cy1 ? (int)(y + h) : cy1;
    cx0 = nx0; cy0 = ny0; cx1 = nx1; cy1 = ny1;
    gfx_image(c, im, x + (w - dw) * .5f, y + (h - dh) * .5f, dw, dh, op);
    cx0 = ox0; cy0 = oy0; cx1 = ox1; cy1 = oy1;
}

static void rot_generic(Image *c, const Image *im, float cx, float cy, float w, float h, float deg, float op, Color col) {
    float a = deg * 3.14159265f / 180, ca = cosf(a), sa = sinf(a);
    float ex = (fabsf(w * ca) + fabsf(h * sa)) * .5f + 2, ey = (fabsf(w * sa) + fabsf(h * ca)) * .5f + 2;
    int x0, y0, x1, y1; bounds(c, cx - ex, cy - ey, 2 * ex, 2 * ey, &x0, &y0, &x1, &y1);
    for (int py = y0; py < y1; py++) for (int px = x0; px < x1; px++) {
        float dx = px + .5f - cx, dy = py + .5f - cy;
        float u = dx * ca + dy * sa + w * .5f, v = -dx * sa + dy * ca + h * .5f;   /* local coords */
        float cu = (u < .5f ? u + .5f : (w - u) + .5f), cv = (v < .5f ? v + .5f : (h - v) + .5f);
        float cov = cu < cv ? cu : cv; if (cov <= 0) continue; if (cov > 1) cov = 1;
        uint32_t s = im ? sample(im, u * im->w / w, v * im->h / h) : col;
        blend(&c->px[py * c->w + px], s, cov * op);
    }
}
void gfx_image_rot(Image *c, const Image *im, float cx, float cy, float w, float h, float deg, float op) { if (im && im->w) rot_generic(c, im, cx, cy, w, h, deg, op, 0); }
void gfx_rect_rot(Image *c, float cx, float cy, float w, float h, float deg, Color col) { rot_generic(c, NULL, cx, cy, w, h, deg, 1, col); }

/* ---- text: glyph cache per (font, pixel size) ---- */
typedef struct { stbtt_fontinfo info; unsigned char *data; int ok; } Font;
static Font fonts[F_COUNT];
typedef struct { int font, size; struct { unsigned char *bm; int w, h, xo, yo; float adv; } g[256]; float ascent; } Cache;
#define NCACHE 48
static Cache *caches[NCACHE]; static int ncache;

int font_load(int id, const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    fonts[id].data = malloc(n); if (fread(fonts[id].data, 1, n, f) != (size_t)n) { fclose(f); return 0; } fclose(f);
    fonts[id].ok = stbtt_InitFont(&fonts[id].info, fonts[id].data, stbtt_GetFontOffsetForIndex(fonts[id].data, 0));
    return fonts[id].ok;
}

static Cache *cache_get(int font, float px) {
    int size = (int)(px * 2 + .5f);   /* half-pixel steps */
    for (int i = 0; i < ncache; i++) if (caches[i]->font == font && caches[i]->size == size) return caches[i];
    if (ncache == NCACHE) { /* drop the oldest */
        Cache *o = caches[0]; for (int k = 0; k < 256; k++) free(o->g[k].bm); free(o);
        memmove(caches, caches + 1, sizeof caches[0] * (NCACHE - 1)); ncache--;
    }
    Cache *c = calloc(1, sizeof *c); c->font = font; c->size = size;
    Font *f = &fonts[font];
    if (f->ok) {
        float sc = stbtt_ScaleForPixelHeight(&f->info, size / 2.f);
        int asc, desc, gap; stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap); c->ascent = asc * sc;
        for (int ch = 32; ch < 256; ch++) {
            int adv, lsb; stbtt_GetCodepointHMetrics(&f->info, ch, &adv, &lsb); c->g[ch].adv = adv * sc;
            c->g[ch].bm = stbtt_GetCodepointBitmap(&f->info, sc, sc, ch, &c->g[ch].w, &c->g[ch].h, &c->g[ch].xo, &c->g[ch].yo);
        }
    }
    caches[ncache++] = c;
    return c;
}

static int next_cp(const char **s) {   /* UTF-8 -> Latin-1-ish codepoint; others become '?' */
    const unsigned char *p = (const unsigned char *)*s; int cp;
    if (p[0] < 0x80) { cp = p[0]; *s += 1; }
    else if ((p[0] & 0xE0) == 0xC0 && p[1]) { cp = ((p[0] & 31) << 6) | (p[1] & 63); *s += 2; }
    else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) { cp = ((p[0] & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); *s += 3;
        if (cp == 0x2014 || cp == 0x2013) cp = '-'; else if (cp == 0x2019 || cp == 0x2018) cp = '\''; else if (cp == 0x2026) cp = 0x85; else if (cp == 0x2022) cp = 0xB7; else if (cp == 0x2192) cp = '>'; else cp = '?'; }
    else { cp = '?'; *s += 1; while ((**s & 0xC0) == 0x80) (*s)++; }
    return cp > 255 ? '?' : cp;
}

float font_ascent(int font, float px) { return cache_get(font, px)->ascent; }

float text_width(int font, float px, float sp, const char *s) {
    Cache *c = cache_get(font, px); float w = 0; int prev = 0;
    while (*s) { int cp = next_cp(&s); if (cp == 0x85) { w += 3 * c->g['.'].adv; continue; }
        if (prev && fonts[font].ok) w += stbtt_GetCodepointKernAdvance(&fonts[font].info, prev, cp) * stbtt_ScaleForPixelHeight(&fonts[font].info, c->size / 2.f);
        w += c->g[cp].adv + sp; prev = cp; }
    return w > 0 ? w - sp : 0;
}

float text_draw(Image *cv, int font, float px, float sp, float x, float y, Color col, const char *s) {
    Cache *c = cache_get(font, px); float pen = x, base = y + c->ascent; int prev = 0;
    float ks = fonts[font].ok ? stbtt_ScaleForPixelHeight(&fonts[font].info, c->size / 2.f) : 0;
    while (*s) {
        int cp = next_cp(&s);
        if (cp == 0x85) { for (int k = 0; k < 3; k++) { pen += text_draw(cv, font, px, 0, pen, y, col, ".") + sp; } continue; }
        if (prev && ks) pen += stbtt_GetCodepointKernAdvance(&fonts[font].info, prev, cp) * ks;
        prev = cp;
        typeof(c->g[0]) *g = &c->g[cp];
        int gx = (int)floorf(pen + .5f) + g->xo, gy = (int)floorf(base + .5f) + g->yo;
        for (int j = 0; j < g->h; j++) { int py = gy + j; if (py < cy0 || py >= cy1) continue;
            for (int i = 0; i < g->w; i++) { int pxx = gx + i; if (pxx < cx0 || pxx >= cx1) continue;
                unsigned char a = g->bm[j * g->w + i]; if (a) blend(&cv->px[py * cv->w + pxx], col, a / 255.f); } }
        pen += g->adv + sp;
    }
    return pen - x - sp;
}

float text_wrap(Image *cv, int font, float px, float lh, float x, float y, float w, Color col, const char *s, int draw) {
    char line[1024], word[256]; float yy = y; int ln = 0; line[0] = 0;
    const char *p = s;
    while (1) {
        int wl = 0; while (*p == ' ') p++;
        int nl = 0;
        while (*p && *p != ' ' && *p != '\n' && wl < 255) word[wl++] = *p++;
        word[wl] = 0; if (*p == '\n') { nl = 1; p++; }
        if (wl) {
            char tryl[1300]; snprintf(tryl, sizeof tryl, "%s%s%s", line, ln ? " " : "", word);
            if (ln && text_width(font, px, 0, tryl) > w) { if (draw) text_draw(cv, font, px, 0, x, yy, col, line); yy += lh; snprintf(line, sizeof line, "%s", word); }
            else snprintf(line, sizeof line, "%s", tryl);
            ln = 1;
        }
        if (nl || !*p) { if (ln) { if (draw) text_draw(cv, font, px, 0, x, yy, col, line); yy += lh; } line[0] = 0; ln = 0; if (!*p) break; }
    }
    return yy - y;
}
