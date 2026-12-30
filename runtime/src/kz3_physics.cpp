// Killzone 3 1.14: the tree of all bodies of the physics world, thrown away while a job still reads it (Evacuation Orders, section 5: one start in five, with five games at once, stopped with
// "SPU (wws12): DMA read of unmapped guest address"; found 26 December 2026 with a record of every heap block and every SPU transfer, docs/STATUS.md).
// Once per physics step the main thread wakes a worker (sub_001A8CB0 -> sub_000C5330) that frees the tree (013B9398) and builds a new one (sub_001A9760 -> sub_001A92E0). Who wants to use it
// first waits until the word 01589CE0 is 0 (sub_001A8D68, before the job Physics.Character is sent), but it is the worker that sets that word, and only once it runs. A character that looked
// before the worker had woken sent its job with the old tree, which was then freed 0.2 ms later under the job. On the console the gap is presumably the few microseconds in which a thread starts there.
// Here the main thread itself sets the word and takes the old tree out of 013B9398 before it wakes the worker, and the worker gets the old tree handed over: nobody can see it any more, however long
// the waking takes. That is the state the console's worker makes at once; users that find no tree go through the bodies one by one, as they do there. Nobody waits longer for it.
// Tests: KZ_PHYSICS_LATE=us lets the worker start up to that much later (random); KZ_PHYSICS_GAP=1 is the engine as it was.
#include "hle.h"
#include "services.h"
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
constexpr u32 TREE = 0x13B9398, WORKER = 0x13B939C, REBUILDS = 0x1589CE0, IN_USE = 0x1589CDC; // the tree, the worker's thread object (+20: it is to end), "being rebuilt", there is a world
static const bool gap = [] { const char* e = getenv("KZ_PHYSICS_GAP"); return e && *e == '1'; }();
static std::atomic<bool> handed{ false }; static u32 old_tree = 0; // written by the main thread before the worker is woken, read by the worker after
HOOK(000C5330) { // (thread object): wakes it
    if ((u32)ctx.lr == 0x1A8D18 && !gap && ld8(P(IN_USE)) && !ld8(P(ld32(P(WORKER)) + 20)) && !handed.load(std::memory_order_acquire)) {
        st32(P(REBUILDS), 1); old_tree = ld32(P(TREE)); st32(P(TREE), 0); handed.store(true, std::memory_order_release);
        static bool said = false; if (!said) { said = true; kz_log("physics: the tree of bodies is taken away before its worker is woken"); }
    }
    orig_000C5330(ctx, base);
}
HOOK(000C504C) { // the worker (sub_001A9760, its only caller) sleeps until it is woken
    orig_000C504C(ctx, base);
    static const int late = getenv("KZ_PHYSICS_LATE") ? atoi(getenv("KZ_PHYSICS_LATE")) : 0; if (late) { const u64 t = kz_timebase() + (u64)(rand() % (late + 1)) * 798 / 10; while (kz_timebase() < t) YieldProcessor(); }
    if (!ld8(P(IN_USE)) && handed.exchange(false, std::memory_order_acq_rel)) { st32(P(TREE), old_tree); st32(P(REBUILDS), 0); } // the world was closed meanwhile: it does nothing this time, and sub_001A9170 frees the tree
}
HOOK(001A92E0) { // (where the tree is kept, ..): frees the old one, builds a new one
    if (!handed.exchange(false, std::memory_order_acq_rel)) return orig_001A92E0(ctx, base);
    const u32 sp = (u32)ctx.r[1], own = sp - 16, to = (u32)ctx.r[3]; st64(P(sp - 128), sp); st32(P(own), old_tree); ctx.r[1] = sp - 128; ctx.r[3] = own; // a frame of our own holds the word it works on
    orig_001A92E0(ctx, base); ctx.r[1] = sp; st32(P(to), ld32(P(own)));
}
// A bolt of the VC21 Boltgun hits whoever fired it (K3XPC's issue 44, confirmed 30 December 2026). A flying bolt (class Spear, table F74530) looks along the way from where its tip was in its last step (+3BC) to where it is now.
// Whoever fired it (+15C) is left out as long as a time in the bolt lasts (+39C, 0.133 s), which its own steps count down, 0.067 s each. A new bolt stands at the shooter's eye until the physics move it. On the console, 30 frames a second, the
// physics go before every step of the game. From 60 frames a second on two of them come together, and a bolt's second step, 33 ms after the first one, may come before it has moved at all: the time was over, and the next step looked from the
// shooter's own head on. Now that time does not run out before the bolt has moved. Tests: KZ_BOLT=0 is as it was; build/boltcase.sh.
// The place of the last step is kept in the bolt by its own step (+388; +D0 is where it is).
constexpr u32 BOLT_STEP = 0x777030; static PPUFunc* bolt_step; static float ldf(u32 a) { const u32 v = ld32(P(a)); float f; memcpy(&f, &v, 4); return f; }
static void bolt(PPUContext& ctx, u8* base) { // (bolt, seconds)
    const u32 b = (u32)ctx.r[3], left = ld32(P(b + 0x39C)); float way = 0; for (u32 i = 0; i < 12; i += 4) way += fabsf(ldf(b + 0xD0 + i) - ldf(b + 0x388 + i));
    const bool stands = !ld32(P(b + 0x1F4)) && ldf(b + 0x39C) > 0 && way < .01f; bolt_step(ctx, base);
    if (stands && ldf(b + 0x39C) <= 0) { st32(P(b + 0x39C), left); static std::atomic<bool> said; if (!said.exchange(true)) kz_log("physics: a bolt has not moved yet, whoever fired it stays left out"); }
}
void kz3_physics_init() { if (const char* e = getenv("KZ_BOLT"); e && *e == '0') return; PPUFunc*& f = kz_func_table[(BOLT_STEP - kz_text_begin) / 4]; bolt_step = f; f = bolt; } // only ever called through the object's table
#endif
