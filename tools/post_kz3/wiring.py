"""wiring.py CAPTURE [NODE..]: per node, the first job's buffers (row lists decoded: count, first rows, row step), the parameters, and how the user data varies between jobs."""
import sys, struct; sys.path.insert(0, 'tools/post_kz3')
from cap import load, cmds, modules, NAMES
C = load(sys.argv[1]); M = modules(); want = [int(x) for x in sys.argv[2:]]
for k, n in enumerate(C.nodes):
    if want and k not in want: continue
    cnt, nj, jobs, on, off, which = struct.unpack_from('>HxxIIIII', n.raw, 0); s = []; mod = '?'; first = None
    for j, (ea, hi, b) in enumerate(n.jobs):
        L, user = cmds(b); u = struct.unpack('>12I', user[:48])
        if j == 0: first = u
        for t, st, bf, a, size, fl, v in L:
            if t != 2: continue
            if st == 0: mod = M.get(a & ~15, '%X' % a); continue
            if j == 0 or j == len(n.jobs) - 1:
                buf = n.bufs.get(a & ~15)
                if buf is None: s.append('  job %d set %d: ea %08X size %X fl %X' % (j, st, a, size, fl)); continue
                if fl & 4:  # a transfer list
                    rows = [struct.unpack_from('>II', buf, i) for i in range(0, size, 8)]; rows = [r for r in rows if r[0]]
                    steps = sorted(set(rows[i + 1][1] - rows[i][1] for i in range(len(rows) - 1)))
                    if st == 7: s.append('  job %d set 7 (parameters): %s' % (j, ' '.join('%X@%08X' % r for r in rows)));
                    else: s.append('  job %d set %d: %d rows of %s at %08X.. steps %s' % (j, st, len(rows), '/'.join('%X' % x for x in sorted(set(r[0] & 0x7FFFFFFF for r in rows))), rows[0][1], ' '.join('%X' % x for x in steps)))
                else: s.append('  job %d set %d: %08X size %X: %s' % (j, st, a, size, buf[:64].hex()))
        if j and u != first: pass
    us = [struct.unpack('>12I', cmds(b)[1][:48]) for ea, hi, b in n.jobs]; var = [i for i in range(12) if len(set(u[i] for u in us)) > 1]
    print('%2d %s %s %d jobs on %X off %X | %s' % (k, mod, NAMES.get(int(mod[3:]), '?'), nj, on, off, ' '.join('%08X' % x for x in first[:9])))
    for i in var: print('  user[%d] varies: %s' % (i, ' '.join('%08X' % u[i] for u in us[:26])))
    print('\n'.join(s)); P = [b for a, b in n.bufs.items() if len(b) <= 0x800]
    # parameter blocks: what the set 7 list names is outside the lists themselves; the capture has only the list. Changes:
    ch = [(a, len(b)) for a, b in n.changes]; print('  writes %08X..%08X, %X bytes' % (min(a for a, l in ch), max(a + l for a, l in ch), sum(l for a, l in ch)) if ch else '  writes nothing')
