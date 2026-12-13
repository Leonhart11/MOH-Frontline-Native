/* The enhancement hooks the recompiled code calls (kit/module-src/mod), as neutral defaults for the
 * headless host. */
double mohf_fov(void) { return 1.0; }
/* the mouse: only online (as in mohf_mouse.c), for matches between a Windows and a headless build */
volatile int mohf_mouse_gate = 1;
volatile int mohf_net_mouse; volatile float mohf_net_yaw, mohf_net_pitch, mohf_net_zoom = 0.5f, mohf_net_notches; double (*mohf_tan)(double);
float mohf_fov_scale(float f)
{
    if (!mohf_net_mouse || !(f > 0.5f && f < 170.0f)) return 1.0f;
    const float k = 3.14159265f / 360.0f; float s = (float)mohf_tan(f * k) / (float)mohf_tan(35.0f * k);
    return s < 0.02f ? 0.02f : s > 1.5f ? 1.5f : s;
}
static int nm(void) { return mohf_net_mouse && mohf_mouse_gate; }
float mohf_mouse_pitch(void) { return nm() ? mohf_net_pitch : 0; } float mohf_mouse_yaw(void) { return nm() ? mohf_net_yaw : 0; }
float mohf_mouse_zoom_pitch(void) { return nm() ? mohf_net_pitch * mohf_net_zoom : 0; } float mohf_mouse_zoom_yaw(void) { return nm() ? mohf_net_yaw * mohf_net_zoom : 0; }
float mohf_scope_wheel(float fov) { return fov; }
void mohf_mouse_poll(float *y, float *p, int *w, float *z) { *y = *p = 0; *w = 0; *z = 0.5f; }
int mohf_crosshair(void) { return 0; } int mohf_mouse_direct(void) { return nm(); }
volatile int mohf_ws_off; int mohf_widescreen_setting(void); int mohf_widescreen(void) { return mohf_widescreen_setting() && !mohf_ws_off; }
int mohf_widescreen_setting(void) { static int v = -1; if (v < 0) { extern char *getenv(const char *); const char *e = getenv("MOHF_WIDESCREEN"); v = e && e[0] == '1'; } return v; }
#ifndef MOHF_HAVE_MUSIC     /* the headless build can include the HQ music (kit/module-src/mod/mohf_music.c) */
void mohf_music_block(unsigned int a, const unsigned int *w, unsigned int n) { (void)a; (void)w; (void)n; }
void mohf_music_dec_begin(unsigned int a, unsigned int b, unsigned int c) { (void)a; (void)b; (void)c; }
const unsigned int *mohf_music_dec_end(unsigned int a, unsigned int b, unsigned int *c) { (void)a; (void)b; (void)c; return 0; }
void mohf_music_pre(unsigned int a, unsigned int b, unsigned int c) { (void)a; (void)b; (void)c; }
int mohf_music_fixpre(unsigned int a, unsigned int *b, unsigned int *c) { (void)a; (void)b; (void)c; return 0; }
int mohf_music_rsf(unsigned int n, unsigned int a, unsigned int i, unsigned int f, unsigned int s, const unsigned int *b, unsigned int c, float *o) { (void)n; (void)a; (void)i; (void)f; (void)s; (void)b; (void)c; (void)o; return 0; }
#endif
void mohf_prof_frame(const volatile unsigned int *pc) { (void)pc; }
void mohf_scope_debug(unsigned int cls) { (void)cls; }

/* the uncapped frame rate: kit/module-src/mod/mohf_frame.c when the headless build includes it (-DMOHF_HAVE_FRAME) */
#ifndef MOHF_HAVE_FRAME
double mohf_uncap_dt(unsigned int tbl) { (void)tbl; return 1.0; }
int mohf_get_midcopy(void) { return 0; } void mohf_set_midcopy(int v) { (void)v; }
int mohf_uncap_active(void) { return 0; } unsigned mohf_uncap_frame_no(void) { return 0; } unsigned mohf_uncap_left(unsigned t) { (void)t; return 0; } void mohf_uncap_slow(double s) { (void)s; } void mohf_uncap_limit(double f, double s) { (void)f; (void)s; } int mohf_uncap_limited(void) { return 0; } void mohf_uncap_set_enabled(int on) { (void)on; }
int mohf_uncap_enabled(void) { return 0; } int mohf_uncap_enter(unsigned int lr) { (void)lr; return 0; }
int mohf_uncap_hold(unsigned int tbl) { (void)tbl; return 0; }
long long mohf_uncap_timesync(unsigned int tbl) { (void)tbl; return 0; }
unsigned int mohf_uncap_int(int slot, double dt) { (void)slot; return (unsigned)dt; } unsigned int mohf_uncap_ticks(void) { return 1; } double mohf_uncap_progress(void) { return 0.0; }
void mohf_uncap_frame_end(void) {} void mohf_uncap_player_tick(void) {}
void mohf_uncap_trace(double a, float b, float c, float d, float e, float f, float g, float h, unsigned int i)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; }
#endif
