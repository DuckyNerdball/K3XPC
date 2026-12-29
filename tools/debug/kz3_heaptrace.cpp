// TEMPORARY test (KZ_HEAP_TRACE=1), not for players: who was handed and who freed each block of the engine's heaps, and at a stop everything in files (KZ_DUMP_MEM = folder).
#include "hle.h"
#include "services.h"
#include "spu.h"
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <intrin.h>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <string>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
bool guest_mapped(u32 a);
struct Event { u32 kind, us, thread, at, size, first, pc[14]; }; // kind 1 handed out, 2 freed, 3 character job sent, 4 character job seen done
constexpr u32 N = 1 << 21; static const bool on = [] { const char* e = getenv("KZ_HEAP_TRACE"); return e && *e == '1'; }();
static Event* const ring = on ? (Event*)VirtualAlloc(nullptr, sizeof(Event) * (size_t)N, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr; static std::atomic<u32> next_event{ 0 };
u32 trace_us() { static const LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }(); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (u32)((unsigned long long)t.QuadPart * 1000000ull / f.QuadPart); }
void trace_event(u32 kind, u32 at, u32 size, u32 sp, u32 lr) {
    if (!on) return; Event& e = ring[next_event++ & (N - 1)]; e = Event{ kind, trace_us(), GetCurrentThreadId(), at, size, at ? ld32(P(at)) : 0, { lr } };
    for (int i = 1; i < 14 && sp >= 0xD0000000u && !(sp & 7); i++) { const u32 up = (u32)ld64(P(sp)); if (up <= sp || up - sp > 0x8000 || (up >> 16 != sp >> 16 && !guest_mapped(up))) break; e.pc[i] = (u32)ld64(P(up + 16)); sp = up; }
}
static u32 size_of(u32 p) { return p ? (ld32(P(p - 4)) & 0x7FFFFFFEu) - 8 : 0; }
HOOK(00020714) { const u32 sp = (u32)ctx.r[1], lr = (u32)ctx.lr; orig_00020714(ctx, base); if (on) trace_event(1, (u32)ctx.r[3], size_of((u32)ctx.r[3]), sp, lr); }
HOOK(00021200) { const u32 sp = (u32)ctx.r[1], lr = (u32)ctx.lr; orig_00021200(ctx, base); if (on) trace_event(1, (u32)ctx.r[3], size_of((u32)ctx.r[3]), sp, lr); }
HOOK(00020DF4) { if (on && ctx.r[4]) trace_event(2, (u32)ctx.r[4], size_of((u32)ctx.r[4]), (u32)ctx.r[1], (u32)ctx.lr); orig_00020DF4(ctx, base); }
bool trace_on = on;
struct Dma { u32 us, spu, put, lsa, ea, size; }; constexpr u32 ND = 1 << 21; static Dma* const dmas = on ? (Dma*)VirtualAlloc(nullptr, sizeof(Dma) * (size_t)ND, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr; static std::atomic<u32> next_dma{ 0 };
void trace_dma(bool put, u32 lsa, u32 ea, u32 size, const SpuThread& t) { dmas[next_dma++ & (ND - 1)] = Dma{ trace_us(), t.id, put, lsa, ea, size }; }
extern std::atomic<bool> phys_pending;
HOOK(0008AF7C) { if ((u32)ctx.lr == 0x1B00E4) { static u32 jobs = 0, early = 0; jobs++; if (phys_pending) early++; if (jobs % 100 == 0) kz_log("character jobs: %u sent, %u of them before a woken worker had begun", jobs, early); }
    if (on && (u32)ctx.lr == 0x1B00E4) trace_event(3, 0, (u32)ctx.r[4], (u32)ctx.r[1], (u32)ctx.lr); orig_0008AF7C(ctx, base); }
HOOK(009C0C2C) { if (on && (u32)ctx.lr == 0x1B00FC) trace_event(4, 0, (u32)ctx.r[3], (u32)ctx.r[1], (u32)ctx.lr); orig_009C0C2C(ctx, base); }
static u8* snap; static u32 snap_n = 0, snap_e, snap_d, snap_us; static std::atomic<int> frozen{ 0 };
static u8* const snap_room = on ? (u8*)VirtualAlloc(nullptr, 65540ull * 12000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr;
void trace_freeze() { // every other thread stands still while guest memory is copied: no CRT call in between, a stopped thread may hold its locks
    if (frozen++) return; const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId(); static HANDLE held[1024]; int n = 0; snap_us = trace_us(); snap_e = next_event; snap_d = next_dma;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 t{ sizeof t };
    static DWORD ids[1024]; int k = 0; if (Thread32First(all, &t)) do if (t.th32OwnerProcessID == pid && t.th32ThreadID != me && k < 1024) ids[k++] = t.th32ThreadID; while (Thread32Next(all, &t)); CloseHandle(all);
    for (int i = 0; i < k; i++) if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, ids[i])) { SuspendThread(h); held[n++] = h; }
    snap = snap_room; for (u32 a = 0x10000; a < 0xF0000000u; a += 0x10000) { if (a >= 0x60000000u && a < 0xD0000000u) continue; if (snap_n < 12000 && guest_mapped(a)) { u8* q = snap + 65540ull * snap_n++; *(u32*)q = a; __movsb(q + 4, P(a), 0x10000); } }
    for (int i = 0; i < n; i++) { ResumeThread(held[i]); CloseHandle(held[i]); }
}
void trace_dump(const char* dir) {
    if (!on || !snap) return; auto out = [&](const char* name) { return fopen((std::string(dir) + name).c_str(), "wb"); };
    if (FILE* f = out("/dma.bin")) { const u32 k = snap_d < ND ? snap_d : ND; for (u32 i = snap_d - k; i != snap_d; i++) fwrite(&dmas[i & (ND - 1)], sizeof(Dma), 1, f); fclose(f); }
    if (FILE* f = out("/heap.bin")) { const u32 k = snap_e < N ? snap_e : N; fwrite(&snap_us, 4, 1, f); for (u32 i = snap_e - k; i != snap_e; i++) fwrite(&ring[i & (N - 1)], sizeof(Event), 1, f); fclose(f); }
    if (FILE* f = out("/mem.bin")) { fwrite(snap, 65540, snap_n, f); fclose(f); }
}
#endif
