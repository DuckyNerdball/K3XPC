// Killzone 3 1.14, A84660 (EDGE zlib: one more piece for the task that unpacks): (queue, packed, its size, to, bytes to leave out before, size, bytes to leave out after, counter; flag, bits, kind). Every file of the game
// comes this way in pieces of up to 64 KB, through one task on the SPURS of low priority. Here the thread that gives the piece unpacks it at once. A piece that is unusual in any way still goes to the task.
// KZ_UNPACK=spu: all of them; KZ_UNPACK=check: both ways, compared, and the game gets what the console's program makes.
#include "hle.h"
#include "inflate_fast.h"
#include "services.h"
#include "spu.h"
#include <atomic>
#include <memory>
#include <vector>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
u64 gcm_time_ns(); bool event_flag_from_task(u32 flag); void event_flag_set(u32 flag, u16 bits); // spurs_sync.cpp
static struct { std::atomic<u64> pieces, bytes, packed, ns, wrong, given; } st;
static void told(u64 n) { if (!(n & (n - 1)) && n >= 256) kz_log("unpacking: %llu pieces, %.1f MB from %.1f, %.0f MB/s, %llu left to the task, %llu wrong", (unsigned long long)n, st.bytes / 1e6, st.packed / 1e6, st.bytes * 1e3 / std::max<u64>(st.ns, 1), (unsigned long long)st.given.load(), (unsigned long long)st.wrong.load()); }
HOOK(00A84660) {
    static const char* how = getenv("KZ_UNPACK"); static const bool off = how && !strcmp(how, "spu"), check = how && !strcmp(how, "check"), log = getenv("KZ_LOAD_LOG") != nullptr;
    const u32 from = (u32)ctx.r[4], packed = (u32)ctx.r[5], to = (u32)ctx.r[6], before = (u16)ctx.r[7], size = (u32)ctx.r[8], after = (u16)ctx.r[9], counter = (u32)ctx.r[10], sp = (u32)ctx.r[1], flag = ld32(P(sp + 0x74)), kind = ld32(P(sp + 0x84)); const u16 bits = ld16(P(sp + 0x7E));
    const u32 whole = before + size + after;
    if (log) { static std::atomic<u32> n; if (n++ < 12) kz_log("unpack: %u bytes at %08X to %u + %u + %u at %08X, counter %08X (%u), flag %08X (direction %u) bits %04X, kind %u", packed, from, before, size, after, to, counter, counter ? ld32(P(counter)) : 0, flag, flag ? ld8(P(flag + 14)) : 0, bits, kind); }
    if (off || kind != 1 || !from || !to || !counter || (counter & 3) || !packed || packed > 0x10000 || !size || whole > 0x10000 || from > 0xFFFE0000 || to > 0xFFFE0000 || (flag && !event_flag_from_task(flag))) { st.given++; orig_00A84660(ctx, base); return; }
    static thread_local std::unique_ptr<kz::InflateFast> f; static thread_local std::unique_ptr<u8[]> room; if (!f) { f = std::make_unique<kz::InflateFast>(); room = std::make_unique<u8[]>(0x10000); }
    const u64 t = gcm_time_ns(); const bool part = whole != size || check || (from < to + size && to < from + packed); // some are unpacked over themselves: the task has a copy of what it reads
     const bool ok = f->run(P(from), packed, part ? room.get() : P(to), whole); st.ns += gcm_time_ns() - t; st.bytes += size; st.packed += packed;
    if (check) {
        const u32 had = ld32(P(counter)); orig_00A84660(ctx, base); while (ld32(P(counter)) >= had && had) sleep_us(20);
        if (!ok || memcmp(room.get() + before, P(to), size)) { if (st.wrong++ < 20) kz_log("unpacking: %u bytes to %u + %u + %u: %s", packed, before, size, after, ok ? "OTHER BYTES" : "given up"); } told(++st.pieces); return;
    }
    if (!ok) { st.given++; orig_00A84660(ctx, base); return; } // the recompiled one says what is wrong with it
    if (part) memcpy(P(to), room.get() + before, size);
    if (log) told(++st.pieces);
    u32 v = *(u32*)P(counter); while (!guest_cas32(counter, v, __builtin_bswap32(__builtin_bswap32(v) - 1))) {} if (flag && __builtin_bswap32(v) == 1) event_flag_set(flag, bits); // the last piece tells whoever waits
    ctx.r[3] = 0;
}
#endif
