// Loops that are computed two rounds at once (docs/SPU.md, "Two at once").
//
// The games' vertex loops were scheduled for the SPU: one round of the loop holds pieces of several vertices, and the same word is spread over a register again and again because the registers were there. A
// host with 256-bit registers can do two vertices with one instruction, but only of the calculation as it was before that schedule. This finds it again:
//  1. The function is run with symbols for what comes in, for ROUNDS rounds of its loop. Every register then holds a term: operations on loads from addresses such as $5 + 16 k.
//  2. If the registers at the top of round j+1 are those of round j with each address moved on by a fixed step, then so are those of every later round (the body does the same to both), and a round's stores
//     are one term with addresses that move by those steps. The first rounds, which the code before the loop has begun, are compared one by one.
//  3. That term is written out once, each operation once, with two rounds in the two halves of a 256-bit register.
// The result is a function that does the whole loop and says so, or does nothing (false): when the ranges it reads and writes overlap or leave local store, or a number is outside the range in which the host
// computes as the SPU does. Then the ordinary translation runs: it writes the same places again, from inputs that have not changed.
#include "spu.h"

namespace spu {
constexpr int ROUNDS = 12, LEAST = 4, MOST = 512, ZERO_BOUND = -200; constexpr u32 M32 = 0xffffffff; // LEAST, MOST rounds: fewer or more are left to the ordinary translation
struct No {}; using Str = std::string;
enum : int { IN = OPS, KK, LD, LDU, SH, NZ, RSQRT, RSQRT1 };            // terms that are no instructions: a register at the start, a constant, a load, an unaligned load, a shuffle, +0 for -0, both steps of a root
static const char* name_of(int o) { static const char* const N[] = { "in", "k", "ld", "ldu", "sh", "nz", "rsqrt", "rsqrt1" }; return o < OPS ? NAME[o] : N[o - OPS]; }

struct Term;
struct Atom { char k = 'i'; int r = 0; const Term* t = nullptr; bool operator==(const Atom&) const = default; }; // 'i': the first word of register r at the start (-1: the number of rounds); 'w': word r of t; 'n': rounds times register r
struct Sum { u32 c = 0; std::vector<std::pair<Atom, u32>> a; bool operator==(const Sum&) const = default; bool zero() const { return !c && a.empty(); } }; // a constant and atoms with factors
struct Term { int o = 0; int n = 0; const Term* x[3] = {}; bool has_imm = false; int imm = 0; std::array<u32, 4> w{}; std::array<u16, 16> m{}; Sum A; bool operator==(const Term&) const = default; }; // x: parts; w: words of a constant; m: bytes of a shuffle; A: address of a load
static size_t mix(size_t h, u64 v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
struct SumHash { size_t operator()(const Sum& s) const { size_t h = s.c; for (auto& [a, f] : s.a) h = mix(mix(mix(mix(h, a.k), (u64)a.r), (u64)a.t), f); return h; } };
struct TermHash { size_t operator()(const Term& t) const { size_t h = mix(t.o, t.has_imm ? (u64)(u32)t.imm + 1 : 0); for (auto* x : t.x) h = mix(h, (u64)x); for (u32 v : t.w) h = mix(h, v); if (t.o == SH) for (u16 v : t.m) h = mix(h, v); return mix(h, SumHash()(t.A)); } };
using P = const Term*; using Four = std::array<Sum, 4>;
struct Steps { std::unordered_map<Sum, Sum, SumHash> a; std::unordered_map<P, Four> t; }; // how addresses, and numbers counted up, move from round to round

// The order of the operands of a sum, a product and so on is that of the terms' texts, ('fa', ('ld', (16, ((('in', 5), 1),))), ...). The terms share their parts, and written out one of them can have millions of
// characters. So both texts are made from the left, a piece at a time, until they differ; a part that stands at the same place in both and is the same object is passed over.
struct Piece { enum { TEXT, TERM, SUM, ATOMS, PAIR, ATOM, WORDS, BYTES } k; const void* p; Str s; };
static void open_up(const Piece& q, std::vector<Piece>& S) {
    std::vector<Piece> l; auto text = [&](Str s) { l.push_back({ Piece::TEXT, nullptr, std::move(s) }); }; auto num = [&](s64 v) { text(std::to_string(v)); }; auto quoted = [&](const char* s) { text(Str("'") + s + "'"); };
    switch (q.k) {
    case Piece::TERM: { const Term& t = *(P)q.p; quoted(name_of(t.o)); if (t.o == IN) { if (t.imm < 0) quoted("n"); else num(t.imm); break; } if (t.o == KK) { l.push_back({ Piece::WORDS, &t.w }); break; } if (t.o == LD || t.o == LDU) { l.push_back({ Piece::SUM, &t.A }); break; }
        for (int k = 0; k < t.n; k++) l.push_back({ Piece::TERM, t.x[k] }); if (t.o == SH) l.push_back({ Piece::BYTES, &t.m }); if (t.has_imm) num(t.imm); break; }
    case Piece::SUM: { const Sum& s = *(const Sum*)q.p; num(s.c); l.push_back({ Piece::ATOMS, &s.a }); break; }
    case Piece::ATOMS: for (auto& x : *(const std::vector<std::pair<Atom, u32>>*)q.p) l.push_back({ Piece::PAIR, &x }); break;
    case Piece::PAIR: { auto& x = *(const std::pair<Atom, u32>*)q.p; l.push_back({ Piece::ATOM, &x.first }); num(x.second); break; }
    case Piece::ATOM: { const Atom& a = *(const Atom*)q.p; if (a.k == 'w') { quoted("w"); l.push_back({ Piece::TERM, a.t }); num(a.r); } else { quoted(a.k == 'i' ? "in" : "n"); if (a.r < 0) quoted("n"); else num(a.r); } break; }
    case Piece::WORDS: for (u32 w : *(const std::array<u32, 4>*)q.p) num(w); break;
    case Piece::BYTES: for (u16 b : *(const std::array<u16, 16>*)q.p) num(b); break;
    default: S.push_back(q); return;
    }
    S.push_back({ Piece::TEXT, nullptr, l.size() != 1 ? ")" : ",)" }); for (size_t k = l.size(); k--;) { S.push_back(std::move(l[k])); S.push_back({ Piece::TEXT, nullptr, k ? ", " : "(" }); } if (l.empty()) S.push_back({ Piece::TEXT, nullptr, "(" });
}
static bool before(Piece x, Piece y) {
    std::vector<Piece> X, Y; X.push_back(std::move(x)); Y.push_back(std::move(y));
    while (!X.empty() && !Y.empty()) {
        Piece a = std::move(X.back()), b = std::move(Y.back()); X.pop_back(); Y.pop_back(); if (a.k == b.k && a.k != Piece::TEXT && a.p == b.p) continue; open_up(a, X); open_up(b, Y);
        const Str s = std::move(X.back().s), t = std::move(Y.back().s); X.pop_back(); Y.pop_back(); const size_t n = std::min(s.size(), t.size()); if (const int c = s.compare(0, n, t, 0, n)) return c < 0;
        if (s.size() > n) X.push_back({ Piece::TEXT, nullptr, s.substr(n) }); if (t.size() > n) Y.push_back({ Piece::TEXT, nullptr, t.substr(n) });
    }
    return !Y.empty();
}
static bool before(P a, P b) { return before(Piece{ Piece::TERM, a }, Piece{ Piece::TERM, b }); }

static bool wide(const Atom& a) { return a.k == 'w' && a.t->o != IN; } // a word of something computed
static std::vector<P> parts(P x) { std::vector<P> l; if (x->o == LD || x->o == LDU) { for (auto& a : x->A.a) if (wide(a.first)) l.push_back(a.first.t); } else l.assign(x->x, x->x + x->n); return l; }
static bool load(P x) { return x->o == LD || x->o == LDU; }
static Sum number(u32 c) { return { c, {} }; }
static Sum one(Atom a, u32 f = 1) { return { 0, { { a, f } } }; }

struct Terms { // each kept once
    Gen& g; std::deque<Term> all; std::unordered_map<Term, P, TermHash> memo; std::map<std::pair<P, int>, Sum> lins; std::unordered_map<P, bool> flats; std::set<std::pair<P, P>> seen; explicit Terms(Gen& gen) : g(gen) {}
    P mk(const Term& t) { auto i = memo.find(t); if (i != memo.end()) return i->second; all.push_back(t); return memo[t] = &all.back(); }
    P mk(int o, std::initializer_list<P> x) { Term t; t.o = o; for (P y : x) t.x[t.n++] = y; return mk(t); } P mk(int o, std::initializer_list<P> x, int imm) { Term t; t.o = o; for (P y : x) t.x[t.n++] = y; t.has_imm = true; t.imm = imm; return mk(t); }
    P k(std::array<u32, 4> w) { Term t; t.o = KK; t.w = w; return mk(t); } P in(int r) { Term t; t.o = IN; t.imm = r; return mk(t); } P ld(int o, const Sum& A) { Term t; t.o = o; t.A = A; return mk(t); }

    static Sum add(const Sum& a, const Sum& b, u32 f = 1) {
        Sum d{ a.c + f * b.c, a.a }; for (auto& [x, c0] : b.a) { auto i = std::find_if(d.a.begin(), d.a.end(), [&](auto& y) { return y.first == x; }); const u32 c = (i == d.a.end() ? 0 : i->second) + f * c0; if (!c) { if (i != d.a.end()) d.a.erase(i); } else if (i == d.a.end()) d.a.push_back({ x, c }); else i->second = c; }
        if (d.a.size() > 1) std::sort(d.a.begin(), d.a.end(), [](auto& p, auto& q) { return before(Piece{ Piece::PAIR, &p }, Piece{ Piece::PAIR, &q }); }); return d;
    }
    Sum lin(P n, int q = 0) { auto i = lins.find({ n, q }); if (i != lins.end()) return i->second; Sum r = lin1(n, q); lins[{ n, q }] = r; return r; } // word q of a term as a sum
    Sum lin1(P n, int q) {
        switch (n->o) {
        case KK: return number(n->w[q]);
        case IN: return one(q ? Atom{ 'w', q, n } : Atom{ 'i', n->imm });
        case I_a: { const Sum x = lin(n->x[0], q); return add(x, lin(n->x[1], q)); }
        case I_sf: { const Sum x = lin(n->x[1], q); return add(x, lin(n->x[0], q), -1); }
        case I_ai: return add(lin(n->x[0], q), number((u32)sx(n->imm & 0x3ff, 10)));
        case I_sfi: return add(number((u32)sx(n->imm & 0x3ff, 10)), lin(n->x[0], q), -1);
        case I_shli: if ((n->imm & 63) < 32) return add({}, lin(n->x[0], q), 1u << (n->imm & 63)); break;
        case SH: { const u16* s = &n->m[4 * q]; if (s[0] < 32 && !(s[0] & 3) && s[1] == s[0] + 1 && s[2] == s[0] + 2 && s[3] == s[0] + 3) return lin(n->x[s[0] >> 4], (s[0] & 15) >> 2); if (s[0] == 128 && s[1] == 128 && s[2] == 128 && s[3] == 128) return {}; break; }
        default: break;
        }
        return one({ 'w', q, n });
    }

    // m: 16 numbers, 0..15 a byte of a, 16..31 of b, 128 zero, 255 and 384 (= 0x80 | 256) the other two constants
    P shuffle(P a, P b, std::array<u16, 16> m) {
        auto single = [&] { for (u16& x : m) if (x < 32) x &= 15; }; if (a == b) single(); if (std::none_of(m.begin(), m.end(), [](u16 x) { return x >= 16 && x < 32; })) b = a; else if (std::none_of(m.begin(), m.end(), [](u16 x) { return x < 16; })) { a = b; single(); }
        bool same = a == b; for (int k = 0; k < 16; k++) same &= m[k] == k; if (same) return a;
        if (a->o == KK && b->o == KK) { std::array<u32, 4> r{}; for (int k = 0; k < 16; k++) { const u16 x = m[k]; r[k >> 2] = r[k >> 2] << 8 | (x < 32 ? (x < 16 ? a : b)->w[(x & 15) >> 2] >> (24 - 8 * (x & 3)) & 255 : x == 128 ? 0 : x == 255 ? 255 : 128); } return this->k(r); }
        if (a == b && a->o == SH && a->x[0] == a->x[1]) { std::array<u16, 16> n; for (int k = 0; k < 16; k++) n[k] = m[k] < 32 ? a->m[m[k]] : m[k]; return shuffle(a->x[0], a->x[0], n); } // a shuffle of a shuffle
        Term t; t.o = SH; t.n = 2; t.x[0] = a; t.x[1] = b; t.m = m; return mk(t);
    }
    template <class Get> P op(const Insn& i, Get get) {
        switch (i.n) { case I_il: { const u32 v = (u32)sx(i.imm, 16); return k({ v, v, v, v }); } case I_ilh: { const u32 v = (u32)i.imm << 16 | (u32)i.imm; return k({ v, v, v, v }); } case I_ilhu: { const u32 v = (u32)i.imm << 16; return k({ v, v, v, v }); } case I_ila: { const u32 v = (u32)i.imm; return k({ v, v, v, v }); }
        case I_fsmbi: { std::array<u32, 4> w{}; for (int q = 0; q < 16; q++) if (i.imm >> (15 - q) & 1) w[q >> 2] |= 255u << (24 - 8 * (q & 3)); return k(w); } default: break; }
        if (LOADS[i.n]) {
            if (auto* c = g.constant((int)i.pc)) return k(*c); if (i.n == I_lqd) return ld(LD, add(lin(get(i.ra)), number((u32)i.imm * 16))); if (i.n == I_lqx) { const Sum x = lin(get(i.ra)); return ld(LD, add(x, lin(get(i.rb)))); }
            if (g.p.pic && i.n == I_lqr) throw No(); return ld(LD, number(i.n == I_lqa ? absaddr(i) : pcrel(i)));
        }
        P a = get(i.ra); static constexpr OpSet COPIES("ori ai rotqbii shlqbii roti shli rotmi rotmai rotqmbii"), SINGLE("fsm fsmh fsmb frest frsqest xsbh xshw gb gbh gbb clz cntb"), EITHER("a fa fm and or xor ceq mpy");
        if (i.n == I_iohl) { a = get(i.rt); if (a->o == KK) { auto w = a->w; for (u32& x : w) x |= (u32)i.imm; return k(w); } return mk(I_iohl, { a }, i.imm); }
        if (COPIES[i.n] && !i.imm) return a;
        if (i.n == I_shlqbyi || i.n == I_rotqbyi || i.n == I_rotqmbyi) { const int s = (i.n == I_rotqmbyi ? -i.imm : i.imm) & 31; std::array<u16, 16> m; for (int q = 0; q < 16; q++) m[q] = (u16)(i.n == I_rotqbyi ? (q + s) & 15 : i.n == I_shlqbyi ? (q + s < 16 ? q + s : 128) : q >= s ? q - s : 128); return shuffle(a, a, m); }
        if (i.n == I_shufb) { P c = get(i.rc); if (c->o != KK) throw No(); std::array<u16, 16> m; for (int q = 0; q < 16; q++) { const int x = c->w[q >> 2] >> (24 - 8 * (q & 3)) & 255; m[q] = (u16)(x < 128 ? x & 31 : x < 192 ? 128 : x < 224 ? 255 : 384); } return shuffle(a, get(i.rb), m); }
        if (i.n == I_fsm && a->o == KK) { std::array<u32, 4> w; for (int q = 0; q < 4; q++) w[q] = a->w[0] >> (3 - q) & 1 ? M32 : 0; return k(w); }
        if (i.n == I_cflts || i.n == I_cfltu || i.n == I_csflt || i.n == I_cuflt) return mk(i.n, { a }, (i.n == I_cflts || i.n == I_cfltu ? 173 : 155) - i.imm);
        if (i.n == I_ai && a->o == KK) { auto w = a->w; for (u32& x : w) x += (u32)i.imm; return k(w); } if (i.n == I_ai && a->o == I_ai) { const int s = a->imm + i.imm; return s >= -512 && s < 512 ? mk(I_ai, { a->x[0] }, s) : mk(I_ai, { a }, i.imm); }
        if (i.f == RI7 || i.f == RI8 || i.f == RI10) return mk(i.n, { a }, i.imm);
        if (i.f == RR) { if (SINGLE[i.n]) return mk(i.n, { a }); P b = get(i.rb); if (i.n == I_or) { if (a == b) return a; if (P u = unaligned(a, b)) return u; if (P u = unaligned(b, a)) return u; } if (EITHER[i.n] && before(b, a)) std::swap(a, b); return mk(i.n, { a, b }); }
        if (i.f == RRR) { P b = get(i.rb), c = get(i.rc); if ((i.n == I_fma || i.n == I_fnms || i.n == I_fms) && before(b, a)) std::swap(a, b); return mk(i.n, { a, b, c }); }
        throw No();
    }
    // (16 bytes around A, turned left by A) | (the next 16, turned right by 16 - A): the 16 bytes at A
    P unaligned(P a, P b) {
        if (a->o != I_shlqby || b->o != I_rotqmby || a->x[0]->o != LD || b->x[0]->o != LD) return nullptr; const Sum& A = a->x[0]->A; if (!(add(b->x[0]->A, A, -1) == number(16))) return nullptr;
        auto low = [&](P x, bool off) { if (off) { if (x->o != I_ai || x->imm != -16) return false; x = x->x[0]; } return x->o == I_andi && x->imm == 15 && lin(x->x[0]) == A; }; return low(a->x[1], false) && low(b->x[1], true) ? ld(LDU, A) : nullptr;
    }
    bool flat(P n) { auto i = flats.find(n); if (i != flats.end()) return i->second; bool r = n->o == IN || (n->o == I_ai && flat(n->x[0])); if (n->o == I_a || n->o == I_sf) { r = true; for (int k = 0; k < 2 && r; k++) r = n->x[k]->o == KK || flat(n->x[k]); } return flats[n] = r; }

    // The same term a round later: fills D. False if b is not a with moved addresses.
    bool match(P a, P b, Steps& D) {
        const std::pair key{ a, b }; if (seen.count(key)) return true; const bool f = flat(a) && flat(b); auto good = [&] { seen.insert(key); return true; };
        if (!f && (a->o != b->o || a->n != b->n || a->has_imm != b->has_imm)) return false; if (load(a)) return moved(a->A, b->A, D) && good();
        if (a == b && flat(a)) { auto [i, added] = D.t.insert({ a, Four{} }); return i->second == Four{}; }
        if (f) { Four s; for (int q = 0; q < 4; q++) { const Sum y = lin(b, q); s[q] = add(y, lin(a, q), -1); } auto [i, added] = D.t.insert({ a, s }); return i->second == s && good(); } // a pointer or a number counted up
        if (a->o == IN || a->o == KK) return a == b; for (int k = 0; k < a->n; k++) if (!match(a->x[k], b->x[k], D)) return false; return (!a->has_imm || a->imm == b->imm) && (a->o != SH || a->m == b->m) && good();
    }
    // The address or number that this one (step d) becomes a round later moves on by d again
    bool later(const Sum& A, const Sum& d, const Steps& D2) { if (d.zero() && std::any_of(A.a.begin(), A.a.end(), [](auto& x) { return wide(x.first); })) return true; auto i = D2.a.find(add(A, d)); return i != D2.a.end() && i->second == d; }
    bool later(P A, const Four& d, const Steps& D2) { Four want; for (int q = 0; q < 4; q++) want[q] = add(lin(A, q), d[q]); for (auto& [x, e] : D2.t) if (e == d) { bool same = true; for (int q = 0; q < 4 && same; q++) same = lin(x, q) == want[q]; if (same) return true; } return false; }
    // Two addresses: the atoms that are words of terms must correspond; the rest may differ by a step of registers and a constant
    bool moved(const Sum& A, const Sum& B, Steps& D) {
        std::vector<std::pair<Atom, u32>> x, y; Sum ra{ A.c, {} }, rb{ B.c, {} }; for (auto& p : A.a) (wide(p.first) ? x : ra.a).push_back(p); for (auto& p : B.a) (wide(p.first) ? y : rb.a).push_back(p); if (x.size() != y.size() || x.size() > 1) return false;
        for (size_t k = 0; k < x.size(); k++) if (x[k].second != y[k].second || x[k].first.r != y[k].first.r || !match(x[k].first.t, y[k].first.t, D)) return false;
        const Sum step = add(rb, ra, -1); return D.a.insert({ A, step }).first->second == step;
    }
};

// What a function's loop computes, or No
struct Loop {
    using Regs128 = std::array<P, 128>; using Store = std::pair<Sum, P>;
    Gen& g; int f; Terms t; std::vector<Store> stores; std::map<int, Regs128> after; std::vector<std::vector<Store>> rounds; Sum count; int j = -1; Steps step; std::map<std::pair<P, int>, P> memo; std::vector<Store> out;
    Loop(Gen& gen, int fn) : g(gen), f(fn), t(gen) {
        const auto& B = g.B; const auto& blocks = g.funcs[f]; auto inside = [&](int b) { return b >= 0 && g.owner[b] == f; }; std::vector<int> loops, order; auto itself = [&](int b) { return std::find(B[b].s.begin(), B[b].s.end(), B[b].a) != B[b].s.end(); };
        for (int b : blocks) if (itself(b)) loops.push_back(b); if (loops.size() != 1) throw No(); const int L = loops[0]; for (int b : blocks) if (b != L && B[b].s.size() > 1) throw No();
        for (int b = f;;) {
            order.push_back(b); if (b == L) { int n = -1; for (size_t k = B[b].s.size(); k--;) if (B[b].s[k] != B[b].a) n = B[b].sx[k]; b = n; } else if (B[b].kind == BI) break; else if (B[b].s.size() == 1) b = B[b].sx[0]; else throw No();
            if (!inside(b) || std::find(order.begin(), order.end(), b) != order.end()) throw No();
        }
        if (B[L].kind != COND || std::count(order.begin(), order.end(), L) != 1 || order.size() != blocks.size()) throw No(); const Insn last = B[L].ins.back(); if (last.n != I_brnz) throw No();
        Regs128 R{}; auto get = [&](int r) { if (!R[r]) R[r] = t.in(r); return R[r]; }; static constexpr OpSet CHANNEL("rdch rchcnt wrch fscrrd fscrwr mfspr mtspr"), PASS = PAD | COND_BR | OpSet("br bi");
        auto run = [&](const std::vector<Insn>& ins, std::vector<Store>& o) {
            for (const Insn& i : ins) {
                if (PAD[i.n]) continue; if (STORES[i.n]) { if (i.n != I_stqd && i.n != I_stqx) throw No(); const Sum x = t.lin(get(i.ra)); const Sum A = t.add(x, i.n == I_stqd ? number((u32)i.imm * 16) : t.lin(get(i.rb))); o.push_back({ A, get(i.rt) }); continue; }
                if (PASS[i.n]) continue; const int d = def(i); if (d < 0 || CHANNEL[i.n]) throw No(); P v = t.op(i, get); R[d] = v;
            }
        };
        const size_t at = std::find(order.begin(), order.end(), L) - order.begin(); std::vector<Store> early; for (size_t k = 0; k < at; k++) run(B[order[k]].ins, early); if (!early.empty()) throw No();
        const auto& loop = B[L].ins; M reads = 0, wr = 0; for (const Insn& i : loop) { reads |= uses(i).mask() & ~wr; wr |= defs(i); }
        std::vector<Regs128> heads; std::vector<Sum> counts;
        for (int n = 0; n < ROUNDS; n++) {
            Regs128 head{}; each_bit(reads, [&](int r) { head[r] = get(r); }); heads.push_back(head); std::vector<Store> o, end; run(loop, o); rounds.push_back(o); counts.push_back(t.lin(get(last.rt)));
            const Regs128 keep = R; for (size_t k = at + 1; k < order.size(); k++) run(B[order[k]].ins, end); if (!end.empty()) throw No(); after[n + 1] = R; R = keep;
        }
        count = t.add(counts[0], number(1)); for (int n = 0; n < ROUNDS; n++) if (!(t.add(count, number(n + 1), -1) == counts[n])) throw No(); for (auto& x : count.a) if (x.first.k != 'i') throw No(); // how many rounds
        auto match = [&](int a, Steps& D) { t.seen.clear(); bool ok = true; for (int r = 0; r < 128 && ok; r++) if (has(reads, r)) ok = t.match(heads[a][r], heads[a + 1][r], D); return ok; };
        for (int n = 2; n < ROUNDS - 2 && j < 0; n++) { // rounds repeat
            Steps D, D2; if (!match(n, D) || !match(n + 1, D2)) continue; bool ok = true; for (auto& [A, d] : D.a) if (!(ok = t.later(A, d, D2))) break; if (ok) for (auto& [A, d] : D.t) if (!(ok = t.later(A, d, D2))) break; if (ok) j = n;
        }
        if (j < 0) throw No(); const auto &a = rounds[j], &b = rounds[j + 1]; t.seen.clear(); if (a.size() != b.size() || a.empty()) throw No(); for (size_t k = 0; k < a.size(); k++) if (!t.moved(a[k].first, b[k].first, step) || !t.match(a[k].second, b[k].second, step)) throw No();
        for (int n = 0; n < ROUNDS; n++) { std::vector<Store> l; for (auto& [A, x] : a) { const Sum s = this->at(A, n - j); l.push_back({ s, term(x, n - j) }); } if (l != rounds[n]) throw No(); }
        for (auto& [A, x] : a) { const Sum s = this->at(A, -j); out.push_back({ s, term(x, -j) }); } // as of round 0
        Steps st; t.seen.clear(); for (size_t k = 0; k < rounds[0].size() && k < rounds[1].size(); k++) { t.moved(rounds[0][k].first, rounds[1][k].first, st); t.match(rounds[0][k].second, rounds[1][k].second, st); } step = std::move(st);
    }
    const Sum& step_of(const Sum& A) const { auto i = step.a.find(A); if (i == step.a.end()) die("pairs: an address without a step"); return i->second; }
    Sum at(const Sum& A, int n) { Sum c = number(A.c); for (auto& [x, f_] : A.a) c = t.add(c, one(wide(x) ? Atom{ 'w', x.r, term(x.t, n) } : x, f_)); return t.add(c, step_of(A), (u32)n); }
    P term(P x, int n) {
        auto i = memo.find({ x, n }); if (i != memo.end()) return i->second; P r = x;
        if (x->o == KK) {} else if (t.flat(x)) { auto s = step.t.find(x); if (s != step.t.end() && !(s->second == Four{})) throw No(); } // a number counted up is used
        else if (load(x)) r = t.ld(x->o, at(x->A, n)); else { Term y = *x; for (int k = 0; k < y.n; k++) y.x[k] = term(x->x[k], n); r = t.mk(y); }
        return memo[{ x, n }] = r;
    }
    // Register r after the loop, for n rounds, as a term whose addresses have n in them. Found from a few n and compared for all that were run.
    P behind(int r) {
        P a = after[j + 1][r], b = after[j + 2][r]; Steps D; t.seen.clear(); if (!b) die("pairs: a register that is gone"); if (!t.match(a, b, D)) throw No(); std::swap(step, D); std::map<std::pair<P, int>, P> mine; std::swap(memo, mine); bool ok = true;
        try { for (int n = 1; n <= ROUNDS && ok; n++) ok = term(a, n - j - 1) == after[n][r]; } catch (No) { ok = false; } std::swap(step, D); std::swap(memo, mine); if (!ok) throw No();
        std::unordered_map<P, P> made; const std::function<P(P)> go = [&](P x) -> P {
            if (auto i = made.find(x); i != made.end()) return i->second; P y = x;
            if (load(x)) { const Sum& d = D.a.at(x->A); const Sum A = t.add(x->A, d, (u32) - (j + 1)); if (!d.a.empty() && (d.a.size() > 1 || d.c || d.a[0].second != 1 || d.a[0].first.k != 'i')) throw No(); y = t.ld(x->o, t.add(A, d.zero() ? Sum{} : one(d.a.empty() ? Atom{ 'i', -1 } : Atom{ 'n', d.a[0].first.r }, d.c ? d.c : 1))); }
            else if (x->o != IN && x->o != KK) { Term q = *x; for (int k = 0; k < q.n; k++) q.x[k] = go(x->x[k]); y = t.mk(q); } return made[x] = y; }; return go(a);
    }
};

// ---- writing it out
static constexpr OpSet WIDE("ai a sf sfi and or xor andc andi selb mpy mpya xsbh xshw ceq cgt clgt clgth ceqi cgti clgti shl rotm rotma shli rotmi rotmai rotqbii cflts csflt cuflt");
static bool is_float(int o) { return o < OPS && FAST[(Op)o]; }
static bool same_zero(int o) { return o == I_cflts || o == I_cfltu || o == RSQRT || o == RSQRT1; } // -0 and +0 give the same
static Str call(int o) { return o == I_and ? "and_" : o == I_or ? "or_" : o == I_xor ? "xor_" : name_of(o); }
static Str words(const std::array<u32, 4>& w) { return S("K(", h(w[0]), ", ", h(w[1]), ", ", h(w[2]), ", ", h(w[3]), ")"); }
static std::array<u32, 4> packed(const std::array<u8, 16>& b) { std::array<u32, 4> w; for (int k = 0; k < 4; k++) w[k] = (u32)b[4 * k] << 24 | b[4 * k + 1] << 16 | b[4 * k + 2] << 8 | b[4 * k + 3]; return w; }

struct Writer {
    Loop& L; Terms& t; int f; Str name; std::vector<Str> lines; std::set<int> regs; int nid = 0, cost = 0; Str note; std::unordered_map<P, bool> inv; std::unordered_map<P, P> pre; using Key = std::pair<Sum, Sum>;
    std::vector<std::pair<Key, Str>> bases; std::vector<Key> used; std::vector<Loop::Store> stores; std::vector<P> once; std::unordered_map<P, Str> ids, rev; std::unordered_map<P, int> slot;
    Writer(Loop& l, const Str& n) : L(l), t(l.t), f(l.g.B[l.f].a), name(n) { for (auto& [A, x] : L.out) stores.push_back({ A, plus0(prepare(x)) }); write(); }

    // A term as it is computed here: pairs of estimate and interpolation, and +0 where something looks at the bits of a float result
    P prepare(P x) {
        if (auto i = pre.find(x); i != pre.end()) return i->second; P r = x; const int o = x->o;
        if (load(x)) { for (P y : parts(x)) prepare(y); } else if (o == KK || o == IN) {} else if (o == I_frest || o == I_frsqest) throw No();
        else if (o == I_fi) { P a = x->x[0], b = x->x[1]; if (b->o != I_frsqest || b->x[0] != a) throw No(); a = prepare(a); bool spread = a->o == SH; for (int k = 4; k < 16 && spread; k++) spread = a->m[k] == a->m[k & 3]; r = t.mk(spread ? RSQRT1 : RSQRT, { a }); }
        else if (o == SH) { P a = prepare(x->x[0]); r = t.shuffle(a, prepare(x->x[1]), x->m); }
        else { if (!is_float(o) && (o >= OPS || !WIDE[(Op)o])) throw No(); Term y = *x; for (int k = 0; k < y.n; k++) y.x[k] = prepare(x->x[k]); if (!is_float(o) && !same_zero(o)) for (int k = 0; k < y.n; k++) y.x[k] = plus0(y.x[k]); r = t.mk(y); }
        return pre[x] = r;
    }
    P plus0(P x) { if (is_float(x->o)) return t.mk(NZ, { x }); if (x->o == SH) { P a = plus0(x->x[0]); return t.shuffle(a, plus0(x->x[1]), x->m); } return x; } // x with +0 for -0, if a float operation made it

    enum Way { PREPARED, PLAIN, NO_ADDRESSES };                        // the parts of a load: as they are computed here; as they are; none (what only the addresses of the first loop need)
    std::vector<P> order(const std::vector<P>& roots, Way way = PREPARED) {
        std::unordered_set<P> seen; std::vector<P> out; const std::function<void(P)> go = [&](P x) { if (!seen.insert(x).second) return; if (!load(x) || way == PLAIN) for (P y : parts(x)) go(y); else if (way == PREPARED) for (P y : parts(x)) go(pre.at(y)); out.push_back(x); }; for (P x : roots) go(x); return out;
    }
    bool fixed(P x) { if (auto i = inv.find(x); i != inv.end()) return i->second; bool r; if (load(x)) { auto s = L.step.a.find(x->A); r = s != L.step.a.end() && s->second.zero() && parts(x).empty(); } else { r = true; for (P y : parts(x)) if (!(r = fixed(y))) break; } return inv[x] = r; } // the same in every round
    Str reg(int r) { if (r < 0) return "n"; regs.insert(r); return S("g", r); }
    Str sum(const Sum& s) { // a sum of registers and a constant
        std::vector<Str> l; for (auto& [a, c] : s.a) { if (a.k == 'n') { l.push_back("n * " + reg(a.r)); continue; } if (a.k != 'i') throw No(); const Str r = reg(a.r); l.push_back(c == 1 ? r : h(c) + "u * " + r); } if (s.c || l.empty()) l.push_back(h(s.c) + "u"); return join(l, " + ");
    }

    // Which values to look at, by the rules of float runs. Fixed values that floats read are looked at once, before the loop.
    std::pair<int, std::vector<P>> limits(const std::vector<P>& nodes) {
        Limits p; std::unordered_map<P, int> no; std::vector<P> names; std::vector<int> dummy; auto fresh = [&](P x, int b) { names.push_back(x); p.base.push_back(b); return no[x] = (int)names.size() - 1; };
        for (P x : nodes) {
            const int o = x->o; if (o == KK) { fresh(x, bound({ 'c', 0, x->w })); continue; } if (o == I_csflt || o == I_cuflt) { fresh(x, 32 - x->imm); continue; } if (fixed(x)) { fresh(x, 31); once.push_back(x); continue; }
            if (is_float(o)) { std::vector<int> a; for (int k = 0; k < x->n; k++) a.push_back(no.at(x->x[k])); const int v = fresh(x, NONE); p.ops.push_back({ o == I_fm ? Limits::MUL : a.size() == 2 ? Limits::ADD : Limits::MAD, v, a }); continue; }
            if (o == NZ) { no[x] = no.at(x->x[0]); continue; }
            if (o == RSQRT || o == RSQRT1) { const int a = no.at(x->x[0]), d = (int)names.size(); names.push_back(nullptr); p.base.push_back(NONE); dummy.push_back(d); p.ops.push_back({ Limits::ADD, d, { a, a } }); fresh(x, NONE); continue; }
            if (o == SH) { std::array<u8, 16> m; for (int k = 0; k < 16; k++) m[k] = (u8)(x->m[k] < 32 ? x->m[k] : x->m[k] == 128 ? 128 : 0xe0); const Selected s = selected({}, {}, packed(m)); if (s.how == 'm') { std::vector<int> a; for (int k = 0; k < s.n; k++) a.push_back(no.at(x->x[s.src[k]])); const int v = fresh(x, NONE); p.ops.push_back({ Limits::MAX, v, a }); continue; } if (s.how == 'c') { fresh(x, ZERO_BOUND); continue; } }
            fresh(x, NONE);
        }
        p.solve(); std::vector<char> in(names.size()); std::vector<int> work; std::unordered_map<int, const std::vector<int>*> back; auto need = [&](int q) { if (!in[q]) { in[q] = 1; work.push_back(q); } };
        for (auto& o : p.ops) if (o.how == Limits::MAX) back[o.v] = &o.x; else for (int q : o.x) need(q); while (!work.empty()) { const int v = work.back(); work.pop_back(); if (auto i = back.find(v); i != back.end()) for (int q : *i->second) need(q); }
        std::erase_if(once, [&](P x) { return !in[no[x]]; }); for (int d : dummy) if (p.checks[d]) throw No(); // a look at the root of nothing
        std::unordered_set<P> looked; for (size_t v = 0; v < names.size(); v++) if (p.checks[v] && names[v]) looked.insert(names[v]); std::vector<P> l; for (P x : nodes) if (looked.count(x)) l.push_back(x); return { p.K, l };
    }

    Str mask(const std::array<u16, 16>& m, int side, bool memory) { // host mask of a shuffle for one of its two sources
        u8 b[16]; memset(b, 0x80, 16); for (int k = 0; k < 16; k++) if (const int x = m[k]; x < 32 && x >> 4 == side) b[15 - k] = (u8)(memory ? x & 15 : 15 - (x & 15)); std::array<u32, 4> w; for (int k = 0; k < 4; k++) w[3 - k] = b[4 * k] | b[4 * k + 1] << 8 | b[4 * k + 2] << 16 | (u32)b[4 * k + 3] << 24; return words(w);
    }
    const Str& var(P x, bool bits = false) const { return load(x) && !bits ? rev.at(x) : ids.at(x); }
    Str code(P x) { // C++ for a term whose parts are variables
        const int o = x->o; if (o == KK) return "two(" + words(x->w) + ")"; if (o == IN) return S("two(c.r[", x->imm, "])"); if (load(x)) return S(o == LD ? "raw" : "rawu", "(ls, ", address(x->A), ")"); if (o == NZ) return "nz(" + var(x->x[0]) + ")";
        if (o == SH) {
            std::vector<Str> part; for (int s = 0; s < 2; s++) if (std::any_of(x->m.begin(), x->m.end(), [&](u16 q) { return q < 32 && q >> 4 == s; })) { P y = x->x[s]; part.push_back(S("pick(", var(y, true), ", ", mask(x->m, s, load(y)), ")")); }
            if (std::any_of(x->m.begin(), x->m.end(), [](u16 q) { return q == 255 || q == 384; })) { std::array<u8, 16> b; for (int k = 0; k < 16; k++) b[k] = (u8)(x->m[k] == 255 ? 255 : x->m[k] == 384 ? 128 : 0); part.push_back("two(" + words(packed(b)) + ")"); } // the constant bytes
            if (part.empty()) die("pairs: a shuffle of nothing"); return part.size() == 1 ? part[0] : part.size() == 2 ? S("or_(", part[0], ", ", part[1], ")") : S("or_(or_(", part[0], ", ", part[1], "), ", part[2], ")");
        }
        std::vector<Str> a; for (int k = 0; k < x->n; k++) a.push_back(var(x->x[k])); if (o == I_cflts || o == I_csflt || o == I_cuflt) { if (x->imm < 0 || x->imm > 64) throw No(); return S(name_of(o), "<", x->imm, ">(", a[0], ")"); } if (x->has_imm) a.push_back(S(x->imm)); return S(call(o), "(", join(a, ", "), ")");
    }
    Str address(const Sum& A) {
        for (auto& [a, c] : A.a) if (wide(a)) { const Str e = S("at[k >> 1][", slot.at(pre.at(a.t)), "]"), more = A.c ? S(" + ", h(A.c), "u") : ""; return S(e, "[", 3 - a.r, "]", more, ", ", e, "[", 7 - a.r, "]", more); }
        const auto [b, off] = base(A, L.step_of(A)); return off != "0" ? S(b, " + ", off, ", ", b, "b + ", off) : S(b, ", ", b, "b");
    }
    std::pair<Str, Str> base(const Sum& A, const Sum& step) { // (variable, offset): addresses that differ by a constant share a variable
        for (auto& [key, v] : bases) if (key.second == step && key.first.a == A.a) if (const s32 d = (s32)(A.c - key.first.c); d > -4096 && d < 4096) { if (std::find(used.begin(), used.end(), key) == used.end()) used.push_back(key); return { v, d ? h(d) + "u" : "0" }; }
        const Str v = S("p", bases.size()); bases.push_back({ { A, step }, v }); used.push_back({ A, step }); return { v, "0" };
    }

    void write() {
        Gen& g = L.g; const auto& B = g.B; int end = -1; for (int b : g.funcs[L.f]) if (B[b].kind == BI) { end = b; break; } std::vector<std::pair<int, P>> back; for (int r = 0; r < 128; r++) if (has(g.pre[end], r) && L.after[L.j + 1][r]) back.push_back({ r, L.behind(r) }); // (registers without a term have not changed)
        std::vector<P> roots; for (auto& s : stores) roots.push_back(s.second); const std::vector<P> nodes = order(roots);
        struct Group { std::vector<std::pair<Atom, u32>> atoms; Sum step; bool store; u32 at; s64 lo = 0, hi = 0; }; std::vector<Group> groups; // addresses that differ by constants
        auto group = [&](const Sum& A, const Sum& step, int size, bool store) {
            for (auto& a : A.a) if (wide(a.first)) return; auto q = std::find_if(groups.begin(), groups.end(), [&](const Group& x) { return x.atoms == A.a && x.step == step && x.store == store; }); if (q == groups.end()) { groups.push_back({ A.a, step, store, A.c }); q = groups.end() - 1; }
            const s64 d = (s32)(A.c - q->at); q->lo = std::min(q->lo, d); q->hi = std::max(q->hi, d + size); };
        struct Moving { P n; s64 lo, hi; }; std::vector<Moving> moving; // terms whose words are addresses -> the constants added to them
        for (P x : nodes) if (load(x)) {
            const Sum& A = x->A; std::vector<std::pair<Atom, u32>> w; for (auto& a : A.a) if (wide(a.first)) w.push_back(a); if (w.empty()) { group(A, L.step_of(A), x->o == LD ? 16 : 32, false); continue; }
            auto s = L.step.a.find(A); if (w.size() != 1 || w[0].second != 1 || A.a.size() != 1 || x->o != LD || (s != L.step.a.end() && !s->second.zero())) throw No(); P n = pre.at(w[0].first.t); auto m = std::find_if(moving.begin(), moving.end(), [&](auto& y) { return y.n == n; });
            if (m == moving.end()) { moving.push_back({ n, A.c, A.c }); m = moving.end() - 1; } const s64 d = (s32)A.c; m->lo = std::min(m->lo, d); m->hi = std::max(m->hi, d);
        }
        for (auto& [A, x] : stores) group(A, L.step_of(A), 16, true);
        for (auto& [r, e] : back) for (P x : order({ e }, PLAIN)) if (load(x)) { for (auto& a : x->A.a) if (a.first.k == 'w') throw No(); group(x->A, {}, x->o == LD ? 16 : 32, false); }
        std::vector<Str> body; auto put_line = [&](Str s) { body.push_back(std::move(s)); }; auto give_up = [&](int why) { return S("{ KZ_PAIRS(\"", name, "\", ", why, ", n); return false; }"); };
        put_line(S("  const uint32_t n = ", sum(L.count), "; if (n - ", LEAST, " >= ", MOST - LEAST + 1, "u) ", give_up(1))); put_line("  bool ok = true;");
        for (size_t k = 0; k < groups.size(); k++) {
            const Group& q = groups[k]; const Sum b = t.add({ q.at, q.atoms }, number((u32)q.lo)); const Str from = sum(b); put_line(S("  const Span u", k, " = span(ok, ", from, ", (int32_t)(", sum(q.step), "), n, ", q.hi - q.lo, ");", q.store ? " // written" : "")); if (!q.store) continue;
            std::vector<s64> off; for (auto& [A, x] : stores) if (A.a == q.atoms && L.step_of(A) == q.step) off.push_back((s32)(A.c - q.at)); std::sort(off.begin(), off.end()); const s64 s = (s32)q.step.c; bool bad = !q.step.a.empty() || s < 16 || s & 15 || off.back() - off[0] > s - 16; for (size_t j = 1; j < off.size(); j++) bad |= off[j] - off[j - 1] < 16; if (bad) throw No(); // stores over one another
        }
        for (size_t k = 0; k < groups.size(); k++) for (size_t m = 0; m < groups.size(); m++) if (groups[k].store && (!groups[m].store || m > k)) put_line(S("  ok &= apart(u", k, ", u", m, ");")); put_line("  if (!ok) " + give_up(2));
        std::unordered_set<P> needrev; for (P x : nodes) if (x->o != SH && !load(x)) for (P y : parts(x)) if (load(y)) needrev.insert(y); for (P x : roots) if (load(x)) needrev.insert(x);
        auto put = [&](P x, std::vector<Str>& to, const char* ind) { const Str v = ids[x] = S("v", ++nid); to.push_back(S(ind, "const W ", v, " = ", code(x), ";")); if (needrev.count(x)) { to.push_back(S(ind, "const W ", v, "r = wrev(", v, ");")); rev[x] = v + "r"; } };
        for (size_t k = 0; k < moving.size(); k++) slot[moving[k].n] = (int)k; for (P x : nodes) if (fixed(x)) { if (load(x)) throw No(); put(x, body, "  "); } // what does not change
        const auto [K, checks] = limits(nodes); for (P x : once) put_line(S("  if (beyond2<31>(sq(", var(x), "))) ", give_up(3))); std::vector<P> first, movers; for (auto& m : moving) movers.push_back(m.n); for (P x : order(movers)) if (!fixed(x)) first.push_back(x);
        auto loop = [&](const std::vector<P>& l, const std::function<void(std::vector<Str>&)>& tail) {
            used.clear(); std::vector<Str> inner; for (P x : l) put(x, inner, "    "); tail(inner); auto of = [&](const Key& k) -> const Str& { for (auto& b : bases) if (b.first == k) return b.second; die("pairs: no base"); };
            put_line("  {"); for (auto& k : used) put_line(S("  uint32_t ", of(k), " = ", sum(k.first), ";")); put_line("  for (uint32_t k = 0; k < n; k += 2) {"); for (auto& k : used) { const Str& b = of(k); put_line(S("    const uint32_t ", b, "b = k + 1 < n ? ", b, " + ", sum(k.second), " : ", b, ";")); }
            for (auto& x : inner) put_line(x); for (auto& k : used) put_line(S("    ", of(k), " += 2 * (", sum(k.second), ");")); put_line("  } }"); };
        if (!moving.empty()) {
            put_line(S("  alignas(32) uint32_t at[", MOST / 2, "][", moving.size(), "][8]; W bad = _mm256_setzero_si256();"));
            loop(first, [&](std::vector<Str>& I) { for (auto& m : moving) { I.push_back(S("    _mm256_store_si256((W*)at[k >> 1][", slot[m.n], "], ", ids.at(m.n), ");")); for (size_t k = 0; k < groups.size(); k++) if (groups[k].store) I.push_back(S("    bad = or_(bad, touches(", ids.at(m.n), ", u", k, ", ", h(m.lo), "u, ", h(m.hi), "u));")); } });
            put_line("  if (any(bad)) " + give_up(4)); bases.clear(); for (P x : first) { ids.erase(x); rev.erase(x); }
        }
        std::vector<P> rest; for (P x : order(roots, NO_ADDRESSES)) if (!fixed(x)) rest.push_back(x); put_line("  __m256 over = _mm256_setzero_ps();");
        loop(rest, [&](std::vector<Str>& I) {
            for (auto& [A, x] : stores) { const auto [b, off] = base(A, L.step_of(A)); const Str o = off != "0" ? " + " + off : ""; I.push_back(S("    st2(ls, ", b, o, ", ", b, "b", o, ", ", var(x), ");")); }
            std::vector<Str> q; for (size_t k = 0; k < checks.size(); k += 4) { Str e; for (size_t m = k; m < k + 4 && m < checks.size(); m++) e = e.empty() ? S("sq(", var(checks[m]), ")") : S("sq(", var(checks[m]), ", ", e, ")"); q.push_back(S("o", k / 4)); I.push_back(S("    const __m256 ", q.back(), " = ", e, ";")); }
            while (q.size() > 1) { std::vector<Str> n; for (size_t k = 0; k + 1 < q.size(); k += 2) n.push_back(S("plus(", q[k], ", ", q[k + 1], ")")); if (q.size() & 1) n.push_back(q.back()); q = n; } if (!q.empty()) I.push_back(S("    over = plus(over, ", q[0], ");")); });
        put_line(S("  if (beyond2<", K, ">(over)) ", give_up(5)));
        for (auto& [r, e] : back) { // registers that stay behind, by the exact operations
            std::unordered_map<P, Str> vs;
            for (P x : order({ e }, PLAIN)) {
                const Str v = vs[x] = S("v", ++nid); std::vector<Str> a; if (!load(x)) for (P y : parts(x)) a.push_back(vs.at(y)); const int o = x->o; Str s;
                if (o == KK) s = words(x->w); else if (o == IN) s = S("c.r[", x->imm, "]"); else if (o == LD) s = S("ld(ls, ", sum(x->A), ")"); else if (o == LDU) s = S("rev(lu(ls + (", sum(x->A), ")))");
                else if (o == SH) { std::array<u8, 16> m; for (int k = 0; k < 16; k++) { const u16 q = x->m[k]; m[k] = (u8)(q < 32 ? q : q == 128 ? 0x80 : q == 255 ? 0xc0 : 0xe0); } s = S("shufb(", a[0], ", ", a[1], ", ", words(packed(m)), ")"); }
                else if (o == I_cflts || o == I_csflt || o == I_cuflt || o == I_cfltu) s = S(name_of(o), "<", x->imm, ">(", a[0], ")"); else { if (x->has_imm) a.push_back(S(x->imm)); s = S(call(o), "(", join(a, ", "), ")"); }
                put_line(S("  const V ", v, " = ", s, ";"));
            }
            put_line(S("  c.r[", r, "] = ", vs.at(e), ";"));
        }
        put_line(S("  KZ_PAIRS(\"", name, "\", 0, n); return true;")); lines.push_back(S("// ", x5(f), "'s loop, two rounds at once: ", rest.size(), " operations, ", checks.size(), " looks (pairs.py)")); lines.push_back(S("static __declspec(noinline) bool two_", x5(f), "(SpuContext& c, uint8_t* ls) {"));
        if (!regs.empty()) { std::vector<Str> l; for (int r : regs) l.push_back(S("g", r, " = cw(c.r[", r, "])")); lines.push_back("  const uint32_t " + join(l, ", ") + ";"); } lines.insert(lines.end(), body.begin(), body.end()); lines.push_back("}\n"); cost = (int)rest.size();
    }
};

std::pair<std::vector<Str>, Str> loop_of(Gen& g, int f, bool& twice) {
    twice = false; try { Loop L(g, f); Writer w(L, S(g.p.name, " ", x5(g.B[f].a))); if (w.cost < 4) return {}; twice = true; return { w.lines, S(w.cost) }; } catch (No) { return {}; }
}
}
