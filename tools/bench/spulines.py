# spulines.py SAMPLES [TOP] [PROGRAM]: where a replayed SPU job (tools/spujob/replay --sample FILE) spends its time, by the generated line, that is by SPU instruction: by kind of instruction,
# by function, and the hottest lines
import sys, subprocess, json, collections, re, os
L = open(sys.argv[1]).read().split('\n'); top = int(sys.argv[2]) if len(sys.argv) > 2 else 40; only = sys.argv[3] if len(sys.argv) > 3 else ''
base = 0; path = ''; rips = collections.Counter()
for l in L:
    p = l.split(None, 3)
    if not p: continue
    if p[0] == 'module': base = int(p[1], 16); path = p[3].strip()
    elif p[0] == '1': rips[int(p[1], 16) - base] += 1
ks = sorted(k for k in rips if 0 <= k < 1 << 30)
out = subprocess.run(['llvm-symbolizer', '--obj=' + path, '--relative-address', '-C', '--output-style=JSON'], input=''.join('0x%x\n' % k for k in ks), capture_output=True, text=True).stdout.strip().split('\n')
files = {}; kind = collections.Counter(); fn = collections.Counter(); line = collections.Counter(); total = 0; text = {}; inl = collections.Counter()
for k, o in zip(ks, out):
    n = rips[k]; total += n
    try: sy = json.loads(o)['Symbol']
    except Exception: continue
    g = next((x for x in sy if re.search(r'(wws|elf|policy)\d+_\d+\.cpp$', x.get('FileName') or '')), None); outer = sy[-1]['FunctionName'].split('(')[0]
    if not g: fn[outer] += n; kind['(' + outer.split('::')[-1] + ')'] += n; continue
    f = g['FileName']; files.setdefault(f, open(f, encoding='utf-8').read().split('\n')); t = files[f][g['Line'] - 1].strip(); fn[outer] += n
    m = re.search(r'// ([0-9a-f]{5}) (\w+)', t); op = m[2] if m else ('E entry' if t.startswith('E_') else 'store ' if 'c.r[' in t and re.match(r'c\.r\[', t) else 'load ' if '= c.r[' in t else 'call' if 'spu_call' in t else 'other'); kind[op] += n
    key = (os.path.basename(f), g['Line']); line[key] += n; text[key] = t
print('%d samples in %s' % (total, os.path.basename(path)))
print('-- by instruction: ' + ', '.join('%s %.1f' % (k, 100 * v / total) for k, v in kind.most_common(60)))
print('-- by function'); [print('  %5.1f%%  %s' % (100 * v / total, k)) for k, v in fn.most_common(24)]
print('-- lines'); [print('  %5.2f%%  %s:%d  %s' % (100 * v / total, k[0], k[1], text[k][:150])) for k, v in line.most_common(top)]
