/* Online play (net.c): the connection, the lobby and the lockstep exchange of the players' inputs. */
#ifndef MOHF_NET_H
#define MOHF_NET_H
#include <stdint.h>
#define NET_PORT 7777                       /* UDP; MOHF_NET_PORT */
/* one player's input for one frame: the pad words as the game's SI sees them, and the mouse */
typedef struct {
    uint32_t hi, lo;
    int16_t yaw, pitch;                     /* mouse, 1/10000 radian */
    int8_t wheel;                           /* 1/4 notch */
    uint8_t zoom, flags, pad;               /* speed while aiming, percent; flags 1: steered with the mouse */
} NetIn;
#define NET_YAW 10000.f
/* what every PC must agree on before the game boots (the host decides) */
typedef struct {
    uint32_t magic, sid;
    uint8_t slot, total, delay, ws;         /* my PC's number (0 the host), players in all, input delay in frames, widescreen */
    uint8_t locals[4], port0[4];            /* per PC: its players, and its first player's port */
    uint16_t dd, lport; float fov;          /* draw distance in percent, my UDP port, field of view */
    uint64_t date;                          /* the clock chip's date */
    uint32_t ip[4]; uint16_t port[4];       /* the other PCs' addresses (network order) */
    uint32_t cardlen;                       /* the memory card that goes with it */
    uint16_t fps, pad;                      /* frames (steps of the game, inputs) a second in a match: 60, 120 or 144; the delay counts them */
} NetSession;
extern int g_net;                           /* an online match runs in this process */
extern NetSession g_ns;

/* the lobby (from the menu, or before the game boots) */
enum { NL_OFF, NL_CONNECTING, NL_WAITING, NL_READY, NL_FAILED };
typedef struct { uint8_t ws; uint16_t dd; float fov; uint16_t fps; } NetSettings;
int net_host(int port, int locals, const NetSettings *s, const uint8_t *card, uint32_t cardlen);   /* 0: failed (net_error) */
int net_join(const char *where, int locals);                    /* a code, or address[:port] */
void net_set_locals(int locals);
void net_set_fps(int fps);                  /* the host's choice */
int net_lobby_fps(void);                    /* what the host has chosen */
int net_lobby_poll(void);                   /* many times a second; NL_* (NL_READY: g_ns and net_card() are complete) */
int net_lobby_start(void);                  /* the host starts the match; 0: nobody is here yet */
void net_lobby_close(void);
const char *net_error(void);
int net_roster(uint8_t locals[4], int ping[4]);                 /* PCs in the lobby */
int net_addresses(char (*addr)[24], char (*code)[12], int max); /* this PC's addresses with their codes, the likeliest first */
const uint8_t *net_card(uint32_t *len);
int net_addr_ok(const char *s);             /* could be a code or an address */

/* the match */
int net_begin(const NetSession *s);         /* opens the socket again; 0: failed */
int net_frame(const NetIn *mine, NetIn out[4]);   /* one input frame: sends mine (one per local player), waits for everyone's; 0: the match is over */
void net_service(void);                     /* now and then between frames */
int net_hash_due(void);                     /* this frame's RAM hash is wanted: net_hash() before net_frame() */
void net_hash(uint64_t h);
void net_end(const char *why);              /* tells the others */
int net_waiting(void);                      /* who the game is waiting for: 0 nobody, else the PC's number from 1 */
int net_gone(void);                         /* (the host) the PCs that left, a bit each */
long net_desync(void);                      /* the frame the PCs' games differed at, or -1 */
void net_stats(char *o, int n);

double net_sin(double x); double net_cos(double x); double net_tan(double x); double net_atan(double x);   /* the same bits on every PC */
#endif
