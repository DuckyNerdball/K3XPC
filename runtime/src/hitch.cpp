// Tests only, KZ_HITCH=FILE[,MS]: why was a frame long? A thread looks every 0.25 ms at what the engine's main thread (the game's own call stack) and the thread that reads the
// command queue (ours) are doing, and keeps the looks of frames that took more than MS (default 12) and half as long again as usual. build/hitch.py FILE names the functions.
// That itself makes frames long on slow cores (a thread is stopped for each look). KZ_HITCH_LIGHT=1: only the main thread, every ms, and only once its frame already lasts MS / 2.
#include "runtime.h"
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>
#include <string>
u64 gcm_time_ns(); GuestThread* thread_main(); GuestThread* thread_named(const char* name); u64 gcm_flips();
#ifndef _WIN32 // there perf looks into threads; only the sums for the log
void hitch_job_starts(const char*, u32, u64) {} void hitch_job(const char*, u32, u64) {} void hitch_frame(int) {} std::atomic<u64> hitch_all{ 0 }; extern u64 queue_waited[4];
void hitch_wait(const char* what, u32, u64 since) { if (since) queue_waited[*what == 'c' ? 0 : *what == 'l' ? 1 : *what == 'j' ? 2 : 3] += gcm_time_ns() - since; }
#else
namespace {
struct Look { u64 t; u64 rip[10]; u32 lr[14]; };
struct Lane { const char* name; HANDLE h = nullptr; std::vector<Look> ring; size_t at = 0; std::atomic<u64> from{ 0 }, to{ 0 }; u64 last = 0; double usual = 0; bool guest = false; GuestThread* game = nullptr; };
Lane lanes[3] = { { "main" }, { "queue" }, { "loader" } }; bool on = false, light = false; double least = 12; FILE* out = nullptr;
void unwind(CONTEXT& c, u64* pc, int n) {
    for (int i = 0; i < n; i++) { DWORD64 base; auto* f = RtlLookupFunctionEntry(c.Rip, &base, nullptr); __try { if (f) { void* h; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &h, &est, nullptr); } else { c.Rip = *(u64*)c.Rsp; c.Rsp += 8; } } __except (1) { return; } if (!c.Rip) return; pc[i] = c.Rip; }
}
void look(Lane& l) {
    if (!l.h || SuspendThread(l.h) == (DWORD)-1) return;
    alignas(16) CONTEXT c{}; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER; Look& s = l.ring[l.at % l.ring.size()]; s = {}; s.t = gcm_time_ns();
    if (GetThreadContext(l.h, &c)) {
        s.rip[0] = c.Rip;
        if (l.guest) { GuestThread* g = l.game; s.lr[0] = (u32)g->ctx.lr; u32 sp = (u32)g->ctx.r[1]; for (int i = 1; i < 14; i++) { if (sp < 0x10000 || sp & 15 || sp >= 0xE0000000u) break; const u32 up = (u32)ld64(g_mem + sp); if (up <= sp || up - sp > 0x100000) break; s.lr[i] = (u32)ld64(g_mem + up + 16); sp = up; } }
        unwind(c, s.rip + 1, l.guest ? 4 : 9);
    }
    ResumeThread(l.h); l.at++;
}
struct Wait { const char* what; u32 at; u64 from, to; } waits[4096]; std::atomic<u32> waits_n{ 0 }; // the queue's
struct Job { std::atomic<const char*> what; u32 spu; u64 from, to; } jobs[32768]; std::atomic<u32> jobs_n{ 0 }; // what the SPUs ran
struct Running { std::atomic<const char*> what{ nullptr }; std::atomic<u64> from{ 0 }; std::atomic<u32> tid{ 0 }; } running[64]; // and what they are still at
void look_stuck(u64 now) { // a job that has run for 40 ms: where its thread stands (light only)
    for (u32 i = 0; i < 64; i++) { const char* w = running[i].what; const u64 f = running[i].from; if (!w || !f || now < f + 40000000) continue;
        const u32 tid = running[i].tid; HANDLE h = OpenThread(THREAD_ALL_ACCESS, FALSE, tid); if (!h) continue; alignas(16) CONTEXT c{}; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER; u64 pc[12]{};
        if (SuspendThread(h) != (DWORD)-1) { if (GetThreadContext(h, &c)) { pc[0] = c.Rip; unwind(c, pc + 1, 11); } ResumeThread(h); } CloseHandle(h);
        fprintf(out, "@@ %s spu %u thread %u for %.0f ms |", w, i, tid, (now - f) / 1e6); for (u64 v : pc) if (v) fprintf(out, " %llX", (unsigned long long)v); fputc('\n', out); }
}
void write(Lane& l, u64 a, u64 b) {
    fprintf(out, "== %s %llu %llu flip %llu\n", l.name, (unsigned long long)a, (unsigned long long)b, (unsigned long long)gcm_flips());
    if (&l == lanes + 1) for (u32 n = waits_n, i = n > 4096 ? n - 4096 : 0; i < n; i++) { const Wait& w = waits[i % 4096]; if (w.to > a && w.from < b && w.to - w.from > 300000) fprintf(out, "-- %.2f..%.2f %s %08X\n", ((double)w.from - (double)a) / 1e6, ((double)w.to - (double)a) / 1e6, w.what, w.at); }
    if (&l == lanes + 1) for (u32 n = jobs_n, i = n > 32768 ? n - 32768 : 0; i < n; i++) { const Job& w = jobs[i % 32768]; if (w.what && w.to > a && w.from < b && w.to - w.from > 100000) fprintf(out, "++ %.2f %.2f %u %s\n", ((double)w.from - (double)a) / 1e6, ((double)w.to - (double)a) / 1e6, w.spu, w.what.load()); }
    if (&l == lanes + 1) for (u32 i = 0; i < 64; i++) if (const char* w = running[i].what; w && running[i].from < b) fprintf(out, "++ %.2f %.2f %u %s..\n", ((double)running[i].from - (double)a) / 1e6, ((double)b - (double)a) / 1e6, i, w);
    for (size_t i = l.at > l.ring.size() ? l.at - l.ring.size() : 0; i < l.at; i++) { const Look& s = l.ring[i % l.ring.size()]; if (s.t < a || s.t > b) continue;
        fprintf(out, "%.2f |", (s.t - a) / 1e6); for (u32 v : s.lr) if (v) fprintf(out, " %X", v); fprintf(out, " |"); for (u64 v : s.rip) if (v) fprintf(out, " %llX", (unsigned long long)v); fputc('\n', out); }
    fflush(out);
}
const int started = [] {
    const char* e = getenv("KZ_HITCH"); if (!e) return 0;
    std::string f = e; if (const size_t c = f.find(','); c != std::string::npos) { least = atof(f.c_str() + c + 1); f.resize(c); }
    light = getenv("KZ_HITCH_LIGHT") != nullptr; out = fopen(f.c_str(), "w"); if (!out) return 0; on = true; lanes[0].guest = lanes[2].guest = true; for (auto& l : lanes) l.ring.resize(24000);
    std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); fprintf(out, "exe %llX dll %llX\n", (unsigned long long)(uintptr_t)GetModuleHandleW(nullptr), (unsigned long long)(uintptr_t)GetModuleHandleW(L"" KZ_GAME_MODULE_FILE));
        for (u64 t = gcm_time_ns();;) {
            if (light) { sleep_us(1000); Lane& l = lanes[0]; const u64 since = l.last; t = gcm_time_ns(); if (since && t > since && (t - since) / 1e6 > least / 2) { look(l); static u64 stuck; if (t - stuck > 10000000 && (t - since) / 1e6 > 40) { stuck = t; look_stuck(t); } } if (const u64 b = l.to.exchange(0)) write(l, l.from, b); if (l.h) continue; }
            else while (gcm_time_ns() - t < 250000) YieldProcessor(); t = gcm_time_ns();
            if (!lanes[0].h) if (GuestThread* g = thread_main(); g && g->handle) { lanes[0].game = g; lanes[0].h = (HANDLE)g->handle; }
            if (static u32 n; !lanes[2].h && ++n % 4000 == 0) if (GuestThread* g = thread_named("Asset Streaming Thread"); g && g->handle) { lanes[2].game = g; lanes[2].h = (HANDLE)g->handle; }
            if (!light) for (auto& l : lanes) { look(l); if (const u64 b = l.to.exchange(0)) { write(l, l.from, b); if (&l == lanes && lanes[2].h) write(lanes[2], l.from, b); } }
        }
    }).detach(); return 1;
}();
}
void hitch_job_starts(const char* name, u32 spu, u64 from) { if (on && spu < 64) { running[spu].tid = GetCurrentThreadId(); running[spu].from = from; running[spu].what = name; } }
void hitch_job(const char* name, u32 spu, u64 from) { if (!on) return; if (spu < 64) running[spu].what = nullptr; Job& j = jobs[jobs_n++ % 32768]; j.what = nullptr; j.spu = spu; j.from = from; j.to = gcm_time_ns(); j.what = name; }
extern u64 queue_waited[4]; // gpu/state.cpp: always summed up, for the log
void hitch_wait(const char* what, u32 at, u64 since) {
    if (since) queue_waited[*what == 'c' ? 0 : *what == 'l' ? 1 : *what == 'j' ? 2 : 3] += gcm_time_ns() - since;
    if (on && since) { const u32 n = waits_n; waits[n % 4096] = { what, at, since, gcm_time_ns() }; waits_n = n + 1; } }
std::atomic<u64> hitch_all{ 0 }; // until then every frame counts as long (a stop for loading: runtime.cpp)
void hitch_frame(int lane) { // the main thread queues a flip (0); the queue's thread carries one out (1)
    if (!on) return; Lane& l = lanes[lane]; if (lane == 1 && !l.h) DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &l.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    const u64 t = gcm_time_ns(); const double ms = (t - l.last) / 1e6; if (l.last && !l.to && ((lane == 0 && hitch_all > l.last) || (ms > least && ms > 1.5 * l.usual))) { l.from = l.last; l.to = t; } if (l.last) l.usual += (std::min(ms, 40.) - l.usual) * .1; l.last = t;
}
#endif
