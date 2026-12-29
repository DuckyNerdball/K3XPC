# tlframes.py LOG [ms]: the frames of a KZ_TIMELINE log one by one: length, the SPU time of each program in it, the main thread's calls into the runtime; then the long frames (over ms, default 5.5) against
# the short ones: what they have more of
import sys, re, collections
ev = []
for l in open(sys.argv[1], errors='replace'):
    m = re.match(r'timeline\s+([\d.]+) ms\s+\(\+\s*-?[\d.]+\) (.{14}) (\w{8}) (\w{8})', l)
    if m: ev.append((float(m[1]), m[2].strip(), int(m[3], 16), int(m[4], 16)))
lim = float(sys.argv[2]) if len(sys.argv) > 2 else 5.5
fl = [e[0] for e in ev if e[1] == 'flip']; F = []
for a, b in zip(fl, fl[1:]):
    d = collections.Counter(); c = collections.Counter()
    for t, w, x, y in ev:
        if a < t <= b:
            if w.startswith(('wws', 'elf')): d[w] += y / 1e6; c[w] += 1
            elif w in ('main call', 'main import'): d[w] += y / 1e6; c[w] += 1
            else: c[w] += 1
    F.append((b - a, d, c))
names = sorted({k for f in F for k in f[1]}, key=lambda k: -sum(f[1][k] for f in F))[:16]
print('frame  ms   ' + ' '.join('%6s' % k[-6:] for k in names))
for i, (ms, d, c) in enumerate(F): print('%4d %5.2f  ' % (i, ms) + ' '.join('%6.2f' % d[k] for k in names))
L = [f for f in F if f[0] > lim]; S = [f for f in F if f[0] <= lim]
print('\n%d long frames (%.2f ms on average), %d short (%.2f)' % (len(L), sum(f[0] for f in L) / max(1, len(L)), len(S), sum(f[0] for f in S) / max(1, len(S))))
allk = sorted({k for f in F for k in f[1]} | {k for f in F for k in f[2]})
rows = []
for k in allk:
    l = sum(f[1][k] for f in L) / max(1, len(L)); s = sum(f[1][k] for f in S) / max(1, len(S)); lc = sum(f[2][k] for f in L) / max(1, len(L)); sc = sum(f[2][k] for f in S) / max(1, len(S))
    rows.append((l - s, k, l, s, lc, sc))
for dlt, k, l, s, lc, sc in sorted(rows, reverse=True)[:22]: print('%-14s long %6.2f ms (%5.1f times)  short %6.2f ms (%5.1f times)' % (k, l, lc, s, sc))
