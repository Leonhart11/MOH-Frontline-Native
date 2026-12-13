/* The game list. Each entry carries its theme, how to find an install, how to pull its art from the player's own
 * disc, and how to start it. Art never ships with the launcher: it is extracted into the data folder at first run. */
#include "app.h"
#include <stdio.h>
#include <string.h>

Game g_games[] = {
    { "frontline", "Frontline", "Medal of Honor", "GameCube", "2002", "GMFE69",
      "Fight from the Normandy beaches to the heart of Germany as an OSS operative behind enemy lines. "
      "Running natively on your PC at high frame rates, with mouse aim, widescreen and the original orchestral score in full quality.",
      "Europe 1944-45", "6 missions, 19 stages",
      HEX(0x8c9c5c, 255), HEX(0x6f7f4a, 255), HEX(0x323b23, 255), 1,
      mohf_find_install, mohf_extract_art, "mohf_native.exe", "game", "launcher.ini" },
    { "risingsun", "Rising Sun", "Medal of Honor", "GameCube", "2003", "GR8E69",
      "The Pacific campaign, from Pearl Harbor onward. Not supported yet: this slot is ready for when a native build exists.",
      "Pacific 1941-42", "",
      HEX(0xc0603a, 255), HEX(0x9a4a2c, 255), HEX(0x4a2a1c, 255), 0 },
    { "europeanassault", "European Assault", "Medal of Honor", "GameCube", "2005", "GONE69",
      "Squad-based missions across Europe. Not supported yet: this slot is ready for when a native build exists.",
      "Europe 1942-45", "",
      HEX(0x5a7fa0, 255), HEX(0x46667f, 255), HEX(0x223040, 255), 0 },
};
int g_ngames = sizeof g_games / sizeof g_games[0];

static char g_cfg[PATHMAX];

void games_init(const char *datadir, const char *cfg) {
    (void)datadir;
    snprintf(g_cfg, sizeof g_cfg, "%s", cfg);
    for (int i = 0; i < g_ngames; i++) {
        Game *g = &g_games[i];
        if (!g->playable) { g->state = G_PLANNED; continue; }
        ini_gets(cfg, g->id, "Install", "", g->install, sizeof g->install);
        g->state = g->install[0] && g->find_install && g->find_install(g->install) ? G_READY : G_NEEDS_FOLDER;
    }
}

void game_set_install(Game *g, const char *folder) {
    snprintf(g->install, sizeof g->install, "%s", folder);
    ini_set(g_cfg, g->id, "Install", folder);
    g->state = g->find_install && g->find_install(folder) ? G_READY : G_NEEDS_FOLDER;
    g->art_loaded = 0;
}

static void free_art(Game *g) {
    img_free(&g->art_bg); img_free(&g->art_logo); img_free(&g->art_tile);
    for (int i = 0; i < g->n_shots; i++) img_free(&g->art_shots[i]);
    g->n_shots = 0;
}

void game_load_art(Game *g, const char *datadir) {
    if (g->art_loaded) return;
    g->art_loaded = 1; free_art(g);
    if (g->state != G_READY || !g->extract_art) return;
    char dir[PATHMAX], p[PATHMAX + 64], mark[PATHMAX + 64], err[256];
    snprintf(dir, sizeof dir, "%s/art/%s", datadir, g->id);
    snprintf(mark, sizeof mark, "%s/done.txt", dir);
    if (!plat_exists(mark)) {
        char art[PATHMAX]; snprintf(art, sizeof art, "%s/art", datadir); plat_mkdir(datadir); plat_mkdir(art); plat_mkdir(dir);
        if (!g->extract_art(g->install, dir, err, sizeof err)) { fprintf(stderr, "art: %s\n", err); return; }
    }
    snprintf(p, sizeof p, "%s/bg.png", dir); g->art_bg = img_load(p);
    snprintf(p, sizeof p, "%s/logo.png", dir); g->art_logo = img_load(p);
    snprintf(p, sizeof p, "%s/tile.png", dir); g->art_tile = img_load(p);
    for (int i = 0; i < 6; i++) {
        snprintf(p, sizeof p, "%s/shot%d.png", dir, i); Image im = img_load(p);
        if (!im.w) break;
        g->art_shots[g->n_shots] = im;
        char cap[64]; snprintf(p, sizeof p, "%s/shots.ini", dir); char k[16]; snprintf(k, sizeof k, "%d", i);
        ini_gets(p, "Captions", k, "", cap, sizeof cap);
        static char caps[6][64]; snprintf(caps[i], 64, "%s", cap); g->shot_caps[g->n_shots] = caps[i];
        g->n_shots++;
    }
}

int game_launch(Game *g, char *err, int errcap) {
    if (g->state != G_READY) { snprintf(err, errcap, "Choose the game folder first."); return 0; }
    char exe[PATHMAX + 64];
    snprintf(exe, sizeof exe, "%s/%s", g->install, g->exe_rel);
    return plat_run(exe, g->game_rel, g->install, err, errcap);
}
