"""Where the reference (mlaa_ref, with 0x8630 run by the SPU code itself when --oracle) differs from the harness, pass by pass:
pass 1 is compared on the harness' stage 3 buffer (pass 1 result), pass 2 runs on that buffer. Differences propagate along the
sweep, so each chain is counted at its first pixel (its 'origin'), classified: line start (position <= 3), line end, job band
edge, other. usage: split_diff.py N [--oracle]"""
import sys, os, subprocess, tempfile, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import mlaa_ref, cmp8630, check_mlaa
if '--oracle' in sys.argv: mlaa_ref.OVERRIDE8630 = cmp8630.oracle_descs
n = int([a for a in sys.argv[1:] if not a.startswith('-')][0])
scene = np.fromfile(os.path.join(check_mlaa.DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4)
with tempfile.TemporaryDirectory() as d:
    st = os.path.join(d, 'st'); subprocess.run([check_mlaa.EXE, os.path.join(check_mlaa.DUMP, 'scene.%d' % n), st + '.o', st], check=True, capture_output=True, env=dict(os.environ, MLAA_IMAGES=cmp8630.IMG))
    st3 = np.fromfile(st + '.3', np.uint8).reshape(768, 1280, 4); fin = np.fromfile(st + '.o', np.uint8).reshape(768, 1280, 4)
def origins(diff, bands, N):  # diff (lines, positions): along lines? no: chains go across lines (pair a blends lines a, a+1)
    o = diff & ~np.concatenate([np.zeros_like(diff[:1]), diff[:-1]], 0)
    ys, xs = np.nonzero(o); cls = {}
    for y, x in zip(ys, xs):
        c = 'start' if x <= 3 else 'end' if x >= N - 1 else 'band' if any(abs(y - b) <= 2 for b in bands) else 'other'
        cls.setdefault(c, []).append((int(y), int(x)))
    return cls
r1 = mlaa_ref.mlaa(scene, pass2=False)
d1 = (r1[..., 1:] != st3[:720, :, 1:]).any(-1).T          # lines = columns
r2 = mlaa_ref.mlaa(scene, beyond=st3[720:], pass2_input=st3[:720])
d2 = (r2[..., 1:] != fin[:720, :, 1:]).any(-1)
for name, dd, bands, N in (('pass 1', d1, (255, 511, 767, 1023, 1279), 720), ('pass 2', d2, (143, 287, 431, 575), 1280)):
    cls = origins(dd, bands, N)
    print('frame %d %s: %d px differ; chain origins: %s' % (n, name, dd.sum(), ', '.join('%s %d' % (k, len(v)) for k, v in sorted(cls.items()))))
    if 'other' in cls: print('   other:', cls['other'][:30])
