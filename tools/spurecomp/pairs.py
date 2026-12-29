"""Loops that are computed two rounds at once (docs/SPU.md, "Two at once").

The games' vertex loops were scheduled for the SPU: one round of the loop holds pieces of several vertices, and the same word is spread over a register again and again because
the registers were there. A host with 256-bit registers can do two vertices with one instruction, but only of the calculation as it was before that schedule. This finds it again:

 1. The function is run with symbols for what comes in, for ROUNDS rounds of its loop. Every register then holds a term: operations on loads from addresses such as $5 + 16 k.
 2. If the registers at the top of round j+1 are those of round j with each address moved on by a fixed step, then so are those of every later round (the body does the same to
    both), and a round's stores are one term with addresses that move by those steps. The first rounds, which the code before the loop has begun, are compared one by one.
 3. That term is written out once, each operation once, with two rounds in the two halves of a 256-bit register.

The result is a function that does the whole loop and says so, or does nothing (false): when the ranges it reads and writes overlap or leave local store, or a number is outside the range in
which the host computes as the SPU does. Then the ordinary translation runs: it writes the same places again, from inputs that have not changed.
"""
from spu_isa import *
from floatrun import Plan, selected, bound, FAST

ROUNDS = 12
M32 = 0xffffffff
ID = tuple(range(16))
SKIP = {'nop', 'lnop', 'hbr', 'hbra', 'hbrr'}
MOVES = {'shlqbyi', 'rotqbyi', 'rotqmbyi'}


def before(x, y):
    """repr(x) < repr(y), for values made of tuples, without writing the texts: the values share their parts, and written out one of them can have millions of characters. Both texts are made
    from the left, a tuple at a time, until they differ; a part that stands at the same place in both and is the same object is passed over."""
    X, Y = [x], [y]                                                    # what is still to come, the next last: a value, or in a list the text of one
    while X and Y:
        a, b = X.pop(), Y.pop()
        if a is b: continue
        for v, S in ((a, X), (b, Y)):
            if type(v) is tuple:
                S.append([')'] if len(v) != 1 else [',)'])
                for k in range(len(v) - 1, -1, -1): S.append(v[k]); S.append([', ' if k else '('])
                if not v: S.append(['('])
            else: S.append(v if type(v) is list else [repr(v)])
        a, b = X.pop()[0], Y.pop()[0]; n = min(len(a), len(b))
        if a[:n] != b[:n]: return a < b
        if len(a) > n: X.append([a[n:]])
        if len(b) > n: Y.append([b[n:]])
    return bool(Y)

class No(Exception): pass


def sx(v, n): return v - (1 << n) if v >> (n - 1) & 1 else v


class Terms:
    """Terms, each kept once. A term is a tuple: ('in', reg) | ('k', words) | ('ld', address) | ('ldu', address) | (operation, terms..., immediate).
    An address (or any first word) is a sum: (constant, ((atom, factor), ...)), atoms ('in', reg) or ('w', term, word)."""
    def __init__(t, gen): t.g = gen; t.memo = {}; t.lins = {}; t.flats = {}
    def mk(t, *x): return t.memo.setdefault(x, x)
    def k(t, *w): return t.mk('k', tuple(x & M32 for x in w))

    # sums
    def add(t, a, b, f=1):
        d = dict(a[1])
        for x, c in b[1]:
            c = (d.get(x, 0) + f * c) & M32
            if c: d[x] = c
            else: d.pop(x, None)
        return ((a[0] + f * b[0]) & M32, tuple(sorted(d.items(), key=repr)))
    def lin(t, n, q=0):
        """Word q of a term as a sum."""
        key = (n, q); r = t.lins.get(key)
        if r is None: r = t.lins[key] = t.lin1(n, q)
        return r
    def lin1(t, n, q):
        o = n[0]
        if o == 'k': return (n[1][q], ())
        if o == 'in': return (0, ((('in', n[1]) if q == 0 else ('w', n, q), 1),))
        if o == 'a': return t.add(t.lin(n[1], q), t.lin(n[2], q))
        if o == 'sf': return t.add(t.lin(n[2], q), t.lin(n[1], q), -1)
        if o == 'ai': return t.add(t.lin(n[1], q), (sx(n[2] & 0x3ff, 10) & M32, ()))
        if o == 'sfi': return t.add((sx(n[2] & 0x3ff, 10) & M32, ()), t.lin(n[1], q), -1)
        if o == 'shli' and n[2] & 63 < 32: z = (0, ()); a = t.lin(n[1], q); return t.add(z, a, 1 << (n[2] & 63))
        if o == 'sh':
            s = n[3][4 * q:4 * q + 4]
            if s[0] < 32 and not s[0] & 3 and all(x == s[0] + i for i, x in enumerate(s)): return t.lin(n[1 + (s[0] >> 4)], (s[0] & 15) >> 2)
            if all(x == 128 for x in s): return (0, ())
        return (0, ((('w', n, q), 1),))

    # operations
    def shuffle(t, a, b, m):
        """m: 16 numbers, 0..15 a byte of a, 16..31 of b, 128 zero, 255 and 0x80|256 (=384) the other two constants."""
        if a == b: m = tuple(x & 15 if x < 32 else x for x in m)
        if not any(16 <= x < 32 for x in m): b = a
        elif not any(x < 16 for x in m): a = b; m = tuple(x & 15 if x < 32 else x for x in m)
        if a is b and m == ID: return a
        if a[0] == 'k' and b[0] == 'k':
            s = b''.join(w.to_bytes(4, 'big') for w in a[1] + b[1]); r = bytes(s[x] if x < 32 else {128: 0, 255: 255, 384: 128}[x] for x in m)
            return t.k(*(int.from_bytes(r[i:i + 4], 'big') for i in range(0, 16, 4)))
        # a shuffle of a shuffle
        for w, s in ((0, a), (1, b)):
            if s[0] == 'sh' and s[1] is s[2] and (a is b):
                return t.shuffle(s[1], s[1], tuple(s[3][x] if x < 32 else x for x in m))
        return t.mk('sh', a, b, tuple(m))
    def op(t, i, get):
        n = i.name
        if n in ('il', 'ilh', 'ilhu', 'ila', 'fsmbi'):
            if n == 'fsmbi': b = bytes(255 if i.imm >> (15 - k) & 1 else 0 for k in range(16)); return t.k(*(int.from_bytes(b[q:q + 4], 'big') for q in range(0, 16, 4)))
            v = sx(i.imm, 16) if n == 'il' else i.imm << 16 | i.imm if n == 'ilh' else i.imm << 16 if n == 'ilhu' else i.imm; return t.k(*(v,) * 4)
        if n[:2] == 'lq':
            c = t.g.constant(i.pc)
            if c: return t.k(*c)
            if n == 'lqd': A = t.add(t.lin(get(i.ra)), (i.imm * 16 & M32, ()))
            elif n == 'lqx': A = t.add(t.lin(get(i.ra)), t.lin(get(i.rb)))
            elif t.g.p.pic and n == 'lqr': raise No('load relative to the program')
            else: A = (absaddr(i) if n == 'lqa' else pcrel(i), ())
            return t.mk('ld', A)
        a = get(i.ra)
        if n == 'iohl':
            a = get(i.rt)
            if a[0] == 'k': return t.k(*(w | i.imm for w in a[1]))
            return t.mk('iohl', a, i.imm)
        if n in ('ori', 'ai', 'rotqbii', 'shlqbii', 'roti', 'shli', 'rotmi', 'rotmai', 'rotqmbii') and not i.imm: return a
        if n in MOVES:
            s = i.imm & 31 if n != 'rotqmbyi' else -i.imm & 31
            m = tuple((k + s) & 15 for k in range(16)) if n == 'rotqbyi' else tuple(k + s if k + s < 16 else 128 for k in range(16)) if n == 'shlqbyi' else tuple(k - s if k >= s else 128 for k in range(16))
            return t.shuffle(a, a, m)
        if n == 'shufb':
            c = get(i.rc)
            if c[0] != 'k': raise No('shuffle by a number that is not known')
            m = b''.join(w.to_bytes(4, 'big') for w in c[1]); return t.shuffle(a, get(i.rb), tuple(x & 31 if x < 128 else 128 if x < 192 else 255 if x < 224 else 384 for x in m))
        if n == 'fsm' and a[0] == 'k': return t.k(*(M32 if a[1][0] >> (3 - q) & 1 else 0 for q in range(4)))
        if n in ('cflts', 'cfltu', 'csflt', 'cuflt'): return t.mk(n, a, (173 if n[:3] == 'cfl' else 155) - i.imm)
        if n == 'ai' and a[0] == 'k': return t.k(*(w + sx(i.imm & 0x3ff, 10) for w in a[1]))
        if n == 'ai' and a[0] == 'ai': return t.mk('ai', a[1], (a[2] + sx(i.imm & 0x3ff, 10))) if -512 <= a[2] + sx(i.imm & 0x3ff, 10) < 512 else t.mk('ai', a, sx(i.imm & 0x3ff, 10))
        if i.form in ('ri7', 'ri8', 'ri10'): return t.mk(n, a, sx(i.imm & 0x3ff, 10) if i.form == 'ri10' else i.imm)
        if i.form == 'rr':
            if n in ('fsm', 'fsmh', 'fsmb', 'frest', 'frsqest', 'xsbh', 'xshw', 'gb', 'gbh', 'gbb', 'clz', 'cntb'): return t.mk(n, a)
            b = get(i.rb)
            if n == 'or':
                if a is b: return a
                u = t.unaligned(a, b) or t.unaligned(b, a)
                if u: return u
            if n in ('a', 'fa', 'fm', 'and', 'or', 'xor', 'ceq', 'mpy') and before(b, a): a, b = b, a
            return t.mk(n, a, b)
        if i.form == 'rrr':
            b, c = get(i.rb), get(i.rc)
            if n in ('fma', 'fnms', 'fms') and before(b, a): a, b = b, a
            return t.mk(n, a, b, c)
        raise No('instruction ' + n)
    def unaligned(t, a, b):
        """(16 bytes around A, turned left by A) | (the next 16, turned right by 16 - A): the 16 bytes at A."""
        if a[0] != 'shlqby' or b[0] != 'rotqmby' or a[1][0] != 'ld' or b[1][0] != 'ld': return None
        A = a[1][1]
        if t.add(b[1][1], A, -1) != (16, ()): return None
        def low(x, off):
            if off:
                if x[0] != 'ai' or x[2] != -16: return False
                x = x[1]
            return x[0] == 'andi' and x[2] == 15 and t.lin(x[1]) == A
        return t.mk('ldu', A) if low(a[2], 0) and low(b[2], 1) else None

    zero = ((0, ()),) * 4
    def flat(t, n):
        r = t.flats.get(n)
        if r is None: r = t.flats[n] = n[0] == 'in' or n[0] == 'ai' and t.flat(n[1]) or n[0] in ('a', 'sf') and all(x[0] == 'k' or t.flat(x) for x in n[1:])
        return r
    # the same term a round later
    def match(t, a, b, D):
        """Fills D: address -> step. False if b is not a with moved addresses."""
        key = (id(a), id(b))
        if key in t.seen: return True
        if (t.flat(a) and t.flat(b)): pass
        elif a[0] != b[0] or len(a) != len(b): return False
        if a[0] in ('ld', 'ldu'): return t.moved(a[1], b[1], D) and (t.seen.add(key) or True)
        if a is b and t.flat(a): return D.setdefault(a, t.zero) == t.zero
        if t.flat(a) and t.flat(b):                                    # a pointer or a number counted up
            step = tuple(t.add(t.lin(b, q), t.lin(a, q), -1) for q in range(4))
            return D.setdefault(a, step) == step and (t.seen.add(key) or True)
        if a[0] in ('in', 'k'): return a == b
        for x, y in zip(a[1:], b[1:]):
            if isinstance(x, tuple) and x and isinstance(x[0], str):
                if not isinstance(y, tuple) or not t.match(x, y, D): return False
            elif x != y: return False
        t.seen.add(key); return True
    def later(t, A, d, D2):
        """The address or number that A (step d) becomes a round later moves on by d again."""
        if isinstance(A[0], int): return any(x[0] == 'w' and x[1][0] != 'in' for x, _ in A[1]) and d == (0, ()) or D2.get(t.add(A, d)) == d
        want = [t.add(t.lin(A, q), d[q]) for q in range(4)]
        return any([t.lin(x, q) for q in range(4)] == want and e == d for x, e in D2.items() if not isinstance(x[0], int))
    def moved(t, A, B, D):
        """Two addresses: the atoms that are words of terms must correspond; the rest may differ by a step of registers and a constant."""
        wa = [(x, c) for x, c in A[1] if x[0] == 'w' and x[1][0] != 'in']; wb = [(x, c) for x, c in B[1] if x[0] == 'w' and x[1][0] != 'in']
        if len(wa) != len(wb) or len(wa) > 1: return False
        for (x, c), (y, d) in zip(wa, wb):
            if c != d or x[2] != y[2] or not t.match(x[1], y[1], D): return False
        rest = lambda S: (S[0], tuple(p for p in S[1] if not (p[0][0] == 'w' and p[0][1][0] != 'in')))
        step = t.add(rest(B), rest(A), -1)
        if D.setdefault(A, step) != step: return False
        return True


class Loop:
    """What a function's loop computes, or No."""
    def __init__(s, g, f):
        s.g, s.f = g, f; blocks = sorted(g.funcs[f]); B = g.blocks
        loops = [b for b in blocks if b in B[b][2]]
        if len(loops) != 1: raise No('loops: %d' % len(loops))
        L = loops[0]
        if any(len(B[b][2]) > 1 for b in blocks if b != L): raise No('branches')
        order = []; b = f
        while True:
            order.append(b)
            if b == L: b = [x for x in B[b][2] if x != L]; b = b[0] if b else None
            elif B[b][1] == 'bi': break
            elif len(B[b][2]) == 1: b = B[b][2][0]
            else: raise No('ends in ' + B[b][1])
            if b is None or b in order or b not in blocks: raise No('shape')
        if B[L][1] != 'cond' or order.count(L) != 1 or len(order) != len(blocks): raise No('shape')
        t = s.t = Terms(g); R = {}; s.stores = []; get = lambda r: R[r] if r in R else R.setdefault(r, t.mk('in', r)); s.after = {}
        last = B[L][0][-1]
        if last.name not in ('brnz',): raise No('loop ends with ' + last.name)
        def run(ins, out):
            for i in ins:
                if i.name in SKIP: continue
                if i.name in STORES:
                    if i.name not in ('stqd', 'stqx'): raise No('store ' + i.name)
                    A = t.add(t.lin(get(i.ra)), (i.imm * 16 & M32, ()) if i.name == 'stqd' else t.lin(get(i.rb))); out.append((A, get(i.rt))); continue
                if i.name in COND_BR or i.name in ('br', 'bi'): continue
                d = defs(i)
                if len(d) != 1 or i.name in CHANNEL: raise No('instruction ' + i.name)
                R[d[0]] = t.op(i, get)
        k = order.index(L); early = []
        for b in order[:k]: run(B[b][0], early)
        if early: raise No('stores before the loop')
        body = B[L][0]; reads = set(); wr = set()
        for i in body: reads |= set(uses(i)) - wr; wr |= set(defs(i))
        heads = []; s.rounds = []; count = []
        for n in range(ROUNDS):
            heads.append({r: get(r) for r in reads}); out = []; run(body, out); s.rounds.append(out); count.append(t.lin(get(last.rt)))
            keep = dict(R); end = []
            for b in order[k + 1:]: run(B[b][0], end)
            if end: raise No('stores after the loop')
            s.after[n + 1] = dict(R); R.clear(); R.update(keep)
        # how many rounds
        s.count = t.add(count[0], (1, ()))
        if any(t.add(s.count, (n + 1, ()), -1) != c for n, c in enumerate(count)) or any(x[0] != 'in' for x, _ in s.count[1]): raise No('count')
        # rounds repeat
        s.j = None
        for j in range(2, ROUNDS - 2):
            D, D2 = {}, {}; t.seen = set(); ok = all(t.match(heads[j][r], heads[j + 1][r], D) for r in reads); t.seen = set()
            if ok and all(t.match(heads[j + 1][r], heads[j + 2][r], D2) for r in reads) and all(t.later(A, d, D2) for A, d in D.items()): s.j = j; break
        if s.j is None: raise No('rounds differ')
        j = s.j; s.step = {}; a, b = s.rounds[j], s.rounds[j + 1]; t.seen = set()
        if len(a) != len(b) or not a: raise No('stores')
        for (A, x), (Bb, y) in zip(a, b):
            if not t.moved(A, Bb, s.step) or not t.match(x, y, s.step): raise No('stores differ')
        s.memo = {}
        for n in range(ROUNDS):
            if [(s.at(A, n - j), s.term(x, n - j)) for A, x in a] != s.rounds[n]: raise No('round %d differs' % n)
        s.out = [(s.at(A, -j), s.term(x, -j)) for A, x in a]                       # as of round 0
        st = {}; t.seen = set()
        for (A, x), (Bb, y) in zip(s.rounds[0], s.rounds[1]): t.moved(A, Bb, st); t.match(x, y, st)
        s.step = st
    def at(s, A, n):
        t = s.t; at = []; c = (A[0], ())
        for x, f in A[1]: c = t.add(c, (0, ((('w', s.term(x[1], n), x[2]) if x[0] == 'w' and x[1][0] != 'in' else x, f),)))
        d = s.step[A]; return t.add(c, d, n)
    def term(s, x, n):
        key = (id(x), n); r = s.memo.get(key)
        if r is not None: return r
        if x[0] == 'k': r = x
        elif s.t.flat(x):
            if s.step.get(x, s.t.zero) != s.t.zero: raise No('a number counted up is used')
            r = x
        elif x[0] in ('ld', 'ldu'): r = s.t.mk(x[0], s.at(x[1], n))
        else: r = s.t.mk(x[0], *(s.term(y, n) if isinstance(y, tuple) and y and isinstance(y[0], str) else y for y in x[1:]))
        s.memo[key] = r; return r


CHANNEL = {'rdch', 'rchcnt', 'wrch', 'fscrrd', 'fscrwr', 'mfspr', 'mtspr'}


def candidates(g):
    for f in sorted(g.funcs):
        try: yield f, Loop(g, f), None
        except No as e: yield f, None, str(e)
        except RecursionError: yield f, None, 'recursion'


# ---- writing it out
LEAST, MOST = 4, 512                                                   # rounds: fewer or more are left to the ordinary translation
FLOATS = FAST
SAME_ZERO = {'cflts', 'cfltu', 'rsqrt', 'rsqrt1'}                      # -0 and +0 give the same
WIDE = set('ai a sf sfi and or xor andc andi selb mpy mpya xsbh xshw ceq cgt clgt clgth ceqi cgti clgti shl rotm rotma shli rotmi rotmai rotqbii cflts csflt cuflt'.split())
NAME = {'and': 'and_', 'or': 'or_', 'xor': 'xor_'}
hx = lambda v: f"0x{v & M32:x}"


def terms_of(x):
    if x[0] in ('ld', 'ldu'): return [a[1] for a, _ in x[1][1] if a[0] == 'w' and a[1][0] != 'in']
    return [y for y in x[1:] if isinstance(y, tuple) and y and isinstance(y[0], str)]


class Writer:
    def __init__(w, L, f, name):
        w.L, w.f, w.t, w.name = L, f, L.t, name; w.lines = []; w.regs = set(); w.nid = 0; w.inv = {}; w.head = []; w.bases = {}
        t = w.t; w.pre = {}
        w.stores = [(A, w.plus0(w.prepare(x))) for A, x in L.out]
        w.write()

    # a term as it is computed here: pairs of estimate and interpolation, and +0 where something looks at the bits of a float result
    def prepare(w, x):
        r = w.pre.get(x)
        if r is not None: return r
        t = w.t; o = x[0]
        if o in ('k', 'in', 'ld', 'ldu'):
            r = x
            if o[0] == 'l':
                for y in terms_of(x): w.prepare(y)
        elif o in ('frest', 'frsqest'): raise No('an estimate by itself')
        elif o == 'fi':
            a, b = x[1], x[2]
            if b[0] != 'frsqest' or b[1] is not a: raise No('interpolation of something else')
            a = w.prepare(a); r = t.mk('rsqrt1' if a[0] == 'sh' and a[3][:4] * 4 == a[3] else 'rsqrt', a)
        elif o in FLOATS: r = t.mk(o, *(w.prepare(y) for y in x[1:]))
        elif o == 'sh': r = t.shuffle(w.prepare(x[1]), w.prepare(x[2]), x[3])
        else:
            if o not in WIDE: raise No('operation ' + o)
            ar = [w.prepare(y) if isinstance(y, tuple) and y and isinstance(y[0], str) else y for y in x[1:]]
            if o not in SAME_ZERO: ar = [w.plus0(y) if isinstance(y, tuple) and y and isinstance(y[0], str) else y for y in ar]
            r = t.mk(o, *ar)
        w.pre[x] = r; return r
    def plus0(w, x):
        """x with +0 for -0, if a float operation made it."""
        t = w.t
        if x[0] in FLOATS: return t.mk('nz', x)
        if x[0] == 'sh': return t.shuffle(w.plus0(x[1]), w.plus0(x[2]), x[3])
        return x

    def order(w, roots, into=None):
        seen, out = set(), []
        def go(x):
            if x in seen: return
            seen.add(x)
            for y in (([w.pre[z] for z in terms_of(x)]) if x[0] in ('ld', 'ldu') else terms_of(x)): go(y)
            out.append(x)
        for x in roots: go(x)
        return out

    def fixed(w, x):
        """The same in every round."""
        r = w.inv.get(x)
        if r is None:
            if x[0] in ('ld', 'ldu'): r = w.L.step.get(x[1], (1, ())) == (0, ()) and not terms_of(x)
            else: r = all(w.fixed(y) for y in terms_of(x))
            w.inv[x] = r
        return r

    def reg(w, r): w.regs.add(r); return f"g{r}"
    def sum(w, S):
        """A sum of registers and a constant."""
        out = []
        for a, c in S[1]:
            if a[0] == 'n': out.append(f"n * {w.reg(a[1])}"); continue     # n steps of a register
            if a[0] != 'in': raise No('address of something else')
            c = sx(c, 32); out.append(w.reg(a[1]) if c == 1 else f"{hx(c)}u * {w.reg(a[1])}")
        if S[0] or not out: out.append(f"{hx(S[0])}u")
        return " + ".join(out)

    def limits(w, nodes, fixed):
        """Which values to look at, by floatrun's rules. Fixed values that floats read are looked at once, before the loop."""
        p = Plan.__new__(Plan); no = {}; p.name, p.base, p.ops = [], [], []; w.once = []
        def new(x, b): no[x] = len(p.name); p.name.append(x); p.base.append(b); return no[x]
        for x in nodes:
            o = x[0]
            if o == 'k': new(x, bound(('c', x[1]))); continue
            if o in ('csflt', 'cuflt'): new(x, 32 - x[2]); continue
            if fixed(x):
                b = new(x, None); w.once.append(x); p.base[b] = 31; continue
            if o in FLOATS:
                a = [no[y] for y in x[1:]]; v = new(x, None); p.ops.append(('mul' if o == 'fm' else 'add' if len(a) == 2 else 'mad', v, a[0], a[1], a[2] if len(a) > 2 else None)); continue
            if o == 'nz': no[x] = no[x[1]]; continue
            if o in ('rsqrt', 'rsqrt1'): a = no[x[1]]; d = len(p.name); p.name.append(('dummy', x)); p.base.append(None); p.ops.append(('add', d, a, a, None)); new(x, None); continue
            if o == 'sh':
                m = b''.join(bytes([q if q < 32 else 128 if q == 128 else 0xe0]) for q in x[3]); how, src = selected(None, None, [int.from_bytes(m[k:k + 4], 'big') for k in range(0, 16, 4)])
                if how == 'max': v = new(x, None); p.ops.append(('max', v, tuple(no[x[1 + q]] for q in src), None, None)); continue
                if how == 'c': new(x, ZERO_BOUND); continue
            new(x, None)
        p.solve(); used = set()
        for how, v, x, y, z in p.ops:
            if how in ('max', 'any'): continue
            used |= {q for q in (x, y, z) if q is not None}
        back = {v: x for how, v, x, y, z in p.ops if how == 'max'}
        work = list(used)
        while work:
            v = work.pop()
            for q in back.get(v, ()):
                if q not in used: used.add(q); work.append(q)
        w.once = [x for x in w.once if no[x] in used]
        bad = [c for c in p.checks if c[0] == 'dummy']
        if bad: raise No('a look at the root of nothing')
        return p.K, [x for x in nodes if x in p.checks]

    def mask(w, m, side, memory):
        """Host mask of a shuffle for one of its two sources."""
        b = [0x80] * 16
        for k, x in enumerate(m):
            if x < 32 and x >> 4 == side: b[15 - k] = x & 15 if memory else 15 - (x & 15)
        q = [b[i] | b[i + 1] << 8 | b[i + 2] << 16 | b[i + 3] << 24 for i in range(0, 16, 4)]
        return f"K({', '.join(hx(v) for v in reversed(q))})"
    def extra(w, m):
        """The constant bytes of a shuffle, or None."""
        if not any(x in (255, 384) for x in m): return None
        b = bytes({255: 255, 384: 128}.get(x, 0) for x in m); return f"two(K({', '.join(hx(int.from_bytes(b[k:k + 4], 'big')) for k in range(0, 16, 4))}))"

    def code(w, x, v, addr):
        """C++ for a term whose parts are the variables v."""
        o = x[0]
        if o == 'k': return "two(K(" + ", ".join(hx(q) for q in x[1]) + "))"
        if o == 'in': return f"two(c.r[{x[1]}])"
        if o in ('ld', 'ldu'): return f"{'raw' if o == 'ld' else 'rawu'}(ls, {addr(x[1])})"
        if o == 'nz': return f"nz({v(x[1])})"
        if o == 'sh':
            part = []
            for s in (0, 1):
                if any(q < 32 and q >> 4 == s for q in x[3]): y = x[1 + s]; part.append(f"pick({v(y, True)}, {w.mask(x[3], s, y[0] in ('ld', 'ldu'))})")
            e = w.extra(x[3])
            if e: part.append(e)
            return part[0] if len(part) == 1 else f"or_({', '.join(part)})" if len(part) == 2 else f"or_(or_({part[0]}, {part[1]}), {part[2]})"
        ar = [v(y) for y in x[1:] if isinstance(y, tuple)]
        if o in ('cflts', 'csflt', 'cuflt'):
            if not 0 <= x[2] <= 64: raise No('scale')
            return f"{o}<{x[2]}>({ar[0]})"
        ar += [str(y) for y in x[1:] if not isinstance(y, tuple)]
        return f"{NAME.get(o, o)}({', '.join(ar)})"

    def write(w):
        L, t, g = w.L, w.t, w.L.g; W = w.lines.append; B = g.blocks
        end = [b for b in g.funcs[w.f] if B[b][1] == 'bi'][0]; back = []
        for r in range(128):
            if g.pre[end] >> r & 1:
                a = L.after[L.j + 1].get(r)
                if a is None: continue                                 # not changed
                back.append((r, L.behind(r)))
        nodes = w.order([x for _, x in w.stores]); loads = [x for x in nodes if x[0] in ('ld', 'ldu')]
        fixed = w.fixed
        # addresses: groups that differ by constants
        groups = {}
        def group(A, step, size, store, ahead=0):
            wide = [a for a, _ in A[1] if a[0] == 'w' and a[1][0] != 'in']
            if wide: return
            key = (A[1], step, store); q = groups.setdefault(key, [A[0], A[0], 0, 0]); lo, hi = sx(min((sx((A[0] - q[0]) & M32, 32), 0)) & M32, 32), 0
            d = sx((A[0] - q[0]) & M32, 32); q[1] = q[1]; q[2] = min(q[2], d); q[3] = max(q[3], d + size)
        moving = {}                                                    # node -> the constants added to its words
        for x in loads:
            A = x[1]; wide = [(a, c) for a, c in A[1] if a[0] == 'w' and a[1][0] != 'in']
            if wide:
                if len(wide) != 1 or wide[0][1] != 1 or len(A[1]) != 1 or x[0] != 'ld' or L.step.get(A, (0, ())) != (0, ()): raise No('address')
                n = w.pre[wide[0][0][1]]; m = moving.setdefault(n, [A[0], A[0]]); d = sx(A[0], 32); m[0] = min(m[0], d); m[1] = max(m[1], d); continue
            group(A, L.step[A], 16 if x[0] == 'ld' else 32, False)
        for (A, x) in w.stores: group(A, L.step[A], 16, True)
        for r, e in back:
            for x in w.order1(e):
                if x[0] in ('ld', 'ldu'):
                    if any(a[0] == 'w' for a, _ in x[1][1]): raise No('what stays behind')
                    group(x[1], ((0, ())), 16 if x[0] == 'ld' else 32, False)
        cnt = w.sum(L.count)
        body = []; P = body.append
        P(f"  const uint32_t n = {cnt}; if (n - {LEAST} >= {MOST - LEAST + 1}u) {{ KZ_PAIRS(\"{w.name}\", 1, n); return false; }}")
        P("  bool ok = true;"); spans = []
        for k, ((atoms, step, store), q) in enumerate(groups.items()):
            base = t.add((q[0], atoms), (q[2] & M32, ())); spans.append((k, store))
            P(f"  const Span u{k} = span(ok, {w.sum(base)}, (int32_t)({w.sum(step)}), n, {q[3] - q[2]});{' // written' if store else ''}")
            if store:
                off = sorted((sx((A[0] - q[0]) & M32, 32)) for A, _ in w.stores if A[1] == atoms and L.step[A] == step); s = step[0]
                if step[1] or sx(s, 32) < 16 or s & 15 or any(b - a < 16 for a, b in zip(off, off[1:])) or off[-1] - off[0] > s - 16: raise No('stores over one another')
        for k, st in spans:
            for m, st2 in spans:
                if st and (not st2 or m > k): P(f"  ok &= apart(u{k}, u{m});")
        P(f"  if (!ok) {{ KZ_PAIRS(\"{w.name}\", 2, n); return false; }}")
        ids = {}
        def name(x): return ids[x]
        def var(x, bits=False):
            if x[0] in ('ld', 'ldu') and not bits: return ids[('rev', x)]
            return ids[x]
        def number(x):
            w.nid += 1; ids[x] = f"v{w.nid}"; return ids[x]
        needrev = set()
        for x in nodes:
            if x[0] in ('sh', 'ld', 'ldu'): continue
            for y in terms_of(x):
                if y[0] in ('ld', 'ldu'): needrev.add(y)
        for _, x in w.stores:
            if x[0] in ('ld', 'ldu'): needrev.add(x)
        def address(A):
            wide = [a for a, _ in A[1] if a[0] == 'w' and a[1][0] != 'in']
            if wide:
                q = wide[0][2]; e = f"at[k >> 1][{slot[w.pre[wide[0][1]]]}]"; c = f" + {hx(A[0])}u" if A[0] else ""
                return f"{e}[{3 - q}]{c}, {e}[{7 - q}]{c}"
            b = w.base(A, L.step[A]); return f"{b[0]} + {b[1]}, {b[0]}b + {b[1]}" if b[1] != '0' else f"{b[0]}, {b[0]}b"
        def put(x, P, ind):
            if x[0] in ('ld', 'ldu') and not fixed(x) or True:
                P(f"{ind}const W {number(x)} = {w.code(x, var, address)};")
                if x in needrev: k = ids[x]; P(f"{ind}const W {k}r = wrev({k});"); ids[('rev', x)] = k + 'r'
        # what does not change
        slot = {n: k for k, n in enumerate(moving)}
        const = [x for x in nodes if fixed(x)]
        for x in const:
            if x[0] in ('ld', 'ldu'): raise No('a fixed load')
            put(x, P, "  ")
        K, checks = w.limits(nodes, fixed)
        for x in w.once: P(f"  if (beyond2<31>(sq({var(x)}))) {{ KZ_PAIRS(\"{w.name}\", 3, n); return false; }}")
        first = [x for x in w.order(list(moving)) if not fixed(x)] if moving else []
        steps = []
        def loop(nodes, tail):
            w.used = []; inner = []; I = inner.append
            for x in nodes: put(x, I, "    ")
            tail(I)
            keys = w.used; P("  {")
            for k, (A, st) in enumerate(keys): P(f"  uint32_t {w.bases[(A, st)]} = {w.sum(A)};")
            P("  for (uint32_t k = 0; k < n; k += 2) {")
            for (A, st) in keys: b = w.bases[(A, st)]; P(f"    const uint32_t {b}b = k + 1 < n ? {b} + {w.sum(st)} : {b};")
            for x in inner: P(x)
            for (A, st) in keys: b = w.bases[(A, st)]; P(f"    {b} += 2 * ({w.sum(st)});")
            P("  } }")
        if moving:
            P(f"  alignas(32) uint32_t at[{MOST // 2}][{len(moving)}][8]; W bad = _mm256_setzero_si256();")
            def tail(I):
                for n, (lo, hi) in moving.items():
                    I(f"    _mm256_store_si256((W*)at[k >> 1][{slot[n]}], {ids[n]});")
                    for k, st in spans:
                        if st: I(f"    bad = or_(bad, touches({ids[n]}, u{k}, {hx(lo)}u, {hx(hi)}u));")
            loop(first, tail); P(f"  if (any(bad)) {{ KZ_PAIRS(\"{w.name}\", 4, n); return false; }}")
            w.bases = {}
            for x in first: ids.pop(x, None); ids.pop(('rev', x), None)
        roots = [x for _, x in w.stores]; rest = [x for x in w.order2(roots) if not fixed(x)]
        P("  __m256 over = _mm256_setzero_ps();")
        def tail(I):
            for A, x in w.stores:
                b = w.base(A, L.step[A]); o = f" + {b[1]}" if b[1] != '0' else ''; I(f"    st2(ls, {b[0]}{o}, {b[0]}b{o}, {var(x)});")
            for k in range(0, len(checks), 4):
                e = None
                for x in checks[k:k + 4]: e = f"sq({var(x)}, {e})" if e else f"sq({var(x)})"
                I(f"    const __m256 o{k // 4} = {e};")
            q = [f"o{k}" for k in range((len(checks) + 3) // 4)]
            while len(q) > 1: q = [f"plus({a}, {b})" for a, b in zip(q[::2], q[1::2])] + ([q[-1]] if len(q) & 1 else [])
            if q: I(f"    over = plus(over, {q[0]});")
        loop(rest, tail)
        P(f"  if (beyond2<{K}>(over)) {{ KZ_PAIRS(\"{w.name}\", 5, n); return false; }}")
        # registers that stay behind, by the exact operations
        for r, e in back:
            vs = {}
            for x in w.order1(e):
                w.nid += 1; vs[x] = f"v{w.nid}"; ar = [vs[y] for y in terms_of(x)] if x[0] not in ('ld', 'ldu') else []; o = x[0]
                if o == 'k': s = "K(" + ", ".join(hx(q) for q in x[1]) + ")"
                elif o == 'in': s = f"c.r[{x[1]}]"
                elif o == 'ld': s = f"ld(ls, {w.sum(x[1])})"
                elif o == 'ldu': s = f"rev(lu(ls + ({w.sum(x[1])})))"
                elif o == 'sh':
                    m = bytes(q if q < 32 else {128: 0x80, 255: 0xc0, 384: 0xe0}[q] for q in x[3]); s = f"shufb({ar[0]}, {ar[1]}, K({', '.join(hx(int.from_bytes(m[k:k + 4], 'big')) for k in range(0, 16, 4))}))"
                elif o in ('cflts', 'csflt', 'cuflt', 'cfltu'): s = f"{o}<{x[2]}>({ar[0]})"
                else: s = f"{NAME.get(o, o)}({', '.join(ar + [str(y) for y in x[1:] if not isinstance(y, tuple)])})"
                P(f"  const V {vs[x]} = {s};")
            P(f"  c.r[{r}] = {vs[e]};")
        P(f"  KZ_PAIRS(\"{w.name}\", 0, n); return true;")
        W(f"// {w.f:05x}'s loop, two rounds at once: {len(rest)} operations, {len(checks)} looks (pairs.py)")
        W(f"static __declspec(noinline) bool two_{w.f:05x}(SpuContext& c, uint8_t* ls) {{")
        if w.regs: W("  const uint32_t " + ", ".join(f"g{r} = cw(c.r[{r}])" for r in sorted(w.regs)) + ";")
        w.lines += body; W("}\n"); w.cost = (len(rest), len(checks), K)

    def order1(w, e):
        seen, out = set(), []
        def go(x):
            if x in seen: return
            seen.add(x)
            for y in terms_of(x): go(y)
            out.append(x)
        go(e); return out
    def order2(w, roots):
        """As order(), without what only the addresses of the first loop need."""
        seen, out = set(), []
        def go(x):
            if x in seen: return
            seen.add(x)
            if x[0] not in ('ld', 'ldu'):
                for y in terms_of(x): go(y)
            out.append(x)
        for x in roots: go(x)
        return out
    def base(w, A, step):
        """(variable, offset): addresses that differ by a constant share a variable."""
        for (B, st), v in w.bases.items():
            if st == step and B[1] == A[1] and -4096 < sx((A[0] - B[0]) & M32, 32) < 4096: 
                if (B, st) not in w.used: w.used.append((B, st))
                return v, hx(A[0] - B[0]) + 'u' if A[0] != B[0] else '0'
        v = w.bases[(A, step)] = f"p{len(w.bases)}"; w.used.append((A, step)); return v, '0'


ZERO_BOUND = -200


def behind(s, r):
    """Register r after the loop, for n rounds, as a term whose addresses have n in them (atom ('in', 'n')). Found from a few n and compared for all that were run."""
    t = s.t; j = s.j; a, b = s.after[j + 1][r], s.after[j + 2][r]; D = {}; t.seen = set()
    if not t.match(a, b, D): raise No('what stays behind')
    keep, s.step, memo, s.memo = s.step, D, s.memo, {}
    try:
        for n in range(1, ROUNDS + 1):
            if s.term(a, n - j - 1) is not s.after[n].get(r): raise No('what stays behind, %d rounds' % n)
    finally: s.step, s.memo = keep, memo
    made = {}
    def go(x):
        if x in made: return made[x]
        if x[0] in ('ld', 'ldu'):
            d = D[x[1]]; A = t.add(x[1], d, -(j + 1))
            if d[1] and (len(d[1]) > 1 or d[0] or d[1][0][1] != 1 or d[1][0][0][0] != 'in'): raise No('what stays behind')
            y = t.mk(x[0], t.add(A, (0, ((('n', d[1][0][0][1]) if d[1] else ('in', 'n'), d[0] or 1),)) if d != (0, ()) else (0, ())))
        elif x[0] in ('in', 'k'): y = x
        else: y = t.mk(x[0], *(go(q) if isinstance(q, tuple) and q and isinstance(q[0], str) else q for q in x[1:]))
        made[x] = y; return y
    return go(a)
Loop.behind = behind
_reg = Writer.reg
Writer.reg = lambda w, r: 'n' if r == 'n' else _reg(w, r)


def loop_of(g, f):
    """(lines, note) for function f, or (None, why)."""
    try:
        L = Loop(g, f); w = Writer(L, f, f"{g.p.name} {f:05x}")
        return (w.lines, w.cost) if w.cost[0] >= 4 else (None, 'nothing to compute')
    except No as e: return None, str(e)
