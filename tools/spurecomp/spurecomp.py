"""SPU static recompiler: every SPU program inside the EBOOT -> C++.

usage: spurecomp.py <EBOOT.elf> <output dir> [program ...] [--jobs N]
"""
import os, re, sys, json, struct, collections, time
if '--no-guards' in sys.argv: os.environ['KZ_NO_GUARDS'] = '1'; sys.argv.remove('--no-guards')
if '--no-chosen' in sys.argv: os.environ['KZ_NO_CHOSEN'] = '1'; sys.argv.remove('--no-chosen') # (analyze.py; the workers inherit it)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # embedded Python (the package) does not add the script's folder
from spu_isa import *
from programs import scan
from analyze import Analysis, HALTS, CALLS, END, PAD
from regflow import RegFlow, ALL, ARGS, SAVED, CLOBBERED
from floatrun import Plan, advance, bound, is_mask, FAST, COMPARE
import scalar
from demand import Demand
import pairs

INSNS_PER_FILE = 4000
# Computed jumps into straight-line code (Duff's device) that no pointer or table reveals:
# program -> link addresses. spursjob 0xfc enters its crt bss-clear loop at 0x114 + 4*n.
EXTRA_ENTRIES = {'spursjob': range(0x114, 0x134, 4)}
# policy0 (WWS job manager) writes a block of 76 stqa (then 76 lqa) instructions to 0x3fec0 and calls it to
# save and restore $0..$75. The generated words are a fixed function of a template quadword, so they are
# translated here: pc of the brasl -> address of the template.
GENERATED_CALLS = {'policy0': {0xa80: 0xa40, 0xacc: 0xad0}}

def generated_words(p, template):
    """Mirrors the loop at policy0:0xa60: word = template - n * 0x804, stored downwards from 0x3ffe0."""
    out = {}
    for n in range(1, 20):
        for k in range(4):
            out[0x3fec0 + 0x130 - 16 * n + 4 * k] = p.word(template + 4 * k) - 0x804 * n & 0xffffffff
    return [out[a] for a in sorted(out)], sorted(out)

TWO = set("""a ah sf sfh cg bg mpy mpyu mpyh mpys mpyhh mpyhhu avgb absdb sumb andc orc nand nor eqv shl rotm rotma rot
shlh rothm rotmah roth rotqby rotqbybi rotqmby rotqmbybi shlqby shlqbybi rotqbi rotqmbi shlqbi cbx chx cwx cdx ceq ceqh
ceqb cgt cgth cgtb clgt clgth clgtb fa fs fm fcgt fcmgt fceq fcmeq fi dfcgt dfceq dfcmgt dfcmeq""".split())
TWO_T = set("addx sfx cgx bgx mpyhha mpyhhau".split())
ONE = set("clz cntb xsbh xshw xswd orx gb gbh gbb fsm fsmh fsmb frest frsqest".split())
IMM = set("""ai ahi sfi sfhi mpyi mpyui andi andhi andbi ori orhi orbi xori xorhi xorbi shli rotmi rotmai roti shlhi rothmi
rotmahi rothi rotqbyi rotqmbyi shlqbyi rotqbii rotqmbii shlqbii cbd chd cwd cdd ceqi ceqhi ceqbi cgti cgthi cgtbi clgti
clgthi clgtbi""".split())
RENAME = {'and': 'and_', 'or': 'or_', 'xor': 'xor_'}
PLAIN_MASK = {'cbd', 'chd', 'cwd', 'cdd', 'cbx', 'chx', 'cwx', 'cdx'}
MASK = lambda rs: sum(1 << r for r in set(rs))
bits = lambda m: [r for r in range(128) if m >> r & 1]
h = lambda v: f"0x{v & 0xffffffff:x}"

class Gen:
    def __init__(g, p):
        g.p, g.an = p, Analysis(p)
        g.unhandled = collections.Counter(); g.narrow = [0, 0]                 # stores of a number put into 16 bytes; those of them that store the number alone
        g.const_loads = 0; g.twice = []; g.general = []
        an = g.an
        g.extra = [a for a in EXTRA_ENTRIES.get(p.name, ()) if a in an.insn]
        g.find_manual()
        g.build_blocks()
        g.partition()
        g.find_ro()
        g.fn_ids = {f: k for k, f in enumerate(sorted(g.funcs))}
        g.special_calls = GENERATED_CALLS.get(p.name, {})
        # Registers that stay in host variables across calls. Not for programs with computed jumps to unknown places (the job manager).
        g.flow = RegFlow(g, False) if FLOW and p.kind in ('elf', 'wws') and not an.unresolved else None
        g.demand = None; g.know = {}; g.plans = {}
        if g.flow and SCALAR:
            for f in g.funcs:
                g.know[f] = g.constants(f)
                for b in g.funcs[f]:
                    ins, kind, _, _ = g.blocks[b]; q = g.plans[b] = scalar.Plan(ins if kind in ('fall', 'bad') else ins[:-1], g.know[f].get(b, {}), g.constant, g.sea, LOADS1, STORES1); g.narrow[0] += q.inserts; g.narrow[1] += q.narrow
            if DEMAND: g.demand = Demand(g, g.plans)
        if g.flow and not g.demand: F = g.flow; F.USEV, F.liveV, F.at_returnV = F.USE, F.live, F.at_return
        if g.flow: g.plan()

    # ---- control flow
    def find_manual(g):
        """Calls made by hand. The start code of a WWS job loads the address behind a branch into $0 and branches to the job's main function, which returns there:
            ila $0, K;  a $0, $0, $126 (where the program was loaded);  brz $81, main;  stopd;  br main;  K: ...
        Taken as branches, main is part of the start code and nothing is known about its return: every register counts as read there, and so after every call
        below it. So "br main" is translated as the call it is (the block's kind is 'call', it continues at K), and the conditional branch goes to that block
        instead of to main, which is the same thing. That $0 holds K is checked when the code runs."""
        an = g.an; g.manual, g.redirect = {}, {}
        if not MANUAL: return
        for a, i in sorted(an.insn.items()):
            if i.name != 'br': continue
            q = [an.insn.get(a - 4 * k) for k in (4, 3, 2, 1)]; t = target(i)
            if None in q or t not in an.insn or a + 4 not in an.insn: continue
            ila, add, cond, stop = q
            if ila.name == 'ila' and ila.rt == 0 and ila.imm == a + 4 and add.name == 'a' and add.rt == 0 and 0 in (add.ra, add.rb) and add.ra != add.rb \
               and cond.name in COND_BR and cond.rt != 0 and target(cond) == t and stop.name == 'stopd' and g.p.kind == 'wws':
                g.manual[a] = t; g.redirect[cond.pc] = a

    def succ(g, a):
        """Block starting at a: (instructions, kind, direct successors, continuation)."""
        an, out = g.an, []
        while True:
            i = an.insn.get(a)
            if i is None: return out, 'bad', [], None
            out.append(i)
            n = i.name
            # Absolute branches in relocatable code would leave the module; none of the programs has one.
            if g.p.pic and n in ('bra', 'brasl'): raise SystemExit(f"{g.p.name}:{a:x}: absolute branch in relocatable code")
            if n in ('brsl', 'brasl') and target(i) == a + 4: pass
            elif a in g.manual: return out, 'call', [], a + 4
            elif n in CALLS or n in ('stop', 'stopd') or n in HALTS:
                kind = 'call' if n in CALLS else 'halt' if n in HALTS else 'stop'
                return out, kind, [a + 4] if n in HALTS else [], a + 4
            elif n in ('br', 'bra'): return out, 'br', [target(i)], None
            elif n == 'bi':
                if a in an.const_br: return out, 'cbi', [an.const_br[a]], None
                if a in an.jumps: return out, 'table', sorted(set(an.jumps[a])), None
                if a in an.loops: return out, 'icond', [an.loops[a]], None  # the loop again, or a return
                return out, 'bi', [], None
            elif n == 'iret': return out, 'bi', [], None
            elif n in COND_BR: return out, 'cond', [g.redirect.get(a, target(i)), a + 4], None
            elif n in IND_COND: return out, 'icond', [a + 4] + ([an.const_br[a]] if a in an.const_br else []), None
            a += 4
            if a in g.leaders: return out, 'fall', [a], None

    def build_blocks(g):
        an = g.an
        g.leaders = set(an.leaders) | an.taken | set(g.extra) | {i.pc + 4 for i in an.insn.values() if i.name in HALTS} | set(g.manual) | {a + 4 for a in g.manual}
        g.leaders = {a for a in g.leaders if a in an.insn}
        g.blocks = {a: g.succ(a) for a in sorted(g.leaders)}

    def partition(g):
        """Assigns every block to exactly one function; blocks shared by functions become functions."""
        an = g.an
        funcs = {f for f in an.roots | an.call_targets | set(g.manual.values()) if f in an.insn}
        while True:
            owners = {}
            for f in sorted(funcs):
                work, seen = [f], set()
                while work:
                    b = work.pop()
                    if b in seen or b not in g.blocks or (b in funcs and b != f): continue
                    seen.add(b)
                    _, _, s, cont = g.blocks[b]
                    work += s
                    if cont is not None: work.append(cont)
                for b in seen: owners.setdefault(b, set()).add(f)
            new = set()
            for b, o in owners.items():
                if len(o) < 2: continue
                # b is a head if it is entered from a block that not all owners share
                for q in g.preds_of(b):
                    if q in owners and owners[q] != o: new.add(b); break
                else:
                    if b in funcs: new.add(b)
            new -= funcs
            if not new:
                shared = [b for b, o in owners.items() if len(o) > 1]
                if shared: new = {min(shared)}
            if not new:
                left = [b for b in sorted(g.blocks) if b not in owners]
                if not left: break
                new = {left[0]}
            funcs |= new
        g.funcs = {f: [] for f in funcs}
        g.owner = {}
        for b, o in owners.items():
            f = next(iter(o)); g.owner[b] = f; g.funcs[f].append(b)
        for f in g.funcs: g.funcs[f].sort()
        e = set(funcs) | an.taken | set(g.extra)
        for b, (ins, kind, s, cont) in g.blocks.items():
            if cont is not None: e.add(cont)
            if kind in ('cbi', 'icond') and ins[-1].word & 0xc0000: e.update(s)
        g.enterable = {a for a in e if a in g.blocks}

    def preds_of(g, b):
        if not hasattr(g, 'pred'):
            g.pred = collections.defaultdict(set)
            for a, (_, _, s, cont) in g.blocks.items():
                for x in s + ([cont] if cont is not None else []): g.pred[x].add(a)
        return g.pred[b]

    def find_ro(g):
        """Local store ranges whose contents are compile-time constants."""
        p, an = g.p, g.an
        g.stored = {v for a, (k, v) in an.facts.items() if an.insn[a].name.startswith('st')}
        g.ro = []
        if p.kind == 'elf': g.ro = list(p.ro)
        elif p.kind == 'wws':
            # .rodata ends where .data starts: ctors - sizeof(.data). crt0 loads the ctors address into $80.
            for a in range(p.entry, p.entry + 0x80, 4):
                i = an.insn.get(a)
                if i and i.name == 'ila' and i.rt == 80:
                    data = struct.unpack_from('>I', p.image, 0x1c)[0]
                    g.ro = [(p.base + 0x30, i.imm - data & ~15)]; break

    def constant(g, a):
        f = g.an.facts.get(a)
        if not f: return None
        kind, ea = f
        if kind != ('rel' if g.p.pic else 'abs') or ea in g.stored: return None
        if a not in g.guarded and not any(b <= ea and ea + 16 <= e for b, e in g.ro): return None
        if any(ea + k in g.an.insn for k in (0, 4, 8, 12)): return None
        w = [g.p.word(ea + k) for k in (0, 4, 8, 12)]
        return None if None in w else w

    # ---- emission
    def addr(g, a): return f"(B + {h(a)})" if g.p.pic else h(a)

    def expr(g, i, plain):
        """C++ statement for a straight-line instruction. Estimate and interpolation of the same value become one step."""
        pair = g.est.get(i.rb) if i.name == 'fi' and not STEPS else None
        e = f"r{i.rt} = {pair[0]}(r{i.ra});" if pair and pair[1] == i.ra else g.expr1(i, plain)
        for r in defs(i): g.est = {k: v for k, v in g.est.items() if k != r and v[1] != r}
        if i.name in ('frest', 'frsqest') and i.rt != i.ra: g.est[i.rt] = ('recip' if i.name == 'frest' else 'rsqrt', i.ra)
        return e

    guarded = frozenset()                              # loads from the program's data that are taken for constant, because the function compares them when it begins (guards)
    est, facts, sc = {}, {}, None                      # sc: the block's scalar plan (scalar.py), None where registers have no companions
    def W(g, r): return f"s{r}" if g.sc else f"w0(r{r})"
    def ea(g, i):
        n = i.name
        if n in ('lqd', 'stqd'): return f"{g.W(i.ra)} + {i.imm * 16}" if i.imm else g.W(i.ra)
        if n in ('lqx', 'stqx'): return f"{g.W(i.ra)} + {g.W(i.rb)}"
        return h(absaddr(i)) if n in ('lqa', 'stqa') else g.addr(pcrel(i))

    def sea(g, i): was, g.sc = g.sc, True; e = g.ea(i); g.sc = was; return e

    def companion(g, i):
        """The first word of what i gives: from first words, or None."""
        if i.pc in g.sc.value: return g.sc.value[i.pc]
        if i.name in scalar.LOADS:
            k = g.constant(i.pc); return f"{h(k[0])}u" if k else f"ldw0(ls, {g.ea(i)})"
        if i.name in ('brsl', 'brasl'): return g.addr(i.pc + 4)
        return scalar.expr(i)

    def expr1(g, i, plain):
        n, t, a, b = i.name, f"r{i.rt}", f"r{i.ra}", f"r{i.rb}"; wa, wb = g.W(i.ra), g.W(i.rb)
        fn = RENAME.get(n, n)
        # A control word known to be constant, usually loaded into a register before a loop: written out, so that the compiler can pick the one host instruction that does it. The general form takes a dozen.
        known = lambda r: g.facts.get(r) if g.facts.get(r) and g.facts[r][0] == 'c' else None
        const = lambda c: f"K({', '.join(h(x) for x in c[1])})"
        if n in ('shufb', 'selb') and known(i.rc): return f"{t} = {n}({a}, {b}, {const(known(i.rc))});"
        if n in ('rotqby', 'shlqby', 'rotqmby') and known(i.rb): return f"{t} = {n}i({a}, {known(i.rb)[1][0] & 31});"
        if n in ('lnop', 'nop', 'hbr', 'hbra', 'hbrr'): return None
        if g.sc and scalar.vector(i): return f"{t} = {scalar.vector(i)};"
        if n in TWO or n in RENAME: return f"{t} = {fn}({a}, {b});"
        if n in TWO_T: return f"{t} = {fn}({a}, {b}, {t});"
        if n in ONE: return f"{t} = {fn}({a});"
        if n in IMM: return f"{t} = {fn}({a}, {i.imm});"
        if n in ('mpya', 'fma', 'fms', 'fnms', 'selb'): return f"{t} = {fn}({a}, {b}, r{i.rc});"
        if n == 'shufb': return f"{t} = {'shufb_plain' if i.rc in plain else 'shufb'}({a}, {b}, r{i.rc});"
        if n in ('il', 'ilh'): return f"{t} = {n}({i.imm - 65536 if i.imm & 0x8000 else i.imm});"
        if n in ('ilhu', 'fsmbi', 'ila'): return f"{t} = {n}({h(i.imm)});"
        if n == 'iohl': return f"{t} = iohl({t}, {h(i.imm)});"
        if n in ('cflts', 'cfltu', 'csflt', 'cuflt'):
            s = (173 if n[0:3] == 'cfl' else 155) - i.imm
            if not 0 <= s <= 127: return g.unsupported(i)
            return f"{t} = {n}<{s}>({a});"
        if n[0] == 'l' or n[0:2] == 'st':
            ea = g.ea(i)
            if g.sc and i.pc in g.sc.store: return g.sc.store[i.pc]
            if n[0] == 's': return f"st(ls, {ea}, {t});"
            k = g.constant(i.pc)
            if k:
                g.const_loads += 1
                return f"{t} = K({', '.join(h(x) for x in k)});"
            return f"{t} = ld(ls, {ea});"
        if n in ('brsl', 'brasl'): return f"{t} = pref({g.addr(i.pc + 4)});"
        if n in ('dfa', 'dfs', 'dfm'): return f"{t} = {n}(c, {a}, {b});"
        if n in ('dfma', 'dfms', 'dfnms', 'dfnma'): return f"{t} = {n}(c, {a}, {b}, {t});"
        if n in ('fesd', 'frds'): return f"{t} = {n}(c, {a});"
        if n == 'fscrrd': return f"{t} = fscrrd(c);"
        if n == 'fscrwr': return f"fscrwr(c, {a});"
        if n in ('rdch', 'rchcnt'): return f"{t} = {n}(c, {i.ra});"
        if n == 'wrch': return f"wrch(c, {i.ra}, {g.W(i.rt) if g.sc else t});"
        if n == 'sync': return "fence();"
        if n == 'dsync': return "order();"                             # local store and channels of one SPU are one host thread here
        return g.unsupported(i)

    def unsupported(g, i):
        g.unhandled[i.name] += 1
        return None

    FLOAT = {'fa', 'fs', 'fm', 'fma', 'fms', 'fnms', 'fceq', 'fcmeq', 'cflts', 'cfltu', 'fesd'}
    def denormal_consts(g, blocks):
        """Registers that some instruction of the function sets to a constant with a denormal word. The compiler
        folds float operations on constants without flushing denormals, so those operands are made opaque."""
        out = set()
        den = lambda w: w & 0x7fffffff and not w & 0x7f800000
        for b in blocks:
            for i in g.blocks[b][0]:
                if i.name in ('il', 'ila', 'ilhu', 'ilh', 'iohl'):
                    v = {'ilhu': i.imm << 16, 'ilh': i.imm << 16 | i.imm}.get(i.name, i.imm)
                    if den(v) or i.name == 'iohl': out.add(i.rt)
                elif i.name == 'fsmbi' and i.imm: out.add(i.rt)
                elif i.pc in g.an.facts and i.name[0] == 'l':
                    if any(den(w) for w in g.constant(i.pc) or ()): out.add(i.rt)
        return out

    # ---- registers around calls, with what regflow.py knows
    def plan(g):
        """For every block: dirty (registers newer in host variables than in the context), lv (registers its code needs in host variables), and what its end does:
        pre (stored before leaving), keep (stays in host variables over the call although the context has an old value), reload (read back after the call)."""
        F, B = g.flow, g.blocks
        g.dirty, g.lv, g.pre, g.keep, g.reload = {}, {}, {}, {}, {}; g.wide, g.lvV, g.follow, g.mod, g.lazy = {}, {}, {}, {}, set()
        def wide(b):
            """Which registers stored at the end of b have to be stored whole: something behind it may read more of them than the first word."""
            ins, kind, s, cont = B[b]; i = ins[-1] if ins else None
            if kind in ('call', 'stop'):
                after = 0 if b in F.noreturn else F.liveV.get(cont, ALL); t = F.callee.get(b)
                if kind == 'stop' or i.pc in g.special_calls or i.name == 'bisled' or i.word & 0xc0000 and target(i) is None or (t is None and not F.compiled) or (t is not None and F.known(b) is None): return ALL
                return (F.pointer[1] | 2 if g.demand else ARGS | 2 | after) if t is None else F.USEV[t] | 2 | after
            if kind == 'bad' or (kind in ('cbi', 'bi', 'icond') and i.word & 0xc0000) or (kind in ('bi', 'icond') and (F.returns(b) and not g.normal_return(b) or i.name == 'iret')): return ALL
            o = F.at_returnV[b] | 2 if F.returns(b) else 2
            for x in s: o |= F.liveV.get(x, ALL)
            return o
        for f, blocks in g.funcs.items():
            own = set(blocks); dirty = {b: 0 for b in blocks}; work = list(blocks); lazy = set()
            def end(b, m):
                """(pre, keep, reload mask, blocks of this function that follow, dirty registers there)"""
                ins, kind, s, cont = B[b]; i = ins[-1] if ins else None
                if kind in ('call', 'stop'):
                    after = 0 if b in F.noreturn else F.live.get(cont, ALL); t = F.callee.get(b)
                    if kind == 'stop' or i.pc in g.special_calls or i.name == 'bisled' or i.word & 0xc0000 and target(i) is None or (t is None and not F.compiled): pre, mod = m, ALL
                    elif t is None: pre, mod = m & (F.pointer[0] | 2 if g.demand else ARGS | 2 | after & CLOBBERED), CLOBBERED
                    elif F.known(b) is None: pre, mod = m, ALL
                    else: mod = F.MOD[t]; pre = m & (F.USE[t] | 2 | after & mod & ~F.KILL[t])
                    if cont not in own or b in F.noreturn: return m if kind == 'stop' or pre == m else m & (pre | after), 0, 0, [], 0
                    keep = m & ~pre & ~mod & after; return pre, keep, mod, [cont], keep
                pre = 0
                if kind == 'bad' or (kind in ('bi', 'icond') and (F.returns(b) and not g.normal_return(b) or i.name == 'iret')): pre = m
                elif F.returns(b): pre = m & (F.at_return[b] | 2)
                if kind in ('cbi', 'bi', 'icond') and i.word & 0xc0000: pre = m        # interrupts are enabled: the handler may run, and the function go on from the context
                # ... at a known place of this function, where it is entered again and reads what its code needs from there on (lv), and nothing else: those of the
                # changed registers are stored, and the stack pointer for the handler. (Storing all of them made every one of them needed in host variables on all ways
                # that lead here, so they were read back after every call before: 48 registers after a call in PB.Geometry's loop over the draws.)
                if LAZY and kind == 'cbi' and i.word & 0xc0000 and s[0] in own: lazy.add(b); return m & 2, 0, 0, [s[0]], m
                for x in s:
                    if x not in own: pre |= m & (F.live.get(x, ALL) | 2)
                return pre, 0, 0, [x for x in s if x in own], m
            ends = {}
            while work:
                b = work.pop(); ends[b] = e = end(b, dirty[b] | F.df[b])
                for x in e[3]:
                    if e[4] & ~dirty[x]: dirty[x] |= e[4]; work.append(x)
            use = {}
            for b in blocks:
                u = d = 0
                for i in g.insns(b): u |= MASK(uses(i)) & ~d; d |= MASK(defs(i))
                use[b] = u
            lv = {b: 0 for b in blocks}; pred = collections.defaultdict(list)
            for b in blocks:
                for x in ends[b][3]: pred[x].append(b)
            work = list(reversed(blocks))
            while work:
                b = work.pop(); pre, keep, mod, follow, _ = ends[b]; o = pre
                for x in follow: o |= lv[x] & ~mod
                n = use[b] | (o & ~F.df[b])
                if n != lv[b]: lv[b] = n; work += pred[b]
            for b in blocks:
                pre, keep, mod, follow, _ = ends[b]; g.dirty[b], g.lv[b], g.pre[b], g.keep[b] = dirty[b], lv[b], pre, keep
                if b in lazy: g.pre[b] = (dirty[b] | F.df[b]) & (lv[follow[0]] | 2)
                g.reload[b] = lv[follow[0]] & mod if mod and follow else 0; g.follow[b], g.mod[b], g.wide[b] = follow, mod, wide(b)
            g.lazy |= lazy
        # At a return, a register that came back from the frame needs no store if nothing in the procedure stored another value of it.
        flushed = {p: 0 for p in F.procs}
        for p in F.procs:
            for b in F.body[p]:
                if not F.returns(b): flushed[p] |= g.pre[b]
                else:
                    for x in B[b][2]:
                        if g.owner.get(x) != g.owner[b]: flushed[p] |= (g.dirty[b] | F.df[b]) & (F.live.get(x, ALL) | 2)
        # ... and nothing in what it calls: a callee stores it at its return only if one of its own callers may read it.
        again = True; left = {p: 0 for p in F.procs}                   # left: registers whose place in the context may hold something else after the procedure
        while again:
            again = False
            for p in F.procs:
                o = flushed[p]; always = ALL
                for b in F.body[p]:
                    t = F.known(b) if b in F.callee else None
                    if t is not None: o |= left[t]
                    if F.returns(b): always &= g.pre[b] & g.wide[b]            # (stored whole: a first word alone does not bring the register back)
                flushed[p] = o; o &= ~always & ALL
                if o != left[p]: left[p] = o; again = True
        g.skip = {}; g.left = left
        for b in B:
            if F.returns(b) and g.normal_return(b) and not B[b][0][-1].word & 0xc0000:
                o = 0
                for p in F.inside[b]: o |= flushed[p]
                g.skip[b] = g.pre[b] & F.returned(b) & ~o & ~2; g.pre[b] &= ~g.skip[b]
        g.word = {p: ALL for p in F.procs}                              # registers whose first word at least is stored at every return
        for p in F.procs:
            for b in F.body[p]:
                if F.returns(b): g.word[p] &= g.pre[b]
        if g.demand: g.needs()
        else: g.lvV = g.lv

    def needs(g):
        """What the code of every block needs in host variables (lv, and lvV: whole), now that it is known what is stored where; with that, the saves that can go."""
        F, B, D = g.flow, g.blocks, g.demand
        while True:
            dead = set()
            for f, blocks in g.funcs.items():
                pred = collections.defaultdict(list); lv = {b: (0, 0) for b in blocks}; work = list(blocks); queued = set(blocks); own = set(blocks)
                for b in blocks:
                    for x in g.follow[b]: pred[x].append(b)
                def end(b):
                    kind, s = B[b][1], B[b][2]
                    if b in g.lazy: x = lv[g.follow[b][0]]; return x[0] | 2, x[1] | 2
                    l = g.pre[b] if kind != 'bad' else g.dirty[b] | F.df[b]; v = l & g.wide[b]
                    for x in g.follow[b]: l |= lv[x][0] & ~g.mod[b]; v |= lv[x][1] & ~g.mod[b]
                    return l | v, v
                while work:
                    b = work.pop(); queued.discard(b); n = D.back(b, *end(b))
                    if n != lv[b]:
                        lv[b] = n
                        for q in pred[b]:
                            if q not in queued: queued.add(q); work.append(q)
                for b in blocks:
                    g.lv[b], g.lvV[b] = lv[b]; follow, mod = g.follow[b], g.mod[b]
                    if follow and mod: g.reload[b] = lv[follow[0]][0] & mod
                    L, V = end(b)
                    for r, always, full, word, pc in reversed(D.eff[b]):
                        if r:
                            if not (L | V) & r: dead.add(pc)
                            a = full if V & r else word if L & r else (0, 0); L = L & ~r | a[0]; V = V & ~r | a[1]
                        L |= always[0]; V |= always[1]
            if not DROP or not D.drop(dead): break
        for b in g.lazy: x = g.follow[b][0]; g.pre[b] = (g.dirty[b] | F.df[b]) & (g.lv[x] | 2); g.wide[b] = g.lvV[x] | 2

    def by_hand(g, pc, cont):
        """The check of a call made by hand (find_manual). The callee reads $0 (it stores it in its frame), so the context holds the newest value here."""
        return f"if ((spu_word0(c.r[0]) & 0x3fffc) != {g.addr(cont)}) [[unlikely]] spu_fatal(c, {g.addr(pc)}, \"the return address made by hand is not the one behind this branch\");"

    def normal_return(g, b): return bool(g.flow.inside[b]) and all(g.flow.normal[p] for p in g.flow.inside[b])

    def emit_function(g, f, out):
        if g.flow:
            pcs = g.guards(f)
            if not pcs: return g.emit_flow(f, out)
            g.guarded = pcs; at = sorted({g.an.facts[a][1] for a in pcs if g.constant(a)}); same = []
            for ea in at: a = next(a for a in pcs if g.an.facts[a][1] == ea); same.append(f"differs(ls, {h(ea)}, K({', '.join(h(x) for x in g.constant(a))}))")
            check = "V d = " + "; d = or_(d, ".join(f"{x}{')' if k else ''}" for k, x in enumerate(same)) + ";"
            g.emit_flow(f, out, f"  {{ {check} if (!all_zero(d)) [[unlikely]] {{ [[clang::musttail]] return g_{f:05x}(c, ls, pc); }} }} // are its tables as they were in the file?" if at else None)
            g.guarded = frozenset()
            if at: g.emit_flow(f, out, None, 'g'); g.general.append(f)
            return
        p, an = g.p, g.an
        blocks = g.funcs[f]
        own = set(blocks)
        B = g.blocks
        g.opaque = g.denormal_consts(blocks); know = g.constants(f)
        use, df = {}, {}
        for b in blocks:
            u = d = 0
            for i in g.insns(b):
                u |= MASK(uses(i)) & ~d; d |= MASK(defs(i))
            use[b], df[b] = u, d
        # Registers possibly newer in locals than in the context, at block entry.
        dirty = {b: 0 for b in blocks}
        edges = {b: [s for s in B[b][2] if s in own] for b in blocks}
        work = list(blocks)
        while work:
            b = work.pop()
            o = dirty[b] | df[b]
            for s in edges[b]:
                if o & ~dirty[s]: dirty[s] |= o; work.append(s)
        def leaves(b):
            ins, kind, s, cont = B[b]
            return kind in ('call', 'stop', 'bi', 'icond', 'table', 'halt', 'bad') or any(x not in own for x in s) or \
                (kind == 'cbi' and ins[-1].word & 0xc0000)
        end_use = {b: (dirty[b] | df[b]) if leaves(b) else 0 for b in blocks}
        live = {b: 0 for b in blocks}
        pred = collections.defaultdict(list)
        for b in blocks:
            for s in edges[b]: pred[s].append(b)
        work = list(reversed(blocks))
        while work:
            b = work.pop()
            o = end_use[b]
            for s in edges[b]: o |= live[s]
            n = use[b] | (o & ~df[b])
            if n != live[b]: live[b] = n; work += pred[b]
        entries = [b for b in blocks if b in g.enterable]
        regs = 0
        for b in blocks: regs |= use[b] | df[b] | live[b]
        w = out.append
        w(f"KZ_SPU_CC uint32_t f_{f:05x}(SpuContext& c, uint8_t* ls, uint32_t pc) {{")
        if regs: w("  V " + ", ".join(f"r{r}" for r in bits(regs)) + ";")
        if p.pic: w("  const uint32_t B = c.bias;")
        others = [e for e in entries if e != f]
        key = "(pc - B)" if p.pic else "pc"
        if others:
            w(f"  if ({key} != {h(f)}) [[unlikely]] switch ({key}) {{")
            for e in others: w(f"    case {h(e)}: goto E_{e:05x};")
            w("  }")
        else: w("  (void)pc;")
        def flush(m): return " ".join(f"c.r[{r}] = r{r};" for r in bits(m))
        def jump(t, m):
            """Transfer to link address t with dirty registers m."""
            if t in own: return f"goto L_{t:05x};"
            fl = flush(m)
            if t in g.owner: return f"{{ {fl} [[clang::musttail]] return f_{g.owner[t]:05x}(c, ls, {g.addr(t)}); }}"
            return f"{{ {fl} return {g.addr(t)}; }}"
        def stub(e):
            w(f"E_{e:05x}: " + " ".join(f"r{r} = c.r[{r}];" for r in bits(live[e])) + f" goto L_{e:05x};")
        def resume(cont):
            if cont in own: w(f"  goto E_{cont:05x};")
            else: w(f"  return {g.addr(cont)};")
        w(f"  goto E_{f:05x};")
        for e in entries: stub(e)
        for b in blocks:
            ins, kind, s, cont = B[b]
            w(f"L_{b:05x}:;")
            m = dirty[b] | df[b]
            plain = set(); g.est = {}; g.facts = dict(know.get(b, {}))
            last = ins[-1] if ins else None
            body = ins if kind in ('fall', 'bad') else ins[:-1]
            g.emit_body(body, plain, w)
            if kind == 'bad':
                w(f"  {flush(m)} spu_fatal(c, {g.addr(ins[-1].pc + 4 if ins else b)}, \"undecodable instruction\");")
                continue
            if kind == 'fall': w("  " + jump(s[0], m)); continue
            i, pc = last, last.pc
            w(f"  // {pc:05x} {text(i)}")
            if g.polls(b, ins, s): w("  poll();")
            inten = i.word & 0xc0000
            if kind == 'br': w("  " + jump(s[0], m))
            elif kind == 'cond':
                v = f"w0(r{i.rt})" if i.name in ('brz', 'brnz') else f"h1(r{i.rt})"
                w(f"  if ({v} {'==' if i.name.endswith('hz') or i.name == 'brz' else '!='} 0) {jump(s[0], m)}")
                w("  " + jump(s[1], m))
            elif kind == 'halt':
                arg = f"r{i.ra}, " + (str(i.imm) if i.form == 'ri10' else f"r{i.rb}")
                w(f"  if ({i.name}({arg})) [[unlikely]] {{ {flush(m)} return spu_halt(c, {g.addr(pc)}); }}")
                w("  " + jump(s[0], m))
            elif kind == 'cbi':
                if inten == 0x80000: w("  c.int_enabled = 0;")
                if inten == 0x40000:
                    w(f"  c.int_enabled = 1; if (c.int_pending) [[unlikely]] {{ {flush(m)} return spu_interrupts_enabled(c, {g.addr(s[0])}); }}")
                w("  " + jump(s[0], m))
            elif kind == 'table':
                w(f"  {{ uint32_t t = w0(r{i.ra}) & 0x3fffc; switch (t{' - B' if p.pic else ''}) {{")
                for x in s: w(f"    case {h(x)}: {jump(x, m)}")
                w(f"  }} {flush(m)} return t; }}")
            elif kind == 'bi':
                if i.name == 'iret': w(f"  {{ {flush(m)} uint32_t t = c.srr0 & 0x3fffc;")
                else: w(f"  {{ uint32_t t = w0(r{i.ra}) & 0x3fffc; {flush(m)}")
                if inten == 0x80000: w("    c.int_enabled = 0;")
                if inten == 0x40000: w("    c.int_enabled = 1; if (c.int_pending) [[unlikely]] return spu_interrupts_enabled(c, t);")
                w("    return t; }")
            elif kind == 'icond' and i.name == 'bi':
                w(f"  {{ uint32_t t = w0(r{i.ra}) & 0x3fffc; if (t == {g.addr(s[0])}) {jump(s[0], m)} {flush(m)} return t; }}")
            elif kind == 'icond':
                v = f"w0(r{i.rt})" if i.name in ('biz', 'binz') else f"h1(r{i.rt})"
                w(f"  if ({v} {'==' if i.name in ('biz', 'bihz') else '!='} 0) {{")
                if inten == 0x80000: w("    c.int_enabled = 0;")
                if len(s) > 1:
                    if inten == 0x40000:
                        w(f"    c.int_enabled = 1; if (c.int_pending) [[unlikely]] {{ {flush(m)} return spu_interrupts_enabled(c, {g.addr(s[1])}); }}")
                    w("    " + jump(s[1], m))
                else:
                    w(f"    uint32_t t = w0(r{i.ra}) & 0x3fffc; {flush(m)}")
                    if inten == 0x40000: w("    c.int_enabled = 1; if (c.int_pending) [[unlikely]] return spu_interrupts_enabled(c, t);")
                    w("    return t;")
                w("  }")
                w("  " + jump(s[0], m))
            elif kind == 'stop':
                sig = i.imm if i.name == 'stop' else 0x3fff
                w(f"  {flush(m)} {{ uint32_t n = spu_stop(c, {h(sig)}, {g.addr(pc)}, {g.addr(cont)}); if (n != {g.addr(cont)}) return n; }}")
                resume(cont)
            elif kind == 'call':
                if pc in GENERATED_CALLS.get(p.name, ()):
                    w(f"  r{i.rt} = pref({g.addr(pc + 4)});")
                    words, at = generated_words(p, GENERATED_CALLS[p.name][pc])
                    m2 = m
                    for x, q in zip(words, at):
                        j = decode(x, q); assert j and j.name in ('stqa', 'lqa'), hex(x)
                        g.emit_insn(j, set(), w)
                    w(f"  {flush(m)}"); resume(cont); continue
                if i.name == 'bisled':
                    g.unsupported(i); w(f"  {flush(m)} spu_fatal(c, {g.addr(pc)}, \"unhandled bisled\");"); continue
                if i.name == 'bisl':
                    w(f"  {{ uint32_t t = w0(r{i.ra}) & 0x3fffc; r{i.rt} = pref({g.addr(cont)}); {flush(m)}")
                    if inten == 0x80000: w("    c.int_enabled = 0;")
                    if inten == 0x40000: w("    c.int_enabled = 1; if (c.int_pending) [[unlikely]] return spu_interrupts_enabled(c, t);")
                    call = f"spu_call_indirect(c, ls, t, {g.addr(cont)})"
                else:
                    t = target(i)
                    if pc in g.manual: w(f"  {{ {flush(m)} {g.by_hand(pc, cont)}")
                    else: w(f"  {{ r{i.rt} = pref({g.addr(cont)}); {flush(m)}")
                    if t in g.owner: call = f"spu_call(c, ls, &f_{g.owner[t]:05x}, {g.addr(t)}, {g.addr(cont)})"
                    else: call = f"spu_call_indirect(c, ls, {g.addr(t)}, {g.addr(cont)})"
                w(f"    uint32_t n = {call}; if (n != {g.addr(cont)}) [[unlikely]] return n; }}")
                resume(cont)
        w("}\n")

    def guards(g, f):
        """Loads of whole constants from .data in a function with a loop that calls nothing: the sound programs' filters keep the control words of their shuffles and their factors there, where nothing
        says that they never change. The function is written out twice: f_ takes them for constants and compares them first, once a call; g_ takes nothing for granted, and runs when they differ."""
        if not GUARDS or not g.an.loops or not SCALAR or POISON or STEPS or VERIFY: return frozenset() # (loops: only the programs written that way)
        B, blocks = g.blocks, g.funcs[f]; own = set(blocks)
        if any(B[b][1] in ('call', 'stop', 'halt', 'bad') for b in blocks) or not any(x <= b for b in blocks for x in B[b][2] if x in own): return frozenset()
        lo, hi = g.p.base, g.p.base + len(g.p.image); out = set()
        for b in blocks:
            for i in g.insns(b):
                x = g.an.facts.get(i.pc)
                if x and i.name in ("lqa", "lqr", "lqd", "lqx") and x[0] == "abs" and lo <= x[1] and x[1] + 16 <= hi and x[1] not in g.stored and g.constant(i.pc) is None: out.add(i.pc)
        return frozenset(out)

    def emit_flow(g, f, out, check=None, letter='f'):
        p, F, B, blocks = g.p, g.flow, g.blocks, g.funcs[f]
        twice = pairs.loop_of(g, f) if letter == 'f' and PAIRS and SCALAR and not (POISON or STEPS or VERIFY or p.pic) and any(b in B[b][2] for b in blocks) else (None, '')
        if twice[0]:
            for x in twice[0]: out.append(x)
            g.twice.append((f, twice[1]))
        own = set(blocks); g.opaque = g.denormal_consts(blocks); know = g.know[f] if f in g.know and not g.guarded else g.constants(f); real = out.append; body = []; w = body.append; temps = []; g.sc = None
        regs = 0
        for b in blocks: regs |= F.df[b] | g.lv[b] | (MASK(sum((uses(i) for i in g.insns(b)), ())))
        w(f"KZ_SPU_CC uint32_t {letter}_{f:05x}(SpuContext& c, uint8_t* ls, uint32_t pc) {{")
        if check: w(check)
        # (With companions many of the 16-byte variables are never set, because nothing reads them in the end: the compiler takes an operation on a variable without a value for a place that is
        # never reached, so they get one. It costs nothing, as what is not read is not computed.)
        if regs: w("  V " + ", ".join(f"r{r}{{}}" if SCALAR else f"r{r}" for r in bits(regs)) + ";")
        if regs and SCALAR: w("  uint32_t " + ", ".join(f"s{r} = 0" for r in bits(regs)) + ";")
        slot = len(body)
        if p.pic: w("  const uint32_t B = c.bias;")
        entries = [b for b in blocks if b in g.enterable]; others = [e for e in entries if e != f]; key = "(pc - B)" if p.pic else "pc"
        if others:
            w(f"  if ({key} != {h(f)}) [[unlikely]] switch ({key}) {{")
            for e in others: w(f"    case {h(e)}: goto E_{e:05x};")
            w("  }")
        else: w("  (void)pc;")
        if twice[0]: w(f"  if ({'pc == ' + h(f) + ' && ' if others else ''}two_{f:05x}(c, ls)) return cw(c.r[0]) & 0x3fffc;")
        def flush(m, whole=ALL):
            if not SCALAR: return " ".join(f"c.r[{r}] = r{r};" for r in bits(m))
            return " ".join(f"c.r[{r}] = r{r};" if whole >> r & 1 else f"c.r[{r}] = poison(); pw(c.r[{r}], s{r});" if POISON else f"pw(c.r[{r}], s{r});" for r in bits(m))
        def load(m, whole=ALL):
            if not SCALAR: return " ".join(f"r{r} = c.r[{r}];" for r in bits(m))
            return " ".join((f"r{r} = c.r[{r}];" if whole >> r & 1 else f"r{r} = poison();" if POISON else "") + f" s{r} = cw(c.r[{r}]);" for r in bits(m))
        junk = lambda m: " ".join((f"c.r[{r}] = " if CLOBBERED >> r & 1 else "") + f"r{r} = poison();" + (f" s{r} = 0xDEADBEE5u;" if SCALAR else "") for r in bits(m & regs)) + " " if POISON else "" # (a saved register's place in the context is left alone, as it is without --poison)
        resumed = {x for b in blocks if B[b][0] and B[b][0][-1].word & 0xc0000 and B[b][1] in ('cbi', 'icond') for x in B[b][2]} # after an interrupt
        conts = {B[b][3] for b in blocks if b in F.callee and F.known(b) is not None and b not in F.noreturn}
        def stub(e):
            if POISON and e != f and e not in resumed and (e in F.refused or e in conts and e not in F.outside): w(f"E_{e:05x}: spu_fatal(c, {g.addr(e)}, \"entered in the middle of a function\");"); return
            w(f"E_{e:05x}: {load(g.lv[e], g.lvV[e])} goto L_{e:05x};")
        w(f"  goto E_{f:05x};")
        for e in entries: stub(e)
        back_at_end = ALL if POISON and not DROP else 0                 # registers that every return of this function has in host variables, as they were at its entry
        for b in blocks if back_at_end else ():
            if F.returns(b): back_at_end &= (g.dirty[b] | F.df[b]) & F.returned(b) if b in g.skip else 0
            elif any(x not in own for x in B[b][2]) or b in F.noreturn: back_at_end = 0
        for b in blocks:
            ins, kind, s, cont = B[b]; m = g.dirty[b] | F.df[b]; pre = g.pre[b]; plain = set(); g.est = {}; g.facts = dict(know.get(b, {}))
            if SCALAR:
                g.sc = g.plans[b]; temps += g.sc.temps
            w(f"L_{b:05x}:;"); g.emit_body(ins if kind in ('fall', 'bad') else ins[:-1], plain, w)
            def jump(t):
                if t in own: return f"goto L_{t:05x};"
                need, full = F.live.get(t, ALL) | 2, F.liveV.get(t, ALL) | 2
                if POISON and t in g.owner:
                    if g.lv[t] & ~need or g.lvV[t] & ~full: print(f"{p.name} {b:05x}: {t:05x} reads more than the jump to it stores: {bits(g.lv[t] & ~need)}, whole {bits(g.lvV[t] & ~full & ~(g.lv[t] & ~need))}; changed here {bits((g.lv[t] & ~need | g.lvV[t] & ~full) & m)}", file=sys.stderr)
                    if not DROP: need |= SAVED; full |= SAVED           # (whole, as at a return, for the callers' check)
                fl = flush(m & need, full)
                if t in g.owner: return f"{{ {fl} [[clang::musttail]] return f_{g.owner[t]:05x}(c, ls, {g.addr(t)}); }}"
                return f"{{ {flush(m)} return {g.addr(t)}; }}"
            if kind == 'bad': w(f"  {flush(m)} spu_fatal(c, {g.addr(ins[-1].pc + 4 if ins else b)}, \"undecodable instruction\");"); continue
            if kind == 'fall': w("  " + jump(s[0])); continue
            i = ins[-1]; pc = i.pc; inten = i.word & 0xc0000
            w(f"  // {pc:05x} {text(i)}")
            if g.polls(b, ins, s): w("  poll();")
            whole = g.wide[b]; ret = flush(pre, whole); back = load(g.reload[b], g.lvV[cont]) if cont in own else ''
            if POISON and b in g.skip: ret = "".join("" if DROP else f"same(c, r{r}, c.r[{r}], {g.addr(pc)}, \"${r} not stored at a return\"); " for r in bits(g.skip[b])) + ret + junk(m & ~pre & ~g.skip[b] & ~F.returned(b))
            # A register that is back at a return but that no caller reads from the context is not stored there, or only its first word. Here it is, whole, for the callers' check; they put
            # garbage there after it.
            if POISON and b in g.skip and not DROP: ret += " " + flush(m & F.returned(b) & ~(pre & whole) & ~g.skip[b] & SAVED)
            def leave(t):                                              # bi, iret
                if inten == 0x80000: w("    c.int_enabled = 0;")
                if inten == 0x40000: w(f"    c.int_enabled = 1; if (c.int_pending) [[unlikely]] return spu_interrupts_enabled(c, {t});")
            if kind == 'br': w("  " + jump(s[0]))
            elif kind == 'cond':
                v = g.W(i.rt) if i.name in ('brz', 'brnz') else f"({g.W(i.rt)} & 0xffff)"
                w(f"  if ({v} {'==' if i.name.endswith('hz') or i.name == 'brz' else '!='} 0) {jump(s[0])}"); w("  " + jump(s[1]))
            elif kind == 'halt':
                arg = f"{g.W(i.ra)}, " + (str(i.imm) if i.form == 'ri10' else g.W(i.rb))
                w(f"  if ({i.name}({arg})) [[unlikely]] return spu_halt(c, {g.addr(pc)});"); w("  " + jump(s[0]))
            elif kind == 'cbi':
                if inten == 0x40000 and b in g.lazy and SCALAR: w(f"  c.int_enabled = 1; if (c.int_pending) [[unlikely]] {{ {ret} return spu_interrupts_enabled(c, {g.addr(s[0])}); }}")
                elif inten == 0x80000 and b in g.lazy and SCALAR: w("  c.int_enabled = 0;")
                elif inten: w(f"  {{ {ret}"); leave(g.addr(s[0])); w("  }")
                w("  " + jump(s[0]))
            elif kind == 'table':
                for x in g.switch(i, s): w(x if isinstance(x, str) else f"    case {h(x[1])}: {jump(x[0])}")
            elif kind == 'bi':
                w("  { uint32_t t = " + ("c.srr0" if i.name == 'iret' else g.W(i.ra)) + f" & 0x3fffc; {ret}"); leave("t"); w("    return t; }")
            elif kind == 'icond' and i.name == 'bi': w(f"  {{ uint32_t t = {g.W(i.ra)} & 0x3fffc; if (t == {g.addr(s[0])}) {jump(s[0])} {ret} return t; }}")
            elif kind == 'icond':
                v = g.W(i.rt) if i.name in ('biz', 'binz') else f"({g.W(i.rt)} & 0xffff)"
                w(f"  if ({v} {'==' if i.name in ('biz', 'bihz') else '!='} 0) {{")
                if len(s) > 1:
                    if inten: w(f"    {flush(m)}"); leave(g.addr(s[1]))
                    w("    " + jump(s[1]))
                else: w(f"    uint32_t t = {g.W(i.ra)} & 0x3fffc; {ret}"); leave("t"); w("    return t;")
                w("  }"); w("  " + jump(s[0]))
            elif kind == 'stop':
                sig = i.imm if i.name == 'stop' else 0x3fff
                w(f"  {flush(pre, whole)} {{ uint32_t n = spu_stop(c, {h(sig)}, {g.addr(pc)}, {g.addr(cont)}); if (n != {g.addr(cont)}) return n; }}")
                w(f"  {back} goto L_{cont:05x};" if cont in own and b not in F.noreturn else f"  return {g.addr(cont)};")
            elif kind == 'call':
                assert pc not in g.special_calls
                if i.name == 'bisled': g.unsupported(i); w(f"  {flush(m)} spu_fatal(c, {g.addr(pc)}, \"unhandled bisled\");"); continue
                t = F.callee.get(b); known = F.known(b); check = 0
                if i.name == 'bisl':
                    w(f"  {{ uint32_t t = {g.W(i.ra)} & 0x3fffc; r{i.rt} = pref({g.addr(cont)});{f' s{i.rt} = {g.addr(cont)};' if SCALAR else ''} {flush(pre, whole)}"); leave("t")
                    call = f"spu_call_indirect(c, ls, t, {g.addr(cont)})"
                else:
                    w(f"  {{ {flush(pre, whole)} {g.by_hand(pc, cont)}" if pc in g.manual else f"  {{ r{i.rt} = pref({g.addr(cont)});{f' s{i.rt} = {g.addr(cont)};' if SCALAR else ''} {flush(pre, whole)}"); t2 = target(i)
                    if t2 not in g.owner: call = f"spu_call_indirect(c, ls, {g.addr(t2)}, {g.addr(cont)})"
                    else: call = f"spu_call{'_flow' if known is not None else ''}(c, ls, &f_{g.owner[t2]:05x}, {g.addr(t2)}, {g.addr(cont)})"
                    if POISON and known is not None:
                        check = F.touched(known) & F.keeps[known] & (0 if b in F.noreturn or DROP else F.live.get(cont, ALL)); w("    " + junk(m & ~pre & ~g.keep[b]) + " ".join(f"const V s{r} = c.r[{r}];" for r in bits(check)))
                w(f"    uint32_t n = {call}; if (n != {g.addr(cont)}) [[unlikely]] return n;")
                if check: w("    " + " ".join(f"same(c, s{r}, c.r[{r}], {g.addr(pc)}, \"${r} changed over a call\");" for r in bits(check)))
                if check & g.left.get(known, 0) & back_at_end & ~2: w("    " + " ".join(f"{{ const uint32_t n = cw(c.r[{r}]); c.r[{r}] = poison(); pw(c.r[{r}], n); }}" if g.word[known] >> r & 1 else f"c.r[{r}] = poison();" for r in bits(check & g.left[known] & back_at_end & ~2)))
                if b in F.noreturn or cont not in own: w(f"  }} return {g.addr(cont)};"); continue
                if POISON and known is not None: w("    " + junk(F.MOD[known] & ~F.live.get(cont, ALL)))
                w(f"  }} {back} goto L_{cont:05x};")
        w("}\n"); g.sc = None
        for t in ('uint32_t', 'uint64_t'):
            names = [n for k, n in temps if k == t]
            if names: body.insert(slot, f"  {t} " + ", ".join(n + " = 0" for n in names) + ";")
        for x in body: real(x)

    # ---- float runs
    # An exact float instruction checks its result for the SPU's extended range and turns -0 into +0. Both can wait: in a run of instructions without
    # side effects the plain host operations are done first, and the numbers floatrun.py has picked are looked at once, at the end. If one is out of range, everything
    # that depends on the run's float results is computed again with the exact forms. -0 only has to go where something looks at the bits.
    BARRIER = {'rdch', 'rchcnt', 'wrch', 'sync', 'dsync', 'dfa', 'dfs', 'dfm', 'dfma', 'dfms', 'dfnms', 'dfnma', 'fesd', 'frds', 'fscrrd', 'fscrwr'}
    ANY_ZERO = FAST | set(COMPARE) | {'cflts', 'cfltu'}                # -0 and +0 are the same to these
    LONGEST = 40                                                       # float instructions in a run: their inputs stay live until the check
    def emit_body(g, body, plain, w):
        run, tainted, floats, length = [], set(), 0, 0
        def close():
            nonlocal run, tainted, floats, length
            if floats < 2:
                for i in run: g.emit_insn(i, plain, w); advance(g.facts, i, g.constant)
            elif run: g.emit_run(run, plain, w)
            run, tainted, floats, length = [], set(), 0, 0
        for i in body:
            u = set(uses(i)); load = i.name in ('lqd', 'lqx', 'lqa', 'lqr')
            if i.name in g.BARRIER or ((i.name in STORES or load) and u & tainted) or (i.name in FAST and length >= g.LONGEST): close()
            if i.name in g.BARRIER: g.emit_insn(i, plain, w); advance(g.facts, i, g.constant); continue
            run.append(i)
            if i.name in FAST or i.name in COMPARE: floats += 1; length += i.name in FAST; tainted |= set(defs(i))
            elif u & tainted: tainted |= set(defs(i))
            else: tainted -= set(defs(i))
        close()

    def constants(g, f):
        """What is known about the registers at the start of every block of function f, whatever way leads there: constants, masks, sizes of numbers (floatrun.py)."""
        blocks = g.funcs[f]; own = set(blocks); p, F = g.p, g.flow
        open_ = {f} | (g.an.taken | set(g.extra)) & own
        for b, (ins, kind, s, cont) in g.blocks.items():
            if kind in ('cbi', 'icond') and ins[-1].word & 0xc0000: open_ |= set(s) & own
            if F is None and cont is not None and cont in own and kind != 'halt': open_.add(cont)
        if p.name in GENERATED_CALLS: return {}
        into = {b: {} for b in open_}; work = list(open_)
        while work:
            b = work.pop(); st = dict(into[b]); ins, kind, s, cont = g.blocks[b]
            for i in ins: advance(st, i, g.constant)
            nxt = [x for x in s if x in own]
            if kind == 'call' and cont in own and F is not None:
                t = F.known(b)
                if t is None: st = {}
                else:
                    for q in [q for q in st if F.MOD[t] >> q & 1]: del st[q]
                nxt = [cont]
            elif kind == 'stop': st, nxt = {}, [cont] if cont in own else []
            elif kind == 'halt': nxt = [x for x in s if x in own]
            for x in nxt:
                if x in open_: continue
                old = into.get(x)
                if old is None: new = dict(st)
                else:
                    new = {}
                    for q, v in old.items():
                        y = st.get(q)
                        if y is None: continue
                        if y == v: new[q] = v
                        elif is_mask(y) and is_mask(v): new[q] = ('m',)
                        elif bound(y) is not None and bound(v) is not None: new[q] = ('b', max(bound(y), bound(v)))
                if new != old: into[x] = new; work.append(x)
        return into

    def emit_run(g, run, plain, w):
        plan = Plan(run, g.facts, g.constant); bars = min(3, max(1, (len(plan.checks) + 3) // 5))
        w("  { " + " ".join(f"__m128 over{k} = none();" for k in range(bars)) if plan.checks else "  {")
        looks = 0
        def look(v):
            nonlocal looks
            looks += 1; k = (looks - 1) % bars; return f"over{k} = look(over{k}, {v});"
        for kind, r in sorted(plan.checks):
            if kind == 'r': w(f"  hide(r{r}); {look(f'r{r}')}" if r in g.opaque else f"  {look(f'r{r}')}")
        num = {}                                                       # register -> its newest first word, where that needs no second look
        cur, raw, taint, redo, n = {}, set(), {}, [], 0                # register -> its newest value; values that may be -0; values to compute again
        def name(r, any_zero, zero="nz"):
            v = cur.get(r, f"r{r}"); return v if any_zero or v not in raw else f"{zero}({v})"
        for k, i in enumerate(run):
            if g.demand and i.pc in g.demand.dropped: w(f"  // {i.pc:05x} {text(i)} (only saved for the caller, who keeps it)"); continue
            before = sum(g.unhandled.values()); e = g.expr(i, plain)
            assert sum(g.unhandled.values()) == before, i.name
            host = i.name in FAST or k in plan.fast
            if i.name in g.FLOAT:
                for r in sorted(set(uses(i)) & g.opaque): w(f"  hide({cur.get(r, f'r{r}')});")
            def word(r, zero="nz"): return num[r] if r in num else f"w0({name(r, False, zero)})" if r in cur else f"s{r}"
            def put(s, names, zero="nz"): return re.sub(r"\b([rs])(\d+)\b", lambda m: (names[int(m.group(2))] if int(m.group(2)) in names else name(int(m.group(2)), False, zero)) if m.group(1) == 'r' else word(int(m.group(2)), zero), s)
            for x in g.sc.before.get(i.pc, ()) if g.sc else ():        # numbers kept for later in the block
                w("  " + put(x, {}))
                if any(cur.get(int(r)) in taint for r in re.findall(r"\b[rs](\d+)\b", x)): redo.append(put(x, {}, 'pz'))
            names = {r: name(r, i.name in g.ANY_ZERO) for r in uses(i)}; tail = f"  // {i.pc:05x} {text(i)}"
            if not e: w("  " + tail)
            elif not defs(i): w("  " + put(e, names) + tail)
            else:
                rhs = e.split(' = ', 1)[1]; t = f"t{n}"; n += 1; hit = host or any(cur.get(r) in taint for r in uses(i))
                see = " " + look(t) if ('t', k) in plan.checks else ""
                if host: w(f"  V {t} = {i.name}_x{put(rhs, names)[len(i.name):-1]};{see}{tail}")
                else: w(f"  V {t} = {put(rhs, names)}{see}{tail}")
                if i.name in FAST: raw.add(t)
                if hit: taint[t] = i.pc; redo.append(f"{t} = {put(rhs, {r: name(r, False, 'pz') for r in uses(i)}, 'pz').rstrip(';')};")
                d = defs(i)[0]; x = g.companion(i) if g.sc else None   # always by this way where there is one: demand.py takes that for granted
                if x:
                    w(f"  {'' if hit else 'const '}uint32_t u{n} = {put(x, {})};")
                    if hit: redo.append(f"u{n} = {put(x, {}, 'pz')};")
                    num[d] = f"u{n}"
                else: num.pop(d, None)
                cur[d] = t
            advance(g.facts, i, g.constant)
            for r in defs(i):
                plain.discard(r)
                if i.name in PLAIN_MASK: plain.add(r)
        last = sorted((r, v) for r, v in cur.items() if v in raw)      # the registers leave the run without -0
        if last: w("  V " + ", ".join(f"q{r} = nz({v})" for r, v in last) + ";")
        if plan.checks:
            w(f"  if (beyond<{plan.K}>({'both(' * (bars - 1) + 'over0' + ''.join(f', over{k})' for k in range(1, bars))})) [[unlikely]] {{ " + " ".join(redo) + " " + " ".join(f"q{r} = {v};" for r, v in last) + f"{g.count(run)} }}")
        if VERIFY:
            w("  else { " + " ".join(f"const V s_{t} = pz({t});" if t in raw else f"const V s_{t} = {t};" for t in taint) + " " + " ".join(redo) + " " + " ".join(f"verify(s_{t}, {t}, {h(pc)});" for t, pc in taint.items()) + " " + " ".join(f"verify(q{r}, {v}, {h(taint[v])});" for r, v in last) + " }" if plan.checks else
              "  { " + " ".join(f"const V s_{t} = pz({t});" if t in raw else f"const V s_{t} = {t};" for t in taint) + " " + " ".join(redo) + " " + " ".join(f"verify(s_{t}, {t}, {h(pc)});" for t, pc in taint.items()) + " }")
        w("  " + " ".join(f"r{r} = {f'q{r}' if v in raw else v};" + (f" s{r} = {num[r] if r in num else f'w0(r{r})'};" if g.sc else "") for r, v in sorted(cur.items())) + " }")

    def count(g, run): return f' again("{g.p.name}", {h(run[0].pc)});' if COUNT else ""

    def insns(g, b):
        """Block instructions plus the effects of runtime-generated code it calls."""
        ins = g.blocks[b][0]
        for i in ins:
            yield i
            if i.pc in GENERATED_CALLS.get(g.p.name, ()):
                words, at = generated_words(g.p, GENERATED_CALLS[g.p.name][i.pc])
                for x, q in zip(words, at): yield decode(x, q)

    def emit_insn(g, i, plain, w):
        before = sum(g.unhandled.values())
        if i.name in g.FLOAT:
            for r in sorted(set(uses(i)) & g.opaque): w(f"  hide(r{r});")
        e = g.expr(i, plain)
        if sum(g.unhandled.values()) != before:
            e = f"spu_fatal(c, {g.addr(i.pc)}, \"unhandled instruction {i.name}\");"
        if g.demand and i.pc in g.demand.dropped: w(f"  // {i.pc:05x} {text(i)} (only saved for the caller, who keeps it)"); return
        if g.sc:
            for x in g.sc.before.get(i.pc, ()): w("  " + x)
            if defs(i): x = g.companion(i); e = (f"{{ const uint32_t n = {x}; {e} s{i.rt} = n; }}" if x else f"{e} s{i.rt} = w0(r{i.rt});") if e else e
        w(f"  {e or ''}  // {i.pc:05x} {text(i)}")
        for r in defs(i):
            plain.discard(r)
            if i.name in PLAIN_MASK: plain.add(r)

    def switch(g, i, targets):
        """A jump through a table: the targets are addresses, too far apart for the compiler to make a table of its own (it would search, up to seven compares for the interpreter of
        Havok's bounding volume code). So the address is turned into a number first. Lines, and (target, case) for the cases."""
        t = f"{g.W(i.ra)} & 0x3fffc"; bias = ' - B' if g.p.pic else ''; lo, hi = min(targets), max(targets); n = (hi - lo >> 2) + 1
        if len(targets) < 5 or n > 16384 or len(targets) > 254:
            yield f"  {{ uint32_t t = {t}; switch (t{bias}) {{"
            for x in targets: yield x, x
        else:
            at = [0] * n
            for k, x in enumerate(targets): at[x - lo >> 2] = k + 1
            yield f"  {{ static const uint8_t at[{n}] = {{{','.join(map(str, at))}}}; uint32_t t = {t}, k = (t{bias} - {h(lo)}) >> 2; switch (k < {n} ? at[k] : 0) {{"
            for k, x in enumerate(targets): yield x, k + 1
        yield '  } spu_fatal(c, t, "jump to an address that is not in its table"); }'

    def polls(g, b, ins, succs):
        """A short backward loop that only loads may be waiting for another agent to write local store."""
        for t in succs:
            if t <= ins[-1].pc and ins[-1].pc - t < 24 * 4:
                body = [g.an.insn.get(a) for a in range(t, ins[-1].pc + 4, 4)]
                if None in body: continue
                names = {i.name for i in body}
                if any(n[0:2] == 'lq' for n in names) and not names & (STORES | {'wrch', 'rdch', 'rchcnt'} | CALLS): return True
        return False

    def write(g, outdir):
        p, files, chunks, cur, count = g.p, [], [], [], 0
        for f in sorted(g.funcs):
            if count > INSNS_PER_FILE: chunks.append(cur); cur, count = [], 0
            g.emit_function(f, cur)
            count += sum(len(g.blocks[b][0]) for b in g.funcs[f])
        chunks.append(cur)
        head = "// Generated by port/tools/spurecomp. Do not edit.\n"
        with open(os.path.join(outdir, f"{p.name}.h"), 'w', newline='\n') as o:
            o.write(head + '#pragma once\n#include "kz/spu_ops.h"\n' + ('#include "kz/spu_pairs.h"\n' if g.twice else '') + ('#include "kz/spu_guard.h"\n' if g.general else '') + 'namespace kz::gen_' + p.name + " {\n")
            for f in sorted(g.funcs): o.write(f"KZ_SPU_CC uint32_t f_{f:05x}(SpuContext& c, uint8_t* ls, uint32_t pc);\n")
            for f in g.general: o.write(f"KZ_SPU_CC uint32_t g_{f:05x}(SpuContext& c, uint8_t* ls, uint32_t pc); // when its tables have changed\n")
            o.write("}\n")
        for k, c in enumerate(chunks):
            fn = f"{p.name}_{k:02d}.cpp"; files.append(fn)
            with open(os.path.join(outdir, fn), 'w', newline='\n') as o:
                o.write(head + f'#include "{p.name}.h"\nnamespace kz::gen_{p.name} {{\nusing namespace kz::spu;\n\n')
                o.write("\n".join(c)); o.write("}\n")
        lo = min(g.enterable); hi = max(g.enterable) + 4
        idx = [1 + g.fn_ids[g.owner[a]] if a in g.enterable else 0 for a in range(lo, hi, 4)]
        fn = f"{p.name}_table.cpp"; files.append(fn)
        ga = p.img_off + 0x10000
        with open(os.path.join(outdir, fn), 'w', newline='\n') as o:
            o.write(head + f'#include "{p.name}.h"\nnamespace kz {{\nusing namespace gen_{p.name};\n')
            o.write(f"static const uint16_t kIndex[{len(idx)}] = {{\n")
            for k in range(0, len(idx), 32): o.write(",".join(map(str, idx[k:k + 32])) + ",\n")
            o.write("};\nstatic const SpuFn kFns[] = {\n")
            fs = sorted(g.funcs)
            for k in range(0, len(fs), 8): o.write(", ".join(f"f_{f:05x}" for f in fs[k:k + 8]) + ",\n")
            guid = ", ".join(f"0x{b:02x}" for b in (p.guid or b'\0' * 16))
            o.write(f"}};\nextern const SpuProgram kSpuProgram_{p.name} = {{\n    \"{p.name}\", {json.dumps(p.label)}, "
                    f"{h(ga)}, {h(p.base)}, {h(len(p.image))}, {h(p.mem_size)}, {h(p.entry)}, {int(p.pic)},\n"
                    f"    {{{guid}}},\n    {h(lo)}, {len(idx)}, kIndex, kFns}};\n}}  // namespace kz\n")
        return files

SCALAR = True                                                          # --no-scalar: no companions (scalar.py). --no-loads1, --no-stores1: none of its loads or stores of single numbers
LOADS1 = STORES1 = True
DEMAND = DROP = True                                                    # --no-demand: every register is passed whole (demand.py); --no-drop: saves for the caller stay
LAZY = True                                                            # --no-lazy: where interrupts are switched, all changed registers are stored (plan)
MANUAL = True                                                          # --no-manual: calls made by hand stay branches (find_manual)
STEPS = False                                                          # --steps: estimate and interpolation as two steps, as the tests expect
GUARDS = not os.environ.get('KZ_NO_GUARDS')                             # --no-guards: tables in .data are read every time (Gen.guards)
FLOW = True                                                            # --no-flow: every register goes through the context at every call, as the tests expect
POISON = False                                                         # --poison: garbage in registers that regflow.py takes for dead, and checks of the saved ones
COUNT = False                                                          # --count: how often the runs are computed again, by address (KZ_SPU_COUNT)
PAIRS = True                                                           # --no-pairs: no loops of two rounds at once (pairs.py)
VERIFY = False                                                         # --verify: also compute the exact forms and compare
def write_registry(outdir, names, files):
    with open(os.path.join(outdir, "registry.cpp"), 'w', newline='\n') as o:
        o.write('// Generated by port/tools/spurecomp. Do not edit.\n#include "kz/spu_context.h"\nnamespace kz {\n')
        for n in names: o.write(f"extern const SpuProgram kSpuProgram_{n};\n")
        o.write("extern const SpuProgram* const kSpuPrograms[] = {\n" + "".join(f"    &kSpuProgram_{n},\n" for n in names) +
                f"}};\nextern const uint32_t kSpuProgramCount = {len(names)};\n}}\n")
    with open(os.path.join(outdir, "CMakeLists.txt"), 'w', newline='\n') as o:
        o.write("# Generated by port/tools/spurecomp. Static library kz_spu; the runtime supplies the functions\n"
                "# marked RUNTIME in kz/spu_context.h.\ncmake_minimum_required(VERSION 3.20)\nproject(kz_spu CXX)\n"
                "set(CMAKE_CXX_STANDARD 20)\nadd_library(kz_spu STATIC\n  registry.cpp\n" +
                "".join(f"  {f}\n" for f in files) + ")\n"
                "target_include_directories(kz_spu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/include)\n"
                "# -frounding-math: the code runs with MXCSR set to truncate, FTZ and DAZ, so constants must not be\n"
                "# folded with the default rounding mode.\n"
                "target_compile_options(kz_spu PRIVATE /O2 /arch:AVX2 /EHs-c- /GR- /GS- -Wno-unused-label\n"
                "  /clang:-frounding-math /clang:-fdenormal-fp-math=preserve-sign /clang:-ffp-contract=off)\n")

# One program, in a worker of its own (--jobs N): the programs do not depend on each other, so each worker scans the EBOOT once and translates whole programs.
# The results come back in the order of the programs, so the output is the same as with one worker.
_progs = None
def _worker_init(eboot, flags):
    global _progs, FLOW, POISON, STEPS, VERIFY, MANUAL, LAZY, SCALAR, LOADS1, STORES1, DEMAND, DROP, PAIRS
    sys.setrecursionlimit(20000)
    FLOW, POISON, STEPS, VERIFY, MANUAL, LAZY, SCALAR, LOADS1, STORES1, DEMAND, DROP, PAIRS = flags; _progs = {p.name: p for p in scan(eboot)}
def _one(job):
    name, outdir = job; return _translate(_progs[name], outdir)
def _translate(p, outdir):
    g = Gen(p)
    fs = g.write(outdir)
    an = g.an
    rep = dict(name=p.name, label=p.label, file_off=p.file_off, sha1=p.hash, base=p.base, pic=p.pic,
        image=len(p.image), instructions=len(an.insn), functions=len(g.funcs), enterable=len(g.enterable),
        jump_tables=len(an.jumps), const_loads=g.const_loads, unhandled=dict(g.unhandled),
        bad={hex(a): r for a, r in an.bad.items()}, unresolved=[hex(a) for a in an.unresolved],
        channels={f"{n} {c}": k for (n, c), k in sorted(an.channels.items())},
        mfc={('?' if k is None else hex(k)): v for k, v in an.mfc.items()}, files=fs,
        opcodes=dict(collections.Counter(i.name for i in an.insn.values())))
    return p.name, fs, rep, f"{p.name:9} insns {len(an.insn):6} functions {len(g.funcs):5} unhandled {dict(g.unhandled)}" + (f", numbers stored alone {g.narrow[1]} of {g.narrow[0]}" if g.narrow[0] else '') + (", two at once: " + " ".join(f"{f:05x}" for f, _ in g.twice) if g.twice else '')

def main():
    global VERIFY, STEPS, FLOW, POISON, MANUAL, LAZY, COUNT, SCALAR, LOADS1, STORES1, DEMAND, DROP, PAIRS
    sys.setrecursionlimit(20000)
    if '--no-pairs' in sys.argv: PAIRS = False; sys.argv.remove('--no-pairs')
    if '--no-demand' in sys.argv: DEMAND = False; sys.argv.remove('--no-demand')
    if '--no-drop' in sys.argv: DROP = False; sys.argv.remove('--no-drop')
    if '--poison' in sys.argv and '--drop' not in sys.argv: DROP = False # with the saves left out, what comes back from the frame is garbage on purpose: --poison --drop shows whether anyone reads it
    if '--drop' in sys.argv: sys.argv.remove('--drop')
    if '--no-scalar' in sys.argv: SCALAR = False; sys.argv.remove('--no-scalar')
    if '--no-loads1' in sys.argv: LOADS1 = False; sys.argv.remove('--no-loads1')
    if '--no-stores1' in sys.argv: STORES1 = False; sys.argv.remove('--no-stores1')
    if '--no-lazy' in sys.argv: LAZY = False; sys.argv.remove('--no-lazy')
    if '--no-flow' in sys.argv: FLOW = False; sys.argv.remove('--no-flow')
    if '--no-manual' in sys.argv: MANUAL = False; sys.argv.remove('--no-manual')
    if '--poison' in sys.argv: POISON = True; sys.argv.remove('--poison')
    if '--steps' in sys.argv: STEPS = True; sys.argv.remove('--steps')
    if '--verify' in sys.argv: VERIFY = True; sys.argv.remove('--verify')
    if '--count' in sys.argv: COUNT = True; sys.argv.remove('--count')
    if '--no-resume' in sys.argv: import regflow; regflow.RESUME = False; os.environ['KZ_NO_RESUME'] = '1'; sys.argv.remove('--no-resume')
    jobs = 1
    if '--jobs' in sys.argv: i = sys.argv.index('--jobs'); jobs = max(1, int(sys.argv[i + 1])); del sys.argv[i:i + 2]
    eboot, outdir, want = sys.argv[1], sys.argv[2], set(sys.argv[3:])
    os.makedirs(outdir, exist_ok=True)
    t0 = time.time()
    progs = [p for p in scan(eboot) if not want or p.name in want]
    jobs = min(jobs, len(progs))
    if jobs > 1:
        import multiprocessing
        order = sorted(progs, key=lambda p: -len(p.image))          # the largest first, so that no worker is left with one at the end
        with multiprocessing.Pool(jobs, _worker_init, (eboot, (FLOW, POISON, STEPS, VERIFY, MANUAL, LAZY, SCALAR, LOADS1, STORES1, DEMAND, DROP, PAIRS))) as pool:
            done = dict(zip([p.name for p in order], pool.map(_one, [(p.name, outdir) for p in order], chunksize=1)))
        results = [done[p.name] for p in progs]
    else:
        results = [_translate(p, outdir) for p in progs]
    names, files, report = [], [], []
    for name, fs, rep, line in results:
        names.append(name); files += fs; report.append(rep); print(line, flush=True)
    write_registry(outdir, names, files)
    json.dump(report, open(os.path.join(outdir, "report.json"), 'w'), indent=1)
    print(f"{len(progs)} programs, {sum(r['instructions'] for r in report)} instructions, {jobs} at once, {time.time() - t0:.1f}s")

if __name__ == '__main__':
    main()
