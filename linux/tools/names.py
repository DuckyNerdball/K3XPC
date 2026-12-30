"""names.py IN.txt OUT.txt MODULE.nm: the counts of the game code (llvm-profdata merge -text of tools/pgo/game_k3.profdata, made on Windows) with the names the same functions have on Linux.
MODULE.nm: llvm-nm of a game module built on Linux. Told at the end: what found no name (left out)."""
import re, sys, collections
have = collections.defaultdict(list)
for l in open(sys.argv[3], errors='replace'):
    n = l.rstrip('\n').split(' ')[-1]; m = re.match(r'_ZN2kz(?:\d+)(\w+?)ER?', n)
    have[n] = [n]
def itanium(n): # the shapes the generated code has
    m = re.match(r'\?(\w+)@(\w+)@kz@@Y\w*VIAEAUSpuContext@2@PEAEI@Z$', n) or re.match(r'\?(\w+)@(\w+)@kz@@Y\wIAEAUSpuContext@2@PEAEI@Z$', n)
    if m: return '_ZN2kz%d%s%d%sERNS_10SpuContextEPhj' % (len(m[2]), m[2], len(m[1]), m[1])
    m = re.match(r'\?(\w+)@@YAXAEIAUPPUContext@@PEAE@Z$', n)
    if m: return '_Z%d%sR10PPUContextPh' % (len(m[1]), m[1])
    m = re.match(r'\?(\w+)@spu@kz@@Y\wT?A?\w*', n); return {'ext_fma': '_ZN2kz3spu7ext_fmaEDv2_xS1_S1_'}.get(m[1]) if m else None
out, lost, kept, keep = [], collections.Counter(), 0, True; blocks = open(sys.argv[1], encoding='utf-8', errors='replace').read().split('\n\n')
for b in blocks:
    L = b.split('\n'); i = next((k for k, x in enumerate(L) if x and not x.startswith((':', '#'))), None)
    if i is None: out.append(b); continue
    name = L[i]; file = ''
    if ';' in name: file, name = name.rsplit(';', 1); file += ';'
    n = itanium(name)
    if not n: lost[re.sub(r'[0-9A-F]{6,}|_[0-9a-f]{5}', '#', name)[:70]] += 1; continue
    L[i] = file + n; kept += 1
    for k in range(i + 1, len(L)):
        m = re.match(r'(\?\S+):(\d+)$', L[k])
        if m: L[k] = (itanium(m[1]) or m[1]) + ':' + m[2]
    out.append('\n'.join(L))
open(sys.argv[2], 'w', encoding='utf-8', newline='\n').write('\n\n'.join(out)); real = sum(1 for b in out for l in b.split('\n')[:3] if l in have); print('%d functions renamed, %d of them in the module; without a name: %s' % (kept, real, lost.most_common(8)))
