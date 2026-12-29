"""Static disassembly of an SPU local store snapshot (MLAA_SNAP format: 256 KiB local store first).
usage: spudis.py SNAPSHOT FROM TO   (hex local store addresses)"""
import os, sys, struct
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'spurecomp'))
from spu_isa import decode, text
d = open(sys.argv[1], 'rb').read()
lo, hi = int(sys.argv[2], 16), int(sys.argv[3], 16)
for pc in range(lo, hi, 4):
    w = struct.unpack('>I', d[pc:pc + 4])[0]; i = decode(w, pc)
    print('%05X %08X %s' % (pc, w, text(i) if i else '.word'))
