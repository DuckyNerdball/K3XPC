# abjobs.py RUN: the last "ab jobs" line of each setting in RUN/log.txt (KZ_AB_JOBS): microseconds per run of each program, side by side
import re, sys
last = {}
for l in open(sys.argv[1] + '/log.txt', errors='replace'):
    m = re.search(r'ab jobs (\d+) .*? over (\d+) flips:(.*)', l)
    if m: last[m[1]] = {x[0]: (float(x[1]), float(x[2])) for x in re.findall(r' ([\w.]+) ([\d.]+)x ([\d.]+);', m[3])}
ks = sorted(last)
if len(ks) >= 2:
    a, b = last[ks[0]], last[ks[1]]; print('us a run (runs a frame): setting %s, setting %s' % (ks[0], ks[1]))
    for n in sorted(a, key=lambda n: -a[n][0] * a[n][1]):
        if n in b and a[n][0] * a[n][1] > 25: print('  %-13s %7.1f %7.1f  %+5.1f %%   (x%.1f, %.0f us a frame)' % (n, a[n][1], b[n][1], (b[n][1] / a[n][1] - 1) * 100, a[n][0], a[n][0] * a[n][1]))
