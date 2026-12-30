// Are processors short? On a handheld that shares 15 W with its graphics Windows lets only a few of them work, whatever their number says. A thread of ordinary priority sleeps 4 ms at a time and looks how late it gets
// a processor again: with one to spare that is far below a millisecond. Late by more than 2 ms three times within half a second means short, for the next two seconds, and for longer each time it comes back at once.
// Then the graphics queue and the engine's main thread sleep where they would else hold a processor to wait on it (gcm.cpp queue_pause, runtime.cpp game_sleep). KZ_SHORT=0 or 1: never or always.
#include "cpus.h"
#include "runtime.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
u64 gcm_time_ns();
static std::atomic<bool> now_short{ false }; static std::atomic<u32> late_us{ 0 };
double cpu_late() { return late_us.exchange(0, std::memory_order_relaxed) / 1000.; }
#ifndef _WIN32
#include <filesystem>
#include <fstream>
static std::string power() { // clocks as the kernel tells them, and where the power comes from
    auto num = [](const std::string& f) { std::ifstream i(f); long long v = -1; i >> v; return v; }; long long sum = 0; int n = 0; for (int c = 0; c < 256; c++) { const long long v = num("/sys/devices/system/cpu/cpu" + std::to_string(c) + "/cpufreq/scaling_cur_freq"); if (v < 0) break; sum += v; n++; }
    std::string s = n ? std::to_string(sum / n / 1000) + " MHz on average" : ""; std::error_code ec; for (auto& e : std::filesystem::directory_iterator("/sys/class/power_supply", ec)) { std::string t; std::ifstream(e.path() / "status") >> t; if (t.empty()) continue; s += "; battery " + std::to_string(num((e.path() / "capacity").string())) + " %, " + t; } return s;
}
static bool portable() { static const bool p = std::filesystem::exists("/sys/class/power_supply/BAT0") || std::filesystem::exists("/sys/class/power_supply/BAT1"); return p; }
#else
static bool portable() { static const bool p = [] { SYSTEM_POWER_STATUS st; return GetSystemPowerStatus(&st) && !(st.BatteryFlag & 128); }(); return p; }
struct PowerInfo { ULONG number, max, now, limit, idle_max, idle_now; }; // PROCESSOR_POWER_INFORMATION, which no header has
static std::string power() { // clocks as Windows tells them, and where the power comes from
    static const auto ask = (LONG(WINAPI*)(int, void*, ULONG, void*, ULONG))GetProcAddress(LoadLibraryW(L"powrprof.dll"), "CallNtPowerInformation"); char b[160] = ""; std::vector<PowerInfo> p(std::max<DWORD>(1, GetActiveProcessorCount(0)));
    if (ask && ask(11, nullptr, 0, p.data(), (ULONG)(p.size() * sizeof(PowerInfo))) == 0) { u64 sum = 0; ULONG lim = 0; for (auto& x : p) { sum += x.now; lim = std::max(lim, x.limit); } snprintf(b, sizeof b, "%llu MHz on average, limit %lu of %lu", sum / p.size(), lim, p[0].max); }
    std::string s = b; SYSTEM_POWER_STATUS st; if (GetSystemPowerStatus(&st) && !(st.BatteryFlag & 128)) { snprintf(b, sizeof b, "; %s, battery %d %%%s", st.ACLineStatus == 1 ? "mains" : "on battery", (int)st.BatteryLifePercent, st.SystemStatusFlag ? ", energy saver" : ""); s += b; } return s;
}
#endif
static void watch() {
    SetThreadDescription(GetCurrentThread(), L"processor pressure"); const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS); if (!timer) return;
    u64 late[3]{}, until = 0; u32 n = 0, times = 0; double worst = 0; u64 began = gcm_time_ns(), ns_short = 0, hold = 2000000000;
    for (;;) {
        LARGE_INTEGER due; due.QuadPart = -40000; const u64 t0 = gcm_time_ns(); if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) return; WaitForSingleObject(timer, INFINITE);
        const u64 t = gcm_time_ns(); const double over = (t - t0) / 1e6 - 4; worst = std::max(worst, over); if (const u32 us = (u32)std::max(0., over * 1000); us > late_us.load(std::memory_order_relaxed)) late_us.store(us, std::memory_order_relaxed);
        if (over > 2) { late[n++ % 3] = t; if (const u64 first = late[n % 3]; n >= 3 && t - first < 500000000) { if (t >= until) { times++; hold = until && t - until < 10000000000 ? std::min<u64>(hold * 4, 120000000000) : 2000000000; } until = std::max(until, t + hold); } }
        const bool s = t < until; if (s) ns_short += t - t0; now_short.store(s, std::memory_order_relaxed);
        if (t - began > 60000000000) { if (portable() || times || worst > 30) kz_log("processors: short for %.0f s of the last minute (%u times); an ordinary thread waited up to %.1f ms for one; %s", ns_short / 1e9, times, worst, power().c_str()); began = t; times = 0; worst = 0; ns_short = 0; }
    }
}
bool cpu_short() {
    static const int forced = [] { const char* e = getenv("KZ_SHORT"); if (e) return atoi(e) ? 1 : 0; std::thread(watch).detach(); return -1; }();
    return forced < 0 ? now_short.load(std::memory_order_relaxed) : forced != 0;
}
