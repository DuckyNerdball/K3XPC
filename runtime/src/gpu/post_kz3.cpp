// Killzone 3: the engine's post effects, which its SPUs compute between the GPU's last picture and the flip, as compute shaders. docs/POST_KZ3.md.
// The engine's graph (post.cpp reads it each frame into a kz3post::Plan) has three parts:
//  - MLAA over the finished scene (Transpose, MLAA, Transpose, MLAA; glsl/mlaa_kz3.comp) and, last, the Upsample that lays the picture of depth of field, motion blur and
//    bloom (640x360) over it (glsl/post_kz3.comp), written into the picture that is shown (bytes B, G, R, A; the shader writes it as R8G8B8A8, a format every card stores to). They run here at the internal resolution, on the scene as the GPU drew it: the RSX's copy of the scene to main memory
//    is where it is taken (kz3_scene_copy), and that copy is left out while nothing reads it.
//  - every other effect, at the console's sizes, in a buffer that mirrors the memory they work in (glsl/post_kz3_fx.comp; post_kz3_plan.h makes the steps). The pictures the
//    RSX drew for them (640x360 colour, 320x180 depth and velocity) are copied in on the GPU.
//  - the engine's last draws take the finished frame and a small picture (grain weight and reflections) from main memory as textures: kz3_post_texture hands them ours.
// KZ_POST_CHECK=1: the SPUs compute every frame too and the results are compared (log "post check").
#include "post.h"
#include "memory.h"
#include "state.h"
#include "pipeline.h"
#include "../runtime.h"
#include "../gcm.h"
#include "../rsx_backend.h"
#include "post_kz3_plan.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <mutex>

namespace rsx {
#include "util_shaders.inc"
using kz3post::Plan; using kz3post::Node; using kz3post::Step;
// ---- on the GPU: buffers of words A << 24 | R << 16 | G << 8 | B, as a B8G8R8A8 image holds them
enum { B_SCENE, B_MLAA, B_SCRATCH, B_EFF, B_FINAL, B_RUNS, B_CORNER, B_MIRROR, BINDINGS }; enum { UPSAMPLE, COPY, UPSAMPLE_PLAIN, OPS }; // MLAA uses 0, 1 (its lists), 2 (its result), 5 and 6 (glsl/mlaa_kz3.comp); 7: the mirror (glsl/post_kz3_fx.comp)
static constexpr u32 EW = 640, EH = 360, FW = 1280, FH = 720, PARAMS = 64 << 10; // the effects' picture and the frame, as the engine makes them; room for the parameters behind the mirror
struct Push { s32 w, h, ew, eh, ep; };
static VkDescriptorSetLayout set_layout; static VkPipelineLayout layout; static VkDescriptorPool pool; static VkDescriptorSet set; static VkPipeline pipes[OPS], mlaa; static VkShaderModule fx_module, hi_module, native_module; static std::map<std::pair<float, u32>, std::array<VkPipeline, kz3post::ALL_OPS>> fx_pipes; // the effects, by the shape of the picture and how many times as large as the console's the fine ones are
static u32 hi_scale = 1; // what B_EFF and B_FINAL are made for: B_EFF the picture of the effects, B_FINAL (above 1) the colours, how far out of focus and the small pictures of glsl/post_kz3_hi.comp
static Buffer bufs[BINDINGS]; static u32 W, H, base, area; static Image* out; static bool warned; static VkImageView scene_view; static VkSampler nearest;
enum { I_SHOWN = BINDINGS, I_SCENE, I_COLOUR, I_FUZZY, I_FUZZ, ALL_BINDINGS }; static VkImageView colour_view, fuzzy_view; static Image* fuzz_image, * blank; static bool storage_formats; // I_COLOUR and I_FUZZY: the RSX's pictures for the effects at a higher resolution, I_FUZZ: one of ours (glsl/post_kz3_hi.comp)
// // two pictures in the same set: the one that is shown (the Upsample writes it), and the scene as the GPU drew it (MLAA's first stage reads it)
static const bool gpu_off = [] { const char* e = getenv("KZ_POST_GPU"), * g = getenv("KZ_GPU"); return KZ_GAME != 3 || (e && *e == '0') || (g && !strcmp(g, "null")); }();
// ---- between the PPU thread (the graph) and the queue thread (the pictures)
struct Frame { Plan plan; u32 frame = 0, eff = 0; u64 scene = 0, serial = 0; }; // plan: the graph without the frame's nodes; frame: where the finished picture is expected (0: the graph has none); eff: what is laid over it
static std::mutex lock; static Frame pending, done; static bool have_pending, have_done; static u64 run_serial, submitted_scene;
static std::atomic<u64> scene_serial{ 0 }; static std::atomic<u32> scene_dst{ 0 }, win_lo{ ~0u }, win_hi{ 0 }; static std::atomic<bool> mlaa_ok{ true };
static struct { u32 src, dst, len; u64 serial; } left_out; // the copy of the scene to memory that was not made (under lock)
// The exposure meter (docs/POST_KZ3.md): what BloomCapture added up for the word `ea` of main memory in the graph `serial`. The newest result stands in for the last frame's, which the engine asks for.
struct Metered { u32 ea = 0, sum = 0; u64 serial = 0; }; static Metered metered[4]; static u64 graph_serial; static u32 last_ea[4], last_count; // under lock; last_*: of the graph handed over last, if it went to the GPU
static std::vector<kz3post::Meter> check_meters; static Buffer meter_back; static std::vector<u32> meter_free; // KZ_POST_CHECK; where the sums come back to, and which places of it are free (queue thread)
static u32 word(u32 ea) { u32 v; memcpy(&v, guest(ea), 4); return __builtin_bswap32(v); } static void word(u32 ea, u32 v) { v = __builtin_bswap32(v); memcpy((void*)guest(ea), &v, 4); }

static void describe() {
    VkDescriptorBufferInfo bi[BINDINGS]; VkWriteDescriptorSet w[BINDINGS]; for (u32 k = 0; k < BINDINGS; k++) { bi[k] = { bufs[k].b, 0, VK_WHOLE_SIZE }; w[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w[k].dstSet = set; w[k].dstBinding = k; w[k].descriptorCount = 1; w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[k].pBufferInfo = &bi[k]; }
    vkUpdateDescriptorSets(vk.dev, BINDINGS, w, 0, nullptr);
    if (blank) { const VkDescriptorImageInfo fi[3] = { { nearest, colour_view ? colour_view : image_view(blank, VK_IMAGE_VIEW_TYPE_2D, blank->fmt, VK_IMAGE_ASPECT_COLOR_BIT), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { nearest, fuzzy_view ? fuzzy_view : image_view(blank, VK_IMAGE_VIEW_TYPE_2D, blank->fmt, VK_IMAGE_ASPECT_COLOR_BIT), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { VK_NULL_HANDLE, image_view(fuzz_image, VK_IMAGE_VIEW_TYPE_2D, fuzz_image->fmt, VK_IMAGE_ASPECT_COLOR_BIT), VK_IMAGE_LAYOUT_GENERAL } }; VkWriteDescriptorSet y[3];
        for (u32 k = 0; k < 3; k++) { y[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; y[k].dstSet = set; y[k].dstBinding = I_COLOUR + k; y[k].descriptorCount = 1; y[k].descriptorType = k < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; y[k].pImageInfo = &fi[k]; } vkUpdateDescriptorSets(vk.dev, 3, y, 0, nullptr); }
    VkDescriptorImageInfo ii[2] = { { VK_NULL_HANDLE, out ? image_view(out, VK_IMAGE_VIEW_TYPE_2D, out->fmt, VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL }, { nearest, scene_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } }; VkWriteDescriptorSet x[2]; u32 n = 0;
    for (u32 k = 0; k < 2; k++) { if (!ii[k].imageView) continue; x[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; x[n].dstSet = set; x[n].dstBinding = I_SHOWN + k; x[n].descriptorCount = 1; x[n].descriptorType = k ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; x[n].pImageInfo = &ii[k]; n++; }
    if (n) vkUpdateDescriptorSets(vk.dev, n, x, 0, nullptr);
}
static VkPipeline pipe_of(VkShaderModule m, const s32* op, s32 second = 0, s32 third = 1, s32 fourth = 0) { const s32 v[4] = { op ? *op : 0, second, third, fourth }; op = op ? v : nullptr; VkSpecializationMapEntry e[4] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 }, { 3, 12, 4 } }; VkSpecializationInfo si{ 4, e, 16, v }; VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO }; ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = m; ci.stage.pName = "main"; ci.stage.pSpecializationInfo = op ? &si : nullptr; ci.layout = layout; VkPipeline p; VKC(vkCreateComputePipelines(vk.dev, pipeline_cache(), 1, &ci, nullptr, &p)); return p; }
static VkShaderModule module_of(const uint32_t* code, size_t size) { VkShaderModule m; VkShaderModuleCreateInfo mi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; mi.codeSize = size; mi.pCode = code; VKC(vkCreateShaderModule(vk.dev, &mi, nullptr, &m)); return m; }
static void create() {
    VkDescriptorSetLayoutBinding b[ALL_BINDINGS]; for (u32 k = 0; k < BINDINGS; k++) b[k] = { k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    b[I_SHOWN] = { I_SHOWN, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; b[I_SCENE] = { I_SCENE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; nearest = sampler_get(SamplerKey{});
    b[I_COLOUR] = { I_COLOUR, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }; b[I_FUZZY] = b[I_COLOUR]; b[I_FUZZY].binding = I_FUZZY; b[I_FUZZ] = b[I_SHOWN]; b[I_FUZZ].binding = I_FUZZ;
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; li.bindingCount = ALL_BINDINGS; li.pBindings = b; VKC(vkCreateDescriptorSetLayout(vk.dev, &li, nullptr, &set_layout));
    VkPushConstantRange pc{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(kz3post::Push) }; VkPipelineLayoutCreateInfo pi{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pi.setLayoutCount = 1; pi.pSetLayouts = &set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pc; VKC(vkCreatePipelineLayout(vk.dev, &pi, nullptr, &layout));
    VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BINDINGS }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 } }; VkDescriptorPoolCreateInfo po{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; po.maxSets = 1; po.poolSizeCount = 3; po.pPoolSizes = ps; VKC(vkCreateDescriptorPool(vk.dev, &po, nullptr, &pool));
    VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; ai.descriptorPool = pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &set_layout; VKC(vkAllocateDescriptorSets(vk.dev, &ai, &set));
    if (vk.feat.shaderInt64) { const s32 from_image = 1; mlaa = pipe_of(module_of(mlaa_kz3_comp, sizeof mlaa_kz3_comp), &from_image, 1); } // 1: from lists of what the edges touch
    else { mlaa_ok = false; kz_log("post effects: %s has no 64-bit integers in shaders; the SPUs make the post effects, at their 1280x720", vk.props.deviceName); }
    const VkShaderModule m = module_of(post_kz3_comp, sizeof post_kz3_comp), f = module_of(post_kz3_fx_comp, sizeof post_kz3_fx_comp);
    for (s32 k = 0; k < OPS; k++) pipes[k] = pipe_of(m, &k, 1); fx_module = f; hi_module = module_of(post_kz3_hi_comp, sizeof post_kz3_hi_comp); if (vk.cuts) native_module = module_of(post_kz3_fx_native_comp, sizeof post_kz3_fx_native_comp); // into the picture that is shown
}
static const VkPipeline* fx_for(u32 scale, bool direct = false, bool cuts = vk.cuts) { // cuts: the console's arithmetic by the card's own floats, for the programs that have it bit by bit
    const auto module = [&](s32 k) { using namespace kz3post; return cuts && (k == MOTION || k == DOF || k == CAPTURE || k == INTEGRATE || k == VIGNETTE || k == ILR || k == ILRSHARP) ? native_module : fx_module; }; const u32 own = cuts ? 1000 : 0;
    const float shape = post_check ? 1 : res_shape(); s32 bits; memcpy(&bits, &shape, 4); auto& a = fx_pipes[{ shape, 1u + own }]; if (!a[0]) for (s32 k = 0; k < kz3post::OPS; k++) a[k] = pipe_of(module(k), &k, bits); if (scale == 1) return a.data();
    auto& b = fx_pipes[{ shape, (scale | (direct ? 100u : 0u)) + own }]; if (!b[0]) { b = a; for (s32 k = 0; k < kz3post::ALL_OPS - kz3post::OPS; k++) if (!direct ? kz3post::OPS + k < kz3post::HI_FUSED : k < 2 || k == 4 || k == 5 || k > 7) b[kz3post::OPS + k] = pipe_of(hi_module, &k, bits, (s32)scale, direct); } return b.data(); } // ASPECT RATIO: blurs keep their shape
void post_prepare() { create(); const bool fine = vk.feat.shaderStorageImageExtendedFormats; for (u32 s = 1; s <= (fine ? 6u : 1u); s++) for (int d = 0; d < (s > 1 ? 2 : 1); d++) fx_for(s, d != 0); } // the first launch: into the driver's cache, for every POST PROCESS RESOLUTION
static constexpr VkBufferUsageFlags USAGE = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
static void retire(std::initializer_list<u32> which) { std::vector<Buffer> old; for (u32 k : which) if (bufs[k].b) old.push_back(bufs[k]); if (old.empty()) return; release_later([old]() mutable { for (auto& b : old) buffer_destroy(b); }); batch_wait(cur->id); }
static VkDeviceSize eff_size(u32 s) { return (VkDeviceSize)EW * EH * 4 * s * s; }
static VkDeviceSize fine_size(u32 s) { if (s < 2) return 256; const u32 f = s > 4 ? 3 : 2; return eff_size(s) * 2 + (s > 2 ? (VkDeviceSize)((EW * s + f - 1) / f) * ((EH * s + f - 1) / f) * 12 : 0); }
// The effects at a higher resolution read their pictures where they are, in one pass (kz3post::fuse). KZ_POST_HI=old: from copies, in a pass each, as they were first made; check: both ways each frame, and the two results are compared
static const char hi_way = [] { const char* e = getenv("KZ_POST_HI"); return e ? *e : 'n'; }(); static const bool hi_apart = [] { const char* e = getenv("KZ_POST_HI"); return e && strstr(e, "apart"); }(); // checkapart: the last step, over the frame, by the same shader both ways
static void hi_images(u32 s) { // a picture for how far out of focus, and one that stands in where the RSX's is not used
    pass_end();
    if (fuzz_image) { image_release(fuzz_image); fuzz_image = nullptr; } if (s < 2) { fuzz_image = image_create({ VK_FORMAT_R8_UNORM, 1, 1, 1, 1, 1, 1, false, false, VK_IMAGE_USAGE_STORAGE_BIT }); } else fuzz_image = image_create({ VK_FORMAT_R8_UNORM, EW * s, EH * s, 1, 1, 1, 1, false, false, VK_IMAGE_USAGE_STORAGE_BIT });
    if (!blank) { blank = image_create({ VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, 1, 1, 1, false, true, VK_IMAGE_USAGE_SAMPLED_BIT }); image_use(blank, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true); } image_use(fuzz_image, VK_IMAGE_LAYOUT_GENERAL, true); colour_view = fuzzy_view = VK_NULL_HANDLE;
}
static void hi_for(u32 s) { if (s == hi_scale) return; hi_scale = s; retire({ B_EFF, B_FINAL }); if (storage_formats) hi_images(s); bufs[B_EFF] = buffer_create(eff_size(s), USAGE, false); bufs[B_FINAL] = buffer_create(fine_size(s), USAGE, false); describe(); kz_log("post effects: motion blur and depth of field at %ux%u (%u MB on the GPU)", EW * s, EH * s, (u32)(eff_size(s) + fine_size(s) >> 20)); }
// Buffers and the picture that is shown, for a frame of w x h
static void size_for(u32 w, u32 h) {
    if (w == W && h == H) return; const bool first = !set; if (first) { create(); VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(vk.phys, VK_FORMAT_R8_UNORM, &fp); storage_formats = vk.feat.shaderStorageImageExtendedFormats && fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT; if (storage_formats) hi_images(hi_scale); bufs[B_MIRROR] = buffer_create(PARAMS, USAGE, false); }
    retire({ B_SCENE, B_MLAA, B_SCRATCH, B_EFF, B_FINAL, B_RUNS, B_CORNER }); if (out) image_release(out); W = w; H = h; const VkDeviceSize px = (VkDeviceSize)w * h * 4;
    for (u32 k = 0; k < B_MIRROR; k++) bufs[k] = buffer_create(k == B_SCENE ? 256 : k == B_FINAL ? fine_size(hi_scale) : k == B_EFF ? eff_size(hi_scale) : k == B_RUNS ? kz3post::mlaa_runs_size(w, h) : k == B_CORNER ? kz3post::mlaa_corner_size(w, h) : k == B_MLAA ? kz3post::mlaa_lists_size(w, h) : px, k == B_CORNER ? USAGE | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : USAGE, false); // the scene is read from its picture; the result goes into `out`
    out = image_create({ VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1, 1, 1, false, true, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT });
    describe(); texture_epoch++; kz_log("post effects: on the GPU, the frame at %ux%u", w, h);
}
// The mirror holds guest memory from `base` on, `area` bytes, and the parameters behind it
static void mirror_for(u32 lo, u32 hi) {
    const u32 b = lo & ~0xFFFFu, want = (hi - b + 0xFFFFFu) & ~0xFFFFFu; if (bufs[B_MIRROR].b && area && b == base && want <= area) return;
    retire({ B_MIRROR }); base = b; area = std::max(want, area); bufs[B_MIRROR] = buffer_create((VkDeviceSize)area + PARAMS + kz3post::SUMS * 4, USAGE, false); describe(); kz_log("post effects: the graph's pictures lie in %08X to %08X (%u MB on the GPU)", lo, hi, area >> 20);
}

// Tests: KZ_MLAA_DUMP=DIR: the frame before and after MLAA, of a frame now and then, for tests/post_kz3/gpu_mlaa (n.in, n.out: bytes A, R, G, B; n.txt: the size)
static const char* mlaa_dump = getenv("KZ_MLAA_DUMP"); static s32 dumping = -1;
static void mlaa_file(const char* end) {
    Buffer b = buffer_create((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true); cmd_fn([hb = b.b, from = bufs[B_SCRATCH].b, size = (VkDeviceSize)W * H * 4](VkCommandBuffer cb) { kz3post::barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferCopy c{ 0, 0, size }; vkCmdCopyBuffer(cb, from, hb, 1, &c); });
    batch_wait(cur->id); std::vector<u32> v((size_t)W * H); memcpy(v.data(), b.mem.map, v.size() * 4); for (u32& p : v) p = __builtin_bswap32(p); buffer_destroy(b); char n[512]; snprintf(n, sizeof n, "%s/%d.%s", mlaa_dump, dumping, end); if (FILE* f = fopen(n, "wb")) { fwrite(v.data(), 4, v.size(), f); fclose(f); }
    snprintf(n, sizeof n, "%s/%d.txt", mlaa_dump, dumping); if (FILE* f = fopen(n, "wb")) { fprintf(f, "%u %u\n", W, H); fclose(f); }
}

// The RSX copies the finished scene (1280x720, 4 bytes a pixel) to main memory for the SPUs: the GPU keeps the scene as it drew it.
bool kz3_scene_copy(u32 src, u32 dst, u32 len, u32 lines, s32 sp, s32 dp) {
    if (gpu_off || !mlaa_ok) return false;
    if (!(lines == 1 && len == FW * FH * 4) && !(len == FW * 4 && lines == FH && sp == (s32)len && dp == (s32)len)) return false; // the engine copies it as one line of 3686400 bytes; rows of 5120 would do as well
    Surface* a = surface_find(src, FW * FH * 4); if (!a || !a->owned || a->bpp != 4 || a->zfmt || a->swizzled || a->samples() != 1 || a->w != FW || a->h != FH) return false;
    Image* i = a->native; if (i->fmt != VK_FORMAT_B8G8R8A8_UNORM) { if (!warned) { warned = true; kz_log("post effects: the scene at %08X is of format %d; the SPUs make the post effects", src, (int)i->fmt); } return false; }
    size_for(i->w, i->h); if (!mlaa_ok) return false; a->used = cur->id; pass_end();
    // MLAA's first stage (flags, and the scene into its buffers) runs now, on the picture itself: no copy of the scene, and whatever is drawn there later does not matter
    if (const VkImageView v = image_view(i, VK_IMAGE_VIEW_TYPE_2D, i->fmt, VK_IMAGE_ASPECT_COLOR_BIT); v != scene_view) { batch_wait(cur->id); scene_view = v; describe(); }
    image_use(i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false); const kz3post::Gpu g{ layout, set, nullptr, mlaa, bufs[B_MIRROR].b, bufs[B_SCENE].b, bufs[B_SCRATCH].b, bufs[B_CORNER].b }; const u32 w = W, h = H;
    cmd_fn([=](VkCommandBuffer cb) { kz3post::barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT); // image_use readies a picture for fragment shaders: this one is read by a compute shader
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &g.set, 0, nullptr); kz3post::record_mlaa(cb, g, w, h, 0); kz3post::barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT); }, "post effects: scene");
    scene_dst = dst; const u64 n = ++scene_serial; if (mlaa_dump && n % 150 == 149 && n / 150 >= 2 && n / 150 < 12) { dumping = (s32)(n / 150); mlaa_file("in"); }
    if (!post_on_gpu.load(std::memory_order_acquire) || post_check || rsx_capturing()) return false; // the SPUs made the last frame, or look at this one too: they get their copy
    std::lock_guard hold(lock); left_out = { src, dst, FW * FH * 4, n }; return true;
}

// ---- PPU thread
static bool refuse(std::string& why, const char* what, u32 v = 0) { char b[120]; snprintf(b, sizeof b, "%s %X", what, v); why = b; return false; }
bool kz3_post_submit(const Plan& p, std::string& why) {
    if (gpu_off) return refuse(why, "switched off"); Frame f; f.plan.params = p.params; u32 lo = ~0u, hi = 0; bool last = false;
    for (size_t i = 0; i < p.nodes.size(); i++) {
        const Node& n = p.nodes[i]; if (last) return refuse(why, "a node after the Upsample over the frame", n.ea);
        if (n.prog == kz3post::P_TRANSPOSE && !f.frame) { // MLAA over the frame: four nodes (steps() has checked their kind)
            if (i + 3 >= p.nodes.size() || n.w != FW || n.h != FH || n.ds != FW * 4) return refuse(why, "MLAA over a picture of another size", n.w << 16 | n.h); f.frame = n.dst; i += 3; continue; }
        if (n.prog == kz3post::P_UPSAMPLE && f.frame && n.dst == f.frame) { // the picture of the effects is laid over the frame
            if ((n.flags & 0xFF00) != 0x800 || n.w != FW || n.h != FH || n.ds != FW * 4 || n.iw[0] != EW || n.ih[0] != EH || n.is[0] != EW * 4 || n.ibpp[0] != 4) return refuse(why, "an Upsample over the frame of another kind", n.flags);
            f.eff = n.in[0]; last = true; continue; }
        f.plan.nodes.push_back(n); }
    if (f.frame) {
        if (!f.eff) return refuse(why, "MLAA without the Upsample over the frame", f.frame); if (!mlaa_ok) return refuse(why, "no 64-bit integers in shaders");
        const kz3post::Range fr{ f.frame, f.frame + FW * 768 * 4 }; for (auto& n : f.plan.nodes) if (fr.hits(n.dst, n.ds * n.h) || fr.hits(n.in[0], n.is[0] * n.ih[0]) || fr.hits(n.in[1], n.is[1] * n.ih[1]) || fr.hits(n.pic, n.pic_size)) return refuse(why, "a node that works on the frame", n.ea);
        f.scene = scene_serial; if (f.scene == submitted_scene || scene_dst != f.frame) return refuse(why, "the scene of this frame is not on the GPU, frame", f.frame);
    } else if (f.plan.nodes.empty()) return refuse(why, "an empty graph");
    else for (auto& n : f.plan.nodes) if (n.prog == kz3post::P_TRANSPOSE || n.prog == kz3post::P_MLAA) return refuse(why, "MLAA of another kind", n.ea);
    if (f.plan.params.size() * 4 > PARAMS) return refuse(why, "too many parameters", (u32)f.plan.params.size());
    kz3post::window(f.plan, lo, hi); if (f.eff) { lo = std::min(lo, f.eff); hi = std::max(hi, f.eff + EW * EH * 4); } if (hi - (lo & ~0xFFFFu) > (64u << 20)) return refuse(why, "pictures too far apart", hi - lo);
    const auto me = kz3post::meters(f.plan);
    std::lock_guard g(lock); f.serial = ++graph_serial; last_count = 0; if (!post_check) for (auto& m : me) if (last_count < 4) last_ea[last_count++] = m.ea; if (post_check) check_meters = me; win_lo = lo; win_hi = hi; if (f.scene) { submitted_scene = f.scene; if (left_out.serial == f.scene) left_out.serial = 0; } pending = std::move(f); have_pending = true; post_on_gpu.store(true, std::memory_order_release); return true;
}
// Before the engine walks the next graph: it takes the sum of the last frame then (20C010 moves it on and clears it), which the SPUs would have written by now.
// No result yet, or none of the last few graphs: the number of pixels becomes 0, with which the engine goes by its own middle value (20BE58), as before the first frame.
void kz3_post_meter() {
    if (gpu_off) return; std::lock_guard g(lock); const u32 n = last_count; last_count = 0; const u32 world = word(0x13BE454);
    for (u32 k = 0; k < n; k++) { const u32 ea = last_ea[k]; if (ea != world + 0x2D18 && ea != world + 0x2D2C) { static u32 said; if (++said <= 3) kz_log("post effects: the exposure meter at %08X is not where the engine reads one (%08X)", ea, world); continue; }
        const Metered* m = nullptr; for (auto& x : metered) if (x.ea == ea && x.serial + 8 > graph_serial) m = &x;
        if (m) word(ea, m->sum); else word(ea - 4, 0); }
}
// KZ_POST_CHECK: the SPUs' sum of the graph before this one, which the engine has just moved on, against ours of the same graph
static void meter_check(u64 serial, u32 ea, int who, u32 sum) { // under lock
    static std::map<std::pair<u64, u32>, std::array<u32, 3>> both; auto& b = both[{ serial, ea }]; b[who] = sum; b[2] |= 1u << who; if (b[2] == 3) {
        static u64 n; static double most, all; const double off = b[1] ? 100.0 * ((double)b[0] - b[1]) / b[1] : b[0] ? 100 : 0; all += off; most = std::max(most, std::abs(off)); if (++n <= 5 || n % 300 == 0) kz_log("post check: exposure meter %08X, graph %llu: %u, SPUs %u (%+.4f%%); %llu graphs, on average %+.4f%%, at most %.4f%%", ea, (unsigned long long)serial, b[0], b[1], off, (unsigned long long)n, all / n, most); both.erase({ serial, ea }); }
    while (both.size() > 64) both.erase(both.begin()); }
void kz3_post_metered() { std::lock_guard g(lock); for (auto& m : check_meters) meter_check(graph_serial - 1, m.ea, 1, word(m.ea + 8)); }
void kz3_post_forget() {
    if (gpu_off) return; std::unique_lock g(lock); last_count = 0; have_pending = have_done = false; if (post_on_gpu.exchange(false)) surface_epoch++;
    if (left_out.serial && left_out.serial == scene_serial) { // this frame's scene was kept on the GPU: reading it here brings it to memory, as the RSX's copy would have
        const auto l = left_out; left_out.serial = 0; g.unlock(); memmove(g_mem + l.dst, g_mem + l.src, l.len); static u32 n; if (++n <= 5 || n % 1000 == 0) kz_log("post effects: the scene copied to %08X for the SPUs after all (time %u)", l.dst, n); }
}

// ---- queue thread
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags a, VkAccessFlags x, VkPipelineStageFlags c, VkAccessFlags y) { kz3post::barrier(cb, a, x, c, y); }
static std::vector<u8> mirror_read(u32 ea, u32 size) { // as guest memory would have it
    Buffer b = buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true); const VkDeviceSize from = ea - base; const VkBuffer mb = bufs[B_MIRROR].b, hb = b.b; cmd_fn([=](VkCommandBuffer cb) { VkBufferCopy c{ from, 0, size }; vkCmdCopyBuffer(cb, mb, hb, 1, &c); barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); }, "post effects: check");
    batch_wait(cur->id); std::vector<u8> r(size); for (u32 k = 0; k < size; k += 4) { u32 v; memcpy(&v, b.mem.map + k, 4); v = __builtin_bswap32(v); memcpy(&r[k], &v, 4); } buffer_destroy(b); return r;
}
static void check_frame(u32 ea) { // KZ_POST_CHECK at 1280x720: guest memory holds what the SPUs made of the same frame; ours is read back from the picture that is shown
    const u32 w = W, h = H; const VkDeviceSize px = (VkDeviceSize)w * h * 4; const std::vector<u8> b = image_read(out, 4); image_use(out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false); // bytes B, G, R, A: the words below
    guest_read(ea, (u32)px); const u32* g = (const u32*)guest(ea); u64 off = 0, more = 0, a_off = 0; u32 worst = 0; // colour (off, more, worst) and alpha apart: MLAA writes alpha nearly everywhere
    for (u32 k = 0; k < w * h; k++) { u32 v; memcpy(&v, &b[k * 4], 4); const u32 s = __builtin_bswap32(g[k]); a_off += (v >> 24) != (s >> 24); bool o = false, f = false; for (int c = 0; c < 24; c += 8) { const int x = std::abs((int)(v >> c & 255) - (int)(s >> c & 255)); o |= x != 0; f |= x > 1; worst = std::max(worst, (u32)x); } off += o; more += f; }
    static u64 frames, all_off, all_more, all, most; frames++; all_off += off; all_more += more; all += (u64)w * h; most = std::max(most, off);
    static bool big; if (static const char* dir = getenv("KZ_POST_CHECK_DUMP"); dir && (frames == 60 || (off > 1000 && frames > 3000 && !big && (big = true)))) { // frame 60, and the first frame after 3000 with more than 1000 pixels off (the later one overwrites)
         char n[512]; snprintf(n, sizeof n, "%s/gpu.bin", dir); if (FILE* f = fopen(n, "wb")) { fwrite(b.data(), 1, px, f); fclose(f); } snprintf(n, sizeof n, "%s/spu.bin", dir); if (FILE* f = fopen(n, "wb")) { fwrite(g, 1, px, f); fclose(f); } kz_log("post check: frame %llu written to %s", (unsigned long long)frames, dir); }
    if (frames <= 10 || frames % 300 == 0 || off > 5000) { static u32 said; if (frames <= 10 || frames % 300 == 0 || ++said <= 40) kz_log("post check: frame %llu: colour differs in %llu of %u pixels, by more than 1 in %llu, worst %u; alpha in %llu; so far %.4f%% of the pixels differ, %.4f%% by more than 1, at most %llu in a frame", (unsigned long long)frames, (unsigned long long)off, w * h, (unsigned long long)more, worst, (unsigned long long)a_off, 100.0 * all_off / all, 100.0 * all_more / all, (unsigned long long)most); }
}
static void run(const Frame& f) {
    pass_end(); const Plan& p = f.plan; const VkPipelineLayout pl = layout; const VkDescriptorSet ds = set;
    if (!set) size_for(FW, FH); // a graph before any scene
    u32 lo, hi; kz3post::window(p, lo, hi); if (f.eff) { lo = std::min(lo, f.eff); hi = std::max(hi, f.eff + EW * EH * 4); } mirror_for(lo, hi); const VkBuffer mb = bufs[B_MIRROR].b;
    // pictures that no step of this graph makes come from outside: the RSX drew them (they are copied on the GPU), or they are in memory
    std::vector<kz3post::Range> made, got; auto need = [&](u32 ea, u32 pitch, u32 h) {
        if (!ea) return; const u32 size = pitch * h; for (auto& r : made) if (r.hits(ea, size)) return; for (auto& r : got) if (r.a <= ea && ea + size <= r.e) return; got.push_back({ ea, ea + size });
        if (surface_to_buffer(ea, pitch, h, mb, ea - base)) return;
        static std::map<u32, u32> said; if (said[ea]++ < 3) kz_log("post effects: the picture at %08X (rows of %u bytes, %u rows) comes from memory", ea, pitch, h);
        guest_read(ea, size); ring_room(size + 64, 0); RingPtr r = ring_alloc(size, 16); const u32* g = (const u32*)guest(ea); u32* o = (u32*)r.p; for (u32 k = 0; k < size / 4; k++) o[k] = __builtin_bswap32(g[k]);
        const VkDeviceSize from = r.off, to = ea - base; const VkBuffer rb = ring.b; cmd_fn([=](VkCommandBuffer cb) { VkBufferCopy c{ from, to, size }; vkCmdCopyBuffer(cb, rb, mb, 1, &c); }, "post effects: inputs"); };
    static Plan with; const bool cuts = vk.cuts && (with = p, kz3post::tables(with)) && with.params.size() * 4 <= PARAMS; const Plan& q = cuts ? with : p; // the parameters and the tables of the shader with the card's own arithmetic
    std::vector<Step> st; std::string why; if (!kz3post::steps(q, base, area / 4, st, why, (area + PARAMS) / 4)) { static u32 n; if (++n <= 5) kz_log("post effects: %s", why.c_str()); st.clear(); } // post.cpp asked before
    // the fine ones at the size the player chose, if the pictures they need are there in it (not in the first frame after a change)
    const bool plain = post_off & FX_MLAA && !post_check; // ANTI-ALIASING off: the effects go over the scene as it was drawn
    std::vector<Step> one; bool direct = false, same = false; std::function<void()> copies; // direct: the fine ones in one pass, from the pictures where they are; same: they are as large as the frame, and that pass lays them over it too
    u32 scale = 1; if (post_scale > 1 && f.frame && f.eff && !post_check && !st.empty()) {
        std::vector<Step> up; kz3post::Lifted l; const u32 row = EW * 4; bool ok = kz3post::lift(st, (s32)((f.eff - base) / 4), (s32)post_scale, up, l); const auto from = [&](s32 word) { return base + (u32)word * 4; }; const auto there = [&](s32 word) { return !word || surface_to_buffer(from(word), row, EH, VK_NULL_HANDLE, 0, post_scale, true); };
        static u32 said, missed; if (!ok && ++said <= 3) kz_log("post effects: a graph that is not made at a higher resolution"); if (ok && !(there(l.colour) && there(l.fuzzy))) { ok = false; if (++missed <= 3 || missed % 1000 == 0) kz_log("post effects: a frame at the console's size, its pictures are not there in the larger one (time %u)", missed); }
        if (ok) { hi_for(post_scale); ok = there(l.colour) && there(l.fuzzy); } // making room waits for the card, and that may have given a picture back
        if (ok) { scale = post_scale; same = W == EW * scale && H == EH * scale && !hi_apart; direct = storage_formats && hi_way != 'o' && kz3post::fuse(up, same, plain, one); if (static u32 n; !direct && hi_way != 'o' && ++n <= 3) kz_log("post effects: at the higher resolution a pass for each effect");
            if (direct) { VkImageView v[2] = { colour_view, fuzzy_view }; const s32 w[2] = { l.colour, l.fuzzy }; for (int k = 0; k < 2; k++) if (w[k]) { Image* i = surface_fine(from(w[k]), row, EH, scale); v[k] = image_view(i, VK_IMAGE_VIEW_TYPE_2D, i->fmt, VK_IMAGE_ASPECT_COLOR_BIT); direct &= i->fmt == VK_FORMAT_B8G8R8A8_UNORM; }
                if (direct && (v[0] != colour_view || v[1] != fuzzy_view)) { batch_wait(cur->id); colour_view = v[0]; fuzzy_view = v[1]; describe(); static u32 n; if (++n <= 5 || n % 1000 == 0) kz_log("post effects: at the higher resolution from the pictures where they are, in one pass%s (time %u)", same ? " with the frame" : "", n); } }
            copies = [=, c = l.colour, z = l.fuzzy] { if (c) surface_to_buffer(base + (u32)c * 4, row, EH, bufs[B_FINAL].b, 0, scale); if (z) surface_to_buffer(base + (u32)z * 4, row, EH, bufs[B_FINAL].b, eff_size(scale), scale); }; if (!direct) copies(); st = std::move(up); }
    } else if (post_scale == 1) hi_for(1);
    // what the steps at the console's size read (the fine ones have their own)
    const auto reads = [&](u32 ea, u32 size) { if (scale == 1) return true; const u32 a = (ea - base) / 4, n = (size + 3) / 4; const auto on = [&](s32 at, s32 words) { return at && words && (u32)at < a + n && a < (u32)(at + words); }; for (auto& s : st) if (s.op < kz3post::OPS && (on(s.c.src, s.c.ss * s.c.sh) || on(s.c.src2, s.c.ss2 * s.c.sh2) || on(s.c.dst, s.c.ds * s.c.h) || on(s.c.pic, (s32)s.pic_words))) return true; return false; };
    const auto want = [&](u32 ea, u32 pitch, u32 h) { if (ea && reads(ea, pitch * h)) need(ea, pitch, h); };
    for (auto& n : p.nodes) { for (int k = 0; k < 2; k++) want(n.in[k], n.is[k], n.ih[k]); if (n.pic) want(n.pic, n.pic_size, 1); if (n.in[2]) want(n.dst, n.ds, n.h); made.push_back({ n.dst, n.dst + n.ds * n.h }); }
    if (f.eff && scale == 1) need(f.eff, EW * 4, EH);
    if (static const char* list = getenv("KZ_POST_STEPS"); list) { static std::map<size_t, u32> seen; size_t key = scale; for (auto& s : st) key = key * 31 + s.op + s.c.kind * 7; if (seen[key]++ == 200) for (auto& s : st) kz_log("post step %u%s kind %d: %dx%d dst %X/%d src %X/%d %dx%d src2 %X/%d %dx%d param %X pic %X wide %d", s.op, s.wait ? " wait" : "", s.c.kind, s.c.w, s.c.h, s.c.dst, s.c.ds, s.c.src, s.c.ss, s.c.sw, s.c.sh, s.c.src2, s.c.ss2, s.c.sw2, s.c.sh2, s.c.param, s.c.pic, s.c.wide); } // tests: the steps of a graph, once for each kind of graph
    const kz3post::Gpu g{ layout, set, fx_for(scale, false, cuts), mlaa, mb, bufs[B_SCENE].b, bufs[B_SCRATCH].b, bufs[B_CORNER].b }; const VkDeviceSize params_at = area;
    std::vector<kz3post::Meter> me; if (!st.empty()) me = kz3post::meters(p); constexpr u32 PLACES = 16, SUMS = kz3post::SUMS * 4; if (!meter_back.b) { meter_back = buffer_create(PLACES * SUMS, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true); for (u32 k = 0; k < PLACES; k++) meter_free.push_back(k); }
    const bool metering = !me.empty() && !meter_free.empty(); const u32 place = metering ? meter_free.back() : 0; if (metering) meter_free.pop_back(); const VkBuffer back = meter_back.b;
    std::vector<u8> ours, ours_low; Buffer kept{}; const VkDeviceSize all_words = (VkDeviceSize)area + PARAMS + SUMS; const bool sched = direct || (scale == 1 && f.frame && !st.empty() && hi_way != 'o'), both = sched && hi_way == 'c'; if (sched && !direct) one = st;
    if (sched) { // MLAA's stages beside the small steps, one barrier for all that can run at the same time
        if (both) { kept = buffer_create(all_words, USAGE, false); cmd_fn([=, k = kept.b](VkCommandBuffer cb) { barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferCopy c{ 0, 0, all_words }; vkCmdCopyBuffer(cb, mb, k, 1, &c); }); }
        if (!plain) { std::vector<Step> t; for (u32 n : kz3post::MLAA_ORDER) { Step s{}; s.op = kz3post::MLAA_STAGE + n; t.push_back(s); } one.insert(one.begin(), t.begin(), t.end()); }
        std::vector<u32> round = kz3post::rounds(one); if (same) image_use(out, VK_IMAGE_LAYOUT_GENERAL, true); kz3post::Gpu d = g; d.pipes = fx_for(scale, direct, cuts);
        static const bool split = marks_on && getenv("KZ_POST_SPLIT"); if (split) { // tests: KZ_GPU_PASSES with a line for each step, one after the other
            cmd_fn([params = q.params, d, params_at](VkCommandBuffer cb) { vkCmdFillBuffer(cb, d.mirror, params_at + PARAMS, SUMS, 0); if (!params.empty()) vkCmdUpdateBuffer(cb, d.mirror, params_at, params.size() * 4, params.data()); barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT); });
            static std::map<u32, std::string> called; for (auto& s : one) { auto& n = called[s.op]; if (n.empty()) n = "post step " + std::to_string(s.op); cmd_fn([s, d, w = W, h = H](VkCommandBuffer cb) { kz3post::record_rounds(cb, { s }, { 0 }, d, w, h); }, n.c_str(), 5000 + s.op); }
        } else
        cmd_fn([one = std::move(one), round = std::move(round), params = q.params, d, params_at, metering, place, back, w = W, h = H](VkCommandBuffer cb) {
            vkCmdFillBuffer(cb, d.mirror, params_at + PARAMS, SUMS, 0); if (!params.empty()) vkCmdUpdateBuffer(cb, d.mirror, params_at, params.size() * 4, params.data());
            barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT); // image_use readies a picture for fragment shaders: these are read by compute shaders
            kz3post::record_rounds(cb, one, round, d, w, h);
            if (metering) { VkBufferCopy c{ params_at + PARAMS, (VkDeviceSize)place * SUMS, SUMS }; vkCmdCopyBuffer(cb, d.mirror, back, 1, &c); barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); } }, "post effects: graph and MLAA");
    }
    const auto over = [&](bool from_buffer) { // the effects' picture laid over the frame
        const VkPipeline up = pipes[plain ? UPSAMPLE_PLAIN : UPSAMPLE]; const u32 w = W, h = H; (void)from_buffer; image_use(out, VK_IMAGE_LAYOUT_GENERAL, true);
        cmd_fn([=](VkCommandBuffer cb) {
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
            const Push q{ (s32)w, (s32)h, (s32)(EW * scale), (s32)(EH * scale), (s32)(EW * scale) }; vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, up); vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof q, &q); vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1); // into the picture that is shown
            barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
        }, "post effects: Upsample over the frame"); };
    if (direct && !same) over(true); const auto small = [&] { const VkBuffer eb = bufs[B_EFF].b; const VkDeviceSize eff_at = f.eff - base; cmd_fn([=](VkCommandBuffer cb) { VkBufferCopy c{ eff_at, 0, EW * EH * 4 }; vkCmdCopyBuffer(cb, mb, eb, 1, &c); barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT); }, "post effects: effects' picture"); };
    if (sched && !direct) { small(); over(true); }
    const auto raw = [&](VkBuffer from, VkDeviceSize size) { Buffer b = buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true); cmd_fn([=, hb = b.b](VkCommandBuffer cb) { barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferCopy c{ 0, 0, size }; vkCmdCopyBuffer(cb, from, hb, 1, &c); }); batch_wait(cur->id); std::vector<u8> r(b.mem.map, b.mem.map + size); buffer_destroy(b); return r; };
    if (both) { ours = image_read(out, 4); ours_low = raw(mb, area); cmd_fn([=, k = kept.b](VkCommandBuffer cb) { barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT); VkBufferCopy c{ 0, 0, all_words }; vkCmdCopyBuffer(cb, k, mb, 1, &c); }); if (copies) copies(); }
    if (!sched || both) cmd_fn([st = std::move(st), params = q.params, g, params_at, metering, place, back](VkCommandBuffer cb) {
        vkCmdFillBuffer(cb, g.mirror, params_at + PARAMS, SUMS, 0); if (!params.empty()) vkCmdUpdateBuffer(cb, g.mirror, params_at, params.size() * 4, params.data());
        barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
        kz3post::record(cb, st, 0, st.size(), g);
        if (metering) { VkBufferCopy c{ params_at + PARAMS, (VkDeviceSize)place * SUMS, SUMS }; vkCmdCopyBuffer(cb, g.mirror, back, 1, &c); barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); } }, "post effects: graph");
    if (metering) cur->done.push_back([me, place, serial = f.serial] { // nobody waits for it: the engine takes the newest there is
        const u32* s = (const u32*)(meter_back.mem.map + place * SUMS); std::lock_guard g(lock); u32 k = 0; for (auto& m : me) { const u32 sum = kz3post::meter_sum(m, s); if (k < 4) metered[k++] = { m.ea, sum, serial }; if (post_check) meter_check(serial, m.ea, 0, sum); } meter_free.push_back(place); });
    if (!f.frame) return;
    // the frame: MLAA on the scene, then the picture of the effects laid over it
    const u32 w = W, h = H; if (scale == 1 && (!sched || both)) small();
    // the first stage ran when the scene was taken
    if (!plain && !sched) cmd_fn([=](VkCommandBuffer cb) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); for (u32 n : kz3post::MLAA_ORDER) { kz3post::mlaa_barrier(cb); kz3post::record_mlaa(cb, g, w, h, n); } kz3post::mlaa_barrier(cb); }, "post effects: MLAA");
    if (!sched || both) over(false);
    if (both) { // KZ_POST_HI=check
        const std::vector<u8> old = image_read(out, 4), old_low = raw(mb, area); buffer_destroy(kept); u64 off = 0, more = 0, low = 0; u32 worst = 0; for (size_t k = 0; k < old.size(); k += 4) { bool o = false, m = false; for (int c = 0; c < 4; c++) { const u32 d = (u32)std::abs((int)old[k + c] - (int)ours[k + c]); o |= d != 0; m |= d > 1; worst = std::max(worst, d); } off += o; more += m; } for (size_t k = 0; k < old_low.size(); k += 4) low += memcmp(&old_low[k], &ours_low[k], 4) != 0;
        static u64 n, all, all_more, all_low; static u32 most; n++; all += off; all_more += more; all_low += low; most = std::max(most, worst); if (n <= 5 || n % 20 == 0) kz_log("post effects both ways: frame %llu: %llu of %zu pixels differ, %llu by more than 1, worst %u; %llu words of the small pictures; in all %llu, %llu by more than 1, worst %u, small %llu", (unsigned long long)n, (unsigned long long)off, old.size() / 4, (unsigned long long)more, worst, (unsigned long long)low, (unsigned long long)all, (unsigned long long)all_more, most, (unsigned long long)all_low); }
    image_use(out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false); if (dumping >= 0) { mlaa_file("out"); dumping = -1; }
    if (post_check && !res_scaled()) check_frame(f.frame);
}

// The engine's last draws take the finished frame and results of the graph from main memory as textures: the ones made here take their place.
u32 kz3_post_frame() { return scene_dst.load(std::memory_order_relaxed); } // where the frame with its effects lies in main memory, whoever makes it
Image* kz3_post_texture(const TexDesc& d) {
    if (gpu_off || !post_on_gpu.load(std::memory_order_acquire)) return nullptr; const bool frame = d.ea == scene_dst.load(std::memory_order_relaxed); if (!frame && (d.ea < win_lo.load(std::memory_order_relaxed) || d.ea >= win_hi.load(std::memory_order_relaxed))) return nullptr;
    if (frame && !post_check) { // a scene whose copy was left out, and no graph came for it: it is shown as it is, which is what memory would have held
        static u64 shown; const u64 now = scene_serial; std::unique_lock g(lock); if (!have_pending && left_out.serial == now && submitted_scene != now) { g.unlock();
            if (shown != now) { shown = now; pass_end(); image_use(out, VK_IMAGE_LAYOUT_GENERAL, true); const VkPipeline cp = pipes[COPY]; const VkPipelineLayout pl = layout; const VkDescriptorSet ds = set; const u32 w = W, h = H;
                cmd_fn([=](VkCommandBuffer cb) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp); const Push q{ (s32)w, (s32)h, (s32)EW, (s32)EH, (s32)EW }; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof q, &q); vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
                    kz3post::barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT); }, "post effects: scene as it is");
                image_use(out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false); static u32 n; if (++n <= 5 || n % 1000 == 0) kz_log("post effects: a frame without a graph; the scene is shown as it is (time %u)", n); }
            out->last_batch = cur->id; return out; } }
    { std::unique_lock g(lock); if (have_pending) { bool ours = d.ea == pending.frame && pending.frame; for (auto& n : pending.plan.nodes) ours |= n.dst == d.ea; if (ours) { std::swap(done, pending); have_pending = false; have_done = true; run_serial++; g.unlock(); run(done); } } if (!have_done) return nullptr; }
    if (done.frame && d.ea == done.frame) { // the finished picture
        if (d.w != FW || d.h != FH || (d.fmt & 0x9F) != 0x85 || !d.linear || d.levels != 1 || d.pitch != FW * 4) { static u32 n; if (++n <= 3) kz_log("post effects: the frame at %08X is read as a texture of another shape (%ux%u, format %X); it shows what memory holds", d.ea, d.w, d.h, d.fmt); return nullptr; }
        if (post_check && !res_scaled()) return nullptr; // the SPUs' picture is shown, as without the check
        out->last_batch = cur->id; return out; }
    const Node* n = nullptr; for (auto& x : done.plan.nodes) if (x.dst == d.ea) n = &x; if (!n) return nullptr;
    if (n->bpp != 4 || d.w != n->w || d.h != n->h || d.pitch != n->ds || !d.linear || d.levels != 1 || (d.fmt & 0x9F) != 0x85) { static u32 k; if (++k <= 3) kz_log("post effects: the picture at %08X is read as a texture of another shape (%ux%u, format %X); it shows what memory holds", d.ea, d.w, d.h, d.fmt); return nullptr; }
    struct Out { u32 ea, w, h; Image* i; u64 serial, checked = 0; }; static std::vector<Out> outs; Out* o = nullptr; for (auto& x : outs) if (x.ea == d.ea && x.w == d.w && x.h == d.h) o = &x;
    if (!o) { outs.push_back({ d.ea, d.w, d.h, image_create({ VK_FORMAT_B8G8R8A8_UNORM, d.w, d.h, 1, 1, 1, 1, false, true, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT }), 0 }); o = &outs.back(); kz_log("post effects: the picture at %08X (%ux%u) is a texture of the last draws", d.ea, d.w, d.h); }
    if (o->serial != run_serial) { o->serial = run_serial; pass_end(); image_use(o->i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true); VkBufferImageCopy c{}; c.bufferOffset = d.ea - base; c.bufferRowLength = d.pitch / 4; c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; c.imageExtent = { d.w, d.h, 1 }; VkImage i = o->i->i; VkBuffer buf = bufs[B_MIRROR].b;
        cmd_fn([=](VkCommandBuffer cb) { vkCmdCopyBufferToImage(cb, buf, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c); }, "post effects: results"); image_use(o->i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false); }
    if (post_check && o->checked != run_serial) { // guest memory holds what the SPUs made of the same frame
        o->checked = run_serial; const u32 size = d.pitch * d.h; const auto b = mirror_read(d.ea, size); static std::map<u32, std::array<u64, 5>> sums; auto& s = sums[d.ea]; guest_read(d.ea, size); const u8* g = guest(d.ea); u32 worst = 0, at = 0; u64 off = 0, more = 0;
        for (u32 k = 0; k < size; k++) { const u32 x = b[k] > g[k] ? b[k] - g[k] : g[k] - b[k]; off += x != 0; more += x > 1; if (x > worst) { worst = x; at = k; } }
        s[0]++; s[1] += size; s[2] += off; s[3] += more; s[4] = std::max<u64>(s[4], worst); if (off) { static u32 k; if (++k <= 20 || k % 100 == 0) kz_log("post check: %08X differs: %llu of %u values, %llu by more than 1, worst %u at x %u y %u channel %u (%u, SPU %u)", d.ea, (unsigned long long)off, size, (unsigned long long)more, worst, at % d.pitch / 4, at / d.pitch, at % 4, b[at], g[at]); }
        if (s[0] <= 3 || s[0] % 300 == 0) kz_log("post check: %08X (%ux%u): %llu frames, %.4f%% of the values off by one, %llu by more, worst %llu", d.ea, d.w, d.h, (unsigned long long)s[0], 100.0 * (s[2] - s[3]) / s[1], (unsigned long long)s[3], (unsigned long long)s[4]); }
    if (post_check) return nullptr; // the SPUs' pictures are shown, as without the check
    o->i->last_batch = cur->id; return o->i;
}
}
