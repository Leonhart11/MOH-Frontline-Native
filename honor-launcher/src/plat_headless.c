/* Linux/headless test front end: renders pages to PNG files (no window).
 * usage: hl_test <root with fonts/> <data dir> <out dir> [game install folder] */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int plat_mkdir(const char *p) { return mkdir(p, 0755) == 0; }
int plat_exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
int plat_run(const char *exe, const char *args, const char *cwd, char *err, int cap) { snprintf(err, cap, "(test) would run %s %s in %s", exe, args, cwd); fprintf(stderr, "%s\n", err); return 1; }
int plat_pick_folder(char *out, int cap, const char *title) { (void)out; (void)cap; (void)title; return 0; }
int plat_pick_file(char *out, int cap, const char *title, const char *what, const char *patterns) { (void)out; (void)cap; (void)title; (void)what; (void)patterns; return 0; }
void plat_open_folder(const char *p) { fprintf(stderr, "(test) open %s\n", p); }
#include <fcntl.h>
#include <sys/wait.h>
static FILE *p_f; static int p_code, p_alive; static char p_buf[65536]; static int p_len;
int proc_start(const char *cmdline, const char *cwd, char *err, int cap) {
    char c[4096]; snprintf(c, sizeof c, "cd '%s' && %s 2>&1", cwd, cmdline);
    p_f = popen(c, "r"); if (!p_f) { snprintf(err, cap, "popen failed"); return 0; }
    fcntl(fileno(p_f), F_SETFL, O_NONBLOCK); p_alive = 1; p_len = 0; return 1;
}
static void p_pump(void) {
    if (!p_alive) return;
    int n = (int)read(fileno(p_f), p_buf + p_len, sizeof p_buf - p_len - 1);
    if (n > 0) p_len += n;
    else if (n == 0) { int st = pclose(p_f); p_code = WIFEXITED(st) ? WEXITSTATUS(st) : 1; p_alive = 0; }
}
int proc_running(void) { p_pump(); return p_alive; }
int proc_exit_code(void) { return p_code; }
int proc_read_line(char *out, int cap) {
    p_pump();
    for (int i = 0; i < p_len; i++) if (p_buf[i] == '\n') { int L = i < cap - 1 ? i : cap - 1; memcpy(out, p_buf, L); out[L] = 0; memmove(p_buf, p_buf + i + 1, p_len - i - 1); p_len -= i + 1; return 1; }
    if (!p_alive && p_len) { int L = p_len < cap - 1 ? p_len : cap - 1; memcpy(out, p_buf, L); out[L] = 0; p_len = 0; return 1; }
    return 0;
}
void proc_kill(void) {}
static long long fake_ms = 100000;
long long plat_now_ms(void) { return fake_ms; }

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: hl_test root data out [install]\n"); return 1; }
    if (argc > 4) { char cfg[1200]; snprintf(cfg, sizeof cfg, "%s/honor.ini", argv[2]); mkdir(argv[2], 0755); ini_set(cfg, "frontline", "Install", argv[4]); }
    float scale = getenv("HL_SCALE") ? atof(getenv("HL_SCALE")) : 1;
    ui_init(argv[1], argv[2]);
    Image cv = img_new((int)(LW * scale), (int)(LH * scale));
    const char *names[] = { "play", "graphics", "audio", "controls", "music", "saves", "setup", "files", "launcher", "log" };
    for (int p = 0; p < 10; p++) {
        ui_set_page(p);
        Event mv = { EV_MOVE, -10, -10 }; ui_event(&mv);
        fake_ms += 7000; ui_frame(&cv, scale); fake_ms += 700; ui_frame(&cv, scale);
        char o[1200]; snprintf(o, sizeof o, "%s/%s.png", argv[3], names[p]); img_save_png(&cv, o);
    }
    if (getenv("HL_IMPTEST")) {   /* drive the HQ music page with a stand-in importer */
        extern void ui_test_import(void); ui_set_page(4); ui_test_import();
        for (int i = 0; i < 20; i++) { usleep(50000); fake_ms += 50; ui_frame(&cv, scale); }
        char o2[1200]; snprintf(o2, sizeof o2, "%s/music_running.png", argv[3]); img_save_png(&cv, o2);
        for (int i = 0; i < 80; i++) { usleep(50000); fake_ms += 50; ui_frame(&cv, scale); }
        snprintf(o2, sizeof o2, "%s/music_done.png", argv[3]); img_save_png(&cv, o2);
    }
    if (getenv("HL_SETUPTEST")) {   /* press START SETUP with a stand-in setup (root/native/setup_test.sh), then open every page */
        Event e = { EV_MOVE, 1449, 507 }; ui_set_page(6); ui_event(&e); ui_frame(&cv, scale);
        e.type = EV_DOWN; ui_event(&e); e.type = EV_UP; ui_event(&e);
        for (int i = 0; i < 60; i++) { ui_frame(&cv, scale); if (i == 12) { char o3[1200]; snprintf(o3, sizeof o3, "%s/setup_running.png", argv[3]); img_save_png(&cv, o3); } usleep(50000); fake_ms += 50; }
        char o3[1200]; snprintf(o3, sizeof o3, "%s/setup_done.png", argv[3]); img_save_png(&cv, o3);
        for (int p = 0; p < 10; p++) { ui_set_page(p); fake_ms += 7000; ui_frame(&cv, scale); }
    }
    /* the planned-game look */
    ui_set_page(0); ui_select_game(1); ui_frame(&cv, scale);
    char o[1200]; snprintf(o, sizeof o, "%s/play_planned.png", argv[3]); img_save_png(&cv, o);
    /* timing */
    ui_select_game(0); clock_t t = clock(); for (int i = 0; i < 10; i++) ui_frame(&cv, scale);
    fprintf(stderr, "frame: %.1f ms\n", (clock() - t) * 1000.0 / CLOCKS_PER_SEC / 10);
    return 0;
}
