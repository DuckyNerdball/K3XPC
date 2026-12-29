"""check_sharp.py [CAPTURE [NODE]]: which pixel of the small picture ILRSharp (wws39) takes for every output pixel, on the GPU against the formula.
Runs build/post_kz3/gpu_post.exe twice with SHARP_TEST=0 and 1 (a made-up picture whose pixels name their column, then their row; see tests/post_kz3/gpu_post.cpp)
and compares with the formula worked out in plain loops on exact fractions: every float step cut off towards zero, a row starting where the one before ended.
The captures test this mapping only where the small picture is bright. Run from the port folder. For 2 x 3 tiles of 160 x 60 and a picture of 160 x 90."""
import sys, os, struct, subprocess, tempfile
from fractions import Fraction as F
def tr(v):
    v = F(v)
    if v == 0: return F(0)
    s = -1 if v < 0 else 1; a = abs(v)
    # exponent e with 2^e <= a < 2^(e+1)
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if F(2) ** e > a: e -= 1
    if e < -126: return F(0)
    q = F(2) ** (e - 23); n = a // q
    return s * n * q
def fb(v): return struct.unpack('>I', struct.pack('>f', float(v)))[0]
def bf(u): return F(struct.unpack('>f', struct.pack('>I', u))[0])
def mul(a, b): return tr(a * b)
def add(a, b): return tr(a + b)
def sub(a, b): return tr(a - b)
def fma(a, b, c): return tr(a * b + c)
def fms(a, b, c): return tr(a * b - c)
def fnms(a, b, c): return tr(c - a * b)
def recip(a): return tr(1 / F(a))
def refine(n): r = recip(n); return fma(fnms(r, n, 1), r, r)
W, H = 160, 90
def model(cols, rows, tw, th, tx, ty):
    ic = refine(cols); ir = refine(rows); x0 = mul(ic, tx); y0 = mul(ir, ty); X0 = fms(x0, 2, 1); Y0 = fms(y0, 2, 1)
    DX = sub(fms(add(x0, ic), 2, 1), X0); DY = sub(fms(add(y0, ir), 2, 1), Y0); dx = mul(refine(tw), DX); dy = mul(refine(th), DY); d4 = mul(dx, 4)
    SC = bf(0xBFB6DB6D); wf = mul(W, SC); hf = mul(H, SC); res = {}
    Xs = [fma(dx, k, X0) for k in range(4)]; Y = Y0
    for ly in range(th):
        iy = max(min(int(mul(Y, hf)), (H >> 1) - 1), -(H >> 1)); X = list(Xs)
        for g in range(tw // 4):
            for k in range(4): res[(g * 4 + k, ly)] = (max(min(int(mul(X[k], wf)), (W >> 1) - 1), -(W >> 1)) + W // 2, iy + H // 2)
            X = [add(x, d4) for x in X]
        Xs = [sub(x, DX) for x in X]; Y = add(Y, dy)
    return res
cap = sys.argv[1] if len(sys.argv) > 1 else 'build/runs/postcap/0.bin'; node = sys.argv[2] if len(sys.argv) > 2 else '51'; got = []
for which in '01':
    out = os.path.join(tempfile.gettempdir(), 'sharp_%s.bin' % which)
    subprocess.run([os.path.abspath('build/post_kz3/gpu_post.exe'), 'build/post_kz3/post_fx.spv', 'build/post_kz3/mlaa_kz3.spv', cap, '-n', node], env=dict(os.environ, SHARP_TEST=which, SHARP_OUT=out), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    got.append(open(out, 'rb').read()); os.remove(out)
gx, gy = got; bad = 0; n = 0
for tx in range(2):
    for ty in range(3):
        for (lx, ly), v in model(2, 3, 160, 60, tx, ty).items():
            o = ((ty * 60 + ly) * 320 + tx * 160 + lx) * 4; g = (gx[o + 1] * 20 + gx[o + 2], gy[o + 1] * 20 + gy[o + 2]); n += 1
            if g != v:
                bad += 1
                if bad < 10: print('pixel', tx * 160 + lx, ty * 60 + ly, 'shader took', g, 'formula', v)
print('pixels', n, 'differ', bad)
