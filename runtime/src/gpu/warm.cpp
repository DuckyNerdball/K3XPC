// A graphics card that has nothing to do goes to sleep: on loading screens the RTX 3080 falls from 1935 to 210 MHz, and it takes 0.1 to 0.2 s to come back once the level is drawn. Until then each frame
// takes the card 17 to 23 ms where it takes 5 otherwise, so play began with a stutter after every load. So while frames come that draw next to nothing the card gets a little work of its own, a picture
// copied to and fro that nobody sees, just enough of it to stay awake; none as soon as there is something to draw.
//
// The copies are timed by themselves (28 December 2026). Before, their number followed from the time of whatever batches had finished since the last flip, which are those of one or two flips earlier, with fewer
// copies: on a card slower than the one this was made on the number then grew from flip to flip, up to 2000. On an RX 6700 XT and a ROG Ally it took the card 25 to over 33 ms a frame, and as work goes on until the
// archives have been quiet for 5 s, the first film ran in slow motion for as long. Now also: at most a 120th of a second in any frame, whatever the clock; nothing during the films of the start, after which no level
// comes; and nothing on graphics built into the processor, which share its power and wake at once.
#include "state.h"
#include "pipeline.h"
#include "../gcm.h"
#include "../runtime.h"
#include <algorithm>
#include <cstdlib>
u64 fs_archive_quiet_ms(); // fs.cpp
bool movie_start_films();  // movie_pause.cpp
namespace rsx {
namespace { struct Slot { u64 batch = 0; u32 n = 0; }; constexpr u32 SLOTS = 8; Slot slots[SLOTS]; VkQueryPool times = VK_NULL_HANDLE; u32 next_slot; double full, rate, before_rate; } // copies a millisecond: at the fastest clock seen so far, now, and the time before
static double warm_measure() { // ms the last finished ones took
    static double last = 0; for (Slot& s : slots) { if (!s.batch || s.batch > batch_finished()) continue; const u32 i = (u32)(&s - slots); u64 t[2]; if (vkGetQueryPoolResults(vk.dev, times, i * 2, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0]) {
        const double ms = (double)(t[1] - t[0]) * vk.props.limits.timestampPeriod / 1e6; last = ms; if (ms > .02) { before_rate = rate; rate = s.n / ms; full = std::max(full, std::min(rate, before_rate)); } } s.batch = 0; } // twice in a row, so that one odd time does no harm
    return last;
}
u32 warm_copies(double full, double rate, double percent) { // for the next frame: as many as take the card that share of a 120th at its full clock. At a low clock it is busy longer, and the driver raises it; but never longer than a whole 120th
    if (full <= 0 || rate <= 0) return 4; return (u32)std::clamp(std::min(full * 8.33 * percent / 100., rate * 8.33), 1., 2000.);
}
void warm_flip(u32 draws) { // queue thread, in each flip before its batch goes out
    static const int percent = [] { if (const char* e = getenv("KZ_WARM")) return atoi(e); return vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 30 : 0; }(); static u32 quiet; static Image* im[2]; // KZ_WARM: how much of the time the card is to work, per cent; 0: not at all
    if (draws > 60) { quiet = 0; return; } if (++quiet == 60) pipeline_idle(); if (fs_archive_quiet_ms() > 5000) { quiet = std::min(quiet, 61u); return; } /* a loading screen draws some 30 things, as a menu does; but only behind one is a level read */ if (!percent || quiet < 4 || movie_start_films()) return;
    if (!times) { VkQueryPoolCreateInfo qp{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; qp.queryType = VK_QUERY_TYPE_TIMESTAMP; qp.queryCount = SLOTS * 2; VKC(vkCreateQueryPool(vk.dev, &qp, nullptr, &times)); }
    const double took = warm_measure(); Slot& s = slots[next_slot]; if (s.batch) return; // its answer has not come yet: the card is behind, nothing more for it
    for (auto& i : im) if (!i) i = image_create({ VK_FORMAT_B8G8R8A8_UNORM, 1280, 720, 1, 1, 1, 1, false, false, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT });
    static const u32 slower = [] { const char* e = getenv("KZ_WARM_TIMES"); return e ? (u32)std::max(1, atoi(e)) : 1u; }(); // tests: a card so many times slower, each copy made that often
    pass_end(); image_use(im[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false); image_use(im[1], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true); const VkImage a = im[0]->i, b = im[1]->i; const u32 n = warm_copies(full, rate, percent), q = next_slot * 2; s.batch = cur->id; s.n = n; next_slot = (next_slot + 1) % SLOTS;
    cmd_fn([=](VkCommandBuffer cb) { VkImageBlit r{}; r.srcSubresource = r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r.srcOffsets[1] = { 1279, 719, 1 }; r.dstOffsets[1] = { 1280, 720, 1 }; VkMemoryBarrier m{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; m.srcAccessMask = m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdResetQueryPool(cb, times, q, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, times, q);
        for (u32 k = 0; k < n * slower; k++) { vkCmdBlitImage(cb, a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_LINEAR); vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m, 0, nullptr, 0, nullptr); }
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, times, q + 1); }, "warm");
    if (static const bool log = getenv("KZ_WARM_LOG") != nullptr; log && quiet % 10 == 0) kz_log("warm: %u copies; the last ones took %.2f ms, %.1f a ms, at best %.1f", n, took, rate, full);
}
}
