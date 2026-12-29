"""look.py SNAP CAPTURE NODE [ROW,BYTE[:SIZE] ..]: runs the job of a snapshot (KZ_POST_SNAP: build/runs/postsnap/wwsNN_FLAGS_BPP_X_Y.snap) in tools/post/spusym.py
and prints the formula behind bytes of its output rows. The node of CAPTURE (same program and variant) names the buffer sets; inputs appear as S2[..], S3[..], S6[..]
(byte offsets into the set's buffers) and S7[..] (parameters). Without offsets: the transfers the job makes."""
import sys, struct, os
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.join(HERE, '..', 'post')); sys.path.insert(0, HERE)
from spusym import Job, sets
from cap import load
def trace(snap, cap, node, stop=20000000):
    C = load(cap); n = C.nodes[node]; S = sets(n.jobs[0][2]); reg = [('S%d' % q, a, a + c * m) for q, (a, c, m) in S.items() if q > 1]
    J = Job(snap, reg, stop); J.sets = S; return J
if __name__ == '__main__':
    J = trace(sys.argv[1], sys.argv[2], int(sys.argv[3]))
    print('sets', {q: (hex(a), hex(c), m) for q, (a, c, m) in J.sets.items()}); print(J.count, 'instructions; branches on pixels', {hex(a): v for a, v in J.forks.items()}, '; rows written', len(J.puts), 'first', [hex(x) for x in J.puts[0]] if J.puts else '', '; calls', len(J.calls))
    for o in sys.argv[4:]:
        row, x = o.split(',') if ',' in o else ('0', o); a = J.puts[int(row)][0] + int(x.split(':')[0]); sz = int(x.split(':')[1]) if ':' in x else 1; print('--- row %s byte %s' % (row, x)); print(J.show(a, sz))
