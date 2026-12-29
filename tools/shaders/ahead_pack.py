#!/usr/bin/env python3
"""Every program of the player's archive (userdata/gpu/programs_ahead.bin, only read) as packs for the renderer's program test.

  ahead_pack.py programs_ahead.bin OUT N      writes OUT0.bin .. OUT<N-1>.bin; then, for each, side by side: KZ_PROGRAMS=OUT0.bin rsx_tests programs OUT0.bin

Format of the file: runtime/src/gpu/foresee.cpp (save), of the packs: pack.py. Its fragment programs come without their constants: each inline constant is given a number of its own by the test. Game data: never publish.
"""
import hashlib, struct, sys


def consts(code):  # the quads that hold an inline constant
    q = []; i = 0; w = lambda o: code[o + 2] << 24 | code[o + 3] << 16 | code[o] << 8 | code[o + 1]
    three, none, two = {4, 0x1F, 0x2E, 0x19}, {0, 0x12, 0x20, 0x21, 0x3D, 0x3E}, {2, 3, 5, 6, 7, 8, 9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF, 0x26, 0x2F, 0x31, 0x36, 0x38, 0x3A, 0x3B}
    while i * 16 < len(code):
        x = [w(i * 16 + 4 * k) for k in range(4)]; op = x[0] >> 24 & 63; n = 3 if op in three else 0 if op in none else 2 if op in two else 1; i += 1
        if any((x[1 + k] & 3) == 2 for k in range(n)): q.append(i); i += 1
        if x[0] & 1: break
    return q


def flows(code):  # has a loop or a condition: the test's evaluator follows neither
    i = 0; held = set(consts(code))
    while i * 16 < len(code):
        if i not in held and code[i * 16 + 10] & 0x80: return True
        i += 1
    return False


def main():
    d = open(sys.argv[1], 'rb').read(); n = int(sys.argv[3]); count, _ = struct.unpack_from('<2I', d, 20); at = 28; got = {}; left = 0
    for _ in range(count):
        kind, _, control, names, size = struct.unpack_from('<5I', d, at); at += 20 + names * 8; code = d[at:at + size]; at += size
        if kind and flows(code): left += 1
        else: got[(kind, code, control if kind else 0)] = 1
    for part in range(n):
        mine = sorted(got)[part::n]; out = [b'KZP1', struct.pack('<I', len(mine))]
        for kind, code, control in mine:
            q = consts(code) if kind else []; out.append(struct.pack('<4I', kind, control, len(code), len(q)) + hashlib.sha1(code).digest()[:8] + struct.pack('<%dH' % len(q), *q) + (b'\0\0' if len(q) & 1 else b'') + code)
        open('%s%d.bin' % (sys.argv[2], part), 'wb').write(b''.join(out))
    print(sum(1 for k in got if not k[0]), 'vertex and', sum(1 for k in got if k[0]), 'fragment programs in', n, 'packs;', left, 'fragment programs with loops or conditions left out')


main()
