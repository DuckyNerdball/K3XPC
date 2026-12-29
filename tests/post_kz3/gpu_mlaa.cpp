// Runs the GPU MLAA (runtime/src/gpu/glsl/mlaa_kz3.comp, compiled to SPIR-V: SHADER=runtime/src/gpu/glsl/mlaa_kz3.comp sh tests/post_kz3/build_gpu.sh;
// tools/post_kz3/mlaa_kz3.comp is the shader of 20 Dec 2026, which goes with --old) on a picture with the dispatch sequence of the port
// (runtime/src/gpu/post_kz3.cpp; the sequence is plan() below and the shader's header, docs/POST_KZ3.md "MLAA on the GPU").
// Test only: checks the shader against tools/post_kz3/mlaa_ref.py and the SPU harness (tools/post_kz3/check_gpu.py), and times it.
//   gpu_mlaa SPV IN OUT                 IN: 1280x720 pixels, bytes A,R,G,B (build/runs/k3p/dump/scene.N); OUT: the result, same layout
//   gpu_mlaa SPV IN OUT W H             IN scaled to W x H by nearest neighbour first (OUT is W x H)
//   gpu_mlaa SPV IN - W H --time [N]    no output; runs N times (default 20) and prints the median GPU time of each dispatch
//   --steps K                           runs only the first K dispatches (e.g. pass 1's result)
//   --sparse                            the shader's SPARSE form (what the port runs), which leaves its result in binding 2
//   --old                               SPV is the shader as it was before the masks (tests: the same bytes must come out of both)
// IN may also be W x H pixels already (a frame of the game at its internal resolution).
// Build: sh tests/post_kz3/build_gpu.sh (exe and SPIR-V in build/post_kz3).
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define VKC(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s failed: %d (line %d)\n", #x, r_, __LINE__); exit(2); } } while (0)

struct Step { uint32_t stage, gx, gy; const char* name; int list = -1, with = -1; }; // list: its dispatch is in the shader's list n (gx, gy unused); with: another step that runs beside it, no barrier between
// The dispatch sequence and the buffers, as the shader's header gives them. Bindings 3 and 4 belong to post_kz3.cpp (effects
// picture, final picture): small dummies here.
static bool sparse; static bool before_masks;                                  // --old: the dispatch of the shader before 21 Dec 2026 (a thread per position in the run stages), to compare with
static std::vector<Step> plan(uint32_t W, uint32_t H, std::vector<uint64_t>& sizes) {
    const uint64_t px = (uint64_t)W * H * 4;
    const uint64_t big = (W > H ? W : H) + 1;
    const uint32_t w1 = (H + 31) / 32, w2 = (W + 31) / 32;   // words of 32 positions a column (pass 1) and a row (pass 2)
    sizes = { px, px, px, 256, 256, px * 2 + 16ull * ((uint64_t)W * w1 + (uint64_t)H * w2), (4 * big + 20) * 4 }; if (sparse) sizes[1] += big * 4;   // 0 scene, 1 result, 2 work, 3/4 not ours, 5 runs and masks, 6 corner
    if (sparse) return { { 0, w2, w1, "flags" }, { 5, (W + H + 63) / 64, 1, "corners" , -1, 1 }, { 6, (W * w1 + 63) / 64, 1, "pass 1 list" }, { 1, 0, 0, "pass 1 runs", 0, 1 }, { 8, (W * w1 + 63) / 64, 1, "pass 1 chains" }, { 2, 0, 0, "pass 1 apply", 1, 1 }, { 7, (H * w2 + 63) / 64, 1, "pass 2 list" },
        { 3, 0, 0, "pass 2 runs", 2, 1 }, { 9, (H * w2 + 63) / 64, 1, "pass 2 chains" }, { 4, 0, 0, "pass 2 apply", 3 } };
    const uint32_t R = 16;                                // CHUNK in the shader
    return {
        { 0, (W + 31) / 32, (H + 31) / 32, "flags" },
        before_masks ? Step{ 1, (H + 63) / 64, W, "pass 1 runs" } : Step{ 1, (W * w1 + 63) / 64, 1, "pass 1 runs" },
        { 2, (H + 63) / 64, (W + R - 1) / R, "pass 1 apply" },
        before_masks ? Step{ 3, (W + 63) / 64, H, "pass 2 runs" } : Step{ 3, (H * w2 + 63) / 64, 1, "pass 2 runs" },
        { 4, (W + 63) / 64, (H + R - 1) / R, "pass 2 apply" },
    };
}

static VkDevice dev; static VkPhysicalDevice phys; static VkPhysicalDeviceMemoryProperties memp;
struct Buf { VkBuffer b; VkDeviceMemory m; void* map; uint64_t size; };
static Buf make_buf(uint64_t size, VkBufferUsageFlags use, bool host) {
    Buf r{}; r.size = size;
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = size; bi.usage = use; VKC(vkCreateBuffer(dev, &bi, nullptr, &r.b));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, r.b, &mr);
    const VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t t = 0; for (; t < memp.memoryTypeCount; t++) if ((mr.memoryTypeBits >> t & 1) && (memp.memoryTypes[t].propertyFlags & want) == want) break;
    if (t == memp.memoryTypeCount) { fprintf(stderr, "no memory type\n"); exit(2); }
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = mr.size; ai.memoryTypeIndex = t; VKC(vkAllocateMemory(dev, &ai, nullptr, &r.m));
    VKC(vkBindBufferMemory(dev, r.b, r.m, 0));
    if (host) VKC(vkMapMemory(dev, r.m, 0, size, 0, &r.map));
    return r;
}
static std::vector<uint8_t> read_file(const char* p) {
    FILE* f = fopen(p, "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", p); exit(2); }
    std::vector<uint8_t> v; uint8_t b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n); fclose(f); return v;
}

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: gpu_mlaa SPV IN OUT [W H] [--time [N]]\n"); return 1; }
    const uint32_t SW = 1280, SH = 720;
    uint32_t W = SW, H = SH; int reps = 0;
    if (argc >= 6 && argv[4][0] != '-') { W = atoi(argv[4]); H = atoi(argv[5]); }
    for (int i = 4; i < argc; i++) if (!strcmp(argv[i], "--time")) reps = i + 1 < argc ? atoi(argv[i + 1]) : 20;
    for (int i = 4; i < argc; i++) if (!strcmp(argv[i], "--old")) before_masks = true;
    for (int i = 4; i < argc; i++) if (!strcmp(argv[i], "--sparse")) sparse = true;
    if (reps == 0 && !strcmp(argv[3], "-")) reps = 20;
    size_t nsteps = ~(size_t)0; for (int i = 4; i + 1 < argc; i++) if (!strcmp(argv[i], "--steps")) nsteps = atoi(argv[i + 1]);
    std::vector<uint8_t> spv = read_file(argv[1]), in = read_file(argv[2]);
    const bool whole = in.size() == (size_t)W * H * 4;       // IN is W x H already (a frame of the game at its internal resolution)
    if (!whole && in.size() != (size_t)SW * SH * 4) { fprintf(stderr, "IN must be 1280x720x4 or WxHx4 bytes\n"); return 1; }

    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ici.pApplicationInfo = &app; VkInstance inst; VKC(vkCreateInstance(&ici, nullptr, &inst));
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, nullptr); std::vector<VkPhysicalDevice> pds(n); vkEnumeratePhysicalDevices(inst, &n, pds.data());
    phys = pds[0]; for (auto p : pds) { VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(p, &pr); if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { phys = p; break; } }
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(phys, &props); vkGetPhysicalDeviceMemoryProperties(phys, &memp);
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr); std::vector<VkQueueFamilyProperties> qf(qn); vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
    uint32_t qi = 0; for (; qi < qn; qi++) if ((qf[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qf[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
    float prio = 1; VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }; qci.queueFamilyIndex = qi; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures feat{}; feat.shaderInt64 = VK_TRUE;
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO }; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.pEnabledFeatures = &feat; VKC(vkCreateDevice(phys, &dci, nullptr, &dev));
    VkQueue q; vkGetDeviceQueue(dev, qi, 0, &q);
    fprintf(stderr, "%s, %ux%u\n", props.deviceName, W, H);

    std::vector<uint64_t> sizes; std::vector<Step> steps = plan(W, H, sizes); if (nsteps < steps.size()) steps.resize(nsteps);
    const uint32_t NB = (uint32_t)sizes.size();
    std::vector<Buf> bufs(NB);
    const VkBufferUsageFlags use = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    for (uint32_t k = 0; k < NB; k++) bufs[k] = make_buf(sizes[k], use, false);
    const uint64_t px = (uint64_t)W * H * 4;
    Buf stage = make_buf(px, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    { // the picture, scaled by nearest neighbour, as uints A<<24|R<<16|G<<8|B
        uint32_t* d = (uint32_t*)stage.map;
        for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
            const uint8_t* s = whole ? &in[((size_t)y * W + x) * 4] : &in[((size_t)(y * SH / H) * SW + x * SW / W) * 4];
            d[(size_t)y * W + x] = (uint32_t)s[0] << 24 | s[1] << 16 | s[2] << 8 | s[3];
        }
    }

    std::vector<VkDescriptorSetLayoutBinding> lb(NB); for (uint32_t k = 0; k < NB; k++) lb[k] = { k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    lb.push_back({ 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }); lb.push_back({ 9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }); // the port's pictures (runtime/src/gpu/glsl/mlaa_kz3.comp names 9): left empty, the scene comes from binding 0 here
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; li.bindingCount = (uint32_t)lb.size(); li.pBindings = lb.data(); VkDescriptorSetLayout sl; VKC(vkCreateDescriptorSetLayout(dev, &li, nullptr, &sl));
    VkPushConstantRange pcr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, 20 };
    VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pli.setLayoutCount = 1; pli.pSetLayouts = &sl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pcr; VkPipelineLayout pl; VKC(vkCreatePipelineLayout(dev, &pli, nullptr, &pl));
    VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 } }; VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dpi.maxSets = 1; dpi.poolSizeCount = 3; dpi.pPoolSizes = ps; VkDescriptorPool dp; VKC(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; dai.descriptorPool = dp; dai.descriptorSetCount = 1; dai.pSetLayouts = &sl; VkDescriptorSet ds; VKC(vkAllocateDescriptorSets(dev, &dai, &ds));
    std::vector<VkDescriptorBufferInfo> bi(NB); std::vector<VkWriteDescriptorSet> wr(NB);
    for (uint32_t k = 0; k < NB; k++) { bi[k] = { bufs[k].b, 0, VK_WHOLE_SIZE }; wr[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; wr[k].dstSet = ds; wr[k].dstBinding = k; wr[k].descriptorCount = 1; wr[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[k].pBufferInfo = &bi[k]; }
    vkUpdateDescriptorSets(dev, NB, wr.data(), 0, nullptr);
    VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; smi.codeSize = spv.size(); smi.pCode = (const uint32_t*)spv.data(); VkShaderModule sm; VKC(vkCreateShaderModule(dev, &smi, nullptr, &sm));
    VkComputePipelineCreateInfo cpi{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO }; cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }; cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpi.stage.module = sm; cpi.stage.pName = "main"; cpi.layout = pl;
    const int32_t sv = sparse; VkSpecializationMapEntry se{ 1, 0, 4 }; VkSpecializationInfo si0{ 1, &se, 4, &sv }; cpi.stage.pSpecializationInfo = &si0;
    VkPipeline pipe; VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe));

    const uint32_t NQ = (uint32_t)steps.size() + 1;
    VkQueryPoolCreateInfo qpi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; qpi.queryType = VK_QUERY_TYPE_TIMESTAMP; qpi.queryCount = NQ; VkQueryPool qp; VKC(vkCreateQueryPool(dev, &qpi, nullptr, &qp));
    VkCommandPoolCreateInfo cpo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; cpo.queueFamilyIndex = qi; cpo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cpool; VKC(vkCreateCommandPool(dev, &cpo, nullptr, &cpool));
    VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; cai.commandPool = cpool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1; VkCommandBuffer cb; VKC(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VkFence fence; VKC(vkCreateFence(dev, &fci, nullptr, &fence));
    auto barrier = [&](VkPipelineStageFlags a, VkAccessFlags x, VkPipelineStageFlags c, VkAccessFlags y) { VkMemoryBarrier m{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; m.srcAccessMask = x; m.dstAccessMask = y; vkCmdPipelineBarrier(cb, a, c, 0, 1, &m, 0, nullptr, 0, nullptr); };
    auto submit = [&]() { VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb; VKC(vkQueueSubmit(q, 1, &si, fence)); VKC(vkWaitForFences(dev, 1, &fence, VK_TRUE, ~0ull)); VKC(vkResetFences(dev, 1, &fence)); };

    const int runs = reps ? reps + 2 : 1;   // with --time, two warm-up runs
    std::vector<std::vector<double>> t(steps.size());
    for (int run = 0; run < runs; run++) {
        VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; VKC(vkBeginCommandBuffer(cb, &cbi));
        VkBufferCopy c{ 0, 0, px }; vkCmdCopyBuffer(cb, stage.b, bufs[0].b, 1, &c);
        static const uint32_t fill = getenv("GPU_MLAA_FILL") ? (uint32_t)strtoul(getenv("GPU_MLAA_FILL"), nullptr, 16) : 0xCDCDCDCDu;   // GPU_MLAA_FILL=hex: another kind of garbage
        for (uint32_t k = 1; k < NB; k++) vkCmdFillBuffer(cb, bufs[k].b, 0, VK_WHOLE_SIZE, fill);   // garbage in scratch: the shader must not depend on it
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdResetQueryPool(cb, qp, 0, NQ);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0);
        for (size_t s = 0; s < steps.size(); s++) {
            const uint32_t pcs[5] = { W, H, steps[s].stage, 32, 1 };
            vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pcs, pcs);
            if (steps[s].list >= 0) vkCmdDispatchIndirect(cb, bufs[6].b, (2ull * (W > H ? W : H) + 3 + 4 * steps[s].list + 1) * 4); else vkCmdDispatch(cb, steps[s].gx, steps[s].gy, 1);
            if (steps[s].with < 0) barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
            if (sparse && !s && !reps) { vkCmdFillBuffer(cb, bufs[0].b, 0, VK_WHOLE_SIZE, 0x5A17C3E9u); barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT); } // the game may draw into the picture as soon as the first stage has it
            vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, (uint32_t)s + 1);
        }
        if (run == runs - 1) { VkBufferCopy o{ 0, 0, px }; vkCmdCopyBuffer(cb, bufs[sparse ? 2 : 1].b, stage.b, 1, &o); barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); }
        VKC(vkEndCommandBuffer(cb)); submit();
        std::vector<uint64_t> ts(NQ); VKC(vkGetQueryPoolResults(dev, qp, 0, NQ, NQ * 8, ts.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        if (run >= runs - (reps ? reps : 1)) for (size_t s = 0; s < steps.size(); s++) t[s].push_back((ts[s + 1] - ts[s]) * (double)props.limits.timestampPeriod * 1e-6);
    }
    double total = 0;
    for (size_t s = 0; s < steps.size(); s++) { std::sort(t[s].begin(), t[s].end()); const double m = t[s][t[s].size() / 2]; total += m; fprintf(stderr, "  stage %u %-12s (%5u x %4u groups) %8.3f ms\n", steps[s].stage, steps[s].name, steps[s].gx, steps[s].gy, m); }
    fprintf(stderr, "  total %.3f ms (median per dispatch%s)\n", total, reps ? "" : ", one run");
    if (strcmp(argv[3], "-")) {
        const uint32_t* d = (const uint32_t*)stage.map; std::vector<uint8_t> out(px);
        for (uint64_t i = 0; i < (uint64_t)W * H; i++) { out[i * 4] = d[i] >> 24; out[i * 4 + 1] = d[i] >> 16; out[i * 4 + 2] = d[i] >> 8; out[i * 4 + 3] = (uint8_t)d[i]; }
        FILE* f = fopen(argv[3], "wb"); if (!f) { fprintf(stderr, "cannot write %s\n", argv[3]); return 2; } fwrite(out.data(), 1, out.size(), f); fclose(f);
    }
    return 0;
}
