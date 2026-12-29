"""Checks models of wws30 0x8630 (runs longer than 2 without crossings at both ends) descriptor by descriptor against the
recompiled job (tests/post_kz3/mlaa_harness.cpp, MLAA_LOG/MLAA_ITEMS 'desc' lines) on the reference dumps.
  oracle8630(...)  runs the SPU code itself (tools/post_kz3/spuemu.py) on line buffers built from mlaa_ref.Pass flags
  model:           mlaa_ref.Pass.descriptor8630
usage: cmp8630.py N [PASS] [--oracle] [-v]   frame N (build/runs/k3p/dump/scene.N), PASS 1 or 2 (default both)
--oracle compares the SPU code run on the reference's own line buffers (checks the oracle), else the model."""
import os, sys, subprocess, tempfile, struct, re, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.join(HERE, '..', '..')
sys.path.insert(0, HERE)
import mlaa_ref, spuemu
EXE = os.path.join(PORT, 'build', 'post_kz3', 'mlaa_harness.exe'); IMG = os.path.join(PORT, 'build', 'post_kz3')
DUMP = os.path.join(PORT, 'build', 'runs', 'k3p', 'dump')
BASE = None
def base_ls():  # code and constants of wws30 as loaded (from any MLAA_SNAP of 0x8630; made on first use)
    global BASE
    if BASE is None:
        p = os.path.join(IMG, 'base8630')
        if not os.path.exists(p + '.in'):
            st = os.path.join(IMG, 'base_st'); subprocess.run([EXE, os.path.join(DUMP, 'scene.0'), st + '.o', st], check=True, capture_output=True, env=dict(os.environ, MLAA_IMAGES=IMG))
            subprocess.run([EXE, st + '.3', st + '.x'], check=True, capture_output=True, env=dict(os.environ, MLAA_IMAGES=IMG, MLAA_STAGES='4', MLAA_SNAP='8630,3,build/post_kz3/base8630'), cwd=PORT)  # no spaces in the name: the harness reads it with %s
        BASE = spuemu.load_snap(p + '.in')
    return BASE
LINES = (0x10000, 0x12000, 0x14000, 0x16000); RUNS = 0x20000; OUT = 0x22000
def oracle8630(P, a, runs, pass1, hook=None):
    """runs [(start, length)] of pair (a, a+1) going to 0x8630; returns its descriptors as 8 halfwords each."""
    ls0, regs0 = base_ls(); ls = bytearray(ls0); regs = [list(r) for r in regs0]
    ls[0xF000:0x18000] = bytes(0x9000); ls[RUNS:OUT + 0x1000] = bytes(OUT + 0x1000 - RUNS)
    for k, l in enumerate((a - 1, a, a + 1, a + 2)):
        if 0 <= l < P.NL: ls[LINES[k]:LINES[k] + 4 * P.N] = P.buf[l]
    for k, (s, L) in enumerate(runs): ls[RUNS + 16 * k:RUNS + 16 * k + 4] = struct.pack('>I', (s * 4) << 16 | (L - 1))
    for k in range(4): regs[3 + k] = [LINES[k]] * 4
    regs[7] = [RUNS] * 4; regs[8] = [OUT] * 4; regs[9] = [1 if pass1 else 0] * 4; regs[10] = [sum(L for _, L in runs), 0, 0, 0]
    regs[11] = [4 * P.N, 0, 0, 0]
    spuemu.run(ls, regs, 0x8630, hook)
    n = (regs[3][0] - OUT) // 16
    return [struct.unpack('>8H', ls[OUT + 16 * k:OUT + 16 * k + 16]) for k in range(n)]
def mark(buf, al, bE, bP):
    """0x9100's run markers in a line buffer (bytes A,R,G,B per pixel): in every 4-pixel quad holding an E pixel, the low halfword
    of each pixel becomes its index in its run (runs of E with one P) or 0xFFFF if it has no E. 0x8630 reads them."""
    E = al >> bE & 1; P = al >> bP & 1; n = len(al); b = buf.copy(); idx = 0
    for x in range(n):
        if E[x]:
            idx = idx + 1 if x > 0 and E[x - 1] and P[x - 1] == P[x] else 0
            v = idx
        else: v = 0xFFFF
        if E[x & ~3:(x & ~3) + 4].any(): b[x, 2] = v >> 8; b[x, 3] = v & 255
    return b
_bufs = {}
def oracle_descs(P, a, runs):
    """mlaa_ref.OVERRIDE8630: 0x8630 itself, on line buffers made from P's flags (RGB does not matter to it, only alpha and markers)"""
    pass1 = P.NL != 768
    key = id(P)
    if _bufs.get('P') is not P:   # (keeps P alive: an id can be reused)
        bE, bP = (7, 5) if pass1 else (6, 4); b = np.zeros((P.N, 4), np.uint8); bl = []
        for l in range(P.NL): b[:, 0] = P.al[l]; bl.append(mark(b, P.al[l], bE, bP).tobytes())
        _bufs.clear(); _bufs['P'] = P; _bufs['b'] = bl
    P.buf = _bufs['b']
    out = []
    for d in oracle8630(P, a, runs, pass1):
        out.append(([None if v == 0xFFFF else v // 4 for v in d[:4]], list(d[4:])))
    return out
def passes(scene, st3=None):
    """the two mlaa_ref.Pass objects with .buf = the line buffers as 0x8630 sees them (A,R,G,B bytes with 0x9100's markers).
    st3: the pass 2 input (harness stage 3; default: mlaa_ref's own pass 1 result)"""
    H, W = scene.shape[:2]; img = scene.astype(np.int32); thr = 0x20
    T = img.transpose(1, 0, 2).copy(); extra = T[1:2].copy(); extra[..., 0] = thr; T = np.concatenate([T, extra], 0)
    al, _ = mlaa_ref.flags(T.astype(np.uint8), np.full(T.shape[:2], thr, np.int32)); al = al.astype(np.int32)
    I = T[..., 1:]; sm = I.sum(-1)
    al[:-1] |= (sm[:-1] > sm[1:]).astype(np.int32) << 5; al[:-1] |= ((np.abs(I[:-1] - I[1:]) >= thr).any(-1)).astype(np.int32) << 7
    al[-1] = thr
    p1 = mlaa_ref.Pass(T[..., 1:].copy(), al, 7, 6, 5)
    b1 = np.concatenate([al[..., None], T[..., 1:]], -1).astype(np.uint8)
    p1.buf = [mark(b1[l], al[l], 7, 5).tobytes() for l in range(len(b1))]
    if st3 is None: st3 = np.concatenate([mlaa_ref.mlaa(scene, pass2=False), np.zeros((48, W, 4), np.uint8)], 0)
    al2 = st3[..., 0].astype(np.int32)
    p2 = mlaa_ref.Pass(st3[..., 1:].astype(np.int32), al2, 6, 7, 4)
    p2.buf = [mark(st3[l], al2[l], 6, 4).tobytes() for l in range(768)]
    return p1, p2
def harness_descs(scene, stage_in, stages):
    """{line a: [descriptors of 0x8630 for pair (a, a+1)]} from the harness log (stage 2 = pass 1, 4 = pass 2)"""
    env = dict(os.environ, MLAA_IMAGES=IMG, MLAA_STAGES=stages, MLAA_LOG='1', MLAA_ITEMS='1')
    with tempfile.TemporaryDirectory() as d:
        r = subprocess.run([EXE, stage_in, os.path.join(d, 'x')], env=env, capture_output=True, text=True, check=True)
    out = {}; cur = None; r8 = None; lst = None; k = 0
    lines = r.stderr.splitlines()
    for i, ln in enumerate(lines):
        if ' call 08630 ' in ln:
            v = ln.split(); r8 = int(v[11], 16); a = int(lines[i + 1].split()[4]); cur = a
        elif ' call 084C0 ' in ln and cur is not None:
            lst = int(ln.split()[6], 16); k = 0; out.setdefault(cur, [])
        elif ln.startswith('desc ') and cur is not None:
            if lst + 16 * k >= r8: out[cur].append(tuple(int(x, 16) for x in ln.split()[2:10]))
            k += 1
    return out
def model_descs(P, a, runs, pass1):
    res = []
    for s, L in runs:
        f, h = P.descriptor8630(a, s, L)
        res.append(tuple(0xFFFF if v is None else v * 4 for v in f) + tuple(h))
    return res
if __name__ == '__main__':
    args = [x for x in sys.argv[1:] if not x.startswith('-')]; use_oracle = '--oracle' in sys.argv; verbose = '-v' in sys.argv
    n = int(args[0]); which = [int(args[1])] if len(args) > 1 else [1, 2]
    scene = np.fromfile(os.path.join(DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4)
    with tempfile.TemporaryDirectory() as d:
        st = os.path.join(d, 'st'); subprocess.run([EXE, os.path.join(DUMP, 'scene.%d' % n), st + '.o', st], check=True, capture_output=True, env=dict(os.environ, MLAA_IMAGES=IMG))
        H = {1: harness_descs(scene, st + '.1', '2'), 2: harness_descs(scene, st + '.3', '4')}
        p1, p2 = passes(scene, np.fromfile(st + '.3', np.uint8).reshape(768, 1280, 4))
    for ps in which:
        P = p1 if ps == 1 else p2; tot = bad = badpairs = 0
        for a in sorted(H[ps]):
            if a < 0 or a + 1 >= P.NL: continue
            runs = [(s, L) for s, L in P.runs(a) if L >= 2 and P.descriptor(a, s, L)[0] == 'pass']
            got = oracle8630(P, a, runs, ps == 1) if use_oracle else model_descs(P, a, runs, ps == 1)
            want = H[ps][a]; tot += len(want)
            nb = sum(1 for x, y in zip(got, want) if x != y) + abs(len(got) - len(want))
            if nb:
                bad += nb; badpairs += 1
                if verbose:
                    print('pass %d pair %d runs %s' % (ps, a, runs))
                    for k in range(max(len(got), len(want))):
                        g = got[k] if k < len(got) else None; w = want[k] if k < len(want) else None
                        print('   %s %-40s %s' % ('  ' if g == w else '!!', ' '.join('%04X' % v for v in g) if g else '-', ' '.join('%04X' % v for v in w) if w else '-'))
        print('frame %d pass %d: %d of %d descriptors differ, in %d pairs' % (n, ps, bad, tot, badpairs))
