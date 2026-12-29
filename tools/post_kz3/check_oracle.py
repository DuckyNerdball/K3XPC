"""check_mlaa.py with 0x8630 run by the SPU code itself (cmp8630.oracle_descs): what the reference would reach with an exact 0x8630.
usage: check_oracle.py [N ...]"""
import sys, os
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import mlaa_ref, cmp8630
mlaa_ref.OVERRIDE8630 = cmp8630.oracle_descs
import check_mlaa, numpy as np
for n in [int(x) for x in sys.argv[1:]] or range(4):
    scene = np.fromfile(os.path.join(check_mlaa.DUMP, 'scene.%d' % n), np.uint8).reshape(720, 1280, 4)
    h = check_mlaa.harness(scene); r = mlaa_ref.mlaa(scene)
    d = check_mlaa.report('frame %d ref(oracle) vs harness' % n, r, h)
    np.save(os.path.join(HERE, '..', '..', 'build', 'post_kz3', 'oracle_diff_%d.npy' % n), d)
