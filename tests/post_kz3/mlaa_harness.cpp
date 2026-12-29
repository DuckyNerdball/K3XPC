// Runs Killzone 3's MLAA SPU jobs (the recompiled wws31 "Gfx.Post.Transpose" and wws30 "Gfx.Post.MLAA", generated/spu) outside the game,
// on a picture from a file, with the job parameters a KZ_JOB_TRACE of the running game recorded (flip 11164, docs/POST_KZ3.md "MLAA").
// Test only: the ground truth for tools/post_kz3/mlaa_ref.py on any input.
//   mlaa_harness IN OUT [STAGES_PREFIX]
// IN: 1280x720 or 1280x768 pixels, 4 bytes each, A,R,G,B (the frame in guest memory; rows 720..767 are the memory after the frame, which the
// jobs read as padding: zeros when IN has 720 rows). OUT: the 1280x768 buffer after the four stages. STAGES_PREFIX: also writes
// PREFIX.1 .. PREFIX.4, the buffer after each stage (1, 3: transposed tiles of 128x128).
// Each job gets the memory as the stage before left it (jobs of one stage run one after another, but read a copy taken before the stage:
// on the console they run at the same time, so this is the outcome without races).
#include "hook.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <windows.h>

using namespace kz;
namespace kz { extern const SpuProgram kSpuProgram_wws30, kSpuProgram_wws31; }

static uint8_t* g_mem;
static int g_job = -1;
static const uint32_t FRAME = 0x21910400, PITCH = 5120, ROWS = 768, BUF = PITCH * ROWS;
static const uint32_t CTX = 0x1330, USER = 0xC40, CB = 0x2F38, CB_DONE = 0x2F80, RET = 0x100;
static uint32_t g_inbuf;  // where the job manager put the job's input buffer (callback 7 returns it)
alignas(64) static uint32_t g_sleep_on[16];

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void wr32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

KZ_RT uint32_t kz::spu_rdch(SpuContext& c, uint32_t ch) {
    if (ch == 24) return c.tag_mask;
    if (ch == 8) return 0x7FFFFFFF;
    if (ch == 13) return 0;
    if (ch == 27) return 0;
    fprintf(stderr, "rdch %u\n", ch); exit(3);
}
KZ_RT void kz::spu_wrch(SpuContext& c, uint32_t ch, uint32_t v) {
    if (ch == 22) { c.tag_mask = v; return; }
    if (ch == 23) { c.tag_requested = 1; return; }
    if (ch == 7) return;  // decrementer
    fprintf(stderr, "wrch %u %08X\n", ch, v); exit(3);
}
KZ_RT uint32_t kz::spu_rchcnt(SpuContext&, uint32_t ch) { return 1; }
// MLAA_ITEMS: which picture line each local store line buffer holds (from the transfers into it and the job's copies), -1 unknown
static int g_line_of[0x40000 / 16];
static bool g_track;
static const uint8_t* g_before; // the buffer as the stage began
static int find_line(const uint8_t* ls, uint32_t a, int hint) { // the picture line whose alpha bytes the line buffer at a holds (the stages before blending do not change alpha)
    const bool tr = g_job / 10 == 1; const int n = tr ? 720 : 1280, lines = tr ? 1280 : 768;
    auto at = [&](int line, int k) { if (!tr) return g_before[line * PITCH + k * 4]; const int x = line, y = k; return g_before[(y / 128 * 128 + x % 128) * PITCH + (x / 128 * 128 + y % 128) * 4]; };
    int best = -1;
    for (int l = 0; l < lines; l++) { int k = 0; for (; k < n; k++) if (ls[(a + k * 4) & kSpuLsMask] != at(l, k)) break; if (k == n) { if (best < 0 || abs(l - hint) < abs(best - hint)) best = l; } }
    return best;
}
static int line_of_ea(uint32_t ea) {
    const uint32_t o = ea - FRAME; if (o >= BUF) return -100000;
    if (g_job / 10 == 1) return (int)((o % PITCH) / 512 * 128 + (o % 0xA0000) / PITCH); // transposed tiles: the column
    return (int)(o / PITCH);
}
KZ_RT void kz::spu_mfc_command(SpuContext& c, uint32_t cmd) {
    const SpuMfcParams& p = c.mfc; const uint32_t op = cmd & 0xFF;
    auto one = [&](bool put, uint32_t lsa, uint32_t ea, uint32_t n) {
        if (ea < FRAME - 0x100000 || ea + n > FRAME + BUF + 0x100000) { fprintf(stderr, "transfer outside the frame: %08X %X\n", ea, n); exit(3); }
        if (put) memcpy(g_mem + ea, c.ls + (lsa & kSpuLsMask), n); else memcpy(c.ls + (lsa & kSpuLsMask), g_mem + ea, n);
        { static const uint32_t watch = getenv("MLAA_WATCH") ? (uint32_t)strtoul(getenv("MLAA_WATCH"), nullptr, 16) : 0; if (watch && !put && (lsa & kSpuLsMask) <= watch && watch < (lsa & kSpuLsMask) + n) fprintf(stderr, "watch %d: DMA get %05X <- %08X (%X)\n", g_job, lsa, ea, n); }
        if (g_track && !put) { const int l = line_of_ea(ea); const uint32_t piece = g_job / 10 == 1 ? (ea - FRAME) / 0xA0000 * 0x200 : 0; for (uint32_t k = 0; k < n; k += 16) g_line_of[((lsa + k) & kSpuLsMask) >> 4] = l; (void)piece; }
    };
    switch (op & 0xFC) {
    case 0x20: case 0x40: one(op < 0x40, p.lsa, p.eal, p.size); return;
    case 0x24: case 0x44: { // lists: 8-byte elements in local store, {stall|size, ea}
        uint32_t lsa = p.lsa;
        for (uint32_t e = 0; e < p.size; e += 8) { const uint8_t* q = c.ls + ((p.eal + e) & kSpuLsMask); uint32_t n = rd32(q) & 0x7FFF, ea = rd32(q + 4); one(op < 0x40, lsa, ea, n); lsa += n; }
        return; }
    }
    if ((op & 0xF0) == 0xC0) return;  // barrier, eieio, sync
    if (op == 0xD0 || op == 0xB4 || op == 0xB0) { // atomics (the job's synchronisation): one SPU at a time here, so they always succeed
        static int said; if (!said++) fprintf(stderr, "atomic %02X at %08X\n", op, p.eal);
        if (p.eal < FRAME - 0x100000 || p.eal >= FRAME + BUF + 0x100000) { static uint8_t line[128]; if (op == 0xD0) memcpy(c.ls + (p.lsa & kSpuLsMask & ~127u), line, 128); else memcpy(line, c.ls + (p.lsa & kSpuLsMask & ~127u), 128); return; }
        one(op != 0xD0, p.lsa & ~127u, p.eal & ~127u, 128); return;
    }
    fprintf(stderr, "MFC command %08X\n", cmd); exit(3);
}
KZ_RT void kz::spu_lines_written(uint32_t, uint32_t) {}
KZ_RT uint32_t kz::spu_stop(SpuContext& c, uint32_t signal, uint32_t pc, uint32_t) { fprintf(stderr, "stop %X at %05X\n", signal, pc); exit(3); }
KZ_RT uint32_t kz::spu_halt(SpuContext& c, uint32_t pc) { fprintf(stderr, "halt at %05X\n", pc); exit(3); }
KZ_RT uint32_t kz::spu_interrupts_enabled(SpuContext&, uint32_t next_pc) { return next_pc; }
[[noreturn]] KZ_RT void kz::spu_fatal(const SpuContext&, uint32_t pc, const char* what) { fprintf(stderr, "fatal at %05X: %s\n", pc, what); exit(3); }
[[noreturn]] KZ_RT void kz::spu_verify_failed(SpuVec, SpuVec, uint32_t pc) { fprintf(stderr, "verify at %05X\n", pc); exit(3); }
KZ_RT void kz::spu_run_again(const char*, uint32_t) {}
// The job manager's services: ctx+0x34 (what in $4: 2..5 wait for a dependency, 6, 8, 7 = the input buffers) and ctx+0x44 (the job is done)
KZ_RT uint32_t kz::spu_extern_branch(SpuContext& c, uint32_t target) {
    const uint32_t ret = spu_word0(c.r[0]) & kSpuLsMask;
    if (target == CB) {
        const uint32_t what = spu_word0(c.r[4]);
        c.r[3] = what == 7 ? _mm_set_epi32(0, (int)((g_inbuf >> 2) << 16), 0, 0) : _mm_setzero_si128();
        return ret;
    }
    if (target == CB_DONE) return ret;
    fprintf(stderr, "branch to %05X\n", target); exit(3);
}

// MLAA_LOG=1: every call between the jobs' functions (stderr). MLAA_SNAP=PC,N,FILE: local store and registers before (FILE.in) and after (FILE.out)
// the Nth call (from 0) of the function at PC, as tools/post/spusym.py reads them (0x40000 bytes, 128 registers of 16 bytes host order, base pc ret 0).
static void snapshot(const SpuContext& c, const uint8_t* ls, const char* name, uint32_t pc, uint32_t ret) {
    FILE* f = fopen(name, "wb"); if (!f) return; fwrite(ls, 1, kSpuLsSize, f); fwrite(c.r, 16, 128, f);
    uint32_t t[4] = { 0x4000, pc, ret, 0 }; fwrite(t, 4, 4, f); fclose(f);
}
uint32_t kz::kz_hook_flow(SpuContext& c, uint8_t* ls, SpuFn fn, uint32_t pc, uint32_t ret) {
    static const bool log = getenv("MLAA_LOG") != nullptr; static const char* snap = getenv("MLAA_SNAP"); static uint32_t spc = 0, sn = 0; static char sname[400];
    static bool ready = false; if (!ready) { ready = true; if (snap) sscanf(snap, "%x,%u,%399s", &spc, &sn, sname); }
    static uint32_t count[0x10000];
    const uint32_t k = count[pc >> 2 & 0xFFFF]++;
    if (log) fprintf(stderr, "job %d call %05X #%u r3..r10 %05X %05X %05X %05X %05X %05X %05X %05X\n", g_job, pc, k, spu_word0(c.r[3]), spu_word0(c.r[4]), spu_word0(c.r[5]), spu_word0(c.r[6]), spu_word0(c.r[7]), spu_word0(c.r[8]), spu_word0(c.r[9]), spu_word0(c.r[10]));
    if (log && g_track) fprintf(stderr, "    lines of r3..r8: %d %d %d %d %d %d\n", g_line_of[(spu_word0(c.r[3]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[4]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[5]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[6]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[7]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[8]) & kSpuLsMask) >> 4]);
    static const bool items = getenv("MLAA_ITEMS") != nullptr;
    if (items && pc == 0x9B90) for (int r = 0; r < 3; r++) { const uint32_t d = spu_word0(c.r[7 + r]), sr = spu_word0(c.r[4 + r]); for (uint32_t k = 0; k < 0x1400; k += 16) g_line_of[((d + k) & kSpuLsMask) >> 4] = g_line_of[((sr + k) & kSpuLsMask) >> 4]; }
    if (items && pc == 0x6F78) { const uint32_t d = spu_word0(c.r[3]), sr = spu_word0(c.r[4]), n = spu_word0(c.r[5]); for (uint32_t k = 0; k < n; k += 16) g_line_of[((d + k) & kSpuLsMask) >> 4] = g_line_of[((sr + k) & kSpuLsMask) >> 4]; }
    if (items && (pc == 0x8000 || pc == 0x8288)) { // blend work items: 16 bytes, 32 apart, ending at r3 (count r4)
        const uint32_t n = spu_word0(c.r[4]), e = spu_word0(c.r[3]);
        for (uint32_t i = 0; i < n; i++) { const uint8_t* q = ls + ((e - (n - 1 - i) * 32) & kSpuLsMask); fprintf(stderr, "item %d %05X", g_job, pc); for (int b = 0; b < 16; b += 2) fprintf(stderr, " %04X", q[b] << 8 | q[b + 1]);
            const uint32_t la = rd32(q + 8), lb = rd32(q + 12); int a = g_line_of[(la & kSpuLsMask) >> 4], b = g_line_of[(lb & kSpuLsMask) >> 4];
            if (a < 0) a = find_line(ls, la, b); if (b < 0) b = find_line(ls, lb, a);
            fprintf(stderr, " lines %d %d\n", a, b); }
    }
    if (items && pc == 0x84C0) { // shape descriptors: r4 entries of 16 bytes at r3
        const uint32_t n = spu_word0(c.r[4]), a0 = spu_word0(c.r[3]);
        for (uint32_t i = 0; i < n; i++) { const uint8_t* q = ls + ((a0 + i * 16) & kSpuLsMask); fprintf(stderr, "desc %d", g_job); for (int b = 0; b < 16; b += 2) fprintf(stderr, " %04X", q[b] << 8 | q[b + 1]); fprintf(stderr, " lines %d %d\n", g_line_of[(spu_word0(c.r[5]) & kSpuLsMask) >> 4], g_line_of[(spu_word0(c.r[6]) & kSpuLsMask) >> 4]); }
    }
    if (items && pc == 0x9930) { // single-pixel blends: list r3..r6 (16-byte entries, lane r8), lines r4 r5
        const uint32_t l0 = spu_word0(c.r[3]), l1 = spu_word0(c.r[6]), lane = spu_word0(c.r[8]), la = spu_word0(c.r[4]), lb = spu_word0(c.r[5]);
        int a = g_line_of[(la & kSpuLsMask) >> 4], b = g_line_of[(lb & kSpuLsMask) >> 4];
        fprintf(stderr, "ones %d lines %d %d:", g_job, a, b);
        for (uint32_t q = l0; q < l1; q += 16) { const uint32_t w = rd32(ls + ((q + lane * 4) & kSpuLsMask)); fprintf(stderr, " %X/%X", w >> 16, w & 0xFFFF); }
        fprintf(stderr, "\n");
    }
    const bool s = snap && pc == spc && k == sn;
    if (s) { char n[420]; snprintf(n, sizeof n, "%s.in", sname); snapshot(c, ls, n, pc, ret); }
    static const uint32_t watch = getenv("MLAA_WATCH") ? (uint32_t)strtoul(getenv("MLAA_WATCH"), nullptr, 16) : 0; static uint8_t seen[16];
    if (watch) memcpy(seen, ls + watch, 16);
    uint32_t r = spu_call_flow(c, ls, fn, pc, ret);
    if (watch && memcmp(seen, ls + watch, 16)) { fprintf(stderr, "watch %d: %05X #%u changed %05X:", g_job, pc, k, watch); for (int b = 0; b < 16; b++) fprintf(stderr, "%02X", ls[watch + b]); fprintf(stderr, "\n"); }
    if (s) { char n[420]; snprintf(n, sizeof n, "%s.out", sname); snapshot(c, ls, n, pc, ret); }
    return r;
}

struct Job { const SpuProgram* p; uint32_t user[9]; };
static void run_job(const Job& j) {
    static uint8_t* ls = (uint8_t*)_aligned_malloc(kSpuLsSize, 128);
    memset(ls, 0, kSpuLsSize);
    const SpuProgram& p = *j.p;
    // the image: the module's words as in the EBOOT (the generated table does not hold them; read them from the extracted image files)
    char name[512]; snprintf(name, sizeof name, "%s/%s.bin", getenv("MLAA_IMAGES") ? getenv("MLAA_IMAGES") : ".", p.name);
    FILE* f = fopen(name, "rb"); if (!f) { fprintf(stderr, "cannot read %s (set MLAA_IMAGES)\n", name); exit(2); }
    size_t n = fread(ls + p.link_base, 1, p.image_size, f); fclose(f); if (n != p.image_size) { fprintf(stderr, "%s: short\n", name); exit(2); }
    static const uint32_t ctx[16] = { 3, 0x1F, 0, 0x2010AE80, 0x10000, 1, 0xE2115333, 0x2FFFF, USER, USER, USER, USER, 0x16B0, CB, 0x1720, 0x1778 };
    for (int i = 0; i < 16; i++) wr32(ls + CTX + i * 4, ctx[i]);
    wr32(ls + CTX + 0x44, CB_DONE);
    for (int i = 0; i < 9; i++) wr32(ls + USER + i * 4, j.user[i]);
    g_inbuf = &p == &kSpuProgram_wws30 ? 0x36800 : 0x39000;
    static const uint32_t in[4] = { FRAME, 0x22C21580, 0x1400, 0x2006 };
    for (int i = 0; i < 4; i++) wr32(ls + g_inbuf + i * 4, in[i]);
    static SpuContext c; spu_context_init(c, ls, nullptr);
    c.mem = g_mem; c.sleep_on = g_sleep_on;
    g_track = getenv("MLAA_ITEMS") != nullptr; if (g_track) { c.mem = nullptr; for (auto& l : g_line_of) l = -1; }
    c.r[0] = spu_pref(RET); c.r[1] = spu_pref(0x3FF00); c.r[3] = spu_pref(CTX); c.r[4] = spu_pref(0);
    uint32_t r = spu_run(c, p, p.link_base, p.entry, RET);
    if (r != RET) { fprintf(stderr, "job ended at %X\n", r); exit(3); }
}

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: mlaa_harness IN OUT [STAGES_PREFIX]\n"); return 1; }
    g_mem = (uint8_t*)VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    const uint32_t lo = (FRAME - 0x100000) & ~0xFFFFu, hi = FRAME + BUF + 0x100000;
    if (!g_mem || !VirtualAlloc(g_mem + lo, hi - lo, MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no memory\n"); return 2; }
    FILE* f = fopen(argv[1], "rb"); if (!f) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    size_t n = fread(g_mem + FRAME, 1, BUF, f); fclose(f);
    if (n != 720 * PITCH && n != BUF) { fprintf(stderr, "input has %zu bytes\n", n); return 2; }
    // The jobs as the game ran them (user data words 4..8; the job manager's input buffer is the same for all)
    const Job stages[4][5] = {
        { { &kSpuProgram_wws31, { 0, 0, 0, 0, 0x21910400, 0x05000168, 0x14002207, 0x00010002, 0x04000000 } },
          { &kSpuProgram_wws31, { 0, 0, 0, 0, 0x21AD2400, 0x05000168, 0x1400220B, 0x00010102, 0x04000000 } } },
        { { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21910400, 0x05000090, 0x14002207, 0x00010005, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x219C4400, 0x05000090, 0x14002203, 0x00010105, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21A78400, 0x05000090, 0x14002203, 0x00010205, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21B2C400, 0x05000090, 0x14002203, 0x00010305, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21BE0400, 0x05000090, 0x1400220B, 0x00010405, 0x04000000 } } },
        { { &kSpuProgram_wws31, { 0, 0, 0, 0, 0x21910400, 0x05000168, 0x14000207, 0x00010002, 0x04000000 } },
          { &kSpuProgram_wws31, { 0, 0, 0, 0, 0x21AD2400, 0x05000168, 0x1400020B, 0x00010102, 0x04000000 } } },
        { { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21910400, 0x05000090, 0x14000207, 0x00010005, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x219C4400, 0x05000090, 0x14000203, 0x00010105, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21A78400, 0x05000090, 0x14000203, 0x00010205, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21B2C400, 0x05000090, 0x14000203, 0x00010305, 0x04000000 } },
          { &kSpuProgram_wws30, { 0, 0, 0, 0, 0x21BE0400, 0x05000090, 0x1400020B, 0x00010405, 0x04000000 } } } };
    const int count[4] = { 2, 5, 2, 5 };
    const char* only = getenv("MLAA_STAGES");  // e.g. "2": run stage 2 only (IN is then the buffer before it)
    std::vector<uint8_t> before(BUF), result(BUF);
    for (int s = 0; s < 4; s++) {
        if (only && !strchr(only, '1' + s)) continue;
        memcpy(before.data(), g_mem + FRAME, BUF); memcpy(result.data(), g_mem + FRAME, BUF); g_before = before.data();
        for (int k = 0; k < count[s]; k++) {
            memcpy(g_mem + FRAME, before.data(), BUF);
            g_job = s * 10 + k; run_job(stages[s][k]);
            for (uint32_t i = 0; i < BUF; i++) if (g_mem[FRAME + i] != before[i]) result[i] = g_mem[FRAME + i];
        }
        memcpy(g_mem + FRAME, result.data(), BUF);
        if (argc > 3) { char n2[512]; snprintf(n2, sizeof n2, "%s.%d", argv[3], s + 1); FILE* o = fopen(n2, "wb"); fwrite(g_mem + FRAME, 1, BUF, o); fclose(o); }
    }
    FILE* o = fopen(argv[2], "wb"); if (!o) return 2; fwrite(g_mem + FRAME, 1, BUF, o); fclose(o);
    return 0;
}
