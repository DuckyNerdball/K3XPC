# frames.py RUN [FROM TO] [--every N] [--tag NAME]: the frame times of a test run (KZ_FRAMES=RUN/frames.bin: per flip its time in ns, the GPU's time in finished batches so far, draws | batches << 32)
# with where the player was (the log's "me x y z looking d at NS" lines, KZ_KBM_LIVE). FROM and TO are seconds after the player first stood in the level; default: all of it.
# Prints a line per N seconds (default 5): place, draws, frames a second, the 1 % low (frame rate of the slowest hundredth of the frames), the longest frame, how much of the time the GPU worked;
# then the whole stretch. With --tag the summary is also kept in RUN/summary_NAME.txt. GPU use here is the GPU's own time over wall time, which is what an overlay shows as GPU usage.
import sys, struct, re, os, bisect
a = [x for x in sys.argv[1:] if not x.startswith('--')]; R = a[0]; a = a[:1] if '--ns' in sys.argv else a; every = 5.0; tag = None
for i, x in enumerate(sys.argv):
    if x == '--every': every = float(sys.argv[i + 1])
    if x == '--tag': tag = sys.argv[i + 1]
nums = [float(x) for x in a[1:3]] if len(a) >= 3 else []
ns = None
for i, x in enumerate(sys.argv):
    if x == '--ns': ns = (int(sys.argv[i + 1]), int(sys.argv[i + 2])); nums = []
d = open(R + '/frames.bin', 'rb').read(); n = len(d) // 24; rec = struct.unpack('<%dQ' % (n * 3), d[:n * 24]); T = rec[0::3]; G = rec[1::3]; D = [x & 0xFFFFFFFF for x in rec[2::3]]
me = [(int(m[3]), float(m[0]), float(m[1]), float(m[2])) for m in re.findall(r'\] me (\S+) (\S+) (\S+) looking \S+ at (\d+)', open(R + '/log.txt', errors='replace').read())]
live = [m for m in me if abs(m[1]) + abs(m[2]) > 1]
if not live: sys.exit('the player never stood in the level')
t0 = live[0][0]; lo = t0 + (nums[0] if nums else 0) * 1e9; hi = t0 + nums[1] * 1e9 if nums else T[-1]
if ns: lo, hi = ns  # --ns FROM TO: the clock's own values (route.py prints them)
def place(t):
    i = bisect.bisect_left(me, (t,)); m = me[min(i, len(me) - 1)]; return '%7.1f %7.1f' % (m[1], m[2])
def stats(i, j):  # frames i+1..j
    dt = sorted(T[k] - T[k - 1] for k in range(i + 1, j + 1)); n = len(dt)
    if n < 2: return None
    wall = T[j] - T[i]; worst = dt[-max(1, n // 100):]
    return dict(n=n, fps=n * 1e9 / wall, low=1e9 * len(worst) / sum(worst), p99=dt[min(n - 1, n * 99 // 100)] / 1e6, longest=dt[-1] / 1e6, gpu=100.0 * (G[j] - G[i]) / wall, draws=sum(D[i + 1:j + 1]) / n, ms=wall / n / 1e6)
i0 = bisect.bisect_left(T, lo); i1 = bisect.bisect_right(T, hi) - 1
print('  time   place x       y   draws   fps  1%low  longest ms  GPU use')
rows = []; i = i0
while i < i1:
    j = min(bisect.bisect_left(T, T[i] + every * 1e9), i1); s = stats(i, j)
    if s: rows.append(s); print('%6.0f  %s  %5.0f  %5.1f  %5.1f  %7.1f   %5.1f %%' % ((T[i] - t0) / 1e9, place(T[i]), s['draws'], s['fps'], s['low'], s['longest'], s['gpu']))
    i = j
s = stats(i0, i1); g = sorted(r['gpu'] for r in rows); f = sorted(r['fps'] for r in rows)
out = ['%d frames in %.0f s: average %.1f fps (%.2f ms), 1%% low %.1f fps, 99th percentile %.2f ms, longest %.1f ms' % (s['n'], (T[i1] - T[i0]) / 1e9, s['fps'], s['ms'], s['low'], s['p99'], s['longest']),
       'GPU use %.1f %% of the time on average; per %g s between %.0f and %.0f %% (middle half %.0f..%.0f %%); frame rate per %g s between %.0f and %.0f' % (s['gpu'], every, g[0], g[-1], g[len(g) // 4], g[len(g) * 3 // 4], every, f[0], f[-1]),
       'frames over 2x the median: %d, over 16.7 ms: %d' % (sum(1 for k in range(i0 + 1, i1 + 1) if T[k] - T[k - 1] > 2e6 * s['ms'] * 0 + 2 * sorted(T[q] - T[q - 1] for q in range(i0 + 1, i1 + 1))[(i1 - i0) // 2]), sum(1 for k in range(i0 + 1, i1 + 1) if T[k] - T[k - 1] > 16.7e6))]
print('\n'.join(out))
if tag: open(R + '/summary_%s.txt' % tag, 'w').write('\n'.join(out) + '\n')
