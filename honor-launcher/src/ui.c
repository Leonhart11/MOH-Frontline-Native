/* Honor Launcher: pages, widgets and theme. Layout is in logical units (1600 x 960) times the window scale. */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

void game_set_install(Game *g, const char *folder);

/* ---- theme ---- */
static const Color C_BG = HEX(0x14130f, 255), C_PANEL = HEX(0x1b1a15, 255), C_LINE = HEX(0x2c2a22, 255), C_KHAKI = HEX(0xc9b88a, 255),
                   C_PAPER = HEX(0xe8dcc0, 255), C_DIM = HEX(0xbab095, 255), C_TEXT2 = HEX(0xe8e0cb, 255), C_OK = HEX(0x9fbf72, 255), C_WARN = HEX(0xc9a03a, 255);
static Color acc, acc2, accd;   /* current game's accent (defaults: field orange) */

enum { P_PLAY, P_GRAPHICS, P_AUDIO, P_CONTROLS, P_MUSIC, P_SAVES, P_SETUP, P_FILES, P_LAUNCHER, P_LOG, P_COUNT };
static const char *page_names[P_COUNT] = { "Play", "Graphics", "Audio", "Controls", "HQ music", "Save games", "Set up", "Game files", "Launcher", "Log" };

static char g_root[PATHMAX], g_data[PATHMAX], g_cfg[PATHMAX + 32], g_log[PATHMAX + 32];
static int g_page, g_sel, g_quit;
static float S = 1;              /* current scale */
static Image *C;                 /* current canvas */
static float mx = -1, my = -1; static int mdown, mclick; static float wheel;
static int hot_id, active_id;    /* widget ids under the mouse / being dragged */
static float scroll[P_COUNT];
static char g_status[256]; static long long g_status_t;
static Image g_default_bg; static long long g_t0;
static int g_shot = 0; static long long g_shot_t;
static Image bgcache; static int bg_key = -1;

static void status(const char *fmt, const char *a) { snprintf(g_status, sizeof g_status, fmt, a ? a : ""); g_status_t = plat_now_ms(); }

/* ---- logical drawing helpers ---- */
#define X(v) ((v) * S)
static void R(float x, float y, float w, float h, float r, Color c) { gfx_rect(C, X(x), X(y), X(w), X(h), X(r), c); }
static void RV(float x, float y, float w, float h, float r, Color a, Color b) { gfx_rect_vgrad(C, X(x), X(y), X(w), X(h), X(r), a, b); }
static void RH(float x, float y, float w, float h, float r, Color a, Color b) { gfx_rect_hgrad(C, X(x), X(y), X(w), X(h), X(r), a, b); }
static void FR(float x, float y, float w, float h, float r, float t, Color c) { gfx_frame(C, X(x), X(y), X(w), X(h), X(r), X(t) < 1 ? 1 : X(t), c); }
static void SH(float x, float y, float w, float h, float r, float b, Color c) { gfx_shadow(C, X(x), X(y), X(w), X(h), X(r), X(b), c); }
/* Text size (Launcher page): everything under 19 is drawn larger than the layout says, the smallest the most (a 12 becomes
 * 12, 15, 16.5 or 18), and moved up a little so it keeps its middle. */
static const char *const n_text[] = { "Small", "Medium", "Large", "Extra large" };
static float g_grow = .43f;
static void text_size_load(void) { static const float k[] = { 0, .43f, .64f, .85f }; int v = ini_geti(g_cfg, "Launcher", "TextSize", 1); g_grow = k[v < 0 ? 0 : v > 3 ? 3 : v]; }
static float rd(float px) { return px < 19 ? px + (19 - px) * g_grow : px; }
static float T(int f, float px, float sp, float x, float y, Color c, const char *s) { y -= (rd(px) - px) * .6f; px = rd(px); return text_draw(C, f, X(px), X(sp), X(x), X(y), c, s) / S; }
static float TW(int f, float px, float sp, const char *s) { px = rd(px); return text_width(f, X(px), X(sp), s) / S; }
static float TWRAP(int f, float px, float lh, float x, float y, float w, Color c, const char *s) { y -= (rd(px) - px) * .6f; lh += (rd(px) - px) * .8f; px = rd(px); return text_wrap(C, f, X(px), X(lh), X(x), X(y), X(w), c, s, 1) / S; }
static Color alpha(Color c, int a) { return (c & 0x00FFFFFF) | ((uint32_t)a << 24); }
static int inside(float x, float y, float w, float h) { return mx >= x && mx < x + w && my >= y && my < y + h; }

/* ---- widgets ---- */
static int button(int id, float x, float y, float w, float h, const char *label, int primary, int enabled) {
    int hov = enabled && inside(x, y, w, h); if (hov) hot_id = id;
    if (primary) {
        if (enabled) SH(x, y + 8, w, h, 3, 24, alpha(acc2, hov ? 110 : 80));
        RV(x, y, w, h, 3, enabled ? (hov ? acc : acc) : HEX(0x3a382e, 255), enabled ? acc2 : HEX(0x2e2c24, 255));
        FR(x, y, w, h, 3, 1, enabled ? alpha(acc, 255) : HEX(0x444034, 255));
        if (hov) R(x, y, w, h, 3, HEX(0xffffff, 18));
        float tw = TW(F_SEMI, 17, 1.5f, label); T(F_SEMI, 17, 1.5f, x + (w - tw) / 2, y + (h - 21) / 2, enabled ? HEX(0xffffff, 255) : C_DIM, label);
    } else {
        R(x, y, w, h, 3, hov ? HEX(0x2b2920, 255) : HEX(0x22201a, 255)); FR(x, y, w, h, 3, 1, hov ? HEX(0x55503f, 255) : HEX(0x3d392d, 255));
        float tw = TW(F_REG, 15, 0, label); T(F_REG, 15, 0, x + (w - tw) / 2, y + (h - 19) / 2, enabled ? HEX(0xd8cfb6, 255) : C_DIM, label);
    }
    return enabled && hov && mclick;
}

static void chip(float *x, float y, const char *label, Color dot) {
    float w = TW(F_REG, 12.5f, .3f, label) + 32;
    R(*x, y, w, 30, 2, HEX(0x000000, 90)); FR(*x, y, w, 30, 2, 1, HEX(0x3d392d, 255));
    gfx_circle(C, X(*x + 14), X(y + 15), X(3.5f), dot);
    T(F_REG, 12.5f, .3f, *x + 24, y + 7, HEX(0xcfc5aa, 255), label);
    *x += w + 10;
}

static void eyebrow(float x, float y, const char *s) { T(F_MONO, 12, 2, x, y, C_KHAKI, s); }

/* settings rows */
typedef struct { const char *label, *help, *sec, *key; int kind, def, lo, hi, step; const char *const *names; const int *vals; } Setting;   /* vals: what S_CHOICE writes (else lo + i) */
enum { S_TOGGLE, S_SLIDER, S_CHOICE, S_HEAD };

static char *game_ini(Game *g, char *out) { snprintf(out, PATHMAX + 64, "%s/%s", g->install, g->settings_rel ? g->settings_rel : "launcher.ini"); return out; }

static float setting_row(int id, float x, float y, float w, const Setting *s, Game *g) {
    char ini[PATHMAX + 64]; game_ini(g, ini);
    if (s->sec && !strcmp(s->sec, "Settings")) snprintf(ini, sizeof ini, "%s/user/Config/GFX.ini", g->install);   /* where the game keeps the aspect ratio */
    if (s->sec && !strcmp(s->sec, "Launcher") && !strcmp(s->key, "TextSize")) snprintf(ini, sizeof ini, "%s", g_cfg);   /* the launcher's own */
    if (s->kind == S_HEAD) { eyebrow(x, y + 18, s->label); return 46; }
    int v = ini_geti(ini, s->sec, s->key, s->def);
    float h = s->help ? 66 : 54;
    int hov = inside(x, y, w, h - 6); if (hov) hot_id = id;
    R(x, y, w, h - 6, 4, hov ? HEX(0x211f19, 235) : HEX(0x1b1a15, 225)); FR(x, y, w, h - 6, 4, 1, HEX(0x34312a, 255));
    T(F_MED, 15.5f, 0, x + 20, y + (s->help ? 11 : 16), C_PAPER, s->label);
    if (s->help) T(F_REG, 12.5f, 0, x + 20, y + 34, C_DIM, s->help);
    float cy = y + (h - 6) / 2;
    if (s->kind == S_TOGGLE) {
        float tx = x + w - 74;
        RH(tx, cy - 13, 52, 26, 13, v ? acc : HEX(0x3a372d, 255), v ? acc2 : HEX(0x2e2c24, 255));
        gfx_circle(C, X(v ? tx + 39 : tx + 13), X(cy), X(10), HEX(0xf1e9d6, 255));
        if (hov && mclick) { ini_seti(ini, s->sec, s->key, !v); }
    } else if (s->kind == S_SLIDER) {
        float sx = x + w - 360, sw = 250;
        if (v < s->lo) v = s->lo; if (v > s->hi) v = s->hi;
        float t = (float)(v - s->lo) / (s->hi - s->lo);
        R(sx, cy - 3, sw, 6, 3, HEX(0x12110d, 255)); RH(sx, cy - 3, sw * t, 6, 3, acc2, acc);
        gfx_circle(C, X(sx + sw * t), X(cy), X(9), HEX(0xf1e9d6, 255));
        char b[48];
        if (s->names) snprintf(b, sizeof b, "%s", s->names[(v - s->lo) / (s->step ? s->step : 1)]); else snprintf(b, sizeof b, "%d", v);
        T(F_MED, 14, 0, sx + sw + 22, cy - 9, C_TEXT2, b);
        if (inside(sx - 10, cy - 14, sw + 20, 28) && mdown && (active_id == 0 || active_id == id)) active_id = id;
        if (active_id == id && mdown) {
            float nt = (mx - sx) / sw; if (nt < 0) nt = 0; if (nt > 1) nt = 1;
            int nv = s->lo + (int)roundf(nt * (s->hi - s->lo) / s->step) * s->step;
            if (nv != v) ini_seti(ini, s->sec, s->key, nv);
        }
        if (hov && wheel != 0) { int nv = v + (wheel > 0 ? s->step : -s->step); if (nv < s->lo) nv = s->lo; if (nv > s->hi) nv = s->hi; ini_seti(ini, s->sec, s->key, nv); wheel = 0; }
    } else if (s->kind == S_CHOICE) {
        int n = s->hi - s->lo + 1; float bw = n > 3 ? 92 : 112, bx = x + w - 20 - n * bw;
        for (int i = 0; i < n; i++) {
            int iv = s->vals ? s->vals[i] : s->lo + i, on = v == iv; float px = bx + i * bw; int hv = inside(px, cy - 16, bw - 6, 32);
            R(px, cy - 16, bw - 6, 32, 3, on ? accd : (hv ? HEX(0x2b2920, 255) : HEX(0x22201a, 255)));
            FR(px, cy - 16, bw - 6, 32, 3, 1, on ? acc : HEX(0x3d392d, 255));
            float tw = TW(F_REG, 13.5f, 0, s->names[i]); T(F_REG, 13.5f, 0, px + (bw - 6 - tw) / 2, cy - 9, on ? HEX(0xffffff, 255) : C_TEXT2, s->names[i]);
            if (hv && mclick) ini_seti(ini, s->sec, s->key, iv);
        }
    }
    return h;
}

/* Frontline's settings (the native game reads these from launcher.ini at start; see native/host/main.c) */
static const char *const n_scale[] = { "1x  640x528", "2x", "3x", "4x", "5x", "6x" };
static const char *const n_fps[] = { "30", "60", "120", "144", "240", "Unlimited" };
static const int v_fps[] = { 30, 60, 120, 144, 240, 0 };
static const char *const n_vsync[] = { "Off", "On", "G-Sync" };
static const char *const n_ar[] = { "4:3", "16:9" };
static const Setting set_gfx[] = {
    { "PICTURE", 0, 0, 0, S_HEAD },
    { "Internal resolution", "Higher is sharper; 3x suits a 1440p screen", "Launcher", "NativeScale", S_SLIDER, 3, 1, 6, 1, n_scale },
    { "Aspect ratio", "Widescreen shows more to the sides", "Settings", "AspectRatio", S_CHOICE, 1, 0, 1, 1, n_ar },
    { "Field of view", "Percent of the original", "Launcher", "Fov", S_SLIDER, 100, 50, 150, 5, 0 },
    { "Draw distance", "How far away things are still drawn", "Launcher", "DrawDistance", S_SLIDER, 200, 100, 400, 25, 0 },
    { "Crosshair", 0, "Launcher", "Crosshair", S_TOGGLE, 0 },
    { "FRAME RATE", 0, 0, 0, S_HEAD },
    { "Frame limit", "The most frames a second in missions", "Launcher", "FrameLimit", S_CHOICE, 60, 0, 5, 1, n_fps, v_fps },
    { "Frame pacing", 0, "Launcher", "FramePace", S_TOGGLE, 1 },
    { "VSync", "G-Sync: for G-Sync / FreeSync screens, caps 3 under the refresh rate", "Launcher", "NativeVSync", S_CHOICE, 0, 0, 2, 1, n_vsync },
};
static const Setting set_audio[] = {
    { "VOLUME", 0, 0, 0, S_HEAD },
    { "Master volume", 0, "Launcher", "Volume", S_SLIDER, 70, 0, 100, 5, 0 },
    { "MUSIC", 0, 0, 0, S_HEAD },
    { "HQ music", "Use the rebuilt soundtrack when it's there (see the HQ music page)", "Launcher", "HQMusic", S_TOGGLE, 1 },
};
static const Setting set_ctl[] = {
    { "MOUSE", 0, 0, 0, S_HEAD },
    { "Direct mouse aim", "Aim with the mouse like a PC shooter", "Launcher", "DirectMouse", S_TOGGLE, 1 },
    { "Mouse sensitivity", 0, "Launcher", "DirectSens", S_SLIDER, 4, 1, 40, 1, 0 },
    { "Zoomed sensitivity", "Percent, while aiming or zoomed in", "Launcher", "ZoomSens", S_SLIDER, 50, 5, 100, 5, 0 },
    { "Invert left/right", 0, "Launcher", "InvertX", S_TOGGLE, 0 },
    { "Invert up/down", 0, "Launcher", "InvertY", S_TOGGLE, 0 },
    { "Mouse wheel zoom", "The wheel zooms scoped weapons", "Launcher", "WheelZoom", S_TOGGLE, 1 },
    { "GAME", 0, 0, 0, S_HEAD },
    { "Skip intro movies", 0, "Launcher", "SkipIntro", S_TOGGLE, 1 },
    { "Auto-save after missions", 0, "Launcher", "AutoSave", S_TOGGLE, 1 },
};

static void settings_page(const char *title, const char *sub, const Setting *s, int n) {
    Game *g = &g_games[g_sel];
    float x = 276, y = 44, w = LW - 276 - 56;
    char eb[96]; snprintf(eb, sizeof eb, "%s  ·  SETTINGS", g->title); for (char *p = eb; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    eyebrow(x, y, eb);
    T(F_BOLD, 40, 0, x, y + 22, C_PAPER, title);
    T(F_REG, 15, 0, x, y + 78, C_TEXT2, sub);
    if (g->state != G_READY) { T(F_REG, 15, 0, x, y + 130, C_WARN, "Choose the game folder on the Game files page first."); return; }
    float total = 0; for (int i = 0; i < n; i++) total += s[i].kind == S_HEAD ? 46 : s[i].help ? 66 : 54;
    float top = y + 110, view = LH - top - 40, maxs = total - view; if (maxs < 0) maxs = 0;
    if (inside(x, top, w, view) && wheel != 0 && hot_id == 0) { scroll[g_page] -= wheel * 60; }
    if (scroll[g_page] < 0) scroll[g_page] = 0; if (scroll[g_page] > maxs) scroll[g_page] = maxs;
    gfx_clip((int)X(x - 4), (int)X(top), (int)X(w + 8), (int)X(view));
    float yy = top - scroll[g_page];
    for (int i = 0; i < n; i++) yy += setting_row(1000 + i, x, yy, w, &s[i], g);
    gfx_noclip(C);
}

/* ---- default (game-less) background: an original topographic war map, drawn once ---- */
static void make_default_bg(void) {
    int w = 1380, h = 960; g_default_bg = img_new(w, h);
    Image *sv = C; float ss = S; C = &g_default_bg; S = 1; gfx_noclip(C);
    gfx_clear(C, HEX(0x2a271d, 255));
    for (int x = 0; x < w; x += 80) gfx_line(C, x, 0, x, h, 1, HEX(0x3a3628, 255));
    for (int y = 0; y < h; y += 80) gfx_line(C, 0, y, w, y, 1, HEX(0x3a3628, 255));
    for (int k = 0; k < 6; k++) {   /* contour lines */
        float px = 0, py = 0;
        for (int i = 0; i <= 120; i++) {
            float t = i / 120.f, yy = -20 + t * 1000, xx = 600 + k * 50 + 160 * sinf(t * 3.1f + k * .3f) + t * 520;
            if (i) gfx_line(C, px, py, xx, yy, 1.4f, HEX(0x4b4533, 255)); px = xx; py = yy;
        }
    }
    for (int r = 0; r < 3; r++) gfx_frame(C, 1120 - 90 + r * 31, 250 - 55 + r * 20, 180 - r * 62, 110 - r * 40, 55 - r * 20, 1.4f, HEX(0x4b4533, 255));
    for (int i = 0; i < 14; i++) { float t0 = i / 14.f, t1 = t0 + .04f; gfx_line(C, 760 + 280 * t0, 620 - 200 * t0, 760 + 280 * t1, 620 - 200 * t1, 3, HEX(0x8e2b1c, 190)); }
    gfx_line(C, 1108, 238, 1132, 262, 3, HEX(0x8e2b1c, 190)); gfx_line(C, 1132, 238, 1108, 262, 3, HEX(0x8e2b1c, 190));
    gfx_frame(C, 1104, 234, 32, 32, 16, 3, HEX(0x8e2b1c, 190));
    T(F_MONO, 14, 3, 1150, 200, HEX(0x6b6247, 255), "OBJ. 7");
    srand(7); for (int i = 0; i < w * h; i++) { int n = (rand() & 31) - 16; uint32_t p = g_default_bg.px[i];
        int r = ((p >> 16) & 255) + n, g = ((p >> 8) & 255) + n, b = (p & 255) + n; r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
        g_default_bg.px[i] = RGBA(r, g, b, 255); }
    C = sv; S = ss;
}

/* the original dossier folder, used when there's no art */
static void dossier(float x, float y, Game *g) {
    float cx = x + 150, cy = y + 195;
    gfx_shadow(C, X(x + 10), X(y + 30), X(300), X(390), X(6), X(50), HEX(0x000000, 150));
    gfx_rect_rot(C, X(cx - 80), X(cy - 200), X(120), X(30), -2, HEX(0xa8925f, 255));
    gfx_rect_rot(C, X(cx), X(cy), X(300), X(390), -2, HEX(0xb39c66, 255));
    gfx_rect_rot(C, X(cx + 2), X(cy - 70), X(244), X(120), -2, C_PAPER);
    float a = -2 * 3.14159f / 180;
    /* label text, drawn roughly straight (the 2 degree tilt is hard to see on text) */
    float lx = cx - 108 + 4, ly = cy - 122;
    T(F_MONO, 12, 0, lx, ly, HEX(0x2a2418, 255), "SUBJECT");
    char up[64]; snprintf(up, sizeof up, "%s", g->title); for (char *p = up; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    T(F_BOLD, 24, 1, lx, ly + 18, HEX(0x2a2418, 255), up);
    char l1[96]; snprintf(l1, sizeof l1, "THEATRE: %s", g->fact_left); T(F_MONO, 11.5f, 0, lx, ly + 54, HEX(0x2a2418, 255), l1);
    snprintf(l1, sizeof l1, "STATUS: %s", g->state == G_READY ? "READY" : g->state == G_PLANNED ? "PLANNED" : "AWAITING ORDERS");
    T(F_MONO, 11.5f, 0, lx, ly + 72, HEX(0x2a2418, 255), l1);
    (void)a;
    gfx_rect_rot(C, X(cx - 70), X(cy + 120), X(132), X(102), 4, HEX(0xeee6d2, 255));
    gfx_rect_rot(C, X(cx - 70), X(cy + 120), X(120), X(90), 4, HEX(0x5d5a4c, 255));
    const char *stamp = g->state == G_READY ? "CLEARED" : g->state == G_PLANNED ? "PENDING" : "NO FILES";
    float sw = TW(F_BOLD, 20, 3, stamp) + 28;
    gfx_frame(C, X(cx + 105 - sw), X(cy + 95), X(sw), X(38), X(2), X(3), HEX(0x8e2b1c, 200));
    T(F_BOLD, 20, 3, cx + 119 - sw, cy + 103, HEX(0x8e2b1c, 210), stamp);
}

/* ---- pages ---- */
static int setup_have(void); static int setup_update(Game *g, char *have, char *want, int cap);
static void play_page(void) {
    Game *g = &g_games[g_sel];
    int art = g->art_logo.w > 0;
    char eb[128]; snprintf(eb, sizeof eb, "OPERATION FILE %02d  ·  %s  ·  USA (%s)", g_sel + 1, g->platform, g->disc_id);
    for (char *p = eb; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    eyebrow(276, 44, eb);
    float ix;
    if (art && g->n_shots) {   /* photo stack: cycles through the mission photos */
        long long now = plat_now_ms(); if (!g_shot_t) g_shot_t = now;
        if (now - g_shot_t > 6000) { g_shot = (g_shot + 1) % g->n_shots; g_shot_t = now; }
        float t = (now - g_shot_t) / 600.f; if (t > 1) t = 1;
        int n = g->n_shots, a = (g_shot + 2) % n, b = (g_shot + 1) % n, c = g_shot;
        float W = 380, H = 380 * 290.f / 500;
        Image *ims[3] = { &g->art_shots[a], &g->art_shots[b], &g->art_shots[c] };
        float ang[3] = { 6, -4, -1 }, ox[3] = { 40 + 190, 20 + 190, 10 + 190 }, oy[3] = { 10, 20, 40 };
        for (int k = 0; k < 3; k++) {
            float cx = 276 + ox[k], cy = 92 + oy[k] + (H + 16) / 2;
            float op = k == 2 ? t : 1;
            gfx_shadow(C, X(cx - W / 2), X(cy - H / 2 + 16), X(W + 16), X(H + 16), X(2), X(36), HEX(0x000000, (int)(130 * op)));
            gfx_rect_rot(C, X(cx), X(cy), X(W + 16), X(H + 16), ang[k], alpha(HEX(0xeee6d2, 255), (int)(255 * op)));
            gfx_image_rot(C, ims[k], X(cx), X(cy), X(W), X(H), ang[k], (k == 0 ? .78f : k == 1 ? .88f : 1) * op);
        }
        const char *cap = g->shot_caps[c] && g->shot_caps[c][0] ? g->shot_caps[c] : "";
        if (cap[0]) { float cw = TW(F_MONO, 12, 2, cap) + 20; R(306, 414, cw, 28, 0, HEX(0x000000, 130)); T(F_MONO, 12, 2, 316, 420, C_PAPER, cap); }
        ix = 752;
    } else { dossier(276, 92, g); ix = 656; }

    float y = 92;
    if (art) { float lw = 380, lh = lw * g->art_logo.h / g->art_logo.w;
        gfx_shadow(C, X(ix + 8), X(y + 14), X(lw - 16), X(lh - 20), X(8), X(22), HEX(0x000000, 120));
        gfx_image(C, &g->art_logo, X(ix - 6), X(y - 6), X(lw), X(lh), 1); y += lh + 16; }
    else {
        T(F_BOLD, 56, 1, ix, y + 6, C_PAPER, g->title);
        char sub[96]; snprintf(sub, sizeof sub, "%s  ·  %s", g->series, g->year); for (char *p = sub; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
        T(F_REG, 20, 2, ix, y + 80, C_KHAKI, sub); y += 128;
    }
    y += TWRAP(F_REG, 16.5f, 27, ix, y, 640, C_TEXT2, g->blurb) + 18;
    float cx = ix;
    if (g->state == G_READY) {
        chip(&cx, y, "Game files found", C_OK);
        char hq[PATHMAX + 64]; snprintf(hq, sizeof hq, "%s/hqmusic/index.bin", g->install);
        char hq2[PATHMAX + 64]; snprintf(hq2, sizeof hq2, "%s/../../runtime/hqmusic/index.bin", g->install);
        if (plat_exists(hq) || plat_exists(hq2)) chip(&cx, y, "HQ music ready", C_OK); else chip(&cx, y, "HQ music not built", C_WARN);
        { char a[64], b[64]; if (setup_update(g, a, b, sizeof a)) chip(&cx, y, "Update ready: see Set up", C_WARN); }
    } else if (g->state == G_NEEDS_FOLDER) chip(&cx, y, setup_have() ? "Not set up yet" : "Game folder not set", C_WARN);
    else chip(&cx, y, "Not supported yet", C_DIM);

    /* facts row */
    float sy = 700;
    gfx_line(C, X(276), X(sy), X(LW - 56), X(sy), 1, alpha(C_KHAKI, 46));
    char ini[PATHMAX + 64], gfx[PATHMAX + 64]; game_ini(g, ini); snprintf(gfx, sizeof gfx, "%s/user/Config/GFX.ini", g->install);
    char f1[64], f2[64], f3[64], f4[64];
    if (g->state == G_READY) {
        snprintf(f1, sizeof f1, "%s  ·  %s", ini_geti(gfx, "Settings", "AspectRatio", 1) ? "16:9" : "4:3", ini_geti(ini, "Launcher", "NativeVSync", 0) ? "VSync" : "No VSync");
        snprintf(f2, sizeof f2, "%dx internal", ini_geti(ini, "Launcher", "NativeScale", 3));
        snprintf(f3, sizeof f3, "%s", ini_geti(ini, "Launcher", "DirectMouse", 1) ? "Mouse & keyboard" : "Controller");
        { int fl = ini_geti(ini, "Launcher", "FrameLimit", 60); if (fl > 0) snprintf(f4, sizeof f4, "%d fps", fl); else snprintf(f4, sizeof f4, "Unlimited"); }
    } else { strcpy(f1, "-"); strcpy(f2, "-"); strcpy(f3, "-"); strcpy(f4, "-"); }
    const char *lab[5] = { "DISPLAY", "RESOLUTION", "CONTROLS", "FRAME RATE", "CAMPAIGN" }; const char *val[5] = { f1, f2, f3, f4, g->fact_mid[0] ? g->fact_mid : "-" };
    float colw = (LW - 56 - 276) / 5.f;
    for (int i = 0; i < 5; i++) { T(F_REG, 11, 2, 276 + i * colw, sy + 26, C_DIM, lab[i]); T(F_REG, 15.5f, 0, 276 + i * colw, sy + 46, HEX(0xe6dcc4, 255), val[i]); }

    /* shelf */
    float bx = 276, by = 820;
    for (int i = 0; i < g_ngames; i++) {
        Game *s = &g_games[i]; float x = bx + i * 166; int on = i == g_sel, hov = inside(x, by, 150, 96);
        if (hov) hot_id = 200 + i;
        if (on) SH(x, by + 6, 150, 96, 4, 20, alpha(s->accent, 60));
        R(x, by, 150, 96, 4, HEX(0x1b1a15, 220));
        if (s->art_tile.w) { gfx_image_cover(C, &s->art_tile, X(x), X(by), X(150), X(96), .55f); RV(x, by, 150, 96, 4, HEX(0x14130f, 120), HEX(0x14130f, 220)); }
        FR(x, by, 150, 96, 4, on ? 1.5f : 1, on ? s->accent : hov ? HEX(0x55503f, 255) : HEX(0x3a362a, 255));
        Color tc = s->playable ? C_PAPER : alpha(C_PAPER, 200);
        T(F_SEMI, 14.5f, 0, x + 13, by + 12, tc, s->title);
        char py[48]; snprintf(py, sizeof py, "%s · %s", s->platform, s->year); T(F_REG, 12, 0, x + 13, by + 33, alpha(HEX(0xcfc5aa, 255), s->playable ? 255 : 190), py);
        const char *st = s->state == G_READY ? "INSTALLED" : s->state == G_PLANNED ? "PLANNED" : "SET FOLDER";
        if (s->state == G_READY) gfx_circle(C, X(x + 16), X(by + 78.5f), X(3), C_OK);
        T(F_MONO, 10, 1.5f, x + 13 + (s->state == G_READY ? 10 : 0), by + 72, s->state == G_READY ? C_OK : s->state == G_PLANNED ? alpha(C_DIM, 210) : C_WARN, st);
        if (hov && mclick) ui_select_game(i);
    }
    /* actions */
    if (button(10, LW - 56 - 164 - 12 - 116, 862, 116, 54, "Settings", 0, 1)) ui_set_page(P_GRAPHICS);
    const char *pl = g->state == G_READY ? "DEPLOY" : g->state == G_NEEDS_FOLDER ? (setup_have() ? "SET UP" : "SET FOLDER") : "PLANNED";
    if (button(11, LW - 56 - 164, 862, 164, 54, pl, 1, g->state != G_PLANNED)) {
        if (g->state == G_READY) { char err[256]; if (game_launch(g, err, sizeof err)) status("Starting %s...", g->title); else status("%s", err); }
        else ui_set_page(setup_have() ? P_SETUP : P_FILES);
    }
}

static void files_page(void) {
    Game *g = &g_games[g_sel]; float x = 276, y = 44, w = LW - 276 - 56;
    eyebrow(x, y, "GAME FILES"); T(F_BOLD, 40, 0, x, y + 22, C_PAPER, "Game files");
    T(F_REG, 15, 0, x, y + 78, C_TEXT2, "Where the launcher finds each game. Art for the launcher is taken from your own game files the first time.");
    float yy = y + 124;
    for (int i = 0; i < g_ngames; i++) {
        Game *s = &g_games[i]; float h = 92;
        R(x, yy, w, h, 4, HEX(0x1b1a15, 230)); FR(x, yy, w, h, 4, 1, i == g_sel ? alpha(s->accent, 200) : HEX(0x3a362a, 255));
        T(F_SEMI, 17, 0, x + 22, yy + 16, s->playable ? C_PAPER : alpha(C_PAPER, 200), s->title);
        const char *path = s->state == G_PLANNED ? "Not supported yet" : s->install[0] ? s->install : "No folder chosen";
        T(F_MONO, 12.5f, 0, x + 22, yy + 48, s->state == G_READY ? C_TEXT2 : C_DIM, path);
        if (s->playable) {
            if (button(300 + i, x + w - 150, yy + 22, 130, 46, "Choose...", 0, 1)) {
                char f[PATHMAX]; if (plat_pick_folder(f, sizeof f, "Choose the folder with mohf_native.exe and game")) {
                    game_set_install(s, f); ui_select_game(i); status(s->state == G_READY ? "Found %s." : "That folder doesn't hold %s.", s->title); } }
            if (s->state == G_READY && button(320 + i, x + w - 300, yy + 22, 140, 46, "Refresh art", 0, 1)) {
                char m[PATHMAX + 64]; snprintf(m, sizeof m, "%s/art/%s/done.txt", g_data, s->id); remove(m); s->art_loaded = 0; game_load_art(s, g_data); bg_key = -1; status("Art for %s refreshed.", s->title); }
            if (s->state == G_READY && button(340 + i, x + w - 430, yy + 22, 120, 46, "Open", 0, 1)) plat_open_folder(s->install);
        }
        yy += h + 12;
    }
    (void)g;
}

/* ---- setup: the game built on this PC from the player's own disc (native/setup_native.ps1 in the release) ---- */
static struct { int on, pct, code, done; char msg[256], left[64], err[400]; } su;
static int setup_have(void) { char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/native/setup_native.ps1", g_root); return plat_exists(p); }
static void read_line(const char *dir, const char *rel, char *out, int cap) {
    char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/%s", dir, rel); out[0] = 0;
    FILE *f = fopen(p, "rb"); if (!f) return; if (!fgets(out, cap, f)) out[0] = 0; fclose(f);
    for (char *q = out; *q; q++) if (*q == '\r' || *q == '\n') { *q = 0; break; }
}
static int setup_made(const char *dir) { char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/.made-by-setup", dir); return dir[0] && plat_exists(p); }
/* a newer release than the one this game was built from */
static int setup_update(Game *g, char *have, char *want, int cap) {
    if (strcmp(g->id, "frontline") || g->state != G_READY || !setup_have() || !setup_made(g->install)) return 0;
    read_line(g->install, "version.txt", have, cap); read_line(g_root, "native/version.txt", want, cap);
    return want[0] && strcmp(have, want);
}
static void setup_default_dir(char *out, int cap) {
    const char *l = getenv("LOCALAPPDATA"); snprintf(out, cap, "%s%sMOHF-Native", l && l[0] ? l : g_root, l && strchr(l, '/') ? "/" : "\\");
}
static void setup_dir(Game *g, char *out, int cap) {
    ini_gets(g_cfg, g->id, "SetupFolder", "", out, cap); if (out[0]) return;
    if (setup_made(g->install)) snprintf(out, cap, "%s", g->install); else setup_default_dir(out, cap);
}
static void setup_line(const char *l) {
    int p; if (!l[0]) return;
    if (!strncmp(l, "error:", 6)) { if (!su.err[0]) snprintf(su.err, sizeof su.err, "%s", l + 7); return; }
    if (l[0] == '[' && sscanf(l + 1, "%d%%", &p) == 1) { const char *b = strchr(l, ']'); su.pct = p < 0 ? 0 : p > 100 ? 100 : p; if (b && b[1]) snprintf(su.msg, sizeof su.msg, "%s", b + 2);
        char *e = strstr(su.msg, " | "); su.left[0] = 0; if (e) { snprintf(su.left, sizeof su.left, "%s", e + 3); *e = 0; } }      /* the time left */
}
static void setup_start(Game *g, const char *disc, const char *dir) {
    char cmd[PATHMAX * 4], err[256], root[PATHMAX]; snprintf(root, sizeof root, "%s", g_root);
#ifdef _WIN32
    for (char *p = root; *p; p++) if (*p == '/') *p = '\\';
    snprintf(cmd, sizeof cmd, "powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%s\\native\\setup_native.ps1\" -Root \"%s\" -Data \"%s\" -Disc \"%s\"", root, root, dir, disc);
#else
    snprintf(cmd, sizeof cmd, "\"%s/native/setup_test.sh\" \"%s\" \"%s\"", root, dir, disc);
#endif
    memset(&su, 0, sizeof su); snprintf(su.msg, sizeof su.msg, "Starting the setup...");
    if (!proc_start(cmd, g_root, err, sizeof err)) { status("%s", err); return; }
    ini_set(g_cfg, g->id, "SetupFolder", dir); su.on = 1;
}
/* the disc chosen here, or the one the game was made from */
static void setup_disc(Game *g, const char *dir, char *disc, int cap) {
    ini_gets(g_cfg, g->id, "Disc", "", disc, cap); if (!disc[0]) read_line(dir, "disc.txt", disc, cap);
    const char *d = disc; if ((unsigned char)d[0] == 0xEF && (unsigned char)d[1] == 0xBB) memmove(disc, d + 3, strlen(d + 3) + 1);   /* (PowerShell's byte order mark) */
}

/* ---- updates (native/update.ps1): look for a newer release on GitHub, swap it in, restart, and run the setup ---- */
static struct { int on, pct; char msg[256], err[300], ver[40]; } up;      /* on: 1 looking, 2 installing */
static void update_start(int install) {
    char cmd[PATHMAX * 3], err[256], root[PATHMAX], p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/native/update.ps1", g_root);
    if (!plat_exists(p)) { status("This copy of the launcher came without the update files.", 0); return; }
    if (proc_running()) { status("Wait until the current task is done.", 0); return; }
    snprintf(root, sizeof root, "%s", g_root);
#ifdef _WIN32
    for (char *q = root; *q; q++) if (*q == '/') *q = '\\';
    snprintf(cmd, sizeof cmd, "powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%s\\native\\update.ps1\" -Root \"%s\" %s", root, root, install ? "-Install" : "-Check");
#else
    snprintf(cmd, sizeof cmd, "\"%s/native/update_test.sh\" %s", root, install ? "-Install" : "-Check");
#endif
    up.pct = 0; up.err[0] = 0; snprintf(up.msg, sizeof up.msg, "Starting the update...");
    if (!proc_start(cmd, g_root, err, sizeof err)) { status("%s", err); return; }
    up.on = install ? 2 : 1; if (!install) up.ver[0] = 0; else { su.done = 0; g_page = P_SETUP; }
}
static void update_poll(void) {
    if (!up.on) return;
    int run = proc_running(), p, none = 0; char l[600];
    while (proc_read_line(l, sizeof l)) {
        if (!strncmp(l, "error:", 6)) { if (!up.err[0]) snprintf(up.err, sizeof up.err, "%s", l + 7); }
        else if (!strncmp(l, "new: ", 5)) snprintf(up.ver, sizeof up.ver, "%s", l + 5);
        else if (!strcmp(l, "none")) none = 1;
        else if (l[0] == '[' && sscanf(l + 1, "%d%%", &p) == 1) { const char *b = strchr(l, ']'); up.pct = p < 0 ? 0 : p > 100 ? 100 : p; if (b && b[1]) snprintf(up.msg, sizeof up.msg, "%s", b + 2); }
    }
    if (run) return;
    int was = up.on; up.on = 0;
    if (proc_exit_code() || up.err[0]) { if (!up.err[0]) snprintf(up.err, sizeof up.err, was == 1 ? "Couldn't look for updates." : "The update was stopped."); if (was == 1) status("%s", up.err); return; }
    if (was == 1) { if (up.ver[0]) status("Version %s is available.", up.ver); else status(none ? "You have the newest version." : "Couldn't look for updates.", 0); return; }
    if (up.pct < 100) { status("You have the newest version.", 0); up.ver[0] = 0; return; }          /* (taken back meanwhile) */
    char exe[PATHMAX + 64], err[256]; snprintf(exe, sizeof exe, "%s/HonorLauncher.exe", g_root);
    ini_seti(g_cfg, "Launcher", "AfterUpdate", 1);
    if (plat_run(exe, "", g_root, err, sizeof err)) g_quit = 1; else snprintf(up.err, sizeof up.err, "Updated. Close the launcher and start it again.");
}
static void setup_poll(void) {
    if (!su.on) return;
    int run = proc_running(); char l[600]; while (proc_read_line(l, sizeof l)) setup_line(l);
    if (run) return;
    su.on = 0; su.done = 1; su.code = proc_exit_code();
    Game *g = &g_games[0]; char dir[PATHMAX]; setup_dir(g, dir, sizeof dir);
    if (!su.code) { game_set_install(g, dir); ui_select_game(0); status("%s is ready to play.", g->title); }
    else if (!su.err[0]) snprintf(su.err, sizeof su.err, "The setup was stopped. Starting it again continues where it can.");
}
static void path_box(float x, float y, float w, const char *path, const char *none) {
    R(x, y, w, 44, 3, HEX(0x12110d, 255)); FR(x, y, w, 44, 3, 1, HEX(0x3a362a, 255));
    gfx_clip((int)X(x + 8), (int)X(y), (int)X(w - 16), (int)X(44)); T(F_MONO, 13, 0, x + 14, y + 13, path[0] ? C_TEXT2 : C_DIM, path[0] ? path : none); gfx_noclip(C);
}
static void setup_page(void) {
    Game *g = &g_games[0]; float x = 276, y = 44, w = LW - 276 - 56; char disc[PATHMAX], dir[PATHMAX], v0[64], v1[64];
    eyebrow(x, y, "FRONTLINE  ·  SETUP"); T(F_BOLD, 40, 0, x, y + 22, C_PAPER, "Set up the game");
    if (!setup_have()) { TWRAP(F_REG, 16, 26, x, y + 78, 800, C_TEXT2, "This copy of the launcher came without the setup files (the native and kit folders). Unpack the whole release, or choose a game folder that is already set up on the Game files page."); return; }
    TWRAP(F_REG, 16, 26, x, y + 78, w, C_TEXT2, "The game is built on this PC from your own disc (USA, GMFE69). It takes a few minutes on a fast PC and up to an hour on a slow laptop, downloads the compiler once, and needs about 4 GB. Saves and settings are kept when you run it again.");
    setup_dir(g, dir, sizeof dir); setup_disc(g, dir, disc, sizeof disc);
    float yy = y + 200;
    R(x, yy, w, 216, 4, HEX(0x1b1a15, 225)); FR(x, yy, w, 216, 4, 1, HEX(0x3a362a, 255));
    eyebrow(x + 24, yy + 20, "YOUR DISC (.ISO, .GCM, .CISO, OR MOH2RELGC.ELF OF AN EXTRACTED DISC)");
    path_box(x + 24, yy + 46, w - 184, disc, "No disc chosen");
    if (button(600, x + w - 144, yy + 46, 120, 44, "Browse...", 0, !su.on)) { char f[PATHMAX];
        if (plat_pick_file(f, sizeof f, "Choose your Medal of Honor: Frontline (USA) disc", "GameCube disc (*.iso, *.gcm, *.ciso, Moh2RelGC.elf)", "*.iso;*.gcm;*.ciso;Moh2RelGC.elf")) ini_set(g_cfg, g->id, "Disc", f); }
    eyebrow(x + 24, yy + 118, "GAME FOLDER");
    path_box(x + 24, yy + 144, w - 184, dir, "");
    if (button(601, x + w - 144, yy + 144, 120, 44, "Change...", 0, !su.on)) { char f[PATHMAX - 16], d[PATHMAX];
        if (plat_pick_folder(f, sizeof f, "Where should the game folder (MOHF-Native) go?")) {
            size_t L = strlen(f); while (L && (f[L - 1] == '\\' || f[L - 1] == '/')) f[--L] = 0;
            if (setup_made(f) || (L > 11 && !strcmp(f + L - 11, "MOHF-Native"))) snprintf(d, sizeof d, "%s", f); else snprintf(d, sizeof d, "%s\\MOHF-Native", f);
            ini_set(g_cfg, g->id, "SetupFolder", d); } }
    yy += 236;
    int upd = setup_update(g, v0, v1, sizeof v0);
    if (up.on == 2 || (up.err[0] && !su.on && !su.done)) {
        char lb[64]; snprintf(lb, sizeof lb, up.on ? "UPDATING  ·  %d%%" : "UPDATE NOT FINISHED", up.pct); eyebrow(x, yy + 4, lb);
        R(x, yy + 32, w - 220, 8, 4, HEX(0x12110d, 255)); if (up.pct > 0) RH(x, yy + 32, (w - 220) * up.pct / 100.f, 8, 4, acc2, acc);
        TWRAP(F_MONO, 12.5f, 20, x, yy + 54, w - 220, up.err[0] ? C_WARN : C_TEXT2, up.err[0] ? up.err : up.msg);
        if (!up.on && button(604, x + w - 190, yy, 190, 54, "OK", 0, 1)) up.err[0] = 0;
        return;
    }
    if (su.on) { if (button(603, x + w - 190, yy, 190, 54, "Stop", 0, 1)) proc_kill(); }
    else if (button(602, x + w - 190, yy, 190, 54, upd ? "UPDATE" : setup_made(dir) && g->state == G_READY ? "RUN AGAIN" : "START SETUP", 1, disc[0] && !proc_running())) setup_start(g, disc, dir);
    if (su.on || su.done) {
        char lb[64]; snprintf(lb, sizeof lb, su.on ? "WORKING  ·  %d%%" : su.code ? "STOPPED  ·  %d%%" : "FINISHED", su.pct); eyebrow(x, yy + 4, lb);
        if (su.on && su.left[0]) T(F_SEMI, 15, 0, x + w - 220 - TW(F_SEMI, 15, 0, su.left), yy + 2, C_PAPER, su.left);
        R(x, yy + 32, w - 220, 8, 4, HEX(0x12110d, 255)); if (su.pct > 0) RH(x, yy + 32, (w - 220) * su.pct / 100.f, 8, 4, acc2, acc);
        TWRAP(F_MONO, 12.5f, 20, x, yy + 54, w - 220, su.err[0] ? C_WARN : C_TEXT2, su.err[0] ? su.err : su.msg);
    } else if (upd) { char t[200]; if (v0[0]) snprintf(t, sizeof t, "This release is %s; your game was built from %s.", v1, v0); else snprintf(t, sizeof t, "The last setup didn't finish. Run it again to get %s.", v1); T(F_MED, 15, 0, x, yy + 18, C_WARN, t); }
    else T(F_REG, 14, 0, x, yy + 18, C_DIM, "The built game contains the game's own program: keep it to yourself and share this release instead.");
}
void ui_first_page(void) {
    Game *g = &g_games[0]; if (g->state != G_READY && setup_have()) g_page = P_SETUP;
    if (!ini_geti(g_cfg, "Launcher", "AfterUpdate", 0)) return;
    ini_seti(g_cfg, "Launcher", "AfterUpdate", 0);
    char v0[64], v1[64], dir[PATHMAX], disc[PATHMAX]; if (!setup_update(g, v0, v1, sizeof v0)) { status("The launcher is up to date.", 0); return; }
    g_page = P_SETUP; setup_dir(g, dir, sizeof dir); setup_disc(g, dir, disc, sizeof disc);
    if (disc[0]) setup_start(g, disc, dir);                         /* the game follows by itself */
}

/* HQ music importer (tools/music/import_hq.cmd in the repo): run it, follow its "[tag] ..." progress lines */
static struct { int on, pieces, done_code; float frac; char phase[16], last[256], first_err[256]; } imp;
static int find_importer(Game *g, char *out, int cap) {
    char cfg[PATHMAX]; ini_gets(g_cfg, g->id, "Importer", "", cfg, sizeof cfg);
    const char *cand[] = { "%s", "%s/tools/music/import_hq.cmd", "%s/../tools/music/import_hq.cmd", "%s/../../tools/music/import_hq.cmd", "%s/tools/music/import_hq.cmd" };
    for (int i = 0; i < 5; i++) {
        const char *base = i == 0 ? cfg : i == 4 ? g->install : g_root; if (!base[0]) continue;
        snprintf(out, cap, cand[i], base); if (plat_exists(out)) return 1;
    }
    return 0;
}
static void imp_line(const char *l) {
    if (!l[0]) return;
    snprintf(imp.last, sizeof imp.last, "%s", l);
    if (!strncmp(l, "error:", 6) && !imp.first_err[0]) snprintf(imp.first_err, sizeof imp.first_err, "%s", l + 7);
    if (l[0] != '[') return;
    const char *rb = strchr(l, ']'); if (!rb) return;
    int L = (int)(rb - l - 1); if (L > 15) L = 15; memcpy(imp.phase, l + 1, L); imp.phase[L] = 0;
    int a = 0, b = 0; sscanf(rb + 2, "%d/%d", &a, &b);
    if (!strcmp(imp.phase, "scan")) { int n; if (sscanf(rb + 2, "%d music pieces", &n) == 1) imp.pieces = n; imp.frac = .02f; }
    else if (!strcmp(imp.phase, "decode") && b) imp.frac = .02f + .18f * a / b;
    else if (!strcmp(imp.phase, "ost") && b) imp.frac = .20f + .25f * a / b;
    else if (!strcmp(imp.phase, "match") && b) imp.frac = .45f + .25f * a / b;
    else if (!strcmp(imp.phase, "build")) { static int nb; if (imp.frac < .70f) nb = 0; nb++; if (imp.pieces) imp.frac = .70f + .29f * (nb > imp.pieces ? imp.pieces : nb) / imp.pieces; }
    else if (!strcmp(imp.phase, "done")) imp.frac = 1;
}
static void imp_start(Game *g, const char *src) {
    char cmd[PATHMAX * 4], imp_path[PATHMAX + 64], err[256];
    if (!find_importer(g, imp_path, sizeof imp_path)) { status("Can't find tools\\music\\import_hq.cmd. Set Importer= in hldata\\honor.ini.", 0); return; }
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s/%s\" \"%s\" \"%s/hqmusic\"", imp_path, g->install, g->game_rel, src, g->install);
#ifdef _WIN32
    for (char *p = cmd; *p; p++) if (*p == '/') *p = '\\';
#endif
    memset(&imp, 0, sizeof imp); snprintf(imp.phase, sizeof imp.phase, "start"); snprintf(imp.last, sizeof imp.last, "Starting the importer...");
    if (!proc_start(cmd, g->install, err, sizeof err)) { status("%s", err); return; }
    imp.on = 1;
}
static void imp_poll(Game *g, const char *src) {
    if (!imp.on) return;
    char l[512]; while (proc_read_line(l, sizeof l)) imp_line(l);
    if (imp.on && !proc_running()) {
        while (proc_read_line(l, sizeof l)) imp_line(l);
        int code = proc_exit_code();
        if (code == 3) { imp_start(g, src); return; }   /* unfinished: it resumes where it stopped */
        imp.on = 0; imp.done_code = code ? code : -1;
        status(code == 0 ? "HQ music is ready." : "The importer stopped. Details are on the HQ music page.", 0);
        bg_key = -1;
    }
}

void ui_test_import(void) { Game *g = &g_games[g_sel]; ini_set(g_cfg, g->id, "SoundtrackFolder", "/tmp/ost"); imp_start(g, "/tmp/ost"); }

static void music_page(void) {
    Game *g = &g_games[g_sel]; float x = 276, y = 44, w = LW - 276 - 56;
    char eb[96]; snprintf(eb, sizeof eb, "%s  ·  AUDIO", g->title); for (char *p = eb; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    eyebrow(x, y, eb); T(F_BOLD, 40, 0, x, y + 22, C_PAPER, "HQ music");
    TWRAP(F_REG, 16, 26, x, y + 78, 760, C_TEXT2, "Play with the full-quality orchestral score instead of the game's compressed music. Point the launcher at the soundtrack files you own; it recognizes each track and rebuilds the music for the game. Nothing is downloaded.");
    float yy = y + 176;
    char src[PATHMAX]; ini_gets(g_cfg, g->id, "SoundtrackFolder", "", src, sizeof src);
    imp_poll(g, src);
    R(x, yy, w, 148, 4, HEX(0x1b1a15, 225)); FR(x, yy, w, 148, 4, 1, HEX(0x3a362a, 255));
    eyebrow(x + 24, yy + 22, "YOUR SOUNDTRACK FOLDER");
    R(x + 24, yy + 50, w - 330, 44, 3, HEX(0x12110d, 255)); FR(x + 24, yy + 50, w - 330, 44, 3, 1, HEX(0x3a362a, 255));
    T(F_MONO, 13, 0, x + 38, yy + 63, src[0] ? C_TEXT2 : C_DIM, src[0] ? src : "No folder chosen");
    if (button(400, x + w - 290, yy + 50, 124, 44, "Browse...", 0, !imp.on)) { char f[PATHMAX]; if (plat_pick_folder(f, sizeof f, "Choose your soundtrack folder")) ini_set(g_cfg, g->id, "SoundtrackFolder", f); }
    if (imp.on) { if (button(402, x + w - 152, yy + 50, 128, 44, "Stop", 0, 1)) { proc_kill(); } }
    else if (button(401, x + w - 152, yy + 50, 128, 44, "Rebuild", 1, src[0] && g->state == G_READY)) imp_start(g, src);
    T(F_REG, 12.5f, 0, x + 24, yy + 110, C_DIM, "MP3, FLAC, WAV, OGG or M4A. Track names don't matter; matching is done by listening. Needs Python 3 and ffmpeg.");
    yy += 168;
    char hq[PATHMAX + 64]; snprintf(hq, sizeof hq, "%s/hqmusic/index.bin", g->install);
    if (imp.on || imp.done_code) {
        R(x, yy, w, 150, 4, HEX(0x1b1a15, 225)); FR(x, yy, w, 150, 4, 1, HEX(0x3a362a, 255));
        static const char *const ph[][2] = { { "start", "STARTING" }, { "scan", "READING THE GAME" }, { "decode", "DECODING THE GAME'S MUSIC" }, { "ost", "READING YOUR SOUNDTRACK" }, { "match", "MATCHING TRACKS" }, { "build", "LINING UP AND WRITING" }, { "done", "FINISHED" } };
        const char *label = "WORKING"; for (int i = 0; i < 7; i++) if (!strcmp(imp.phase, ph[i][0])) label = ph[i][1];
        if (!imp.on && imp.done_code > 0) label = "STOPPED";
        char lb[96]; snprintf(lb, sizeof lb, "%s  ·  %d%%", label, (int)(imp.frac * 100 + .5f)); eyebrow(x + 24, yy + 22, lb);
        R(x + 24, yy + 52, w - 48, 8, 4, HEX(0x12110d, 255)); if (imp.frac > 0) RH(x + 24, yy + 52, (w - 48) * imp.frac, 8, 4, acc2, acc);
        const char *msg = imp.done_code > 0 && imp.first_err[0] ? imp.first_err : imp.done_code == 4 ? "None of those files matched the game's music." : imp.last;
        gfx_clip((int)X(x + 24), (int)X(yy + 70), (int)X(w - 48), (int)X(70));
        TWRAP(F_MONO, 12.5f, 20, x + 24, yy + 76, w - 48, imp.done_code > 0 ? C_WARN : C_TEXT2, msg);
        gfx_noclip(C);
    } else {
        R(x, yy, w, 70, 4, HEX(0x1b1a15, 225)); FR(x, yy, w, 70, 4, 1, HEX(0x3a362a, 255));
        int have = plat_exists(hq);
        gfx_circle(C, X(x + 30), X(yy + 35), X(4), have ? C_OK : C_WARN);
        T(F_MED, 15, 0, x + 44, yy + 25, C_PAPER, have ? "HQ music is built for this game folder." : "HQ music isn't built yet.");
    }
}

static void simple_page(const char *eb, const char *title, const char *body) {
    float x = 276, y = 44; eyebrow(x, y, eb); T(F_BOLD, 40, 0, x, y + 22, C_PAPER, title);
    TWRAP(F_REG, 16, 26, x, y + 78, 800, C_TEXT2, body);
}

static void saves_page(void) {
    Game *g = &g_games[g_sel];
    simple_page("SAVE GAMES", "Save games", "Memory card saves live in the game folder under user\\GC\\USA\\Card A. Back that folder up to keep your progress.");
    if (g->state == G_READY && button(500, 276, 190, 190, 46, "Open save folder", 0, 1)) { char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/user/GC/USA/Card A", g->install); plat_open_folder(p); }
}

static void log_page(void) {
    float x = 276, y = 44, w = LW - 276 - 56; eyebrow(x, y, "LOG"); T(F_BOLD, 40, 0, x, y + 22, C_PAPER, "Log");
    Game *g = &g_games[g_sel];
    if (g->state == G_READY) { static const Setting lg = { "Write log files", "Off for normal play. Turn it on before reporting a problem, play until it happens, then send native.log.", "Launcher", "Logs", S_TOGGLE, 0 }; setting_row(1200, x, y + 84, w, &lg, g); y += 70; }
    R(x, y + 90, w, LH - y - 140, 4, HEX(0x12110d, 235)); FR(x, y + 90, w, LH - y - 140, 4, 1, HEX(0x3a362a, 255));
    char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/native.log", g->install);
    FILE *f = fopen(p, "rb"); if (!f) { T(F_MONO, 13, 0, x + 20, y + 110, C_DIM, "No log. One is written only while the switch above is on."); return; }
    static char buf[16384]; fseek(f, 0, SEEK_END); long n = ftell(f); long st = n > 16000 ? n - 16000 : 0; fseek(f, st, SEEK_SET);
    size_t got = fread(buf, 1, 16000, f); buf[got] = 0; fclose(f);
    char *lines[64]; int nl = 0; char *s = buf; char *nlp;
    while ((nlp = strchr(s, '\n'))) { *nlp = 0; if (nl == 64) { memmove(lines, lines + 1, sizeof lines[0] * 63); nl--; } lines[nl++] = s; s = nlp + 1; }
    int show = (int)((LH - y - 180) / 19); int from = nl > show ? nl - show : 0;
    gfx_clip((int)X(x), (int)X(y + 90), (int)X(w - 10), (int)X(LH - y - 140));
    for (int i = from; i < nl; i++) { char *c = strchr(lines[i], '\r'); if (c) *c = 0; T(F_MONO, 12.5f, 0, x + 20, y + 108 + (i - from) * 19, C_TEXT2, lines[i]); }
    gfx_noclip(C);
}

/* ---- sidebar and frame ---- */
static void sidebar(void) {
    R(0, 0, 220, LH, 0, C_PANEL); gfx_line(C, X(220), 0, X(220), X(LH), 1, C_LINE);
    /* emblem: an original shield and star */
    float ex = 26, ey = 28;
    gfx_line(C, X(ex + 19), X(ey + 2), X(ex + 35), X(ey + 10), 2 * S, C_KHAKI); gfx_line(C, X(ex + 19), X(ey + 2), X(ex + 3), X(ey + 10), 2 * S, C_KHAKI);
    gfx_line(C, X(ex + 35), X(ey + 10), X(ex + 35), X(ey + 22), 2 * S, C_KHAKI); gfx_line(C, X(ex + 3), X(ey + 10), X(ex + 3), X(ey + 22), 2 * S, C_KHAKI);
    gfx_line(C, X(ex + 35), X(ey + 22), X(ex + 19), X(ey + 38), 2 * S, C_KHAKI); gfx_line(C, X(ex + 3), X(ey + 22), X(ex + 19), X(ey + 38), 2 * S, C_KHAKI);
    for (int k = 0; k < 5; k++) { float a0 = -1.5708f + k * 1.2566f; gfx_line(C, X(ex + 19), X(ey + 20), X(ex + 19 + 8.5f * cosf(a0)), X(ey + 20 + 8.5f * sinf(a0)), 4.2f * S, acc); }
    gfx_circle(C, X(ex + 19), X(ey + 20), X(4), acc);
    T(F_SEMI, 19.5f, .4f, 26, 80, C_PAPER, "Honor Launcher");
    { static char ver[80]; if (!ver[0]) { char v[40]; read_line(g_root, "native/version.txt", v, sizeof v); snprintf(ver, sizeof ver, v[0] ? "version %s" : "native recomp", v); }
      T(F_REG, 12, 0, 26, 108, C_DIM, ver); }
    float y = 155;
    for (int i = 0; i < P_COUNT; i++) {
        if (i == P_SAVES) { gfx_line(C, X(22), X(y + 8), X(198), X(y + 8), 1, C_LINE); y += 18; }
        int on = i == g_page, hov = inside(16, y, 188, 39);
        if (on) { RH(16, y, 188, 39, 4, accd, alpha(accd, 200)); R(16, y, 3, 39, 0, acc); }
        else if (hov) R(16, y, 188, 39, 4, HEX(0xffffff, 10));
        T(F_REG, 15, 0, 28, y + 10, on ? HEX(0xffffff, 255) : HEX(0xddd4bd, 255), page_names[i]);
        if (hov) { hot_id = 100 + i; if (mclick) ui_set_page(i); }
        y += 42;
    }
    { char lb[64]; snprintf(lb, sizeof lb, up.on == 1 ? "Checking..." : up.on == 2 ? "Updating..." : up.ver[0] ? "Get %s" : "Check for updates", up.ver);
      if (button(20, 26, 854, 166, 36, lb, up.ver[0] && !up.on, !up.on && !proc_running())) update_start(up.ver[0] != 0); }
    T(F_REG, 12, 0, 26, 902, C_DIM, "Unofficial fan project."); T(F_REG, 12, 0, 26, 918, C_DIM, "Your own disc required.");
}

static void background_draw(void) {
    Game *g = &g_games[g_sel];
    float x = 220, w = LW - 220;
    if (g->art_bg.w) {
        gfx_clip((int)X(x), 0, (int)X(w) + 1, (int)X(LH) + 1);
        gfx_image_cover(C, &g->art_bg, X(x), 0, X(w), X(LH), .9f);
        gfx_noclip(C);
        RH(x, 0, w, LH, 0, HEX(0x14130f, 235), HEX(0x14130f, 64));
        RV(x, LH * .55f, w, LH * .45f, 0, HEX(0x14130f, 0), HEX(0x14130f, 250));
        if (g_page != P_PLAY) R(x, 0, w, LH, 0, HEX(0x14130f, 150));
    } else {
        gfx_image(C, &g_default_bg, X(x), 0, X(w), X(LH), .55f);
        RH(x, 0, w, LH, 0, HEX(0x14130f, 200), HEX(0x14130f, 40));
        RV(x, LH * .5f, w, LH * .5f, 0, HEX(0x14130f, 0), HEX(0x14130f, 252));
        if (g_page != P_PLAY) R(x, 0, w, LH, 0, HEX(0x14130f, 150));
    }
}

static void background(void) {   /* the background is static: draw it once per game, page kind and size */
    int key = g_sel * 2 + (g_page != P_PLAY) + (int)(C->w) * 64;
    if (bg_key != key || bgcache.w != C->w || bgcache.h != C->h) {
        if (bgcache.w != C->w || bgcache.h != C->h) { img_free(&bgcache); bgcache = img_new(C->w, C->h); }
        Image *sv = C; C = &bgcache; gfx_noclip(C); gfx_clear(C, C_BG); background_draw(); C = sv; gfx_noclip(C); bg_key = key;
    }
    memcpy(C->px, bgcache.px, (size_t)C->w * C->h * 4);
}
void ui_invalidate_bg(void) { bg_key = -1; }

/* ---- public ---- */
void ui_select_game(int i) {
    if (i < 0 || i >= g_ngames) return;
    g_sel = i; Game *g = &g_games[i];
    acc = g->accent; acc2 = g->accent2; accd = g->accent_dark;
    if (!g->playable || g->state != G_READY) { acc = HEX(0xd06a35, 255); acc2 = HEX(0xb5562a, 255); accd = HEX(0x4a3019, 255); }
    if (g->playable) acc = g->state == G_READY ? g->accent : acc;
    game_load_art(g, g_data);
    if (!g->art_bg.w) { acc = HEX(0xd06a35, 255); acc2 = HEX(0xb5562a, 255); accd = HEX(0x4a3019, 255); }
    g_shot = 0; g_shot_t = 0; bg_key = -1;
    ini_set(g_cfg, "Launcher", "LastGame", g->id);
}
void ui_set_page(int p) { if (p >= 0 && p < P_COUNT) g_page = p; }
int ui_should_quit(void) { return g_quit; }
int ui_next_ms(void) {   /* how long the window may sleep before the picture changes by itself */
    long long now = plat_now_ms(), best = -1;
    Game *g = &g_games[g_sel];
    if (g_page == P_PLAY && g->n_shots > 1 && g_shot_t) best = 6000 - (now - g_shot_t);
    if (g_status[0] && now - g_status_t < 5000) { long long s = 5000 - (now - g_status_t); if (best < 0 || s < best) best = s; }
    if (best < 0) return -1; return best < 1 ? 1 : (int)best;
}

void ui_init(const char *root, const char *data) {
    snprintf(g_root, sizeof g_root, "%s", root); snprintf(g_data, sizeof g_data, "%s", data);
    plat_mkdir(g_data);
    snprintf(g_cfg, sizeof g_cfg, "%s/honor.ini", g_data); snprintf(g_log, sizeof g_log, "%s/launcher.log", g_data);
    static const char *fn[F_COUNT] = { "Inter-Regular.ttf", "Inter-Medium.ttf", "Inter-SemiBold.ttf", "Inter-Bold.ttf", "JetBrainsMono-Regular.ttf" };
    for (int i = 0; i < F_COUNT; i++) { char p[PATHMAX + 64]; snprintf(p, sizeof p, "%s/fonts/%s", g_root, fn[i]); if (!font_load(i, p)) fprintf(stderr, "font missing: %s\n", p); }
    text_size_load();
    games_init(g_data, g_cfg);
    make_default_bg();
    if (!g_games[0].install[0]) {   /* a new release unpacked beside an existing game: find that game */
        char d[PATHMAX]; setup_default_dir(d, sizeof d); if (mohf_find_install(d)) game_set_install(&g_games[0], d); }
    char last[64]; ini_gets(g_cfg, "Launcher", "LastGame", "frontline", last, sizeof last);
    int sel = 0; for (int i = 0; i < g_ngames; i++) if (!strcmp(g_games[i].id, last)) sel = i;
    ui_select_game(sel);
    g_t0 = plat_now_ms();
}

void ui_event(const Event *e) {
    if (e->type == EV_MOVE || e->type == EV_DOWN || e->type == EV_UP) { mx = e->x; my = e->y; }
    if (e->type == EV_DOWN) { mdown = 1; }
    if (e->type == EV_UP) { if (mdown) mclick = 1; mdown = 0; active_id = 0; }
    if (e->type == EV_WHEEL) wheel += e->wheel;
    if (e->type == EV_KEY) {
        if (e->key == K_ESC) { if (proc_running()) status("Still working: stop it first, or close the window.", 0); else g_quit = 1; }
        if (e->key == K_DOWN) ui_set_page((g_page + 1) % P_COUNT);
        if (e->key == K_UP) ui_set_page((g_page + P_COUNT - 1) % P_COUNT);
        if (e->key == K_LEFT && g_page == P_PLAY) ui_select_game((g_sel + g_ngames - 1) % g_ngames);
        if (e->key == K_RIGHT && g_page == P_PLAY) ui_select_game((g_sel + 1) % g_ngames);
    }
}

int ui_frame(Image *canvas, float scale) {
    C = canvas; S = scale; gfx_noclip(C);
    gfx_clear(C, C_BG);
    hot_id = 0;
    background();
    setup_poll(); update_poll();
    switch (g_page) {
    case P_PLAY: play_page(); break;
    case P_GRAPHICS: settings_page("Graphics", "Picture and frame rate. Changes apply the next time the game starts.", set_gfx, sizeof set_gfx / sizeof set_gfx[0]); break;
    case P_AUDIO: settings_page("Audio", "Volume and music.", set_audio, sizeof set_audio / sizeof set_audio[0]); break;
    case P_CONTROLS: settings_page("Controls", "Mouse aim and game options. Button mapping is in the game's F1 menu.", set_ctl, sizeof set_ctl / sizeof set_ctl[0]); break;
    case P_MUSIC: music_page(); break;
    case P_SAVES: saves_page(); break;
    case P_SETUP: setup_page(); break;
    case P_FILES: files_page(); break;
    case P_LAUNCHER: {
        static const Setting ts = { "Text size", "How large the launcher's text is", "Launcher", "TextSize", S_CHOICE, 1, 0, 3, 1, n_text };
        setting_row(1300, 276, 300, LW - 276 - 56, &ts, &g_games[g_sel]); text_size_load();
        simple_page("LAUNCHER", "Launcher", "Honor Launcher starts the native PC versions of Medal of Honor games. Its own settings and the art pulled from your game files are kept in the hldata folder next to the launcher; the game's settings and saves are in the game folder.\n\nThis is an unofficial fan project, not affiliated with or endorsed by Electronic Arts or Nintendo. You need your own copy of each game."); break; }
    case P_LOG: log_page(); break;
    }
    sidebar();
    if (g_status[0] && plat_now_ms() - g_status_t < 5000) {
        float w = TW(F_REG, 14, 0, g_status) + 40;
        R(LW - 56 - w, 20, w, 40, 4, HEX(0x22201a, 240)); FR(LW - 56 - w, 20, w, 40, 4, 1, alpha(acc, 200));
        T(F_REG, 14, 0, LW - 56 - w + 20, 31, C_PAPER, g_status);
    }
    mclick = 0; wheel = 0;
    Game *g = &g_games[g_sel];
    long long now = plat_now_ms();
    int anim = (g_page == P_PLAY && g->n_shots > 1 && now - g_shot_t < 650) || active_id;
    if (imp.on && g_page != P_MUSIC) { Game *gg = &g_games[g_sel]; char s2[PATHMAX]; ini_gets(g_cfg, gg->id, "SoundtrackFolder", "", s2, sizeof s2); imp_poll(gg, s2); }
    return anim;
}
