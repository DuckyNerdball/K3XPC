"""The scalar side of the translated code (docs/SPU.md, "Scalars").

An SPU has only 128-bit registers. A program written in C++ keeps its addresses, counters and flags in the first word of one, loads a number as the 16 bytes around it and turns them until it is in
front, and stores one by loading the 16 bytes, putting it in and storing them again. Translated as it stands, following one pointer takes a host processor 15 cycles instead of 5, and nearly half
of the time of the engine's graphics jobs went there.

So every register r<n> of the translated code (16 bytes) has a companion s<n>: its first word, as a number. Each instruction whose first word follows from first words alone gets that second form
(expr); addresses, branches, shift counts and channel values use the companions. Which of the two is really needed the compiler finds out: what nobody reads is not computed. Both are always
right, so nothing has to be known about who uses what.

What a block does with memory is followed in plan(): a load whose bytes are turned by its own address is a load of one number; and a number put into 16 bytes that are in memory unchanged,
stored back to the same place, is a store of that number. The bytes in memory and all registers are the same as before, after every instruction that anything else could look at."""
from spu_isa import *
from floatrun import advance

M32 = 0xffffffff
A = lambda i: f"s{i.ra}"
def _imm32(i): return f"0x{i.imm & M32:x}u"
def _imm16(i): return f"0x{(i.imm & 0xffff) * 0x10001:x}u"
def _imm8(i): return f"0x{(i.imm & 255) * 0x01010101:x}u"

RR = {'a': '{a} + {b}', 'sf': '{b} - {a}', 'ah': 'sah({a}, {b})', 'sfh': 'ssfh({a}, {b})', 'and': '{a} & {b}', 'or': '{a} | {b}', 'xor': '{a} ^ {b}', 'andc': '{a} & ~{b}', 'orc': '{a} | ~{b}',
      'nand': '~({a} & {b})', 'nor': '~({a} | {b})', 'eqv': '~({a} ^ {b})', 'shl': 'sshl({a}, {b})', 'rotm': 'sshr({a}, 0u - {b})', 'rotma': 'ssar({a}, 0u - {b})', 'rot': 'srol({a}, {b})',
      'ceq': 'smask({a} == {b})', 'cgt': 'smask((int32_t){a} > (int32_t){b})', 'clgt': 'smask({a} > {b})', 'cg': '(uint32_t)({a} + {b} < {a})', 'bg': '(uint32_t)({b} >= {a})',
      'mpy': 'smpy({a}, {b})', 'mpyu': '({a} & 0xffff) * ({b} & 0xffff)', 'mpyh': '(({a} >> 16) * ({b} & 0xffff)) << 16', 'mpyhh': 'smpy({a} >> 16, {b} >> 16)',
      'mpyhhu': '({a} >> 16) * ({b} >> 16)', 'mpys': '(uint32_t)((int32_t)smpy({a}, {b}) >> 16)', 'addx': '{a} + {b} + ({t} & 1)', 'sfx': '{b} + ~{a} + ({t} & 1)'}
RRR = {'selb': '({c} & {b}) | (~{c} & {a})', 'mpya': 'smpy({a}, {b}) + {c}'}
RI = {'ai': ('{a} + {i}', _imm32), 'sfi': ('{i} - {a}', _imm32), 'andi': ('{a} & {i}', _imm32), 'ori': ('{a} | {i}', _imm32), 'xori': ('{a} ^ {i}', _imm32), 'ahi': ('sah({a}, {i})', _imm16),
      'sfhi': ('ssfh({a}, {i})', _imm16), 'andhi': ('{a} & {i}', _imm16), 'orhi': ('{a} | {i}', _imm16), 'xorhi': ('{a} ^ {i}', _imm16), 'andbi': ('{a} & {i}', _imm8), 'orbi': ('{a} | {i}', _imm8),
      'xorbi': ('{a} ^ {i}', _imm8), 'ceqi': ('smask({a} == {i})', _imm32), 'cgti': ('smask((int32_t){a} > (int32_t){i})', _imm32), 'clgti': ('smask({a} > {i})', _imm32),
      'mpyi': ('smpy({a}, {i})', _imm32), 'mpyui': ('({a} & 0xffff) * ({i} & 0xffff)', _imm32)}
SHIFT = {'shli': lambda n: ('sshl({a}, %du)' % (n & 63)), 'rotmi': lambda n: ('sshr({a}, %du)' % (-n & 63)), 'rotmai': lambda n: ('ssar({a}, %du)' % (-n & 63)), 'roti': lambda n: ('srol({a}, %du)' % (n & 31))}

def expr(i):
    """The first word of what i gives, from first words (tokens s<n>); None: it has to be taken from the 16 bytes."""
    n = i.name; f = None
    if n in RR: f = RR[n]
    elif n in RRR: f = RRR[n]
    elif n in RI: f = RI[n][0].replace('{i}', RI[n][1](i))
    elif n in SHIFT: f = SHIFT[n](i.imm)
    elif n == 'il': return _imm32(i._replace(imm=i.imm - 65536 if i.imm & 0x8000 else i.imm))
    elif n == 'ilh': return _imm16(i)
    elif n == 'ilhu': return f"0x{i.imm << 16 & M32:x}u"
    elif n == 'ila': return f"0x{i.imm:x}u"
    elif n == 'iohl': return f"s{i.rt} | 0x{i.imm:x}u"
    elif n == 'fsmbi': return f"0x{sum(255 << (24 - 8 * k) for k in range(4) if i.imm >> (15 - k) & 1):x}u"
    elif n == 'xshw': f = '(uint32_t)(int32_t)(int16_t){a}'
    elif n == 'xsbh': f = 'sxsbh({a})'
    elif n == 'clz': f = 'sclz({a})'
    elif n in ('rotqbyi', 'shlqbyi', 'rotqmbyi') and not i.imm & (15 if n == 'rotqbyi' else 31): f = '{a}'
    if f is None: return None
    return f.format(a=f"s{i.ra}", b=f"s{i.rb}", c=f"s{i.rc}", t=f"s{i.rt}")

# The 16-byte forms of instructions of which one operand is only a number: that one as the companion.
VECTOR = {'rotqby': 'rolq({a}, {sb})', 'rotqbybi': 'rolq({a}, {sb} >> 3)', 'rotqmby': 'shrq({a}, 0u - {sb})', 'rotqmbybi': 'shrq({a}, 0u - ({sb} >> 3))', 'shlqby': 'shlq({a}, {sb})',
          'shlqbybi': 'shlq({a}, {sb} >> 3)', 'rotqbi': 'rolb({a}, {sb})', 'rotqmbi': 'shrb({a}, 0u - {sb})', 'shlqbi': 'shlb({a}, {sb})', 'cbd': 'ins_b({sa} + {i})', 'chd': 'ins_h({sa} + {i})',
          'cwd': 'ins_w({sa} + {i})', 'cdd': 'ins_d({sa} + {i})', 'cbx': 'ins_b({sa} + {sb})', 'chx': 'ins_h({sa} + {sb})', 'cwx': 'ins_w({sa} + {sb})', 'cdx': 'ins_d({sa} + {sb})'}
def vector(i):
    f = VECTOR.get(i.name)
    return f and f.format(a=f"r{i.ra}", sa=f"s{i.ra}", sb=f"s{i.rb}", i=i.imm)

KIND = {'cbd': 'b', 'chd': 'h', 'cwd': 'w', 'cdd': 'd', 'cbx': 'b', 'chx': 'h', 'cwx': 'w', 'cdx': 'd'}
LOADS = {'lqd', 'lqx', 'lqa', 'lqr'}

class Plan:
    """One block. temps: declarations; before[pc]: statements ahead of the instruction; value[pc]: its first word; store[pc]: what is stored instead of 16 bytes."""
    def __init__(s, ins, facts, const, ea, loads=True, stores=True):
        s.temps, s.before, s.value, s.store = [], {}, {}, {}; s.inserts = s.narrow = 0
        facts = dict(facts); vid, form, loaded, rot, inmem, mask, ins_, low = {}, {}, {}, {}, {}, {}, {}, {}; fresh = iter(range(1 << 30)); done = set()
        def value(r):
            if r not in vid: vid[r] = next(fresh); form[vid[r]] = ((vid[r],), 0)
            return vid[r]
        def fm(r):                                                   # the first word as the sum of values not known here and a constant
            f = facts.get(r)
            return ((), f[1][0] & M32) if f and f[0] == 'c' else form[value(r)]
        def add(x, y): b = tuple(sorted(x[0] + y[0])); return (b, x[1] + y[1] & M32) if len(b) <= 3 else None
        def temp(kind, name, pc, text):
            if name not in done: done.add(name); s.temps.append((kind, name)); s.before.setdefault(pc, []).append(f"{name} = {text};")
            return name
        for i in ins:
            n, d = i.name, defs(i); new = None; F = None; put = {}
            if n in LOADS or n in STORES:
                E = add(fm(i.ra), ((), i.imm * 16 & M32)) if n[2:] == 'qd' or n[1:] == 'qd' else add(fm(i.ra), fm(i.rb)) if n[-1] == 'x' else ((), (absaddr(i) if n[-1] == 'a' else pcrel(i)))
                if n in ('lqr', 'stqr'): E = (('pc',), E[1])
            if n in STORES:
                v = value(i.rt); chain, q, ok = [], v, False
                while E is not None and len(chain) <= 4:
                    if inmem.get(q) == E: ok = bool(chain); break
                    if q not in ins_: break
                    chain.append(ins_[q]); q = ins_[q][0]
                if v in ins_: s.inserts += 1
                if ok and stores: s.narrow += 1; s.store[i.pc] = " ".join(f"st{k}(ls, {ea(i)}, {where}, {what});" for _, k, where, what in reversed(chain))
                for x in [x for x, y in inmem.items() if E is None or y[0] != E[0] or not 16 <= (y[1] - E[1] & M32) <= (1 << 32) - 16]: del inmem[x]
                if E is not None: inmem[v] = E
                continue
            if not d:
                if n in ('wrch', 'sync', 'dsync', 'mtspr', 'fscrwr'): inmem.clear()
                continue
            if n in ('rdch', 'rchcnt'): inmem.clear()
            if n in LOADS:
                v = next(fresh); put['loaded'] = (i.pc, ea(i), E); put['rot'] = (v, ((), 0)); put['inmem'] = E; new = v
            elif n in ('ori', 'ai', 'shlqbyi', 'rotqbyi', 'rotqbii', 'shlqbii') and not i.imm: new = value(i.ra)
            elif n in ('ai', 'a'): F = add(fm(i.ra), ((), i.imm & M32) if n == 'ai' else fm(i.rb))
            elif n in KIND:
                where = temp('uint32_t', f"k{i.pc:05x}", i.pc, f"s{i.ra} + {f's{i.rb}' if n[-1] == 'x' else i.imm}"); put['mask'] = (KIND[n], where)
            elif n == 'shufb' and value(i.rc) in mask:
                k, where = mask[value(i.rc)]; what = temp('uint64_t' if k == 'd' else 'uint32_t', f"x{i.pc:05x}", i.pc, f"first8(r{i.ra})" if k == 'd' else f"s{i.ra}"); put['ins'] = (value(i.rb), k, where, what)
            elif n in ('rotqby', 'rotqbyi', 'shlqbyi') and value(i.ra) in rot:
                src, by = rot[value(i.ra)]; t = add(by, fm(i.rb) if n == 'rotqby' else ((), i.imm & (15 if n == 'rotqbyi' else 31))); pc, text, E = loaded[src]
                if t is not None and loads:
                    if n != 'shlqbyi': put['rot'] = (src, t)
                    if not t[0] and (t[1] & 31 if n == 'shlqbyi' else t[1] & 15) <= 12: s.value[i.pc] = temp('uint32_t', f"m{pc:05x}_{t[1] & 15}", pc, f"ldwc(ls, {text}, {t[1] & 15})")
                    elif n != 'shlqbyi' and E is not None and t[0] == E[0]:
                        by = t[1] - E[1] & 15
                        if by == 13: put['low'] = (8, temp('uint32_t', f"b{pc:05x}", pc, f"ldb(ls, {text})"))
                        elif by == 14: put['low'] = (16, temp('uint32_t', f"h{pc:05x}", pc, f"ldh(ls, {text})"))
                        elif by in (0, 4, 8, 12): s.value[i.pc] = temp('uint32_t', f"m{pc:05x}_r{by}", pc, f"ldwr(ls, {text}, {by})")
            elif loads and n in ('andi', 'and', 'xshw'):
                r, m = i.ra, i.imm & M32
                if n == 'and':
                    x, y = facts.get(i.ra), facts.get(i.rb)
                    if y and y[0] == 'c': m = y[1][0]
                    elif x and x[0] == 'c': r, m = i.rb, x[1][0]
                    else: m = M32
                z = low.get(value(r))
                if z and n == 'xshw' and z[0] == 16: s.value[i.pc] = f"(uint32_t)(int32_t)(int16_t){z[1]}"
                elif z and n != 'xshw' and m < 1 << z[0]: s.value[i.pc] = f"{z[1]} & 0x{m:x}u" if m != (1 << z[0]) - 1 else z[1]
            advance(facts, i, const)
            for r in d:
                if new is None: new = next(fresh)
                vid[r] = new; form.setdefault(new, F or ((new,), 0))
                for k, x in put.items(): {'loaded': loaded, 'rot': rot, 'inmem': inmem, 'mask': mask, 'ins': ins_, 'low': low}[k][new] = x
                if 'inmem' in put and put['inmem'] is None: inmem.pop(new, None)
