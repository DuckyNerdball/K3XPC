#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "watch.h"
#include "../runtime.h"
#include <algorithm>
#include <condition_variable>
#include <mutex>

std::atomic<u64> spu_flushes{ 0 };                                    // counted in spu.cpp, shown with KZ_PROTECT_LOG
namespace rsx {
std::atomic<u32> watch_epoch{ 1 }, watch_waiting{ 0 }; std::atomic<u64> stat_write_faults{ 0 }, stat_read_faults{ 0 };
enum : u8 { FREE, ARMED, GPU };                                        // no protection, write-protected, no access
static constexpr u32 PAGES = 1u << 20, HOT = 6, GROUP = 16;            // a write fault opens its whole 64 KB group
static u8 state[PAGES], heat[PAGES]; static std::atomic<u32> gen[PAGES];
static std::atomic<u32> heat_lo{ PAGES }, heat_hi{ 0 };              // the pages that may have heat (watch_fade)
static u8 strikes[PAGES];                                               // how often a page became hot: its heat fades more slowly each time
static SRWLOCK lock = SRWLOCK_INIT; static CONDITION_VARIABLE served = CONDITION_VARIABLE_INIT; static u32 wanted[64]; static DWORD queue_thread; static void (*flush)(u32); static bool (*holds_texel)(u32); static u32 opened[8], opened_n;
struct Guard { Guard() { AcquireSRWLockExclusive(&lock); } ~Guard() { ReleaseSRWLockExclusive(&lock); } };

std::atomic<u64> stat_protects{ 0 }, stat_protect_pages{ 0 };
static void protect(u32 p, u32 n, DWORD how) { // every call interrupts all processors that run the game and empties their address caches
    stat_protects.fetch_add(1, std::memory_order_relaxed); stat_protect_pages.fetch_add(n, std::memory_order_relaxed);
    if (static const bool log = getenv("KZ_PROTECT_LOG") != nullptr; log) { static std::atomic<u32> k; if (const u32 i = k++; i % 97 == 0 && i < 97 * 400) kz_log("protect: %08X +%u pages -> %s", p << 12, n, how == PAGE_READONLY ? "read-only" : how == PAGE_NOACCESS ? "none" : "all"); }
    DWORD old; if (VirtualProtect(g_mem + ((u64)p << 12), (u64)n << 12, how, &old)) return;
    for (u64 a = (u64)p << 12, end = a + ((u64)n << 12); a < end;) { // the range may cross views of shared memory, which are protected one by one
        MEMORY_BASIC_INFORMATION m; if (!VirtualQuery(g_mem + a, &m, sizeof m)) kz_fatal(nullptr, "gpu: cannot query %08llX", a);
        u64 e = std::min<u64>((u8*)m.BaseAddress - g_mem + m.RegionSize, end); if (m.State != MEM_COMMIT || !VirtualProtect(g_mem + a, e - a, how, &old)) kz_fatal(nullptr, "gpu: cannot change the protection of %08llX, %llX bytes (state %lX, protection %lX, error %lu)", a, e - a, m.State, m.Protect, GetLastError());
        a = e;
    }
}
// Shared memory objects (runtime.cpp, section_map) can be mapped at several addresses, and protection covers only one of them. Their
// pages are never write-protected; the content is compared instead.
static bool shared(u32 p) { return p >= 0x30000000u >> 12 && p < 0xC0000000u >> 12; }
// Applies f(first, count) to each run of pages for which want(page) holds.
template <class W, class F> static void runs(u32 a, u32 e, W want, F f) { for (u32 p = a; p < e;) { if (!want(p)) { p++; continue; } u32 q = p; while (q < e && want(q)) q++; f(p, q - p); p = q; } }
static void bump(u32 p) { gen[p].fetch_add(1, std::memory_order_relaxed); watch_epoch.fetch_add(1, std::memory_order_release); }

#ifdef _WIN32
static u64 exe_base() { return (u64)GetModuleHandleW(nullptr); }
#else
extern "C" const char __executable_start; static u64 exe_base() { return (u64)&__executable_start; }
#endif
static LONG CALLBACK on_fault(EXCEPTION_POINTERS* x) {
    auto& r = *x->ExceptionRecord; if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    u64 a = r.ExceptionInformation[1] - (u64)g_mem; if (a >= 1ull << 32 || r.ExceptionInformation[0] > 1) return EXCEPTION_CONTINUE_SEARCH;
    u32 p = (u32)(a >> 12); bool write = r.ExceptionInformation[0] == 1; DWORD err = GetLastError(); Guard g;
    if (state[p] == GPU) {
        stat_read_faults++;
        if (GetCurrentThreadId() == queue_thread) {
            // Commands, labels and small data may share a page with a surface. The page is opened for this access and closed again soon after.
            // A texel itself must never be read here: its newest value is on the GPU.
            u64 at = (u64)r.ExceptionAddress - exe_base(); if (holds_texel && holds_texel((u32)a)) kz_fatal(nullptr, "gpu: the renderer touched %08llX while the GPU owns it (%s at kz2+%llX)", a, write ? "write" : "read", at);
            static std::atomic<u32> n; if (++n <= 12 || n % 10000 == 0) kz_log("gpu: the queue thread %s %08llX next to a surface in the same page (kz2+%llX, time %u)", write ? "writes" : "reads", a, at, n.load());
            if (opened_n == 8) kz_fatal(nullptr, "gpu: too many open pages"); protect(p, 1, PAGE_READWRITE); opened[opened_n++] = p; if (write) bump(p); SetLastError(err); return EXCEPTION_CONTINUE_EXECUTION;
        }
        for (u32& w : wanted) if (!w) { w = p; break; }                // full: the loop below asks again
        watch_waiting++; while (state[p] == GPU) { bool late = !SleepConditionVariableSRW(&served, &lock, 100, 0); if (late && state[p] == GPU && std::find(wanted, std::end(wanted), p) == std::end(wanted)) for (u32& w : wanted) if (!w) { w = p; break; } } watch_waiting--;
        SetLastError(err); return EXCEPTION_CONTINUE_EXECUTION;        // a write faults again if the page is now write-protected
    }
    if (state[p] == ARMED && write) {
        if (static const auto wl = [] { u32 a = 0, b = 0; if (const char* e = getenv("KZ_WATCH_LOG")) sscanf(e, "%x,%x", &a, &b); return std::pair{ a, b }; }(); wl.second && (u32)a >= wl.first && (u32)a < wl.second) { // tests: who writes these pages
            static std::atomic<u32> n; PWSTR name = nullptr; GetThreadDescription(GetCurrentThread(), &name); if (++n <= 40 || n % 500 == 0) kz_log("gpu: write to watched %08llX by thread %ls (host %llX), time %u", a, name ? name : L"?", (u64)r.ExceptionAddress, n.load()); LocalFree(name); }
        stat_write_faults++; if (heat[p] < 255) heat[p]++; if (heat[p] == HOT && strikes[p] < 7) strikes[p]++; if (p < heat_lo.load(std::memory_order_relaxed)) heat_lo = p; if (p >= heat_hi.load(std::memory_order_relaxed)) heat_hi = p + 1; /* under the lock */ u32 b = p & ~(GROUP - 1);
        runs(b, b + GROUP, [](u32 q) { return state[q] == ARMED; }, [](u32 q, u32 n) { protect(q, n, PAGE_READWRITE); for (u32 k = q; k < q + n; k++) { state[k] = FREE; bump(k); } });
        SetLastError(err); return EXCEPTION_CONTINUE_EXECUTION;
    }
    // Another thread may have opened the page between the fault and the lock.
    MEMORY_BASIC_INFORMATION m; if (VirtualQuery(g_mem + a, &m, sizeof m) && m.State == MEM_COMMIT && (m.Protect == PAGE_READWRITE || (!write && m.Protect == PAGE_READONLY))) { SetLastError(err); return EXCEPTION_CONTINUE_EXECUTION; }
    return EXCEPTION_CONTINUE_SEARCH;
}
void watch_reclose() { if (!opened_n) return; Guard g; for (u32 i = 0; i < opened_n; i++) if (state[opened[i]] == GPU) protect(opened[i], 1, PAGE_NOACCESS); opened_n = 0; }
void watch_init(void (*f)(u32), bool (*h)(u32)) { static bool once; flush = f; holds_texel = h; queue_thread = 0; if (!once) AddVectoredExceptionHandler(1, on_fault); once = true; }

static void span(u32 ea, u32 size, u32& a, u32& e) { a = ea >> 12; e = (u32)(((u64)ea + size + 4095) >> 12); }
u64 watch_sum(u32 ea, u32 size, bool arm, bool& hot) {
    u32 a, e; span(ea, size, a, e); u64 s = 0; hot = false;
    if (arm) { Guard g; runs(a, e, [](u32 p) { return state[p] == FREE && heat[p] < HOT && !shared(p); }, [](u32 p, u32 n) { protect(p, n, PAGE_READONLY); memset(state + p, ARMED, n); }); }
    for (u32 p = a; p < e; p++) { s += gen[p].load(std::memory_order_relaxed); hot |= state[p] == FREE; }
    return s;
}
void watch_wake() { WakeAllConditionVariable(&served); }
void watch_cool(u32 ea, u32 size) { u32 a, e; span(ea, size, a, e); Guard g; memset(heat + a, 0, e - a); }
// A page counted as changing all the time for good once it had been written six times, however long ago: after some minutes of play that was most of Killzone 3's texture pool, and every
// texture in it was compared with its bytes at each use, megabytes per frame. Once in a while the count is halved (at most to the limit): a page that is no longer written is protected
// again and costs nothing, one that still is gets there again after three writes. Each time a page gets there, its count waits twice as long for the next halving (up to 128 rounds), so
// that memory which really is written in every frame (1450 pages in Killzone 3: light probes and the like) costs a fault only every few minutes.
void watch_fade() {
    static const bool on = [] { const char* e = getenv("KZ_WATCH_FADE"); return !e || *e != '0'; }(); if (!on) return;
    Guard g; const u32 a = heat_lo.exchange(PAGES), e = heat_hi.exchange(0); u32 lo = PAGES, hi = 0; static u32 round; round++;
    for (u32 p = a; p < e; p++) if (heat[p]) { if (!(round & ((1u << strikes[p]) - 1))) heat[p] = (u8)(std::min<u32>(heat[p], 2 * HOT) / 2); if (heat[p]) { lo = std::min(lo, p); hi = p + 1; } }
    if (hi) { u32 x = heat_lo.load(); while (lo < x && !heat_lo.compare_exchange_weak(x, lo)) {} x = heat_hi.load(); while (hi > x && !heat_hi.compare_exchange_weak(x, hi)) {} }
}
u32 watch_gen(u32 ea) { return gen[ea >> 12].load(std::memory_order_relaxed); }
bool watch_arm(u32 ea, u32 size) {
    u32 a, e; span(ea, size, a, e); bool all = true; for (u32 p = a; p < e; p++) all &= state[p] == ARMED;
    if (all) return true;
    bool hot; watch_sum(ea, size, true, hot); return !hot;
}
void chores_before_write(u32 ea, u32 size);                          // vk.cpp: copies that were put off have to read what was there
void watch_gpu_owned(u32 ea, u32 size) { chores_before_write(ea, size); u32 a, e; span(ea, size, a, e); Guard g; runs(a, e, [](u32 p) { return state[p] != GPU; }, [](u32 p, u32 n) { protect(p, n, PAGE_NOACCESS); for (u32 k = p; k < p + n; k++) { state[k] = GPU; bump(k); } }); }
void watch_guest_owned(u32 ea, u32 size, bool ro) { u32 a, e; span(ea, size, a, e); { Guard g; runs(a, e, [&](u32 p) { return state[p] != (ro ? ARMED : FREE); }, [&](u32 p, u32 n) { protect(p, n, ro ? PAGE_READONLY : PAGE_READWRITE); memset(state + p, ro ? ARMED : FREE, n); }); } WakeAllConditionVariable(&served); }
bool watch_is_gpu_owned(u32 ea, u32 size) { u32 a, e; span(ea, size, a, e); for (u32 p = a; p < e; p++) if (state[p] == GPU) return true; return false; }
void watch_write_begin(u32 ea, u32 size) { chores_before_write(ea, size); u32 a, e; span(ea, size, a, e); Guard g; runs(a, e, [](u32 p) { return state[p] != FREE; }, [](u32 p, u32 n) { protect(p, n, PAGE_READWRITE); memset(state + p, FREE, n); }); for (u32 p = a; p < e; p++) bump(p); }
void watch_write_aside(u32 ea, u32 size) { chores_before_write(ea, size); u32 a, e; span(ea, size, a, e); Guard g; runs(a, e, [](u32 p) { return state[p] == GPU; }, [](u32 p, u32 n) { protect(p, n, PAGE_READWRITE); memset(state + p, FREE, n); }); for (u32 p = a; p < e; p++) bump(p); }
void watch_discard(u32 ea, u32 size) { u32 a, e; span(ea, size, a, e); Guard g; for (u32 p = a; p < e; p++) { state[p] = FREE; heat[p] = 0; bump(p); } } // the pages come back unprotected and zeroed
void watch_service() {
    queue_thread = GetCurrentThreadId(); watch_reclose(); if (!watch_waiting.load(std::memory_order_acquire)) return;
    u32 w[64]; { Guard g; memcpy(w, wanted, sizeof w); memset(wanted, 0, sizeof wanted); }
    for (u32 p : w) if (p && state[p] == GPU) flush(p << 12);           // watch_guest_owned wakes them, now or when the copy arrives
}
u64 hash_bytes(const void* d, size_t n) {
    const u8* p = (const u8*)d; u64 h[4] = { n, n ^ 0x9E3779B97F4A7C15ull, n * 3, ~(u64)n }, w[4];
    auto mix = [](u64 a, u64 b) { unsigned long long hi; u64 lo = _umul128(a ^ 0xA0761D6478BD642Full, b ^ 0xE7037ED1A0B428DBull, &hi); return lo ^ hi; };
    for (; n >= 64; n -= 64, p += 64) for (int k = 0; k < 4; k++) { u64 v[2]; memcpy(v, p + k * 16, 16); h[k] = mix(h[k] ^ v[0], v[1]) + k; }
    if (n) { u8 t[64]{}; memcpy(t, p, n); for (int k = 0; k < 4; k++) { memcpy(w, t + k * 16, 16); h[k] = mix(h[k] ^ w[0], w[1]) + k; } }
    return mix(h[0] ^ h[1], h[2] ^ h[3]) ^ h[3];
}
}
