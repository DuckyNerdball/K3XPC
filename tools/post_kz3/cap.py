"""Reads a capture written by KZ_POST_CAPTURE (runtime/src/post.cpp, Killzone 3 section): the memory window before the graph, and for every node
its job lists, the small buffers they name and what the node changed. load(path) -> Cap; `python cap.py FILE` prints the wiring (one line per node)."""
import struct, sys, os
MOD = {}  # image ea -> wwsNN, from the EBOOT (tools/spurecomp/programs.py), cached in build/post_kz3/modules.txt
def modules():
    if MOD: return MOD
    here = os.path.dirname(os.path.abspath(__file__)); port = os.path.join(here, '..', '..'); cache = os.path.join(port, 'build', 'post_kz3', 'modules.txt')
    if not os.path.exists(cache):
        sys.path.insert(0, os.path.join(port, 'tools', 'spurecomp')); from programs import scan
        with open(cache, 'w') as f:
            for p in scan(os.path.join(port, '..', 'BCUS98234', 'USRDIR', 'EBOOT.elf')):
                if p.name.startswith('wws'): f.write('%X %s\n' % (p.file_off + 0x10000, p.name))  # the EBOOT's first segment: file offset 0 at 0x10000
    for l in open(cache): a, n = l.split(); MOD[int(a, 16)] = n
    return MOD
NAMES = {24: 'Zero', 25: 'GrainWeight', 26: 'Downsample', 27: 'Upsample', 28: 'Add', 29: 'Modulate', 30: 'MLAA', 31: 'Transpose', 32: 'Clamp', 33: 'Blend', 34: 'HBlur', 35: 'VBlur', 36: 'BloomCapture',
         37: 'BloomIntegrate', 38: 'ILR', 39: 'ILRSharp', 40: 'Vignette', 41: 'MotionBlur', 42: 'DepthOfField', 43: 'DepthToFuzzy', 44: 'Unlock'}
class Node:
    def __init__(n): n.jobs = []; n.bufs = {}; n.changes = []; n.before = None
class Cap:
    def mem(c, ea, size, k=None):  # memory as it was before node k (None: before the graph; len(nodes): at the end)
        b = bytearray(c.first[ea - c.lo:ea - c.lo + size])
        for i, n in enumerate(c.nodes):
            for a, d in (n.pre if (k is None or i <= k) and k != -1 else []) : c._put(b, ea, a, d)
            if k is None or i >= k: break
            for a, d in n.changes: c._put(b, ea, a, d)
        return bytes(b)
    @staticmethod
    def _put(b, ea, a, d):
        lo = max(ea, a); hi = min(ea + len(b), a + len(d))
        if lo < hi: b[lo - ea:hi - ea] = d[lo - a:hi - a]
def load(path):
    d = open(path, 'rb').read(); p = 0; c = Cap(); c.nodes = []; c.first = None; cur = None; pre = []
    def w():
        nonlocal p; v = struct.unpack_from('<I', d, p)[0]; p += 4; return v
    while True:
        t = w()
        if t == ord('H'): c.flip = w(); c.graph = w(); c.world = w(); c.graph_raw = d[p:p + 0x280]; p += 0x280; c.world_raw = d[p:p + 0x40]; p += 0x40
        elif t == ord('M'):
            ea = w(); n = w(); b = d[p:p + n]; p += n
            if c.first is None: c.first = b; c.lo = ea
            elif cur is None: pre.append((ea, b))
            else: cur.changes.append((ea, b))
        elif t == ord('N'): cur = Node(); cur.pre = pre; pre = []; cur.ea = w(); cur.raw = d[p:p + 32]; p += 32; c.nodes.append(cur); cur.done = False
        elif t == ord('J'): n = w(); ea = w(); hi = w(); cur.jobs.append((ea, hi, d[p:p + n])); p += n
        elif t == ord('B'): ea = w(); n = w(); cur.bufs[ea] = d[p:p + n]; p += n
        elif t == ord('D'): w(); cur = None
        elif t == ord('E'): break
        else: raise SystemExit('%s is damaged at %X' % (path, p))
    c.tail = pre; return c
def cmds(b):  # a job's command list -> [(type, set, buffer, ea, size, flags)], user data
    r = []; c = 0
    while c + 8 <= len(b):
        v = struct.unpack_from('>Q', b, c)[0]; c += 8; t = v >> 41 & 7
        r.append((t, v >> 37 & 15, v >> 32 & 31, v & 0xFFFFFFFF, (v >> 50) * 16, v >> 44 & 15, v))
        if t == 5: break
    c = (c + 15) & ~15; return r, b[c:]
if __name__ == '__main__':
    C = load(sys.argv[1]); M = modules(); print('flip %d graph %08X world %08X, %d nodes; masks %s' % (C.flip, C.graph, C.world, len(C.nodes), ' '.join('%X' % x for x in struct.unpack_from('>8I', C.graph_raw, 0x258))))
    for k, n in enumerate(C.nodes):
        cnt, nj, jobs, on, off, which = struct.unpack_from('>HxxIIIII', n.raw, 0); L, user = cmds(n.jobs[0][2]); code = [x for x in L if x[0] == 5]
        mod = None
        for t, s, bf, ea, size, fl, v in L:
            if t == 2 and M.get(ea & ~15) : mod = M[ea & ~15]
        u = struct.unpack('>%dI' % (len(user) // 4), user[:len(user) // 4 * 4])
        ch = sum(len(b) for a, b in n.changes); lo = min([a for a, b in n.changes] or [0]); hi = max([a + len(b) for a, b in n.changes] or [0])
        print('%2d %08X %s %-14s %3d jobs on %X off %X [%d] | user %s | changed %X bytes in %08X-%08X (%d pieces)%s' % (k, n.ea, mod, NAMES.get(int(mod[3:]) if mod else 0, '?'), nj, on, off, which, ' '.join('%08X' % x for x in u), ch, lo, hi, len(n.changes), ' pre %d' % len(n.pre) if n.pre else ''))
        if '-v' in sys.argv:
            for t, s, bf, ea, size, fl, v in L: print('      type %d set %d buf %d ea %08X size %X flags %X' % (t, s, bf, ea, size, fl), (n.bufs.get(ea & ~15) or b'')[:48].hex() if t == 2 and M.get(ea & ~15) is None else '')
