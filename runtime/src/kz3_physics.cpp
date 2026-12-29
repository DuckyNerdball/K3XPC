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
#include <cstdlib>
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
#endif
