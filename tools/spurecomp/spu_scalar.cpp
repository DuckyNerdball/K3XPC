// What is known about numbers: where a run of float instructions has to look at its values (docs/SPU.md, "Float runs"), and the first words of registers as numbers of their own ("Scalars")
#include "spu.h"

namespace spu {
constexpr u32 M32 = 0xffffffff; constexpr int ZERO = -200, LIMIT = 128;
static constexpr OpSet MASKS("ceq cgt clgt ceqi cgti clgti fsm fcgt fcmgt fceq fcmeq");

// ---- float runs. The host computes a run exactly as the SPU does as long as every number is finite and below 2^128. That does not need a look at every result: when the numbers that go in are known to be
// below 2^K, the size of what comes out can be worked out here, and only where it could grow beyond the host's range another look is needed.
int bound(const Fact& f) {
    if (f.k == 'b') return f.e; if (f.k != 'c') return NONE;
    int e = INT_MIN + 1; for (u32 w : f.w) { const int x = w >> 23 & 255; if (x == 255) return NONE; e = std::max(e, x ? x - 126 : ZERO); } return e;
}
bool is_mask(const Fact& f) { return f.k == 'm' || (f.k == 'c' && std::all_of(f.w.begin(), f.w.end(), [](u32 w) { return !w || w == M32; })); }

Selected selected(const Fact& a, const Fact& b, const std::array<u32, 4>& mask) {
    Selected r; bool known = true, from[2] = {};
    for (int k = 0; k < 4; k++) {
        u8 s[4]; for (int n = 0; n < 4; n++) s[n] = mask[k] >> (24 - 8 * n) & 255;
        if (std::all_of(s, s + 4, [](u8 x) { return (x & 0xc0) == 0x80; })) { r.w[k] = 0; continue; } if (std::any_of(s, s + 4, [](u8 x) { return x & 0x80; })) return {};
        const int q = s[0] & 0x1f; if (q & 3) return {}; for (int n = 0; n < 4; n++) if ((s[n] & 0x1f) != q + n) return {};
        from[q >> 4] = true; const Fact& c = q >> 4 ? b : a; if (c.k != 'c') known = false; else r.w[k] = c.w[(q & 15) >> 2];
    }
    r.how = known ? 'c' : 'm'; for (int k = 0; k < 2; k++) if (from[k]) r.src[r.n++] = k; return r;
}

// What an instruction gives. MAX: as large as the largest of these registers; ANY: not larger than any one; COPY: the same
struct Gives { enum { FACT, MAX, ANY, COPY } how = FACT; Fact f; int n = 0; int r[2]; };
template <class Get> static Gives gives(const Insn& i, Get get, const Const& constant) {
    const int a = i.ra, b = i.rb; const Gives UNKNOWN{}; auto fact = [](Fact f) { Gives g; g.f = f; return g; }; auto word = [&](u32 w) { return fact({ 'c', 0, { w, w, w, w } }); }; const Gives MASK = fact({ 'm' });
    auto regs = [](decltype(Gives::how) how, std::initializer_list<int> l) { Gives g; g.how = how; for (int x : l) g.r[g.n++] = x; return g; };
    switch (i.n) {
    case I_il: return word((u32)imm16(i)); case I_ilh: return word((u32)i.imm << 16 | (u32)i.imm); case I_ilhu: return word((u32)i.imm << 16); case I_ila: return word((u32)i.imm);
    case I_fsmbi: { Fact f{ 'c' }; for (int k = 0; k < 16; k++) if (i.imm >> (15 - k) & 1) f.w[k >> 2] |= 255u << (24 - 8 * (k & 3)); return fact(f); }
    case I_iohl: { Fact f = get(i.rt); if (f.k != 'c') return UNKNOWN; for (u32& w : f.w) w |= (u32)i.imm; return fact(f); }
    case I_lqd: case I_lqx: case I_lqa: case I_lqr: if (auto* k = constant((int)i.pc)) return fact({ 'c', 0, *k }); return UNKNOWN;
    case I_ori: if (!i.imm) return regs(Gives::COPY, { a }); return UNKNOWN;
    case I_rotqbyi: case I_shlqbyi: case I_rotqmbyi: {
        int s = (i.n == I_rotqmbyi ? -i.imm : i.imm) & 31; if (i.n == I_rotqbyi) s &= 15; if (!s) return regs(Gives::COPY, { a }); if (s & 3) return UNKNOWN; const Fact f = get(a); const int q = s >> 2;
        if (f.k == 'c') { Fact r{ 'c' }; for (int k = 0; k < 4; k++) { const int x = i.n == I_rotqmbyi ? k - q : k + q; r.w[k] = i.n == I_rotqbyi ? f.w[x & 3] : x >= 0 && x < 4 ? f.w[x] : 0; } return fact(r); }
        return f.k == 'm' ? fact(f) : regs(Gives::MAX, { a }); }
    case I_shufb: {
        const Fact m = get(i.rc); if (m.k != 'c') return UNKNOWN; const Fact fa = get(a), fb = get(b); const Selected s = selected(fa, fb, m.w); if (s.how == 'c') return fact({ 'c', 0, s.w }); if (s.how != 'm') return UNKNOWN;
        Gives g; g.how = Gives::MAX; g.n = s.n; bool all = true; for (int k = 0; k < s.n; k++) g.r[k] = s.src[k] ? b : a; for (int k = 0; k < s.n && all; k++) all = is_mask(get(g.r[k])); return all ? MASK : g; }
    case I_selb: if (!is_mask(get(i.rc))) return UNKNOWN; return is_mask(get(a)) && is_mask(get(b)) ? MASK : regs(Gives::MAX, { a, b });
    case I_and: case I_or: case I_xor: case I_nor: case I_nand: case I_andc: case I_orc: case I_eqv: {
        const Fact fa = get(a), fb = get(b); if (is_mask(fa) && is_mask(fb)) return MASK; if (i.n == I_and) return regs(Gives::ANY, { a, b }); if (i.n == I_andc) return regs(Gives::ANY, { a }); // fewer bits of the magnitude: not larger
        if (i.n == I_or || i.n == I_xor) for (int k = 0; k < 2; k++) if (const Fact& y = k ? fa : fb; y.k == 'c' && std::none_of(y.w.begin(), y.w.end(), [](u32 w) { return w & 0x7fffffff; })) return regs(Gives::MAX, { k ? b : a }); // only the sign
        return UNKNOWN; }
    case I_andi: case I_andhi: case I_andbi: return regs(Gives::ANY, { a });
    case I_csflt: case I_cuflt: return fact({ 'b', 32 - (155 - i.imm) });
    default: return MASKS[i.n] ? MASK : UNKNOWN;
    }
}

void advance(Facts& facts, const Insn& i, const Const& constant) {
    const int d = def(i); if (d < 0) return; Fact f;
    if (!FAST[i.n]) {
        const Gives g = gives(i, [&](int r) { return facts[r]; }, constant);
        if (g.how == Gives::FACT) f = g.f; else if (g.how == Gives::COPY) f = facts[g.r[0]];
        else { int e = NONE; bool open = false; for (int k = 0; k < g.n; k++) { const int x = bound(facts[g.r[k]]); if (x == NONE) open = true; else e = e == NONE ? x : g.how == Gives::MAX ? std::max(e, x) : std::min(e, x); } if (e != NONE && !(open && g.how == Gives::MAX)) f = { 'b', e }; }
    }
    facts[d] = f;
}

Run::Run(const std::vector<Insn>& run, const Facts& facts, const Const& constant) {
    Limits p; int reg[128]; std::fill(reg, reg + 128, -1); std::vector<Fact> fact; std::vector<int> name; at.assign(run.size(), 0); fast = at; // name: a register that comes in, or -1 - the position of a result
    auto fresh = [&](int n, const Fact& f) { name.push_back(n); fact.push_back(f); return (int)name.size() - 1; }; auto val = [&](int r) { if (reg[r] < 0) reg[r] = fresh(r, facts[r]); return reg[r]; };
    for (int k = 0; k < (int)run.size(); k++) {
        const Insn& i = run[k]; const int d = def(i);
        if (FAST[i.n]) { std::vector<int> x{ val(i.ra) }; x.push_back(val(i.rb)); if (i.f == RRR) x.push_back(val(i.rc)); const int v = fresh(-1 - k, {}); p.ops.push_back({ i.n == I_fm ? Limits::MUL : i.f == RRR ? Limits::MAD : Limits::ADD, v, x }); reg[d] = v; continue; }
        if (d < 0) continue; if (COMPARE[i.n]) { const int a = val(i.ra), b = val(i.rb); p.ops.push_back({ Limits::CMP, -1, { a, b }, k, i.n == I_fcgt ? 8 : 2 }); } // cost: host instructions saved when both numbers are known to be ordinary
        const Gives g = gives(i, [&](int r) { return fact[val(r)]; }, constant);
        if (g.how == Gives::COPY) { reg[d] = val(g.r[0]); continue; } if (g.how == Gives::FACT) { reg[d] = fresh(-1 - k, g.f); continue; }
        std::vector<int> x; for (int j = 0; j < g.n; j++) x.push_back(val(g.r[j])); const int v = fresh(-1 - k, {}); p.ops.push_back({ g.how == Gives::MAX ? Limits::MAX : Limits::ANY, v, x }); reg[d] = v;
    }
    for (auto& f : fact) p.base.push_back(bound(f)); p.solve(); K = p.K;
    for (size_t v = 0; v < name.size(); v++) if (p.checks[v]) { checks++; if (name[v] >= 0) regs |= bit(name[v]); else at[-1 - name[v]] = 1; }
    for (auto& o : p.ops) if (o.how == Limits::CMP && p.last[o.x[0]] != NONE && p.last[o.x[1]] != NONE) fast[o.pos] = 1;
}

// Cost of checking exactly these values, or -1 if that leaves something that could leave the host's range unseen
int Limits::eval(const std::vector<char>& c, int k) {
    std::vector<int> b = base; int cost = 0; for (size_t v = 0; v < c.size(); v++) if (c[v]) { cost++; if (b[v] == NONE || b[v] > k) b[v] = k; }
    for (auto& o : ops) {
        if (o.how == CMP) { if (b[o.x[0]] == NONE || b[o.x[1]] == NONE) cost += o.cost; continue; } int e = NONE;
        if (o.how == MAX || o.how == ANY) { bool open = false; for (int q : o.x) if (b[q] == NONE) open = true; else e = e == NONE ? b[q] : o.how == MAX ? std::max(e, b[q]) : std::min(e, b[q]); if (open && o.how == MAX) e = NONE; }
        else {
            const int x = b[o.x[0]], y = b[o.x[1]]; if (x != NONE && y != NONE && (o.how != MAD || b[o.x[2]] != NONE)) e = o.how == MUL ? x + y : o.how == ADD ? std::max(x, y) + 1 : std::max(x + y, b[o.x[2]]) + 1;
            if (e != NONE && e > LIMIT) e = NONE; if (e == NONE && !c[o.v]) return -1;
        }
        b[o.v] = c[o.v] && (e == NONE || e > k) ? k : e;
    }
    last = std::move(b); return cost;
}

void Limits::solve() {
    std::vector<int> results, others, order_, used(base.size()); std::vector<char> result(base.size());
    for (auto& o : ops) { if (o.how <= MAD) { results.push_back(o.v); result[o.v] = 1; } for (int q : o.x) if (!used[q]++) order_.push_back(q); } // how often float arithmetic looks at a value, also through moves
    for (int v : order_) if (!result[v] && base[v] == NONE) others.push_back(v);
    auto by_use = [&](int a, int b) { return used[a] < used[b]; }; std::stable_sort(results.begin(), results.end(), by_use); std::stable_sort(others.begin(), others.end(), by_use);
    // Candidates come out one after the other as long as what is left still covers everything. Two orders: results first, which leaves the numbers that come in; and the other way round.
    int best = -1; std::vector<char> chosen;
    for (int k : { 62, 41, 31 }) { // 2, 3 or 4 checked numbers can be multiplied before the next check
        for (int way = 0; way < 2; way++) {
            std::vector<int> order = way ? others : results; const auto& rest = way ? results : others; order.insert(order.end(), rest.begin(), rest.end()); std::vector<char> c(base.size()); for (int v : order) c[v] = 1; int cost = eval(c, k);
            for (int v : order) { c[v] = 0; const int n = eval(c, k); if (n < 0 || n > cost) c[v] = 1; else cost = n; } if (best < 0 || cost < best) { best = cost; K = k; chosen = c; }
        }
        if (best <= 1) break;
    }
    checks = chosen; eval(checks, K);
}

// ---- scalars. Every register r<n> of the translated code (16 bytes) has a companion s<n>: its first word, as a number. Each instruction whose first word follows from first words alone gets that second
// form; addresses, branches, shift counts and channel values use the companions. Which of the two is needed the compiler finds out. Both are always right, so nothing has to be known about who uses what.
static std::string fill(const char* f, const Insn& i, const std::string& imm = "") {
    std::string s; for (; *f; f++) { if (*f != '{') { s += *f; continue; } const char c = *++f, d = f[1]; while (*f != '}') f++;
        if (c == 'i') s += imm; else if (c == 's') add(s, S("s", d == 'a' ? i.ra : i.rb)); else if (c == 'v') add(s, S("r", i.ra)); else add(s, S("s", c == 'a' ? i.ra : c == 'b' ? i.rb : c == 'c' ? i.rc : i.rt)); } return s;
}
static std::string word_imm(u32 v) { return h(v) + "u"; }

std::string scalar_expr(const Insn& i) {
    const char* f = nullptr; const u32 m = (u32)i.imm; const std::string w = word_imm(m), hw = word_imm((m & 0xffff) * 0x10001u), b = word_imm((m & 255) * 0x01010101u);
    switch (i.n) {
    case I_a: f = "{a} + {b}"; break; case I_sf: f = "{b} - {a}"; break; case I_ah: f = "sah({a}, {b})"; break; case I_sfh: f = "ssfh({a}, {b})"; break;
    case I_and: f = "{a} & {b}"; break; case I_or: f = "{a} | {b}"; break; case I_xor: f = "{a} ^ {b}"; break; case I_andc: f = "{a} & ~{b}"; break; case I_orc: f = "{a} | ~{b}"; break;
    case I_nand: f = "~({a} & {b})"; break; case I_nor: f = "~({a} | {b})"; break; case I_eqv: f = "~({a} ^ {b})"; break;
    case I_shl: f = "sshl({a}, {b})"; break; case I_rotm: f = "sshr({a}, 0u - {b})"; break; case I_rotma: f = "ssar({a}, 0u - {b})"; break; case I_rot: f = "srol({a}, {b})"; break;
    case I_ceq: f = "smask({a} == {b})"; break; case I_cgt: f = "smask((int32_t){a} > (int32_t){b})"; break; case I_clgt: f = "smask({a} > {b})"; break;
    case I_cg: f = "(uint32_t)({a} + {b} < {a})"; break; case I_bg: f = "(uint32_t)({b} >= {a})"; break;
    case I_mpy: f = "smpy({a}, {b})"; break; case I_mpyu: f = "({a} & 0xffff) * ({b} & 0xffff)"; break; case I_mpyh: f = "(({a} >> 16) * ({b} & 0xffff)) << 16"; break; case I_mpyhh: f = "smpy({a} >> 16, {b} >> 16)"; break;
    case I_mpyhhu: f = "({a} >> 16) * ({b} >> 16)"; break; case I_mpys: f = "(uint32_t)((int32_t)smpy({a}, {b}) >> 16)"; break; case I_addx: f = "{a} + {b} + ({t} & 1)"; break; case I_sfx: f = "{b} + ~{a} + ({t} & 1)"; break;
    case I_selb: f = "({c} & {b}) | (~{c} & {a})"; break; case I_mpya: f = "smpy({a}, {b}) + {c}"; break;
    case I_ai: return fill("{a} + {i}", i, w); case I_sfi: return fill("{i} - {a}", i, w); case I_andi: return fill("{a} & {i}", i, w); case I_ori: return fill("{a} | {i}", i, w); case I_xori: return fill("{a} ^ {i}", i, w);
    case I_ahi: return fill("sah({a}, {i})", i, hw); case I_sfhi: return fill("ssfh({a}, {i})", i, hw); case I_andhi: return fill("{a} & {i}", i, hw); case I_orhi: return fill("{a} | {i}", i, hw); case I_xorhi: return fill("{a} ^ {i}", i, hw);
    case I_andbi: return fill("{a} & {i}", i, b); case I_orbi: return fill("{a} | {i}", i, b); case I_xorbi: return fill("{a} ^ {i}", i, b);
    case I_ceqi: return fill("smask({a} == {i})", i, w); case I_cgti: return fill("smask((int32_t){a} > (int32_t){i})", i, w); case I_clgti: return fill("smask({a} > {i})", i, w);
    case I_mpyi: return fill("smpy({a}, {i})", i, w); case I_mpyui: return fill("({a} & 0xffff) * ({i} & 0xffff)", i, w);
    case I_shli: return S("sshl(s", i.ra, ", ", i.imm & 63, "u)"); case I_rotmi: return S("sshr(s", i.ra, ", ", -i.imm & 63, "u)"); case I_rotmai: return S("ssar(s", i.ra, ", ", -i.imm & 63, "u)"); case I_roti: return S("srol(s", i.ra, ", ", i.imm & 31, "u)");
    case I_il: return word_imm((u32)imm16(i)); case I_ilh: return hw; case I_ilhu: return word_imm(m << 16); case I_ila: return w; case I_iohl: return S("s", i.rt, " | ", w);
    case I_fsmbi: { u32 v = 0; for (int k = 0; k < 4; k++) if (i.imm >> (15 - k) & 1) v |= 255u << (24 - 8 * k); return word_imm(v); }
    case I_xshw: f = "(uint32_t)(int32_t)(int16_t){a}"; break; case I_xsbh: f = "sxsbh({a})"; break; case I_clz: f = "sclz({a})"; break;
    case I_rotqbyi: if (!(i.imm & 15)) f = "{a}"; break; case I_shlqbyi: case I_rotqmbyi: if (!(i.imm & 31)) f = "{a}"; break;
    default: break;
    }
    return f ? fill(f, i) : "";
}

// The 16-byte forms of instructions of which one operand is only a number: that one as the companion ({sa}, {sb}; {v}: r of a)
std::string vector_expr(const Insn& i) {
    const char* f = nullptr;
    switch (i.n) {
    case I_rotqby: f = "rolq({v}, {sb})"; break; case I_rotqbybi: f = "rolq({v}, {sb} >> 3)"; break; case I_rotqmby: f = "shrq({v}, 0u - {sb})"; break; case I_rotqmbybi: f = "shrq({v}, 0u - ({sb} >> 3))"; break;
    case I_shlqby: f = "shlq({v}, {sb})"; break; case I_shlqbybi: f = "shlq({v}, {sb} >> 3)"; break; case I_rotqbi: f = "rolb({v}, {sb})"; break; case I_rotqmbi: f = "shrb({v}, 0u - {sb})"; break; case I_shlqbi: f = "shlb({v}, {sb})"; break;
    case I_cbd: f = "ins_b({sa} + {i})"; break; case I_chd: f = "ins_h({sa} + {i})"; break; case I_cwd: f = "ins_w({sa} + {i})"; break; case I_cdd: f = "ins_d({sa} + {i})"; break;
    case I_cbx: f = "ins_b({sa} + {sb})"; break; case I_chx: f = "ins_h({sa} + {sb})"; break; case I_cwx: f = "ins_w({sa} + {sb})"; break; case I_cdx: f = "ins_d({sa} + {sb})"; break;
    default: return "";
    }
    return fill(f, i, std::to_string(i.imm));
}

// What a block does with memory: a load whose bytes are turned by its own address is a load of one number; and a number put into 16 bytes that are in memory unchanged, stored back to the same place, is a
// store of that number. The bytes in memory and all registers are the same as before, after every instruction that anything else could look at.
Plan::Plan(const std::vector<Insn>& ins, size_t count, Facts facts, const Const& constant, const std::function<std::string(const Insn&)>& ea, bool loads, bool stores) {
    struct Sum { int n = 0; int v[4] = {}; u32 c = 0; bool ok = true; bool same(const Sum& o) const { return n == o.n && std::equal(v, v + n, o.v); } bool operator==(const Sum& o) const { return same(o) && c == o.c; } }; // values not known here (-1: the program counter) and a constant
    struct Load { int pc; std::string text; Sum E; }; struct Insert { int into; char kind; std::string where, what; };
    int vid[128]; std::fill(vid, vid + 128, -1); std::vector<Sum> form; std::vector<char> has_form; std::unordered_map<int, Load> loaded; std::unordered_map<int, std::pair<int, Sum>> rot; std::map<int, Sum> inmem;
    std::unordered_map<int, std::pair<char, std::string>> mask; std::unordered_map<int, Insert> put_in; std::unordered_map<int, std::pair<int, std::string>> low; std::unordered_set<std::string> done;
    auto fresh = [&] { form.push_back({}); has_form.push_back(0); return (int)form.size() - 1; }; auto itself = [](int v) { Sum s; s.n = 1; s.v[0] = v; return s; }; auto number = [](u32 c) { Sum s; s.c = c; return s; };
    auto value = [&](int r) { if (vid[r] < 0) { const int v = vid[r] = fresh(); form[v] = itself(v); has_form[v] = 1; } return vid[r]; }; auto fm = [&](int r) { return facts[r].k == 'c' ? number(facts[r].w[0]) : form[value(r)]; };
    auto plus = [](const Sum& x, const Sum& y) { Sum s; if (x.n + y.n > 3) { s.ok = false; return s; } std::copy(x.v, x.v + x.n, s.v); std::copy(y.v, y.v + y.n, s.v + x.n); s.n = x.n + y.n; std::sort(s.v, s.v + s.n); s.c = x.c + y.c; return s; };
    auto temp = [&](bool wide, const std::string& name, int pc, const std::string& text) { if (done.insert(name).second) { temps.push_back({ wide, name }); before[pc].push_back(name + " = " + text + ";"); } return name; };
    for (size_t at = 0; at < count; at++) {
        const Insn& i = ins[at]; const int d = def(i), pc = (int)i.pc; int made = -1; Sum F, E; F.ok = false; enum { NOTHING, LOAD, MASK, INSERT } what_ = NOTHING; bool turned = false, narrow_ = false; Load put_load; std::pair<int, Sum> put_rot; std::pair<char, std::string> put_mask; Insert put_insert; std::pair<int, std::string> put_low;
        if (LOADS[i.n] || STORES[i.n]) { if (i.n == I_lqd || i.n == I_stqd) E = plus(fm(i.ra), number((u32)i.imm * 16)); else if (i.n == I_lqx || i.n == I_stqx) { const Sum x = fm(i.ra); E = plus(x, fm(i.rb)); } else if (i.n == I_lqa || i.n == I_stqa) E = number(absaddr(i)); else { E = itself(-1); E.c = pcrel(i); } }
        if (STORES[i.n]) {
            const int v = value(i.rt); std::vector<const Insert*> chain; int q = v; bool ok = false;
            while (E.ok && chain.size() <= 4) { if (auto m = inmem.find(q); m != inmem.end() && m->second == E) { ok = !chain.empty(); break; } auto p = put_in.find(q); if (p == put_in.end()) break; chain.push_back(&p->second); q = p->second.into; }
            if (put_in.count(v)) inserts++;
            if (ok && stores) { narrow++; std::vector<std::string> l; for (size_t k = chain.size(); k--;) l.push_back(S("st", chain[k]->kind, "(ls, ", ea(i), ", ", chain[k]->where, ", ", chain[k]->what, ");")); store[pc] = join(l, " "); }
            std::erase_if(inmem, [&](auto& x) { const u32 off = x.second.c - E.c; return !E.ok || !x.second.same(E) || !(off >= 16 && off <= 0u - 16); }); if (E.ok) inmem[v] = E; continue;
        }
        if (d < 0) { if (i.n == I_wrch || i.n == I_sync || i.n == I_dsync || i.n == I_mtspr || i.n == I_fscrwr) inmem.clear(); continue; }
        if (i.n == I_rdch || i.n == I_rchcnt) inmem.clear();
        if (LOADS[i.n]) { made = fresh(); what_ = LOAD; put_load = { pc, ea(i), E }; turned = true; put_rot = { made, Sum{} }; }
        else if ((i.n == I_ori || i.n == I_ai || i.n == I_shlqbyi || i.n == I_rotqbyi || i.n == I_rotqbii || i.n == I_shlqbii) && !i.imm) made = value(i.ra);
        else if (i.n == I_ai) F = plus(fm(i.ra), number((u32)i.imm)); else if (i.n == I_a) { const Sum x = fm(i.ra); F = plus(x, fm(i.rb)); }
        else if (KIND[i.n]) { what_ = MASK; put_mask = { NAME[i.n][1], temp(false, S("k", x5(pc)), pc, S("s", i.ra, " + ") + (i.f == RR ? S("s", i.rb) : S(i.imm))) }; }
        else if (i.n == I_shufb && mask.count(value(i.rc))) { const auto& [k, where] = mask[value(i.rc)]; const bool wide = k == 'd'; std::string x = temp(wide, S("x", x5(pc)), pc, wide ? S("first8(r", i.ra, ")") : S("s", i.ra)); what_ = INSERT; put_insert = { value(i.rb), k, where, x }; }
        else if ((i.n == I_rotqby || i.n == I_rotqbyi || i.n == I_shlqbyi) && rot.count(value(i.ra))) {
            const auto [src, by0] = rot[value(i.ra)]; const Sum t = plus(by0, i.n == I_rotqby ? fm(i.rb) : number(i.imm & (i.n == I_rotqbyi ? 15 : 31))); const Load& l = loaded[src]; const bool left = i.n == I_shlqbyi;
            if (t.ok && loads) {
                if (!left) { turned = true; put_rot = { src, t }; }
                if (!t.n && (t.c & (left ? 31 : 15)) <= 12)
                    this->value[pc] = temp(false, S("m", x5(l.pc), "_", t.c & 15), l.pc, S("ldwc(ls, ", l.text, ", ", t.c & 15, ")"));
                else if (!left && l.E.ok && t.same(l.E)) {
                    const u32 by = (t.c - l.E.c) & 15; if (by == 13) { narrow_ = true; put_low = { 8, temp(false, S("b", x5(l.pc)), l.pc, S("ldb(ls, ", l.text, ")")) }; } else if (by == 14) { narrow_ = true; put_low = { 16, temp(false, S("h", x5(l.pc)), l.pc, S("ldh(ls, ", l.text, ")")) }; }
                    else if (!(by & 3)) this->value[pc] = temp(false, S("m", x5(l.pc), "_r", by), l.pc, S("ldwr(ls, ", l.text, ", ", by, ")"));
                }
            }
        } else if (loads && (i.n == I_andi || i.n == I_and || i.n == I_xshw)) {
            int r = i.ra; u32 m = (u32)i.imm; if (i.n == I_and) { if (facts[i.rb].k == 'c') m = facts[i.rb].w[0]; else if (facts[i.ra].k == 'c') { r = i.rb; m = facts[i.ra].w[0]; } else m = M32; }
            if (auto z = low.find(value(r)); z != low.end()) { const auto& [bits, name] = z->second; if (i.n == I_xshw) { if (bits == 16) this->value[pc] = "(uint32_t)(int32_t)(int16_t)" + name; } else if (m < 1u << bits) this->value[pc] = m != (1u << bits) - 1 ? S(name, " & ", word_imm(m)) : name; }
        }
        advance(facts, i, constant); if (made < 0) made = fresh(); vid[d] = made; if (!has_form[made]) { form[made] = F.ok ? F : itself(made); has_form[made] = 1; }
        if (what_ == LOAD) { loaded[made] = put_load; if (E.ok) inmem[made] = E; else inmem.erase(made); } else if (what_ == MASK) mask[made] = put_mask; else if (what_ == INSERT) put_in[made] = put_insert;
        if (turned) rot[made] = put_rot; if (narrow_) low[made] = put_low;
    }
}
}
