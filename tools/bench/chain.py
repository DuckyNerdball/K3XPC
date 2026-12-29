# chain.py LOG: the two chains of a Killzone 3 frame from a KZ_TIMELINE log, averaged over its frames.
#  jobs:  main thread -> occlusion jobs (wws50..wws23) -> geometry (wws18) -> lights, tree, shadow (wws22, wws48, wws14) -> main thread
#  queue: what the command queue thread does between two flips: translating, waiting for a job, waiting for a label
import re, sys, statistics as st
ev = []
for l in open(sys.argv[1], errors='replace'):
    m = re.match(r'timeline\s+([\d.]+) ms\s+\(\+\s*-?[\d.]+\) (.{14}) (\w{8}) (\w{8})', l)
    if m: ev.append((float(m[1]), m[2].strip(), int(m[3], 16), int(m[4], 16)))
fl = [e[0] for e in ev if e[1] == 'flip']
jobs = [(t - y / 1e6, t, w, x & 0xFF) for t, w, x, y in ev if w.startswith(('wws', 'elf'))]
def first(name, a, b, least=0.0): return next(((s, e) for s, e, w, _ in jobs if w == name and a <= s < b and e - s >= least), None)
mw = []; cur = None
for t, w, x, y in ev:
    if w == 'mw begin': cur = [t, x, None]; mw.append(cur)
    elif w == 'mw was':
        for q in reversed(mw[:-1]):
            if q[1] == x and q[2] is None: q[2] = q[0] + y / 1e6; break
s50 = [s for s, e, w, _ in jobs if w == 'wws50']
rows = []
for i in range(len(s50) - 1):
    a, b = s50[i], s50[i + 1]
    g = first('wws18', a, b, 0.4); sh = None
    if not g: continue
    for s, e, w, _ in jobs:
        if w == 'wws14' and g[1] <= s < b: sh = (s, e); break
    if not sh: continue
    w65 = next((q for q in mw if q[1] == 0x65000 and a - 0.05 <= q[0] < g[1] and q[2]), None)
    w8 = next((q for q in mw if q[1] == 0x8B5F4 and a <= q[0] < b and q[2] and q[2] >= sh[1] - 0.02), None)
    rows.append(dict(loop=b - a, occl=g[0] - a, geom=g[1] - g[0], tail=sh[1] - g[1], main=b - sh[1], w65=(w65[2] - a) if w65 else 0.0, w65len=(w65[2] - w65[0]) if w65 else 0.0,
                     wake=(w8[2] - sh[1]) if w8 else float('nan'), late=1 if w65 and w65[2] > sh[1] else 0, w8start=(w8[0] - a) if w8 else float('nan')))
def avg(k): v = [r[k] for r in rows if r[k] == r[k]]; return sum(v) / max(1, len(v))
print('%d frames, flips %.2f ms apart on average (median %.2f)' % (len(fl) - 1, (fl[-1] - fl[0]) / (len(fl) - 1), st.median([fl[i + 1] - fl[i] for i in range(len(fl) - 1)])))
print('job chain, %d loops of %.2f ms (median %.2f):' % (len(rows), avg('loop'), st.median([r['loop'] for r in rows])))
print('  occlusion jobs until geometry starts %.2f   geometry job %.2f   lights, tree, shadow %.2f   main thread until the next loop %.2f' % (avg('occl'), avg('geom'), avg('tail'), avg('main')))
print('  the main thread waits for the queue (65000) until %.2f ms into the loop (%.2f ms long); it reaches its wait for the jobs at %.2f; the queue wait ends after the jobs in %d of %d loops' % (avg('w65'), avg('w65len'), avg('w8start'), sum(r['late'] for r in rows), len(rows)))
print('  from the shadow job\'s end to the main thread going on: %.3f ms' % avg('wake'))
# the queue thread: between flips, time in each state
state = {'wait for job': 'job', 'wait label': 'label', 'idle': 'idle'}; ends = {'job done': 'job', 'label held': 'label', 'commands': 'idle'}
tot = {'job': 0.0, 'label': 0.0, 'idle': 0.0}; open_ = {}
for t, w, x, y in ev:
    if t < fl[0] or t > fl[-1]: continue
    if w in state and state[w] not in open_: open_[state[w]] = t
    elif w in ends and ends[w] in open_: tot[ends[w]] += t - open_.pop(ends[w])
n = len(fl) - 1; span = (fl[-1] - fl[0]) / n; waits = sum(tot.values()) / n
print('queue thread per frame: waits for a job %.2f ms, for a label %.2f, idle %.2f; translating %.2f of %.2f ms' % (tot['job'] / n, tot['label'] / n, tot['idle'] / n, span - waits, span))
# when the GPU's answers arrive: the user signal after the flip, and the flip after the user signal
us = [t for t, w, x, y in ev if w == 'user signal']; d1 = []; d2 = []
for u in us:
    p = max((f for f in fl if f <= u), default=None); q = min((f for f in fl if f > u), default=None)
    if p is not None and q is not None: d1.append(u - p); d2.append(q - u)
if d1: print('user signal (the GPU has drawn the first part) %.2f ms after the flip (median %.2f, %.2f..%.2f); the flip %.2f ms after it (median %.2f)' % (sum(d1) / len(d1), st.median(d1), min(d1), max(d1), sum(d2) / len(d2), st.median(d2)))
# main thread's waits, per frame
by = {}
for q in mw:
    if q[2] and fl[0] <= q[0] <= fl[-1]: by.setdefault(q[1], []).append(q[2] - q[0])
print('main thread waits per frame: ' + ', '.join('%X %.2f ms' % (k, sum(v) / n) for k, v in sorted(by.items(), key=lambda kv: -sum(kv[1])) if sum(v) / n >= 0.02))
