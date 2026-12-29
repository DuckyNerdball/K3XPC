# classes.py: every vtable of the EBOOT with its class's name, from the type records (cached in build/classes_kz3.txt). where(code): "Class+slot" for each vtable slot that holds a function;
# python classes.py ADDR ..: the same from the command line, going up through direct callers when a function is in no table.
import os, re, sys, bisect, struct
import eboot as m, rtti
CACHE = os.path.join(m.PORT, 'build', 'classes_%s.txt' % ('kz2' if os.environ.get('KZ_EBOOT') else 'kz3'))
def build():
    out = {}; seen = set()
    for x in re.finditer(rb'\0([A-Z][A-Za-z0-9_]{3,60})\0', m.d):
        name = x.group(1).decode(); va = x.start(1) + 0x10000
        if va in seen or m.off(va) is None: continue
        seen.add(va)
    words = {}
    for va, o, fsz, msz in m.segs[1:]:
        for i in range(0, fsz - 3, 4):
            v = struct.unpack_from('>I', m.d, o + i)[0]
            if v in seen: words.setdefault(v, []).append(va + i)
    for v, refs in words.items():
        for r in refs:
            rec = r - 0x30
            try:
                w = m.u32(rec + 0x10); size = m.u32(rec + 0xC)
                if not w or not size or size > 0x40000 or m.off(w) is None: continue
                c = m.u32(w)
                if not c or not (m.TVA <= c < m.TEXT_END) or c & 3: continue
                for vt in rtti.vtables_from_ctor(m, rtti.real_ctor(m, rec)): out[vt] = (m.cstr(v), size)
            except Exception: continue
    return out
def load():
    if not os.path.exists(CACHE):
        t = build(); open(CACHE, 'w').write('\n'.join('%X %s %X' % (a, n, s) for a, (n, s) in sorted(t.items())))
    return {int(a, 16): (n, int(s, 16)) for a, n, s in (l.split() for l in open(CACHE))}
T = load(); K = sorted(T)
def owner(slot):
    i = bisect.bisect_right(K, slot) - 1
    return (T[K[i]][0], slot - K[i]) if i >= 0 and slot - K[i] < 0x800 else ('?%X' % slot, 0)
def where(code): return ['%s+%X' % owner(s) for o, s in rtti.vt_slots(m, code)]
if __name__ == '__main__':
    for a in sys.argv[1:]:
        a = m.fn(int(a, 16)); level = {a}; done = set()
        for d in range(4):
            found = [(x, where(x)) for x in sorted(level)]
            hits = [(x, w) for x, w in found if w]
            if hits: print('%X:' % a, '; '.join('%s%X %s' % ('via ' if x != a else '', x, ' '.join(w[:14])) for x, w in hits[:10])); break
            done |= level; level = {m.fn(c) for x in level for c in m.callers(x)} - done
            if not level: print('%X: no table' % a); break
        else: print('%X: ?' % a)
