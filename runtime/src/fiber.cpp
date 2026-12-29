// Host side of the engine's own cooperative threads (0x71E10 save, 0x71F24 restore, used by 0x7203C, 0x72438, 0x72600, 0x72760): up to five
// work functions share the main thread and switch when they have to wait for a job. On the console that is a matter of loading other registers
// and another stack pointer. Here the translated functions also have frames on the host stack, so every guest context that is in use
// gets a host stack of its own (a Windows fiber), and the two change together.
//
// A context was either saved by code that is still inside its save call, then its fiber is resumed, or its stack pointer and entry were
// filled in by hand afterwards, then it is a new piece of work and starts on an empty fiber.
//
// Killzone 3 (0xC5A38 save, 0xC5B4C restore, 0xC5C64 start; the scheduler 0xC5804 with 0xC59F4 "run a group", 0xC57DC/0xC5A08 "wait", 0xC595C "end")
// does it differently, and the recompiler marks it by calling kz_context_point and kz_fiber_start (tools/ppurecomp/emit.cpp, save_call):
// - A context is saved by a function without a frame, "mflr r0; bl save", so restoring it returns from that function. The save call marks a point
//   (a jmp_buf in that function's frame) on the host stack of the thread that saved; each host stack waits in at most one such point.
// - A new thread starts at a function descriptor on a stack of its own (kz_fiber_start); it never returns, but ends by running the scheduler.
// - The scheduler runs on the stack of whoever called it and leaves it by restoring a context or starting a thread. A stack that waits in a saved
//   context is parked; one that does not has finished its work and is reused for the next thread.
// To resume a context the runtime goes to the host stack that waits in it, loads the registers with the guest's own restore routine there and jumps
// back to the point. Restoring a context that no stack waits in stops the game with a message.
#include "runtime.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <csetjmp>
#include <unordered_map>
#include <vector>

namespace {
struct Host {
    void* fiber = nullptr; u32 parked_as = 0; u32 start = 0; jmp_buf base;  // parked_as: context that resumes it, 0 = none; start: context to begin with when woken
    // Killzone 3
    u32 point = 0; jmp_buf at;                      // the saved context this stack waits in, and where its save call is
    enum Wake : u8 { NONE, RESUME, BEGIN } wake = NONE; u32 entry = 0, toc = 0; u64 sp = 0, a3 = 0, a4 = 0; // BEGIN: a thread to start
};
struct Saved { Host* host; u32 lr; u64 sp; };
struct Set { PPUContext* ctx = nullptr; Host main; Host* cur = &main; std::unordered_map<u32, Saved> saved; std::vector<Host*> idle; PPUFunc* load = nullptr; bool loading = false; u32 resumed = 0;
             bool points = false; std::vector<Host*> all{ &main }; }; // points: Killzone 3's way
}
static thread_local Set* tl;
static Set& set_of(PPUContext& ctx) { if (!tl) { tl = new Set; tl->ctx = &ctx; } return *tl; }

[[noreturn]] static void begin_thread(Set& s);
// Runs new pieces of work, one after the other. A piece of work never returns; it ends by restoring another context.
static __declspec(noinline) void begin(Set& s) {
    if (s.cur->entry) begin_thread(s);
    PPUContext& ctx = *s.ctx; u8* base = g_mem; ctx.r[3] = s.cur->start; s.cur->start = 0; s.loading = true; s.load(ctx, base); s.loading = false; // the guest's own routine loads the registers
    u32 entry = (u32)ctx.lr; ctx.lr = 0; KZ_CALL_INDIRECT(0, entry); kz_fatal(&ctx, "a cooperative thread returned from its entry function %08X", entry);
}
static void __stdcall fiber_main(void*) { Set& s = *tl; (void)_setjmp(s.cur->base); begin(s); }

void kz_context_saved(PPUContext& ctx, u32 c) { Set& s = set_of(ctx); s.saved[c] = { s.cur, (u32)ctx.r[0], ctx.r[1] }; } // the return address is in r0 at this point
static Saved* still_saved(Set& s, u32 c) { auto i = s.saved.find(c); return i != s.saved.end() && ld32(g_mem + c + 0xA0) == i->second.lr && ld64(g_mem + c + 0x90) == i->second.sp ? &i->second : nullptr; }

// ---- Killzone 3
void* kz_context_point(PPUContext& ctx, u32 c, PPUFunc* load) { Set& s = set_of(ctx); s.points = true; s.load = load; s.cur->point = c; return &s.cur->at; }

static Host* new_host(Set& s) {
    if (!s.idle.empty()) { Host* h = s.idle.back(); s.idle.pop_back(); return h; }
    if (!s.main.fiber) { s.main.fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH); if (!s.main.fiber) kz_fatal(s.ctx, "cannot create fibers (error %lu)", GetLastError()); }
    Host* h = new Host; h->fiber = CreateFiberEx(0x10000, 16 << 20, FIBER_FLAG_FLOAT_SWITCH, fiber_main, nullptr); if (!h->fiber) kz_fatal(s.ctx, "cannot create a fiber (error %lu)", GetLastError());
    s.all.push_back(h); return h;
}
// The registers of the context this stack waits in are loaded, and its save call returns.
[[noreturn]] static void resume_here(Set& s) {
    Host* me = s.cur; const u32 c = me->point; me->point = 0; s.saved.erase(c);
    PPUContext& ctx = *s.ctx; ctx.r[3] = c; s.loading = true; s.load(ctx, g_mem); s.loading = false;
    longjmp(me->at, 1);
}
// The current stack is left. Unless it waits in a saved context it has finished its work and can take the next thread.
static bool parked(Set& s, Host* h) { return h->point && still_saved(s, h->point) && still_saved(s, h->point)->host == h; }
static void leave(Set& s, Host* me) {
    if (parked(s, me)) return;
    if (me == &s.main) kz_fatal(s.ctx, "the main context was left without being saved (cooperative threads)");
    me->point = 0; s.idle.push_back(me);
}
// Back on this stack: either the context it waits in was restored, or it was idle and takes a new thread.
[[noreturn]] static void woken(Set& s, Host* me) {
    const Host::Wake w = me->wake; me->wake = Host::NONE;
    if (w == Host::RESUME) resume_here(s);
    if (w == Host::BEGIN) longjmp(me->base, 1);
    kz_fatal(s.ctx, "a cooperative thread's stack woke without a reason");
}
[[noreturn]] static void switch_to(Set& s, Host* to, Host::Wake why) { Host* me = s.cur; to->wake = why; s.cur = to; SwitchToFiber(to->fiber); woken(s, me); }

[[noreturn]] static void restore_points(Set& s, u32 target) {
    Host* h = nullptr; for (Host* x : s.all) if (x->point == target) { if (h) kz_fatal(s.ctx, "two stacks wait in context %08X", target); h = x; }
    const Saved* v = still_saved(s, target);
    if (!h || !v || v->host != h) kz_fatal(s.ctx, "context %08X is restored, but no cooperative thread waits in it (saved: %s)", target, v ? "on another stack" : "no, or changed since");
    Host* me = s.cur; if (h == me) resume_here(s);
    leave(s, me); switch_to(s, h, Host::RESUME);
}
[[noreturn]] static void begin_thread(Set& s) {
    Host* h = s.cur; PPUContext& ctx = *s.ctx; u8* base = g_mem; const u32 entry = h->entry; h->entry = 0;
    ctx.r[1] = h->sp; ctx.r[2] = h->toc; ctx.r[3] = h->a3; ctx.r[4] = h->a4; ctx.lr = entry; // the start routine leaves its own entry in lr
    KZ_CALL_INDIRECT(0, entry); kz_fatal(&ctx, "a cooperative thread returned from its entry function %08X", entry);
}
void kz_fiber_start(PPUContext& ctx, u8* base) {
    Set& s = set_of(ctx); s.points = true; Host* me = s.cur; const u32 d = (u32)ctx.r[5];
    if (!s.load) kz_fatal(&ctx, "a cooperative thread is started before any context was saved");
    auto fill = [&](Host* h) { h->entry = ld32(base + d); h->toc = ld32(base + d + 4); h->sp = ctx.r[6]; h->a3 = ctx.r[3]; h->a4 = ctx.r[4]; if (!h->entry) kz_fatal(&ctx, "a cooperative thread starts at a descriptor (%08X) without code", d); };
    if (!parked(s, me) && me != &s.main) { me->point = 0; fill(me); longjmp(me->base, 1); }       // the stack is free: the new thread starts on it
    leave(s, me); Host* to = new_host(s); fill(to); switch_to(s, to, Host::BEGIN);
}

// Returns the address of the context to load the registers from, on the host stack that belongs to it.
u32 kz_context_switch(PPUContext& ctx, u8*, u32 target, PPUFunc* load) {
    Set& s = set_of(ctx); if (s.loading) return target; s.load = load;
    if (s.points) restore_points(s, target);
    Host* me = s.cur; me->parked_as = 0;
    for (auto& [c, v] : s.saved) if (v.host == me && still_saved(s, c)) { if (me->parked_as) kz_fatal(&ctx, "two contexts (%08X, %08X) claim the same stack", c, me->parked_as); me->parked_as = c; }
    Saved* t = still_saved(s, target);
    if (t && t->host == me) { me->parked_as = 0; s.saved.erase(target); return target; }          // nobody else could run
    bool finished = !me->parked_as; Host* to;
    if (t) { to = t->host; if (to->parked_as != target) kz_fatal(&ctx, "context %08X is not waiting on its stack", target); s.saved.erase(target); s.resumed = target; }
    else {
        s.saved.erase(target);
        if (finished && me != &s.main) { me->start = target; longjmp(me->base, 1); }              // the next piece of work reuses this stack
        if (s.idle.empty()) {
            if (!s.main.fiber) { s.main.fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH); if (!s.main.fiber) kz_fatal(&ctx, "cannot create fibers (error %lu)", GetLastError()); }
            to = new Host; to->fiber = CreateFiberEx(0x10000, 16 << 20, FIBER_FLAG_FLOAT_SWITCH, fiber_main, nullptr); if (!to->fiber) kz_fatal(&ctx, "cannot create a fiber (error %lu)", GetLastError());
        } else { to = s.idle.back(); s.idle.pop_back(); }
        to->start = target;
    }
    if (finished) { if (me == &s.main) kz_fatal(&ctx, "the main context was left without being saved"); s.idle.push_back(me); }
    s.cur = to; SwitchToFiber(to->fiber);
    if (me->start) longjmp(me->base, 1);                                                          // woken from the idle list
    me->parked_as = 0; return s.resumed;
}
