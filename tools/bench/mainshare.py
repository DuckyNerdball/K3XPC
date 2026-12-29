# mainshare.py FILE [MS_A_FRAME] [MIN]: KZ_MAIN_STACKS as a call tree by share of all samples (times MS_A_FRAME: ms a frame). Root first; a line per function whose share is at least MIN ms (default 0.04)
import sys, collections
L = open(sys.argv[1]).read().split('\n')[1:]; ms = float(sys.argv[2]) if len(sys.argv) > 2 else 100.0; least = float(sys.argv[3]) if len(sys.argv) > 3 else 0.04
tree = {}; n = 0; leafs = collections.Counter()
for l in L:
    p = l.split()
    if len(p) < 3: continue
    n += 1; st = [x for x in reversed(p[2:])]; node = tree
    for f in st:
        node = node.setdefault(f, {'#': 0, 'k': {}}); node['#'] += 1; node = node['k']
    leafs[p[2]] += 1
def show(k, d):
    for f, v in sorted(k.items(), key=lambda x: -x[1]['#']):
        t = v['#'] * ms / n
        if t < least: continue
        own = v['#'] - sum(c['#'] for c in v['k'].values())
        print('%s%5.2f %s%s' % ('  ' * d, t, f, '  (itself %.2f)' % (own * ms / n) if own * ms / n >= least else '')); show(v['k'], d + 1)
print('%d samples; %.2f ms a frame' % (n, ms)); show(tree, 0)
print('innermost return addresses:', ', '.join('%s %.2f' % (f, c * ms / n) for f, c in leafs.most_common(14)))
