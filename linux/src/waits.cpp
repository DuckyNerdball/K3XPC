// Two places where the game's main thread waits for the SPUs by looking again and again: the scheduler of its fibers (C5804: until one of them may go on) and the wait for a job to end (1A9A7C). On the console that cost nothing, the thread
// had its half of the processor for itself. A Steam Deck has eight threads for eleven that work, and 2 ms of a frame went there. Here the thread looks for a moment and then lets others work.
// The functions are the game's own, written again; the module's are led here when it has been loaded (waits_install). KZ_WAITS=0: the module's; 1: looks on with pauses; 2: lets go of the processor (default)
#include "../../runtime/src/runtime.h"
#include "kz/ppu_ops.h"
#include <cstdlib>
#include <cstring>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

static const int how = [] { const char* e = getenv("KZ_WAITS"); return e ? atoi(e) : 2; }();
static inline void rest(int& n) { if (++n < 24 || how == 1) for (int i = 0; i < 4; i++) _mm_pause(); else sched_yield(); }
static inline void call(PPUContext& c, u8* base, u32 to) { kz_func_table[(to - kz_text_begin) / 4](c, base); }

// The fibers' scheduler. s: {.., 640 the slot that runs, 644 how many wait, 648 five slots of 24 bytes {what it waits for, its item (0: free), .., its context at 16, the value it waits for at 20}, 768 the next item, 772 the end of them}
static void __attribute__((noinline)) scheduler(PPUContext& __restrict ctx, u8* base) {
    auto w = [&](u32 a) { return (u32)ld32(base + a); }; const u32 s = (u32)ctx.r[3], sp = (u32)ctx.r[1] - 176; st64(base + sp, ctx.r[1]); st64(base + sp + 192, ctx.lr); // the frame as the game makes it: the callees keep their registers in it
    for (int k = 0; k < 5; k++) st64(base + sp + 120 + 8 * k, ctx.r[25 + k]); st64(base + sp + 160, ctx.r[30]); st64(base + sp + 168, ctx.r[31]); ctx.r[1] = sp;
    for (int n = 0;; rest(n)) {
        u32 room = 0; bool idle = true;
        if (!w(s + 644)) room = s + 648;
        else for (u32 i = 0; i < 5; i++) {
            const u32 slot = s + 648 + 24 * i; if (!w(slot + 4)) { room = slot; continue; }
            if ((u32)ld32(base + w(slot)) != w(slot + 20)) { idle = false; continue; }
            st32(base + slot, 0); const u32 waiting = w(s + 644); st32(base + s + 640, slot); st32(base + s + 644, waiting - 1); ctx.r[3] = w(slot + 16); ctx.r[4] = waiting; ctx.lr = 0xC58A4; return call(ctx, base, 0xC5B4C);
        }
        if (const u32 item = w(s + 768); item < w(s + 772) && room) {
            st32(base + room + 4, item); st32(base + s + 640, room); st32(base + s + 768, item + 8); ctx.r[4] = s; ctx.r[5] = w(item); ctx.r[3] = w(item + 4); ctx.r[6] = ctx.r[7] = w(room + 12); ctx.lr = 0xC58F8; return call(ctx, base, 0xC5C64);
        }
        if (idle) { st32(base + s + 640, 0); ctx.r[3] = s; st32(base + s + 768, 0); st32(base + s + 772, 0); st32(base + 20643840 - 22204, 0); ctx.lr = 0xC5918; return call(ctx, base, 0xC5B4C); }
    }
}
static void __attribute__((noinline)) job_ended(PPUContext& __restrict ctx, u8* base) {
    const u32 at = (u32)ld32(base + (u32)ld32(base + (u32)ctx.r[3] + 8) + 16); u32 v; for (int n = 0; !(v = __atomic_load_n((u32*)(base + at), __ATOMIC_SEQ_CST)); rest(n)); ctx.r[3] = __builtin_bswap32(v); __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
void waits_install() { // after kz_func_table was filled
    if (!how || !kz_func_count) return; const long page = sysconf(_SC_PAGESIZE); int done = 0;
    for (auto [guest, to] : { std::pair{ 0xC5804u, (void*)scheduler }, { 0x1A9A7Cu, (void*)job_ended } }) {
        u8* const f = (u8*)kz_func_table[(guest - kz_text_begin) / 4]; if (!f) continue; u8 jump[12] = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0 }; memcpy(jump + 2, &to, 8); // mov rax, to; jmp rax
        u8* const a = (u8*)((uintptr_t)f & ~(page - 1)); const size_t n = f + sizeof jump - a; if (mprotect(a, n, PROT_READ | PROT_WRITE | PROT_EXEC)) continue; memcpy(f, jump, sizeof jump); mprotect(a, n, PROT_READ | PROT_EXEC); done++;
    }
    if (done != 2) kz_log("the main thread's waits: %d of 2 led away", done);
}
