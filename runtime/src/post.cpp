// The engine's post effects (motion blur, depth of field, bloom, lens reflections, vignette, grain weight): its graph of SPU jobs goes to
// the GPU instead (gpu/post.cpp). What cannot be translated, and every frame while a capture is written, is left to the SPUs. docs/POST.md
#include "hle.h"
#include "runtime.h"
#include "gcm.h"
#include "spurs.h"
#include "rsx_backend.h"
#include "gpu/post.h"
#include "gpu/post_kz3_plan.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#include <string>
PPU_FUNC(sub_000622C0); PPU_FUNC(sub_00062070); PPU_FUNC(sub_000621A0); PPU_FUNC(sub_00061DF8); PPU_FUNC(sub_00061E20); PPU_FUNC(orig_0054CE18);
namespace rsx { extern std::atomic<bool> kz_bug_key; }

static int module_number(u32 ea) { // the program behind an SPU image: 13 for wws13
    struct Known { u32 ea; int n; }; static std::vector<Known> all; for (auto& k : all) if (k.ea == ea) return k.n;
    const kz::SpuProgram* p = kz::spu_find_program(P(ea & ~15u)); const int n = p && !strncmp(p->name, "wws", 3) ? atoi(p->name + 3) : -1; all.push_back({ ea, n }); return n;
}
static u32 enabled_node(u32 k, u32 mask) { // 0: this effect is off
    const u32 world = ld32(P(0xF29454)), node = ld32(P(ld32(P(world + 1784)) + k * 4)); return ld32(P(node + 40)) & mask && !(ld32(P(node + 44)) & mask) ? node : 0;
}
static u32 node_count() { return ld32(P(ld32(P(0xF29454)) + 1780)); }
static void unlock(PPUContext& ctx, u8* base, u32 graph) { ctx.r[3] = 3; ctx.r[4] = ld64(base + graph + 536); ctx.r[5] = 8; sub_00062070(ctx, base); } // the job that lets the command queue go on

// KZ_POST_CAPTURE=FROM,STEP,COUNT (flips): writes the memory before and after every node to build/runs/postcap/N.bin, for tests/post. Runs the nodes one by one on the SPUs.
static const char* capture = getenv("KZ_POST_CAPTURE"); static int cap_from, cap_step = 1, cap_count, cap_taken;
static void capture_frame(PPUContext& ctx, u8* base, u32 mask) {
    char n[96]; snprintf(n, sizeof n, "build/runs/postcap/%d.bin", cap_taken++); FILE* f = fopen(n, "wb"); if (!f) kz_fatal(nullptr, "cannot write %s", n); auto w32 = [&](u32 v) { fwrite(&v, 4, 1, f); }; auto mem = [&](u32 ea, u32 size) { w32('M'); w32(ea); w32(size); std::vector<u8> b(g_mem + ea, g_mem + ea + size); fwrite(b.data(), 1, size, f); }; // copied first: that fetches what the GPU still holds
    constexpr u32 LO = 0x219C0000, HI = 0x22000000; static std::vector<u8> was(HI - LO); mem(LO, HI - LO); memcpy(was.data(), g_mem + LO, HI - LO); w32('H'); w32(gcm_flips()); w32(mask); w32(node_count());
    for (u32 k = 0; k < node_count(); k++) {
        const u32 node = enabled_node(k, mask); if (!node) continue; const u32 nj = ld32(P(node + 28)), jobs = ld32(P(node + 32)); w32('N'); w32(node); fwrite(P(node), 1, 64, f);
        for (u32 j = 0; j < nj; j++) { const u64 e = ld64(P(jobs + j * 8)); const u32 len = (u32)(e >> 48 & 0xFFF), ea = (u32)e; w32('J'); w32(len); w32(ea); w32((u32)(e >> 32)); fwrite(P(ea), 1, len, f); }
        for (u32 j = 0; j < nj; j++) { const u64 e = ld64(P(jobs + j * 8)); const u32 ea = (u32)e, len = (u32)(e >> 48 & 0xFFF); for (u32 c = 0; c + 8 <= len; c += 8) { const u64 v = ld64(P(ea + c)); const u32 type = (u32)(v >> 41 & 7), at = (u32)v & ~15u, size = (u32)(v >> 50) * 16; if (type == 5) break; if (type != 2 || !size || !at) continue; w32('B'); w32(at); w32(size); fwrite(P(at), 1, size, f); } }
        st16(P(node), (u16)nj); ctx.r[3] = 3; ctx.r[4] = nj; sub_00061DF8(ctx, base); st8(P(node + 2), (u8)ctx.r[3]); st8(P(node + 3), 8);
        for (u32 j = 0; j < nj; j++) { ctx.r[3] = 3; ctx.r[4] = ld64(P(jobs + j * 8)); sub_00061E20(ctx, base); }
        ctx.r[3] = 3; ctx.r[4] = node; ctx.r[5] = 8; sub_000621A0(ctx, base);
        for (u64 t = gcm_time_ns(); ld16(P(node)) && gcm_time_ns() - t < 200000000;) SwitchToThread(); Sleep(2); // the last job's transfers
        for (u32 a = LO; a < HI;) { if (!memcmp(&was[a - LO], g_mem + a, 256)) { a += 256; continue; } u32 b = a; while (b < HI && memcmp(&was[b - LO], g_mem + b, 256)) b += 256; mem(a, b - a); memcpy(&was[a - LO], g_mem + a, b - a); a = b; }
    }
    w32('E'); fclose(f); kz_log("post effects: captured %s", n);
}

// 54CE18 (graph): waits for a free frame in the job queue, adds the jobs of every enabled node, then the one that unlocks the command queue.
// graph +228: which effects are on; +218: the last job. Nodes: *(F29454) + 6F4 {count, pointers}; node +1C number of jobs, +20 the jobs, +28 / +2C on with / off with these effects.
PPU_FUNC(sub_0054CE18) {
    static const bool off = [] { if (capture) sscanf(capture, "%d,%d,%d", &cap_from, &cap_step, &cap_count); const char* e = getenv("KZ_POST_GPU"), * g = getenv("KZ_GPU"); return (e && *e == '0') || (g && !strcmp(g, "null")); }();
    const u32 graph = (u32)ctx.r[3]; const u64 lr = ctx.lr, mask = ld32(P(graph + 552));
    if (capture && cap_taken < cap_count && gcm_flips() >= (u64)cap_from + cap_taken * cap_step) { rsx::post_forget(); ctx.r[3] = 3; sub_000622C0(ctx, base); capture_frame(ctx, base, (u32)mask); unlock(ctx, base, graph); ctx.lr = lr; return; }
    if (off || capture || rsx_capturing() || rsx::kz_bug_key) { rsx::post_forget(); return orig_0054CE18(ctx, base); }
    static rsx::PostPlan plan; plan.nodes.clear(); plan.params.clear(); plan.why.clear(); bool ok = true; for (u32 k = 0; k < node_count() && ok; k++) if (const u32 node = enabled_node(k, (u32)mask)) ok = rsx::post_parse(plan, node, module_number);
    if (!ok || plan.nodes.empty()) { static u32 n; if (!ok && (++n <= 5 || n % 1000 == 0)) kz_log("post effects: left to the SPUs, %s (time %u)", plan.why.c_str(), n); rsx::post_forget(); return orig_0054CE18(ctx, base); }
    rsx::post_submit(plan); if (rsx::post_check) return orig_0054CE18(ctx, base);
    ctx.r[3] = 3; sub_000622C0(ctx, base); unlock(ctx, base, graph); ctx.lr = lr;
}

#if KZ_GAME == 3
// ---- Killzone 3 1.14 (docs/POST_KZ3.md). 20C010 (graph): waits for a free frame in jm_post's queue (8B64C), swaps the buffers of two effects (world + 2D10 ff.), queues every
// enabled node (20BED4), then the job that unlocks the command queue (graph + 248, through 8AAB4 / 8AF7C). World: *(13BE454); nodes: world + 18D4 count, + 18D8 pointers.
// Node: +0 u16 jobs left (the SPUs count it down), +2 u8, +3 u8 8, +4 number of jobs, +8 the jobs (u64 each), +C on with / +10 off with these effects, +14 which word of
// the graph's masks (graph + 258 + 4 * n).
PPU_FUNC(orig_0020C010); PPU_FUNC(orig_0020BED4);
namespace {
enum { K3_ENGINE, K3_SKIP, K3_CAPTURE }; thread_local int k3_mode = K3_ENGINE;
// KZ_POST_CAPTURE=DIR[,LO,HI] (memory window in hex, default 21900000-22200000): whenever the file DIR/go appears ("COUNT STEP", default 1 1; it is renamed go.done),
// COUNT frames STEP walks apart are written to DIR/N.bin: that memory before the graph and what every node changed in it, with the nodes' job lists, for tests/post_kz3.
// The nodes of such a frame run one at a time on the SPUs.
const char* k3_capture = getenv("KZ_POST_CAPTURE"); std::string k3_dir; int k3_step = 1, k3_left, k3_wait, k3_taken; u32 k3_lo = 0x21900000, k3_hi = 0x22200000; FILE* k3_file; std::vector<u8> k3_was;
void k3_w32(u32 v) { fwrite(&v, 4, 1, k3_file); }
void k3_mem(u32 ea, u32 size) { k3_w32('M'); k3_w32(ea); k3_w32(size); std::vector<u8> b(g_mem + ea, g_mem + ea + size); fwrite(b.data(), 1, size, k3_file); }
void k3_changes() { for (u32 a = k3_lo; a < k3_hi;) { if (!memcmp(&k3_was[a - k3_lo], g_mem + a, 256)) { a += 256; continue; } u32 b = a; while (b < k3_hi && memcmp(&k3_was[b - k3_lo], g_mem + b, 256)) b += 256; k3_mem(a, b - a); memcpy(&k3_was[a - k3_lo], g_mem + a, b - a); a = b; } }
void k3_capture_node(PPUContext& ctx, u8* base, u32 node) {
    const u32 nj = ld32(P(node + 4)), jobs = ld32(P(node + 8)); k3_changes(); /* what the RSX or the engine wrote meanwhile belongs to no node */ k3_w32('N'); k3_w32(node); fwrite(P(node), 1, 32, k3_file); std::vector<u64> seen;
    for (u32 j = 0; j < nj; j++) { const u64 e = ld64(P(jobs + j * 8)); const u32 len = (u32)(e >> 48 & 0xFFF), ea = (u32)e; k3_w32('J'); k3_w32(len); k3_w32(ea); k3_w32((u32)(e >> 32)); fwrite(P(ea), 1, len, k3_file); }
    for (u32 j = 0; j < nj; j++) { const u64 e = ld64(P(jobs + j * 8)); const u32 ea = (u32)e, len = (u32)(e >> 48 & 0xFFF); // small buffers the lists name: parameters, transfer lists (the program too, once)
        for (u32 c = 0; c + 8 <= len; c += 8) { const u64 v = ld64(P(ea + c)); const u32 type = (u32)(v >> 41 & 7), at = (u32)v & ~15u, size = (u32)(v >> 50) * 16; if (type == 5) break; if (type != 2 || !size || !at || size > 0x8000) continue;
            const u64 key = (u64)at << 32 | size; if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue; seen.push_back(key); k3_w32('B'); k3_w32(at); k3_w32(size); fwrite(P(at), 1, size, k3_file);
            if ((v >> 37 & 15) == 7 && v >> 46 & 1) for (u32 i = 0; i + 8 <= size; i += 8) { const u32 n = ld32(P(at + i)) & 0x7FFF, a = ld32(P(at + i + 4)); const u64 k2 = (u64)a << 32 | n; if (!n || !a || std::find(seen.begin(), seen.end(), k2) != seen.end()) continue; seen.push_back(k2); k3_w32('B'); k3_w32(a); k3_w32(n); fwrite(P(a), 1, n, k3_file); } } } // what a list of parameters names
    const u64 lr = ctx.lr; ctx.r[3] = node; orig_0020BED4(ctx, base); ctx.lr = lr;
    u64 t = gcm_time_ns(); while (ld16(P(node)) && gcm_time_ns() - t < 2000000000ull) SwitchToThread(); if (ld16(P(node))) kz_log("post effects: capture: node %08X did not finish (%u jobs left)", node, ld16(P(node))); Sleep(3); // the last job's transfers
    k3_changes(); k3_w32('D'); k3_w32(node);
}
}
PPU_FUNC(sub_0020BED4) { // a node's jobs go to the queue
    if (k3_mode == K3_SKIP) return; if (k3_mode == K3_CAPTURE) return k3_capture_node(ctx, base, (u32)ctx.r[3]); return orig_0020BED4(ctx, base);
}
PPU_FUNC(sub_0020C010) {
    static const bool off = [] { if (k3_capture) { const char* c = strchr(k3_capture, ','); k3_dir.assign(k3_capture, c ? c - k3_capture : strlen(k3_capture)); if (c) sscanf(c + 1, "%x,%x", &k3_lo, &k3_hi); k3_was.resize(k3_hi - k3_lo); } const char* e = getenv("KZ_POST_GPU"), * g = getenv("KZ_GPU"); return (e && *e == '0') || (g && !strcmp(g, "null")); }();
    const u32 graph = (u32)ctx.r[3]; rsx::kz3_post_meter();
    if (k3_capture && !k3_left) { const std::string go = k3_dir + "/go"; if (GetFileAttributesA(go.c_str()) != INVALID_FILE_ATTRIBUTES) { k3_left = 1; k3_step = 1; if (FILE* f = fopen(go.c_str(), "r")) { fscanf(f, "%d %d", &k3_left, &k3_step); fclose(f); } MoveFileExA(go.c_str(), (go + ".done").c_str(), MOVEFILE_REPLACE_EXISTING); k3_wait = 0; } }
    if (k3_left && k3_wait-- <= 0) {
        rsx::kz3_post_forget(); k3_left--; k3_wait = k3_step - 1; char n[600]; snprintf(n, sizeof n, "%s/%d.bin", k3_dir.c_str(), k3_taken++); k3_file = fopen(n, "wb"); if (!k3_file) kz_fatal(nullptr, "cannot write %s", n);
        const u32 world = ld32(P(0x13BE454)); k3_w32('H'); k3_w32((u32)gcm_flips()); k3_w32(graph); k3_w32(world); fwrite(P(graph), 1, 0x280, k3_file); fwrite(P(world + 0x2D00), 1, 0x40, k3_file);
        k3_mem(k3_lo, k3_hi - k3_lo); memcpy(k3_was.data(), g_mem + k3_lo, k3_hi - k3_lo);
        k3_mode = K3_CAPTURE; orig_0020C010(ctx, base); k3_mode = K3_ENGINE; k3_w32('E'); fclose(k3_file); k3_file = nullptr; kz_log("post effects: captured %s (flip %llu)", n, (unsigned long long)gcm_flips()); return;
    }
    if (off || k3_capture || rsx_capturing() || rsx::kz_bug_key) { rsx::kz3_post_forget(); return orig_0020C010(ctx, base); } // a capture holds what memory would hold
    // the enabled nodes, as 20C010 chooses them, read back into operations over whole pictures
    static const bool stats = getenv("KZ_JOBSTATS") != nullptr; static const u32 refuse_every = getenv("KZ_POST_REFUSE") ? (u32)atoi(getenv("KZ_POST_REFUSE")) : 0; static u32 walks; static u64 spent; const u64 t0 = stats ? gcm_time_ns() : 0; walks++; // KZ_POST_REFUSE=N (tests): every Nth frame is left to the SPUs
    static kz3post::Plan plan; plan.nodes.clear(); plan.params.clear(); plan.why.clear(); bool ok = true; const u32 world = ld32(P(0x13BE454)), count = ld32(P(world + 0x18D4)), list = ld32(P(world + 0x18D8)); auto rd = [](u32 ea) { return ld32(g_mem + ea); };
    for (u32 k = 0; k < count && ok; k++) { const u32 node = ld32(P(list + k * 4)), mask = ld32(P(graph + 0x258 + ld32(P(node + 0x14)) * 4)); if (ld32(P(node + 0xC)) & mask && !(ld32(P(node + 0x10)) & mask)) ok = kz3post::parse(plan, node, rd, module_number); }
    if (static const bool show = getenv("KZ_POST_LIST") != nullptr; show && ok) { static u64 was; u64 h = 0; for (auto& n : plan.nodes) { h = h * 31 + n.prog * 7 + n.dst + n.flags; if (n.prog == kz3post::P_GRAIN) { u32 most = 0, sum = 0; for (u32 i = 0; i < 128 && n.param >= 0; i++) { sum += plan.params[n.param + i] & 255; most = (std::max)(most, plan.params[n.param + i] & 255); } static u32 said = ~0u; if (sum != said) { said = sum; kz_log("post effects: the scene's grain, 128 weights: sum %u, largest %u", sum, most); } } } if (h != was) { was = h; kz_log("post effects: the graph (flip %llu), masks %X %X", (unsigned long long)gcm_flips(), ld32(P(graph + 0x258)), ld32(P(graph + 0x25C))); // tests: what a frame is made of
        for (auto& n : plan.nodes) { std::string q; for (u32 i = 0; n.param >= 0 && i < n.nparam && i < (n.prog == kz3post::P_GRAIN ? 132u : 8u); i++) { char b[16]; snprintf(b, 16, " %08X", plan.params[n.param + i]); q += b; } kz_log("  wws%u flags %04X %08X %ux%u:%u <- %08X %ux%u, %08X %ux%u, %08X; picture %08X;%s", n.prog, n.flags, n.dst, n.w, n.h, n.bpp, n.in[0], n.iw[0], n.ih[0], n.in[1], n.iw[1], n.ih[1], n.in[2], n.pic, q.c_str()); } } }
    if (const u32 fx = rsx::post_off; ok && fx && !rsx::post_check) kz3post::switch_off(plan, fx); // GRAPHICS: effects the player does not want
    static std::vector<kz3post::Step> steps; steps.clear(); if (ok && !plan.nodes.empty()) ok = kz3post::steps(plan, 0, 0, steps, plan.why); // can the shaders do each of them?
    if (ok && refuse_every && walks % refuse_every == 0) { ok = false; plan.why = "KZ_POST_REFUSE"; }
    if (ok) ok = rsx::kz3_post_submit(plan, plan.why);
    if (stats) { spent += gcm_time_ns() - t0; if (walks % 2000 == 0) { kz_log("post effects: reading the graph takes %.0f us a frame (%zu nodes)", spent / 2000 / 1000.0, plan.nodes.size()); spent = 0; } }
    if (!ok) { static u32 n; static std::string last; if (plan.why != last || ++n % 1000 == 0) { last = plan.why; kz_log("post effects: left to the SPUs, %s (flip %llu)", plan.why.c_str(), (unsigned long long)gcm_flips()); } rsx::kz3_post_forget(); return orig_0020C010(ctx, base); }
    if (rsx::post_check) { orig_0020C010(ctx, base); rsx::kz3_post_metered(); return; } // the SPUs compute the frame too; gpu/post_kz3.cpp compares
    k3_mode = K3_SKIP; orig_0020C010(ctx, base); k3_mode = K3_ENGINE; // the wait for the queue, the swap of the buffers and the job that unlocks the command queue stay the engine's
}
#endif
