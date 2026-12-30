// Killzone 3's post effect graph read back into operations over whole pictures, and those operations as compute dispatches (glsl/post_kz3_fx.comp).
// Shared by the port (gpu/post_kz3.cpp) and the offline test (tests/post_kz3/gpu_post.cpp), so that the test runs the code the game runs. docs/POST_KZ3.md.
//
// A node (PPU 20BED4 queues one) is a list of jobs for one SPU program, one job per tile of the output picture. A job's command list names its buffers:
// set 0 the program, 2 and 3 the inputs (lists of rows {size, address}, with a border around the tile), 6 the tile itself where the program reads what it
// writes over, 7 the parameters (a list of blocks), 1 and 8 work space. User data (0x30 bytes after the run command):
//   +00, +04, +08  shape of inputs 2, 3, (6): width << 24 | height << 16 | border x << 11 | border y << 6 | bytes per pixel, in pixels of the input with borders
//   +10            where the tile goes     +14  tile width << 16 | height     +18  row length of the output << 16 | flags (low 4 bits: the tile touches the
//   left 1, right 2, top 4, bottom 8 edge)     +1C  tile x << 24 | tiles across << 16 | tile y << 8 | tiles down     +20  bytes per pixel << 24
#pragma once
#include <emmintrin.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace kz3post {
typedef uint32_t u32; typedef int32_t s32;
enum { P_ZERO = 24, P_GRAIN, P_DOWNSAMPLE, P_UPSAMPLE, P_ADD, P_MODULATE, P_MLAA, P_TRANSPOSE, P_CLAMP, P_BLEND, P_HBLUR, P_VBLUR, P_CAPTURE, P_INTEGRATE, P_ILR, P_ILRSHARP, P_VIGNETTE, P_MOTION, P_DOF, P_FUZZY, P_UNLOCK };
struct Node {
    u32 prog = 0, flags = 0, ea = 0;                  // wwsNN; the flags without the edge bits; the node
    u32 dst = 0, ds = 0, w = 0, h = 0, bpp = 0;       // output: address, row length in bytes, size in pixels, bytes per pixel
    u32 in[3] = {}, is[3] = {}, iw[3] = {}, ih[3] = {}, ibpp[3] = {}, bx[3] = {}, by[3] = {}; // inputs (sets 2, 3, 6): first pixel, row length, size, bytes per pixel, the border a tile reads
    s32 param = -1; u32 nparam = 0;                   // the first block of parameters: index into Plan::params, words
    u32 pic = 0, pic_size = 0;                        // further blocks, when they are one piece of memory (ILRSharp: a picture)
    u32 tw = 0, th = 0;                               // the tiles
    s32 table = -1;                                   // tables(): index into Plan::params
};
struct Plan { std::vector<Node> nodes; std::vector<u32> params; std::string why; };

inline bool refuse(Plan& p, u32 node, const char* what, u32 v = 0) { char b[160]; snprintf(b, sizeof b, "node %08X: %s %X", node, what, v); p.why = b; return false; }
// rd(ea): a big-endian word of guest memory. module(ea): the number in wwsNN of the SPU image at ea, or -1.
template <class Rd, class Mod> bool parse(Plan& plan, u32 node, Rd&& rd, Mod&& module) {
    const u32 jobs = rd(node + 4), list = rd(node + 8); if (!jobs || jobs > 256) return refuse(plan, node, "number of jobs", jobs);
    Node n; n.ea = node; u32 first[12] = {}, params[8][2] = {}, nparams = 0; bool have[3] = {};
    for (u32 j = 0; j < jobs; j++) {
        const u32 hi = rd(list + j * 8), ea = rd(list + j * 8 + 4), len = hi >> 16 & 0xFFF; if (len < 0x40 || len > 0x200 || ea & 7) return refuse(plan, node, "length of a job", len);
        u32 at[9] = {}, size[9] = {}, c = 0; bool run = false;
        for (; c + 8 <= len; c += 8) {
            const u32 h = rd(ea + c), lo = rd(ea + c + 4), type = h >> 9 & 7, set = h >> 5 & 15; if (type == 5) { run = true; c += 8; break; } if (type != 2) continue; if (set > 8) return refuse(plan, node, "buffer set", set);
            if (lo && !(h >> 14 & 1) && set) return refuse(plan, node, "a buffer that is no list, set", set); at[set] = lo & ~15u; size[set] = (h >> 18) * 16; }
        if (!run) return refuse(plan, node, "a job without a run command", j); c = (c + 15) & ~15u; if (c + 0x30 > len) return refuse(plan, node, "user data", len);
        u32 u[12]; for (int k = 0; k < 12; k++) u[k] = rd(ea + c + k * 4);
        const u32 tx = u[7] >> 24, cols = u[7] >> 16 & 255, ty = u[7] >> 8 & 255, rows = u[7] & 255, tw = u[5] >> 16, th = u[5] & 0xFFFF, ds = u[6] >> 16, bpp = u[8] >> 24;
        if (!cols || !rows || tx >= cols || ty >= rows || cols * rows != jobs || !tw || !th || (bpp != 4 && bpp != 8) || !ds || ds % bpp) return refuse(plan, node, "tiles", u[7]);
        const u32 edge = (tx == 0 ? 1 : 0) | (tx + 1 == cols ? 2 : 0) | (ty == 0 ? 4 : 0) | (ty + 1 == rows ? 8 : 0); if ((u[6] & 15) != edge) return refuse(plan, node, "edge flags", u[6]);
        const u32 dst = u[4] - ty * th * ds - tx * tw * bpp;
        if (!j) {
            for (int k = 0; k < 12; k++) first[k] = u[k]; n.prog = (u32)module(at[0]); n.flags = u[6] & 0xFFF0; n.dst = dst; n.ds = ds; n.bpp = bpp; n.w = cols * tw; n.h = rows * th; n.tw = tw; n.th = th;
            if (n.w * bpp > ds || dst & 3) return refuse(plan, node, "output", ds);
            if (at[7]) { if (size[7] > 64 || size[7] < 8) return refuse(plan, node, "parameter list", size[7]); for (u32 i = 0; i < size[7]; i += 8) { if (!(rd(at[7] + i) & 0x7FFF)) break; params[nparams][0] = rd(at[7] + i) & 0x7FFF; params[nparams][1] = rd(at[7] + i + 4); nparams++; } }
        } else {
            if (u[0] != first[0] || u[1] != first[1] || u[2] != first[2] || u[3] != first[3] || u[5] != first[5] || (u[6] ^ first[6]) & ~15u || (u[7] ^ first[7]) & 0x00FF00FF || u[8] != first[8] || dst != n.dst) return refuse(plan, node, "tiles that differ", j);
            if ((u32)module(at[0]) != n.prog) return refuse(plan, node, "programs that differ", j);
            if (at[7]) { u32 k = 0; for (u32 i = 0; i < size[7] && (rd(at[7] + i) & 0x7FFF); i += 8, k++) if (k >= nparams || (rd(at[7] + i) & 0x7FFF) != params[k][0] || rd(at[7] + i + 4) != params[k][1]) return refuse(plan, node, "parameters that differ", j); if (k != nparams) return refuse(plan, node, "parameters that differ", j); } else if (nparams) return refuse(plan, node, "parameters that differ", j);
        }
        // inputs: sets 2 and 3 are pictures of their own with a border, set 6 is the tile itself
        for (int k = 0; k < 3; k++) {
            const u32 set = k == 0 ? 2 : k == 1 ? 3 : 6, a = at[set]; if (!a) { if (have[k]) return refuse(plan, node, "an input that is missing in a tile, set", set); continue; }
            if (j && !have[k]) return refuse(plan, node, "an input only some tiles have, set", set); have[k] = true;
            // a list of rows; one with an odd number of rows begins with an empty entry (lists are multiples of 16 bytes)
            const u32 s = u[k], iw = s >> 24, ih = s >> 16 & 255, bx = s >> 11 & 31, by = s >> 6 & 31, ib = s & 63, nrows = k == 2 ? th : ih; u32 l = a;
            if (nrows < 2 || size[set] != ((nrows * 8 + 15) & ~15u)) return refuse(plan, node, "rows of an input, set", set); if (nrows & 1) { if (rd(l) || rd(l + 4)) return refuse(plan, node, "the start of a list of rows, set", set); l += 8; }
            const u32 r0 = rd(l + 4), pitch = rd(l + 12) - r0, rsize = rd(l) & 0x7FFF; for (u32 r = 1; r < nrows; r++) if (rd(l + r * 8 + 4) != r0 + r * pitch || (rd(l + r * 8) & 0x7FFF) != rsize) return refuse(plan, node, "rows of an input that are not a picture", r);
            if (k == 2) { // what is written over: exactly the tile
                if (r0 != u[4] || pitch != ds || rsize != tw * bpp) return refuse(plan, node, "set 6 is not the tile", r0);
                if (!j) { n.in[2] = n.dst; n.is[2] = ds; n.iw[2] = n.w; n.ih[2] = n.h; n.ibpp[2] = bpp; } continue; }
            if ((ib != 4 && ib != 8) || iw <= 2 * bx || ih <= 2 * by || rsize != iw * ib || !pitch || pitch % ib || pitch > 0x4000) return refuse(plan, node, "shape of an input", s);
            const u32 cw = iw - 2 * bx, ch = ih - 2 * by, src = r0 + by * pitch + bx * ib - ty * ch * pitch - tx * cw * ib;
            if (!j) { n.in[k] = src; n.is[k] = pitch; n.iw[k] = cols * cw; n.ih[k] = rows * ch; n.ibpp[k] = ib; n.bx[k] = bx; n.by[k] = by; if (n.iw[k] * ib > pitch) return refuse(plan, node, "row length of an input", pitch); }
            else if (src != n.in[k] || pitch != n.is[k]) return refuse(plan, node, "inputs that differ", j);
        }
    }
    if (nparams) {
        if (params[0][0] > 0x400 || params[0][0] & 3) return refuse(plan, node, "size of the parameters", params[0][0]);
        n.param = (s32)plan.params.size(); n.nparam = params[0][0] / 4; for (u32 k = 0; k < n.nparam; k++) plan.params.push_back(rd(params[0][1] + k * 4));
        if (nparams > 1) { n.pic = params[1][1]; for (u32 k = 1; k < nparams; k++) { if (params[k][1] != n.pic + n.pic_size) return refuse(plan, node, "parameter blocks apart", k); n.pic_size += params[k][0]; } }
    }
    plan.nodes.push_back(n); return true;
}

// ---- the operations (glsl/post_kz3_fx.comp: constant 0 chooses one) and the steps of a frame
enum { ZERO, FUZZY, HBLUR, VBLUR, MODULATE, UPSAMPLE, MOTION, DOF, DOWNSAMPLE, CAPTURE, INTEGRATE, VIGNETTE, ILR, GRAIN, ILRSHARP, ADD, CLAMP, BLEND, OPS, HI_ZERO = OPS, HI_FUZZ, HI_MOTION, HI_DOF, HI_FAR_SOURCE, HI_FAR_BLUR, HI_OVER, HI_VIGNETTE, HI_FUSED, HI_FUSED_FRAME, ALL_OPS, MLAA_STEP = 100 }; // HI_*: glsl/post_kz3_hi.comp
struct Push { s32 src, ss, sw, sh, dst, ds, w, h, src2, ss2, sw2, sh2, kind, param, wide, pic, tw, th; }; // addresses and row lengths in words of the mirror; tw, th: the console's tiles, where a program counts from a tile's corner (else 0)
struct Step { Push c; u32 op; bool wait; u32 node, nodes, pic_words; };                                       // wait: touches what an earlier step of the group wrote; node, nodes: which of the plan's nodes it stands for
struct Range { u32 a, e; bool hits(u32 b, u32 n) const { return n && a < b + n && b < e; } };
// base: the guest address of the mirror's first word (the mirror must hold every picture: see window()); params_at: the word where Plan::params lie.
// False: something the shader cannot do (why says what), the SPUs have to make this frame.
// sums_at: the word where SUMS words lie for the exposure meter (0: it is not wanted). BloomCapture's jobs do not only make a picture: each adds its tile's brightness to a word of main memory that
// parameter 134 names, and the engine sets the exposure by it. The n-th BloomCapture of the plan gets the METER words from sums_at + n * METER, one per tile (meters() reads them).
enum { METER = 256, METERS = 4, SUMS = METER * METERS };
inline bool meter_of(const Node& n, u32& tiles, u32& shift) { // tiles of a BloomCapture, and how many bits below 1 its sums keep: a pixel adds less than 7.01 * 255
    if (n.prog != P_CAPTURE || !n.tw || !n.th) return false; tiles = (n.w / n.tw) * (n.h / n.th); shift = 0; if (!tiles || tiles > METER || (uint64_t)n.tw * n.th * 1788 >> 32) return false;
    while (shift < 12 && !((uint64_t)n.tw * n.th * 1788 << (shift + 1) >> 32)) shift++; return true; }
struct Meter { u32 ea, first, tiles, shift; }; // main memory's word, the first of its sums
inline std::vector<Meter> meters(const Plan& p) { std::vector<Meter> r; u32 k = 0; for (auto& n : p.nodes) if (n.prog == P_CAPTURE) { u32 t, s; if (k < METERS && n.param >= 0 && n.nparam == 136 && meter_of(n, t, s)) r.push_back({ p.params[n.param + 134], k * METER, t, s }); k++; } return r; }
inline u32 meter_sum(const Meter& m, const u32* sums) { u32 r = 0; for (u32 i = 0; i < m.tiles; i++) r += sums[m.first + i] >> m.shift; return r; } // each job rounds down
// ---- for the shader that uses the card's own arithmetic (glsl/post_kz3_fx.comp, NATIVE): where the vignette and the two programs of the lens reflections stand at each column and row. The console's programs
// step through their tiles with sums that are cut off, so that a place depends on all steps before it; these places are the same in every frame, and here they are made once instead of anew for every pixel.
// The numbers are the SPU's: every step cut off towards zero, a product with a sum cut off once (in double precision nothing is lost before that).
struct Cut { // while it lives, this thread's floats are cut off and tiny ones are zero
    const u32 was = _mm_getcsr(); Cut() { _mm_setcsr(0x1F80 | 0x6000 | 0x8040); } ~Cut() { _mm_setcsr(was); }
    static float back(const volatile double& v) { return (float)v; }
    static float mul(float a, float b) { volatile double x = a, y = b, r = x * y; return back(r); } static float add(float a, float b) { volatile double x = a, y = b, r = x + y; return back(r); } static float sub(float a, float b) { return add(a, -b); }
    static float fma(float a, float b, float c) { volatile double x = a, y = b, p = x * y, r = p + c; return back(r); } static float recip(float a) { volatile float one = 1, x = a, r = one / x; return r; }
    static float inv(u32 n) { const float v = (float)n, r = recip(v); return fma(fma(-r, v, 1), r, r); }
};
inline bool tables(Plan& p) { // false: there is something this cannot do, the shader has to step by itself (the one without NATIVE)
    static std::map<std::array<u32, 5>, std::vector<u32>> made; const auto bits = [](float f) { u32 u; memcpy(&u, &f, 4); return u; };
    for (auto& n : p.nodes) { if (n.prog != P_VIGNETTE && n.prog != P_ILR && n.prog != P_ILRSHARP) continue; if (!n.tw || !n.th || n.w % n.tw || n.h % n.th || n.w > 2048 || n.h > 2048 || (n.prog == P_ILR ? n.w % 20 : n.prog == P_ILRSHARP ? n.tw % 20 : n.tw % 4)) return false;
        auto& t = made[{ n.prog, n.w, n.h, n.tw, n.th }];
        if (t.empty()) { Cut c; const u32 cols = n.w / n.tw, rows = n.h / n.th; const float ic = c.inv(cols), ir = c.inv(rows);
            if (n.prog == P_ILR) { // each row: the first pixel of each of the four lanes, and y; at the end the step
                const float fw = (float)n.w, fh = (float)n.h, rw = c.recip(fw), rh = c.recip(fh); float a = c.mul(2, rw); const float dx = c.fma(c.fma(-a, fw, 2), rw, a); a = c.mul(2, rh); const float dy = c.fma(c.fma(-a, fh, 2), rh, a), d4 = c.mul(dx, 4);
                float x[4] = { -1, c.sub(dx, 1), c.sub(c.add(dx, dx), 1), c.fma(dx, 3, -1) }, y = -1;
                for (u32 r = 0; r < n.h; r++) { for (float v : x) t.push_back(bits(v)); t.push_back(bits(y)); for (float& v : x) { for (u32 k = 0; k < n.w / 20 * 5; k++) v = c.add(v, d4); v = c.sub(v, 2); } y = c.add(y, dy); }
                t.push_back(bits(d4));
            } else if (n.prog == P_VIGNETTE) { // X of every column, Y of every row
                for (u32 i = 0; i < cols; i++) { const float x0 = c.mul(ic, (float)i), X0 = c.fma(x0, 2, -1), X1 = c.fma(c.add(x0, ic), 2, -1), d4 = c.mul(c.sub(X1, X0), c.recip((float)n.tw * 0.25f)); float x[4]; for (int k = 0; k < 4; k++) x[k] = c.fma(d4, (float)(k - 4) * 0.25f, X0);
                    for (u32 k = 0; k < n.tw; k++) t.push_back(bits(x[k & 3] = c.add(x[k & 3], d4))); }
                for (u32 i = 0; i < rows; i++) { const float y0 = c.mul(ir, (float)i), dy = c.mul(c.inv(n.th), c.sub(c.add(y0, ir), y0)); float y = y0; for (u32 k = 0; k < n.th; k++) { t.push_back(bits(c.fma(y, 2, -1))); y = c.add(y, dy); } }
            } else { // ILRSharp: Y of every row; the step of every tile; the first pixels of the four lanes in every row of a tile, tile after tile
                for (u32 i = 0; i < rows; i++) { const float y0 = c.mul(ir, (float)i), Y0 = c.fma(y0, 2, -1), dy = c.mul(c.inv(n.th), c.sub(c.fma(c.add(y0, ir), 2, -1), Y0)); float y = Y0; for (u32 k = 0; k < n.th; k++) { t.push_back(bits(y)); y = c.add(y, dy); } }
                std::vector<float> x(cols * 4), d4(cols), D(cols); for (u32 i = 0; i < cols; i++) { const float x0 = c.mul(ic, (float)i), X0 = c.fma(x0, 2, -1); D[i] = c.sub(c.fma(c.add(x0, ic), 2, -1), X0); const float dx = c.mul(c.inv(n.tw), D[i]); d4[i] = c.mul(dx, 4); t.push_back(bits(d4[i])); for (int k = 0; k < 4; k++) x[i * 4 + k] = c.fma(dx, (float)k, X0); }
                for (u32 r = 0; r < n.th; r++) { for (float v : x) t.push_back(bits(v)); for (u32 i = 0; i < cols * 4; i++) { for (u32 k = 0; k < n.tw / 4; k++) x[i] = c.add(x[i], d4[i / 4]); x[i] = c.sub(x[i], D[i / 4]); } }
            } }
        n.table = (s32)p.params.size(); p.params.insert(p.params.end(), t.begin(), t.end()); }
    return true;
}
inline bool steps(const Plan& p, u32 base, u32 params_at, std::vector<Step>& out, std::string& why, u32 sums_at = 0) {
    u32 captures = 0;
    std::vector<Range> wrote, read; auto fail = [&](const Node& n, const char* what) { char b[160]; snprintf(b, sizeof b, "node %08X (wws%u, flags %X): %s", n.ea, n.prog, n.flags, what); why = b; return false; };
    for (size_t i = 0; i < p.nodes.size(); i++) {
        const Node& n = p.nodes[i]; auto at = [&](u32 ea) { return ea ? (s32)((ea - base) / 4) : 0; }; Step s{}; s.node = (u32)i; s.nodes = 1; const bool wide = n.bpp == 8;
        s.c = { at(n.in[0]), (s32)n.is[0] / 4, (s32)n.iw[0], (s32)n.ih[0], at(n.dst), (s32)n.ds / 4, (s32)n.w, (s32)n.h, at(n.in[1]), (s32)n.is[1] / 4, (s32)n.iw[1], (s32)n.ih[1], 0, n.param >= 0 ? (s32)params_at + n.param : 0, wide, at(n.pic) };
        auto in = [&](int k, u32 bpp, u32 w, u32 h) { return n.in[k] && n.ibpp[k] == bpp && n.iw[k] == w && n.ih[k] == h; }; const u32 v = n.flags & 0xFF00;
        switch (n.prog) {
        case P_TRANSPOSE: { // Transpose, MLAA, Transpose, MLAA over the frame: one step
            if (i + 3 >= p.nodes.size() || p.nodes[i + 1].prog != P_MLAA || p.nodes[i + 2].prog != P_TRANSPOSE || p.nodes[i + 3].prog != P_MLAA) return fail(n, "not followed by MLAA, Transpose, MLAA");
            for (int k = 0; k < 4; k++) { const Node& x = p.nodes[i + k]; if (x.dst != n.dst || x.ds != n.ds || x.bpp != 4 || x.in[0] || x.in[1] || x.in[2] || x.nparam != 4 || (x.flags & 0xDFF0) != 0x200 || ((x.flags & 0x2000) != 0) != (k < 2)) return fail(x, "MLAA of another kind"); }
            if (n.w * 4 != n.ds || p.nodes[i + 1].w != n.w || p.nodes[i + 1].h != n.h) return fail(n, "MLAA over a picture with gaps"); s.op = MLAA_STEP; s.nodes = 4; i += 3; break; }
        case P_MLAA: return fail(n, "MLAA without its Transpose");
        case P_ZERO: if (n.in[0] || n.in[1] || n.in[2] || v) return fail(n, "inputs"); s.op = ZERO; break;
        case P_FUZZY: if (!in(0, 4, n.w, n.h) || n.in[1] || n.in[2] || wide || n.nparam != 4 || v != 0x200) return fail(n, "shape"); s.op = FUZZY; break;
        case P_HBLUR: case P_VBLUR: if (!in(0, n.bpp, n.w, n.h) || n.in[1] || n.in[2] || (v != 0 && v != 0x2000 && v != 0x4000) || (v && wide)) return fail(n, "shape"); s.op = n.prog == P_HBLUR ? HBLUR : VBLUR; s.c.kind = v == 0x4000 ? 2 : v == 0x2000 ? 1 : 0; break;
        case P_MODULATE: if (!in(0, n.bpp, n.w, n.h) || n.in[1] || n.in[2] || n.nparam != 4 || v != 0x200) return fail(n, "shape"); s.op = MODULATE; break;
        case P_UPSAMPLE: if (!in(0, n.bpp, n.w / 2, n.h / 2) || n.in[1] || (v != 0 && v != 0x800 && v != 0x1000) || (v != 0) != (n.in[2] != 0)) return fail(n, "shape"); s.op = UPSAMPLE; s.c.kind = v == 0x1000 ? 4 : v == 0x800 ? 2 : 0; break;
        case P_MOTION: if (!in(0, 4, n.w, n.h) || !in(1, 4, n.w, n.h) || n.in[2] || wide || v != 0x400) return fail(n, "shape"); s.op = MOTION; break;
        case P_DOF: if (!in(0, 4, n.w, n.h) || !in(1, 4, n.w, n.h) || !n.in[2] || wide || v != 0xC00) return fail(n, "shape"); s.op = DOF; break;
        case P_DOWNSAMPLE: if (!(in(0, n.bpp, n.w * 2, n.h * 2) || in(0, n.bpp, n.w * 2, n.h * 2 + 1)) || n.in[1] || n.in[2] || v) return fail(n, "shape"); s.op = DOWNSAMPLE; break; // 45 rows become 22
        case P_CAPTURE: if (!in(0, 4, n.w, n.h) || !in(1, 4, n.w, n.h) || n.in[2] || !wide || n.nparam != 136 || v != 0x200) return fail(n, "shape"); s.op = CAPTURE; s.c.tw = (s32)n.tw; s.c.th = (s32)n.th;
            if (u32 t, sh; !meter_of(n, t, sh) || captures >= METERS) return fail(n, "tiles of the exposure meter"); else { s.c.kind = (s32)sh; s.c.pic = sums_at ? (s32)(sums_at + captures * METER) : 0; } captures++; break;
        case P_INTEGRATE: if (!in(0, 8, n.w, n.h) || n.in[1] || n.in[2] || wide || n.nparam != 4 || v != 0x200) return fail(n, "shape"); s.op = INTEGRATE; break;
        case P_VIGNETTE: if (!in(0, 4, n.w, n.h) || n.in[1] || n.in[2] || wide || n.nparam != 4 || v != 0x200) return fail(n, "shape"); s.op = VIGNETTE; s.c.tw = (s32)n.tw; s.c.th = (s32)n.th; if (n.table >= 0) s.c.kind = (s32)params_at + n.table; break;
        case P_ILR: if (!in(0, 4, n.w, n.h) || n.in[1] || n.in[2] || wide || v || n.w > 256 || n.h > 256 || n.tw != n.w || n.th != n.h || n.w % 20 || n.nparam) return fail(n, "shape"); s.op = ILR; if (n.table >= 0) s.c.kind = (s32)params_at + n.table; break; // one job; it works in blocks of 20 pixels
        case P_ILRSHARP: { // adds a part (parameters 4..7: x0, y0, x1, y1; rows of parameter 0 bytes) of the picture behind the parameters to its own output; works in blocks of 20 pixels
            if (n.in[0] || n.in[1] || !n.in[2] || wide || n.nparam != 8 || v != 0x1200 || !n.pic || n.tw % 20) return fail(n, "shape");
            const u32* q = &p.params[n.param]; if (!q[0] || q[0] & 3 || q[4] >= q[6] || q[5] >= q[7] || (q[6] - q[4]) & 1 || q[6] * 4 > q[0] || (uint64_t)q[7] * q[0] > n.pic_size) return fail(n, "picture");
            s.op = ILRSHARP; s.c.tw = (s32)n.tw; s.c.th = (s32)n.th; if (n.table >= 0) s.c.kind = (s32)params_at + n.table; break; }
        case P_GRAIN: if (!in(0, 4, n.w, n.h) || !in(1, 4, n.w, n.h) || n.in[2] || wide || n.nparam != 132 || v != 0x200) return fail(n, "shape"); s.op = GRAIN; break;
        default: return fail(n, "a program that is not done");
        }
        // Steps that do not touch each other's pictures run side by side.
        const u32 o = n.ds * n.h; auto clash = [&](std::vector<Range>& r, u32 a, u32 z) { if (!a) return false; for (auto& x : r) if (x.hits(a, z)) return true; return false; };
        s.wait = s.op == MLAA_STEP || clash(wrote, n.dst, o) || clash(read, n.dst, o) || clash(wrote, n.pic, n.pic_size); for (int k = 0; k < 2; k++) s.wait |= clash(wrote, n.in[k], n.is[k] * n.ih[k]);
        if (s.wait) { wrote.clear(); read.clear(); } wrote.push_back({ n.dst, n.dst + o }); for (int k = 0; k < 2; k++) if (n.in[k]) read.push_back({ n.in[k], n.in[k] + n.is[k] * n.ih[k] }); if (n.pic) read.push_back({ n.pic, n.pic + n.pic_size });
        s.pic_words = s.op == CAPTURE ? METER : n.pic_size / 4; out.push_back(s);
    }
    return true;
}
// The same plan without the effects the player switched off. The bits are gpu/post.h's: 1 motion blur, 2 depth of field, 4 bloom, 8 lens reflections, 16 film grain, 64 vignette (32 colour grading and
// 128 MLAA are not in here: state.cpp, post_kz3.cpp). How the engine's effects hang together: motion blur makes a picture (premultiplied, its alpha says how much it covers), depth of field lays itself over
// that, the bloom is made apart, the reflections are made from it and added to it, that sum is laid over the first picture, the vignette darkens what covers and what shows through, and the whole is laid over
// the frame. An effect that is off leaves what it would have written as if it had made nothing. A frame that lacks some of the effects goes the same way.
inline void switch_off(Plan& p, u32 off) {
    if (!(off & 0x5F)) return; u32 bloom = 0, all = 0; for (auto& n : p.nodes) { if (n.prog == P_INTEGRATE) bloom = n.dst; if (n.prog == P_UPSAMPLE) all = n.in[0]; } // all: what the last Upsample lays over the frame
    const auto zero = [](Node n) { n.prog = P_ZERO; n.flags = 0x10; for (int k = 0; k < 3; k++) n.in[k] = n.is[k] = n.iw[k] = n.ih[k] = n.ibpp[k] = n.bx[k] = n.by[k] = 0; n.param = -1; n.nparam = 0; n.pic = n.pic_size = 0; return n; };
    std::vector<Node> out; bool made = false, reflected = false; // made: the bloom of this frame is there; reflected: only reflections are in it now
    for (Node n : p.nodes) {
        const u32 v = n.flags & 0xFF00; const bool to_bloom = made && n.dst == bloom && ((n.prog == P_UPSAMPLE && v == 0x1000) || n.prog == P_ILRSHARP);
        if (n.prog == P_INTEGRATE) made = true;
        if (n.prog == P_MOTION && off & 1) n = zero(n);
        else if (n.prog == P_DOF && off & 2) { if (n.in[2] == n.dst) continue; }
        else if (to_bloom && off & 8) continue;
        else if (to_bloom && off & 4 && !reflected) { reflected = true; if (n.prog == P_UPSAMPLE) { n.flags &= ~0xFF00u; n.in[2] = n.is[2] = n.iw[2] = n.ih[2] = n.ibpp[2] = 0; } else out.push_back(zero(n)); }
        else if (made && n.prog == P_UPSAMPLE && v == 0x800 && n.in[0] == bloom && off & 4 && !reflected) continue;
        else if (n.prog == P_VIGNETTE && off & 64 && n.dst == all && n.in[0] == n.dst) continue;
        else if (n.prog == P_GRAIN && off & 16 && n.param >= 0) { n.param = (s32)p.params.size(); p.params.resize(p.params.size() + n.nparam, 0); } // how much grain the last draw adds, by brightness: nothing anywhere, as in levels without grain
        out.push_back(n); }
    p.nodes = std::move(out);
}
// GRAPHICS > POST PROCESS RESOLUTION: the steps that make the 640x360 pictures of the frame's effects (how far out of focus, motion blur, depth of field, bloom over them, vignette), S times as large
// (glsl/post_kz3_hi.comp); all others stay. E: the word of the picture that is laid over the frame. False: the graph is not the one this knows, the console's size has to do.
// colour, fuzzy: words of the pictures from the RSX that are needed at that size (0: not needed).
struct Lifted { s32 colour = 0, fuzzy = 0; };
inline bool lift(const std::vector<Step>& in, s32 E, s32 S, std::vector<Step>& out, Lifted& l) {
    const auto big = [](const Step& s) { return s.op != MLAA_STEP && s.c.w == 640 && s.c.h == 360 && !s.c.wide; }; s32 C = 0, F = 0; const s32 w = 640 * S, h = 360 * S;
    for (auto& s : in) if (big(s) && (s.op == MOTION || s.op == DOF)) { if (C && C != s.c.src) return false; C = s.c.src; if (s.op == DOF) { if (F && F != s.c.src2) return false; F = s.c.src2; } }
    bool have_e = false, have_f = false, after = false; std::vector<Range> stale; const auto old = [&](s32 a, s32 row, s32 rows) { if (!a) return false; for (auto& r : stale) if (r.hits((u32)a, (u32)(row * rows))) return true; return false; }; // what was made at the other size only
    for (Step s : in) {
        const Push& c = s.c; Step n = s; n.wait = true; if (s.op == VIGNETTE) n.c.kind = 0; n.c.w = w; n.c.h = h; n.c.ds = w; int op = -1;
        if (big(s) && F && c.dst == F && F != E) {
            if (s.op == ZERO) { op = HI_ZERO; n.c.kind = 1; } else if (s.op == UPSAMPLE && (c.kind == 0 || c.kind == 4)) { op = HI_FUZZ; if (c.kind == 4 && !have_f) l.fuzzy = F; } else return false;
            have_f = true; if (old(c.src, c.ss, c.sh)) return false;
        } else if (big(s) && c.dst == E && !(s.op == UPSAMPLE && c.kind == 0)) { // that one makes the velocities, in the same memory
            if (s.op == ZERO) { op = HI_ZERO; n.c.kind = 0; } else if (s.op == MOTION) { if (old(c.src2, c.ss2, c.sh2)) return false; op = HI_MOTION; l.colour = C; n.c.src = c.src2; n.c.ss = c.ss2; n.c.sw = c.sw2; n.c.sh = c.sh2; }
            else if (!have_e) return false; else if (s.op == DOF) { if (!have_f) { l.fuzzy = F; have_f = true; } l.colour = C; op = HI_DOF;
                if (S > 2) { const s32 f = S > 4 ? 3 : 2; Step x = n; x.c.w = (w + f - 1) / f; x.c.h = (h + f - 1) / f; x.c.sw2 = w; x.c.sh2 = h; x.op = HI_FAR_SOURCE; out.push_back(x); x.op = HI_FAR_BLUR; out.push_back(x); } }
            else if (s.op == UPSAMPLE && c.kind == 2) { if (old(c.src, c.ss, c.sh)) return false; op = HI_OVER; } else if (s.op == VIGNETTE && c.src == E) op = HI_VIGNETTE; else return false;
            have_e = true;
        }
        if (op >= 0) { n.op = (u32)op; out.push_back(n); stale.push_back({ (u32)c.dst, (u32)(c.dst + c.ds * c.h) }); after = true; continue; }
        if (old(c.src, c.ss, c.sh) || old(c.src2, c.ss2, c.sh2) || ((s.op == UPSAMPLE && c.kind) || s.op == ILRSHARP ? old(c.dst, c.ds, c.h) : false)) return false;
        std::erase_if(stale, [&](const Range& r) { return r.hits((u32)c.dst, (u32)(c.ds * c.h)); }); // written anew, at the console's size
        if (after) { s.wait = true; after = false; } out.push_back(s); }
    return have_e;
}
// The lifted steps with motion blur, depth of field, the bloom over them and the vignette made in one pass (HI_FUSED, at the end), all reading the RSX's pictures where they are: the same arithmetic, rounded at the same places.
// frame: that pass also lays them over the frame (of the same size), into the picture that is shown. False: the steps come in another order than this knows, or one of the pictures it reads is written again before the end.
inline bool fuse(const std::vector<Step>& in, bool frame, bool plain, std::vector<Step>& out) {
    Step all{}; all.op = frame ? HI_FUSED_FRAME : HI_FUSED; int at = 0; bool fuzz = false; int zero = -1; /* a step that only empties the picture of how far out of focus: the next one writes all of it then */ std::vector<Range> keep; const auto from = [](s32 a, s32 row, s32 rows) { return Range{ (u32)a, (u32)(a + row * rows) }; };
    for (Step s : in) {
        const Push& c = s.c; if (s.op < HI_ZERO) { for (auto& r : keep) if (r.hits((u32)c.dst, (u32)(c.ds * c.h))) return false; out.push_back(s); continue; }
        if (s.op == HI_FUZZ || (s.op == HI_ZERO && c.kind == 1)) { if (at > 1) return false; if (s.op == HI_FUZZ && c.kind == 4 && !fuzz) s.c.kind |= 16; else if (s.op == HI_FUZZ && zero >= 0) { out.erase(out.begin() + zero); s.c.kind = 0; } fuzz = true; zero = s.op == HI_ZERO ? (int)out.size() : -1; out.push_back(s); }
        else if (s.op == HI_FAR_SOURCE || s.op == HI_FAR_BLUR) { s.c.kind = fuzz ? 0 : 16; zero = -1; out.push_back(s); }
        else if (s.op == HI_ZERO || s.op == HI_MOTION) { if (at) return false; at = 1; all.c = c; all.c.kind = 0; all.c.src2 = all.c.ss2 = all.c.sw2 = all.c.sh2 = 0; if (s.op == HI_MOTION) { all.c.kind = 1; keep.push_back(from(c.src, c.ss, c.sh)); } }
        else if (s.op == HI_DOF) { if (at != 1) return false; at = 2; all.c.kind |= fuzz ? 2 : 2 | 16; }
        else if (s.op == HI_OVER) { if (at < 1 || at > 2) return false; at = 3; all.c.kind |= 4; all.c.src2 = c.src; all.c.ss2 = c.ss; all.c.sw2 = c.sw; all.c.sh2 = c.sh; keep.push_back(from(c.src, c.ss, c.sh)); }
        else if (s.op == HI_VIGNETTE) { if (at < 1 || at > 3) return false; at = 4; all.c.kind |= 8; all.c.param = c.param; }
        else return false; }
    if (!at) return false; if (plain) all.c.kind |= 32; out.push_back(all); return true;
}
// Which steps may run side by side: the round each one runs in, one barrier between two rounds. A step waits for those before it that wrote what it touches or read what it writes; what it writes counts as read too.
// MLAA_STAGE + n are MLAA's stages 1 to 9 (glsl/mlaa_kz3.comp, in the order MLAA_ORDER) in their own buffers. Pictures that are no part of the mirror stand at addresses above it.
enum { MLAA_STAGE = 200 }; inline constexpr u32 MLAA_ORDER[9] = { 5, 6, 1, 8, 2, 7, 3, 9, 4 }; // corners, the columns' list of runs, runs, list of chains, chains applied, the same for the rows
inline std::vector<u32> rounds(const std::vector<Step>& st) {
    enum : u32 { FUZZ = 0xF0000000, FAR_A = 0xF0000010, FAR_B = 0xF0000020, EFFECTS = 0xF0000030, MLAA_FRAME = 0xF0000040, CORNERS = 0xF0000050, RUN_LIST = 0xF0000060, CHAIN_LIST = 0xF0000070, RUNS = 0xF0000080 }; struct Use { std::vector<Range> r, w; }; std::vector<Use> uses; std::vector<u32> round;
    for (auto& s : st) {
        const Push& c = s.c; Use u; const auto r = [&](u32 a, u32 n) { if (a && n) u.r.push_back({ a, a + n }); }; const auto w = [&](u32 a, u32 n) { u.w.push_back({ a, a + n }); };
        if (s.op > MLAA_STAGE) { const u32 n = s.op - MLAA_STAGE; if (n == 5) w(CORNERS, 1); else if (n == 6 || n == 7) w(RUN_LIST, 1); else if (n & 1 && n < 5) { r(RUN_LIST, 1); w(RUNS + (n >> 1), 1); } else if (n > 7) { r(CORNERS, 1); w(CHAIN_LIST, 1); } else { r(CORNERS, 1); r(CHAIN_LIST, 1); r(RUNS + (n >> 2), 1); w(MLAA_FRAME, 1); } }
        else if (s.op < HI_ZERO) { r((u32)c.src, (u32)(c.ss * c.sh)); r((u32)c.src2, (u32)(c.ss2 * c.sh2)); if (s.op == CAPTURE) { if (c.pic) w((u32)c.pic, s.pic_words); } else r((u32)c.pic, s.pic_words); w((u32)c.dst, (u32)(c.ds * c.h)); }
        else if (s.op == HI_FUZZ || s.op == HI_ZERO) { r((u32)c.src, (u32)(c.ss * c.sh)); w(FUZZ, 1); } else if (s.op == HI_FAR_SOURCE) { r(FUZZ, 1); w(FAR_A, 1); } else if (s.op == HI_FAR_BLUR) { r(FUZZ, 1); r(FAR_A, 1); w(FAR_B, 1); }
        else { r((u32)c.src, (u32)(c.ss * c.sh)); r((u32)c.src2, (u32)(c.ss2 * c.sh2)); r(FUZZ, 1); r(FAR_B, 1); if (s.op == HI_FUSED_FRAME) r(MLAA_FRAME, 1); w(EFFECTS, 1); }
        const auto meet = [](const std::vector<Range>& a, const std::vector<Range>& b) { for (auto& x : a) for (auto& y : b) if (x.hits(y.a, y.e - y.a)) return true; return false; };
        u32 n = 0; for (size_t i = 0; i < uses.size(); i++) if (round[i] >= n && (meet(uses[i].w, u.w) || meet(uses[i].w, u.r) || meet(uses[i].r, u.w))) n = round[i] + 1;
        uses.push_back(std::move(u)); round.push_back(n); }
    return round;
}
// The memory the plan's pictures lie in: [lo, hi)
inline void window(const Plan& p, u32& lo, u32& hi) {
    lo = ~0u; hi = 0; auto use = [&](u32 a, u32 s) { if (a) { if (a < lo) lo = a; if (a + s > hi) hi = a + s; } };
    for (auto& n : p.nodes) { use(n.dst, n.ds * n.h); for (int k = 0; k < 2; k++) use(n.in[k], n.is[k] * n.ih[k]); use(n.pic, n.pic_size); }
}

#ifdef VK_VERSION_1_0
// Bindings of the one descriptor set the shaders use (8: the picture that is shown, a storage image, 9: the scene as a sampled picture; the tests leave both empty): 0 scene, 1 MLAA's lists, 2 its work and result, 3 and 4 the port's (the picture of the effects and the finished frame at the
// internal resolution), 5 runs, 6 corners (glsl/mlaa_kz3.comp), 7 the mirror. The pipeline layout's push constants are sizeof(Push) bytes.
struct Gpu { VkPipelineLayout layout; VkDescriptorSet set; const VkPipeline* pipes; VkPipeline mlaa; VkBuffer mirror, scene, result, corner; };
// Sizes in bytes of MLAA's two helpers (glsl/mlaa_kz3.comp): binding 5, the runs' descriptors (8 bytes a pixel) and behind them the flags as bits (16 bytes for 32 positions of a column,
// and of a row); binding 6, the corners, the table of reciprocals and more.
inline VkDeviceSize mlaa_runs_size(u32 w, u32 h) { return (VkDeviceSize)w * h * 8 + 16 * ((VkDeviceSize)w * ((h + 31) / 32) + (VkDeviceSize)h * ((w + 31) / 32)); }
inline VkDeviceSize mlaa_corner_size(u32 w, u32 h) { return (VkDeviceSize)(4 * (w > h ? w : h) + 24) * 4; } // also the heads of the lists, from which the stages' sizes are taken (indirect), and the scene's second column
inline VkDeviceSize mlaa_lists_size(u32 w, u32 h) { return (VkDeviceSize)w * h * 4 + ((VkDeviceSize)(w > h ? w : h) + 1) * 4; } // binding 1: the runs, and the chains
inline void barrier(VkCommandBuffer cb, VkPipelineStageFlags a, VkAccessFlags x, VkPipelineStageFlags c, VkAccessFlags y) { VkMemoryBarrier m{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; m.srcAccessMask = x; m.dstAccessMask = y; vkCmdPipelineBarrier(cb, a, c, 0, 1, &m, 0, nullptr, 0, nullptr); }
inline void record_mlaa(VkCommandBuffer cb, const Gpu& g, u32 w, u32 h, u32 st) { // a stage; the caller's barriers stand before and after
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.mlaa); const u32 q[5] = { w, h, st, 32, 1 }; vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof q, q); const u32 columns = (w * ((h + 31) / 32) + 63) / 64, rows = (h * ((w + 31) / 32) + 63) / 64; // a thread for 32 positions of a line
    if (st == 0) vkCmdDispatch(cb, (w + 31) / 32, (h + 31) / 32, 1); else if (st == 5) vkCmdDispatch(cb, (w + h + 63) / 64, 1, 1); else if (st > 5) vkCmdDispatch(cb, st & 1 ? rows : columns, 1, 1);
    else vkCmdDispatchIndirect(cb, g.corner, (2ull * (w > h ? w : h) + 3 + 4 * (st - 1) + 1) * 4); // a thread for each entry of list st - 1: columns' runs, chains, rows' runs, chains
}
inline void mlaa_barrier(VkCommandBuffer cb) { barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT); }
inline void record_mlaa_all(VkCommandBuffer cb, const Gpu& g, u32 w, u32 h) { record_mlaa(cb, g, w, h, 0); for (u32 st : MLAA_ORDER) { mlaa_barrier(cb); record_mlaa(cb, g, w, h, st); } } // scene (binding 0) -> result (binding 2)
// The steps from..to as commands. Before: whatever wrote the mirror is finished for compute and transfer. After: a barrier towards compute and transfer has been set.
inline void record(VkCommandBuffer cb, const std::vector<Step>& steps, size_t from, size_t to, const Gpu& g) {
    const VkPipelineStageFlags CT = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT; const VkAccessFlags ALL = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &g.set, 0, nullptr); u32 bound = ~0u;
    for (size_t i = from; i < to && i < steps.size(); i++) {
        const Step& s = steps[i];
        if (s.op == MLAA_STEP) { // the frame goes through MLAA's own buffers
            barrier(cb, CT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, CT, ALL); const VkDeviceSize size = (VkDeviceSize)s.c.w * s.c.h * 4; VkBufferCopy a{ (VkDeviceSize)s.c.dst * 4, 0, size }; vkCmdCopyBuffer(cb, g.mirror, g.scene, 1, &a);
            barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT); record_mlaa_all(cb, g, (u32)s.c.w, (u32)s.c.h);
            barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferCopy b{ 0, (VkDeviceSize)s.c.dst * 4, size }; vkCmdCopyBuffer(cb, g.result, g.mirror, 1, &b);
            barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, CT, ALL); bound = ~0u; continue; }
        if (s.wait) barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        if (bound != s.op) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipes[bound = s.op]); vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof s.c, &s.c); vkCmdDispatch(cb, (u32)(s.c.w + 7) / 8, (u32)(s.c.h + 7) / 8, 1);
    }
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, CT, ALL);
}
// The steps in rounds. Before and after: as record().
inline void record_rounds(VkCommandBuffer cb, const std::vector<Step>& steps, const std::vector<u32>& round, const Gpu& g, u32 w, u32 h) {
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &g.set, 0, nullptr); u32 last = 0; for (u32 r : round) last = r > last ? r : last; u32 bound = ~0u;
    for (u32 n = 0; n <= last; n++) { if (n) mlaa_barrier(cb);
        for (size_t i = 0; i < steps.size(); i++) { if (round[i] != n) continue; const Step& s = steps[i]; if (s.op > MLAA_STAGE) { record_mlaa(cb, g, w, h, s.op - MLAA_STAGE); bound = ~0u; continue; }
            if (bound != s.op) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipes[bound = s.op]); vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof s.c, &s.c); vkCmdDispatch(cb, (u32)(s.c.w + 7) / 8, (u32)(s.c.h + 7) / 8, 1); } }
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
}
#endif
}
