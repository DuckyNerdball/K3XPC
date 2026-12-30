// OFF unless KZ_WIP=1. Texts over the picture in the lettering of K2XPC's logo (assets/title.svg of its GitHub page): "WIP BUILD" at the top middle and "K2XPC DEV" at the
// bottom left. The user had them on for a while on 23 December 2026 and wants the lettering kept for later: new texts go in TEXTS, missing letters in letters().
// Like the FPS counter they are laid over the window's picture: not part of the frame or of F9 pictures.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef _WIN32
#include "../runtime.h"
#include "counter.h"
#include "pipeline.h"
#include <cstdlib>
#include <cstring>
namespace rsx { void wip_present(Present&) { static const bool said = [] { const char* e = getenv("KZ_WIP"); if (e && !strcmp(e, "1")) kz_log("KZ_WIP is for Windows"); return true; }(); (void)said; } }
#else
#include <windows.h>
#include <d2d1.h>
#include <wincodec.h>
#include "counter.h"
#include "memory.h"
#include "pipeline.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rsx {
static const struct { const char* text; float cap; } TEXTS[2] = { { "WIP BUILD", 40 }, { "K2XPC DEV", 32 } }; // cap: height of the letters at 1080 lines; [0] top middle, [1] bottom left (vk.cpp)

// The letters: 100 units tall, angular and cut like a stencil. K, 2, X, P and C are the logo's own; the others follow them (strokes 22 to 24 wide, corners cut by 10).
struct Letter { char c; float w; std::vector<std::vector<D2D1_POINT_2F>> parts; };
static const std::vector<Letter>& letters() {
    static const std::vector<Letter> L = {
        { 'K', 88, { { {0,0},{24,0},{24,100},{0,100} }, { {31,46},{60,0},{88,0},{55,50},{88,100},{60,100},{31,54} } } },
        { '2', 80, { { {0,0},{70,0},{80,10},{80,48},{30,78},{80,78},{80,100},{0,100},{0,74},{56,40},{56,22},{0,22} } } },
        { 'X', 88, { { {0,0},{26,0},{88,100},{62,100} }, { {62,0},{88,0},{26,100},{0,100} } } },
        { 'P', 78, { { {0,0},{22,0},{22,100},{0,100} }, { {28,0},{68,0},{78,10},{78,48},{68,58},{28,58},{28,38},{56,38},{56,20},{28,20} } } },
        { 'C', 76, { { {10,0},{76,0},{76,22},{24,22},{24,78},{76,78},{76,100},{10,100},{0,90},{0,10} } } },
        { 'W', 108, { { {0,0},{24,0},{24,66},{43,42},{65,42},{84,66},{84,0},{108,0},{108,100},{84,100},{54,65},{24,100},{0,100} } } },
        { 'I', 24, { { {0,0},{24,0},{24,100},{0,100} } } },
        { 'B', 80, { { {0,0},{22,0},{22,100},{0,100} }, { {28,0},{68,0},{78,10},{78,42},{71,49},{80,58},{80,90},{70,100},{28,100},{28,80},{57,80},{57,59},{28,59},{28,40},{55,40},{55,20},{28,20} } } },
        { 'U', 80, { { {0,0},{24,0},{24,78},{56,78},{56,0},{80,0},{80,90},{70,100},{10,100},{0,90} } } },
        { 'L', 70, { { {0,0},{24,0},{24,78},{70,78},{70,100},{0,100} } } },
        { 'D', 80, { { {0,0},{22,0},{22,100},{0,100} }, { {28,0},{70,0},{80,10},{80,90},{70,100},{28,100},{28,78},{56,78},{56,22},{28,22} } } },
        { 'E', 76, { { {0,0},{76,0},{76,22},{24,22},{24,38},{66,38},{66,59},{24,59},{24,78},{76,78},{76,100},{0,100} } } },
        { 'V', 92, { { {0,0},{26,0},{46,62},{66,0},{92,0},{60,100},{32,100} } } } };
    return L;
}
static const Letter* letter(char c) { for (const Letter& l : letters()) if (l.c == c) return &l; return nullptr; }

template <class T> struct Com { T* p = nullptr; ~Com() { if (p) p->Release(); } T** put() { return &p; } T* operator->() const { return p; } };
struct Mark { std::vector<u8> px; u32 w = 0, h = 0; }; static std::mutex marks_lock; static Mark drawn[2]; static u32 drawn_lines = 0;

static Mark draw(ID2D1Factory* d2d, IWICImagingFactory* wic, const char* text, float cap) {
    constexpr float GAP = 18, SPACE = 42, SIDE = 30, TOP = 14, BELOW = 34; float width = -GAP; for (const char* c = text; *c; c++) { const Letter* l = letter(*c); width += l ? l->w + GAP : SPACE; }
    const float s = cap / 100; Mark m; m.w = (u32)std::ceil((width + 2 * SIDE) * s); m.h = (u32)std::ceil((100 + TOP + BELOW) * s);
    Com<IWICBitmap> bm; if (FAILED(wic->CreateBitmap(m.w, m.h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bm.put()))) return {};
    Com<ID2D1RenderTarget> rt; if (FAILED(d2d->CreateWicBitmapRenderTarget(bm.p, D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), rt.put()))) return {};
    auto stops = [&](std::initializer_list<D2D1_GRADIENT_STOP> g, Com<ID2D1GradientStopCollection>& c) { rt->CreateGradientStopCollection(g.begin(), (UINT32)g.size(), c.put()); };
    Com<ID2D1GradientStopCollection> steel, edge; stops({ { 0, D2D1::ColorF(0xF1EFEA) }, { .48f, D2D1::ColorF(0xB9B6B0) }, { .52f, D2D1::ColorF(0x8C8984) }, { 1, D2D1::ColorF(0xD8D5CF) } }, steel);
    stops({ { 0, D2D1::ColorF(0xB3200F, 0) }, { .2f, D2D1::ColorF(0xE2501B) }, { .8f, D2D1::ColorF(0xFF8A2A) }, { 1, D2D1::ColorF(0xFF8A2A, 0) } }, edge); if (!steel.p || !edge.p) return {};
    Com<ID2D1SolidColorBrush> dark; rt->CreateSolidColorBrush(D2D1::ColorF(0), dark.put()); Com<ID2D1StrokeStyle> round; d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, round.put());
    rt->BeginDraw(); rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    for (int pass = 0; pass < 2; pass++) { // a soft shadow first (the logo stands on a dark plate, these stand on the game's picture), then the steel
        float x = SIDE;
        for (const char* c = text; *c; c++) {
            const Letter* l = letter(*c); if (!l) { x += SPACE; continue; }
            rt->SetTransform(D2D1::Matrix3x2F::Translation(x, TOP) * D2D1::Matrix3x2F::Scale(s, s));
            for (auto& part : l->parts) {
                Com<ID2D1PathGeometry> g; Com<ID2D1GeometrySink> k; if (FAILED(d2d->CreatePathGeometry(g.put())) || FAILED(g->Open(k.put()))) continue;
                k->BeginFigure(part[0], D2D1_FIGURE_BEGIN_FILLED); k->AddLines(part.data() + 1, (UINT32)part.size() - 1); k->EndFigure(D2D1_FIGURE_END_CLOSED); k->Close();
                if (!pass) { for (float t = 20; t >= 4; t -= 4) { dark->SetColor(D2D1::ColorF(0x0C0C0D, .14f)); rt->DrawGeometry(g.p, dark.p, t, round.p); } continue; }
                D2D1_RECT_F b; g->GetBounds(nullptr, &b); Com<ID2D1LinearGradientBrush> f; rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, b.top }, { 0, b.bottom }), steel.p, f.put());
                rt->FillGeometry(g.p, f.p); dark->SetColor(D2D1::ColorF(0x2A2A2C)); rt->DrawGeometry(g.p, dark.p, 1.2f);
            }
            x += l->w + GAP;
        }
    }
    rt->SetTransform(D2D1::Matrix3x2F::Scale(s, s)); dark->SetColor(D2D1::ColorF(0x141415)); rt->FillRectangle(D2D1::RectF(SIDE - 13, TOP + 61.6f, SIDE + width + 13, TOP + 65.4f), dark.p); // the slit through every letter
    const float line = std::max(2.2f, 1.4f / s); Com<ID2D1LinearGradientBrush> e; rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ SIDE + width * .06f, 0 }, { SIDE + width * .94f, 0 }), edge.p, e.put());
    rt->FillRectangle(D2D1::RectF(SIDE, TOP + 112, SIDE + width, TOP + 112 + line), e.p); // the glowing line below
    if (FAILED(rt->EndDraw())) return {};
    m.px.resize((size_t)m.w * m.h * 4); WICRect r{ 0, 0, (INT)m.w, (INT)m.h }; if (FAILED(bm->CopyPixels(&r, m.w * 4, (UINT)m.px.size(), m.px.data()))) return {}; return m;
}
static void draw_all(u32 lines) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); Mark m[2];
    { Com<IWICImagingFactory> wic; Com<ID2D1Factory> d2d; CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())); D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.put());
      if (wic.p && d2d.p) for (int i = 0; i < 2; i++) m[i] = draw(d2d.p, wic.p, TEXTS[i].text, TEXTS[i].cap * std::max(lines, 360u) / 1080.f); }
    CoUninitialize(); std::lock_guard g(marks_lock); for (int i = 0; i < 2; i++) drawn[i] = std::move(m[i]); drawn_lines = lines;
}
void wip_present(Present& p) {
    static const bool on = [] { const char* e = getenv("KZ_WIP"); return e && !strcmp(e, "1"); }(); if (!on) return; const u32 lines = present_height.load(); if (!lines) return;
    static Image* img[2]; static u32 asked = 0, have = 0; static VkPipeline pipe = VK_NULL_HANDLE;
    if (asked != lines && (asked == 0 || have == asked)) { asked = lines; std::thread(draw_all, lines).detach(); } // once, and again when the window's size changes
    { std::lock_guard g(marks_lock);
      if (drawn_lines != have) {
        have = drawn_lines;
        for (int i = 0; i < 2; i++) {
            if (img[i]) { image_release(img[i]); img[i] = nullptr; } const Mark& m = drawn[i]; if (!m.w) continue;
            img[i] = image_create({ VK_FORMAT_B8G8R8A8_UNORM, m.w, m.h, 1, 1, 1, 1, false, false, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT });
            pass_end(); ring_room(m.px.size() + 64, 0); RingPtr r = ring_alloc((u32)m.px.size(), 16); memcpy(r.p, m.px.data(), m.px.size());
            image_use(img[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true); VkImage t = img[i]->i; VkBufferImageCopy c{}; c.bufferOffset = r.off; c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; c.imageExtent = { m.w, m.h, 1 };
            cmd_fn([=](VkCommandBuffer cb) { vkCmdCopyBufferToImage(cb, ring.b, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c); }); image_use(img[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
        }
      } }
    if (!pipe) { TargetKey t; t.color[0] = (u16)VK_FORMAT_B8G8R8A8_UNORM; pipe = util_pipeline(U_OVERLAY, t, 15, false, 0); }
    SamplerKey sk; sk.min = sk.mag = 0;
    for (int i = 0; i < 2; i++) if (img[i]) {
        TexBind tb{ image_view(img[i], VK_IMAGE_VIEW_TYPE_2D, img[i]->fmt, VK_IMAGE_ASPECT_COLOR_BIT), sampler_get(sk), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, img[i]->uid };
        img[i]->last_batch = cur->id; p.mark[i] = img[i]; p.mark_set[i] = texture_set(&tb, 1); p.overlay_pipe = pipe;
    }
}
}
#endif
