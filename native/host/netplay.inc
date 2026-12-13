/* Online play in the running game (main.c includes this): net.c carries the inputs, this connects it to the host.
 *  1. The menu's HOST / JOIN boxes (online.inc) or -host / -join on the command line make the lobby (net.c). The host's
 *     memory card and the settings that reach the game go to every PC.
 *  2. The match runs in a fresh copy of the program (np_launch: "-net <file>"), so that every PC starts from the same
 *     state: the boot. The program with the menu waits hidden and comes back when the match is over.
 *  3. That copy runs in the repeatable mode (netsim.inc), without pacing, to the multiplayer join screen; host code
 *     presses the pad for it (np_auto), from the game's own state only, so every PC gets there on the same field.
 *  4. From the first poll on the join screen every pad poll is a lockstep frame (np_exchange): this PC's players'
 *     pads and mouse go out, everyone's for this frame come in. Above 60 frames a second (g_ns.fps, the host's choice)
 *     every uncapped frame of the match is one (np_frame_input, main.c); the 60 polls a second elsewhere then count as two
 *     frames each (np_sub), so that the input delay stays the same time.
 *     Back on the main menu the match is over.
 * -locals <n>: players on this PC (1); -players <n>: -host starts once this many are there (2); -netport <n>.
 * -fps <n>: the host's frame rate. MOHF_NETLOG=1: the RAM hash about once a second. */
#include "net.h"
int host_mp_state(void); int host_hint_where(void); int host_menu_sel(void); static int ram_ok(u32 a); int plat_kbm_port(void);
static volatile int g_stop;
static int np_live, np_frames; static char np_file[600]; static double np_wait_shown;
static float np_yaw[4], np_pitch[4]; static int np_wheel[4], np_zoom[4], np_direct[4];      /* each player's mouse, until the soldier's update takes it */
int host_net_locals(void) { return g_net ? g_ns.locals[g_ns.slot] : 0; }
int host_net_port0(void) { return g_net ? g_ns.port0[g_ns.slot] : 0; }
int host_net_live(void) { return np_live; }
int host_net_lag_ms(void) { return g_net ? g_ns.delay * 1000 / g_ns.fps + 34 : 0; }        /* a press takes this long to show in the menus */
/* another copy on this PC plays too (two windows side by side): only the window in front takes the controllers */
int host_net_same_pc(void)
{
    static int same = -1; if (!g_net) return 0;
    if (same < 0) { same = 0; for (int i = 0; i < 4; i++) { const u8 *b = (const u8 *)&g_ns.ip[i]; if (b[0] == 127) same = 1; }
        char a[8][24], c[8][12]; int n = net_addresses(a, c, 8);
        for (int i = 0; i < 4; i++) if (g_ns.ip[i]) { const u8 *b = (const u8 *)&g_ns.ip[i]; char t[24]; snprintf(t, sizeof t, "%u.%u.%u.%u:", b[0], b[1], b[2], b[3]); for (int k = 0; k < n; k++) if (!strncmp(a[k], t, strlen(t))) same = 1; } }
    return same;
}

/* ---------------- the host's card and clock settings, packed ---------------- */
static u8 *np_card_pack(u32 *n)
{
    static u8 none[MC_SIZE]; u8 *t = malloc(64 + MC_SIZE); memcpy(t, sram, 64); memcpy(t + 64, mc ? mc : none, MC_SIZE);
    u32 N = 64 + MC_SIZE, k = 0, i = 0; u8 *o = malloc(N + N / 8 + 64);             /* runs of one byte (a card is mostly empty): length | top bit, the byte; the rest: length, the bytes */
    while (i < N) {
        u32 r = i; while (r < N && t[r] == t[i]) r++;
        if (r - i >= 16) { mc_put16(o + k, (u16)((r - i) >> 16 | 0x8000)); mc_put16(o + k + 2, (u16)(r - i)); o[k + 4] = t[i]; k += 5; i = r; continue; }
        u32 e = i, same = 1; for (e = i + 1; e < N; e++) { same = t[e] == t[e - 1] ? same + 1 : 1; if (same >= 16) { e -= 15; break; } }
        mc_put16(o + k, (u16)((e - i) >> 16)); mc_put16(o + k + 2, (u16)(e - i)); memcpy(o + k + 4, t + i, e - i); k += 4 + e - i; i = e;
    }
    free(t); *n = k; return o;
}
static int np_unpack(u8 *t, u32 N, const u8 *b, u32 n)
{
    u32 i = 0, k = 0;
    while (k + 5 <= n) { u32 h = (u32)mc_be16(b + k) << 16 | mc_be16(b + k + 2), l = h & 0x7FFFFFFFu; k += 4; if (!l || l > N - i) return 0;
        if (h >> 31) { memset(t + i, b[k], l); k++; } else { if (l > n - k) return 0; memcpy(t + i, b + k, l); k += l; }
        i += l; }
    return i == N && k == n;
}
static u8 *np_blob; static u32 np_blob_n;
static int np_card_load(void)                        /* instead of sram_load and mc_load; 0: no online match */
{
    if (!g_net) return 0;
    u8 *t = malloc(64 + MC_SIZE);
    if (!np_blob || !np_unpack(t, 64 + MC_SIZE, np_blob, np_blob_n)) { fprintf(stderr, "net: the host's memory card could not be unpacked\n"); free(t); return 0; }
    memcpy(sram, t, 64); mc = malloc(MC_SIZE); memcpy(mc, t + 64, MC_SIZE); free(t); mc_on = 1; fprintf(stderr, "memory card: the host's\n"); return 1;
}
/* the host's frame rate for online matches (the lobby's choice, launcher.ini OnlineFps=) */
static int np_fps;
int host_net_fps(void)
{
    if (!np_fps) { const char *e = getenv("MOHF_NET_FPS"); int f = e ? atoi(e) : 0;
#ifdef _WIN32
        if (!f && g_ini_path) f = GetPrivateProfileIntA("Launcher", "OnlineFps", 120, g_ini_path);
#endif
        np_fps = f == 60 || f == 144 ? f : 120; }
    return np_fps;
}
void host_net_fps_set(int f)
{
    np_fps = f; net_set_fps(f);
#ifdef _WIN32
    char t[16]; snprintf(t, sizeof t, "%d", f); if (g_ini_path) WritePrivateProfileStringA("Launcher", "OnlineFps", t, g_ini_path);
#endif
}
static void np_settings(NetSettings *s)
{
    extern int menu_widescreen_setting(void); extern double menu_fov(void); extern int g_draw_dist;
    s->ws = (uint8_t)menu_widescreen_setting(); s->fov = (float)menu_fov(); s->dd = (uint16_t)g_draw_dist; s->fps = (uint16_t)host_net_fps();
}
int host_net_port(void) { const char *e = getenv("MOHF_NET_PORT"); int p = e ? atoi(e) : 0; return p > 0 && p < 65536 ? p : NET_PORT; }
int host_net_open(int locals)                        /* the menu: HOST */
{
    NetSettings s; np_settings(&s); u32 n; u8 *c = np_card_pack(&n); int ok = net_host(host_net_port(), locals, &s, c, n); free(c); return ok;
}

/* ---------------- starting the match ---------------- */
static int np_read(const char *p)
{
    FILE *f = fopen(p, "rb"); NetSession s; if (!f) return 0;
    int ok = fread(&s, sizeof s, 1, f) == 1 && s.cardlen < (8u << 20); if (ok) { np_blob_n = s.cardlen; np_blob = malloc(np_blob_n + 1); ok = fread(np_blob, 1, np_blob_n, f) == np_blob_n; }
    fclose(f); if (ok) g_ns = s; return ok;
}
static void np_result(const char *t)                 /* for the program that waits (np_launch): why the match ended */
{
    static int done; if (done || !np_file[0]) return; done = 1;
    char p[620]; snprintf(p, sizeof p, "%s.txt", np_file); FILE *f = fopen(p, "wb"); if (f) { fputs(t, f); fclose(f); }
}
const char *plat_winpos;                             /* -winpos: where the window goes (plat_win32.c plat_where) */
static int np_cli, np_cli_host, np_cli_locals = 1, np_cli_players = 2, np_cli_port; static const char *np_cli_to;
static int np_arg(int argc, char **argv, int *i)     /* main()'s arguments; 1: it was one of these */
{
    const char *a = argv[*i]; int more = *i + 1 < argc;
    if (!strcmp(a, "-net") && more) { snprintf(np_file, sizeof np_file, "%s", argv[++*i]); return 1; }
    if (!strcmp(a, "-host")) { np_cli = np_cli_host = 1; return 1; }
    if (!strcmp(a, "-join") && more) { np_cli = 1; np_cli_to = argv[++*i]; return 1; }
    if (!strcmp(a, "-locals") && more) { np_cli_locals = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "-players") && more) { np_cli_players = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "-fps") && more) { np_fps = atoi(argv[++*i]); if (np_fps < 60 || np_fps > 240) np_fps = 60; return 1; }
    if (!strcmp(a, "-netport") && more) { np_cli_port = atoi(argv[++*i]); return 1; }
    return 0;
}
/* before the settings are used (netsim_init) and the game boots: is this an online match? */
static void np_init(void)
{
    if (np_file[0] && getenv("MOHF_NET_KEYS")) parse_keys(getenv("MOHF_NET_KEYS"));      /* (tests: -keys for a match started from the menu) */
    if (np_file[0]) { if (!np_read(np_file) || !net_begin(&g_ns)) { np_result(net_error()[0] ? net_error() : "The match could not be started."); fprintf(stderr, "net: %s\n", net_error()); exit(4); } }
    else if (np_cli) {
        if (np_cli_host) {
            NetSettings s; np_settings(&s); sram_load(g_build); mc_load(g_build); u32 n; u8 *c = np_card_pack(&n); free(mc); mc = NULL; mc_on = 0;
            if (!net_host(np_cli_port ? np_cli_port : host_net_port(), np_cli_locals, &s, c, n)) { fprintf(stderr, "net: %s\n", net_error()); exit(4); }
            char a[4][24], k[4][12]; int na = net_addresses(a, k, 4); for (int i = 0; i < na; i++) fprintf(stderr, "net: code %s  address %s\n", k[i], a[i]);
        } else if (!net_join(np_cli_to, np_cli_locals)) { fprintf(stderr, "net: %s\n", net_error()); exit(4); }
        int st; while ((st = net_lobby_poll()) != NL_READY) {
            if (st == NL_FAILED || g_stop) exit(4);
            if (np_cli_host) { u8 l[4]; int p[4], t = 0; net_roster(l, p); for (int i = 0; i < 4; i++) t += l[i]; if (t >= np_cli_players) net_lobby_start(); }
            plat_sleep(0.01); }
        const u8 *b = net_card(&np_blob_n); np_blob = malloc(np_blob_n + 1); memcpy(np_blob, b, np_blob_n);
        if (!net_begin(&g_ns)) { fprintf(stderr, "net: %s\n", net_error()); exit(4); }
    } else return;
    ns_env("MOHF_NETSIM", "1");
    { extern double (*mohf_tan)(double); extern volatile int mohf_net_mouse; mohf_tan = net_tan; mohf_net_mouse = 1; extern void menu_net_neutral(void); menu_net_neutral(); }
}
#ifdef _WIN32
static char *np_env0;                                /* the environment this program was started with */
static void np_env_save(void) { char *e = GetEnvironmentStringsA(), *q = e; while (*q) q += strlen(q) + 1; size_t n = (size_t)(q - e) + 1; np_env0 = malloc(n + 1); memcpy(np_env0, e, n); np_env0[n] = 0; FreeEnvironmentStringsA(e); }
static BOOL CALLBACK np_findwin(HWND w, LPARAM l) { DWORD pid; char c[32]; GetWindowThreadProcessId(w, &pid); if (pid == ((DWORD *)l)[0] && GetClassNameA(w, c, sizeof c) && !strcmp(c, "MOHFNative")) { ((DWORD *)l)[1] = 1; return FALSE; } return TRUE; }
/* the lobby is complete: the match in a copy of this program; returns when it is over, 1, with why in msg */
int host_net_match(char *msg, size_t cap)
{
    extern HWND plat_hwnd(void); extern void plat_where(char *o, int n); extern void gxt_sync(void);
    snprintf(msg, cap, "The match could not be started.");
    char dir[400], exe[MAX_PATH], place[100]; GetTempPathA(sizeof dir, dir); GetModuleFileNameA(NULL, exe, sizeof exe);
    char file[600], res[620]; snprintf(file, sizeof file, "%smohf_match_%lu.bin", dir, GetCurrentProcessId()); snprintf(res, sizeof res, "%s.txt", file); DeleteFileA(res);
    u32 n; const u8 *c = net_card(&n); FILE *f = fopen(file, "wb"); if (!f) return 1;
    fwrite(&g_ns, sizeof g_ns, 1, f); fwrite(c, 1, n, f); fclose(f);
    net_lobby_close();
    plat_where(place, sizeof place);
    static char cmd[4000]; snprintf(cmd, sizeof cmd, "\"%s\" -net \"%s\" -winpos \"%s\" \"%s\"", exe, file, place, g_build);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, np_env0, NULL, &si, &pi)) { fprintf(stderr, "net: could not start the match (error %lu)\n", GetLastError()); return 1; }
    AllowSetForegroundWindow(pi.dwProcessId);
    fprintf(stderr, "net: the match runs in process %lu\n", pi.dwProcessId);
    int hidden = 0, seen = IsWindowVisible(plat_hwnd()); DWORD code = 0;
    while (WaitForSingleObject(pi.hProcess, 15) == WAIT_TIMEOUT) {
        plat_pump();
        if (!hidden) { DWORD a[2] = { pi.dwProcessId, 0 }; EnumWindows(np_findwin, (LPARAM)a); if (a[1]) { hidden = 1; if (seen) ShowWindow(plat_hwnd(), SW_HIDE); } }
    }
    GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    msg[0] = 0; f = fopen(res, "rb"); if (f) { size_t k = fread(msg, 1, cap - 1, f); msg[k] = 0; fclose(f); } else if (code != 3) snprintf(msg, cap, "The match ended unexpectedly.");
    DeleteFileA(file); DeleteFileA(res); fprintf(stderr, "net: the match is over (%lu) %s\n", code, msg);
    if (code == 3) { g_quit = 1; return 1; }         /* its window was closed: so is the game */
    if (hidden && seen) { ShowWindow(plat_hwnd(), SW_SHOW); SetForegroundWindow(plat_hwnd()); }
    g_rt_start = plat_time() - cycles / (double)CPU_HZ; return 1;
}
#else
int host_net_match(char *msg, size_t cap) { snprintf(msg, cap, "Only from the command line here."); net_lobby_close(); return 1; }
#endif

/* ---------------- the match ---------------- */
/* Each PC shows only its own players (GameLoop's loop over the players' views; hooks in inject_native.txt): the game draws
   every view over the whole screen, on every PC alike, and tells the renderer whose it is (gx_render.c nv_tag). */
static void np_tag(int v) { mem_write8(&cpu, 0xCC008000u, 0x61); mem_write32(&cpu, 0xCC008000u, 0xD0000000u | (u32)v); }
void host_net_view(u32 player, u32 vp)               /* player -1: the views are done */
{
    if (!np_live) return;
    extern volatile int gxr_net_first, gxr_net_n; gxr_net_first = host_net_port0(); gxr_net_n = host_net_locals();
    if ((s32)player < 0) { np_tag(0); return; }
    static const u32 full[6] = { 0, 0, 0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u };     /* x0 y0 x1 y1 w h, of the screen */
    for (int i = 0; i < 6; i++) mem_write32(&cpu, vp + 4u * (u32)i, full[i]);
    mem_write8(&cpu, vp + 96u, 0); np_tag((int)player + 1);
}
int host_mp_match(void);
int host_net_split(void) { int n = host_net_locals(); return np_live && n > 1 && host_mp_match() ? n : 0; }
/* the pause menu: only on the PC of the player who paused (its drawing is queued: the tag stays on until the frame's end) */
void host_net_pause(u32 pause)
{
    int who = (signed char)mem_read8(&cpu, pause + 150u);
    if (np_live && mem_read8(&cpu, pause + 108u) && who >= 0 && who < 4) np_tag(who + 1);
}
void host_net_pause_done(void) { if (np_live) np_tag(0); }
int host_net_full(void) { return np_live; }          /* the HUD and aiming use the one-player sizes, not a half's or a quarter's */
/* CCamera::SetPerspective online: what the kit's hook does (widescreen, field of view), with maths that is the same on every PC */
void host_net_persp(double *fx, double *fy)
{
    if (!g_net) return;
    extern int menu_widescreen(void); double f = g_ns.fov; int w = menu_widescreen(); if (!w && f == 1.0) return;
    *fx = net_atan(net_tan(*fx) * (w ? 4.0 / 3.0 : 1.0) * f); if (f != 1.0) *fy = net_atan(net_tan(*fy) * f);
}

/* from the boot to the join screen: Multiplayer on the main menu, A for anything else */
static void np_auto(void)
{
    g_turbo_until = cycles + CPU_HZ / 5;                                        /* as fast as it goes */
    static int n, idle; static u32 press; n++; int k = n % 40;
    if (k == 0) {
        press = 0;
        if (host_hint_where() == 2) { int s = host_menu_sel(); idle = 0; press = s == 1 ? 0x01000000u : s >= 0 ? 0x00010000u : 0; }
        else if (++idle > 12) press = 0x01000000u;
    }
    for (int c = 0; c < 4; c++) { si_inh[c] = 0x00808080u; si_inl[c] = 0x80800000u; }
    if (k < 9) si_inh[0] |= press;
}
static void np_mouse_local(NetIn *o)                 /* this PC's mouse since the last poll */
{
    extern void mohf_mouse_poll(float *, float *, int *, float *); extern int host_in_gameplay(void), menu_mouse_direct(void);
    float y = 0, p = 0, z = 0.5f; int w = 0; static float ry, rp; mohf_mouse_poll(&y, &p, &w, &z);
    if (!host_in_gameplay()) { ry = rp = 0; y = p = 0; w = 0; }
    ry += y * NET_YAW; rp += p * NET_YAW; float iy = floorf(ry + 0.5f), ip = floorf(rp + 0.5f); if (iy > 30000) iy = 30000; if (iy < -30000) iy = -30000; if (ip > 30000) ip = 30000; if (ip < -30000) ip = -30000;
    ry -= iy; rp -= ip; o->yaw = (int16_t)iy; o->pitch = (int16_t)ip; o->wheel = (int8_t)(w > 127 ? 127 : w < -127 ? -127 : w); o->zoom = (uint8_t)(z * 100 + 0.5f); o->flags = menu_mouse_direct() ? 1 : 0;
}
/* MOHF_NET_MOUSE="t0 t1 yaw pitch": a mouse moving that many 1/10000 radians a frame (tests) */
static void np_mouse_test(NetIn *o)
{
    static int on = -1; static double t0, t1; static int y, p; if (on < 0) { const char *e = getenv("MOHF_NET_MOUSE"); on = e && sscanf(e, "%lf %lf %d %d", &t0, &t1, &y, &p) == 4; }
    if (on && cycles >= (u64)(t0 * CPU_HZ) && cycles < (u64)(t1 * CPU_HZ)) { o->yaw = (int16_t)y; o->pitch = (int16_t)p; o->zoom = 50; o->flags = 1; }
}
static int np_sub(void) { int k = g_ns.fps / 60; return k < 1 ? 1 : k; }
/* every pad poll, n lockstep frames: si_inh / si_inl hold this PC's players (from port 1 on); afterwards everyone's, each on its own port */
static void np_exchange(int n)
{
    if (!np_live) { if (host_mp_state() != 1) { np_auto(); return; } np_live = 1; fprintf(stderr, "net: on the join screen at field %llu\n", (unsigned long long)vi_frame); }
    NetIn me[4], all[4]; memset(me, 0, sizeof me); int kp = g_window ? plat_kbm_port() : 0, nl = host_net_locals();
    for (int k = 0; k < nl; k++) { me[k].hi = si_inh[k]; me[k].lo = si_inl[k]; me[k].zoom = 50; if (g_window && k == kp) np_mouse_local(&me[k]); if (k == 0) np_mouse_test(&me[k]); }
  for (int s = 0; s < n; s++) {
    if (s) for (int k = 0; k < nl; k++) { me[k].yaw = me[k].pitch = 0; me[k].wheel = 0; }
    if (net_hash_due()) net_hash(ns_hash(cpu.ram, cpu.ram_size & ~31u));
    if (np_frames > 60 && host_hint_where() == 2) { net_end("The match is over."); np_result(""); g_quit = 1; return; }   /* (every PC gets here on the same frame) */
    double t = plat_time(); int ok = net_frame(me, all); t = plat_time() - t; if (t > 0.001) g_rt_start += t;
    if (!ok) { np_result(net_error()); net_end("The host left the match."); g_quit = 1; return; }
    np_frames++;
    for (int c = 0; c < 4; c++) {
        const NetIn *i = &all[c]; if (c >= g_ns.total) { si_inh[c] = 0x00808080u; si_inl[c] = 0x80800000u; continue; }
        si_inh[c] = i->hi; si_inl[c] = i->lo; np_yaw[c] += i->yaw / NET_YAW; np_pitch[c] += i->pitch / NET_YAW; np_wheel[c] += i->wheel; np_zoom[c] = i->zoom; np_direct[c] = i->flags & 1;
    }
  }
    static long ds = -1; if (net_desync() != ds) { ds = net_desync(); fprintf(stderr, "net: the PCs' games differ from frame %ld on\n", ds); }
}
void np_sleep(double s)                              /* the game's waiting between fields */
{
    double end = plat_time() + s, r;
    while (np_live && (r = end - plat_time()) > 0.002) { plat_sleep(0.0015); net_service(); }
    if ((r = end - plat_time()) > 0) plat_sleep(r);
}
/* the window while a frame's inputs are waited for (net.c); 0: it was closed */
int host_net_stall(double s)
{
    if (!g_window) return !g_stop;
    static double last; double now = plat_time(); if (now - last < 0.016) return 1;
    last = now; if (!plat_pump()) { g_quit = 1; return 0; }
    if (s > 0.4) { extern void gxt_present(int, int, int, u32, double, const char *); int ww, wh; np_wait_shown = now; plat_window_size(&ww, &wh); g_frame_ready = 1;
        static int sh = -1; if (sh < 0) sh = getenv("MOHF_SHOTS") != NULL; int one = sh && s > 1; if (one) sh = 0;      /* (tests: a picture of it) */
        gxt_present(ww, wh, 0, vi_xfb_addr(), 0, one ? "shots/win_wait.bmp" : NULL); }
    return 1;
}
/* over the picture (menu.c): who the game waits for, or that the games have come apart */
int host_net_note(char *o, size_t n)
{
    if (!g_net) return 0;
    extern volatile int g_speed_low;
    int w = net_waiting(); long d = net_desync();
    if (!np_live) { snprintf(o, n, "STARTING THE MATCH..."); return 1; }
    if (w && plat_time() - np_wait_shown < 0.2) { if (w == 1) snprintf(o, n, "WAITING FOR THE HOST..."); else snprintf(o, n, "WAITING FOR PLAYER %d...", g_ns.port0[w - 1] + 1); return 1; }
    { static int g0; static double gt; int g = net_gone(); if (g != g0) { g0 = g; gt = plat_time(); } if (g && plat_time() - gt < 6) { snprintf(o, n, "A PLAYER LEFT THE MATCH"); return 1; } }
    if (d >= 0) { snprintf(o, n, "OUT OF SYNC SINCE FRAME %ld: PLEASE RESTART THE MATCH", d); return 1; }
    if (g_speed_low && g_ns.fps > 60) { snprintf(o, n, "RUNNING AT %d%% SPEED: THE HOST CAN CHOOSE FEWER FPS", g_speed_low); return 1; }
    if (host_mp_state() == 1) { int a = host_net_port0() + 1, k = host_net_locals(); if (k > 1) snprintf(o, n, "YOU ARE PLAYERS %d-%d", a, a + k - 1); else snprintf(o, n, "YOU ARE PLAYER %d", a); return 1; }
    return 0;
}
/* host_mouse_gate online: the soldier's update takes its own player's mouse (kit mohf_mouse.c) */
static int np_mouse_gate(u32 player)
{
    extern volatile float mohf_net_yaw, mohf_net_pitch, mohf_net_zoom, mohf_net_notches;
    mohf_net_yaw = mohf_net_pitch = mohf_net_notches = 0;
    int p = ram_ok(player) ? (int)mem_read32(&cpu, player + 4784u) : -1; if (p < 0 || p > 3 || p >= g_ns.total) return 0;
    int w = np_wheel[p] / 4; np_wheel[p] -= w * 4; mohf_net_notches = (float)w;
    mohf_net_yaw = np_yaw[p]; mohf_net_pitch = np_pitch[p]; np_yaw[p] = np_pitch[p] = 0; mohf_net_zoom = np_zoom[p] / 100.f;
    return np_direct[p];
}
static int np_exit(void)                             /* the program ends: its exit code */
{
    if (!g_net) return 0;
    int closed = g_window && !plat_pump(); if (closed || g_stop) np_result("");
    net_end(g_ns.slot ? "left" : "The host closed the game."); return closed ? 3 : 0;
}
