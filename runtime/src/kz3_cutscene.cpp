// Killzone 3 1.14: when a real-time cut scene plays (CUTSCENE FRAME RATE ORIGINAL holds those at 30, gcm.cpp game_fps), and when the camera looks at the dead player, which is no cut scene.
// The game's input mode for a sequence (a class whose vtable is at 0xF59048, made by 0x6A7DBC) switches the action SkipSequence (0x1D in the
// table of actions at 0xEA72B8) on as it is entered (slot 2, 0x6A7E80) and off as it is left (slot 3, 0x6A7EEC), through 0x878A78
// (action map, action, on, ..). Only the death camera was ever seen in it (X skips it); the story's scenes run through 71CC68, below.
#include "hle.h"
#include "kbm_state.h"
#include <atomic>
#include <map>
#include <mutex>
#include <vector>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
// In a match every bot gets that mode too when it goes down (six at once were seen), but it has no action map: only a mode of somebody with one, a player here, counts.
//   mode {class table F59048, +4 whose {.. +1EC action map, 0 for a bot}}
static std::mutex mode_lock; static std::map<u32, u32> modes; // mode -> whose; one that went away without a word is found out by what is there now
static bool stands(u32 mode, u32 whose) { return ld32(P(mode)) == 0xF59048 && ld32(P(mode + 4)) == whose && ld32(P(whose + 0x1EC)); }
bool kz3_death_camera() { std::lock_guard g(mode_lock); std::erase_if(modes, [](auto& m) { return !stands(m.first, m.second); }); return !modes.empty(); }
HOOK(006A7E80) { const u32 mode = (u32)ctx.r[3], whose = ld32(P(mode + 4)); if (stands(mode, whose)) { std::lock_guard g(mode_lock); modes[mode] = whose; kz_log("death camera: begins"); } orig_006A7E80(ctx, base); }
HOOK(006A7EEC) { { std::lock_guard g(mode_lock); if (modes.erase((u32)ctx.r[3])) kz_log("death camera: ends"); } orig_006A7EEC(ctx, base); }
// The story's real-time cut scenes are not in that mode (the user's logs, 27 Dec 2026: none began). They run through 71CC68, once a tick, and it is the only place that asks for the actions 28 and 29.
static std::atomic<unsigned long long> skip_asked{ 0 }; bool kz3_skip_pressed(u32 joystick); static thread_local bool asking = false, wanted = false;
bool kz3_skip_answer(u32 action, bool yes) { return asking && action == 28 ? wanted : asking && action == 29 ? false : yes; } // what 71CC68 hears: a press once, however long the tick lasts
HOOK(0071CC68) { const unsigned long long t = kbm_now(); if (t - skip_asked.exchange(t) > 1000) kz_log("cut scene: a real-time scene runs (it listens for the skip button)"); const u32 self = (u32)ctx.r[3]; const u32 world = ld32(P(0x1420000 - 16336)), man = world ? ld32(P(world + 64)) : 0; wanted = kz3_skip_pressed(man ? ld32(P(man + 188)) : 0); asking = true; orig_0071CC68(ctx, base); asking = false;
    static const bool tell = getenv("KZ_ASK_LOG") != nullptr; if (tell) { const u32 seq = ld32(P(self + 20)), res = seq ? ld32(P(seq + 228)) : 0; static u32 last[5]; const u32 now[5] = { self, ld8(P(ld32(P(self + 16)) + 61)), ld8(P(self + 24)), seq ? ld32(P(seq + 340)) : 0, res ? ld32(P(res + 160)) : 0 };
        if (memcmp(last, now, sizeof now)) { memcpy(last, now, sizeof now); kz_log("cut scene: %08X never %u pressed %u at %u of %u sequence %08X", now[0], now[1], now[2], now[3], now[4], seq); } } }
// A skipped scene's speech and score (27 Dec 2026, the user: "double audio .. after you skip it the audio still plays in the background"). A scene starts them as localized sounds (7160D0 -> 810690, which adds a record to
// the list at +DC of the object at [13D0000 + 7C18]); when the scene stops, 716200 only takes the speaker off that record (807E40) and the sound runs to its end: up to 15 s of the old scene under the play and its own
// speech. The engine's code, so the PS3's too. Now what a scene started and still runs is ended by the engine's own stop for one record, 807720 (sounds and subtitle), but only when the scene ends by a skip (state 2, set by
// 726EEC, which 71CC68 alone calls; in co-op the other player's skip arrives as the same state). A scene that plays to its end keeps every tail. KZ_SCENE_TAILS=1: as before.
//   record {+4 state, 0 free; +8 +C +10 +14 its up to four sounds; +18 the sentence's name}
PPU_FUNC(sub_00807720);
struct Speech { u32 scene, at, is[5]; bool same() const { for (u32 i = 0; i < 5; i++) if (ld32(P(at + 8 + 4 * i)) != is[i]) return false; return ld32(P(at + 4)) != 0; } };
static std::mutex speech_lock; static std::vector<Speech> speeches;
static u32 speech_list(u32& n) { const u32 o = ld32(P(0x13D0000 + 0x7C18)); n = o ? ld32(P(o + 220)) : 0; return n ? ld32(P(o + 224)) : 0; }
static void speech_prune() { u32 n; const u32 l = speech_list(n); std::erase_if(speeches, [&](const Speech& s) { for (u32 i = 0; i < n; i++) if (ld32(P(l + 4 * i)) == s.at) return !s.same(); return true; }); }
HOOK(007160D0) { const u32 rep = (u32)ctx.r[3]; u32 n0, n1; speech_list(n0); orig_007160D0(ctx, base); const u32 l = speech_list(n1), ev = ld32(P(rep + 12)); if (n1 != n0 + 1 || !ev) return;
    Speech s{ ld32(P(ev + 20)), ld32(P(l + 4 * n0)) }; for (u32 i = 0; i < 5; i++) s.is[i] = ld32(P(s.at + 8 + 4 * i)); std::lock_guard g(speech_lock); speech_prune(); std::erase_if(speeches, [&](const Speech& o) { return o.at == s.at; }); speeches.push_back(s); }
HOOK(007248BC) { const u32 scene = (u32)ctx.r[3]; const bool skipped = ld8(P(scene + 328)) && ld32(P(scene + 332)) == 2; orig_007248BC(ctx, base); static const bool tails = getenv("KZ_SCENE_TAILS") != nullptr; if (!skipped || tails) return;
    std::vector<u32> end; { std::lock_guard g(speech_lock); speech_prune(); std::erase_if(speeches, [&](const Speech& s) { if (s.scene != scene) return false; end.push_back(s.at); return true; }); }
    for (u32 at : end) { PPUContext c = ctx; c.r[1] -= 0x200; c.r[3] = at; sub_00807720(c, base); }
    kz_log("cut scene: skipped at tick %u, %zu of its speeches ended with it", ld32(P(scene + 340)), end.size()); }
bool kz3_cut_scene() { return kbm_now() - skip_asked < 300; }
bool kz3_skip_asked() { return kz3_cut_scene() || kz3_death_camera(); }
#else
bool kz3_cut_scene() { return false; } bool kz3_death_camera() { return false; }
#endif
