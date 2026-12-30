#include "../cpus.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <cstdlib>
unsigned cpu_count() {
    static const unsigned n = [] {
        if (const char* e = getenv("KZ_AFFINITY")) if (DWORD_PTR m = (DWORD_PTR)strtoull(e, nullptr, 16)) SetProcessAffinityMask(GetCurrentProcess(), m);
#ifdef _WIN32
        // Windows 11 gives a program that it thinks nobody looks at (its window is covered, or a panel lies over it) neither exact timers nor fast clocks: a sleep of 1 ms then takes 15.6 ms, an SPU that waits
        // for another in such steps stands still for 125 ms, and so does the picture. This asks for both for as long as the game runs. KZ_QOS=0: as Windows decides. Tests: KZ_ECO=1 asks for low clocks instead
        // (a handheld at 15 W), KZ_ECO=2 also for inexact timers, KZ_ECO=3 leaves the timers to Windows.
        if (const char* q = getenv("KZ_QOS"); !q || *q != '0') {
            const char* e = getenv("KZ_ECO"); const int eco = e ? atoi(e) : 0; const ULONG speed = PROCESS_POWER_THROTTLING_EXECUTION_SPEED, timers = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
            PROCESS_POWER_THROTTLING_STATE t{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, eco == 3 ? speed : speed | timers, (eco ? speed : 0) | (eco == 2 ? timers : 0) };
            if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &t, sizeof t)) { t.ControlMask = speed; t.StateMask = eco ? speed : 0; SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &t, sizeof t); } // Windows 10 knows only the first
        }
#endif
        if (const char* e = getenv("KZ_CPUS")) if (int v = atoi(e); v > 0) return (unsigned)v;
        DWORD_PTR p = 0, s = 0; GetProcessAffinityMask(GetCurrentProcess(), &p, &s); unsigned c = (unsigned)__popcnt64(p); return c ? c : 1u; }();
    return n;
}
