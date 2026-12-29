"""Small exact SPU interpreter for the MLAA functions (the opcodes 0x8630 uses), with the port's float semantics from mlaa_ref.py
(truncation, no denormals, frest from the port's table). Used to check models of wws30 functions against the code itself.
run(ls, regs, pc, stop_on='bi') : ls a bytearray of 0x40000, regs a list of 128 lists of 4 uint32; returns when 'bi $0' runs.
load_snap(path) -> (ls, regs) from an MLAA_SNAP file (tests/post_kz3/mlaa_harness.cpp)."""
import os, sys, struct
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'spurecomp')); sys.path.insert(0, HERE)
from spu_isa import decode, target, pcrel, absaddr
import mlaa_ref as R
M = 0xFFFFFFFF
def sx(v, b): return v - (1 << b) if v >> (b - 1) & 1 else v
def load_snap(path):
    d = open(path, 'rb').read(); ls = bytearray(d[:0x40000])
    regs = [list(struct.unpack('>4I', d[0x40000 + k * 16:0x40010 + k * 16][::-1])) for k in range(128)]
    return ls, regs
def q2b(q): return struct.pack('>4I', *q)
def b2q(b): return list(struct.unpack('>4I', bytes(b)))
recip = R.f_recip   # the port's fi(x, frest(x)) (see mlaa_ref.f_recip)
_dec = {}
def run(ls, R_, pc, hook=None, maxn=10_000_000):
    n = 0; est = {}
    while True:
        i = _dec.get(pc)
        if i is None:
            i = _dec[pc] = decode(struct.unpack('>I', ls[pc:pc + 4])[0], pc)
        if hook: hook(pc, i, R_)
        nm = i.name; t = i.rt; a = R_[i.ra]; b = R_[i.rb]; o = None; npc = pc + 4
        if nm in ('nop', 'lnop', 'hbrr', 'hbr', 'hbra'): pass
        elif nm == 'shufb':
            src = q2b(a) + q2b(b); c = q2b(R_[i.rc]); ob = bytearray(16)
            for k in range(16):
                s = c[k]
                ob[k] = 0 if (s & 0xC0) == 0x80 else 0xFF if (s & 0xE0) == 0xC0 else 0x80 if (s & 0xE0) == 0xE0 else src[s & 31]
            o = b2q(ob)
        elif nm == 'lqx': ad = (a[0] + b[0]) & 0x3FFF0; o = b2q(ls[ad:ad + 16])
        elif nm == 'lqr': ad = pcrel(i) & 0x3FFF0; o = b2q(ls[ad:ad + 16])
        elif nm == 'lqd': ad = (a[0] + i.imm * 16) & 0x3FFF0; o = b2q(ls[ad:ad + 16])
        elif nm == 'stqd': ad = (a[0] + i.imm * 16) & 0x3FFF0; ls[ad:ad + 16] = q2b(R_[t])
        elif nm == 'and': o = [x & y for x, y in zip(a, b)]
        elif nm == 'andc': o = [x & ~y & M for x, y in zip(a, b)]
        elif nm == 'or': o = [x | y for x, y in zip(a, b)]
        elif nm == 'selb': c = R_[i.rc]; o = [(x & ~z | y & z) & M for x, y, z in zip(a, b, c)]
        elif nm == 'a': o = [(x + y) & M for x, y in zip(a, b)]
        elif nm == 'sf': o = [(y - x) & M for x, y in zip(a, b)]
        elif nm == 'ai': o = [(x + i.imm) & M for x in a]
        elif nm == 'ceq': o = [M if x == y else 0 for x, y in zip(a, b)]
        elif nm == 'ceqi': o = [M if x == (i.imm & M) else 0 for x in a]
        elif nm == 'cgt': o = [M if sx(x, 32) > sx(y, 32) else 0 for x, y in zip(a, b)]
        elif nm == 'clgt': o = [M if x > y else 0 for x, y in zip(a, b)]
        elif nm == 'clgti': o = [M if x > (i.imm & M) else 0 for x in a]
        elif nm == 'il': o = [i.imm & M if False else (sx(i.imm, 16) & M)] * 4
        elif nm == 'ila': o = [i.imm & 0x3FFFF] * 4
        elif nm == 'ilhu': o = [(i.imm << 16) & M] * 4
        elif nm == 'shli': o = [(x << (i.imm & 63)) & M if (i.imm & 63) < 32 else 0 for x in a]
        elif nm == 'mpya': c = R_[i.rc]; o = [(sx(x & 0xFFFF, 16) * sx(y & 0xFFFF, 16) + z) & M for x, y, z in zip(a, b, c)]
        elif nm in ('rotqbii', 'rotqbyi', 'rotqby', 'rotqmbii', 'shlqbyi', 'shlqbii', 'rotqmbyi'):
            v = int.from_bytes(q2b(a), 'big')
            if nm == 'rotqbii': s = i.imm & 7; v = ((v << s) | (v >> (128 - s))) & ((1 << 128) - 1)
            elif nm == 'rotqbyi': s = (i.imm & 15) * 8; v = ((v << s) | (v >> (128 - s))) & ((1 << 128) - 1)
            elif nm == 'rotqby': s = (b[0] & 15) * 8; v = ((v << s) | (v >> (128 - s))) & ((1 << 128) - 1)
            elif nm == 'shlqbyi': s = (i.imm & 31) * 8; v = (v << s) & ((1 << 128) - 1)
            elif nm == 'shlqbii': s = i.imm & 7; v = (v << s) & ((1 << 128) - 1)
            elif nm == 'rotqmbyi': s = ((-sx(i.imm, 7)) & 31) * 8; v = v >> s if s < 128 else 0
            else: s = (-sx(i.imm, 7)) & 7; v >>= s
            o = b2q(v.to_bytes(16, 'big'))
        elif nm == 'csflt':
            sc = 155 - i.imm; o = [R._frac_to_bits(R._F(sx(x, 32), 1 << sc)) for x in a]
        elif nm == 'cfltu':
            sc = 173 - i.imm; o = []
            for x in a:
                if x >> 31: o.append(0); continue
                v = R._bits_to_frac(x) * (1 << sc); o.append(min(int(v), M))
        elif nm == 'frest': o = [R.f_frest(x) for x in a]
        elif nm == 'fi': o = [recip(x) for x in a] if est.get(i.rb) == i.ra else [R.f_fi(x, y) for x, y in zip(a, b)]
        elif nm == 'fm': o = [R.f_mul(x, y) for x, y in zip(a, b)]
        elif nm == 'fma': c = R_[i.rc]; o = [R.f_fma(x, y, z) for x, y, z in zip(a, b, c)]
        elif nm == 'fnms': c = R_[i.rc]; o = [R.f_fnms(x, y, z) for x, y, z in zip(a, b, c)]
        elif nm == 'ori': o = [(x | i.imm) & M for x in a]
        elif nm == 'andi': o = [x & (i.imm & M) for x in a]
        elif nm == 'iohl': o = [x | (i.imm & 0xFFFF) for x in R_[t]]
        elif nm == 'sfi': o = [(i.imm - x) & M for x in a]
        elif nm == 'orc': o = [(x | ~y) & M for x, y in zip(a, b)]
        elif nm == 'nand': o = [~(x & y) & M for x, y in zip(a, b)]
        elif nm == 'xor': o = [x ^ y for x, y in zip(a, b)]
        elif nm == 'rotmi':
            c = (-sx(i.imm, 7)) & 63; o = [x >> c if c < 32 else 0 for x in a]
        elif nm == 'roti': c = i.imm & 31; o = [((x << c) | (x >> (32 - c))) & M for x in a]
        elif nm == 'mpy': o = [(sx(x & 0xFFFF, 16) * sx(y & 0xFFFF, 16)) & M for x, y in zip(a, b)]
        elif nm == 'mpyu': o = [((x & 0xFFFF) * (y & 0xFFFF)) & M for x, y in zip(a, b)]
        elif nm == 'mpyhh': o = [(sx(x >> 16, 16) * sx(y >> 16, 16)) & M for x, y in zip(a, b)]
        elif nm in ('clgtb', 'clgth', 'ceqh', 'clgthi'):
            w = 1 if nm == 'clgtb' else 2; ab, bb = q2b(a), q2b(b); ob = bytearray(16)
            for k in range(0, 16, w):
                x = int.from_bytes(ab[k:k + w], 'big')
                y = (i.imm & 0xFFFF) if nm == 'clgthi' else int.from_bytes(bb[k:k + w], 'big')
                ok = x == y if nm == 'ceqh' else x > y
                ob[k:k + w] = (b'\xff' * w) if ok else bytes(w)
            o = b2q(ob)
        elif nm == 'orx': o = [a[0] | a[1] | a[2] | a[3], 0, 0, 0]
        elif nm == 'cwx':
            tt = (a[0] + b[0]) & 0xC; ob = bytearray(range(0x10, 0x20)); ob[tt:tt + 4] = bytes([0, 1, 2, 3]); o = b2q(ob)
        elif nm == 'stqx': ad = (a[0] + b[0]) & 0x3FFF0; ls[ad:ad + 16] = q2b(R_[t])
        elif nm == 'cuflt':
            sc = 155 - i.imm; o = [R._frac_to_bits(R._F(x, 1 << sc)) for x in a]
        elif nm == 'stop': return
        elif nm == 'brz': npc = target(i) if R_[t][0] == 0 else npc
        elif nm == 'brnz': npc = target(i) if R_[t][0] != 0 else npc
        elif nm == 'brsl': o = [(pc + 4) & M, 0, 0, 0]; npc = target(i)
        elif nm == 'br': npc = target(i)
        elif nm == 'bi': return
        else: raise NotImplementedError('%05X %s' % (pc, nm))
        if o is not None:
            R_[t] = o; est = {k: v for k, v in est.items() if k != t and v != t}
            if nm == 'frest' and t != i.ra: est[t] = i.ra
        if npc != pc + 4: est = {}       # the recompiler pairs them within a block
        pc = npc; n += 1
        if n > maxn: raise RuntimeError('runaway')
if __name__ == '__main__':  # check against a snapshot pair: SNAP.in -> SNAP.out
    ls, regs = load_snap(sys.argv[1] + '.in'); ls2, regs2 = load_snap(sys.argv[1] + '.out')
    pc = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x8630
    run(ls, regs, pc)
    bad = [a for a in range(0, 0x40000, 16) if ls[a:a + 16] != ls2[a:a + 16]]
    print('local store differs in %d quads' % len(bad), ['%05X' % a for a in bad[:10]])
    print('r3', ['%08X' % x for x in regs[3]], ['%08X' % x for x in regs2[3]])
