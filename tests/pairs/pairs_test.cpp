// The loops of tools/spurecomp/pairs.py against the ordinary translation of the same functions: random local stores and registers, ordinary and nasty numbers, ranges that touch, odd
// addresses, every number of rounds. All of local store and all registers must be the same afterwards. See run.sh.
#include "kz/spu_ops.h"
#define gen_wws55 gen_off
#include "../../build/pairs_off/wws55_00.cpp"
#undef gen_wws55
#define gen_wws55 gen_on
#include "../../build/pairs_on/wws55_00.cpp"
#undef gen_wws55
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <map>
#include <string>
#include <chrono>
using namespace kz;
static std::map<std::string, uint64_t[6]> counts; static bool counting = true;
extern "C" void spu_pairs_count(const char* name, int what, uint32_t) { if (counting) counts[name][what]++; }
namespace kz {
[[noreturn]] void no(const char* w) { printf("called: %s\n", w); exit(2); }
void spu_fatal(const SpuContext&, uint32_t, const char* m) { no(m); }
uint32_t spu_extern_branch(SpuContext&, uint32_t) { no("branch"); }
uint32_t spu_interrupts_enabled(SpuContext&, uint32_t) { no("interrupts"); }
uint32_t spu_rdch(SpuContext&, uint32_t) { no("rdch"); }
void spu_wrch(SpuContext&, uint32_t, uint32_t) { no("wrch"); }
uint32_t spu_stop(SpuContext&, uint32_t, uint32_t, uint32_t) { no("stop"); }
uint32_t spu_halt(SpuContext&, uint32_t) { no("halt"); }
void spu_mfc_command(SpuContext&, uint32_t) { no("transfer"); }
void spu_lines_written(uint32_t, uint32_t) { no("lines"); }
const SpuProgram* const kSpuPrograms[1] = {}; const uint32_t kSpuProgramCount = 0;
}
typedef uint32_t (KZ_SPU_CC* F)(SpuContext&, uint8_t*, uint32_t);
struct Test { const char* name; F off, on; uint32_t at; int count, out, out2, index, stride, a, b, base, base2; int size; }; // registers by role, -1: none; size: bytes written a round
#define T(x) #x, &gen_off::f_##x, &gen_on::f_##x, 0x##x
static const Test tests[] = {
    { T(05210), 9, 3, -1, 6, 10, 4, 5, 7, 8, 32 }, { T(05670), 9, 3, -1, 6, 10, 4, 5, 7, 8, 32 }, { T(05c50), 7, 3, -1, 5, 8, 4, -1, 6, -1, 16 },
    { T(05e60), 7, 3, -1, 5, 8, 4, -1, 6, -1, 16 }, { T(05fd0), 6, 3, 4, 5, 9, -1, -1, -1, -1, 16 }, { T(060a0), 5, 3, -1, 4, 8, -1, -1, -1, -1, 16 } };
static std::mt19937_64 rng(1);
static uint32_t rnd(uint32_t n) { return (uint32_t)(rng() % n); }
static uint32_t number(int kind) { // 0: as in the game; 1: any size; 2: with the odd ones
    const uint32_t s = rnd(2) << 31, m = (uint32_t)rng() & 0x7fffff;
    if (kind == 0) return s | (117 + rnd(18)) << 23 | m;
    if (kind == 1) return s | (1 + rnd(254)) << 23 | m;
    switch (rnd(12)) { case 0: return s; case 1: return s | m; case 2: return s | 0x7f800000 | m; case 3: return s | (250 + rnd(6)) << 23 | m; case 4: return 0x3f800000 | s; default: return s | (110 + rnd(40)) << 23 | m; }
}
alignas(128) static uint8_t A[0x40000 + 256], B[0x40000 + 256], I[0x40000 + 256];
static SpuContext ca, cb;
static void fill(int kind) { for (uint32_t i = 0; i < 0x40000; i += 4) { const uint32_t v = __builtin_bswap32(number(kind)); memcpy(I + i, &v, 4); } }
int main(int argc, char** argv) {
    const int n = argc > 1 ? atoi(argv[1]) : 20000; if (argc > 2) rng.seed(atoi(argv[2])); const uint32_t old = _mm_getcsr(); uint64_t bad = 0, runs = 0;
    for (const Test& t : tests) {
        uint64_t wrong = 0; int kind = 0;
        for (int i = 0; i < n; i++) {
            if (i % 200 == 0) { kind = i / 200 % 5 == 3 ? 1 : i / 200 % 5 == 4 ? 2 : 0; fill(kind); }
            memset(&ca, 0, sizeof ca); for (auto& r : ca.r) for (int k = 0; k < 4; k++) ((uint32_t*)&r)[k] = number(kind);
            auto set = [&](int r, uint32_t v) { if (r >= 0) ((uint32_t*)&ca.r[r])[3] = v; };
            const uint32_t rounds = rnd(8) == 0 ? 1 + rnd(8) : rnd(10) == 0 ? 500 + rnd(40) : 1 + rnd(300), stride = 8 + 4 * rnd(6) + (rnd(10) == 0 ? rnd(4) : 0);
            const int way = rnd(20); // 0: anywhere, 1: the output just at or over an input, 2: near the end of local store; else apart
            uint32_t at = 0x400 + 16 * rnd(64); auto place = [&](uint32_t size) { const uint32_t p = at; at += size + 16 * rnd(8) & ~15u; return p; };
            const uint32_t pal = place(0x4000), pal2 = rnd(3) ? pal + 16 * 4 * rnd(8) : place(0x4000), ia = place(rounds * 16 + 64), ib = place(rounds * 16 + 64), idx = place(rounds * stride + 64) + (rnd(3) ? 0 : rnd(16)), o = place(rounds * t.size + 16), o2 = place(rounds * 16 + 16);
            uint32_t v[] = { pal, pal2, ia, ib, idx, o, o2 };
            if (way == 0) for (auto& x : v) x = 16 * rnd(0x4000);
            if (way == 1) v[5] = v[rnd(5)] + 16 * rnd(rounds + 4) - 16 * rnd(rounds + 4) & 0x3fff0;
            if (way == 2) { const uint32_t up = 0x40000 - 16 * rnd(6) - (v[6] + rounds * 16); for (auto& x : v) x = x + up & 0x3ffff; }
            set(0, 0x4000 + 4 * rnd(1000)); set(t.count, rounds); set(t.out, v[5]); set(t.out2, v[6]); set(t.index, v[4]); set(t.stride, stride); set(t.a, v[2]); set(t.b, v[3]); set(t.base, v[0]); set(t.base2, v[1]);
            if (t.at == 0x5fd0 || t.at == 0x60a0) for (int r = 6; r < 9; r++) if (r != t.count && r != t.stride) for (int k = 0; k < 4; k++) ((uint32_t*)&ca.r[r])[k] = number(kind);
            cb = ca; memcpy(A, I, 0x40000); memcpy(B, I, 0x40000);
            _mm_setcsr(kSpuMxcsr); const uint32_t ra = t.off(ca, A, t.at), rb = t.on(cb, B, t.at); _mm_setcsr(old);
            runs++;
            if (ra != rb || memcmp(A, B, 0x40000) || memcmp(ca.r, cb.r, sizeof ca.r)) {
                if (wrong++ < 3) { uint32_t p = 0; while (p < 0x40000 && A[p] == B[p]) p++; int r = 0; while (r < 128 && !memcmp(&ca.r[r], &cb.r[r], 16)) r++;
                    printf("%s: differs, way %d kind %d rounds %u stride %u: first byte %05X (output at %05X), register %d, returns %x %x\n", t.name, way, kind, rounds, stride, p, v[5], r, ra, rb); }
            }
        }
        bad += wrong; auto& c = counts[std::string("wws55 ") + t.name];
        printf("%s: %d runs, %llu differ; done two at once %llu, left: rounds %llu, ranges %llu, fixed numbers %llu, matrices %llu, numbers %llu\n", t.name, n, (unsigned long long)wrong, (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2], (unsigned long long)c[3], (unsigned long long)c[4], (unsigned long long)c[5]);
        // how long, with numbers as in the game
        fill(0); memcpy(A, I, 0x40000); memset(&ca, 0, sizeof ca); auto set = [&](int r, uint32_t v) { if (r >= 0) for (int k = 0; k < 4; k++) ((uint32_t*)&ca.r[r])[k] = v; };
        for (int r = 6; r < 9; r++) set(r, 0x3f800000);
        set(0, 0x4000); set(t.count, 180); set(t.out, 0x20000); set(t.out2, 0x24000); set(t.index, 0x10000); set(t.stride, 16); set(t.a, 0x14000); set(t.b, 0x18000); set(t.base, 0x1000); set(t.base2, 0x8000);
        counting = false; double ns[2]; _mm_setcsr(kSpuMxcsr);
        for (int k = 0; k < 2; k++) { const auto t0 = std::chrono::steady_clock::now(); for (int i = 0; i < 20000; i++) { cb = ca; (k ? t.on : t.off)(cb, A, t.at); } ns[k] = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 20000 / 180; }
        _mm_setcsr(old); counting = true; printf("       %.1f -> %.1f ns a round\n", ns[0], ns[1]);
    }
    printf("%llu runs, %llu differ\n", (unsigned long long)runs, (unsigned long long)bad); return bad != 0;
}
