// Where the threads that decide the frame rate run, on processors with two kinds of cores (Intel 12th to 14th generation: performance and efficiency cores).
// Measured on an i7-13700KF without SMT (8 + 8 cores, Killzone 3's first hall, 1080p without a limit): an SPU job takes 1.7 to 1.9 times as long on an efficiency
// core, and Killzone 3's post effects (MLAA in five jobs, then many short stages, all on the SPUs) wait for the slowest job of each stage. With the job workers,
// the graphics queue and the recorder kept to the performance cores: 94.5 -> 102.3 fps, 99th percentile frame 12.2 -> 10.6 ms (five alternations in one run).
// Since Killzone 3's post effects run on the GPU (21 December 2026) the frame is one chain of graphics jobs on the task workers (occluders, occlusion, the job that
// writes the geometry's commands, lights, the scene's tree, the sun's shadow), and the two stages of many short jobs (wws20, wws53) ran up to 44 % on efficiency cores:
// task workers and queue on the performance cores measured the same to 4 % faster than the placement before (720p, two runs of alternations: 174 against 167, and
// 150 against 150 in a heavier stretch), all twelve workers there 159 against 167.
// Killzone 3 does that by default when there are at least 8 performance logical processors (the threads placed: 6 task workers, queue); Killzone 2 does not
// (its post effects run on the GPU, and placing threads was measured slower there, SPURS.md).
// KZ_PLACE=letters overrides, KZ_PLACE_FILE=path for tests (read twice a second, changes logged with the flip): the roles whose threads keep to the performance cores:
// j the SPU job workers, q the graphics queue, r the recorder, m the engine's main thread, t the task workers; e puts the task workers on the efficiency cores, s the job workers. 0: as Windows likes.
// On a processor with one kind of core nothing is done.
#ifndef _WIN32
void thread_role(char) {} // the Steam Deck has one kind of core
#else
#include "cpus.h"
#include "runtime.h"
#include "gcm.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
struct Placed { char role; HANDLE h; };
std::mutex lock; std::vector<Placed> placed; std::string mode; std::vector<ULONG> fast, slow; bool hybrid = false;
void find_cores() {
    ULONG n = 0; GetSystemCpuSetInformation(nullptr, 0, &n, GetCurrentProcess(), 0); std::vector<char> b(n);
    if (!GetSystemCpuSetInformation((SYSTEM_CPU_SET_INFORMATION*)b.data(), n, &n, GetCurrentProcess(), 0)) return;
    BYTE hi = 0, lo = 255; struct C { ULONG id; BYTE cls; }; std::vector<C> all;
    for (ULONG o = 0; o < n;) { auto* s = (SYSTEM_CPU_SET_INFORMATION*)(b.data() + o); if (s->Type == CpuSetInformation) { all.push_back({ s->CpuSet.Id, s->CpuSet.EfficiencyClass }); hi = std::max(hi, s->CpuSet.EfficiencyClass); lo = std::min(lo, s->CpuSet.EfficiencyClass); } o += s->Size; }
    for (auto& c : all) (c.cls == hi ? fast : slow).push_back(c.id);
    hybrid = hi != lo; kz_log("placement: %zu performance and %zu efficiency logical processors%s", fast.size(), hybrid ? slow.size() : 0, hybrid ? "" : " (one kind: threads are not placed)");
}
void apply(const Placed& p) { // lock held
    const bool on_fast = (p.role != 'e' && mode.find(p.role) != std::string::npos) || (p.role == 'e' && mode.find('t') != std::string::npos), on_slow = !on_fast && ((p.role == 'e' && mode.find('e') != std::string::npos) || (p.role == 'j' && mode.find('s') != std::string::npos));
    if (!hybrid) return; const auto& v = on_fast ? fast : slow; SetThreadSelectedCpuSets(p.h, on_fast || on_slow ? v.data() : nullptr, on_fast || on_slow ? (ULONG)v.size() : 0);
}
void set_mode(const std::string& in) { const std::string m = in == "0" ? "" : in; std::lock_guard g(lock); if (m == mode) return; mode = m; for (auto& p : placed) apply(p); kz_log("placement: '%s' from flip %llu", mode.c_str(), (unsigned long long)gcm_flips()); }
void start() {
    static std::once_flag once; std::call_once(once, [] {
        find_cores(); if (const char* e = getenv("KZ_PLACE")) set_mode(e);
        else if (KZ_GAME == 3 && hybrid) { if (fast.size() >= 8) set_mode("tq"); else kz_log("placement: only %zu performance logical processors, threads are not placed", fast.size()); }
        if (const char* f = getenv("KZ_PLACE_FILE")) std::thread([f] { for (;;) { char b[32] = ""; if (FILE* h = fopen(f, "rb")) { size_t n = fread(b, 1, 31, h); b[n] = 0; fclose(h); for (char* c = b; *c; c++) if (*c == '\r' || *c == '\n' || *c == ' ') *c = 0; set_mode(b); } Sleep(500); } }).detach();
    });
}
}

void thread_role(char role) { // the calling thread: 'm', 'q', 'r', 'j' or 'e' (a task worker)
    if (KZ_GAME != 3 && !getenv("KZ_PLACE") && !getenv("KZ_PLACE_FILE")) return; start();
    HANDLE h = nullptr; if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, THREAD_SET_LIMITED_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0)) return;
    std::lock_guard g(lock); placed.push_back({ role, h }); apply(placed.back());
}
#endif
