// Pausing a movie (docs/INPUT.md, "Movies"). On the console X skips the intro and the credits. Here START on a controller or the key for PAUSE (Esc) stops the
// movie and shows a menu with one entry, SKIP; X, Enter, Space or a click takes it, START, Esc or O goes back to the movie. X alone no longer skips.
//
// The movie player of the engine has a dozen threads and paces pictures by the sound; stopping only the sound clock or only the decoders leaves it stuttering
// or stopped for good. So the whole game stands still: every game thread waits at its next system call (runtime.cpp, kz_freeze), the sound ports and the game's
// clock stop, and the renderer shows the last picture with the menu. Afterwards nothing has seen time pass. SKIP presses X for the game once it runs again.
//
// Killzone 3: the films of the start (logo, story, intro), whose pages say when they open and close (port_menu.cpp, k3_intro, ceTrace("PORTO")). SKIP leads to the title screen from
// each of them. It is locked, with LOADING, until the game has loaded nothing for half a second (fs_archive_quiet_ms). The films before levels have the game's own pause (k3_film).
#include "runtime.h"
#include "kbm.h"
#include "pad.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

extern std::atomic<bool> audio_paused, audio_hush;                     // audio.cpp
void rsx_pause_progress(float done);                                   // gpu/pause_screen.cpp: the LOADING bar, 0..1
bool pad_host_state(PadState& p);                                      // input.cpp: all controllers, read here and now
void rsx_pause_screen(int state, bool keyboard);                       // gpu/pause_screen.cpp: 0 off, 1 the menu (game frozen), 2 LOADING (game running)
void gcm_skip_vblanks();                                               // gcm.cpp: blanks that passed while frozen are not handed to the game
u32 kbm_presses(int key);                                              // kbm.cpp

static std::mutex lock; static std::string movie_name; static std::atomic<u64> last_picture{ 0 }, skip_until{ 0 }; static std::atomic<bool> paused{ false }, video_open{ false };
static u64 now_ms() { return GetTickCount64(); }
// Only the films: the menu's background and the dummy are movies too, and attract movies end with any button anyway.
// SKIP waits for the game: 1.29's intro takes X only once a timer of 18 s (game time) has run, which its page reports (port_menu.cpp,
// edit_intro, ceTrace("PORTF")). The credits have no timer. Should the report not come, 21 s of game time stand in for it.
static std::atomic<bool> can_skip{ true }; static std::atomic<u64> film_open_us{ 0 }; constexpr double INTRO_WAIT_S = 18;
void movie_opened(const char* path) {
    std::string n = path; size_t s = n.find_last_of("/\\"); if (s != n.npos) n = n.substr(s + 1); std::lock_guard g(lock); movie_name = n;
    if (!_strnicmp(n.c_str(), "GameIntro", 9)) { can_skip = false; film_open_us = kz_guest_us(); } else if (!_strnicmp(n.c_str(), "Credits", 7)) can_skip = true;
}
void movie_can_skip() { if (!can_skip.exchange(true)) kz_log("movie: the game lets the film be skipped now"); }
// Killzone 3: 0, or which film of the start is on
static std::atomic<int> k3_page{ 0 }; static std::atomic<bool> let_go{ false }; static std::atomic<float> k3_bar{ 0 }; u64 fs_archive_quiet_ms(); // fs.cpp
static double since_open_s();
void movie_k3_page(int n) {
    if (k3_page.exchange(n) == n) return; static const char* const what[] = { "closed", "logo", "story", "intro" };
    if (n) { static std::atomic<bool> first{ true }; if (first.exchange(false)) { can_skip = false; film_open_us = kz_guest_us(); } std::lock_guard g(lock); movie_name = what[n & 3]; }
    kz_log("movie: %s", what[n & 3]);
}
static bool k3_loaded() { // true from then on; after 30 s of film in any case
    if (can_skip) return true; const double s = since_open_s(), quiet = fs_archive_quiet_ms() / 1000.0;
    k3_bar = std::max<float>(k3_bar, (float)std::min({ 1.0, s / .5, quiet / .5 })); if ((s < .5 || quiet < .5) && s < 30) return false;
    if (!can_skip.exchange(true)) kz_log("movie: the game is loaded, %.1f s after the first film began", s); return true;
}
static double since_open_s() { return (kz_guest_us() - film_open_us) / 1e6; }
static bool ready() { if (KZ_GAME == 3) return k3_loaded(); return can_skip || since_open_s() > INTRO_WAIT_S + 3; }
void movie_video(bool open) { video_open = open; if (!open) last_picture = 0; }
void movie_picture() { last_picture = now_ms(); }
static bool is_open() { return KZ_GAME == 3 ? k3_page != 0 : video_open.load(); }
static bool film() {
    if (KZ_GAME == 3) return k3_page != 0;
    if (!video_open || now_ms() - last_picture > 1000) return false; std::lock_guard g(lock);
    return !_strnicmp(movie_name.c_str(), "GameIntro", 9) || !_strnicmp(movie_name.c_str(), "Credits", 7);
}
bool movie_paused() { return paused; }
bool movie_start_films() { return k3_page != 0; }                          // Killzone 3: logo, story or intro (gpu/warm.cpp)
// Every controller read the game makes (input.cpp): during a film X and START are ours; after SKIP the game sees X for a moment.
void movie_filter_pad(PadState& p) {
    if (static const bool off = [] { const char* e = getenv("KZ_MOVIE_FILTER"); return e && *e == '0'; }(); off) return; // tests: the game sees the controller as it is
    // After SKIP the game sees X tapped (200 ms down, 200 ms up) until the film has closed, three seconds at most: SKIP is offered only once
    // the game takes X (ready()), so the first press ends the film.
    if (const u64 now = now_ms(); now < skip_until) { if (!is_open()) skip_until = 0; else { if ((now / 200) % 2 == 0) p.d2 |= 0x40; else p.d2 &= ~0x40; p.d1 &= ~8; return; } }
    // The button that took SKIP may still be down when the title screen opens, which would take it for its own: Killzone 3 sees none until it was let go.
    if (KZ_GAME == 3 && film()) { p.d2 &= ~0x60; p.d1 &= ~8; let_go = true; return; }
    if (let_go) { if ((p.d2 & 0x60) || (p.d1 & 8)) { p.d2 &= ~0x60; p.d1 &= ~8; } else let_go = false; }
    if (film()) { p.d2 &= ~0x40; p.d1 &= ~8; }
}
static void set_paused(bool on, bool keyboard) {
    if (on == paused) return;
    if (on) { kz_freeze(true); kz_clock_stop(true); audio_paused = true; rsx_pause_screen(1, keyboard); kz_log("movie: paused (%s)", movie_name.c_str()); }
    else { rsx_pause_screen(0, keyboard); gcm_skip_vblanks(); audio_paused = false; kz_clock_stop(false); kz_freeze(false); kz_log("movie: goes on"); }
    paused = on;
}
static float loading_bar() { return KZ_GAME == 3 ? k3_bar.load() : (float)std::min(1.0, since_open_s() / INTRO_WAIT_S); }
void movie_pause_start() {
    if (const char* e = getenv("KZ_MOVIE_FILTER"); e && *e == '0') return;      // tests: no pause either, the game alone decides
    std::thread([] {
        SetThreadDescription(GetCurrentThread(), L"movie pause"); bool start = false, cross = false, circle = false, loading = false, keyboard = false; u32 keys[5]{}; u64 skipped_at = 0;
        const int watch[5] = { kbm_binding(A_PAUSE), 0x1C, 0x39, KEY_MOUSE1, 0x01 };
        for (;;) {
            Sleep(8); PadState p; pad_host_state(p); const bool s = p.d1 & 8, x = p.d2 & 0x40, o = p.d2 & 0x20, s_hit = s && !start, x_hit = x && !cross, o_hit = o && !circle; start = s; cross = x; circle = o;
            bool k[5]; for (int i = 0; i < 5; i++) { const u32 n = kbm_presses(watch[i]); k[i] = n != keys[i]; keys[i] = n; } // Esc counts as PAUSE if that is bound elsewhere
            if (KZ_GAME == 3 && film() && !paused) k3_loaded(); // from the first film on, so that it is known when START is pressed
            const bool back = k[0] || k[4], take = k[1] || k[2] || k[3];
            if (skipped_at && !is_open()) { kz_log("movie: closed %.1f s after SKIP", (now_ms() - skipped_at) / 1000.0); skipped_at = 0; }
            if (loading) { // before the game takes X: the menu shows LOADING over the film, which plays on unheard, as the game's timer must run
                auto leave = [&] { loading = false; audio_hush = false; rsx_pause_screen(0, keyboard); };
                if (!film()) { leave(); continue; }
                if (ready()) { leave(); set_paused(true, keyboard); continue; } // now a pause like any other, with SKIP
                rsx_pause_progress(loading_bar());
                if (s_hit || back || o_hit) { leave(); kz_log("movie: back to the film"); }
                continue;
            }
            if (!paused) {
                if ((s_hit || back) && film()) {
                    if (ready()) set_paused(true, back);
                    else { loading = true; keyboard = back; audio_hush = true; rsx_pause_progress(loading_bar()); rsx_pause_screen(2, back); if (KZ_GAME == 3) kz_log("movie: LOADING"); else kz_log("movie: LOADING, SKIP in %.1f s of the film", std::max(0.0, INTRO_WAIT_S - since_open_s())); }
                }
                continue;
            }
            if (s_hit || back || o_hit) set_paused(false, back);
            else if (x_hit || take) { skipped_at = now_ms(); skip_until = skipped_at + 3000; set_paused(false, take); kz_log("movie: skipped (%s)", x_hit ? "X" : "Enter, Space or a click"); }
        }
    }).detach();
}
