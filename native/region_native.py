"""Register promotion for hot loops of the generated chunks (apply_inject.py runs it after optimize_chunks).

A region of a chunk (a loop, from its first label up to the label after it) is copied into a static function of its own
where the guest registers it uses (ctx->gpr / fpr / ps1) are C locals instead of fields of the CPU state: the same C
statements, the same helpers, so the same results bit for bit, but the host compiler can keep the registers in machine
registers (in the chunk every RAM store may alias the CPU state, so each register is reloaded and stored again around
it). The registers are written back to the CPU state before each call out of the region, at every exit and wherever
the region returns to the dispatcher (time slice end); a native inject at the region's entry label calls the function:
    <entry> { int r_ = region_<start>(ctx, mram_, mrsz_, &fp_ok); if (r_ > 0) return; if (r_ == 0) goto label_<end>; }
(-1: not taken, the chunk's own code runs). Region list: REGIONS below."""
import re

# chunk base, first label, entry label (the loop's condition, where the inject sits), label after the region
REGIONS = [
    ('8007DE80', '8007E154', '8007E7B4', '8007E7BC'),   # CParticleSystem::RenderSystem: one particle (mostly smoke) a turn
]

# the stack-frame copy below measured slower on the particle loop (~1,100 short calls a frame: the copy in and out costs more
# than the address checks it saves), so it is off
STACK_COPY = False

def _region_fn(body, start, entry):
    body = '\n'.join(l for l in body.split('\n') if '/* native inject */' not in l)
    gp = sorted(set(int(x) for x in re.findall(r'ctx->gpr\[(\d+)\]', body)))
    fp = sorted(set(int(x) for x in re.findall(r'ctx->fpr\[(\d+)\]', body)))
    p1 = sorted(set(int(x) for x in re.findall(r'ctx->ps1\[(\d+)\]', body)))
    # the per-instruction FP availability checks: done once on entry
    body = re.sub(r'^\s*if \(!fp_ok\) \{ if \(!ppc_fp_available_inline\(ctx, 0x[0-9A-F]+u\)\) return; fp_ok = 1; \}\n', '', body, flags=re.M)
    # ctx->pc bookkeeping between instructions: dropped (calls and returns set it themselves)
    body = re.sub(r'^    ctx->pc = 0x[0-9A-F]+u;\n', '', body, flags=re.M)
    # calls: registers out before, back in after
    body = re.sub(r'^(\s*)ctx->lr = (0x[0-9A-F]+u);', r'\1RN_FLUSH(); ctx->lr = \2;', body, flags=re.M)
    body = re.sub(r'^(\s*)dolrecomp_call_leave\(\);', r'\1dolrecomp_call_leave(); RN_LOAD();', body, flags=re.M)
    # returns to the dispatcher (after a call that didn't come back, a time slice end): registers out, return 1
    body = re.sub(r'\breturn;', '{ RN_FLUSH(); return 1; }', body)
    # 32-bit stores: the write-gather pipe (0xCC008xxx, the vertex stream) checked first, inline, instead of after
    # the RAM check and a call to the out-of-line slow path (same result: the pipe isn't RAM)
    body = re.sub(r'\bmohf_w32\(ctx, mram_, mrsz_, ea, ', 'RN_W32(ea, ', body)
    # the stack frame (r1 + constant, r1 never changes here) lives in a local copy while the loop runs: no address
    # checks, and the compiler can see through the int->float conversions done through the stack. Written back to RAM
    # before every call and every exit, read again after calls. Nothing else in the loop points into the frame.
    offs = [int(x) for x in re.findall(r'u32 ea = ctx->gpr\[1\] \+ \(u32\)\(s32\)\((-?\d+)\);', body)]
    stk = None
    if STACK_COPY and offs and not re.search(r'ctx->gpr\[1\] =', body):
        lo, hi = min(offs) & ~7, (max(offs) + 8 + 7) & ~7
        stk = (lo, hi)
        def blk(m):
            t = m.group(0); off = int(m.group(1)) - lo
            for n in ('8', '16', '32', '64'):
                rd = {'8': 'RN_S[%d]', '16': 'read_be16(RN_S + %d)', '32': 'read_be32(RN_S + %d)', '64': 'read_be64(RN_S + %d)'}[n] % off
                t = t.replace('mohf_r%s(ctx, mram_, mrsz_, ea)' % n, rd)
                wr = {'8': 'RN_S[%d] = (u8)(' % off, '16': 'write_be16(RN_S + %d, ' % off, '32': 'write_be32(RN_S + %d, ' % off, '64': 'write_be64(RN_S + %d, ' % off}[n]
                t = re.sub(r'mohf_w%s\(ctx, mram_, mrsz_, ea, (.*)\);' % n, lambda q: wr + q.group(1) + ');', t)
                if n == '32': t = re.sub(r'RN_W32\(ea, (.*)\);', lambda q: wr + q.group(1) + ');', t)
            return t
        body = re.sub(r'u32 ea = ctx->gpr\[1\] \+ \(u32\)\(s32\)\((-?\d+)\);\n(?:(?!\n    \}).)*', blk, body, flags=re.S)
    body = re.sub(r'\bctx->gpr\[(\d+)\]', r'R_\1', body)
    body = re.sub(r'\bctx->fpr\[(\d+)\]', r'F_\1', body)
    body = re.sub(r'\bctx->ps1\[(\d+)\]', r'P_\1', body)
    sflush = ' memcpy(mram_ + rn_so, RN_S, sizeof RN_S);' if stk else ''
    sload = ' memcpy(RN_S, mram_ + rn_so, sizeof RN_S);' if stk else ''
    sdecl = (' u8 RN_S[%d]; const u32 rn_so = (ctx->gpr[1] & ~0x40000000u) - 0x80000000u + (u32)(%d); if (rn_so > mrsz_ - sizeof RN_S) return -1;' % (stk[1] - stk[0], stk[0])) if stk else ''
    flush = ' '.join(['ctx->gpr[%d] = R_%d;' % (r, r) for r in gp] + ['ctx->fpr[%d] = F_%d;' % (r, r) for r in fp] + ['ctx->ps1[%d] = P_%d;' % (r, r) for r in p1])
    load = ' '.join(['R_%d = ctx->gpr[%d];' % (r, r) for r in gp] + ['F_%d = ctx->fpr[%d];' % (r, r) for r in fp] + ['P_%d = ctx->ps1[%d];' % (r, r) for r in p1])
    # the entry block's cycle charge was already made by the caller (the inject sits after it)
    m = re.search(r'^label_%s:\n    ctx->downcount -= (\d+);' % entry, body, flags=re.M)
    credit = '    ctx->downcount += %s;   /* charged by the caller */\n' % m.group(1) if m else ''
    decl = ' '.join(['u32 R_%d;' % r for r in gp] + ['f64 F_%d;' % r for r in fp] + ['f64 P_%d;' % r for r in p1])
    flush += sflush; load += sload; decl += sdecl
    return ('/* region_native.py: %s.. as one function with the guest registers in locals */\n'
            'static int region_%s(CPUState* ctx, u8* const mram_, const u32 mrsz_, int* fp_okp)\n{\n'
            '    if (!*fp_okp) { if (!ppc_fp_available_inline(ctx, 0x%su)) return -1; *fp_okp = 1; }\n'
            '    int fp_ok = 1; %s\n'
            '#define RN_FLUSH() do { %s } while (0)\n#define RN_LOAD() do { %s } while (0)\n'
            '#define RN_W32(a, v) do { u32 a_ = (a), v_ = (v); if ((a_ >> 12) == 0xCC008u) mohf_wgp32(v_); else mohf_w32(ctx, mram_, mrsz_, a_, v_); } while (0)\n'
            '    RN_LOAD();\n%s    goto label_%s;\n%s\n    RN_FLUSH(); *fp_okp = fp_ok; return 0;\n'
            '#undef RN_FLUSH\n#undef RN_LOAD\n#undef RN_W32\n}\n') % (start, start, entry, decl, flush, load, credit, entry, body)

def chunk(name, s):
    for base, start, entry, end in REGIONS:
        if base not in name: continue
        a = s.find('\nlabel_%s:' % start); b = s.find('\nlabel_%s:' % end)
        if a < 0 or b < 0 or b < a: continue
        fn = _region_fn(s[a + 1:b], start, entry)
        k = s.find('\nvoid func_%s(' % base)
        if k < 0: continue
        s = s[:k + 1] + fn + s[k + 1:]
    return s
