"""Compares tools/post_kz3/mlaa_ref.py with the recompiled SPU jobs (tests/post_kz3/mlaa_harness.cpp, build with tests/post_kz3/build.sh)
on the reference dumps build/runs/k3p/dump/scene.N, and with the game's own result there (mlaa.N, which has job races at band edges).
usage: check_mlaa.py [N ...]"""
import sys, os, subprocess, tempfile, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.join(HERE, '..', '..')
sys.path.insert(0, HERE)
import mlaa_ref
EXE = os.path.join(PORT, 'build', 'post_kz3', 'mlaa_harness.exe')
DUMP = os.path.join(PORT, 'build', 'runs', 'k3p', 'dump')
def harness(scene):
    with tempfile.TemporaryDirectory() as d:
        i, o = os.path.join(d, 'in'), os.path.join(d, 'out'); scene.tofile(i)
        subprocess.run([EXE, i, o], check=True, capture_output=True, env=dict(os.environ, MLAA_IMAGES=os.environ.get('MLAA_IMAGES', os.path.join(PORT, 'build', 'post_kz3'))))
        return np.fromfile(o, np.uint8).reshape(768, 1280, 4)[:720]
def report(name, a, b):
    rgb = (a[..., 1:] != b[..., 1:]).any(-1); al = a[..., 0] != b[..., 0]
    ys, xs = np.nonzero(rgb)
    print('  %-22s rgb differs in %6d px (%.4f%%), max %3d; alpha differs in %6d px' % (name, rgb.sum(), rgb.mean() * 100, np.abs(a[..., 1:].astype(int) - b[..., 1:]).max(), al.sum()))
    return rgb
if __name__ == '__main__':
    for n in [int(x) for x in sys.argv[1:]] or range(4):
        scene = np.fromfile(os.path.join(DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4)
        game = np.fromfile(os.path.join(DUMP, 'mlaa.%d' % n), np.uint8).reshape(720, 1280, 4)
        h = harness(scene); r = mlaa_ref.mlaa(scene)
        print('frame %d: changed by MLAA %d px' % (n, (h[..., 1:] != scene[..., 1:]).any(-1).sum()))
        d = report('ref vs harness', r, h)
        report('harness vs game', h, game)
        report('ref vs game', r, game)
        np.save(os.path.join(tempfile.gettempdir(), 'mlaa_diff_%d.npy' % n), d)
