// Finds code, control flow and function boundaries in one SPU program
#include "spu.h"

namespace spu {
// Values tracked within a basic block: absolute, or relative = plus the load bias. Preferred word only.
struct Word { u8 k = 0; u32 v = 0; }; enum : u8 { ABS = 1, REL = 2 };
static void step(Word* st, const Insn& i, const Program& p) {
    const Word a = st[i.ra], b = st[i.rb]; Word v;
    switch (i.n) {
    case I_ila: v = { ABS, (u32)i.imm }; break;
    case I_il: v = { ABS, (u32)imm16(i) }; break;
    case I_ilhu: v = { ABS, (u32)i.imm << 16 }; break;
    case I_ilh: v = { ABS, (u32)i.imm << 16 | (u32)i.imm }; break;
    case I_iohl: if (st[i.rt].k == ABS) v = { ABS, st[i.rt].v | (u32)i.imm }; break;
    case I_brsl: case I_brasl: v = { p.pic ? REL : ABS, i.pc + 4 }; break;
    case I_ai: if (a.k) v = { a.k, a.v + (u32)i.imm }; break;
    case I_andi: if (a.k == ABS) v = { ABS, a.v & (u32)i.imm }; break;
    case I_ori: case I_shlqbyi: case I_rotqbyi: if (!i.imm) v = a; break;
    case I_a: if (a.k && b.k && (a.k == ABS || b.k == ABS)) v = { a.k == REL || b.k == REL ? REL : ABS, a.v + b.v }; break;
    case I_sf: if (a.k && b.k) { if (a.k == ABS) v = { b.k, b.v - a.v }; else if (b.k == REL) v = { ABS, b.v - a.v }; } break; // rb - ra
    default: break;
    }
    if (const int d = def(i); d >= 0) st[d] = v;
}

Analysis::Analysis(const Program& q) : p(q) { s64 top = 0; for (auto& t : p.text) top = std::max(top, t.second); at.resize(top / 4 + 2); table.resize(at.size()); facts_.resize(at.size()); run(); }

const Insn* Analysis::fetch(s64 a) {
    if (const Insn* i = get(a)) return i; if (!p.in_text(a) || a & 3 || in_table(a)) return nullptr;
    Insn i; if (!code_at(a, i)) return nullptr; insn.push_back(i); at[a >> 2] = (int)insn.size(); return &insn.back();
}

// Is there a decodable run of code from a to an unconditional transfer?
bool Analysis::plausible(s64 a) const {
    for (int n = 0; n < 4000; n++, a += 4) {
        if (get(a)) return n > 0; if (!p.in_text(a) || in_table(a)) return false;
        Insn i; if (!code_at(a, i) || i.n == I_stop || i.n == I_mfspr || i.n == I_mtspr || i.n == I_iret || i.n == I_bisled) return false;
        // A relative call may leave the program: jobs call resident code after their image (wws31: brsl to 0x49a8), and translated functions do so everywhere. Rejecting it left out functions reached only
        // through an address constant whenever they made such a call (wws31 0x36e8: "branch to an address that was not recompiled" in Corinth Sands).
        if (const int t = target(i); t >= 0 && (i.n == I_bra || i.n == I_brasl || (!p.in_text(t) && i.n != I_brsl))) return false;
        if (i.n == I_br || i.n == I_bra) return true; if (i.n == I_bi) return !(i.word & 0x13c07f);    // reserved fields clear; D and E allowed
    }
    return false;
}

// GCC places the jump table right after the bi. The bound is the clgti before it. Empty: no table.
std::vector<int> Analysis::find_table(int pc) {
    s64 limit = 0; for (s64 a = pc - 4; a > pc - 240; a -= 4) { Insn i; if (const Insn* q = get(a)) i = *q; else if (!p.in_text(a) || !code_at(a, i)) break; if (i.n == I_clgti && i.imm > 0) { limit = i.imm + 1; break; } if (END[i.n]) break; }
    const s64 t = pc + 4; auto ok = [&](s64 x) { return p.in_text(x) && !(x & 3); }; std::vector<s64> out;
    if (limit) {
        std::vector<s64> w, rel; for (s64 k = 0; k < limit; k++) { const s64 x = p.word(t + 4 * k); if (x < 0) return {}; w.push_back(x); rel.push_back((u32)(t + x)); }
        auto good = [&](const std::vector<s64>& l) { return std::all_of(l.begin(), l.end(), ok); }; const auto &a = p.pic ? rel : w, &b = p.pic ? w : rel; // position independent code stores offsets from the table, fixed code addresses
        if (good(a)) out = a; else if (good(b)) out = b; else limit = 0;
    }
    if (!limit) { // entries run up to the first case body that follows the table
        bool found = false;
        for (int k = 0; k < 2 && !found; k++) {
            const s64 base = (k == 0) == p.pic ? t : 0; out.clear(); s64 end = p.text.back().second;
            for (s64 a = t; a < end; a += 4) { const s64 x = p.word(a); if (x < 0) die(p.name + ": a jump table outside of the image"); if (!x || !ok(x + base) || get(a)) break; out.push_back(x + base); if (x + base > t) end = std::min(end, x + base); }
            found = out.size() >= 2 && std::all_of(out.begin(), out.end(), [&](s64 x) { Insn i; return code_at(x, i); });
        }
        if (!found) return {}; limit = (s64)out.size();
    }
    for (s64 k = 0; k < limit; k++) { const s64 a = t + 4 * k; if (!(a & 3) && (size_t)(a >> 2) < table.size()) table[a >> 2] = 1; } return { out.begin(), out.end() };
}

void Analysis::trace(std::vector<s64> work) {
    std::sort(work.begin(), work.end());
    while (!work.empty()) {
        s64 a = work.back(); work.pop_back(); if (!leaders.insert(a).second) continue; Word st[128];
        auto jump_to = [&](const Insn& i, bool& known) { const Word v = st[i.ra]; const_br.erase((int)a); known = v.k == (p.pic ? REL : ABS) && p.in_text(v.v) && !(v.v & 3); if (known) { const_br[(int)a] = (int)v.v; work.push_back(v.v); } };
        for (;;) {
            const bool fresh = !get(a); const Insn* q = fetch(a); if (!q) { bad.push_back({ a, p.in_text(a) ? "undecodable" : "outside text" }); break; }
            const Insn i = *q; const int t = target(i);
            if (i.n == I_ila && p.in_text(i.imm) && !(i.imm & 3)) seen_const.insert(i.imm);
            if (i.n == I_rdch || i.n == I_wrch || i.n == I_rchcnt) {
                channels[{ NAME[i.n], i.ra }] += fresh;
                if (i.n == I_wrch && i.ra == 21 && fresh) { const int k = st[i.rt].k ? (int)(st[i.rt].v & 0xff) : -1; auto m = std::find_if(mfc.begin(), mfc.end(), [&](auto& x) { return x.first == k; }); if (m == mfc.end()) mfc.push_back({ k, 1 }); else m->second++; }
            }
            Ea ea; const Word x = st[i.ra], y = st[i.rb];
            switch (i.n) {
            case I_lqd: case I_stqd: if (x.k) ea = { x.k, (int)(x.v + (u32)i.imm * 16) }; break;
            case I_lqr: case I_stqr: ea = { p.pic ? REL : ABS, pcrel(i) }; break;
            case I_lqa: case I_stqa: ea = { ABS, absaddr(i) }; break;
            case I_lqx: case I_stqx: if (x.k && y.k && (x.k == ABS || y.k == ABS)) ea = { x.k == REL || y.k == REL ? REL : ABS, (int)(x.v + y.v) }; break;
            default: break;
            }
            ea.ea &= 0x3fff0; facts_[a >> 2] = ea;
            if (i.n == I_brsl || i.n == I_brasl) {
                if (t == a + 4) { step(st, i, p); a += 4; if (leaders.count(a)) break; continue; } // reads the program counter
                if (p.in_text(t)) { call_targets.insert(t); work.push_back(t); } work.push_back(a + 4); break;
            }
            if (CALLS[i.n]) { work.push_back(a + 4); break; }
            if (i.n == I_br || i.n == I_bra) { if (p.in_text(t)) work.push_back(t); break; }
            if (t >= 0) { work.push_back(t); work.push_back(a + 4); break; }
            if (IND_COND[i.n]) { bool k; jump_to(i, k); work.push_back(a + 4); break; }
            if (i.n == I_bi) {
                bool k; jump_to(i, k);
                if (!k && i.ra) {
                    const int pc = (int)a;
                    if (auto l = loops.find(pc); l != loops.end() && !jumps.count(pc)) work.push_back(l->second);
                    else { if (!jumps.count(pc)) if (auto tb = find_table(pc); !tb.empty()) jumps[pc] = tb; if (auto j = jumps.find(pc); j != jumps.end()) work.insert(work.end(), j->second.begin(), j->second.end()); else if (std::find(unresolved.begin(), unresolved.end(), pc) == unresolved.end()) unresolved.push_back(pc); }
                }
                break;
            }
            if (i.n == I_iret) break; if (i.n == I_stop || i.n == I_stopd) { work.push_back(a + 4); break; }
            step(st, i, p); a += 4; if (leaders.count(a)) break;
        }
    }
}

void Analysis::run() {
    roots.insert(p.entry); roots.insert(p.roots.begin(), p.roots.end()); trace({ roots.begin(), roots.end() }); std::set<s64> done;
    for (;;) {
        std::set<s64> fresh; // address constants: keep those that are code
        for (s64 c : seen_const) if (done.insert(c).second && (get(c) || plausible(c))) { taken.insert(c); fresh.insert(c); }
        for (s64 a = p.base, e = (s64)p.base + (s64)p.image.size() - 3; a < e; a += 4) { // words in data that look like code pointers
            if (get(a) || in_table(a)) continue; const s64 w = p.word(a); if (w & 3 || !p.in_text(w) || done.count(w)) continue;
            if (get(w)) { if ((leaders.count(w) && call_targets.count(w)) || taken.count(w) || roots.count(w) || !starts_function(w)) continue; } // plain small integers are far more common than pointers in raw modules
            else if (!plausible(w) || !starts_function(w)) continue;
            done.insert(w); taken.insert(w); fresh.insert(w);
        }
        if (!fresh.empty()) { trace({ fresh.begin(), fresh.end() }); continue; }
        const s64 g = sweep(); if (g < 0) break; roots.insert(g); trace({ g }); // gaps: code only reachable through pointers we cannot see
    }
    if (flag.chosen && p.kind == ELF && !p.pic) chosen();
    std::erase_if(leaders, [&](s64 a) { return !get(a); });
}

// Jumps to an address chosen without a branch. The hand-written loops of the sound programs (MultiStream's filters, resamplers and mixers) end like this:
//     ila $13, LOOP  ..  LOOP: ..  ceqi $34, $2, 0  ..  selb $18, $13, $0, $34;  bi $18
// which goes round again or returns, or picks one of several loops. Not understood, every round left the function, looked the address up and came in again, with all registers through the context, and no
// register could stay in a host variable over any call of the whole program (spu_flow.cpp). What a register may hold here is followed backwards on every way: constants and the return address, joined by
// selb. Constants alone become a jump table (whose emitted form stops at any other address), one constant and the return address a loop.
void Analysis::chosen() {
    constexpr s64 LINK = -1; std::set<std::pair<int, int>> used;         // (address of an ila, its register) that such a jump was made of
    for (;;) {
        std::map<int, std::vector<int>> pred; for (const Insn& i : insn) for (int x : next((int)i.pc, i)) pred[x].push_back((int)i.pc);
        std::set<std::pair<int, int>> seen, path;
        const std::function<bool(int, int, std::set<s64>&)> values = [&](int r, int a, std::set<s64>& out) -> bool { // what $r may hold right before a; false: something else
            if (!seen.insert({ r, a }).second) return true; const auto q = pred.find(a);
            if (roots.count(a) || call_targets.count(a) || q == pred.end()) { if (r) return false; out.insert(LINK); return true; } // (what jumps to a function that is also called brings its own caller's address)
            for (int x : q->second) {
                const Insn& i = *get(x);
                if (def(i) == r) {
                    if (i.n == I_ila) { out.insert(i.imm); path.insert({ x, r }); }
                    else if (i.n == I_selb) { if (!values(i.ra, x, out) || !values(i.rb, x, out)) return false; }
                    else if ((i.n == I_ai || i.n == I_ori) && !i.imm) { if (!values(i.ra, x, out)) return false; }
                    else return false;
                } else if (CALLS[i.n] && r < 80) return false; else if (!values(r, x, out)) return false;
            }
            return true;
        };
        std::vector<s64> fresh;
        for (int a : std::vector<int>(unresolved)) {
            seen.clear(); path.clear(); std::set<s64> v; if (!values(get(a)->ra, a, v) || v.empty() || get(a)->word & 0xc0000) continue;
            const bool link = v.erase(LINK); if (v.empty() || std::any_of(v.begin(), v.end(), [&](s64 x) { return x & 3 || !p.in_text(x) || (!get(x) && !plausible(x)); })) continue;
            if (!link) jumps[a] = { v.begin(), v.end() }; else if (v.size() == 1) loops[a] = (int)*v.begin(); else continue;
            std::erase(unresolved, a); fresh.insert(fresh.end(), v.begin(), v.end()); used.insert(path.begin(), path.end());
        }
        if (fresh.empty()) break; trace(fresh);
    }
    // Their addresses are not known anywhere else: nobody enters there from outside. (A constant that something else reads too, or that lies in data, stays an entry.)
    std::set<s64> data; for (s64 a = p.base, e = (s64)p.base + (s64)p.image.size() - 3; a < e; a += 4) if (!get(a) && !in_table(a)) data.insert(p.word(a));
    std::map<int, std::set<int>> mine; for (auto& u : used) mine[get(u.first)->imm].insert(u.first);
    for (auto& [k, at_] : mine) {
        if (data.count(k) || roots.count(k) || call_targets.count(k) || std::any_of(insn.begin(), insn.end(), [&, k = k, &at_ = at_](const Insn& i) { return i.n == I_ila && i.imm == k && !at_.count((int)i.pc); })) continue;
        if (std::all_of(at_.begin(), at_.end(), [&](int q) { return only_chosen(q); })) taken.erase(k);
    }
}

// Addresses the code may go on at after the instruction at a (after a call: behind it)
std::vector<int> Analysis::next(int a, const Insn& i) const {
    const int t = target(i); if (CALLS[i.n]) return { a + 4 }; if (i.n == I_br || i.n == I_bra) return { t }; if (i.n == I_iret) return {}; const auto c = const_br.find(a);
    if (i.n == I_bi) { if (c != const_br.end()) return { c->second }; if (auto j = jumps.find(a); j != jumps.end()) return j->second; if (auto l = loops.find(a); l != loops.end()) return { l->second }; return {}; }
    if (t >= 0) return { a + 4, t }; if (IND_COND[i.n] && c != const_br.end()) return { a + 4, c->second }; return { a + 4 };
}

// Is what the ila at q sets read by nothing but selb and bi?
bool Analysis::only_chosen(int q) const {
    std::vector<std::pair<int, int>> work{ { q + 4, get(q)->rt } }; std::set<std::pair<int, int>> seen;
    while (!work.empty()) {
        const auto [a, r] = work.back(); work.pop_back(); const Insn* i = get(a); if (!i || !seen.insert({ a, r }).second) continue;
        if (has(uses(*i).mask(), r)) { if (i->n == I_selb && r != i->rc) work.push_back({ a + 4, i->rt }); else if (i->n != I_bi) return false; }
        if (CALLS[i->n]) return false; if (def(*i) != r) for (int x : next(a, *i)) work.push_back({ x, r });
    }
    return true;
}

// The word before is the end of something: padding, an unconditional transfer or non-code
bool Analysis::starts_function(s64 a) const {
    for (a -= 4; p.in_text(a); a -= 4) { Insn i; if (const Insn* q = get(a)) i = *q; else if (!code_at(a, i)) return true; if (in_table(a)) return true; if (PAD[i.n] || !i.word) continue; return END[i.n]; }
    return true;
}

s64 Analysis::sweep() const { // one at a time: tracing it usually explains what follows
    for (auto& t : p.text) for (s64 a = t.first; a < t.second; a += 4) { Insn i; if (get(a) || in_table(a) || !code_at(a, i) || PAD[i.n] || !i.word) continue; if (plausible(a) && (p.kind == ELF || looks_like_entry(a))) return a; }
    return -1;
}

// Raw images mix tables into the text range. Code starts on an even word or right after other code or a jump table, and no word shortly before it is undecodable.
bool Analysis::looks_like_entry(s64 a) const {
    if (run_len(a) < 3) return false;
    for (s64 b = a - 4; p.in_text(b) && !get(b) && !in_table(b) && a - b <= 32; b -= 4) { Insn i; if (!code_at(b, i)) return false; }
    return !(a & 4) || get(a - 4) || in_table(a - 4);
}
int Analysis::run_len(s64 a) const { int n = 0; for (Insn i; p.in_text(a) && !get(a) && code_at(a, i); a += 4) { n++; if (END[i.n]) break; } return n; }
}
