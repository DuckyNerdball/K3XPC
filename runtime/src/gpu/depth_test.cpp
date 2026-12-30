// AMD: does this card read the copy of the depth in the order the engine's programs ask for? (K2XPC, GitHub issue 30: an RX 580, driver 26.11.2)
//
// The depth is copied into a colour image, B8G8R8A8, whose alpha is its high byte, and the engine's programs read the bytes in another order: high, middle, low (remap AA93). As a view with that order the
// RX 580 reads high + middle - low for the high byte wherever the depth is nearly flat and the image therefore stays packed: it unpacks the colours as if alpha were where the view puts it. Fog, light beams
// and haze then hide behind a depth that is not there. In its own order the same image is read rightly, so on such a card the copy is written in the order the programs want (vk.depth_ordered,
// surface_ordered). Chips of that generation get it without asking; every other AMD card with the maker's driver is tried when the game starts.
// Cards with a D24S8 format (NVIDIA) mostly read the depth image itself (TK_DEPTH) and never make this copy, and so does Mesa on AMD (vk.depth_direct); with AMD's own driver it is every read of the depth.
// KZ_DEPTH_ORDER=1 or 0 decides by hand; KZ_DEPTH_TEST=1 tries any card, 0 leaves test and list out; KZ_DEPTH_FAULT=3 imitates the fault (the numbers are K2XPC's; its other faults are of two-sample surfaces,
// which Killzone 3 does not have). To try it on NVIDIA: KZ_D32=1 as well.
#include "memory.h"
#include "../gcm.h"
#include "../runtime.h"
#include <cstdlib>

namespace rsx {
u32 depth_fault() { static const u32 f = [] { const char* e = getenv("KZ_DEPTH_FAULT"); return e && *e == '3' ? 512u : 0u; }(); return f; }
namespace {
constexpr u32 W = 1920, H = 1080;
// Nearly flat planes in bands, as walls that face the camera: drawn, copied as every depth is, and read through a view that changes the order, against the same copy put in that order by the program.
// The share of texels that differ.
double reordered() {
    ImageDesc d{ vk.depth24, W, H }; d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; // as surface_get
    Image* z = image_create(d), * t = color_image(VK_FORMAT_B8G8R8A8_UNORM, W, H), * a = color_image(t->fmt, W, H), * b = color_image(t->fmt, W, H);
    pass_end(); image_use(z, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, true); TargetKey k; k.samples = 1; k.depth = (u16)z->fmt;
    VkRenderPass rp = render_pass(k); VkImageView v = image_view(z, VK_IMAGE_VIEW_TYPE_2D, z->fmt, z->aspect, SW_ID, 0, 1); VkFramebuffer fb = framebuffer(rp, &v, 1, W, H); VkPipeline p = util_pipeline(U_PLANE, k, 0, true, 0);
    cmd_fn([=](VkCommandBuffer cb) {
        VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; bi.renderPass = rp; bi.framebuffer = fb; bi.renderArea = { { 0, 0 }, { W, H } }; vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment c{ VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT }; c.clearValue.depthStencil = { 1, 0 }; VkClearRect r{ bi.renderArea, 0, 1 }; vkCmdClearAttachments(cb, 1, &c, 1, &r); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        VkViewport vp{ 0, 0, (float)W, (float)H, 0, 1 }; vkCmdSetViewport(cb, 0, 1, &vp); UtilPush push; vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
        for (u32 n = 0; n < 8; n++) { VkRect2D s{ { 0, (s32)(H / 8 * n) }, { W, H / 8 } }; vkCmdSetScissor(cb, 0, 1, &s); vkCmdDraw(cb, 3, 1, 0, n); } vkCmdEndRenderPass(cb); });
    convert(U_DEPTH_TO_TEXEL, t, z, UtilPush{}, false, 0);
    UtilPush q, o; o.flags |= 256; if (depth_fault()) q.flags |= 256 | 512;
    convert(U_TEXEL_ORDER, a, t, q, false, 0, nullptr, q.flags ? SW_ID : SW_A | SW_R << 3 | SW_G << 6 | SW_B << 9); convert(U_TEXEL_ORDER, b, t, o, false, 0);
    const std::vector<u8> x = image_read(a, 4), y = image_read(b, 4); u64 bad = 0; for (size_t n = 0; n < x.size(); n += 4) bad += memcmp(&x[n], &y[n], 4) != 0;
    batch_wait(cur->id); for (Image* i : { z, t, a, b }) { framebuffers_drop(i); image_release(i); } return (double)bad / (x.size() / 4);
}
}
void depth_order_choose() {
    static const bool once = [] {
        const char* e = getenv("KZ_DEPTH_ORDER"), * m = getenv("KZ_DEPTH_TEST"); const int want = e ? atoi(e) : -1, mode = m ? atoi(m) : -1; const bool amd = vk.props.vendorID == 0x1002 && vk.maker_driver; const u32 id = vk.props.deviceID;
        const bool known = amd && ((id >= 0x67C0 && id < 0x6800) || (id >= 0x6980 && id < 0x69A0) || id == 0x6FDF || (id >= 0x694C && id < 0x6950) || (id >= 0x6920 && id < 0x6940) || (id >= 0x7300 && id < 0x7310) || (id >= 0x9870 && id < 0x9880) || id == 0x98E4); // third generation of GCN: RX 460 to RX 590, Vega M, R9 285 and 380, Fury, Carrizo, Stoney
        vk.depth_ordered = want == 1 || (want != 0 && mode != 0 && known);
        if (want != 0 && mode != 0 && (amd || mode >= 1)) {
            const u64 t0 = gcm_time_ns(); const double w = reordered(); if (w >= 1e-4) vk.depth_ordered = true; // a known chip gets it also where the test shows nothing
            kz_log("depth test: copy of the depth read in another order: %s (%.1f %% of the texels); device %04X%s, %.0f ms", w < 1e-4 ? "right" : "WRONG", w * 100, id, known ? ", a chip that is known to misread it" : "", (gcm_time_ns() - t0) / 1e6);
        }
        if (vk.depth_ordered) kz_log("gpu: the copy of the depth is kept in the order the programs read it"); return true; }();
    (void)once;
}
}
