# tstacks.py FILE [TOP] [FUNCTION ..]: where one thread spends its time (KZ_THREAD_STACKS): by the function it is in, by every function on the stack (with all it calls),
# and for each FUNCTION named (a part of the name is enough; default: the copying and comparing ones) who called it.
import sys, subprocess, collections, json, os, bisect
L = open(sys.argv[1], errors='replace').read().split('\n'); top = int(sys.argv[2]) if len(sys.argv) > 2 and sys.argv[2].isdigit() else 30
asked = [a for a in sys.argv[2:] if not a.isdigit()] or ['memmove', 'memcpy', 'memcmp', 'memset', 'hash_bytes', 'ntdll', 'nvoglv64']
mods = []; S = []
for l in L[1:]:
    p = l.split()
    if not p: continue
    if p[0] == 'module': mods.append((int(p[1], 16), int(p[2], 16), l.split(None, 3)[3].strip()))
    else: S.append([int(x, 16) for x in p])
mods.sort(); starts = [m[0] for m in mods]
def module(rip):
    i = bisect.bisect_right(starts, rip) - 1
    return mods[i] if i >= 0 and rip < mods[i][0] + mods[i][1] else None
ours = lambda m: m and os.path.basename(m[2]).lower() in ('kz2.exe', 'k2xpc.exe', 'k2xpc_game.dll')
want = collections.defaultdict(set)
for s in S:
    for k, rip in enumerate(s):
        m = module(rip)
        if ours(m): want[m[2]].add(rip - m[0] - (1 if k else 0)) # a return address belongs to the call before it
sym = {}
for mpath, rvas in want.items():
    rvas = sorted(rvas); inp = ''.join('0x%x\n' % r for r in rvas)
    out = subprocess.run(['llvm-symbolizer', '--obj=' + mpath, '--relative-address', '-C', '--output-style=JSON'], input=inp, capture_output=True, text=True).stdout
    for r, line in zip(rvas, out.strip().split('\n')):
        try: j = json.loads(line)['Symbol']; sym[(mpath, r)] = [(x['FunctionName'] or '?').split('(')[0][-70:] for x in j] # innermost first: inlined functions, then the real one
        except Exception: sym[(mpath, r)] = ['?']
def names(rip, k):
    m = module(rip)
    if not m: return ['?']
    if not ours(m): return ['[' + os.path.basename(m[2]) + ']']
    return sym.get((m[2], rip - m[0] - (1 if k else 0)), ['?'])
n = len(S); self_ = collections.Counter(); incl = collections.Counter(); callers = collections.defaultdict(collections.Counter)
for s in S:
    chain = []
    for k, rip in enumerate(s): chain += names(rip, k)
    # Windows' and the driver's own frames under one of ours count as that module
    self_[chain[0]] += 1
    for f in set(chain): incl[f] += 1
    for a in asked:
        if a.lower() in chain[0].lower():
            rest = [f for f in chain[1:] if f != chain[0] and not f.startswith('[')][:3]; callers[a][' <- '.join(rest)] += 1
print('%d samples (%s)' % (n, L[0]))
print('-- in'); [print('  %5.1f%%  %s' % (100 * v / n, f)) for f, v in self_.most_common(top)]
print('-- with all it calls'); [print('  %5.1f%%  %s' % (100 * v / n, f)) for f, v in incl.most_common(top)]
for a in asked:
    if callers[a]:
        print('-- %s, called by' % a); [print('  %5.1f%%  %s' % (100 * v / n, f)) for f, v in callers[a].most_common(12)]
