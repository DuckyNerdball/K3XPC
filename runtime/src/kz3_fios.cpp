// Killzone 3 1.14: the file library's (FIOS) memory. The engine gives it 0x358000 bytes (0x2CB40); the start fills 1.92 MB of that for good, and each of its reading threads takes 798,808 bytes while it opens the
// update's largest patch (EA29A419..pspatch). When two threads open it at the same moment that is 3.52 MB, a little more than there is, and the engine stops with "FIOS out of memory!" (0xAE239C). That happened
// in one start of about thirty (22 December 2026, STATUS.md). The size is a budget of the console's memory; here the library gets more, at an address
// that nothing else uses, between the program and main memory. It must be below 0x80000000: with the pool at 0xE4000000 every start failed after the first patch was read (tried; the likely reason is that such
// an address is negative as a signed number, and negative numbers are the library's errors).
#include "hle.h"
#include "services.h"
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <cstdlib>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
constexpr u32 POOL = 0x1449F40, HEAP = POOL + 8, ROOM = 8 << 20, PLACE = 0x10000000; static std::atomic<u32> console_size{ 0 }, console_start{ 0 }; // the pool {class table, lock, heap {start, end, .. +450 bytes in use}}
HOOK(000204D8) { // (heap, start, end): a heap is set up over this memory
    static const bool own = !getenv("KZ_FIOS_CONSOLE"); // tests: KZ_FIOS_CONSOLE=1 leaves the console's size
    if ((u32)ctx.r[3] == HEAP) { console_size = (u32)ctx.r[5] - (u32)ctx.r[4]; if (own) { console_start = (u32)ctx.r[4]; mem_commit(PLACE, ROOM); ctx.r[4] = PLACE; ctx.r[5] = PLACE + ROOM; kz_log("fios: %u KB for the file library (the console's: %u KB)", ROOM >> 10, console_size >> 10); } }
    orig_000204D8(ctx, base);
}
HOOK(000205DC) { // (heap): it is taken down. After that the engine gives the memory it starts at back to the main heap (2DA40), which has to be its own block: with ours, every quit ended in a crash (read of 0FFFFFFC)
    const u32 h = (u32)ctx.r[3]; orig_000205DC(ctx, base); if (h == HEAP && ld32(P(HEAP)) == PLACE && console_start) st32(P(HEAP), console_start);
}
HOOK(00AE2300) { // (pool, bytes, alignment): its memory
    const u32 n = (u32)ctx.r[4]; orig_00AE2300(ctx, base);
    if (n > 500000) { // only the largest patch and the archive's table
        static std::atomic<bool> said; if (const u32 used = ld32(P(HEAP + 0x450)); used > console_size && !said.exchange(true)) kz_log("fios: %u KB in use, more than the console's pool holds", used >> 10);
        static const int slow = getenv("KZ_FIOS_SLOW") ? atoi(getenv("KZ_FIOS_SLOW")) : 0; if (slow && n == 798808) Sleep(slow); // tests: KZ_FIOS_SLOW=2500 (ms) makes the two threads meet
    }
}
// The copy of the disc on the console's hard drive. The file library puts a cache of 512 MB there (/dev_hdd1), empties it at every start and then fills it with the next level, 500 MB, before it reads
// what the menu needs: 3 seconds of black screen and half a gigabyte written each time. The console gained by it, as its hard drive is faster than its disc. Here both are the same drive.
// The engine goes on without the cache by itself when it cannot be made (this function then returns the disc as it came in), so that is what it gets. KZ_HDD_CACHE=1: with it, as on the console.
HOOK(0002736C) { // (the disc, blocks, bytes per block, ..): the disc with a cache before it
    static const bool keep = [] { const char* e = getenv("KZ_HDD_CACHE"); return e && *e != '0'; }(); if (keep) return orig_0002736C(ctx, base);
    kz_log("fios: reads the game's files where they are, without the console's cache on the hard drive"); // r3 is the disc
}
#endif
