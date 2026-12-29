// Tests of the SPU runtime and the native cellSpurs. Uses the recompiled engine code for the PPU side of the job manager and of EDGE
// zlib, so the structures in guest memory are exercised by the original code on both sides. usage: spurs_tests <EBOOT.elf> <data> [test]
// The engine's code is that of the executable that is linked in: Killzone 2 (BCES00081) or Killzone 3 1.14 (BCUS98234). Tests that call it say which.
#include "../../runtime/src/hle.h"
#include "../../runtime/src/spurs.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#include <chrono>
#include <deque>
#include <functional>
#include <thread>
using namespace kz;
using Clock = std::chrono::steady_clock;

static int failures = 0; static std::atomic<int> checks{ 0 }; static const char* data_file;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s  ", __LINE__, #c); printf("" __VA_ARGS__); printf("\n"); } } while (0)
enum : u32 { K2 = 0xEC3038, K3 = 0x139FE40 }; static u32 toc; // the executable's TOC, from its entry descriptor; tells the two games apart
static double seconds() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

// ---- calling guest code and library functions from a guest thread
static PPUContext& self() { return thread_self()->ctx; }
template <class... T> static void set_args(PPUContext& c, T... a) {
    u64 v[] = { (u64)a..., 0 }; c.r[1] = thread_self()->stack + thread_self()->stack_size - 0x1000; st64(g_mem + c.r[1], 0);
    for (u32 i = 0; i < sizeof...(a); i++) if (i < 8) c.r[3 + i] = v[i]; else st64(g_mem + c.r[1] + 0x70 + (i - 8) * 8, v[i]);
}
template <class... T> static u32 lib(const char* name, T... a) {
    ImportFn f = import_lookup(name); if (!f) kz_fatal(nullptr, "%s is not implemented", name);
    set_args(self(), a...); f(self(), g_mem); return (u32)self().r[3];
}
template <class... T> static u64 guest(u32 code, T... a) {
    PPUContext& ctx = self(); u8* base = g_mem; set_args(ctx, a...); ctx.r[2] = toc; KZ_CALL_INDIRECT(0, code); return ctx.r[3];
}
static std::mutex heap_lock; static u32 heap_at, heap_end;
static u32 galloc(u32 n, u32 al = 128) { std::lock_guard g(heap_lock); heap_at = (heap_at + al - 1) & ~(al - 1); u32 a = heap_at; heap_at += n; if (heap_at > heap_end) kz_fatal(nullptr, "test heap exhausted"); memset(P(a), 0, n); return a; }
static std::deque<std::function<void()>> guest_body; static constexpr u32 HOOK = 0x10234; // an address inside the text range that is no function
static void hook(PPUContext& __restrict c, u8*) { guest_body[c.r[3]](); }
static void on_guest_threads(std::vector<std::function<void()>> f) {
    size_t base = guest_body.size(); for (auto& x : f) guest_body.push_back(std::move(x));
    static u32 opd = 0; if (!opd) { opd = galloc(8); st32(P(opd), HOOK); st32(P(opd + 4), toc); }
    std::vector<GuestThread*> t; for (size_t i = base; i < guest_body.size(); i++) { t.push_back(thread_new(opd, i, 1000, 0x40000, "test", true)); thread_start(t.back()); }
    for (auto* x : t) WaitForSingleObject(x->handle, INFINITE);
}
static double cpu_seconds() { FILETIME a, b, k, u; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); auto v = [](FILETIME f) { return ((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) * 1e-7; }; return v(k) + v(u); }

// ---- 1. reservations
static void mfc(SpuThread& t, u32 op, u32 lsa, u32 ea, u32 size, u32 tag) { t.c.mfc = { lsa, 0, ea, size, tag }; spu_mfc_command(t.c, op); }
static bool spu_add(SpuThread& t, u32 ea, std::initializer_list<u32> words) {
    mfc(t, 0xD0, 0x80, ea, 128, 0); if (spu_rdch(t.c, 27) != 4) return false;
    for (u32 o : words) ls_w32(t, 0x80 + o, ls32(t, 0x80 + o) + 1);
    mfc(t, 0xB4, 0x80, ea, 128, 0); return spu_rdch(t.c, 27) == 0;
}
static void test_rules() {
    u32 l = galloc(256); PPUContext a{}, b{}; SpuThread* s = spu_new("t"); u8* base = g_mem;
    auto ok = [](PPUContext& c) { return c.cr[2] != 0; };
    lwarx(a, base, l); stwcx(a, base, l, 5); CHECK(ok(a) && ld32(P(l)) == 5);
    stwcx(a, base, l, 6); CHECK(!ok(a) && ld32(P(l)) == 5, "no reservation");
    lwarx(a, base, l); lwarx(b, base, l); stwcx(b, base, l, 9); lwarx(b, base, l); stwcx(b, base, l, 5); stwcx(a, base, l, 7); CHECK(!ok(a) && ld32(P(l)) == 5, "A-B-A must be noticed");
    lwarx(a, base, l); lwarx(b, base, l + 64); stwcx(b, base, l + 64, 1); stwcx(a, base, l, 7); CHECK(!ok(a), "a store to the same line must break the reservation");
    mfc(*s, 0xD0, 0x80, l, 128, 0); spu_rdch(s->c, 27); lwarx(b, base, l + 4); stwcx(b, base, l + 4, 1); mfc(*s, 0xB4, 0x80, l, 128, 0); CHECK(spu_rdch(s->c, 27) == 1, "stwcx against PUTLLC");
    mfc(*s, 0xD0, 0x80, l, 128, 0); spu_rdch(s->c, 27); st8(P(l + 127), 3); mfc(*s, 0xB4, 0x80, l, 128, 0); CHECK(spu_rdch(s->c, 27) == 1, "plain store against PUTLLC");
    ldarx(a, base, l); CHECK(spu_add(*s, l, { 8 })); stdcx(a, base, l, 1); CHECK(!ok(a), "PUTLLC against stdcx");
    mfc(*s, 0xB4, 0x80, l, 128, 0); CHECK(spu_rdch(s->c, 27) == 1, "PUTLLC without reservation");
    memset(s->ls + 0x100, 0x5A, 128); mfc(*s, 0xB0, 0x100, l, 128, 0); CHECK(spu_rdch(s->c, 27) == 2 && !memcmp(P(l), s->ls + 0x100, 128), "PUTLLUC");
    spu_delete(s);
}
static void test_atomics() { // counters in one line: 0 by everybody, 4 by PPU threads, 8 by SPUs, 64 bits at 16 by stdcx, plain stores at 12 and 24
    u32 l = galloc(128); const u32 n = 200000; std::vector<std::thread> t; std::atomic<bool> stop{ false }; std::atomic<u64> lost{ 0 }, plain{ 0 }, spu_fail{ 0 };
    for (int i = 0; i < 3; i++) t.emplace_back([=] {
        PPUContext c{}; u8* base = g_mem;
        for (u32 k = 0; k < n; k++) {
            do { u32 v = lwarx(c, base, l); stwcx(c, base, l, v + 1); } while (!c.cr[2]);
            do { u32 v = lwarx(c, base, l + 4); stwcx(c, base, l + 4, v + 1); } while (!c.cr[2]);
            if (!(k & 7)) do { u64 v = ldarx(c, base, l + 16); stdcx(c, base, l + 16, v + 0x100000001ull); } while (!c.cr[2]);
        }
    });
    for (int i = 0; i < 3; i++) t.emplace_back([=, &spu_fail] {
        SpuThread* s = spu_new("t"); u64 f = 0; for (u32 k = 0; k < n; k++) while (!spu_add(*s, l, { 0, 8 })) f++; spu_fail += f; spu_delete(s);
    });
    for (u32 o : { 12u, 24u }) t.emplace_back([=, &stop, &lost, &plain] { // only this thread writes the word, so it must always read back its own value
        u32 i = 0; while (!stop) { st32(P(l + o), ++i); for (int k = 0; k < 40; k++) if (ld32(P(l + o)) != i) { lost++; break; } } plain += i;
    });
    for (int i = 0; i < 6; i++) t[i].join(); stop = true; t[6].join(); t[7].join();
    CHECK(ld32(P(l)) == 6 * n, "%u", ld32(P(l))); CHECK(ld32(P(l + 4)) == 3 * n); CHECK(ld32(P(l + 8)) == 3 * n); CHECK(ld64(P(l + 16)) == 3 * (n / 8) * 0x100000001ull); CHECK(lost == 0, "%llu plain stores lost", lost.load());
    printf("  %u conditional stores, %llu plain stores, %llu PUTLLC retries\n", 6 * n + 3 * n, plain.load(), spu_fail.load());
}

// The job manager's record {u16 announced, u16 next job to take, u16 job of SPU 0..5 (0xFFFF = none)}. Taking a job changes "next" and the SPU's own
// entry in one PUTLLC. The engine (0x3C9760) reads the entries in order with plain loads; the smallest is the oldest job that may still run. If it sees
// the new "next" but not yet the entry of the SPU, it takes a job for done that has only begun, and frees its data.
static void test_handover() {
    u32 l = galloc(128); u64 early = 0, reads = 0; const u32 jobs = 50000; SpuThread* s = spu_new("t");
    for (u32 round = 0; round < 12; round++) {
        memset(P(l), 0xFF, 16); st16(P(l), (u16)jobs); st16(P(l + 2), 0); std::atomic<u32> finished{ 0 }; std::atomic<bool> stop{ false }; std::atomic<u64> e{ 0 }, r{ 0 }; std::vector<std::thread> t;
        for (int k = 0; k < 2; k++) t.emplace_back([&] { while (!stop) { u16 m = 0xFFFF; for (u32 i = 1; i < 8; i++) m = std::min(m, ld16(P(l + i * 2))); e += m > finished; r++; } });
        auto change = [&](auto f) { do { mfc(*s, 0xD0, 0x1000, l, 128, 0); spu_rdch(s->c, 27); f(s->ls + 0x1000); mfc(*s, 0xB4, 0x1000, l, 128, 0); } while (spu_rdch(s->c, 27)); };
        for (u32 j = 0; j < jobs; j++) { u32 me = 2 + j % 6; change([&](u8* q) { st16(q + 2, (u16)(j + 1)); st16(q + me * 2, (u16)j); }); for (int i = 0; i < 20; i++) _mm_pause(); finished = j + 1; change([&](u8* q) { st16(q + me * 2, 0xFFFF); }); }
        stop = true; for (auto& x : t) x.join(); early += e; reads += r;
    }
    spu_delete(s); CHECK(early == 0, "a job was taken for done too early in %llu of %llu reads", early, reads); printf("  %u jobs, %llu reads\n", 12 * jobs, reads);
}

// ---- 2. DMA
static void test_dma() {
    u32 g = galloc(0x20000); SpuThread* s = spu_new("t"); auto tags = [&](u32 m, u32 mode) { spu_wrch(s->c, 22, m); spu_wrch(s->c, 23, mode); return spu_rdch(s->c, 24); };
    for (u32 i = 0; i < 0x20000; i++) P(g)[i] = (u8)(i * 7 + (i >> 8));
    for (u32 n : { 1u, 2u, 4u, 8u, 16u, 48u, 128u, 0x4000u }) {
        memset(s->ls + 0x10000, 0, 0x8000); u32 o = n < 16 ? n : 0; mfc(*s, 0x40, 0x10000 + o, g + 0x80 + o, n, 3); CHECK(!memcmp(s->ls + 0x10000 + o, P(g + 0x80 + o), n) && !s->ls[0x10000 + o + n], "GET %X", n);
        mfc(*s, 0x22, 0x10000 + o, g + 0x10000 + o, n, 3); CHECK(!memcmp(P(g + 0x10000 + o), s->ls + 0x10000 + o, n), "PUTF %X", n);
    }
    CHECK(tags(0xFF, 2) == 0xFF);
    // list: sizes 32, 4 (takes the low address bits of the EA), 0, 0x3FF0
    u32 list[] = { 32, g, 4, g + 0x104, 0, 0, 0x3FF0, g + 0x400 }; for (u32 i = 0; i < 8; i++) ls_w32(*s, 0x3000 + i * 4, list[i]);
    memset(s->ls + 0x8000, 0xEE, 0x5000); mfc(*s, 0x44, 0x8000, 0x3000, 32, 5);
    CHECK(!memcmp(s->ls + 0x8000, P(g), 32) && !memcmp(s->ls + 0x8024, P(g + 0x104), 4) && s->ls[0x8020] == 0xEE && !memcmp(s->ls + 0x8030, P(g + 0x400), 0x3FF0));
    // stall after the first of two elements; a command with a barrier behind it has to wait, one on another tag does not
    u32 st[] = { 0x80000010, g + 0x20, 0x10, g + 0x40 }; for (u32 i = 0; i < 4; i++) ls_w32(*s, 0x3100 + i * 4, st[i]);
    memset(s->ls + 0x9000, 0, 256); spu_wrch(s->c, 1, 2); CHECK(spu_rchcnt(s->c, 0) == 0); mfc(*s, 0x44, 0x9000, 0x3100, 16, 5); mfc(*s, 0x41, 0x9040, g, 16, 5); mfc(*s, 0x40, 0x9080, g, 16, 6);
    CHECK(!memcmp(s->ls + 0x9000, P(g + 0x20), 16) && !s->ls[0x9010] && !s->ls[0x9040 + 1] && !memcmp(s->ls + 0x9080, P(g), 16));
    CHECK(s->c.int_pending && spu_rchcnt(s->c, 0) == 1 && spu_rdch(s->c, 0) == 2 && tags(0x60, 0) == 0x40 && spu_rchcnt(s->c, 25) == 1 && spu_rdch(s->c, 25) == 0x20 && spu_rchcnt(s->c, 25) == 0);
    spu_wrch(s->c, 2, 2); CHECK(!s->c.int_pending); spu_wrch(s->c, 26, 5);
    CHECK(tags(0x60, 2) == 0x60 && !memcmp(s->ls + 0x9010, P(g + 0x40), 16) && !memcmp(s->ls + 0x9040, P(g), 16) && s->held.empty());
    spu_delete(s);
}

// ---- 3. waiting for a lost reservation
static void test_lockline() {
    u32 l = galloc(128); std::atomic<u32> seen{ 0 }; std::atomic<double> cpu{ 0 }; std::atomic<bool> stop{ false };
    std::thread t([&] {
        SpuThread* s = spu_new("t"); spu_wrch(s->c, 1, 0x400); u32 want = 1;
        while (!stop) {
            mfc(*s, 0xD0, 0x80, l, 128, 0); spu_rdch(s->c, 27);
            if (ls32(*s, 0x80) >= want) { seen = want++; continue; }
            u32 e = spu_rdch(s->c, 0); spu_wrch(s->c, 2, e);
        }
        FILETIME a, b, k, u; GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u); cpu = (k.dwLowDateTime + u.dwLowDateTime) * 1e-7; spu_delete(s);
    });
    timeBeginPeriod(1); PPUContext c{}; u8* base = g_mem; double worst = 0, sum = 0; const int n = 100;
    for (u32 i = 1; i <= n; i++) { Sleep(10); double a = seconds(); do { u32 v = lwarx(c, base, l); stwcx(c, base, l, v + 1); } while (!c.cr[2]); while (seen != i) _mm_pause(); a = seconds() - a; sum += a; worst = std::max(worst, a); }
    Sleep(50); double a = seconds(); st32(P(l), n + 1); while (seen != n + 1 && seconds() - a < 1) _mm_pause(); double p = seconds() - a; CHECK(seen == n + 1, "plain store not noticed");
    stop = true; st32(P(l), n + 2); t.join();
    printf("  wake-up after a conditional store %.0f us on average, %.0f us at worst; after a plain store %.1f ms; %.0f ms CPU for 1 s of waiting\n", sum / n * 1e6, worst * 1e6, p * 1e3, cpu.load() * 1e3);
    CHECK(sum / n < 0.0004); CHECK(cpu < 0.3);
}

// Says what things looked like when a test does not finish.
static std::atomic<int> progress{ 0 };
static void watchdog(std::initializer_list<u32> lines) {
    std::vector<u32> l(lines); std::thread([l] {
        for (int last = -1;;) { Sleep(5000); int p = progress; if (p == last && p) { for (u32 a : l) { printf("  %08X:", a); for (u32 i = 0; i < 32; i++) printf("%s%08X", i % 8 ? " " : "\n    ", ld32(P(a + i * 4))); printf("\n"); } printf("FAIL: no progress for 5 s\n"); TerminateProcess(GetCurrentProcess(), 1); } last = p; }
    }).detach();
}
// ---- library set-up shared by the scheduler tests
static u32 spurs_new(u32 nspus) {
    u32 a = galloc(512), s = galloc(4096); CHECK(lib("_cellSpursAttributeInitialize", a, 2, 0x240001, nspus, 0x80, 0x258, 0) == 0);
    CHECK(lib("cellSpursInitializeWithAttribute", s, a) == 0); return s;
}
static u32 taskset_new(u32 spurs, u32 max_contention) {
    u32 a = galloc(512), t = galloc(0x1900), p = galloc(16); memset(P(p), 8, 8); CHECK(lib("_cellSpursTasksetAttributeInitialize", a, 1, 0x240001, 0, p, max_contention) == 0);
    CHECK(lib("cellSpursCreateTasksetWithAttribute", spurs, t, a) == 0); return t;
}

// ---- 4. EDGE zlib: real tasks that wait on a queue, real PPU library
struct Item { u32 raw, packed, src, size, dst; std::vector<u8> want; };
static std::vector<Item> inflate_data() {
    std::vector<Item> v; FILE* f = fopen(data_file, "rb"); if (!f) { CHECK(false, "no test data"); return v; } u32 n = 0; fread(&n, 4, 1, f);
    for (u32 i = 0; i < n; i++) { Item t; fread(&t.raw, 4, 1, f); fread(&t.packed, 4, 1, f); t.want.resize(t.raw); fread(t.want.data(), 1, t.raw, f); t.src = galloc(t.packed + 16) + i % 16; fread(P(t.src), 1, t.packed, f); t.dst = galloc(t.raw + 128) + 16 + (i % 3) * 16; v.push_back(std::move(t)); }
    fclose(f); return v;
}
static void inflate_check(std::vector<Item>& v) {
    for (size_t i = 0; i < v.size(); i++) { auto& t = v[i]; u32 bad = 0; while (bad < t.raw && P(t.dst)[bad] == t.want[bad]) bad++; CHECK(bad == t.raw, "item %zu differs at %u of %u", i, bad, t.raw); CHECK(P(t.dst)[-1] == 0xCD && P(t.dst)[t.raw] == 0xCD, "item %zu: wrote outside", i); }
}
static void run_inflate(u32 s, int tasks, int rounds, u32 singles, bool idle) {
    std::vector<Item> v = inflate_data(); if (v.empty()) return;
    u32 ts = taskset_new(s, 8), flag = galloc(128), counter = galloc(128), depth = 5, q = galloc(128 + depth * 32), at = galloc(32);
    // The EDGE library's one-time set-up, minus its atexit registration, which needs a C runtime that was started.
    st32(P(at), 2); st32(P(at + 4), 0x20); CHECK(lib("sys_lwmutex_create", 0xFE1820, at) == 0); st32(P(0xFE1838), 1);
    CHECK(lib("_cellSpursEventFlagInitialize", 0, ts, flag, 0, 1) == 0); CHECK(lib("cellSpursEventFlagAttachLv2EventQueue", flag) == 0);
    CHECK((u32)guest(0x3C8FB0, ts, depth, q, 128 + depth * 32, 2) == q);               // edge: create the queue
    for (int i = 0; i < tasks; i++) CHECK((u32)guest(0x3C8F50, ts, galloc(0xC00), q) == (u32)i); // edge: create an inflate task
    watchdog({ q, flag, ts, s, counter });
    double t0 = seconds(); u64 bytes = 0;
    for (int r = 0; r < rounds; r++) {
        for (auto& t : v) memset(P(t.dst - 16), 0xCD, t.raw + 32);
        st32(P(counter), (u32)v.size());
        for (auto& t : v) { progress++; bytes += t.raw; guest(0x3C8E40, q, t.src, t.packed, t.dst, t.raw, counter, flag, 1, 1); } // edge: add an element. Blocks while the queue is full.
        u32 m = galloc(16); st16(P(m), 1); CHECK(lib("cellSpursEventFlagWait", flag, m, 1) == 0); CHECK(ld16(P(m)) == 1); CHECK(ld32(P(counter)) == 0);
        inflate_check(v);
    }
    if (rounds) printf("  %zu streams, %.1f MB in %.0f ms\n", v.size() * rounds, bytes / 1e6, (seconds() - t0) * 1e3);
    // Elements one by one, each while the consumers are on their way to sleep: a signal may come before its receiver waits.
    if (u32 n = singles) {
        Item& t = v[0]; t0 = seconds();
        for (u32 i = 0; i < n; i++) { progress++; st32(P(counter), 1); guest(0x3C8E40, q, t.src, t.packed, t.dst, t.raw, counter, 0, 0, 1); while (ld32(P(counter))) _mm_pause(); for (u32 k = i % 64; k--;) _mm_pause(); }
        printf("  %u single elements, %.1f us each\n", n, (seconds() - t0) / n * 1e6);
    }
    if (idle) { Sleep(100); u64 c0 = find_inst(s)->bells[0].epoch; double cpu = cpu_seconds(); Sleep(1000); cpu = cpu_seconds() - cpu; printf("  idle: %.0f ms CPU per second, %llu wake-ups\n", cpu * 1e3, find_inst(s)->bells[0].epoch.load() - c0); CHECK(cpu < 0.05, "workers do not idle"); }
    while (any(set_load(P(ts + T_RUNNING))) || any(set_load(P(ts + T_READY)))) Sleep(1); // they go back to the queue after the last event
    CHECK(count(set_load(P(ts + T_WAITING))) == (u32)tasks, "all tasks wait for work");
    CHECK(lib("cellSpursEventFlagDetachLv2EventQueue", flag) == 0); CHECK(lib("cellSpursFinalize", s) == (CORE_E | E_BUSY));
    CHECK(lib("cellSpursShutdownTaskset", ts) == 0); CHECK(lib("cellSpursJoinTaskset", ts) == 0);
}
static void test_inflate() { u32 s = spurs_new(4); run_inflate(s, 6, 6, 5000, true); run_inflate(s, 1, 0, 50000, false); CHECK(lib("cellSpursFinalize", s) == 0); }
// Killzone 3: the queue goes from any to any and belongs to the SPURS instance (spurs | 1); elf14's newer library pops it (9B38, 9FC8), waits only with
// "TK" in its local store, and wakes a PPU thread that waits for room with an event to the queue's port. The engine's own functions build everything.
static void run_inflate3(u32 s, int tasks, int rounds, u32 singles) {
    std::vector<Item> v = inflate_data(); if (v.empty()) return;
    u32 ts = taskset_new(s, 8), flag = galloc(128), counter = galloc(128), depth = 5, q = galloc(128 + depth * 32);
    CHECK(lib("_cellSpursEventFlagInitialize", s, 0, flag, 0, 1) == 0); CHECK(lib("cellSpursEventFlagAttachLv2EventQueue", flag) == 0); // as the game: on the instance
    CHECK((u32)guest(0xA848DC, s, depth, q, 128 + depth * 32) == q); CHECK(ld32(P(q + 0x24)) == 3 && ld64(P(q + 0x70)) == (s | 1)); // edge: create the queue
    for (int i = 0; i < tasks; i++) CHECK((u32)guest(0xA84A40, ts, galloc(0xC00), q) == (u32)i);        // edge: create an inflate task with its context save area
    watchdog({ q, flag, ts, s, counter });
    // edge: add an element (queue, input, its size, output, bytes skipped at its start, size, skipped at its end, counter, flag, bits, flags: 1 = inflate, 0 = copy)
    auto add = [&](Item& t, u32 f, u32 bits) { guest(0xA84660, q, t.src, t.packed, t.dst, 0, t.raw, 0, counter, f, bits, 1); };
    double t0 = seconds(); u64 bytes = 0;
    for (int r = 0; r < rounds; r++) {
        for (auto& t : v) memset(P(t.dst - 16), 0xCD, t.raw + 32);
        st32(P(counter), (u32)v.size());
        for (auto& t : v) { progress++; bytes += t.raw; add(t, flag, 1); }                             // blocks while the queue is full
        u32 m = galloc(16); st16(P(m), 1); CHECK(lib("cellSpursEventFlagWait", flag, m, 1) == 0); CHECK(ld16(P(m)) == 1); CHECK(ld32(P(counter)) == 0);
        inflate_check(v);
    }
    if (rounds) printf("  %zu streams, %.1f MB in %.0f ms\n", v.size() * rounds, bytes / 1e6, (seconds() - t0) * 1e3);
    if (u32 n = singles) {                                                                              // each while the consumers are on their way to sleep
        Item& t = v[0]; t0 = seconds();
        for (u32 i = 0; i < n; i++) { progress++; st32(P(counter), 1); add(t, 0, 0); while (ld32(P(counter))) _mm_pause(); for (u32 k = i % 64; k--;) _mm_pause(); }
        printf("  %u single elements, %.1f us each\n", n, (seconds() - t0) / n * 1e6);
    }
    CHECK(ld16(P(q)) == ld16(P(q + 8)) && ld16(P(q + 6)) == ld16(P(q + 14)), "all pushed elements popped");
    { u16 c = ld16(P(q + 12)); CHECK((c & 31) == (c >> 10 & 31) && (c >> 5 & 31) == (c >> 10 & 31), "producer waiters left: %04X", c); }
    while (any(set_load(P(ts + T_RUNNING))) || any(set_load(P(ts + T_READY)))) Sleep(1);
    CHECK(count(set_load(P(ts + T_WAITING))) == (u32)tasks, "all tasks wait for work");
    CHECK(lib("cellSpursEventFlagDetachLv2EventQueue", flag) == 0); CHECK(lib("cellSpursShutdownTaskset", ts) == 0); CHECK(lib("cellSpursJoinTaskset", ts) == 0);
}
// ---- 4c. Killzone 3's Bink: the PPU sets an event flag (PPU to SPU) that elf00's tasks wait on. The test runs elf00's own wait (12C48) on SPU threads of its
// own and plays the kernel for them: the wait system call returns once the task's bit in the taskset's signalled set appears.
static std::vector<u8> eboot;
static const SpuProgram* load_spu_elf(SpuThread& t, const char* name, size_t* at = nullptr) { // finds the SPU ELF of that program in the executable and loads it into t's local store
    for (size_t o = 0; o + 52 < eboot.size(); o += 16) {
        u8* e = &eboot[o]; if (ld32(e) != 0x7F454C46 || ld16(e + 18) != 23 || ld8(e + 4) != 1) continue;
        u32 ph = ld32(e + 28), n = ld16(e + 44), first = 0; memset(t.ls, 0, 0x40000);
        for (u32 i = 0; i < n; i++) { u8* q = e + ph + i * 32; if (ld32(q) != 1) continue; u32 va = ld32(q + 8), fs = ld32(q + 16); if (va < LS_IMAGE || va + fs > 0x40000 || o + ld32(q + 4) + fs > eboot.size()) break; memcpy(t.ls + va, &eboot[o + ld32(q + 4)], fs); if (!first) first = va; }
        if (const SpuProgram* p = first ? spu_find_program(t.ls + first) : nullptr; p && !strcmp(p->name, name)) { if (at) *at = o; return p; }
    }
    return nullptr;
}
static u32 flag_ts; static std::atomic<u32> flag_sleeps; static std::atomic<bool> flag_hold; // the taskset whose signalled set the waiters watch; waits that slept
static u32 flag_task_ext(SpuThread& s, u32 target) {
    u32 ret = spu_word0(s.c.r[0]) & kSpuLsMask, id = ls32(s, 0x27D4); Set b = bit_of(id);
    if (target != 0xA70 || spu_word0(s.c.r[3]) != 2) kz_fatal(nullptr, "flag test: branch to %05X with $3 = %u", target, spu_word0(s.c.r[3]));
    flag_sleeps++; while (flag_hold) std::this_thread::yield(); for (bool got = false; !got;) { line_update(flag_ts, [&](u8* l) { if (!any(set_load(l + T_SIGNALLED) & b)) return false; set_store(l + T_SIGNALLED, set_load(l + T_SIGNALLED) & ~b); got = true; return true; }); if (!got) std::this_thread::yield(); }
    s.c.r[3] = spu_pref(0); return ret;
}
static void test_flag3() {
    u32 s = spurs_new(2), ts = flag_ts = taskset_new(s, 8), f = galloc(128); const u32 W = 4, ROUNDS = 20000;
    CHECK(lib("_cellSpursEventFlagInitialize", 0, ts, f, 0, 2) == 0);                    // as Bink: on its taskset, cleared when taken, PPU to SPU
    SpuThread* t[W]; const SpuProgram* prog = nullptr;
    for (u32 k = 0; k < W; k++) {
        t[k] = spu_new("t"); prog = load_spu_elf(*t[k], "elf00"); if (!prog) { CHECK(false, "elf00 not found"); return; }
        SpuThread& x = *t[k]; ls_w32(x, 0x2FB8, LS_TASKSET); ls_w32(x, LS_TASKSET + 0xC4, 0xA70); ls_w32(x, LS_TASKSET + 0xD4, k + 1);
        st64(x.ls + LS_TASKSET + 0x98, 0x10001); ls_w32(x, LS_TASKSET + 0xAC, 1); st16(x.ls + 0x1E8, 0x544B); // a context save area whose pattern holds the stack; "TK"
        x.ext = flag_task_ext;
    }
    // elf00's wait: (flag, mask in local store, mode 0 any / 1 all, blocking); the bits it got replace the mask
    auto wait = [&](SpuThread& x, u16 mask, u32 mode, u32 block, u16& got) {
        st16(x.ls + 0x2F00, mask); x.c.r[0] = spu_pref(0xA78); x.c.r[1] = spu_pref(0x3FFB0); x.c.r[3] = _mm_set_epi64x((s64)f, 0);
        x.c.r[4] = spu_pref(0x2F00); x.c.r[5] = spu_pref(mode); x.c.r[6] = spu_pref(block);
        spu_run(x.c, *prog, LS_IMAGE, 0x12C48, 0xA78); got = ld16(x.ls + 0x2F00); return spu_word0(x.c.r[3]);
    };
    u16 got = 0;
    CHECK(wait(*t[0], 1, 0, 0, got) == (TASK_E | E_BUSY), "nothing set: a try fails");
    CHECK(lib("cellSpursEventFlagSet", f, 0x0F) == 0); CHECK(wait(*t[0], 0x11, 0, 1, got) == 0 && got == 1, "any: at once, %04X", got); CHECK(ld16(P(f)) == 0x0E, "taken bits are cleared");
    CHECK(wait(*t[0], 0x16, 1, 0, got) == (TASK_E | E_BUSY)); CHECK(wait(*t[0], 0x06, 1, 0, got) == 0 && got == 6 && ld16(P(f)) == 8);
    CHECK(lib("cellSpursEventFlagClear", f, 0xFFFF) == 0);
    { // a waiter that was given its bits but has not taken them yet gets no more: the second set stays in the flag
        flag_hold = true; std::thread w([&] { wait(*t[0], 3, 0, 1, got); }); while (ld16(P(f + 8)) != 0x8000) std::this_thread::yield();
        CHECK(lib("cellSpursEventFlagSet", f, 1) == 0); CHECK(lib("cellSpursEventFlagSet", f, 2) == 0);
        CHECK(ld16(P(f)) == 2 && ld16(P(f + 2)) == 0x8000 && ld16(P(f + 0x30)) == 1, "bits %04X, arrived %04X, received %04X", ld16(P(f)), ld16(P(f + 2)), ld16(P(f + 0x30)));
        flag_hold = false; w.join(); CHECK(got == 1 && !ld16(P(f + 8)) && !ld16(P(f + 2))); CHECK(wait(*t[0], 3, 0, 1, got) == 0 && got == 2 && !ld16(P(f)));
    }
    // W waiters on two bits each, any or all, against sets that come before, during and after they register; the all waiters get their bits one at a time
    std::atomic<u32> done[W] = {}; std::atomic<int> bad{ 0 }; std::vector<std::thread> th;
    for (u32 k = 0; k < W; k++) th.emplace_back([&, k] {
        for (u32 r = 0; r < ROUNDS; r++) { u16 m = (u16)(3 << 2 * k), got = 0; u32 e = wait(*t[k], m, k & 1, 1, got); if (e || got != m) { if (bad++ < 5) printf("  waiter %u round %u: %08X, got %04X\n", k, r, e, got); } done[k] = r + 1; }
    });
    watchdog({ f, ts }); double t0 = seconds();
    for (u32 r = 0; r < ROUNDS; r++) {
        progress++;
        for (u32 k = 0; k < W; k++) { u16 m = (u16)(3 << 2 * k); if (k & 1) { lib("cellSpursEventFlagSet", f, m & 0x5555); for (u32 i = r % 32; i--;) _mm_pause(); lib("cellSpursEventFlagSet", f, m & 0xAAAA); } else lib("cellSpursEventFlagSet", f, m); }
        for (u32 k = 0; k < W; k++) while (done[k] <= r) _mm_pause();
        if (ld16(P(f))) { if (bad++ < 5) printf("  round %u: bits %04X left\n", r, ld16(P(f))); lib("cellSpursEventFlagClear", f, 0xFFFF); }
    }
    for (auto& x : th) x.join();
    printf("  %u waits in %.0f ms, %u of them slept\n", W * ROUNDS, (seconds() - t0) * 1e3, flag_sleeps.load()); CHECK(flag_sleeps > W * ROUNDS / 10, "the waiters hardly ever slept");
    CHECK(!bad, "%d wrong", bad.load()); CHECK(!ld16(P(f + 8)) && !ld16(P(f + 2)), "slots left: used %04X, arrived %04X", ld16(P(f + 8)), ld16(P(f + 2)));
    { u32 g = galloc(128); CHECK(lib("_cellSpursEventFlagInitialize", 0, ts, g, 0, 1) == 0); CHECK(lib("cellSpursEventFlagSet", g, 1) == (TASK_E | E_PERM), "SPU to PPU: the PPU may not set"); }
    for (auto* x : t) spu_delete(x);
    CHECK(lib("cellSpursShutdownTaskset", ts) == 0); CHECK(lib("cellSpursJoinTaskset", ts) == 0); CHECK(lib("cellSpursFinalize", s) == 0);
}
// ---- 4d. Killzone 3's Havok: SPU code creates and joins tasks in a version 2 taskset (elf10 1C620 create, 1CEE0 try join). The taskset's workload has
// priority 0, so nothing runs: this checks the layout both sides agree on. That created tasks run, exit and are joined is seen in the game (elf11 tasks).
static u32 eboot_va(size_t off) { // address of an executable's file offset in guest memory
    u64 ph = ld64(&eboot[32]); for (u32 i = 0, n = ld16(&eboot[56]); i < n; i++) { u8* q = &eboot[ph + i * 56]; u64 o = ld64(q + 8), fs = ld64(q + 32); if (ld32(q) == 1 && off >= o && off < o + fs) return (u32)(ld64(q + 16) + off - o); }
    return 0;
}
// A task that ends while SPU code is still creating it (the game's halt at elf10 1CDD0 after 9 minutes): the creator is stopped right after it made
// the task pending; the task ends on another SPU, and a second creator that found the set full sweeps all 128 numbers with joins (elf10 1A060).
static u32 race_ts, race_stores; static int race_id; static u32 race_join[128]; static std::thread race_exit; static std::function<u32(u32)> race_sweep;
static void race_stored(SpuThread&, u32) {
    if (++race_stores != 2) return;                                                     // 1: the number taken, 2: the task made pending
    race_id = -1; for (u32 i = 0; i < 128; i++) if (ld8(P(race_ts + T2_TASK + i * 16 + 15)) == 1) race_id = (int)i;
    if (race_id < 0) return;
    race_exit = std::thread([] { task2_exit_record(race_ts, (u32)race_id, 0x5678); });  // its end, as the kernel on another SPU publishes it
    Sleep(50);
    std::thread sweep([] { for (u32 i = 0; i < 128; i++) race_join[i] = race_sweep(i); }); sweep.join();
}
static void test_tasks2() {
    u32 s = spurs_new(1), a = galloc(128), ts = galloc(T2_BYTES), elf11 = 0; SpuThread& x = *spu_new("t"); const SpuProgram* prog = load_spu_elf(x, "elf10");
    { SpuThread& y = *spu_new("e"); size_t o = 0; if (load_spu_elf(y, "elf11", &o)) elf11 = eboot_va(o); spu_delete(&y); } // a task for SPU code to create
    if (!prog || !elf11) { CHECK(false, "elf10 or elf11 not found"); return; }
    CHECK(lib("_cellSpursTasksetAttribute2Initialize", a, 1) == 0); memset(P(a + 16), 0, 8);            // priorities 0: never scheduled
    CHECK(lib("cellSpursCreateTaskset2", s, ts, a) == 0); CHECK(ld32(P(ts + T2_SIZE)) == T2_BYTES && ld32(P(ts + T2_FLAGS)) && ld32(P(ts + T2_FLAGS + 4)));
    st64(x.ls + LS_SPURS, s); ls_w32(x, 0x2FB8, LS_TASKSET); st16(x.ls + 0x1E8, 0x544B); x.ext = flag_task_ext; flag_ts = ts;
    auto call = [&](u32 pc, __m128i r3, u32 r4, __m128i r5, __m128i r6, u32 r7) {
        x.c.r[0] = spu_pref(0xA78); x.c.r[1] = spu_pref(0x3FFB0); x.c.r[3] = r3; x.c.r[4] = spu_pref(r4); x.c.r[5] = r5; x.c.r[6] = r6; x.c.r[7] = spu_pref(r7);
        spu_run(x.c, *prog, LS_IMAGE, pc, 0xA78); return spu_word0(x.c.r[3]);
    };
    auto t64 = [](u64 v) { return _mm_set_epi64x((s64)v, 0); };
    // created on the SPU: id, enabled and pending, ELF with its flag, record running, the creator done with it
    CHECK(call(0x1C620, t64(ts), 0x2F00, t64(elf11), _mm_set_epi32(1, 2, 3, 4), 0) == 0, "SPU create: %08X", spu_word0(x.c.r[3])); u32 id = ls32(x, 0x2F00);
    CHECK(id == 0 && any(set_load(P(ts + T_ENABLED)) & bit_of(id)) && any(set_load(P(ts + T_PENDING)) & bit_of(id)), "id %u", id);
    CHECK(ld64(P(ts + T_INFO + id * T_INFO_SIZE + 16)) == (elf11 | 4u) && ld32(P(ts + T_INFO + id * T_INFO_SIZE)) == 1, "ELF %llX", ld64(P(ts + T_INFO + id * T_INFO_SIZE + 16)));
    CHECK(ld8(P(ts + T2_TASK + id * 16 + 15)) == 0x11 && ld16(P(ts + 0x70)) == 1, "record %02X, count %u", ld8(P(ts + T2_TASK + id * 16 + 15)), ld16(P(ts + 0x70)));
    CHECK(call(0x1CEE0, t64(ts), id, spu_pref(0x2F10), spu_pref(0), 0) == (TASK_E | E_AGAIN), "SPU join of a running task: %08X", spu_word0(x.c.r[3]));
    // an exited one: its code; joined, its record cleared and its number free again
    st32(P(ts + T2_TASK + id * 16 + 8), 0x1234); st8(P(ts + T2_TASK + id * 16 + 15), 0x12);
    CHECK(call(0x1CEE0, t64(ts), id, spu_pref(0x2F10), spu_pref(0), 0) == 0 && ls32(x, 0x2F10) == 0x1234, "SPU join: %08X", spu_word0(x.c.r[3]));
    CHECK(!any(set_load(P(ts + T_ENABLED))) && !ld8(P(ts + T2_TASK + id * 16 + 15)) && ld16(P(ts + 0x70)) == 0, "enabled %llX, record %02X, count %u", set_load(P(ts + T_ENABLED)).hi, ld8(P(ts + T2_TASK + id * 16 + 15)), ld16(P(ts + 0x70)));
    { // the end of a task its creator is not done with waits for the creator: the sweep leaves it alone, the creator finds state 1 and does not halt
        SpuThread& y = *spu_new("sweeper"); load_spu_elf(y, "elf10"); st64(y.ls + LS_SPURS, s); ls_w32(y, 0x2FB8, LS_TASKSET); st16(y.ls + 0x1E8, 0x544B); y.ext = flag_task_ext;
        race_sweep = [&](u32 n) {
            y.c.r[0] = spu_pref(0xA78); y.c.r[1] = spu_pref(0x3FFB0); y.c.r[3] = t64(ts); y.c.r[4] = spu_pref(n); y.c.r[5] = spu_pref(0x2F10); y.c.r[6] = spu_pref(0); y.c.r[7] = spu_pref(0);
            spu_run(y.c, *prog, LS_IMAGE, 0x1CEE0, 0xA78); return spu_word0(y.c.r[3]);
        };
        race_ts = ts; race_stores = 0; x.watch_line = ts; x.line_stored = race_stored;
        CHECK(call(0x1C620, t64(ts), 0x2F00, t64(elf11), _mm_set_epi32(1, 2, 3, 4), 0) == 0, "SPU create: %08X", spu_word0(x.c.r[3]));
        x.watch_line = 0; x.line_stored = nullptr; u32 n = ls32(x, 0x2F00);
        CHECK(race_stores >= 2 && race_id == (int)n, "stores %u, task %d of %u", race_stores, race_id, n);
        if (race_exit.joinable()) race_exit.join();
        u32 stat = 0; for (u32 i = 0; i < 128; i++) stat += race_join[i] == (TASK_E | E_STAT); CHECK(stat == 128, "the sweep took %u numbers", 128 - stat);
        CHECK(ld8(P(ts + T2_TASK + n * 16 + 15)) == 0x12 && ld32(P(ts + T2_TASK + n * 16 + 8)) == 0x5678, "record %02X, code %X", ld8(P(ts + T2_TASK + n * 16 + 15)), ld32(P(ts + T2_TASK + n * 16 + 8)));
        CHECK(call(0x1CEE0, t64(ts), n, spu_pref(0x2F10), spu_pref(0), 0) == 0 && ls32(x, 0x2F10) == 0x5678, "SPU join: %08X", spu_word0(x.c.r[3]));
        CHECK(!any(set_load(P(ts + T_ENABLED))) && !ld8(P(ts + T2_TASK + n * 16 + 15)));
        spu_delete(&y);
    }
    // created on the PPU: the SPU leaves it alone
    u32 out = galloc(16), arg = galloc(16); CHECK(lib("cellSpursCreateTask2", ts, out, elf11, arg, 0) == 0 && ld32(P(out)) == 0);
    CHECK(call(0x1CEE0, t64(ts), 0, spu_pref(0x2F10), spu_pref(0), 0) == (TASK_E | E_STAT), "SPU join of a PPU task: %08X", spu_word0(x.c.r[3]));
    // a taskset without the version 2 fields is refused, as SPU code on the console would
    st32(P(ts + T2_SIZE), 0x1900); CHECK(call(0x1C620, t64(ts), 0x2F00, t64(elf11), spu_pref(0), 0) == (TASK_E | E_PERM)); st32(P(ts + T2_SIZE), T2_BYTES);
    // PPU joins (cellSpursJoinTask2, TryJoinTask2): a number without a task returns at once; a running task is busy; an ended one gives its code once
    const u32 code = galloc(16), rec0 = ts + T2_TASK;
    CHECK(lib("cellSpursTryJoinTask2", ts, 5, code) == (TASK_E | E_SRCH) && lib("cellSpursJoinTask2", ts, 5, code) == (TASK_E | E_SRCH), "join of a number without a task");
    CHECK(lib("cellSpursTryJoinTask2", ts, 0, code) == (TASK_E | E_BUSY), "try join of a running task");
    task2_exit_record(ts, 0, 0x77); CHECK(ld8(P(rec0 + 15)) == 0x12);
    st32(P(code), 0); CHECK(lib("cellSpursJoinTask2", ts, 0, code) == 0 && ld32(P(code)) == 0x77, "join of an ended task: code %X", ld32(P(code)));
    CHECK(!any(set_load(P(ts + T_ENABLED))) && !ld8(P(rec0 + 15)), "after the join: enabled %llX, record %02X", set_load(P(ts + T_ENABLED)).hi, ld8(P(rec0 + 15)));
    CHECK(lib("cellSpursJoinTask2", ts, 0, code) == (TASK_E | E_SRCH), "a second join");
    { // Havok's teardown (sub_0090C444): every number from 0 to 127 is joined, then the taskset destroyed. Task 0 has ended, task 1 ends while the joins wait for it.
        CHECK(lib("cellSpursCreateTask2", ts, out, elf11, arg, 0) == 0 && ld32(P(out)) == 0); CHECK(lib("cellSpursCreateTask2", ts, out, elf11, arg, 0) == 0 && ld32(P(out)) == 1);
        task2_exit_record(ts, 0, 0x10); std::thread late([&] { Sleep(30); task2_exit_record(ts, 1, 0x11); });
        u32 res[128], codes[128]; const u64 t0 = GetTickCount64(); const u32 c2 = galloc(16);
        for (u32 i = 0; i < 128; i++) { st32(P(c2), 0xFFFF); res[i] = lib("cellSpursJoinTask2", ts, i, c2); codes[i] = ld32(P(c2)); }
        late.join(); u32 srch = 0; for (u32 i = 2; i < 128; i++) srch += res[i] == (TASK_E | E_SRCH);
        CHECK(res[0] == 0 && codes[0] == 0x10 && res[1] == 0 && codes[1] == 0x11 && srch == 126, "joins: %08X %X, %08X %X, %u SRCH", res[0], codes[0], res[1], codes[1], srch);
        CHECK(GetTickCount64() - t0 < 2000, "the joins took %llu ms", GetTickCount64() - t0);
    }
    const u32 f0 = ld32(P(ts + T2_FLAGS)); spu_delete(&x);
    CHECK(lib("cellSpursDestroyTaskset2", ts) == 0); u32 wid; CHECK(!taskset_inst(ts, wid), "the workload is still there");
    CHECK(lv2_event_flag_destroy(f0) == ESRCH_, "its event flag is still there"); CHECK(lib("cellSpursDestroyTaskset2", ts) == (TASK_E | E_STAT));
    CHECK(lib("cellSpursFinalize", s) == 0);
}
static void test_inflate3() { u32 s = spurs_new(4); run_inflate3(s, 6, 6, 5000); run_inflate3(s, 1, 2, 20000); CHECK(lib("cellSpursFinalize", s) == 0); }

// ---- 5. WWS job manager: engine code builds and adds jobs, policy0 and wws22 run on the workers. wws22 writes a word when it runs.
static void run_jobs(u32 s, u32 ROUNDS, bool shared) {
    const u32 LISTS = 3, JOBS = 500; u32 prio = galloc(16), code = galloc(16), out = galloc(LISTS * JOBS * 4), info = galloc(64), pool = galloc(LISTS * JOBS * 384), lists[LISTS]; memset(P(prio), 8, 6);
    guest(0x3CCAE8, code, 0xD81900, 0x310, 0);                                          // code reference
    for (u32 i = 0; i < LISTS; i++) {
        u32 entries = 0x400, size = (entries * 8 + 0x107) & ~0x7Fu, o = lists[i] = galloc(64);
        guest(0x3CC580, o, galloc(size), size, 0xBD9478); guest(0x3C9D28, o, s, prio, 5, 0x10, 0); // list, then its workload
    }
    watchdog({ lists[0], ld32(P(lists[0])), s });
    double t0 = seconds(), worst = 0;
    for (u32 r = 0; r < ROUNDS; r++) {
        memset(P(out), 0, LISTS * JOBS * 4); double a = seconds(); u32 used = 0;
        for (u32 i = 0; i < LISTS; i++) { progress++; guest(0x3CB818, lists[i]); guest(0x3CC3B0, lists[i]); } // restart the list, as the engine does before filling it
        for (u32 j = 0; j < JOBS; j++) for (u32 i = 0; i < LISTS; i++) {
            u32 b = pool + used, buf = b + 128, user = b + 32, cmd = b + 48, id = b + 64, ea = out + (j * LISTS + i) * 4;
            st32(P(user), ea); st32(P(user + 4), (r + 1) * 1000000 + j * LISTS + i);
            guest(0x7A8400, b, buf, 0x100); guest(0x7A8440, b); u32 pages = (u32)guest(0x3CC7D0, code);
            guest(0x7A8468, b, 0, 1, 0x10, pages); guest(0x7A8730, b, 0, 0, code, 2); guest(0x7A8610, b, 1); guest(0x7A8698, b, 0, 0); guest(0x7A86E0, b, user, 0x10); guest(0x7A8640, cmd, b);
            guest(0x3CBFA8, id, lists[i], ld64(P(cmd)), 8); used += 384;
        }
        for (u32 i = 0; i < LISTS; i++) for (;;) { // the engine's test for "all done": ready count zero, and after that contention zero
            u32 w = ld32(P(lists[i] + 8)); lib("cellSpursGetWorkloadInfo", s, w, info); if (ld8(P(info + 0x23))) continue; lib("cellSpursGetWorkloadInfo", s, w, info); if (!ld8(P(info + 0x20))) break;
        }
        worst = std::max(worst, seconds() - a); u32 bad = 0; for (u32 k = 0; k < LISTS * JOBS; k++) bad += ld32(P(out + k * 4)) != (r + 1) * 1000000 + k; CHECK(!bad, "round %u: %u jobs missing", r, bad);
    }
    double t = seconds() - t0; Inst* in = find_inst(s); printf("  %llu jobs, %.2f us each including the PPU side\n", in->jobs.load(), t / (LISTS * JOBS * ROUNDS) * 1e6);
    CHECK(in->jobs == LISTS * JOBS * ROUNDS, "%llu", in->jobs.load());
    if (!shared) { Sleep(50); double cpu = cpu_seconds(); Sleep(1000); cpu = cpu_seconds() - cpu; printf("  idle: %.0f ms CPU per second\n", cpu * 1e3); CHECK(cpu < 0.05, "workers do not idle"); }
    for (u32 i = 0; i < LISTS; i++) guest(0x3C9B00, lists[i]);                           // shutdown, wait, remove
}
static void test_jobs() { u32 s = spurs_new(5); run_jobs(s, 40, false); CHECK(lib("cellSpursFinalize", s) == 0); }
// A list is only reported as done when the lists whose jobs add jobs to it are done as well: the engine empties it after that answer (K2XPC's issue 70, docs/STATUS.md).
static void test_fed() {
    u32 s = spurs_new(2), prio = galloc(16), info = galloc(64), name = galloc(16), id[3], lists[3]; memset(P(prio), 8, 6); memcpy(P(name), "jm_test", 8);
    for (u32 i = 0; i < 3; i++) { u32 o = lists[i] = galloc(64); guest(0xA909A8, o, galloc(0x2180), 0x2180, name); guest(0xA8F758, o, s, prio, 5, 0x10, 0); id[i] = ld32(P(o + 8)); }
    Inst* in = find_inst(s); const u32 A = id[0], B = id[1], C = id[2];
    auto cont = [&](u32 w) { CHECK(lib("cellSpursGetWorkloadInfo", s, w, info) == 0); return (u32)ld8(P(info + 0x20)); };
    auto idle = [&] { for (int i = 0; i < 2000; i++) { bool busy = false; { std::lock_guard l(in->m); for (u32 w : id) busy |= in->w[w].cont || ld8(P(s + w)); } if (!busy) return true; Sleep(1); } return false; };
    auto busy = [&](u32 w, int n) { std::lock_guard l(in->m); in->w[w].cont += n; };        // as if an SPU ran it
    CHECK(lib("cellSpursReadyCountStore", s, C, 1) == 0); CHECK(idle()); SpuThread* ran = nullptr; for (auto& w : in->workers) if (w->spu->line_stored) ran = w->spu; CHECK(ran); if (!ran) return;
    busy(B, 1); CHECK(cont(A) == 0, "nobody has added anything to A yet"); busy(B, -1);
    Worker me; me.in = in; me.wid = (int)B; SpuThread* t = spu_new("test"); t->owner = &me; t->watch_line = s; t->line_stored = ran->line_stored;
    mfc(*t, 0xD0, 0x80, s, 128, 0); CHECK(spu_rdch(t->c, 27) == 4); t->ls[0x80 + A] = 1; mfc(*t, 0xB4, 0x80, s, 128, 0); CHECK(spu_rdch(t->c, 27) == 0); // a job of B adds one to A
    CHECK(idle()); CHECK(cont(A) == 0); CHECK(cont(B) == 0);
    busy(B, 1); CHECK(cont(A) == 1, "B still runs"); CHECK(cont(C) == 0, "nothing adds to C"); busy(B, -1); CHECK(cont(A) == 0, "B is done");
    busy(A, 1); CHECK(cont(B) == 0, "it does not go the other way"); busy(A, -1);
    double a = seconds(); busy(B, 1); while (cont(A) && seconds() - a < 5) {} a = seconds() - a; CHECK(a > 1.9 && a < 3, "gives up after %.1f s", a); busy(B, -1); CHECK(cont(A) == 0);
    busy(B, 1); CHECK(cont(A) == 1, "and waits again the next time"); busy(B, -1);
    guest(0xA8F698, lists[1]); CHECK(!in->fed_by[A], "a removed list feeds nobody"); guest(0xA8F698, lists[0]); guest(0xA8F698, lists[2]); spu_delete(t);
    CHECK(lib("cellSpursFinalize", s) == 0);
}
// Jobs and waiting tasks compete for the same SPUs, so the job manager has to give SPUs up at its polls and take them back.
static void test_mixed() {
    u32 s = spurs_new(3); 
    on_guest_threads({ [=] { run_inflate(s, 6, 30, 0, false); }, [=] { run_jobs(s, 400, true); } });
    CHECK(lib("cellSpursFinalize", s) == 0);
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    setvbuf(stdout, nullptr, _IONBF, 0); data_file = argv[2]; FILE* f = fopen(argv[1], "rb"); if (!f) return 2;
    _fseeki64(f, 0, SEEK_END); std::vector<u8> elf((size_t)_ftelli64(f)); rewind(f); fread(elf.data(), 1, elf.size(), f); fclose(f);
    eboot = elf; mem_init(); u64 ph = ld64(&elf[32]);
    for (u32 i = 0, n = ld16(&elf[56]); i < n; i++) { u8* p = &elf[ph + i * 56]; u32 va = (u32)ld64(p + 16), msz = (u32)ld64(p + 40); if (ld32(p) == 1 && msz) { mem_commit(va, msz); memcpy(g_mem + va, &elf[ld64(p + 8)], (u32)ld64(p + 32)); } }
    if (const char* e = kz_game_attach(nullptr)) { printf("%s\n", e); return 2; } // the game code is linked in
    kz_func_table[(HOOK - kz_text_begin) / 4] = hook; heap_at = mem_alloc(64 << 20, 0x10000); heap_end = heap_at + (64 << 20);
    toc = ld32(P((u32)ld64(&elf[24]) + 4));
    struct { const char* name; void (*fn)(); bool guest; u32 game = 0; } tests[] = { { "rules", test_rules }, { "atomics", test_atomics }, { "handover", test_handover }, { "dma", test_dma }, { "lockline", test_lockline },
        { "inflate", test_inflate, true, K2 }, { "jobs", test_jobs, true, K2 }, { "mixed", test_mixed, true, K2 }, { "fed", test_fed, true, K3 }, { "inflate3", test_inflate3, true, K3 }, { "flag3", test_flag3, true, K3 }, { "tasks2", test_tasks2, true, K3 } };
    for (auto& t : tests) { if (argc > 3 && strcmp(argv[3], t.name)) continue; if (t.game && t.game != toc) { printf("%s: skipped, it calls the other game's code\n", t.name); continue; } int before = failures; double a = seconds(); printf("%s\n", t.name); if (t.guest) on_guest_threads({ t.fn }); else t.fn(); printf("  %s, %.1f s\n", failures == before ? "ok" : "FAILED", seconds() - a); }
    printf("%d checks, %d failed\n", checks.load(), failures); fflush(stdout); TerminateProcess(GetCurrentProcess(), failures ? 1 : 0);
}
