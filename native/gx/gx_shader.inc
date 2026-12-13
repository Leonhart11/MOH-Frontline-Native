/* TEV to GLSL: one fragment shader per TEV configuration (stages, combiners, inputs, swaps, alpha test),
 * with the colour registers, konst colours and alpha references as uniforms. Included from gx_render.c. */
typedef struct { u32 key[48]; GLuint prog; GLint u_kc, u_reg, u_aref, u_flip0, u_flip1, u_ex; u8 maps, slotted; float last_u[34 + 28], last_f[8]; int have_u, have_f; } Prog;
/* the kind of primitive the pending batch draws: 0 triangles, 1 lines, 2 points (gx_render.c) */
static int batch_prim;
static Prog progs[1024]; static int n_progs;
static Prog *cur_prog;
static int prog_maps;

/* The vertex shader does the GX transform unit's work: position and normal matrices (by per-vertex index),
 * projection and the GX viewport mapped onto GL clip space, the two lighting channels and the texture
 * coordinate generators, reading the XF memory and registers straight from two uniform buffers. */
static const char *VS =
    "#version 330 core\n"
    "layout(location=0) in vec3 a_pos; layout(location=1) in vec3 a_nrm; layout(location=2) in vec4 a_c0; layout(location=3) in vec4 a_c1;\n"
    "layout(location=4) in vec4 a_t01; layout(location=5) in vec4 a_t23; layout(location=6) in vec4 a_t45; layout(location=7) in vec4 a_t67;\n"
    "layout(location=8) in uvec3 a_idx; layout(location=9) in uvec4 a_idx2;\n"
    "layout(std140) uniform Pal { vec4 pal[PALN]; };\n"
    "layout(std140) uniform XFMem { vec4 m[1024]; };\n"
    "layout(std140) uniform XFReg { uvec4 r[64]; };\n"
    "out vec4 c0, c1; out vec3 t0, t1, t2, t3, t4, t5, t6, t7; flat out uint v_slot;\n"
    "float xm(int a) { return m[a >> 2][a & 3]; }\n"
    "uint xr(int a) { return r[a >> 2][a & 3]; }\n"
    "float xrf(int a) { return uintBitsToFloat(xr(a)); }\n"
    "vec4 rgba(uint v) { return vec4(float(v >> 24u), float((v >> 16u) & 255u), float((v >> 8u) & 255u), float(v & 255u)) / 255.0; }\n"
    "vec3 mtx34(int b, vec3 v) { return vec3(dot(vec4(xm(b), xm(b+1), xm(b+2), xm(b+3)), vec4(v, 1.0)), dot(vec4(xm(b+4), xm(b+5), xm(b+6), xm(b+7)), vec4(v, 1.0)), dot(vec4(xm(b+8), xm(b+9), xm(b+10), xm(b+11)), vec4(v, 1.0))); }\n"
    "vec3 nmtx(int b, vec3 v) { return vec3(dot(vec3(xm(b), xm(b+1), xm(b+2)), v), dot(vec3(xm(b+3), xm(b+4), xm(b+5)), v), dot(vec3(xm(b+6), xm(b+7), xm(b+8)), v)); }\n"
    "uint pu(int row, int c) { return floatBitsToUint(pal[row][c]); }\n"
    "float lm(int lb, int a) { return pal[lb + (a >> 2)][a & 3]; }\n"
    "vec4 light(uint ctrl, vec4 vcol, vec3 pos, vec3 n, uint matc, uint ambc, int lb) {\n"
    "  vec4 mat = (ctrl & 1u) != 0u ? vcol : rgba(matc);\n"
    "  if ((ctrl & 2u) == 0u) return mat;\n"
    "  vec4 acc = (ctrl & 0x40u) != 0u ? vcol : rgba(ambc);\n"
    "  uint mask = ((ctrl >> 2u) & 15u) | (((ctrl >> 11u) & 15u) << 4u); uint diffn = (ctrl >> 7u) & 3u, attn = (ctrl >> 9u) & 3u;\n"
    "  for (int l = 0; l < 8; l++) { if ((mask & (1u << uint(l))) == 0u) continue;\n"
    "    int L = 16 * l; vec4 lc = rgba(floatBitsToUint(lm(lb, L + 3)));\n"
    "    vec3 lp = vec3(lm(lb,L+10), lm(lb,L+11), lm(lb,L+12)), ld = vec3(lm(lb,L+13), lm(lb,L+14), lm(lb,L+15));\n"
    "    vec3 dv = lp - pos; float d2 = dot(dv, dv), dist = sqrt(d2); vec3 ldir = dist > 0.0 ? dv / dist : dv; float att = 1.0;\n"
    "    if ((attn & 1u) != 0u) {\n"
    "      if ((attn & 2u) != 0u) { float ca = max(-dot(ldir, ld), 0.0); float num = lm(lb,L+4) + lm(lb,L+5)*ca + lm(lb,L+6)*ca*ca, den = lm(lb,L+7) + lm(lb,L+8)*dist + lm(lb,L+9)*d2; att = den != 0.0 ? max(num/den, 0.0) : 0.0; }\n"
    "      else { float h = dot(n, ld); if (dot(n, lp) <= 0.0) h = 0.0; h = max(h, 0.0); float num = lm(lb,L+4) + lm(lb,L+5)*h + lm(lb,L+6)*h*h, den = lm(lb,L+7) + lm(lb,L+8)*h + lm(lb,L+9)*h*h; att = den != 0.0 ? max(num/den, 0.0) : 0.0; ldir = lp; }\n"
    "    }\n"
    "    float d = dot(n, ldir); if (diffn == 0u) d = 1.0; else if (diffn == 2u) d = max(d, 0.0);\n"
    "    acc += lc * d * att; }\n"
    "  return mat * clamp(acc, 0.0, 1.0); }\n"
    "void main() {\n"
    "  int pb = int(a_idx.x & 0xFFFFu), nb = int(a_idx.x >> 16u); vec4 ap4 = vec4(a_pos, 1.0);\n"
    "  vec3 vp = vec3(dot(pal[pb], ap4), dot(pal[pb+1], ap4), dot(pal[pb+2], ap4));\n"
    "  bool hasn = (a_idx2.z & 1u) != 0u;\n"
    "  vec3 vn = hasn ? normalize(vec3(dot(pal[nb].xyz, a_nrm), dot(pal[nb+1].xyz, a_nrm), dot(pal[nb+2].xyz, a_nrm))) : vec3(0.0, 0.0, 1.0);\n"
    "  int sb = int(a_idx2.z >> 16u), lb = int((a_idx2.z >> 2u) & 0x3FFFu);\n"
    "  float p0 = pal[sb].x, p1 = pal[sb].y, p2 = pal[sb].z, p3 = pal[sb].w, p4 = pal[sb+1].x, p5 = pal[sb+1].y; vec4 c;\n"
    "  if (pu(sb+1, 2) == 0u) c = vec4(p0*vp.x + p1*vp.z, p2*vp.y + p3*vp.z, p4*vp.z + p5, -vp.z); else c = vec4(p0*vp.x + p1, p2*vp.y + p3, p4*vp.z + p5, 1.0);\n"
    "  float wd = xrf(0x1A), ht = xrf(0x1B), zr = xrf(0x1C), xo = xrf(0x1D) - 342.0, yo = xrf(0x1E) - 342.0, fz = xrf(0x1F);\n"
    "  gl_Position = vec4((xo/320.0 - 1.0)*c.w + (wd/320.0)*c.x, (1.0 - yo/264.0)*c.w - (ht/264.0)*c.y, (2.0*fz/16777216.0 - 1.0)*c.w + (2.0*zr/16777216.0)*c.z, c.w);\n"
    "  uint nchan = xr(0x09) & 3u; bool hc1 = (a_idx2.z & 2u) != 0u;\n"
    "  c0 = vec4(0.0); c1 = vec4(0.0);\n"
    "  if (nchan >= 1u) { c0.rgb = light(pu(sb+2,0), a_c0, vp, vn, pu(sb+3,2), pu(sb+3,0), lb).rgb; c0.a = light(pu(sb+2,2), a_c0, vp, vn, pu(sb+3,2), pu(sb+3,0), lb).a; }\n"
    "  if (nchan >= 2u) { vec4 vc = hc1 ? a_c1 : a_c0; c1.rgb = light(pu(sb+2,1), vc, vp, vn, pu(sb+3,3), pu(sb+3,1), lb).rgb; c1.a = light(pu(sb+2,3), vc, vp, vn, pu(sb+3,3), pu(sb+3,1), lb).a; }\n"
    "  vec2 tin[8] = vec2[8](a_t01.xy, a_t01.zw, a_t23.xy, a_t23.zw, a_t45.xy, a_t45.zw, a_t67.xy, a_t67.zw);\n"
    "  uint tb[8] = uint[8](a_idx.y & 0xFFFFu, a_idx.y >> 16u, a_idx.z & 0xFFFFu, a_idx.z >> 16u, a_idx2.x & 0xFFFFu, a_idx2.x >> 16u, a_idx2.y & 0xFFFFu, a_idx2.y >> 16u);\n"
    "  vec3 tc[8]; uint ngen = xr(0x3F) & 15u; bool dual = (xr(0x12) & 1u) != 0u;\n"
    "  for (int i = 0; i < 8; i++) { tc[i] = vec3(0.0, 0.0, 1.0); if (uint(i) >= ngen) continue;\n"
    "    uint g = xr(0x40 + i); bool proj = ((g >> 1u) & 1u) != 0u; uint inform = (g >> 2u) & 1u, type = (g >> 4u) & 7u, row = (g >> 7u) & 31u;\n"
    "    vec3 src = vec3(0.0, 0.0, 1.0);\n"
    "    if (row == 0u) src = a_pos; else if (row == 1u || row == 3u || row == 4u) src = a_nrm; else if (row == 2u) src = c0.rgb; else if (row >= 5u && row <= 12u) src = vec3(tin[row - 5u], 1.0);\n"
    "    if (inform == 0u) src.z = 1.0;\n"
    "    vec3 t;\n"
    "    if (type == 0u) { int mb = int(tb[i]); vec4 s4 = vec4(src, 1.0); t.x = dot(pal[mb], s4); t.y = dot(pal[mb+1], s4); t.z = proj ? dot(pal[mb+2], s4) : 1.0; }\n"
    "    else if (type == 2u) t = vec3(c0.rg, 1.0); else if (type == 3u) t = vec3(c1.rg, 1.0); else t = vec3(tin[0], 1.0);\n"
    "    if (dual) { uint pt = xr(0x50 + i); vec3 s3 = t; if ((pt & 0x100u) != 0u) s3 = normalize(s3); t = mtx34(0x500 + int(pt & 63u) * 4, s3); }\n"
    "    if (!proj) t.z = 1.0;\n"
    "    tc[i] = t; }\n"
    "  v_slot = a_idx2.w;\n"
    "  t0 = tc[0]; t1 = tc[1]; t2 = tc[2]; t3 = tc[3]; t4 = tc[4]; t5 = tc[5]; t6 = tc[6]; t7 = tc[7];\n"
    "}\n";

/* Lines and points: GX draws them as screen-aligned quads (width and size in 1/6 pixel, BP 0x22), with optional texture
 * coordinate offsets across the quad (point sprites). A geometry shader does that expansion; the vertex shader's outputs
 * are renamed (g*) for it. The vertex positions are in EFB-wide clip space: 320 x 264 pixels per unit. */
static const char *GS_HEAD =
    "#version 330 core\n"
    "in vec4 gc0[], gc1[]; in vec3 gt0[], gt1[], gt2[], gt3[], gt4[], gt5[], gt6[], gt7[]; flat in uint gv_slot[];\n"
    "out vec4 c0, c1; out vec3 t0, t1, t2, t3, t4, t5, t6, t7; flat out uint v_slot;\n"
    "uniform vec4 ex[7];\n"
    "void put(int i, vec2 d, vec2 to, uint m) {\n"
    "  vec4 p = gl_in[i].gl_Position; gl_Position = vec4(p.xy + d * p.w, p.zw);\n"
    "  c0 = gc0[i]; c1 = gc1[i]; v_slot = gv_slot[i];\n"
    "  t0 = gt0[i]; t1 = gt1[i]; t2 = gt2[i]; t3 = gt3[i]; t4 = gt4[i]; t5 = gt5[i]; t6 = gt6[i]; t7 = gt7[i];\n"
    "  if ((m & 1u) != 0u) t0.xy += to * t0.z; if ((m & 2u) != 0u) t1.xy += to * t1.z; if ((m & 4u) != 0u) t2.xy += to * t2.z; if ((m & 8u) != 0u) t3.xy += to * t3.z;\n"
    "  if ((m & 16u) != 0u) t4.xy += to * t4.z; if ((m & 32u) != 0u) t5.xy += to * t5.z; if ((m & 64u) != 0u) t6.xy += to * t6.z; if ((m & 128u) != 0u) t7.xy += to * t7.z;\n"
    "  EmitVertex(); }\n";
static const char *GS_LINES =
    "layout(lines) in; layout(triangle_strip, max_vertices = 4) out;\n"
    "void main() {\n"
    "  vec4 a = gl_in[0].gl_Position, b = gl_in[1].gl_Position;\n"
    "  vec2 d = abs(b.xy / b.w - a.xy / a.w) * vec2(320.0, 264.0); float hw = ex[2].y * 0.5;\n"
    /* steeper than wide: widen sideways, else up and down (as the hardware and Dolphin do) */
    "  vec2 off = d.y > d.x ? vec2(hw / 320.0, 0.0) : vec2(0.0, hw / 264.0); uint m = uint(ex[3].z); vec2 to = vec2(ex[3].x, 0.0);\n"
    "  put(0, -off, vec2(0.0), m); put(0, off, to, m); put(1, -off, vec2(0.0), m); put(1, off, to, m); EndPrimitive(); }\n";
static const char *GS_POINTS =
    "layout(points) in; layout(triangle_strip, max_vertices = 4) out;\n"
    "void main() {\n"
    "  float hs = ex[2].z * 0.5; vec2 o = vec2(hs / 320.0, hs / 264.0); uint m = uint(ex[3].w); float t = ex[3].y;\n"
    "  put(0, vec2(-o.x, -o.y), vec2(0.0, t), m); put(0, vec2(o.x, -o.y), vec2(t, t), m);\n"
    "  put(0, vec2(-o.x, o.y), vec2(0.0), m); put(0, vec2(o.x, o.y), vec2(t, 0.0), m); EndPrimitive(); }\n";

static int shader_uses_map(int i) { return (prog_maps >> i) & 1; }

static void key_of(u32 *k)
{
    memset(k, 0, 48 * 4);
    int n = 0;
    k[n++] = bp[0x00] & 0x3C00;                         /* stage count */
    int stages = ((bp[0x00] >> 10) & 15) + 1;
    for (int s = 0; s < stages; s++) { k[n++] = bp[0xC0 + 2 * s]; k[n++] = bp[0xC1 + 2 * s]; }
    for (int i = 0; i < 8 && n < 46; i++) k[n++] = bp[0x28 + i];   /* tev orders */
    (void)stages;
    /* ksel/swap tables and alpha test functions go into the last slots */
    u32 ks = 0; for (int i = 0; i < 8; i++) ks = ks * 31 + bp[0xF6 + i];
    k[46] = ks; k[47] = ((bp[0xF3] >> 16) & 0xFF) | ((bp[0xF1] >> 21) & 7) << 8 | ((bp[0xF1] >> 20) & 1) << 11 | ((bp[0xE8] >> 10) & 1) << 12 | (u32)batch_prim << 13;
}

static void emit(char **p, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); *p += vsprintf(*p, fmt, ap); va_end(ap);
}
static const char *cin[16] = { "prev.rgb", "prev.aaa", "r0.rgb", "r0.aaa", "r1.rgb", "r1.aaa", "r2.rgb", "r2.aaa",
                               "tex.rgb", "tex.aaa", "ras.rgb", "ras.aaa", "vec3(1.0)", "vec3(0.5)", "kon.rgb", "vec3(0.0)" };
static const char *ain[8] = { "prev.a", "r0.a", "r1.a", "r2.a", "tex.a", "ras.a", "kon.a", "0.0" };
static const char *dst[4] = { "prev", "r0", "r1", "r2" };
static void kconst(char *o, int sel, int alpha)
{
    static const char *fr[8] = { "1.0", "0.875", "0.75", "0.625", "0.5", "0.375", "0.25", "0.125" };
    if (sel < 8) { sprintf(o, alpha ? "%s" : "vec3(%s)", fr[sel]); return; }
    if (!alpha && sel >= 12 && sel < 16) { sprintf(o, "kc[%d].rgb", sel - 12); return; }
    if (sel >= 16) { const char *c = "rgba" + ((sel - 16) / 4); sprintf(o, alpha ? "kc[%d].%c" : "vec3(kc[%d].%c)", sel & 3, *c); return; }
    sprintf(o, alpha ? "1.0" : "vec3(1.0)");
}
static const char *swz(int table)
{
    static char b[4][8];
    u32 a = bp[0xF6 + 2 * table], c = bp[0xF7 + 2 * table];
    const char *ch = "rgba";
    char *o = b[table]; o[0] = ch[a & 3]; o[1] = ch[(a >> 2) & 3]; o[2] = ch[c & 3]; o[3] = ch[(c >> 2) & 3]; o[4] = 0;
    return o;
}
int glq_active(void); void glq_prog_setup(GLuint prog, int slotted, const char *names, size_t names_len);
static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, NULL); glCompileShader(s);
    if (glq_active()) return s;                          /* the render thread checks it (glq.c OP_COMPILE): no waiting here */
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "GX shader error:\n%s\n%s\n", log, src); }
    return s;
}
static Prog *build_prog(const u32 *key)
{
    static char src[32768]; char *p = src;
    int stages = ((bp[0x00] >> 10) & 15) + 1;
    u8 maps = 0;
    /* one texture map in the whole TEV (most of the game's draws): it is read through one of 16 slots, picked per vertex
       (texture merging: draws with different textures share a batch); bit 4 of the slot: an EFB copy, stored upside down */
    int slotted = 0;
    if (tm_on) { u32 m = 0; for (int s = 0; s < stages; s++) { u32 ord = bp[0x28 + s / 2] >> ((s & 1) ? 12 : 0); if ((ord >> 6) & 1) m |= 1u << (ord & 7); }
                 slotted = m && !(m & (m - 1)); }
    emit(&p, "#version 330 core\nin vec4 c0, c1; in vec3 t0, t1, t2, t3, t4, t5, t6, t7;\nout vec4 o_col;\n");
    if (slotted) emit(&p, "flat in uint v_slot; uniform sampler2D u[16];\n"
             "vec4 tsl(vec2 uv) { if ((v_slot & 16u) != 0u) uv.y = 1.0 - uv.y; switch (int(v_slot & 15u)) {\n"
             " case 0: return texture(u[0], uv); case 1: return texture(u[1], uv); case 2: return texture(u[2], uv); case 3: return texture(u[3], uv);\n"
             " case 4: return texture(u[4], uv); case 5: return texture(u[5], uv); case 6: return texture(u[6], uv); case 7: return texture(u[7], uv);\n"
             " case 8: return texture(u[8], uv); case 9: return texture(u[9], uv); case 10: return texture(u[10], uv); case 11: return texture(u[11], uv);\n"
             " case 12: return texture(u[12], uv); case 13: return texture(u[13], uv); case 14: return texture(u[14], uv); default: return texture(u[15], uv); } }\n");
    else emit(&p, "uniform sampler2D s0, s1, s2, s3, s4, s5, s6, s7;\n");
    emit(&p, "uniform vec4 kc[4]; uniform vec4 reg[4]; uniform ivec4 aref; uniform vec4 flip0, flip1; uniform vec4 ex[7];\n"
             "vec3 cl(vec3 v, bool c) { return c ? clamp(v, 0.0, 1.0) : clamp(v, -4.0, 4.0); }\n"
             "float cl(float v, bool c) { return c ? clamp(v, 0.0, 1.0) : clamp(v, -4.0, 4.0); }\n"
             "vec2 uvof(vec3 t) { return t.z != 0.0 ? t.xy / t.z : t.xy; }\n"
             "void main() {\n vec4 prev = reg[0], r0 = reg[1], r1 = reg[2], r2 = reg[3]; vec4 tex, ras, kon;\n");
    for (int s = 0; s < stages; s++) {
        u32 ce = bp[0xC0 + 2 * s], ae = bp[0xC1 + 2 * s], ord = bp[0x28 + s / 2] >> ((s & 1) ? 12 : 0);
        int tmap = ord & 7, tcoord = (ord >> 3) & 7, ten = (ord >> 6) & 1, chan = (ord >> 7) & 7;
        u32 ks = bp[0xF6 + s / 2] >> ((s & 1) ? 10 : 0);
        int kcs = (ks >> 4) & 31, kas = (ks >> 9) & 31;
        char kcol[32], kalp[32]; kconst(kcol, kcs, 0); kconst(kalp, kas, 1);
        emit(&p, " // stage %d\n", s);
        if (ten) {
            maps |= 1 << tmap;
            if (slotted) emit(&p, " tex = tsl(uvof(t%d)).%s;\n", tcoord, swz((ae >> 2) & 3));
            else emit(&p, " { vec2 uv = uvof(t%d); if (%s.%c > 0.5) uv.y = 1.0 - uv.y; tex = texture(s%d, uv).%s; }\n", tcoord,
                 tmap < 4 ? "flip0" : "flip1", "xyzw"[tmap & 3], tmap, swz((ae >> 2) & 3));
        } else emit(&p, " tex = vec4(1.0);\n");
        if (chan == 0) emit(&p, " ras = c0.%s;\n", swz(ae & 3)); else if (chan == 1) emit(&p, " ras = c1.%s;\n", swz(ae & 3));
        else emit(&p, " ras = vec4(0.0);\n");
        emit(&p, " kon = vec4(%s, %s);\n", kcol, kalp);
        /* colour */
        { int d = ce & 15, c = (ce >> 4) & 15, b = (ce >> 8) & 15, a = (ce >> 12) & 15, bias = (ce >> 16) & 3, sub = (ce >> 18) & 1, clamp_ = (ce >> 19) & 1, scale = (ce >> 20) & 3, dest = (ce >> 22) & 3;
          if (bias != 3) {
              static const char *bs[3] = { "0.0", "0.5", "-0.5" }, *sc[4] = { "1.0", "2.0", "4.0", "0.5" };
              emit(&p, " %s.rgb = cl((%s %s mix(%s, %s, %s) + vec3(%s)) * %s, %s);\n", dst[dest], cin[d], sub ? "-" : "+", cin[a], cin[b], cin[c], bs[bias], sc[scale], clamp_ ? "true" : "false");
          } else {
              int mode = (scale << 1) | sub;
              const char *cmp = (mode & 1) ? "==" : ">";
              if (mode >> 1 == 3) emit(&p, " %s.rgb = cl(%s + vec3(%s.r %s %s.r ? %s.r : 0.0, %s.g %s %s.g ? %s.g : 0.0, %s.b %s %s.b ? %s.b : 0.0), %s);\n",
                                        dst[dest], cin[d], cin[a], cmp, cin[b], cin[c], cin[a], cmp, cin[b], cin[c], cin[a], cmp, cin[b], cin[c], clamp_ ? "true" : "false");
              else emit(&p, " %s.rgb = cl(%s + ((%s).r %s (%s).r ? %s : vec3(0.0)), %s);\n", dst[dest], cin[d], cin[a], cmp, cin[b], cin[c], clamp_ ? "true" : "false");
          }
        }
        /* alpha */
        { int d = (ae >> 4) & 7, c = (ae >> 7) & 7, b = (ae >> 10) & 7, a = (ae >> 13) & 7, bias = (ae >> 16) & 3, sub = (ae >> 18) & 1, clamp_ = (ae >> 19) & 1, scale = (ae >> 20) & 3, dest = (ae >> 22) & 3;
          if (bias != 3) {
              static const char *bs[3] = { "0.0", "0.5", "-0.5" }, *sc[4] = { "1.0", "2.0", "4.0", "0.5" };
              emit(&p, " %s.a = cl((%s %s mix(%s, %s, %s) + %s) * %s, %s);\n", dst[dest], ain[d], sub ? "-" : "+", ain[a], ain[b], ain[c], bs[bias], sc[scale], clamp_ ? "true" : "false");
          } else {
              int mode = (scale << 1) | sub; const char *cmp = (mode & 1) ? "==" : ">";
              emit(&p, " %s.a = cl(%s + (%s %s %s ? %s : 0.0), %s);\n", dst[dest], ain[d], ain[a], cmp, ain[b], ain[c], clamp_ ? "true" : "false");
          }
        }
    }
    /* alpha test */
    { u32 ac = bp[0xF3]; int f0 = (ac >> 16) & 7, f1 = (ac >> 19) & 7, logic = (ac >> 22) & 3;
      static const char *fn[8] = { "false", "a < r", "a == r", "a <= r", "a > r", "a != r", "a >= r", "true" };
      static const char *lg[4] = { "&&", "||", "!=", "==" };
      char e0[64], e1[64];
      sprintf(e0, "(%s)", fn[f0]); sprintf(e1, "(%s)", fn[f1]);
      for (char *q = e0; *q; q++) if (*q == 'r' && q[-1] == ' ') *q = '0';
      emit(&p, " { int a = int(clamp(prev.a, 0.0, 1.0) * 255.0 + 0.5); int r = aref.x; bool p0 = %s; r = aref.y; bool p1 = %s; if (!(p0 %s p1)) discard; }\n",
           strstr(fn[f0], "r") ? fn[f0] : fn[f0], fn[f1], lg[logic]);
      (void)e0; (void)e1;
    }
    /* fog (BP 0xEE-0xF2, range adjust 0xE8-0xED), after the alpha test, on the final colour; the same as the hardware
       (and Dolphin): eye-space z from the 24-bit depth, minus C, through the selected curve, blended with 8-bit weights */
    emit(&p, " prev = clamp(prev, 0.0, 1.0);\n");
    { u32 f3 = bp[0xF1]; int fsel = (f3 >> 21) & 7, proj = (f3 >> 20) & 1, range = (bp[0xE8] >> 10) & 1;
      if (fsel) {
          emit(&p, " { uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);\n");
          if (!proj) emit(&p, "   float ze = (ex[0].x * 16777216.0) / (ex[0].z - float(zc >> uint(ex[0].w)));\n");
          else emit(&p, "   float ze = ex[0].x * float(zc) / 16777216.0;\n");
          if (range) emit(&p, "   float off = 2.0 * (gl_FragCoord.x / ex[2].x) - 1.0 - ex[1].w;\n"
                              "   float fi = clamp(9.0 - abs(off) * 9.0, 0.0, 9.0); int il = int(fi), iu = min(il + 1, 9);\n"
                              "   float k = mix(ex[4 + (il >> 2)][il & 3], ex[4 + (iu >> 2)][iu & 3], fract(fi));\n"
                              "   if (k > 0.0) ze *= sqrt(off * off + k * k) / k;\n");
          emit(&p, "   float fog = clamp(ze - ex[0].y, 0.0, 1.0);\n");
          static const char *ff[8] = { "", "", "", "", "fog = 1.0 - exp2(-8.0 * fog);", "fog = 1.0 - exp2(-8.0 * fog * fog);",
                                       "fog = exp2(-8.0 * (1.0 - fog));", "fog = 1.0 - fog; fog = exp2(-8.0 * fog * fog);" };
          emit(&p, "   %s\n   float wf = floor(fog * 256.0 + 0.5);\n"
                   "   prev.rgb = floor((floor(prev.rgb * 255.0 + 0.5) * (256.0 - wf) + ex[1].rgb * wf) / 256.0) / 255.0; }\n", ff[fsel]);
      }
    }
    emit(&p, " o_col = prev;\n}\n");
    /* the first time the game uses each effect, a line in the log (indirect textures and z textures are not drawn yet) */
    { static unsigned seen; unsigned f = 0; int ind = (bp[0x00] >> 16) & 7, fsel = (bp[0xF1] >> 21) & 7;
      if (fsel) f |= 1u << fsel; if (bp[0xE8] & 0x400) f |= 0x100; if (batch_prim == 1) f |= 0x200; if (batch_prim == 2) f |= 0x400;
      if (ind) f |= 0x800; for (int s2 = 0; s2 < stages; s2++) if (bp[0x10 + s2] & 0x1FFFFF) f |= 0x1000; if ((bp[0xF5] & 3) && (bp[0xF5] >> 2 & 1)) f |= 0x2000;
      static const char *nm[14] = { "", "fog type 1", "fog linear", "fog type 3", "fog exp", "fog exp2", "fog backward exp", "fog backward exp2",
                                    "fog range adjust", "lines", "points", "indirect texture stages (not drawn)", "indirect TEV ops (not drawn)", "z texture (not drawn)" };
      for (int b = 1; b < 14; b++) if ((f & ~seen) >> b & 1) fprintf(stderr, "GX effect in use: %s\n", nm[b]);
      seen |= f; }
    if (n_progs == 1024) n_progs = 0;
    Prog *pr = &progs[n_progs++];
    memcpy(pr->key, key, sizeof pr->key);
    pr->prog = glCreateProgram();
    static char *vs; if (!vs) { size_t n = strlen(VS) + 64; vs = malloc(n); char *q = strstr(VS, "PALN"); snprintf(vs, n, "%.*s%u%s", (int)(q - VS), VS, pal_cap, q + 4); }
    if (batch_prim) {               /* lines / points: the vertex shader's outputs renamed for the geometry shader */
        static char *vsg; if (!vsg) { size_t n = strlen(vs) + 512; vsg = malloc(n);
            snprintf(vsg, n, "#version 330 core\n#define c0 gc0\n#define c1 gc1\n#define t0 gt0\n#define t1 gt1\n#define t2 gt2\n#define t3 gt3\n"
                     "#define t4 gt4\n#define t5 gt5\n#define t6 gt6\n#define t7 gt7\n#define v_slot gv_slot\n%s", vs + strlen("#version 330 core\n")); }
        static char gsrc[4096]; snprintf(gsrc, sizeof gsrc, "%s%s", GS_HEAD, batch_prim == 1 ? GS_LINES : GS_POINTS);
        glAttachShader(pr->prog, compile(GL_VERTEX_SHADER, vsg)); glAttachShader(pr->prog, compile(GL_GEOMETRY_SHADER, gsrc));
        glAttachShader(pr->prog, compile(GL_FRAGMENT_SHADER, src));
    } else { glAttachShader(pr->prog, compile(GL_VERTEX_SHADER, vs)); glAttachShader(pr->prog, compile(GL_FRAGMENT_SHADER, src)); }
    glLinkProgram(pr->prog);
    if (glq_active()) {                                  /* set up on the render thread without waiting for it (glq.c prog_setup) */
        static const char names[] = "kc\0reg\0aref\0flip0\0flip1\0ex\0";
        glq_prog_setup(pr->prog, slotted, names, sizeof names);
        pr->u_kc = 0x40000000; pr->u_reg = 0x40000001; pr->u_aref = 0x40000002; pr->u_flip0 = 0x40000003; pr->u_flip1 = 0x40000004; pr->u_ex = 0x40000005;
    } else {
        GLint ok; glGetProgramiv(pr->prog, GL_LINK_STATUS, &ok);
        if (!ok) { char log[2048]; glGetProgramInfoLog(pr->prog, sizeof log, NULL, log); fprintf(stderr, "GX link error: %s\n", log); }
        glUseProgram(pr->prog);
        if (slotted) for (int i = 0; i < 16; i++) { char n[8]; snprintf(n, sizeof n, "u[%d]", i); glUniform1i(glGetUniformLocation(pr->prog, n), i); }
        else for (int i = 0; i < 8; i++) { char n[4] = { 's', (char)('0' + i), 0 }; glUniform1i(glGetUniformLocation(pr->prog, n), i); }
        glUniformBlockBinding(pr->prog, glGetUniformBlockIndex(pr->prog, "XFMem"), 0);
        glUniformBlockBinding(pr->prog, glGetUniformBlockIndex(pr->prog, "XFReg"), 1);
        glUniformBlockBinding(pr->prog, glGetUniformBlockIndex(pr->prog, "Pal"), 2);
        pr->u_kc = glGetUniformLocation(pr->prog, "kc"); pr->u_reg = glGetUniformLocation(pr->prog, "reg");
        pr->u_aref = glGetUniformLocation(pr->prog, "aref"); pr->u_flip0 = glGetUniformLocation(pr->prog, "flip0"); pr->u_flip1 = glGetUniformLocation(pr->prog, "flip1"); pr->u_ex = glGetUniformLocation(pr->prog, "ex");
    }
    pr->maps = maps; pr->slotted = (u8)slotted;
    st_shaders++;
    return pr;
}
/* GX fog floats: 11-bit mantissa, 8-bit exponent, sign (BP 0xEE a, 0xF1 c), widened to IEEE single */
static float fogf(u32 v) { u32 i = ((v >> 19) & 1) << 31 | ((v >> 11) & 0xFF) << 23 | (v & 0x7FF) << 12; float f; memcpy(&f, &i, 4); return f; }
/* the ex[7] uniform: fog A, C, B magnitude, B shift; fog colour (0-255) and range centre; viewport width in GL pixels,
   line width and point size (EFB pixels); line / point texture offsets and the texcoords they apply to; range K[10] */
static void fog_lp_params(float *x)
{
    memset(x, 0, 28 * 4);
    x[0] = fogf(bp[0xEE]); x[1] = fogf(bp[0xF1]); x[2] = (float)(bp[0xEF] & 0xFFFFFF); x[3] = (float)(bp[0xF0] & 31);
    u32 fc = bp[0xF2]; x[4] = (float)((fc >> 16) & 255); x[5] = (float)((fc >> 8) & 255); x[6] = (float)(fc & 255);
    float wd = xfr(0x1A); if (wd < 0) wd = -wd; if (wd < 1.f) wd = 320.f;
    float c = (float)((int)(bp[0xE8] & 0x3FF) - 342) / (2.f * wd); x[7] = c * 2.f - 1.f;
    x[8] = 2.f * wd * (float)scale_px;
    u32 lp = bp[0x22]; x[9] = (float)(lp & 255) / 6.f; x[10] = (float)((lp >> 8) & 255) / 6.f;
    static const float toff[8] = { 0.f, 1.f / 16, 1.f / 8, 1.f / 4, 1.f / 2, 1.f, 1.f, 1.f };
    x[12] = toff[(lp >> 16) & 7]; x[13] = toff[(lp >> 19) & 7];
    u32 lm = 0, pm = 0; for (int i = 0; i < 8; i++) { u32 s = bp[0x30 + 2 * i]; lm |= ((s >> 18) & 1) << i; pm |= ((s >> 19) & 1) << i; }
    x[14] = (float)lm; x[15] = (float)pm;
    for (int i = 0; i < 5; i++) { u32 k = bp[0xE9 + i]; x[16 + 2 * i] = (float)((k >> 12) & 0xFFF) / 256.f * 4.f; x[17 + 2 * i] = (float)(k & 0xFFF) / 256.f * 4.f; }
}
/* Shader warm-up. Every TEV setup the game has used is noted in shaders.cache beside the exe (the BP registers that make
   the shader); at the first draw of the next run they are all built again, so a level's shaders are ready before they are
   needed instead of being compiled mid-play (a hitch on the first sight of an effect). MOHF_SHADERCACHE=0: off. */
static const u8 sc_regs[] = { 0x00, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F,
    0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF,
    0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF,
    0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xF3, 0xF1, 0xE8 };
static int sc_on = -1, sc_warming;
static FILE *sc_file;
static void shader_cache_note(void)
{
    if (sc_on <= 0 || sc_warming) return;
    if (!sc_file) sc_file = fopen("shaders.cache", "a");
    if (!sc_file) { sc_on = 0; return; }
    fprintf(sc_file, "S1 %d %d", tm_on, batch_prim);
    for (size_t i = 0; i < sizeof sc_regs; i++) fprintf(sc_file, " %X", bp[sc_regs[i]]);
    fprintf(sc_file, "\n"); fflush(sc_file);
}
static void shader_warm(void)
{
    if (sc_on >= 0) return;
    { const char *e = getenv("MOHF_SHADERCACHE"); sc_on = !(e && e[0] == '0'); }
    if (!sc_on) return;
    FILE *f = fopen("shaders.cache", "r"); if (!f) return;
    u32 save[sizeof sc_regs]; for (size_t i = 0; i < sizeof sc_regs; i++) save[i] = bp[sc_regs[i]];
    int save_prim = batch_prim, built = 0, lines = 0; double t0 = plat_time();
    char line[1024]; sc_warming = 1;
    while (fgets(line, sizeof line, f)) {
        int tm, prim, used; char *q = line;
        if (sscanf(q, "S1 %d %d%n", &tm, &prim, &used) != 2 || tm != tm_on || prim < 0 || prim > 2) continue;
        q += used; size_t i = 0; u32 v[sizeof sc_regs];
        for (; i < sizeof sc_regs; i++) { if (sscanf(q, " %X%n", &v[i], &used) != 1) break; q += used; }
        if (i != sizeof sc_regs) continue;
        lines++;
        for (i = 0; i < sizeof sc_regs; i++) bp[sc_regs[i]] = v[i];
        batch_prim = prim;
        u32 key[48]; key_of(key); int have = 0;
        for (int k = 0; k < n_progs && !have; k++) if (!memcmp(progs[k].key, key, sizeof key)) have = 1;
        if (!have && n_progs < 1000) { build_prog(key); built++; }
    }
    sc_warming = 0; fclose(f);
    for (size_t i = 0; i < sizeof sc_regs; i++) bp[sc_regs[i]] = save[i];
    batch_prim = save_prim; cur_prog = NULL;
    fprintf(stderr, "shader warm-up: %d shaders from %d notes in shaders.cache (%.0f ms to queue)\n", built, lines, (plat_time() - t0) * 1000);
}
static float s11(u32 v) { s32 x = (s32)(v << 21) >> 21; return x / 255.f; }
static float tev_konst[4][4], tev_reg[4][4];
static void shader_bind(void)
{
    u32 key[48]; key_of(key);
    if (sc_on < 0) { shader_warm(); key_of(key); }
    Prog *pr = NULL;
    if (cur_prog && !memcmp(cur_prog->key, key, sizeof key)) pr = cur_prog;
    for (int i = 0; !pr && i < n_progs; i++) if (!memcmp(progs[i].key, key, sizeof key)) pr = &progs[i];
    if (!pr) { pr = build_prog(key); shader_cache_note(); }
    if (pr != cur_prog) glUseProgram(pr->prog);
    cur_prog = pr; prog_maps = pr->maps;
    /* tev registers and konst colours (BP 0xE0-0xE7: lo = R/A, hi = B/G, bit 23 = konst) */
    for (int i = 0; i < 4; i++) {
        u32 lo = bp[0xE0 + 2 * i], hi = bp[0xE1 + 2 * i];
        float r = s11(lo), a = s11(lo >> 12), b = s11(hi), g = s11(hi >> 12);
        if (lo & 0x800000) { tev_konst[i][0] = r; tev_konst[i][3] = a; } else { tev_reg[i][0] = r; tev_reg[i][3] = a; }
        if (hi & 0x800000) { tev_konst[i][2] = b; tev_konst[i][1] = g; } else { tev_reg[i][2] = b; tev_reg[i][1] = g; }
    }
    /* uniforms only when they differ from what this program last had */
    float u[34 + 28]; memcpy(u, tev_konst, 64); memcpy(u + 16, tev_reg, 64);
    u[32] = (float)(bp[0xF3] & 255); u[33] = (float)((bp[0xF3] >> 8) & 255);
    float *ex = u + 34; fog_lp_params(ex);
    if (pr->have_u && !memcmp(u, pr->last_u, sizeof u)) return;
    pr->have_u = 1; memcpy(pr->last_u, u, sizeof u);
    glUniform4fv(pr->u_kc, 4, &tev_konst[0][0]); glUniform4fv(pr->u_reg, 4, &tev_reg[0][0]);
    if (pr->u_ex >= 0) glUniform4fv(pr->u_ex, 7, ex);
    GLint ar[4] = { (GLint)(bp[0xF3] & 255), (GLint)((bp[0xF3] >> 8) & 255), 0, 0 }; glUniform4iv(pr->u_aref, 1, ar);
}
static void shader_flips(void)
{
    float f0[4], f1[4]; for (int i = 0; i < 4; i++) { f0[i] = (float)tex_flipped[i]; f1[i] = (float)tex_flipped[4 + i]; }
    if (cur_prog->have_f && !memcmp(cur_prog->last_f, f0, 16) && !memcmp(cur_prog->last_f + 4, f1, 16)) return;
    cur_prog->have_f = 1; memcpy(cur_prog->last_f, f0, 16); memcpy(cur_prog->last_f + 4, f1, 16);
    glUniform4fv(cur_prog->u_flip0, 1, f0); glUniform4fv(cur_prog->u_flip1, 1, f1);
}
