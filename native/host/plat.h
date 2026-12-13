/* What the host needs from the platform: a GL context, a window to present to, input and a clock. */
#ifndef MOHF_PLAT_H
#define MOHF_PLAT_H
#include <stdint.h>
void *(*plat_init(int w, int h, int headless))(const char *);    /* returns the GL GetProcAddress */
int plat_pump(void);                                  /* handle window messages; 0 = quit */
void plat_pad(uint32_t *hi, uint32_t *lo);            /* GameCube pad state (SI poll response words) */
int plat_pad_extra(void);                             /* multiplayer: controllers for players 2-4 (0-3) */
void plat_pad_port(int port, uint32_t *hi, uint32_t *lo);   /* pad state of player port+1 (1-3) */
int plat_kbm_port(void);                              /* multiplayer: the keyboard/mouse player's port (0-3), -1 none */
void plat_present(void);
void plat_gl_release(void);                           /* the GL context is no longer current on this thread */
void plat_gl_acquire(void);                           /* make the GL context current on this thread */                              /* show the default framebuffer */
void plat_window_size(int *w, int *h);
double plat_time(void);                               /* seconds */
void plat_sleep(double s);
extern volatile int plat_vsync_want;                  /* 0 off, 1 on, 2 on for variable-refresh screens */
void plat_vsync_apply(void);                          /* on the GL thread, before a swap */
int plat_refresh_hz(void);
void plat_audio(const int16_t *lr, int frames);
void plat_audio_f(const float *lr, int frames);           /* the same, full precision (-1..1) */           /* 32 kHz stereo, interleaved left/right */
#endif
