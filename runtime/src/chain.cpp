// chain.cpp: Killzone 3's lights, scene tree and shadow jobs start beside the geometry job instead of after it.
//
// One frame of the engine is a chain of jobs: occlusion -> Gfx.PB.DeferredSchedule (wws23) -> Gfx.PB.Geometry (wws18, one job, by far the longest) -> Gfx.PB.Lights (wws22) ->
// Gfx.Scene.KdTree (wws48) -> Gfx.Shadow.Infinite (wws14), and the main thread goes on when the whole graphics job list is empty. Geometry queues the lights itself, as the last thing it
// does (its record at +0x1A18 of the structure it copies first: what to queue, with which arguments, and the flag of wws23 to wait for before). Nothing that lights, tree and shadow
// read is written by geometry (docs/SPURS.md, "Geometry beside lights and shadow": how that was checked, and KZ_CHAIN_CHECK=1, which checks it while the game runs): what they share are the
// engine's pools, which it already uses from several jobs at once (the four Gfx.PB.Forward jobs run beside geometry on the console too), and the lights wait for wws23's flag themselves.
//
// So when geometry starts, the runtime waits for that flag as geometry would at its end, and lets the engine's own routine in geometry's image queue the lights at once. For as long as
// this geometry job runs its record says "queue nothing". The list is empty only when geometry and shadow have both ended, so the main thread's side does not change.
//
// The one new danger is the pools of push buffer blocks (32 labels each; a block is free once the GPU has passed its label): the GPU reaches the shadow's blocks only after geometry's, so
// if the shadow held the last free ones while geometry needs another, both would wait for ever. While geometry runs, the late jobs therefore take a block only if enough stay free, and
// only a few in all; otherwise their conditional store is lost, which it may always be, and the engine's routine looks again a moment later (chain_may_take).
#include "spurs.h"
#include "gcm.h"
#include <cstring>
#include <atomic>
#include <map>
#include <mutex>
#include <tuple>
#include <string>
#define NOMINMAX
#include <windows.h>

#if KZ_GAME == 3
using namespace kz;
static u8* P(u32 ea) { return g_mem + ea; }
namespace {
const bool chain_check = getenv("KZ_CHAIN_CHECK") != nullptr; // tests: the old order, and a report of memory that the late jobs and geometry share (below)
const bool chain_on = [] { const char* e = getenv("KZ_CHAIN"); return (!e || *e != '0') && !chain_check; }();
const u32 chain_swap = [] { const char* e = getenv("KZ_CHAIN_SWAP"); return e ? atoi(e) : 0; }(); // tests: so many flips with the old order, so many with the new one, and so on
const u32 chain_stress = [] { const char* e = getenv("KZ_CHAIN_STRESS"); return e ? atoi(e) : 0; }(); // tests: geometry and the late jobs start, take blocks and end up to so many microseconds later
void stress() { if (!chain_stress) return; static thread_local u64 r = gcm_time_ns() | 1; r ^= r << 13; r ^= r >> 7; r ^= r << 17; if (r & 1) return; const u64 t = gcm_time_ns() + (r >> 8) % (chain_stress * 1000ull); while (gcm_time_ns() < t) _mm_pause(); }
const u32 REC = 0x1A18, QUEUE_JOB = 0x11570, JOB_CONTEXT = 0x17B80, IMAGE = 0x4000; // wws18: the record, its routine that queues a job, where its start keeps the job context, its address
const u32 GPU_LABEL = 0xE0010490;                                               // the label the pools' blocks are compared with
const u32 POOLS[2] = { 0x1A40, 0x1A70 };                                        // in the view: the two pools (how many blocks, their size, their labels, their memory): 75 blocks in main memory, 32 in video memory
struct Pool { std::atomic<u32> labels{ 0 }, count{ 0 }, taken{ 0 }, most{ 0 }, least{ ~0u }; } pools[2]; // taken by late jobs while geometry runs; the most of that, and the fewest blocks ever left free
const bool chain_stats = getenv("KZ_CHAIN_STATS") != nullptr;
std::atomic<u32> running{ 0 }; std::atomic<u64> early{ 0 }, waited{ 0 }, missed{ 0 }, refused{ 0 };

bool is_label(u32 w) { return (w & 0x0FFFFFFF) < 0x100000 || (w & 0x0FFFFFFF) == 0x0FFFFF00; } // the frame in the top four bits, then the place in the frame
bool is_free(u32 w, u32 gpu) { // as the engine's routine decides it (wws18 11B44): passed in this frame, or of one of the ten frames before
    const u32 f = w >> 28, g = gpu >> 28; return f == g ? w <= gpu : f + 10 >= g + (f > g ? 16 : 0);
}
void log_now_and_then() {
    static std::atomic<u64> next{ 600 }; const u64 f = gcm_flips(); u64 n = next.load(); if (f < n || !next.compare_exchange_strong(n, f + (chain_stress ? 600 : 20000))) return;
    kz_log("chain: lights and shadow beside geometry %llu times, waited %.1f us each for the schedule; as before %llu times; blocks refused %llu", (unsigned long long)early.load(), early ? waited.load() / 1e3 / early.load() : 0.0, (unsigned long long)missed.load(), (unsigned long long)refused.load());
}
}

bool chain_is_late(const char* name) { if (chain_on && name[0] == 'w' && name[3] == '2' && name[4] == '2') stress(); return chain_on && name[0] == 'w' && (!strcmp(name, "wws22") || !strcmp(name, "wws14") || !strcmp(name, "wws13") || !strcmp(name, "wws48")); }

// Before a job runs. Returns the record to give to chain_end (0: nothing was done).
u32 chain_begin(SpuThread& s, const kz::SpuProgram& p, u32 base, u32 ret) {
    if (!chain_on || strcmp(p.name, "wws18") || base != IMAGE) return 0;
    const u32 cx = spu_word0(s.c.r[3]) & kSpuLsMask & ~15u, user = ls32(s, cx + 0x20) & kSpuLsMask & ~15u, view = ls32(s, user + 8) & ~15u; if (!view) return 0;
    const u32 rec = view + REC, counts = ld32(P(rec + 8)), flag = ld32(P(rec + 12)), what = ld32(P(rec + 24)); if (ld32(P(rec)) != 1 || !counts || !what) return 0;
    if (const auto* q = spu_find_program(P(ld32(P(what)))); !q || strcmp(q->name, "wws22")) return 0;
    for (const u32 at : POOLS) if (const u32 count = ld32(P(view + at)), labels = ld32(P(view + at + 8)); count < 16 || count > 1024 || !labels || labels & 127) { // not the pools as known: the old order
        static std::atomic<bool> said{ false }; if (!said.exchange(true)) kz_log("chain: the pool at %08X is not as expected (%u blocks, labels %08X): the jobs run in the engine's order", view + at, count, labels); missed++; return 0;
    }
    if (chain_swap && !(gcm_flips() / chain_swap & 1)) return 0;
    const u64 t0 = gcm_time_ns(); u64 t = t0;
    if (flag) while (!__atomic_load_n((u32*)P(flag), __ATOMIC_ACQUIRE)) { _mm_pause(); if ((t = gcm_time_ns()) - t0 > 200000) { missed++; return 0; } } // unusually long: as before
    waited += t - t0;
    if (!running.fetch_add(1)) for (int i = 0; i < 2; i++) {
        pools[i].labels = ld32(P(view + POOLS[i] + 8)); pools[i].count = ld32(P(view + POOLS[i])); pools[i].taken = 0;
    }
    // The engine's routine: $3 the job's description, $4 four arguments in local store (two from the record, then the light list and its length as wws23 left them), $5 what geometry passes.
    alignas(16) kz::SpuVec keep[128]; memcpy(keep, s.c.r, sizeof keep); alignas(4) u32 r3[4]; memcpy(r3, &s.c.r[3], 16); for (int i = 0; i < 4; i++) ls_w32(s, JOB_CONTEXT + 4 * i, r3[3 - i]);
    const u32 sp = (spu_word0(s.c.r[1]) & kSpuLsMask & ~15u) - 0x80; ls_w32(s, sp, spu_word0(s.c.r[1]));
    ls_w32(s, sp + 0x40, ld32(P(rec + 16))); ls_w32(s, sp + 0x44, ld32(P(rec + 20))); ls_w32(s, sp + 0x48, ld32(P(counts + 16))); ls_w32(s, sp + 0x4C, ld32(P(counts + 12)));
    s.c.r[0] = spu_pref(ret); s.c.r[1] = spu_pref(sp); s.c.r[3] = spu_pref(what); s.c.r[4] = spu_pref(sp + 0x40); s.c.r[5] = spu_pref(8);
    if (spu_run(s.c, p, base, QUEUE_JOB, ret) != ret) spu_die(s, "queueing the lights early did not come back");
    memcpy(s.c.r, keep, sizeof keep);
    st32(P(rec), 2); // neither of the two kinds geometry's end knows: it queues nothing
    early++; log_now_and_then(); stress(); return rec;
}
static void stats() { // KZ_CHAIN_STATS=1: how many blocks are free when geometry ends
    static std::atomic<u32> h[2][16], n{ 0 }; const u32 gpu = ld32(P(GPU_LABEL)); for (int p = 0; p < 2; p++) { const u32 l = pools[p].labels, count = pools[p].count; u32 f = 0; for (u32 i = 0; i < count; i++) f += is_free(ld32(P(l + 4 * i)), gpu); h[p][std::min(f / 5, 15u)]++; }
    if (++n % 600) return; for (int p = 0; p < 2; p++) { std::string t; for (int i = 0; i < 16; i++) if (const u32 v = h[p][i]) { char b[48]; snprintf(b, sizeof b, " %d+:%u", 5 * i, v); t += b; } kz_log("chain: pool %d of %u blocks, free at geometry's end:%s; late jobs took at most %u, with at least %u free; refused %llu", p, pools[p].count.load(), t.c_str(), pools[p].most.load(), pools[p].least.load(), (unsigned long long)refused.load()); }
}
void chain_end(u32 rec) { if (rec) { if (chain_stats) stats(); stress(); st32(P(rec), 1); running.fetch_sub(1); } }

// KZ_CHAIN_CHECK: what geometry read and wrote, 16 bytes at a time, by the number of the geometry job; and what the late jobs that follow it then do with the same bytes.
struct Check { u16* wrote = (u16*)VirtualAlloc(nullptr, 512u << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), * read = (u16*)VirtualAlloc(nullptr, 512u << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); std::atomic<u32> now{ 1 }, jobs{ 0 }; std::mutex m; std::map<std::tuple<std::string, char, u32>, std::pair<u32, u32>> seen; };
static Check& check() { static Check c; return c; }
void chain_check_begin(SpuThread& s, const char* name) {
    if (!chain_check) return;
    if (!strcmp(name, "wws18")) { s.chain_kind = 1; Check& c = check(); c.jobs++; if (!++c.now) c.now = 1; } else if (name[0] == 'w' && (!strcmp(name, "wws22") || !strcmp(name, "wws14") || !strcmp(name, "wws13") || !strcmp(name, "wws48"))) s.chain_kind = 2;
    s.chain_job = name; if (s.chain_kind) s.c.mem = nullptr; // no short cuts: every transfer is seen
}
void chain_check_end(SpuThread& s) { if (s.chain_kind) { s.chain_kind = 0; s.c.mem = g_mem; } }
void chain_commit(SpuThread& s, u32 ea, u8* old, u8* val) { // what an atomic update changes: the first few of every job and line
    static std::mutex m; static std::map<std::pair<std::string, u32>, u32> n; std::lock_guard l(m); if (n[{ s.chain_job, ea }]++ >= 8 || n.size() > 400) return;
    std::string t; for (int i = 0; i < 32; i++) if (const u32 a = ld32(old + 4 * i), b = ld32(val + 4 * i); a != b) { char x[48]; snprintf(x, sizeof x, " +%02X %08X>%08X", 4 * i, a, b); t += x; }
    kz_log("chain line: %08X %s%s", ea, s.chain_job, t.c_str());
}
void chain_saw(SpuThread& s, bool put, u32 ea, u32 size) { // size 0: a line by an atomic command
    const bool line = !size; if (line) size = 128;
    Check& c = check(); const u16 now = (u16)c.now.load(); if (ea >= 0xD0000000 || !size) return;
    for (u32 g = ea >> 4; g <= (ea + size - 1) >> 4; g++) {
        if (s.chain_kind == 1) { __atomic_store_n(&(put ? c.wrote : c.read)[g], now, __ATOMIC_RELAXED); continue; }
        const char how = !put && c.wrote[g] == now ? 'r' : put && c.wrote[g] == now ? 'w' : put && c.read[g] == now ? 'a' : 0; if (put) c.wrote[g] = c.read[g] = 0; /* from here on its own */ if (!how) continue; // reads what it wrote; writes over it; writes what it read
        std::lock_guard l(c.m); auto& e = c.seen[{ s.chain_job, line ? how - 32 : how, g >> 3 }]; if (!e.first++) { e.second = (u32)gcm_flips(); if (c.seen.size() < 3000 || (!line && how != 'w')) kz_log("chain check: %s %s %s %08X (transfer %08X+%X)", s.chain_job, line ? "atomic" : "plain", how == 'r' ? "reads what geometry wrote," : how == 'w' ? "writes over what geometry wrote," : "writes what geometry read,", g << 4, ea, size); }
    }
}

// A late job is about to store a line it changed (putllc). False: the store is to be lost, because it would take a block that geometry may need.
bool chain_may_take(u32 ea, u8* old, u8* val) {
    stress(); if (!running.load(std::memory_order_acquire)) return true;
    int k = -1; for (int i = 0; i < 32; i++) if (ld32(old + 4 * i) != ld32(val + 4 * i)) { if (k >= 0) return true; k = i; }
    if (k < 0) return true;
    const u32 gpu = ld32(P(GPU_LABEL)); if (!is_label(ld32(val + 4 * k)) || !is_free(ld32(old + 4 * k), gpu) || is_free(ld32(val + 4 * k), gpu)) return true; // does not take a block
    Pool* p = nullptr; for (Pool& q : pools) if (const u32 l = q.labels.load(); l && ea + 4 * k - l < 4 * q.count.load()) p = &q;
    if (!p) return true; // some other memory
    const u32 l = p->labels, count = p->count; u32 n = 0; for (u32 i = 0; i < count; i++) n += is_free(ld32(P(l + 4 * i)), gpu);
    if (n <= count * 3 / 8 || p->taken.load() >= count / 3) { // of 75: 28 stay free, 25 taken; of 32: 12 and 10
        refused++; // the program would try the next block, and all of them again and again, with geometry using the same lines: it waits a little first
        for (const u64 t = gcm_time_ns(); running.load(std::memory_order_acquire) && ld32(P(GPU_LABEL)) == gpu && gcm_time_ns() - t < 20000;) _mm_pause();
        return false;
    }
    const u32 m = ++p->taken; if (chain_stats) { u32 v = p->most; while (m > v && !p->most.compare_exchange_weak(v, m)); v = p->least; while (n < v && !p->least.compare_exchange_weak(v, n)); }
    return true;
}
#else
bool chain_is_late(const char*) { return false; }
void chain_check_begin(SpuThread&, const char*) {}
void chain_check_end(SpuThread&) {}
void chain_saw(SpuThread&, bool, u32, u32) {}
void chain_commit(SpuThread&, u32, u8*, u8*) {}
u32 chain_begin(SpuThread&, const kz::SpuProgram&, u32, u32) { return 0; }
void chain_end(u32) {}
bool chain_may_take(u32, u8*, u8*) { return true; }
#endif
