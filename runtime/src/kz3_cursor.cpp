// The mouse in Killzone 3's menus (docs/INPUT_KZ3.md, "The pointer"). A menu page is a tree of elements ("GUM" tags: panel, list, listitem, select, button ..), and what is seen of each is a layout object with
// a rectangle on a page of 1280x720. The entry under the pointer gets the focus by the function that the pages' own SetFocus uses, the wheel and the values of a row go in as the menu's own input events,
// and accept and back are the buttons X and circle.
//   context {.. +50 count, +54 its systems, +60 the focus, +70 the view}; focus {+4 context, +8 count, +C the focused element and all round it, inside first, .. +24 the page's root element}
//   element {class table, +4 count, +8 children, +10 parent, +14 context, .. +EC its number}; view {.. +4 context, +8 what keeps the layouts: {.. +34 count, +38 the layouts, as 0x1154E0 goes through them}}; layout {class table, .. +C the element's number, .. +B0 x0 y0 x1 y1}
#include "kbm_state.h"
#include "hle.h"
#include "pad_map.h"
#include "port_settings.h"
#include "services.h"
#include "trophy_rows.h"
#include <cmath>
#include <map>
#include <mutex>
#include <vector>
#if KZ_GAME == 3
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a)
static bool mem_ok(u32 a) { return a >= 0x10000 && a < 0xE0000000 && !(a & 3); }
static bool logs() { static const bool on = getenv("KZ_KBM_LOG") != nullptr; return on; }
template <class... A> static u32 guest_at(PPUContext& ctx, u8* base, u32 code, double* f1, A... a) { // a call out of the engine's own flow
    if (code - kz_text_begin >= kz_text_end - kz_text_begin || (code & 3)) return 0; PPUFunc* f = kz_func_table[(code - kz_text_begin) / 4]; if (!f) return 0;
    PPUContext c = ctx; c.r[1] -= 0x200; int i = 3; ((c.r[i++] = a), ...); f(c, base); if (f1) *f1 = c.f[1].d; return (u32)c.r[3];
}
template <class... A> static u32 guest_virtual(PPUContext& ctx, u8* base, u32 object, u32 slot, double* f1, A... a) {
    if (!mem_ok(object)) return 0; const u32 t = ld32(P(object)); if (!mem_ok(t)) return 0; const u32 d = ld32(P(t + slot)); return mem_ok(d) ? guest_at(ctx, base, ld32(P(d)), f1, object, a...) : 0; }

enum Kind { K_NONE, K_ENTRY, K_SELECT, K_SLIDER, K_BAR, K_DIALOG, K_SPAWN, K_TAB }; // an entry: accept is what it is for
static Kind kind_of(u32 table) { switch (table) { case 0xF25F20: /* listitem */ case 0xF25C18: /* button */ case 0xF25E08: /* checkbox */ case 0xF25A30: /* dialogoption */ case 0xF26450: /* gridrow */ case 0xF26290: /* inputtext */ return K_ENTRY;
    case 0xF26138: return K_TAB; /* a word in the bar above a page's parts: see tabs() */
    case 0xF25FD0: return K_SELECT; case 0xF25E60: return K_SLIDER; case 0xF26340: return K_BAR; /* progressbar: only those of MOUSE AND KEYBOARD and GRAPHICS, by their width */ case 0xF259C0: return K_DIALOG; case 0xF80EC8: return K_SPAWN; /* spawnselect: SPAWNPOINT on the page before every life in a match */ default: return K_NONE; } }
// A panel is an entry when the page does something as it gets the focus: the icons on UNLOCKS and MEDALS. Every panel has the same eleven actions, {class table, name, text, what it does (0: nothing)}; the first is onaccept, the last onfocus.
static bool acts(u32 el, u32 which) { const u32 list = ld32(P(el + 0x118)); if (ld32(P(el)) != 0xF25B68 || ld32(P(el + 0x114)) != 11 || !mem_ok(list)) return false; const u32 a = ld32(P(list + which * 4)); return mem_ok(a) && ld32(P(a + 12)); }
struct Node { u32 el, layout; Kind kind; int kids; float x0, y0, x1, y1; bool cut = false; u32 above = 0; int bar = -1; bool has(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; } };
static std::atomic<unsigned long long> menu_seen; bool kz3_menu_visible() { return !kz3_in_game() && film_state != FILM_PLAYS && kbm_now() - menu_seen < 300; }

// ---- buttons for the menu, one after the other, each down for a while and up for a while (kbm_menu_pad)
static std::mutex push_lock; static std::vector<u16> pushes; static u64 push_at; // bits as in PadState: d1 << 8 | d2
enum : u16 { PAD_CROSS = 0x40, PAD_CIRCLE = 0x20, PAD_L2 = 1, PAD_R2 = 2 };
static void push(u16 b) { std::lock_guard g(push_lock); if (pushes.size() < 4) { if (pushes.empty()) push_at = kbm_now(); pushes.push_back(b); } }
static bool pushing() { std::lock_guard g(push_lock); return !pushes.empty(); }
u16 kz3_menu_push() { std::lock_guard g(push_lock); if (pushes.empty()) return 0; const u64 t = kbm_now() - push_at; if (t >= 140) { pushes.erase(pushes.begin()); push_at = kbm_now(); return 0; } return t < 70 ? pushes[0] : 0; }

std::string kz3_legend_at(float x);                                     // kz3_prompts.cpp: the button named there in the legend, "ok", "cancel", "square" ..
static void legend_click(float x) {
    static const std::map<std::string, u16> b = { { "ok", 0x40 }, { "cross", 0x40 }, { "cancel", 0x20 }, { "circle", 0x20 }, { "square", 0x80 }, { "triangle", 0x10 }, { "L1", 4 }, { "R1", 8 }, { "start", 0x800 }, { "select", 0x100 } }; if (auto i = b.find(kz3_legend_at(x)); i != b.end()) push(i->second); }
static void walk(u32 el, const std::map<u32, u32>& layouts, std::vector<Node>& out, Node clip, int depth) {
    if (!mem_ok(el) || depth > 24 || out.size() > 600) return; const u32 n = ld32(P(el + 4)), kids = ld32(P(el + 8)), table = ld32(P(el)); const Kind k = acts(el, 10) ? K_ENTRY : kind_of(table); if (n > 2000) return;
    if (table == 0xF260E0 && !P(el + 0x174)[0]) return; // tabpane: the parts of a page that are not shown have their places all the same
    if (auto i = layouts.find(ld32(P(el + 0xEC))); i != layouts.end()) {
        const u32 l = i->second; Node q{ el, l, k, (int)n, (float)(s32)ld32(P(l + 0xB0)), (float)(s32)ld32(P(l + 0xB4)), (float)(s32)ld32(P(l + 0xB8)), (float)(s32)ld32(P(l + 0xBC)) };
        if (k == K_SPAWN) { const u32 d = ld32(P(el + 0x18C)); q.kids = mem_ok(d) ? (int)ld32(P(d + 0x58)) : 0; }
        if (k != K_NONE && k != K_DIALOG) { if (k == K_BAR) { q.bar = (int)(q.x1 - q.x0) - KZ3_BAR; if (q.bar < 0 || q.bar >= SLIDE_COUNT + GFX_BARS + PAD_SLIDERS) return; q.above = out.empty() ? 0 : out.back().el; q.y0 -= 7; q.y1 += 7; } q.cut = q.y0 < clip.y0 - 2 || q.y1 > clip.y1 + 2; q.x0 = std::max(q.x0, clip.x0); q.y0 = std::max(q.y0, clip.y0); q.x1 = std::min(q.x1, clip.x1); q.y1 = std::min(q.y1, clip.y1); if (q.x1 > q.x0 && q.y1 > q.y0) out.push_back(q); }
        if (table == 0xF25EC0 && q.x1 > q.x0 + 20 && q.y1 > q.y0 + 20) { clip.y0 = std::max(clip.y0, q.y0); clip.y1 = std::min(clip.y1, q.y1); } // a list cuts off what is scrolled out of it
    } else if (k != K_NONE) return; // hidden
    if (k != K_SELECT && k != K_SPAWN) for (u32 i = 0; i < n; i++) walk(ld32(P(kids + i * 4)), layouts, out, clip, depth + 1);
}
static void send(PPUContext& ctx, u8* base, u32 cx, int way) { // the menu's input event: 0 up, 1 down, 2 left, 3 right
    static u32 ev; if (!ev) ev = svc_alloc(32, 16); const u32 n = ld32(P(cx + 0x50)), list = ld32(P(cx + 0x54)); if (n > 64 || !mem_ok(list)) return;
    const u32 v[5] = { 0xF254DC, 2, 0, 0, (u32)way }; for (int i = 0; i < 5; i++) st32(P(ev + i * 4), v[i]); for (u32 i = 0; i < n; i++) guest_virtual(ctx, base, ld32(P(list + i * 4)), 0xC, nullptr, ev);
}
static double number(PPUContext& ctx, u8* base, u32 el, u32 at) { double v = 0; guest_virtual(ctx, base, ld32(P(el + at)), 0x1C, &v, el); return v; } // an element's attribute
// What a click on a row of values does: 2 the value before, 3 the next one. The row's layout keeps its parts {.. +118 count, +11C parts}: the name, then the value, whose box is as wide as the page wants it (optionwidth);
// the arrow back stands left of the value, by about 11, the arrow forward at the row's right end. The box's left half goes back, its right half and the row's name forward. Where the game shows no arrow back (the first value)
// the whole box goes forward, and a row of two values changes over wherever it is clicked. Select: +178 the value's number.
static int value_way(const Node& n, float x) {
    float from = n.x1 - std::min(std::max((n.x1 - n.x0) * .445f, 60.f), 250.f); const u32 parts = ld32(P(n.layout + 0x118)), a = ld32(P(n.layout + 0x11C));
    if (parts >= 2 && parts < 16 && mem_ok(a)) if (const u32 v = ld32(P(a + (parts - 1) * 4)); mem_ok(v)) if (const float vx = (float)(s32)ld32(P(v + 0xB0)); vx > n.x0 && vx < n.x1) from = vx;
    const u32 at = ld32(P(n.el + 0x178)), last = (u32)n.kids - 1; int way = x >= from - 34 && x < (from + n.x1) / 2 ? 2 : 3; if (!at && way == 2) way = 3; if (last == 1 && at == last) way = 2; return way;
}

// ---- how far a list is scrolled. The engine works it out from the focused row alone, each frame: just far enough from the top for that row to fit. Going through a list with buttons that is fine, but the pointer
// can take a row anywhere in a scrolled list, and then the whole list slid away under it. So once the mouse has chosen in a list (by pointing or with the wheel), it moves only as far as the focused row needs.
//   list's layout {.. +C number, +D4 y0, +DC y1, +15C the scroll bar's layout {.. +164 the focused row's lower edge, from the list's top, unscrolled (float)}, +160 count, +164 the rows}; row {.. +20 y in the list, +24 its "changed" flag, +A0 focused, +D4 y0, +DC y1}
static u32 mouse_chose; // counts
static u32 trophy_list; // the list of ALL TROPHIES, if one was laid out since the last page: its layout
struct Scroll { u32 number; u32 seen; u64 at; int y; bool ours; }; static std::map<u32, Scroll> scrolls;
HOOK(0013A468) { // (list's layout, time): its rows get their places
    const u32 l = (u32)ctx.r[3]; orig_0013A468(ctx, base); if (ld32(P(l + 0xB8)) - ld32(P(l + 0xB0)) == TROPHY_LIST) trophy_list = l; const u32 bar = ld32(P(l + 0x15C)), n = ld32(P(l + 0x160)), rows = ld32(P(l + 0x164)); if (!mem_ok(bar) || !n || n > 2000 || !mem_ok(rows)) return;
    u32 on = 0, first = 0; for (u32 i = 0; i < n; i++) { const u32 r = ld32(P(rows + i * 4)); if (!mem_ok(r)) return; if (!first) first = r; if (!on && P(r + 0xA0)[0]) on = r; } if (!on) return;
    const u64 t = kbm_now(); if (scrolls.size() > 40) std::erase_if(scrolls, [&](auto& s) { return t - s.second.at > 1000; });
    auto [it, fresh] = scrolls.try_emplace(l); Scroll& s = it->second; const u32 number = ld32(P(l + 0xC)); if (fresh || s.number != number || t - s.at > 1000) s = { number, mouse_chose, t, 0, false }; s.at = t; if (s.seen != mouse_chose) { s.seen = mouse_chose; s.ours = true; }
    float low; const u32 raw = ld32(P(bar + 0x164)); memcpy(&low, &raw, 4); const int room = (int)(ld32(P(l + 0xDC)) - ld32(P(l + 0xD4))), bottom = (int)low, top = bottom - (int)(ld32(P(on + 0xDC)) - ld32(P(on + 0xD4))), engine = std::max(0, bottom - room);
    if (!s.ours || room <= 0 || top < 0 || bottom - top > room) { s.y = engine; return; }
    if (bottom - s.y > room) s.y = bottom - room; if (top < s.y) s.y = on == first ? 0 : top; if (s.y == engine) return;
    for (u32 i = 0; i < n; i++) { const u32 r = ld32(P(rows + i * 4)), flag = ld32(P(r + 0x24)); st32(P(r + 0x20), ld32(P(r + 0x20)) + engine - s.y); if (mem_ok(flag & ~3u)) P(flag)[0] = 1; }
}

// ---- the map of spawn points, which stands beside SPAWNPOINT while that row has the focus (a match, before every life). Its row is a select whose values are the points:
//   element (F80EC8) {.. +178 the value's number, +18C {.. +58 count, +5C points}, +190 the point}; its layout (F81BB8) {.. +17C count, +180 {point + C, .., ..} in the same order, +194 the point shown as chosen, +198 the map}; point {.. +D0 its place in the world, +108 & 2, +174, +175 drawn}
// 8281D8 (out, map, place, 0) gives the place on the page, as for the engine's own drawing (8E2A00). A value is chosen as left and right do it (8B7C28): the element's slot +58, then 8B7920.
static int spawn_under(PPUContext& ctx, u8* base, const Node& s, float x, float y) { // the number of the point near the pointer, -1: none
    static u32 out; if (!out) out = svc_alloc(32, 16); const u32 n = ld32(P(s.layout + 0x17C)), list = ld32(P(s.layout + 0x180)), map = ld32(P(s.layout + 0x198)); if (!n || n > 64 || (int)n != s.kids || !mem_ok(list) || !mem_ok(map)) return -1; int found = -1; float best = 24;
    for (u32 i = 0; i < n; i++) { const u32 p = ld32(P(list + i * 12)); if (!mem_ok(p) || !(ld32(P(p + 0xFC)) & 2) || !P(p + 0x168)[0] || !P(p + 0x169)[0]) continue;
        guest_at(ctx, base, 0x8281D8, nullptr, out, map, p + 0xC4, 0u); float at[2]; for (int k = 0; k < 2; k++) { const u32 v = ld32(P(out + k * 4)); memcpy(&at[k], &v, 4); } if (logs() && getenv("KZ_SPAWN_LOG")) kz_log("menu: spawn point %u of %u at %.0f %.0f", i, n, at[0], at[1]); if (const float d = std::hypot(at[0] - x, at[1] - y); d < best) { best = d; found = (int)i; } }
    return found;
}

// ---- tabs: a tabbox (F26088) holds the words of its bar (F26138) and as many parts of the page (tabpane, F260E0 {.. +10C whether it can be chosen, +174 shown}). L2 and R2 go from one part to the next; a
// word itself does nothing, and with the focus on it no part is shown (until 1 January 2027 pointing at one emptied the page). A click on a word gives the focus to its part, as L2 and R2 do it (11E1A0).
//   the tabbox's layout (F26C28) {.. +16C, +170 the pictures L2 and R2 at its ends: layouts {.. +15C the picture {.. +10 what it is cut out of {.. +C the texture}}}}
static void tab_click(PPUContext& ctx, u8* base, u32 focus, const Node& tab, const std::map<u32, u32>& layouts) {
    const u32 box = ld32(P(tab.el + 0x10)); if (!mem_ok(box) || ld32(P(box)) != 0xF26088) return; const u32 n = ld32(P(box + 4)), kids = ld32(P(box + 8)); if (n > 64 || !mem_ok(kids)) return;
    u32 which = 0; for (u32 i = 0; i < n; i++) { const u32 k = ld32(P(kids + i * 4)); if (k == tab.el) break; if (mem_ok(k) && ld32(P(k)) == 0xF26138 && layouts.count(ld32(P(k + 0xEC)))) which++; }
    if (which >= guest_at(ctx, base, 0x11E098, nullptr, box)) return; const u32 pane = guest_at(ctx, base, 0x11DF78, nullptr, box, which); if (!mem_ok(pane) || P(pane + 0x174)[0]) return;
    if (const u32 on = ld32(P(pane + 0x10C)); mem_ok(on) && !(guest_virtual(ctx, base, on, 0x14, nullptr, pane) & 0xFF)) return; if (logs()) kz_log("menu: tab %u", which); mouse_chose++; guest_at(ctx, base, 0x10ED9C, nullptr, focus, pane, 0u, 0x1449E98u);
}
static u32 tab_bar(u32 view) { const u32 keeper = ld32(P(view + 8)), n = mem_ok(keeper) ? ld32(P(keeper + 0x34)) : 0, list = mem_ok(keeper) ? ld32(P(keeper + 0x38)) : 0; if (n > 4000 || !mem_ok(list)) return 0; for (u32 i = 0; i < n; i++) if (const u32 l = ld32(P(list + i * 4)); mem_ok(l) && ld32(P(l)) == 0xF26C28) return l; return 0; }
void kz3_tab_sheet(u32 texture);                                       // kz3_prompts.cpp: the picture that has L2 and R2 on it
static void tab_pictures(u32 view) { static u64 looked; const u64 t = kbm_now(); if (t - looked < 100) return; looked = t; u32 a = tab_bar(view); for (u32 o : { 0x16Cu, 0x15Cu, 0x10u, 0xCu }) { if (!a) return; a = ld32(P(a + o)); if (!mem_ok(a)) return; } kz3_tab_sheet(a); }

static void pointer(PPUContext& ctx, u8* base, u32 view) {
    const u32 cx = ld32(P(view + 4)), focus = mem_ok(cx) ? ld32(P(cx + 0x60)) : 0; if (!mem_ok(focus) || ld32(P(focus)) != 0xF25A90) return;
    static u32 seen_move, seen_click, seen_back, seen_up, seen_down, drag, in_drag; const u32 mv = cursor_moves, cl = presses[KEY_MOUSE1], bk = presses[KEY_MOUSE2], up = presses[KEY_WHEEL_UP], dn = presses[KEY_WHEEL_DOWN];
    static u64 not_before, last_call; const u64 t = kbm_now(); if (kz3_in_game() || kz3_last_play() > last_call || t - last_call > 2000) not_before = t + 250; last_call = t; // a menu has just come up: clicks made in play, or while nothing was shown, are not meant for it
    if (t < not_before || waiting >= 0 || pad_waiting()) { seen_move = mv; seen_click = cl; seen_back = bk; seen_up = up; seen_down = dn; drag = 0; return; }
    menu_seen = t; if (pushing()) return; if (bk != seen_back) { seen_back = bk; push(PAD_CIRCLE); return; }
    // After the wheel the pointer leaves the focus alone until the hand moves it on purpose: rolling the wheel shakes the mouse a little, and each shake took the focus back to the row under the pointer.
    static bool parked; static u64 wheel_at; static float park_x, park_y; if (cl != seen_click || drag) parked = false;
    if (parked && mv != seen_move && up == seen_up && dn == seen_down) { if (t - wheel_at < 200 || std::hypot(cursor_x - park_x, cursor_y - park_y) < 14) seen_move = mv; else parked = false; }
    if (up != seen_up || dn != seen_down) { const bool u = up != seen_up; u ? seen_up++ : seen_down++; mouse_chose++; send(ctx, base, cx, u ? 0 : 1); seen_move = mv; parked = true; wheel_at = t; park_x = cursor_x; park_y = cursor_y; return; }
    const bool bars = t - sliders_moved < 600; static int press = -1; static u64 press_at; if (mv == seen_move && cl == seen_click && !drag && !bars && press < 0) return; // a bar shows a new value only when it is told to look (+184)
    std::map<u32, u32> layouts; const u32 keeper = ld32(P(view + 8)), n = mem_ok(keeper) ? ld32(P(keeper + 0x34)) : ~0u, list = mem_ok(keeper) ? ld32(P(keeper + 0x38)) : 0;
    if (n > 4000 || (n && !mem_ok(list))) { static bool said; if (!said) { said = true; kz_log("menu: the layouts of the page are not where they should be (%08X: %u at %08X), the pointer has no entries", keeper, n, list); } return; }
    for (u32 i = 0; i < n; i++) if (const u32 l = ld32(P(list + i * 4)); mem_ok(l)) layouts[ld32(P(l + 0xC))] = l;
    const float x = cursor_x, y = cursor_y; auto legend = [&] { for (auto& [id, l] : layouts) if (ld32(P(l)) == 0xF267A8) { const float x0 = (float)(s32)ld32(P(l + 0xB0)), y0 = (float)(s32)ld32(P(l + 0xB4)); if (y0 > 600 && y >= y0 && y < y0 + 34 && x >= x0) { legend_click(x - x0); return; } } };
    // A question ("Are you sure?") covers the page. Its answers are not among the page's elements: one element, always there, shows whatever question is asked, and only its layout knows the rows: {.. +160 count (0: no question), +164 the rows {.. +A0 chosen, +B0 x0 y0 x1 y1}}.
    // The answer under the pointer is chosen by the menu's own up and down, and a click counts once the game shows that answer as chosen, so it can never hit the other one.
    for (auto& [id, l] : layouts) if (ld32(P(l)) == 0xF27140) { const u32 rows = ld32(P(l + 0x160)), a = ld32(P(l + 0x164)); if (!rows || rows > 16 || !mem_ok(a)) continue;
        int on = -1, under = -1; for (u32 i = 0; i < rows; i++) { const u32 r = ld32(P(a + i * 4)); if (!mem_ok(r)) return; auto at = [&](u32 o) { return (float)(s32)ld32(P(r + o)); }; if (P(r + 0xA0)[0]) on = (int)i; if (x >= at(0xB0) && x < at(0xB8) && y >= at(0xB4) && y < at(0xBC)) under = (int)i; }
        const bool hit = cl != seen_click, moved = mv != seen_move; seen_move = mv; seen_click = cl; drag = 0; static int sent = -1; static u64 sent_at;
        if (press >= 0) { if (on == press) { press = -1; push(PAD_CROSS); return; } if (t - press_at > 600) press = -1; }
        if (under < 0) { if (hit) legend(); return; } if (on < 0 || (!hit && !moved)) return; if (hit) { press = under; press_at = t; if (logs()) kz_log("menu: click on answer %d of %u, %d is chosen", under, rows, on); }
        const int from = t - sent_at < 150 ? sent : on; for (int i = from; i != under; i += under > from ? 1 : -1) send(ctx, base, cx, under > from ? 1 : 0); if (from != under) { sent = under; sent_at = t; } return; }
    press = -1;
    const u32 fn = std::min(ld32(P(focus + 8)), 32u), fl = ld32(P(focus + 0xC)); const u32 root = focus + 0x24; auto focused = [&](u32 el) { for (u32 i = 0; i < fn; i++) if (ld32(P(fl + i * 4)) == el) return true; return false; };
    std::vector<Node> nodes; walk(root, layouts, nodes, { 0, 0, K_NONE, 0, -1e6f, -1e6f, 1e6f, 1e6f }, 0); const Node* at = nullptr; for (auto& q : nodes) if (q.has(x, y) || q.el == drag) { at = &q; if (q.el == drag) break; }
    if (bars) { for (auto& q : nodes) if (q.kind == K_BAR) P(q.el + 0x184)[0] = 1; if (mv == seen_move && cl == seen_click && !drag) return; }
    const bool click = cl != seen_click; if (logs() && click) { kz_log("menu: click at %.0f %.0f of %zu entries%s", x, y, nodes.size(), at ? "" : ", none there"); for (auto& q : nodes) kz_log("menu:   %08X kind %d, %d inside, %.0f %.0f .. %.0f %.0f%s%s", q.el, q.kind, q.kids, q.x0, q.y0, q.x1, q.y1, focused(q.el) ? " focused" : "", &q == at ? " <-" : ""); }
    if (at) if (const u32 on = ld32(P(at->el + 0x10C)); mem_ok(on) && !(guest_virtual(ctx, base, on, 0x14, nullptr, at->el) & 0xFF)) at = nullptr; // greyed
    const Node* spawn = nullptr; for (auto& q : nodes) if (q.kind == K_SPAWN) spawn = &q;
    if (spawn && !spawn->kids && click && !drag && (spawn->has(x, y) || (focused(spawn->el) && x >= 655 && x < 1200 && y >= 170 && y < 580))) { // no points to choose from (Guerrilla Warfare): the row's value is the word SPAWN, and a click on it spawns; so does one on the map beside it
        seen_move = mv; seen_click = cl; if (logs()) kz_log("menu: spawn, there are no points"); if (!focused(spawn->el)) { mouse_chose++; guest_at(ctx, base, 0x10ED9C, nullptr, focus, spawn->el, 0u, 0x1449E98u); } push(PAD_CROSS); return; }
    if (spawn && !at && !drag) { // the point under the pointer is chosen, a click spawns there; so does a click on "PRESS .. TO SPAWN", the line above the row
        const int point = focused(spawn->el) ? spawn_under(ctx, base, *spawn, x, y) : -1; if (point >= 0 && (int)ld32(P(spawn->el + 0x178)) != point) { guest_virtual(ctx, base, spawn->el, 0x58, nullptr, (u32)point); guest_at(ctx, base, 0x8B7920, nullptr, spawn->el); if (logs()) kz_log("menu: spawn point %d of %d", point, spawn->kids); }
        if (click && (point >= 0 || (x >= spawn->x0 && x < spawn->x1 && y >= spawn->y0 - 66 && y < spawn->y0 - 28))) { seen_move = mv; seen_click = cl; push(PAD_CROSS); return; } }
    seen_move = mv; seen_click = cl; if (drag && (!held[KEY_MOUSE1] || !at || at->el != drag)) { drag = 0; if (!click) return; } if (!at && click) { legend();
        if (const u32 bar = tab_bar(view)) for (int i = 0; i < 2; i++) if (const u32 l = ld32(P(bar + 0x16C + i * 4)); mem_ok(l)) { auto e = [&](u32 o) { return (float)(s32)ld32(P(l + o)); }; if (x >= e(0xB0) - 6 && x < e(0xB8) + 6 && y >= e(0xB4) - 6 && y < e(0xBC) + 6) push(i ? PAD_R2 : PAD_L2); } } // the pictures of L2 and R2 at the ends of a bar of tabs
    if (!at || (at->cut && !click)) return; // one that is half out of its list would scroll it away under the pointer
    if (at->kind == K_TAB) { if (click) tab_click(ctx, base, focus, *at, layouts); return; }
    if (at->kind == K_BAR) { if (at->above && !focused(at->above)) mouse_chose++, guest_at(ctx, base, 0x10ED9C, nullptr, focus, at->above, 0u, 0x1449E98u); if (click || drag) { drag = at->el; const float part = (x - at->x0) / (at->x1 - at->x0);
            if (at->bar >= SLIDE_COUNT + GFX_BARS) { pad_slider(PR_LOOK + at->bar - SLIDE_COUNT - GFX_BARS, part); sliders_moved = kbm_now(); } // CONTROLLER: CUSTOM CONTROLS
            else if (at->bar >= SLIDE_COUNT) { const int r = gfx_bar_row(at->bar - SLIDE_COUNT), was = gfx_get(r); gfx_part(r, part); if (gfx_get(r) != was) { sliders_moved = kbm_now(); rows_changed = true; } } // DISPLAY: the angles of view; GRAPHICS: LEVEL OF DETAIL
            else { const std::string was = kbm_slider_value(at->bar); kbm_slider(at->bar, part); if (kbm_slider_value(at->bar) != was) rows_changed = true; } } return; }
    if (!focused(at->el)) { mouse_chose++; guest_at(ctx, base, 0x10ED9C, nullptr, focus, at->el, 0u, 0x1449E98u); if (logs()) kz_log("menu: focus on %08X", at->el); }
    if (at->kind == K_SLIDER && (click || drag)) { // as many steps as bring the value to where the pointer is
        drag = at->el; const double lo = number(ctx, base, at->el, 0x16C), hi = number(ctx, base, at->el, 0x170); double was = number(ctx, base, at->el, 0x174); const double part = std::min(std::max((x - at->x0) / (at->x1 - at->x0), 0.f), 1.f), want = lo + (hi - lo) * part;
        for (int i = 0; i < 100 && hi > lo; i++) { const int way = want > was ? 3 : 2; send(ctx, base, cx, way); const double now = number(ctx, base, at->el, 0x174); if (now == was) break; if (std::fabs(now - want) >= std::fabs(was - want)) { send(ctx, base, cx, way ^ 1); break; } was = now; }
        return;
    }
    if (!click) return;
    if ((at->kind == K_SELECT || at->kind == K_SPAWN) && at->kids > 1) send(ctx, base, cx, value_way(*at, x)); else if (!spawn && (ld32(P(at->el)) != 0xF25B68 || acts(at->el, 0))) push(PAD_CROSS); // where one spawns X is for that, so a row with a single value does nothing
}
static void trophy_icons() { // where the icons of the rows stand that can be seen
    static bool had; const u32 l = trophy_list; trophy_list = 0; if (!l && !had) return; std::vector<TrophyRow> v; auto at = [](u32 o, u32 k) { return (float)(s32)ld32(P(o + 0xB0 + k)); };
    if (l) { const u32 n = ld32(P(l + 0x160)), rows = ld32(P(l + 0x164)); if (n <= 200 && mem_ok(rows)) for (u32 i = 0; i < n; i++) { const u32 r = ld32(P(rows + i * 4)); if (!mem_ok(r)) break; const float x = at(l, 0), y = at(l, 4) + (float)(s32)ld32(P(r + 0x20)), y1 = y + (float)((s32)ld32(P(r + 0xDC)) - (s32)ld32(P(r + 0xD4))); /* its place in the list: the rectangle of a row that is scrolled out of sight stays as it was */ if (y1 <= at(l, 4) || y >= at(l, 12)) continue; v.push_back({ (int)i, x + 10, y + 10, at(l, 0), at(l, 4), at(l, 8), at(l, 12), 1 }); } }
    had = !v.empty(); trophy_rows_set(v);
}
HOOK(00115C5C) { const u32 view = (u32)ctx.r[3]; if (mem_ok(view)) pointer(ctx, base, view), tab_pictures(view); orig_00115C5C(ctx, base); trophy_icons(); } // a page's view, once a frame

void kz3_cursor_init() {}
int kbm_menu_side(bool) { return 0; }
#endif
