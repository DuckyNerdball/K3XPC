// The larger copies between memory and the SPUs' local stores (spu_transfer in kz/spu_context.h, for more than 1 KB; linux/game/prefix.h leads them here), and the SPU programs that need not be copied.
// Whenever an SPU of the job manager changes to another job, it loads that job's program, up to 120 KB, and that was 2.7 % of all processor time on a Steam Deck, besides what it pushed out of the second cache (512 KB for two SPUs). Here
// the translation of the program runs: nothing reads its instructions. So they are left out, and only the rest is copied: the module's header, the jump tables among the instructions (job_tables.inc) and the constants behind them.
// Only for the programs of the EBOOT itself, the jobs' and the sound's, whose images are constant. KZ_JOB_TEXT=copy: everything as on the console; =poison: rubbish instead of the instructions, so that something that read them after all would show.
#include "../../runtime/src/runtime.h"
#include "kz/game_link.h"
#include "kz/spu_context.h"
u64 gcm_flips();
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

static const char how = [] { const char* e = getenv("KZ_JOB_TEXT"); return e ? *e : 's'; }();
static constexpr u32 MARK = 0xC0DEC0DE; // the word at 0x20 of a module's header
struct Gap { u16 at, words; }; struct Tables { const char* name; u32 words; std::vector<Gap> gaps; };
static const std::vector<Tables>& tables() { static const std::vector<Tables> t = {
#include "job_tables.inc"
    }; return t; }
struct Part { u32 from, to; }; struct Image { std::vector<Part> kept; }; // addresses; what lies before and behind the image belongs to the first and the last part
static Image images[256]; static const char* names[256]; static std::atomic<u8> image_of[1 << 20]; // by page of 4 KB; of two images that share one, the first
static u8 learn(u32 ea) {
    static std::mutex m; std::lock_guard g(m); static u32 n = 0; if (u8 i = image_of[ea >> 12]) return i; const kz::SpuProgram* p = kz::spu_find_program(g_mem + ea); if (!p || p->guest_addr != ea || p->link_base != 0x4000 || n == 255) return 0;
    const Tables* t = nullptr; for (auto& x : tables()) if (!strcmp(x.name, p->name) && x.words == p->text_words) t = &x; const u32 text = ea + (p->text_base - p->link_base), end = text + p->text_words * 4; if (!t || end > ea + p->image_size) return 0;
    auto& k = images[++n].kept; names[n] = p->name; k = { { 0, (text + 15) & ~15u } }; auto keep = [&](u32 a, u32 b) { a &= ~15u; if (a <= k.back().to + 48) k.back().to = std::max(k.back().to, b); else k.push_back({ a, b }); };
    for (auto& x : t->gaps) { const u32 a = text + x.at * 4u, b = a + x.words * 4u; bool empty = true; for (u32 i = a; i < b; i += 4) { const u32 w = ld32(g_mem + i); empty &= !w || (w & 0xFFFFFF80) == 0x40200000 || (w & 0xFFFFFF80) == 0x00200000; } if (!empty) keep(a, (b + 15) & ~15u); } // padding: nop and lnop
    keep(end, ~0u); for (u32 a = ea >> 12; a <= (ea + p->image_size - 1) >> 12; a++) if (!image_of[a]) image_of[a].store((u8)n, std::memory_order_release);
    return image_of[ea >> 12];
}
// Where headers were put in this SPU's local store. A module is found by its header (find_plugin in spurs.cpp), so one that the console would have overwritten with instructions must go here as well.
struct Heads { u8* at[24]; u32 n; void add(u8* d) { for (u32 i = 0; i < n; i++) if (at[i] == d) return; if (n == 24) { memmove(at, at + 1, sizeof at - sizeof *at); n--; } at[n++] = d; } }; static thread_local Heads heads;

// KZ_JOB_TEXT=log: how much is copied, and what, every 5 s
struct Seen { std::atomic<u64> n, bytes, left; }; static Seen seen[256]; static void look(u32 i, size_t n, size_t left) {
    auto& x = seen[i]; x.n++; x.bytes += n; x.left += left; static std::atomic<u64> next{ 0 }; const u64 t = gcm_flips(); u64 w = next; if (t < w || !next.compare_exchange_strong(w, t + 300)) return; std::string o; char b[90];
    for (int k = 0; k < 256; k++) if (const u64 c = seen[k].n.exchange(0)) { snprintf(b, sizeof b, " %s %.1fx %.1f KB, left out %.1f;", k == 255 ? "back" : k == 254 ? "light probes" : k ? names[k] : "other", c / 300., seen[k].bytes.exchange(0) / 300. / 1024, seen[k].left.exchange(0) / 300. / 1024); o += b; } kz_log("copies a frame:%s", o.c_str()); }
size_t probe_copy(u8* to, const u8* from, size_t n); // probe_search.cpp
extern "C" __attribute__((visibility("default"))) void* kz_block_copy(void* to, const void* from, size_t n) {
    u8* const d = (u8*)to; const u8* const s = (const u8*)from; const size_t at = (size_t)(s - g_mem);
    if (at >> 32 || how == 'c') { if (how == 'l') look(255, n, 0); return memcpy(d, s, n); }
    if (const size_t k = probe_copy(d, s, n)) { if (how == 'l') look(254, k, k); if (k < n) memcpy(d + k, s + k, n - k); return to; }
    const u32 ea = (u32)at; u8 i = image_of[ea >> 12].load(std::memory_order_acquire); if (!(ea & 15) && n >= 0x30) if (u32 w; memcpy(&w, s + 0x20, 4), w == __builtin_bswap32(MARK)) { heads.add(d); if (!i) i = learn(ea); }
    if (!i) { if (how == 'l') look(0, n, 0); return memcpy(d, s, n); }
    const u32 end = ea + (u32)n; u32 done = ea, left = 0; auto& k = images[i].kept; auto leave = [&](u32 a, u32 b) { // the instructions from a to b are not copied
        u8* const x = d + (a - ea), * const y = d + (b - ea); if (how == 'p') memset(x, 0xA5, y - x); left += (u32)(y - x);
        for (u32 j = 0; j < heads.n;) if (u8* const h = heads.at[j] + 0x20; h >= x && h < y) { memset(h, 0, 4); heads.at[j] = heads.at[--heads.n]; } else j++; };
    size_t lo = 0, hi = k.size(); while (hi - lo > 1) { const size_t mid = (lo + hi) / 2; if (k[mid].from <= ea) lo = mid; else hi = mid; }
    for (size_t j = lo; j < k.size() && k[j].from < end; j++) { const u32 a = std::max(k[j].from, ea), b = std::min(k[j].to, end); if (a >= b) continue; if (a > done) leave(done, a); memcpy(d + (a - ea), s + (a - ea), b - a); done = b; }
    if (done < end) leave(done, end); if (how == 'l') look(i, n, left); return to;
}
