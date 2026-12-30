// Compares Killzone 3's post effects on the GPU (runtime/src/gpu/glsl/post_kz3_fx.comp and mlaa_kz3.comp, driven by runtime/src/gpu/post_kz3_plan.h: the
// parser, the steps and the command recording the port itself uses) with what the engine's SPU programs computed.
// NATIVE=1 (environment): FX.spv was made with -DNATIVE (the card's own arithmetic, cut off towards zero: only on cards that can)
//   gpu_post FX.spv MLAA.spv CAPTURE.. [-v] [-n NODE] [-x X Y] [--time N]
// CAPTURE: written by KZ_POST_CAPTURE (runtime/src/post.cpp): the memory before the graph and what every node changed. They hold game data: not part of the source.
// Every node is run alone on the memory as it was before it and its output picture compared; then the whole graph in one go, as in the game.
// -n NODE: only this node, with the first differences listed; -x X Y: what the node read and wrote at this pixel; --time N: GPU time of the whole graph.
// The summary has one line per program and variant: values compared, how many differ, and the GPU time of one node of that kind run alone (mean over the nodes;
// with --time N the quickest of N + 1 runs of each, which is steadier: a GPU that has little to do clocks down).
// SHARP_TEST=0|1 with SHARP_OUT=FILE (environment): ILRSharp is also run on a made-up small picture whose pixels name their column (0) or row (1), added to an
// empty output, and the output written to FILE: which pixel every output pixel took. tools/post_kz3/check_sharp.py compares that with the formula.
// Build: sh tests/post_kz3/build_post.sh (exe and SPIR-V in build/post_kz3).
#include <vulkan/vulkan.h>
#define NOMINMAX
#include <windows.h>
#undef far
#undef near
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "../../runtime/src/gpu/post_kz3_plan.h"
using namespace kz3post;
typedef uint8_t u8; typedef uint64_t u64;
#define VKC(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s failed: %d (line %d)\n", #x, r_, __LINE__); exit(2); } } while (0)

// ---- guest memory: 4 GB reserved, committed where a capture puts something
static u8* gm;
#ifndef _WIN32 // on the Steam Deck: the address space at once, the pages come when they are touched
#include <sys/mman.h>
static std::map<u32, bool> have; static bool reserve() { void* p = mmap(nullptr, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); gm = (u8*)p; return p != MAP_FAILED; }
static void commit(u32 a, u32 n) { for (u64 p = a & ~0xFFFFu; p < (u64)a + n; p += 0x10000) have[(u32)p] = true; }
static bool known(u32 a) { return have.count(a & ~0xFFFFu) != 0; }
#else
static bool reserve() { gm = (u8*)VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS); return gm != nullptr; }
static void commit(u32 a, u32 n) { static std::map<u32, bool> have; for (u64 p = a & ~0xFFFFu; p < (u64)a + n; p += 0x10000) if (!have[(u32)p]) { have[(u32)p] = true; if (!VirtualAlloc(gm + p, 0x10000, MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "no memory\n"); exit(2); } } }
static bool known(u32 a) { MEMORY_BASIC_INFORMATION i; return VirtualQuery(gm + a, &i, sizeof i) && i.State == MEM_COMMIT; }
#endif
static u32 rd(u32 a) { if (!known(a)) return 0; const u8* p = gm + a; return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static std::map<u32, int> modules; // image address -> NN of wwsNN (build/post_kz3/modules.txt, written by tools/post_kz3/cap.py from the EBOOT)
static int module_of(u32 ea) { auto i = modules.find(ea); return i == modules.end() ? -1 : i->second; }
static const char* const PROG[] = { "Zero", "GrainWeight", "Downsample", "Upsample", "Add", "Modulate", "MLAA", "Transpose", "Clamp", "Blend", "HBlur", "VBlur", "BloomCapture", "BloomIntegrate", "ILR", "ILRSharp", "Vignette", "MotionBlur", "DepthOfField", "DepthToFuzzy", "Unlock" };

// ---- Vulkan
static VkDevice dev; static VkPhysicalDevice phys; static VkPhysicalDeviceMemoryProperties memp; static VkQueue queue; static VkCommandBuffer cb; static VkFence fence; static VkPhysicalDeviceProperties props;
struct Buf { VkBuffer b; VkDeviceMemory m; void* map; u64 size; };
static Buf make_buf(u64 size, VkBufferUsageFlags use, bool host) {
    Buf r{}; r.size = size; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = size; bi.usage = use; VKC(vkCreateBuffer(dev, &bi, nullptr, &r.b));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, r.b, &mr); const VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    u32 t = 0; for (; t < memp.memoryTypeCount; t++) if ((mr.memoryTypeBits >> t & 1) && (memp.memoryTypes[t].propertyFlags & want) == want) break; if (t == memp.memoryTypeCount) { fprintf(stderr, "no memory type\n"); exit(2); }
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = mr.size; ai.memoryTypeIndex = t; VKC(vkAllocateMemory(dev, &ai, nullptr, &r.m)); VKC(vkBindBufferMemory(dev, r.b, r.m, 0)); if (host) VKC(vkMapMemory(dev, r.m, 0, size, 0, &r.map)); return r;
}
static std::vector<u8> read_file(const char* p) { FILE* f = fopen(p, "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", p); exit(2); } std::vector<u8> v; _fseeki64(f, 0, SEEK_END); v.resize((size_t)_ftelli64(f)); rewind(f); if (fread(v.data(), 1, v.size(), f) != v.size()) exit(2); fclose(f); return v; }
static void begin() { VkCommandBufferBeginInfo i{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; VKC(vkBeginCommandBuffer(cb, &i)); }
static void submit() { VKC(vkEndCommandBuffer(cb)); VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb; VKC(vkQueueSubmit(queue, 1, &si, fence)); VKC(vkWaitForFences(dev, 1, &fence, VK_TRUE, ~0ull)); VKC(vkResetFences(dev, 1, &fence)); }

static const u32 FRAME_PX = 1280 * 768, PARAMS = 64 << 10;
static u32 base, area; static Buf mirror, stage, mbuf[7]; static Gpu gpu;
// the window as the capture has it (bytes) -> the mirror (words), with the plan's parameters behind it
static void upload(const std::vector<u8>& mem, u32 lo, const Plan& p) {
    u32* d = (u32*)stage.map; memset(d, 0, area + PARAMS); for (size_t k = 0; k + 4 <= mem.size(); k += 4) d[(lo - base + k) / 4] = (u32)mem[k] << 24 | mem[k + 1] << 16 | mem[k + 2] << 8 | mem[k + 3];
    if (p.params.size() * 4 > PARAMS) { fprintf(stderr, "too many parameters\n"); exit(2); } memcpy((u8*)d + area, p.params.data(), p.params.size() * 4);
    VkBufferCopy c{ 0, 0, area + PARAMS }; vkCmdCopyBuffer(cb, stage.b, mirror.b, 1, &c); for (int k = 0; k < 7; k++) if (k != 3 && k != 4) vkCmdFillBuffer(cb, mbuf[k].b, 0, VK_WHOLE_SIZE, 0xCDCDCDCDu);
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
}
static void download(std::vector<u8>& mem, u32 lo) { // after submit(): the mirror -> bytes
    const u32* d = (const u32*)stage.map; for (size_t k = 0; k + 4 <= mem.size(); k += 4) { const u32 v = d[(lo - base + k) / 4]; mem[k] = v >> 24; mem[k + 1] = v >> 16; mem[k + 2] = v >> 8; mem[k + 3] = (u8)v; }
}
static void fetch() { VkBufferCopy c{ 0, 0, area }; vkCmdCopyBuffer(cb, mirror.b, stage.b, 1, &c); barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); }

struct Stat { u64 parts = 0, off = 0, far = 0, high = 0, nodes = 0, outside = 0; u32 worst = 0; double ms = 0; };
static std::map<std::string, Stat> stats; static bool verbose; static const bool native = getenv("NATIVE") != nullptr; static int only = -1, px = -1, py = -1;
// the picture at ea (row length ds bytes, w x h pixels of bpp bytes) in got and want, both starting at lo
static Stat compare(const std::string& name, const std::vector<u8>& got, const std::vector<u8>& want, u32 lo, u32 ea, u32 ds, u32 w, u32 h, u32 bpp, int file, int index, bool list) {
    Stat one; u32 wx = 0, wy = 0, wc = 0, wg = 0, ww = 0; int listed = 0;
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) for (u32 c = 0; c < 4; c++) {
        const size_t k = ea - lo + (size_t)y * ds + x * bpp + c * (bpp / 4); const u32 a = bpp == 8 ? got[k] << 8 | got[k + 1] : got[k], b = bpp == 8 ? want[k] << 8 | want[k + 1] : want[k], d = a > b ? a - b : b - a;
        one.parts++; one.off += d != 0; one.high += a > b; one.far += d > 1; if (d > one.worst) { one.worst = d; wx = x; wy = y; wc = c; wg = a; ww = b; }
        if (d && list && listed++ < 24) printf("      x %u y %u channel %u: %u, should be %u\n", x, y, c, a, b); }
    if (verbose || one.off || list) printf("  %d.%02d %-24s %ux%u off %7.4f%%  by more than 1: %llu  worst %u at x %u y %u channel %u: %u, should be %u\n", file, index, name.c_str(), w, h, 100.0 * one.off / one.parts, (unsigned long long)one.far, one.worst, wx, wy, wc, wg, ww);
    Stat& s = stats[name]; s.parts += one.parts; s.off += one.off; s.far += one.far; s.high += one.high; s.worst = std::max(s.worst, one.worst); s.nodes++; return one;
}
static std::string name_of(const Node& n) { char b[64]; snprintf(b, sizeof b, "%s %X%s", n.prog >= 24 && n.prog <= 44 ? PROG[n.prog - 24] : "?", n.flags >> 8, n.bpp == 8 ? " 64" : ""); return b; }

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: gpu_post FX.spv MLAA.spv CAPTURE.. [-v] [-n NODE] [-x X Y] [--time N]\n"); return 1; }
    if (!reserve()) return 2;
    { FILE* f = fopen("build/post_kz3/modules.txt", "r"); if (!f) { fprintf(stderr, "build/post_kz3/modules.txt is missing: run tools/post_kz3/cap.py on a capture once\n"); return 2; } unsigned a; char n[32]; while (fscanf(f, "%x %31s", &a, n) == 2) modules[a] = atoi(n + 3); fclose(f); }
    std::vector<u8> fx = read_file(argv[1]), ml = read_file(argv[2]); std::vector<const char*> files; int reps = 0;
    for (int a = 3; a < argc; a++) { if (!strcmp(argv[a], "-v")) verbose = true; else if (!strcmp(argv[a], "-n") && a + 1 < argc) only = atoi(argv[++a]); else if (!strcmp(argv[a], "-x") && a + 2 < argc) { px = atoi(argv[a + 1]); py = atoi(argv[a + 2]); a += 2; } else if (!strcmp(argv[a], "--time") && a + 1 < argc) reps = atoi(argv[++a]); else files.push_back(argv[a]); }

    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; app.apiVersion = VK_API_VERSION_1_1; VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ici.pApplicationInfo = &app; VkInstance inst; VKC(vkCreateInstance(&ici, nullptr, &inst));
    u32 n = 0; vkEnumeratePhysicalDevices(inst, &n, nullptr); std::vector<VkPhysicalDevice> pds(n); vkEnumeratePhysicalDevices(inst, &n, pds.data()); phys = pds[0];
    for (auto p : pds) { VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(p, &pr); if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { phys = p; break; } }
    vkGetPhysicalDeviceProperties(phys, &props); vkGetPhysicalDeviceMemoryProperties(phys, &memp);
    u32 qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr); std::vector<VkQueueFamilyProperties> qf(qn); vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data()); u32 qi = 0; for (; qi < qn; qi++) if ((qf[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qf[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
    float prio = 1; VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }; qci.queueFamilyIndex = qi; qci.queueCount = 1; qci.pQueuePriorities = &prio; VkPhysicalDeviceFeatures feat{}; feat.shaderInt64 = VK_TRUE;
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO }; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.pEnabledFeatures = &feat; const char* const controls = VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME; if (native) { dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = &controls; } /* FX.spv made with -DNATIVE */ VKC(vkCreateDevice(phys, &dci, nullptr, &dev)); vkGetDeviceQueue(dev, qi, 0, &queue);
    VkCommandPoolCreateInfo cpo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; cpo.queueFamilyIndex = qi; cpo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cpool; VKC(vkCreateCommandPool(dev, &cpo, nullptr, &cpool));
    VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; cai.commandPool = cpool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1; VKC(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VKC(vkCreateFence(dev, &fci, nullptr, &fence));
    VkQueryPoolCreateInfo qpi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; qpi.queryType = VK_QUERY_TYPE_TIMESTAMP; qpi.queryCount = 2; VkQueryPool qp; VKC(vkCreateQueryPool(dev, &qpi, nullptr, &qp));
    // one set for both shaders, as in the port
    VkDescriptorSetLayoutBinding lb[10]; for (u32 k = 0; k < 8; k++) lb[k] = { k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; lb[8] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; lb[9] = { 9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; // 8, 9: the port's pictures, not used here
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; li.bindingCount = 10; li.pBindings = lb; VkDescriptorSetLayout sl; VKC(vkCreateDescriptorSetLayout(dev, &li, nullptr, &sl));
    VkPushConstantRange pcr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push) }; VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pli.setLayoutCount = 1; pli.pSetLayouts = &sl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pcr; VKC(vkCreatePipelineLayout(dev, &pli, nullptr, &gpu.layout));
    VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 } }; VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dpi.maxSets = 1; dpi.poolSizeCount = 3; dpi.pPoolSizes = ps; VkDescriptorPool dp; VKC(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; dai.descriptorPool = dp; dai.descriptorSetCount = 1; dai.pSetLayouts = &sl; VKC(vkAllocateDescriptorSets(dev, &dai, &gpu.set));
    static VkPipeline pipes[OPS]; VkShaderModule sm, mm; VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; smi.codeSize = fx.size(); smi.pCode = (const u32*)fx.data(); VKC(vkCreateShaderModule(dev, &smi, nullptr, &sm)); smi.codeSize = ml.size(); smi.pCode = (const u32*)ml.data(); VKC(vkCreateShaderModule(dev, &smi, nullptr, &mm));
    for (s32 k = 0; k < OPS; k++) { VkSpecializationMapEntry e{ 0, 0, 4 }; VkSpecializationInfo si{ 1, &e, 4, &k }; VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO }; ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = sm; ci.stage.pName = "main"; ci.stage.pSpecializationInfo = &si; ci.layout = gpu.layout; VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipes[k])); }
    { VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO }; ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = mm; ci.stage.pName = "main"; const s32 one = 1; VkSpecializationMapEntry e{ 1, 0, 4 }; VkSpecializationInfo si{ 1, &e, 4, &one }; ci.stage.pSpecializationInfo = &si; ci.layout = gpu.layout; // SPARSE, as the port
      VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &gpu.mlaa)); }
    gpu.pipes = pipes; fprintf(stderr, "%s\n", props.deviceName);

    int nfiles = 0, refused = 0;
    for (const char* file : files) {
        std::vector<u8> d = read_file(file); size_t p = 0; auto w = [&] { u32 v; memcpy(&v, &d[p], 4); p += 4; return v; };
        struct Cap { u32 node; std::vector<u8> before, after; }; std::vector<Cap> nodes; std::vector<u8> mem, first; u32 lo = 0, jobs = 0, node = 0; bool in_node = false;
        for (bool end = false; !end;) switch (w()) {
        case 'H': w(); w(); w(); p += 0x280 + 0x40; break;
        case 'M': { const u32 ea = w(), n = w(); if (mem.empty()) { lo = ea; mem.assign(&d[p], &d[p] + n); first = mem; } else memcpy(&mem[ea - lo], &d[p], n); p += n; break; }
        case 'N': node = w(); commit(node, 32); memcpy(gm + node, &d[p], 32); p += 32; jobs = 0; nodes.push_back({ node, mem, {} }); in_node = true; break;
        case 'J': { const u32 n = w(), ea = w(), hi = w(), list = rd(node + 8); commit(ea, n); memcpy(gm + ea, &d[p], n); p += n; commit(list + jobs * 8, 8); const u32 e[2] = { _byteswap_ulong(hi), _byteswap_ulong(ea) }; memcpy(gm + list + jobs * 8, e, 8); jobs++; break; }
        case 'B': { const u32 ea = w(), n = w(); commit(ea, n); memcpy(gm + ea, &d[p], n); p += n; break; }
        case 'D': w(); nodes.back().after = mem; in_node = false; break;
        case 'E': end = true; break;
        default: fprintf(stderr, "%s is damaged\n", file); return 1; }
        (void)in_node;
        if (!mirror.b) { // the mirror: the capture's window
            base = lo & ~0xFFFFu; area = ((lo + (u32)mem.size() - base) + 0xFFFFu) & ~0xFFFFu; const VkBufferUsageFlags use = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
            mirror = make_buf(area + PARAMS, use, false); stage = make_buf(area + PARAMS, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
            const u64 sizes[7] = { FRAME_PX * 4ull, mlaa_lists_size(1280, 768), FRAME_PX * 4ull, 256, 256, mlaa_runs_size(1280, 768), mlaa_corner_size(1280, 768) }; for (int k = 0; k < 7; k++) mbuf[k] = make_buf(sizes[k], use, false);
            VkDescriptorBufferInfo bi[8]; VkWriteDescriptorSet wr[8]; for (u32 k = 0; k < 8; k++) { bi[k] = { k == 7 ? mirror.b : mbuf[k].b, 0, VK_WHOLE_SIZE }; wr[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; wr[k].dstSet = gpu.set; wr[k].dstBinding = k; wr[k].descriptorCount = 1; wr[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[k].pBufferInfo = &bi[k]; }
            vkUpdateDescriptorSets(dev, 8, wr, 0, nullptr); gpu.mirror = mirror.b; gpu.scene = mbuf[0].b; gpu.result = mbuf[2].b; gpu.corner = mbuf[6].b;
        } else if (base != (lo & ~0xFFFFu) || lo + mem.size() > base + area) { fprintf(stderr, "%s has another window\n", file); return 1; }
        // every node alone
        Plan all; bool whole = true;
        for (size_t k = 0; k < nodes.size();) {
            Plan one; size_t cnt = 1; bool ok = parse(one, nodes[k].node, rd, module_of); if (ok && one.nodes[0].prog == P_TRANSPOSE) for (; cnt < 4 && k + cnt < nodes.size() && ok; cnt++) ok = parse(one, nodes[k + cnt].node, rd, module_of);
            if (ok && native && !tables(one)) { fprintf(stderr, "no table\n"); return 1; } std::vector<Step> st; std::string why; if (ok) { for (size_t i = 0; i < cnt; i++) parse(all, nodes[k + i].node, rd, module_of); ok = steps(one, base, area / 4, st, why); } else why = one.why;
            if (!ok) { if (only < 0 || only == (int)k) printf("  %d.%02d refused: %s\n", nfiles, (int)k, why.c_str()); refused++; whole = false; k += cnt; continue; }
            if (only >= 0 && only != (int)k) { k += cnt; continue; }
            const Node& nd = one.nodes[0]; const std::vector<u8>& want = nodes[k + cnt - 1].after; std::vector<u8> got = nodes[k].before;
            begin(); upload(nodes[k].before, lo, one); vkCmdResetQueryPool(cb, qp, 0, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0); record(cb, st, 0, st.size(), gpu); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1); fetch(); submit(); download(got, lo);
            double node_ms = 0; for (int r = 0; r <= reps; r++) { u64 ts[2]; VKC(vkGetQueryPoolResults(dev, qp, 0, 2, 16, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT)); const double t = (ts[1] - ts[0]) * (double)props.limits.timestampPeriod * 1e-6; node_ms = r ? std::min(node_ms, t) : t; // --time N: the quickest of N + 1 runs
                if (r < reps) { begin(); upload(nodes[k].before, lo, one); vkCmdResetQueryPool(cb, qp, 0, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0); record(cb, st, 0, st.size(), gpu); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1); submit(); } }
            u32 h = nd.h; if (nd.prog == P_TRANSPOSE) h = 720; // the SPUs' transpose works on 768 rows; the picture has 720
            const std::string name = nd.prog == P_TRANSPOSE ? "MLAA (4 nodes)" : name_of(nd); compare(name, got, want, lo, nd.dst, nd.ds, nd.w, h, nd.bpp, nfiles, (int)k, only >= 0); stats[name].ms += node_ms;
            if (nd.prog == P_TRANSPOSE) { Stat rgb; for (u32 i = 0; i < 1280 * 720; i++) { const size_t q = nd.dst - lo + (size_t)i * 4; rgb.parts++; rgb.off += memcmp(&got[q + 1], &want[q + 1], 3) != 0; } if (verbose || only >= 0) printf("        colour differs in %llu of %llu pixels\n", (unsigned long long)rgb.off, (unsigned long long)rgb.parts); stats[name].outside += rgb.off; }
            else { u64 out = 0; for (size_t i = 0; i < want.size(); i++) { const u32 ea = lo + (u32)i; if (ea >= nd.dst && ea < nd.dst + nd.ds * nd.h && (ea - nd.dst) % nd.ds < nd.w * nd.bpp) continue; out += want[i] != nodes[k].before[i]; } if (out) { printf("  %d.%02d %s: the SPUs changed %llu bytes outside the picture\n", nfiles, (int)k, name.c_str(), (unsigned long long)out); stats[name].outside += out; } }
            if (const char* t = getenv("SHARP_TEST"); t && nd.prog == P_ILRSHARP) { // a picture whose pixels name their column (0) or row (1), added to nothing: written to SHARP_OUT
                std::vector<u8> b2 = nodes[k].before; const int which = atoi(t);
                for (u32 y = 0; y < 90; y++) for (u32 x = 0; x < 160; x++) { const u32 v = which ? y : x, a = v / 20, b = v % 20; u8* q = &b2[nd.pic - lo + y * 0x280 + x * 4]; q[0] = 0; q[1] = (u8)((a * 256 + 49) / 50); q[2] = (u8)((b * 256 + 19) / 20); q[3] = 0; }
                for (u32 y = 0; y < nd.h; y++) memset(&b2[nd.dst - lo + y * nd.ds], 0, nd.w * 4);
                std::vector<u8> g2 = b2; begin(); upload(b2, lo, one); record(cb, st, 0, st.size(), gpu); fetch(); submit(); download(g2, lo);
                FILE* f = fopen(getenv("SHARP_OUT"), "wb"); for (u32 y = 0; y < nd.h; y++) fwrite(&g2[nd.dst - lo + y * nd.ds], 1, nd.w * 4, f); fclose(f); }
            if (px >= 0 && only >= 0) { auto show = [&](const char* what, const std::vector<u8>& m, u32 ea, u32 pitch, u32 bpp, int x, int y) { if (!ea) return; printf("      %s at x %d y %d:", what, x, y); for (u32 c = 0; c < bpp; c++) printf(" %02X", m[ea - lo + y * pitch + x * bpp + c]); printf("\n"); };
                show("output (GPU)", got, nd.dst, nd.ds, nd.bpp, px, py); show("output (SPU)", want, nd.dst, nd.ds, nd.bpp, px, py); show("output before", nodes[k].before, nd.dst, nd.ds, nd.bpp, px, py);
                for (int i = 0; i < 2; i++) if (nd.in[i]) { const int sx = px * (int)nd.iw[i] / (int)nd.w, sy = py * (int)nd.ih[i] / (int)nd.h; for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) if (sx + dx >= 0 && sy + dy >= 0 && sx + dx < (int)nd.iw[i] && sy + dy < (int)nd.ih[i]) show(i ? "input 2" : "input 1", nodes[k].before, nd.in[i], nd.is[i], nd.ibpp[i], sx + dx, sy + dy); }
                if (nd.param >= 0) { printf("      parameters:"); for (u32 i = 0; i < nd.nparam && i < 16; i++) printf(" %08X", (unsigned)_byteswap_ulong(one.params[nd.param + i])); printf("\n"); } }
            k += cnt;
        }
        // the whole graph in one go, as in the game: the frame and the small picture the last draws use count, and every picture as it was left
        if (verbose) { std::vector<Range> made; for (size_t i = 0; i < all.nodes.size(); i++) { const Node& n = all.nodes[i]; for (int k = 0; k < 2; k++) { if (!n.in[k]) continue; const u32 size = n.is[k] * n.ih[k]; bool ours = false; for (auto& r : made) ours |= r.hits(n.in[k], size); if (!ours) printf("  %d node %zu (%s) reads %08X (%ux%u, %u bytes a pixel, rows of %X) that no node before it made\n", nfiles, i, name_of(n).c_str(), n.in[k], n.iw[k], n.ih[k], n.ibpp[k], n.is[k]); }
            if (n.in[2] && n.prog != P_ZERO) { bool ours = false; for (auto& r : made) ours |= r.hits(n.dst, n.ds * n.h); if (!ours) printf("  %d node %zu (%s) reads its output %08X that no node before it made\n", nfiles, i, name_of(n).c_str(), n.dst); } if (n.pic) { bool ours = false; for (auto& r : made) ours |= r.hits(n.pic, n.pic_size); if (!ours) printf("  %d node %zu reads the picture %08X that no node before it made\n", nfiles, i, n.pic); }
            made.push_back({ n.dst, n.dst + n.ds * n.h }); } }
        if (whole && only < 0) {
            if (native && !tables(all)) { fprintf(stderr, "no table\n"); return 1; } std::vector<Step> st; std::string why; if (!steps(all, base, area / 4, st, why)) { printf("  %d refused as a whole: %s\n", nfiles, why.c_str()); refused++; }
            else { std::vector<u8> got = first; const std::vector<u8>& want = nodes.back().after; u32 waits = 0; for (auto& s : st) waits += s.wait;
                begin(); upload(first, lo, all); vkCmdResetQueryPool(cb, qp, 0, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0); record(cb, st, 0, st.size(), gpu); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1); fetch(); submit(); download(got, lo);
                std::vector<double> t; for (int r = 0; r <= reps; r++) { u64 ts[2]; VKC(vkGetQueryPoolResults(dev, qp, 0, 2, 16, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT)); t.push_back((ts[1] - ts[0]) * (double)props.limits.timestampPeriod * 1e-6); if (r < reps) { begin(); upload(first, lo, all); vkCmdResetQueryPool(cb, qp, 0, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0); record(cb, st, 0, st.size(), gpu); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1); submit(); } }
                std::sort(t.begin(), t.end()); printf("  %d whole graph: %zu nodes, %zu steps (%u wait for an earlier one), GPU %.3f ms (median of %zu)\n", nfiles, all.nodes.size(), st.size(), waits, t[t.size() / 2], t.size());
                for (auto it = all.nodes.rbegin(); it != all.nodes.rend(); ++it) { if (it->prog == P_UPSAMPLE && it->w == 1280) compare("WHOLE: the frame", got, want, lo, it->dst, it->ds, it->w, it->h, 4, nfiles, 99, false); if (it->prog == P_GRAIN) compare("WHOLE: grain and reflections", got, want, lo, it->dst, it->ds, it->w, it->h, 4, nfiles, 99, false); }
                u64 off = 0; for (size_t i = 0; i < want.size(); i++) off += got[i] != want[i]; printf("  %d whole graph: %llu of %zu bytes of the window differ\n", nfiles, (unsigned long long)off, want.size());
                if (const char* d = getenv("GPU_POST_DUMP")) { char n[600]; snprintf(n, sizeof n, "%s/%d.bin", d, nfiles); if (FILE* f = fopen(n, "wb")) { fwrite(got.data(), 1, got.size(), f); fclose(f); } } // what the GPU left in the window, to compare two versions of the shaders byte for byte
                if (verbose) { // where: stretches of memory with differences (gaps under 64 KiB joined) and the last node that wrote there
                    for (size_t i = 0; i < want.size();) { if (got[i] == want[i]) { i++; continue; } size_t e = i, last = i; u64 cnt = 0; for (; e < want.size() && e - last < 0x10000; e++) if (got[e] != want[e]) { last = e; cnt++; }
                        const u32 a = lo + (u32)i, z = lo + (u32)last + 1; int who = -1; for (size_t q = 0; q < all.nodes.size(); q++) { const Node& n = all.nodes[q]; if (a < n.dst + n.ds * n.h && n.dst < z) who = (int)q; }
                        printf("      %08X..%08X: %llu bytes differ; last written by node %d (%s)\n", a, z, (unsigned long long)cnt, who, who >= 0 ? name_of(all.nodes[who]).c_str() : "none"); i = last + 1; } } }
        }
        nfiles++;
    }
    for (auto& [n, s] : stats) printf("%-30s %3llu nodes %11llu values, %8.4f%% off by one, %llu further off, worst %u, too high %.0f%%, %.3f ms%s\n", n.c_str(), (unsigned long long)s.nodes, (unsigned long long)s.parts, 100.0 * (s.off - s.far) / s.parts, (unsigned long long)s.far, s.worst, s.off ? 100.0 * s.high / s.off : 0.0, s.nodes ? s.ms / s.nodes : 0.0, s.outside ? (n[0] == 'M' ? " (colour pixels that differ: " + std::to_string(s.outside) + ")" : " (SPU bytes outside: " + std::to_string(s.outside) + ")").c_str() : "");
    printf("%d captures, %d nodes refused\n", nfiles, refused); return refused ? 1 : 0;
}
