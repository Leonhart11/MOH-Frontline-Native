/* Native host, milestone 1: run the recompiled game with no Dolphin, headless.
 * Boot state like the IPL leaves it, the disc read from the ISO, and just enough of the GameCube's
 * hardware (interrupts, video timing, disc, pads, EXI clock, audio/ARAM DMA, DSP mailbox, GX FIFO) for the
 * game's own code to run. Every hardware register the game touches is logged once (mmio.log). */
#define _GNU_SOURCE
#include <math.h>
#include "host.h"
#include "prompts.h"
#include "gxfifo.h"
#include "../gx/gxr.h"
#ifndef _WIN32
#include <zlib.h>
#endif
extern int g_gxr_on;
#include "plat.h"
#include "net.h"
#include <stdarg.h>
#include <time.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#endif
#include <signal.h>
#ifdef _WIN32
#include <windows.h>
#endif

int g_verbose;
static int g_window, g_quit, g_frame_ready; static double g_rt_start; static int g_render, g_dump_every = 60; static u64 g_dump_from, g_render_from;
static int g_press;
static u64 pc_hist[64]; static int pc_hi;
static void freeze_report(void);
static CPUState cpu;
static const StaticRecompModuleDesc *mod;
static FILE *mlog;
static u8 *aram;
#define ARAM_SIZE (16u << 20)
extern int g_netsim; static u64 host_date(void); static void netsim_init(void); static void netsim_field(void);   /* netsim.inc */
static u64 vi_frame, g_player_frame;   /* (defined below) */
static u8 lcache[16384];
static void watch_dma(const char *who, u32 ram_off, u32 n);

/* ---------------- time ---------------- */
static int g_slice_break;
static u64 g_turbo_until;           /* run unthrottled until then (memory card wait screens) */
int g_menu_toggle; static u64 g_redirect_at, g_pick_at; static int g_redirect_n; static int g_t_given; static int g_autopause; static u64 g_pause_seen; static float g_pitem[2][4]; static int g_psel; static float g_litem[4][4]; static int g_lsel; static u64 g_list_seen; static int g_ui_screen = -1;                  /* F1: the PC settings screen */
static u64 g_menu_test;             /* headless: -menu <s> opens it */
static u64 cycles;                 /* emulated CPU cycles (486 MHz) */
#ifdef __linux__
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
static unsigned long long *prof_buf; static volatile unsigned prof_n; static u64 prof_from;
static void prof_sig(int sig, siginfo_t *si, void *uc) { (void)sig; (void)si; if (cycles >= prof_from && prof_n < (1u << 22)) prof_buf[prof_n++] = (unsigned long long)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP] << 32 | cpu.pc; }   /* host pc << 32 | the game's pc */
static void prof_start(double from) { prof_buf = malloc(sizeof(unsigned long long) << 22); prof_from = (u64)(from * 486000000.0);
    struct sigaction sa = { 0 }; sa.sa_sigaction = prof_sig; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = { { 0, 500 }, { 0, 500 } }; setitimer(ITIMER_PROF, &it, NULL); }
static void prof_dump(void) { if (!prof_buf) return; FILE *f = fopen("prof.bin", "wb"); fwrite(prof_buf, 8, prof_n, f); fclose(f); fprintf(stderr, "profile: %u samples\n", prof_n); }
#endif
static u64 tb_frac;
#define CPU_HZ 486000000ull
#define TB_PER_SEC 40500000ull
static u32 dec_base; static u64 dec_tb; static int dec_armed;

/* Uncapped frame rate: while a mission frame runs uncapped, the game's CPU counts as MOHF_UNCAP_OC times faster
 * (default 3: a 1.46 GHz GameCube), so a frame's work takes a third of the game's time and up to about three times
 * as many frames fit in a second. Only the CPU: the clock, the display, sound and the disc keep their real rates,
 * and the game steps its world by the time that passed, so nothing runs fast. Menus and movies keep the console's speed. */
static int g_oc = 1, g_oc_on;
static double g_uncap_at;              /* the last uncapped frame's swap time (PC clock) */
static u64 g_uncap_field;              /* the field of the last uncapped frame */
/* the CPU speed-up follows the uncapped state (asked once per slice: cheap) */
static u64 g_rc_last;               /* when (cycles) the real clock was last looked at (a save state going back in time wraps the difference: looked at at once) */
static int g_realclock;              /* the game's clock follows the PC's (window mode; MOHF_REALCLOCK=0: the instruction count) */
static int g_rc_ratio = 1;          /* the real clock lets at most this many cycles pass per instruction the game ran (MOHF_RCRATIO, 0: no limit) */
static int g_rc_step = 1;           /* the real clock's catch-up stops at the next event (MOHF_RCSTEP=0: jumps past it, as before) */
static void uncap_oc_update(void)
{
    extern int mohf_uncap_active(void);
    g_oc_on = g_oc > 1 && (mohf_uncap_active() || (g_netsim && g_player_frame && vi_frame - g_player_frame < 6));   /* netsim: whenever a player is in a level */
}
static void advance(u64 cyc)
{
    if (g_oc_on) { static u32 rem; if (cyc < 0x80000000u) { u32 c = (u32)cyc + rem, o = (u32)g_oc; rem = c % o; cyc = c / o; }   /* one 32-bit divide (a slice is far below 2^31 cycles) */
                   else { cyc += rem; rem = (u32)(cyc % (u64)g_oc); cyc /= (u64)g_oc; } }
    cycles += cyc;
    tb_frac += cyc;
    cpu.timebase += tb_frac / 12; tb_frac %= 12;
}
u32 dec_read(CPUState *c) { return dec_base - (u32)(c->timebase - dec_tb); }
void dec_write(CPUState *c, u32 v) { dec_base = v; dec_tb = c->timebase; dec_armed = 1; }

/* ---------------- events ---------------- */
typedef void (*EvFn)(u64 arg);
typedef struct { u64 when; EvFn fn; u64 arg; int used; } Ev;
static Ev evs[64];
static void schedule(u64 delay_cycles, EvFn fn, u64 arg)
{
    g_slice_break = 1;
    for (int i = 0; i < 64; i++) if (!evs[i].used) { evs[i] = (Ev){ cycles + delay_cycles, fn, arg, 1 }; return; }
    host_fatal(&cpu, "event queue full");
}
static int g_slice_prof; static u32 sp_pc[4096], sp_start[4096]; static u64 sp_n[4096], sp_used[4096];
static void slice_report(void)
{
    if (!g_slice_prof) return;
    for (int k = 0; k < 15; k++) { int b = 0; for (int i = 1; i < 4096; i++) if (sp_n[i] > sp_n[b]) b = i;
        if (!sp_n[b]) break; fprintf(stderr, "slice end %08X (from %08X): %llu slices, avg %llu cycles\n", sp_pc[b], sp_start[b], (unsigned long long)sp_n[b], (unsigned long long)(sp_used[b] / sp_n[b])); sp_n[b] = 0; }
}
static u64 next_event_time(void)
{
    u64 t = cycles + 20000;
    for (int i = 0; i < 64; i++) if (evs[i].used && evs[i].when < t) t = evs[i].when;
    if (dec_armed) { u64 d = cycles + (u64)((s64)(s32)dec_read(&cpu) < 0 ? 0 : (u64)(s32)dec_read(&cpu) * 12); if (d < t) t = d; }
    return t;
}
static u64 next_hw_event(void)     /* next_event_time without its 40 us cap: how far the real clock may jump */
{
    u64 t = ~0ull;
    for (int i = 0; i < 64; i++) if (evs[i].used && evs[i].when < t) t = evs[i].when;
    if (dec_armed) { u64 d = cycles + (u64)((s64)(s32)dec_read(&cpu) < 0 ? 0 : (u64)(s32)dec_read(&cpu) * 12); if (d < t) t = d; }
    return t;
}
static void run_events(void)
{
    for (int i = 0; i < 64; i++) if (evs[i].used && evs[i].when <= cycles) { evs[i].used = 0; evs[i].fn(evs[i].arg); }
}

/* ---------------- logging ----------------
 * Normal play writes no logs and opens no console. Logs=1 under [Launcher] in launcher.ini, or MOHF_LOG=1, brings them back
 * (native.log and the mod code's mohf_*.log); so does catching stderr in a file or pipe, as the test scripts do. */
static int g_stderr_caught, g_logging;
void host_fatal(CPUState *c, const char *fmt, ...)
{
    char why[300]; va_list ap; va_start(ap, fmt); vsnprintf(why, sizeof why, fmt, ap); va_end(ap);
#ifdef _WIN32
    if (!g_stderr_caught && !g_logging) {                /* nothing keeps the details below: one small report, only now that it failed */
        char p[MAX_PATH + 20]; DWORD n = GetModuleFileNameA(NULL, p, MAX_PATH); while (n && p[n - 1] != '\\') n--; strcpy(p + n, "mohf_error.txt");
        if (freopen(p, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0); }
#endif
    fprintf(stderr, "FATAL: %s", why);
    fprintf(stderr, "\n  pc=%08X lr=%08X msr=%08X r1=%08X r3=%08X cycles=%llu (%.2fs)\n", c->pc, c->lr, c->msr, c->gpr[1], c->gpr[3],
            (unsigned long long)cycles, cycles / (double)CPU_HZ);
    fprintf(stderr, "  recent slice starts:");
    for (int i = 0; i < 64; i++) fprintf(stderr, "%s%09llX", i % 8 ? " " : "\n    ", (unsigned long long)pc_hist[(pc_hi + i) & 63]);
    fprintf(stderr, "\n  srr0=%08X srr1=%08X\n", c->srr0, c->srr1);
    if (mlog) fflush(mlog);
#ifdef _WIN32
    if (!g_stderr_caught) {
        fflush(stderr); char t[700];
        snprintf(t, sizeof t, "The game had to stop:\n\n%s\n\nDetails are in %s, in the game's folder.", why, g_logging ? "native.log" : "mohf_error.txt");
        MessageBoxA(NULL, t, "Medal of Honor: Frontline", MB_ICONERROR | MB_SETFOREGROUND); }
#endif
    exit(1);
}
static u8 seen[0x10000];
static void mmio_log(const char *dir, u32 ea, u64 v, int size)
{
    u32 k = ea & 0xFFFF;
    if (seen[k] < 3 || g_verbose > 1) {
        if (seen[k] < 255) seen[k]++;
        if (mlog) fprintf(mlog, "%10.4f %s %08X size %d val %08llX  pc %08X lr %08X\n", cycles / (double)CPU_HZ, dir, ea, size, (unsigned long long)v, cpu.pc, cpu.lr);
    }
}

/* ---------------- PI: interrupts ---------------- */
enum { PI_ERR = 1 << 0, PI_RSW = 1 << 1, PI_DI = 1 << 2, PI_SI = 1 << 3, PI_EXI = 1 << 4, PI_AI = 1 << 5, PI_DSP = 1 << 6,
       PI_MEM = 1 << 7, PI_VI = 1 << 8, PI_PE_TOKEN = 1 << 9, PI_PE_FINISH = 1 << 10, PI_CP = 1 << 11, PI_HSP = 1 << 13 };
static u32 pi_cause, pi_mask, pi_fifo_base, pi_fifo_end, pi_fifo_wp;
static void pi_set(u32 bit, int on) { u32 o = pi_cause; if (on) pi_cause |= bit; else pi_cause &= ~bit; if (pi_cause != o) g_slice_break = 1; }

/* ---------------- VI ---------------- */
static u16 vi_regs[0x80];
static u32 vi_di[4];
static u64 vi_frame;
static u64 vi_frame_start;
int host_in_gameplay(void);
#define FRAME_CYCLES (CPU_HZ * 1001 / 60000)       /* 59.94 Hz */
static void si_poll_pads(void);
static u32 si_poll;
static void vi_update_int(void) { int on = 0; for (int i = 0; i < 4; i++) if ((vi_di[i] & 0x80000000u) && (vi_di[i] & 0x10000000u)) on = 1; pi_set(PI_VI, on); }
/* The VI counts 525 lines per frame: a full interlaced frame (two fields, 29.97 Hz), or one progressive
 * frame (59.94 Hz). Each enabled display interrupt fires when the count reaches its line, so with the
 * SDK's two interrupts (one per field) the game sees 59.94 retraces a second either way. */
/* top-field frame buffer address (VI TFBL, 0xCC00201C): 24-bit address, shifted by 5 when bit 28 is set */
static u32 vi_xfb_addr(void) { u32 v = (u32)vi_regs[0x1C >> 1] << 16 | vi_regs[(0x1C >> 1) + 1]; u32 a = v & 0xFFFFFF; if (v & (1u << 28)) a <<= 5; return a; }
static u64 vi_period(void) { return (vi_regs[1] & 4) ? CPU_HZ * 1001 / 60000 : CPU_HZ * 1001 / 30000; }
static void vi_di_fire(u64 i) { if (vi_di[i] & 0x10000000u) { vi_di[i] |= 0x80000000u; vi_update_int(); } }
static void vi_field(u64 n);
/* once a second, in the title bar and the console: speed, frames shown, and where the time went */
static double g_t_present, g_t_sleep, g_t_gx; static u64 g_presents;
extern double gx_t_parse; extern int gx_timing;
void plat_set_title(const char *t);
static const char *g_ini_path; static double g_vol_shown;
volatile int g_speed_low;                /* online: the speed in percent while it has been under 93 for 3 seconds, or 0 (netplay.inc host_net_note) */
static void perf_line(double emu, double real)
{
    static double last_real, last_emu, lp, ls, lg, lx, lxf, lrt; static u64 lpres, lbat;
    extern double glq_busy(void); extern double gxt_busy(void); static double lgt, lw0, lw1, lw2; double wdd, wid, wfu;
    { extern void gxt_waits(double *, double *, double *); gxt_waits(&wdd, &wid, &wfu); }
    extern unsigned long long gxr_batch_count(void);
    if (real - last_real < 1.0) return;
    extern double t_xform, t_state, t_shader, t_tex, t_gl;
    { static int low; int sp = (int)(100 * (emu - last_emu) / (real - last_real)); low = sp > 20 && sp < 93 ? low + 1 : 0; g_speed_low = low >= 3 ? sp : 0; }
    double dt = real - last_real, de = emu - last_emu, gx = t_xform + t_state + t_shader + t_tex + t_gl;
    g_t_gx = gx_t_parse;
    double pres = g_t_present - lp, sl = g_t_sleep - ls, gxd = g_t_gx - lg; u64 fr = g_presents - lpres;
    char t[400]; u64 bat = gxr_batch_count();
    snprintf(t, sizeof t, "MOHF native | speed %3.0f%% | %llu fps | per second: game %3.0f ms, graphics %3.0f ms (vertices %3.0f, gpu calls %3.0f, %llu batches), present %3.0f ms, idle %3.0f ms | gx thread %3.0f ms (waits %3.0f/%3.0f/%3.0f) | render thread %3.0f ms",
             100 * de / dt, (unsigned long long)fr, (dt - pres - sl - gxd) * 1000, gxd * 1000, (t_xform - lxf) * 1000, (gx - lx - (t_xform - lxf)) * 1000,
             (unsigned long long)(bat - lbat), pres * 1000, sl * 1000, (gxt_busy() - lgt) * 1000, (wdd - lw0) * 1000, (wid - lw1) * 1000, (wfu - lw2) * 1000, (glq_busy() - lrt) * 1000);
    lw0 = wdd; lw1 = wid; lw2 = wfu;
    lgt = gxt_busy();
    lbat = bat; lxf = t_xform; lrt = glq_busy();
#ifdef _WIN32
    if (!g_logging && !g_stderr_caught) strcpy(t, "Medal of Honor: Frontline");      /* the numbers go in the title only with logs on */
    { extern int g_volume, g_volume_changed; char vs[24];
      if (g_volume_changed && g_ini_path) { g_volume_changed = 0; snprintf(vs, sizeof vs, "%d", g_volume); WritePrivateProfileStringA("Launcher", "Volume", vs, g_ini_path); g_vol_shown = real + 3; }
      if (real < g_vol_shown) { size_t l = strlen(t); snprintf(t + l, sizeof t - l, " | volume %d%% (- / =)", g_volume); }
      { extern double ss_shown(void); extern const char *ss_msg(void); if (real < ss_shown()) { size_t l = strlen(t); snprintf(t + l, sizeof t - l, " | %s", ss_msg()); } } }
#endif
    { extern void glq_pacing(double *, double *, double *, int *); double a, mn, mx; int late; glq_pacing(&a, &mn, &mx, &late);
      static int lg = -1; if (lg < 0) lg = getenv("MOHF_PACELOG") != NULL;
      if (lg) fprintf(stderr, "pacing: swap gap avg %.2f min %.2f max %.2f ms, %d over 20 ms\n", a, mn, mx, late); }
    plat_set_title(t); fprintf(stderr, "%s\n", t);
    last_real = real; last_emu = emu; lp = g_t_present; ls = g_t_sleep; lg = g_t_gx; lx = gx; lpres = g_presents;
}
static void vi_retrace(u64 n)
{
    vi_frame_start = cycles;
    u64 per = vi_period();
    for (int i = 0; i < 4; i++) if (vi_di[i] & 0x10000000u) {
        u32 line = (vi_di[i] >> 16) & 0x3FF; if (line < 1) line = 1; if (line > 525) line = 525;
        schedule((u64)(line - 1) * per / 525, vi_di_fire, (u64)i);
    }
    schedule(0, vi_field, 0);
    if (!(vi_regs[1] & 4)) schedule(per / 2, vi_field, 0);
    schedule(per, vi_retrace, n + 1);
}
static void vi_field(u64 n)
{
    (void)n;
    vi_frame++;
    netsim_field();
    { extern void host_menu_field(void); host_menu_field(); }
    if (g_window) {                                      /* real time: wait for the PC clock, handle the window */
        if (!plat_pump()) g_quit = 1;
        if (g_menu_toggle) {   /* F1 / the controller's View-Share-Minus button: the PC settings screen; in play, pause first */
            extern void menu_toggle(void); extern int menu_active(void); g_menu_toggle = 0;
            if (g_netsim) { extern void menu_toast(const char *); menu_toast("NOT AVAILABLE ONLINE"); }
            else if (!menu_active() && host_in_gameplay()) g_autopause = 1; else menu_toggle();
        }
        /* what the GX and render threads did since the last field (the "hitch:" line below) */
        extern double glq_busy(void); extern double gxt_busy(void); extern void gxr_counts(unsigned long long *, unsigned long long *);
        static double f_gt1, f_rt1; static unsigned long long f_sh1, f_tx1;
        double f_gt0 = f_gt1, f_rt0 = f_rt1; unsigned long long f_sh0 = f_sh1, f_tx0 = f_tx1;
        f_gt1 = gxt_busy(); f_rt1 = glq_busy(); gxr_counts(&f_sh1, &f_tx1);
        double emu = cycles / (double)CPU_HZ, real = plat_time() - g_rt_start;
        int turbo = cycles < g_turbo_until;
        if (turbo) { g_rt_start = plat_time() - emu; real = emu; }   /* a card wait screen: no pacing, few presents (gxt_present) */
        if (turbo) {}
        else if (emu > real + 0.0005) { double ts = plat_time(); { void np_sleep(double s); if (g_net) np_sleep(emu - real); else plat_sleep(emu - real); } g_t_sleep += plat_time() - ts; }
        else if (vi_frame - g_uncap_field <= 3 && real > emu + 0.05) {
            /* uncapped and over 50 ms behind. A single hitch (a new area's textures, a new shader, a disc load) only drops
               the lost time; the original 60 Hz for 10 s only when the PC keeps falling behind: the 3rd hitch within 5 s.
               (Before, one hitch alone gave 10 s at the game's own 30/60 fps.) A "hitch:" line says what was busy. */
            /* hitches under 0.3 s apart are one burst (a level's first frames); a burst of 6 means the PC is behind all the time */
            static double hit_t[3], last_hit; static int hit_n, burst;
            double now = plat_time();
            if (hit_n && now - last_hit < 0.3) burst++; else { burst = 1; hit_t[hit_n++ % 3] = now; }
            last_hit = now;
            int sustained = burst >= 6 || (hit_n >= 3 && now - hit_t[hit_n % 3] < 5.0);   /* hit_t[hit_n % 3]: the oldest of the last three */
            fprintf(stderr, "hitch: %.0f ms behind at %.1fs; during the last field: gx thread %.0f ms, render thread %.0f ms busy, %llu new shaders, %llu new textures%s\n",
                    (real - emu) * 1000, emu, (f_gt1 - f_gt0) * 1000, (f_rt1 - f_rt0) * 1000, f_sh1 - f_sh0, f_tx1 - f_tx0, sustained ? "" : " (skipped)");
            g_rt_start = plat_time() - emu;
            /* the PC keeps falling behind: first a 60 fps cap for 10 s (still smooth, half the work at 120+ Hz); only if it
               falls behind at 60 as well, the game's own pacing (30 fps in most missions) for 10 s */
            if (sustained && !g_netsim) { extern void mohf_uncap_slow(double); extern void mohf_uncap_limit(double, double); extern int mohf_uncap_limited(void);
                             hit_n = 0;
                             if (!mohf_uncap_limited()) { mohf_uncap_limit(60.0, 10.0); fprintf(stderr, "uncapped: the PC keeps falling behind; capped at 60 fps for 10 s\n"); }
                             else { mohf_uncap_slow(10.0); fprintf(stderr, "uncapped: the PC keeps falling behind at 60 fps too; the original pacing for 10 s\n"); } } }
        else if (real > emu + 0.25) g_rt_start = plat_time() - emu;          /* fell behind: don't try to catch up */
        {   /* show the latest frame (on the GX thread, after the commands that drew it: gxthread.c) */
            double tp = plat_time();
            int ww, wh; plat_window_size(&ww, &wh);
            char shot[300]; shot[0] = 0;
            {   /* MOHF_SHOTS="t1 t2 ..." (emulated seconds) or MOHF_SHOT_EVERY=s: pictures of the window as shown, into shots\ (tests) */
                static int init; static double ts[64], every, next_every; static int nts, its;
                if (!init) { init = 1; const char *e = getenv("MOHF_SHOTS"); if (e) { const char *q = e; int u; while (nts < 64 && sscanf(q, "%lf%n", &ts[nts], &u) == 1) { nts++; q += u; } }
                             e = getenv("MOHF_SHOT_EVERY"); every = e ? atof(e) : 0; next_every = every; }
                double now = cycles / (double)CPU_HZ;
                if ((its < nts && now >= ts[its]) || (every > 0 && now >= next_every)) {
                    if (its < nts && now >= ts[its]) its++; if (every > 0 && now >= next_every) next_every += every;
#ifdef _WIN32
                    CreateDirectoryA("shots", NULL);
#endif
                    snprintf(shot, sizeof shot, "shots/win_%07.2f.bmp", now);
                } }
            extern void gxt_present(int, int, int, u32, double, const char *);
            /* the swap's time: this field's place on the PC clock plus a little for the GX and render threads */
            double at = turbo ? 0 : g_rt_start + emu + 0.005;
            /* uncapped: frames are shown as the game makes them (host_uncap_frame); the field shows only a picture asked for */
            if (vi_frame - g_uncap_field > 3) gxt_present(ww, wh, turbo && (vi_frame & 7), vi_xfb_addr(), at, shot[0] ? shot : NULL);
            else if (shot[0]) { extern char g_uncap_shot[300]; snprintf(g_uncap_shot, sizeof g_uncap_shot, "%s", shot); }
            g_t_present += plat_time() - tp;
        }
        perf_line(emu, real); freeze_report();
    }
    if (si_poll & 0xF0u) si_poll_pads();                 /* the SI polls the pads once a field */
    gx_vi_frame(vi_frame);
}
static u32 vi_line(void) { u64 c = cycles - vi_frame_start; return (u32)(1 + c * 525 / vi_period()); }

/* ---------------- DI: disc ---------------- */
static u32 di_sr, di_cvr, di_cmd[3], di_mar, di_len, di_cr, di_imm, di_cfg;
static void di_update_int(void) { pi_set(PI_DI, ((di_sr & 0x10) && (di_sr & 0x08)) || ((di_sr & 0x04) && (di_sr & 0x02)) || ((di_cvr & 4) && (di_cvr & 2))); }
/* The disc, from an extracted copy (game/sys + game/files): disc offsets are mapped back to files with
 * the disc's own file table, so no ISO is needed. */
typedef struct { u64 off, size; char *path; } DiscFile;
static DiscFile *dfiles; static int n_dfiles;
static char disc_root[1024];
static FILE *dcache_f; static int dcache_i = -1;
const char *host_disc_root(void) { return disc_root; }
static void disc_add(u64 off, u64 size, const char *path)
{
    dfiles = realloc(dfiles, (n_dfiles + 1) * sizeof *dfiles);
    dfiles[n_dfiles++] = (DiscFile){ off, size, strdup(path) };
}
static void disc_open(const char *root)
{
    char p[1200]; snprintf(disc_root, sizeof disc_root, "%s", root);
    u8 hdr[0x440]; snprintf(p, sizeof p, "%s/sys/boot.bin", root);
    FILE *f = fopen(p, "rb"); if (!f || fread(hdr, 1, 0x440, f) != 0x440) host_fatal(&cpu, "no %s", p); fclose(f);
    u32 dol = (u32)hdr[0x420] << 24 | hdr[0x421] << 16 | hdr[0x422] << 8 | hdr[0x423];
    u32 fst = (u32)hdr[0x424] << 24 | hdr[0x425] << 16 | hdr[0x426] << 8 | hdr[0x427];
    u32 fsz = (u32)hdr[0x428] << 24 | hdr[0x429] << 16 | hdr[0x42A] << 8 | hdr[0x42B];
    snprintf(p, sizeof p, "%s/sys/boot.bin", root); disc_add(0, 0x440, p);
    snprintf(p, sizeof p, "%s/sys/bi2.bin", root); disc_add(0x440, 0x2000, p);
    snprintf(p, sizeof p, "%s/sys/apploader.img", root); disc_add(0x2440, 111844, p);
    snprintf(p, sizeof p, "%s/sys/fst.bin", root); disc_add(fst, fsz, p);
    snprintf(p, sizeof p, "%s/sys/main.dol", root); disc_add(dol, 0x800000, p);
    u8 *t = malloc(fsz); snprintf(p, sizeof p, "%s/sys/fst.bin", root);
    f = fopen(p, "rb"); if (!f || fread(t, 1, fsz, f) != fsz) host_fatal(&cpu, "fst"); fclose(f);
    u32 n = (u32)t[8] << 24 | t[9] << 16 | t[10] << 8 | t[11];
    const char *names = (const char *)t + n * 12;
    /* walk the tree, keeping the directory path */
    char path[64][256]; u32 dir_end[64]; int depth = 0; path[0][0] = 0; dir_end[0] = n;
    for (u32 i = 1; i < n; i++) {
        while (depth > 0 && i >= dir_end[depth]) depth--;
        const u8 *e = t + i * 12;
        u32 noff = (u32)e[1] << 16 | e[2] << 8 | e[3];
        u32 a = (u32)e[4] << 24 | e[5] << 16 | e[6] << 8 | e[7], b = (u32)e[8] << 24 | e[9] << 16 | e[10] << 8 | e[11];
        if (e[0]) { depth++; snprintf(path[depth], 256, "%s%s/", path[depth - 1], names + noff); dir_end[depth] = b; }
        else { snprintf(p, sizeof p, "%s/files/%s%s", root, path[depth], names + noff); disc_add(a, b, p); }
    }
    free(t);
    fprintf(stderr, "disc: %d files\n", n_dfiles);
}
static void disc_read(u64 off, u32 len, u8 *dst)
{
    while (len) {
        int i = -1;
        if (dcache_i >= 0 && off >= dfiles[dcache_i].off && off < dfiles[dcache_i].off + dfiles[dcache_i].size) i = dcache_i;
        else for (int k = 0; k < n_dfiles; k++) if (off >= dfiles[k].off && off < dfiles[k].off + dfiles[k].size) { i = k; break; }
        if (i < 0) { memset(dst, 0, len); if (g_verbose) fprintf(stderr, "disc read %llx outside any file\n", (unsigned long long)off); return; }
        if (i != dcache_i || !dcache_f) {
            /* the last 16 files stay open: the game reads streamed music and level data from different files in turn,
               and opening a file again on every switch (on the game thread, with a virus scanner looking at each open)
               cost far more than the read itself */
            static struct { int i; FILE *f; u64 used; } dh[16]; static u64 dh_t;
            int slot = -1, old = 0;
            for (int k = 0; k < 16; k++) { if (dh[k].f && dh[k].i == i) { slot = k; break; } if (dh[k].used < dh[old].used) old = k; }
            if (slot < 0) { slot = old; if (dh[slot].f) fclose(dh[slot].f);
                            dh[slot].f = fopen(dfiles[i].path, "rb"); dh[slot].i = i;
                            if (!dh[slot].f) host_fatal(&cpu, "cannot open %s", dfiles[i].path);
                            setvbuf(dh[slot].f, NULL, _IOFBF, 64 * 1024); }
            dh[slot].used = ++dh_t; dcache_f = dh[slot].f; dcache_i = i; }
        u64 in = off - dfiles[i].off; u32 k = (u32)((dfiles[i].size - in) < len ? (dfiles[i].size - in) : len);
        fseeko(dcache_f, (off_t)in, SEEK_SET);
        size_t got = fread(dst, 1, k, dcache_f); if (got < k) memset(dst + got, 0, k - got);
        off += k; dst += k; len -= k;
    }
}
static void di_done(u64 a) { (void)a; di_cr &= ~1u; di_len = 0; di_sr |= 0x10; di_update_int(); }
static u32 di_hist[16][4]; static u64 di_hist_t[16]; static int di_hn;
static void di_start(void)
{
    u32 cmd = di_cmd[0] >> 24;
    { int k = di_hn++ & 15; di_hist[k][0] = di_cmd[0]; di_hist[k][1] = di_cmd[1]; di_hist[k][2] = di_cmd[2]; di_hist[k][3] = di_mar; di_hist_t[k] = cycles; }
    u64 delay = CPU_HZ / 20000;                       /* 50 us */
    switch (cmd) {
    case 0xA8: {                                       /* read */
        u64 off = (u64)di_cmd[1] << 2; u32 len = di_cmd[2];
        if (len != di_len) len = di_len < len ? di_len : len;
        u8 *dst = cpu.ram + (di_mar & 0x01FFFFFFu);
        if ((di_mar & 0x01FFFFFFu) + len > cpu.ram_size) host_fatal(&cpu, "DI DMA out of RAM");
        if (di_cr & 2) { watch_dma("DI", di_mar & 0x01FFFFFFu, len); disc_read(off, len, dst); } else { u8 b[4]; disc_read(off, 4, b); di_imm = (u32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]; }
        if (g_verbose) fprintf(stderr, "DI read %09llx len %x -> %08x\n", (unsigned long long)off, len, di_mar);
        di_mar += len;
        delay += (u64)len * (CPU_HZ / 200000000);     /* fast: the files are on the PC's drive */
        break; }
    case 0x12: { u8 *dst = cpu.ram + (di_mar & 0x01FFFFFFu); memset(dst, 0, 32); dst[2] = 0x20; dst[3] = 0x02; dst[4] = 0x04; dst[5] = 0x06; dst[6] = 0x19; break; }
    case 0xE0: di_imm = 0; break;                     /* request error: none */
    case 0xAB: case 0xE3: case 0xE1: case 0xE2: case 0xE4: break;
    default: if (g_verbose) fprintf(stderr, "DI command %08X\n", di_cmd[0]); break;
    }
    schedule(delay, di_done, 0);
}

/* ---------------- SI: pads ---------------- */
static u32 si_out[4], si_inh[4], si_inl[4], si_comcsr, si_sr, si_exilk;
static u8 si_buf[128];
static void si_update_int(void) { pi_set(PI_SI, ((si_comcsr & 0x80000000u) && (si_comcsr & 0x40000000u)) || ((si_comcsr & 0x10000000u) && (si_comcsr & 0x08000000u))); }
int host_pad_ports(void); int host_mp_state(void);
static void si_done(u64 a)
{
    (void)a;
    int ch = (si_comcsr >> 1) & 3;
    u8 cmd = si_buf[0];
    if (ch < host_pad_ports()) {                               /* connected ports: 1 + extra players (multiplayer) */
        if (cmd == 0x00 || cmd == 0xFF) { si_buf[0] = 0x09; si_buf[1] = 0x00; si_buf[2] = 0x00; }
        else if (cmd == 0x41 || cmd == 0x42) { u8 o[10] = { 0, 0x80, 0x80, 0x80, 0x80, 0x80, 0, 0, 0, 0 }; memcpy(si_buf, o, 10); }
        si_comcsr &= ~0x20000000u;                              /* no error */
    } else {
        si_comcsr |= 0x20000000u; si_sr |= 0x08u << (8 * (3 - ch));   /* no response */
    }
    si_comcsr &= ~1u; si_comcsr |= 0x80000000u;
    si_update_int();
}
/* Controller ports the game sees (split-screen multiplayer): port 1 always; ports 2-4 when the PC has a controller
   for that player (plat_pad_port), or MOHF_PADS=n in tests. */
int host_pad_ports(void)
{
    if (g_net) return g_ns.total;                    /* online: everyone's players, all the time */
    static int env = -1; if (env < 0) { const char *e = getenv("MOHF_PADS"); env = e ? atoi(e) : 0; if (env > 4) env = 4; }
    /* A port the game has once seen a pad on stays plugged in (at rest) on the main menu and in single player: those
       screens only use port 1, but the game's menu takes no more input from anyone after a pad on another port goes
       away, as happened here when a match's other players left at the main menu. */
    static int seen = 1;
    int n = env > 0 ? env : g_window ? 1 + plat_pad_extra() : 1, mp = host_mp_state();
    { static int dyn = -1; if (dyn < 0) dyn = getenv("MOHF_PADS_DYN") != NULL; if (dyn && !mp) n = 1; }   /* tests: MOHF_PADS only counts in multiplayer, as the PC's controllers do */
    if (n > seen) seen = n;
    return mp ? n : seen;
}
static int n_keys; static u64 keyt_[64]; static u32 key_m[64]; static u8 key_p[64];
static void parse_keys(const char *s)
{
    static const struct { const char *n; u32 m; } B[] = { {"A",0x100},{"B",0x200},{"X",0x400},{"Y",0x800},{"S",0x1000},{"Z",0x10},{"R",0x20},{"L",0x40},
        {"U",0x8},{"D",0x4},{"RT",0x2},{"LT",0x1} };
    while (*s && n_keys < 64) { double t; char b[8]; int used, used2;
        int port = 0;                                               /* "t:2A": the button on port 2 (multiplayer tests) */
        if (sscanf(s, "%lf:%n", &t, &used) != 1) break;
        if (s[used] >= '1' && s[used] <= '4') { port = s[used] - '1'; used++; }
        if (sscanf(s + used, "%7[A-Z]%n", b, &used2) != 1) break; s += used + used2; while (*s == ' ' || *s == ',') s++;
        for (unsigned i = 0; i < sizeof B / sizeof B[0]; i++) if (!strcmp(b, B[i].n)) { keyt_[n_keys] = (u64)(t * CPU_HZ); key_p[n_keys] = (u8)port; key_m[n_keys++] = B[i].m; } }
}
/* Uncapped: the game reads the pad once per frame, more often than the 60 polls a second the SI makes (si_poll_pads,
   once a field). Read the PC's controller then too, so input is as fresh as the frame. Only plain play: the settings
   screen, scripted test input and the host's own button presses (auto-pause, menu redirects) keep the per-field poll. */
static void np_exchange(int n); static int np_sub(void); static int np_live; static void si_collect(int n); static u64 np_framed; int host_net_locals(void); int host_net_port0(void); int host_net_lag_ms(void);       /* online play: netplay.inc */
static int host_kbm_port(void) { int k = plat_kbm_port(); return k < 0 ? -1 : k + host_net_port0(); }      /* the keyboard/mouse player's port in the game */
static void pad_live(void)
{
    extern int mohf_uncap_active(void); extern int menu_active(void);
    if (g_net) return;                                           /* (np_frame_input) */
    if (!g_window || !mohf_uncap_active() || n_keys || menu_active() || g_autopause || g_redirect_at || g_pick_at) return;
    static int envs = -1; if (envs < 0) envs = getenv("MOHF_STICK") || getenv("MOHF_CSTICK") || getenv("MOHF_HOLDL");
    if (envs) return;
    u32 hi = 0x00808080u, lo = 0x80800000u; plat_pad(&hi, &lo);
    si_inh[0] = hi; si_inl[0] = lo;
    for (int c = 1; c < host_pad_ports(); c++) plat_pad_port(c, &si_inh[c], &si_inl[c]);   /* the other players (multiplayer) */
}
/* online above 60 fps: the players' inputs once every frame, when its first soldier updates (host_mouse_gate). The frame
   starts at its time on the PC's clock, so that the mouse is read evenly. */
static void np_frame_input(void)
{
    extern int mohf_uncap_active(void); extern unsigned mohf_uncap_frame_no(void); static unsigned fr; void host_uncap_sleep(void);
    if (!np_live || !mohf_uncap_active() || mohf_uncap_frame_no() == fr) return;
    fr = mohf_uncap_frame_no(); np_framed = vi_frame; host_uncap_sleep(); si_collect(1);
}
static void si_poll_pads(void)
{
    extern int mohf_uncap_active(void);
    if (!(g_net && np_live && mohf_uncap_active() && vi_frame - np_framed < 4)) si_collect(g_net ? np_sub() : 1);    /* (else np_frame_input does it) */
    int np = g_net ? g_ns.total : host_pad_ports();
    for (int c = 0; c < np; c++) si_sr |= 0x20000000u >> (8 * c);  /* RDSTn: fresh data on each connected port */
    si_comcsr |= 0x10000000u;                                      /* RDSTINT: the SI handler reads the pads */
    si_update_int();
}
static void si_collect(int sub)                                    /* the pads, into si_inh / si_inl; sub: online, lockstep frames this counts as */
{
    si_inh[0] = 0x00808080u; si_inl[0] = 0x80800000u;            /* neutral pad on port 1 */
    if (g_window) plat_pad(&si_inh[0], &si_inl[0]);
    /* -press: tap A then Start alternately, every 2 s after 6 s (headless menu testing) */
    /* -keys "t:BTN t:BTN ...": scripted presses (0.15 s each); -press stops at the first one */
    static u64 kdur; if (!kdur) { const char *e = getenv("MOHF_KEYDUR"); kdur = e ? (u64)(atof(e) * CPU_HZ / 1000) : CPU_HZ * 15 / 100; }   /* MOHF_KEYDUR: press length in ms */
    {   extern volatile int gxr_mp_players;                      /* split-screen widescreen: the views (gx_render.c) */
        int host_mp_match(void); int n = host_mp_match() ? (int)mem_read32(&cpu, 0x8034E2D0u) : 0; gxr_mp_players = n >= 2 && n <= 4 ? n : 0;
        extern volatile int gxr_icon_split; gxr_icon_split = host_mp_state() == 1 ? 1 : gxr_mp_players;
        if (g_net) { gxr_mp_players = 0; gxr_icon_split = 0; } }   /* online: a view per PC (np_view_*), everyone's buttons are this PC's */
    int np = g_net ? host_net_locals() : host_pad_ports();       /* online: this PC's players first; np_exchange() spreads them */
    for (int c = 1; c < 4; c++) { si_inh[c] = 0x00808080u; si_inl[c] = 0x80800000u; if (c < np && g_window) plat_pad_port(c, &si_inh[c], &si_inl[c]); }
    for (int k = 0; k < n_keys; k++) if (cycles >= keyt_[k] && cycles < keyt_[k] + kdur) { int c = key_p[k]; if (g_net) { c -= host_net_port0(); if (c < 0 || c >= np) continue; } si_inh[c] |= key_m[k] << 16; if (key_m[k] == 0x20) si_inl[c] |= 0xFF; if (key_m[k] == 0x40) si_inl[c] |= 0xFF00; }
    {   /* MOHF_MOUSE="t x y c; ...": headless tests of the menu mouse: the cursor at x,y (the game's 640x480) from time t,
           c 1 = a click there; the text-item walk (host_menu_walk) presses the pad as on Windows */
        static int mm = -1, mn, mi, clk; static double mt[32]; static float mx[32], my[32]; static int mc[32]; static float cx = -1, cy = -1; static u64 moved;
        if (mm < 0) { const char *e = getenv("MOHF_MOUSE"); mm = e != NULL; if (e) { const char *q = e; int u; while (mn < 32 && sscanf(q, " %lf %f %f %d%n", &mt[mn], &mx[mn], &my[mn], &mc[mn], &u) == 4) { mn++; q += u; while (*q == ';' || *q == ' ') q++; } } }
        while (mm && mi < mn && cycles >= (u64)(mt[mi] * CPU_HZ)) { cx = mx[mi]; cy = my[mi]; clk = mc[mi]; moved = cycles; mi++; }
        if (mm && cx >= 0 && !g_window) { extern int host_in_gameplay(void); extern int host_menu_hit(float, float); extern int host_menu_walk(float, float, int, int, int);
            { static float lx = -2; extern int last_copy[4]; if (cx != lx) { lx = cx; fprintf(stderr, "MOUSE [%6.2fs] %.0f,%.0f gameplay %d hit %d efb h %d\n", cycles / (double)CPU_HZ, cx, cy, host_in_gameplay(), host_menu_hit(cx, cy), last_copy[3]); } }
            if (!host_in_gameplay()) { extern int host_menu_follow(float, float, int, int); int hit = host_menu_hit(cx, cy), mv = cycles - moved < CPU_HZ * 2 / 5;
                int w = hit < 0 || hit >= 300 ? host_menu_follow(cx, cy, clk, mv) : -1;
                if (w >= 0) clk = 0;
                else { int c = clk && hit >= 300 && hit < 305; if (c) clk = 0; w = host_menu_walk(cx, cy, hit, c, mv); }
                static const u32 bm[6] = { 0, 0x8, 0x4, 0x1, 0x2, 0x100 }; if (w > 0 && w < 6) si_inh[0] |= bm[w] << 16; } }
    }
    {   /* MOHF_TYPE="t text": typed keys for the Join box from time t on, one a poll (tests; ~ Enter, ! Esc, _ Backspace) */
        static const char *q; static double t0 = -1; if (t0 < 0) { const char *e = getenv("MOHF_TYPE"); int u = 0; t0 = 0; if (e && sscanf(e, "%lf %n", &t0, &u) == 1) q = e + u; }
        if (q && *q && cycles >= (u64)(t0 * CPU_HZ)) { extern void menu_char(int); menu_char(*q == '~' ? 13 : *q == '!' ? 27 : *q == '_' ? 8 : *q); q++; } }
    if (g_press && cycles > 6 * CPU_HZ && (!n_keys || cycles < keyt_[0])) { u64 t = (cycles / (CPU_HZ / 4)) % 16; if (t == 0) si_inh[0] |= 0x01000000u; else if (t == 8) si_inh[0] |= 0x10000000u; }
    { static int st = -1; static double t0, t1; static int dx, dy;     /* MOHF_STICK="t0 t1 dx dy": hold the main stick (tests) */
      if (st < 0) { const char *e = getenv("MOHF_STICK"); st = e && sscanf(e, "%lf %lf %d %d", &t0, &t1, &dx, &dy) == 4; }
      if (st && cycles >= (u64)(t0 * CPU_HZ) && cycles < (u64)(t1 * CPU_HZ)) si_inh[0] = (si_inh[0] & 0xFFFF0000u) | (u32)(128 + dx) << 8 | (u32)(128 + dy); }
    { static int st = -1; static double t0, t1;                        /* MOHF_HOLDL="t0 t1": hold L (aim) fully (tests) */
      if (st < 0) { const char *e = getenv("MOHF_HOLDL"); st = e && sscanf(e, "%lf %lf", &t0, &t1) == 2; }
      if (st && cycles >= (u64)(t0 * CPU_HZ) && cycles < (u64)(t1 * CPU_HZ)) { si_inh[0] |= 0x00400000u; si_inl[0] |= 0xFF00u; } }
    { static int st = -1; static double t0, t1; static int dx, dy;     /* MOHF_CSTICK="t0 t1 dx dy": hold the C stick (tests) */
      if (st < 0) { const char *e = getenv("MOHF_CSTICK"); st = e && sscanf(e, "%lf %lf %d %d", &t0, &t1, &dx, &dy) == 4; }
      if (st && cycles >= (u64)(t0 * CPU_HZ) && cycles < (u64)(t1 * CPU_HZ)) si_inl[0] = (si_inl[0] & 0x0000FFFFu) | (u32)(128 + dx) << 24 | (u32)(128 + dy) << 16; }
    /* the PC settings screen takes the pad while it is open; the game sees a neutral pad */
    { extern void menu_exit_check(u32 *); menu_exit_check(&si_inh[0]); extern void menu_online_check(u32 *); menu_online_check(&si_inh[0]); }     /* B on the main menu: Exit to Desktop (menu.c) */
    { extern int menu_active(void); extern void menu_input(u32); if (menu_active()) { menu_input(si_inh[0]); si_inh[0] = 0x00808080u; si_inl[0] = 0x80800000u; } }
    { extern void menu_online_pass(u32 *); menu_online_pass(&si_inh[0]); }   /* Offline: the press goes on to the game */
    /* opening the settings screen in play: press Start for a moment (the game's pause), then open it over the pause menu */
    if (g_autopause) {
        if (g_autopause <= 6) si_inh[0] |= 0x10000000u;
        if (++g_autopause > 14) { extern void menu_open_now(void); g_autopause = 0; menu_open_now(); }
    }
    if (g_redirect_at && cycles >= g_redirect_at) {
        si_inh[0] |= 0x02000000u;                                  /* B: back out of the scheme screen */
        if (++g_redirect_n >= 4) { extern void menu_open_page(int); g_redirect_at = 0; g_redirect_n = 0; menu_open_page(-1); }
    }
    if (g_pick_at) {                                               /* the scheme screen: nobody sees it (menu_draw) or works it; A, A, ... until the game moves on */
        si_inh[0] = 0x00808080u; si_inl[0] = 0x80800000u;
        if (cycles > g_pick_at + 6ull * CPU_HZ) g_pick_at = 0;     /* (never stuck behind a black picture) */
        else if (cycles >= g_pick_at && (cycles - g_pick_at) % (CPU_HZ / 4) < CPU_HZ / 10) si_inh[0] |= 0x01000000u;
    }
    if (g_net) { np_exchange(sub); np = g_ns.total; }
    {   /* the pause menu's selection, as the game will see it: a fresh pause starts on CONTINUE */
        static u64 last_seen; static int lr_was;
        if (g_pause_seen && g_pause_seen - last_seen > 6) g_psel = 0;
        last_seen = g_pause_seen;
        int pc = 0; if (host_mp_state()) { int k = host_kbm_port(); if (k > 0 && k < np) pc = k; }   /* split screen: the keyboard/mouse player's port */
        int b1 = (int)(si_inh[pc] >> 16) & 0xFF, sx = (int)(si_inh[pc] >> 8) & 0xFF;
        int lr = (b1 & 0x01) || sx < 128 - 50 ? 1 : (b1 & 0x02) || sx > 128 + 50 ? 2 : 0;
        if (lr && lr != lr_was) g_psel = lr == 2;
        lr_was = lr;
        static int ud_was; int sy = (int)si_inh[pc] & 0xFF;          /* vertical lists: up / down, held at the ends */
        int ud = (b1 & 0x08) || sy > 128 + 50 ? 1 : (b1 & 0x04) || sy < 128 - 50 ? 2 : 0;
        if (ud && ud != ud_was) { g_lsel += ud == 2 ? 1 : -1; if (g_lsel < 0) g_lsel = 0; if (g_lsel > 3) g_lsel = 3; }
        ud_was = ud;
    }
}

/* ---------------- EXI ---------------- */
static u32 exi_csr[3], exi_mar[3], exi_len[3], exi_cr[3], exi_data[3];
static u32 exi_ipl_addr; static int exi_ipl_cmd;
static void exi_update_int(void)
{
    int on = 0;
    for (int i = 0; i < 3; i++) if (((exi_csr[i] & 8) && (exi_csr[i] & 4)) || ((exi_csr[i] & 2) && (exi_csr[i] & 1))) on = 1;
    pi_set(PI_EXI, on);
}
static u8 sram[64]; static char g_build[1024] = ".";
static u32 exi_ipl_off;
/* the IPL chip on EXI 0 device 1: the clock and SRAM are all the game asks it for */
static u8 exi_ipl_byte(u32 cmd, u32 off)
{
    u32 c = cmd & 0x7FFFFFFFu;
    if (c == 0x20000000u) { u32 t = (u32)host_date(); return off < 4 ? (u8)(t >> (8 * (3 - off))) : 0; }
    if (c == 0x20000100u || c == 0x20004000u) return off < 64 ? sram[off] : 0;
    return 0;
}
#include "memcard.inc"
#include "netsim.inc"
#include "netplay.inc"
static void exi_transfer(int ch)
{
    u32 cr = exi_cr[ch];
    int dev = (exi_csr[ch] >> 7) & 7;               /* chip select: 1 = dev0, 2 = dev1, 4 = dev2 */
    int len = ((cr >> 4) & 3) + 1, type = (cr >> 2) & 3;
    if (ch == 0 && dev == 1 && mc_on) {              /* the memory card */
        if (cr & 2) {
            u32 n = exi_len[ch], a = exi_mar[ch] & 0x01FFFFFFu; u8 *p = cpu.ram + a;
            if (a + n <= cpu.ram_size) { if (type == 0) for (u32 i = 0; i < n; i++) p[i] = mc_xfer(0xFF, 1); else for (u32 i = 0; i < n; i++) mc_xfer(p[i], 0); }
        } else {
            u32 v = 0;
            for (int i = 0; i < len; i++) { u8 o = mc_xfer((u8)(exi_data[ch] >> (24 - 8 * i)), type != 1); v |= (u32)o << (24 - 8 * i); }
            if (type != 1) exi_data[ch] = v;
        }
    } else if (cr & 2) {                             /* DMA */
        u32 n = exi_len[ch]; u8 *p = cpu.ram + (exi_mar[ch] & 0x01FFFFFFu); if (type == 0) watch_dma("EXI", exi_mar[ch] & 0x01FFFFFFu, n);
        if (ch == 0 && dev == 2 && type == 0) { for (u32 i = 0; i < n; i++) p[i] = exi_ipl_byte(exi_ipl_addr, exi_ipl_off++); }
        else if (type == 0) memset(p, 0, n);
    } else if (ch == 0 && dev == 2) {
        if (type == 1 && !exi_ipl_cmd) { exi_ipl_addr = exi_data[ch]; exi_ipl_off = 0; exi_ipl_cmd = 1; }
        else if (type == 0) { u32 v = 0; for (int i = 0; i < len; i++) v |= (u32)exi_ipl_byte(exi_ipl_addr, exi_ipl_off++) << (24 - 8 * i); exi_data[ch] = v; }
    } else if (type == 0) exi_data[ch] = 0xFFFFFFFFu;  /* nothing attached */
    exi_cr[ch] &= ~1u;
    exi_csr[ch] |= 8;                                /* TCINT */
    exi_update_int();
}

/* ---------------- DSP, ARAM, AI ---------------- */
static u16 dsp_csr = 0, dsp_mbox_to[2], dsp_mbox_from[2];
static u32 ar_mm, ar_ar, ar_cnt, aid_start, aid_ctrl, aid_left;
static u16 ar_size, ar_mode;
static u32 ai_cr, ai_vr, ai_it;
static void dsp_update_int(void)
{
    int on = ((dsp_csr & 0x0008) && (dsp_csr & 0x0010)) || ((dsp_csr & 0x0020) && (dsp_csr & 0x0040)) || ((dsp_csr & 0x0080) && (dsp_csr & 0x0100));
    pi_set(PI_DSP, on);
}
static void dsp_mail_from(u32 m) { dsp_mbox_from[0] = (u16)(m >> 16) | 0x8000; dsp_mbox_from[1] = (u16)m; dsp_csr |= 0x80; dsp_update_int(); }
#include "dsp_hle.inc"
static void aid_done(u64 a);
static int aid_running;
static void aid_start_block(void)
{
    if (!(aid_ctrl & 0x8000)) return;
    u32 blocks = aid_ctrl & 0x7FFF;                  /* 32-byte blocks */
    {   /* the DMA plays this buffer: big-endian stereo, right then left, at 32 kHz; hand it to the PC */
        static s16 out[2 * 4096]; u32 frames = blocks * 32 / 4; if (frames > 4096) frames = 4096;
        u32 a = aid_start & 0x01FFFFE0u;
        if (a + frames * 4 <= cpu.ram_size) {
            for (u32 i = 0; i < frames; i++) { const u8 *p = cpu.ram + a + 4 * i;
                out[2 * i + 1] = (s16)(p[0] << 8 | p[1]); out[2 * i] = (s16)(p[2] << 8 | p[3]); }
            {   /* the full-precision mix for this buffer (ax.c), when the AX mixer made it: 160 frames per 5 ms block */
                static float fl[2 * 4096]; extern int ax_float_out(u32, float *); u32 k = 0;
                for (; k + 160 <= frames && ax_float_out((a + 4 * k) & 0x01FFFFFFu, fl + 2 * k); k += 160) {}
                int full = k == frames && frames;
                { static int said[2]; if (!said[full]) { said[full] = 1; fprintf(stderr, "audio: %s (DMA %u frames)\n", full ? "full-precision mix" : "16-bit buffer", frames); } }
                if (full) plat_audio_f(fl, (int)frames); else plat_audio(out, (int)frames);
            }
            {   /* MOHF_WAVDUMP=file: the sound as played (32 kHz stereo, raw 16-bit little-endian), for checking it */
                static FILE *wf; static int t = -1; if (t < 0) { const char *e = getenv("MOHF_WAVDUMP"); t = e != NULL; if (t) wf = fopen(e, "wb"); }
                if (wf) fwrite(out, 4, frames, wf); }
            { static int lg = -1; if (lg < 0) lg = getenv("MOHF_AUDLOG") != NULL;
              if (lg) { int pk = 0; for (u32 i = 0; i < 2 * frames; i++) { int v = out[i] < 0 ? -out[i] : out[i]; if (v > pk) pk = v; }
                        fprintf(stderr, "aud %.3f %u %d\n", (double)cycles / CPU_HZ, frames, pk); } }
        }
    }
    aid_left = blocks;
    u64 bytes = (u64)blocks * 32, samples = bytes / 4;
    schedule(samples * CPU_HZ / 32000, aid_done, 0);
}
/* one DMA chain at a time, however often the game toggles the enable bit */
static void aid_done(u64 a) { (void)a; aid_left = 0; dsp_csr |= 0x0008; dsp_update_int(); aid_running = 0; if (aid_ctrl & 0x8000) { aid_running = 1; aid_start_block(); } }
static void ar_dma(void)
{
    u32 n = ar_cnt & 0x7FFFFFFFu, mm = ar_mm & 0x01FFFFFFu, ar = ar_ar & (ARAM_SIZE - 1);
    if (mm + n > cpu.ram_size || ar + n > ARAM_SIZE) host_fatal(&cpu, "ARAM DMA out of range %08x %08x %x", ar_mm, ar_ar, n);
    if (ar_cnt & 0x80000000u) { watch_dma("ARAM", mm, n); memcpy(cpu.ram + mm, aram + ar, n); } else memcpy(aram + ar, cpu.ram + mm, n);
    ar_cnt &= 0x80000000u; dsp_csr |= 0x0020; dsp_update_int();
}

/* ---------------- CP / PE ---------------- */
static u16 cp_regs[0x40], pe_ctrl, pe_token;
void gx_pe_finish(void) { pe_ctrl |= 8; pi_set(PI_PE_FINISH, (pe_ctrl & 2) != 0); }
void gx_pe_token(u16 t, int irq) { pe_token = t; if (irq) { pe_ctrl |= 4; pi_set(PI_PE_TOKEN, (pe_ctrl & 1) != 0); } }
/* the write-gather pipe's buffer: the generated code appends to it itself while a store fits (optimize_chunks.py) */
u8 mohf_wgp_buf[64]; int mohf_wgp_n;
#define wgp mohf_wgp_buf
#define wgp_n mohf_wgp_n
/* MOHF_FIFOHASH=1: a hash of every 32-byte block the CPU sends down the gather pipe, printed at exit (A/B checks) */
static int fifo_hash_on = -1; static u64 fifo_hash = 1469598103934665603ull, fifo_hash_n;
static void fifo_hash_print(void) { fprintf(stderr, "FIFOHASH %016llx blocks %llu\n", (unsigned long long)fifo_hash, (unsigned long long)fifo_hash_n); }
static int fifo_capture; static u64 fifo_cap_hash;   /* host_region_check: 1 = hash, don't feed the GPU; 2 = hash and feed */
static void wgp_flush(void)
{
    if (fifo_capture) for (int i = 0; i < 32; i++) fifo_cap_hash = (fifo_cap_hash ^ wgp[i]) * 1099511628211ull;
    if (fifo_hash_on) {
        if (fifo_hash_on < 0) { const char *e = getenv("MOHF_FIFOHASH"); fifo_hash_on = e && e[0] == '1'; if (fifo_hash_on) atexit(fifo_hash_print); }
        if (fifo_hash_on) { for (int i = 0; i < 32; i++) fifo_hash = (fifo_hash ^ wgp[i]) * 1099511628211ull; fifo_hash_n++;
            static FILE *hf; static int hf_init; static u64 dump_lo = ~0ull, dump_hi;
            if (!hf_init) { hf_init = 1; const char *f = getenv("MOHF_FIFOHASHFILE"); if (f) hf = fopen(f, "w");
                const char *d = getenv("MOHF_FIFODUMP"); if (d) sscanf(d, "%llu %llu", (unsigned long long *)&dump_lo, (unsigned long long *)&dump_hi); }
            if (hf && !(fifo_hash_n & 1023)) fprintf(hf, "%llu %016llx\n", (unsigned long long)fifo_hash_n, (unsigned long long)fifo_hash);
            if (hf && fifo_hash_n >= dump_lo && fifo_hash_n < dump_hi) { fprintf(hf, "B%llu", (unsigned long long)fifo_hash_n); for (int i = 0; i < 32; i++) fprintf(hf, " %02X", wgp[i]); fprintf(hf, "\n"); } }
    }
    /* the CPU FIFO: data lands in RAM at the write pointer (display lists are built this way); when the
     * graphics FIFO is the same memory (immediate mode), the GPU side consumes it */
    u32 wp = pi_fifo_wp & 0x03FFFFE0u, base = pi_fifo_base & 0x03FFFFE0u, end = pi_fifo_end & 0x03FFFFE0u;
    int in_fifo = base && end > base && wp >= base && wp < end + 32 && wp + 32 <= cpu.ram_size;
    if (in_fifo) memcpy(cpu.ram + wp, wgp, 32);
    /* the graphics processor reads the FIFO only while it is linked to the CPU's FIFO (CP control: read enable
     * and GP link); while the game builds a display list it isn't, and the bytes only go to memory */
    if ((cp_regs[1] & 0x11) == 0x11 && fifo_capture != 1) gx_fifo_bytes(wgp, 32, &cpu);      /* times itself (gx_t_parse) when it parses */
    if (in_fifo) {
        wp += 32;
        if (wp > end) wp = base;
        pi_fifo_wp = (pi_fifo_wp & 0x04000000u) | wp;
    }
    wgp_n -= 32; if (wgp_n) memmove(wgp, wgp + 32, (size_t)wgp_n);
}
/* the game's stores to the write-gather pipe: whole big-endian words, flushed every 32 bytes */
static inline void wgp_write(u64 v, int size)
{
    u8 *d = wgp + wgp_n;
    switch (size) {
    case 4: { u32 x = __builtin_bswap32((u32)v); memcpy(d, &x, 4); break; }
    case 1: *d = (u8)v; break;
    case 2: { u16 x = __builtin_bswap16((u16)v); memcpy(d, &x, 2); break; }
    default: { u64 x = __builtin_bswap64(v); memcpy(d, &x, 8); break; }
    }
    wgp_n += size;
    if (wgp_n >= 32) wgp_flush();
}

/* the generated code's stores to 0xCC008xxx come here directly (optimize_chunks.py) */
void mohf_wgp_write(u64 v, int size) { wgp_write(v, size); }

/* ---------------- MMIO dispatch ---------------- */
static u64 mmio_read(CPUState *c, u32 ea, u8 size)
{
    (void)c;
    u32 a = ea & 0xFFFFFFFFu;
    u64 v = 0;
    if (a >= 0xE0000000u && a < 0xE0004000u) {      /* locked cache */
        u32 o = a - 0xE0000000u;
        for (int i = 0; i < size; i++) v = v << 8 | lcache[(o + i) & 0x3FFF];
        return v;
    }
    a &= 0x0FFFFFFFu;
    switch (a & 0xFFFFF000u) {
    case 0x0C000000: v = (a & 0xFFF) == 0 ? 0x0C : cp_regs[((a & 0xFF) >> 1) & 0x3F];   /* CP status: GP idle */
        if ((a & 0xFF) >= 0x20 && (a & 0xFF) < 0x40) {      /* fifo pointers: read ptr follows the write ptr */
            u32 r = (a & 0xFF);
            if (r == 0x38 || r == 0x3A) { u32 rp = pi_fifo_wp & 0x03FFFFE0u; v = r == 0x38 ? rp & 0xFFFF : rp >> 16; }
            if (r == 0x34 || r == 0x36) { u32 wp = pi_fifo_wp & 0x03FFFFE0u; v = r == 0x34 ? wp & 0xFFFF : wp >> 16; }
            if (r == 0x30 || r == 0x32) v = 0;                    /* read/write distance */
        }
        break;
    case 0x0C001000: if ((a & 0xFF) == 0x0A) v = pe_ctrl; else if ((a & 0xFF) == 0x0E) v = pe_token; break;
    case 0x0C002000: {
        u32 r = a & 0xFF;
        if (r >= 0x30 && r < 0x40) { u32 d = vi_di[(r - 0x30) >> 2]; v = size == 4 ? d : (r & 2) ? (d & 0xFFFF) : d >> 16; }
        else if (r == 0x2C) v = size == 4 ? (vi_line() << 16 | 1) : vi_line();    /* current line */
        else if (r == 0x2E) v = 1;
        else { v = vi_regs[r >> 1]; if (size == 4) v = v << 16 | vi_regs[(r >> 1) + 1]; }
        break; }
    case 0x0C003000:
        switch (a & 0xFF) {
        case 0x00: v = pi_cause | 0x10000u; break; case 0x04: v = pi_mask; break;   /* bit 16: the reset button is not pressed */
        case 0x0C: v = pi_fifo_base; break; case 0x10: v = pi_fifo_end; break; case 0x14: v = pi_fifo_wp; break;
        case 0x2C: v = 0x246500B1u; break;            /* Flipper revision */
        default: v = 0; }
        break;
    case 0x0C004000: v = 0; break;
    case 0x0C005000: {
        u32 r = a & 0xFF;
        switch (r) {
        case 0x00: v = dsp_mbox_to[0]; if (size == 4) v = v << 16 | dsp_mbox_to[1]; break;
        case 0x02: v = dsp_mbox_to[1]; break;
        case 0x04: v = dsp_mbox_from[0]; if (size == 4) { v = v << 16 | dsp_mbox_from[1]; dsp_mbox_from[0] &= 0x7FFF; } break;
        case 0x06: v = dsp_mbox_from[1]; dsp_mbox_from[0] &= 0x7FFF; dsp_hle_mail_read(); break;
        case 0x0A: v = dsp_csr; break;
        case 0x12: v = ar_size; break; case 0x16: v = ar_mode | 1; break; case 0x1A: v = 0; break;
        case 0x20: v = ar_mm >> 16; if (size == 4) v = ar_mm; break; case 0x22: v = ar_mm & 0xFFFF; break;
        case 0x24: v = ar_ar >> 16; if (size == 4) v = ar_ar; break; case 0x26: v = ar_ar & 0xFFFF; break;
        case 0x28: v = ar_cnt >> 16; if (size == 4) v = ar_cnt; break; case 0x2A: v = ar_cnt & 0xFFFF; break;
        case 0x30: v = aid_start >> 16; break; case 0x32: v = aid_start & 0xFFFF; break;
        case 0x36: v = aid_ctrl; break; case 0x3A: v = aid_left; break;
        default: v = 0; }
        break; }
    case 0x0C006000:
        if (a < 0x0C006400) {
            switch (a & 0x3F) { case 0x00: v = di_sr; break; case 0x04: v = di_cvr; break; case 0x08: v = di_cmd[0]; break;
            case 0x0C: v = di_cmd[1]; break; case 0x10: v = di_cmd[2]; break; case 0x14: v = di_mar; break; case 0x18: v = di_len; break;
            case 0x1C: v = di_cr; break; case 0x20: v = di_imm; break; case 0x24: v = di_cfg; break; }
        } else if (a < 0x0C006800) {
            u32 r = a & 0xFF;
            if (r == 4) pad_live();
            if (r < 0x30) { int ch = r / 12; int k = r % 12; v = k == 0 ? si_out[ch] : k == 4 ? si_inh[ch] : si_inl[ch]; if (k == 4) { si_sr &= ~(0x20000000u >> (8 * ch)); if (!(si_sr & 0x20202020u)) { si_comcsr &= ~0x10000000u; si_update_int(); } } }
            else if (r == 0x30) v = si_poll; else if (r == 0x34) v = si_comcsr; else if (r == 0x38) v = si_sr; else if (r == 0x3C) v = si_exilk;
            else if (r >= 0x80) { u32 o = r - 0x80; v = (u32)si_buf[o] << 24 | si_buf[o + 1] << 16 | si_buf[o + 2] << 8 | si_buf[o + 3]; }
        } else if (a < 0x0C006C00) {
            u32 r = a & 0xFF; int ch = r / 0x14, k = r % 0x14;
            /* the card has been in slot A since power-on: the EXI library's 300 ms insertion delay (it keeps the time of
             * the first look at 0x800030C0, in 100 ms units of the time base) has long passed */
            if (ch == 0 && k == 0 && mc_on && mem_read32(&cpu, 0x800030C0u) == 0) mem_write32(&cpu, 0x800030C0u, (u32)((s32)(cpu.timebase / 40500 / 100) + 1 - 10));
            if (ch < 3) { v = k == 0 ? (exi_csr[ch] | (ch == 0 && mc_on ? 0x1000u : 0)) : k == 4 ? exi_mar[ch] : k == 8 ? exi_len[ch] : k == 12 ? exi_cr[ch] : exi_data[ch]; }
            { static int lg = -1; if (lg < 0) lg = getenv("MOHF_CARDLOG2") != NULL; if (lg > 0 && ch < 1 && (k || lg++ < 40)) fprintf(stderr, "EXI%d R %d %08X  30C0=%08X  (%.3f s)\n", ch, k, (u32)v, mem_read32(&cpu, 0x800030C0u), cycles / (double)CPU_HZ); }
        } else {
            switch (a & 0x1F) { case 0x00: v = ai_cr; break; case 0x04: v = ai_vr; break;
            case 0x08: v = (u32)(cycles * 48000 / CPU_HZ); break; case 0x0C: v = ai_it; break; }
        }
        break;
    default: v = 0;
    }
    mmio_log("R", ea, v, size);
    return v;
}

static void mmio_write(CPUState *c, u32 ea, u64 v, u8 size)
{
    (void)c;
    u32 a = ea;
    /* the GX write-gather pipe and the locked cache are the hot paths: no slice break (a GX interrupt they raise
     * breaks the slice through pi_set) */
    if ((a & 0x0FFFF000u) == 0x0C008000u) { wgp_write(v, size); return; }
    if (a >= 0xE0000000u && a < 0xE0004000u) { u32 o = a - 0xE0000000u; for (int i = size - 1; i >= 0; i--) lcache[(o + (size - 1 - i)) & 0x3FFF] = (u8)(v >> (8 * i)); return; }
    g_slice_break = 1;
    a &= 0x0FFFFFFFu;
    mmio_log("W", ea, v, size);
    switch (a & 0xFFFFF000u) {
    case 0x0C000000: { u32 r = (a & 0xFF) >> 1; if (r < 0x40) { cp_regs[r] = (u16)v; if (size == 4 && r + 1 < 0x40) { cp_regs[r] = (u16)(v >> 16); cp_regs[r + 1] = (u16)v; } } break; }
    case 0x0C001000:
        if ((a & 0xFF) == 0x0A) { u16 w = (u16)v; pe_ctrl = (pe_ctrl & ~3u) | (w & 3); if (w & 4) pe_ctrl &= ~4u; if (w & 8) pe_ctrl &= ~8u;
            pi_set(PI_PE_TOKEN, (pe_ctrl & 4) && (pe_ctrl & 1)); pi_set(PI_PE_FINISH, (pe_ctrl & 8) && (pe_ctrl & 2)); }
        break;
    case 0x0C002000: {
        u32 r = a & 0xFF;
        if (r >= 0x30 && r < 0x40) {
            int i = (r - 0x30) >> 2;
            if (size == 4) vi_di[i] = (u32)v;
            else if (r & 2) vi_di[i] = (vi_di[i] & 0xFFFF0000u) | (u16)v;
            else vi_di[i] = (vi_di[i] & 0xFFFFu) | ((u32)(u16)v << 16);
            vi_update_int();
        } else if (size == 4) { vi_regs[r >> 1] = (u16)(v >> 16); vi_regs[(r >> 1) + 1] = (u16)v; } else vi_regs[r >> 1] = (u16)v;
        if (r >= 0x1C && r < 0x20 && g_gxr_on) { extern void gxt_commit(u32); gxt_commit(vi_xfb_addr()); }     /* top-field frame buffer set: that frame is done */
        break; }
    case 0x0C003000:
        switch (a & 0xFF) {
        case 0x00: pi_cause &= ~((u32)v & (PI_RSW | PI_ERR | PI_HSP)); break;
        case 0x04: pi_mask = (u32)v; break;
        case 0x0C: pi_fifo_base = (u32)v; break; case 0x10: pi_fifo_end = (u32)v; break; case 0x14: pi_fifo_wp = (u32)v; break;
        }
        break;
    case 0x0C005000: {
        u32 r = a & 0xFF;
        switch (r) {
        case 0x00: if (size == 4) { dsp_mbox_to[0] = (u16)(v >> 16); dsp_mbox_to[1] = (u16)v; dsp_hle_mail_to((u32)v); } else dsp_mbox_to[0] = (u16)v; break;
        case 0x02: dsp_mbox_to[1] = (u16)v; dsp_hle_mail_to((u32)dsp_mbox_to[0] << 16 | (u16)v); break;
        case 0x0A: { u16 w = (u16)v; int was_halted = dsp_csr & 0x0004;
            if (w & 0x0008) dsp_csr &= ~0x0008; if (w & 0x0020) dsp_csr &= ~0x0020; if (w & 0x0080) dsp_csr &= ~0x0080;
            dsp_csr = (dsp_csr & ~(0x0010 | 0x0040 | 0x0100 | 0x0004 | 0x0002)) | (w & (0x0010 | 0x0040 | 0x0100 | 0x0004 | 0x0002));
            if (w & 1) { dsp_hle_reset(); }
            else if (was_halted && !(w & 0x0004)) dsp_hle_unhalt();     /* the DSP starts running */
            dsp_update_int(); break; }
        case 0x12: ar_size = (u16)v; break; case 0x16: ar_mode = (u16)v; break;
        case 0x20: if (size == 4) ar_mm = (u32)v; else ar_mm = (ar_mm & 0xFFFF) | ((u32)v << 16); break;
        case 0x22: ar_mm = (ar_mm & 0xFFFF0000u) | (u16)v; break;
        case 0x24: if (size == 4) ar_ar = (u32)v; else ar_ar = (ar_ar & 0xFFFF) | ((u32)v << 16); break;
        case 0x26: ar_ar = (ar_ar & 0xFFFF0000u) | (u16)v; break;
        case 0x28: if (size == 4) { ar_cnt = (u32)v; ar_dma(); } else ar_cnt = (ar_cnt & 0xFFFF) | ((u32)v << 16); break;
        case 0x2A: ar_cnt = (ar_cnt & 0xFFFF0000u) | (u16)v; ar_dma(); break;
        case 0x30: aid_start = (aid_start & 0xFFFF) | ((u32)v << 16); break; case 0x32: aid_start = (aid_start & 0xFFFF0000u) | (u16)v; break;
        case 0x36: aid_ctrl = (u16)v; if ((aid_ctrl & 0x8000) && !aid_running) { aid_running = 1; aid_start_block(); } break;
        }
        break; }
    case 0x0C006000:
        if (a < 0x0C006400) {
            switch (a & 0x3F) {
            case 0x00: { u32 w = (u32)v; di_sr = (di_sr & ~0x2Au) | (w & 0x2A); if (w & 0x10) di_sr &= ~0x10u; if (w & 0x04) di_sr &= ~0x04u; if (w & 0x40) di_sr &= ~0x40u; di_update_int(); break; }
            case 0x04: { u32 w = (u32)v; di_cvr = (di_cvr & ~2u) | (w & 2); if (w & 4) di_cvr &= ~4u; di_update_int(); break; }
            case 0x08: di_cmd[0] = (u32)v; break; case 0x0C: di_cmd[1] = (u32)v; break; case 0x10: di_cmd[2] = (u32)v; break;
            case 0x14: di_mar = (u32)v; break; case 0x18: di_len = (u32)v; break;
            case 0x1C: di_cr = (u32)v; if (di_cr & 1) di_start(); break;
            case 0x20: di_imm = (u32)v; break; case 0x24: di_cfg = (u32)v; break;
            }
        } else if (a < 0x0C006800) {
            u32 r = a & 0xFF;
            if (r < 0x30) { int ch = r / 12, k = r % 12; if (k == 0) si_out[ch] = (u32)v; }
            else if (r == 0x30) si_poll = (u32)v;
            else if (r == 0x34) { u32 w = (u32)v; if (w & 0x80000000u) si_comcsr &= ~0x80000000u;
                si_comcsr = (si_comcsr & 0x90000000u) | (w & 0x6FFFFFFFu);    /* TCINT, RDSTINT are status */
                if (w & 1) schedule(CPU_HZ / 50000, si_done, 0); si_update_int(); }
            else if (r == 0x38) { si_sr &= ~((u32)v & 0x0F0F0F0Fu); }
            else if (r == 0x3C) si_exilk = (u32)v;
            else if (r >= 0x80) { u32 o = r - 0x80; for (int i = 0; i < size; i++) si_buf[o + i] = (u8)(v >> (8 * (size - 1 - i))); }
        } else if (a < 0x0C006C00) {
            u32 r = a & 0xFF; int ch = r / 0x14, k = r % 0x14;
            if (ch < 3) {
                { static int lg = -1; if (lg < 0) lg = getenv("MOHF_CARDLOG2") != NULL; if (lg > 0 && ch < 1) fprintf(stderr, "EXI%d W %d %08X  (%.3f s)\n", ch, k, (u32)v, cycles / (double)CPU_HZ); }
                if (k == 0) { u32 w = (u32)v; exi_csr[ch] = (exi_csr[ch] & 0x80Au & ~(w & 0x80Au)) | (w & ~0x80Au & 0x3FFFu);
                    if (((exi_csr[ch] >> 7) & 7) == 0) exi_ipl_cmd = 0;
                    if (ch == 0 && mc_on) { int cs = (exi_csr[0] >> 7) & 1; if (cs && !mc_cs) mc_select(); else if (!cs && mc_cs) mc_deselect(); mc_cs = cs; }
                    exi_update_int(); }
                else if (k == 4) exi_mar[ch] = (u32)v; else if (k == 8) exi_len[ch] = (u32)v;
                else if (k == 12) { exi_cr[ch] = (u32)v; if (v & 1) exi_transfer(ch); }
                else exi_data[ch] = (u32)v;
            }
        } else {
            switch (a & 0x1F) { case 0x00: { u32 w = (u32)v; ai_cr = w & ~0x28u; pi_set(PI_AI, 0); break; } case 0x04: ai_vr = (u32)v; break; case 0x0C: ai_it = (u32)v; break; }
        }
        break;
    }
}

/* ---------------- SPRs, cache ---------------- */
static u32 misc_spr[1024];
u32 host_misc_spr_read(u32 spr) { return misc_spr[spr & 1023]; }
void host_misc_spr_write(CPUState *c, u32 spr, u32 v)
{
    misc_spr[spr & 1023] = v;
    if (spr == 923 && (v & 2)) {                    /* locked-cache DMA */
        u32 u = misc_spr[922]; u32 mem = u & 0xFFFFFFE0u, lc = v & 0xFFFFFFE0u;
        u32 lines = ((u & 0x1F) << 2) | ((v >> 2) & 3); if (!lines) lines = 128;
        u8 *m = get_ram_ptr(c, mem, lines * 32, NULL);
        if (m) { if (v & 0x10) memcpy(lcache + (lc & 0x3FFF), m, lines * 32); else memcpy(m, lcache + (lc & 0x3FFF), lines * 32); }
        misc_spr[923] &= ~2u;
    }
}
void host_cache_op(CPUState *c, u32 xo, u32 ea) { (void)c; (void)xo; (void)ea; }
static void cache_control(CPUState *c, u8 op, u32 ea, u32 cia) { (void)c; (void)op; (void)ea; (void)cia; }
static u32 spr_read_cb(CPUState *c, u16 spr, u32 cia) { (void)cia; return host_spr_read(c, spr); }
static void spr_write_cb(CPUState *c, u16 spr, u32 v, u32 cia) { (void)cia; g_slice_break = 1; host_spr_write(c, spr, v); }

int host_covered(u32 pc)
{
    for (u32 i = 0; i < mod->num_code_ranges; i++) if (pc >= mod->code_ranges[i].start && pc < mod->code_ranges[i].end) return 1;
    return 0;
}

/* ---------------- boot ---------------- */
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void w32(u32 a, u32 v) { mem_write32(&cpu, a, v); }
static void load_dol(const char *path)
{
    FILE *f = fopen(path, "rb"); if (!f) host_fatal(&cpu, "no %s", path);
    u8 h[0x100]; if (fread(h, 1, 0x100, f) != 0x100) host_fatal(&cpu, "short dol");
    /* the DOL's bss range covers .sdata/.sdata2 too: clear it first, then load the sections */
    u32 bss = be32(h + 0xD8), bsz = be32(h + 0xDC);
    memset(cpu.ram + (bss & 0x01FFFFFFu), 0, bsz);
    for (int i = 0; i < 18; i++) {
        u32 off = be32(h + 4 * i), addr = be32(h + 0x48 + 4 * i), sz = be32(h + 0x90 + 4 * i);
        if (!sz) continue;
        fseek(f, off, SEEK_SET);
        if (fread(cpu.ram + (addr & 0x01FFFFFFu), 1, sz, f) != sz) host_fatal(&cpu, "dol section");
    }
    cpu.pc = be32(h + 0xE0);
    fclose(f);
}
static void boot(void)
{
    u8 hdr[0x440]; disc_read(0, sizeof hdr, hdr);
    memcpy(cpu.ram, hdr, 0x20);                     /* game id, maker, disc, version, magic */
    w32(0x80000020, 0x0D15EA5E); w32(0x80000024, 1);
    w32(0x80000028, 0x01800000); w32(0x8000002C, 0x00000003);
    w32(0x800000CC, 0);                             /* NTSC */
    w32(0x800000D0, ARAM_SIZE);
    w32(0x800000F0, 0x01800000);
    w32(0x800000F8, 162000000); w32(0x800000FC, 486000000);
    w32(0x80000300, 0x4C000064); w32(0x80000800, 0x4C000064); w32(0x80000C00, 0x4C000064);   /* rfi */
    /* the FST at the top of memory, as the apploader leaves it */
    u32 fst_off = be32(hdr + 0x424), fst_size = be32(hdr + 0x428), fst_max = be32(hdr + 0x42C);
    u32 fst_addr = (0x81800000u - fst_max) & ~31u;
    disc_read(fst_off, fst_size, cpu.ram + (fst_addr & 0x01FFFFFFu));
    w32(0x80000038, fst_addr); w32(0x8000003C, fst_max);
    w32(0x80000034, fst_addr);                      /* arena high */
    u64 t = host_date() * TB_PER_SEC;
    w32(0x800030D8, (u32)(t >> 32)); w32(0x800030DC, (u32)t);
    cpu.timebase = t;
    cpu.msr = PPC_MSR_FP | PPC_MSR_IR | PPC_MSR_DR | PPC_MSR_ME | PPC_MSR_RI;
    cpu.hid2 = 0;
}

/* ---------------- frame dumps ---------------- */
#ifdef _WIN32
static void png_write(const char *path, const u8 *rgba, int w, int h) { (void)path; (void)rgba; (void)w; (void)h; }
#else
static void png_write(const char *path, const u8 *rgba, int w, int h)
{
    FILE *f = fopen(path, "wb"); if (!f) return;
    size_t rl = (size_t)w * 3 + 1; u8 *raw = malloc(rl * h);
    for (int y = 0; y < h; y++) { u8 *r = raw + rl * y; r[0] = 0; const u8 *s = rgba + (size_t)(h - 1 - y) * w * 4;
        for (int x = 0; x < w; x++) { r[1 + 3 * x] = s[4 * x]; r[2 + 3 * x] = s[4 * x + 1]; r[3 + 3 * x] = s[4 * x + 2]; } }
    uLongf zl = compressBound(rl * h); u8 *z = malloc(zl); compress(z, &zl, raw, rl * h);
    static const u8 sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 }; fwrite(sig, 1, 8, f);
    #define CHUNK(t, d, n) do { u8 hd[8]; u32 L = (u32)(n); hd[0] = L >> 24; hd[1] = L >> 16; hd[2] = L >> 8; hd[3] = L; memcpy(hd + 4, t, 4); fwrite(hd, 1, 8, f); \
        if (n) fwrite(d, 1, n, f); u32 c = crc32(0, hd + 4, 4); c = crc32(c, (const u8 *)(d), (uInt)(n)); u8 cc[4] = { c >> 24, c >> 16, c >> 8, c }; fwrite(cc, 1, 4, f); } while (0)
    u8 ih[13] = { w >> 24, w >> 16, w >> 8, w, h >> 24, h >> 16, h >> 8, h, 8, 2, 0, 0, 0 };
    CHUNK("IHDR", ih, 13); CHUNK("IDAT", z, zl); CHUNK("IEND", "", 0);
    fclose(f); free(raw); free(z);
}
#endif
int g_shots;                              /* F9 on Windows: save the next frames as BMPs (shots\) */
static void shot_bmp(int idx)
{
    static u8 buf[640 * 528 * 4]; gxr_read_xfb(buf);
    char p[96]; snprintf(p, sizeof p, "shots/shot_%03d_%07.2f.bmp", idx, cycles / (double)CPU_HZ);
    FILE *f = fopen(p, "wb"); if (!f) return;
    u32 W = 640, H = 528, sz = 54 + W * H * 3;
    u8 hd[54] = { 'B', 'M', (u8)sz, (u8)(sz >> 8), (u8)(sz >> 16), (u8)(sz >> 24), 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
                  (u8)W, (u8)(W >> 8), 0, 0, (u8)H, (u8)(H >> 8), 0, 0, 1, 0, 24, 0 };
    fwrite(hd, 1, 54, f);
    static u8 row[640 * 3];
    for (u32 y = 0; y < H; y++) { for (u32 x = 0; x < W; x++) { const u8 *q = buf + (y * W + x) * 4; row[3 * x] = q[2]; row[3 * x + 1] = q[1]; row[3 * x + 2] = q[0]; } fwrite(row, 1, W * 3, f); }
    fclose(f);
}
static u64 g_last_copy_cycles;
/* a frozen game (nothing drawn for 6 s): print where it is waiting, once, for the log */
static void freeze_report(void)
{
    static int done; if (done || cycles - g_last_copy_cycles < 6 * (u64)CPU_HZ) return; done = 1;
    fprintf(stderr, "FREEZE: nothing drawn for 6 s at %.2f s; pc %08X lr %08X; stack:", cycles / (double)CPU_HZ, cpu.pc, cpu.lr);
    u32 sp = cpu.gpr[1];
    for (int i = 0; i < 24 && sp >= 0x80000000u && sp < 0x81800000u; i++) { u32 next = mem_read32(&cpu, sp); u32 lr = mem_read32(&cpu, next + 4); fprintf(stderr, " %08X", lr); if (next <= sp) break; sp = next; }
    fprintf(stderr, "\nFREEZE: last DVD commands:");
    for (int i = 0; i < 16; i++) { int k = (di_hn + i) & 15; if (!di_hist_t[k]) continue; fprintf(stderr, "\n   %.2f s: %08X %08X %08X -> %08X", di_hist_t[k] / (double)CPU_HZ, di_hist[k][0], di_hist[k][1], di_hist[k][2], di_hist[k][3]); }
    fprintf(stderr, "\nFREEZE: recent pcs:"); for (int i = 0; i < 64; i++) fprintf(stderr, "%s%09llX", i % 8 ? " " : "\n   ", (unsigned long long)pc_hist[(pc_hi + i) & 63]);
    fprintf(stderr, "\n");
}
static void on_frame(int w, int h)
{
    static u64 n; n++;
    g_last_copy_cycles = cycles;
    { extern int menu_widescreen(void); extern int gxr_widescreen; gxr_widescreen = menu_widescreen(); }
    if (g_window) g_frame_ready = 1;      /* shown at the next field, evenly paced */
    { static int lg = -1; if (lg < 0) lg = getenv("MOHF_XFBLOG") != NULL; if (lg) fprintf(stderr, "   VI shows %08X at %.4f\n", vi_xfb_addr(), cycles / (double)CPU_HZ); }
    if (g_shots > 0) { static int idx; if (g_shots == 12) {
#ifdef _WIN32
        CreateDirectoryA("shots", NULL);
#endif
        } shot_bmp(idx++); g_shots--; }
    {   /* MOHF_DUMPAT="t1 t2 ...": -render frame dumps at those times instead (tests) */
        static int init; static double ts[256]; static int nts, its;
        if (!init) { init = 1; const char *e = getenv("MOHF_DUMPAT"); if (e) { const char *q = e; int u; while (nts < 256 && sscanf(q, "%lf%n", &ts[nts], &u) == 1) { nts++; q += u; } } }
        if (nts) { if (its >= nts || cycles < (u64)(ts[its] * CPU_HZ)) return; its++; goto dump; }
    }
    if (cycles < g_dump_from || (n % (u64)g_dump_every)) return;
    dump:
    (void)w; (void)h;
    { extern void menu_draw(void); menu_draw(); gxr_ov_into_frame(); }
    static u8 buf[640 * 528 * 4]; { static int xv = -1; if (xv < 0) xv = getenv("MOHF_DUMPXFB") != NULL; if (xv) gxr_read_xfb(buf); else gxr_read_efb(buf, 640, 528); }
    char p[64]; snprintf(p, sizeof p, "frame_%06.2f.png", cycles / (double)CPU_HZ); png_write(p, buf, 640, 528);
}

/* ---------------- write watch (debugging) ---------------- */
static u32 watch_lo, watch_hi;
static void watch_cb(u32 off, u32 size, void *user)
{
    (void)user;
    if (off + size > watch_lo && off < watch_hi)
        fprintf(stderr, "WATCH write %08X size %u at pc %08X lr %08X (%.4fs)\n", 0x80000000u + off, size, cpu.pc, cpu.lr, cycles / (double)CPU_HZ);
}
static void watch_dma(const char *who, u32 ram_off, u32 n)
{
    if (watch_hi && ram_off + n > watch_lo && ram_off < watch_hi) fprintf(stderr, "WATCH %s DMA %08X+%X\n", who, 0x80000000u + ram_off, n);
}
/* ---------------- run ---------------- */
static volatile int g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

/* an external interrupt or the decrementer is waiting for MSR[EE] (the generated code asks after mtmsr) */
int mohf_irq_pending(void) { int p = (pi_cause & pi_mask) || (dec_armed && (s32)dec_read(&cpu) < 0); if (p) g_slice_break = 1; return p; }
static void interrupts(void)
{
    if (!(cpu.msr & PPC_MSR_EE)) return;
    if (pi_cause & pi_mask) {
        pc_hist[pc_hi++ & 63] = 0x500000000ull | cpu.pc; ppc_take_exception(&cpu, 0, 0x500, cpu.pc, 0); cpu.exception = 0; return; }
    if (dec_armed && (s32)dec_read(&cpu) < 0) { dec_armed = 0; pc_hist[pc_hi++ & 63] = 0x900000000ull | cpu.pc; ppc_take_exception(&cpu, 0, 0x900, cpu.pc, 0); cpu.exception = 0; }
}

#include "savestate.inc"
static u64 ss_saves[16], ss_test_load; static int n_ss_saves, ss_next;

int main(int argc, char **argv)
{
#ifdef _WIN32
    np_env_save();
    {   /* messages: to whatever catches them (the test scripts), else to native.log beside the program when logging is on,
           else nowhere */
        HANDLE h = GetStdHandle(STD_ERROR_HANDLE); DWORD ft = h && h != INVALID_HANDLE_VALUE ? GetFileType(h) : FILE_TYPE_UNKNOWN;
        if (ft != FILE_TYPE_DISK && ft != FILE_TYPE_PIPE) {   /* a console window or nothing: to the file */
            char p[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, p, MAX_PATH);
            while (n && p[n - 1] != '\\') n--; p[n] = 0;
            /* (a second copy of the game, and an online match, have their own: native_2.log, native_match.log) */
            int match = 0, k = 1; for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-net") || !strcmp(argv[i], "-host") || !strcmp(argv[i], "-join")) match = 1;
            char li[MAX_PATH + 16]; snprintf(li, sizeof li, "%slauncher.ini", p); const char *le = getenv("MOHF_LOG");
            g_logging = le && le[0] ? le[0] != '0' : GetPrivateProfileIntA("Launcher", "Logs", 0, li) != 0;
            for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-host") || !strcmp(argv[i], "-join")) g_logging = 1;   /* (the code to give the others is only printed there) */
            if (g_logging) for (; k < 5; k++) { char m[48]; snprintf(m, sizeof m, "MOHFNativeLog%d_%d", match, k); HANDLE h2 = CreateMutexA(NULL, FALSE, m); if (h2 && GetLastError() != ERROR_ALREADY_EXISTS) break; if (h2) CloseHandle(h2); }
            char ln[40]; if (k > 1) snprintf(ln, sizeof ln, "native%s_%d.log", match ? "_match" : "", k); else snprintf(ln, sizeof ln, "native%s.log", match ? "_match" : "");
            strncat(p, ln, MAX_PATH - n - 1);
            if (!g_logging) freopen("NUL", "w", stderr);
            else if (freopen(p, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
        } else g_stderr_caught = 1;
        if (g_logging || (g_stderr_caught && !getenv("MOHF_LOG"))) _putenv("MOHF_LOG=1");    /* for the mod code's own logs */
    }
#endif
    const char *dol = "generated/main.dol", *isop = NULL; double secs = 30;
    for (int i = 1; i < argc; i++) {
        if (np_arg(argc, argv, &i)) ;
        else if (!strcmp(argv[i], "-winpos") && i + 1 < argc) { extern const char *plat_winpos; plat_winpos = argv[++i]; }
        else if (!strcmp(argv[i], "-v")) g_verbose++;
        else if (!strcmp(argv[i], "-press")) g_press = 1;
        else if (!strcmp(argv[i], "-keys") && i + 1 < argc) parse_keys(argv[++i]);
        else if (!strcmp(argv[i], "-render")) g_render = 1;
        else if (!strcmp(argv[i], "-slices")) g_slice_prof = 1;
#ifdef __linux__
        else if (!strcmp(argv[i], "-prof") && i + 1 < argc) prof_start(atof(argv[++i]));
#endif
        else if (!strcmp(argv[i], "-dump") && i + 2 < argc) { g_dump_from = (u64)(atof(argv[i + 1]) * CPU_HZ); g_dump_every = atoi(argv[i + 2]); i += 2;
            g_render_from = g_dump_from > CPU_HZ ? g_dump_from - CPU_HZ : 0; }
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) { secs = atof(argv[++i]); g_t_given = 1; }
        else if (!strcmp(argv[i], "-savestate") && i + 1 < argc) { if (n_ss_saves < 16) ss_saves[n_ss_saves++] = (u64)(atof(argv[i + 1]) * CPU_HZ); i++; }  /* headless tests: states 1, 2, ... */
        else if (!strcmp(argv[i], "-menu") && i + 1 < argc) g_menu_test = (u64)(atof(argv[++i]) * CPU_HZ);
        else if (!strcmp(argv[i], "-loadstate") && i + 1 < argc) ss_test_load = (u64)(atof(argv[++i]) * CPU_HZ);
        else if (!strcmp(argv[i], "-dol") && i + 1 < argc) dol = argv[++i];
        else if (!strcmp(argv[i], "-watch") && i + 2 < argc) { watch_lo = strtoul(argv[i + 1], 0, 16) & 0x01FFFFFFu; watch_hi = watch_lo + strtoul(argv[i + 2], 0, 16); i += 2; }
        else isop = argv[i];
    }
#ifdef _WIN32
    static char exedir[1024];
    if (!isop) { GetModuleFileNameA(NULL, exedir, sizeof exedir); char *sl = strrchr(exedir, '\\'); if (sl) *sl = 0; isop = exedir; }
#endif
    if (!isop) { fprintf(stderr, "usage: host [-v] [-t seconds] [-dol main.dol] <build folder, or extracted game folder with sys/ and files/>\n"); return 2; }
    /* a build folder (game/, module/) instead of the game folder: use its DOL, disc and module */
    static char gdir[1024], dolp[1024], modp[1024];
    {
        char t[1100]; snprintf(t, sizeof t, "%s/game/sys/boot.bin", isop);
        FILE *tf = fopen(t, "rb");
        if (tf) { fclose(tf); snprintf(g_build, sizeof g_build, "%s", isop); snprintf(gdir, sizeof gdir, "%s/game", isop); snprintf(dolp, sizeof dolp, "%s/game/sys/main.dol", isop);
            snprintf(modp, sizeof modp, "%s/module/gGMFE69_recomp.dll", isop); isop = gdir; if (!strcmp(dol, "generated/main.dol")) dol = dolp; }
    }
    disc_open(isop);
    if (getenv("MOHF_MMIOLOG")) mlog = fopen("mmio.log", "w");      /* debugging only: off in normal play */
    signal(SIGINT, on_sig);
#ifdef MOHF_NATIVE_DLL
    {   /* the game module the kit built (the same one ModernGekko runs) */
        if (!getenv("MOHF_MOUSE_DIRECT")) _putenv("MOHF_MOUSE_DIRECT=1");
        if (!getenv("MOHF_NATIVE_SCALE")) _putenv("MOHF_NATIVE_SCALE=3");
        HMODULE m = LoadLibraryA(modp[0] ? modp : "gGMFE69_recomp.dll");
        if (!m) { fprintf(stderr, "cannot load %s\n", modp); return 1; }
        const StaticRecompModuleDesc *(*get)(void) = (const StaticRecompModuleDesc *(*)(void))GetProcAddress(m, "staticrecomp_get_module");
        if (!get) { fprintf(stderr, "not a game module\n"); return 1; }
        mod = get();
    }
#else
#ifdef _WIN32
    {   /* the launcher's settings (launcher.ini, the Dolphin graphics ini for the aspect ratio), as it passes them */
        static char ini[1100], gfx[1100], e[64][160]; int ne = 0;
        snprintf(ini, sizeof ini, "%s\\..\\launcher.ini", isop); snprintf(gfx, sizeof gfx, "%s\\..\\user\\Config\\GFX.ini", isop);
        #define SETENV(fmt, ...) do { snprintf(e[ne], 160, fmt, __VA_ARGS__); _putenv(e[ne]); ne++; } while (0)
        SETENV("MOHF_LAUNCHER_INI=%s", ini); SETENV("MOHF_GFX_INI=%s", gfx);
        /* the HQ music (kit/module-src/mod/mohf_music.c): hqmusic\ beside the build, else the release's runtime\hqmusic */
        if (!getenv("MOHF_HQMUSIC_DIR")) {
            static char hq[1100]; const char *cand[2] = { "%s\\..\\hqmusic", "%s\\..\\..\\..\\runtime\\hqmusic" };   /* isop is the game\\ folder */
            for (int k = 0; k < 2; k++) { char t[1200]; snprintf(hq, sizeof hq, cand[k], isop); snprintf(t, sizeof t, "%s\\index.bin", hq);
                if (GetFileAttributesA(t) != INVALID_FILE_ATTRIBUTES) { static char ev[1200]; snprintf(ev, sizeof ev, "MOHF_HQMUSIC_DIR=%s", hq); _putenv(ev); break; } }
        }
        { extern int g_draw_dist; int dd = GetPrivateProfileIntA("Launcher", "DrawDistance", 200, ini); g_draw_dist = dd >= 100 && dd <= 400 ? dd : 200; }
        SETENV("MOHF_AUTOSAVE=%d", GetPrivateProfileIntA("Launcher", "AutoSave", 1, ini) ? 1 : 0);
        if (!getenv("MOHF_NATIVE_SCALE")) { int sc = GetPrivateProfileIntA("Launcher", "NativeScale", 3, ini); SETENV("MOHF_NATIVE_SCALE=%d", sc >= 1 && sc <= 6 ? sc : 3); }
        SETENV("MOHF_MOUSE_DIRECT=%d", GetPrivateProfileIntA("Launcher", "DirectMouse", 1, ini) ? 1 : 0);
        SETENV("MOHF_MOUSE_SENS=%.2f", GetPrivateProfileIntA("Launcher", "DirectSens", 4, ini) * 0.05);
        SETENV("MOHF_MOUSE_ZOOM=%.2f", GetPrivateProfileIntA("Launcher", "ZoomSens", 50, ini) / 100.0);
        if (GetPrivateProfileIntA("Launcher", "InvertX", 0, ini)) SETENV("%s", "MOHF_MOUSE_INVERT_X=1");
        if (GetPrivateProfileIntA("Launcher", "InvertY", 0, ini)) SETENV("%s", "MOHF_MOUSE_INVERT_Y=1");
        SETENV("MOHF_SKIP_INTRO=%d", GetPrivateProfileIntA("Launcher", "SkipIntro", 1, ini) ? 1 : 0);
        SETENV("MOHF_CROSSHAIR=%d", GetPrivateProfileIntA("Launcher", "Crosshair", 0, ini) ? 1 : 0);
        SETENV("MOHF_WHEEL_ZOOM=%d", GetPrivateProfileIntA("Launcher", "WheelZoom", 1, ini) ? 1 : 0);
        SETENV("MOHF_FRAMEPACE=%d", GetPrivateProfileIntA("Launcher", "FramePace", 1, ini) ? 1 : 0);
        /* uncapped frame rate in missions (kit/module-src/mod/mohf_frame.c, run on the game's own clock here: host_uncap_*) */
        /* Frame Limit (F1, the launcher): FrameLimit= 30, 60, 120, 144, 240 or 0 (unlimited). Every choice runs missions on
           the uncapped path (with its CPU headroom), so 60 stays 60 in the scenes the console itself ran at 30. Older
           ini files: Uncapped=1 (+ MaxFps=) becomes the screen's rate, Uncapped=0 becomes 60. */
        {
            int fl = GetPrivateProfileIntA("Launcher", "FrameLimit", -1, ini);
            if (fl < 0) {
                if (GetPrivateProfileIntA("Launcher", "Uncapped", 0, ini)) {
                    int mf = GetPrivateProfileIntA("Launcher", "MaxFps", 0, ini), hz = mf > 0 ? mf : plat_refresh_hz();
                    fl = hz >= 240 ? 240 : hz >= 144 ? 144 : hz >= 120 ? 120 : 60;
                } else fl = 60;
            }
            if (!getenv("MOHF_UNCAP")) SETENV("%s", "MOHF_UNCAP=1");
            if (!getenv("MOHF_MAX_FPS")) SETENV("MOHF_MAX_FPS=%d", fl > 0 ? fl : -1);
        }
        if (!getenv("MOHF_VSYNC")) SETENV("MOHF_VSYNC=%d", GetPrivateProfileIntA("Launcher", "NativeVSync", 0, ini));   /* (not "VSync": the old Dolphin launcher's key, on by default) */
        if (!getenv("MOHF_UNCAP_OC")) SETENV("MOHF_UNCAP_OC=%d", GetPrivateProfileIntA("Launcher", "UncapOverclock", 1, ini) ? 3 : 1);
        SETENV("MOHF_FOV=%.2f", GetPrivateProfileIntA("Launcher", "Fov", 100, ini) / 100.0);
        { extern int g_volume; g_volume = GetPrivateProfileIntA("Launcher", "Volume", 70, ini); if (g_volume < 0 || g_volume > 100) g_volume = 70; g_ini_path = ini; }
        if (GetPrivateProfileIntA("Settings", "AspectRatio", 1, gfx) != 0) SETENV("%s", "MOHF_WIDESCREEN=1");
        if (!getenv("MOHF_NATIVE_SCALE")) SETENV("%s", "MOHF_NATIVE_SCALE=3");
        #undef SETENV
    }
#endif
    mod = staticrecomp_get_module();
#endif
    np_init(); netsim_init();
    /* uncapped frame rate: the kit's code steps and caps frames by the game's own clock here (host_uncap_wait) */
#ifdef _WIN32
    _putenv("MOHF_UNCAP_EMU=1");
#else
    setenv("MOHF_UNCAP_EMU", "1", 1);
#endif
    { const char *e = getenv("MOHF_UNCAP_OC"); g_oc = e ? atoi(e) : 1; if (g_oc < 1) g_oc = 1; if (g_oc > 4) g_oc = 4; }
    /* Real clock (window mode): the game's time is the PC's time. After every slice the clock is moved up to the PC's
       clock when it is behind, so the display, sound and timers run on real time and a busy stretch (a heavy frame, a
       slow PC) doesn't slow the game down; idle time is still slept away at the next event. Headless test runs keep the instruction
       count (repeatable). MOHF_REALCLOCK=0: the instruction count in window mode too. */
    { const char *e = getenv("MOHF_REALCLOCK"); g_realclock = !(e && e[0] == '0'); }
    { const char *e = getenv("MOHF_RCSTEP"); g_rc_step = !(e && e[0] == '0'); }
    { const char *e = getenv("MOHF_RCRATIO"); if (e && e[0]) g_rc_ratio = atoi(e); }
    /* (Charging code 1/16 everywhere let the game's CPU outrun its disc and sound hardware 16 to 1: the sound code then
       read banks that weren't in place yet and spun on them for seconds, freezing the game every half minute or so.
       The CPU keeps the console's speed outside uncapped mission frames.) */
    if (!cpu_init(&cpu)) return 1;
    aram = calloc(1, ARAM_SIZE);
    cpu.external_read = mmio_read; cpu.external_write = mmio_write;
    cpu.instruction_fallback = host_instruction_fallback;
    cpu.spr_read = spr_read_cb; cpu.spr_write = spr_write_cb; cpu.cache_control = cache_control;
    /* lazy FP on (the default): an FPU instruction with MSR[FP] off raises FP unavailable, and the GameCube OS
     * saves the last owner's FP registers and loads the current thread's then. Off, FP registers leaked between
     * threads and interrupt handlers (random NaNs in game physics: the MG turret freeze, collision crashes). */
    if (getenv("MOHF_GXTIME")) gx_timing = 1;
    ppc_lazy_fp_set_enabled(getenv("MOHF_LAZYFP") == NULL || getenv("MOHF_LAZYFP")[0] != '0');
#ifdef _WIN32
    g_window = 1; gx_timing = 1; g_render = 1; g_dump_every = 1 << 30; g_dump_from = ~0ull;
#else
    if (getenv("MOHF_WINDOW")) { g_window = 1; gx_timing = 1; g_render = 1; }   /* Linux tests of window-mode timing (Xvfb) */
#endif
    if (g_render) {
        void *(*gp)(const char *) = plat_init(1280, 960, !g_window);
        { const char *v = getenv("MOHF_VSYNC"); plat_vsync_want = v ? atoi(v) : 0; if (g_netsim) { extern int plat_refresh_hz(void); int hz = plat_refresh_hz(); plat_vsync_want = ns_vsync == 1 && (!g_net || hz >= g_ns.fps); }   /* (online, waiting for a slower screen would hold everyone back) */ if (plat_vsync_want < 0 || plat_vsync_want > 2) plat_vsync_want = 0; }
        if (!gp || !gxr_init(gp, cpu.ram, cpu.ram_size)) { fprintf(stderr, "no renderer\n"); return 1; }
        g_gxr_on = 1; gxr_on_frame = on_frame;
        /* GL on its own thread (MOHF_GLTHREAD=0 turns it off) */
        { extern int glq_start(void); const char *e = getenv("MOHF_GLTHREAD"); if (!(e && e[0] == '0') && !glq_start()) fprintf(stderr, "GL thread: not started\n"); }
    }
    { void ax_init(u8 *, u32); ax_init(aram, ARAM_SIZE); }
    if (!np_card_load()) sram_load(g_build);
    { const char *e = getenv("MOHF_CARD"); if (!g_net && !(e && e[0] == '0')) mc_load(g_build); }
    load_dol(dol);
    boot();
    if (watch_hi) { extern void ppc_set_mem_write_journal(PPCMemWriteJournal, void *); ppc_set_mem_write_journal(watch_cb, NULL); }
    di_cvr = 0;                                      /* lid closed */
    dsp_csr = 0;
    schedule(CPU_HZ / 1000, vi_retrace, 0);
    fprintf(stderr, "entry %08X, %u code ranges, running %.0f emulated seconds\n", cpu.pc, mod->num_code_ranges, secs);
    u64 limit = (u64)(secs * CPU_HZ), native = 0, interp = 0, next_sample = 0, next_beat = CPU_HZ;
    static u32 samples[65536]; u32 n_samples = 0;
    clock_t t0 = clock();
    g_rt_start = g_window ? plat_time() : 0;
    if (g_window && !g_t_given) limit = ~0ull;     /* a window runs until closed, unless -t was given (tests) */
    while (cycles < limit && !g_stop && !g_quit) {
        run_events();
        if (mc_dirty && cycles - mc_last_write > CPU_HZ / 2) mc_export();
        if (ss_next < n_ss_saves && cycles >= ss_saves[ss_next]) { g_state_slot = ss_next + 1; ss_next++; g_state_req = 1; }
        if (ss_test_load && cycles >= ss_test_load) { ss_test_load = 0; g_state_req = 2; }
        if (g_state_req && g_netsim) g_state_req = 0;    /* the players must stay together */
        if (g_state_req) state_requests();
        if (g_menu_test && cycles >= g_menu_test) { extern void menu_open_now(void); g_menu_test = 0; menu_open_now(); }
        {   /* MOHF_RAMDUMP="t1 t2 ...": main RAM to ram_<t>.bin at those times (debugging: finding game variables) */
            static const char *rd = (const char *)1; static double rdt[16]; static int rdn, rdi;
            if (rd == (const char *)1) { rd = getenv("MOHF_RAMDUMP"); if (rd) { char *e; const char *q = rd; while (rdn < 16) { double v = strtod(q, &e); if (e == q) break; rdt[rdn++] = v; q = e; } } }
            if (rdi < rdn && cycles >= (u64)(rdt[rdi] * CPU_HZ)) { char p[64]; snprintf(p, sizeof p, "ram_%.2f.bin", rdt[rdi]); FILE *f = fopen(p, "wb"); if (f) { fwrite(cpu.ram, 1, cpu.ram_size, f); fclose(f); } rdi++; }
        }
        {   /* MOHF_POKE="t addr val ...": write a word of main RAM at those times (debugging: testing game variables) */
            static const char *pk = (const char *)1; static double pt[16]; static unsigned pa[16], pv[16]; static int pn, pi2;
            if (pk == (const char *)1) { pk = getenv("MOHF_POKE"); if (pk) { const char *q = pk; int u; while (pn < 16 && sscanf(q, "%lf %x %x%n", &pt[pn], &pa[pn], &pv[pn], &u) == 3) { pn++; q += u; } } }
            if (pi2 < pn && cycles >= (u64)(pt[pi2] * CPU_HZ)) { mem_write32(&cpu, pa[pi2], pv[pi2]); pi2++; }
        }
        interrupts();
        cpu.exception = 0;
        u32 pc = cpu.pc;
        pc_hist[pc_hi++ & 63] = pc;
        if (cycles >= next_sample) { next_sample = cycles + CPU_HZ / 2000; samples[n_samples++ % 65536] = pc; }
        gxr_skip = cycles < g_render_from;
        if (cycles >= next_beat) { next_beat = cycles - cycles % CPU_HZ + CPU_HZ; if (getenv("MOHF_PLAYLOG")) fprintf(stderr, "gameplay %d ", host_in_gameplay()); fprintf(stderr, "[%5.1fs] pc %08X lr %08X r3 %08X r4 %08X r27 %08X r29 %08X r31 %08X r2 %08X r13 %08X f30 %g f31 %g ", cycles / (double)CPU_HZ, pc, cpu.lr, cpu.gpr[3], cpu.gpr[4], cpu.gpr[27], cpu.gpr[29], cpu.gpr[31], cpu.gpr[2], cpu.gpr[13], cpu.fpr[30], cpu.fpr[31]); gx_report(stderr); }
        /* run the game until the next hardware event is due (at most 40 us): the generated code counts its
         * cycles down from this budget and returns once it is spent */
        s64 budget = (s64)(next_event_time() - cycles);
        if (budget > 20000) budget = 20000; if (budget < 200) budget = 200;
        uncap_oc_update(); if (g_oc_on) budget *= g_oc;      /* the faster CPU gets as many more cycles before the event */
        cpu.downcount = budget;
        g_slice_break = 0;
        if ((cpu.msr & PPC_MSR_IR) && mod->dispatch(&cpu, pc)) {
            /* the generated code returns to us on every call or return that leaves its chunk, so keep
             * dispatching here until the budget is spent, rather than going round the whole loop each time.
             * Anything that may need the outer loop (an MMIO write, a new event, an MSR change, an exception)
             * ends the slice. */
            u32 msr0 = cpu.msr; s64 last = budget;
            for (;;) {
                native++;
                if (g_slice_prof) { u32 h = (cpu.pc >> 2) & 4095; sp_pc[h] = cpu.pc; sp_n[h]++; sp_used[h] += (u64)(last - cpu.downcount); sp_start[h] = pc; }
                s64 used = last - cpu.downcount; if (used < 1) used = 1;
                advance((u64)used); last = cpu.downcount;
                /* the real clock: catch up with the PC's. Reading the PC's clock (QueryPerformanceCounter) on every
                   dispatch - a few million times a second - cost several percent of the game thread, so look at most once
                   every 10 us of game time */
                /* The catch-up stops at the next hardware event, so every event still happens at its own time, with the
                   game running in between; the rest is caught up at the next look. It used to jump past events: the
                   event then ran late, and the audio DMA (which starts its next block from when it ran) lost that time
                   on every catch-up. In missions that was a large share of the sound (the queue to the sound card ran
                   dry many times a second: the "fried" crackle). It also waits while the game has interrupts off (in an
                   interrupt handler, such as the sound one setting up the next audio block). MOHF_RCSTEP=0: the old jump. */
                if (g_realclock && g_window && cycles >= g_turbo_until && cycles - g_rc_last >= CPU_HZ / 100000 && (!g_rc_step || (cpu.msr & 0x8000))) {
                    u64 ran = cycles - g_rc_last;           /* the game's own cycles since the last look */
                    g_rc_last = cycles;
                    double now = plat_time() - g_rt_start;
                    u64 rc = now > 0 ? (u64)(now * CPU_HZ) : 0;
                    if (rc > cycles) {
                        u64 d = rc - cycles;
                        if (d > CPU_HZ / 4) { g_rt_start += (double)(d - CPU_HZ / 100) / CPU_HZ; d = CPU_HZ / 100; }   /* a stall (loading): go on from here */
                        if (g_rc_step) { u64 ne = next_hw_event(); if (ne <= cycles) break; if (d > ne - cycles) d = ne - cycles; }
                        /* When the PC is behind (busy frames), time used to jump ahead without the game running: the game's
                           sound thread, which mixes the music and most sounds itself, then missed its 5 ms deadline and
                           whole blocks of the mix came out silent or repeated (a 100 Hz crackle in missions; AX replays the
                           last buffer when the frame's work isn't done). So the game's time may pass at most one cycle per
                           instruction the game has run (MOHF_RCRATIO cycles per instruction, default 1; the GameCube's CPU does
                           about that). Time spent idle counts as run, so an idle game still follows the PC's clock; a busy
                           game that the PC can't run fast enough slows a little instead (the uncapped 60 Hz fallback in
                           vi_field may step in). MOHF_RCRATIO=0: no limit (the old behaviour). */
                        if (g_rc_ratio) { u64 instr = ran * (u64)(g_oc_on ? g_oc : 1), lim = instr * (u64)g_rc_ratio > ran ? instr * (u64)g_rc_ratio - ran : 0; if (d > lim) d = lim; }
                        int on = g_oc_on; g_oc_on = 0; advance(d); g_oc_on = on; g_rc_last += d;   /* (the jump isn't the game's own running) */
                        if (next_event_time() <= cycles) break;     /* something came due: back to the event loop */
                    }
                }
                if (cpu.downcount <= 0 || g_slice_break || cpu.msr != msr0 || cpu.exception) break;
                pc = cpu.pc;
                if (!mod->dispatch(&cpu, pc)) break;
            }
            pc_hist[pc_hi++ & 63] = 0x100000000ull | cpu.pc;      /* where the slice ended */
        } else {
            static int il = -1; if (il < 0) il = getenv("MOHF_INTERPLOG") != NULL;
            if (il) { static u32 ipc[4096], icnt[4096], imsr[4096]; static u64 tot; u32 h = (pc >> 2) & 4095; ipc[h] = pc; icnt[h]++; imsr[h] = cpu.msr;
                      if (++tot % 3000 == 0) { fprintf(stderr, "interp top:"); for (int k = 0; k < 12; k++) { u32 b = 0; for (u32 j = 1; j < 4096; j++) if (icnt[j] > icnt[b]) b = j; if (!icnt[b]) break; fprintf(stderr, " %08X x%u msr %X;", ipc[b], icnt[b], imsr[b]); icnt[b] = 0; } fprintf(stderr, "\n"); } }
            int n = interp_run(&cpu, 200, mod); interp += n; advance((u64)n * 2);
        }
    }
    if (mc_dirty) mc_export();                       /* a save still waiting to be written */
    if (getenv("MOHF_ENDLOG")) { fprintf(stderr, "events:"); for (int i = 0; i < 64; i++) if (evs[i].used) fprintf(stderr, " [%d %p %.4f]", i, (void *)evs[i].fn, evs[i].when / (double)CPU_HZ); fprintf(stderr, "\nnow %.4f msr %08X pi %08X/%08X cp1 %04X\n", cycles / (double)CPU_HZ, cpu.msr, pi_cause, pi_mask, cp_regs[1]); }
    if (getenv("MOHF_ENDLOG")) { u32 sp = cpu.gpr[1]; fprintf(stderr, "stack:"); for (int i = 0; i < 24 && sp >= 0x80000000u && sp < 0x81800000u; i++) { u32 nx = mem_read32(&cpu, sp); fprintf(stderr, " %08X", mem_read32(&cpu, nx + 4)); if (nx <= sp) break; sp = nx; } fprintf(stderr, "\n"); }
    if (getenv("MOHF_ENDLOG")) fprintf(stderr, "end: msr %08X pi_cause %08X pi_mask %08X exi0 %08X srr0 %08X os mask C4 %08X C8 %08X\n", cpu.msr, pi_cause, pi_mask, exi_csr[0], cpu.srr0, mem_read32(&cpu, 0x800000C4u), mem_read32(&cpu, 0x800000C8u));
    slice_report();
#ifdef __linux__
    prof_dump();
#endif
    double host = (double)(clock() - t0) / CLOCKS_PER_SEC;
    fprintf(stderr, "stopped at %.2f emulated s (%.2f host s), pc=%08X lr=%08X, %llu native slices, %llu interpreted, vi frames %llu, gx: ",
            cycles / (double)CPU_HZ, host, cpu.pc, cpu.lr, (unsigned long long)native, (unsigned long long)interp, (unsigned long long)vi_frame);
    gx_report(stderr);
    { extern double gx_t_parse; extern double gxt_busy(void); if (getenv("MOHF_GXTIME")) fprintf(stderr, "gx: game thread %.3f s, gx thread %.3f s\n", gx_t_parse, gxt_busy()); }
    if (g_render) { extern void gxt_sync(void); gxt_sync(); char st[256]; gxr_stats(st, sizeof st); fprintf(stderr, "%s\n", st); }
    { extern u64 host_counts[16]; fprintf(stderr, "counts:"); for (int i = 0; i < 8; i++) fprintf(stderr, " %llu", (unsigned long long)host_counts[i]); fprintf(stderr, "\n"); }
    if (mlog) fclose(mlog);
    FILE *sf = getenv("MOHF_SAMPLES") ? fopen("samples.txt", "w") : NULL;
    if (sf) { for (u32 i = 0; i < n_samples && i < 65536; i++) fprintf(sf, "%08X\n", samples[i]); fclose(sf); }
    return np_exit();
}

/* ---------------- hooks from native/inject_native.txt ---------------- */
/* text the game draws: printed once each time it changes */
/* The memory card "please wait" screens (checking the card at boot, auto-loading, saving, formatting) are shown
 * for a fixed time; the card itself is instant here. While one of them is drawn the game runs unthrottled and the
 * message is hidden, so they pass in a fraction of a second. */
static int is_card_wait_text(const char *s)
{
    static const char *const w[] = { "Checking for Memory Card", "Auto-loading, do not touch", "Saving ", "Formatting Memory Card",
                                     "Formatting the Memory Card", "Please do not touch", "Card or POWER Button", "Memory Card or POWER" };
    for (unsigned i = 0; i < sizeof w / sizeof w[0]; i++) if (!strncmp(s, w[i], strlen(w[i]))) return 1;
    return 0;
}
/* the culling frustum (see inject_native.txt): camera +36 near, +40 far, +44 / +48 horizontal / vertical half-angle tangents */
int host_animst_on(void) { static int on = -1; if (on < 0) on = getenv("MOHF_ANIMSTLOG") != NULL; return on; }
void host_animst_log(u32 obj, u32 st, double f, const u32 *lr)   /* MOHF_ANIMSTLOG=1 (inject_native.txt 800676D8): callers lr[0..5] */
{
    fprintf(stderr, "ANIMST %.3f obj %08X state %u blend %g from %08X %08X %08X %08X %08X %08X\n", cycles / (double)CPU_HZ, obj, st & 0xFFFF, f,
            lr[0], lr[1], lr[2], lr[3], lr[4], lr[5]);
    if (getenv("MOHF_ANIMSTPOS")) { u32 m = obj - 48 + 9024; float v[16]; for (int i = 0; i < 16; i++) { u32 u = mem_read32(&cpu, m + 4 * i); memcpy(&v[i], &u, 4); }
        fprintf(stderr, "  POS"); for (int i = 0; i < 16; i++) fprintf(stderr, " %.1f", v[i]); fprintf(stderr, "\n"); }
}
double host_anim_slow(u32 st, u32 obj, u32 ch)      /* test only: MOHF_ANIMSLOW="factor lo hi" slows animation states lo..hi */
{
    { static int w = -1; static u32 wo; if (w < 0) { const char *e = getenv("MOHF_WLOG"); w = e != NULL; if (e) wo = strtoul(e, 0, 16); }
      static u64 last; if (w && obj == wo && cycles != last) { last = cycles; fprintf(stderr, "WL %.3f", cycles / (double)CPU_HZ);
          for (int k = 0; k < 4; k++) { u32 sl = obj + 2192 + 104 * k; u32 u = mem_read32(&cpu, sl + 80); float f; memcpy(&f, &u, 4);
              fprintf(stderr, " [%u %.2f]", mem_read16(&cpu, sl + 4), f); } fprintf(stderr, "\n"); } }
    if (host_animst_on()) { static u32 seen[512]; static int ns; u32 k = (obj << 16) ^ st; int i; for (i = 0; i < ns && seen[i] != k; i++) ;
        if (i == ns && ns < 512) { seen[ns++] = k; fprintf(stderr, "CHAN %.3f obj %08X state %u\n", cycles / (double)CPU_HZ, obj, st); } }
    static int init; static double f = 1.0; static unsigned lo = 1, hi = 0;
    if (!init) { init = 1; const char *e = getenv("MOHF_ANIMSLOW"); if (e) sscanf(e, "%lf %u %u", &f, &lo, &hi); }
    return (st >= lo && st <= hi) ? f : 1.0;
}
u32 host_anim_sub(u32 st)                            /* test only: MOHF_ANIMSUB="from to" */
{
    static int init; static unsigned a, b;
    if (!init) { init = 1; const char *e = getenv("MOHF_ANIMSUB"); if (e) sscanf(e, "%u %u", &a, &b); }
    return (a && (st & 0xFFFF) == a) ? ((st & 0xFFFF0000u) | b) : st;
}
/* Slower crouch / stand (inject_native.txt 800676D8, 8006783C, 80067A98). Enemy kneeling states (SoldierA scripts:
   kneel fire, kneel reload, ...) and standing ones are switched by a 10-tick weight blend, so a soldier popped up or
   down in a sixth of a second. A switch between the two groups blends over MOHF_CROUCHBLEND seconds instead. */
static int anim_kneel(u32 st) { st &= 0xFFFF; return (st >= 14008 && st <= 14017) || st == 14029 || st == 14030; }
static int g_anim_blend = 10;
static u32 g_anim_fade_obj[256], g_anim_fade_st[256]; static u64 g_anim_fade_until[256];
void host_anim_begin(u32 obj, u32 st)
{
    static int ticks = -1;
    if (ticks < 0) { const char *e = getenv("MOHF_CROUCHBLEND"); double sec = e ? atof(e) : 0.0;   /* off by default until the pose follows the blend */ ticks = sec > 0 ? (int)(sec * 60.0 + 0.5) : 0; }
    static u32 o[256], s[256]; static u64 until[256];   /* per character (small open hash): last state started, end of a slow blend */
    static u32 *fs = g_anim_fade_st; static u64 *fu = g_anim_fade_until; static u32 *fo = g_anim_fade_obj;
    u32 h = (obj >> 4) & 255, prev = 0, cur = st & 0xFFFF; int i;
    for (i = 0; i < 256; i++, h = (h + 1) & 255) if (o[h] == obj || !o[h]) break;
    if (i == 256) { g_anim_blend = 10; return; }
    if (o[h] == obj) prev = s[h]; else until[h] = 0;
    o[h] = obj; s[h] = cur;
    g_anim_blend = 10;
    if (ticks > 10 && prev && cur != prev && prev >= 14000 && prev < 14100 && cur >= 14000 && cur < 14100 && anim_kneel(prev) != anim_kneel(cur)) {
        g_anim_blend = ticks; until[h] = cycles + (u64)ticks * (CPU_HZ / 60);
        fo[h] = obj; fs[h] = prev; fu[h] = until[h];
    } else if (until[h] > cycles) {                     /* a new state while still crouching or standing up: keep the slow pace */
        int left = (int)((until[h] - cycles) / (CPU_HZ / 60));
        if (left > 10) g_anim_blend = left;
    }
    if (host_animst_on() && g_anim_blend != 10) fprintf(stderr, "CROUCHBLEND %.3f obj %08X %u -> %u over %d ticks\n", cycles / (double)CPU_HZ, obj, prev, cur, g_anim_blend);
}
int host_anim_blend(void) { return g_anim_blend; }
static int anim_crouch_ticks(void) { static int t = -1; if (t < 0) { const char *e = getenv("MOHF_CROUCHBLEND"); double sec = e ? atof(e) : 0.0; t = sec > 0 ? (int)(sec * 60.0 + 0.5) : 0; } return t; }
/* _AnimTranDoTransition (inject_native.txt 80068B14 ...): a defined transition between a kneeling and a standing state
   fades over the database's frame count (a few ticks); stretch it like host_anim_begin does. info = CAnimated+2192. */
u32 host_tran_blend(u32 info, u32 to, u32 frames)
{
    int t = anim_crouch_ticks(); to &= 0xFFFF;
    if (t <= (int)frames || to < 14000 || to >= 14100) return frames;
    for (int k = 0; k < 4; k++) { u32 sl = info + 104 * k; u32 st = mem_read16(&cpu, sl + 4), fl = mem_read16(&cpu, sl + 6);
        if (fl && st != to && st >= 14000 && st < 14100 && anim_kneel(st) != anim_kneel(to)) {
            if (host_animst_on()) fprintf(stderr, "TRANBLEND %.3f %u -> %u frames %u -> %d\n", cycles / (double)CPU_HZ, st, to, frames, t);
            return (u32)t; } }
    return frames;
}
/* AnimChanProcess 80061BAC: an animation that ends while its state is still fading out slowly (the kneel the soldier
   is standing up from) would stop at once and the pose would snap. Keep it on its last frame until the fade is done. */
int host_anim_keep(u32 obj, u32 st)
{
    u32 h = (obj >> 4) & 255;
    for (int i = 0; i < 256 && g_anim_fade_obj[h]; i++, h = (h + 1) & 255)
        if (g_anim_fade_obj[h] == obj) return g_anim_fade_st[h] == (st & 0xFFFF) && g_anim_fade_until[h] > cycles;
    return 0;
}
int host_wgt_fix(void) { static int on = -1; if (on < 0) { const char *e = getenv("MOHF_WGTFIX"); on = e && e[0] == '1'; } return on; }   /* off: broke the player's weapon (no more shooting), 2026-12-12 */
int host_region_on(void) { static int m = -1; if (m < 0) { const char *e = getenv("MOHF_RAINNATIVE"); m = e && e[0] ? atoi(e) : 1; } return m; }
/* MOHF_RAINNATIVE=2: check the native loop against the original, in place. Inject 8007E7B4 runs the native loop with
   the gather pipe hashed (not sent to the GPU), saves the result, puts RAM and the CPU back and lets the original loop
   run; inject 8007E7BC compares RAM, registers, cycles charged and the pipe's bytes. */
static u8 *rc_ram0, *rc_ram1; static CPUState rc_ctx0, rc_ctx1; static u8 rc_wgp[64]; static int rc_wgpn, rc_pending;
static u32 rc_wp; static s64 rc_dc; static u64 rc_hash1; static long rc_n, rc_ok, rc_bad, rc_skip;
#define RC_BIG ((s64)1 << 40)
static u64 rc_tail_hash(void) { u64 h = fifo_cap_hash; for (int i = 0; i < wgp_n; i++) h = (h ^ wgp[i]) * 1099511628211ull; return (h ^ (u64)wgp_n) * 1099511628211ull; }
static void rc_report(void) { fprintf(stderr, "RAINCHECK %ld checked: %ld same, %ld differ, %ld skipped\n", rc_n, rc_ok, rc_bad, rc_skip); }
int host_region_check(CPUState *ctx, int (*fn)(CPUState *, u8 *const, const u32, int *))
{
    if (rc_pending) return 1;
    static int every = 0; static long calls;
    if (!every) { const char *e = getenv("MOHF_RAINCHECK_N"); every = e && atoi(e) > 0 ? atoi(e) : 16; }
    if (calls++ % every) return 0;   /* the rest run natively */
    u32 sz = ctx->ram_size;
    if (!rc_ram0) { rc_ram0 = malloc(sz); rc_ram1 = malloc(sz); atexit(rc_report); }
    memcpy(rc_ram0, ctx->ram, sz); rc_ctx0 = *ctx; memcpy(rc_wgp, wgp, sizeof wgp); rc_wgpn = wgp_n; rc_wp = pi_fifo_wp;
    rc_dc = ctx->downcount; ctx->downcount = RC_BIG;
    fifo_capture = 1; fifo_cap_hash = 1469598103934665603ull;
    int fp = 1, r = fn(ctx, ctx->ram, sz, &fp);
    if (r == 0) { rc_hash1 = rc_tail_hash(); memcpy(rc_ram1, ctx->ram, sz); rc_ctx1 = *ctx; }
    memcpy(ctx->ram, rc_ram0, sz); *ctx = rc_ctx0; memcpy(wgp, rc_wgp, sizeof wgp); wgp_n = rc_wgpn; pi_fifo_wp = rc_wp;
    if (r != 0) { fifo_capture = 0; rc_skip++; return 1; }
    rc_n++; rc_pending = 1; fifo_capture = 2; fifo_cap_hash = 1469598103934665603ull; ctx->downcount = RC_BIG;
    return 1;
}
void host_region_check_end(CPUState *ctx)
{
    if (!rc_pending) return;
    rc_pending = 0; fifo_capture = 0;
    u64 h = rc_tail_hash(); s64 used = RC_BIG - ctx->downcount, used1 = RC_BIG - rc_ctx1.downcount;
    ctx->downcount = rc_dc - used;
    int bad = 0;
    if (h != rc_hash1) { bad |= 1; }
    if (used != used1 + 9) bad |= 2;   /* the original's count includes 8007E7BC's own charge (9), the native run stops before it */
    if (memcmp(ctx->gpr, rc_ctx1.gpr, sizeof ctx->gpr) || memcmp(ctx->fpr, rc_ctx1.fpr, sizeof ctx->fpr) || memcmp(ctx->ps1, rc_ctx1.ps1, sizeof ctx->ps1)
        || ctx->cr != rc_ctx1.cr || ctx->xer != rc_ctx1.xer || ctx->lr != rc_ctx1.lr || ctx->ctr != rc_ctx1.ctr || ctx->fpscr != rc_ctx1.fpscr) bad |= 4;
    u32 diff_at = 0;
    if (memcmp(ctx->ram, rc_ram1, ctx->ram_size)) { bad |= 8; for (u32 i = 0; i < ctx->ram_size; i++) if (ctx->ram[i] != rc_ram1[i]) { diff_at = 0x80000000u + i; break; } }
    if ((rc_n & 63) == 0) rc_report();
    if (!bad) { rc_ok++; return; }
    if (rc_bad++ < 20) {
        fprintf(stderr, "RAINCHECK differ #%ld: flags %d cycles %lld/%lld ram@%08X\n", rc_n, bad, (long long)used, (long long)used1, diff_at);
        for (int i = 0; i < 32; i++) if (ctx->gpr[i] != rc_ctx1.gpr[i]) fprintf(stderr, "  r%d %08X native %08X\n", i, ctx->gpr[i], rc_ctx1.gpr[i]);
        for (int i = 0; i < 32; i++) if (memcmp(&ctx->fpr[i], &rc_ctx1.fpr[i], 8) || memcmp(&ctx->ps1[i], &rc_ctx1.ps1[i], 8)) fprintf(stderr, "  f%d %g/%g native %g/%g\n", i, ctx->fpr[i], ctx->ps1[i], rc_ctx1.fpr[i], rc_ctx1.ps1[i]);
        if (ctx->cr != rc_ctx1.cr) fprintf(stderr, "  cr %08X native %08X\n", ctx->cr, rc_ctx1.cr);
    }
}   /* region_native.py loops (inject 8007E7B4) */
int host_morph_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("MOHF_HATFIX"); m = !(e && e[0] == '0'); } return m; }   /* inject 80065534 */
/* inject 80065534: CAnimMorph::Draw blends the facial morphs (DMMorphBlendDisplayLists, r30+2624) when f1 > f0 (the head
   big on screen); with the hat fix, always. Split screen draws every head once per view in the same frame: a blend with the
   same weights into the same frame's buffer (the morph cache's slot for this object, its half picked by the frame parity at
   0x8031429C+8) would write the same bytes again, so it is skipped (MOHF_MORPHCACHE=0: blend every time). */
int host_morph_blend(u32 am, double f1, double f0)
{
    int want = host_morph_mode() || f1 > f0;
    static int on = -1; if (on < 0) { const char *e = getenv("MOHF_MORPHCACHE"); on = !(e && e[0] == '0'); }
    extern int host_mp_match(void);
    if (!want || !on || !host_mp_match()) return want;     /* (single player draws each head once a frame) */
    u32 obj = am + 2624, wt = mem_read32(&cpu, obj + 600), T = 0x8031429Cu;
    if (!wt || !mem_read32(&cpu, obj + 344)) return 1;
    u32 n = mem_read32(&cpu, wt + 256); if (n > 65) return 1;
    u32 par = mem_read32(&cpu, T + 8), mesh = mem_read32(&cpu, obj + 12), cnt = mem_read32(&cpu, T), ent = mem_read32(&cpu, T + 12);
    static struct { u32 obj, par, n, mesh, w[64]; } mc[32]; static int next;
    int k = -1; for (int i = 0; i < 32; i++) if (mc[i].obj == obj) { k = i; break; }
    u32 w[64]; for (u32 i = 0; i + 1 < n; i++) w[i] = mem_read32(&cpu, wt + 4 * i);
    int own = 0; if (cnt <= 256) for (u32 i = 0; i < cnt; i++) if (mem_read32(&cpu, ent + 40 * i) == obj) { own = 1; break; }
    static int lg = -1; static u64 st[5]; if (lg < 0) lg = getenv("MOHF_MORPHLOG") != NULL;
    if (lg) { st[k < 0 ? 0 : !own ? 1 : mc[k].par != par ? 2 : memcmp(mc[k].w, w, 4 * (n ? n - 1 : 0)) ? 3 : 4]++;
              if ((st[0] + st[1] + st[2] + st[3] + st[4]) % 2000 == 0) fprintf(stderr, "MORPH new %llu evicted %llu parity %llu weights %llu skip %llu\n", (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4]); }
    if (k >= 0 && own && mc[k].par == par && mc[k].n == n && mc[k].mesh == mesh && !memcmp(mc[k].w, w, 4 * (n ? n - 1 : 0))) return 0;
    if (k < 0) { k = next; next = (next + 1) % 32; }
    mc[k].obj = obj; mc[k].par = par; mc[k].n = n; mc[k].mesh = mesh; memcpy(mc[k].w, w, 4 * (n ? n - 1 : 0));
    return 1;
}
void host_wlist_log(u32 obj, u32 wl)
{
    static int w = -1; static u32 wo; if (w < 0) { const char *e = getenv("MOHF_WLOG"); w = e != NULL; if (e) wo = strtoul(e, 0, 16); }
    if (!w || obj != wo) return;
    int n = mem_read16(&cpu, wl); fprintf(stderr, "WLIST %.3f n %d", cycles / (double)CPU_HZ, n);
    for (int i = 0; i < n && i < 12; i++) { u32 e = wl + 80 * i; u32 a = mem_read32(&cpu, e + 8), b = mem_read32(&cpu, e + 12); float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
        int ch = mem_read8(&cpu, e + 17); fprintf(stderr, " [%u %.2f %.2f f%u]", mem_read16(&cpu, obj + 16 + 136 * ch + 14), fa, fb, mem_read16(&cpu, e + 72)); }
    fprintf(stderr, "\n");
}
/* Slower crouch / stand, visual only (inject_native.txt 80066A50/8009526C, CAnimSkinned::UpdateSkeletonMatrices).
   Enemies switch between kneeling and standing animation states with a 10-tick blend, so they pop up or drop in a
   sixth of a second. When a soldier's current state changes group (kneel <-> stand), the pose handed to the
   skeleton traverse (CharFrame: root position +8, s16 yzx angles per joint at *(+56)) follows the game's pose through
   a smoothstep blend (rotations slerped) from the pose on screen, so the body goes down or up over MOHF_CROUCHTIME s (to ~90%,
   default 0.5 (user, 2026-12-12), 0 = off). The game's own frame is put back after the mesh is drawn (8009526C, CAnimObject::Draw; the
   mesh blends some vertices with the frame's angles too): AI, timing and events are untouched. */
#define POSE_MAXJ 128
#define POSE_N (3 + 3 * POSE_MAXJ)
typedef struct { u32 obj; u64 last; u64 t0, until; int kneel; int active; int n; float x[POSE_N], v[POSE_N]; } PoseSm;
static PoseSm g_pose[64];
static u32 g_pose_frame, g_pose_or; static int g_pose_nj; static float g_pose_root[3]; static s16 g_pose_ang[3 * POSE_MAXJ];
static double pose_time(void) { static double t = -1; if (t < 0) { const char *e = getenv("MOHF_CROUCHTIME"); t = e ? atof(e) : 0.5; if (t < 0) t = 0; } return t; }
static float rdf(u32 a) { u32 u = mem_read32(&cpu, a); float f; memcpy(&f, &u, 4); return f; }
static void wrf(u32 a, float f) { u32 u; memcpy(&u, &f, 4); mem_write32(&cpu, a, u); }
/* Joint angles are s16 (65536 = full turn) for _matrix_rot_yzx (800F4E98), which builds L = Ga(a) Gc(c) Gb(b) from
   (a, b, c) = orient[0..2]. Blending them one by one swings a joint through odd rotations between two very different
   poses (the crouch looked twisted), so blend the rotations themselves (quaternion slerp) and turn them back into
   the angle triple nearest the plain angle blend (the mesh's cluster blend interpolates the angles too). */
static void pose_mat(const double e[3], double m[3][3])
{
    double k = 6.283185307179586 / 65536.0, sa = sin(e[0] * k), ca = cos(e[0] * k), sb = sin(e[1] * k), cb = cos(e[1] * k), sc = sin(e[2] * k), cc = cos(e[2] * k);
    m[0][0] = cc * cb; m[0][1] = sc; m[0][2] = -cc * sb;
    m[1][0] = -ca * sc * cb + sa * sb; m[1][1] = ca * cc; m[1][2] = ca * sc * sb + sa * cb;
    m[2][0] = sa * sc * cb + ca * sb; m[2][1] = -sa * cc; m[2][2] = -sa * sc * sb + ca * cb;
}
static void pose_quat(double m[3][3], double q[4])
{
    double t = m[0][0] + m[1][1] + m[2][2];
    if (t > 0) { double s = sqrt(t + 1.0) * 2; q[0] = 0.25 * s; q[1] = (m[2][1] - m[1][2]) / s; q[2] = (m[0][2] - m[2][0]) / s; q[3] = (m[1][0] - m[0][1]) / s; }
    else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) { double s = sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2; q[0] = (m[2][1] - m[1][2]) / s; q[1] = 0.25 * s; q[2] = (m[0][1] + m[1][0]) / s; q[3] = (m[0][2] + m[2][0]) / s; }
    else if (m[1][1] > m[2][2]) { double s = sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2; q[0] = (m[0][2] - m[2][0]) / s; q[1] = (m[0][1] + m[1][0]) / s; q[2] = 0.25 * s; q[3] = (m[1][2] + m[2][1]) / s; }
    else { double s = sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2; q[0] = (m[1][0] - m[0][1]) / s; q[1] = (m[0][2] + m[2][0]) / s; q[2] = (m[1][2] + m[2][1]) / s; q[3] = 0.25 * s; }
}
static void pose_qmat(const double q[4], double m[3][3])
{
    double w = q[0], x = q[1], y = q[2], z = q[3];
    m[0][0] = 1 - 2 * (y * y + z * z); m[0][1] = 2 * (x * y - z * w); m[0][2] = 2 * (x * z + y * w);
    m[1][0] = 2 * (x * y + z * w); m[1][1] = 1 - 2 * (x * x + z * z); m[1][2] = 2 * (y * z - x * w);
    m[2][0] = 2 * (x * z - y * w); m[2][1] = 2 * (y * z + x * w); m[2][2] = 1 - 2 * (x * x + y * y);
}
static double pose_wrap(double d) { d = fmod(d, 65536.0); if (d > 32768) d -= 65536; if (d < -32768) d += 65536; return d; }
static void pose_slerp(const double e0[3], const double e1[3], double w, double out[3])
{
    double m0[3][3], m1[3][3], q0[4], q1[4], q[4], m[3][3];
    pose_mat(e0, m0); pose_mat(e1, m1); pose_quat(m0, q0); pose_quat(m1, q1);
    double d = q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3];
    if (d < 0) { d = -d; for (int i = 0; i < 4; i++) q1[i] = -q1[i]; }
    if (d > 0.9995) { for (int i = 0; i < 4; i++) q[i] = q0[i] + w * (q1[i] - q0[i]); }
    else { double th = acos(d), s0 = sin((1 - w) * th) / sin(th), s1 = sin(w * th) / sin(th); for (int i = 0; i < 4; i++) q[i] = s0 * q0[i] + s1 * q1[i]; }
    double l = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); for (int i = 0; i < 4; i++) q[i] /= l;
    pose_qmat(q, m);
    double k = 65536.0 / 6.283185307179586, sc = m[0][1] > 1 ? 1 : m[0][1] < -1 ? -1 : m[0][1];
    double c = asin(sc), b = atan2(-m[0][2], m[0][0]), a = atan2(-m[2][1], m[1][1]);
    double ref[3]; for (int i = 0; i < 3; i++) ref[i] = e0[i] + w * pose_wrap(e1[i] - e0[i]);
    if (fabs(m[0][0]) + fabs(m[0][2]) < 1e-7) {          /* c = +-90 degrees: only a+b (or a-b) is defined; keep b */
        b = ref[1] / k; a = sc > 0 ? atan2(m[1][2], -m[1][0]) - b : atan2(m[1][2], m[1][0]) + b; }
    double s1[3] = { a * k, b * k, c * k }, s2[3] = { a * k + 32768, b * k + 32768, 32768 - c * k };
    double d1 = 0, d2 = 0; for (int i = 0; i < 3; i++) { d1 += fabs(pose_wrap(s1[i] - ref[i])); d2 += fabs(pose_wrap(s2[i] - ref[i])); }
    const double *s = d1 <= d2 ? s1 : s2;
    for (int i = 0; i < 3; i++) out[i] = ref[i] + pose_wrap(s[i] - ref[i]);
}
/* Stance of an enemy animation state, measured from the hip height (CharFrame z) of each state the soldier scripts
   use (alley save, MOHF_ZLOG + MOHF_ANIMSUB scan, 2026-12-12): 0 stand (~0.9), 1 kneel (~0.4), 2 prone (~0.16),
   -1 = not a resting stance (get-up animations, death falls, unclear): never starts a blend. */
static int pose_stance(u32 st)
{
    st &= 0xFFFF;
    if (st < 14000 || st > 14230) return -1;
    switch (st) {
    case 14008: case 14009: case 14010: case 14011: case 14012: case 14013: case 14014: case 14015: case 14016: case 14017:
    case 14029: case 14033: case 14034: case 14090: case 14091: case 14129: case 14137: case 14146: case 14199: return 1;
    case 14030: case 14050: case 14113: case 14114: case 14145: return 2;
    case 14115: case 14116: case 14117: case 14118: case 14119: case 14120: case 14121: case 14122: case 14128: case 14130:
    case 14131: case 14132: case 14133: case 14134: case 14135: case 14138: case 14147: case 14186: case 14200: return -1;
    }
    return 0;
}
void host_pose_post(void);
static int pose_log(void) { static int l = -1; if (l < 0) l = getenv("MOHF_POSELOG") != NULL; return l; }
void host_pose_pre(u32 anim, u32 frame, u32 skel)
{
    host_pose_post();                                     /* a draw that never reached 8009526C (player weapon path) */
    double T = pose_time(); if (T <= 0) return;
    u32 cur = 0; for (int k = 0; k < 4; k++) { u32 sl = anim + 2192 + 104 * k; if (mem_read16(&cpu, sl + 6) == 3) { cur = mem_read16(&cpu, sl + 4); break; } }
    PoseSm *p = NULL; u32 h = (anim >> 4) & 63;
    for (int i = 0; i < 64; i++, h = (h + 1) & 63) if (g_pose[h].obj == anim || !g_pose[h].obj || cycles - g_pose[h].last > 10 * CPU_HZ) { p = &g_pose[h]; break; }
    if (!p) return;
    if (p->obj != anim) { memset(p, 0, sizeof *p); p->obj = anim; p->kneel = -1; }
    double dt = (double)(cycles - p->last) / CPU_HZ; int fresh = !p->last || dt > 0.25; p->last = cycles;
    int nj = skel ? mem_read16(&cpu, skel + 6) : 0; u32 orr = mem_read32(&cpu, frame + 56);
    if (nj <= 0 || nj > POSE_MAXJ || (orr & 0xFE000000u) != 0x80000000u) { p->active = 0; return; }
    int n = 3 + 3 * nj;
    float live[POSE_N]; for (int i = 0; i < 3; i++) live[i] = rdf(frame + 8 + 4 * i);
    for (int i = 0; i < 3 * nj; i++) live[3 + i] = (float)(s16)mem_read16(&cpu, orr + 2 * i);
    int group = pose_stance(cur);
    { static int zi; static u32 zo; if (!zi) { zi = 1; const char *e = getenv("MOHF_ZLOG"); if (e) zo = strtoul(e, 0, 16); } if (zo == anim) { static u64 zt; if (cycles - zt > CPU_HZ / 20) { zt = cycles; fprintf(stderr, "ZLOG %.3f cur %u z %.3f\n", cycles / (double)CPU_HZ, cur, live[2]); } } }
    if (pose_log()) { static u64 lt; if (cycles - lt > CPU_HZ / 4) { lt = cycles; fprintf(stderr, "POSEDBG %.3f obj %08X cur %u nj %d or %08X root %.2f %.2f %.2f\n", cycles / (double)CPU_HZ, anim, cur, nj, orr, live[0], live[1], live[2]); } }
    if ((cur < 14000 || cur > 14230) && cur != 0 && cur < 65000) p->active = 0;   /* scripted, civilians, ...: no smoothing */
    if (fresh || p->n != n) { p->active = 0; p->n = n; memcpy(p->x, live, sizeof(float) * n); memset(p->v, 0, sizeof(float) * n); }
    static int down = -1; if (down < 0) { const char *e = getenv("MOHF_CROUCHDOWN"); down = !(e && e[0] == '0'); }   /* MOHF_CROUCHDOWN=0: stand-up only */
    if (group > p->kneel && p->kneel >= 0 && !down) p->active = 0;          /* going lower */
    else if (group >= 0 && p->kneel >= 0 && group != p->kneel && !fresh) {
        memcpy(p->v, p->x, sizeof(float) * n);              /* blend from what is on screen now */
        p->active = 1; p->t0 = cycles; p->until = cycles + (u64)(T * 1.4 * CPU_HZ);
        if (host_animst_on()) fprintf(stderr, "POSE %.3f obj %08X %s (state %u)\n", cycles / (double)CPU_HZ, anim, group == 2 ? "prone" : group ? "kneel" : "stand", cur);
    }
    if (group >= 0) p->kneel = group;
    if (!p->active || cycles >= p->until) { p->active = 0; memcpy(p->x, live, sizeof(float) * n); return; }
    double u = (double)(cycles - p->t0) / (double)(p->until - p->t0), w = u * u * (3 - 2 * u);   /* smoothstep, ~90% after T */
    for (int i = 0; i < 3; i++) p->x[i] = (float)(p->v[i] + w * (live[i] - p->v[i]));
    for (int j = 0; j < nj; j++) { double e0[3], e1[3], o[3]; for (int i = 0; i < 3; i++) { e0[i] = p->v[3 + 3 * j + i]; e1[i] = live[3 + 3 * j + i]; }
        pose_slerp(e0, e1, w, o); for (int i = 0; i < 3; i++) p->x[3 + 3 * j + i] = (float)o[i]; }
    /* write the smoothed pose for the traverse, keep the game's to put back */
    g_pose_frame = frame; g_pose_or = orr; g_pose_nj = nj;
    for (int i = 0; i < 3; i++) { g_pose_root[i] = live[i]; wrf(frame + 8 + 4 * i, p->x[i]); }
    for (int i = 0; i < 3 * nj; i++) { g_pose_ang[i] = (s16)live[3 + i]; mem_write16(&cpu, orr + 2 * i, (u16)(s16)(int)lrint(pose_wrap(p->x[3 + i]))); }
    if (pose_log()) fprintf(stderr, "POSESM %.3f obj %08X nj %d root z %.3f -> %.3f\n", cycles / (double)CPU_HZ, anim, nj, live[2], p->x[2]);
}
void host_pose_post(void)
{
    if (!g_pose_frame) return;
    for (int i = 0; i < 3; i++) wrf(g_pose_frame + 8 + 4 * i, g_pose_root[i]);
    for (int i = 0; i < 3 * g_pose_nj; i++) mem_write16(&cpu, g_pose_or + 2 * i, (u16)g_pose_ang[i]);
    g_pose_frame = 0;
}
int g_draw_dist = 200;                                /* percent of the game's far culling distance */
static u32 cull_s40, cull_s44, cull_s48, cull_on;
static float f_of(u32 u) { float f; memcpy(&f, &u, 4); return f; } static u32 u_of(float f) { u32 u; memcpy(&u, &f, 4); return u; }
void host_cull_begin(CPUState *c, u32 cam)
{
    extern int menu_widescreen(void);
    cull_s40 = mem_read32(c, cam + 40); cull_s44 = mem_read32(c, cam + 44); cull_s48 = mem_read32(c, cam + 48); cull_on = 1;
    float side = menu_widescreen() ? 1.25f : 1.10f, fr = f_of(cull_s40) * (g_draw_dist / 100.0f);
    if (fr > 990.0f) fr = f_of(cull_s40) > 990.0f ? f_of(cull_s40) : 990.0f;   /* the picture's own far clip is 1000 */
    mem_write32(c, cam + 44, u_of(f_of(cull_s44) * side)); mem_write32(c, cam + 48, u_of(f_of(cull_s48) * 1.10f));
    if (g_draw_dist != 100) mem_write32(c, cam + 40, u_of(fr));
}
void host_cull_end(CPUState *c, u32 cam)
{
    if (!cull_on) return; cull_on = 0;
    mem_write32(c, cam + 40, cull_s40); mem_write32(c, cam + 44, cull_s44); mem_write32(c, cam + 48, cull_s48);
}
int host_text(CPUState *c, u32 p)                    /* CFont::DrawText(Centered); 1 = don't draw it */
{
    char s[128]; int i = 0;
    for (; i < 127; i++) { u8 ch = mem_read8(c, p + i); if (!ch) break; s[i] = (char)ch; }
    s[i] = 0;
    {   /* a text naming a GameCube button ("Press the A Button to continue."): the device's button instead, from a
           scratch copy (0x80002E00.., unused low memory) the game draws in its place */
        const char *m = strstr(s, " Button"); int bi = -1, at = -1;
        if (m && m > s && (m == s + 1 || m[-2] == ' ') && strchr("ABXY", m[-1])) { bi = (int)(strchr("ABXY", m[-1]) - "ABXY"); at = (int)(m - 1 - s); }
        char nm[24];
        if (bi >= 0 && !g_netsim && prompts_name(bi, nm, sizeof nm)) {
            PromptInfo pi; prompts_get(&pi); char out[160];
            int the = at >= 4 && !strncmp(s + at - 4, "the ", 4);
            const char *rest = s + at + 8;           /* after "A Button" */
            if (pi.style == PS_KEYS) snprintf(out, sizeof out, "%.*s%s%s", the ? at - 4 : at, s, nm, rest);
            else snprintf(out, sizeof out, "%.*s%s button%s", at, s, nm, rest);
            static int slot; u32 dst = 0x80002E00u + 128u * (u32)(slot++ & 3);
            int L = (int)strlen(out); if (L > 127) L = 127;
            for (int k = 0; k < L; k++) mem_write8(c, dst + k, (u8)out[k]); mem_write8(c, dst + L, 0);
            c->gpr[4] = dst; memcpy(s, out, (size_t)L + 1); i = L;
        }
    }
    int wait = is_card_wait_text(s);
    {   /* MOHF_TEXTLOG=1: every distinct draw (text, place, registers, font fields), to learn how menus mark the selection */
        static int tl = -1; if (tl < 0) tl = getenv("MOHF_TEXTLOG") != NULL;
        if (tl == 1 && getenv("MOHF_TEXTLOG")[0] == '2') tl = 2;
        static const char *tfa, *tfb; if (!tfa) { tfa = getenv("MOHF_TFA"); tfb = getenv("MOHF_TFB"); if (!tfa) tfa = "HARD"; if (!tfb) tfb = "EASY"; }
        if (tl == 2 && (!strcmp(s, tfa) || !strcmp(s, tfb))) {
            static u32 last[2][64]; int w = !strcmp(s, tfa); u32 f = c->gpr[3]; int ch = 0; u32 v[64];
            for (int k = 0; k < 64; k++) { v[k] = mem_read32(c, f + 4 * k); if (v[k] != last[w][k]) ch = 1; }
            if (ch) { fprintf(stderr, "TF [%6.2fs] %s:", cycles / (double)CPU_HZ, s); for (int k = 0; k < 64; k++) fprintf(stderr, " %08X", v[k]); fprintf(stderr, "\n"); memcpy(last[w], v, sizeof v); }
        }
        if (tl == 1) {
            static u32 seen[4096]; u32 h = 2166136261u; for (int k = 0; k < i; k++) h = (h ^ (u8)s[k]) * 16777619u;
            u32 f = c->gpr[3]; u32 fw[8]; for (int k = 0; k < 8; k++) fw[k] = (f >= 0x80000000u && f < 0x81800000u) ? mem_read32(c, f + 4 * k) : 0;
            h = (h ^ (u32)(c->fpr[1] * 8) ^ ((u32)(c->fpr[2] * 8) << 12) ^ c->gpr[5] * 31 ^ c->gpr[6] * 131 ^ c->gpr[7] * 7 ^ fw[0] ^ fw[1] * 3 ^ fw[2] * 5 ^ fw[3] * 9 ^ fw[4] * 17 ^ fw[5] * 33 ^ fw[6] * 65 ^ fw[7] * 129) * 2654435761u;
            int slot = (h >> 20) & 4095; if (seen[slot] != h) { seen[slot] = h;
                { u32 ff = c->gpr[3]; fprintf(stderr, "TC \"%.24s\" y %.0f font %08X c28 %08X %08X %08X %08X\n", s, c->fpr[2], ff, mem_read32(c, ff + 0x28), mem_read32(c, ff + 0x2c), mem_read32(c, ff + 0x30), mem_read32(c, ff + 0x34)); }
                fprintf(stderr, "TL [%6.2fs] scr %d \"%s\" x %.1f y %.1f f3 %.3f r3 %08X r5 %08X r6 %08X r7 %08X r8 %08X lr %08X r26-31 %08X %08X %08X %08X %08X %08X | %08X %08X %08X %08X %08X %08X %08X %08X\n", cycles / (double)CPU_HZ, g_ui_screen, s,
                        c->fpr[1], c->fpr[2], c->fpr[3], f, c->gpr[5], c->gpr[6], c->gpr[7], c->gpr[8], c->lr, c->gpr[26], c->gpr[27], c->gpr[28], c->gpr[29], c->gpr[30], c->gpr[31], fw[0], fw[1], fw[2], fw[3], fw[4], fw[5], fw[6], fw[7]); }
        }
    }
    {   /* short texts (the prompts' labels: SELECT, GO BACK...) and where they are, for the mouse (host_menu_hit) */
        extern void host_note_text(CPUState *, const char *, float, float, int); if (i > 0) host_note_text(c, s, (float)c->fpr[1], (float)c->fpr[2], i);
    }
    /* the pause menu's two items, CONTINUE and QUIT, are drawn as text: their places, for the mouse */
    if (!strcmp(s, "QUIT") || !strcmp(s, "CONTINUE")) {
        int k = s[0] == 'Q'; if (k) g_pause_seen = vi_frame;
        g_pitem[k][0] = (float)c->fpr[1]; g_pitem[k][1] = (float)c->fpr[2]; g_pitem[k][2] = 16.f * (float)i; g_pitem[k][3] = 24;
    }
    /* the end-of-level list (Save / Continue / Replay Level / Return to War Room), top to bottom */
    if (g_ui_screen == 15) {
        static const char *const L[4] = { "Save", "Continue", "Replay Level", "Return to War Room" };
        for (int k = 0; k < 4; k++) if (!strcmp(s, L[k])) { g_litem[k][0] = (float)c->fpr[1]; g_litem[k][1] = (float)c->fpr[2]; g_litem[k][2] = 13.f * (float)i; g_litem[k][3] = 30; g_list_seen = vi_frame; }
    }
    if (wait) g_turbo_until = cycles + CPU_HZ / 5;
    if (g_window) return wait;
    for (int k = 0; k < i; k++) if ((u8)s[k] < 32 || (u8)s[k] >= 127) s[k] = '.';
    static char last[64][128]; static int n;
    for (int k = 0; k < 64; k++) if (!strcmp(last[k], s)) return g_netsim ? wait : 0;
    snprintf(last[n++ & 63], 128, "%s", s);
    fprintf(stderr, "TEXT [%6.2fs] %s\n", cycles / (double)CPU_HZ, s);
    return g_netsim ? wait : 0;                      /* (netsim: not drawn, as with a window) */
}
/* a field's present, run on the GX thread (or here when it is off): the latest committed frame with the settings
 * screen over it */
/* Uncapped (kit/module-src/mod/mohf_frame.c): the frame-cap wait at the end of a frame. The game's clock runs ahead of
   the PC's in a burst between fields otherwise; sleep while it is ahead, so frames come out evenly in real time. */
void host_uncap_sleep(void)
{
    if (!g_window || cycles < g_turbo_until) return;
    double emu = cycles / (double)CPU_HZ, real = plat_time() - g_rt_start;
    if (emu > real + 0.0005) { double ts = plat_time(); void np_sleep(double s); if (g_net) np_sleep(emu - real); else plat_sleep(emu - real); g_t_sleep += plat_time() - ts; }
}
void host_uncap_wait(void)
{
    host_uncap_sleep(); if (!g_netsim) return;
    /* the repeatable simulation has no real clock to move this wait on, and running its loop for the time (three times the
       console's speed) would keep a whole PC core busy: skip up to the next event or the end of the wait. Only the game's own
       state decides how far, so it is the same on every PC. */
    extern unsigned mohf_uncap_left(unsigned); u64 d = (u64)mohf_uncap_left(cpu.timebase) * 12, ne = next_hw_event();
    if (ne < cycles + 21000) return;
    if (d > ne - cycles - 20500) d = ne - cycles - 20500;        /* (cycles: at the start of this slice, at most 20000 ago) */
    if (d > 20000) cpu.downcount -= (s64)((d - 20000) * (u64)(g_oc_on ? g_oc : 1));
}
/* Uncapped: the game just copied a finished frame out (gxthread.c, at the copy): show it now, at its time on the PC
   clock (the render thread holds it until then), instead of waiting for the next field. */
char g_uncap_shot[300];
void host_uncap_frame(void)
{
    extern int mohf_uncap_active(void);
    if (!g_window || !mohf_uncap_active() || cycles < g_turbo_until) return;
    double at = g_rt_start + cycles / (double)CPU_HZ + 0.005, now = plat_time();
    if (at < g_uncap_at) at = g_uncap_at;
    if (at > now + 0.05) at = now + 0.005;         /* the clock moved (a stall, a clock reset): don't hold frames back */
    g_uncap_at = at; g_uncap_field = vi_frame;
    int ww, wh; plat_window_size(&ww, &wh);
    extern void gxt_present(int, int, int, u32, double, const char *);
    gxt_present(ww, wh, 0, 0xFFFFFFFFu, at, g_uncap_shot[0] ? g_uncap_shot : NULL); g_uncap_shot[0] = 0;
}
void gxt_present_job(int ww, int wh, int skip, u32 xfb, double at, const char *shot)
{
    static char pending[300];                      /* a picture asked for on a field that showed nothing: the next one */
    if (shot) snprintf(pending, sizeof pending, "%s", shot);
    if (skip) g_frame_ready = 0;
    if (!g_frame_ready) return;
    g_frame_ready = 0;
    extern void menu_draw(void); menu_draw();
    if (pending[0]) { extern char gxr_capture_path[300]; snprintf(gxr_capture_path, sizeof gxr_capture_path, "%s", pending); pending[0] = 0; }
    extern int menu_widescreen(void); extern int gxr_widescreen; gxr_widescreen = menu_widescreen();
    gxr_present(xfb, ww, wh, gxr_widescreen);
    extern int glq_active(void); extern void glq_present_at(double); if (glq_active()) glq_present_at(at); else { plat_vsync_apply(); plat_present(); }
    g_presents++;
}
/* in gameplay (not a menu, not paused): the player object updated within the last few frames */
static u64 g_player_frame;
static int g_in_level;              /* the player has updated since the last front-end screen was loaded */
void host_player_tick(void) { g_player_frame = vi_frame; g_ns_frames++; if (!g_in_level) { extern volatile int mohf_ws_off; g_in_level = 1; mohf_ws_off = 0; } }
/* where the "PC SETTINGS" hint shows: 1 the pause menu (its items are drawn as text), 2 the main menu */
int host_scheme_pick(void) { return g_pick_at != 0; }
int host_hint_where(void)
{
    if (vi_frame - g_pause_seen < 6) return 1;
    if (g_ui_screen == 0 && mem_read8(&cpu, 0x80195090u + 6408) && (!g_player_frame || vi_frame - g_player_frame > 120)) return 2;   /* (the shell is on: a level's own screens, as in the D-Day intro, are number 0 too) */
    return 0;
}
/* ---------------- the mouse in the game's own menus (input_win32.c) ----------------
 * host_menu_hit(): what is under the cursor, in the game's 640x480 picture as shown:
 *   0 / 1     the pause menu's CONTINUE / QUIT (the selected one is tracked from the pad: left = CONTINUE, right = QUIT)
 *   10..12    the main menu's sign: its left arrow, the sign, its right arrow
 *   20..      the end-of-level list's items
 *   40 + PK_A..PK_Y   a button prompt (its picture or its label): that button
 *   50..53    the D-pad prompt: up, down, left, right (its label: the "next" way)
 *   100 + i   item i of the screen's menu (the desk screens: the tables below; selection from the game's UIS control)
 * host_menu_sel(): the selected item of the same list; host_menu_count(): how many; host_menu_axis(): 0 the D-pad's
 * left/right browses this screen, 1 up/down (from the lit arrows the game draws on its D-pad prompt). */
static u32 g_uis;
static int ram_ok(u32 a) { return a >= 0x80000000u && a - 0x80000000u < cpu.ram_size - 0x100; }
static u32 uis_ctrl(void)      /* the screen's control (a node of the screen's data): at UIS+0x1114 or, once the screen has had input, +0x1118 */
{
    if (!ram_ok(g_uis)) return 0;
    for (u32 o = 0x1110; o <= 0x1120; o += 4) { u32 c = mem_read32(&cpu, g_uis + o); if (ram_ok(c) && mem_read32(&cpu, c) == 1 && mem_read32(&cpu, c + 4) == 1) return c; }
    return 0;
}
static int uis_objs(u32 *o, int max);
static int uis_sel(void)
{
    if (g_ui_screen == 3) {     /* Personal Records: its two items' own +4 (the tray: the table's 3rd object, the papers: the 5th) */
        u32 o[8]; int n = uis_objs(o, 8); if (n < 5) return -1;
        if (mem_read32(&cpu, o[4] + 4) == 1) return 1; if (mem_read32(&cpu, o[2] + 4) == 1) return 0; return -1;
    }
    u32 c = uis_ctrl(); return c ? (int)mem_read32(&cpu, c + 0x74) : -1;
}
/* the desk screens' items: where each is in the 4:3 picture (first match wins: smaller ones first) */
typedef struct { int screen, item; short x0, y0, x1, y1; } MenuSpot;
static const MenuSpot spots[] = {
    /* 0: the main menu's desk (0 Options, 1 Multiplayer, 2 Play, 3 Next Mission, 4 Personal Records, 5 Credits) */
    { 0, 3, 335, 118, 492, 198 },     /* the pistol */
    { 0, 1, 0, 45, 168, 150 },        /* the toy soldiers */
    { 0, 0, 0, 150, 150, 294 },       /* the headphones */
    { 0, 2, 152, 140, 402, 270 },     /* the envelope */
    { 0, 4, 372, 0, 612, 150 },       /* the medal case */
    { 0, 5, 518, 112, 640, 282 },     /* the film reel */
    /* 1: Options, the radio desk (0 Passwords, 1 Bonus, 2 Controller, 3 Audio, 4 Difficulty, 5 Subtitles) */
    { 1, 1, 80, 318, 152, 372 },      /* the card in front of the coding machine */
    { 1, 4, 370, 334, 552, 412 },     /* the notebook */
    { 1, 5, 428, 262, 582, 358 },     /* the right-hand radio */
    { 1, 2, 160, 262, 302, 342 },     /* the radio with the screen */
    { 1, 3, 280, 200, 466, 280 },     /* the wide radio */
    { 1, 0, 4, 168, 158, 372 },       /* the coding machine */
    /* 3: Personal Records, the medal case (0 the medals tray, 1 the player stats papers; selection: uis_sel) */
    { 3, 1, 236, 56, 476, 214 },      /* the papers in the lid */
    { 3, 0, 190, 214, 474, 404 },     /* the medals tray */
    /* 37: Subtitles, an ON / OFF switch (selection = the setting, root +0x74: 1 on); A flips it (host_menu_toggle) */
    { 37, 1, 170, 285, 300, 336 },    /* ON and its lamp */
    { 37, 0, 340, 285, 500, 336 },    /* OFF and its lamp */
};
#define N_SPOTS ((int)(sizeof spots / sizeof spots[0]))
static int spots_screen(void) { for (int i = 0; i < N_SPOTS; i++) if (spots[i].screen == g_ui_screen) return 1; return 0; }
int host_in_level(void) { return g_in_level; }
/* Split-screen multiplayer: 0 not in it, 1 the join screen (shell screen 40), 2 elsewhere in it (the match settings
   screen 41, a match: g_bInMultiplayerMode 8034ECA5, the screens after one) until the main menu. The input layer gives
   each device its own controller port while this isn't 0. */
/* (g_bInMultiplayerMode is only written when a level loads (8007AB8C): after leaving a match it stays set through the
   front end until the next level, so the main menu ends multiplayer here, and host_mp_match() needs a level running.) */
static int g_mp_latch;
int host_mp_state(void)
{
    int inmp = mem_read8(&cpu, 0x8034ECA5u) != 0;
    if (g_ui_screen == 0 && !g_in_level) g_mp_latch = 0;
    else if (g_ui_screen == 40 || g_ui_screen == 41 || (inmp && g_in_level)) g_mp_latch = 1;
    int st = !g_mp_latch ? 0 : g_ui_screen == 40 && !g_in_level ? 1 : 2;
    { static int last = -1, lg = -1; if (lg < 0) lg = getenv("MOHF_SELLOG") != NULL;
      if (lg && st != last) { fprintf(stderr, "MPSTATE [%6.2fs] %d (screen %d level %d flag %d)\n", cycles / (double)CPU_HZ, st, g_ui_screen, g_in_level, inmp); last = st; } }
    return st;
}
/* Multiplayer fire rate: the game loads its own weapon table for multiplayer, in which six guns wait fewer ticks between
   shots than in single player (the MP40 2 instead of 5). On the console a split-screen frame is long and a shot always
   waits for the next frame, which hid much of it; at a full frame rate the MP40 fires 1200-1450 rounds a minute against
   600-670. Give those guns their single-player wait. Called when the table (r28's object: +0 table of 80-byte
   entries, +24 count; entry +0 name hash, +6 ticks between shots) has been read. MOHF_MPFIRE=0: the disc's values. */
void host_mp_weapons(CPUState *c, u32 factory)
{
    static int on = -1; if (on < 0) { const char *e = getenv("MOHF_MPFIRE"); on = !(e && e[0] == '0'); }
    if (!on || !mem_read8(c, 0x8034ECA5u)) return;
    static const struct { u32 id; short mp, sp; } fix[] = { { 0xC186CA3Cu, 15, 20 }, { 0x36ADF7F0u, 25, 40 }, { 0x392805E6u, 3, 4 }, { 0xC662E91Eu, 2, 5 }, { 0x6B16E90Bu, 6, 8 }, { 0x9D0E7C6Cu, 7, 9 } };
    u32 t = mem_read32(c, factory), n = mem_read32(c, factory + 24); if (!ram_ok(t) || n > 200) return;
    int done = 0;
    for (u32 i = 0; i < n; i++) for (unsigned k = 0; k < sizeof fix / sizeof fix[0]; k++)
        if (mem_read32(c, t + 80 * i) == fix[k].id && (short)mem_read16(c, t + 80 * i + 6) == fix[k].mp) { mem_write16(c, t + 80 * i + 6, (u16)fix[k].sp); done++; }
    fprintf(stderr, "multiplayer: single-player fire rate for %d guns\n", done);
}
/* a line in native.log every 10 s of a mission in which enemies fire (the user reported them firing too fast, 2026-12-12):
   shots, guns, the usual time between two shots of a burst, and how often the scripts and the game ran. Normal: scripts 60/s. */
static u32 fs_scripts, fs_shots, fs_guns, fs_gun[32]; static u64 fs_last[32], fs_t0, fs_fr0; static int fs_gap[64];
static void fire_report(void)                        /* the 10 s from the first shot are over */
{
    double t = (cycles - fs_t0) / (double)CPU_HZ; int n = 0, m = 0, k = 0;
    for (int i = 0; i < 64; i++) n += fs_gap[i];
    for (; k < 64 && m * 2 < n; k++) m += fs_gap[k];
    if (t < 20) fprintf(stderr, "enemy fire: %u shots from %u guns in %.1f s; %d/60 s between shots of a burst; scripts %.0f/s, frames %.0f/s\n", fs_shots, fs_guns, t, n ? k - 1 : 0, fs_scripts / t, (g_ns_frames - fs_fr0) / t);
    fs_shots = fs_guns = 0;
}
void host_script_tick(void) { fs_scripts++; if (fs_shots && cycles - fs_t0 >= 10ull * CPU_HZ) fire_report(); }
static void fire_stats(u32 gun)
{
    static u64 last; static u32 lastg; if (cycles / (CPU_HZ / 1000) == last && gun == lastg) return;     /* one shot asked for several times at once */
    last = cycles / (CPU_HZ / 1000); lastg = gun;
    if (!fs_shots || cycles < fs_t0) { fs_t0 = cycles; fs_fr0 = g_ns_frames; fs_scripts = fs_shots = fs_guns = 0; memset(fs_gap, 0, sizeof fs_gap); }
    u32 i = 0; while (i < fs_guns && fs_gun[i] != gun) i++;
    fs_shots++; if (i == 32) return;
    if (i == fs_guns) fs_gun[fs_guns++] = gun; else { u64 g = (cycles - fs_last[i]) * 60 / CPU_HZ; if (g < 20) fs_gap[g]++; }
    fs_last[i] = cycles;
}
void host_fire_log(CPUState *c, int k)               /* MOHF_FIRELOG=1 (tests) */
{
    if (!k && !g_netsim) fire_stats(c->gpr[3]);
    static int on = -1; if (on < 0) on = getenv("MOHF_FIRELOG") != NULL; if (!on) return;
    u32 p = k ? mem_read32(c, c->gpr[3] + 640u) : 0;
    fprintf(stderr, "FIRE %s %.3f %08X wait %d\n", k ? "bullet" : "ask", cycles / (double)CPU_HZ, c->gpr[3], ram_ok(p) ? (short)mem_read16(c, p + 6) : 0);
}
int host_mp_match(void) { return host_mp_state() && g_in_level && mem_read8(&cpu, 0x8034ECA5u) != 0; }
/* mouse aim (kit mohf_mouse.c) only for the keyboard/mouse player's soldier in a match: CPlayerObject +4784 is its
   player number (the controller port it reads) */
int host_mouse_gate(u32 player)
{
    if (g_net) { np_frame_input(); return np_mouse_gate(player); }         /* online: the mouse travels with the other inputs */
    if (g_netsim) return 0;
    if (!host_mp_match()) return 1;
    int kp = plat_kbm_port();
    return kp >= 0 && ram_ok(player) && (int)mem_read32(&cpu, player + 4784u) == kp;
}
static int g_player_frame_recent(void) { return g_player_frame && vi_frame - g_player_frame < 6; }
/* the texts drawn lately (host_text): the prompts' labels, and the menus' text items (their owner: the UIS object the
 * drawing code was working on, found from its saved registers; the object's +4 is 1 while it is the selected item) */
typedef struct { float x, y, w, h; char s[40]; u64 f; u32 font, lr, reg[6]; } NoteText;
#define N_NT 128
static NoteText g_nt[N_NT];
static int ram_ok(u32 a);
static void text_size(CPUState *c, u32 font, const char *s, int len, float *w, float *h)   /* from the font's FNTG glyph table */
{
    static u32 cf; static u8 adv[256], hh; static float avg = 7.2f;
    u32 g = ram_ok(font) ? mem_read32(c, font + 0x20) : 0;
    if (g != cf) { cf = g; memset(adv, 0, sizeof adv); hh = 12; avg = 7.2f;
        if (ram_ok(g) && mem_read32(c, g) == 0x464E5447u) {
            u32 go = mem_read32(c, g + 0x14), ko = mem_read32(c, g + 0x18); int n = 0, sum = 0; hh = 0;
            for (u32 q = go; q + 12 <= ko && n < 400; q += 12, n++) { u32 code = mem_read16(c, g + q); u8 a = mem_read8(c, g + q + 8), gh = mem_read8(c, g + q + 3);
                if (code < 256) adv[code] = a; if (code == 'A' || (!hh && code == 'a')) hh = gh; sum += a; }
            if (n) avg = (float)sum / n; if (!hh) hh = 12;
        } }
    float t = 0; for (int k = 0; k < len; k++) { u8 a = adv[(u8)s[k]]; t += a ? a : avg; }
    *w = t; *h = hh;
}
void host_note_text(CPUState *c, const char *s, float x, float y, int len)
{
    int k = -1, old = 0;
    for (int i = 0; i < N_NT; i++) { if (g_nt[i].f && g_nt[i].x == x && g_nt[i].y == y && !strncmp(g_nt[i].s, s, sizeof g_nt[i].s - 1)) { k = i; break; } if (g_nt[i].f < g_nt[old].f) old = i; }
    if (k < 0) { k = old; snprintf(g_nt[k].s, sizeof g_nt[k].s, "%s", s); g_nt[k].x = x; g_nt[k].y = y;
        int l = len; for (int q = 0; q < len; q++) if (s[q] == '~' || s[q] == '\n') { l = q; break; }
        text_size(c, c->gpr[3], s, l, &g_nt[k].w, &g_nt[k].h); }
    g_nt[k].f = vi_frame; g_nt[k].font = c->gpr[3]; g_nt[k].lr = c->lr;
    for (int r = 0; r < 6; r++) g_nt[k].reg[r] = c->gpr[26 + r];
}
/* the top screen's UIS objects: UIS+0x30 -> 12-byte records {screen, ?, header}, UIS+0x24 the top one; header ->
   {count, table of 20-byte entries {object, ...}} */
static int uis_objs(u32 *o, int max)
{
    if (!ram_ok(g_uis)) return 0;
    u32 top = mem_read32(&cpu, g_uis + 0x24), rec = mem_read32(&cpu, g_uis + 0x30);
    if (top > 8 || !ram_ok(rec)) return 0;
    u32 h = mem_read32(&cpu, rec + 12 * top + 8); if (!ram_ok(h)) return 0;
    u32 n = mem_read32(&cpu, h), t = mem_read32(&cpu, h + 4); if (n > 400 || !ram_ok(t)) return 0;
    int m = 0; for (u32 i = 0; i < n && m < max; i++) { u32 a = mem_read32(&cpu, t + 20 * i); if (ram_ok(a)) o[m++] = a; }
    return m;
}
static int obj_placed(u32 a)       /* an item placed on the screen (its +8 / +12 in screen pixels), not a part placed inside one */
{
    float x = f_of(mem_read32(&cpu, a + 8)), y = f_of(mem_read32(&cpu, a + 12));
    return x == x && y == y && x >= 0 && x <= 640 && y >= 0 && y <= 480 && (x >= 16 || y >= 40);
}
static u32 text_owner(const NoteText *q, const u32 *o, int n)    /* the item that drew it: the nearest placed object at or below one of the saved registers (r30 first) */
{
    static const int order[6] = { 4, 5, 3, 2, 1, 0 };
    if (n < 2) return 0;
    u32 lo = o[0], hi = o[0]; for (int i = 1; i < n; i++) { if (o[i] < lo) lo = o[i]; if (o[i] > hi) hi = o[i]; }
    for (int r = 0; r < 6; r++) { u32 v = q->reg[order[r]]; if (v < lo || v > hi + 0x400) continue;
        u32 best = 0; for (int i = 1; i < n; i++) if (o[i] <= v && o[i] > best && obj_placed(o[i])) best = o[i];   /* o[0], the screen's root, owns everything */
        if (best) return best; }
    return 0;
}
static u32 g_text_target, g_text_selown; static int g_text_steps, g_text_is_text;
u32 host_text_target(void) { return g_text_target; }
u32 host_text_selowner(void) { return g_text_selown; }
static int menu_axis = 0, menu_axis_known;
/* the screen's selectable things, for the mouse: the texts drawn (grouped by font) and the placed UIS objects (grouped
 * by their table entry's kind); in each group the selected one is the odd one out: the one whose highlight fields
 * (+4; colour words +0x3C..+0x44; +0x48; +0xFC..+0x104) differ from what the rest of the group share */
typedef struct { float x0, y0, x1, y1, cx, cy, area; u32 unit, key, lr; int grp, sel, text, lst; } MItem;   /* lst: its list (even with no clear selection), -1 none */
/* when each item's highlight key last changed (menu_items: telling the selected one from an item that always looks
   different); 256 most recent units */
static u64 key_changed(u32 unit, u32 key)
{
    static struct { u32 unit, key; u64 at; } t[256]; static int nt;
    for (int i = 0; i < nt; i++) if (t[i].unit == unit) { if (t[i].key != key) { t[i].key = key; t[i].at = vi_frame; } return t[i].at; }
    int i = nt < 256 ? nt++ : (int)(vi_frame % 256); t[i].unit = unit; t[i].key = key; t[i].at = 0; return 0;
}
static u32 g_mo[400]; static int g_nmo;    /* the table's objects (menu_items), for obj_key's sizes */
static u32 obj_key(u32 o, int text)
{
    if (!o) return 0;
    u32 sz = 0x400; for (int i = 0; i < g_nmo; i++) if (g_mo[i] > o && g_mo[i] - o < sz) sz = g_mo[i] - o;   /* up to the next object */
    u32 h = mem_read32(&cpu, o + 4) * 2654435761u;
    if (sz >= 0x48) for (u32 k = 0x3c; k <= 0x44; k += 4) h = (h ^ mem_read32(&cpu, o + k)) * 16777619u;
    if (!text && sz >= 0x4c) h = (h ^ (mem_read32(&cpu, o + 0x48) != 0)) * 16777619u;
    if (sz >= 0x108) for (u32 k = 0xfc; k <= 0x104; k += 4) h = (h ^ mem_read32(&cpu, o + k)) * 16777619u;
    if (sz >= 0x94) {   /* a grey level at +0x88..+0x90 (the pause dialog's YES / NO: 127 lit, 64 not) */
        u32 g = mem_read32(&cpu, o + 0x88); float gf = f_of(g);
        if (g == mem_read32(&cpu, o + 0x8c) && g == mem_read32(&cpu, o + 0x90) && gf > 0 && gf <= 255) h = (h ^ g) * 16777619u;
    }
    return h;
}
static int menu_items_all(MItem *it, int max);
/* Split-screen join screen (40): each player's box is a quarter of the screen with its own menu; the mouse (the
   keyboard/mouse player's) only finds the items in that player's box, none before it has joined. */
int host_mp_state(void);
static int menu_items(MItem *it, int max)
{
    int n = menu_items_all(it, max);
    if (host_mp_state() != 1) return n;
    int kp = host_kbm_port(), m = 0;
    for (int k = 0; k < n; k++) {
        int q = (it[k].cx >= 320) + 2 * (it[k].cy >= 240);
        if (kp >= 0 && q == kp) it[m++] = it[k];
    }
    for (int k = m; k < max && k < n; k++) it[k].lst = -1;
    return m;
}
static int menu_items_all(MItem *it, int max)
{
    u32 o[400], ent[400]; int no = 0, n = 0;
    for (int k = 0; k < max; k++) it[k].lst = -1;
    {   /* the table, with each entry's kind words */
        if (!ram_ok(g_uis)) return 0;
        u32 top = mem_read32(&cpu, g_uis + 0x24), rec = mem_read32(&cpu, g_uis + 0x30);
        if (top > 8 || !ram_ok(rec)) return 0;
        u32 hd = mem_read32(&cpu, rec + 12 * top + 8); if (!ram_ok(hd)) return 0;
        u32 cnt = mem_read32(&cpu, hd), t = mem_read32(&cpu, hd + 4); if (cnt > 400 || !ram_ok(t)) return 0;
        for (u32 i = 0; i < cnt; i++) { u32 a = mem_read32(&cpu, t + 20 * i); if (ram_ok(a)) { o[no] = a; ent[no] = mem_read32(&cpu, t + 20 * i + 4) << 16 | (mem_read32(&cpu, t + 20 * i + 12) & 0xffff); no++; } }
    }
    if (no < 2) return 0;
    if (g_ui_screen == 5 && no >= 20) {     /* Personal Records > medals: the 9 cases (table 1..9, +0: a medal in it) and
                                               their names (10..18, +0: showing = that case is the selected one) */
        for (int k = 0; k < 9 && n < max; k++) { u32 c = o[1 + k]; if (mem_read32(&cpu, c) != 1) continue;
            float ax = f_of(mem_read32(&cpu, c + 8)), ay = f_of(mem_read32(&cpu, c + 12));
            MItem *m = &it[n++]; m->text = 0; m->unit = c; m->grp = 0; m->sel = mem_read32(&cpu, o[10 + k]) == 1;
            m->x0 = ax - 10; m->x1 = ax + 100; m->y0 = ay - 20; m->y1 = ay + 120;
            m->cx = (m->x0 + m->x1) / 2; m->cy = (m->y0 + m->y1) / 2; m->area = 110 * 140; }
        return n;
    }
    if (g_ui_screen == 7) {     /* Passwords: the Enigma keyboard (not UIS objects): the keys where the 4:3 picture shows
                                   them, the selected one = the root's +0x7C (0..8 Q..O, 9..17 A..L, 18..27 back, P..M, SEND) */
        static const short kx[28] = { 104, 160, 213, 264, 317, 370, 422, 477, 538,  120, 173, 216, 269, 317, 370, 422, 477, 530,
                                      96, 149, 200, 248, 298, 349, 400, 450, 502, 554 };
        static const short ky[3] = { 233, 296, 353 };
        u32 cur = mem_read32(&cpu, o[0] + 0x7c);
        for (int k = 0; k < 28 && n < max; k++) { MItem *m = &it[n++]; int row = k < 9 ? 0 : k < 18 ? 1 : 2;
            m->text = 0; m->unit = 0x7000 + k; m->grp = 0; m->sel = cur == (u32)k;
            m->x0 = kx[k] - 25; m->x1 = kx[k] + 25; m->y0 = ky[row] - 24; m->y1 = ky[row] + 24;
            m->cx = kx[k]; m->cy = ky[row]; m->area = 50 * 48; }
        return n;
    }
    if (g_ui_screen == 41) {    /* Multiplayer match settings: PLAY, WEAPON SET, MAP, TIME, KILLS, FRIENDLY FIRE, MUSIC. The labels'
                                   highlight fields don't go back to the same values once they have been selected, so the
                                   odd-one-out test lost the selected one after a move or two. The selection is the
                                   root's +0x74 (not uis_sel: while a value changes, that reads the value's own control); each row (its label and the value under it) goes from line to line. */
        static const short ry[8] = { 22, 73, 128, 185, 240, 296, 352, 414 };
        int cur = (int)mem_read32(&cpu, o[0] + 0x74); if (cur < 0 || cur > 6) return 0;
        for (int k = 0; k < 7 && n < max; k++) { MItem *m = &it[n++]; memset(m, 0, sizeof *m);
            m->text = 1; m->unit = 0x4100 + k; m->sel = cur == k;      /* (grp and lst 0: one list, worked by host_menu_follow) */
            m->x0 = 10; m->x1 = 232; m->y0 = ry[k]; m->y1 = ry[k + 1];
            m->cx = 121; m->cy = (m->y0 + m->y1) / 2; m->area = 222 * (m->y1 - m->y0); }
        return n;
    }
    memcpy(g_mo, o, sizeof(u32) * no); g_nmo = no;
    u32 lo = o[0], hi = o[0]; for (int i = 1; i < no; i++) { if (o[i] < lo) lo = o[i]; if (o[i] > hi) hi = o[i]; }
    /* texts (not the prompts' labels: those just right of a button picture) */
    extern int gxr_icon_boxes(int *, float (*)[4], int); int ik[24]; float ib[24][4]; int nib = gxr_icon_boxes(ik, ib, 24);
    for (int t = 0; t < N_NT && n < max; t++) { NoteText *q = &g_nt[t];
        if (!q->f || vi_frame - q->f > 4 || q->w < 6) continue;
        int lab = 0; for (int i = 0; i < nib; i++) if (q->x >= ib[i][2] - 4 && q->x <= ib[i][2] + 24 && fabsf(q->y + 6 - (ib[i][1] + ib[i][3]) / 2) < 12) lab = 1;
        if (lab) continue;
        if (g_ui_screen == 42 && (fabsf(q->x + q->w / 2 - 320) > 30 || q->w < 50 || q->y < 200 || q->y > 370)) continue;    /* the OSS Battle
            Report: only its centred menu lines (the stats table draws its hidden rows, clipped, over them) */
        u32 I = text_owner(q, o, no), E = 0;
        static const int order[6] = { 4, 5, 3, 2, 1, 0 };
        for (int r = 0; r < 6 && !E; r++) { u32 v = q->reg[order[r]]; if (v < lo || v > hi + 0x400) continue;
            for (int i = 1; i < no; i++) if (o[i] <= v && o[i] > E) E = o[i]; }
        if (!I && !E) continue;
        if (E) {    /* hidden: it, or the row object it sits in (the nearest object below it), faded out (+0x48 0: the
                       mission log draws the other chapters' missions every frame with their rows at 0) */
            u32 P = 0; for (int i = 1; i < no; i++) if (o[i] < E && o[i] > P) P = o[i];
            u32 cand[2] = { E, P && E - P < 0x100 ? P : 0 }; int hid = 0;
            for (int c2 = 0; c2 < 2; c2++) if (cand[c2] && mem_read32(&cpu, cand[c2] + 0x3c) == 0x3f800000u && mem_read32(&cpu, cand[c2] + 0x48) == 0) hid = 1;
            if (hid && g_ui_screen != 42) continue;    /* (42: its Detailed Battle Report line sits next to a faded row) */
        }
        MItem *m = &it[n++]; m->text = 1; m->lr = q->lr; m->unit = I ? I : E; m->key = obj_key(I, 1) ^ obj_key(E, 1) * 31;
        m->x0 = q->x - 4; m->x1 = q->x + q->w + 4; m->y0 = q->y - 3; m->y1 = q->y + q->h + 3; m->grp = (int)(q->font & 0x7fffffff);
    }
    {   /* a text drawn by other code than its group's items use, whose item also has a text drawn the usual way: not
           the item's (the pause dialog's "Abort Mission?" title lands on YES's object) */
        static u8 drop[N_NT + 64]; memset(drop, 0, sizeof drop);
        for (int a2 = 0; a2 < n; a2++) {
            int same = 0, sib = 0;
            for (int b2 = 0; b2 < n; b2++) if (b2 != a2 && it[b2].grp == it[a2].grp) {
                if (it[b2].unit != it[a2].unit && it[b2].lr == it[a2].lr) same = 1;
                if (it[b2].unit == it[a2].unit && it[b2].lr != it[a2].lr) for (int c2 = 0; c2 < n; c2++) if (it[c2].grp == it[a2].grp && it[c2].unit != it[a2].unit && it[c2].lr == it[b2].lr) sib = 1;
            }
            if (!same && sib) drop[a2] = 1;
        }
        int m2 = 0; for (int k = 0; k < n; k++) if (!drop[k]) it[m2++] = it[k];
        n = m2;
    }
    {   /* texts of different items drawn over each other: overlays not showing (a dialog's lines stacked at one place) */
        static u8 drop[N_NT + 64]; memset(drop, 0, sizeof drop);
        for (int a2 = 0; a2 < n; a2++) for (int b2 = a2 + 1; b2 < n; b2++) { MItem *p1 = &it[a2], *p2 = &it[b2];
            if (p1->unit == p2->unit) continue;
            float ox = fminf(p1->x1, p2->x1) - fmaxf(p1->x0, p2->x0), oy = fminf(p1->y1, p2->y1) - fmaxf(p1->y0, p2->y0);
            float am = fminf((p1->x1 - p1->x0) * (p1->y1 - p1->y0), (p2->x1 - p2->x0) * (p2->y1 - p2->y0));
            if (ox > 0 && oy > 0 && ox * oy > am * 0.5f) drop[a2] = drop[b2] = 1; }
        int m2 = 0; for (int k = 0; k < n; k++) if (!drop[k]) it[m2++] = it[k];
        n = m2;
    }
    /* placed objects without text of their own (pictures: labels, keys, knobs) */
    for (int i = 1; i < no && n < max; i++) {
        if (!obj_placed(o[i])) continue;
        int has = 0; for (int k = 0; k < n; k++) if (it[k].text && it[k].unit == o[i]) has = 1;
        if (has) continue;
        float ax = f_of(mem_read32(&cpu, o[i] + 8)), ay = f_of(mem_read32(&cpu, o[i] + 12));
        MItem *m = &it[n++]; m->text = 0; m->unit = o[i]; m->key = obj_key(o[i], 0);
        m->x0 = ax - 8; m->x1 = ax + 120; m->y0 = ay - 8; m->y1 = ay + 28; m->grp = (int)(0x40000000u | ent[i]);
    }
    for (int k = 0; k < n; k++) { MItem *m = &it[k]; m->cx = (m->x0 + m->x1) / 2; m->cy = (m->y0 + m->y1) / 2; m->area = (m->x1 - m->x0) * (m->y1 - m->y0); m->sel = 0; }
    { static int dbg = -1; if (dbg < 0) { dbg = getenv("MOHF_MIDBG") != NULL; }
      static u64 dl; if (dbg && vi_frame % 120 == 0 && dl != vi_frame && (dl = vi_frame)) for (int k = 0; k < n; k++) fprintf(stderr, "MI %d %s grp %08X unit %08X key %08X %.0f,%.0f\n", k, it[k].text ? "T" : "P", it[k].grp, it[k].unit, it[k].key, it[k].x0, it[k].y0); }
    if (host_mp_state() == 1)   /* the join screen: each player's box (a quarter) has a list of its own, in the same font as the others' */
        for (int k = 0; k < n; k++) if (it[k].grp >= 0) it[k].grp |= ((it[k].cx >= 320) + 2 * (it[k].cy >= 240)) << 28;
    /* each group: its units, the key most of them share, and the one odd unit (if exactly one) */
    for (int k = 0; k < n; k++) {
        int g = it[k].grp; if (g < 0) continue;
        u32 units[64], keys[64]; int nu = 0, ux[64];
        for (int q = k; q < n; q++) if (it[q].grp == g) { int f = 0; for (int u = 0; u < nu; u++) if (units[u] == it[q].unit) f = 1; if (!f && nu < 64) { units[nu] = it[q].unit; keys[nu] = it[q].key; ux[nu] = (int)it[q].x0; nu++; } }
        if (nu >= 4) {  /* texts of one font that aren't one list (Mission Log's levels and its SAVE / LOAD box): when one
                           column holds 3 or more and the rest don't line up with it, that column alone is the list */
            int bx = 0, bc = 0; for (int u = 0; u < nu; u++) { int c = 0; for (int v = 0; v < nu; v++) c += abs(ux[v] - ux[u]) <= 1; if (c > bc) { bc = c; bx = ux[u]; } }
            if (bc >= 3 && bc < nu) {
                int m2 = 0; for (int u = 0; u < nu; u++) if (abs(ux[u] - bx) <= 1) { units[m2] = units[u]; keys[m2] = keys[u]; ux[m2] = ux[u]; m2++; }
                for (int q = k; q < n; q++) if (it[q].grp == g) { int in = 0; for (int u = 0; u < m2; u++) if (units[u] == it[q].unit) in = 1; if (!in) it[q].grp = -1; }
                nu = m2;
            }
        }
        u64 chg[64]; for (int u = 0; u < nu; u++) chg[u] = key_changed(units[u], keys[u]);
        u32 maj = 0; int mc = 0; for (int u = 0; u < nu; u++) { int c = 0; for (int v = 0; v < nu; v++) c += keys[v] == keys[u]; if (c > mc) { mc = c; maj = keys[u]; } }
        u32 odd = 0; int nodd = 0;      /* the one unit whose key no other unit has (other odd keys shared by several are a different kind) */
        for (int u = 0; u < nu; u++) if (keys[u] != maj) { int c = 0; for (int v = 0; v < nu; v++) c += keys[v] == keys[u]; if (c == 1) { odd = units[u]; nodd++; } }
        int ok = nu >= 3 && nodd == 1;
        if (nu >= 3 && !ok) {   /* two or more odd ones: the one whose text colour (+0x3C..+0x44) alone stands out (Mission
                                   Log's Briefing always looks different, but is white like the rest when not selected) */
            u32 ck[64]; for (int u = 0; u < nu; u++) ck[u] = mem_read32(&cpu, units[u] + 0x3c) * 31 + mem_read32(&cpu, units[u] + 0x40) * 17 + mem_read32(&cpu, units[u] + 0x44);
            int one = -1, cnt = 0;
            for (int u = 0; u < nu; u++) { int c = 0; for (int v = 0; v < nu; v++) c += ck[v] == ck[u]; if (c == 1) { one = u; cnt++; } }
            if (cnt == 1) { int c0 = 0; for (int v = 0; v < nu; v++) c0 += ck[v] != ck[one]; if (c0 == nu - 1) { odd = units[one]; ok = 1; } }
        }
        if (nu >= 3 && !ok) {   /* two or more odd ones (an item that always looks different, as Mission Log's Briefing):
                                   once nothing has changed for 8 frames, the one that changed last is the selected one */
            int stable = 1, best = -1, ties = 0; u64 bt = 0;
            for (int u = 0; u < nu; u++) { u64 ch = chg[u]; if (vi_frame - ch < 8) stable = 0;
                if (keys[u] != maj) { if (best < 0 || ch > bt) { best = u; bt = ch; ties = 0; } else if (ch == bt) ties = 1; } }
            if (stable && best >= 0 && !ties) { odd = units[best]; ok = 1; }
        }
        if (nu == 2 && nodd == 1) {     /* two: the one flagged (+4 == 1) */
            int f0 = mem_read32(&cpu, units[0] + 4) == 1, f1 = mem_read32(&cpu, units[1] + 4) == 1;
            if (f0 != f1) { odd = f0 ? units[0] : units[1]; ok = 1; }
            else {      /* or the one glowing (+0x48, the pause dialog's YES / NO) */
                int g0 = mem_read32(&cpu, units[0] + 0x48) != 0, g1 = mem_read32(&cpu, units[1] + 0x48) != 0;
                if (g0 != g1) { odd = g0 ? units[0] : units[1]; ok = 1; }
                else {  /* or the brighter grey (+0x88..+0x90) */
                    float l0 = f_of(mem_read32(&cpu, units[0] + 0x88)), l1 = f_of(mem_read32(&cpu, units[1] + 0x88));
                    if (l0 == l0 && l1 == l1 && l0 > 0 && l1 > 0 && l0 <= 255 && l1 <= 255 && l0 != l1 &&
                        mem_read32(&cpu, units[0] + 0x88) == mem_read32(&cpu, units[0] + 0x90) && mem_read32(&cpu, units[1] + 0x88) == mem_read32(&cpu, units[1] + 0x90)) { odd = l0 > l1 ? units[0] : units[1]; ok = 1; }
                }
            }
        }
        for (int q = k; q < n; q++) if (it[q].grp == g) { it[q].sel = ok && it[q].unit == odd; it[q].grp = ok ? -2 - k : -1; it[q].lst = k; }
    }
    for (int k = 0; k < n; k++) it[k].grp = it[k].grp <= -2 ? -2 - it[k].grp : -1;
    int tsel = 0; for (int k = 0; k < n; k++) if (it[k].text && it[k].sel) tsel = 1;
    if (tsel) for (int k = 0; k < n; k++) if (!it[k].text) it[k].grp = -1;     /* a text list: the pictures are its decoration */
    { extern int gxr_widescreen; extern float gxr_hud_map(float, float, float);
      if (gxr_widescreen && g_in_level) for (int k = 0; k < n; k++) {   /* in a level, widescreen: placed as the HUD is (as the pause items, host_menu_hit) */
          float lo = it[k].x0 / 320 - 1, hi = it[k].x1 / 320 - 1;
          it[k].x0 = (gxr_hud_map(lo, lo, hi) + 1) * 320; it[k].x1 = (gxr_hud_map(hi, lo, hi) + 1) * 320; it[k].cx = (it[k].x0 + it[k].x1) / 2; } }
    return n;
}
int host_menu_axis(void) { return menu_axis; }
int host_menu_hit(float x, float y)
{
    extern int gxr_widescreen; extern int last_copy[4];
    { extern int menu_exit_hit(float, float); if (menu_exit_hit(x, y)) return 40 + PK_B; }   /* the main menu's EXIT TO DESKTOP prompt (menu.c) */
    if (last_copy[3] > 0) y = y * last_copy[3] / 480.f;     /* into the EFB's pixels, as the game draws (the front end's picture is 448 high, shown at full height) */
    int where = host_hint_where();
    if (where == 1) for (int k = 0; k < 2; k++) {
        float x0 = g_pitem[k][0], x1 = x0 + g_pitem[k][2], y0 = g_pitem[k][1] - 4, y1 = y0 + g_pitem[k][3] + 8;
        if (gxr_widescreen) { extern float gxr_hud_map(float, float, float); float lo = x0 / 320 - 1, hi = x1 / 320 - 1; x0 = (gxr_hud_map(lo, lo, hi) + 1) * 320; x1 = (gxr_hud_map(hi, lo, hi) + 1) * 320; }   /* as drawn (gxr_hud_map) */
        if (x >= x0 - 6 && x < x1 + 6 && y >= y0 && y < y1) return k;
    }
    if (0 && g_ui_screen == 15 && vi_frame - g_list_seen < 6) for (int k = 0; k < 4; k++) {     /* 20.. : the end-of-level list (now the generic text items below: its items vary, and the game's own selection is known there) */
        float x0 = g_litem[k][0], x1 = x0 + g_litem[k][2], y0 = g_litem[k][1] - 6, y1 = y0 + g_litem[k][3];
        if (gxr_widescreen) { extern float gxr_hud_map(float, float, float); float lo = x0 / 320 - 1, hi = x1 / 320 - 1; x0 = (gxr_hud_map(lo, lo, hi) + 1) * 320; x1 = (gxr_hud_map(hi, lo, hi) + 1) * 320; }   /* as drawn (gxr_hud_map) */
        if (x >= x0 - 8 && x < x1 + 8 && y >= y0 && y < y1) return 20 + k;
    }
    /* the button prompts: the pictures the renderer saw (gxr_icon_boxes), each with the label drawn just right of it */
    {
        extern int gxr_icon_boxes(int *, float (*)[4], int);
        int kind[24]; float bx[24][4]; int n = gxr_icon_boxes(kind, bx, 24), hl_h = 0, hl_v = 0;
        for (int i = 0; i < n; i++) { if (kind[i] == PK_HLEFT || kind[i] == PK_HRIGHT) hl_h = 1; if (kind[i] == PK_HUP || kind[i] == PK_HDOWN) hl_v = 1; }
        if (hl_h != hl_v) { menu_axis = hl_v; menu_axis_known = 1; } else menu_axis_known = 0;
        for (int i = 0; i < n; i++) if (kind[i] == PK_PAGE && bx[i][2] - bx[i][0] > 100 && bx[i][3] - bx[i][1] > 100) {   /* a journal page: its A / B and their labels */
            float px = (x - bx[i][0]) * 640 / (bx[i][2] - bx[i][0]), py = (y - bx[i][1]) * 448 / (bx[i][3] - bx[i][1]);
            if (py >= 380 && py < 416) { if (px >= 184 && px < 320) return 40 + PK_A; if (px >= 355 && px < 490) return 40 + PK_B; }
        }
        for (int i = 0; i < n; i++) {
            if (kind[i] >= PK_HUP || bx[i][2] - bx[i][0] > 80) continue;
            float x0 = bx[i][0], y0 = bx[i][1], x1 = bx[i][2], y1 = bx[i][3], cy = (y0 + y1) / 2, lx1 = x1;
            for (int t = 0; t < 48; t++) { NoteText *q = &g_nt[t];
                if (!q->f || vi_frame - q->f > 6) continue;
                if (q->x >= x1 - 4 && q->x <= x1 + 24 && fabsf(q->y + 6 - cy) < 12 && q->x + q->w > lx1) lx1 = q->x + q->w; }
            if (y < y0 - 2 || y >= y1 + 2 || x < x0 - 2 || x >= lx1 + 4) continue;
            if (kind[i] >= PK_DPAD) {
                if (x >= x1) return 50 + (menu_axis ? 1 : 3);          /* the label: the next item */
                float dx = x - (x0 + x1) / 2, dy = y - cy;
                return fabsf(dx) > fabsf(dy) ? (dx < 0 ? 52 : 53) : (dy < 0 ? 50 : 51);
            }
            return 40 + kind[i];
        }
    }
    if (!g_in_level && spots_screen() && uis_sel() >= 0)
        for (int i = 0; i < N_SPOTS; i++) { const MenuSpot *m = &spots[i];
            if (m->screen == g_ui_screen && x >= m->x0 && x < m->x1 && y >= m->y0 && y < m->y1) {
                if (g_ui_screen == 0 && y >= 52 && y < 104 && x >= 150 && x < 345) break;     /* the sign, below */
                return 100 + m->item; } }
    if (where == 2 && y >= 52 && y < 104) {
        float x0 = 150, x1 = 345;   /* the main menu is shown 4:3 */
        float aw = (x1 - x0) * 0.14f;
        if (x >= x0 && x < x0 + aw) return 10; if (x >= x1 - aw && x < x1) return 12; if (x >= x0 && x < x1) return 11;
    }
    /* a text item of the screen (a list's entry) or a placed picture item: 300 it is the selected one, 301..304 the way
       to go to it (up, down, left, right) from the selected one */
    if (!g_player_frame_recent()) {
        static MItem it[N_NT + 64]; int n = menu_items(it, N_NT + 64), hit = -1;
        {   /* over a text whose list has no clear selection right now (its highlight is still fading from one item to
               the next): nothing yet, rather than a picture behind it */
            int tin = 0, tok = 0;
            for (int k = 0; k < n; k++) { MItem *m = &it[k]; if (!m->text || x < m->x0 || x >= m->x1 || y < m->y0 || y >= m->y1) continue; tin = 1; if (m->grp >= 0) tok = 1; }
            if (tin && !tok) return -1;
        }
        for (int k = 0; k < n; k++) { MItem *m = &it[k]; if (m->grp < 0) continue;
            if (x >= m->x0 && x < m->x1 && y >= m->y0 && y < m->y1) {     /* texts before pictures (a picture group shows up while a text list's highlight fades), then the selected one, then the smallest */
                if (hit < 0 || (m->text && !it[hit].text) || (!!m->text == !!it[hit].text && (m->sel || (m->area < it[hit].area && !it[hit].sel)))) hit = k; } }
        if (hit < 0) return -1;
        MItem *h = &it[hit]; g_text_target = h->unit; g_text_is_text = h->text;
        if (h->sel) { g_text_selown = h->unit; return 300; }
        int best = -1; float bd = 1e9f;                 /* the group's selected item, nearest */
        for (int k = 0; k < n; k++) if (it[k].sel && it[k].grp == h->grp) { float d = fabsf(it[k].cy - h->cy) * 3 + fabsf(it[k].cx - h->cx); if (d < bd) { bd = d; best = k; } }
        if (best < 0) return -1;
        g_text_selown = it[best].unit;
        float dx = h->cx - it[best].cx, dy = h->cy - it[best].cy;
        /* how many presses: the group's other items on the way there, the hovered one included (one entry per unit) */
        int vert = fabsf(dy) >= 4 && fabsf(dy) * 2 >= fabsf(dx), steps = 0; u32 seen[64]; int ns = 0;
        for (int k = 0; k < n; k++) { MItem *m = &it[k]; if (m->grp != h->grp || m->unit == it[best].unit) continue;
            int dup = 0; for (int q = 0; q < ns; q++) if (seen[q] == m->unit) dup = 1; if (dup || ns >= 64) continue; seen[ns++] = m->unit;
            if (vert) { float lo = dy < 0 ? h->cy : it[best].cy, hi = dy < 0 ? it[best].cy : h->cy;
                if (fabsf(m->cx - h->cx) < 120 && m->cy >= lo - 1 && m->cy <= hi + 1 && fabsf(m->cy - it[best].cy) > 3) steps++; }
            else { float lo = dx < 0 ? h->cx : it[best].cx, hi = dx < 0 ? it[best].cx : h->cx;
                if (fabsf(m->cy - h->cy) < 12 && m->cx >= lo - 1 && m->cx <= hi + 1 && fabsf(m->cx - it[best].cx) > 3) steps++; } }
        g_text_steps = steps < 1 ? 1 : steps > 30 ? 30 : steps;
        if (menu_axis_known && !menu_axis && !it[best].text && fabsf(dy) > 8) { g_text_steps = 1; return 304; }   /* a left/right carousel of pictures: around */
        if (vert) return dy < 0 ? 301 : 302;
        return dx < 0 ? 303 : 304;
    }
    return -1;
}
int host_menu_sel(void) { int w = host_hint_where(); if (w == 1) return g_psel; if (g_ui_screen == 15) return g_lsel; return spots_screen() ? uis_sel() : g_lsel; }
/* walking the highlight to a hovered (or clicked) text item, one call per pad poll: the presses it takes (counted from
   the items on the way, host_menu_hit's g_text_steps) go out back to back, 2 polls held and 2 released (the game takes a
   press every other frame). Used for picture items; text lists use host_menu_follow. Then it rests and checks: if the highlight isn't there yet (an item it
   didn't count), it goes again, at most 3 times for one target. hit: host_menu_hit at the cursor; click: a click on a text
   item now; moving: the mouse moved lately. Returns the button to hold this poll: 1 up, 2 down, 3 left, 4 right, 5 A. */
static int picked; static float pkx, pky;      /* a menu item was just picked here: no hover until the mouse moves (host_menu_follow / walk) */
/* the text list under x,y (the game's 640x480): its items in order along it (top to bottom, or left to right), *ti the
   hovered one, *si the selected one (-1: not clear right now, a highlight fading), *vert its direction, *gid which list */
static int menu_list_at(float x, float y, int *ti, int *si, int *vert, u32 *gid, float *pos)
{
    extern int last_copy[4];
    if (last_copy[3] > 0) y = y * last_copy[3] / 480.f;
    if (g_player_frame_recent()) return 0;
    static MItem it[N_NT + 64]; int n = menu_items(it, N_NT + 64), h = -1;
    for (int k = 0; k < n; k++) { MItem *m = &it[k]; if (!m->text || m->lst < 0) continue;
        if (x >= m->x0 && x < m->x1 && y >= m->y0 && y < m->y1 && (h < 0 || m->area < it[h].area)) h = k; }
    if (h < 0) return 0;
    u32 un[64]; float ux[64], uy[64]; int us[64], nu = 0;
    for (int k = 0; k < n; k++) { MItem *m = &it[k]; if (m->lst != it[h].lst) continue;
        int f = -1; for (int u = 0; u < nu; u++) if (un[u] == m->unit) f = u;
        if (f < 0 && nu < 64) { f = nu++; un[f] = m->unit; ux[f] = m->cx; uy[f] = m->cy; us[f] = 0; }
        if (f >= 0 && m->grp >= 0 && m->sel) us[f] = 1; }
    if (nu < 2) return 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int u = 0; u < nu; u++) { if (ux[u] < x0) x0 = ux[u]; if (ux[u] > x1) x1 = ux[u]; if (uy[u] < y0) y0 = uy[u]; if (uy[u] > y1) y1 = uy[u]; }
    int v = y1 - y0 >= x1 - x0;
    for (int a = 1; a < nu; a++) for (int b = a; b > 0; b--) {      /* in order along the list */
        float ka = v ? uy[b] : ux[b], kb = v ? uy[b - 1] : ux[b - 1]; if (ka >= kb) break;
        u32 tu = un[b]; un[b] = un[b - 1]; un[b - 1] = tu; float tf = ux[b]; ux[b] = ux[b - 1]; ux[b - 1] = tf; tf = uy[b]; uy[b] = uy[b - 1]; uy[b - 1] = tf;
        int ti2 = us[b]; us[b] = us[b - 1]; us[b - 1] = ti2; }
    *ti = -1; *si = -1;
    for (int u = 0; u < nu; u++) { if (un[u] == it[h].unit) *ti = u; if (us[u]) *si = u; }
    *vert = v; *gid = un[0] * 31 + (u32)nu; *pos = ux[0] + uy[0] + ux[nu - 1] + uy[nu - 1];   /* moves while the list slides in */
    return *ti >= 0;
}
/* the mouse in a text list, one call per pad poll: the highlight follows the cursor item by item as it moves, one press
   at a time as fast as the game takes them (1 poll held, 1 released), counting from where the presses have put it (so
   it doesn't wait for the highlight's fade to read it back), and checked against the screen once things are quiet.
   A click picks the item once the highlight is on it. Returns the button to hold this poll (1 up 2 down 3 left 4 right
   5 A), or -1: not a text list here (the caller uses host_menu_walk). */
int host_menu_follow(float x, float y, int click, int moving)
{
    #define MS(v) ((u64)CPU_HZ / 1000 * (v))
    static u32 cg; static int pred = -1, btn, a_hold, a_btn = 5; static float wx, wy, lpos;
    static u64 t_rel, t_next, t_press, live_until, want_until, settle_until;   /* all in game time: polls can come many times a frame when uncapped */
    if (a_hold) { if (cycles < t_rel) return a_btn; a_hold = 0; }
    if (cycles < t_rel) return btn;                     /* a press: held 2 frames' time, then released as long */
    if (cycles < t_next) return 0;
    if (moving) live_until = cycles + MS(2500);
    if (picked) { if (fabsf(x - pkx) + fabsf(y - pky) > 4) picked = 0; else live_until = 0; }   /* after a pick: hover again once the mouse moves */
    float px = x, py = y; if (click) { want_until = cycles + MS(2000); wx = x; wy = y; live_until = cycles + MS(2500); }
    int want = cycles < want_until, live = cycles < live_until;
    if (want) { px = wx; py = wy; }
    int ti, si, vert; u32 gid; float pos;
    if (!menu_list_at(px, py, &ti, &si, &vert, &gid, &pos)) { if (want && !click) return 0; want_until = 0; return -1; }
    if (gid != cg) { cg = gid; pred = si; settle_until = cycles + MS(70 + host_net_lag_ms()); }
    if (fabsf(pos - lpos) > 0.5f) settle_until = cycles + MS(70);   /* the list is still sliding in: wait for it */
    lpos = pos;
    if (cycles < settle_until) return 0;
    if (si >= 0 && cycles > t_press + MS(350) && si != pred) pred = si;     /* quiet a while: trust the screen */
    if (pred < 0) { pred = si; if (pred < 0) return 0; }
    if ((want || live) && ti != pred) {
        int d = ti > pred ? 1 : -1; pred += d; t_press = cycles; t_rel = cycles + MS(30); t_next = t_rel + MS(25);
        btn = vert ? (d > 0 ? 2 : 1) : (d > 0 ? 4 : 3);
        static int lg = -1; if (lg < 0) lg = getenv("MOHF_SELLOG") != NULL;
        if (lg) fprintf(stderr, "FOLLOW [%6.2fs] scr %d to %d (now %d, read %d) want %d live %d\n", cycles / (double)CPU_HZ, g_ui_screen, ti, pred, si, want, live);
        return btn;
    }
    if (want && ti == pred && (si == ti || si < 0)) {   /* picked: hover waits for the mouse to move again */
        want_until = 0; live_until = 0; a_hold = 1; t_press = cycles; t_rel = cycles + MS(50); t_next = t_rel + MS(25); picked = 1; pkx = x; pky = y;
        static int lg2 = -1; if (lg2 < 0) lg2 = getenv("MOHF_SELLOG") != NULL; if (lg2) fprintf(stderr, "FOLLOW [%6.2fs] pick %d\n", cycles / (double)CPU_HZ, ti);
        a_btn = g_ui_screen == 41 && ti > 0 ? 4 : 5;    /* match settings: a click on a setting steps its value (right); A only works on PLAY */
        return a_btn; }
    return 0;
    #undef MS
}
int host_menu_walk(float x, float y, int hit, int click, int moving)
{
    static int pend, dir, ph, rest, tries, live, want, a_hold, post; static float wx, wy; static u32 tgt;
    if (a_hold > 0) return a_hold-- > 1 ? 5 : 0;
    if (click) { if (hit == 300) { a_hold = 3; want = 0; pend = 0; picked = 1; pkx = x; pky = y; return 5; } if (hit > 300 && hit < 305) { want = 180; wx = x; wy = y; live = 150; } }
    if (moving) live = 150; else if (live > 0) live--;
    if (picked) { if (fabsf(x - pkx) + fabsf(y - pky) > 4) picked = 0; else live = 0; }
    if (want > 0) want--;
    if (pend > 0) {                                      /* 30 ms held, 25 released (game time: polls can come many times a frame) */
        static u64 t_rel, t_next;
        if (ph == 0) { ph = 1; t_rel = cycles + (u64)CPU_HZ * 30 / 1000; t_next = t_rel + (u64)CPU_HZ * 25 / 1000; }
        if (cycles < t_rel) return dir;
        if (cycles < t_next) return 0;
        ph = 0; if (--pend == 0) { rest = 6 + host_net_lag_ms() / 17; post = 60; }
        return 0;
    }
    if (rest > 0) { rest--; return 0; }
    int th = want > 0 ? host_menu_hit(wx, wy) : hit;
    if (th >= 300 && g_text_is_text) return 0;          /* texts are host_menu_follow's (this one moves only between pictures) */
    if (post > 0) post--;
    if (g_text_target != tgt) { tgt = g_text_target; tries = 0; }
    if (th == 300) { if (want > 0) { want = 0; a_hold = 3; picked = 1; pkx = x; pky = y; return 5; } return 0; }
    if (th > 300 && th < 305 && (want > 0 || live > 0) && tries < 3) { dir = th - 300; pend = g_text_steps; ph = 0; tries++;
        static int lg = -1; if (lg < 0) lg = getenv("MOHF_SELLOG") != NULL;
        if (lg) fprintf(stderr, "WALK [%6.2fs] text %d scr %d dir %d steps %d try %d at %.0f,%.0f tgt %08X from %08X\n", cycles / (double)CPU_HZ, g_text_is_text, g_ui_screen, dir, pend, tries, want > 0 ? wx : x, want > 0 ? wy : y, g_text_target, g_text_selown); }
    return 0;
}
int host_menu_toggle(void) { return g_ui_screen == 37; }   /* the spots are a switch's two ends: no hover, a click on the other end presses A */
int host_menu_count(void) { int n = 0; for (int i = 0; i < N_SPOTS; i++) if (spots[i].screen == g_ui_screen && spots[i].item + 1 > n) n = spots[i].item + 1; return n; }
void host_menu_field(void)
{
    static int on = -1; if (on < 0) on = getenv("MOHF_SELLOG") != NULL; if (!on) return;
    extern int last_copy[4];
    if (vi_frame % 120 == 0) {   /* the button pictures seen, and what the mouse would hit across the prompt row */
        extern int gxr_icon_boxes(int *, float (*)[4], int); int kind[24]; float bx[24][4]; int n = gxr_icon_boxes(kind, bx, 24);
        for (int i = 0; i < n; i++) fprintf(stderr, "ICON [%6.2fs] kind %d %.0f,%.0f..%.0f,%.0f\n", cycles / (double)CPU_HZ, kind[i], bx[i][0], bx[i][1], bx[i][2], bx[i][3]);
        if (spots_screen()) { fprintf(stderr, "SPOTS: sel %d n %d axis %d:", host_menu_sel(), host_menu_count(), menu_axis);
            float H = last_copy[3] > 0 ? last_copy[3] : 480;
            for (int i = 0; i < N_SPOTS; i++) if (spots[i].screen == g_ui_screen) fprintf(stderr, " %d->%d", spots[i].item, host_menu_hit((spots[i].x0 + spots[i].x1) / 2.f, (spots[i].y0 + spots[i].y1) / 2.f * 480.f / H));
            fprintf(stderr, "\n"); }
        {   /* the selectable things: box, group, selected, and what the mouse would do on each */
            static MItem it[N_NT + 64]; int ni = menu_items(it, N_NT + 64); float H = last_copy[3] > 0 ? last_copy[3] : 480;
            for (int k = 0; k < ni; k++) { MItem *m = &it[k]; if (m->grp < 0) continue;
                const char *nm = ""; if (m->text) for (int t = 0; t < N_NT; t++) if (g_nt[t].f && vi_frame - g_nt[t].f <= 4 && fabsf(g_nt[t].x - 4 - m->x0) < 0.1f && fabsf(g_nt[t].y - 3 - m->y0) < 0.1f) { nm = g_nt[t].s; break; }
                fprintf(stderr, "ITEM [%6.2fs] scr %d g%d %s \"%.20s\" %.0f,%.0f..%.0f,%.0f unit %08X sel %d hit %d\n", cycles / (double)CPU_HZ, g_ui_screen, m->grp, m->text ? "T" : "P", nm,
                        m->x0, m->y0, m->x1, m->y1, m->unit, m->sel, host_menu_hit(m->cx, m->cy * 480.f / H)); }
        }
        if (n) { fprintf(stderr, "HITS:"); for (int i = 0; i < n; i++) if (kind[i] < PK_HUP) { float cy = (bx[i][1] + bx[i][3]) / 2; for (float x = bx[i][0] - 4; x < bx[i][2] + 80; x += 8) fprintf(stderr, " %.0f:%d", x, host_menu_hit(x, cy * 480.f / (last_copy[3] > 0 ? last_copy[3] : 480))); fprintf(stderr, " |"); } fprintf(stderr, "\n"); }
    }
    static int ls = -2, lsc = -2; static u32 lc;
    u32 c = uis_ctrl(); int s = uis_sel();
    if (s != ls || c != lc || g_ui_screen != lsc) { fprintf(stderr, "SEL [%6.2fs] screen %d ctrl %08X sel %d\n", cycles / (double)CPU_HZ, g_ui_screen, c, s); ls = s; lc = c; lsc = g_ui_screen; }
}
void host_quit(void) { g_quit = 1; }     /* Exit to Desktop (menu.c): the same as the window's close button */
int host_in_gameplay(void) { extern int menu_active(void); return vi_frame - g_player_frame < 6 && !menu_active(); }
/* event counters for debugging (native/inject_native.txt) */
u64 host_counts[16];
/* After a level, CONTINUE on the statistics screen (14) opened the "Save / Continue / Replay Level / Return to War Room"
   list (15) and its "Continue without saving?" question. With the auto-save on, the game's own save
   (CShellMenu::MemoryCardSaveGame, the way the menu scripts call it) runs right here instead, before UISInternalLoadScreen
   (800889A0) starts, over the save in use or a new one; then the main menu (0) is loaded, as Return to War Room -> Yes
   does. Quitting a mission (Abort Mission? -> YES) has no statistics screen: the game restarts its front end with the list
   as the first screen, so that is caught where the front end has picked its first screen (800E785C in
   CShellMenu::ShellInit, the number in r26).
   If the save fails, or the auto-save is off, the list still comes up: it is the only way to save by hand.
   Returns 1 when the CPU was sent to the save; it comes back to `entry` with the call's arguments put back. */
static int g_to_menu;
void host_screen_activate(CPUState *c)       /* 80087B50, UISInternalActivateScreen: the menu script then activates 15 by number */
{
    if (g_to_menu && (c->gpr[6] & 0xFFFF) == 15) c->gpr[6] = 0;
    g_to_menu = 0;
}
int host_screen_load(CPUState *c, u32 entry)
{
    extern int menu_autosave(void); extern void menu_toast(const char *);
    static int saving; static u32 r[6], lr;
    if (saving && c->lr == entry) {
        int ok = (int)c->gpr[3]; saving = 0;
        for (int i = 0; i < 6; i++) c->gpr[3 + i] = r[i];
        c->lr = lr;
        menu_toast(ok ? "PROGRESS SAVED" : "AUTO-SAVE FAILED");
        fprintf(stderr, "auto-save: done (%d)%s\n", ok, ok ? ", to the main menu" : "");
        if (ok && entry == 0x800E785Cu) c->gpr[26] = 0;
        else if (ok) { c->gpr[5] = 0; g_to_menu = 1; }
        return 0;
    }
    if (saving || !menu_autosave()) return 0;
    if (entry == 0x800E785Cu ? c->gpr[26] != 15 : (c->gpr[5] & 0xFFFF) != 15 || (c->gpr[7] & 0xFFFF) != 14) return 0;
    char name[40]; int id = mc_autosave_target(name, sizeof name);
    if (!name[0]) snprintf(name, sizeof name, "Autosave");
    /* the name goes into a debug message's text (never shown) as the game expects a string in its memory */
    u32 buf = 0x801765F8u; for (int k = 0; k < 31; k++) { mem_write8(c, buf + k, (u8)name[k]); if (!name[k]) break; } mem_write8(c, buf + 31, 0);
    fprintf(stderr, "auto-save: save %d \"%s\"\n", id, name);
    for (int i = 0; i < 6; i++) r[i] = c->gpr[3 + i];
    lr = c->lr; saving = 1;
    c->gpr[3] = 0x80195090u; c->gpr[4] = 0; c->gpr[5] = (u32)id; c->gpr[6] = buf; c->lr = entry; c->pc = 0x800E4C9Cu;
    return 1;
}
void host_uilog(CPUState *c, int k)                 /* MOHF_UILOG=1: UIS calls with their first arguments */
{
    if (k == 4) { g_ui_screen = (int)c->gpr[5]; g_uis = c->gpr[3]; }   /* InternalLoadScreen: which shell screen (0 = the main menu), the UIS object */
    if (k == 4) { extern volatile int mohf_ws_off; g_in_level = 0; mohf_ws_off = 1; }
    /* the GameCube controller-scheme screens: Options > Controller (11) goes back at once and opens the PC button
       settings instead; the scheme pick at a first new game (39: a choice, then a page showing it) takes the default (the
       layout the PC bindings follow), unseen */
    if (k == 4 && c->gpr[5] == 11) g_redirect_at = cycles + CPU_HZ / 6;
    if (k == 4) g_pick_at = c->gpr[5] == 39 && !g_net ? cycles + CPU_HZ / 6 : 0;
    if (k == 2 && c->gpr[6] != 39) g_pick_at = 0;
    if (k == 4) g_lsel = 0;                          /* a list starts on its first item */
    static int on = -1; if (on < 0) on = getenv("MOHF_UILOG") != NULL; if (!on) return;
    static const char *const nm[] = { "UISLoadScreen", "UISSetScreenActive", "ActivateScreen", "ActivateControl", "InternalLoadScreen", "UISProcessEvent" };
    if (k == 5 && on < 2) return;
    fprintf(stderr, "UI [%6.2fs] %-18s r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X r8 %08X lr %08X\n", cycles / (double)CPU_HZ, nm[k], c->gpr[3], c->gpr[4], c->gpr[5], c->gpr[6], c->gpr[7], c->gpr[8], c->lr);
}
void host_report(CPUState *c)                       /* MOHF_REPORT=1: the game's debug printf / OSReport (format and the first args) */
{
    static int on = -1; if (on < 0) on = getenv("MOHF_REPORT") != NULL; if (!on) return;
    char f[256]; int i; for (i = 0; i < 255; i++) { f[i] = (char)mem_read8(c, c->gpr[3] + i); if (!f[i]) break; } f[i] = 0;
    for (char *p = f; *p; p++) if (*p == '\n') *p = ' ';
    fprintf(stderr, "REPORT [%6.2fs] %s  | %08X %08X %08X\n", cycles / (double)CPU_HZ, f, c->gpr[4], c->gpr[5], c->gpr[6]);
}
/* Sound bank header parse (EA SNDI): the two parsers (8015E3A4: header pointer at 0(r3); 8015F120: header in r5) are
   noted on entry, so that when the tag reader runs off the end of RAM (the guard at 8015E29C) the log says which header
   it was, who asked for it and what the DVD was doing. MOHF_SNDLOG=1 also logs every parse. */
static u32 snd_start, snd_lr, snd_stack[8]; static int snd_kind; static u64 snd_t; static int snd_fires;
void host_sndparse(CPUState *c, int kind)
{
    snd_kind = kind; snd_lr = c->lr; snd_t = cycles;
    snd_start = kind == 0 ? mem_read32(c, c->gpr[3]) : c->gpr[5];
    u32 sp = c->gpr[1];
    for (int i = 0; i < 8; i++) { snd_stack[i] = 0; if (sp < 0x80000000u || sp >= 0x81800000u) continue; u32 nx = mem_read32(c, sp); snd_stack[i] = (nx >= 0x80000000u && nx < 0x81800000u) ? mem_read32(c, nx + 4) : 0; if (nx <= sp) sp = 0; else sp = nx; }
    static int on = -1; if (on < 0) on = getenv("MOHF_SNDLOG") != NULL;
    if (on) fprintf(stderr, "SND [%7.3fs] parse%d hdr %08X lr %08X | %08X %08X\n", cycles / (double)CPU_HZ, kind, snd_start, snd_lr, snd_start - 0x80000000u < c->ram_size ? mem_read32(c, snd_start) : 0, snd_start + 4 - 0x80000000u < c->ram_size ? mem_read32(c, snd_start + 4) : 0);
}
void host_sndguard(CPUState *c, u32 pos)
{
    snd_fires++; if (snd_fires > 12) return;
    fprintf(stderr, "SNDGUARD [%7.3fs] tag reader at %08X (outside RAM), info %08X, lr %08X; parse%d of header %08X began %.3f s ago, lr %08X, stack",
            cycles / (double)CPU_HZ, pos, c->gpr[3], c->lr, snd_kind, snd_start, (cycles - snd_t) / (double)CPU_HZ, snd_lr);
    for (int i = 0; i < 8 && snd_stack[i]; i++) fprintf(stderr, " %08X", snd_stack[i]);
    fprintf(stderr, "\nSNDGUARD   header bytes:");
    for (int i = 0; i < 32; i++) { u32 a = snd_start + i; fprintf(stderr, " %02X", a - 0x80000000u < c->ram_size ? mem_read8(c, a) : 0xEE); }
    fprintf(stderr, "\nSNDGUARD   recent DVD reads:");
    for (int i = 0; i < 16; i++) { int k = (di_hn + i) & 15; if (!di_hist_t[k]) continue; fprintf(stderr, "\n     %.3f s: %08X %08X %08X -> %08X", di_hist_t[k] / (double)CPU_HZ, di_hist[k][0], di_hist[k][1], di_hist[k][2], di_hist[k][3]); }
    fprintf(stderr, "\n");
}
int host_test_save(CPUState *c)                    /* MOHF_TEST_SAVE=<seconds>: one game save at that time (inject_native.txt) */
{
    {   /* MOHF_TEST_ENDLEVEL=<seconds>: what the level script's EndLevel (BIFunc_EndLevel) does, as a success, for tests */
        static int est; static double eat = -1; static u32 elr;
        if (eat < 0) { const char *e = getenv("MOHF_TEST_ENDLEVEL"); eat = e ? atof(e) : 0; }
        if (eat > 0 && est == 1) { est = 2; c->lr = elr;
            mem_write8(c, 0x80195090u + 15, 1); mem_write32(c, c->gpr[13] - 29376u, mem_read32(c, c->gpr[13] - 29376u) | 1);
            fprintf(stderr, "test: level ended (success)\n"); return 0; }
        if (eat > 0 && !est && cycles >= (u64)(eat * CPU_HZ)) { est = 1; elr = c->lr; c->lr = 0x8001BA5Cu; c->pc = 0x80058CCCu; return 1; }
    }
    static int st; static double at = -1; static u32 lr, r3;
    if (at < 0) { const char *e = getenv("MOHF_TEST_SAVE"); at = e ? atof(e) : 0; }
    if (at <= 0) return 0;               /* off */
    if (st == 1) { st = 2; fprintf(stderr, "test: save returned %d\n", (int)c->gpr[3]); c->lr = lr; c->gpr[3] = r3; return 0; }
    if (st || cycles < (u64)(at * CPU_HZ)) return 0;
    st = 1; lr = c->lr; r3 = c->gpr[3]; fprintf(stderr, "test: saving the game\n");
    c->gpr[3] = 0x80195090u; c->gpr[4] = 0; c->gpr[5] = 1; c->gpr[6] = 0x80178DB8u; c->lr = 0x8001BA5Cu; c->pc = 0x800E4C9Cu;
    return 1;
}
void host_count(int i) { host_counts[i & 15]++; }
void host_dump16(const char *what, CPUState *c, u32 a, int n)
{
    fprintf(stderr, "%s %08X (%.2fs):", what, a, cycles / (double)CPU_HZ);
    for (int i = 0; i < n; i++) fprintf(stderr, "%s%04X", i % 16 ? " " : "\n   ", mem_read16(c, a + 2 * i));
    fprintf(stderr, "\n");
}
