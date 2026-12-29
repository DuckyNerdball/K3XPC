# tracefn.py EXE TRACE FUNCTION [MAX]: the generated lines of one function in the order of the machine code, each with its instructions and how often they ran (tools/spujob/replay --trace)
import sys, subprocess, re, json, os
import numpy as np
exe, tr, want = sys.argv[1], np.fromfile(sys.argv[2], dtype=np.uint32), sys.argv[3]; most = int(sys.argv[4]) if len(sys.argv) > 4 else 200
a, c = np.unique(tr, return_counts=True); count = dict(zip(a.tolist(), c.tolist())); ks = sorted(count)
sy = subprocess.run(['llvm-symbolizer', '--obj=' + exe, '--relative-address', '-C', '--output-style=JSON'], input=''.join('0x%x\n' % k for k in ks), capture_output=True, text=True).stdout.strip().split('\n')
sel = []; files = {}
for k, o in zip(ks, sy):
    try: s = json.loads(o)['Symbol']
    except Exception: continue
    if s[-1]['FunctionName'].split('(')[0].split('::')[-1] != want: continue
    g = next((x for x in s if re.search(r'(wws|elf|policy)\d+_\d+\.cpp$', x.get('FileName') or '')), None); sel.append((k, g))
lo, hi = sel[0][0], sel[-1][0]; out = subprocess.run(['llvm-objdump', '-d', '--no-show-raw-insn', '--no-leading-headers', '--x86-asm-syntax=intel', '--start-address=0x%x' % (0x140000000 + lo), '--stop-address=0x%x' % (0x140000000 + hi + 16), exe], capture_output=True, text=True).stdout
mn = {int(m[1], 16) - 0x140000000: m[2].strip() for m in re.finditer(r'^\s*([0-9a-f]+):\s+(.*)$', out, re.M)}
last = None; n = 0; total = sum(count[k] for k, _ in sel); print('%d instructions executed in %s' % (total, want))
for k, g in sel:
    if n >= most: break
    if g and (g['FileName'], g['Line']) != last:
        last = (g['FileName'], g['Line']); f = files.setdefault(g['FileName'], open(g['FileName'], encoding='utf-8').read().split('\n')); print('%s:%d  %s' % (os.path.basename(g['FileName']), g['Line'], f[g['Line'] - 1].strip()[:170]))
    print('      %6d  %s' % (count[k], mn.get(k, '?'))); n += 1
