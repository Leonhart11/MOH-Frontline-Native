/* Honor Launcher: shared declarations. */
#pragma once
#include "gfx.h"

#define LW 1600   /* logical layout size; the window scales it */
#define LH 960
#define PATHMAX 1024

/* ---- ini files (Windows GetPrivateProfile-compatible text format) ---- */
int ini_geti(const char *file, const char *sec, const char *key, int def);
void ini_gets(const char *file, const char *sec, const char *key, const char *def, char *out, int cap);
int ini_set(const char *file, const char *sec, const char *key, const char *val);
int ini_seti(const char *file, const char *sec, const char *key, int v);

/* ---- games ---- */
typedef enum { G_READY, G_NEEDS_FOLDER, G_PLANNED } GameState;
typedef struct Game {
    const char *id, *title, *series, *platform, *year, *disc_id, *blurb, *fact_left, *fact_mid;
    Color accent, accent2, accent_dark;         /* theme */
    int playable;                                 /* 0 = shown as planned */
    /* per-game hooks (NULL when not supported yet) */
    int (*find_install)(const char *folder);      /* does this folder hold an install? */
    int (*extract_art)(const char *install, const char *outdir, char *err, int errcap);
    const char *exe_rel, *game_rel, *settings_rel; /* relative to the install folder */
    /* runtime */
    char install[PATHMAX];
    GameState state;
    int art_loaded;
    Image art_bg, art_logo, art_shots[6], art_tile; int n_shots;
    const char *shot_caps[6];
} Game;

extern Game g_games[];
extern int g_ngames;
void games_init(const char *datadir, const char *cfg);
void game_load_art(Game *g, const char *datadir);
int game_launch(Game *g, char *err, int errcap);

/* Frontline (games/frontline.c) */
int mohf_find_install(const char *folder);
int mohf_extract_art(const char *install, const char *outdir, char *err, int errcap);

/* ---- platform services (plat_*.c) ---- */
int plat_mkdir(const char *path);
int plat_exists(const char *path);
int plat_run(const char *exe, const char *args, const char *cwd, char *err, int errcap);
int plat_pick_folder(char *out, int cap, const char *title);
int plat_pick_file(char *out, int cap, const char *title, const char *what, const char *patterns); /* patterns: "*.iso;*.gcm" */
void plat_open_folder(const char *path);
long long plat_now_ms(void);
/* one background tool at a time, with its output captured line by line */
int proc_start(const char *cmdline, const char *cwd, char *err, int errcap);
int proc_running(void);
int proc_exit_code(void);              /* valid once proc_running() is 0 */
int proc_read_line(char *out, int cap); /* 1 when a line was taken */
void proc_kill(void);

/* ---- UI ---- */
typedef enum { EV_NONE, EV_MOVE, EV_DOWN, EV_UP, EV_WHEEL, EV_KEY } EvType;
enum { K_UP = 1, K_DOWN, K_LEFT, K_RIGHT, K_ENTER, K_ESC, K_TAB };
typedef struct { EvType type; float x, y; int key; float wheel; } Event;

void ui_init(const char *rootdir, const char *datadir);
void ui_event(const Event *e);         /* coordinates in logical units */
int ui_frame(Image *canvas, float scale); /* draws; returns 1 while animating */
int ui_should_quit(void);
int ui_next_ms(void);   /* -1 = sleep until input */
void ui_set_page(int page);
void ui_select_game(int i);
void ui_first_page(void); /* the Setup page when there is something to set up */
