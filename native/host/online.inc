/* ---------------- Multiplayer from the main menu: OFFLINE or ONLINE (menu.c includes this) ----------------
 * Picking Multiplayer on the main menu opens a box first. OFFLINE goes on to the game's own split-screen multiplayer
 * exactly as before (the press is handed on to the game); ONLINE opens HOST A MATCH / JOIN A MATCH, and JOIN asks for
 * the host's code or address. Both lead to the lobby box (net.c has the connection), and START there runs the match
 * (netplay.inc host_net_match). The boxes work with the mouse, the
 * keyboard (JOIN: type or Ctrl+V) and a controller (JOIN: the letters on the screen).
 * MOHF_ONLINE_PROMPT=0 turns the box off (Multiplayer then goes straight to split screen, e.g. for scripted tests). */
enum { NET_OFF, NET_WHERE, NET_ONLINE, NET_JOIN, NET_MSG, NET_LOBBY };
static int m_net, m_net_sel, m_net_pass, m_net_quiet;   /* the box; its choice; polls of A still to hand to the game; polls that ignore typed keys */
static char m_net_addr[41], m_net_msg[2][64];
#define NET_COLS 10
static const char net_keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ.:-<1234567890";   /* the letters on the screen (< deletes) */
enum { NET_NKEYS = sizeof net_keys - 1, NET_OK = NET_NKEYS, NET_BACK };
int menu_text_entry(void) { return m_net == NET_JOIN; }  /* the keyboard types: its keys are not the pad's buttons (input_win32.c) */

/* keys typed, from the window procedure */
static volatile unsigned net_cw; static unsigned net_cr; static char net_cq[64];
void menu_char(int c) { if (m_net == NET_JOIN && c > 0 && c < 128 && net_cw - net_cr < 63) { net_cq[net_cw & 63] = (char)c; net_cw++; } }

static int net_enabled(void) { extern int g_netsim; static int on = -1; if (on < 0) on = env_i("MOHF_ONLINE_PROMPT", 1) != 0; return on && !g_netsim; }
static void net_go(int to, int sel)
{
    if (!m_net) mohf_mouse_suspended = 1;
    m_net = to; m_net_sel = sel; m_last = ~0; m_rep = 0; net_cr = net_cw; m_net_quiet = 12;
    if (to == NET_OFF) { m_hold_neutral = 1; mohf_mouse_suspended = 0; }
}
/* the pad, every SI poll before the game reads it: A (or Start) on the main menu's Multiplayer opens the box */
void menu_online_check(u32 *hi)
{
    static u32 prev;
    extern int host_menu_sel(void), host_hint_where(void);
    u32 b = *hi & 0x11000000u, edge = b & ~prev; prev = b;
    if (!edge || m_net_pass || menu_active() || !net_enabled() || host_hint_where() != 2 || host_menu_sel() != 1) return;
    net_go(NET_WHERE, 0);
}
/* after the boxes had the pad: OFFLINE's press of A for the game, once everything is let go */
void menu_online_pass(u32 *hi)
{
    extern int host_hint_where(void);
    if (!m_net_pass || menu_active()) return;
    m_net_pass--;
    if (host_hint_where() == 2) *hi = 0x01808080u; else m_net_pass = 0;
}
static void net_message(const char *a, const char *b) { snprintf(m_net_msg[0], 64, "%s", a); snprintf(m_net_msg[1], 64, "%s", b); net_go(NET_MSG, 0); }
static void net_add(int c)
{
    size_t n = strlen(m_net_addr);
    if (c == '<' || c == 8) { if (n) m_net_addr[n - 1] = 0; return; }
    if (c >= 'a' && c <= 'z') c -= 32;
    if (((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-') && n + 1 < sizeof m_net_addr) { m_net_addr[n] = (char)c; m_net_addr[n + 1] = 0; }
}
static void net_fail(const char *e)                    /* an error of net.c: its second sentence goes on the second line */
{
    char t[128]; snprintf(t, sizeof t, "%s", e); char *q = strstr(t, ". "); if (q) { q[1] = 0; q += 2; }
    net_message(t, q ? q : "");
}
/* the lobby: net.c makes it; here it is asked how it goes on every poll, and drawn */
static int m_lob_host, m_lob_n, m_lob_st, m_lob_locals = 1, m_lob_na, m_lob_ping[4]; static uint8_t m_lob_l[4]; static char m_lob_a[3][24], m_lob_c[3][12];
static void net_lobby(int host)
{
    m_lob_host = host; m_lob_n = 0; m_lob_st = NL_CONNECTING; m_lob_na = 0; memset(m_lob_l, 0, sizeof m_lob_l);
    if (host) m_lob_na = net_addresses(m_lob_a, m_lob_c, 3);
    net_go(NET_LOBBY, host ? 1 : 1);
}
static void net_host_go(void)
{
    extern int host_net_open(int locals);
    if (host_net_open(m_lob_locals)) net_lobby(1); else net_fail(net_error());
}
static void net_join_go(void)
{
    if (!m_net_addr[0]) return;
    if (!net_addr_ok(m_net_addr)) { net_message("That is not a whole code or address.", "Examples: 4K7QX-2M9ZP or 192.168.1.20:7777"); return; }
    if (net_join(m_net_addr, m_lob_locals)) net_lobby(0); else net_fail(net_error());
}
static int net_lobby_total(void) { int t = 0; for (int i = 0; i < 4; i++) t += m_lob_l[i]; return t; }
static void net_lobby_tick(void)
{
    m_lob_st = net_lobby_poll(); m_lob_n = net_roster(m_lob_l, m_lob_ping);
    if (m_lob_st == NL_FAILED) { char e[96]; snprintf(e, sizeof e, "%s", net_error()); net_lobby_close(); net_fail(e); return; }
    if (m_lob_st != NL_READY) return;
    extern int host_net_match(char *msg, size_t cap); char e[128] = ""; net_go(NET_LOBBY, 1);
    host_net_match(e, sizeof e);                       /* the whole match: returns when it is over */
    if (e[0]) net_fail(e); else net_go(NET_OFF, 0);
}
static void net_locals(int d)                          /* players on this PC: as many as the match still has room for */
{
    int others = net_lobby_total() - m_lob_locals, n = m_lob_locals + d; if (others < 0) others = 0; if (!m_lob_host && others < 1) others = 1;
    if (n < 1 || n > 4 || n > (m_lob_host ? 3 : 4 - others)) return;
    if (m_lob_host && others + n > 4) return;
    m_lob_locals = n; net_set_locals(n);
}
static int net_count(void) { return m_net == NET_JOIN ? NET_NKEYS + 2 : m_net == NET_MSG ? 1 : m_net == NET_LOBBY ? 4 : 2; }
static void net_rect(int i, float *r)                  /* choice i's place (overlay 640x480) */
{
    float cx, y, w = 120, h = 26;
    if (m_net == NET_JOIN && i < NET_NKEYS) { w = 30; h = 24; cx = 320 + (i % NET_COLS - (NET_COLS - 1) / 2.f) * 32; y = 212 + i / NET_COLS * 26; }
    else if (m_net == NET_JOIN) { cx = i == NET_OK ? 250 : 390; y = 326; }
    else if (m_net == NET_MSG) { cx = 320; y = 256; }
    else if (m_net == NET_LOBBY) { cx = i == 1 ? 240 : i == 2 ? 400 : 320; y = i == 0 ? 298 : i == 3 ? 325 : 355; if (i == 0 || i == 3) w = 300; }   /* players here; START; CANCEL; the frame rate */
    else { cx = i ? 400 : 240; y = 228; }
    r[0] = cx - w / 2; r[1] = y; r[2] = cx + w / 2; r[3] = y + h;
}
static void net_fps(int d)                             /* the host's frame rate for the match */
{
    extern int host_net_fps(void); extern void host_net_fps_set(int); static const int f[] = { 60, 120, 144 }; int i = 0, o = host_net_fps();
    while (i < 2 && f[i] < o) i++; host_net_fps_set(f[(i + d + 3) % 3]);
}
static void net_back(void);
static void net_choose(void)
{
    int s = m_net_sel;
    if (m_net == NET_WHERE) { if (s == 0) { net_go(NET_OFF, 0); m_net_pass = 6; } else net_go(NET_ONLINE, 0); }
    else if (m_net == NET_ONLINE) { if (s == 0) net_host_go(); else net_go(NET_JOIN, 0); }
    else if (m_net == NET_JOIN) { if (s == NET_OK) net_join_go(); else if (s == NET_BACK) net_go(NET_ONLINE, 1); else net_add(net_keys[s]); }
    else if (m_net == NET_LOBBY) { if (s == 0) { int o = m_lob_locals; net_locals(1); if (o == m_lob_locals) while (m_lob_locals > 1) net_locals(-1); } else if (s == 1) { if (m_lob_host) net_lobby_start(); } else if (s == 3) net_fps(1); else net_back(); }
    else net_go(NET_ONLINE, m_net_addr[0] ? 1 : 0);
}
static void net_back(void)
{
    if (m_net == NET_WHERE) net_go(NET_OFF, 0);
    else if (m_net == NET_ONLINE) net_go(NET_WHERE, 1);
    else if (m_net == NET_LOBBY) { net_lobby_close(); net_go(NET_ONLINE, m_lob_host ? 0 : 1); }
    else net_go(NET_ONLINE, m_net == NET_JOIN || m_net_addr[0] ? 1 : 0);
}
static void net_input(int now)
{
    int press = now & ~m_last;
    if (m_net == NET_LOBBY) { net_lobby_tick(); if (m_net != NET_LOBBY) return; }
    if (now && now == m_last) { if (++m_rep > 20 && (m_rep - 20) % 5 == 0) press = now & 0x0F; } else m_rep = 0;
    m_last = now;
    int was = m_net, n = net_count();
    if (m_net_quiet) { m_net_quiet--; net_cr = net_cw; }  /* the key that opened the box also arrives as a typed one */
    while (net_cr != net_cw) {
        int c = net_cq[net_cr++ & 63];
        if (c == 13 || c == 10) { net_join_go(); return; }
        if (c == 27) { net_back(); return; }
        if (c != '<') net_add(c);
    }
    int mx, my, clicks, wheel;
    if (input_mouse(&mx, &my, &clicks, &wheel)) {
        int ww, wh; plat_window_size(&ww, &wh);
        float aspect = menu_widescreen() ? 16.f / 9.f : 4.f / 3.f;
        int dw = ww, dh = (int)(ww / aspect); if (dh > wh) { dh = wh; dw = (int)(wh * aspect); }
        float x = dw ? (mx - (ww - dw) / 2) * 640.f / dw : 0, y = dh ? (my - (wh - dh) / 2) * 480.f / dh : 0;
        static float lx, ly; int moved = fabsf(x - lx) + fabsf(y - ly) > 1, hover = -1; lx = x; ly = y;
        for (int k = 0; k < n; k++) { float r[4]; net_rect(k, r); if (x >= ws_x(r[0]) && x < ws_x(r[2]) && y >= r[1] && y < r[3]) hover = k; }
        if (hover >= 0 && (moved || clicks)) m_net_sel = hover;
        if (clicks & 1) press = hover >= 0 ? press | 16 : press & ~16;   /* (a click is also A: beside the choices it does nothing) */
        if (clicks & 2) press |= 32;
    }
    int s = m_net_sel;
    if (m_net == NET_JOIN) {                             /* the letters, then JOIN and BACK under them */
        int rows = NET_NKEYS / NET_COLS, r = s < NET_NKEYS ? s / NET_COLS : rows, c = s < NET_NKEYS ? s % NET_COLS : s == NET_OK ? 2 : 7;
        if (press & 3) { r = (r + (press & 1 ? rows : 1)) % (rows + 1); s = r == rows ? (c < 5 ? NET_OK : NET_BACK) : r * NET_COLS + c; }
        if (press & 12) { if (r == rows) s = s == NET_OK ? NET_BACK : NET_OK; else s = r * NET_COLS + (c + (press & 4 ? NET_COLS - 1 : 1)) % NET_COLS; }
    } else if (m_net == NET_LOBBY) {
        static const int up[] = { 1, 3, 3, 0 }, dn[] = { 3, 0, 0, 1 };
        if (press & 3) { s = (press & 1 ? up : dn)[s & 3]; if (s == 3 && !m_lob_host) s = press & 1 ? 0 : 1; }
        else if (press & 12) { int d = press & 4 ? -1 : 1; if (s == 0) net_locals(d); else if (s == 3) net_fps(d); else s = d < 0 ? 1 : 2; }
        if (s == 3 && !m_lob_host) s = 0;              /* (the guests only see the frame rate) */
        if (s == 1 && !m_lob_host) s = 2;              /* only the host starts */
    } else if (n == 2) { if (press & 4) s = 0; if (press & 8) s = 1; if (press & 3) s ^= 1; }
    m_net_sel = s;
    if (press & 16) net_choose(); else if (press & 32) net_back();
    if (m_net != was) fprintf(stderr, "online box: %d -> %d\n", was, m_net);
}
static void draw_net_lobby(float by)
{
    const u32 yellow = 0xE6D45AFF, white = 0xFFFFFFFF, grey = 0x9A9A9AFF; char t[96];
    if (m_lob_host) {
        text(&f_small, 320, by + 44, 1.0f, grey, "Tell the others this code (or the address):", 1, 0);
        text(&f_menu, 320, by + 60, 1.15f, white, m_lob_na ? m_lob_c[0] : "", 1, 1);
        if (m_lob_na) text(&f_small, 320, by + 84, 1.0f, grey, m_lob_a[0], 1, 0);
        for (int i = 1; i < m_lob_na; i++) { snprintf(t, sizeof t, "other network: %s  %s", m_lob_c[i], m_lob_a[i]); text(&f_small, 320, by + 85 + 13 * i, 0.85f, grey, t, 1, 0); }
    } else text(&f_small, 320, by + 56, 1.0f, grey, m_lob_st == NL_CONNECTING ? "Connecting..." : "Connected. The host starts the match.", 1, 0);
    float y = by + 128; int p = 1;
    for (int i = 0; i < 4; i++) if (m_lob_l[i]) {
        if (m_lob_l[i] > 1) snprintf(t, sizeof t, "Players %d-%d", p, p + m_lob_l[i] - 1); else snprintf(t, sizeof t, "Player %d", p);
        p += m_lob_l[i]; text(&f_small, 200, y, 1.0f, white, t, 0, 0);
        if (i) snprintf(t, sizeof t, "PC %d   %d ms", i + 1, m_lob_ping[i]); else snprintf(t, sizeof t, "host"); text(&f_small, 440, y, 1.0f, i ? grey : yellow, t, 2, 0); y += 15; }
    if (m_lob_host) { gxr_ov_quad(1, 80, by + 310, 480, 34, 0, 0, 1, 1, 0x000000C0); text(&f_small, 320, by + 314, 0.9f, grey, "Over the internet: play on a VPN (Tailscale, ZeroTier...), or forward UDP port", 1, 0);
        extern int host_net_port(void); snprintf(t, sizeof t, "%d on your router and give the others your public address instead of the code.", host_net_port()); text(&f_small, 320, by + 327, 0.9f, grey, t, 1, 0); }
    if (m_lob_host && m_lob_n < 2) text(&f_small, 320, y + 4, 1.0f, grey, "Waiting for someone to join...", 1, 0);
}
static void draw_net_note(void)                        /* during an online match (netplay.inc) */
{
    extern int host_net_split(void); int ns = host_net_split();      /* several players here: thin lines between their views (gx_render.c nv_place) */
    if (ns == 2) gxr_ov_quad(1, 319, 120, 2, 240, 0, 0, 1, 1, 0x000000FF);
    if (ns > 2) { gxr_ov_quad(1, 0, 239, 640, 2, 0, 0, 1, 1, 0x000000FF); gxr_ov_quad(1, 319, 0, 2, ns == 3 ? 240 : 480, 0, 0, 1, 1, 0x000000FF); }
    extern int host_net_note(char *, size_t); char t[96]; if (!f_menu.ok || !host_net_note(t, sizeof t)) return;
    float w = text_w(&f_menu, t, 0.8f) + 28; gxr_ov_quad(1, 320 - w / 2, 6, w, 22, 0, 0, 1, 1, 0x000000C0); text(&f_menu, 320, 9, 0.8f, 0xE6D45AFF, t, 1, 1);
}
static void draw_net_box(void)
{
    const u32 yellow = 0xE6D45AFF, white = 0xFFFFFFFF, grey = 0x9A9A9AFF;
    static const char *const title[] = { "", "MULTIPLAYER", "ONLINE MULTIPLAYER", "JOIN A MATCH", "ONLINE MULTIPLAYER", "ONLINE MATCH" };
    int st = m_net, sel = m_net_sel, join = st == NET_JOIN, lob = st == NET_LOBBY, n = net_count(); if (!st) return;
    gxr_ov_quad(1, 0, 0, 640, 480, 0, 0, 1, 1, 0x000000A0);
    const float bx = 130, by = join || lob ? 110 : 160, bw = 380, bh = lob ? 280 : join ? 254 : st == NET_MSG ? 136 : 110;
    gxr_ov_quad(1, bx, by, bw, bh, 0, 0, 1, 1, 0x000000D0);
    gxr_ov_quad(1, bx, by, bw, 2, 0, 0, 1, 1, 0xE6D45A90); gxr_ov_quad(1, bx, by + bh - 2, bw, 2, 0, 0, 1, 1, 0xE6D45A90);
    text(&f_menu, 320, by + 14, 1.2f, yellow, title[st], 1, 1);
    if (st == NET_MSG) { text(&f_small, 320, by + 50, 1.0f, white, m_net_msg[0], 1, 0); text(&f_small, 320, by + 68, 1.0f, grey, m_net_msg[1], 1, 0); }
    else if (lob) draw_net_lobby(by);
    else text(&f_small, 320, by + 46, 1.0f, grey, join ? "Enter the host's code or address" :
              st == NET_WHERE ? (sel ? "Play with other PCs over the internet or your network" : "Split screen on this PC") :
              sel ? "Enter a friend's match with a code or address" : "Start a match that others can join", 1, 0);
    if (join) {
        gxr_ov_quad(1, 160, 176, 320, 24, 0, 0, 1, 1, 0xFFFFFF18); gxr_ov_quad(1, 160, 199, 320, 1, 0, 0, 1, 1, 0xE6D45A90);
        char t[48]; static int blink; blink++; snprintf(t, sizeof t, "%s", m_net_addr);
        float sc = 0.9f, w = text_w(&f_menu, t, sc); if (w > 300) { sc *= 300 / w; w = 300; }
        text(&f_menu, 320 - w / 2, 180, sc, white, t, 0, 1);
        if (blink & 32) gxr_ov_quad(1, 320 + w / 2 + 2, 180, 2, 16, 0, 0, 1, 1, 0xFFFFFFFF);
    }
    static const char *const lab[][2] = { { "", "" }, { "OFFLINE", "ONLINE" }, { "HOST", "JOIN" }, { "JOIN", "BACK" }, { "OK", "" }, { "", "" } };
    for (int k = 0; k < n; k++) {
        float r[4]; net_rect(k, r); char ch[4] = { 0 }; const char *s = ch; int key = join && k < NET_NKEYS;
        if (key) { if (net_keys[k] == '<') s = "DEL"; else ch[0] = net_keys[k]; } else s = lab[st][join ? k - NET_NKEYS : lob ? 0 : k];
        char pl[48]; if (lob) { if (k == 1 && !m_lob_host) continue; snprintf(pl, sizeof pl, "Players on this PC:  %d", m_lob_locals);
            if (k == 3) { int f = net_lobby_fps(); if (!f) continue; snprintf(pl, sizeof pl, "Frame rate (everyone):  %d FPS", f); }
            s = k == 0 || k == 3 ? pl : k == 2 ? (m_lob_host ? "CANCEL" : "LEAVE") : "START"; }
        if (k == sel) gxr_ov_quad(1, r[0], r[1], r[2] - r[0], r[3] - r[1], 0, 0, 1, 1, key ? 0xFFFFFF38 : 0xFFFFFF18);
        if (key && s != ch) text(&f_small, (r[0] + r[2]) / 2, r[1] + 6, 1.0f, k == sel ? white : grey, s, 1, 0);
        else text(&f_menu, (r[0] + r[2]) / 2, r[1] + 3, key ? 0.85f : 0.95f, k == sel ? white : grey, s, 1, 1);
    }
    float px = 214, py = by + bh + 12;
    button(px, py - 1, 18, 0x10A060FF, "A"); text(&f_small, px + 24, py + 2, 1.0f, white, "SELECT", 0, 0); px += 24 + text_w(&f_small, "SELECT", 1.0f) + 26;
    button(px, py - 1, 18, 0xC02020FF, "B"); text(&f_small, px + 24, py + 2, 1.0f, white, "GO BACK", 0, 0);
}
