"""The GPU MLAA (tests/post_kz3/gpu_mlaa.cpp) against mlaa_ref.py at other sizes: a dump scaled by nearest neighbour to W x H
(as gpu_mlaa does), both run on it. usage: check_gpu_sizes.py N W H [W H ...]"""
import os, sys, subprocess, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import mlaa_ref, check_gpu
n = int(sys.argv[1]); sz = [int(v) for v in sys.argv[2:]]
src = check_gpu.scene(n)
for W, H in zip(sz[::2], sz[1::2]):
    ys = np.arange(H) * 720 // H; xs = np.arange(W) * 1280 // W
    img = np.ascontiguousarray(src[ys][:, xs])
    o = os.path.join(check_gpu.B, 'gpu_size.out')
    subprocess.run([os.path.join(check_gpu.B, 'gpu_mlaa.exe'), os.path.join(check_gpu.B, 'mlaa_gpu.spv'), os.path.join(check_gpu.DUMP, 'scene.%d' % n), o, str(W), str(H)], check=True, capture_output=True)
    g = np.fromfile(o, np.uint8).reshape(H, W, 4)
    r = mlaa_ref.mlaa(img, beyond=np.zeros((48, W, 4), np.uint8))
    c, al, m = check_gpu.diff(g, r)
    print('frame %d at %dx%d: changed %d px, GPU vs mlaa_ref rgb %d alpha %d' % (n, W, H, (g[..., 1:] != img[..., 1:]).any(-1).sum(), c, al), flush=True)
