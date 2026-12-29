# order.py PROFDATA OUT: the functions of the game module that ran (llvm-profdata show), as a list for the linker (/ORDER): those that run in every frame lie next to each other and not among the 50 MB of code that does not run.
import re, subprocess, sys, collections
cur = None; F = []
for l in subprocess.run(['llvm-profdata', 'show', '--all-functions', '--counts', sys.argv[1]], capture_output=True, text=True, errors='replace').stdout.split('\n'):
    m = re.match(r'  (\S+):$', l)
    if m: cur = m[1]; continue
    m = re.match(r'    Block counts: \[(.*)\]', l)
    if m and cur: v = [int(x) for x in m[1].split(',') if x.strip()]; F.append((cur, max(v) if v else 0)); cur = None
def group(n): # each job's program by itself, the engine's own code in three parts
    m = re.search(r'@gen_(\w+?)@kz@@', n); return m[1] if m else ''
G = collections.defaultdict(list)
for n, c in F:
    if c: G[group(n)].append((n, c))
out = []
for g in sorted(G, key=lambda g: (g != '', g)):
    v = G[g]
    if g: out += [n for n, c in sorted(v, key=lambda f: -f[1])]
    else: # often, sometimes, rarely; within a part by address, as the engine's own linker had them: what belongs together is near
        for lo, hi in ((3000, 1 << 62), (200, 3000), (1, 200)): out += [n for n, c in sorted(v, key=lambda f: f[0]) if lo <= c < hi]
open(sys.argv[2], 'w', newline='\n').write('\n'.join(out) + '\n'); print(len(out), 'functions,', {g or 'engine': len(v) for g, v in list(G.items())[:6]})
