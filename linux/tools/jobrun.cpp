// jobrun MODULE.so SECONDS THREADS FILE.job ..: runs captured SPU jobs (KZ_JOB_CAP, runtime/src/spurs.cpp) again without the game, on Linux, with the code of a game module: for comparing two modules (docs/STEAMDECK.md).
// THREADS threads run all the jobs in turns, each with a local store and a memory of its own, as the game's SPUs do. Printed for each program: the processor's cycles and instructions for one of its jobs (its own counters,
// user mode), and a hash of what the jobs leave in local store and memory. What tools/spujob/replay.cpp does on Windows. One SPU at a time: atomic commands always succeed.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <linux/perf_event.h>
#include <map>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>
#include "kz/game_link.h"
#include "kz/spu_context.h"

using namespace kz; typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
KzGameInfo kz_game;
struct Head { char magic[8]; char name[16]; u32 base, target, ret, wid, lines, puts, gets, dec, tag_mask, tag_update, tag_requested, int_enabled, srr0, policy; u64 hash; };
struct Job { std::string file; Head h; std::vector<SpuVec> regs; SpuMfcParams mfc; std::vector<u8> ls; std::vector<u32> ea; std::vector<u8> data; };
struct Cmd { u32 op, lsa, eal, size, tag; }; struct Plug { const SpuProgram* p; u32 base; };
struct Spu { u8* mem, * ls; SpuContext* c; const char* cur; bool atomic_ready; u32 atomic_status, res_ea; u8 res_data[128]; const SpuProgram* policy, * job; u32 policy_at, job_base, wid, stalled, stall_notify; std::vector<Plug> plugs; std::vector<Cmd> held; };
static thread_local Spu s; alignas(64) static u32 zero_sleep[16];
[[noreturn]] static void die(const char* f, u32 a = 0, u32 b = 0) { printf("%s: ", s.cur); printf(f, a, b); printf("\n"); fflush(stdout); _exit(2); }
static u32 be32(const u8* p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static void transfer(SpuContext& c, bool put, u32 lsa, u32 ea, u32 n) {
    if (!n) return; lsa &= kSpuLsMask; if (lsa + n > kSpuLsSize) { const u32 r = kSpuLsSize - lsa; transfer(c, put, lsa, ea, r); transfer(c, put, 0, ea + r, n - r); return; }
    if (put) memcpy(s.mem + ea, c.ls + lsa, n); else memcpy(c.ls + lsa, s.mem + ea, n);
}
static bool run_list(SpuContext& c, Cmd& m) {
    while (m.size) { const u32 a = m.eal & kSpuLsMask, x = be32(c.ls + a), ea = be32(c.ls + a + 4), n = x & 0x7FFF; transfer(c, !(m.op & 0x40), n < 16 ? (m.lsa & ~15u) | (ea & 15) : m.lsa, ea, n); m.lsa = (m.lsa + n + 15) & ~15u; m.eal += 8; m.size -= 8;
        if (x >> 31) { s.stalled |= 1u << m.tag; s.stall_notify |= 1u << m.tag; return false; } }
    return true;
}
static bool execute(SpuContext& c, Cmd& m) { if (m.op & 4) return run_list(c, m); transfer(c, !(m.op & 0x40), m.lsa, m.eal, m.size); return true; }
static void resume(SpuContext& c, u32 tag) { s.stalled &= ~(1u << tag); for (size_t i = 0; i < s.held.size();) { if (s.held[i].tag != tag) { i++; continue; } Cmd m = s.held[i]; if (!execute(c, m)) { s.held[i] = m; return; } s.held.erase(s.held.begin() + i); } c.busy = s.stalled || !s.held.empty(); }
#define OUT __attribute__((visibility("default"), used))
namespace kz {
OUT uint32_t spu_rdch(SpuContext& c, uint32_t ch) {
    switch (ch) { case 0: return 0; case 8: return 0x10000000; case 11: return 0; case 13: return c.int_enabled; case 24: { c.tag_requested = 0; const u32 done = c.tag_mask & ~s.stalled; if (c.tag_update == 2 && done != c.tag_mask) die("waits for a stalled list"); return done; } case 25: { const u32 v = s.stall_notify; s.stall_notify = 0; return v; } case 27: s.atomic_ready = false; return s.atomic_status; }
    die("read of channel %u", ch);
}
OUT void spu_wrch(SpuContext& c, uint32_t ch, uint32_t v) { switch (ch) { case 1: case 2: case 7: case 69: return; case 22: c.tag_mask = v; return; case 23: c.tag_update = v; c.tag_requested = 1; return; case 26: resume(c, v & 31); return; } die("write of channel %u", ch); }
OUT uint32_t spu_rchcnt(SpuContext& c, uint32_t ch) { switch (ch) { case 0: return 0; case 21: return 16; case 22: case 23: return 1; case 24: return c.tag_requested && (c.tag_update == 0 || !c.tag_mask || (c.tag_update == 2 ? !(c.tag_mask & s.stalled) : (c.tag_mask & ~s.stalled) != 0)); case 25: return s.stall_notify != 0; case 27: return s.atomic_ready; } die("count of channel %u", ch); }
OUT void spu_mfc_command(SpuContext& c, uint32_t w) {
    const u32 op = w & 0xFF; SpuMfcParams p = c.mfc;
    switch (op) {
    case 0xD0: s.res_ea = p.eal & ~127u; memcpy(s.res_data, s.mem + s.res_ea, 128); memcpy(c.ls + (p.lsa & 0x3FF80), s.res_data, 128); s.atomic_status = 4; s.atomic_ready = true; return;
    case 0xB4: { const bool ok = s.res_ea == (p.eal & ~127u); if (ok) memcpy(s.mem + s.res_ea, c.ls + (p.lsa & 0x3FF80), 128); s.res_ea = 0; s.atomic_status = ok ? 0 : 1; s.atomic_ready = true; return; }
    case 0xB0: memcpy(s.mem + (p.eal & ~127u), c.ls + (p.lsa & 0x3FF80), 128); s.atomic_status = 2; s.atomic_ready = true; return;
    case 0xC0: return; }
    Cmd m{ op, p.lsa, p.eal, p.size, p.tag };
    if (bool any = false; !s.held.empty()) { bool wait = op & 7, first = true; for (auto& h : s.held) if (h.tag == m.tag) { any = true; if (!first) wait = true; first = false; } if (any && wait) { s.held.push_back(m); return; } }
    if (!execute(c, m)) s.held.push_back(m); c.busy = s.stalled || !s.held.empty();
}
OUT void spu_lines_written(uint32_t, uint32_t) {}
OUT uint32_t spu_stop(SpuContext&, uint32_t sig, uint32_t pc, uint32_t) { die("stop %X at %05X", sig, pc); }
OUT uint32_t spu_halt(SpuContext&, uint32_t pc) { die("halt at %05X", pc); }
OUT uint32_t spu_extern_branch(SpuContext& c, uint32_t target) {
    const u32 ret = spu_word0(c.r[0]) & kSpuLsMask; if (target == 0x808) return kSpuExit; if (target == 0x290) { c.r[3] = spu_pref(s.wid); return ret; }
    if (s.policy && target - s.policy_at < s.policy->mem_size) return spu_run(c, *s.policy, s.policy_at, target, ret);
    if (target - s.job_base < s.job->mem_size) return spu_run(c, *s.job, s.job_base, target, ret);
    for (auto& g : s.plugs) if (target - g.base < g.p->mem_size && !memcmp(c.ls + g.base, g.p->guid, 16)) return spu_run(c, *g.p, g.base, target, ret);
    for (u32 a = target & ~15u; a >= 0x3000; a -= 16) if (be32(c.ls + a + 0x20) == 0xC0DEC0DE) { auto* p = spu_find_program(c.ls + a); if (!p || target - a >= p->mem_size) break; s.plugs.push_back({ p, a }); return spu_run(c, *p, a, target, ret); }
    die("branch to %05X, outside the program", target);
}
OUT uint32_t spu_interrupts_enabled(SpuContext&, uint32_t next) { return next; }
OUT void spu_fatal(const SpuContext&, uint32_t pc, const char* what) { printf("%s: %s at %05X\n", s.cur, what, pc); fflush(stdout); _exit(2); }
}
extern "C" OUT void* kz_block_copy(void* d, const void* f, size_t n) { return memcpy(d, f, n); }
static u64 hash(const void* d, size_t n, u64 h) { const u64* p = (const u64*)d; for (size_t i = 0; i < n / 8; i++) h = (h ^ p[i]) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return h; }
static bool load(const char* n, Job& j) {
    FILE* f = fopen(n, "rb"); if (!f) return false; j.file = n; j.regs.resize(128); j.ls.resize(kSpuLsSize); bool ok = fread(&j.h, sizeof j.h, 1, f) == 1 && !strcmp(j.h.magic, "KZJOB01");
    if (ok) { j.ea.resize(j.h.lines); j.data.resize((size_t)j.h.lines * 128); ok = fread(j.regs.data(), 16, 128, f) == 128 && fread(&j.mfc, sizeof j.mfc, 1, f) == 1 && fread(j.ls.data(), 1, kSpuLsSize, f) == kSpuLsSize && fread(j.ea.data(), 4, j.h.lines, f) == j.h.lines && fread(j.data.data(), 128, j.h.lines, f) == j.h.lines; }
    fclose(f); return ok;
}
struct Counters { int fd = -1, more = -1; void open() { perf_event_attr a{}; a.type = PERF_TYPE_HARDWARE; a.size = sizeof a; a.config = PERF_COUNT_HW_CPU_CYCLES; a.exclude_kernel = a.exclude_hv = 1; a.read_format = PERF_FORMAT_GROUP; fd = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        a.config = PERF_COUNT_HW_INSTRUCTIONS; more = (int)syscall(SYS_perf_event_open, &a, 0, -1, fd, 0); if (fd < 0 || more < 0) { printf("no counters\n"); _exit(1); } } void look(u64* v) { u64 r[3]; if (read(fd, r, sizeof r) != sizeof r) _exit(1); v[0] = r[1]; v[1] = r[2]; } };
static u8* room(size_t n, int more = 0) { void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | more, -1, 0); if (p == MAP_FAILED) { perror("mmap"); _exit(1); } return (u8*)p; }
struct Sum { double cycles = 0, instructions = 0, us = 0; u64 n = 0, h = 0; };
struct Gap { u16 at, words; }; struct Tables { const char* name; u32 words; std::vector<Gap> gaps; }; static const std::vector<Tables> tables = {
#include "../src/job_tables.inc"
};
static void no_text(u8* ls, const SpuProgram& p, bool rubbish) { // rubbish, or nothing, instead of the instructions; what block_copy.cpp copies stays when it is rubbish
    for (auto& t : tables) if (!strcmp(t.name, p.name) && t.words == p.text_words) { u8* const x = ls + (p.text_base - p.link_base); if (!rubbish) { memset(x, 0, t.words * 4); return; } u32 w = 0; for (auto& g : t.gaps) { memset(x + w * 4, 0xA5, (g.at - w) * 4); w = g.at + g.words; } memset(x + w * 4, 0xA5, (t.words - w) * 4); }
}
static void begin(Job& j) { // everything as it was when the job began
    SpuContext& c = *s.c; s.cur = j.file.c_str(); s.job_base = j.h.base; s.job = spu_find_program(j.ls.data() + j.h.base); if (!s.job) die("its program is not in this module"); s.policy_at = j.h.policy; s.policy = spu_find_program(j.ls.data() + s.policy_at); s.wid = j.h.wid;
    memcpy(s.ls, j.ls.data(), kSpuLsSize); if (static const bool rubbish = getenv("NOTEXT"); rubbish) no_text(s.ls + s.job_base, *s.job, true); // see block_copy.cpp
    for (size_t i = 0; i < j.ea.size(); i++) memcpy(s.mem + j.ea[i], &j.data[i * 128], 128); spu_context_init(c, s.ls, nullptr); memcpy(c.r, j.regs.data(), 2048); c.mfc = j.mfc; c.mem = s.mem; c.sleep_on = zero_sleep;
    c.tag_mask = j.h.tag_mask; c.tag_update = j.h.tag_update; c.tag_requested = j.h.tag_requested; c.int_enabled = j.h.int_enabled; c.srr0 = j.h.srr0; s.atomic_ready = false; s.res_ea = 0; s.plugs.clear(); s.held.clear(); s.stalled = s.stall_notify = 0;
}
// TOUCH=1: which 4 KB pages of the local store each job uses (R: reads first, W: writes first), and the start of its context
static u8* watched; static char touched[64]; static void fault(int, siginfo_t* i, void* u) {
    const size_t k = ((u8*)i->si_addr - watched) / 4096; if (k >= 64) { signal(SIGSEGV, SIG_DFL); return; } const bool w = ((ucontext_t*)u)->uc_mcontext.gregs[REG_ERR] & 2; touched[k] = touched[k] == 'R' || touched[k] == 0 ? (w ? (touched[k] ? 'B' : 'W') : 'R') : 'B'; mprotect(watched + k * 4096, 4096, w ? PROT_READ | PROT_WRITE : PROT_READ); }
static void touch(std::vector<Job>& jobs) {
    s = Spu{}; s.mem = room(1ull << 32, MAP_NORESERVE); s.ls = watched = room(kSpuLsSize + 0x20000) + 0x10000; s.c = (SpuContext*)aligned_alloc(64, (sizeof(SpuContext) + 63) & ~63ull); struct sigaction a{}; a.sa_sigaction = fault; a.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &a, nullptr);
    for (auto& j : jobs) { mprotect(watched, kSpuLsSize, PROT_READ | PROT_WRITE); begin(j); memset(touched, 0, 64); printf("%s %s at %05X, context %05X:", j.file.c_str(), s.job->name, j.h.base, spu_word0(j.regs[3])); for (u32 k = 0; k < 24; k++) printf(" %08X", be32(s.ls + (spu_word0(j.regs[3]) & kSpuLsMask) + k * 4));
        mprotect(watched, kSpuLsSize, PROT_NONE); spu_run(*s.c, *s.job, j.h.base, j.h.target, j.h.ret); printf("\n   "); for (int k = 0; k < 64; k++) printf("%c", touched[k] ? touched[k] : '.'); printf("\n"); }
}
// SPARED=1: the jobs of the light probes once as captured, and once with rubbish where the tree of the probes would have been copied (linux/src/probe_search.cpp): do they leave the same?
void probe_store(u8* ls); void probe_job(const char* program); size_t probe_copy(u8* to, const u8* from, size_t n);
extern const unsigned char* probe_tree; extern unsigned int probe_bytes;
static int spared(std::vector<Job>& jobs) {
    s = Spu{}; s.mem = room(1ull << 32, MAP_NORESERVE); s.ls = room(kSpuLsSize + 0x20000) + 0x10000; s.c = (SpuContext*)aligned_alloc(64, (sizeof(SpuContext) + 63) & ~63ull); u8* const x = s.mem + 0xD0000000; int bad = 0, done = 0, none = 0;
    for (auto& j : jobs) { // once to find the tree and to warm up (a job may read what it wrote itself), once to learn it, once with rubbish in its place
        u64 h[3] = {}; u32 at = 0, n = 0; size_t left = 0; std::vector<u8> was; probe_bytes = 0;
        for (int k = 0; k < 3; k++) {
            madvise(s.mem, 1ull << 32, MADV_DONTNEED); /* what the run before left in memory (counters it moved on) */ begin(j); memcpy(x, s.ls, kSpuLsSize); probe_store(s.ls); left = n ? probe_copy(s.ls + at, x + at, n) : probe_copy(s.ls, x, 64); if (k == 2 && left) memset(s.ls + at, 0xA5, left); probe_job("wws15");
            spu_run(*s.c, *s.job, j.h.base, j.h.target, j.h.ret); no_text(s.ls + s.job_base, *s.job, false); if (!k) { n = probe_bytes; at = n ? (u32)(probe_tree - s.ls) : 0; }
            memset(s.ls + at, 0, n); if (k == 1) was.assign(s.ls, s.ls + kSpuLsSize); else if (k == 2) { int told = 0; for (u32 i = 0; i < kSpuLsSize && told < 12; i += 4) if (memcmp(&was[i], s.ls + i, 4)) printf("  %05X: %08X %08X\n", i, be32(&was[i]), be32(s.ls + i)), told++; }
            h[k] = hash(s.ls, kSpuLsSize, 1); for (u32 a : j.ea) h[k] = hash(s.mem + a, 128, h[k]); }
        none += !n; done += n && left == n; if (n && left != n) printf("%s: %u bytes at %05X, only %zu left out\n", j.file.c_str(), n, at, left); if (h[1] != h[2]) bad++, printf("%s: something else came out\n", j.file.c_str());
    }
    printf("%zu jobs: %d without the tree, %d that search none, %d differ\n", jobs.size(), done, none, bad); return bad != 0;
}
int main(int argc, char** argv) {
    if (argc < 5) { printf("jobrun MODULE.so SECONDS THREADS FILE.job ..\n"); return 1; }
    void* so = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL); if (!so) { printf("%s\n", dlerror()); return 1; } const auto link = (const KzGameInfo * (*)(const KzRuntimeLink*))dlsym(so, "kz_game_link"); static u64 table[1 << 16]; const KzRuntimeLink rt{ kGameLinkVersion, table, nullptr, nullptr }; kz_game = *link(&rt); extern size_t huge_text(const void*); if (getenv("HUGE")) printf("# %zu MB in large pages\n", huge_text((const void*)link) >> 20);
    const double secs = atof(argv[2]); const int threads = atoi(argv[3]); std::vector<Job> jobs(argc - 4); for (int i = 4; i < argc; i++) if (!load(argv[i], jobs[i - 4])) { printf("%s: cannot read\n", argv[i]); return 1; }
    if (getenv("TOUCH")) { touch(jobs); return 0; }
    if (getenv("SPARED")) return spared(jobs);
    u8* const large = (u8*)(((uintptr_t)room(4 << 20) + (2 << 20) - 1) & ~(uintptr_t)((2 << 20) - 1)); if (getenv("HUGELS")) { madvise(large, 2 << 20, MADV_HUGEPAGE); memset(large, 0, 2 << 20); } // all local stores in one large page
    std::vector<std::vector<Sum>> all(threads, std::vector<Sum>(jobs.size())); std::vector<std::thread> t; std::atomic<int> ready{ 0 }; std::atomic<bool> quit{ false };
    for (int k = 0; k < threads; k++) t.emplace_back([&, k] {
        s = Spu{}; s.mem = room(1ull << 32, MAP_NORESERVE); s.ls = getenv("HUGELS") ? large + k * (size_t)kSpuLsSize : room(kSpuLsSize + 0x20000) + 0x10000; s.c = (SpuContext*)aligned_alloc(64, (sizeof(SpuContext) + 63) & ~63ull); Counters c; c.open(); const size_t N = jobs.size();
        for (size_t i = 0; i < N; i++) { begin(jobs[i]); spu_run(*s.c, *s.job, jobs[i].h.base, jobs[i].h.target, jobs[i].h.ret); no_text(s.ls + s.job_base, *s.job, false); u64 h = hash(s.ls, kSpuLsSize, 1); for (u32 a : jobs[i].ea) h = hash(s.mem + a, 128, h); all[k][i].h = h; } // once to look at the results
        ready++; while (ready < threads) _mm_pause();
        for (size_t i = (N * k) / threads; !quit; i = (i + 1) % N) { begin(jobs[i]); u64 a[2], b[2]; timespec x, y; clock_gettime(CLOCK_MONOTONIC, &x); c.look(a); spu_run(*s.c, *s.job, jobs[i].h.base, jobs[i].h.target, jobs[i].h.ret); c.look(b); clock_gettime(CLOCK_MONOTONIC, &y);
            Sum& e = all[k][i]; e.cycles += (double)(b[0] - a[0]); e.instructions += (double)(b[1] - a[1]); e.us += (double)(y.tv_sec - x.tv_sec) * 1e6 + (double)(y.tv_nsec - x.tv_nsec) / 1e3; e.n++; } });
    while (ready < threads) usleep(1000); usleep((useconds_t)(secs * 1e6)); quit = true; for (auto& x : t) x.join();
    std::map<std::string, Sum> P; std::map<std::string, int> kinds; for (size_t i = 0; i < jobs.size(); i++) { Sum e; for (int k = 0; k < threads; k++) { const Sum& q = all[k][i]; e.cycles += q.cycles; e.instructions += q.instructions; e.us += q.us; e.n += q.n; if (q.h != all[0][i].h) printf("%s: thread %d got something else\n", jobs[i].file.c_str(), k); }
        Sum& p = P[jobs[i].h.name]; kinds[jobs[i].h.name]++; if (e.n) { p.cycles += e.cycles / e.n; p.instructions += e.instructions / e.n; p.us += e.us / e.n; } p.n += e.n; p.h = p.h * 31 + all[0][i].h; }
    for (auto& [n, p] : P) { const int k = kinds[n]; printf("%s %.0f %.0f %.2f %llu %016llX\n", n.c_str(), p.cycles / k, p.instructions / k, p.us / k, (unsigned long long)p.n, (unsigned long long)p.h); } // program, cycles, instructions, us of one job, runs, hash
    fflush(stdout); _exit(0);
}
