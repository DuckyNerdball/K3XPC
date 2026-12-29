// Water at a wide FIELD OF VIEW (docs/PC_SETTINGS.md, "Water at a wide view"). The water job (wws46) makes the surface of each plate of water out of square cells: it begins with cells of 128 m and goes
// on, 1/sqrt(2) of the size at a time, with those that lie in the view at a depth of less than 25 cells (M+620 / 128). The cells of one step may be 9216 at most (M+632; the job's memory is full with that),
// and when they are more it leaves out rows: no water there. At the console's 80 degrees they nearly always fit; a wider view, or a wide picture, has more. So before the job starts the number of
// cells it would need is worked out, and while that is too much, the 25 is made smaller for this picture: the cells are a little larger then, but the water is whole. Views no wider than the console's are left alone.
#include "gcm.h"
#include "hle.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a); PPU_FUNC(sub_##a)
namespace {
float ldf(u32 a) { const u32 v = ld32(g_mem + a); float f; memcpy(&f, &v, 4); return f; }
void stf(u32 a, float f) { u32 v; memcpy(&v, &f, 4); st32(g_mem + a, v); }
constexpr u32 M = 0x15972B0, VIEW = 272, PLATE = 3888, IN_VIEW = 1456;
constexpr float DETAIL = 3200, WAVES = 10; // what sub_00212E78 puts into M+620 and M+820
struct Plane { float x, y, z, w; }; struct Point { float x, z; };
struct Poly { Point p[16]; int n = 0; };
Plane plane(u32 a) { return { ldf(a), ldf(a + 4), ldf(a + 8), ldf(a + 12) }; }
float dot(const Plane& a, const Plane& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
void clip(Poly& a, float x, float z, float w) { // keeps x X + z Z + w >= 0
    Poly o; for (int i = 0; i < a.n && o.n < 15; i++) {
        const Point p = a.p[i], q = a.p[i + 1 == a.n ? 0 : i + 1]; const float u = x * p.x + z * p.z + w, v = x * q.x + z * q.z + w;
        if (u >= 0) o.p[o.n++] = p; if ((u >= 0) != (v >= 0)) { const float t = u / (u - v); o.p[o.n++] = { p.x + t * (q.x - p.x), p.z + t * (q.z - p.z) }; } }
    a = o;
}
struct View { Plane ahead, side[4]; float near_; };
struct Plate { float x, y, z, w, d; };
// the cells of the step after the one with cells of c metres, or 0 where nothing is left. The job moves the sides of the view out by the height of the waves (M+820, 10 cells; with larger cells
// fewer, so that it stays the same height); about 26 cells are what it adds (31 and 29 to be safe)
// round the edge, and it goes up to the next 8 and 4 (compared with the job: build/watmodel.py).
int cells(const View& v, const Plate& p, float c, bool odd, float k) {
    const float waves = WAVES * k * 128 / DETAIL;
    Poly a; a.n = 4; a.p[0] = { p.x, p.z }; a.p[1] = { p.x + p.w, p.z }; a.p[2] = { p.x + p.w, p.z + p.d }; a.p[3] = { p.x, p.z + p.d };
    clip(a, -v.ahead.x, -v.ahead.z, k * c - v.near_ - v.ahead.w - v.ahead.y * p.y);
    for (const Plane& s : v.side) clip(a, s.x, s.z, s.w + s.y * p.y + waves * c * std::fabs(s.y));
    if (a.n < 3) return 0;
    float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f }; const float s = odd ? 1.41421356f / c : 1 / c;
    for (int i = 0; i < a.n; i++) { const float q[2] = { odd ? a.p[i].x : a.p[i].x + a.p[i].z, odd ? a.p[i].z : a.p[i].x - a.p[i].z }; for (int j = 0; j < 2; j++) { lo[j] = std::min(lo[j], q[j]); hi[j] = std::max(hi[j], q[j]); } }
    const int w = ((int)std::ceil((hi[0] - lo[0]) * s) + 31 + 7) & ~7, h = ((int)std::ceil((hi[1] - lo[1]) * s) + 29 + 3) & ~3; return w * h;
}
}
HOOK(002134C4) {
    static const bool off = [] { const char* e = getenv("KZ_WATER"); return e && !atoi(e); }(), log = getenv("KZ_WATER_LOG") != nullptr;
    const int most = (int)ld32(g_mem + M + 632), views = std::min<int>(ld32(g_mem + M + 544), 2); const u32 plates = ld32(g_mem + M + 548); const int last = (int)ld32(g_mem + M + 568); float k = DETAIL / 128;
    if (!off && plates && last < 256) for (int i = 0; i < views; i++) {
        const u32 a = M + VIEW * i; View v; v.ahead = plane(a + 144); for (int j = 0; j < 4; j++) v.side[j] = plane(a + 160 + 16 * j); v.near_ = ldf(a + 240);
        if (std::fabs(dot(v.ahead, v.side[0])) < .646f && std::fabs(dot(v.ahead, v.side[1])) < .430f) continue; // sin 40 degrees = .643, and .427 from the middle to the top of a 16:9 picture
        for (int j = 0; j <= last; j++) {
            const u32 b = plates + PLATE * j; if (!(g_mem[b + 214] & 1) || !g_mem[b + IN_VIEW * i + 2420]) continue;
            const Plate p{ ldf(b), ldf(b + 4), ldf(b + 8), ldf(b + 16), ldf(b + 24) }; float c = 128; bool any = false;
            for (int l = 0; l < 38; l++, c *= .70710678f) {
                const int n = cells(v, p, c, l & 1, k); if (!n) { if (any) break; continue; } any = true; if (n <= most) continue;
                float lo = 4, hi = k; for (int t = 0; t < 9; t++) { const float m = (lo + hi) / 2; (cells(v, p, c, l & 1, m) > most ? hi : lo) = m; } k = lo;
            }
        }
    }
    if (static const bool swing = getenv("KZ_WATER_SWING") != nullptr; swing && kz_ab) k = 18 + 7 * std::sin((float)(gcm_flips() % 120) * .0523599f); // tests: does a change of the detail show?
    stf(M + 620, k * 128); stf(M + 820, WAVES * k * 128 / DETAIL);
    if (log) { static float was = 0; static u32 n = 0; if (std::fabs(k - was) > .5f || !(n++ % 300)) { was = k; kz_log("water: detail %.2f of 25, last picture used %u of %u and %u of %u", k, ld16(g_mem + M + 792), ld16(g_mem + M + 788), ld16(g_mem + M + 794), ld16(g_mem + M + 790)); } }
    orig_002134C4(ctx, base);
}
