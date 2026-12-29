# Functions that the game reaches only through a code address it builds itself (lis + addi/addic/ori, later mtctr/bctrl, no descriptor) are called
# through a pointer: their callers read r3/r4/f1/f2/v2 like those of any indirect call, so the register analysis must count these as results
# (tools/ppurecomp/regs.cpp, "taken"). Killzone 3 1.14: 136 such functions, among them the manager's callback thunks (0xCA9C54) whose r3 = 1 means
# "call me again"; without it the first-person arms were animated once and never again (docs/STATUS.md 20 December 2026).
# The scan is written anew here, independently of tools/ppurecomp/main.cpp; the recompiler's answer comes from KZ_PPU_RESULTS.
# usage: tests/ppu/built_calls.sh [EBOOT [hooks.txt]] (builds the recompiler, runs it with KZ_PPU_RESULTS, then this: built_calls.py EBOOT results.txt)
import re, struct, sys, glob, os
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
eboot = sys.argv[1] if len(sys.argv) > 1 else '../BCUS98234/USRDIR/EBOOT.elf'
results = sys.argv[2] if len(sys.argv) > 2 else 'build/tests/built_calls/results.txt'
d = open(eboot, 'rb').read()
phoff, phn = struct.unpack('>Q', d[32:40])[0], struct.unpack('>H', d[56:58])[0]
segs = []
for i in range(phn):
    t, f, off, va, pa, fs, ms, al = struct.unpack('>IIQQQQQQ', d[phoff + i * 56: phoff + i * 56 + 56])
    if t == 1 and fs: segs.append((va, off, fs))
def rd(va):
    for v, o, n in segs:
        if v <= va < v + n: return struct.unpack('>I', d[o + va - v: o + va - v + 4])[0]
    return None
shoff, shn = struct.unpack('>Q', d[40:48])[0], struct.unpack('>H', d[60:62])[0]
lo, hi = 1 << 32, 0
for i in range(shn):
    s = shoff + i * 64
    if struct.unpack('>I', d[s + 4:s + 8])[0] == 1 and struct.unpack('>Q', d[s + 8:s + 16])[0] & 4:
        va, sz = struct.unpack('>Q', d[s + 16:s + 24])[0], struct.unpack('>Q', d[s + 32:s + 40])[0]; lo, hi = min(lo, va), max(hi, va + sz)
built = set()
for a in range(lo, hi - 4, 4):
    w = rd(a)
    if w >> 26 != 15 or (w >> 16 & 31): continue                      # lis rt, hi
    rt, h = w >> 21 & 31, (w & 0xFFFF) << 16
    for b in range(a + 4, min(a + 96, hi), 4):
        x = rd(b); op = x >> 26
        if op in (12, 13, 14) and (x >> 16 & 31) == rt: t = (h + ((x & 0xFFFF) ^ 0x8000) - 0x8000) & 0xFFFFFFFF   # addic, addic., addi
        elif op == 24 and (x >> 21 & 31) == rt: t = h | (x & 0xFFFF)                                                   # ori
        elif (x >> 21 & 31) == rt and not (36 <= op <= 47) and op != 62: break
        else: continue
        if lo <= t < hi and not t & 3 and rd(t) >> 16 == 0xF821 and (rd(t) & 0x8000): built.add(t)   # stdu r1,-n(r1)
        break
res = {}
for line in open(results):
    a, taken, names = line.split(' ', 2); res[int(a, 16)] = (taken == '1', names.strip())
need = ('r3', 'f1', 'v2')   # names() writes ranges: "r3-4 f1-2 v2"
bad = []
for t in sorted(built):
    if t not in res: bad.append('%08X: no function' % t); continue
    taken, names = res[t]
    if not taken or not all(any(w == n or w.startswith(n + '-') for w in names.split()) for n in need): bad.append('%08X: taken %d, results %s' % (t, taken, names))
print('built code addresses: %d functions, %d without the results of an indirect call' % (len(built), len(bad)))
for b in bad[:20]: print('  ' + b)
sys.exit(1 if bad or not built else 0)
