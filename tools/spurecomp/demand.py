"""How much of a register is needed: all of it, only its first word, or nothing (docs/SPU.md, "Scalars").

regflow.py finds the registers whose values may still be read. Here the same question is asked twice: L, the registers of which at least the first word may still be read, and V, those of which more may
be read. An instruction asks for its operands only as far as its result is needed: the sum of two addresses for a load needs two first words. The answers go through whole programs, over calls and
returns, so that a number which passes three functions is stored in the context as a number, and the 16-byte form of it is never computed.

Everything taken for granted there holds here too (the head of regflow.py), and more of the calling convention where a call goes through a pointer. Such a call can end in this program: then what
the callee reads, and what its caller reads afterwards, is known, for all procedures whose address is taken and all such calls together. Or it leaves the program, to the job manager: it gets its
arguments in $3..$12 at most and gives its result in $3..$10 at most (its own functions that jobs call read $3..$5), and a register of $2..$79 that is not a result holds nothing of the caller's
afterwards. regflow.py alone takes $2..$31 for both, and as every such call seemed to read them all, so did everything on the way to it: 24 registers were stored at every return of PB.Geometry."""
import collections, re
from spu_isa import *
import scalar
from regflow import ALL, ARGS, SAVED, RESULT, CLOBBERED, follow

mask = lambda rs: sum(1 << r for r in set(rs))
PARGS = mask(range(13)); PRESULT = mask([0, 1, *range(3, 11)]) | SAVED  # what an unknown callee and an unknown caller read
WORD = {'cbd': 'a', 'chd': 'a', 'cwd': 'a', 'cdd': 'a', 'cbx': 'ab', 'chx': 'ab', 'cwx': 'ab', 'cdx': 'ab', 'rotqby': 'b', 'rotqbybi': 'b', 'rotqmby': 'b', 'rotqmbybi': 'b', 'shlqby': 'b',
        'shlqbybi': 'b', 'rotqbi': 'b', 'rotqmbi': 'b', 'shlqbi': 'b', 'lqd': 'a', 'lqx': 'ab', 'stqd': 'a', 'stqx': 'ab'} # operands of which the 16-byte form reads the first word only
SIDE = STORES | COND_BR | IND_COND | {'bi', 'iret', 'wrch', 'mtspr', 'heq', 'heqi', 'hgt', 'hgti', 'hlgt', 'hlgti', 'fscrwr', 'bisl', 'bisled'}
def tokens(text):
    l = v = 0
    for k, r in re.findall(r"\b([rs])(\d+)\b", text):
        if k == 's': l |= 1 << int(r)
        else: v |= 1 << int(r)
    return l | v, v

class Demand:
    def __init__(d, g, plans):
        """plans: block -> scalar.Plan"""
        d.g, d.F, d.B = g, g.flow, g.blocks; d.plans = plans; d.dropped = set(); F = d.F
        d.eff = {b: [d.effect(i, plans[b]) for i in g.insns(b)] for b in d.B}
        d.solve()

    def effect(d, i, plan):
        """(register defined or 0, needed always (L, V), needed when all of the result is (L, V), when only its first word is (L, V), pc)"""
        g = d.g; n = i.name; w = mask(getattr(i, 'r' + x) for x in WORD.get(n, '')); u = mask(uses(i)); al = av = 0
        for x in plan.before.get(i.pc, ()): l, v = tokens(x.split(' = ', 1)[1]); al |= l; av |= v
        if n in STORES:
            if i.pc in plan.store: l, v = tokens(plan.store[i.pc]); return 0, (al | l, av | v), (0, 0), (0, 0), i.pc
            return 0, (al | u, av | 1 << i.rt), (0, 0), (0, 0), i.pc
        if n in SIDE:
            wide = mask([i.ra]) if n in ('fscrwr',) else mask([i.rt]) if n == 'mtspr' else 0
            return mask(defs(i)), (al | u, av | wide), (0, 0), (0, 0), i.pc
        if not defs(i): return 0, (al, av), (0, 0), (0, 0), i.pc
        full = (u, u & ~w | (w & mask(getattr(i, 'r' + x) for x in 'abc' if x not in WORD.get(n, '') and 1 << getattr(i, 'r' + x) & u)))
        if n in ('rotqby', 'rotqbybi', 'rotqmby', 'rotqmbybi', 'shlqby', 'shlqbybi', 'rotqbi', 'rotqmbi', 'shlqbi'): full = (u, 1 << i.ra)
        elif n in scalar.KIND or n in scalar.LOADS: full = (u, 0)
        was, g.sc = g.sc, plan; x = g.companion(i); g.sc = was
        return 1 << i.rt, (al, av), full, (tokens(x) if x else full), i.pc

    def back(d, b, L, V):
        for r, always, full, word, pc in reversed(d.eff[b]):
            if r:
                if V & r: a = full
                elif L & r: a = word
                else: a = (0, 0)
                L &= ~r; V &= ~r; L |= a[0]; V |= a[1]
            L |= always[0]; V |= always[1]
        return L | V, V

    def flow(d, blocks, at_return, USE, passed=lambda b: 0, start=None):
        B, F = d.B, d.F; live = {b: (0, 0) for b in blocks} if start is None else start; pred = collections.defaultdict(list)
        for b in blocks:
            for x in list(B[b][2]) + ([B[b][3]] if B[b][3] is not None else []): pred[x].append(b)
        work = sorted(blocks); queued = set(work); A = (ALL, ALL)
        while work:
            b = work.pop(); queued.discard(b); ins, kind, s, cont = B[b]; l = v = 0
            for x in s: y = live.get(x, A); l |= y[0]; v |= y[1]
            if kind == 'bad': l = v = ALL
            elif F.returns(b): y = at_return(b); l |= y[0]; v |= y[1]
            elif kind in ('stop', 'call'):
                a = (0, 0) if b in F.noreturn else live.get(cont, A)
                if kind == 'stop': l |= PARGS | a[0]; v |= PARGS | a[1]  # (in a job it ends the game with a report; a task's exit code and message are in $3)
                elif F.known(b) is None: l, v = (d.pointer[0] | a[0] & SAVED, d.pointer[1] | a[1] & SAVED) if F.callee[b] is None else A
                else: t = F.known(b); k = ~F.KILL[t]; l |= USE[t][0] | a[0] & k; v |= USE[t][1] | a[1] & k
            n = d.back(b, l | v, v); p = passed(b); n = (n[0] | p, n[1] | p)
            if n != live[b]:
                live[b] = n
                for q in pred[b]:
                    if q not in queued: queued.add(q); work.append(q)
        return live

    def solve(d):
        """USE: what a procedure needs of its caller; live: what may still be read, in the whole program; after: what callers need after a procedure. All of them only grow."""
        F, B = d.F, d.B; normal = [p for p in F.procs if F.normal[p]]
        d.saves(True)
        after = {p: (ALL, ALL) if not F.normal[p] else (PRESULT, PRESULT) if p in F.outside else (0, 0) for p in F.procs}
        d.pointer = (PARGS, PARGS); outside = [p for p in F.procs if p in F.outside and F.normal[p]] # what a call through a pointer reads
        pointed = [b for b, t in F.callee.items() if t is None and b not in F.noreturn]
        USE = {p: (0, 0) if F.normal[p] else (ALL, ALL) for p in F.procs}; callers = collections.defaultdict(set); lives = {p: None for p in normal}
        sites = [(b, t, B[b][3]) for b, t in F.callee.items() if t is not None and b not in F.noreturn]
        for b, t in F.callee.items():
            if t is not None: callers[t].update(p for p in F.inside[b] if F.normal[p])
        todo = set(normal); live = None
        while True:
            while todo:
                p = todo.pop(); m = F.MOD[p]; o = (after[p][0] & m, after[p][1] & m)
                lives[p] = d.flow(F.body[p], lambda b: o, USE, start=lives[p]); u = lives[p][p]
                if u != USE[p]:
                    USE[p] = u; todo |= callers[p]
                    if p in F.outside and (u[0] & ~d.pointer[0] or u[1] & ~d.pointer[1]): d.pointer = (d.pointer[0] | u[0], d.pointer[1] | u[1]); todo |= {q for b in pointed for q in F.inside[b] if F.normal[q]}
            at = {}
            for b in B:
                if F.returns(b):
                    l = v = 0 if F.inside[b] else ALL
                    for p in F.inside[b]: l |= after[p][0]; v |= after[p][1]
                    at[b] = (l, v)
            passes = {p: 0 for p in F.procs}
            for p in F.procs:
                for b in F.body[p]:
                    if F.returns(b): passes[p] |= at[b][0]
            through = {}
            for b in B:
                if F.saved[b]:
                    o = 0
                    for p in F.inside[b]: o |= passes[p]
                    through[b] = F.saved[b] & o
            live = d.flow(B, lambda b: at[b], USE, lambda b: through.get(b, 0), live); again = False
            for b, t, cont in sites:
                y = live.get(cont, (ALL, ALL)); n = (after[t][0] | y[0], after[t][1] | y[1])
                if n != after[t]:
                    if F.normal[t] and (n[0] & ~after[t][0] | n[1] & ~after[t][1]) & F.MOD[t]: todo.add(t)
                    after[t] = n; again = True
            l = v = 0
            for b in pointed: y = live.get(B[b][3], (ALL, ALL)); l |= y[0] & CLOBBERED; v |= y[1] & CLOBBERED
            for p in outside:
                n = (after[p][0] | l, after[p][1] | v)
                if n != after[p]:
                    if (n[0] & ~after[p][0] | n[1] & ~after[p][1]) & F.MOD[p]: todo.add(p)
                    after[p] = n; again = True
            if not again and not todo: break
        F.pointer = d.pointer
        F.USE = {p: USE[p][0] for p in F.procs}; F.USEV = {p: USE[p][1] for p in F.procs}
        F.live = {b: x[0] for b, x in live.items()}; F.liveV = {b: x[1] for b, x in live.items()}
        F.at_return = {b: x[0] for b, x in at.items()}; F.at_returnV = {b: x[1] for b, x in at.items()}
        d.saves(False)

    def saves(d, off):
        """Stores that only save a register for the caller ask for nothing while the program is solved (regflow.py, saves); in the code they are there until drop() has found that nobody needs them."""
        F = d.F
        for b, l in d.eff.items():
            for k, e in enumerate(l):
                if F.saves.get(e[4]): i = d.g.an.insn[e[4]]; w = mask(getattr(i, 'r' + x) for x in WORD[i.name]); l[k] = (0, (w, 0) if off else (w | 1 << i.rt, 1 << i.rt), (0, 0), (0, 0), e[4])

    # ---- saves that nobody needs
    def pairs(d):
        """(store that saves a register, {loads that bring it back}) for every procedure that saves it."""
        F = d.F; out = collections.defaultdict(set); d.inproc = collections.defaultdict(set)
        for p in F.procs:
            st, ld = {}, collections.defaultdict(set)
            def note(i, b, R, M):
                if i.name in ('stqd', 'stqx', 'lqd', 'lqx'):
                    a = R.get(i.ra); k = i.imm * 16 if i.name[-1] == 'd' else (R.get(i.rb) or (None, None))
                    if i.name[-1] == 'x': k = k[1] if k[0] == 'c' else None
                    slot = None if not a or k is None else a[1] + k & ~15 if a[0] == 's' else (a[2], a[1] + k & ~15) if a[0] == 'u' else None
                    if i.name[0] == 's' and F.saves.get(i.pc): st[i.pc] = slot
                    elif i.name[0] == 'l' and slot is not None: ld[slot].add((i.pc, i.rt))
            F.walk(p, note)
            for pc, slot in st.items(): d.inproc[pc].add(p); out[pc] |= ld[slot] if slot is not None else {(None, 0)}
        return out

    def drop(d, dead):
        """Stops storing what is only brought back into registers that nobody reads then. dead: loads whose registers are not read. True when something was dropped."""
        if not hasattr(d, 'pair'): d.pair = d.pairs()
        new = {pc for pc, l in d.pair.items() if pc not in d.dropped and all(q in dead for q, r in l)}
        d.dropped |= new
        if new:
            for b, l in d.eff.items():
                for k, e in enumerate(l):
                    if e[4] in new: l[k] = (0, (0, 0), (0, 0), (0, 0), e[4])
        return bool(new)
