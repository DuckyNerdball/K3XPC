#include "icons.h"
#include "memory.h"
#include "watch.h"
#include "../runtime.h"
#include "../rsx_backend.h"
#include <algorithm>
#include <array>
#include <unordered_map>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include "../gcm.h"

namespace rsx {
u32 guest_tick = 1, texture_epoch = 1; u64 stat_texture_hashes, stat_texture_uploads, stat_texture_bytes;
u8* guest(u32 ea) { return g_mem + ea; }
u8* video_view(u32 ea, u32 n) { return g_video && ea >= 0xC0000000 && (u64)ea + n <= 0xC0000000ull + 0x0F900000 ? g_video + (ea - 0xC0000000) : nullptr; }

// Channel sources are given as Vulkan components after upload. A = 0 and so on follow the RSX remap order A, R, G, B.
static const struct { u8 code; Format f; } FORMATS[] = {
    { 0x81, { VK_FORMAT_R8_UNORM, VK_FORMAT_UNDEFINED, 1, 1, 0, SW_R, SW_R, SW_R, SW_R } },                                                  // B8
    { 0x82, { VK_FORMAT_A1R5G5B5_UNORM_PACK16, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_A, SW_R, SW_G, SW_B } },
    { 0x83, { VK_FORMAT_B4G4R4A4_UNORM_PACK16, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_A, SW_B, SW_G, SW_R, 12 } },                                 // ARGB rotated to RGBA, read as BGRA
    { 0x84, { VK_FORMAT_R5G6B5_UNORM_PACK16, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_1, SW_R, SW_G, SW_B } },
    { 0x85, { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, 4, 1, 4, SW_A, SW_R, SW_G, SW_B } },
    { 0x86, { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, 4, 0, SW_A, SW_R, SW_G, SW_B } },
    { 0x87, { VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK, 16, 4, 0, SW_A, SW_R, SW_G, SW_B } },
    { 0x88, { VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, 16, 4, 0, SW_A, SW_R, SW_G, SW_B } },
    { 0x8B, { VK_FORMAT_R8G8_UNORM, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_G, SW_R, SW_G, SW_R } },                                                // G8B8: B in the low byte
    { 0x90, { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_UNDEFINED, 4, 1, 4, SW_R, SW_R, SW_R, SW_R, 0, true } },                                // DEPTH24_D8
    { 0x92, { VK_FORMAT_D16_UNORM, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_R, SW_R, SW_R, SW_R, 0, true } },                                        // DEPTH16
    { 0x94, { VK_FORMAT_R16_UNORM, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_1, SW_R, SW_1, SW_R } },                                                 // X16
    { 0x95, { VK_FORMAT_R16G16_UNORM, VK_FORMAT_UNDEFINED, 4, 1, 4, SW_G, SW_R, SW_G, SW_R } },                                              // Y16_X16
    { 0x97, { VK_FORMAT_A1R5G5B5_UNORM_PACK16, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_A, SW_R, SW_G, SW_B, 1 } },                                  // R5G5B5A1
    { 0x9A, { VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_UNDEFINED, 8, 1, 2, SW_A, SW_R, SW_G, SW_B } },
    { 0x9B, { VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_UNDEFINED, 16, 1, 4, SW_A, SW_R, SW_G, SW_B } },
    { 0x9C, { VK_FORMAT_R32_SFLOAT, VK_FORMAT_UNDEFINED, 4, 1, 4, SW_R, SW_R, SW_R, SW_R } },
    { 0x9D, { VK_FORMAT_A1R5G5B5_UNORM_PACK16, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_1, SW_R, SW_G, SW_B } },                                     // D1R5G5B5
    { 0x9E, { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, 4, 1, 4, SW_1, SW_R, SW_G, SW_B } },                                        // D8R8G8B8
    { 0x9F, { VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_UNDEFINED, 4, 1, 4, SW_G, SW_R, SW_G, SW_R } },                                             // Y16_X16_FLOAT
};
const Format* format_of(u32 code) { for (auto& f : FORMATS) if (f.code == (code & 0x9F)) return &f.f; return nullptr; }
// Ordered uploads (TexDesc::ordered). The bytes follow the table above: B8 has one byte for every channel; G8B8 is a big-endian unit with G in the
// high (first) byte and B in the low one, and the RSX channels A, R, G, B read G, B, G, B as in the table; A8R8G8B8 holds A, R, G, B in that order.
static const Format ORDERED = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, 4, 1, 4, SW_A, SW_R, SW_G, SW_B };
const u8* ordered_bytes(u32 fmt) {
    static const u8 b8[4] = { 0, 0, 0, 0 }, g8b8[4] = { 0, 1, 0, 1 }, argb[4] = { 0, 1, 2, 3 };
    switch (fmt & 0x9F) { case 0x81: return b8; case 0x8B: return g8b8; case 0x85: return argb; default: return nullptr; }
}
// Signed textures (TexDesc::sign): the same bytes read as two's complement, -128 .. 127 as -1 .. 1 (SNORM; -128 is -1, as Vulkan clamps it).
static const Format S_B8 = { VK_FORMAT_R8_SNORM, VK_FORMAT_UNDEFINED, 1, 1, 0, SW_R, SW_R, SW_R, SW_R }, S_G8B8 = { VK_FORMAT_R8G8_SNORM, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_G, SW_R, SW_G, SW_R },
    S_X16 = { VK_FORMAT_R16_SNORM, VK_FORMAT_UNDEFINED, 2, 1, 2, SW_1, SW_R, SW_1, SW_R }, S_Y16X16 = { VK_FORMAT_R16G16_SNORM, VK_FORMAT_UNDEFINED, 4, 1, 4, SW_G, SW_R, SW_G, SW_R };
const Format* signed_format(u32 fmt) { switch (fmt & 0x9F) { case 0x81: return &S_B8; case 0x8B: return &S_G8B8; case 0x94: return &S_X16; case 0x95: return &S_Y16X16; default: return nullptr; } }
const Format& host_format(const TexDesc& d) { return d.ordered ? ORDERED : d.sign ? *signed_format(d.fmt) : *format_of(d.fmt); }

// ---- measurements: KZ_CONV_LOG=1 says every 600 frames what the conversions between guest memory and the GPU cost, by kind
bool conv_log() { static const bool on = getenv("KZ_CONV_LOG") != nullptr; return on; }
static std::mutex conv_lock; static std::map<std::string, std::array<u64, 3>> conv; // calls, bytes, ns
void conv_note(const char* kind, bool swizzled, u32 w, u32 h, u32 bpp, u64 ns) {
    char k[96]; snprintf(k, sizeof k, "%s %s %ux%u x%u", kind, swizzled ? "swizzled" : "linear", w, h, bpp); std::lock_guard g(conv_lock); auto& c = conv[k]; c[0]++; c[1] += (u64)w * h * bpp; c[2] += ns;
}
void conv_report(u64 frames) {
    std::lock_guard g(conv_lock); std::vector<std::pair<u64, std::string>> v; u64 all = 0; for (auto& [k, c] : conv) { v.push_back({ c[2], k }); all += c[2]; }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; }); kz_log("conversions over %llu frames: %.2f ms per frame", (unsigned long long)frames, all / 1e6 / frames);
    for (size_t i = 0; i < v.size() && i < 10; i++) { auto& c = conv[v[i].second]; kz_log("  %6.3f ms/frame  %5.1f calls/frame  %7.0f KB/frame  %s", c[2] / 1e6 / frames, (double)c[0] / frames, c[1] / 1024.0 / frames, v[i].second.c_str()); }
    conv.clear();
}

// ---- layouts
static void swap_row(u8* dst, const u8* src, size_t n, u32 unit) {
    size_t i = 0;
    if (unit == 4) { const __m256i m = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); for (; i + 32 <= n; i += 32) _mm256_storeu_si256((__m256i*)(dst + i), _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(src + i)), m)); for (; i < n; i += 4) { u32 v; memcpy(&v, src + i, 4); v = __builtin_bswap32(v); memcpy(dst + i, &v, 4); } }
    else if (unit == 2) { const __m256i m = _mm256_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14, 1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14); for (; i + 32 <= n; i += 32) _mm256_storeu_si256((__m256i*)(dst + i), _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(src + i)), m)); for (; i < n; i += 2) { u16 v; memcpy(&v, src + i, 2); v = __builtin_bswap16(v); memcpy(dst + i, &v, 2); } }
    else memcpy(dst, src, n);
}
// Swizzled order interleaves the coordinate bits, x lowest; a coordinate that runs out of bits leaves the rest to the others.
struct Morton {
    u32 mx = 0, my = 0, mz = 0;
    Morton(u32 w, u32 h, u32 d) { for (u32 bit = 0, at = 0; 1u << bit < std::max({ w, h, d }); bit++) { if (1u << bit < w) mx |= 1u << at++; if (1u << bit < h) my |= 1u << at++; if (1u << bit < d) mz |= 1u << at++; } }
};
template <class T> static void unswizzle(u8* dst, u32 dpitch, u8* src, u32 w, u32 h, u32 d, bool reverse) {
    Morton m(w, h, d); u32 z = 0;
    for (u32 k = 0; k < d; k++, z = (z - m.mz) & m.mz) { u32 y = 0; for (u32 j = 0; j < h; j++, y = (y - m.my) & m.my) { T* row = (T*)(dst + (size_t)(k * h + j) * dpitch); u32 x = z | y; for (u32 i = 0; i < w; i++) { T* g = (T*)src + x; if (reverse) *g = row[i]; else row[i] = *g; x = z | y | (((x & m.mx) - m.mx) & m.mx); } } }
}
static void unswizzle_any(u8* dst, u32 dpitch, u8* src, u32 w, u32 h, u32 d, u32 bpp, bool reverse) {
    struct B16 { u64 a, b; };
    switch (bpp) { case 1: return unswizzle<u8>(dst, dpitch, src, w, h, d, reverse); case 2: return unswizzle<u16>(dst, dpitch, src, w, h, d, reverse); case 4: return unswizzle<u32>(dst, dpitch, src, w, h, d, reverse); case 8: return unswizzle<u64>(dst, dpitch, src, w, h, d, reverse); case 16: return unswizzle<B16>(dst, dpitch, src, w, h, d, reverse); default: kz_fatal(nullptr, "gpu: swizzled texels of %u bytes", bpp); }
}
void copy_texels(u8* host, u32 hp, u8* g, u32 pitch, u32 w, u32 h, u32 bpp, u32 swap, bool swizzled, bool to_guest) {
    if (!swizzled) { for (u32 y = 0; y < h; y++) if (to_guest) swap_row(g + (size_t)y * pitch, host + (size_t)y * hp, w * bpp, swap); else swap_row(host + (size_t)y * hp, g + (size_t)y * pitch, w * bpp, swap); return; }
    if (to_guest) { std::vector<u8> t(w * bpp * h); for (u32 y = 0; y < h; y++) swap_row(&t[(size_t)y * w * bpp], host + (size_t)y * hp, w * bpp, swap); unswizzle_any(t.data(), w * bpp, g, w, h, 1, bpp, true); }
    else { unswizzle_any(host, hp, g, w, h, 1, bpp, false); for (u32 y = 0; y < h; y++) swap_row(host + (size_t)y * hp, host + (size_t)y * hp, w * bpp, swap); }
}
// dst is upload memory, which is quick to write and very slow to read: everything that takes more than one step happens in a buffer of its own.
// Ordered texels (TexDesc::ordered): guest texels of bpp bytes become B8G8R8A8, each byte the guest byte of the channel the remap selection picks.
// Byte k of a host texel is blue, green, red, alpha; the selection of blue is in bits 6-7 of order, of alpha in bits 0-1.
static void order_row(u8* dst, const u8* src, u32 texels, u32 order, u32 bpp, const u8* at) {
    u8 m[4]; for (u32 k = 0; k < 4; k++) m[k] = at[order >> (2 * (3 - k)) & 3]; u32 i = 0;
    if (bpp == 4) { alignas(32) u8 v[32]; for (u32 j = 0; j < 32; j++) v[j] = (u8)((j & 12) + m[j & 3]); const __m256i mask = _mm256_load_si256((const __m256i*)v);
        for (; i + 8 <= texels; i += 8) _mm256_storeu_si256((__m256i*)(dst + i * 4), _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(src + i * 4)), mask)); }
    for (; i < texels; i++) { const u8* t = src + (size_t)i * bpp; const u32 v = t[m[0]] | t[m[1]] << 8 | t[m[2]] << 16 | (u32)t[m[3]] << 24; memcpy(dst + (size_t)i * 4, &v, 4); }
}
void texels_from_guest(u8* out, const u8* src, const TexDesc& d, const Format& f, u32 w, u32 h, u32 depth) {
    static thread_local std::vector<u8> work;
    if (d.ordered) { // f is the guest's format; out gets 4 bytes per texel
        const u8* at = ordered_bytes(d.fmt); if (!at || f.block_dim != 1 || f.rotate) kz_fatal(nullptr, "gpu: texture format %02X cannot be uploaded in remapped order", d.fmt); const u32 bpp = f.block_bytes;
        if (d.linear) { for (u32 y = 0; y < h * depth; y++) order_row(out + (size_t)y * w * 4, src + (size_t)y * d.pitch, w, d.order, bpp, at); return; }
        const size_t n = (size_t)w * h * depth; if (work.size() < n * bpp) work.resize(n * bpp); unswizzle_any(work.data(), w * bpp, (u8*)src, w, h, depth, bpp, false); order_row(out, work.data(), (u32)n, d.order, bpp, at); return;
    } const bool later = f.rotate || f.vk == VK_FORMAT_D24_UNORM_S8_UINT; const size_t all = (size_t)((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * depth * f.block_bytes;
    u8* dst = out; if (later) { if (work.size() < all) work.resize(all); dst = work.data(); }
    auto turn = [&](u8* to, const u8* from, size_t n) { swap_row(to, from, n, f.swap); };
    u32 bw = (w + f.block_dim - 1) / f.block_dim, bh = (h + f.block_dim - 1) / f.block_dim, row = bw * f.block_bytes;
    if (d.linear || f.block_dim > 1) { u32 p = d.linear ? d.pitch : row; for (u32 y = 0; y < bh * depth; y++) turn(dst + (size_t)y * row, src + (size_t)y * p, row); }
    else { if (work.size() < all) { work.resize(all); if (later) dst = work.data(); } unswizzle_any(work.data(), row, (u8*)src, w, h, depth, f.block_bytes, false); turn(dst, work.data(), all); }
    if (f.rotate) for (u16* p = (u16*)dst, * e = p + (size_t)w * h * depth; p < e; p++) *p = (u16)(*p >> f.rotate | *p << (16 - f.rotate));
    if (f.vk == VK_FORMAT_D24_UNORM_S8_UINT) for (u32* p = (u32*)dst, * e = p + (size_t)w * h * depth; p < e; p++) { u32 v = *p >> 8; if (vk.depth24 == VK_FORMAT_D24_UNORM_S8_UINT) *p = v; else { float z = (float)(v / 16777215.0); memcpy(p, &z, 4); } }
    if (later) memcpy(out, dst, all);
}
static u32 level_size(const TexDesc& d, const Format& f, u32 l) {
    u32 w = std::max(d.w >> l, 1), h = std::max(d.h >> l, 1), z = std::max(d.d >> l, 1), bw = (w + f.block_dim - 1) / f.block_dim, bh = (h + f.block_dim - 1) / f.block_dim;
    return (d.linear ? d.pitch : bw * f.block_bytes) * bh * z;
}
u32 tex_size(const TexDesc& d) {
    const Format& f = *format_of(d.fmt); u32 n = 0; for (u32 l = 0; l < d.levels; l++) n += level_size(d, f, l);
    if (d.linear && d.levels == 1) n -= d.pitch - std::min<u32>(d.pitch, (d.w + f.block_dim - 1) / f.block_dim * f.block_bytes); // the last row ends with its texels
    return d.cube ? ((n + 127) & ~127u) * 5 + n : n;
}

// ---- cache
struct Entry { Image* image = nullptr; u64 sum = 0, hash = 0, used = 0; u32 epoch = 0, tick = 0, bytes = 0; bool hot = false; };
struct DescHash { size_t operator()(const TexDesc& d) const { return hash_bytes(&d, sizeof d); } };
static std::unordered_map<TexDesc, Entry, DescHash> cache; static u64 cache_bytes;
// Textures of some size by address, for textures_moving().
static constexpr u32 INDEXED = 1024; static std::multimap<u32, TexDesc> by_ea;
static void index_drop(const TexDesc& d, const Entry& e) { if (e.bytes < INDEXED) return; auto r = by_ea.equal_range(d.ea); for (auto i = r.first; i != r.second; ++i) if (i->second == d) { by_ea.erase(i); return; } }
// Images that textures no longer use, by shape. The engine writes up to 500 light probes of 8x8 texels per frame, always at new addresses; creating an image
// for each takes 40 to 80 us. They come back in thousands when textures_trim() drops what was not used for a while.
static std::map<std::array<u32, 5>, std::vector<Image*>> pool;
static std::array<u32, 5> shape(const Image* i) { return { (u32)i->fmt, i->w << 16 | i->h, i->d, i->levels, (u32)i->cube }; }
static void retire_image(Image* i) { if (!i) return; release_later([i] { auto& p = pool[shape(i)]; if (p.size() < (i->w * i->h <= 4096 ? 16384u : 256u)) p.push_back(i); else { texture_epoch++; image_destroy_now(i); } }); i->gen++; }

// A quick turn of the view makes it 640 probes per frame instead of 200. The pool then ran dry before the next trim, and for half a second every frame created all of its images: 50 to 100 ms.
// So before small images are created, the textures of that shape that have not been used for longest give up theirs, 64 at a time.
static std::map<std::array<u32, 5>, std::deque<TexDesc>> small_ones;   // in the order they were made
static u64 stat_reclaimed, stat_created;
static bool reclaim(const std::array<u32, 5>& key) {
    auto o = small_ones.find(key); if (o == small_ones.end()) return false; auto& q = o->second; auto& free = pool[key]; size_t got = 0;
    for (size_t n = std::min<size_t>(q.size(), 1024); n-- && got < 64;) { // each takes about 1 us: 512 at once were a hitch of half a millisecond in every third frame
        TexDesc d = q.front(); q.pop_front(); auto i = cache.find(d); if (i == cache.end()) continue; // trimmed
        Entry& e = i->second; if (!e.image || shape(e.image) != key) continue;
        if (std::max(e.used, e.image->last_batch) + 100 > cur->id) { q.push_back(d); continue; }
        e.image->gen++; free.push_back(e.image); cache_bytes -= e.bytes; index_drop(d, e); cache.erase(i); got++;
    }
    stat_reclaimed += got; return got != 0;
}

void guest_read(u32 ea, u32 size) { if (watch_is_gpu_owned(ea, size)) surfaces_flush_pages(ea, size, "read"); if (rsx_capturing()) rsx_capture_memory(ea, size); }

static void upload(const TexDesc& d, const Format& f, Entry& e) { // f: the guest's format; hf: the image's
    const Format& hf = host_format(d); u32 faces = d.cube ? 6 : 1, total = 0, levels = d.levels; static std::vector<VkBufferImageCopy> rg; rg.clear();
    for (u32 l = 0; l < levels; l++) { u32 w = std::max(d.w >> l, 1), h = std::max(d.h >> l, 1), z = std::max(d.d >> l, 1); total += (((w + hf.block_dim - 1) / hf.block_dim) * ((h + hf.block_dim - 1) / hf.block_dim) * z * hf.block_bytes + 31) & ~15u; }
    ring_room((u64)total * faces + 64, 0); RingPtr r = ring_alloc(total * faces, 16); u32 at = 0, face = 0; for (u32 l = 0; l < levels; l++) face += level_size(d, f, l); face = (face + 127) & ~127u;
    for (u32 k = 0; k < faces; k++) { const u8* src = guest(d.ea) + (size_t)k * face;
        for (u32 l = 0; l < levels; l++) {
            u32 w = std::max(d.w >> l, 1), h = std::max(d.h >> l, 1), z = std::max(d.d >> l, 1); const u64 t0 = conv_log() ? gcm_time_ns() : 0; 
            Chore job{ [](const Chore& c) { TexDesc t; static_assert(sizeof t <= 24 && std::is_trivially_copyable_v<TexDesc>); memcpy(&t, c.more, sizeof t); texels_from_guest(c.dst, c.src, t, *(const Format*)c.more[3], c.a, c.b, c.c); }, r.p + at, src, level_size(d, f, l), w, h, z };
            memcpy(job.more, &d, sizeof d); job.more[3] = (u64)&f; if (t0 || (total * faces <= 1024)) job.run(job); else chore(job); // a small one at once: its bytes have just been read for the hash
            if (t0) conv_note(d.ordered ? "texture (remapped)" : "texture", !d.linear && f.block_dim == 1, w, h * z, f.block_bytes, gcm_time_ns() - t0);
            src += level_size(d, f, l);
            VkBufferImageCopy c{}; c.bufferOffset = r.off + at; c.imageSubresource = { (VkImageAspectFlags)(f.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), l, k, 1 }; c.imageExtent = { w, h, z }; rg.push_back(c);
            at += (((w + hf.block_dim - 1) / hf.block_dim) * ((h + hf.block_dim - 1) / hf.block_dim) * z * hf.block_bytes + 15) & ~15u;
        } }
    if (e.image && e.image->last_batch > batch_finished()) { retire_image(e.image); e.image = nullptr; } // draws that the GPU has not done still need the old contents: another image, so that nothing waits
    if (!e.image) {
        const std::array<u32, 5> key{ (u32)(hf.vk == VK_FORMAT_D24_UNORM_S8_UINT ? vk.depth24 : hf.vk), (u32)d.w << 16 | d.h, d.d, levels, (u32)d.cube }; const bool small = d.w * d.h <= 4096;
        auto& p = pool[key]; if (p.empty() && small) reclaim(key);
        if (!p.empty()) { e.image = p.back(); p.pop_back(); } else stat_created++;
        if (small) small_ones[key].push_back(d);
    }
    if (!e.image) { ImageDesc i{ hf.vk == VK_FORMAT_D24_UNORM_S8_UINT ? vk.depth24 : hf.vk, d.w, d.h, d.d, levels, faces, 1, d.cube != 0, hf.srgb != VK_FORMAT_UNDEFINED, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (VkImageUsageFlags)(hf.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0) }; e.image = image_create(i); }
    pre_upload(e.image, rg.data(), (u32)rg.size()); stat_texture_uploads++; stat_texture_bytes += total * faces;
}
Image* texture_get(const TexDesc& d) {
    Entry& e = cache[d]; e.used = cur->id; u32 ep = watch_epoch.load(std::memory_order_acquire);
    if (e.image && e.epoch == ep && (!e.hot || e.tick == guest_tick)) return e.image;
    const Format& f = *format_of(d.fmt); if (!e.bytes) { e.bytes = tex_size(d); cache_bytes += e.bytes; if ((u64)d.ea + e.bytes > 1ull << 32) kz_fatal(nullptr, "gpu: texture at %08X, %ux%u format %02X, runs out of memory", d.ea, d.w, d.h, d.fmt); if (e.bytes >= INDEXED) by_ea.emplace(d.ea, d); }
    guest_read(d.ea, e.bytes); bool hot; u64 s = watch_sum(d.ea, e.bytes, false, hot);
    if (e.image && s == e.sum && !hot) { e.epoch = ep; e.hot = false; return e.image; }
    // Small textures are not write-protected: Killzone 3 writes some 200 light probes of 8x8 texels per frame, each at another address. Protecting their pages took a system call for each, which
    // interrupts every processor, and a fault when the game wrote there again; comparing the few bytes when one is used again takes less than a tenth of that.
    static const u32 small = [] { const char* v = getenv("KZ_SMALL_TEX"); return v ? (u32)atoi(v) : 1024u; }();
    s = watch_sum(d.ea, e.bytes, e.bytes > small, hot);                             // protect first, then read: a write that races with the copy is seen next time
    if (static const bool log = getenv("KZ_HASH_LOG") != nullptr; log) { // tests: which textures are hashed again and again, summed over 600 flips
        struct U { u32 n = 0, hot = 0, bytes = 0, w = 0, h = 0, fmt = 0; }; static std::map<u32, U> seen; static u64 from = gcm_flips(); U& u = seen[d.ea]; u.n++; u.hot += hot; u.bytes = e.bytes; u.w = d.w; u.h = d.h; u.fmt = d.fmt;
        if (gcm_flips() >= from + 600) { std::vector<std::pair<u32, U>> v(seen.begin(), seen.end()); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return (u64)a.second.n * a.second.bytes > (u64)b.second.n * b.second.bytes; }); u64 all = 0, cnt = 0; for (auto& x : v) { all += (u64)x.second.n * x.second.bytes; cnt += x.second.n; }
            kz_log("texture hashes in 600 flips: %llu, %llu KB, %zu textures", (unsigned long long)cnt, (unsigned long long)(all >> 10), v.size()); for (size_t k = 0; k < v.size() && k < 25; k++) kz_log("  %08X %ux%u format %02X, %u bytes: %u times, %u of them hot", v[k].first, v[k].second.w, v[k].second.h, v[k].second.fmt, v[k].second.bytes, v[k].second.n, v[k].second.hot); seen.clear(); from = gcm_flips(); } }
    stat_texture_hashes++; u64 h = hash_bytes(guest(d.ea), e.bytes); e.epoch = ep; e.tick = guest_tick; e.hot = hot; e.sum = s;
    if (e.image && h == e.hash) return e.image;                          // a neighbour on the same page changed
    if (trace) kz_log("trace: upload %08X %ux%u format %02X levels %u, %u bytes%s%s", d.ea, d.w, d.h, d.fmt, d.levels, e.bytes, e.image ? ", changed" : ", new", hot ? ", hot" : "");
    if (static const bool log = getenv("KZ_UPLOAD_LOG") != nullptr; log) { // tests: which textures are uploaded again and again, summed over 600 flips
        struct U { u32 n = 0, bytes = 0, w = 0, h = 0, fmt = 0, levels = 0; }; static std::map<u32, U> seen; static u64 from = gcm_flips(); U& u = seen[d.ea]; u.n += e.image != nullptr; u.bytes = e.bytes; u.w = d.w; u.h = d.h; u.fmt = d.fmt; u.levels = d.levels;
        if (gcm_flips() >= from + 600) { std::vector<std::pair<u32, U>> v(seen.begin(), seen.end()); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return (u64)a.second.n * a.second.bytes > (u64)b.second.n * b.second.bytes; }); u64 all = 0, cnt = 0; for (auto& x : v) { all += (u64)x.second.n * x.second.bytes; cnt += x.second.n; }
            kz_log("uploads again in 600 flips: %llu, %llu KB, %zu textures", (unsigned long long)cnt, (unsigned long long)(all >> 10), v.size()); for (size_t k = 0; k < v.size() && k < 25; k++) kz_log("  %08X %ux%u format %02X levels %u, %u bytes: %u times", v[k].first, v[k].second.w, v[k].second.h, v[k].second.fmt, v[k].second.levels, v[k].second.bytes, v[k].second.n); seen.clear(); from = gcm_flips(); } }
    e.hash = h; upload(d, f, e); return e.image;
}
// What the card made of each upload. A fault of the card, of its driver or of our copies shows here as a difference; the game's own mistakes do not.
void textures_check(const std::string& file) {
    constexpr u32 ROOM = 64u << 20; static Buffer b; if (!b.b) b = buffer_create(ROOM, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true);
    struct Item { const TexDesc* d; const Entry* e; u32 at, size; }; std::vector<Item> list; u32 at = 0, n = 0, bad = 0, skipped = 0; u64 bytes = 0; FILE* out = nullptr; std::vector<u8> want;
    auto run = [&] {
        if (list.empty()) return; cmd_fn([](VkCommandBuffer cb) { VkMemoryBarrier m{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.dstAccessMask = VK_ACCESS_HOST_READ_BIT; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0, nullptr); }); batch_wait(cur->id);
        for (auto& i : list) { // faces and levels lie in the buffer as upload() puts them
            const TexDesc& d = *i.d; const Format& f = *format_of(d.fmt), & hf = host_format(d); u32 faces = d.cube ? 6 : 1, face = 0, p = 0, wrong = 0, first = 0; for (u32 l = 0; l < d.levels; l++) face += level_size(d, f, l); face = (face + 127) & ~127u; n++; bytes += i.size;
            for (u32 k = 0; k < faces; k++) { const u8* src = guest(d.ea) + (size_t)k * face; for (u32 l = 0; l < d.levels; l++) {
                const u32 w = std::max(d.w >> l, 1), h = std::max(d.h >> l, 1), z = std::max(d.d >> l, 1), size = ((w + hf.block_dim - 1) / hf.block_dim) * ((h + hf.block_dim - 1) / hf.block_dim) * z * hf.block_bytes; want.resize(size); texels_from_guest(want.data(), src, d, f, w, h, z);
                const u8* got = b.mem.map + i.at + p; for (u32 q = 0; q < size; q++) if (got[q] != want[q]) { if (!wrong++) first = p + q; } src += level_size(d, f, l); p += (size + 15) & ~15u; } }
            if (wrong) { bad++; if (bad <= 30) kz_log("texture check: %08X %ux%ux%u format %02X levels %u%s: %u of %u bytes differ on the card, the first at %u", d.ea, d.w, d.h, d.d, d.fmt, d.levels, d.cube ? " cube" : "", wrong, i.size, first);
                if (bad <= 30) { if (!out) out = fopen(file.c_str(), "wb"); if (out) { const u32 head[4] = { 0x58455443, (u32)sizeof d, i.size, 0 }; fwrite(head, 4, 4, out); fwrite(&d, 1, sizeof d, out); fwrite(b.mem.map + i.at, 1, i.size, out); } } } }
        list.clear(); at = 0; };
    for (auto& [d, e] : cache) {
        if (!e.image || !e.bytes) continue; const Format& f = host_format(d); if (f.depth || watch_is_gpu_owned(d.ea, e.bytes) || hash_bytes(guest(d.ea), e.bytes) != e.hash) { skipped++; continue; } // the game has written there since
        u32 size = 0; std::vector<VkBufferImageCopy> rg; for (u32 k = 0; k < (d.cube ? 6u : 1u); k++) for (u32 l = 0; l < d.levels; l++) { const u32 w = std::max(d.w >> l, 1), h = std::max(d.h >> l, 1), z = std::max(d.d >> l, 1); VkBufferImageCopy c{}; c.bufferOffset = size; c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, k, 1 }; c.imageExtent = { w, h, z }; rg.push_back(c); size += (((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * z * f.block_bytes + 15) & ~15u; }
        if (size > ROOM) { skipped++; continue; } if (at + size > ROOM) run(); for (auto& c : rg) c.bufferOffset += at;
        pass_end(); Image* i = e.image; image_use(i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false); VkImage h = i->i; VkBuffer to = b.b; cmd_fn([=](VkCommandBuffer cb) { vkCmdCopyImageToBuffer(cb, h, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, (u32)rg.size(), rg.data()); }); image_use(i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
        list.push_back({ &d, &e, at, size }); at += size;
    }
    run(); if (out) fclose(out); kz_log("texture check: %u textures (%llu KB) read back from the card, %u differ from the game's memory, %u left out", n, (unsigned long long)(bytes >> 10), bad, skipped);
}
// ---- textures that the game moves
// Killzone 3's texture streaming keeps its pool in one piece by moving megabytes of it with image transfers, in every frame while the player moves or turns. Each texture in such a block is
// bound at a new address afterwards, and was a new texture here: hashed, uploaded (3 to 7 MB and 350 textures a frame) and given another image, and the frames took twice as long.
// A texture that lies wholly in the bytes that move and whose image is known to hold exactly those bytes keeps that image at its new address. Before the bytes move:
static u64 stat_moved, stat_moved_bytes, stat_move_hashes;
std::vector<TexDesc> textures_moving(u32 src, u32 n) {
    std::vector<TexDesc> out; static const bool on = [] { const char* e = getenv("KZ_TEX_MOVES"); return !e || *e != '0'; }(); if (!on || by_ea.empty() || n < INDEXED) return out;
    for (auto i = by_ea.lower_bound(src); i != by_ea.end() && i->first - src < n; ++i) {
        const TexDesc& d = i->second; auto c = cache.find(d); if (c == cache.end()) continue; Entry& e = c->second;
        if (!e.image || (u64)(d.ea - src) + e.bytes > n || e.used + 800 < cur->id || watch_is_gpu_owned(d.ea, e.bytes)) continue;
        bool hot; const u64 sum = watch_sum(d.ea, e.bytes, false, hot);
        if (sum != e.sum || hot || e.hot) { stat_move_hashes++; if (hash_bytes(guest(d.ea), e.bytes) != e.hash) continue; } // written since the upload, or it could have been: what counts is what is there now
        out.push_back(d);
    }
    return out;
}
// ... and after: the bytes of each texture in the list are now at ea + (dst - src), and the whole destination has just been written by the renderer itself.
void textures_moved(std::vector<TexDesc>& list, u32 src, u32 dst, u32 n) {
    if (list.empty() || src == dst) return; const u32 delta = dst - src; if (dst > src) std::reverse(list.begin(), list.end()); // like memmove: an entry is never the target of one move before it was the source of its own
    bool hot; watch_sum(dst, n, true, hot);                             // write-protected from here on: a later change of any of them is seen
    for (const TexDesc& d : list) {
        auto c = cache.find(d); if (c == cache.end()) continue; TexDesc nd = d; nd.ea += delta; Entry& to = cache[nd]; Entry& from = cache.find(d)->second; // (cache[nd] may have added an element: references stay valid, iterators do not)
        if (!to.bytes) { to.bytes = from.bytes; cache_bytes += to.bytes; if (to.bytes >= INDEXED) by_ea.emplace(nd.ea, nd); }
        std::swap(from.image, to.image); std::swap(from.hash, to.hash);  // the old address gets what the new one had, if anything, and looks at its memory again when it is used
        to.sum = watch_sum(nd.ea, to.bytes, false, hot); to.hot = hot; to.epoch = watch_epoch.load(std::memory_order_acquire); to.tick = guest_tick; to.used = std::max(to.used, from.used);
        from.sum = ~0ull; from.epoch = 0; from.hot = false; stat_moved++; stat_moved_bytes += to.bytes;
        if (static const bool check = [] { const char* e = getenv("KZ_TEX_MOVES"); return e && !strcmp(e, "check"); }(); check) { // tests: the bytes at the new address are the ones the image was made of
            static u64 n, bad; n++; if (hash_bytes(guest(nd.ea), to.bytes) != to.hash) { if (++bad <= 20) kz_log("texture moves: %08X -> %08X, %u bytes, %ux%u format %02X: the bytes there are not the image's", d.ea, nd.ea, to.bytes, d.w, d.h, d.fmt); } if (n % 500 == 0) kz_log("texture moves: %llu checked, %llu wrong", (unsigned long long)n, (unsigned long long)bad); }
        if (to.image && (u32)to.image->w * to.image->h <= 4096) small_ones[shape(to.image)].push_back(nd);
    }
    texture_epoch++;                                                   // texture units remember images
    if (static const bool log = getenv("KZ_XFER_LOG") != nullptr; log) { static u64 from = gcm_flips(), o[3]; if (gcm_flips() >= from + 600) { kz_log("gpu: %llu textures (%llu KB) followed their bytes in 600 flips, %llu of them compared first", (unsigned long long)(stat_moved - o[0]), (unsigned long long)((stat_moved_bytes - o[1]) >> 10), (unsigned long long)(stat_move_hashes - o[2])); o[0] = stat_moved; o[1] = stat_moved_bytes; o[2] = stat_move_hashes; from = gcm_flips(); } }
}
void textures_trim() {
    if (icon_sheet_changed()) texture_epoch++;
    if (static u32 n; ++n % 256 == 0) watch_fade();
    static constexpr u64 BUDGET = 640ull << 20; static size_t settled = 4096; if (cache_bytes < BUDGET && cache.size() < settled) return;
    for (auto i = cache.begin(); i != cache.end();) if (i->second.used + 800 < cur->id) { retire_image(i->second.image); cache_bytes -= i->second.bytes; index_drop(i->first, i->second); i = cache.erase(i); } else ++i;
    settled = std::max<size_t>(4096, cache.size() + 1024);
}
}
