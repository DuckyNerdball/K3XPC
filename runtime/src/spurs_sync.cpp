// PPU side of SPURS event flags and lock-free queues. The SPU side is library code inside the SPU programs (Killzone 2's elf05 has both; Killzone 3's
// elf14 sets flags and pops queues, elf00 waits on flags), so the structures must match what that code does with them.
#include "hle.h"
#include "spurs.h"
#include <cstring>
#include <thread>

// ---- notification of PPU threads: an SPU port whose events a native semaphore counts
static int port_sem_create(Inst& in) {
    std::lock_guard g(in.port_lock); for (u32 n = 16; n < 64; n++) if (!in.ports[n].used) { in.ports[n] = { 0, std::make_shared<PortSem>(), true }; return (int)n; }
    return -1;
}
static void port_free(Inst& in, u32 n) { std::lock_guard g(in.port_lock); if (n < 64) in.ports[n] = {}; }
static void port_wait(Inst& in, u32 n) {
    std::shared_ptr<PortSem> s; { std::lock_guard g(in.port_lock); if (n < 64) s = in.ports[n].sem; }
    if (!s) kz_fatal(nullptr, "waits on SPU port %u, which has no queue", n);
    std::unique_lock l(s->m); s->cv.wait(l, [&] { return s->n != 0; }); s->n--;
}
static void port_post(Inst& in, u32 n) { // as an SPU's event to that port would
    std::shared_ptr<PortSem> s; { std::lock_guard g(in.port_lock); if (n < 64) s = in.ports[n].sem; }
    if (!s) kz_fatal(nullptr, "event to SPU port %u, which has no queue", n);
    { std::lock_guard g(s->m); s->n++; } s->cv.notify_all();
}
// The taskset of a task that SPU library code names by workload (elf14 9720): the argument in the instance's workload table.
static u32 wkl_taskset(u32 spurs, u32 wid, u32 ea) {
    if (wid >= WKL_MAX) kz_fatal(nullptr, "%08X: a waiting task names workload %u", ea, wid);
    return (u32)ld64(P(spurs + S_WKLINFO + wid * 32 + 8));
}

// ---- event flags, one line: u16 bits, SPU slots whose event arrived, PPU wait mask; u8 PPU slot << 4 | mode, PPU event arrived;
// u16 used SPU slots, their modes; u8 port, by-workload, direction, clear mode; u16 SPU wait masks[16], received bits[16];
// u8 waiting task[16], its workload[16]; u64 taskset, or spurs when by-workload is set
enum : u32 { F_BITS = 0, F_ARRIVED = 2, F_PPU_MASK = 4, F_PPU_MODE = 6, F_PPU_DONE = 7, F_USED = 8, F_MODES = 10, F_PORT = 12, F_IWL = 13, F_DIR = 14, F_CLEAR = 15, F_MASKS = 0x10, F_RECEIVED = 0x30, F_TASK = 0x50, F_WKL = 0x60, F_ADDR = 0x70 };
enum : u32 { SPU2SPU = 0, SPU2PPU = 1, PPU2SPU = 2, ANY2ANY = 3 };
static Inst* flag_inst(u32 f) { u32 a = (u32)ld64(P(f + F_ADDR)), wid; return ld8(P(f + F_IWL)) ? find_inst(a) : a ? taskset_inst(a, wid) : nullptr; }

HLE(_cellSpursEventFlagInitialize) { // (spurs, taskset, flag, clear mode, direction): spurs when tasks of several sets use it
    u32 s = A32(0), t = A32(1), f = A32(2), wid; if (!s && !t) RET(TASK_E | E_NULL); NEED(f, 128, TASK_E); if (A32(3) > 1 || A32(4) > 3) RET(TASK_E | E_INVAL);
    if (t ? !taskset_inst(t, wid) : !find_inst(s)) RET(TASK_E | E_STAT);
    memset(P(f), 0, 128); st8(P(f + F_PORT), 0xFF); st8(P(f + F_IWL), t ? 0 : 1); st8(P(f + F_DIR), (u8)A32(4)); st8(P(f + F_CLEAR), (u8)A32(3)); st64(P(f + F_ADDR), t ? t : s); RET(OK);
}
HLE(cellSpursEventFlagAttachLv2EventQueue) {
    NEED(A(0), 128, TASK_E); u32 f = A32(0), d = ld8(P(f + F_DIR)); Inst* in = flag_inst(f); if (!in) RET(TASK_E | E_STAT); if (d != SPU2PPU && d != ANY2ANY) RET(TASK_E | E_PERM);
    if (ld8(P(f + F_PORT)) != 0xFF) RET(TASK_E | E_STAT);
    int n = port_sem_create(*in); if (n < 0) RET(TASK_E | E_BUSY);
    line_update(f, [&](u8* l) { l[F_PORT] = (u8)n; return true; }); RET(OK);
}
HLE(cellSpursEventFlagDetachLv2EventQueue) {
    NEED(A(0), 128, TASK_E); u32 f = A32(0), n = ld8(P(f + F_PORT)); Inst* in = flag_inst(f); if (!in || n == 0xFF) RET(TASK_E | E_STAT);
    if (ld16(P(f + F_PPU_MASK)) || ld8(P(f + F_PPU_DONE))) RET(TASK_E | E_BUSY);
    line_update(f, [&](u8* l) { l[F_PORT] = 0xFF; return true; }); port_free(*in, n); RET(OK);
}
// Set by the PPU (Killzone 3's Bink: PPU to SPU), the mirror of the SPU library's set (elf14 8FF0..93D4). An SPU waiter (elf00 12C48) has its slot in
// the used set with mask, mode (1 = all) and task; a set gives every pending slot (used, not yet arrived) whose condition holds the bits it waits for,
// ORed into its received bits, marks it arrived and signals the task, which takes the bits and frees the slot. Bits that reached any waiter are cleared
// in clear mode 0. A waiting PPU thread (any to any) gets its bits, the arrived mark and an event to the flag's port.
HLE(cellSpursEventFlagSet) { // (flag, u16 bits)
    u32 f = A32(0), d; NEED(f, 128, TASK_E); d = ld8(P(f + F_DIR)); if (d != PPU2SPU && d != ANY2ANY) RET(TASK_E | E_PERM);
    Inst* in = flag_inst(f); if (!in) RET(TASK_E | E_STAT);
    u16 set = (u16)A32(1), wake = 0; bool ppu = false;
    line_update(f, [&](u8* l) {
        u16 bits = ld16(l + F_BITS) | set, given = 0, modes = ld16(l + F_MODES), pending = ld16(l + F_USED) & ~ld16(l + F_ARRIVED); wake = 0;
        for (u32 i = 0; i < 16; i++) {
            u16 b = (u16)(0x8000 >> i), m = ld16(l + F_MASKS + i * 2), hit = m & bits; if (!(pending & b) || !(hit == m || (!(modes & b) && hit))) continue;
            st16(l + F_RECEIVED + i * 2, ld16(l + F_RECEIVED + i * 2) | hit); wake |= b; given |= hit;
        }
        st16(l + F_ARRIVED, ld16(l + F_ARRIVED) | wake);
        if (d == ANY2ANY) if (u16 m = ld16(l + F_PPU_MASK), hit = m & bits; m && (hit == m || (!(l[F_PPU_MODE] & 15) && hit))) {
            st16(l + F_RECEIVED + (l[F_PPU_MODE] >> 4) * 2, hit); l[F_PPU_DONE] = 1; st16(l + F_PPU_MASK, 0); given |= hit; ppu = true;
        }
        st16(l + F_BITS, l[F_CLEAR] ? bits : bits & ~given); return true;
    });
    u32 a = (u32)ld64(P(f + F_ADDR)); bool iwl = ld8(P(f + F_IWL));
    for (u32 i = 0; i < 16; i++) if (wake & 0x8000 >> i) signal_task(iwl ? wkl_taskset(a, ld8(P(f + F_WKL + i)), f) : a, ld8(P(f + F_TASK + i)));
    if (ppu) { u32 n = ld8(P(f + F_PORT)); if (n > 63) kz_fatal(&ctx, "SPURS event flag %08X: a PPU thread waits, but no event queue is attached", f); port_post(*in, n); }
    RET(OK);
}
// Sets bits as a task does, for native code that does a task's work (kz3_unpack.cpp). Only flags that tasks set and the PPU waits for.
bool event_flag_from_task(u32 f) { return f && !(f & 127) && ld8(P(f + F_DIR)) == SPU2PPU && flag_inst(f); }
void event_flag_set(u32 f, u16 set) {
    bool wake = false; line_update(f, [&](u8* l) {
        u16 bits = ld16(l + F_BITS) | set; const u16 want = ld16(l + F_PPU_MASK), hit = bits & want; const u32 how = l[F_PPU_MODE]; wake = want && !l[F_PPU_DONE] && (how & 15 ? hit == want : hit != 0);
        if (wake) { st16(l + F_RECEIVED + (how >> 4) * 2, hit); st16(l + F_PPU_MASK, 0); l[F_PPU_DONE] = 1; if (!l[F_CLEAR]) bits &= ~hit; } st16(l + F_BITS, bits); return true; });
    if (wake) if (const u32 n = ld8(P(f + F_PORT)); n < 64) port_post(*flag_inst(f), n);
}
HLE(cellSpursEventFlagClear) { NEED(A(0), 128, TASK_E); u16 b = (u16)A32(1); line_update(A32(0), [&](u8* l) { st16(l + F_BITS, ld16(l + F_BITS) & ~b); return true; }); RET(OK); }
HLE(cellSpursEventFlagWait) { // (flag, u16 mask and result*, mode): mode 0 any, 1 all
    u32 f = A32(0), m = A32(1), mode = A32(2); NEED(f, 128, TASK_E); if (!m) RET(TASK_E | E_NULL); if (mode > 1) RET(TASK_E | E_INVAL);
    u32 d = ld8(P(f + F_DIR)); if (d != SPU2PPU && d != ANY2ANY) RET(TASK_E | E_PERM); if (ld8(P(f + F_PORT)) == 0xFF) RET(TASK_E | E_STAT);
    Inst* in = flag_inst(f); if (!in) RET(TASK_E | E_STAT);
    u16 want = ld16(P(m)), got = 0; u32 slot = 0; enum { NOW, SLEEP, BUSY } r = NOW;
    line_update(f, [&](u8* l) {
        u16 bits = ld16(l + F_BITS), hit = bits & want;
        if (l[F_PPU_DONE] || ld16(l + F_PPU_MASK)) { r = BUSY; return false; }
        if (mode ? hit == want : hit != 0) { got = hit; if (!l[F_CLEAR]) st16(l + F_BITS, bits & ~hit); return true; }
        u16 used = ld16(l + F_USED); if (d == ANY2ANY) { while (slot < 16 && (used & 0x8000 >> slot)) slot++; if (slot == 16) { r = BUSY; return false; } }
        st16(l + F_PPU_MASK, want); l[F_PPU_MODE] = (u8)(slot << 4 | mode); r = SLEEP; return true;
    });
    if (r == BUSY) RET(TASK_E | E_BUSY);
    if (r == SLEEP) {
        while (!ld8(P(f + F_PPU_DONE))) port_wait(*in, ld8(P(f + F_PORT)));
        line_update(f, [&](u8* l) { got = ld16(l + F_RECEIVED + slot * 2); l[F_PPU_DONE] = 0; return true; });
    }
    st16(P(m), got); RET(OK);
}

// ---- lock-free queue with a PPU producer and SPU consumers. Counters run to twice the depth so that full and empty differ.
// u16 popped, bitmap of pops finished out of order, -, pop reserved; pushed, its bitmap, PPU state (bit 1: waits for room), push reserved;
// u32 element size, depth; u64 buffer; u8 ports[4]; u32 direction; 0x30: u16 with three 5-bit counters modulo 30 (registered waiters at
// bit 0, resumed at 5, woken at 10), then their u16 workload << 8 | task [15]; 0x50: the same for waiting SPU producers; 0x70: u64 taskset
// Any to any (3; Killzone 3's EDGE zlib, elf14 9B38 and 9FC8): the consumers' counters are at 4 and the producers' at 12, where the PPU state is
// otherwise; the SPU library moves them to 0x30 and 0x50 while it works and puts back what was there. A waiter 0xFFFF is a PPU thread, woken with an
// event to port byte 0x20 (consumers) or 0x21 (producers); the PPU state bit is not used. A pop that completes wakes per element it finishes one
// consumer while elements are left that no woken one is coming for, and one producer while fewer than 16 pushes are reserved or coming.
enum : u32 { Q_POPPED = 0, Q_POP_WAIT3 = 4, Q_POP_RESERVED = 6, Q_PUSHED = 8, Q_PUSH_MAP = 10, Q_PPU = 12, Q_PUSH_WAIT3 = 12, Q_RESERVED = 14, Q_SIZE = 0x10, Q_DEPTH = 0x14, Q_BUFFER = 0x18,
             Q_PORT = 0x20, Q_DIR = 0x24, Q_WAIT = 0x30, Q_PUSH_RING = 0x52, Q_ADDR = 0x70 };
static Inst* queue_inst(u32 q) { u32 wid, t = (u32)ld64(P(q + Q_ADDR)); return (t & 1) ? find_inst(t & ~1u) : t ? taskset_inst(t, wid) : nullptr; } // spurs | 1: tasks of several sets use it

HLE(_cellSpursLFQueueInitialize) { // (taskset, queue, buffer, element size, depth, direction)
    u32 t = A32(0), q = A32(1), sz = A32(3), dep = A32(4), dir = A32(5), wid; NEED(q, 128, TASK_E); NEED(A(2), 16, TASK_E);
    if (!sz || sz > 0x4000 || (sz & 15) || !dep || dep > 0x7FFF || dir > 3) RET(TASK_E | E_INVAL);
    if (dir == SPU2PPU) kz_fatal(&ctx, "SPURS lock-free queue with direction %u is not implemented", dir);
    if ((t & 1) ? ((t & 126) || !find_inst(t & ~1u)) : ((t & 127) || !taskset_inst(t, wid))) kz_fatal(&ctx, "SPURS lock-free queue on %08X, which is neither a taskset nor a SPURS instance | 1", t);
    memset(P(q), 0, 128); st32(P(q + Q_SIZE), sz); st32(P(q + Q_DEPTH), dep); st64(P(q + Q_BUFFER), A32(2)); st32(P(q + Q_PORT), 0xFFFFFFFF); st32(P(q + Q_DIR), dir); st64(P(q + Q_ADDR), t); RET(OK);
}
HLE(cellSyncLFQueueGetDirection) { if (!A32(0) || !A32(1)) RET(0x80410111); if (A32(0) & 127) RET(0x80410110); st32(P(A(1)), ld32(P(A(0) + Q_DIR))); RET(OK); }
HLE(cellSpursLFQueueAttachLv2EventQueue) {
    NEED(A(0), 128, TASK_E); u32 q = A32(0); Inst* in = queue_inst(q); if (!in) RET(TASK_E | E_STAT); if (!ld32(P(q + Q_DIR))) RET(TASK_E | E_PERM); if (ld32(P(q + Q_PORT)) != 0xFFFFFFFF) RET(TASK_E | E_STAT);
    int n = port_sem_create(*in); if (n < 0) RET(TASK_E | E_BUSY); line_update(q, [&](u8* l) { st32(l + Q_PORT, (u32)n * 0x01010101u); return true; }); RET(OK);
}
HLE(cellSpursLFQueueDetachLv2EventQueue) {
    NEED(A(0), 128, TASK_E); u32 q = A32(0), n = ld8(P(q + Q_PORT)); Inst* in = queue_inst(q); if (!in || n > 63) RET(TASK_E | E_STAT);
    line_update(q, [&](u8* l) { st32(l + Q_PORT, 0xFFFFFFFF); return true; }); port_free(*in, n); RET(OK);
}
// A waiter of an any-to-any queue, as elf14 A6B8 and 9A08 wake it: a PPU thread through the port byte, a task by workload and number.
static void queue_wake(Inst& in, u32 q, u32 e, u32 port) {
    if (e == 0xFFFF) { u32 n = ld8(P(q + Q_PORT + port)); if (n > 63) kz_fatal(nullptr, "SPURS lock-free queue %08X: a PPU thread waits, but no event queue is attached", q); port_post(in, n); return; }
    u32 a = (u32)ld64(P(q + Q_ADDR)), wid = e >> 8;
    if (a & 1) a = wkl_taskset(a & ~1u, wid, q);
    signal_task(a, e & 0xFF);
}
// Push to an any-to-any queue: the mirror of the SPU library's pop. Newcomers leave room for woken waiters and queue up behind waiting ones; a woken
// waiter needs only room, and counts itself as resumed when it gets it.
static u32 push_any(Inst& in, u32 q, u32 elem, bool block) {
    u32 depth = ld32(P(q + Q_DEPTH)), size = ld32(P(q + Q_SIZE)), span = 2 * depth, at = 0; bool first = true;
    for (;;) {
        enum { GO, SLEEP, SPIN, AGAIN } r = GO;
        line_update(q, [&](u8* l) {
            u32 c = ld16(l + Q_PUSH_WAIT3), reg = c & 31, res = c >> 5 & 31, wok = c >> 10 & 31, coming = (wok + 30 - res) % 30, waiting = (reg + 30 - wok) % 30;
            at = ld16(l + Q_RESERVED); u32 used = (at + span - ld16(l + Q_POPPED)) % span, flight = (at + span - ld16(l + Q_PUSHED)) % span;
            if (first ? depth - used > coming && flight + coming <= 15 && !waiting : used < depth && flight <= 15) {
                if (!first) st16(l + Q_PUSH_WAIT3, (u16)((c & 0xFC1F) | (res + 1) % 30 << 5));
                st16(l + Q_RESERVED, (u16)((at + 1) % span)); return true;
            }
            if (!first) { r = SPIN; return false; }      // woken, but another producer took the room first: it comes back soon, as on the SPU
            if (!block || waiting + coming == 15) { r = AGAIN; return false; }
            st16(l + Q_PUSH_RING + reg % 15 * 2, 0xFFFF); st16(l + Q_PUSH_WAIT3, (u16)((c & ~31u) | (reg + 1) % 30)); r = SLEEP; return true;
        });
        if (r == GO) break;
        if (r == AGAIN) return TASK_E | E_AGAIN;
        if (r == SPIN) { std::this_thread::yield(); continue; }
        u32 n = ld8(P(q + Q_PORT + 1)); if (n > 63) kz_fatal(nullptr, "SPURS lock-free queue %08X: a push waits for room, but no event queue is attached", q);
        port_wait(in, n); first = false;                    // an SPU that finishes a pop wakes us with an event
    }
    memcpy(P((u32)ld64(P(q + Q_BUFFER)) + size * (at % depth)), P(elem), size);
    struct { u16 e; u8 port; } wake[30]; u32 n = 0;
    line_update(q, [&](u8* l) {
        u32 pushed = ld16(l + Q_PUSHED), map = ld16(l + Q_PUSH_MAP) | 0x8000u >> ((at + span - pushed) % span), done = (u32)std::countl_one((u16)map);
        pushed = (pushed + done) % span; st16(l + Q_PUSHED, (u16)pushed); st16(l + Q_PUSH_MAP, (u16)(map << done));
        // consumers while there are elements nobody woken is coming for; producers while there is room nobody woken is coming for
        u32 c = ld16(l + Q_POP_WAIT3), reg = c & 31, res = c >> 5 & 31, wok = c >> 10 & 31, coming = (wok + 30 - res) % 30;
        for (u32 filled = (pushed + span - ld16(l + Q_POP_RESERVED)) % span; filled > coming && wok != reg; wok = (wok + 1) % 30, coming++) wake[n++] = { ld16(l + Q_WAIT + 2 + wok % 15 * 2), 0 };
        st16(l + Q_POP_WAIT3, (u16)((c & 0x83FF) | wok << 10));
        c = ld16(l + Q_PUSH_WAIT3); reg = c & 31; res = c >> 5 & 31; wok = c >> 10 & 31; coming = (wok + 30 - res) % 30;
        for (u32 room = depth - (ld16(l + Q_RESERVED) + span - ld16(l + Q_POPPED)) % span; room > coming && wok != reg; wok = (wok + 1) % 30, coming++) wake[n++] = { ld16(l + Q_PUSH_RING + wok % 15 * 2), 1 };
        st16(l + Q_PUSH_WAIT3, (u16)((c & 0x83FF) | wok << 10)); return true;
    });
    for (u32 i = 0; i < n; i++) queue_wake(in, q, wake[i].e, wake[i].port);
    return OK;
}
HLE(_cellSpursLFQueuePushBody) { // (queue, element, flags: bit 0 = wait while full)
    u32 q = A32(0), dir; NEED(q, 128, TASK_E); NEED(A(1), 16, TASK_E); dir = ld32(P(q + Q_DIR)); if (dir != PPU2SPU && dir != ANY2ANY) RET(TASK_E | E_PERM);
    Inst* in = queue_inst(q); if (!in) RET(TASK_E | E_STAT); if (dir == ANY2ANY) RET(push_any(*in, q, A32(1), A32(2) & 1));
    u32 depth = ld32(P(q + Q_DEPTH)), size = ld32(P(q + Q_SIZE)), span = 2 * depth, at = 0; bool block = A32(2) & 1;
    for (;;) {
        bool full = false;
        line_update(q, [&](u8* l) {
            at = ld16(l + Q_RESERVED); full = (at + span - ld16(l + Q_POPPED)) % span == depth;
            if (!full) st16(l + Q_RESERVED, (u16)((at + 1) % span)); else if (block) st16(l + Q_PPU, ld16(l + Q_PPU) | 2); else return false;
            return true;
        });
        if (!full) break;
        if (!block) RET(TASK_E | E_AGAIN);
        port_wait(*in, ld8(P(q + Q_PORT))); // the consumer that makes room clears the mark and sends an event
    }
    memcpy(P((u32)ld64(P(q + Q_BUFFER)) + size * (at % depth)), P(A(1)), size);
    u16 wake[15]; u32 n = 0;
    line_update(q, [&](u8* l) {
        u32 pushed = ld16(l + Q_PUSHED), map = ld16(l + Q_PUSH_MAP) | 0x8000u >> ((at + span - pushed) % span), done = (u32)std::countl_one((u16)map);
        pushed = (pushed + done) % span; st16(l + Q_PUSHED, (u16)pushed); st16(l + Q_PUSH_MAP, (u16)(map << done));
        u32 c = ld16(l + Q_WAIT), registered = c & 31, resumed = c >> 5 & 31, woken = c >> 10 & 31;
        u32 filled = (pushed + span - ld16(l + Q_POP_RESERVED)) % span, coming = (woken + 30 - resumed) % 30;
        while (filled > coming && woken != registered) { wake[n++] = ld16(l + Q_WAIT + 2 + woken % 15 * 2); woken = (woken + 1) % 30; coming++; }
        st16(l + Q_WAIT, (u16)((c & 0x83FF) | woken << 10)); return true;
    });
    for (u32 i = 0; i < n; i++) signal_task((u32)ld64(P(q + Q_ADDR)), wake[i] & 0xFF);
    RET(OK);
}
