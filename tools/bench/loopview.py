# loopview.py LOG [FIRST] [COUNT]: whole loops of the job chain (from one wws50 to the next) from a KZ_TIMELINE log: the main thread's waits, the jobs in groups, flips; and medians over all loops
import re, sys, statistics as st
ev = []
for l in open(sys.argv[1], errors='replace'):
    m = re.match(r'timeline\s+([\d.]+) ms\s+\(\+\s*-?[\d.]+\) (.{14}) (\w{8}) (\w{8})', l)
    if m: ev.append((float(m[1]), m[2].strip(), int(m[3], 16), int(m[4], 16)))
jobs = [(t - y / 1e6, t, w, x & 0xFF) for t, w, x, y in ev if w.startswith(('wws', 'elf'))]; mw = []
for t, w, x, y in ev:
    if w == 'mw begin': mw.append([t, x, None])
    elif w == 'mw was':
        for q in reversed(mw[:-1]):
            if q[1] == x and q[2] is None: q[2] = q[0] + y / 1e6; break
s50 = [s for s, e, w, _ in jobs if w == 'wws50']; first = int(sys.argv[2]) if len(sys.argv) > 2 else 30; n = int(sys.argv[3]) if len(sys.argv) > 3 else 2
print('loops: median %.2f ms' % st.median(s50[i + 1] - s50[i] for i in range(len(s50) - 1)))
def groups(a, b):
    byp = {}; out = []
    for s, e, w, _ in sorted(jobs):
        if a <= s < b: byp.setdefault(w, []).append((s, e))
    for w, l in byp.items():
        cl = [[l[0][0], l[0][1], 1, l[0][1] - l[0][0]]]
        for s, e in l[1:]:
            if s - cl[-1][1] < 0.15: cl[-1][1] = max(cl[-1][1], e); cl[-1][2] += 1; cl[-1][3] += e - s
            else: cl.append([s, e, 1, e - s])
        out += [(s - a, e - a, w, c, tot) for s, e, c, tot in cl]
    return out
for i in range(first, min(first + n, len(s50) - 1)):
    a, b = s50[i], s50[i + 1]; rows = [(s, e, '%s x%d (%.2f ms of work)' % (w, c, tot)) for s, e, w, c, tot in groups(a, b) if e - s >= 0.06]; print('--- loop %d: %.2f ms' % (i, b - a))
    for q in mw:
        if a <= q[0] < b and q[2] and q[2] - q[0] >= 0.03: rows.append((q[0] - a, q[2] - a, 'MAIN waits at %X' % q[1]))
    for t, w, x, y in ev:
        if a <= t < b and w in ('flip', 'user signal'): rows.append((t - a, t - a, w.upper()))
    for s, e, t in sorted(rows): print('  %5.2f %s %s' % (s, ('..%5.2f' % e) if e != s else '       ', t))
