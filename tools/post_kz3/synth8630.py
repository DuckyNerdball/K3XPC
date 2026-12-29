"""Black-box experiments on wws30 0x8630 (the SPU code itself, via cmp8630.oracle8630) with made-up flags.
run(lines, runs) -> (descriptors, stores): lines = 4 alpha arrays (p, a, b, n) in the pass 2 bit layout (E bit 6, C bit 7, P bit 4,
luma bits 0-3); stores = every descriptor store in order (slot, 8 halfwords): one per run pixel."""
import os, sys, struct, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import cmp8630
STP = {0x88b4: 71, 0x8c1c: 20, 0x8d4c: 61, 0x8d8c: 72, 0x8f14: 9, 0x90b4: 76}
class FakePass: pass
def run(lines, runs, N=None):
    N = N or len(lines[0]); P = FakePass(); P.NL = 4; P.N = N; P.buf = []
    for al in lines:
        al = np.asarray(al, np.int32); b = np.zeros((N, 4), np.uint8); b[:, 0] = al
        P.buf.append(cmp8630.mark(b, al, 6, 4).tobytes())
    st = []
    def hook(pc, i, R):
        if pc in STP:
            base = R[63][0] if pc == 0x8d8c else R[8][0]
            st.append(((base - cmp8630.OUT) // 16, struct.unpack('>8H', struct.pack('>4I', *R[STP[pc]]))))
    d = cmp8630.oracle8630(P, 1, runs, False, hook)
    return d, st
def fmt(d): return ' '.join('----' if (k < 4 and v == 0xFFFF) else ('%4d' % (v // 4) if k < 4 else '%04X' % v) for k, v in enumerate(d))
def lines_from(N, Ea=(), Ca=(), Cb=(), Ep=(), Eb=(), Pa=(), lum=None):
    p = np.zeros(N, np.int32); a = np.zeros(N, np.int32); b = np.zeros(N, np.int32); n = np.zeros(N, np.int32)
    for x in Ea: a[x] |= 0x40
    for x in Pa: a[x] |= 0x10
    for x in Ca: a[x] |= 0x80
    for x in Cb: b[x] |= 0x80
    for x in Ep: p[x] |= 0x40
    for x in Eb: b[x] |= 0x40
    if lum is not None:
        for k, arr in enumerate((p, a, b, n)): arr |= np.asarray(lum[k], np.int32) & 15
    return [p, a, b, n]
def show(N, s, L, **kw):
    lines = lines_from(N, Ea=range(s, s + L), **kw)
    d, st = run(lines, [(s, L)])
    print('run %d..%d %s' % (s, s + L - 1, ' '.join('%s=%s' % (k, list(v)) for k, v in kw.items() if k != 'lum')))
    for j, (slot, v) in enumerate(st): print('   px %3d  %s' % (s + j, fmt(v)))
    print('   final  %s' % (fmt(d[0]) if d else '-'))
if __name__ == '__main__':
    show(64, 20, 10)
    show(64, 20, 10, Ca=[19])
    show(64, 20, 10, Ca=[24])
    show(64, 20, 10, Cb=[24])
    show(64, 20, 10, Ca=[29])
    show(64, 20, 10, Ca=[30])
