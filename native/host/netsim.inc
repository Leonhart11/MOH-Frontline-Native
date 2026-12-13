/* Repeatable ("lockstep") simulation, the base for online play: MOHF_NETSIM=1. Every PC of an online match will run the
 * whole match itself and only get the other players' inputs, so the same inputs must give the same game, bit for bit.
 * Nothing that belongs to one PC may reach the game then: its clock, speed, date, settings, controllers or maths library.
 *  - the game's clock is the instruction count (no real clock; a slow PC runs slower instead of skipping time);
 *  - missions and matches run on the game's own 60 Hz steps, or (ns_fps > 60: the host's choice online, MOHF_NETSIM_FPS=n)
 *    on the uncapped steps, n a second by the game's clock, which is the same on every PC; with the CPU MOHF_UNCAP_OC (3) times
 *    faster while a player is in the level, so that split screen also keeps 60;
 *  - the date, and the settings that change the game's memory, are the same everywhere (netsim_init);
 *  - sin, cos... are the game's own code (inject_native.txt), not this PC's library, which may round differently;
 *  - direct mouse aim, save states and the settings screen are off; the memory card is read but never written.
 * A line every 60 fields gives the hashes of main RAM, sound RAM and the CPU: two PCs (or runs) that stay together print
 * the same lines. MOHF_NETHASH=1: only those lines, in any mode. MOHF_NETHASH_PAGES=<field>: that field's hash of every
 * 4 KB page of main RAM to ns_pages.txt (to find what differs). */
#include "net.h"
int g_netsim; static int g_nethash;
static void ns_env(const char *k, const char *v)
{
#ifdef _WIN32
    char b[160]; snprintf(b, sizeof b, "%s=%s", k, v); _putenv(b);
#else
    setenv(k, v, 1);
#endif
}
static int ns_vsync;                                 /* this PC's own VSync choice */
static void netsim_init(void)                       /* after the launcher's settings, before anything reads them */
{
    const char *e = getenv("MOHF_NETSIM"); g_netsim = e && e[0] == '1';
    e = getenv("MOHF_NETHASH"); g_nethash = (g_netsim && !g_net) || (e && e[0] == '1');   /* (online: net_hash()) */
    if (!g_netsim) return;
    static const char *const fixed[][2] = { { "MOHF_REALCLOCK", "0" }, { "MOHF_FRAMEPACE", "1" }, { "MOHF_UNCAP_OC", "3" },
        { "MOHF_FOV", "1.00" }, { "MOHF_WIDESCREEN", "0" }, { "MOHF_CROSSHAIR", "0" }, { "MOHF_MOUSE_DIRECT", "0" }, { "MOHF_WHEEL_ZOOM", "0" },
        { "MOHF_SKIP_INTRO", "1" }, { "MOHF_AUTOSAVE", "0" }, { "MOHF_NATIVE_MATH", "0" }, { "MOHF_MPFIRE", "1" }, { "MOHF_HQMUSIC_DIR", "-" } };
    { int f = g_net ? g_ns.fps : (e = getenv("MOHF_NETSIM_FPS")) ? atoi(e) : 60; char b[16];
      e = getenv("MOHF_VSYNC"); ns_vsync = e ? atoi(e) : 0; ns_env("MOHF_VSYNC", "0");        /* (2 would change the cap) */
      if (f > 60) { snprintf(b, sizeof b, "%d", f); ns_env("MOHF_UNCAP", "1"); ns_env("MOHF_MAX_FPS", b); } else ns_env("MOHF_UNCAP", "0"); }
    e = getenv("MOHF_NETSIM_KEEP");                  /* tests: leave these alone (names, separated by spaces), to see what each one does */
    for (unsigned i = 0; i < sizeof fixed / sizeof fixed[0]; i++) if (g_net && (!strcmp(fixed[i][0], "MOHF_MOUSE_DIRECT") || !strcmp(fixed[i][0], "MOHF_WHEEL_ZOOM"))) ;   /* (this player's own: the mouse is sent) */
        else if (!e || !strstr(e, fixed[i][0])) ns_env(fixed[i][0], fixed[i][1]);
    { extern int g_draw_dist; if (!e || !strstr(e, "DRAWDIST")) g_draw_dist = g_net ? g_ns.dd : 200; }
    fprintf(stderr, "netsim: repeatable simulation on\n");
}
static u64 host_date(void)                           /* seconds since 2000 for the game's clock chip and time base */
{
    const char *e = getenv("MOHF_NETSIM_KEEP"); if (g_net) return g_ns.date;
    return g_netsim && !(e && strstr(e, "DATE")) ? 850000000ull : (u64)(time(NULL) - 946684800);
}
static u64 ns_hash(const void *p, size_t n)          /* n a multiple of 32 */
{
    const u8 *b = p; u64 h[4] = { 1, 2, 3, 4 }, v[4];
    for (size_t i = 0; i < n; i += 32) { memcpy(v, b + i, 32); for (int k = 0; k < 4; k++) { h[k] = (h[k] ^ v[k]) * 0x9E3779B97F4A7C15ull; h[k] ^= h[k] >> 29; } }
    u64 r = 0; for (int k = 0; k < 4; k++) { r = (r ^ h[k]) * 0xD6E8FEB86659FD93ull; r ^= r >> 32; }
    return r;
}
static u32 g_ns_frames;                              /* player updates (per player) since the last line */
static void netsim_field(void)
{
    if (!g_nethash || vi_frame % 60) return;
    struct { u64 cyc, tb; u32 pc, lr, ctr, msr; u32 gpr[32]; u8 fpr[256]; } s; memset(&s, 0, sizeof s);
    s.cyc = cycles; s.tb = cpu.timebase; s.pc = cpu.pc; s.lr = cpu.lr; s.ctr = cpu.ctr; s.msr = cpu.msr; memcpy(s.gpr, cpu.gpr, sizeof s.gpr); memcpy(s.fpr, cpu.fpr, sizeof s.fpr);
    fprintf(stderr, "NETSIM field %llu ram %016llX aram %016llX cpu %016llX updates %u\n", (unsigned long long)vi_frame, (unsigned long long)ns_hash(cpu.ram, cpu.ram_size & ~31u),
            (unsigned long long)ns_hash(aram, ARAM_SIZE), (unsigned long long)ns_hash(&s, sizeof s & ~(size_t)31), g_ns_frames);
    g_ns_frames = 0;
    static long pf = -2; if (pf == -2) { const char *e = getenv("MOHF_NETHASH_PAGES"); pf = e ? atol(e) : -1; }
    if (pf >= 0 && (u64)pf == vi_frame) { FILE *f = fopen("ns_pages.txt", "w"); if (f) { for (u32 a = 0; a + 4096 <= cpu.ram_size; a += 4096) fprintf(f, "%08X %016llX\n", 0x80000000u + a, (unsigned long long)ns_hash(cpu.ram + a, 4096)); fclose(f); } }
}
