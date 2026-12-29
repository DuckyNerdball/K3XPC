// The end of the sound mixer (multistream, main at 00D8C484). Two threads play the sound: "brbDriver" (00D92638) wakes with each block the console has played and tells "brbClient" (00D9253C) how many blocks
// to mix; both go on as long as the low bits of their object's first word say 3. To end them the game clears those bits (00D9533C) and waits for the threads. A driver that wakes and finds no new block, because
// it had been late and took two the time before, ends without a word to the client, which then sleeps for good, and the game with it: seen once in some 60 ends, with three games at once on one PC (26 December
// 2026): the window stayed after QUIT. So the client gets one more event, "no blocks", after the bits are cleared: it looks at them and ends.
#include "runtime.h"
#include <cstdlib>
#define NOMINMAX
#include <windows.h>
#include "services.h"
PPU_FUNC(orig_00D9533C); PPU_FUNC(sub_00D9533C);
PPU_FUNC(sub_00D9533C) { const u32 o = (u32)ctx.r[3], lr = (u32)ctx.lr; orig_00D9533C(ctx, base); if (lr != 0xD91B40 || !o) return;
    static const int test = [] { const char* e = getenv("KZ_MIXER_END"); return e ? atoi(e) : 0; }(); // tests: 1: the driver is woken without a block and the client is not told (the fault), 2: the same with the client told
    const u32 d = test ? event_queue_push(ld32(g_mem + o + 76), 0, 0, 0, 0) : 0, c = test != 1 ? event_queue_push(ld32(g_mem + o + 84), 0, 0, 0, 0) : 0; if (test) kz_log("mixer: told to end (driver %X, client %X)", d, c); }
// A step later (00D939A4) the game shuts the mixer's SPU workload down (00A8F698) and only then waits until its two job lists are worked off (00A90168). A job that no SPU had taken by then is never done, and the
// game waits for good: once in some 40 ends with nine games at once. So the lists are given the time to run dry first, half a second at most; mostly they are already. The figures are those 00A90168 looks at.
PPU_FUNC(orig_00A8F698); PPU_FUNC(sub_00A8F698);
static bool worked_off(u8* base, u32 queues) {
    const u32 q = ld32(base + queues); if (!q) return true;
    for (u32 k = 0; k < 2; k++) { const u32 list = ld32(base + q + 48 + k * 4), e = q + 64 + k * 16; if (!list) continue; u32 end = ld16(base + e); while (ld16(base + list + end * 8 + 2)) end++;
        for (u32 at = 2; at < 16; at += 2) if (ld16(base + e + at) < end) return false; }
    return true;
}
PPU_FUNC(sub_00A8F698) {
    if ((u32)ctx.lr == 0xD939E0) { const u32 o = (u32)ctx.r[3]; int n = 0; while (n < 500 && !worked_off(g_mem, o)) { Sleep(1); n++; } if (n) kz_log("mixer: its last jobs took %s%d ms", n == 500 ? "more than " : "", n); }
    orig_00A8F698(ctx, base);
}
