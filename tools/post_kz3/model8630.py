"""Fast test bench for models of wws30 0x8630 against the SPU code itself, recorded once (cmp8630.oracle_descs on all 0x8630 calls
of mlaa_ref on frames 0-3; build/post_kz3/oracle_rec.pkl, made by record()). 0x8630 reads only the flags (alpha), which depend only on the
scene, so the Pass objects are rebuilt from the flags.
usage: model8630.py [record] [-v N]"""
import os, sys, pickle, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.join(HERE, '..', '..'); sys.path.insert(0, HERE)
import mlaa_ref
REC = os.path.join(PORT, 'build', 'post_kz3', 'oracle_rec.pkl'); DUMP = os.path.join(PORT, 'build', 'runs', 'k3p', 'dump')
def record():
    import cmp8630
    rec = []
    def ov(P, a, runs):
        d = cmp8630.oracle_descs(P, a, runs); rec.append((P.NL != 768, a, list(runs), d)); return d
    mlaa_ref.OVERRIDE8630 = ov
    for n in range(4):
        rec.append(('frame', n)); mlaa_ref.mlaa(np.fromfile(os.path.join(DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4))
    mlaa_ref.OVERRIDE8630 = None
    pickle.dump(rec, open(REC, 'wb'))
def passes(n, thr=0x20):
    """flags-only Pass objects of frame n (pass 1: lines = columns + the wrap line; pass 2: rows + 48 zero rows)"""
    img = np.fromfile(os.path.join(DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4).astype(np.int32)
    T = img.transpose(1, 0, 2).copy(); extra = T[1:2].copy(); extra[..., 0] = thr; T = np.concatenate([T, extra], 0)
    al, _ = mlaa_ref.flags(T.astype(np.uint8), np.full(T.shape[:2], thr, np.int32)); al = al.astype(np.int32)
    I = T[..., 1:]; sm = I.sum(-1)
    al[:-1] |= (sm[:-1] > sm[1:]).astype(np.int32) << 5; al[:-1] |= ((np.abs(I[:-1] - I[1:]) >= thr).any(-1)).astype(np.int32) << 7
    al[-1] = thr
    p1 = mlaa_ref.Pass(np.zeros(T.shape[:2] + (3,), np.int32), al, 7, 6, 5)
    al2 = np.concatenate([al[:1280].T, np.zeros((48, 1280), np.int32)], 0)
    p2 = mlaa_ref.Pass(np.zeros(al2.shape + (3,), np.int32), al2, 6, 7, 4)
    return p1, p2
def calls():
    rec = pickle.load(open(REC, 'rb')); n = -1; P = None
    for r in rec:
        if r[0] == 'frame': n = r[1]; P = passes(n); continue
        p1, a, runs, d = r[:4]
        yield n, (P[0] if p1 else P[1]), p1, a, runs, d
def norm(f, h): return (tuple(None if v is None else int(v) for v in f), tuple(int(v) for v in h))
def test(model, verbose=0):
    tot = bad = 0; shown = 0
    for n, P, p1, a, runs, d in calls():
        for (s, L), want in zip(runs, d):
            got = model(P, a, s, L); tot += 1
            if norm(*got) != norm(*want):
                bad += 1
                if shown < verbose:
                    shown += 1; show(P, a, s, L, got, want, n, p1)
    print('%d of %d descriptors differ' % (bad, tot)); return bad
def show(P, a, s, L, got, want, n=None, p1=None):
    e = s + L - 1; at = P.at; xs = range(max(s - 2, 0), e + 3)
    print('frame %s pass %d pair %d run %d..%d (L %d)' % (n, 1 if p1 else 2, a, s, e, L))
    for nm, arr, l in (('E p', P.E, a - 1), ('C a', P.C, a), ('E a', P.E, a), ('C b', P.C, a + 1), ('E b', P.E, a + 1)):
        print('  %-4s %s' % (nm, ''.join('%d' % at(arr, l, x) for x in xs)), end='')
    print('   x from %d' % xs[0])
    print('    model', norm(*got)); print('    want ', norm(*want))
if __name__ == '__main__':
    if 'record' in sys.argv: record()
    v = int(sys.argv[sys.argv.index('-v') + 1]) if '-v' in sys.argv else 0
    test(lambda P, a, s, L: P.descriptor8630(a, s, L), v)
