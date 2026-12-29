// Even frames, above all below the limit (27 Dec 2026). The engine moves its world on by the time that went by since the last frame, and a picture was shown the moment it was done. Below the limit
// both jitter, each in its own way: at 4K and 220 fps one frame lasted 21 % of a frame longer or shorter than the one before, and what moved on the screen was off by 19 % of a step. Here
//  - the game's step (7C9CF8) follows the clock evenly: a filter of position and speed instead of the last frame's own length. It runs neither ahead nor behind by more than a few ms, and sums up to the real time;
//  - every picture carries the time it shows, and goes out as long after that as most of the last ones needed (at most half a frame later than it could: Pace::due). A thread of its own waits
//    (vk.cpp, shower_main), so neither the engine nor the GPU stands still for it and the frame rate stays what it was.
// Where the engine's blanks follow a monitor with a fixed refresh, pictures go out as soon as they are done, as before. KZ_PACING=0: all as before. KZ_PACE_LOG=file: records for build/pacesim.py.
#include "hle.h"
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
u64 gcm_time_ns(); u64 kz_timebase(); u64 gcm_blank_ns(); bool gcm_follows_display();
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
static const char mode = [] { const char* e = getenv("KZ_PACING"); return e ? *e : '1'; }(); bool pace_on() { return mode != '0'; } // m: measures as with it, but changes nothing
// records of 24 bytes {what << 32 | thread, time in ns, value}: 1 the step (ticks gone by << 32 | ticks given), 2 flip queued, 3 flip carried out, 4 picture done (the time it shows), 5 shown (how long it was held)
void pace_note(u32 what, u64 value) {
    static FILE* f = [] { const char* e = getenv("KZ_PACE_LOG"); return e ? fopen(e, "wb") : nullptr; }(); if (!f) return;
    static std::mutex m; std::lock_guard g(m); const u64 r[3] = { (u64)what << 32 | GetCurrentThreadId(), gcm_time_ns(), value }; fwrite(r, 8, 3, f); static u32 n; if (++n % 256 == 0) fflush(f);
}
// ---- the time a frame shows, in gcm_time_ns
static std::atomic<u64> world_ns{ 0 }, length_ns{ 0 }; // of the frame that is being made; how long frames are of late
u64 pace_world() { const u64 w = world_ns; return w && pace_on() && gcm_time_ns() - w + 50000000 < 150000000 ? w : 0; } // 0: nobody keeps it (menus, loading)
#if KZ_GAME == 3
HOOK(007C9CF8) { // (the game's clock) -> time base ticks to go on by. +70 when it last went on, set to now afterwards (3285C8); the engine itself limits what it gives to its next step but one
    const u32 self = (u32)ctx.r[3]; if (!pace_on() || mode == 'm') { const u64 last = ld64(P(self + 0x70)); orig_007C9CF8(ctx, base); if (pace_on()) world_ns = gcm_time_ns(); pace_note(1, (u64)(u32)(kz_timebase() - last) << 32 | (u32)ctx.r[3]); return; }
    static u32 whose; static u64 before; static double ahead, length; constexpr double MS = 79800; // ticks: when it was here last; how far the game's time is ahead of the clock; how long a frame is
    const u64 last = ld64(P(self + 0x70)), now = kz_timebase(); const double raw = (double)(s64)(now - last); double step = raw; const bool goes_on = self == whose && length > 0 && (s64)(last - before) < (s64)MS && raw > 0 && raw < 60 * MS;
    if (goes_on) {
        const double blank = gcm_blank_ns() * 79.8e-3; const bool beat = blank > 0 && std::fabs(length - blank) < .03 * blank && std::fabs(ahead) < .25 * blank; // the frames keep up with the limit: then the time goes on by exactly that
        const double by_itself = beat ? blank : length, off = raw - ahead - by_itself, near_ = std::min(std::max(off, -1.5 * length), 1.5 * length); // where the clock is, seen from where the game's time would go by itself
        step = std::max(by_itself + (beat ? .02 : .3) * near_, .3 * length); length += beat ? .05 * (std::min(raw, 2 * blank) - length) : .05 * near_; length = std::max(length, .5 * MS); ahead += step - raw; if (ahead > 40 * MS || ahead < -40 * MS) { step = std::max(raw - (ahead - (step - raw)), 0.); ahead = 0; }
    } else { ahead = 0; length = std::min(std::max(raw, .5 * MS), 34 * MS); }
    whose = self; before = now; const u64 give = (u64)step; if (goes_on) st64(P(self + 0x70), kz_timebase() - give);
    orig_007C9CF8(ctx, base); const double got = (double)(u32)ctx.r[3]; if (goes_on && got + .1 * MS < step) { ahead = 0; length = 0; } // the engine gave less than was asked for
    length_ns = (u64)(length / 79.8e-3); world_ns = gcm_time_ns() + (s64)(ahead / 79.8e-3); pace_note(1, (u64)(u32)raw << 32 | (u32)ctx.r[3]);
}
#endif
// ---- it goes along with the picture: the engine's thread queues one flip per frame, the queue thread takes them in the same order
static std::atomic<u64> ring[64]; static std::atomic<u32> put{ 0 }, got{ 0 }; static std::atomic<u64> flip_shows{ 0 };
void pace_queue_flip() { static u64 last; u64 w = pace_world(); if (w == last) w = 0; else last = w; const u32 n = put; ring[n % 64] = w; put = n + 1; pace_note(2, w); }
void pace_take_flip() { u32 n = got; const u32 p = put; if (p - n > 64) n = p; u64 w = 0; if (n != p) { w = ring[n % 64]; n++; } got = n; flip_shows = w; pace_note(3, w); }
u64 pace_flip_shows() { return flip_shows.exchange(0); }
// ---- when to show it. One thread's
u64 pace_due(u64 world, u64 ready) {
    static double took[48]; static u32 n; static u64 last; if (!world || !pace_on() || mode == 'm' || gcm_follows_display()) { n = 0; return ready; }
    if (ready - last > 200000000) n = 0; last = ready; took[n++ % 48] = (double)(s64)(ready - world); double s[48]; const u32 k = std::min(n, 48u); std::copy(took, took + k, s); const u32 at = std::min(k - 1, k * 85 / 100); std::nth_element(s, s + at, s + k);
    const u64 most = std::min<u64>(length_ns / 2, 8000000); const s64 due = (s64)world + (s64)s[at]; return due <= (s64)ready ? ready : std::min((u64)due, ready + most);
}
