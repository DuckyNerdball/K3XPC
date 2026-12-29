// Killzone 3 1.14: the two map pack levels that BOTZONE leaves out (asked for by the user, 28 Dec 2026; a bonus of this port).
// Each map pack comes with two lists of levels in the game's own data, PackNOnlineLevels and PackNBotZoneLevels. The second is short of MP_09 (pack 2) and
// MP_16 (pack 3), the only two of the eight; their levels hold the same data for bots as the others (waypoint grid, strategies, squad setup).
// 5215D8 hands both lists of every pack to the menus; before it does, the levels missing in the second are added to it, taken from the first.
// The game shows a pack's levels only when the pack is there, so nothing changes without the packs. KZ_BOTZONE_MAPS=0: the lists as they are.
//   packs {.. +10 count, +14 -> packs}; pack {.. +8 name, +C online list, +10 BOTZONE list}; list {class table F39688, references, name, +C count, +10 levels, +14 room, +18 number of its first level}
//   level (84 bytes) {name, .. +1C number, .. +38 {count, +3C numbers, +40 room}, .. +4C 1 warzone / 2 guerrilla, +50 file}; a text is a pointer to {references, hash, length, room, characters}
#include "hle.h"
#include <atomic>
#include <string>
#if KZ_GAME == 3
PPU_FUNC(orig_005215D8); PPU_FUNC(sub_005215D8); PPU_FUNC(sub_00010910);
static constexpr u32 kLevel = 84, kTexts[] = { 0, 4, 8, 12, 32, 44, 48, 76 };
static bool main_memory(u32 a) { return a >= 0x01200000 && a < 0x50000000 && !(a & 3); }
static std::string text(u32 at) { const u32 s = ld32(P(at)); if (!main_memory(s)) return {}; const u32 n = ld32(P(s + 8)); return n < 256 ? std::string((const char*)P(s + 16), n) : std::string(); }
static bool is_list(u32 l, const char* end) { // a list as described above, of up to 32 levels, whose name ends so
    if (!main_memory(l) || ld32(P(l)) != 0xF39688 || ld32(P(l + 12)) > 32 || ld32(P(l + 12)) > ld32(P(l + 20)) || (ld32(P(l + 12)) && !main_memory(ld32(P(l + 16))))) return false;
    const std::string n = text(l + 8); return n.starts_with("Pack") && n.ends_with(end);
}
static void reference(u32 s) { std::atomic_ref<u32> r(*(u32*)P(s)); u32 v = r.load(); while (!r.compare_exchange_weak(v, _byteswap_ulong(_byteswap_ulong(v) + 1))); } // one more user of a text, counted as the game does
static u32 resize(PPUContext& ctx, u8* base, u32 at, u32 was, u32 size) { PPUContext c = ctx; c.r[1] -= 0x200; c.r[3] = at; c.r[4] = was; c.r[5] = size; sub_00010910(c, base); return (u32)c.r[3]; } // the engine's own, as its arrays grow
PPU_FUNC(sub_005215D8) {
    static const bool on = [] { const char* e = getenv("KZ_BOTZONE_MAPS"); return !e || *e != '0'; }();
    const u32 self = (u32)ctx.r[3], packs = ld32(P(self + 16)), from = ld32(P(self + 20));
    for (u32 p = 0; on && p < packs && packs <= 8 && main_memory(from); p++) {
        const u32 pack = ld32(P(from + p * 4)); if (!main_memory(pack)) continue;
        const u32 online = ld32(P(pack + 12)), bots = ld32(P(pack + 16)); if (!is_list(online, "OnlineLevels") || !is_list(bots, "BotZoneLevels")) continue;
        for (u32 i = 0; i < ld32(P(online + 12)); i++) {
            const u32 level = ld32(P(online + 16)) + i * kLevel, n = ld32(P(bots + 12)); const std::string name = text(level); bool there = name.empty() || !text(level + 12).starts_with("Levels/Multi_Player/");
            for (u32 k = 0; k < n; k++) there |= text(ld32(P(bots + 16)) + k * kLevel) == name;
            if (there) continue;
            const u32 numbers = ld32(P(level + 56)), room = ld32(P(bots + 20)); u32 copy = 0;
            if (numbers > 64 || (numbers && !(copy = resize(ctx, base, 0, 0, numbers * 4)))) continue;
            if (n + 1 > room) { const u32 at = resize(ctx, base, ld32(P(bots + 16)), room * kLevel, (n + 1) * kLevel); if (!at) continue; st32(P(bots + 16), at); st32(P(bots + 20), n + 1); }
            u8* const to = P(ld32(P(bots + 16)) + n * kLevel); memcpy(to, P(level), kLevel);
            for (u32 t : kTexts) if (const u32 s = ld32(to + t); main_memory(s)) reference(s);
            if (numbers) memcpy(P(copy), P(ld32(P(level + 60))), numbers * 4);
            st32(to + 60, copy); st32(to + 64, numbers); st32(to + 28, ld32(P(bots + 24)) + n); st32(P(bots + 12), n + 1);
            kz_log("BOTZONE: %s added to %s, which leaves it out", name.c_str(), text(bots + 8).c_str());
        }
    }
    orig_005215D8(ctx, base);
}
#endif
