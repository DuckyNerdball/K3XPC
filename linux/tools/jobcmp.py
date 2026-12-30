"""jobcmp.py ROUNDS SECONDS A.so B.so[+NAME=VALUE] ..: (on the Deck, beside jobrun and jobs/) the captured SPU jobs with several game modules by turns: cycles and instructions against the first module's, weighted by what each program takes of a frame of the
heavy view of Evacuation Orders; and whether they compute the same."""
import glob, subprocess, sys, os
W = dict(elf15=5.83, elf16=3.85, elf19=.5, elf20=1.03, elf21=.83, wws04=5.32, wws05=3.68, wws06=.75, wws07=5.26, wws14=.55, wws15=1.76, wws17=.88, wws18=3.04, wws20=.95, wws22=.53, wws45=.87, wws46=1.24, wws53=1.27, wws55=5.24, wws56=2.43)
rounds, secs, M = int(sys.argv[1]), sys.argv[2], sys.argv[3:]; J = sorted(f for f in glob.glob('jobs/*.job') if os.path.basename(f).split('_')[0] in W); C = {m: {} for m in M}; H = {}
subprocess.run(['./jobrun', './' + M[0].split('+')[0], '4', '7'] + J, capture_output=True) # until the processor has its lasting clock
for r in range(rounds):
    for m in M if r % 2 == 0 else M[::-1]:
        e = dict(os.environ); f = m.split('+')[0]; e.update(x.split('=') for x in m.split('+')[1:]); o = subprocess.run(['./jobrun', './' + f, secs, os.environ.get('T', '7')] + J, capture_output=True, text=True, env=e).stdout
        for l in o.split('\n'):
            w = l.split()
            if len(w) != 6 or w[0] not in W: 
                if l and l[0] != '#': print(m, l)
                continue
            C[m].setdefault(w[0], []).append((float(w[1]), float(w[2]), float(w[3])))
            if H.setdefault(w[0], w[5]) != w[5]: print(m, w[0], 'computes something else')
med = lambda v: sorted(v)[len(v) // 2]; S = sum(W.values()); base = C[M[0]]
print('%-22s cycles  instr   us     spread' % '')
for m in M:
    x = [sum(W[p] * med([v[i] for v in C[m][p]]) / med([v[i] for v in base[p]]) for p in W) / S for i in range(3)]; sp = [sum(W[p] * C[m][p][r][0] / med([v[0] for v in base[p]]) for p in W) / S for r in range(rounds)]
    print('%-22s %.4f  %.4f  %.4f  %.4f..%.4f' % (m, *x, min(sp), max(sp)))
if os.environ.get('EACH'):
    for p in W: print('%-6s' % p, ' '.join('%s %.3f' % (m[:-3], med([v[0] for v in C[m][p]]) / med([v[0] for v in base[p]])) for m in M[1:]))
