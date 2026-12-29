// The end of the sound mixer (multistream, main at 00D8C484). Two threads play the sound: "brbDriver" (00D92638) wakes with each block the console has played and tells "brbClient" (00D9253C) how many blocks
// to mix; both go on as long as the low bits of their object's first word say 3. To end them the game clears those bits (00D9533C) and waits for the threads. A driver that wakes and finds no new block, because
// it had been late and took two the time before, ends without a word to the client, which then sleeps for good, and the game with it: seen once in some 60 ends, with three games at once on one PC (26 December
// 2026): the window stayed after QUIT. So the client gets one more event, "no blocks", after the bits are cleared: it looks at them and ends.
#include "runtime.h"
#include <cstdlib>
#include <map>
#include <vector>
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
// A pass with too many jobs (28 December 2026: Evacuation Orders on a ROG Ally ended twice, with brbClient or brbDriver reading what was no sound group). brbDriver mixes all blocks that the console has played since it
// last woke, up to seven, as one pass: 00D8BB1C once a block, bit 0 of its flags with the first and bit 1 with the last. For each job the pass takes a descriptor of 256 bytes from the ring of the job's group (00D94A2C;
// ring at group + 84: {bytes, bytes a job, the half in use, bytes used, jobs}, filled with copies of the group's template). A pass has half of the ring, and nothing looks whether it is full. The effects' group (22514480)
// has eight voices, four a job, and 16 descriptors a half: enough for eight blocks at two jobs each. But voices share a job only while they are neighbours in the order in which its bus mixes them (00D8C128, sorted by
// what feeds what), and the bus has six other groups of one voice. When some of those come in between, a block takes three jobs and more, and a pass of seven blocks 21. The 17th lies on the head of the next group
// if the pass has the second half: +40 becomes 100 (the size of a transfer), and so on, and the next look at that group ends the game. On the console the thread is never that late. On a PC with much to do it is.
// So a job that finds its half full gets a descriptor of ours: a copy of one of its group's, good for as long as the pass's list of jobs is (there are two, taken in turn once worked off: mixer + 60).
PPU_FUNC(orig_00D8BB1C); PPU_FUNC(sub_00D8BB1C); PPU_FUNC(orig_00D94A2C); PPU_FUNC(sub_00D94A2C); PPU_FUNC(sub_00D8F25C);
static int mixer_env(const char* n) { const char* e = getenv(n); return e ? atoi(e) : 0; }
// tests: KZ_MIXER_TEST=1: as on the console (the fault), 2: only tells, 3: every job goes to spare memory, and which bytes of a group's descriptors ever differ. KZ_MIXER_LATE=MS: the driver sleeps that long after each pass. KZ_MIXER_ARM=1: groups of one voice come between the eight before each block
static const int mixer_test = mixer_env("KZ_MIXER_TEST"), mixer_late = mixer_env("KZ_MIXER_LATE"), mixer_arm = mixer_env("KZ_MIXER_ARM"); static const bool mixer_tell = mixer_test || mixer_late || mixer_arm;
static constexpr u32 SPARE = 0xE2000000, SPARE_HALF = 0x40000; static u32 spare_used, spare_most, blocks; // (the driver's thread only)
static void mix_order() { // the order of bus 2: +24: {first, last, voices}, each {before, next, .., +18 its group}
    const u32 sys = ld32(g_mem + ld32(g_mem + 0x139FE40 - 0x5EA8) - 0x7FFC); if (!sys) return; const u32 bus = sys + 0x1580 + 2 * 0x230; std::vector<u32> many, one, all;
    for (u32 v = ld32(g_mem + bus + 0x24), n = 0; v && n < 64; v = ld32(g_mem + v + 4), n++) (ld32(g_mem + ld32(g_mem + v + 0x18) + 0x98) > 1 ? many : one).push_back(v);
    if (many.empty() || one.empty()) return; for (size_t i = 0; i < many.size() || i < one.size(); i++) { if (i < many.size()) all.push_back(many[i]); if (i < one.size()) all.push_back(one[i]); }
    for (size_t i = 0; i < all.size(); i++) st32(g_mem + all[i], i ? all[i - 1] : 0), st32(g_mem + all[i] + 4, i + 1 < all.size() ? all[i + 1] : 0); st32(g_mem + bus + 0x24, all[0]); st32(g_mem + bus + 0x28, all.back());
}
PPU_FUNC(sub_00D8BB1C) {
    const u32 f = (u32)ctx.r[8]; if (f & 1) blocks = spare_used = 0; blocks++; if (mixer_arm) mix_order(); orig_00D8BB1C(ctx, base);
    if (mixer_tell) { static u32 most; if (blocks > most) most = blocks, kz_log("mixer: a pass of %u blocks", blocks); if (mixer_late && f & 2) Sleep(mixer_late); }
}
PPU_FUNC(sub_00D94A2C) { // (the mixer, the group, its voices for this job, how many, ..)
    const u32 m = (u32)ctx.r[3], g = (u32)ctx.r[4], q = ld32(g_mem + g + 0x84), half = ld32(g_mem + q) / 2, each = ld32(g_mem + q + 4), start = ld32(g_mem + q + 8), used = ld32(g_mem + q + 12);
    const u32 which = ld32(g_mem + m + 0x60) & 1, list = m + 0x120 + which * 20, jobs = ld32(g_mem + list + 8), room = ld32(g_mem + list + 4);
    if (mixer_tell) { static std::map<u32, u32> most; u32& n = most[g]; if (used / each + 1 > n) n = used / each + 1, kz_log("mixer: group %08X: %u jobs of %u in a pass", g, n, half / each); static u32 l; if (jobs + 1 > l) { l = jobs + 1; if (l % 32 == 0) kz_log("mixer: %u jobs of %u in a list", l, room); } }
    if (used + each <= half && jobs < room && mixer_test != 3 || mixer_test == 1) { if (used + each > half) { static int told; if (told++ < 20) kz_log("mixer: group %08X writes job %u of %u over what follows", g, used / each + 1, half / each); } return orig_00D94A2C(ctx, base); }
    if (jobs >= room || spare_used + each > SPARE_HALF) { // never seen: the voices are silent for this block. The change of their settings counts as seen, as after a job: a group of one voice would ask for the same job for ever
        static int told; if (told++ < 20) kz_log("mixer: no room for job %u of a pass (list %u of %u, spare %u): left out", jobs + 1, jobs, room, spare_used); const u32 v = (u32)ctx.r[5], n = (u32)ctx.r[6];
        for (u32 i = 0; i < n; i++) { ctx.r[3] = ld32(g_mem + ld32(g_mem + v + i * 4) + 0x10); ctx.r[4] = ld32(g_mem + m + 0x68) >> 1 & 1; ctx.r[5] = ld32(g_mem + g + 0x74) >> 1 & 1; sub_00D8F25C(ctx, base); } return; }
    static bool ready; if (!ready) { ready = true; mem_commit(SPARE, 2 * SPARE_HALF); kz_log("mixer: a pass of %u blocks needs more jobs than group %08X has room for (%u): the rest goes to spare memory", blocks, g, half / each); }
    const u32 at = SPARE + which * SPARE_HALF + spare_used; spare_used += each; if (mixer_tell && spare_used > spare_most) spare_most = spare_used, kz_log("mixer: %u spare jobs", spare_used / each);
    if (mixer_test == 3 && used + each <= half) { static u8 seen[512]; std::string t; for (u32 i = 0; i < each && i < 512; i++) if (g_mem[start + i] != g_mem[start + used + i] && !seen[i]) { char b[8]; snprintf(b, 8, " %X", i); t += b; seen[i] = 1; } if (!t.empty()) kz_log("mixer: descriptors differ at%s", t.c_str()); }
    memcpy(g_mem + at, g_mem + start, each); st32(g_mem + q + 8, at - used); orig_00D94A2C(ctx, base); st32(g_mem + q + 8, start); // (it takes start + used)
}
