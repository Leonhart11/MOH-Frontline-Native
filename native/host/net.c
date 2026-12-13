/* Online play: UDP transport, lobby and input lockstep.
 * Every PC runs the whole match itself in the repeatable mode (netsim.inc) from the same boot; only inputs travel.
 * The PCs form a star around the host. A guest sends its own players' inputs to the host; the host joins everyone's
 * inputs for a frame and sends the whole frame back. An input read at frame N is used at frame N + delay, so it has
 * that long to make the trip; a frame whose inputs aren't there yet is waited for. Every packet repeats all frames the
 * other side hasn't confirmed, so a lost packet costs nothing but a little time.
 * Lobby: a guest says HELLO (build, disc, its players) until the host answers with the LOBBY state; the host's memory
 * card goes over in CARD pieces; the start is a flag in the LOBBY state, answered with READY.
 * Tests: MOHF_NET_LOSS="percent ms jitter_ms" loses and delays what this PC sends. MOHF_NET_BIND=127.0.0.1 listens there only. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET Sock; typedef int SLen;
#define SIO_UDP_CONNRESET_ _WSAIOW(IOC_VENDOR, 12)
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
typedef int Sock; typedef socklen_t SLen;
#define INVALID_SOCKET (-1)
#define closesocket close
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "net.h"
#include "plat.h"
extern const char *host_disc_root(void);
int g_net; NetSession g_ns;

/* ---------------- maths with the same result on every PC (the C library's differs between Windows versions and CPUs) ---------------- */
double net_sin(double x)
{
    const double pi = 3.14159265358979323846;
    x -= floor(x / (2 * pi) + 0.5) * 2 * pi;
    if (x > pi / 2) x = pi - x; else if (x < -pi / 2) x = -pi - x;
    double t = x, s = x, q = x * x;
    for (int i = 1; i < 14; i++) { t *= -q / ((2 * i) * (2 * i + 1)); s += t; }
    return s;
}
double net_cos(double x) { return net_sin(x + 1.57079632679489661923); }
double net_tan(double x) { double c = net_cos(x); return c != 0 ? net_sin(x) / c : 0; }
double net_atan(double x)
{
    for (int i = 0; i < 3; i++) x = x / (1 + sqrt(1 + x * x));
    double t = x, s = x, q = x * x;
    for (int i = 1; i < 24; i++) { t *= -q; s += t / (2 * i + 1); }
    return s * 8;
}

/* ---------------- the socket ---------------- */
typedef struct { uint32_t ip; uint16_t port; } Addr;       /* network order */
static Sock sk = INVALID_SOCKET; static uint16_t sk_port; static char err[96];
const char *net_error(void) { return err; }
#define MTU 1240
typedef struct { double at; Addr to; int n; uint8_t d[MTU]; } SimPkt;
static SimPkt *simq; static int sim_on = -1; static double sim_loss, sim_ms, sim_jit; static uint32_t sim_r = 12345;
static unsigned long long st_tx, st_rx, st_lost, st_bytes;
static int lo_only;                                     /* joined a game on this same PC: no need for the network (or the firewall's question) */
static int is_lo(uint32_t ip) { return ntohl(ip) >> 24 == 127; }
static double rnd(void) { sim_r = sim_r * 1664525u + 1013904223u; return (sim_r >> 8) / 16777216.0; }
static int sock_open(uint16_t port)
{
#ifdef _WIN32
    static int up;
    if (!up) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) { snprintf(err, sizeof err, "Windows networking is not available."); return 0; } up = 1; }
#endif
    if (sk != INVALID_SOCKET) closesocket(sk);
    sk = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sk == INVALID_SOCKET) { snprintf(err, sizeof err, "The network connection could not be opened."); return 0; }
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(port);
    const char *b = getenv("MOHF_NET_BIND"); a.sin_addr.s_addr = b && b[0] ? inet_addr(b) : htonl(lo_only ? 0x7F000001 : INADDR_ANY);
    if (bind(sk, (struct sockaddr *)&a, sizeof a)) { snprintf(err, sizeof err, "Port %d is in use by another program.", port); closesocket(sk); sk = INVALID_SOCKET; return 0; }
    SLen l = sizeof a; getsockname(sk, (struct sockaddr *)&a, &l); sk_port = ntohs(a.sin_port);
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(sk, FIONBIO, &nb);
    BOOL off = FALSE; DWORD br; WSAIoctl(sk, SIO_UDP_CONNRESET_, &off, sizeof off, NULL, 0, &br, NULL, NULL);   /* a closed port at the other end is not our error */
#else
    fcntl(sk, F_SETFL, O_NONBLOCK);
#endif
    if (sim_on < 0) {
        const char *e = getenv("MOHF_NET_LOSS"); sim_on = e && sscanf(e, "%lf %lf %lf", &sim_loss, &sim_ms, &sim_jit) >= 1;
        if (sim_on) { simq = calloc(512, sizeof *simq); fprintf(stderr, "net: simulating %g%% loss, %g + %g ms\n", sim_loss, sim_ms, sim_jit); }
    }
    return 1;
}
static void raw_send(Addr to, const void *d, int n)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = to.ip; a.sin_port = to.port;
    sendto(sk, d, n, 0, (struct sockaddr *)&a, sizeof a); st_tx++; st_bytes += (unsigned)n;
}
static void sim_flush(void)
{
    if (sim_on <= 0) return;
    double t = plat_time();
    for (int i = 0; i < 512; i++) if (simq[i].n && t >= simq[i].at) { raw_send(simq[i].to, simq[i].d, simq[i].n); simq[i].n = 0; }
}
static void net_send(Addr to, const void *d, int n)
{
    if (sk == INVALID_SOCKET || !to.ip || n > MTU) return;
    if (sim_on > 0) {
        if (rnd() * 100 < sim_loss) { st_lost++; return; }
        for (int i = 0; i < 512; i++) if (!simq[i].n) {
            simq[i].at = plat_time() + (sim_ms + rnd() * sim_jit) / 1000; simq[i].to = to; simq[i].n = n; memcpy(simq[i].d, d, (size_t)n); break; }
        return;
    }
    raw_send(to, d, n);
}
static int net_recv(Addr *from, void *d, int cap)
{
    if (sk == INVALID_SOCKET) return 0;
    struct sockaddr_in a; SLen l = sizeof a; int n = (int)recvfrom(sk, d, cap, 0, (struct sockaddr *)&a, &l);
    if (n <= 0) return 0;
    from->ip = a.sin_addr.s_addr; from->port = a.sin_port; st_rx++; return n;
}

/* ---------------- room codes: the address and port as 10 letters and digits ---------------- */
static const char B32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
#define CODE_MIX 0x5A3C96E1B47Dull
static unsigned code_sum(uint64_t v) { v ^= v >> 24; v ^= v >> 12; v ^= v >> 6; v ^= v >> 2; return (unsigned)(v & 3); }
static void code_make(uint32_t ip, uint16_t port, char *o)      /* network order in; "XXXXX-XXXXX" */
{
    uint64_t v = ((uint64_t)ntohl(ip) << 16 | ntohs(port)) ^ CODE_MIX; v = v << 2 | code_sum(v);
    int k = 0; for (int i = 9; i >= 0; i--) { o[k++] = B32[(v >> (5 * i)) & 31]; if (i == 5) o[k++] = '-'; }
    o[k] = 0;
}
static int code_read(const char *s, Addr *a)
{
    uint64_t v = 0; int n = 0;
    for (; *s; s++) {
        char c = *s; if (c == '-' || c == ' ') continue;
        if (c >= 'a' && c <= 'z') c -= 32; if (c == 'O') c = '0'; if (c == 'I' || c == 'L') c = '1';
        const char *p = strchr(B32, c); if (!p || ++n > 10) return 0;
        v = v << 5 | (uint64_t)(p - B32);
    }
    if (n != 10) return 0;
    unsigned c = (unsigned)(v & 3); v >>= 2; if (code_sum(v) != c) return 0;
    v ^= CODE_MIX; a->ip = htonl((uint32_t)(v >> 16)); a->port = htons((uint16_t)v); return a->port != 0;
}
static int addr_read(const char *s, Addr *a, int resolve)
{
    if (code_read(s, a)) return 1;
    char h[64]; snprintf(h, sizeof h, "%s", s); int port = NET_PORT; char *c = strchr(h, ':');
    if (c) { char *e; *c = 0; port = (int)strtol(c + 1, &e, 10); if (*e || e == c + 1 || port < 1 || port > 65535) return 0; }
    a->port = htons((uint16_t)port);
    int p[4], n = 0;
    if (sscanf(h, "%3d.%3d.%3d.%3d%n", &p[0], &p[1], &p[2], &p[3], &n) == 4 && !h[n]) {
        for (int i = 0; i < 4; i++) if (p[i] < 0 || p[i] > 255) return 0;
        a->ip = htonl((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]); return a->ip != 0; }
    int letters = 0, dot = 0;
    for (char *q = h; *q; q++) { if ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z')) letters = 1; if (*q == '.') dot = 1; }
    if (!letters || (!dot && strcmp(h, "LOCALHOST") && strcmp(h, "localhost"))) return 0;
    if (!resolve) return 1;
#ifdef _WIN32
    { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); }
#endif
    struct addrinfo hi, *r = NULL; memset(&hi, 0, sizeof hi); hi.ai_family = AF_INET; hi.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(h, NULL, &hi, &r) || !r) return 0;
    a->ip = ((struct sockaddr_in *)r->ai_addr)->sin_addr.s_addr; freeaddrinfo(r); return 1;
}
int net_addr_ok(const char *s) { Addr a; return addr_read(s, &a, 0); }
int net_addresses(char (*addr)[24], char (*code)[12], int max)
{
    uint32_t ip[16]; int n = 0;
    {   /* the address this PC uses for the internet, from the system's routes (connect() on UDP sends nothing) */
        Sock s = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(9); a.sin_addr.s_addr = htonl(0x08080808);
        SLen l = sizeof a;
        if (s != INVALID_SOCKET) {
            if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&a, &l) && a.sin_addr.s_addr) ip[n++] = a.sin_addr.s_addr;
            closesocket(s); }
    }
#ifdef _WIN32
    {   /* the others: VPNs... */
        char nm[256]; struct hostent *h = !gethostname(nm, sizeof nm) ? gethostbyname(nm) : NULL;
        if (h) for (int i = 0; h->h_addr_list[i] && n < 16; i++) {
            uint32_t v; memcpy(&v, h->h_addr_list[i], 4); int dup = 0; for (int k = 0; k < n; k++) if (ip[k] == v) dup = 1;
            if (!dup) ip[n++] = v; }
    }
#endif
    if (!n) ip[n++] = htonl(0x7F000001);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) { uint32_t v = ntohl(ip[i]); snprintf(addr[i], 24, "%u.%u.%u.%u:%u", v >> 24, v >> 16 & 255, v >> 8 & 255, v & 255, sk_port); code_make(ip[i], htons(sk_port), code[i]); }
    return n;
}

/* ---------------- what has to be the same: this program and the disc ---------------- */
static uint64_t file_hash(const char *p, uint64_t h)
{
    FILE *f = fopen(p, "rb"); if (!f) return h ^ 1;
    static uint64_t b[8193]; size_t n;
    while ((n = fread(b, 1, 65536, f)) > 0) {
        memset((char *)b + n, 0, 8);
        for (size_t i = 0; i < (n + 7) / 8; i++) { h = (h ^ b[i]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    }
    fclose(f); return h;
}
/* Every player compiles the game on their own PC, so two copies of one release are never the same file (the linker's time
 * stamp, folder names). build_native.py therefore writes build_id.h: a hash of everything that was compiled (the game's C
 * chunks, the hooks, this host) and how, the same on every PC for the same release and disc. Without it (the Linux test
 * build) it is the program file itself. */
#if defined(__has_include)
#if __has_include("build_id.h")
#include "build_id.h"
#endif
#endif
#ifndef MOHF_VERSION
#define MOHF_VERSION "test"
#endif
const char *net_version(void) { return MOHF_VERSION; }
static uint64_t build_id(void)
{
    static uint64_t v; if (v) return v;
    const char *e = getenv("MOHF_NET_BUILD"); if (e && e[0]) return v = strtoull(e, NULL, 16) | 1;   /* tests between a Windows and a Linux build */
#ifdef MOHF_BUILD_ID
    return v = MOHF_BUILD_ID | 1;
#endif
    char p[1024] = "/proc/self/exe";
#ifdef _WIN32
    GetModuleFileNameA(NULL, p, sizeof p);
#endif
    return v = file_hash(p, 7) | 1;
}
static uint64_t disc_id(void)            /* the boot block, the game's program and the disc's file table (names, places and sizes of all files) */
{
    static uint64_t v; if (v) return v;
    static const char *const f[] = { "boot.bin", "main.dol", "fst.bin" }; uint64_t h = 11;
    for (int i = 0; i < 3; i++) { char p[1300]; snprintf(p, sizeof p, "%s/sys/%s", host_disc_root(), f[i]); h = file_hash(p, h); }
    return v = h | 1;
}

/* ---------------- packets ---------------- */
#define MAGIC 0x4E464D4Du
#define PROTO 3
enum { T_HELLO = 1, T_REFUSE, T_LOBBY, T_CARD, T_READY, T_INPUT, T_BYE };
#define PIECE 1024
#pragma pack(push, 1)
typedef struct { uint32_t magic, sid; uint8_t proto, type, slot, x; } Hdr;
typedef struct { Hdr h; uint64_t build, disc; uint32_t nonce, need, echo, held; uint8_t locals; } PHello;       /* need: card pieces it has so far; echo: the last LOBBY's time, and how long ago it came */
typedef struct { Hdr h; uint32_t nonce; uint8_t why; char ver[24]; } PRefuse;     /* ver: the host's version (protocol 3; older ones end at why) */
typedef struct { Hdr h; uint32_t nonce, t; uint8_t started, n; uint16_t ping[4]; uint32_t cardhash; NetSession s; } PLobby;
typedef struct { Hdr h; uint32_t idx; uint16_t n; uint8_t d[PIECE]; } PCard;
typedef struct { Hdr h; uint32_t ack, first, hf; uint64_t hash; uint8_t count, ports; } PInput;            /* then count x ports NetIn */
typedef struct { Hdr h; char why[64]; } PBye;
#pragma pack(pop)
static void hdr(Hdr *h, int type, uint32_t sid, int slot) { h->magic = MAGIC; h->sid = sid; h->proto = PROTO; h->type = (uint8_t)type; h->slot = (uint8_t)slot; h->x = 0; }

/* ---------------- the lobby ---------------- */
typedef struct { int used; Addr a; uint32_t nonce, need; uint8_t locals; int ping, ready; double rx; } Peer;
static Peer pe[4];                                       /* the host's guests: 1-3 */
static int lb_state, lb_host, lb_locals, lb_started; static uint32_t lb_sid, lb_nonce, lb_echo;
static double lb_tx, lb_rx, lb_t0, lb_et; static Addr lb_to;
static uint8_t *card, *got; static uint32_t card_n, card_have, card_hash, got_n;     /* got: the guest's pieces */
static PLobby lb_last; static NetSettings lb_set; static NetSession lb_final;
static uint32_t ms(void) { return (uint32_t)(int64_t)(plat_time() * 1000) | 1; }
static uint32_t h32(const uint8_t *p, uint32_t n) { uint32_t h = 2166136261u; for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
static uint32_t seed(void) { double t = plat_time(); uint64_t v; memcpy(&v, &t, 8); v ^= (uint64_t)time(NULL) << 20; v *= 0x9E3779B97F4A7C15ull; return (uint32_t)(v >> 32) | 1; }
static void lb_fail(const char *m) { snprintf(err, sizeof err, "%s", m); fprintf(stderr, "net: %s\n", m); lb_state = NL_FAILED; }
const uint8_t *net_card(uint32_t *len) { *len = card_n; return card; }
void net_set_locals(int n) { lb_locals = n; }
void net_set_fps(int n) { if (!lb_started) lb_set.fps = (uint16_t)n; }
int net_lobby_fps(void) { return lb_host ? lb_set.fps : lb_last.s.fps; }
static int total_players(void) { int t = lb_locals; for (int i = 1; i < 4; i++) if (pe[i].used) t += pe[i].locals; return t; }
int net_host(int port, int locals, const NetSettings *s, const uint8_t *c, uint32_t n)
{
    net_lobby_close(); err[0] = 0; lo_only = 0;
    if (!sock_open((uint16_t)port)) return 0;
    memset(pe, 0, sizeof pe); lb_host = 1; lb_locals = locals; lb_started = 0; lb_sid = seed(); lb_set = *s; lb_state = NL_WAITING;
    free(card); card = malloc(n + 1); memcpy(card, c, n); card_n = card_have = n; card_hash = h32(card, n);
    build_id(); disc_id();
    fprintf(stderr, "net: hosting on UDP port %d (card %u bytes)\n", sk_port, n); return 1;
}
int net_join(const char *w, int locals)
{
    net_lobby_close(); err[0] = 0; Addr a;
    if (!addr_read(w, &a, 1)) { snprintf(err, sizeof err, "That code or address was not found."); return 0; }
    lo_only = is_lo(a.ip); if (!sock_open(0)) return 0;
    lb_host = 0; lb_locals = locals; lb_to = a; lb_nonce = seed(); lb_sid = 0; lb_echo = 0; lb_started = 0; lb_tx = 0; lb_rx = plat_time(); lb_state = NL_CONNECTING;
    free(card); card = NULL; card_n = card_have = 0; memset(&lb_last, 0, sizeof lb_last);
    build_id(); disc_id();
    fprintf(stderr, "net: joining from UDP port %d\n", sk_port); return 1;
}
void net_lobby_close(void)
{
    if (sk != INVALID_SOCKET && lb_state && lb_state != NL_READY) {
        PBye b; memset(&b, 0, sizeof b); hdr(&b.h, T_BYE, lb_sid, 0); snprintf(b.why, sizeof b.why, "%s", lb_host ? "The host closed the match." : "left");
        for (int k = 0; k < 3; k++) {
            if (lb_host) { for (int i = 1; i < 4; i++) if (pe[i].used) raw_send(pe[i].a, &b, sizeof b); }
            else if (lb_sid) raw_send(lb_to, &b, sizeof b); }
    }
    if (sk != INVALID_SOCKET) { closesocket(sk); sk = INVALID_SOCKET; }
    lb_state = NL_OFF;
}
static void session_fill(NetSession *s, int slot)       /* PC numbers are the lobby's places: one that is empty has no players */
{
    memset(s, 0, sizeof *s); s->magic = MAGIC; s->sid = lb_sid; s->slot = (uint8_t)slot; int p = 0;
    for (int i = 0; i < 4; i++) {
        int l = i == 0 ? lb_locals : pe[i].used ? pe[i].locals : 0; s->locals[i] = (uint8_t)l; s->port0[i] = (uint8_t)p; p += l;
        if (i && pe[i].used) { s->ip[i] = pe[i].a.ip; s->port[i] = pe[i].a.port; } }
    s->total = (uint8_t)p; s->ws = lb_set.ws; s->dd = lb_set.dd; s->fov = lb_set.fov; s->fps = lb_set.fps; s->cardlen = card_n;
}
int net_lobby_start(void)
{
    if (!lb_host || lb_state != NL_WAITING || lb_started) return 0;
    int g = 0, worst = 0;
    for (int i = 1; i < 4; i++) if (pe[i].used) { g++; if (pe[i].ping > worst) worst = pe[i].ping; if (pe[i].need * (uint64_t)PIECE < card_n) return 0; }
    if (!g || total_players() > 4) return 0;
    /* the input delay: the trip there and back, and a little for jitter (two 60ths); at least three 60ths (the ping includes
       some waiting for the two lobbies' polls, one every 16 ms each). Counted in the match's frames. */
    worst = worst > 12 ? worst - 12 : 0;
    const char *e = getenv("MOHF_NET_DELAY"); int own = e && e[0], r = lb_set.fps, d = own ? atoi(e) * r / 60 : worst * r / 1000 + 2 * r / 60;
    if (d < 3 * r / 60 && !own) d = 3 * r / 60; if (d < 1) d = 1; if (d > 15 * r / 60) d = 15 * r / 60;
    session_fill(&lb_final, 0); lb_final.delay = (uint8_t)d; lb_final.date = (uint64_t)time(NULL) - 946684800ull; lb_final.lport = sk_port;
    lb_started = 1; fprintf(stderr, "net: starting, %d players, %d frames a second, input delay %d frames, ping %d ms\n", lb_final.total, r, d, worst); return 1;
}
int net_roster(uint8_t locals[4], int ping[4])
{
    int n = 0;
    for (int i = 0; i < 4; i++) {
        if (lb_host) { locals[i] = (uint8_t)(i ? pe[i].used ? pe[i].locals : 0 : lb_locals); ping[i] = i && pe[i].ping > 0 ? pe[i].ping : 0; }
        else { locals[i] = lb_last.s.locals[i]; ping[i] = lb_last.ping[i]; }
        if (locals[i]) n++; }
    return n;
}
static void lobby_host(void)
{
    static uint8_t b[2048]; Addr from; int n; double now = plat_time();
    while ((n = net_recv(&from, b, sizeof b)) > 0) {
        Hdr *h = (Hdr *)b; if (n < (int)sizeof *h || h->magic != MAGIC) continue;
        int k = 0; for (int i = 1; i < 4; i++) if (pe[i].used && pe[i].a.ip == from.ip && pe[i].a.port == from.port) k = i;
        if (h->type == T_HELLO && n >= (int)sizeof(PHello)) {
            PHello *q = (PHello *)b; int why = 0, l = q->locals < 1 ? 1 : q->locals > 3 ? 3 : q->locals;
            if (k && pe[k].nonce != q->nonce) { pe[k].used = 0; k = 0; }
            if (!k) {
                if (h->proto != PROTO || q->build != build_id()) why = 1;
                else if (q->disc != disc_id()) why = 2;
                else if (lb_started) why = 4;
                else if (total_players() + l > 4) why = 3;
                else { for (int i = 3; i > 0; i--) if (!pe[i].used) k = i; if (!k) why = 3; }
                if (why) { PRefuse r; hdr(&r.h, T_REFUSE, 0, 0); r.nonce = q->nonce; r.why = (uint8_t)why; memset(r.ver, 0, sizeof r.ver); snprintf(r.ver, sizeof r.ver, "%s", MOHF_VERSION); net_send(from, &r, sizeof r); continue; }
                memset(&pe[k], 0, sizeof pe[k]); pe[k].used = 1; pe[k].a = from; pe[k].nonce = q->nonce; pe[k].locals = (uint8_t)l; pe[k].ping = -1;
                fprintf(stderr, "net: PC %d joined with %d player(s)\n", k + 1, l);
            }
            if (!lb_started && total_players() - pe[k].locals + l <= 4) pe[k].locals = (uint8_t)l;
            pe[k].rx = now; pe[k].need = q->need;
            if (q->echo) { int p = (int)(ms() - q->echo - q->held); if (p >= 0 && p < 5000) pe[k].ping = pe[k].ping < 0 ? p : (pe[k].ping * 7 + p) / 8; }
            for (uint32_t i = q->need; i < q->need + 12 && h->sid == lb_sid && i * PIECE < card_n; i++) {
                PCard c; hdr(&c.h, T_CARD, lb_sid, 0); c.idx = i; uint32_t m = card_n - i * PIECE; c.n = (uint16_t)(m > PIECE ? PIECE : m);
                memcpy(c.d, card + i * PIECE, c.n); net_send(from, &c, (int)(sizeof c - PIECE + c.n)); }
        } else if (k && h->sid == lb_sid && (h->type == T_READY || h->type == T_INPUT)) { pe[k].ready = 1; pe[k].rx = now; }
        else if (k && h->sid == lb_sid && h->type == T_BYE) { fprintf(stderr, "net: PC %d left\n", k + 1); pe[k].used = 0; if (lb_started) { lb_fail("A player left as the match was starting."); return; } }
    }
    for (int i = 1; i < 4; i++) if (pe[i].used && now - pe[i].rx > 6 && !pe[i].ready) {
        fprintf(stderr, "net: PC %d is gone\n", i + 1); pe[i].used = 0; if (lb_started) { lb_fail("A player left as the match was starting."); return; } }
    if (now - lb_tx > (lb_started ? 0.03 : 0.1)) {
        lb_tx = now;
        for (int i = 1; i < 4; i++) if (pe[i].used) {
            PLobby p; memset(&p, 0, sizeof p); hdr(&p.h, T_LOBBY, lb_sid, i); p.nonce = pe[i].nonce; p.t = ms(); p.started = (uint8_t)lb_started; p.cardhash = card_hash;
            for (int j = 1; j < 4; j++) p.ping[j] = (uint16_t)(pe[j].used && pe[j].ping > 0 ? pe[j].ping : 0);
            NetSession s; if (lb_started) s = lb_final; else session_fill(&s, i);
            s.slot = (uint8_t)i; memset(s.ip, 0, sizeof s.ip); memset(s.port, 0, sizeof s.port); p.s = s;    /* (the guests don't need each other's addresses) */
            net_send(pe[i].a, &p, sizeof p); }
    }
    if (lb_started) { int all = 1; for (int i = 1; i < 4; i++) if (pe[i].used && !pe[i].ready) all = 0; if (all) lb_state = NL_READY; }
}
static void lobby_guest(void)
{
    static uint8_t b[2048]; Addr from; int n; double now = plat_time();
    while ((n = net_recv(&from, b, sizeof b)) > 0) {
        Hdr *h = (Hdr *)b; if (n < (int)sizeof *h || h->magic != MAGIC || from.ip != lb_to.ip || from.port != lb_to.port) continue;
        if (h->type == T_REFUSE && n >= (int)(sizeof(PRefuse) - sizeof ((PRefuse *)0)->ver) && ((PRefuse *)b)->nonce == lb_nonce) {
            static const char *const w[] = { "The host refused the connection.", "The host has a different version of the game. Both need the same one.", "The host uses a different game disc.", "The match is full.", "The match has already started." };
            int y = ((PRefuse *)b)->why;
            if (y == 1 && n >= (int)sizeof(PRefuse)) {       /* say which versions */
                char t[96], hv[24]; int k = 0; for (const char *q = ((PRefuse *)b)->ver; k < 23 && q[k] > 32 && q[k] < 127; k++) hv[k] = q[k]; hv[k] = 0;
                if (hv[0] && strcmp(hv, MOHF_VERSION)) snprintf(t, sizeof t, "The host has version %s, you have %s.", hv, MOHF_VERSION);
                else snprintf(t, sizeof t, "Same version, but built differently. Both should run the setup again.");
                lb_fail(t); return; }
            lb_fail(w[y < 5 ? y : 0]); return; }
        if (h->type == T_LOBBY && n >= (int)sizeof(PLobby) && ((PLobby *)b)->nonce == lb_nonce) {
            PLobby *p = (PLobby *)b; lb_rx = lb_et = now; lb_echo = p->t;
            if (lb_sid != h->sid) {
                NetSession s = p->s;
                if (s.cardlen > (4u << 20) || s.fps < 60 || s.fps > 240) { lb_fail("The host sent something unexpected."); return; }
                lb_sid = h->sid; card_n = s.cardlen; free(card); card = malloc(card_n + 1); card_have = 0; free(got); got_n = (card_n + PIECE - 1) / PIECE; got = calloc(got_n + 1, 1); card_hash = p->cardhash;
                lb_state = NL_WAITING; fprintf(stderr, "net: connected as PC %d\n", h->slot + 1); }
            if (!lb_started) lb_last = *p;
            if (p->started && card_have >= got_n && !lb_started) { lb_started = 1; lb_final = p->s; lb_final.ip[0] = lb_to.ip; lb_final.port[0] = lb_to.port; lb_final.lport = sk_port; lb_t0 = now; }
        }
        if (h->type == T_CARD && lb_sid && h->sid == lb_sid && got && n >= (int)(sizeof(PCard) - PIECE)) {
            PCard *c = (PCard *)b;
            if (c->idx < got_n && c->n <= PIECE && n >= (int)(sizeof *c - PIECE) + c->n && (uint64_t)c->idx * PIECE + c->n <= card_n && !got[c->idx]) {
                memcpy(card + c->idx * PIECE, c->d, c->n); got[c->idx] = 1; while (card_have < got_n && got[card_have]) card_have++;
                if (card_have == got_n && h32(card, card_n) != card_hash) { lb_fail("The host's save did not arrive intact."); return; } } }
        if (h->type == T_BYE && lb_sid && h->sid == lb_sid) { lb_fail("The host closed the match."); return; }
    }
    if (lb_started) {                                    /* say READY for a moment, then go */
        if (now - lb_tx > 0.02) { lb_tx = now; Hdr h; hdr(&h, T_READY, lb_sid, lb_final.slot); net_send(lb_to, &h, sizeof h); }
        if (now - lb_t0 > 0.3) lb_state = NL_READY;
        return;
    }
    if (now - lb_tx > (lb_sid && card_have < got_n ? 0.04 : 0.15)) {
        lb_tx = now; PHello q; memset(&q, 0, sizeof q); hdr(&q.h, T_HELLO, lb_sid, 0);
        q.build = build_id(); q.disc = disc_id(); q.nonce = lb_nonce; q.need = card_have; q.echo = lb_echo; q.held = (uint32_t)((now - lb_et) * 1000); lb_echo = 0; q.locals = (uint8_t)lb_locals;
        net_send(lb_to, &q, sizeof q); }
    if (now - lb_rx > (lb_sid ? 6 : 12)) lb_fail(lb_sid ? "The connection to the host was lost." : "No answer. Check the code, and the host's firewall or port.");
}
int net_lobby_poll(void)
{
    if (lb_state == NL_CONNECTING || lb_state == NL_WAITING) {
        if (lb_host) lobby_host(); else lobby_guest();
        sim_flush();
        if (lb_state == NL_READY) { g_ns = lb_final; for (int i = 0; i < 10 && sim_on > 0; i++) { plat_sleep(0.02); sim_flush(); } }
    }
    return lb_state;
}

/* ---------------- the match ---------------- */
#define RING 512
typedef struct { int64_t f; uint64_t h; } FHash;
static NetIn in_[RING][4];
static int64_t cur, auth, mine_to;                       /* the frame being played; everyone's inputs are here up to auth; mine are read up to mine_to */
static int64_t got_[4], ack_[4]; static double rx_[4], tx_; static int gone[4], over, wait_for; static long desync = -1;
static FHash hm[64], hr[4]; static double stall_s, stall_max; static long stall_n;
static const NetIn still = { 0x00808080u, 0x80800000u, 0, 0, 0, 0, 0, 0 };
int net_waiting(void) { return wait_for; }
int net_gone(void) { int m = 0; for (int i = 1; i < 4; i++) if (gone[i] && g_ns.locals[i]) m |= 1 << i; return m; }
long net_desync(void) { return desync; }
int net_begin(const NetSession *s)
{
    g_ns = *s; err[0] = 0; lo_only = s->slot && is_lo(s->ip[0]);
    if (sk == INVALID_SOCKET || sk_port != s->lport) {
        int ok = 0; for (int k = 0; k < 50 && !ok; k++) { ok = sock_open(s->lport); if (!ok) plat_sleep(0.1); }   /* (the program that held the lobby is just closing) */
        if (!ok) return 0; }
    for (int i = 0; i < RING; i++) for (int k = 0; k < 4; k++) in_[i][k] = still;
    cur = 0; auth = mine_to = s->delay - 1; double now = plat_time();
    for (int i = 0; i < 4; i++) { got_[i] = ack_[i] = s->delay - 1; rx_[i] = now + 50; gone[i] = !s->locals[i]; hr[i].f = -1; }
    for (int i = 0; i < 64; i++) hm[i].f = -1;
    g_net = 1; fprintf(stderr, "net: PC %d, players %d-%d of %d, delay %d\n", s->slot + 1, s->port0[s->slot] + 1, s->port0[s->slot] + s->locals[s->slot], s->total, s->delay);
    return 1;
}
static Addr peer(int i) { Addr a = { g_ns.ip[i], g_ns.port[i] }; return a; }
static void send_input(int to)
{
    int64_t from = ack_[to] + 1;                          /* (a long way at a high frame rate: more than one packet) */
    for (int part = 0; part < 4; part++) {
    static uint8_t b[MTU]; PInput *p = (PInput *)b; hdr(&p->h, T_INPUT, g_ns.sid, g_ns.slot);
    int host = g_ns.slot == 0, p0 = host ? 0 : g_ns.port0[g_ns.slot], np = host ? g_ns.total : g_ns.locals[g_ns.slot];
    int64_t last = host ? auth : mine_to, first = from;
    int max = (int)((MTU - sizeof *p) / (sizeof(NetIn) * (unsigned)np)), cnt = (int)(last - first + 1); if (cnt < 0) cnt = 0; if (cnt > max) cnt = max;
    p->ack = (uint32_t)got_[to]; p->first = (uint32_t)first; p->count = (uint8_t)cnt; p->ports = (uint8_t)np;
    int64_t bf = -1; p->hf = 0xFFFFFFFFu; p->hash = 0;
    for (int i = 0; i < 64; i++) if (hm[i].f > bf) { bf = hm[i].f; p->hf = (uint32_t)bf; p->hash = hm[i].h; }
    uint8_t *o = (uint8_t *)(p + 1);
    for (int i = 0; i < cnt; i++) { memcpy(o, &in_[(first + i) % RING][p0], (size_t)np * sizeof(NetIn)); o += np * sizeof(NetIn); }
    net_send(peer(to), b, (int)(o - b)); from += cnt; if (!cnt || from > last) break; }
}
static void hash_check(void)
{
    for (int s = 0; s < 4; s++) if (hr[s].f >= 0) for (int i = 0; i < 64; i++) if (hm[i].f == hr[s].f) {
        if (hm[i].h != hr[s].h && desync < 0) { desync = (long)hm[i].f; fprintf(stderr, "net: DESYNC at frame %ld: PC %d has %016llX, this PC %016llX\n", desync, s + 1, (unsigned long long)hr[s].h, (unsigned long long)hm[i].h); }
        break; }
}
static void pump(void)
{
    static uint8_t b[2048]; Addr from; int n, host = g_ns.slot == 0; sim_flush();
    while ((n = net_recv(&from, b, sizeof b)) > 0) {
        Hdr *h = (Hdr *)b; if (n < (int)sizeof *h || h->magic != MAGIC || h->sid != g_ns.sid || h->slot > 3 || h->slot == g_ns.slot) continue;
        int s = h->slot; if ((!host && s != 0) || gone[s] || from.ip != g_ns.ip[s]) continue;
        if (h->type == T_BYE) {
            PBye *q = (PBye *)b; q->why[63] = 0;
            if (host) { gone[s] = 1; fprintf(stderr, "net: PC %d left at frame %lld\n", s + 1, (long long)cur); }
            else if (!over) { over = 1; snprintf(err, sizeof err, "%s", n >= (int)sizeof *q ? q->why : ""); }
            continue; }
        if (h->type != T_INPUT || n < (int)sizeof(PInput)) continue;
        g_ns.port[s] = from.port; rx_[s] = plat_time();  /* (a router may give the new program's socket another port) */
        PInput *p = (PInput *)b; int np = host ? g_ns.locals[s] : g_ns.total, p0 = host ? g_ns.port0[s] : 0;
        if (p->ports != np || n < (int)(sizeof *p + p->count * (unsigned)np * sizeof(NetIn))) continue;
        if ((int64_t)p->ack > ack_[s] && (int64_t)p->ack <= (host ? auth : mine_to)) ack_[s] = p->ack;
        const uint8_t *q = (const uint8_t *)(p + 1);
        for (int i = 0; i < p->count; i++, q += np * sizeof(NetIn)) {
            int64_t f = (int64_t)p->first + i; if (f != got_[s] + 1 || f > cur + RING / 2) continue;
            memcpy(&in_[f % RING][p0], q, (size_t)np * sizeof(NetIn)); got_[s] = f; }
        if (!host) auth = got_[0];
        if (p->hf != 0xFFFFFFFFu && (int64_t)p->hf > hr[s].f) { hr[s].f = p->hf; hr[s].h = p->hash; hash_check(); }
    }
    if (host) {                                          /* the whole frames so far; a PC that left plays on as a still pad */
        double now = plat_time(); int any = 0;
        for (int i = 1; i < 4; i++) if (!gone[i]) { if (now - rx_[i] > 10) { gone[i] = 1; fprintf(stderr, "net: lost PC %d at frame %lld\n", i + 1, (long long)cur); } else any = 1; }
        if (!any && !over) { over = 1; snprintf(err, sizeof err, "The other players left the match."); }
        for (;;) {
            int64_t f = auth + 1; if (f > mine_to) break;
            int ok = 1; for (int i = 1; i < 4; i++) if (!gone[i] && got_[i] < f) ok = 0; if (!ok) break;
            for (int i = 1; i < 4; i++) if (gone[i] && got_[i] < f) for (int k = 0; k < g_ns.locals[i]; k++) in_[f % RING][g_ns.port0[i] + k] = still;
            auth = f; }
    } else if (plat_time() - rx_[0] > 10 && !over) { over = 1; snprintf(err, sizeof err, "The connection to the host was lost."); }
}
static void send_all(void) { tx_ = plat_time(); if (g_ns.slot) send_input(0); else for (int i = 1; i < 4; i++) if (!gone[i]) send_input(i); sim_flush(); }
/* between frames, while the game waits for its clock: take what came, and pass complete frames on at once */
void net_service(void) { if (over || sk == INVALID_SOCKET) return; int64_t a = auth; pump(); if (!g_ns.slot && auth != a) send_all(); }
static int hash_every(void) { int k = g_ns.fps / 60; return 60 * (k < 1 ? 1 : k); }     /* about once a second */
int net_hash_due(void) { return cur % hash_every() == 0; }
void net_hash(uint64_t h)
{
    static int lg = -1; if (lg < 0) lg = getenv("MOHF_NETLOG") != NULL;
    int i = (int)(cur / hash_every() % 64); hm[i].f = cur; hm[i].h = h; hash_check();
    if (lg) fprintf(stderr, "NETHASH %lld %016llX\n", (long long)cur, (unsigned long long)h);
}
int net_frame(const NetIn *mine, NetIn out[4])
{
    extern int host_net_stall(double s);                 /* main.c: keeps the window alive while waiting; 0: it was closed */
    int64_t f = cur + g_ns.delay; for (int k = 0; k < g_ns.locals[g_ns.slot]; k++) in_[f % RING][g_ns.port0[g_ns.slot] + k] = mine[k];
    mine_to = f; pump(); send_all();
    double t0 = plat_time(), t = t0;
    while (auth < cur && !over) {
        if (g_ns.slot) wait_for = 1; else { wait_for = 0; for (int i = 3; i > 0; i--) if (!gone[i] && got_[i] < cur) wait_for = i + 1; }
        if (!host_net_stall(t - t0)) { over = 1; break; }
        plat_sleep(0.0005); pump(); t = plat_time(); if (t - tx_ > 0.012) send_all();
    }
    if (t - t0 > 0.002 && cur > 60) { stall_s += t - t0; stall_n++; if (t - t0 > stall_max) stall_max = t - t0; }
    wait_for = 0; if (over) return 0;
    memcpy(out, in_[cur % RING], 4 * sizeof(NetIn)); cur++; return 1;
}
void net_end(const char *why)
{
    if (!g_net || sk == INVALID_SOCKET) return;
    PBye b; memset(&b, 0, sizeof b); hdr(&b.h, T_BYE, g_ns.sid, g_ns.slot); snprintf(b.why, sizeof b.why, "%s", why);
    for (int k = 0; k < 4; k++) for (int i = 0; i < 4; i++) if (i != g_ns.slot && g_ns.ip[i] && !gone[i]) raw_send(peer(i), &b, sizeof b);
    char s[300]; net_stats(s, sizeof s); fprintf(stderr, "net: end at frame %lld; %s\n", (long long)cur, s);
    closesocket(sk); sk = INVALID_SOCKET; over = 1;
}
void net_stats(char *o, int n)
{
    snprintf(o, (size_t)n, "waited %ld times, %.2f s in all, longest %.0f ms; sent %llu packets (%.1f KB/s), %llu lost on purpose, received %llu; desync %ld",
             stall_n, stall_s, stall_max * 1000, st_tx, cur ? st_bytes / 1024.0 / (cur / (double)g_ns.fps) : 0.0, st_lost, st_rx, desync);
}
