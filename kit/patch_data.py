"""Game-data fixes for Medal of Honor: Frontline (USA, GMFE69), applied to YOUR extracted disc files.

usage: python -I patch_data.py <game\\files folder> [--revert] [--check]

Nothing from the game is shipped: each fix is a set of edits computed here and applied only to a
file whose SHA-256 matches the original disc's, so a different or already-patched file is left alone.
The original file is kept in <game>\\data-patch-backup\\ (outside files\\, so the game never sees it);
--revert puts it back.

Fix 1 -- Gerritt waits for the player (Operation Rapunzel, issue #7)
  DATA\\2\\2_3\\level.viv, script class Prisoner_Buddy. In the original game Gerritt walks his whole
  spline path to the balcony as soon as he is freed, wherever the player is; a player who leaves him
  to look for the painting or the clocks comes back to find him gone. This adds a "wait" state
  (state 9) to his logic machine 0, using the game's own buddy line-of-sight check
  (RegisterBuddyPlayerCheck, the one AlliedBuddy uses in mission 2_1):
    state 3 (walking), on entry:  StopBuddyPlayerCheck(0)
                                  RegisterBuddyPlayerCheck(1, 15.0, player, 235, 1)
                                  -> event 235 when the player is more than 15 units away or out of sight
    state 3, on event 235:        go to state 9
    state 9 (new), on entry:      AIStopSplinePathWalk(); SendEventSelf(36, 31)  (the same stop-and-
                                  idle animation as his "heard a noise" pause, state 6)
                                  StopBuddyPlayerCheck(0)
                                  RegisterBuddyPlayerCheck(0, 10.0, player, 234, 1)
                                  -> event 234 once the player is within 10 units and in sight
    state 9, on event 234:        go back to state 3 (which resumes the walk: AIContinueSplinePathWalk)
  StopBuddyPlayerCheck(0) removes this object's one pending check (BSSchedule::Unregister(BSObject)),
  so at most one is ever registered for him; the checks are one-shot. Everything else in his script
  (the balcony, the objectives check, the jump) is unchanged.
"""
import hashlib, os, shutil, struct, sys

# ------------------------------------------------------------------ BSScript bytecode
OP_JMP, OP_PUSH, OP_POP, OP_BREAK, OP_NEXTSTATE, OP_BIF = 1, 17, 18, 22, 23, 26
BIF_STOP_BUDDY_CHECK, BIF_REGISTER_BUDDY_CHECK, BIF_GET_OBJ_INFO = 16, 10, 99
BIF_STOP_SPLINE_WALK, BIF_SEND_EVENT_SELF = 37, 89


def w(op, arg=0): return ((arg & 0xffff) << 16) | op
def push(v): return [w(OP_PUSH), v & 0xffffffff]
def pushf(f): return [w(OP_PUSH), struct.unpack('<I', struct.pack('<f', f))[0]]
def bif(i): return [w(OP_BIF, i)]
def nextstate(s): return push(s) + [w(OP_NEXTSTATE)]
BREAK = [w(OP_BREAK, 0)]


def buddy_check(invert, rng, event):
    """StopBuddyPlayerCheck(0); RegisterBuddyPlayerCheck(invert, rng, GetObjInfo(1,0,0), event, 1)"""
    return (push(0) + bif(BIF_STOP_BUDDY_CHECK) +
            push(invert) + pushf(rng) + push(1) + push(0) + push(0) + bif(BIF_GET_OBJ_INFO) +
            push(event) + push(1) + bif(BIF_REGISTER_BUDDY_CHECK) + [w(OP_POP, 1)])


AWAY_EVENT, BACK_EVENT = 235, 234
AWAY_RANGE, BACK_RANGE = 15.0, 10.0
WAIT_STATE, WALK_STATE = 9, 3


def patch_prisoner_buddy(sin, cbs):
    sin, cbs = bytearray(sin), bytearray(cbs)
    u32 = lambda b, o: struct.unpack_from('<I', b, o)[0]
    # --- layout checks (this exact class: 3 machines, machine 0 has 9 states and 324 code words)
    assert sin[:15] == b'BSSCRIPTFILETAG' and cbs[:15] == b'BSSCRIPTFILETAG'
    M0 = 0xC8                                   # machine 0 record
    assert struct.unpack_from('<H', sin, 0xBC)[0] == 3 and u32(cbs, 100) == 3
    assert u32(sin, M0 + 4) == 324 and struct.unpack_from('<H', sin, M0 + 12)[0] == 9
    assert u32(cbs, 104) == 324
    nwords = 324
    code = [u32(cbs, 108 + 4 * i) for i in range(nwords)]
    assert code[0xa0] == w(OP_BREAK, 0)         # end of state 3's entry
    assert code[0x9f] == w(OP_BIF, BIF_SEND_EVENT_SELF)

    # --- new code, appended to machine 0's block
    new = []
    tail3 = nwords + len(new); new += buddy_check(1, AWAY_RANGE, AWAY_EVENT) + BREAK
    on_away = nwords + len(new); new += nextstate(WAIT_STATE) + BREAK
    entry9 = nwords + len(new)
    new += (bif(BIF_STOP_SPLINE_WALK) + push(36) + push(31) + bif(BIF_SEND_EVENT_SELF) +
            buddy_check(0, BACK_RANGE, BACK_EVENT) + BREAK)
    on_back = nwords + len(new); new += nextstate(WALK_STATE) + BREAK
    code[0xa0] = w(OP_JMP, tail3 - 0xa0)        # state 3 entry now ends in the check registration
    code += new

    # --- cbs: machine 0 word count, its code, then machines 1 and 2 as they were
    cbs = cbs[:104] + struct.pack('<I', len(code)) + b''.join(struct.pack('<I', x) for x in code) + cbs[108 + 4 * nwords:]

    # --- sin: machine 0 (ninh 0): 1 inherited-block word at 0x11C, 9 state offsets at 0x120,
    # 9 state records (20 bytes) at 0x144, then event entries (8 bytes): state 0 x2, state 3 x3,
    # state 6 x1, then message entries. The loader (BSFileReadClass) walks these in order from the
    # counts; the stored offsets/pointers are only checked for -1/-2.
    REC, EVT = 0x144, 0x1F8
    rec3 = REC + 3 * 20
    assert sin[rec3 + 16] == 3 and sin[REC + 6 * 20 + 16] == 1
    assert struct.unpack_from('<IHBB', sin, EVT + 5 * 8)[1] == 77      # state 6's event 77 entry
    assert struct.unpack_from('<I', sin, EVT + 6 * 8 + 4)[0] == 0x10001  # first message entry
    s = sin
    struct.pack_into('<I', s, M0 + 4, len(code))
    struct.pack_into('<H', s, M0 + 12, 10)
    s[rec3 + 16] = 4
    evt = lambda code_off, ev: struct.pack('<IHBB', code_off, ev, 1, 3)      # flags as state 3's
    rec9 = struct.pack('<IIIhBBB3x', entry9, 0, 0, 0, 1, 0, 1)
    # insert from the back so earlier offsets stay valid
    s[EVT + 6 * 8:EVT + 6 * 8] = evt(on_back, BACK_EVENT)    # state 9's events (after state 6's)
    s[EVT + 5 * 8:EVT + 5 * 8] = evt(on_away, AWAY_EVENT)    # 4th event of state 3
    s[EVT:EVT] = rec9                                        # state 9 record
    s[REC:REC] = struct.pack('<I', 9 * 20)                   # state 9 offset
    return bytes(s), bytes(cbs)


# ------------------------------------------------------------------ EA C0FB .viv archives
def viv_read(d):
    assert d[:2] == b'\xc0\xfb'
    hs, cnt = struct.unpack('>HH', d[2:6]); p = 6; ents = []
    for _ in range(cnt):
        off = int.from_bytes(d[p:p + 3], 'big'); sz = int.from_bytes(d[p + 3:p + 6], 'big'); p += 6
        e = d.index(b'\0', p); ents.append([d[p:e], d[off:off + sz], off]); p = e + 1
    return hs, ents


def viv_write(hs, ents, align=64):
    head = bytearray(b'\xc0\xfb' + struct.pack('>HH', hs, len(ents)))
    for name, _, _ in ents: head += bytes(6) + name + b'\0'
    off = -(-len(head) // align) * align; out = bytearray(head) + bytes(off - len(head)); p = 6
    for name, data, _ in ents:
        assert off < 1 << 24 and len(data) < 1 << 24
        out[p:p + 6] = off.to_bytes(3, 'big') + len(data).to_bytes(3, 'big'); p += 6 + len(name) + 1
        out += data; off += len(data)
        pad = -off % align
        if name != ents[-1][0]: out += bytes(pad); off += pad
    return bytes(out)


# ------------------------------------------------------------------ the fixes
def fix_gerritt(viv):
    hs, ents = viv_read(viv)
    assert viv_write(hs, ents) == viv, 'level.viv layout not understood'
    byname = {e[0]: e for e in ents}
    sin, cbs = byname[b'Prisoner_Buddy.sin'], byname[b'Prisoner_Buddy.cbs']
    sin[1], cbs[1] = patch_prisoner_buddy(sin[1], cbs[1])
    return viv_write(hs, ents)


FIXES = [  # (name, file under files\, original SHA-256, patched SHA-256, function)
    ('Gerritt waits for the player (Operation Rapunzel)', r'DATA\2\2_3\level.viv',
     '04d79e60af5eea5bb01e2263839f5532e45c374eb7feb7fd22b3f0f4722e58f0',
     '833cfe0fad038314f60d7e6ebd9951d02b0a5e1974267c4db93c1da6cda26a5e', fix_gerritt),
]


def sha(b): return hashlib.sha256(b).hexdigest()


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if len(args) != 1: print(__doc__); return 2
    files = os.path.abspath(args[0]); backup = os.path.join(os.path.dirname(files), 'data-patch-backup')
    revert, check = '--revert' in sys.argv, '--check' in sys.argv
    bad = 0
    for name, rel, orig, done, fn in FIXES:
        f = os.path.join(files, *rel.split('\\')); b = os.path.join(backup, *rel.split('\\'))  # works on Linux too
        data = open(f, 'rb').read(); h = sha(data)
        if revert:
            if h == done and os.path.exists(b) and sha(open(b, 'rb').read()) == orig:
                shutil.copyfile(b, f); print('reverted:', name)
            else: print('not patched, left alone:', name)
            continue
        if h == done: print('already applied:', name); continue
        if h != orig: print('SKIPPED (not the original disc file):', name, rel); bad += 1; continue
        new = fn(data)
        if sha(new) != done: print('FAILED (unexpected result):', name); bad += 1; continue
        if check: print('would apply:', name); continue
        os.makedirs(os.path.dirname(b), exist_ok=True)
        if not os.path.exists(b): shutil.copyfile(f, b)
        tmp = f + '.tmp'
        open(tmp, 'wb').write(new); os.replace(tmp, f)
        print('applied:', name)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
