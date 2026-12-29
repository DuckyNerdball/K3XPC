# trace.py EXE TRACE [TOP]: what a replayed SPU job executes (tools/spujob/replay --trace): host instructions by mnemonic, by function (and per call), by what the generated line is for, and
# the SPU instructions behind them
import sys, subprocess, re, collections, json, os
import numpy as np
exe, tr = sys.argv[1], np.fromfile(sys.argv[2], dtype=np.uint32); top = int(sys.argv[3]) if len(sys.argv) > 3 else 30
addr, cnt = np.unique(tr, return_counts=True); count = dict(zip(addr.tolist(), cnt.tolist())); total = len(tr)
base = 0x140000000
# disassembly of the ranges that ran
out = subprocess.run(['llvm-objdump', '-d', '--no-show-raw-insn', '--no-leading-headers', '--start-address=0x%x' % (base + min(count)), '--stop-address=0x%x' % (base + max(count) + 16), exe], capture_output=True, text=True).stdout
mn = {}
for l in out.split('\n'):
    m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', l)
    if m: mn[int(m[1], 16) - base] = (m[2], m[3])
def cls(a):
    op, arg = mn.get(a, ('?', ''))
    mem = '(' in arg; store = mem and arg.rstrip().endswith(')') and op not in ('cmpl', 'cmpq', 'testb', 'leal', 'leaq', 'testl', 'cmpb')
    if op.startswith('lea'): return 'lea'
    if op.startswith('j') or op in ('retq', 'callq'): return 'branch/call'
    if op.startswith('v'):
        if op in ('vmovdqa', 'vmovaps', 'vmovups', 'vmovdqu', 'vmovapd'): return ('16-byte store to ' if store else '16-byte load from ' if mem else 'vector register move') + (('stack' if '%rsp' in arg or '%rbp' in arg else 'other (context, local store, constants)') if mem else '')
        if 'pshufb' in op: return 'vpshufb'
        if op in ('vmovd', 'vmovq', 'vpextrd', 'vpextrq', 'vpinsrd', 'vpextrb', 'vpextrw'): return 'vector <-> number'
        return 'vector arithmetic'
    if op.startswith('mov') or op.startswith('push') or op.startswith('pop'): return 'number store' if store else 'number load' if mem else 'number move'
    return 'number arithmetic'
C = collections.Counter(); M = collections.Counter()
for a, n in count.items(): C[cls(a)] += n; M[mn.get(a, ('?', ''))[0]] += n
print('%.2f million instructions, %d different ones (%.0f KB of code)' % (total / 1e6, len(count), len(count) * 5.2 / 1024)); [print('  %5.1f %%  %s' % (100 * v / total, k)) for k, v in C.most_common(20)]
print('  by mnemonic: ' + ', '.join('%s %.1f' % (k, 100 * v / total) for k, v in M.most_common(34)))
ks = sorted(count); sy = subprocess.run(['llvm-symbolizer', '--obj=' + exe, '--relative-address', '-C', '--output-style=JSON'], input=''.join('0x%x\n' % k for k in ks), capture_output=True, text=True).stdout.strip().split('\n')
fn = collections.Counter(); entry = {}; kind = collections.Counter(); files = {}; spu = {}; line = collections.Counter(); txt = {}
for k, o in zip(ks, sy):
    n = count[k]
    try: s = json.loads(o)['Symbol']
    except Exception: continue
    f = s[-1]['FunctionName'].split('(')[0].split('::')[-1]; fn[f] += n; entry.setdefault(f, n) if False else None
    if s[-1].get('StartAddress') and int(s[-1]['StartAddress'], 16) == k + 0: entry[f] = n
    g = next((x for x in s if re.search(r'(wws|elf|policy)\d+_\d+\.cpp$', x.get('FileName') or '')), None)
    if not g: kind['runtime: ' + f] += n; continue
    p = g['FileName']; files.setdefault(p, open(p, encoding='utf-8').read().split('\n')); t = files[p][g['Line'] - 1].strip(); m = re.search(r'// ([0-9a-f]{5}) (\w+)', t)
    c = m[2] if m else 'entry: registers from the context' if t.startswith('E_') else 'call: registers to/from the context' if 'spu_call' in t or ('c.r[' in t and 'pref(' in t) or re.match(r'\} ?r\d+ = c\.r', t) or t.startswith('}') else 'return: registers to the context' if '0x3fffc' in t else 'tail jump' if 'musttail' in t else 'branch' if t.startswith('if') or t.startswith('goto') else 'prologue/epilogue' if t.startswith('uint32_t f_') or t == '}' else 'other'
    kind[c] += n; key = (os.path.basename(p), g['Line']); line[key] += n; txt[key] = t
    if m: spu.setdefault((p, m[1]), []).append(n)
print('  guest instructions executed: about %.2f million' % (sum(max(v) for v in spu.values()) / 1e6))
print('-- by what the line is for: ' + ', '.join('%s %.1f' % (k, 100 * v / total) for k, v in kind.most_common(46)))
print('-- by function (share, runs)'); [print('  %5.1f %%  %s  x%s' % (100 * v / total, k, entry.get(k, '?'))) for k, v in fn.most_common(top)]
