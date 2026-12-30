// Which registers really have to pass through the context (c.r) around calls (docs/SPU.md, "Registers"), and how much of them ("Scalars").
//
// A translated function keeps registers in host variables. Without knowledge of the other functions all that have changed are stored before a call and all that are needed are read back after it. RegFlow looks
// at whole programs and finds, for every procedure that is called directly and returns normally:
//   USE   registers it may read before it writes them (its own prologue reads the ones it saves),
//   MOD   registers that may hold something else after it,
//   KILL  registers it writes on every way to its return,
// and for every block the registers whose values may still be read by anything (live). Jumps to computed addresses and functions that do not return normally count as "all registers". Indirect calls, calls
// out of the program and callers outside of it are taken to follow the SPU's calling convention.
//
// A function that stores $80..$127 in its frame only to load them back before it returns does not use them: what it stores may be anything, and the caller keeps them in host variables across the call.
//
// Normal return: "bi" to the value the link register ($0) had at entry. That, and that $1 and $80..$127 come back unchanged, is proven by following the values through registers and the stack frame. Taken
// from the calling convention: stores through other pointers do not hit the places where a frame keeps saved registers; unknown callees preserve $1 and $80..$127, get their arguments in $2..$31 and return
// values in $3..$31. A build with --poison puts garbage into every register that is taken for dead, and checks the saved ones, while the game runs.
#include "spu.h"

namespace spu {
const Val* State::mem(Slot s) const { auto i = std::lower_bound(m.begin(), m.end(), s, [](auto& x, Slot k) { return x.first < k; }); return i != m.end() && i->first == s ? &i->second : nullptr; }
void State::put(Slot s, const Val& v) { auto i = std::lower_bound(m.begin(), m.end(), s, [](auto& x, Slot k) { return x.first < k; }); if (i != m.end() && i->first == s) i->second = v; else m.insert(i, { s, v }); }
void State::pop(Slot s) { auto i = std::lower_bound(m.begin(), m.end(), s, [](auto& x, Slot k) { return x.first < k; }); if (i != m.end() && i->first == s) m.erase(i); }
static s32 plus(s32 a, s32 b) { return (s32)((u32)a + (u32)b); }
static Val plus(Val a, Val b) {
    if (a.k && b.k) {
        if (a.k == 'c' && b.k == 'c') return { 'c', plus(a.a, b.a) }; if ((a.k == 'c' && b.k == 's') || (a.k == 's' && b.k == 'c')) return { 's', plus(a.a, b.a) };
        if (b.k == 'u') std::swap(a, b); if (a.k == 'u' && b.k == 'c') return { 'u', plus(a.a, b.a), a.b };
    }
    return {};
}
static bool slot_of(const Val& a, Slot& s) { if (a.k == 's') s = { -1, a.a & ~15 }; else if (a.k == 'u') s = { a.b, a.a & ~15 }; else return false; return true; }

// One instruction on abstract values: ('e', r) what r held at entry, ('s', k) stack pointer at entry + k, ('c', v) the constant v in all words, ('m') a mask that leaves the first word alone, ('u', k, pc) k
// more than what the instruction at pc gave, ('k', n) one of a set of values. 'u' is for the functions that run another one on a stack of its own: it is made only where fresh is set, in code that runs once
// per call of the procedure.
void RegFlow::follow(const Insn& i, State& st, bool fresh) {
    auto& R = st.r; const Val a = R[i.ra], b = R[i.rb]; Val v; Slot s;
    switch (i.n) {
    case I_stqd: case I_stqx: if (slot_of(plus(a, i.n == I_stqd ? Val{ 'c', i.imm * 16 } : b), s)) { if (R[i.rt].k) st.put(s, R[i.rt]); else st.pop(s); } return;
    case I_lqd: case I_lqx: if (slot_of(plus(a, i.n == I_lqd ? Val{ 'c', i.imm * 16 } : b), s)) if (const Val* m = st.mem(s)) v = *m; break;
    case I_il: v = { 'c', imm16(i) }; break;
    case I_ila: v = { 'c', i.imm }; break;
    case I_ilhu: v = { 'c', (s32)((u32)i.imm << 16) }; break;
    case I_iohl: if (R[i.rt].k == 'c') v = { 'c', R[i.rt].a | i.imm }; break;
    case I_ai: v = plus(a, { 'c', i.imm }); break;
    case I_a: v = plus(a, b); break;
    case I_sf: if (a.k == 'c') v = plus(b, { 'c', (s32)(0u - (u32)a.a) }); break; // rb - ra
    case I_ori: case I_shlqbyi: case I_rotqbyi: if (!i.imm) v = a; break;
    case I_fsmbi: if (!(i.imm & 0xf000)) v = { 'm' }; break;
    case I_selb:
        if (R[i.rc].k == 'm' && (a.k == 's' || a.k == 'u')) { v = a; break; } // another size of the stack, the same address
        if (auto one = [](char k) { return k == 'c' || k == 'e' || k == 'k'; }; one(a.k) && one(b.k)) { // one of two addresses, for a jump (Analysis::chosen)
            std::vector<Val> l; for (const Val& x : { a, b }) if (x.k == 'k') l.insert(l.end(), sets[x.a].begin(), sets[x.a].end()); else l.push_back(x); std::sort(l.begin(), l.end()); l.erase(std::unique(l.begin(), l.end()), l.end());
            const auto [at, added] = set_ids.insert({ l, (int)sets.size() }); if (added) sets.push_back(l); v = { 'k', at->second };
        }
        break;
    default: break;
    }
    if (!v.k && fresh && (i.n == I_a || i.n == I_shufb || i.n == I_selb || i.n == I_and || i.n == I_andi || i.n == I_andc)) v = { 'u', 0, (s32)i.pc };
    if (const int d = def(i); d >= 0) R[d] = v;
}

RegFlow::RegFlow(Gen& gen) : g(gen), compiled(gen.p.kind == ELF) {
    const auto& B = g.B; const Analysis& an = g.an; const int n = (int)B.size(); for (auto* v : { &use, &df, &saved, &keeps, &MOD, &USE, &KILL, &live, &at_return, &after }) v->assign(n, 0);
    callee.assign(n, -2); link.assign(n, 0); preds.assign(n, 0); outside.assign(n, 0); noreturn = refused = is_proc = normal = outside; body.resize(n); inside.resize(n);
    std::vector<char> called(n), entry(n), constant(n); auto each = [&](auto& set, auto fn) { for (s64 a : set) if (const int b = g.block(a); b >= 0) fn(b); }; // entry: roots and extra entries; constant: addresses found as constants
    for (int b = 0; b < n; b++) {
        for (const Insn& i : g.insns(b)) { use[b] |= uses(i).mask() & ~df[b]; df[b] |= defs(i); }
        if (B[b].kind == CALL) { const Insn& i = B[b].ins.back(); const int t = i.n == I_brsl || i.n == I_brasl || g.manual.count(i.pc) ? g.block(target(i)) : -1; callee[b] = g.special.count(i.pc) ? -1 : t; }
    }
    each(an.roots, [&](int b) { outside[b] = entry[b] = 1; }); each(g.extra, [&](int b) { outside[b] = entry[b] = 1; }); each(an.taken, [&](int b) { outside[b] = constant[b] = 1; });
    auto interrupts = [&](const Block& b) { return (b.kind == CBI || b.kind == ICOND) && b.ins.back().word & 0xc0000; }; // where interrupts are switched
    for (auto& b : B) if (interrupts(b)) for (int x : b.sx) if (x >= 0) outside[x] = 1; // a call's target that is also reached by a jump stays a procedure; its address may be known elsewhere
    for (int b = 0, first; b < n; b++) if (const int t = callee[b]; t >= 0) { const int l = g.manual.count(B[b].ins.back().pc) ? 0 : B[b].ins.back().rt; first = !called[t]; called[t] = 1; link[t] = first || link[t] == l ? l : -1; } // the register with the return address ($0 but for hand-written code); -1: not always the same
    for (auto& b : B) { for (int x : b.sx) if (x >= 0) preds[x]++; if (b.cx >= 0) preds[b.cx]++; }
    // A call right before the first instruction of another function does not return (exit, assertions): that function is not part of this one.
    for (int b = 0; b < n; b++) noreturn[b] = (B[b].kind == CALL || B[b].kind == STOP) && B[b].cx >= 0 && called[B[b].cx];
    // Constants that happen to be addresses of code (register numbers, sizes) were taken for pointers. Where code entered there would return with the stack pointer somewhere else than at its entry, it is the
    // middle of a function. Only for programs in which every computed jump is understood.
    if (an.unresolved.empty()) {
        auto refuse = [&](int a) { refused[a] = 1; outside[a] = 0; };
        for (int a = 0; a < n; a++) if (constant[a] && outside[a] && !entry[a]) { walk(a); bool any = false, zero = false; for (int sp : sp_at_exit) if (sp != INT_MIN) { any = true; zero |= !sp; } if (any && !zero) refuse(a); }
        // The same for a constant that points into the body of a function that is called, when code entered there would not return to where $0 pointed at its entry (it reads the return address from a frame it
        // has not made): 0x8FE8 in Killzone 3's PB.Geometry is a number that happens to lie in the largest function's start, and as a procedure of its own it kept the saves of $89..$111 there from being seen.
        std::vector<char> within(n), root(n); each(an.roots, [&](int b) { root[b] = 1; }); for (int p = 0; p < n; p++) if (called[p] || root[p]) for (int b : reach(p)) if (b != p) within[b] = 1;
        for (int a = 0; a < n; a++) if (constant[a] && outside[a] && within[a] && !entry[a] && !called[a] && !walk(a).first) refuse(a);
        // And a constant that points into the middle of a function where the code reads $13..$79 before it writes them: no caller that knows the callee only by its address can have put anything there. (0x8100,
        // 0x10000 and such numbers in the middle of loops; the loop then was a procedure of its own that needs all of the registers.)
        if (flag.resume) for (int a = 0; a < n; a++) if (constant[a] && outside[a] && within[a] && !entry[a] && !called[a] && expects(a) & NOTARGS) refuse(a);
    }
    // Where interrupts are switched at a known place, the code goes on there, and after an interrupt the runtime enters it there: still the same call of the same function, whose callers wait for it as before.
    // As a procedure of its own (with unknown callers, giving back registers it did not save) such a place spoiled what is known about every function that has one.
    if (flag.resume) {
        std::vector<char> resumed(n), part(n); for (auto& b : B) if (interrupts(b)) for (int x : b.sx) if (x >= 0 && !called[x] && !entry[x]) resumed[x] = 1;
        for (int p = 0; p < n; p++) if ((called[p] || outside[p]) && !resumed[p]) for (int b : reach(p)) if (b != p) part[b] = 1; for (int b = 0; b < n; b++) if (resumed[b] && part[b]) outside[b] = 0;
    }
    for (int p = 0; p < n; p++) if (called[p] || outside[p]) { procs.push_back(p); is_proc[p] = 1; body[p] = reach(p); for (int b : body[p]) inside[b].push_back(p); }
    prove(); summaries(); liveness();
}

// Registers that code entered at p reads before it writes them, up to the first call on every way
M RegFlow::expects(int p) const {
    std::vector<int> blocks, work{ p }; std::vector<char> seen(g.B.size()); while (!work.empty()) { const int b = work.back(); work.pop_back(); if (b < 0 || seen[b]) continue; seen[b] = 1; blocks.push_back(b); work.insert(work.end(), g.B[b].sx.begin(), g.B[b].sx.end()); }
    std::sort(blocks.rbegin(), blocks.rend()); std::vector<M> l(g.B.size()); for (bool again = true; again;) { again = false; for (int b : blocks) { M o = 0; for (int x : g.B[b].sx) if (x >= 0) o |= l[x]; const M n = use[b] | (o & ~df[b]); if (n != l[b]) { l[b] = n; again = true; } } } return l[p];
}
std::vector<int> RegFlow::reach(int p) const { // in ascending order
    std::vector<int> out, work{ p }; std::vector<char> seen(g.B.size()); while (!work.empty()) { const int b = work.back(); work.pop_back(); if (b < 0 || seen[b]) continue; seen[b] = 1; out.push_back(b); const Block& x = g.B[b]; work.insert(work.end(), x.sx.begin(), x.sx.end()); if (x.cont >= 0 && !noreturn[b]) work.push_back(x.cx); }
    std::sort(out.begin(), out.end()); return out;
}

// ---- normal returns and registers that come back
void RegFlow::prove() {
    std::set<int> todo(procs.begin(), procs.end()); std::vector<std::set<int>> callers(g.B.size()); for (int p : procs) { keeps[p] = SAVED; normal[p] = 1; } started = !procs.empty(); restored.clear(); // assumed, then corrected until nothing changes
    for (size_t b = 0; b < g.B.size(); b++) if (callee[b] >= 0) callers[callee[b]].insert(inside[b].begin(), inside[b].end());
    while (!todo.empty()) { const int p = *todo.begin(); todo.erase(todo.begin()); const auto [ok, k] = walk(p); if (ok != (bool)normal[p] || k != keeps[p]) { normal[p] = ok; keeps[p] = k; todo.insert(callers[p].begin(), callers[p].end()); } }
    // Stores that only save a register for its caller: in every procedure they are part of, the register still holds its value from the entry, comes back, and is not loaded into another one.
    std::vector<M> leaks(g.B.size()); std::map<std::pair<int, int>, std::pair<int, bool>> last; // a block may be walked several times: the last state is the final one
    for (int p : procs) walk(p, [&](const Insn& i, int, const State& s) {
        if ((i.n == I_stqd || i.n == I_stqx) && i.rt >= 80) last[{ p, (int)i.pc }] = { i.rt, s.r[i.rt] == Val{ 'e', i.rt } };
        else if (i.n == I_lqd || i.n == I_lqx) { Slot at; if (slot_of(plus(s.r[i.ra], i.n == I_lqd ? Val{ 'c', i.imm * 16 } : s.r[i.rb]), at)) if (const Val* v = s.mem(at); v && v->k == 'e' && v->a != i.rt) leaks[p] |= bit(v->a); }
    });
    for (auto& [k, v] : last) { const auto [p, pc] = k; const bool good = v.second && normal[p] && has(keeps[p], v.first) && !has(leaks[p], v.first); auto [s, added] = saves.insert({ pc, good }); if (!added) s->second = s->second && good; }
    for (size_t b = 0; b < g.B.size(); b++) { M u = 0, d = 0, v = 0; for (const Insn& i : g.insns((int)b)) { const M only = saves_at((int)i.pc) ? bit(i.rt) : 0; u |= uses(i).mask() & ~d & ~only; v |= only & ~d; d |= defs(i); } use[b] = u; saved[b] = v & ~u; } // saved: registers the block only saves
}

std::pair<bool, M> RegFlow::walk(int p, const Note& note) {
    const auto& B = g.B; std::unordered_map<int, State> IN; State start; for (int r = 0; r < 128; r++) start.r[r] = { 'e', r }; start.r[1] = { 's', 0 }; IN[p] = start; std::vector<int> work{ p }; bool ok = true; std::map<int, std::pair<bool, State>> EXIT;
    while (!work.empty()) {
        const int b = work.back(); work.pop_back(); State s = IN[b]; const Block& x = B[b]; const bool once = b == p && !preds[p]; for (const Insn& i : g.insns(b)) { if (note) note(i, b, s); follow(i, s, once); }
        std::vector<int> succ = x.sx;
        if (x.kind == BI || x.kind == ICOND) {
            const Insn& i = x.ins.back(); Val v = s.r[i.ra]; const Val back{ 'e', link[p] };
            if (x.kind == ICOND && i.n == I_bi && v.k == 'k') { const auto& l = sets[v.a]; const Val loop{ 'c', x.s[0] }; if (std::find(l.begin(), l.end(), back) != l.end() && std::all_of(l.begin(), l.end(), [&](const Val& y) { return y == back || y == loop; })) v = back; } // the loop again, or a return
            if (x.kind == BI || x.s.size() < 2) EXIT[b] = { i.n != I_iret && v == back, s };
        } else if (x.kind == BAD) EXIT[b] = { false, s };
        if ((x.kind == CALL || x.kind == STOP) && !noreturn[b]) {
            succ.push_back(x.cx); const int t = callee[b]; const M keep = t >= 0 && started && normal[t] ? keeps[t] : t < 0 || compiled || !started ? SAVED : 0;
            for (int r = 0; r < 128; r++) if (!has(keep, r)) s.r[r] = {}; const Val sp = s.r[1]; Slot at; if (slot_of(sp, at)) { at.second += 16; s.pop(at); } else s.m.clear(); // where a callee keeps $0
        }
        for (int y : succ) {
            if (y < 0) { ok = false; continue; } auto [at, added] = IN.insert({ y, s }); if (added) { work.push_back(y); continue; }
            State& o = at->second; bool less = false; for (int r = 0; r < 128; r++) if (o.r[r].k && !(o.r[r] == s.r[r])) { o.r[r] = {}; less = true; } less |= std::erase_if(o.m, [&](auto& e) { const Val* v = s.mem(e.first); return !v || !(*v == e.second); }) > 0; if (less) work.push_back(y);
        }
    }
    M k = SAVED; sp_at_exit.clear(); for (auto& [b, e] : EXIT) { const auto& R = e.second.r; sp_at_exit.push_back(R[1].k == 's' ? R[1].a : INT_MIN); M same = 0; for (int r = 0; r < 128; r++) if (R[r] == (r == 1 ? Val{ 's', 0 } : Val{ 'e', r })) same |= bit(r); ok &= e.first; k &= same; restored[{ p, b }] = same; }
    return { ok, ok ? k : 0 };
}

// ---- what a call to a procedure reads, changes and certainly overwrites
void RegFlow::summaries() {
    const auto& B = g.B; std::vector<M> own(B.size()); for (int p : procs) { KILL[p] = ALL; if (!normal[p]) { MOD[p] = USE[p] = ALL; KILL[p] = 0; } }
    for (int p : procs) if (normal[p]) for (int b : body[p]) { own[p] |= df[b]; if (B[b].kind == STOP || callee[b] == -1) own[p] |= CLOBBERED; else if (callee[b] >= 0 && known(b) < 0) own[p] = ALL; }
    for (bool again = true; again;) { again = false; for (int p : procs) if (normal[p]) { M m = own[p]; for (int b : body[p]) if (const int t = known(b); t >= 0) m |= MOD[t]; m &= ~keeps[p]; if (m != MOD[p]) { MOD[p] = m; again = true; } } } // (a callee that is not understood keeps what walk assumed)
    for (bool again = true; again;) { // certainly overwritten: forwards, what all ways have in common
        again = false;
        for (int p : procs) if (normal[p]) {
            std::unordered_map<int, M> IN{ { p, 0 } }; std::vector<int> work{ p }; M kill = ALL;
            while (!work.empty()) {
                const int b = work.back(); work.pop_back(); M o = IN[b] | df[b]; if (returns(b)) kill &= o; if (const int t = known(b); t >= 0) o |= KILL[t]; std::vector<int> l = B[b].sx; if (B[b].cont >= 0 && !noreturn[b]) l.push_back(B[b].cx);
                for (int x : l) if (x >= 0) { auto [at, added] = IN.insert({ x, o }); if (added) { work.push_back(x); continue; } const M n = at->second & o; if (n != at->second) { at->second = n; work.push_back(x); } }
            }
            kill &= ~keeps[p]; if (kill != KILL[p]) { KILL[p] = kill; again = true; }
        }
    }
    for (bool again = true; again;) { again = false; for (int p : procs) if (normal[p]) { const M u = backwards(body[p], [](int) { return (M)0; }, nullptr)[p]; if (u != USE[p]) { USE[p] = u; again = true; } } }
}

std::vector<M> RegFlow::backwards(const std::vector<int>& blocks, const std::function<M(int)>& at_ret, const std::vector<M>* passed) {
    const auto& B = g.B; std::vector<M> l(B.size(), ALL); std::vector<std::vector<int>> pred(B.size()); for (int b : blocks) l[b] = 0; for (int b : blocks) { for (int x : B[b].sx) if (x >= 0) pred[x].push_back(b); if (B[b].cx >= 0) pred[B[b].cx].push_back(b); }
    std::vector<int> work = blocks; auto of = [&](int x) { return x < 0 ? ALL : l[x]; };
    while (!work.empty()) {
        const int b = work.back(); work.pop_back(); const Block& x = B[b]; M o = 0; for (int y : x.sx) o |= of(y); const M behind = noreturn[b] ? 0 : of(x.cx);
        if (x.kind == BAD) o = ALL; else if (returns(b)) o |= at_ret(b); else if (x.kind == STOP) o |= ARGS | behind; else if (x.kind == CALL) { const int t = known(b); o |= t >= 0 ? USE[t] | (behind & ~KILL[t]) : callee[b] == -1 ? ARGS | behind : ALL; }
        const M n = use[b] | (passed ? (*passed)[b] : 0) | (o & ~df[b]); if (n != l[b]) { l[b] = n; work.insert(work.end(), pred[b].begin(), pred[b].end()); }
    }
    return l;
}

// ---- registers whose values may still be read, in the whole program
void RegFlow::liveness() {
    const auto& B = g.B; std::vector<int> every(B.size()); for (size_t b = 0; b < B.size(); b++) every[b] = (int)b; for (int p : procs) after[p] = !normal[p] ? ALL : outside[p] ? RESULT : 0;
    for (;;) {
        for (int b : every) if (returns(b)) { M o = inside[b].empty() ? ALL : 0; for (int p : inside[b]) o |= after[p]; at_return[b] = o; }
        // A register that is saved and restored passes through: where its value is read after the return, it has to be right where it is saved. (Callers see to that themselves, but not code that jumps here.)
        std::vector<M> passes(B.size()), through(B.size()); for (int p : procs) for (int b : body[p]) if (returns(b)) passes[p] |= at_return[b]; for (int b : every) if (saved[b]) { M o = 0; for (int p : inside[b]) o |= passes[p]; through[b] = saved[b] & o; }
        live = backwards(every, [&](int b) { return at_return[b]; }, &through); bool again = false;
        for (int b : every) if (const int t = callee[b]; t >= 0 && !noreturn[b]) { const M n = after[t] | (B[b].cx < 0 ? ALL : live[B[b].cx]); if (n != after[t]) { after[t] = n; again = true; } } if (!again) return;
    }
}

// Registers that hold their values from the entry of the procedure at a returning block, whichever procedure it is
M RegFlow::returned(int b) const { if (inside[b].empty()) return 0; M o = ALL; for (int p : inside[b]) { const auto i = restored.find({ p, b }); o &= normal[p] && i != restored.end() ? i->second : 0; } return o; }
// Registers that a procedure or one it calls writes, saved ones included
M RegFlow::touched(int p) const { std::vector<char> seen(g.B.size()); std::vector<int> work{ p }; M o = 0; seen[p] = 1; while (!work.empty()) { const int q = work.back(); work.pop_back(); for (int b : body[q]) { o |= df[b]; if (const int t = callee[b]; t >= 0 && !seen[t]) { seen[t] = 1; work.push_back(t); } } } return o; }

// ---- How much of a register is needed: all of it, only its first word, or nothing. RegFlow finds the registers whose values may still be read. Here the same question is asked twice: l, the registers of which
// at least the first word may still be read, and v, those of which more may be read. An instruction asks for its operands only as far as its result is needed: the sum of two addresses for a load needs two
// first words. The answers go through whole programs, over calls and returns, so that a number which passes three functions is stored in the context as a number, and the 16-byte form of it is never computed.
//
// Everything taken for granted above holds here too, and more of the calling convention where a call goes through a pointer. Such a call can end in this program: then what the callee reads, and what its caller
// reads afterwards, is known, for all procedures whose address is taken and all such calls together. Or it leaves the program, to the job manager: it gets its arguments in $3..$12 at most and gives its result
// in $3..$10 at most (its own functions that jobs call read $3..$5), and a register of $2..$79 that is not a result holds nothing of the caller's afterwards.
constexpr M PARGS = below(13), PRESULT = (below(11) & ~M(4)) | SAVED; // what an unknown callee and an unknown caller read
static constexpr OpSet WORD_A("cbd chd cwd cdd cbx chx cwx cdx lqd lqx stqd stqx"), TURNS("rotqby rotqbybi rotqmby rotqmbybi shlqby shlqbybi rotqbi rotqmbi shlqbi"), WORD_B = TURNS | OpSet("cbx chx cwx cdx lqx stqx"), // operands of which the 16-byte form reads the first word only
    SIDE = STORES | COND_BR | IND_COND | OpSet("bi iret wrch mtspr heq heqi hgt hgti hlgt hlgti fscrwr bisl bisled");

Pair tokens(const std::string& s, size_t from) { Pair p; char k; int r; size_t e; for (size_t i = from; i < s.size(); i++) if (token(s, i, k, r, e)) { (k == 's' ? p.l : p.v) |= bit(r); i = e - 1; } p.l |= p.v; return p; }

Demand::Demand(Gen& gen) : g(gen), F(*gen.flow) { eff.resize(g.B.size()); for (size_t b = 0; b < g.B.size(); b++) { const auto& l = g.insns((int)b); eff[b].reserve(l.size()); for (const Insn& i : l) eff[b].push_back(effect(i, g.plans[b])); } solve(); }

Demand::Effect Demand::effect(const Insn& i, const Plan& plan) {
    const int pc = (int)i.pc; const M w = (WORD_A[i.n] ? bit(i.ra) : 0) | (WORD_B[i.n] ? bit(i.rb) : 0), u = uses(i).mask(); Pair al; if (auto x = plan.before.find(pc); x != plan.before.end()) for (auto& s : x->second) al |= tokens(s, s.find(" = ") + 3);
    if (STORES[i.n]) { if (auto x = plan.store.find(pc); x != plan.store.end()) al |= tokens(x->second); else al |= Pair{ u, bit(i.rt) }; return { -1, al, {}, {}, pc }; }
    if (SIDE[i.n]) { al |= Pair{ u, i.n == I_fscrwr ? bit(i.ra) : i.n == I_mtspr ? bit(i.rt) : 0 }; return { def(i), al, {}, {}, pc }; } const int d = def(i); if (d < 0) return { -1, al, {}, {}, pc };
    M rest = 0; if (!WORD_A[i.n]) rest |= bit(i.ra); if (!WORD_B[i.n]) rest |= bit(i.rb); rest |= bit(i.rc); Pair full{ u, (u & ~w) | (w & rest & u) }; if (TURNS[i.n]) full = { u, bit(i.ra) }; else if (KIND[i.n] || LOADS[i.n]) full = { u, 0 };
    const Plan* was = g.sc; g.sc = &plan; const std::string x = g.companion(i); g.sc = was; return { d, al, full, x.empty() ? full : tokens(x), pc };
}

Pair Demand::back(int b, Pair x) const {
    const auto& l = eff[b]; for (size_t k = l.size(); k--;) { const Effect& e = l[k]; if (e.r >= 0) { const M r = bit(e.r); const Pair a = x.v & r ? e.full : x.l & r ? e.word : Pair{}; x.l &= ~r; x.v &= ~r; x |= a; } x |= e.always; } return { x.l | x.v, x.v };
}

void Demand::flow(const std::vector<int>& blocks, const std::function<Pair(int)>& at_return, const std::vector<Pair>& USE, const std::vector<M>* passed, std::vector<Pair>& live) {
    const auto& B = g.B; const Pair A{ ALL, ALL }; if (live.empty()) { live.assign(B.size(), A); for (int b : blocks) live[b] = {}; } std::vector<std::vector<int>> pred(B.size()); for (int b : blocks) { for (int x : B[b].sx) if (x >= 0) pred[x].push_back(b); if (B[b].cx >= 0) pred[B[b].cx].push_back(b); }
    std::vector<int> work = blocks; std::vector<char> queued(B.size()); for (int b : blocks) queued[b] = 1; auto of = [&](int x) { return x < 0 ? A : live[x]; };
    while (!work.empty()) {
        const int b = work.back(); work.pop_back(); queued[b] = 0; const Block& x = B[b]; Pair o; for (int y : x.sx) o |= of(y);
        if (x.kind == BAD) o = A; else if (F.returns(b)) o |= at_return(b);
        else if (x.kind == STOP || x.kind == CALL) {
            const Pair a = F.noreturn[b] ? Pair{} : of(x.cx); const int t = F.known(b);
            if (x.kind == STOP) o |= Pair{ PARGS | a.l, PARGS | a.v }; // (in a job it ends the game with a report; a task's exit code and message are in $3)
            else if (t < 0) o = F.callee[b] == -1 ? Pair{ pointer[0] | (a.l & SAVED), pointer[1] | (a.v & SAVED) } : A; else { const M k = ~F.KILL[t]; o |= Pair{ USE[t].l | (a.l & k), USE[t].v | (a.v & k) }; }
        }
        Pair n = back(b, { o.l | o.v, o.v }); if (passed) n |= Pair{ (*passed)[b], (*passed)[b] }; if (!(n == live[b])) { live[b] = n; for (int q : pred[b]) if (!queued[q]) { queued[q] = 1; work.push_back(q); } }
    }
}

// USE: what a procedure needs of its caller; live: what may still be read, in the whole program; after: what callers need after a procedure. All of them only grow.
void Demand::solve() {
    const auto& B = g.B; const size_t n = B.size(); const Pair A{ ALL, ALL }; save(true); std::vector<Pair> after(n), USE(n), live, at(n); std::vector<std::set<int>> callers(n); std::vector<std::vector<Pair>> lives(n); std::set<int> todo; std::vector<int> every(n), outside, pointed; for (size_t b = 0; b < n; b++) every[b] = (int)b;
    for (int p : F.procs) { after[p] = !F.normal[p] ? A : F.outside[p] ? Pair{ PRESULT, PRESULT } : Pair{}; if (!F.normal[p]) USE[p] = A; else { todo.insert(p); if (F.outside[p]) outside.push_back(p); } } pointer[0] = pointer[1] = PARGS; // pointer: what a call through a pointer reads
    for (int b : every) { if (F.callee[b] == -1 && !F.noreturn[b]) pointed.push_back(b); if (F.callee[b] >= 0) for (int p : F.inside[b]) if (F.normal[p]) callers[F.callee[b]].insert(p); }
    auto of = [&](int x) { return x < 0 ? A : live[x]; };
    for (;;) {
        while (!todo.empty()) {
            const int p = *todo.begin(); todo.erase(todo.begin()); const M m = F.MOD[p]; const Pair o{ after[p].l & m, after[p].v & m }; flow(F.body[p], [&](int) { return o; }, USE, nullptr, lives[p]); const Pair u = lives[p][p]; if (u == USE[p]) continue;
            USE[p] = u; todo.insert(callers[p].begin(), callers[p].end()); if (F.outside[p] && (u.l & ~pointer[0] || u.v & ~pointer[1])) { pointer[0] |= u.l; pointer[1] |= u.v; for (int b : pointed) for (int q : F.inside[b]) if (F.normal[q]) todo.insert(q); }
        }
        for (int b : every) if (F.returns(b)) { at[b] = F.inside[b].empty() ? A : Pair{}; for (int p : F.inside[b]) at[b] |= after[p]; }
        std::vector<M> passes(n), through(n); for (int p : F.procs) for (int b : F.body[p]) if (F.returns(b)) passes[p] |= at[b].l; for (int b : every) if (F.saved[b]) { M o = 0; for (int p : F.inside[b]) o |= passes[p]; through[b] = F.saved[b] & o; }
        flow(every, [&](int b) { return at[b]; }, USE, &through, live); bool again = false;
        auto grow = [&](int p, Pair x) { x |= after[p]; if (x == after[p]) return; if (F.normal[p] && ((x.l & ~after[p].l) | (x.v & ~after[p].v)) & F.MOD[p]) todo.insert(p); after[p] = x; again = true; };
        for (int b : every) if (F.callee[b] >= 0 && !F.noreturn[b]) grow(F.callee[b], of(B[b].cx)); Pair o; for (int b : pointed) { const Pair y = of(B[b].cx); o |= Pair{ y.l & CLOBBERED, y.v & CLOBBERED }; } for (int p : outside) grow(p, o);
        if (!again && todo.empty()) break;
    }
    F.pointer[0] = pointer[0]; F.pointer[1] = pointer[1]; F.USEV.assign(n, 0); F.liveV = F.at_returnV = F.USEV; for (int p : F.procs) { F.USE[p] = USE[p].l; F.USEV[p] = USE[p].v; } for (int b : every) { F.live[b] = live[b].l; F.liveV[b] = live[b].v; if (F.returns(b)) { F.at_return[b] = at[b].l; F.at_returnV[b] = at[b].v; } }
    save(false);
}

// Stores that only save a register for the caller ask for nothing while the program is solved; in the code they are there until drop() has found that nobody needs them.
void Demand::save(bool off) { for (auto& l : eff) for (auto& e : l) if (F.saves_at(e.pc)) { const Insn& i = *g.an.get(e.pc); const M w = bit(i.ra) | (i.n == I_stqx ? bit(i.rb) : 0); e = { -1, off ? Pair{ w, 0 } : Pair{ w | bit(i.rt), bit(i.rt) }, {}, {}, e.pc }; } }

// (store that saves a register, {loads that bring it back}) for every procedure that saves it; -1: not known where it is stored
void Demand::find_pairs() {
    for (int p : F.procs) {
        std::map<int, std::pair<bool, Slot>> st; std::map<Slot, std::set<std::pair<int, int>>> ld;
        F.walk(p, [&](const Insn& i, int, const State& s) {
            const bool store = i.n == I_stqd || i.n == I_stqx; if (!store && i.n != I_lqd && i.n != I_lqx) return; const Val a = s.r[i.ra], b = s.r[i.rb]; const bool d = i.n == I_stqd || i.n == I_lqd; Slot at; bool is = a.k && (d || b.k == 'c'); if (is) { Val x = a; x.a = plus(x.a, d ? i.imm * 16 : b.a); is = slot_of(x, at); }
            if (store) { if (F.saves_at((int)i.pc)) st[(int)i.pc] = { is, at }; } else if (is) ld[at].insert({ (int)i.pc, i.rt });
        });
        for (auto& [pc, s] : st) { auto& l = pair[pc]; if (s.first) { auto& x = ld[s.second]; l.insert(x.begin(), x.end()); } else l.insert({ -1, 0 }); }
    }
    paired = true;
}

// Stops storing what is only brought back into registers that nobody reads then. dead: loads whose registers are not read. True when something was dropped.
bool Demand::drop(const std::unordered_set<int>& dead) {
    if (!paired) find_pairs(); std::unordered_set<int> now; for (auto& [pc, l] : pair) if (!dropped.count(pc) && std::all_of(l.begin(), l.end(), [&](auto& q) { return dead.count(q.first); })) now.insert(pc);
    dropped.insert(now.begin(), now.end()); if (now.empty()) return false; for (auto& l : eff) for (auto& e : l) if (now.count(e.pc)) e = { -1, {}, {}, {}, e.pc }; return true;
}
}
