"""Killzone 3's SPU MLAA (wws31 Gfx.Post.Transpose + wws30 Gfx.Post.MLAA, update 1.14) as a reference in Python/numpy.

mlaa(scene) -> out: scene and out are (720, 1280, 4) uint8, bytes A,R,G,B per pixel as in guest memory. The algorithm is in
docs/POST_KZ3.md "MLAA"; each step names the SPU function it comes from (generated/spu/wws30_*.cpp). The ground truth is
tests/post_kz3/mlaa_harness.cpp, which runs the recompiled jobs; tools/post_kz3/check_mlaa.py compares the two.

Two passes. Pass 1 works on columns (the SPU transposes 128x128 tiles first), pass 2 on rows. A pass handles each pair of
neighbouring lines (a, b = a + 1) in order: the blends of pair (a, b) change lines a and b, and pair (b, c) sees line b changed.
Pass 1 also writes the edge flags into alpha; pass 2 uses those flags (edges are found once, on the original picture).
"""
import numpy as np

# ---------------------------------------------------------------- SPU single precision, as the port's runtime computes it
# (runtime/include/kz/spu_ops.h: round toward zero, no denormals; frest from the port's own 32-entry table)
K_RECIP = [0x7ffbe1, 0x7f87a7, 0x70ef71, 0x708b40, 0x638b13, 0x633aea, 0x5792c4, 0x574aa0,
           0x4cca7f, 0x4c8e61, 0x430a45, 0x42d62a, 0x3a2e12, 0x3a01fb, 0x3215e5, 0x31edd1,
           0x2aa9be, 0x2a85ac, 0x23d59b, 0x23b58b, 0x1d897c, 0x1d6d6e, 0x17b561, 0x179954,
           0x124949, 0x12313d, 0x0d3d32, 0x0d2928, 0x08891e, 0x087515, 0x04210c, 0x041104]
from fractions import Fraction as _F

def _bits_to_frac(u):
    e = u >> 23 & 255
    if e == 0: return _F(0)
    m = (u & 0x7FFFFF) | 0x800000
    v = _F(m, 1 << 23) * (_F(2) ** (e - 127))
    return -v if u >> 31 else v

def _frac_to_bits(v):  # truncate toward zero to single precision (exponent 1..255, the SPU has no infinities)
    if v == 0: return 0
    s = 0x80000000 if v < 0 else 0; v = abs(v)
    e = 0
    # find exponent: 2^e <= v < 2^(e+1)
    n, d = v.numerator, v.denominator
    e = n.bit_length() - d.bit_length()
    if _F(2) ** e > v: e -= 1
    if e + 127 <= 0: return 0
    if e + 127 > 255: return s | 0x7FFFFFFF
    m = int(v / (_F(2) ** e) * (1 << 23))  # floor = truncation for positive
    return s | (e + 127) << 23 | (m & 0x7FFFFF)

def f_mul(a, b): return _frac_to_bits(_bits_to_frac(a) * _bits_to_frac(b))
def f_fma(a, b, c): return _frac_to_bits(_bits_to_frac(a) * _bits_to_frac(b) + _bits_to_frac(c))
def f_fnms(a, b, c): return _frac_to_bits(_bits_to_frac(c) - _bits_to_frac(a) * _bits_to_frac(b))
def f_from_int(i): return _frac_to_bits(_F(i))
def f_frest(a):
    if a & 0x7FFFFFFF < 0x00800000: return 0x7FFFFFFF | (a & 0x80000000)
    e = 253 - (a >> 23 & 255)
    r = (e << 23 | K_RECIP[a >> 18 & 31]) if e > 0 else 0
    return r | (a & 0x80000000)
def f_fi(a, b):
    base = _bits_to_frac((b & 0x007FFC00) | 0x3F800000); step = b & 0x3FF; y = a & 0x7FFFF
    r = _frac_to_bits(base - _F(step * y, 1 << 32))
    e = b >> 23 & 255
    r = (r + ((e - 127) << 23)) & 0xFFFFFFFF
    if e == 0 or (r & 0x7FFFFFFF) < 0x00800000: return 0
    return r | (b & 0x80000000)
def f_cfltu16(a):  # cfltu with scale 2^16
    if a >> 31: return 0
    v = _bits_to_frac(a) * 65536
    return min(int(v), 0xFFFFFFFF)

def f_recip(a):
    """fi(x, frest(x)) as the port computes it: tools/spurecomp/spurecomp.py turns the pair into recip(x)
    (runtime/include/kz/spu_ops.h), a host division 1/x, which truncates (the SPU code runs with MXCSR = truncate|FTZ|DAZ), not
    the table estimate. The harness (the ground truth) does this, so the reference does too. The console's own estimate is
    good to about 12 bits, and which 12 is not known."""
    m = a & 0x7FFFFFFF; sg = a & 0x80000000
    if m < 0x00800000: return sg | 0x7FFFFC00
    if m > 0x7E7FFFFF: return 0
    return sg | _frac_to_bits(1 / _bits_to_frac(m))
_recip_cache = {}
def recip_est(n):  # fi(frest(float(n))): what 8000/8288 use for 1/L (no refinement); see f_recip
    r = _recip_cache.get(n)
    if r is None:
        x = f_from_int(n); r = _recip_cache[n] = f_recip(x)
    return r
_slope_cache = {}
def slope16(h, L):  # 8000/8288: cfltu((2 - 2 h) * est(1/L), 16), h in 1/65536
    k = (h, L); r = _slope_cache.get(k)
    if r is None:
        t = _frac_to_bits(2 - 2 * _F(h, 65536))  # fnms(h, 2.0, 2.0) is exact here
        r = _slope_cache[k] = f_cfltu16(f_mul(t, recip_est(L)))
    return r
_height_cache = {}
def height16(num, den):  # a060: num / den with a refined reciprocal; 0.5 unless 0 <= num/den < 1
    k = (num, den); r = _height_cache.get(k)
    if r is None:
        fn = f_from_int(num); fd = f_from_int(den)
        if den == 0: q = 0xFFFFFFFF
        else:
            est = f_recip(fd)
            err = f_fnms(fd, est, 0x3F800001)
            rec = f_fma(err, est, est)
            q = f_mul(rec, fn)
        r = _height_cache[k] = f_cfltu16(q) if q < 0x3F800000 else None
    return r

def s16(v): v &= 0xFFFF; return v - 0x10000 if v & 0x8000 else v

# ---------------------------------------------------------------- pass 1 flags (78a0)
def flags(img, old_alpha):
    """img: (lines, n, 4) uint8 in pass 1 layout (line = column x, position = y). Returns alpha: bits 0-3 luma ((R+G+B)*0x555 >> 16),
    4: sum(p) > sum(p+1 along the line), 5: sum(line) > sum(next line), 6: edge along the line, 7: edge to the next line.
    An edge: some channel differs by at least min(the two old alphas) (the transpose wrote 0x20 everywhere: 32).
    The last 4 positions of a line keep the old alpha's low nibble; the last position has no 'along' neighbour."""
    I = img[..., 1:].astype(np.int32); A0 = old_alpha.astype(np.int32)
    NL, N = I.shape[:2]
    s = I.sum(-1)
    out = (A0 & 15).copy()
    out[:, :N - 4] = (s[:, :N - 4] * 0x555) >> 16
    nxt = np.concatenate([I[:, 1:], I[:, -1:]], 1); snxt = np.concatenate([s[:, 1:], s[:, -1:]], 1); anxt = np.concatenate([A0[:, 1:], A0[:, -1:]], 1)
    out |= (s > snxt).astype(np.int32) << 4
    out |= ((np.abs(I - nxt) >= np.minimum(A0, anxt)[..., None]).any(-1)).astype(np.int32) << 6
    return out, s

# ---------------------------------------------------------------- one pass
class Pass:
    """lines of one pass, all (NL, N): colours rgb (int32, changed in place), alpha flags; bit numbers of E (edge between the
    pair), C (edge along a line), P (polarity across the pair)."""
    def __init__(s, rgb, alpha, bE, bC, bP):
        s.rgb = rgb; s.al = alpha.astype(np.int32); s.NL, s.N = alpha.shape
        s.E = s.al >> bE & 1; s.C = s.al >> bC & 1; s.P = s.al >> bP & 1; s.lum = s.al & 15

    def at(s, arr, l, k):  # beyond the line: nothing (see POST_KZ3.md: the SPU reads another buffer there)
        if l < 0 or l >= s.NL or k < 0 or k >= s.N: return 0
        return int(arr[l, k])

    def runs(s, a):  # 9100: maximal runs of E with one polarity
        E, P = s.E[a], s.P[a]; out = []; k = 0; N = s.N
        idx = np.flatnonzero(E)
        if len(idx) == 0: return out
        i = 0
        while i < len(idx):
            st = idx[i]; pol = P[st]; j = i
            while j + 1 < len(idx) and idx[j + 1] == idx[j] + 1 and P[idx[j + 1]] == pol: j += 1
            out.append((int(st), int(idx[j] - st + 1))); i = j + 1
        return out

    def descriptor(s, a, st, L):
        """a060 for one run of length >= 2. Returns ('both', desc) when both ends have a crossing edge, ('pass', None) for runs that
        go to 8630 (longer than 2 without crossings at both ends), else (None, None)."""
        b, p, n = a + 1, a - 1, a + 2
        P0 = st - 1 if st > 0 else 0; P1 = P0 + L
        at = s.at
        cUL, cDL, cUR, cDR = at(s.C, a, P0), at(s.C, b, P0), at(s.C, a, P1), at(s.C, b, P1)
        left, right = cUL | cDL, cUR | cDR
        if not (left and right):
            return ('pass' if L > 2 else None), None
        lm = lambda l, k: at(s.lum, l, k)
        q0, q1, r0, r1 = P0, P0 + 1, P1, P1 + 1
        # lanes: up-left, down-left, up-right, down-right (a060 at 0a1e8..0a228)
        v76 = [lm(a, q1) - lm(b, q1), lm(b, q1) - lm(a, q1), lm(a, r1) - lm(p, r1), lm(b, r1) - lm(n, r1)]
        v75 = [lm(p, q0) - lm(a, q0), lm(n, q0) - lm(b, q0), lm(b, r0) - lm(a, r0), lm(a, r0) - lm(b, r0)]
        v77 = [lm(p, q0) - lm(b, q1), lm(n, q0) - lm(a, q1), lm(b, r0) - lm(p, r1), lm(a, r0) - lm(n, r1)]
        cross = [cUL, cDL, cUR, cDR]
        cont = [at(s.E, p, q0), at(s.E, b, q0), at(s.E, p, r1), at(s.E, b, r1)]
        h = []
        for i in range(4):
            d2 = v76[i] - v75[i]; num = v77[i] * L + d2; den = (v76[i] + v75[i]) * L + d2
            v = height16(num * 256, den * 256) if (cross[i] and cont[i]) else None
            h.append(0x8000 if v is None else v)
        offs = [st if cUL else None, P1 if cUR else None, st if cDL else None, P1 if cDR else None]
        return 'both', (offs, [h[0], h[2], h[1], h[3]])   # stored as up-left, up-right, down-left, down-right

    def lane_height(s, a, lane, P0, P1, L, strong=False):
        """0xa060's height for one corner: lane 0 up-left, 1 down-left (corner at P0), 2 up-right, 3 down-right (corner at P1).
        strong=True: returns (height, used) where used = the corner continues (E of the next pair) and its luma ratio is valid."""
        b, p, n = a + 1, a - 1, a + 2; at = s.at8630 if strong else s.at; lm = lambda l, k: at(s.lum, l, k)
        q0, q1, r0, r1 = P0, P0 + 1, P1, P1 + 1
        v76 = (lm(a, q1) - lm(b, q1), lm(b, q1) - lm(a, q1), lm(a, r1) - lm(p, r1), lm(b, r1) - lm(n, r1))[lane]
        v75 = (lm(p, q0) - lm(a, q0), lm(n, q0) - lm(b, q0), lm(b, r0) - lm(a, r0), lm(a, r0) - lm(b, r0))[lane]
        v77 = (lm(p, q0) - lm(b, q1), lm(n, q0) - lm(a, q1), lm(b, r0) - lm(p, r1), lm(a, r0) - lm(n, r1))[lane]
        if not (at(s.E, p, q0), at(s.E, b, q0), at(s.E, p, r1), at(s.E, b, r1))[lane]: return (0x8000, False) if strong else 0x8000
        d2 = v76 - v75; v = height16((v77 * L + d2) * 256, ((v76 + v75) * L + d2) * 256)
        if strong: return (0x8000, False) if v is None else (v, True)
        return 0x8000 if v is None else v

    def at8630(s, arr, l, k):  # 0x8630 reads position -1 (left of a run at 0) from position 3: the same quad, wrapped
        return s.at(arr, l, 3 if k == -1 else k)

    def descriptor8630(s, a, st, L):
        """0x8630, decoded (matches the SPU code on every call of the 4 reference frames, tools/post_kz3/model8630.py): runs longer
        than 2 without crossings at both ends. Per line (up: crossings C on line a, down: on line b), every crossing x is a candidate
        start at x + 1 (x from st - 1 to e - 1; corner at x, length e - x) and a candidate end at x (x from st + 1 to e; length
        x - (st - 1)), with 0xa060's height. A candidate is 'strong' if its corner continues (E of the next pair) and the luma ratio
        is valid; otherwise its height is 0.5. Start: the first candidate, replaced by a later strong one only while the kept one is
        not strong or has height 0. End: the last candidate, except that a strong one is replaced only by a strong one.
        A line without candidates has no offset and height 0. Position -1 is read from position 3 (at8630)."""
        e = st + L - 1; C = s.C
        f = [None, None, None, None]; h = [0, 0, 0, 0]               # sUp eUp sDn eDn / UL UR DL DR
        for side, line in ((0, a), (1, a + 1)):
            cur = None
            for x in range(st - 1, e):
                if not s.at8630(C, line, x): continue
                hh, ok = s.lane_height(a, side, x, 0, e - x, True)
                if cur is None or (ok and (not cur[2] or cur[1] == 0)): cur = (x + 1, hh, ok)
            if cur: f[2 * side] = cur[0]; h[2 * side] = cur[1]
            cur = None
            for x in range(st + 1, e + 1):
                if not s.at8630(C, line, x): continue
                hh, ok = s.lane_height(a, 2 + side, 0, x, x - (st - 1), True)
                if cur is None or ok or not cur[2]: cur = (x, hh, ok)
            if cur: f[2 * side + 1] = cur[0]; h[2 * side + 1] = cur[1]
        return f, [h[0], h[1], h[2], h[3]]

    def descriptors8630(s, a, runs):
        return [s.descriptor8630(a, st, L) for st, L in runs]

    def items(s, a, descs):
        """84c0: per descriptor the Z shapes (8000: down-left to up-right first, then up-left to down-right), then the U shapes (8288)."""
        b = a + 1; Z = []; U = []
        for (sUp, eUp, sDn, eDn), (hUL, hUR, hDL, hDR) in descs:
            ok = lambda u, v: u is not None and v is not None and u <= v      # 0x84c0 drops shapes that end before they start
            z = []
            if ok(sDn, eUp): z.append((sDn, eUp, hDL, hUR, b, a))
            if ok(sUp, eDn): z.append((sUp, eDn, hUL, hDR, a, b))
            if z: Z += z
            else:
                if ok(sUp, eUp): U.append((sUp, eUp, hUL, hUR, a, b))
                if ok(sDn, eDn): U.append((sDn, eDn, hDL, hDR, b, a))
        return Z, U

    def blend(s, A, B, k):  # byte 2 of B*256 + (A-B)*(k+1), k taken as a signed halfword (mpya)
        return ((B * 256 + (A - B) * (s16(k) + 1)) >> 8) & 255

    def apply_z(s, it):  # 8000
        st, en, hS, hE, la, lb = it
        mid = (st + en) >> 1; L = en - st + 1
        start = mid if hS == 0 else st; last = mid if hE == 0 else en
        sS = slope16(hS, L) if hS else 0; sE = slope16(hE, L) if hE else 0
        base = 0xFFFF if hS == 0 else ((sS >> 1) + hS)
        rgb = s.rgb
        curq = [(((sS & 0xFFFF) * j) + base) & 0xFFFFFFFF for j in range(4)]   # mpyu: unsigned halfwords
        for q in range(0, last - start + 1, 4):
            for j in range(4):
                p = start + q + j
                if p > last: continue
                k1 = (0xFFFF if p > mid else curq[j]) >> 8
                if p > mid:
                    t = ((((p - mid - 1) & 0xFFFF) * (sE & 0xFFFF)) + (0xFFFF if hE == 0 else sE)) & 0xFFFFFFFF
                    k2 = ((0xFFFF - t) & 0xFFFFFFFF) >> 8
                else: k2 = 0xFF
                A = rgb[la, p].copy(); B = rgb[lb, p].copy()
                rgb[la, p] = s.blend(A, B, k1)
                rgb[lb, p] = s.blend(B, A, k2)
            nq = []
            for j in range(4):
                v = (curq[j] + (sS << 2)) & 0xFFFFFFFF
                vs = v - (1 << 32) if v >> 31 else v
                nq.append(0xFFFF if vs > 0xFFFF else v)
            curq = nq

    def apply_u(s, it):  # 8288
        st, en, hS, hE, la, lb = it
        mid = (st + en) >> 1; L = en - st + 1
        start = mid if hS == 0 else st; last = mid if hE == 0 else en
        sS = slope16(hS, L) if hS else 0; sE = slope16(hE, L) if hE else 0
        base = 0xFFFF if hS == 0 else ((sS >> 1) + hS)
        tail = 0xFFFF if hE == 0 else (0xFFFF - sE)
        rgb = s.rgb
        curq = [(s16(sS) * j + base) & 0xFFFFFFFF for j in range(4)]
        for q in range(0, last - start + 1, 4):
            for j in range(4):
                p = start + q + j
                if p > last: continue
                if p > mid: v = (s16(p - mid - 1) * s16(-sE) + tail) & 0xFFFFFFFF
                else: v = curq[j]
                k = v >> 8
                A = rgb[la, p].copy(); B = rgb[lb, p]
                rgb[la, p] = s.blend(A, B, k)
            nq = []
            for j in range(4):
                v = (curq[j] + (sS << 2)) & 0xFFFFFFFF
                vs = v - (1 << 32) if v >> 31 else v
                nq.append(0xFFFF if vs > 0xFFFF else v)
            curq = nq

    def pair(s, a):
        b = a + 1
        if b >= s.NL: return
        rs = s.runs(a)
        rgb = s.rgb
        for st, L in rs:  # 9930: single pixel runs, both pixels 1/8 towards the other
            if L == 1:
                A = rgb[a, st].copy(); B = rgb[b, st].copy()
                rgb[a, st] = (A * 224 + B * 32) >> 8; rgb[b, st] = (B * 224 + A * 32) >> 8
        descs = []; late = []
        for st, L in rs:
            if L < 2: continue
            kind, d = s.descriptor(a, st, L)
            if kind == 'both': descs.append(d)
            elif kind == 'pass': late.append((st, L))
        if late:
            if OVERRIDE8630: descs += OVERRIDE8630(s, a, late)
            else: descs += s.descriptors8630(a, late)                                                 # 0x8630's descriptors follow 0xa060's
        Z, U = s.items(a, descs)
        for it in Z: s.apply_z(it)
        for it in U: s.apply_u(it)

OVERRIDE8630 = None   # f(pass, a, runs) -> descriptors: lets tools/post_kz3/cmp8630.py run the SPU code itself instead

# ---------------------------------------------------------------- the whole effect
def mlaa(scene, beyond=None, threshold_alpha=0x20, wrap=True, pass2=True, pass2_input=None):
    """scene: (H, W, 4) uint8 A,R,G,B. beyond: what the SPU reads after the frame (rows H..; the harness uses zeros).
    wrap: the SPU's last column pairs with column 1 (its tiled layout; POST_KZ3.md).
    pass2=False: return pass 1's result (the input of pass 2). pass2_input: run pass 2 only, on this (H, W, 4) buffer."""
    H, W = scene.shape[:2]
    img = scene.astype(np.int32)
    if pass2_input is not None: out1 = pass2_input[:H].astype(np.int32); return _pass2(out1, beyond, H, W)
    # ---- pass 1 on columns: lines x (0..W-1, then the wrap line), positions y
    T = img.transpose(1, 0, 2).copy()                          # (W, H, 4)
    extra = T[1:2].copy() if wrap else np.zeros_like(T[:1]); extra[..., 0] = threshold_alpha
    T = np.concatenate([T, extra], 0)
    old = np.full(T.shape[:2], threshold_alpha, np.int32)
    al, _ = flags(T.astype(np.uint8), old)
    al = al.astype(np.int32)
    # bit 5: sum > sum of the next line; bit 7: edge to the next line (old alpha of both is the threshold)
    I = T[..., 1:]; sm = I.sum(-1)
    al[:-1] |= (sm[:-1] > sm[1:]).astype(np.int32) << 5
    al[:-1] |= ((np.abs(I[:-1] - I[1:]) >= threshold_alpha).any(-1)).astype(np.int32) << 7
    al[-1] = threshold_alpha
    p1 = Pass(T[..., 1:].copy(), al, 7, 6, 5)
    for x in range(W): p1.pair(x)
    out1 = np.concatenate([al[:W, :, None], p1.rgb[:W]], -1).transpose(1, 0, 2)   # (H, W, 4), alpha = flags
    if not pass2: return out1.astype(np.uint8)
    return _pass2(out1, beyond, H, W)

def _pass2(out1, beyond, H, W):
    # ---- pass 2 on rows
    if beyond is None: beyond = np.zeros((48, W, 4), np.uint8)
    R = np.concatenate([out1, beyond.astype(np.int32)], 0)
    p2 = Pass(R[..., 1:].copy(), R[..., 0], 6, 7, 4)
    for y in range(H): p2.pair(y)
    out = np.concatenate([out1[..., :1], p2.rgb[:H]], -1)
    return out.astype(np.uint8)
