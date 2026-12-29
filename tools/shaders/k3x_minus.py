#!/usr/bin/env python3
"""k3x_minus.py OUT LIST [WITHOUT ..]: the pipelines of a .k3x list (kz2 --make-list) that are in none of the others, as a list again.
sdk/shaders/pipelines_dlc.k3x, what the maps of the map packs draw, is made so: LIST from test games on those maps, WITHOUT runtime/game/shaders/pipelines.k3x. Hashes and render states only, no programs."""
import struct, sys


def read(p):
    d = open(p, 'rb').read(); magic, keys, n = struct.unpack_from('<3I', d); each, left = divmod(len(d) - 12, n)
    if magic != 0x4C50334B or left: raise SystemExit(p + ' is no pipeline list')
    return keys, each, [d[12 + i * each:12 + (i + 1) * each] for i in range(n)]


keys, each, all_ = read(sys.argv[2]); have = set()
for p in sys.argv[3:]:
    k, e, x = read(p); have.update(x)
    if (k, e) != (keys, each): raise SystemExit(p + ' has keys of another version')
out = [x for x in dict.fromkeys(all_) if x not in have]
open(sys.argv[1], 'wb').write(struct.pack('<3I', 0x4C50334B, keys, len(out)) + b''.join(out)); print(len(out), 'of', len(all_))
