"""Compares the GPU MLAA (tests/post_kz3/gpu_mlaa.cpp running tools/post_kz3/mlaa_kz3.comp; build: sh tests/post_kz3/build_gpu.sh) with
mlaa_ref.py ('ref': its decoded 0x8630; 'oracle': the SPU code itself as 0x8630) and with the SPU harness (tests/post_kz3/mlaa_harness.cpp), on the
reference dumps build/runs/k3p/dump/scene.N. The references are slow (minutes per frame): cached in build/post_kz3/ref_{ref,oracle,harness}.N
(delete them after changing mlaa_ref.py or the harness).
usage: check_gpu.py [N ...] [--spv FILE] [--pass1]   --pass1: compare pass 1's result only (needs a shader built with stage 2 skipped: not used)"""
import os, sys, subprocess, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.abspath(os.path.join(HERE, '..', '..')); sys.path.insert(0, HERE)
B = os.path.join(PORT, 'build', 'post_kz3'); DUMP = os.path.join(PORT, 'build', 'runs', 'k3p', 'dump')
def scene(n): return np.fromfile(os.path.join(DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4)
def cached(kind, n):
    p = os.path.join(B, 'ref_%s.%d' % (kind, n))
    if not os.path.exists(p):
        import mlaa_ref
        if kind == 'harness':
            import check_mlaa; r = check_mlaa.harness(scene(n))
        else:
            import cmp8630
            mlaa_ref.OVERRIDE8630 = cmp8630.oracle_descs if kind == 'oracle' else None
            r = mlaa_ref.mlaa(scene(n)); mlaa_ref.OVERRIDE8630 = None
        np.ascontiguousarray(r).tofile(p)
    return np.fromfile(p, np.uint8).reshape(720, 1280, 4)
def gpu(n, spv):
    o = os.path.join(B, 'gpu_out.%d' % n)
    subprocess.run([os.path.join(B, 'gpu_mlaa.exe'), spv, os.path.join(DUMP, 'scene.%d' % n), o], check=True, capture_output=True)
    return np.fromfile(o, np.uint8).reshape(720, 1280, 4)
def diff(a, b):
    rgb = (a[..., 1:] != b[..., 1:]).any(-1); al = a[..., 0] != b[..., 0]
    return int(rgb.sum()), int(al.sum()), rgb
if __name__ == '__main__':
    args = sys.argv[1:]; spv = os.path.join(B, 'mlaa_gpu.spv')
    if '--spv' in args: i = args.index('--spv'); spv = args[i + 1]; del args[i:i + 2]
    kinds = ['ref', 'oracle', 'harness']
    if '--only' in args: i = args.index('--only'); kinds = args[i + 1].split(','); del args[i:i + 2]
    for n in [int(x) for x in args] or range(4):
        g = gpu(n, spv); s = scene(n)
        line = 'frame %d: changed %6d px' % (n, (g[..., 1:] != s[..., 1:]).any(-1).sum())
        for k in kinds:
            r = cached(k, n); c, al, m = diff(g, r)
            line += ' | vs %s rgb %5d alpha %d' % (k, c, al)
            if c and k == kinds[0]:
                ys, xs = np.nonzero(m); line += ' (first %s)' % list(zip(ys[:3].tolist(), xs[:3].tolist()))
        print(line, flush=True)
