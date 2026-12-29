#!/usr/bin/env python3
"""Every program in a list of pipelines (userdata/gpu/pipelines.bin, only read) as a pack for the renderer's program test. For Killzone 3, whose programs are not listed anywhere else.

  keys_pack.py pipelines.bin OUT.bin      then: KZ_PROGRAMS=OUT.bin rsx_tests programs OUT.bin

Format of the list: runtime/src/gpu/pipeline.cpp (key_write), of the pack: pack.py. Also says how many programs limit an operand. Game data: never publish the pack.
"""
import hashlib, struct, sys


def words(code, q):
    return [(b[2] << 24 | b[3] << 16 | b[0] << 8 | b[1]) for b in (code[q * 16 + i * 4:q * 16 + i * 4 + 4] for i in range(4))]


def main():
    d = open(sys.argv[1], 'rb').read(); ver, = struct.unpack_from('<I', d); ks = ver & 0xFFFF; at = 4; got = {}; magic = struct.unpack_from('<I', d, 4)[0]
    while at + 20 + ks <= len(d):
        h = struct.unpack_from('<5I', d, at); nb = h[3] & 0xFFFF; size = 20 + ks + h[1] + h[2] + nb * 2
        if h[0] != magic or at + size > len(d): sys.exit('damaged at %X' % at)
        v = d[at + 20 + ks:][:h[1]]; f = d[at + 20 + ks + h[1]:][:h[2]]; q = struct.unpack_from('<%dH' % nb, d, at + 20 + ks + h[1] + h[2]); wide = h[3] >> 30 & 1
        got[(0, v)] = (0, ()); got[(1, f)] = (0x40 if wide else 0, q); at += size
    out = [b'KZP1', struct.pack('<I', len(got))]; limited = old = 0
    for (kind, code), (control, q) in sorted(got.items()):
        out.append(struct.pack('<4I', kind, control, len(code), len(q)) + hashlib.sha1(code).digest()[:8]); out.append(struct.pack('<%dH' % len(q), *q) + (b'\0\0' if len(q) & 1 else b'') + code)
        if kind:
            i = 0; a = b = False
            while i * 16 < len(code):
                w = words(code, i); f = w[2] >> 19 & 511; new = [f >> 3 * k & 7 for k in range(3)]; was = [f >> 2 * k & 3 for k in range(3)]
                ck = lambda l: [x if x in (2, 3, 4) else 0 for x in l]; a |= any(ck(new)); b |= ck(new) != ck(was); i += 2 if any((x & 3) == 2 for x in w[1:]) else 1
            limited += a; old += b
    open(sys.argv[2], 'wb').write(b''.join(out)); n = sum(k for k, c in got); print('%d vertex and %d fragment programs; %d limit an operand, %d of them were read wrongly with two bits an operand' % (len(got) - n, n, limited, old))


main()
