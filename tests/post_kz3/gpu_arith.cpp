// Tries the short forms of MLAA's arithmetic (runtime/src/gpu/glsl/mlaa_kz3.comp, between ARITH-BEGIN and ARITH-END) against the general ones on the GPU, for every input the
// short forms are used for: height16_short(n, d) against height16_general(256 n, 256 d) for all 0 < n, d < 2^18 (2^36 pairs); slope16_short(h, recip_est(L)) against
// slope16_general for all h < 2^16 and 1 <= L <= 16385; and height16 itself against height16_general around zero with both signs and numbers that are no multiples of 256.
// Build and run: sh tests/post_kz3/build_arith.sh (it cuts the functions out of the shader, so what is tried is what the game runs). Prints the number of differences.
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#define VKC(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s failed: %d (line %d)\n", #x, r_, __LINE__); exit(2); } } while (0)
int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: gpu_arith SPV [quick]\n"); return 1; }
    const bool quick = argc > 2;
    std::vector<uint32_t> spv; { FILE* f = fopen(argv[1], "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 2; } uint32_t w; while (fread(&w, 4, 1, f) == 1) spv.push_back(w); fclose(f); }
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ici.pApplicationInfo = &app; VkInstance inst; VKC(vkCreateInstance(&ici, nullptr, &inst));
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, nullptr); std::vector<VkPhysicalDevice> pds(n); vkEnumeratePhysicalDevices(inst, &n, pds.data());
    VkPhysicalDevice phys = pds[0]; for (auto p : pds) { VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(p, &pr); if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { phys = p; break; } }
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(phys, &props); VkPhysicalDeviceMemoryProperties memp; vkGetPhysicalDeviceMemoryProperties(phys, &memp);
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr); std::vector<VkQueueFamilyProperties> qf(qn); vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
    uint32_t qi = 0; for (; qi < qn; qi++) if (qf[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    float prio = 1; VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }; qci.queueFamilyIndex = qi; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures feat{}; feat.shaderInt64 = VK_TRUE; VkDevice dev;
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO }; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.pEnabledFeatures = &feat; VKC(vkCreateDevice(phys, &dci, nullptr, &dev));
    VkQueue q; vkGetDeviceQueue(dev, qi, 0, &q); fprintf(stderr, "%s\n", props.deviceName);
    // one buffer of 8 uints: differences, and of the first one the two inputs and the two results
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = 64; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; VkBuffer buf; VKC(vkCreateBuffer(dev, &bi, nullptr, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr); const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t t = 0; for (; t < memp.memoryTypeCount; t++) if ((mr.memoryTypeBits >> t & 1) && (memp.memoryTypes[t].propertyFlags & want) == want) break;
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = mr.size; ai.memoryTypeIndex = t; VkDeviceMemory mem; VKC(vkAllocateMemory(dev, &ai, nullptr, &mem)); VKC(vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t* out; VKC(vkMapMemory(dev, mem, 0, 64, 0, (void**)&out)); memset(out, 0, 64);
    VkDescriptorSetLayoutBinding lb{ 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; li.bindingCount = 1; li.pBindings = &lb; VkDescriptorSetLayout sl; VKC(vkCreateDescriptorSetLayout(dev, &li, nullptr, &sl));
    VkPushConstantRange pcr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, 12 }; VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pli.setLayoutCount = 1; pli.pSetLayouts = &sl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pcr; VkPipelineLayout pl; VKC(vkCreatePipelineLayout(dev, &pli, nullptr, &pl));
    VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }; VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dpi.maxSets = 1; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps; VkDescriptorPool dp; VKC(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; dai.descriptorPool = dp; dai.descriptorSetCount = 1; dai.pSetLayouts = &sl; VkDescriptorSet ds; VKC(vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi{ buf, 0, VK_WHOLE_SIZE }; VkWriteDescriptorSet wr{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; wr.dstSet = ds; wr.dstBinding = 0; wr.descriptorCount = 1; wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr.pBufferInfo = &dbi; vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr);
    VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; smi.codeSize = spv.size() * 4; smi.pCode = spv.data(); VkShaderModule sm; VKC(vkCreateShaderModule(dev, &smi, nullptr, &sm));
    VkComputePipelineCreateInfo cpi{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO }; cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }; cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpi.stage.module = sm; cpi.stage.pName = "main"; cpi.layout = pl;
    VkPipeline pipe; VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe));
    VkCommandPoolCreateInfo cpo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; cpo.queueFamilyIndex = qi; cpo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cpool; VKC(vkCreateCommandPool(dev, &cpo, nullptr, &cpool));
    VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; cai.commandPool = cpool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1; VkCommandBuffer cb; VKC(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VkFence fence; VKC(vkCreateFence(dev, &fci, nullptr, &fence));
    // one dispatch: mode, and the first value of the outer and of the inner range; 65536 threads (1024 groups of 64), each with 1024 inner values
    auto run = [&](uint32_t mode, uint32_t a0, uint32_t b0) {
        VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; VKC(vkBeginCommandBuffer(cb, &cbi));
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
        const uint32_t pc[3] = { mode, a0, b0 }; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc); vkCmdDispatch(cb, 1024, 1, 1);
        VKC(vkEndCommandBuffer(cb)); VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb; VKC(vkQueueSubmit(q, 1, &si, fence)); VKC(vkWaitForFences(dev, 1, &fence, VK_TRUE, ~0ull)); VKC(vkResetFences(dev, 1, &fence));
    };
    auto report = [&](const char* what, double pairs) { fprintf(stderr, "%-44s %14.0f pairs, %u differ", what, pairs, out[0]); if (out[0]) fprintf(stderr, " (the first seen: %u, %u: short %d, general %d)", out[1], out[2], (int)out[3], (int)out[4]); fprintf(stderr, "\n"); const bool bad = out[0] != 0; memset(out, 0, 64); return bad; };
    bool bad = false; const uint32_t N = quick ? 1u << 14 : 1u << 18;
    // 0: height16_short(n, d): threads d = a0 .. a0 + 65535, each n = b0 .. b0 + 1023
    for (uint32_t d = 0; d < N; d += 65536) { for (uint32_t n0 = 0; n0 < N; n0 += 1024) run(0, d, n0); fprintf(stderr, "  d up to %u\r", d + 65535); }
    bad |= report("height16_short against height16_general:", (double)N * N);
    // 1: slope16_short(h, recip_est(L)): threads h = 0 .. 65535, each L = b0 .. b0 + 1023
    for (uint32_t l0 = 0; l0 < 16386; l0 += 1024) run(1, 0, l0); bad |= report("slope16_of against slope16_general:", 65536.0 * 16385);
    // 2: height16(num, den) around zero: threads num = a0 - 32768 .. , each den = b0 - 512 ..: every sign, zero, and numbers that are no multiples of 256
    run(2, 0, 0); bad |= report("height16 against height16_general near 0:", 65536.0 * 1024);
    // 3: the same with multiples of 256 of both signs: num = 256 (thread - 32768), den = 256 (b0 + i - 512)
    run(3, 0, 0); for (uint32_t b0 = 1024; b0 < 65536; b0 += 8192) run(3, 0, b0); bad |= report("height16 with both signs:", 65536.0 * 1024 * 9);
    return bad ? 1 : 0;
}
