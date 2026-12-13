/* Honor Launcher: small software renderer (RGBA canvas, shapes, images, text). */
#pragma once
#include <stdint.h>

typedef struct { int w, h; uint32_t *px; } Image;      /* 0xAARRGGBB, straight alpha */
typedef uint32_t Color;
#define RGBA(r, g, b, a) ((Color)(((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b)))
#define HEX(h, a) RGBA(((h) >> 16) & 255, ((h) >> 8) & 255, (h) & 255, a)

Image img_new(int w, int h);
void img_free(Image *im);
Image img_load(const char *path);                      /* PNG/JPG via stb_image; w == 0 on failure */
int img_save_png(const Image *im, const char *path);
Image img_scaled(const Image *src, int w, int h);       /* bilinear */
void img_blur(Image *im, int radius);                   /* 3-pass box blur */

/* drawing onto a canvas; clip rect applies to everything */
void gfx_clip(int x, int y, int w, int h);
void gfx_noclip(Image *c);
void gfx_clear(Image *c, Color col);
void gfx_rect(Image *c, float x, float y, float w, float h, float radius, Color col);
void gfx_rect_vgrad(Image *c, float x, float y, float w, float h, float radius, Color top, Color bottom);
void gfx_rect_hgrad(Image *c, float x, float y, float w, float h, float radius, Color left, Color right);
void gfx_frame(Image *c, float x, float y, float w, float h, float radius, float thick, Color col);
void gfx_shadow(Image *c, float x, float y, float w, float h, float radius, float blur, Color col);
void gfx_circle(Image *c, float cx, float cy, float r, Color col);
void gfx_line(Image *c, float x0, float y0, float x1, float y1, float thick, Color col);
/* image into rect (sx,sy,sw,sh of the source; sw == 0 means all), opacity 0..1 */
void gfx_image(Image *c, const Image *im, float x, float y, float w, float h, float opacity);
void gfx_image_cover(Image *c, const Image *im, float x, float y, float w, float h, float opacity);
/* rotated image, centred at cx,cy, size w x h, angle in degrees */
void gfx_image_rot(Image *c, const Image *im, float cx, float cy, float w, float h, float deg, float opacity);
void gfx_rect_rot(Image *c, float cx, float cy, float w, float h, float deg, Color col);

/* text */
enum { F_REG, F_MED, F_SEMI, F_BOLD, F_MONO, F_COUNT };
int font_load(int id, const char *path);
float text_width(int font, float px, float spacing, const char *s);
float text_draw(Image *c, int font, float px, float spacing, float x, float y, Color col, const char *s); /* y = top; returns width */
/* wraps to width, returns height used */
float text_wrap(Image *c, int font, float px, float line_h, float x, float y, float w, Color col, const char *s, int draw);
float font_ascent(int font, float px);
