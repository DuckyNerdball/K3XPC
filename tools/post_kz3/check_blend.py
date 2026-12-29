"""Checks mlaa_ref.Pass.apply_z / apply_u (wws30 0x8000 / 0x8288) against the SPU code itself (tools/post_kz3/spuemu.py) on random
items. Needs build/post_kz3/z0.in and u0.in: MLAA_SNAP=8000,0,... and 8288,0,... of a stage 4 run (made on first use).
usage: check_blend.py [COUNT]"""
import os, sys, struct, random, subprocess, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import mlaa_ref, spuemu, cmp8630
IMG = cmp8630.IMG; PORT = cmp8630.PORT
def snap(fn, name):
    p = os.path.join(IMG, name)
    if not os.path.exists(p + '.in'):
        cmp8630.base_ls()
        subprocess.run([cmp8630.EXE, os.path.join(IMG, 'base_st.3'), os.path.join(IMG, 'base_st.x')], check=True, capture_output=True, cwd=PORT,
                       env=dict(os.environ, MLAA_IMAGES=IMG, MLAA_STAGES='4', MLAA_SNAP='%X,0,build/post_kz3/%s' % (fn, name)))
    return spuemu.load_snap(p + '.in')
A, B, ITEMS = 0x30000, 0x32000, 0x34000
def spu_blend(fn, its, la, lb):
    ls0, r0 = snap(fn, 'z0' if fn == 0x8000 else 'u0'); ls = bytearray(ls0); r = [list(x) for x in r0]
    ls[A:A + 0x1400] = la.tobytes(); ls[B:B + 0x1400] = lb.tobytes(); ls[ITEMS:ITEMS + 0x400] = bytes(0x400)
    for k, (s, e, hs, he) in enumerate(its): ls[ITEMS + 16 * k:ITEMS + 16 * k + 16] = struct.pack('>4H2I', s * 4, e * 4, hs, he, A, B)
    r[3] = [ITEMS] * 4; r[4] = [len(its), 0, 0, 0]
    spuemu.run(ls, r, fn)
    return np.frombuffer(bytes(ls[A:A + 0x1400]), np.uint8).reshape(1280, 4), np.frombuffer(bytes(ls[B:B + 0x1400]), np.uint8).reshape(1280, 4)
def ref_blend(fn, its, la, lb):
    rgb = np.stack([la[:, 1:], lb[:, 1:]]).astype(np.int32)
    P = mlaa_ref.Pass(rgb, np.zeros((2, 1280), np.int32), 6, 7, 4)
    for s, e, hs, he in its: (P.apply_z if fn == 0x8000 else P.apply_u)((s, e, hs, he, 0, 1))
    return P.rgb
if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 200; rnd = random.Random(1); bad = {0x8000: 0, 0x8288: 0}
    for t in range(n):
        la = np.frombuffer(rnd.randbytes(5120), np.uint8).reshape(1280, 4).copy(); lb = np.frombuffer(rnd.randbytes(5120), np.uint8).reshape(1280, 4).copy()
        L = rnd.choice([1, 2, 3, 4, 5, 6, 7, 8, 9, 13, 17, 30, 64, 200]); s = rnd.randrange(4, 1270 - L) if L < 1260 else 4; e = s + L - 1
        h = lambda: rnd.choice([0, 0x8000, rnd.randrange(1, 0x10000), rnd.randrange(0x8000, 0x10000)])
        its = [(s, e, h(), h())]
        for fn in (0x8000, 0x8288):
            ga, gb = spu_blend(fn, its, la, lb); r = ref_blend(fn, its, la, lb)
            da = np.flatnonzero((ga[:, 1:] != r[0]).any(1)); db = np.flatnonzero((gb[:, 1:] != r[1]).any(1))
            if len(da) or len(db):
                bad[fn] += 1
                if bad[fn] <= 6: print('%04X item %s: A differs at %s, B at %s' % (fn, ['%04X' % v for v in its[0]], da[:8], db[:8]))
    print('items that differ:', {('%04X' % k): v for k, v in bad.items()}, 'of', n)
