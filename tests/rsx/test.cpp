#ifndef _WIN32
#include <unistd.h>
#endif
// Renderer tests: small scenes sent as RSX command streams, with the resulting guest memory compared to values worked out by hand.
//   rsx_tests [scenes | programs PACK [LIMIT] | bench | die NAME] [--no-validate]
#include "rig.h"
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <random>
#include <thread>
u32 checks, failures; std::string scene;

static const u32 FP = L + 0x3000000, T = L + 0x4000000, VB = L + 0x5000000; // programs, textures, vertices
static FProgram constant_color(float r, float g, float b, float a) { FProgram p; p.op({ .op = 1, .a = fk(), .k = { r, g, b, a } }); p.end(); return p; }
static FProgram pass_color() { FProgram p; p.op({ .op = 1, .a = fin(), .input = 1 }); p.end(); return p; }       // R0 = COL0
static FProgram sample0() { FProgram p; p.op({ .op = 0x17, .a = fin(), .input = 4 }); p.end(); return p; }         // R0 = tex0(TEX0)
static u32 next_fp = FP; static void load(FProgram p, u32 control = 0x440) { p.put(next_fp); use_fp(next_fp, control); next_fp += ((u32)p.code.size() + 255) & ~255u; }
static const u32 A = L + 0x1000000;

static void clears() {
    Rt r; use_rt(r); clear_all(0x11223344); check(px(A, 256, 0, 0) == 0x11223344 && px(A, 256, 63, 63) == 0x11223344, "full clear gave %08X", px(A, 256, 0, 0));
    M(SCISSOR_H, 8 << 16 | 4); M(SCISSOR_V, 2 << 16 | 10); M(CLEAR_COLOR, 0xFFFFFFFF); M(CLEAR_BUFFERS, 0xF0);
    check(px(A, 256, 4, 10) == 0xFFFFFFFF && px(A, 256, 11, 11) == 0xFFFFFFFF && px(A, 256, 3, 10) == 0x11223344 && px(A, 256, 12, 10) == 0x11223344 && px(A, 256, 4, 9) == 0x11223344 && px(A, 256, 4, 12) == 0x11223344, "scissored clear");
    M(CLEAR_COLOR, 0xAABBCCDD); M(CLEAR_BUFFERS, 0x20); check(px(A, 256, 4, 10) == 0xFFFFCCFF, "green only: %08X", px(A, 256, 4, 10)); M(CLEAR_BUFFERS, 0x80); check(px(A, 256, 4, 10) == 0xAAFFCCFF, "alpha only: %08X", px(A, 256, 4, 10));
    // the rest of the scissored row is untouched, and what the guest writes between clears is kept
    u32 at = A + 20 * 256; guest_write(at, 4); st32(g_mem + at, 0x01020304); M(CLEAR_BUFFERS, 0x10); check(px(A, 256, 0, 20) == 0x01020304 && px(A, 256, 4, 10) == 0xAABBCCFF, "guest write lost: %08X %08X", px(A, 256, 0, 20), px(A, 256, 4, 10));
}

static void depth_bytes() { // depth and stencil as they appear in guest memory
    Rt r; use_rt(r); for (u32 d : { 0u, 1u, 0x123456u, 0x7FFFFFu, 0x800000u, 0xABCDEFu, 0xFFFFFEu, 0xFFFFFFu }) { M(CLEAR_DEPTH, d << 8 | 0x5A); M(CLEAR_BUFFERS, 3); u32 v = px(r.zeta, 256, 5, 5); check(v == (d << 8 | 0x5A), "depth %06X came back as %08X", d, v); }
    for (u32 aa : { 0u, 3u }) { Rt z; z.zfmt = 1; z.aa = aa; z.zeta = L + 0x2200000 + aa * 0x10000; use_rt(z); for (u32 d : { 0u, 1u, 0x1234u, 0x8000u, 0xFFFFu }) { M(CLEAR_DEPTH, d); M(CLEAR_BUFFERS, 1); u32 v = px(z.zeta, aa ? 256 : 128, 5, 5); check(v == (d << 16 | d), "16-bit depth %04X came back as %08X", d, v); } } use_rt(r);
    // the other direction: the guest writes depth, the GPU tests against it
    guest_write(r.zeta, 256 * 64); for (u32 i = 0; i < 64 * 64; i++) st32(g_mem + r.zeta + i * 4, (i % 64 < 32 ? 0x400000 : 0xC00000) << 8 | (i & 255)); M(CLEAR_COLOR, 0); M(CLEAR_BUFFERS, 0xF0); load(constant_color(1, 1, 1, 1)); use_pass_vp({ { 0, 0 } }); M(DEPTH_TEST, 1); M(DEPTH_FUNC, 0x201); M(DEPTH_WRITE, 1); rect(64, 64, 0, 0, 64, 64, .5f);
    check(px(A, 256, 10, 10) == 0 && px(A, 256, 40, 10) == 0xFFFFFFFF, "depth test against guest data: %08X %08X", px(A, 256, 10, 10), px(A, 256, 40, 10));
    u32 near_ = px(r.zeta, 256, 10, 10), far_ = px(r.zeta, 256, 40, 3); check(near_ == (0x400000u << 8 | ((10 * 64 + 10) & 255)), "untouched depth changed: %08X", near_); check(std::abs((int)(far_ >> 8) - 0x7FFFFF) <= 1 && (far_ & 255) == ((3 * 64 + 40) & 255), "written depth: %08X", far_);
}

static void interpolation() { // one varying through a perspective quad, and the register formats
    Rt r; r.fmt = 12; use_rt(r); clear_all(); FProgram p; p.op({ .op = 1, .a = fin(), .input = 4 }); p.end(); load(p); use_pass_vp({ { 0, 0 }, { 7, 8 } });
    auto v = [&](float x, float y, float w, float s, float t) { attr(8, s, t, 3, 4); attr(0, x * w, y * w, 0, w); }; M(BEGIN_END, 8); v(-1, 1, 1, 0, 0); v(1, 1, 3, 1, 0); v(1, -1, 3, 1, 1); v(-1, -1, 1, 0, 1); M(BEGIN_END, 0); // w goes from 1 at the left to 3 at the right
    for (u32 x : { 0u, 20u, 63u }) { float a = (x + .5f) / 64, s = (a / 3) / ((1 - a) + a / 3); float g = pf(A, 1024, x, 30, 0); check(std::fabs(g - s) < 1e-5f, "perspective at %u: %g, expected %g", x, g, s); check(std::fabs(pf(A, 1024, x, 30, 2) - 3) < 1e-6f && std::fabs(pf(A, 1024, x, 30, 3) - 4) < 1e-6f, "constant varying %.9g %.9g", pf(A, 1024, x, 30, 2), pf(A, 1024, x, 30, 3)); }
    FProgram w; w.op({ .op = 1, .a = fin(), .input = 0 }); w.end(); load(w); rect(64, 64, 0, 0, 64, 64, .25f, 2); check(pf(A, 1024, 7, 9, 0) == 7.5f && pf(A, 1024, 7, 9, 1) == 9.5f && std::fabs(pf(A, 1024, 7, 9, 2) - .25f) < 1e-6f && pf(A, 1024, 7, 9, 3) == .5f, "window position %g %g %g %g", pf(A, 1024, 7, 9, 0), pf(A, 1024, 7, 9, 1), pf(A, 1024, 7, 9, 2), pf(A, 1024, 7, 9, 3));
    M(SHADER_WINDOW, 0x1000 | 64); rect(64, 64, 0, 0, 64, 64); check(pf(A, 1024, 7, 9, 1) == 54.5f, "window position from the bottom: %g", pf(A, 1024, 7, 9, 1));
}

static void bad_addresses() { // a vertex array, an index buffer and a texture in memory that is not mapped: the draw is left out and the next one is as if nothing had happened. An array may start outside as long as its used vertices exist
    Rt r; use_rt(r); clear_all(0xFF102030); load(constant_color(0, 1, 0, 1)); use_pass_vp({ { 0, 0 } }); const u32 pg = IO + 0x180000; guest_write(pg, 64); for (u32 i = 0; i < 4; i++) { put_f32(pg + i * 12, i == 1 || i == 2 ? 1.f : -1.f); put_f32(pg + i * 12 + 4, i < 2 ? 1.f : -1.f); put_f32(pg + i * 12 + 8, 0); }
    auto quad = [&](u32 buffer, u32 first) { M(VTXBUF, buffer); M(VTXFMT, 2 | 3 << 4 | 12 << 8); M(BEGIN_END, 8); M(VERTEX_BATCH, 3 << 24 | first); M(BEGIN_END, 0); }; const u32 good = (pg - IO) | 0x80000000;
    quad(0xFFF19980, 0); check(px(A, 256, 9, 9) == 0xFF102030, "an array that is not mapped drew %08X", px(A, 256, 9, 9)); // the address of a crash in the game
    M(INDEX_OFFSET, 0x7FF00000); M(INDEX_FORMAT, 0x11); M(VTXBUF, good); M(BEGIN_END, 8); M(INDEX_BATCH, 3 << 24); M(BEGIN_END, 0); check(px(A, 256, 9, 9) == 0xFF102030, "indices that are not mapped drew %08X", px(A, 256, 9, 9));
    quad(good, 0); check(px(A, 256, 9, 9) == 0xFF00FF00, "the draw after it gave %08X", px(A, 256, 9, 9));
    clear_all(0xFF102030); quad(((pg - IO) - 200000 * 12) | 0x80000000, 200000); check(px(A, 256, 9, 9) == 0xFF00FF00, "an array that starts below address 0 gave %08X", px(A, 256, 9, 9));
}
static void vertex_formats() {
    Rt r; r.fmt = 12; r.w = 8; r.h = 8; use_rt(r); FProgram p; p.op({ .op = 1, .a = fin(), .input = 4 }); p.end(); load(p); use_pass_vp({ { 0, 0 }, { 7, 8 } }); u32 at = VB;
    struct Case { const char* name; u32 type, size; std::vector<u8> bytes; float want[4]; u32 misalign = 0; } cases[] = {
        { "float4", 2, 4, { 0x3F, 0x80, 0, 0, 0xC0, 0, 0, 0, 0x3E, 0x80, 0, 0, 0x41, 0x20, 0, 0 }, { 1, -2, .25f, 10 } }, { "float1", 2, 1, { 0x40, 0x40, 0, 0 }, { 3, 0, 0, 1 } }, { "half4", 3, 4, { 0x3C, 0, 0xC0, 0, 0x34, 0, 0x49, 0 }, { 1, -2, .25f, 10 } }, { "half3", 3, 3, { 0x3C, 0, 0xC0, 0, 0x34, 0 }, { 1, -2, .25f, 1 } },
        { "short4 normalised", 1, 4, { 0x7F, 0xFF, 0x80, 1, 0, 0, 0x40, 0 }, { 1, -1, 0, 16384 / 32767.f } }, { "short2", 5, 2, { 0x01, 0x00, 0xFF, 0xFE }, { 256, -2, 0, 1 } }, { "byte4 normalised", 4, 4, { 255, 0, 51, 102 }, { 1, 0, .2f, .4f } }, { "byte3", 7, 3, { 7, 200, 1 }, { 7, 200, 1, 1 } },
        { "11 11 10", 6, 1, { (511u << 22 | 1025u << 11 | 1023u) >> 24, (u8)((511u << 22 | 1025u << 11 | 1023u) >> 16), (u8)((511u << 22 | 1025u << 11 | 1023u) >> 8), (u8)(511u << 22 | 1025u << 11 | 1023u) }, { 1, -1, 1, 1 } },
        { "float2 at an odd address", 2, 2, { 0x3F, 0x80, 0, 0, 0xC0, 0, 0, 0 }, { 1, -2, 0, 1 }, 1 }, { "half2 at a half word", 3, 2, { 0x3C, 0, 0xC0, 0 }, { 1, -2, 0, 1 }, 2 } };
    for (auto& c : cases) for (u32 where = 0; where < 2; where++) { // video memory and IO memory
        u32 stride = 20 + (c.misalign ? c.misalign : 0), base = (where ? IO + 0x100000 : at) + c.misalign; guest_write(base, 4 * stride + 64); for (u32 i = 0; i < 4; i++) memcpy(g_mem + base + i * stride, c.bytes.data(), c.bytes.size());
        static const float pos[4][3] = { { -1, 1, 0 }, { 1, 1, 0 }, { 1, -1, 0 }, { -1, -1, 0 } }; u32 pb = base + 4096; guest_write(pb, 64); for (u32 i = 0; i < 4; i++) for (u32 k = 0; k < 3; k++) put_f32(pb + i * 12 + k * 4, pos[i][k]);
        u32 off = where ? (base - IO) | 0x80000000 : base - L, poff = where ? (pb - IO) | 0x80000000 : pb - L; M(VTXBUF, poff); M(VTXFMT, 2 | 3 << 4 | 12 << 8); M(VTXBUF + 32, off); M(VTXFMT + 32, c.type | c.size << 4 | stride << 8); clear_all(); M(BEGIN_END, 8); M(VERTEX_BATCH, 3 << 24); M(BEGIN_END, 0);
        for (u32 k = 0; k < 4; k++) { float g = pf(A, 128, 3, 3, k); check(std::fabs(g - c.want[k]) < 1e-6f * std::max(1.f, std::fabs(c.want[k])), "%s (%s memory) component %u: %g, expected %g", c.name, where ? "main" : "video", k, g, c.want[k]); } at += 8192;
    }
    // a disabled array supplies its constant; divisors and base offsets
    M(VTXFMT + 32, 2); attr(8, 5, 6, 7, 8); clear_all(); M(BEGIN_END, 8); M(VERTEX_BATCH, 3 << 24); M(BEGIN_END, 0); check(pf(A, 128, 3, 3, 0) == 5 && pf(A, 128, 3, 3, 3) == 8, "constant attribute");
    guest_write(at, 256); for (u32 i = 0; i < 16; i++) put_f32(at + i * 4, 100.f + i); M(VTXBUF + 32, at - L - 16); M(VB_BASE_OFFSET, 16); M(VTXBUF, (at + 128 - L - 16)); static const float pos[4][3] = { { -1, 1, 0 }, { 1, 1, 0 }, { 1, -1, 0 }, { -1, -1, 0 } }; for (u32 i = 0; i < 4; i++) for (u32 k = 0; k < 3; k++) put_f32(at + 128 + i * 12 + k * 4, pos[i][k]);
    M(VTXFMT + 32, 2 | 1 << 4 | 4 << 8 | 4 << 16); M(BEGIN_END, 8); M(VERTEX_BATCH, 3 << 24); M(BEGIN_END, 0); check(pf(A, 128, 3, 3, 0) == 100, "divided attribute: %g", pf(A, 128, 3, 3, 0)); M(FREQ_OPERATION, 1 << 8); M(VTXFMT + 32, 2 | 1 << 4 | 4 << 8 | 1 << 16); // a frequency of one changes nothing
    M(VB_BASE_OFFSET, 0); M(VTXBUF, at + 128 - L); M(VTXBUF + 32, at - L); M(VB_BASE_INDEX, 0);
}

static u32 count_pixels_begin() { M(CLEAR_REPORT, 1); M(COUNT_ENABLE, 1); return 0; }
static u32 count_pixels_end() { M(COUNT_ENABLE, 0); M(GET_REPORT, 1u << 24 | 0x40); backend_sync(); return ld32(g_mem + 0xE0001440 + 8); }
static void primitives() { // coverage is counted with the engine's own pixel reports
    Rt r; use_rt(r); clear_all(); load(constant_color(1, 1, 1, 1)); use_pass_vp({ { 0, 0 } }); u32 at = VB + 0x100000;
    static const float grid[9][2] = { { 0, 0 }, { 16, 0 }, { 32, 0 }, { 0, 16 }, { 16, 16 }, { 32, 16 }, { 0, 32 }, { 16, 32 }, { 32, 32 } }; guest_write(at, 4096); for (u32 i = 0; i < 9; i++) { put_f32(at + i * 12, grid[i][0] / 32 - 1); put_f32(at + i * 12 + 4, 1 - grid[i][1] / 32); put_f32(at + i * 12 + 8, 0); } M(VTXBUF, at - L); M(VTXFMT, 2 | 3 << 4 | 12 << 8);
    struct Case { const char* name; u32 prim; std::vector<u32> ix; u32 pixels; bool restart; } cases[] = { { "triangles", 5, { 0, 1, 4, 0, 4, 3, 8 }, 256 }, { "strip", 6, { 0, 3, 1, 4, 2, 5 }, 512 }, { "fan", 7, { 4, 0, 1, 2, 5, 8, 7, 6, 3, 0 }, 1024 }, { "polygon", 10, { 0, 2, 8, 6 }, 1024 }, { "quads", 8, { 0, 1, 4, 3, 4, 5, 8, 7 }, 512 }, { "quad strip", 9, { 0, 1, 3, 4, 6, 7 }, 512 },
        { "strip with restart", 6, { 0, 3, 1, 4, 0xFFFFFFFF, 4, 7, 5, 8 }, 512, true }, { "triangles with restart", 5, { 0, 1, 4, 0, 1, 0xFFFFFFFF, 0, 4, 3 }, 256, true } };
    for (auto& c : cases) for (u32 wide = 0; wide < 2; wide++) for (u32 base = 0; base < 2; base++) {
        u32 ib = at + 1024; guest_write(ib, 256); u32 n = 0; for (u32 v : c.ix) { if (v != 0xFFFFFFFF) v -= base; else if (!wide) v = 0xFFFF; if (wide) st32(g_mem + ib + n * 4, v); else st16(g_mem + ib + n * 2, (u16)v); n++; } if (base && std::count(c.ix.begin(), c.ix.end(), 0u)) { M(VB_BASE_INDEX, 0); continue; }
        M(VB_BASE_INDEX, base); M(INDEX_OFFSET, ib - L); M(INDEX_FORMAT, wide ? 0 : 0x10); M(RESTART_ENABLE, c.restart); M(RESTART_INDEX, wide ? 0xFFFFFFFF : 0xFFFF); count_pixels_begin(); M(BEGIN_END, c.prim); M(INDEX_BATCH, (n - 1) << 24); M(BEGIN_END, 0); u32 got = count_pixels_end(); check(got == c.pixels, "%s, %u-bit indices, base %u: %u pixels, expected %u", c.name, wide ? 32 : 16, base, got, c.pixels); M(VB_BASE_INDEX, 0);
    }
    M(RESTART_ENABLE, 0); count_pixels_begin(); M(BEGIN_END, 5); M(VERTEX_BATCH, 2 << 24 | 0); M(VERTEX_BATCH, 2 << 24 | 3); M(BEGIN_END, 0); check(count_pixels_end() == 0, "degenerate triangles"); // rows 0 1 2 and 3 4 5 are collinear
    count_pixels_begin(); M(BEGIN_END, 8); for (u32 i : { 0u, 1u, 4u, 3u }) { M(INLINE_ARRAY, ld32(g_mem + at + i * 12)); M(INLINE_ARRAY, ld32(g_mem + at + i * 12 + 4)); M(INLINE_ARRAY, ld32(g_mem + at + i * 12 + 8)); } M(BEGIN_END, 0); check(count_pixels_end() == 256, "inline vertex array");
    count_pixels_begin(); M(BEGIN_END, 8); M(ELEMENT_U16, 1 << 16 | 0); M(ELEMENT_U16, 3 << 16 | 4); M(BEGIN_END, 0); check(count_pixels_end() == 256, "inline indices");
    // culling: the grid quad 0 1 4 3 runs clockwise on screen
    M(CULL_ENABLE, 1); auto quad = [&] { count_pixels_begin(); M(BEGIN_END, 8); M(ELEMENT_U16, 1 << 16 | 0); M(ELEMENT_U16, 3 << 16 | 4); M(BEGIN_END, 0); return count_pixels_end(); }; M(FRONT_FACE, 0x901); M(CULL_FACE, 0x405); check(quad() == 0, "clockwise quad is a back face when counter-clockwise is front"); M(CULL_FACE, 0x404); check(quad() == 256, "and not a front face"); M(FRONT_FACE, 0x900); check(quad() == 0, "clockwise front, front culled"); M(CULL_ENABLE, 0);
    // counts add up over draws and over a pass change, and start again after a reset
    count_pixels_begin(); quad_twice: for (int i = 0; i < 2; i++) { M(BEGIN_END, 8); M(ELEMENT_U16, 1 << 16 | 0); M(ELEMENT_U16, 3 << 16 | 4); M(BEGIN_END, 0); clear_all(); } check(count_pixels_end() == 512, "count over two draws"); if (0) goto quad_twice;
    M(GET_REPORT, 1u << 24 | 0x40); M(CLEAR_REPORT, 1); M(GET_REPORT, 1u << 24 | 0x50); backend_sync(); check(ld32(g_mem + 0xE0001448) == 512 && ld32(g_mem + 0xE0001458) == 0, "report after reset");
    // a report is a snapshot: what is drawn after it, without a reset, must not change it, and a later report goes on from it. The engine tests each lamp like
    // this and draws ordinary things in between; counts that kept growing made glows shine through walls.
    { auto draw = [&] { M(BEGIN_END, 8); M(ELEMENT_U16, 1 << 16 | 0); M(ELEMENT_U16, 3 << 16 | 4); M(BEGIN_END, 0); }; M(CLEAR_REPORT, 1); M(COUNT_ENABLE, 1); M(CULL_ENABLE, 1); M(CULL_FACE, 0x408); draw(); M(GET_REPORT, 1u << 24 | 0x70); M(CULL_ENABLE, 0); draw(); M(GET_REPORT, 1u << 24 | 0x80); draw();
      M(CLEAR_REPORT, 1); M(RENDER_ENABLE, 0x02000070); draw(); M(RENDER_ENABLE, 0x01000000); M(GET_REPORT, 1u << 24 | 0x90); M(CLEAR_REPORT, 1); M(RENDER_ENABLE, 0x02000080); draw(); M(RENDER_ENABLE, 0x01000000); M(GET_REPORT, 1u << 24 | 0xA0); M(COUNT_ENABLE, 0); backend_sync();
      u32 hidden = ld32(g_mem + 0xE0001478), seen = ld32(g_mem + 0xE0001488), after_hidden = ld32(g_mem + 0xE0001498), after_seen = ld32(g_mem + 0xE00014A8);
      check(hidden == 0 && seen == 256, "a report does not change after it was taken: %u, %u", hidden, seen); check(after_hidden == 0 && after_seen == 256, "conditional rendering on such reports: %u, %u", after_hidden, after_seen); }
    M(RENDER_ENABLE, 0x02000050); count_pixels_begin(); check(quad() == 0, "conditional rendering: off"); M(RENDER_ENABLE, 0x02000050); M(RENDER_ENABLE, 0x01000000); check(quad() == 256, "conditional rendering: always");
    // the engine's pattern: count a light's volume, then draw the light only if any pixel passed. The second time nothing passes.
    for (int hit = 1; hit >= 0; hit--) { Rt v; use_rt(v); M(RENDER_ENABLE, 0x01000000); clear_all(0xFF000000); load(constant_color(1, 1, 1, 1)); M(COUNT_ENABLE, 1); M(CLEAR_REPORT, 1); if (!hit) M(SCISSOR_H, 0x10000 | 4000); M(DEPTH_TEST, 1); M(DEPTH_FUNC, hit ? 0x201 : 0x204); M(COLOR_MASK, 0); rect(64, 64, 0, 0, 8, 8); M(COLOR_MASK, 0x01010101); M(SCISSOR_H, 64 << 16); M(DEPTH_TEST, 0);
        M(GET_REPORT, 1u << 24 | 0x60); M(RENDER_ENABLE, 0x02000060); rect(64, 64, 16, 16, 32, 32); M(CLEAR_COLOR, 0xFF0000FF); M(SCISSOR_V, 4 << 16); M(CLEAR_BUFFERS, 0xF0); M(SCISSOR_V, 64 << 16); M(RENDER_ENABLE, 0x01000000); rect(64, 64, 40, 40, 48, 48); u32 a = px(A, 256, 20, 20), b = px(A, 256, 44, 44), c = px(A, 256, 2, 2); check(a == (hit ? 0xFFFFFFFF : 0xFF000000) && b == 0xFFFFFFFF && c == (hit ? 0xFF0000FF : 0xFF000000), "light behind a pixel count, %d: %08X %08X %08X", hit, a, b, c); }
}

static void blending() {
    Rt r; use_rt(r); use_pass_vp({ { 0, 0 }, { 1, 3 } }); load(pass_color()); attr(3, 1, .5f, 0, .25f); u32 dst = 0x80204060; // A .502 R .125 G .251 B .376
    struct Case { const char* name; u32 src, dst, eq, want; } cases[] = { { "alpha", 0x03020302, 0x03030303, 0x80068006, 0 }, { "additive", 0x00010001, 0x00010001, 0x80068006, 0xC0FFC060 }, { "multiply", 0x00000306, 0x00000000, 0x80068006, 0 }, { "constant", 0x80018001, 0x00000000, 0x80068006, 0 }, { "subtract", 0x00010001, 0x00010001, 0x800A800A, 0 }, { "reverse subtract", 0x00010001, 0x00010001, 0x800B800B, 0 }, { "max", 0x00010001, 0x00010001, 0x80088008, 0x80FF8060 }, { "min", 0x00010001, 0x00010001, 0x80078007, 0x40204000 } };
    float s[4] = { .25f, 1, .5f, 0 }, d[4] = { 0x80 / 255.f, 0x20 / 255.f, 0x40 / 255.f, 0x60 / 255.f }, k[4] = { 1, .2f, .4f, .6f }; M(BLEND_COLOR, 0xFF336699); // order A, R, G, B
    for (auto& c : cases) {
        M(BLEND_ENABLE, 0); clear_all(dst); M(BLEND_ENABLE, 1); M(BLEND_SRC, c.src); M(BLEND_DST, c.dst); M(BLEND_EQUATION, c.eq); rect(64, 64, 0, 0, 64, 64); u32 want = 0;
        for (int i = 0; i < 4; i++) { auto fac = [&](u32 f) { switch (f) { case 0: return 0.f; case 1: return 1.f; case 0x302: return s[0]; case 0x303: return 1 - s[0]; case 0x306: return i ? d[i] : d[0]; case 0x8001: return i ? k[i] : k[0]; default: return NAN; } }; float a = s[i] * fac(i ? c.src & 0xFFFF : c.src >> 16), b = d[i] * fac(i ? c.dst & 0xFFFF : c.dst >> 16), v = c.eq == 0x80068006 ? a + b : c.eq == 0x800A800A ? a - b : c.eq == 0x800B800B ? b - a : c.eq == 0x80088008 ? std::max(s[i], d[i]) : std::min(s[i], d[i]); want |= (u32)std::lround(std::clamp(v, 0.f, 1.f) * 255) << (24 - 8 * i); }
        check(near8(px(A, 256, 9, 9), want, 1), "%s: %08X, expected %08X", c.name, px(A, 256, 9, 9), want); if (c.want) check(near8(c.want, want, 1), "%s: the two expectations differ: %08X %08X", c.name, c.want, want);
    }
    M(BLEND_ENABLE, 0); clear_all(0); M(COLOR_MASK, 0x00010000); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 9, 9) == 0x00FF0000, "red mask: %08X", px(A, 256, 9, 9)); M(COLOR_MASK, 0x01010101);
    M(ALPHA_TEST, 1); M(ALPHA_FUNC, 0x206); M(ALPHA_REF, 0x41); clear_all(0x12345678); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 9, 9) == 0x12345678, "alpha test passed .25 against 65/255"); M(ALPHA_REF, 0x3F); rect(64, 64, 0, 0, 64, 64); check(near8(px(A, 256, 9, 9), 0x40FF8000, 1), "alpha test failed .25 against 63/255: %08X", px(A, 256, 9, 9)); M(ALPHA_TEST, 0);
    M(SHADER_PACKER, 1); attr(3, .5f, .001f, 0, .25f); M(BLEND_ENABLE, 1); M(BLEND_SRC, 0x00010001); M(BLEND_DST, 0); rect(64, 64, 0, 0, 64, 64); check(near8(px(A, 256, 9, 9), 0x40BC0300, 1), "sRGB output with blending: %08X", px(A, 256, 9, 9)); M(BLEND_ENABLE, 0);
    // The intro movie is drawn like this, and the PS3 recording shows its values unchanged; the menus blend, and there they are encoded.
    rect(64, 64, 0, 0, 64, 64); check(near8(px(A, 256, 9, 9), 0x407F0000, 1), "32-bit output without blending is stored as it is: %08X", px(A, 256, 9, 9)); M(SHADER_PACKER, 0); // .5 -> 188, .001 -> 3.3
    for (u32 i = 0; i < 32; i++) M(0x1480 + i * 4, i == 3 ? 0x80000001 : 0); M(0x147C, 1); clear_all(0); attr(3, 1, 1, 1, 1); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 0, 3) && px(A, 256, 31, 3) && px(A, 256, 32, 35) && !px(A, 256, 1, 3) && !px(A, 256, 0, 4), "stipple");
    { auto row = [](u32 i) { return (i * 0x9E3779B9u) ^ (i % 5 == 0 ? 0xFFFFFFFFu : i % 5 == 1 ? 0 : 0x7F800001u); }; for (u32 i = 0; i < 32; i++) M(0x1480 + i * 4, row(i)); clear_all(0); rect(64, 64, 0, 0, 64, 64); u32 wrong = 0; for (u32 y = 0; y < 64; y++) for (u32 x = 0; x < 64; x++) wrong += (px(A, 256, x, y) != 0) != (row(y & 31) >> (31 - (x & 31)) & 1); check(!wrong, "stipple, an irregular pattern: %u of 4096 pixels", wrong); } M(0x147C, 0);
    M(LOGIC_OP_ENABLE, 1); M(LOGIC_OP, 0x1506); clear_all(0x0F0F0F0F); attr(3, 1, 1, 0, 1); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 9, 9) == 0xF0F0F00F, "xor: %08X", px(A, 256, 9, 9)); M(LOGIC_OP_ENABLE, 0);
}

static void stencil() {
    Rt r; use_rt(r); clear_all(0, 0xFFFFFF00 | 5); load(constant_color(1, 0, 0, 1)); use_pass_vp({ { 0, 0 } }); M(STENCIL_TEST, 1); M(STENCIL_FUNC, 0x207); M(STENCIL_REF, 0x21); M(STENCIL_FAIL, 0x1E00); M(STENCIL_ZFAIL, 0x1E00); M(STENCIL_ZPASS, 0x1E01); M(STENCIL_MASK, 0x0F); rect(64, 64, 0, 0, 32, 64);
    check((px(r.zeta, 256, 3, 3) & 255) == 1 && (px(r.zeta, 256, 40, 3) & 255) == 5, "masked replace: %08X %08X", px(r.zeta, 256, 3, 3), px(r.zeta, 256, 40, 3)); M(CLEAR_BUFFERS, 0xF0); M(STENCIL_FUNC, 0x202); M(STENCIL_REF, 1); M(STENCIL_ZPASS, 0x1E02); rect(64, 64, 0, 0, 64, 64);
    check(px(A, 256, 3, 3) == 0xFFFF0000 && px(A, 256, 40, 3) == 0, "stencil equal"); check((px(r.zeta, 256, 3, 3) & 255) == 2 && (px(r.zeta, 256, 40, 3) & 255) == 5, "increment"); M(DEPTH_TEST, 1); M(DEPTH_FUNC, 0x200); M(STENCIL_FUNC, 0x207); M(STENCIL_ZFAIL, 0x150A); M(STENCIL_MASK, 0xFF); rect(64, 64, 0, 0, 64, 64); check((px(r.zeta, 256, 3, 3) & 255) == 0xFD, "invert on depth fail: %08X", px(r.zeta, 256, 3, 3));
}

static std::vector<float> sampled(u32 n, float u, float v, float w = 0) { // draws one texel lookup into a float target
    Rt r; r.fmt = 12; r.w = r.h = 4; r.ea[0] = L + 0x2800000; use_rt(r); (void)n; attr(8, u, v, w, 1); rect(4, 4, 0, 0, 4, 4); std::vector<float> o(4); for (u32 c = 0; c < 4; c++) o[c] = pf(r.ea[0], 64, 1, 1, c); return o;
}
static void same(const char* what, const std::vector<float>& g, std::initializer_list<float> w, float tol = 1e-4f) { auto i = w.begin(); bool ok = true; for (int c = 0; c < 4; c++) ok &= std::fabs(g[c] - i[c]) <= tol; check(ok, "%s: %g %g %g %g, expected %g %g %g %g", what, g[0], g[1], g[2], g[3], i[0], i[1], i[2], i[3]); }
static void textures() {
    use_pass_vp({ { 0, 0 }, { 7, 8 } }); load(sample0()); u32 at = T;
    struct Case { const char* name; u32 fmt; std::vector<u8> texel; float want[4]; } cases[] = { { "A8R8G8B8", 0xA5, { 0x33, 0xFF, 0x66, 0 }, { 1, .4f, 0, .2f } }, { "R5G6B5", 0xA4, { 0xF8, 0x1F }, { 1, 0, 1, 1 } }, { "A1R5G5B5", 0xA2, { 0x83, 0xE0 }, { 0, 1, 0, 1 } }, { "A4R4G4B4", 0xA3, { 0x3F, 0x60 }, { 1, .4f, 0, .2f } }, { "R5G5B5A1", 0xB7, { 0xF8, 0x3F }, { 1, 0, 1, 1 } }, { "B8", 0xA1, { 0x33 }, { .2f, .2f, .2f, .2f } }, { "G8B8", 0xAB, { 0x33, 0xFF }, { 1, .2f, 1, .2f } },
        { "X16Y16 float", 0xBF, { 0x3C, 0, 0x40, 0 }, { 2, 1, 2, 1 } }, { "four halves", 0xBA, { 0x3C, 0, 0x40, 0, 0xC0, 0, 0x38, 0 }, { 1, 2, -2, .5f } }, { "four floats", 0xBB, { 0x3F, 0x80, 0, 0, 0x40, 0, 0, 0, 0xC0, 0, 0, 0, 0x3F, 0, 0, 0 }, { 1, 2, -2, .5f } }, { "one float", 0xBC, { 0x40, 0x40, 0, 0 }, { 3, 3, 3, 3 } }, { "D8R8G8B8", 0xBE, { 0, 0xFF, 0, 0x33 }, { 1, 0, .2f, 1 } }, { "X16", 0xB4, { 0xFF, 0xFF }, { 1, 1, 1, 1 } } };
    for (auto& c : cases) { // the texel at (2, 1) of a 5x3 image
        u32 b = (u32)c.texel.size(), pitch = 64 * ((5 * b + 63) / 64); guest_write(at, pitch * 3); memset(g_mem + at, 0, pitch * 3); memcpy(g_mem + at + pitch + 2 * b, c.texel.data(), b); use_tex(0, { .ea = at, .fmt = c.fmt, .w = 5, .h = 3, .pitch = pitch }); same(c.name, sampled(0, 2.5f / 5, 1.5f / 3), { c.want[0], c.want[1], c.want[2], c.want[3] }); at += 4096; }
    { // swizzled 8x4: texel number = interleaved bits x0 y0 x1 y1 x2
        guest_write(at, 128); for (u32 i = 0; i < 32; i++) st32(g_mem + at + i * 4, 0xFF000000 | i * 8); use_tex(0, { .ea = at, .fmt = 0x85, .w = 8, .h = 4 }); for (auto [x, y] : { std::pair{ 0u, 0u }, { 5u, 2u }, { 7u, 3u }, { 4u, 1u } }) { u32 i = (x & 1) | (y & 1) << 1 | (x >> 1 & 1) << 2 | (y >> 1 & 1) << 3 | (x >> 2) << 4; same("swizzled 8x4", sampled(0, (x + .5f) / 8, (y + .5f) / 4), { 0, 0, i * 8 / 255.f, 1 }); } at += 4096; }
    { // DXT1 block: red and blue ends, index 2 = two thirds red
        u8 blk[16] = { 0x00, 0xF8, 0x1F, 0x00, 0x55, 0xAA, 0x00, 0xFF }; guest_write(at, 32); memcpy(g_mem + at, blk, 8); use_tex(0, { .ea = at, .fmt = 0x86, .w = 4, .h = 4 }); same("DXT1 index 1", sampled(0, .1f, .1f), { 0, 0, 1, 1 }); same("DXT1 index 2", sampled(0, .1f, .4f), { 2 / 3.f, 0, 1 / 3.f, 1 }, .01f); same("DXT1 index 0", sampled(0, .1f, .6f), { 1, 0, 0, 1 });
        u8 a[16] = { 0x80, 0, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0 }; guest_write(at + 64, 16); memcpy(g_mem + at + 64, a, 16); use_tex(0, { .ea = at + 64, .fmt = 0x88, .w = 4, .h = 4 }); same("DXT5", sampled(0, .1f, .1f), { 1, 0, 0, 128 / 255.f }); use_tex(0, { .ea = at + 64, .fmt = 0xA8, .w = 4, .h = 4, .pitch = 64 }); same("DXT5 with a pitch", sampled(0, .1f, .1f), { 1, 0, 0, 128 / 255.f }); at += 4096; }
    { // mip levels of a swizzled 4x4: 16 + 4 + 1 texels in a row; min LOD picks one
        guest_write(at, 84); for (u32 i = 0; i < 21; i++) st32(g_mem + at + i * 4, i < 16 ? 0xFFFF0000 : i < 20 ? 0xFF00FF00 : 0xFF0000FF); for (u32 l = 0; l < 3; l++) { use_tex(0, { .ea = at, .fmt = 0x85, .w = 4, .h = 4, .levels = 3, .filter = 0x01032000, .control = 0x80000000 | l << 27 | l << 15 }); same("mip level", sampled(0, .3f, .3f), { l == 0 ? 1.f : 0, l == 1 ? 1.f : 0, l == 2 ? 1.f : 0, 1 }); } at += 4096; }
    { // cube map, 2x2 DXT-free faces with two levels: a face is 16 + 4 bytes, rounded up to 128
        guest_write(at, 768); for (u32 f = 0; f < 6; f++) for (u32 i = 0; i < 4; i++) st32(g_mem + at + f * 128 + i * 4, 0xFF000000 | (f + 1) * 40); use_tex(0, { .ea = at, .fmt = 0x85, .w = 2, .h = 2, .levels = 1, .cube = 1 }); use_tex(0, { .ea = at, .fmt = 0x85, .w = 2, .h = 2, .levels = 2, .filter = 0x01032000, .cube = 1, .control = 0x80000000 }); static const float dir[6][3] = { { 1, .1f, .1f }, { -1, .1f, .1f }, { .1f, 1, .1f }, { .1f, -1, .1f }, { .1f, .1f, 1 }, { .1f, .1f, -1 } }; for (u32 f = 0; f < 6; f++) same("cube face", sampled(0, dir[f][0], dir[f][1], dir[f][2]), { 0, 0, (f + 1) * 40 / 255.f, 1 }); at += 4096; }
    { // volume 2x2x2, swizzled
        guest_write(at, 32); for (u32 i = 0; i < 8; i++) st32(g_mem + at + i * 4, 0xFF000000 | i * 30); use_tex(0, { .ea = at, .fmt = 0x85, .w = 2, .h = 2, .depth = 2, .dim = 3 }); same("volume", sampled(0, .75f, .25f, .75f), { 0, 0, 5 * 30 / 255.f, 1 }); at += 4096; }
    { // remap, wrap, filter, gamma, texel coordinates
        guest_write(at, 256); st32(g_mem + at, 0x10204080); st32(g_mem + at + 4, 0xFFFFFFFF); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .remap = 0xAA6C }); same("red and blue exchanged", sampled(0, .25f, .5f), { 128 / 255.f, 64 / 255.f, 32 / 255.f, 16 / 255.f });
        use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .remap = 0xA4E4 }); same("remap: alpha zero, red one", sampled(0, .25f, .5f), { 1, 64 / 255.f, 128 / 255.f, 0 });
        use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00010101 }); same("repeat", sampled(0, 1.25f, .5f), { 32 / 255.f, 64 / 255.f, 128 / 255.f, 16 / 255.f }); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00030302 }); same("mirror", sampled(0, 1.75f, .5f), { 32 / 255.f, 64 / 255.f, 128 / 255.f, 16 / 255.f }); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00040404 }); same("border", sampled(0, 1.75f, .5f), { 0, 0, 0, 0 });
        use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .filter = 0x02022000 }); same("linear", sampled(0, .5f, .5f), { (32 + 255) / 510.f, (64 + 255) / 510.f, (128 + 255) / 510.f, (16 + 255) / 510.f }, .003f); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00730303 }); same("gamma", sampled(0, .25f, .5f), { .014444f, .051269f, .215861f, 16 / 255.f }, .0005f); use_tex(0, { .ea = at, .fmt = 0xE5, .w = 2, .h = 1, .pitch = 64 }); same("texel coordinates", sampled(0, .5f, .5f), { 32 / 255.f, 64 / 255.f, 128 / 255.f, 16 / 255.f }); same("texel coordinates", sampled(0, 1.5f, .5f), { 1, 1, 1, 1 });
        st32(g_mem + at, 0x80402010); backend_tick(RSX_NEW_COMMANDS); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .remap = 0xAA93, .wrap = 0x00730303 }); same("gamma after the remap: R, G, B, A bytes", sampled(0, .25f, .5f), { .215861f, .051269f, .014444f, 16 / 255.f }, .0005f); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .remap = 0xAA93 }); same("the same without gamma", sampled(0, .25f, .5f), { 128 / 255.f, 64 / 255.f, 32 / 255.f, 16 / 255.f });
        st32(g_mem + at, 0x10204080); backend_tick(RSX_NEW_COMMANDS); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00031303 }); same("unsigned remap biased: 2v - 1", sampled(0, .25f, .5f), { 64 / 255.f - 1, 128 / 255.f - 1, 256 / 255.f - 1, 32 / 255.f - 1 }, .001f);
        use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64, .remap = 0xA4E4, .wrap = 0x00031303 }); same("biased: alpha zero and red one stay", sampled(0, .25f, .5f), { 1, 128 / 255.f - 1, 256 / 255.f - 1, 0 }, .001f);
        g_mem[at] = 0x80; g_mem[at + 1] = 0x40; g_mem[at + 2] = 0x7F; g_mem[at + 3] = 0xC0; backend_tick(RSX_NEW_COMMANDS); // G8B8: G high byte, B low byte
        use_tex(0, { .ea = at, .fmt = 0xAB, .w = 2, .h = 1, .pitch = 64, .filter = 0xF1012000 }); same("signed G8B8 (A, R, G, B read G, B, G, B)", sampled(0, .25f, .5f), { 64 / 127.f, -1, 64 / 127.f, -1 }, .001f); same("signed G8B8, second texel", sampled(0, .75f, .5f), { -64 / 127.f, 1, -64 / 127.f, 1 }, .001f);
        use_tex(0, { .ea = at, .fmt = 0xAB, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00011101, .filter = 0xF2022000 }); same("signed G8B8 linear, biased remap ignored (-128 is filtered before it is clamped to -1)", sampled(0, .5f, .5f), { 0, 0, 0, 0 }, .005f);
        use_tex(0, { .ea = at, .fmt = 0xAB, .w = 2, .h = 1, .pitch = 64 }); same("the same bytes unsigned", sampled(0, .25f, .5f), { 64 / 255.f, 128 / 255.f, 64 / 255.f, 128 / 255.f });
        st32(g_mem + at, 0xFF00FF00); backend_tick(RSX_NEW_COMMANDS); use_tex(0, { .ea = at, .fmt = 0xA5, .w = 2, .h = 1, .pitch = 64 }); same("texture rewritten by the guest", sampled(0, .25f, .5f), { 0, 1, 0, 1 }); at += 4096; }
    { // gamma on formats without an sRGB view, and on remaps that bring a decoded channel to alpha: uploaded in remapped order (TexDesc::ordered)
        guest_write(at, 256); g_mem[at] = 0x40; g_mem[at + 1] = 0x80;
        use_tex(0, { .ea = at, .fmt = 0xA1, .w = 2, .h = 1, .pitch = 64, .remap = 0xAAFF, .wrap = 0x00730303 }); same("B8 gamma, its byte in all four channels: alpha stays linear", sampled(0, .25f, .5f), { .051269f, .051269f, .051269f, 64 / 255.f }, .0005f);
        use_tex(0, { .ea = at, .fmt = 0xA1, .w = 2, .h = 1, .pitch = 64, .remap = 0xAAFF }); same("B8 the same without gamma", sampled(0, .75f, .5f), { 128 / 255.f, 128 / 255.f, 128 / 255.f, 128 / 255.f });
        use_tex(0, { .ea = at, .fmt = 0xA1, .w = 2, .h = 1, .pitch = 64, .remap = 0xA9FF, .wrap = 0x00730303 }); same("B8 gamma, alpha one", sampled(0, .75f, .5f), { .215861f, .215861f, .215861f, 1 }, .0005f);
        guest_write(at + 64, 4); g_mem[at + 64] = 0x40; g_mem[at + 65] = 0x80; g_mem[at + 66] = 0x20; g_mem[at + 67] = 0x10; // G8B8: G in the first byte
        use_tex(0, { .ea = at + 64, .fmt = 0xAB, .w = 2, .h = 1, .pitch = 64 }); auto plain = sampled(0, .25f, .5f);
        use_tex(0, { .ea = at + 64, .fmt = 0xAB, .w = 2, .h = 1, .pitch = 64, .wrap = 0x00730303 }); auto decoded = sampled(0, .25f, .5f); auto lin = [](float c) { return c <= .04045f ? c / 12.92f : powf((c + .055f) / 1.055f, 2.4f); };
        same("G8B8 gamma: red, green and blue decoded, alpha as stored", decoded, { lin(plain[0]), lin(plain[1]), lin(plain[2]), plain[3] }, .0005f); same("G8B8 channels", plain, { 128 / 255.f, 64 / 255.f, 128 / 255.f, 64 / 255.f });
        guest_write(at + 128, 4); g_mem[at + 128] = 0x10; g_mem[at + 129] = 0x20; g_mem[at + 130] = 0x40; g_mem[at + 131] = 0x80; // swizzled 2x2: x is the lowest bit
        use_tex(0, { .ea = at + 128, .fmt = 0x81, .w = 2, .h = 2, .remap = 0xAAFF, .wrap = 0x00730303 }); same("B8 swizzled with gamma", sampled(0, .75f, .75f), { .215861f, .215861f, .215861f, 128 / 255.f }, .0005f); same("B8 swizzled with gamma", sampled(0, .75f, .25f), { .014444f, .014444f, .014444f, 32 / 255.f }, .0005f);
        at += 4096; }
    { // depth comparison
        guest_write(at, 64); st32(g_mem + at, 0x80000000); static const struct { u32 f; float lo, hi; } fs[] = { { 0, 0, 0 }, { 1, 0, 1 }, { 3, 0, 1 }, { 4, 1, 0 }, { 6, 1, 0 }, { 7, 1, 1 } }; for (auto& f : fs) { use_tex(0, { .ea = at, .fmt = 0xB0, .w = 1, .h = 1, .pitch = 64, .wrap = 0x00030303 | f.f << 28 }); float a = sampled(0, .5f, .5f, .25f)[0], b = sampled(0, .5f, .5f, .75f)[0]; check(a == f.lo && b == f.hi, "depth comparison %u: %g below, %g above", f.f, a, b); } at += 4096; }
}

static void constants() { // the engine overwrites inline constants between draws
    Rt r; use_rt(r); clear_all(); use_pass_vp({ { 0, 0 } }); FProgram p; p.op({ .op = 1, .half = 1, .mask = 7, .a = fk(), .k = { 1, 0, 0, 0 } }); p.op({ .op = 1, .half = 1, .mask = 8, .a = fk(0), .k = { .2f, 0, 0, 0 } }); p.end(); u32 ea = next_fp; load(p, 0x400);
    auto patch = [&](u32 n, float x, float y, float z, float w) { u32 a = ea + p.consts[n] * 16; float v[4] = { x, y, z, w }; for (u32 i = 0; i < 4; i++) { u32 b = std::bit_cast<u32>(v[i]); st32(g_mem + a + i * 4, b << 16 | b >> 16); } };
    rect(64, 64, 0, 0, 16, 64); patch(0, 0, 1, 0, 0); rect(64, 64, 16, 0, 32, 64); patch(0, .2f, .4f, .6f, 0); patch(1, 1, 0, 0, 0); rect(64, 64, 32, 0, 48, 64); check(px(A, 256, 3, 3) == 0x33FF0000 && px(A, 256, 20, 3) == 0x3300FF00 && px(A, 256, 40, 3) == 0xFF336699 && px(A, 256, 60, 3) == 0, "%08X %08X %08X", px(A, 256, 3, 3), px(A, 256, 20, 3), px(A, 256, 40, 3));
    // the same through an inline transfer in the command stream, as the engine's library does it
    u32 a = ea + p.consts[0] * 16; M(0x6188, 0xFEED0000); M(0x6300, 10); M(0x6304, 0x10001000); M(0x630C, (a - L) & ~63u); M(0xA19C, 0x313371C3); M(0xA2FC, 3); M(0xA300, 4); M(0xA304, (a & 63) / 4); M(0xA308, 1 << 16 | 4); M(0xA30C, 1 << 16 | 4); for (float v : { 0.f, 0.f, 1.f, 0.f }) { u32 b = std::bit_cast<u32>(v); static u32 at; M(0xA400 + at * 4 % 16, b << 16 | b >> 16); at++; } rect(64, 64, 48, 0, 64, 64); check(px(A, 256, 60, 3) == 0xFF0000FF, "inline transfer: %08X", px(A, 256, 60, 3));
    M(CONST_LOAD, 5); for (float v : { .5f, 0.f, 0.f, 1.f }) MF(CONST_DATA, v); M(VP_LOAD, 0); M(VP_UPLOAD, 0x401F9C6C); M(VP_UPLOAD, 0x0040000D); M(VP_UPLOAD, 0x8106C083); M(VP_UPLOAD, 0x6041FF80); M(VP_UPLOAD, 0x401F9C6C); M(VP_UPLOAD, 0x0040500D); M(VP_UPLOAD, 0x8186C083); M(VP_UPLOAD, 0x6041FF85); load(pass_color()); rect(64, 64, 0, 0, 64, 64); check(near8(px(A, 256, 3, 3), 0xFF800000, 1), "vertex constant: %08X", px(A, 256, 3, 3)); // o[COL0] = c[5]
}

static void targets_() {
    Rt r; r.n = 4; use_rt(r); clear_all(0); use_pass_vp({ { 0, 0 } }); FProgram p; float c[4][4] = { { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 }, { 1, 1, 1, 0 } }; static const u32 h[] = { 0, 4, 6, 8 }; for (int i = 0; i < 4; i++) { FOp o{ .op = 1, .dst = h[i], .half = 1, .a = fk() }; memcpy(o.k, c[i], 16); p.op(o); } p.end(); load(p, 0x400); M(COLOR_MASK_MRT, 0xFEF0); rect(64, 64, 0, 0, 64, 64); // second target complete, third without alpha
    u32 g[4]; for (int i = 0; i < 4; i++) g[i] = px(r.ea[i], 256, 5, 5); check(g[0] == 0xFFFF0000 && g[1] == 0xFF00FF00 && g[2] == 0x000000FF && g[3] == 0x00FFFFFF, "four targets: %08X %08X %08X %08X", g[0], g[1], g[2], g[3]);
    // half registers overlap full ones: H0.xy is R0.x. Write R0 as floats, read H0 back.
    Rt f; f.fmt = 12; f.ea[0] = L + 0x2800000; use_rt(f); clear_all(); FProgram q; q.op({ .op = 0x24, .dst = 1, .a = fk(), .k = { 1.5f, -2, 0, 0 } }); q.op({ .op = 1, .dst = 0, .a = fh(2) }); q.end(); load(q); rect(64, 64, 0, 0, 64, 64); check(pf(f.ea[0], 1024, 5, 5, 0) == 1.5f && pf(f.ea[0], 1024, 5, 5, 1) == -2, "pack and read as halves: %g %g", pf(f.ea[0], 1024, 5, 5, 0), pf(f.ea[0], 1024, 5, 5, 1));
    Rt s; s.type = 2; s.w = 16; s.h = 8; s.ea[0] = L + 0x2900000; use_rt(s); clear_all(0); load(constant_color(1, 1, 1, 1)); M(SCISSOR_H, 1 << 16 | 5); M(SCISSOR_V, 1 << 16 | 2); rect(16, 8, 0, 0, 16, 8); guest_read(s.ea[0], 512); u32 i = 1 | 0 << 1 | 0 << 2 | 1 << 3 | 1 << 4; check(ld32(g_mem + s.ea[0] + i * 4) == 0xFFFFFFFF && ld32(g_mem + s.ea[0] + (5 + 2 * 16) * 4) == 0, "swizzled target"); // x = 5 (101), y = 2 (010): bits x0 y0 x1 y1 x2
}

static void antialiasing() { // two samples per pixel, stored as a surface twice as wide
    Rt r; r.aa = 3; use_rt(r); clear_all(0xFF000000); load(constant_color(1, 1, 1, 1)); use_pass_vp({ { 0, 0 } }); rect(64, 64, 0, 0, 10.5f, 64); // covers x < 10.5: of pixel 10 only the sample at .25
    u32 p = 512; check(px(A, p, 18, 5) == 0xFFFFFFFF && px(A, p, 19, 5) == 0xFFFFFFFF && px(A, p, 20, 5) == 0xFFFFFFFF && px(A, p, 21, 5) == 0xFF000000 && px(A, p, 22, 5) == 0xFF000000, "samples of an edge: %08X %08X %08X", px(A, p, 19, 5), px(A, p, 20, 5), px(A, p, 21, 5));
    // read the samples as a texture twice as wide, then through the quincunx filter
    load(sample0()); use_pass_vp({ { 0, 0 }, { 7, 8 } }); use_tex(0, { .ea = A, .fmt = 0xA5, .w = 128, .h = 64, .pitch = p }); same("sample 0 of pixel 10", sampled(0, 20.5f / 128, 5.5f / 64), { 1, 1, 1, 1 }); same("sample 1 of pixel 10", sampled(0, 21.5f / 128, 5.5f / 64), { 0, 0, 0, 1 });
    use_tex(0, { .ea = A, .fmt = 0xA5, .w = 128, .h = 64, .pitch = p, .filter = 0x01072000 }); same("quincunx", sampled(0, 21.f / 128, 5.5f / 64), { .75f, .75f, .75f, 1 }); // centre sample white (1/2), two left corners white (2/8), two right black
    // depth with two samples, and the guest's own data loaded into a multisampled surface
    use_rt(r); guest_write(A, p * 64); for (u32 i = 0; i < 128 * 64; i++) st32(g_mem + A + i * 4, 0xFF000000 | i); M(BLEND_ENABLE, 1); M(BLEND_SRC, 0x00010001); M(BLEND_DST, 0x00010001); M(BLEND_EQUATION, 0x80068006); load(constant_color(0, 0, 0, 0)); rect(64, 64, 0, 0, 64, 64); check(px(A, p, 77, 33) == (0xFF000000 | (33 * 128 + 77)) && px(A, p, 76, 33) == (0xFF000000 | (33 * 128 + 76)), "guest samples survive: %08X", px(A, p, 77, 33)); M(BLEND_ENABLE, 0);
    guest_write(r.zeta, p * 64); for (u32 i = 0; i < 128 * 64; i++) st32(g_mem + r.zeta + i * 4, 0x10000000 + i * 256 + (i & 255)); M(DEPTH_TEST, 1); M(DEPTH_FUNC, 0x204); M(DEPTH_WRITE, 1); rect(64, 64, 32, 0, 64, 64, .75f); u32 k = 33 * 128 + 40, z = px(r.zeta, p, 40, 33), y = px(r.zeta, p, 90, 33); check(z == 0x10000000 + k * 256 + (k & 255), "guest depth samples survive: %08X, expected %08X", z, 0x10000000 + k * 256 + (k & 255)); check(std::abs((int)(y >> 8) - 0xBFFFFF) <= 1, "multisampled depth: %08X", y);
}

static void surfaces() { // drawing, then reading the result in every way the engine can
    Rt r; use_rt(r); clear_all(0xFF102030); load(constant_color(1, 0, 0, 1)); use_pass_vp({ { 0, 0 } }); rect(64, 64, 0, 0, 32, 32); load(sample0()); use_pass_vp({ { 0, 0 }, { 7, 8 } }); use_tex(0, { .ea = A, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256 }); same("surface as texture", sampled(0, .25f, .25f), { 1, 0, 0, 1 }); same("surface as texture", sampled(0, .75f, .25f), { 16 / 255.f, 32 / 255.f, 48 / 255.f, 1 });
    use_tex(0, { .ea = A + 256 * 16 + 24 * 4, .fmt = 0xA5, .w = 16, .h = 16, .pitch = 256 }); same("part of a surface", sampled(0, .25f, .5f), { 1, 0, 0, 1 }); same("part of a surface", sampled(0, .75f, .5f), { 16 / 255.f, 32 / 255.f, 48 / 255.f, 1 });
    use_tex(0, { .ea = A, .fmt = 0xBF, .w = 64, .h = 64, .pitch = 256 }); { u32 bits = 0xFF102030; auto half = [](u32 h) { float m = (h & 1023) / 1024.f; u32 e = h >> 10 & 31; float v = e ? std::ldexp(1 + m, (int)e - 15) : std::ldexp(m, -14); return h >> 15 ? -v : v; }; auto g = sampled(0, .75f, .25f); check(g[0] == half(bits & 0xFFFF) && std::isnan(g[1]), "surface read as two halves: %g %g", g[0], g[1]); } // upper half FF10 is a NaN
    // depth read as colour: the three depth bytes, highest in alpha
    use_rt(r); M(CLEAR_DEPTH, 0xAB12CD07); M(CLEAR_BUFFERS, 3); use_tex(0, { .ea = r.zeta, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256 }); same("depth as colour", sampled(0, .5f, .5f), { 0x12 / 255.f, 0xCD / 255.f, 7 / 255.f, 0xAB / 255.f }, 1e-6f); use_tex(0, { .ea = r.zeta, .fmt = 0xB0, .w = 64, .h = 64, .pitch = 256, .wrap = 0x60030303 }); check(sampled(0, .5f, .5f, .5f)[0] == 1 && sampled(0, .5f, .5f, .9f)[0] == 0, "depth surface with comparison"); use_tex(0, { .ea = r.zeta + 256 * 8 + 32, .fmt = 0xB0, .w = 16, .h = 16, .pitch = 256, .wrap = 0x60030303 }); check(sampled(0, .5f, .5f, .5f)[0] == 1 && sampled(0, .5f, .5f, .9f)[0] == 0, "part of a depth surface with comparison");
    // sampling the surface that is being drawn to
    use_rt(r); clear_all(0xFF202020); use_tex(0, { .ea = A, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256 }); attr(8, .5f, .5f); M(BLEND_ENABLE, 1); M(BLEND_SRC, 0x00010001); M(BLEND_DST, 0x00010001); for (int i = 0; i < 3; i++) rect(64, 64, 0, 0, 64, 64); M(BLEND_ENABLE, 0); check((px(A, 256, 9, 9) & 0xFFFFFF) == 0xFFFFFF, "feedback doubles three times: %08X", px(A, 256, 9, 9));
    // the same memory as another kind of surface
    use_rt(r); clear_all(0xFF123456); Rt z; z.ea[0] = L + 0x1400000; z.zeta = A; use_rt(z); M(DEPTH_TEST, 1); M(DEPTH_FUNC, 0x201); M(DEPTH_WRITE, 1); load(constant_color(0, 1, 0, 1)); use_pass_vp({ { 0, 0 } }); M(CLEAR_COLOR, 0); M(CLEAR_BUFFERS, 0xF0); rect(64, 64, 0, 0, 64, 64, .9f); check(px(z.ea[0], 256, 3, 3) == 0xFF00FF00, "colour memory used as depth FF1234"); u32 d = px(A, 256, 3, 3); check(std::abs((int)(d >> 8) - (int)std::lround(.9 * 16777215)) <= 1 && (d & 255) == 0x56, "and back: %08X", d);
    // another thread reads and writes surface memory while the queue idles
    use_rt(r); clear_all(0xFF00FF00); u32 seen = 0; std::atomic<bool> done{ false }; std::thread t([&] { seen = ld32(g_mem + A + 4 * 256); st32(g_mem + A + 4 * 256, 0xFF0000FF); done = true; }); while (!done) { backend_tick(RSX_IDLE); std::this_thread::yield(); } t.join(); check(seen == 0xFF00FF00, "another thread read %08X", seen);
    // a surface the guest reads every frame: from the third time on it is copied back before the label, without a fault
    for (u32 i = 0; i < 5; i++) {
        use_rt(r); clear_all(0xFF000000 | i); u64 f0 = stat_read_faults; u32 label = 0xE0000100; st32(g_mem + label, 0); if (!rsx_vulkan.release(label, i + 1)) st32(g_mem + label, i + 1); u32 v = 0; done = false;
        std::thread w([&] { while (ld32(g_mem + label) != i + 1) std::this_thread::yield(); v = ld32(g_mem + A + 99 * 4); done = true; }); while (!done) { backend_tick(RSX_IDLE); std::this_thread::yield(); } w.join(); check(v == (0xFF000000 | i), "frame %u read by another thread: %08X", i, v); if (i >= 3) check(stat_read_faults == f0, "frame %u: the copy was not ready at the label", i);
    }
    clear_all(0xFF00FF00); st32(g_mem + 0xE0000100, 0); guest_write(A + 4 * 256, 4); st32(g_mem + A + 4 * 256, 0xFF0000FF);
    M(BLEND_ENABLE, 0); load(constant_color(1, 1, 1, 1)); rect(64, 64, 32, 32, 64, 64); check(px(A, 256, 0, 4) == 0xFF0000FF && px(A, 256, 1, 4) == 0xFF00FF00 && px(A, 256, 40, 40) == 0xFFFFFFFF, "its write was kept: %08X %08X %08X", px(A, 256, 0, 4), px(A, 256, 1, 4), px(A, 256, 40, 40));
}

static void depth_read() { // a depth surface with one sample read where it is (TK_DEPTH), and copies of a surface that is read while it is drawn to
    auto off = [](const char* n) { const char* e = getenv(n); return e && *e == '0'; }; const u64 one = vk.depth_direct && !off("KZ_DEPTH_READ") ? 1 : 0, lazy = off("KZ_CROP_LAZY") ? 0 : 1; // what the card and the switches allow
    Rt r; use_rt(r); FProgram three; three.op({ .op = 0x17, .dst = 1, .mask = 7, .a = fin(), .input = 4 }); three.op({ .op = 1, .a = fr(1, 0xA4) }); three.end(); // R1.xyz = tex0(TEX0), R0 = R1.xyzz: the fourth byte, the stencil, is not used
    const u32 fp3 = next_fp; load(three); const u32 fp4 = next_fp; load(sample0()); use_pass_vp({ { 0, 0 }, { 7, 8 } }); const Tex zt{ .ea = r.zeta, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256, .remap = 0xAA93 };
    for (u32 d : { 0u, 1u, 0x123456u, 0x7FFFFFu, 0x800000u, 0x800001u, 0xABCDEFu, 0xFFFFFEu, 0xFFFFFFu }) {
        use_rt(r); M(CLEAR_DEPTH, d << 8 | 0x5A); M(CLEAR_BUFFERS, 3); use_tex(0, zt); const u64 n0 = stat_depth_reads; use_fp(fp3, 0x440); auto a = sampled(0, .3f, .7f); const u64 n1 = stat_depth_reads; use_fp(fp4, 0x440); auto b = sampled(0, .3f, .7f);
        const float w[3] = { (d >> 16) / 255.f, (d >> 8 & 255) / 255.f, (d & 255) / 255.f };
        check(n1 == n0 + one && stat_depth_reads == n1, "depth %06X: read where it is %llu times, then %llu", d, (unsigned long long)(n1 - n0), (unsigned long long)(stat_depth_reads - n1));
        check(a[0] == w[0] && a[1] == w[1] && a[2] == w[2] && a[3] == w[2], "depth %06X read where it is: %.9g %.9g %.9g %.9g", d, a[0], a[1], a[2], a[3]);
        check(b[0] == a[0] && b[1] == a[1] && b[2] == a[2] && b[3] == 0x5A / 255.f, "depth %06X through converted texels: %.9g %.9g %.9g %.9g", d, b[0], b[1], b[2], b[3]);
    }
    // every texel its own depth, written by the guest; both ways give the same bytes at each place
    use_rt(r); guest_write(r.zeta, 256 * 64); for (u32 i = 0; i < 64 * 64; i++) st32(g_mem + r.zeta + i * 4, (i * 0x9E3779B1u & 0xFFFFFF00) | (i & 255)); M(CLEAR_COLOR, 0); M(CLEAR_BUFFERS, 0xF0); use_tex(0, zt);
    for (auto [x, y] : { std::pair{ 0u, 0u }, { 63u, 0u }, { 17u, 42u }, { 63u, 63u }, { 31u, 32u } }) {
        const u32 i = y * 64 + x, d = (i * 0x9E3779B1u) >> 8; use_fp(fp3, 0x440); auto a = sampled(0, (x + .5f) / 64, (y + .5f) / 64); use_fp(fp4, 0x440); auto b = sampled(0, (x + .5f) / 64, (y + .5f) / 64);
        check(a[0] == (d >> 16) / 255.f && a[1] == (d >> 8 & 255) / 255.f && a[2] == (d & 255) / 255.f && b[0] == a[0] && b[1] == a[1] && b[2] == a[2] && b[3] == (i & 255) / 255.f, "depth %06X at %u,%u: %.9g %.9g %.9g against %.9g %.9g %.9g %.9g", d, x, y, a[0], a[1], a[2], b[0], b[1], b[2], b[3]);
    }
    // the lights: the depth is tested and read by one draw that writes the stencil
    use_rt(r); M(CLEAR_DEPTH, 0xABCDEF << 8 | 0x5A); M(CLEAR_BUFFERS, 3); M(CLEAR_COLOR, 0); M(CLEAR_BUFFERS, 0xF0); use_fp(fp3, 0x440); use_tex(0, zt); attr(8, .5f, .5f);
    M(DEPTH_TEST, 1); M(DEPTH_FUNC, 0x201); M(DEPTH_WRITE, 0); M(STENCIL_TEST, 1); M(STENCIL_FUNC, 0x207); M(STENCIL_REF, 0x33); M(STENCIL_FUNC_MASK, 0xFF); M(STENCIL_MASK, 0xFF); M(STENCIL_FAIL, 0x1E00); M(STENCIL_ZFAIL, 0x1E00); M(STENCIL_ZPASS, 0x1E01);
    const u64 n0 = stat_depth_reads; rect(64, 64, 0, 0, 32, 64, .25f); rect(64, 64, 32, 0, 64, 64, .9f); // the right half is behind what is there
    check(stat_depth_reads == n0 + 2 * one, "tested and read: the depth image itself %llu times of 2", (unsigned long long)(stat_depth_reads - n0));
    check(px(A, 256, 5, 5) == 0xEFABCDEF && px(A, 256, 40, 5) == 0, "tested and read: %08X %08X", px(A, 256, 5, 5), px(A, 256, 40, 5)); check(px(r.zeta, 256, 5, 5) == (0xABCDEFu << 8 | 0x33) && px(r.zeta, 256, 40, 5) == (0xABCDEFu << 8 | 0x5A), "depth kept, stencil written: %08X %08X", px(r.zeta, 256, 5, 5), px(r.zeta, 256, 40, 5));
    // then a draw that writes the depth it reads gets converted texels (all draws read the texel in the middle, 32,32), and a later one the depth image again
    M(STENCIL_TEST, 0); M(DEPTH_FUNC, 0x207); M(DEPTH_WRITE, 1); u64 n1 = stat_depth_reads; rect(64, 64, 0, 32, 64, 64, .5f); check(stat_depth_reads == n1, "a draw that writes the depth read the depth image itself");
    check(px(A, 256, 40, 40) == 0xEFABCDEF && px(A, 256, 40, 5) == 0, "written and read: %08X %08X", px(A, 256, 40, 40), px(A, 256, 40, 5)); M(DEPTH_WRITE, 0); n1 = stat_depth_reads; rect(64, 64, 0, 0, 64, 64, .5f);
    { const u32 z = px(r.zeta, 256, 32, 32) >> 8, c = px(A, 256, 5, 5), want = (z & 255) << 24 | z; check(stat_depth_reads == n1 + one && std::abs((int)z - 0x7FFFFF) <= 1 && c == want && px(A, 256, 40, 40) == want && px(r.zeta, 256, 5, 5) >> 8 == 0xABCDEF, "read again after it was written: depth %06X, colour %08X and %08X", z, c, px(A, 256, 40, 40)); }
    M(DEPTH_TEST, 0);
    // decals: the alpha of the surface under them decides, and they write the other components. The copy they read stays as it is until a draw wants what has changed.
    FProgram alpha; alpha.op({ .op = 0x17, .dst = 1, .mask = 8, .a = fin(), .input = 4 }); alpha.op({ .op = 1, .a = fr(1, 0xFF) }); alpha.end(); load(alpha); // R1.w = tex0(TEX0), R0 = R1.wwww
    use_rt(r); clear_all(0x80204060); use_tex(0, { .ea = A, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256 }); attr(8, .5f, .5f); M(COLOR_MASK, 0x00010101); const u64 c0 = stat_crop_copies, k0 = stat_crop_kept;
    rect(64, 64, 0, 0, 64, 64); rect(64, 64, 0, 0, 64, 64); rect(64, 64, 0, 0, 64, 64); check(stat_crop_copies == c0 + (lazy ? 1 : 3) && stat_crop_kept == k0 + 2 * lazy, "decals: %llu copies, %llu kept", (unsigned long long)(stat_crop_copies - c0), (unsigned long long)(stat_crop_kept - k0));
    M(COLOR_MASK, 0x01010101); use_fp(fp4, 0x440); M(BLEND_ENABLE, 1); M(BLEND_SRC, 0x00010001); M(BLEND_DST, 0x00010001); M(SCISSOR_H, 48 << 16); rect(64, 64, 0, 0, 64, 64); M(SCISSOR_H, 64 << 16 | 0); // all components now: the copy is made anew (0x80 + 0x80 saturates)
    check(stat_crop_copies == c0 + (lazy ? 2 : 4) && px(A, 256, 9, 9) == 0xFFFFFFFF && px(A, 256, 60, 9) == 0x80808080, "decals, then everything: %llu copies, %08X %08X", (unsigned long long)(stat_crop_copies - c0), px(A, 256, 9, 9), px(A, 256, 60, 9));
    M(BLEND_ENABLE, 0); rect(64, 64, 0, 0, 64, 64); check(stat_crop_copies == c0 + (lazy ? 3 : 5) && px(A, 256, 9, 9) == 0xFFFFFFFF && px(A, 256, 60, 9) == 0xFFFFFFFF, "only the changed part copied again: %llu copies, %08X %08X", (unsigned long long)(stat_crop_copies - c0), px(A, 256, 9, 9), px(A, 256, 60, 9)); // the texel in the middle, which the draw before changed
}

// Reads guest memory as the engine's own code does: on another thread, while the queue thread goes on serving page faults.
static void operand_limits() { // each operand has a limit of its own: 2 is -2..2, 3 is -1..1, 4 is 0..1, taken after |x| and before the sign (the smoke of K2XPC's issue 80 fades with 3 on the second operand)
    static const float in[4] = { 5, -5, .5f, -1.5f }; Rt r; r.fmt = 12; use_rt(r); use_pass_vp({ { 0, 0 }, { 7, 8 } });
    auto lim = [](float v, u32 p) { return p == 2 ? std::min(std::max(v, -2.f), 2047 / 1024.f) : p == 3 ? std::min(std::max(v, -1.f), 1.f) : p == 4 ? std::min(std::max(v, 0.f), 1.f) : v; };
    for (u32 k = 0; k < 3; k++) for (u32 p : { 0u, 2u, 3u, 4u, 5u }) for (u32 m = 0; m < 4; m++) { // R0 = x * 1 + 0, 1 * x + 0, 0 * 0 + x, with x the limited operand
        FSrc x = fr(1); x.neg = m & 1; x.abs = m >> 1; FOp o{ .op = 4, .a = fk(0), .b = fk(0), .c = fk(0x55), .k = { 1, 0, 0, 0 } }; if (k == 2) o.a = o.b = fk(0x55); (k == 0 ? o.a : k == 1 ? o.b : o.c) = x; if (k == 2) x.abs = 0, o.c = x, o.c.abs = m >> 1; o.limit[k] = p;
        clear_all(); FProgram f; f.op({ .op = 1, .dst = 1, .a = fin(), .input = 4 }); f.op(o); f.end(); load(f); attr(8, in[0], in[1], in[2], in[3]); rect(64, 64, 0, 0, 64, 64);
        for (u32 c = 0; c < 4; c++) { float v = lim(m >> 1 ? std::fabs(in[c]) : in[c], p), want = m & 1 ? -v : v, got = pf(A, 1024, 20, 20, c); check(std::fabs(got - want) < 1e-3f, "operand %u, limit %u, sign %u, |x| %u: %g became %g, expected %g", k, p, m & 1, m >> 1, in[c], got, want); } }
}
static u32 engine_read(u32 ea) { std::atomic<bool> done{ false }; u32 v = 0; std::thread t([&] { v = ld32(g_mem + ea); done = true; }); while (!done) { backend_tick(RSX_IDLE); std::this_thread::yield(); } t.join(); return v; }
static void engine_write(u32 ea, u32 v) { std::atomic<bool> done{ false }; std::thread t([&] { st32(g_mem + ea, v); done = true; }); while (!done) { backend_tick(RSX_IDLE); std::this_thread::yield(); } t.join(); }
static void shared_widths() { // the same memory by turns as texels of 2 and of 4 bytes: a shadow map, and the blurred background of the pause menu (Killzone 3). Checked against a model that knows only bytes.
    static const bool on = !getenv("KZ_TEXEL_WIDTH") || *getenv("KZ_TEXEL_WIDTH") != '0';
    for (int c = 0; c < 4; c++) { // the small one at the start; three rows and eight bytes further on; as a depth surface of 24 + 8 bits, which goes through the guest; of one number a texel
        const u32 Z = L + 0x2400000 + c * 0x100000, pitch = 256, off = c == 1 ? 3 * 256 + 8 : 0; std::vector<u8> model(pitch * 64); guest_write(Z, (u32)model.size()); for (u32 i = 0; i < model.size(); i++) g_mem[Z + i] = model[i] = (u8)(i * 7 + (i >> 8) * 29 + 5);
        Rt map; map.zfmt = 1; map.zpitch = pitch; map.zeta = Z; Rt part; part.w = 16; part.h = 8; part.pitch = part.zpitch = pitch; part.ea[0] = Z + off; part.zeta = L + 0x2100000; if (c == 2) { part.zeta = Z; part.ea[0] = A; } if (c == 3) part.fmt = 13;
        auto wipe = [&](const Rt& r, u32 x, u32 y, u32 w, u32 h, u32 v) { use_rt(r); M(SCISSOR_H, w << 16 | x); M(SCISSOR_V, h << 16 | y); const bool wide = &r == &part, z = !wide || c == 2; if (z) { M(CLEAR_DEPTH, v); M(CLEAR_BUFFERS, wide ? 3 : 1); } else if (c == 3) { v = v >> 4 | 0x3 << 28; float f; memcpy(&f, &v, 4); load(constant_color(f, f, f, f)); use_pass_vp({ { 0, 0 } }); rect(part.w, part.h, 0, 0, part.w, part.h); } else { M(CLEAR_COLOR, v); M(CLEAR_BUFFERS, 0xF0); }
            for (u32 j = y; j < y + h; j++) for (u32 i = x; i < x + w; i++) { u8* q = &model[(wide ? off : 0) + j * pitch + i * (wide ? 4 : 2)]; if (wide) { q[0] = (u8)(v >> 24); q[1] = (u8)(v >> 16); q[2] = (u8)(v >> 8); q[3] = (u8)v; } else { q[0] = (u8)(v >> 8); q[1] = (u8)v; } } };
        wipe(map, 5, 2, 20, 30, 0x1234); const u64 f0 = stat_flushes, l0 = stat_surface_loads; wipe(part, 3, 1, 7, 4, 0xA1B2C3D4); wipe(map, 9, 4, 30, 3, 0xFEDC); wipe(part, 0, 6, 16, 1, 0x01FF7F80); wipe(map, 40, 0, 24, 64, 0x8001);
        if (c == 3) { const u32 odd[] = { 0xFFFF, 0x0001, 0x7FA0, 0xFFA0, 0x8001, 0x7F80, 0x0000, 0xFF80 }; for (u32 i = 0; i < 8; i++) { wipe(map, 2 * i, 0, 2, 3, odd[i]); wipe(map, 2 * i, 3, 1, 3, odd[i]); } wipe(part, 14, 7, 1, 1, 0x12345678); wipe(map, 60, 60, 1, 1, 7); wipe(part, 13, 7, 1, 1, 0x12345678); } // as one number these are none, or too small for one: the bytes must stay
        if (on && c != 2) check(stat_flushes == f0 && stat_surface_loads == l0, "texels of another width in the same memory (%d) went through the guest: %llu copies, %llu loads", c, (unsigned long long)(stat_flushes - f0), (unsigned long long)(stat_surface_loads - l0));
        surfaces_flush(Z, (u32)model.size()); u32 bad = 0, first = 0; for (u32 j = 0; j < 64; j++) for (u32 i = 0; i < 128; i++) if (g_mem[Z + j * pitch + i] != model[j * pitch + i] && !bad++) first = j * pitch + i;
        check(!bad, "texels of another width in the same memory (%d): %u bytes differ, the first at %X: %02X, not %02X", c, bad, first, g_mem[Z + first], model[first]);
    }
}
static void shared_choice() { // a picture of 4 bytes a texel and, over a part of it, a depth of 16 bits that is read with the picture's size (Killzone 3: smoke against the depth, in the blur's memory): it has to come from the depth, on the GPU
    const u32 Z = L + 0x2980000, pitch = 256; guest_write(Z, pitch * 64); memset(g_mem + Z, 0, pitch * 64); Rt pic; pic.w = 48; pic.h = 16; pic.pitch = pic.zpitch = pitch; pic.ea[0] = Z; pic.zeta = L + 0x2100000; Rt map; map.zfmt = 1; map.zpitch = pitch; map.zeta = Z;
    use_rt(pic); M(CLEAR_COLOR, 0x11223344); M(CLEAR_BUFFERS, 0xF0); use_rt(map); M(CLEAR_DEPTH, 0xC000); M(CLEAR_BUFFERS, 1); const u64 l0 = stat_surface_loads;
    load(sample0()); use_pass_vp({ { 0, 0 }, { 7, 8 } }); use_tex(0, { .ea = Z, .fmt = 0xB4, .w = 48, .h = 16, .pitch = pitch }); const auto v = sampled(0, .5f, .5f); check(std::abs(v[0] - 0xC000 / 65535.f) < 1e-4f, "a depth of 16 bits under a picture of the same size: %g %g %g %g", v[0], v[1], v[2], v[3]);
    check(getenv("KZ_TEXEL_WIDTH") || getenv("KZ_LOAD_AROUND") || (watch_is_gpu_owned(Z, 4096) && stat_surface_loads == l0), "a depth of 16 bits under a picture of the same size went through the guest");
}
static void shared_random() { // surfaces of several shapes and texel widths that cover parts of one another, drawn to in any order, with the engine writing and looking in between: against a model that knows only bytes
    const u32 Z = L + 0x7000000, pitch = 1024, N = pitch * 128; std::vector<u8> model(N); std::mt19937 rnd(11); guest_write(Z, N); for (u32 i = 0; i < N; i++) g_mem[Z + i] = model[i] = (u8)(rnd() >> 9);
    struct S { u32 off, w, h, bpp, fmt; } l[] = { { 0, 256, 96, 2, 0 }, { 0, 200, 60, 4, 13 }, { 0, 200, 60, 4, 8 }, { 40 * 1024, 200, 60, 4, 8 }, { 0, 160, 90, 2, 0 }, { 8 * 1024 + 64, 100, 40, 4, 13 }, { 64 * 1024, 256, 64, 2, 0 } }; // depth of 16 bits, one float, four bytes
    const u64 f0 = stat_flushes, l0 = stat_surface_loads; u32 bad = 0, looks = 0, engine = 0;
    for (u32 k = 0; k < 600 && !bad; k++) {
        const S& s = l[rnd() % std::size(l)]; Rt r; r.w = s.w; r.h = s.h; r.pitch = r.zpitch = pitch; if (s.bpp == 2) { r.zfmt = 1; r.zeta = Z + s.off; } else { r.ea[0] = Z + s.off; r.zeta = L + 0x2100000; r.fmt = s.fmt; if (s.fmt == 8) r.fmt = Rt{}.fmt; }
        const bool all = rnd() % 5 == 0; const u32 x = all ? 0 : rnd() % s.w, y = all ? 0 : rnd() % s.h, w = all ? s.w : 1 + rnd() % (s.w - x), h = all ? s.h : 1 + rnd() % (s.h - y); u32 v = rnd() * 5 + rnd(); use_rt(r); M(SCISSOR_H, w << 16 | x); M(SCISSOR_V, h << 16 | y);
        if (s.bpp == 2) { v &= 0xFFFF; M(CLEAR_DEPTH, v); M(CLEAR_BUFFERS, 1); } else if (s.fmt == 13) { v = v >> 4 | 0x3 << 28; float f; memcpy(&f, &v, 4); load(constant_color(f, f, f, f)); use_pass_vp({ { 0, 0 } }); rect(s.w, s.h, 0, 0, s.w, s.h); } else { M(CLEAR_COLOR, v); M(CLEAR_BUFFERS, 0xF0); }
        for (u32 j = y; j < y + h; j++) for (u32 i = x; i < x + w; i++) for (u32 b = 0; b < s.bpp; b++) model[s.off + j * pitch + i * s.bpp + b] = (u8)(v >> (8 * (s.bpp - 1 - b)));
        if (rnd() % 24 == 0) { const u32 a = rnd() % (N / 4) * 4, c = rnd(); engine++; engine_write(Z + a, c); st32(&model[a], c); }
        if (rnd() % 24 == 0) { const u32 a = rnd() % (N / 4) * 4; looks++; const u32 g = engine_read(Z + a); if (g != ld32(&model[a])) { bad++; printf("  step %u: the engine reads %08X at %X, not %08X\n", k, g, a, ld32(&model[a])); } }
        if (rnd() % 40 == 0 || k == 599) { surfaces_flush(Z, N); for (u32 a = 0; a < N && !bad; a++) if (g_mem[Z + a] != model[a]) { bad++; printf("  step %u: byte %X (row %u, byte %u) is %02X, not %02X\n", k, a, a / pitch, a % pitch, g_mem[Z + a], model[a]); } }
    }
    check(!bad, "surfaces that cover parts of one another: other bytes than the model"); printf("  shared, at random: 600 steps, %u writes and %u looks by the engine, %llu copies to the guest, %llu loads\n", engine, looks, (unsigned long long)(stat_flushes - f0), (unsigned long long)(stat_surface_loads - l0));
}
static void shared_memory() { // surfaces carved out of one another, as the engine does between passes
    Rt big; big.aa = 3; use_rt(big); clear_all(0xFF000000); load(constant_color(1, 1, 1, 1)); use_pass_vp({ { 0, 0 } }); rect(64, 64, 0, 0, 10.5f, 64); u64 w0 = stat_flushes; // two samples: white up to texel 20 of 128
    Rt small; small.w = small.h = 16; small.pitch = 512; small.zeta = L + 0x2100000; small.ea[0] = A + 8 * 512 + 12 * 4; use_rt(small); load(constant_color(1, 0, 0, 1)); rect(16, 16, 0, 0, 4, 16); // red on its first four columns, texels 12 to 15 of rows 8 to 23
    check(stat_flushes == w0, "carving out a surface went through the guest"); load(sample0()); use_pass_vp({ { 0, 0 }, { 7, 8 } }); use_tex(0, { .ea = small.ea[0], .fmt = 0xA5, .w = 16, .h = 16, .pitch = 512 });
    same("drawn part", sampled(0, 2.5f / 16, .5f), { 1, 0, 0, 1 }); same("inherited part, white", sampled(0, 7.5f / 16, .5f), { 1, 1, 1, 1 }); same("inherited part, black", sampled(0, 12.5f / 16, .5f), { 0, 0, 0, 1 });
    w0 = stat_flushes; use_rt(big); load(constant_color(0, 0, 1, 1)); use_pass_vp({ { 0, 0 } }); rect(64, 64, 60, 0, 64, 64); check(stat_flushes == w0, "going back went through the guest"); u32 g[4] = { px(A, 512, 13, 10), px(A, 512, 18, 10), px(A, 512, 13, 30), px(A, 512, 126, 10) }; check(g[0] == 0xFFFF0000 && g[1] == 0xFFFFFFFF && g[2] == 0xFFFFFFFF && g[3] == 0xFF0000FF, "all parts together: %08X %08X %08X %08X", g[0], g[1], g[2], g[3]);
    // the guest reads while both own a part of the same page
    use_rt(big); clear_all(0xFF111111); use_rt(small); load(constant_color(0, 1, 0, 1)); rect(16, 16, 0, 0, 16, 16); check(px(A, 512, 11, 10) == 0xFF111111 && px(A, 512, 12, 10) == 0xFF00FF00 && px(A, 512, 27, 10) == 0xFF00FF00 && px(A, 512, 28, 10) == 0xFF111111, "interleaved owners: %08X %08X %08X %08X", px(A, 512, 11, 10), px(A, 512, 12, 10), px(A, 512, 27, 10), px(A, 512, 28, 10));
    use_rt(small); clear_all(0xFF222222); use_rt(big); clear_all(0xFF333333); use_rt(small); M(CLEAR_BUFFERS, 0x20); check(px(small.ea[0], 512, 3, 3) == 0xFF333333 && px(A, 512, 0, 0) == 0xFF333333, "a full clear takes everything: %08X", px(small.ea[0], 512, 3, 3));
    // ordinary data and other surfaces in the same memory page as a surface. Protection works on pages, so these must not disturb one another.
    u32 pg = IO + 0x300000; Rt n; n.w = n.h = 16; n.pitch = 256; n.ea[0] = pg + 0x200; n.zeta = L + 0x2100000; guest_write(pg, 8192); for (u32 i = 0; i < 4; i++) { put_f32(pg + i * 12, i == 1 || i == 2 ? 1.f : -1.f); put_f32(pg + i * 12 + 4, i < 2 ? 1.f : -1.f); put_f32(pg + i * 12 + 8, 0); }
    M(DMA_COLOR_A, 0xFEED0001); use_rt(n); M(OFFSET_A, n.ea[0] - IO); clear_all(0xFF102030); // the surface owns the page now; the next draw reads its corners from there
    M(VTXBUF, (pg - IO) | 0x80000000); M(VTXFMT, 2 | 3 << 4 | 12 << 8); load(constant_color(0, 1, 0, 1)); use_pass_vp({ { 0, 0 } }); M(VTXBUF, (pg - IO) | 0x80000000); M(VTXFMT, 2 | 3 << 4 | 12 << 8); M(SCISSOR_H, 8 << 16); M(BEGIN_END, 8); M(VERTEX_BATCH, 3 << 24); M(BEGIN_END, 0); M(SCISSOR_H, 16 << 16);
    check(px(n.ea[0], 256, 2, 2) == 0xFF00FF00 && px(n.ea[0], 256, 12, 2) == 0xFF102030, "vertices next to the surface they are drawn to: %08X %08X", px(n.ea[0], 256, 2, 2), px(n.ea[0], 256, 12, 2));
    clear_all(0xFF405060); u32 from = VB + 0x220000; guest_write(from, 64); for (u32 i = 0; i < 16; i++) st32(g_mem + from + i * 4, 0xABCD0000 + i); M(0x2184, 0xFEED0000); M(0x2188, 0xFEED0001); M(0x230C, from - L); M(0x2310, pg + 0x100 - IO); M(0x2314, 64); M(0x2318, 64); M(0x231C, 64); M(0x2320, 1); M(0x2324, 0x101); M(0x2328, 0);
    { u32 a = engine_read(n.ea[0] + 4), b = engine_read(pg + 0x104); check(a == 0xFF405060 && b == 0xABCD0001, "a copy into the page of a surface: %08X %08X", a, b); }
    Rt o = n; o.h = 1; o.ea[0] = pg + 0x100; o.zeta = L + 0x2200000; use_rt(n); M(OFFSET_A, n.ea[0] - IO); clear_all(0xFF111111); use_rt(o); M(OFFSET_A, o.ea[0] - IO); M(RT_VERT, 1 << 16); clear_all(0xFF222222); surfaces_flush(o.ea[0], 4); // only the second goes back to the guest
    { u32 a = engine_read(o.ea[0]), b = engine_read(n.ea[0] + 8); check(a == 0xFF222222 && b == 0xFF111111, "two surfaces in one page: %08X %08X", a, b); } M(DMA_COLOR_A, 0xFEED0000);
}

static void transfers() {
    u32 s = VB + 0x200000, d = IO + 0x200000; guest_write(s, 4096); guest_write(d, 4096); for (u32 i = 0; i < 1024; i++) st32(g_mem + s + i * 4, i * 0x01010101u); memset(g_mem + d, 0, 4096);
    M(0x2184, 0xFEED0000); M(0x2188, 0xFEED0001); M(0x230C, s - L); M(0x2310, d - IO); M(0x2314, 64); M(0x2318, 32); M(0x231C, 16); M(0x2320, 4); M(0x2324, 0x101); M(0x2328, 0); check(ld32(g_mem + d + 32 + 4) == 17 * 0x01010101u && ld32(g_mem + d + 96 + 12) == 51 * 0x01010101u && !ld32(g_mem + d + 16) && !ld32(g_mem + d + 128), "memory to memory");
    auto scaled = [&](u32 src, u32 sp, u32 iw, u32 ih, u32 dst, u32 dp, u32 ow, u32 oh, u32 interp) { M(0x6188, dst >= L ? 0xFEED0000 : 0xFEED0001); M(0x6300, 10); M(0x6304, dp << 16 | dp); M(0x630C, dst >= L ? dst - L : dst - IO); M(0xC184, src >= L ? 0xFEED0000 : 0xFEED0001); M(0xC198, 0x313371C3); M(0xC2FC, 1); M(0xC300, 3); M(0xC304, 3); M(0xC308, 0); M(0xC30C, oh << 16 | ow); M(0xC310, 0); M(0xC314, oh << 16 | ow); M(0xC318, (iw << 20) / ow); M(0xC31C, (ih << 20) / oh); M(0xC400, ih << 16 | iw); M(0xC404, sp | 1 << 16 | interp << 24); M(0xC408, src >= L ? src - L : src - IO); M(0xC40C, 0); };
    memset(g_mem + d, 0, 4096); scaled(s, 64, 8, 4, d, 128, 8, 4, 0); check(ld32(g_mem + d + 128 + 8) == 18 * 0x01010101u, "unscaled image: %08X", ld32(g_mem + d + 128 + 8)); scaled(s, 64, 4, 4, d, 128, 8, 8, 0); check(ld32(g_mem + d + 2 * 128 + 5 * 4) == 18 * 0x01010101u && ld32(g_mem + d + 3 * 128 + 4 * 4) == 18 * 0x01010101u, "doubled image: %08X %08X", ld32(g_mem + d + 2 * 128 + 20), ld32(g_mem + d + 3 * 128 + 16));
    scaled(s, 64, 2, 1, d, 128, 1, 1, 1); check(ld32(g_mem + d) == 0x00000000 || ld32(g_mem + d) == 0x01010101, "averaged pair of 0 and 1: %08X", ld32(g_mem + d));
    // surface to surface on the GPU, and surface to main memory
    Rt r; use_rt(r); clear_all(0xFFAA5500); load(constant_color(0, 0, 1, 1)); use_pass_vp({ { 0, 0 } }); rect(64, 64, 0, 0, 32, 64); Rt q; q.ea[0] = L + 0x1400000; use_rt(q); clear_all(0); scaled(A, 256, 64, 64, q.ea[0], 256, 64, 64, 0); check(px(q.ea[0], 256, 5, 5) == 0xFF0000FF && px(q.ea[0], 256, 40, 5) == 0xFFAA5500, "surface to surface"); scaled(A, 256, 64, 64, d, 256, 32, 32, 0); check(ld32(g_mem + d + 4) == 0xFF0000FF && ld32(g_mem + d + 20 * 4) == 0xFFAA5500, "surface to main memory, halved");
    // swizzled destination: texel 5,2 of an 8x4 surface
    u32 sw = VB + 0x210000; guest_write(sw, 128); memset(g_mem + sw, 0, 128); scaled(s, 64, 8, 4, sw, 64, 8, 4, 0); memset(g_mem + sw, 0, 128); M(0x8184, 0xFEED0000); M(0x8300, 10 | 3 << 16 | 2 << 24); M(0x8304, sw - L); M(0xC198, 0x31337A73); M(0xC40C, 0); u32 i = 1 | 0 << 1 | 0 << 2 | 1 << 3 | 1 << 4; check(ld32(g_mem + sw + i * 4) == (2 * 16 + 5) * 0x01010101u, "swizzled destination: %08X", ld32(g_mem + sw + i * 4));
}

static void pool_moves() { // Killzone 3's texture streaming moves its pool about in blocks that overlap themselves, between draws that use the textures in it: against a model that knows only bytes
    const u32 P = L + 0x8000000, N = 3 << 20; std::vector<u8> model(N); std::mt19937 rnd(7); guest_write(P, N); for (u32 i = 0; i < N; i++) g_mem[P + i] = model[i] = (u8)(rnd() >> 11); use_pass_vp({ { 0, 0 }, { 7, 8 } }); load(sample0()); u32 wrong = 0, looks = 0;
    auto move = [&](u32 src, u32 dst, u32 rows) { // 4096 bytes a row, as the game does
        M(0x6188, 0xFEED0000); M(0x6300, 10); M(0x6304, 4096 << 16 | 4096); M(0x630C, dst - L); M(0xC184, 0xFEED0000); M(0xC198, 0x313371C3); M(0xC2FC, 1); M(0xC300, 3); M(0xC304, 3); M(0xC308, 0); M(0xC30C, rows << 16 | 1024); M(0xC310, 0); M(0xC314, rows << 16 | 1024); M(0xC318, 1 << 20); M(0xC31C, 1 << 20); M(0xC400, rows << 16 | 1024); M(0xC404, 4096 | 1 << 16); M(0xC408, src - L); M(0xC40C, 0); };
    auto copy = [&](u32 src, u32 dst, u32 n) { M(0x2184, 0xFEED0000); M(0x2188, 0xFEED0000); M(0x230C, src - L); M(0x2310, dst - L); M(0x2314, n); M(0x2318, n); M(0x231C, n); M(0x2320, 1); M(0x2324, 0x101); M(0x2328, 0); }; // and one row the other way
    for (u32 k = 0; k < 400; k++) {
        const u32 kind = rnd() % 4, n = kind == 3 ? 128 * (1 + rnd() % 200) : 4096 * (1 + rnd() % 256); s32 by = 128 * (s32)(rnd() % (kind == 0 ? 8 : kind == 1 ? 1400 : 8000)); u32 s = 128 * (rnd() % ((N - n) / 128)), d = (u32)std::clamp<s32>((s32)s + (rnd() & 1 ? by : -by), 0, (s32)(N - n));
        if (kind == 3) copy(P + s, P + d, n); else move(P + s, P + d, n / 4096); memmove(&model[d], &model[s], n);
        if (rnd() % 8 == 0) { const u32 a = rnd() % (N - 64) & ~3u, v = rnd(); engine_write(P + a, v); st32(&model[a], v); } // the engine writes on a thread of its own: into a page that may be protected
        for (u32 j = 0; j < 3; j++) { const u32 at = (d + 128 * (rnd() % std::max(1u, n / 128))) % (N - 65536) & ~127u, x = rnd() % 64, y = rnd() % 64; use_tex(0, { .ea = P + at, .fmt = 0xA5, .w = 64, .h = 64, .pitch = 256 }); const auto o = sampled(0, (x + .5f) / 64, (y + .5f) / 64); const u8* q = &model[at + y * 256 + x * 4]; looks++; for (u32 c = 0; c < 4; c++) wrong += std::fabs(o[c] - q[(c + 1) % 4] / 255.f) > 1e-4f; }
    }
    check(!wrong, "textures in a pool that moves: %u of %u looks wrong", wrong, looks); guest_read(P, N); check(!memcmp(g_mem + P, model.data(), N), "a pool that moves: other bytes than the model");
}

static void depth_state() {
    Rt r; use_rt(r); clear_all(0, 0x80000000); load(constant_color(1, 1, 1, 1)); use_pass_vp({ { 0, 0 } }); M(DEPTH_TEST, 1); struct { u32 f; float z; bool draws; } c[] = { { 0x201, .4f, true }, { 0x201, .6f, false }, { 0x204, .6f, true }, { 0x204, .4f, false }, { 0x207, .9f, true }, { 0x200, .1f, false } }; for (auto& x : c) { M(DEPTH_FUNC, x.f); M(CLEAR_BUFFERS, 0xF0); rect(64, 64, 0, 0, 64, 64, x.z); check((px(A, 256, 3, 3) != 0) == x.draws, "depth function %X at %g", x.f, x.z); }
    M(DEPTH_FUNC, 0x203); M(DEPTH_WRITE, 1); M(CLEAR_DEPTH, 0xFFFFFF00); M(CLEAR_BUFFERS, 3); MF(VIEWPORT_OFFSET + 8, .1f); MF(VIEWPORT_SCALE + 8, .1f); rect(64, 64, 0, 0, 64, 64, .5f); u32 z = px(r.zeta, 256, 3, 3) >> 8; check(std::abs((int)z - (int)std::lround(.1 * 16777215)) <= 1, "depth range 0 to .2: %06X", z); use_rt(r);
    M(CLEAR_BUFFERS, 3); M(POLY_OFFSET_FILL, 1); MF(POLY_OFFSET_FACTOR, 0); MF(POLY_OFFSET_UNITS, 200); rect(64, 64, 0, 0, 64, 64, .25f); z = px(r.zeta, 256, 3, 3) >> 8; check(std::abs((int)z - (int)std::lround(.25 * 16777215) - 200) <= 2, "polygon offset of 200 steps: %d", (int)z - (int)std::lround(.25 * 16777215)); M(POLY_OFFSET_FILL, 0);
    M(CLEAR_BUFFERS, 0xF3); M(BOUNDS_TEST, 1); MF(BOUNDS_MIN, .1f); MF(BOUNDS_MAX, .9f); M(DEPTH_FUNC, 0x207); M(DEPTH_WRITE, 0); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 3, 3) == 0, "stored depth 1 is outside .1 to .9"); M(CLEAR_DEPTH, 0x80000000); M(CLEAR_BUFFERS, 3); rect(64, 64, 0, 0, 64, 64); check(px(A, 256, 3, 3) != 0, "stored depth .5 is inside"); M(BOUNDS_TEST, 0);
}

static void bench() {
    Rt r; r.w = 1280; r.h = 720; use_rt(r); clear_all(); u32 tex = T + 0x800000, fp = next_fp; FProgram p; p.op({ .op = 0x17, .half = 1, .a = fin(), .input = 4 }); p.op({ .op = 2, .half = 1, .a = fh(0), .b = fk(), .k = { 1, 1, 1, 1 } }); p.op({ .op = 4, .half = 1, .a = fh(0), .b = fk(), .c = fh(0), .k = { .1f, 0, 0, 0 } }); p.end(); const u32 progs = 64, texs = 64, meshes = 256;
    for (u32 i = 0; i < progs; i++) p.put(fp + i * 256); guest_write(tex, texs * 4096); for (u32 i = 0; i < texs * 1024; i++) st32(g_mem + tex + i * 4, i * 2654435761u); use_pass_vp({ { 0, 0 }, { 7, 8 } });
    u32 vb = VB + 0x400000; guest_write(vb, meshes * 4096); std::mt19937 g(1); for (u32 m = 0; m < meshes; m++) for (u32 v = 0; v < 100; v++) { u32 a = vb + m * 4096 + v * 20; for (u32 k = 0; k < 5; k++) put_f32(a + k * 4, (int)(g() % 2000) / 1000.f - 1); } u32 ib = VB + 0x3F0000; guest_write(ib, 600); for (u32 i = 0; i < 300; i++) st16(g_mem + ib + i * 2, (u16)(g() % 100)); M(INDEX_OFFSET, ib - L); M(INDEX_FORMAT, 0x10);
    const u32 N = 4000; u32 d0 = frame_stats.draws; double best = 1e9, gpu = 0; u64 words = 0; for (int round = 0; round < 12; round++) {
        backend_wait(); auto t0 = std::chrono::steady_clock::now(); clear_all(); words = 0; auto W = [&](u32 m, u32 v) { M(m, v); words++; };
        for (u32 d = 0; d < N; d++) { // what a typical draw changes: constants, fragment constants, buffers, textures
            W(CONST_LOAD, 0); for (u32 k = 0; k < 16; k++) W(CONST_DATA + k * 4, d + k); u32 f = fp + d % progs * 256; st32(g_mem + f + p.consts[0] * 16, d << 16); W(SHADER_PROGRAM, (f - L) | 1); W(SHADER_CONTROL, 0x400); u32 b = vb + d % meshes * 4096 - L; W(VTXBUF, b); W(VTXFMT, 2 | 3 << 4 | 20 << 8); W(VTXBUF + 32, b + 12); W(VTXFMT + 32, 2 | 2 << 4 | 20 << 8);
            for (u32 u = 0; u < 4; u++) use_tex(u, { .ea = tex + (d / 4 + u) % texs * 4096, .fmt = 0xA5, .w = 16, .h = 16, .pitch = 64 }), words += 9; W(BEGIN_END, 5); W(INDEX_BATCH, 255u << 24); W(INDEX_BATCH, 43u << 24 | 256); W(BEGIN_END, 0); }
        double cpu = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(); backend_wait(); gpu = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(); best = std::min(best, cpu); }
    printf("bench: %u draws, %.1f method words each, 300 indices, 4 texture units set, 1 sampled: %.2f us per draw on the queue thread, %.2f us until the GPU has finished; %llu write faults, %llu waits, %u draws counted\n", N, (double)words / N, best / N, gpu / N, stat_write_faults.load(), stat_waits, frame_stats.draws - d0);
}

static void no_program() { // memory that holds something else is told from a real program (fp_check)
    auto tells = [](std::vector<u32> w, u32 control) { std::vector<u8> b(w.size() * 4); for (size_t i = 0; i < w.size(); i++) { b[i * 4] = w[i] >> 8; b[i * 4 + 1] = (u8)w[i]; b[i * 4 + 2] = w[i] >> 24; b[i * 4 + 3] = w[i] >> 16; } try { FpInfo f = fp_scan(b.data(), (u32)b.size(), control); fp_check(b.data(), f, control); } catch (NoProgram&) { return true; } return false; };
    check(tells({ 0xAC3C205F, 0, 0, 0 }, 0), "the 16 bytes of 26 December 2026"); check(tells({ 0x01000100, 0, 0, 0 }, 0), "memory without an end"); check(!tells({ 0x01001E81, 0x1C9DC800, 0, 0 }, 0), "a real program: H0 = R0"); check(tells({ 0x3F001E81, 0x1C9DC800, 0, 0 }, 0), "opcode 3F"); check(!tells({ 0x01000001, 0x1C9DC800, 0, 0 }, 0), "a real program without an output");
}
// K3XPC's issue 3: a draw names memory that holds something else, and it passes for a program at first sight (it writes an output). Nothing may stop: that draw is left out, the next one is as if nothing had happened.
static void no_program_drawn() {
    Rt r; use_rt(r); clear_all(0xFF102030); use_pass_vp({ { 0, 0 } }); const u32 at = IO + 0x1C0000; auto use = [&](const FProgram& p) { FProgram(p).put(at); guest_tick++; M(SHADER_PROGRAM, (at - IO) | 2); M(SHADER_CONTROL, 0x440); }; auto now = [] { return px(A, 256, 9, 9); };
    FProgram bad; bad.op({ .op = 1, .half = 1, .a = fk(), .k = { 1, 0, 0, 1 }, .limit = { 6 } }); bad.op({ .op = 1, .half = 1, .a = fh(0) }); bad.op({ .op = 1, .half = 1, .a = fh(0) }); bad.end(); check(bad.code.size() == 64, "the test's program has %zu bytes", bad.code.size());
    use(bad); rect(64, 64, 0, 0, 64, 64); check(now() == 0xFF102030, "operand limit 6 drew %08X", now()); FProgram odd; odd.op({ .op = 0x2B, .a = fin() }); odd.end(); use(odd); rect(64, 64, 0, 0, 64, 64); check(now() == 0xFF102030, "opcode 2B drew %08X", now());
    use(constant_color(0, 1, 0, 1)); rect(64, 64, 0, 0, 64, 64); check(now() == 0xFF00FF00, "the program that came to the same address drew %08X", now());
    // Translatable, but not with this texture: found out only when the pipeline is made. The draws round it in the same batch have to come out.
    clear_all(0xFF102030); FProgram bias; bias.op({ .op = 0x31, .a = fk(), .b = fk(), .k = { .5f, .5f, .5f, 0 } }); bias.end(); guest_write(T, 64); st32(g_mem + T, 0x80000000); use(constant_color(1, 0, 0, 1)); rect(64, 64, 0, 0, 64, 32);
    use(bias); use_tex(0, { .ea = T, .fmt = 0xB0, .w = 1, .h = 1, .pitch = 64 }); /* TXB on a depth comparison */ rect(64, 64, 0, 0, 64, 64); const u32 half = now(), rest = px(A, 256, 9, 50); check(half == 0xFFFF0000 && rest == 0xFF102030, "round a pipeline that cannot be made: %08X %08X", half, rest); M(TEX + 12, 0);
    use(constant_color(0, 0, 1, 1)); rect(64, 64, 0, 0, 64, 64); check(now() == 0xFF0000FF, "the draw after it gave %08X", now());
    // Written while it is read: another thread puts program and rubbish there by turns
    FProgram good = constant_color(0, 1, 0, 1); while (good.code.size() < 64) good.code.push_back(0); std::vector<u8> junk[4]; u32 seed = 7; for (auto& j : junk) { j = bad.code; for (size_t i = &j - junk ? 16 : 0; i < 64; i++) if (&j - junk > 1) j[i] = (u8)((seed = seed * 1664525 + 1013904223) >> 24); } bad.put(at);
    std::atomic<bool> stop{ false }; std::atomic<u64> turns{ 0 }; std::thread w([&] { for (u32 i = 0; !stop; i++) { const auto& s = i & 1 ? good.code : junk[i / 2 % 4]; for (int q = 0; q < 64; q += 4) { *(volatile u32*)(g_mem + at + q) = *(const u32*)&s[q]; if (!(i * 7 + q & 28)) _mm_pause(); } turns++; } });
    u32 green = 0, left = 0, other = 0; for (int i = 0; i < 400; i++) { M(CLEAR_COLOR, 0xFF102030); M(CLEAR_BUFFERS, 0xF0); guest_tick++; M(SHADER_PROGRAM, (at - IO) | 2); rect(64, 64, 0, 0, 64, 64); const u32 c = now(); c == 0xFF00FF00 ? green++ : c == 0xFF102030 ? left++ : other++; } stop = true; w.join();
    printf("  written while read: %llu turns; 400 draws: %u drawn right, %u left out, %u with other constants\n", (unsigned long long)turns.load(), green, left, other); check(turns > 1000, "the other thread did not write");
    use(constant_color(1, 1, 1, 1)); rect(64, 64, 0, 0, 64, 64); check(now() == 0xFFFFFFFF, "the last draw gave %08X", now());
}
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0); std::string mode = argc > 1 && argv[1][0] != '-' ? argv[1] : "scenes"; VulkanOptions o; o.window = false; o.validate = mode != "bench"; o.load_programs = false; for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--no-validate")) o.validate = false; if (const char* s = getenv("KZ_SCALE")) o.height = 720 * atoi(s);
    host_init(); backend_start(o); reset_state();
    if (mode == "die") { // each of these must stop the program with a message; run.sh checks the exit code
        std::string n = argc > 2 ? argv[2] : ""; Rt r; use_rt(r); use_pass_vp({ { 0, 0 } }); load(constant_color(1, 1, 1, 1)); if (n == "method") M(0x1F90, 5); if (n == "class") M(0x2400, 1); if (n == "window-offset") { M(WINDOW_OFFSET, 1); rect(64, 64, 0, 0, 1, 1); } if (n == "format") { load(sample0()); use_tex(0, { .ea = T, .fmt = 0xAD, .w = 4, .h = 4, .pitch = 64 }); rect(64, 64, 0, 0, 1, 1); } if (n == "surface") { r.fmt = 9; use_rt(r); rect(64, 64, 0, 0, 1, 1); }
        printf("nothing stopped '%s'\n", n.c_str()); return 0;
    }
    if (mode == "programs") { int bad = program_tests(argc > 2 ? argv[2] : "gamedata/shaders/programs.bin", argc > 3 && argv[3][0] != '-' ? atoi(argv[3]) : ~0u); backend_wait(); vk_shutdown(); printf("%u validation errors\n", vk_errors.load());
#ifndef _WIN32
        fflush(nullptr); _exit(bad || vk_errors); // as at the end
#endif
        return bad || vk_errors; }
    if (mode == "bench") { bench(); vk_shutdown(); return 0; }
    static const std::pair<const char*, void (*)()> all[] = { { "clears", clears }, { "no program", no_program }, { "no program drawn", no_program_drawn }, { "depth bytes", depth_bytes }, { "interpolation", interpolation }, { "vertex formats", vertex_formats }, { "bad addresses", bad_addresses }, { "primitives", primitives }, { "blending", blending }, { "stencil", stencil }, { "depth state", depth_state }, { "textures", textures }, { "constants", constants }, { "targets", targets_ }, { "antialiasing", antialiasing }, { "surfaces", surfaces }, { "depth read", depth_read }, { "shared memory", shared_memory }, { "shared, other width", shared_widths }, { "shared, choice", shared_choice }, { "shared, at random", shared_random }, { "operand limits", operand_limits }, { "transfers", transfers }, { "pool moves", pool_moves } };
    for (auto [n, f] : all) { scene = n; u32 c = checks, b = failures; reset_state(); f(); printf("%-16s %3u checks, %u failed\n", n, checks - c, failures - b); }
    backend_wait(); vk_shutdown(); printf("%u checks, %u failures, %u validation errors\n", checks, failures, vk_errors.load());
#ifndef _WIN32
    fflush(nullptr); _exit(failures || vk_errors ? 1 : 0); // glibc would wait for ever for the threads that still sleep (see main.cpp)
#endif
    return failures || vk_errors ? 1 : 0;
}
