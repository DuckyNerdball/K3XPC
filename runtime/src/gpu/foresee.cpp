// Which shaders will the game draw? Killzone 3's archive holds each fragment program behind the vertex program it is drawn with (some 4,300 pairs). What is missing there is the state: how a mesh stores its
// vertices, what kind of texture a unit has, the targets. That follows from the names of the program's inputs and textures, and what goes with which name is learnt from the pipelines drawn so far (the lists).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "foresee.h"
#include "watch.h"
#include "../runtime.h"
#include "../cpus.h"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <mutex>
#include <numeric>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace rsx {
namespace {
u64 be(const u8* p, int n) { u64 v = 0; while (n--) v = v << 8 | *p++; return v; }

// ---- inflate (RFC 1950, 1951) with tables: the archive is 9.7 GB
struct Inflate {
    const u8* p, * e; u64 bits = 0; int n = 0; bool bad = false;
    void fill() { if (e - p >= 8) { u64 v; memcpy(&v, p, 8); bits |= v << n; p += (63 - n) >> 3; n |= 56; } else while (n <= 56 && p < e) { bits |= (u64)*p++ << n; n += 8; } }
    u32 get(int k) { if (n < k) fill(); if (n < k) { bad = true; return 0; } const u32 v = (u32)(bits & ((1ull << k) - 1)); bits >>= k; n -= k; return v; }
    static constexpr int FAST = 10;
    struct Huff { u16 fast[1 << FAST], count[16], sym[320]; };
    static void build(Huff& h, const u8* len, int k) {
        memset(h.fast, 0, sizeof h.fast); memset(h.count, 0, sizeof h.count); for (int i = 0; i < k; i++) h.count[len[i]]++; h.count[0] = 0; u16 at[16]{}, code[16]{}; for (int i = 1; i < 15; i++) at[i + 1] = at[i] + h.count[i]; for (int i = 1; i < 16; i++) code[i] = (u16)((code[i - 1] + h.count[i - 1]) << 1);
        for (int i = 0; i < k; i++) if (const int l = len[i]) { h.sym[at[l]++] = (u16)i; u32 c = code[l]++, r = 0; if (l > FAST) continue; for (int b = 0; b < l; b++) r |= (c >> b & 1) << (l - 1 - b); for (; r < 1u << FAST; r += 1u << l) h.fast[r] = (u16)(i << 4 | l); } }
    u32 decode(const Huff& h) {
        if (n < 15) fill(); if (const u16 f = h.fast[bits & ((1 << FAST) - 1)]) { const int l = f & 15; if (l > n) { bad = true; return 0; } bits >>= l; n -= l; return f >> 4; }
        int code = 0, first = 0, index = 0; for (int l = 1; l < 16; l++) { if (!n) { bad = true; return 0; } code |= (int)(bits & 1); bits >>= 1; n--; const int c = h.count[l]; if (code - c < first) return h.sym[index + code - first]; index += c; first = (first + c) << 1; code <<= 1; } bad = true; return 0; }
    bool codes(const Huff& lit, const Huff& dist, u8* o, size_t& at, size_t cap) {
        static const u16 lb[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 }, db[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
        static const u8 le[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 }, de[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
        while (!bad) {
            u32 s = decode(lit); if (s < 256) { if (at >= cap) return false; o[at++] = (u8)s; continue; } if (s == 256) return !bad; s -= 257; if (s >= 29) return false;
            const u32 len = lb[s] + get(le[s]), d = decode(dist); if (d >= 30) return false; const size_t back = db[d] + get(de[d]); if (back > at || at + len > cap) return false; const u8* f = o + at - back; u8* t = o + at; for (u32 i = 0; i < len; i++) t[i] = f[i]; at += len;
        }
        return false; }
    bool run(u8* o, size_t cap) { // exactly cap bytes
        if (e - p < 6 || (p[0] & 15) != 8 || (p[0] << 8 | p[1]) % 31 || p[1] & 32) return false; p += 2; size_t at = 0; Huff a, b;
        for (bool last = false; !last && !bad;) {
            last = get(1); const u32 type = get(2);
            if (type == 0) { get(n & 7); if (bad) return false; p -= n >> 3; bits = 0; n = 0; if (e - p < 4) return false; const u32 len = p[0] | p[1] << 8; p += 4; if ((size_t)(e - p) < len || at + len > cap) return false; memcpy(o + at, p, len); p += len; at += len; }
            else if (type == 1) { u8 l[320]; for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; memset(l + 288, 5, 30); build(a, l, 288); build(b, l + 288, 30); if (!codes(a, b, o, at, cap)) return false; }
            else if (type == 2) {
                const u32 hl = get(5) + 257, hd = get(5) + 1, hc = get(4) + 4; static const u8 ord[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 }; u8 l[330]{}; for (u32 i = 0; i < hc; i++) l[ord[i]] = (u8)get(3); if (hl > 286 || hd > 30) return false; build(a, l, 19); memset(l, 0, sizeof l);
                for (u32 i = 0; i < hl + hd && !bad;) { const u32 s = decode(a); u32 r; u8 v = 0; if (s < 16) { l[i++] = (u8)s; continue; } if (s == 16) { if (!i) return false; v = l[i - 1]; r = 3 + get(2); } else r = s == 17 ? 3 + get(3) : 11 + get(7); if (i + r > hl + hd) return false; while (r--) l[i++] = v; }
                Huff c; build(c, l, (int)hl); build(b, l + hl, (int)hd); if (!codes(c, b, o, at, cap)) return false;
            } else return false;
        }
        return !bad && at == cap; }
};

// ---- the programs of the archive
using Names = std::vector<std::pair<u32, u32>>;                        // {input or texture unit, name}, ascending
struct Program { u32 kind = 0, in_mask = 0, control = 0; Names names; std::vector<u8> code; }; // kind: 0 vertex, 1 fragment; the code of a fragment program without its constants
struct Found { std::vector<Program> p; std::vector<std::pair<u32, u32>> pairs; };
struct Collect { // one thread's harvest
    std::unordered_map<u64, u32> at; Found f; std::set<std::pair<u32, u32>> pairs; u32 prev = 0; u64 prev_end = ~0ull; bool prev_vertex = false;
    // The names count: some programs are there more than once with the same code and other names, and which variants to make follows from the names. Without them the first one found stayed, which with several threads was chance
    static u64 id(const Program& p) { return hash_bytes(p.code.data(), p.code.size()) * 3 + p.kind + (u64)p.control * 0x9E3779B97F4A7C15ull + hash_bytes(p.names.data(), p.names.size() * 8) * 5 + p.in_mask * 0xD6E8FEB86659FD93ull; }
    u32 add(Program&& p) { auto [it, fresh] = at.try_emplace(id(p), (u32)f.p.size()); if (fresh) f.p.push_back(std::move(p)); return it->second; }
    // A program as the engine stores it: "SHO" 8, tools/shaders/sho.py. False: something else that looks like one.
    bool blob(const u8* b, u32 n, u64 where) {
        const u32 kind = (u32)be(b + 4, 4), na = (u32)be(b + 10, 2), ns = (u32)be(b + 14, 2), oa = (u32)be(b + 16, 2), os = (u32)be(b + 20, 2), pr = (u32)be(b + 22, 2); if (kind > 1 || pr + 32 > n || oa + na * 8 > n || os + ns * 8 > n) return false; Program p; p.kind = kind; const u8* q = b + pr;
        for (u32 i = 0; i < (kind ? ns : na); i++) { const u8* a = b + (kind ? os : oa) + i * 8; p.names.push_back({ (u32)be(a + 4, 4), (u32)be(a, 4) }); } std::sort(p.names.begin(), p.names.end());
        if (!kind) { const u32 count = (u32)be(q, 2), code = (u32)be(q + 18, 2); p.in_mask = (u32)be(q + 4, 4); if (!count || pr + code + count * 16 > n) return false; p.code.assign(q + code, q + code + count * 16); }
        else { const u32 size = (u32)be(q, 4), code = (u32)be(q + 16, 4); p.in_mask = (u32)be(q + 4, 4); p.control = (u32)be(q + 8, 4); if (!size || size & 15 || pr + (u64)code + size > n) return false; p.code.assign(q + code, q + code + size); try { const FpInfo i = fp_scan(p.code.data(), size, p.control); for (u16 c : i.consts) memset(&p.code[c * 16], 0, 16); p.code.resize(i.size); } catch (Unhandled&) { return false; } }
        const bool vertex = !kind; const u32 me = add(std::move(p)); if (!vertex && prev_vertex && prev_end == where) pairs.insert({ prev, me }); prev = me; prev_vertex = vertex; prev_end = where + 4 + n; return true; } // where: of its size, which stands before it
};
struct Archive {
    std::vector<u8> toc; u32 count = 0, blocks = 0; const u8* sizes = nullptr;
    bool open(HANDLE f) { u8 h[32]; if (!read(f, 0, h, 32) || memcmp(h, "PSAR", 4) || memcmp(h + 8, "zlib", 4) || be(h + 16, 4) != 30 || be(h + 24, 4) != 65536 || be(h + 28, 4) & 4) return false; const u32 n = (u32)be(h + 12, 4); count = (u32)be(h + 20, 4); if (n > 64 << 20 || 32 + (u64)count * 30 > n) return false; toc.resize(n); if (!read(f, 0, toc.data(), n)) return false; sizes = &toc[32 + count * 30ull]; blocks = (n - 32 - count * 30) / 2; return true; }
    static bool read(HANDLE f, u64 at, void* d, u32 n) { OVERLAPPED o{}; o.Offset = (DWORD)at; o.OffsetHigh = (DWORD)(at >> 32); DWORD got = 0; return ReadFile(f, d, n, &got, &o) && got == n; }
    // The file's bytes in pieces: take(data, size, last) returns how many bytes at the end it wants to see again
    template <class F> bool each(HANDLE f, u32 i, F&& take) const {
        const u8* t = &toc[32 + i * 30ull]; u32 b = (u32)be(t + 16, 4); u64 left = be(t + 20, 5), at = be(t + 25, 5); std::vector<u8> z, d; size_t keep = 0;
        while (left) { u32 k = 0; u64 in = 0, out = 0; for (; k < 32 && out < left; k++) { if (b + k >= blocks) return false; const u32 want = (u32)std::min<u64>(left - out, 65536), n = (u32)be(sizes + (b + k) * 2ull, 2); in += n ? n : want; out += want; }
            z.resize((size_t)in); if (!read(f, at, z.data(), (u32)in)) return false; d.resize(keep + (size_t)out); u8* o = &d[keep]; const u8* p = z.data(); for (u32 j = 0; j < k; j++) { const u32 want = (u32)std::min<u64>(left, 65536), n0 = (u32)be(sizes + (b + j) * 2ull, 2), n = n0 ? n0 : want; if (n0 && n > 1 && p[0] == 0x78) { if (!Inflate{ p, p + n }.run(o, want)) return false; } else if (n == want) memcpy(o, p, want); else return false; p += n; o += want; left -= want; }
            at += in; b += k; keep = std::min(take(d.data(), d.size(), !left), d.size()); memmove(d.data(), d.data() + d.size() - keep, keep); }
        return true; }
};
u32 scan_workers = 0; // foresee_read: so many threads, at the process's own priority; 0: at most 8 of the lowest, beside a game
Found scan(const std::filesystem::path& file) {
    Found all; HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr); if (f == INVALID_HANDLE_VALUE) return all; Archive a; if (!a.open(f)) { kz_log("shaders ahead: %s is not understood", file.string().c_str()); CloseHandle(f); return all; }
    struct Item { u64 size; u32 i; }; std::vector<Item> items; { std::string names; a.each(f, 0, [&](const u8* d, size_t n, bool) { names.append((const char*)d, n); return (size_t)0; }); std::unordered_set<u64> had; size_t p = 0;
        for (u32 i = 1; i < a.count && p < names.size(); i++) { size_t q = names.find('\n', p); if (q == names.npos) q = names.size(); std::string n = names.substr(p, q - p); p = q + 1; for (char& c : n) c = (char)tolower((unsigned char)c); const u8* t = &a.toc[32 + i * 30ull]; if (n.find("lumps/") != n.npos && had.insert(be(t + 16, 4) << 32 ^ be(t + 25, 5)).second) items.push_back({ be(t + 20, 5), i }); } } // the archive names some data twice
    std::sort(items.begin(), items.end(), [](const Item& x, const Item& y) { return x.size > y.size; });
    const bool quiet = !scan_workers; const u32 n = quiet ? std::clamp(cpu_count() / 2, 1u, 8u) : scan_workers; std::vector<Collect> c(n); std::atomic<u32> next{ 0 }, bad{ 0 }; std::vector<std::thread> t;
    for (u32 k = 0; k < n; k++) t.emplace_back([&, k] { if (quiet) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); SetThreadDescription(GetCurrentThread(), L"shaders ahead"); Collect& me = c[k];
        for (u32 i; (i = next++) < items.size();) { u64 base = 0; me.prev_end = ~0ull; u64 done = 0; // base: where the piece begins in the file; done: up to where programs were taken
            const bool ok = a.each(f, items[i].i, [&](const u8* d, size_t size, bool last) { size_t p = 4, keep = 0;
                while (p + 32 < size) { const u8* s = (const u8*)memchr(d + p, 'S', size - p - 32); if (!s) break; p = s - d; if (s[1] != 'H' || s[2] != 'O' || s[3] != 8 || s[4] || s[5] || s[6] || s[7] > 1 || base + p < done) { p++; continue; }
                    const u32 z = (u32)be(s - 4, 4); if (z < 0x18 || z > 1 << 20) { p++; continue; } if (p + z > size) { if (!last) { keep = size - (p - 4); break; } p++; continue; } if (me.blob(s, z, base + p - 4)) { p += z; done = base + p; } else p++; }
                if (!keep) keep = std::min<size_t>(size, 64); base += size - keep; return keep; });
            bad += !ok; } if (quiet) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); });
    for (auto& x : t) x.join(); CloseHandle(f); if (bad) kz_log("shaders ahead: %u files of the archive cannot be unpacked", bad.load());
    Collect sum; for (auto& x : c) { std::vector<u32> to; for (auto& p : x.f.p) to.push_back(sum.add(std::move(p))); for (auto [v, q] : x.pairs) sum.pairs.insert({ to[v], to[q] }); }
    // Always in the same order, whichever thread found what
    std::vector<u32> order(sum.f.p.size()), place(order.size()); std::iota(order.begin(), order.end(), 0u); std::vector<u64> ids; for (auto& p : sum.f.p) ids.push_back(Collect::id(p)); std::sort(order.begin(), order.end(), [&](u32 x, u32 y) { return ids[x] < ids[y]; });
    for (u32 i = 0; i < order.size(); i++) { place[order[i]] = i; all.p.push_back(std::move(sum.f.p[order[i]])); } for (auto [v, q] : sum.pairs) all.pairs.push_back({ place[v], place[q] }); std::sort(all.pairs.begin(), all.pairs.end()); return all;
}
// What the scan found, kept beside the player's shader list so that it is done once: "KZF2", what the archive was, then the programs and the pairs
constexpr u32 FILE_VERSION = 0x32465A4B;
struct Stamp { u64 size = 0, time = 0; bool operator==(const Stamp&) const = default; };
void save(const std::filesystem::path& file, const Stamp& st, const Found& f) {
    std::vector<u8> b; auto u = [&](u32 v) { b.insert(b.end(), (u8*)&v, (u8*)&v + 4); }; u(FILE_VERSION); b.insert(b.end(), (u8*)&st, (u8*)&st + sizeof st); u((u32)f.p.size()); u((u32)f.pairs.size());
    for (auto& p : f.p) { u(p.kind); u(p.in_mask); u(p.control); u((u32)p.names.size()); u((u32)p.code.size()); for (auto [a, n] : p.names) { u(a); u(n); } b.insert(b.end(), p.code.begin(), p.code.end()); } for (auto [v, q] : f.pairs) { u(v); u(q); }
    const u64 sum = hash_bytes(b.data(), b.size()); b.insert(b.end(), (u8*)&sum, (u8*)&sum + 8); std::filesystem::path t = file; t += ".tmp"; FILE* o = _wfopen(t.c_str(), L"wb"); if (!o) return; const bool ok = fwrite(b.data(), 1, b.size(), o) == b.size(); if (!fclose(o) && ok) MoveFileExW(t.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}
bool load(const std::filesystem::path& file, const Stamp& st, Found& f) {
    FILE* i = _wfopen(file.c_str(), L"rb"); if (!i) return false; std::vector<u8> b; fseek(i, 0, SEEK_END); b.resize(ftell(i)); rewind(i); const bool got = fread(b.data(), 1, b.size(), i) == b.size(); fclose(i); if (!got || b.size() < 36) return false; u64 sum; memcpy(&sum, &b[b.size() - 8], 8); if (hash_bytes(b.data(), b.size() - 8) != sum) return false;
    size_t at = 0; auto u = [&] { u32 v; memcpy(&v, &b[at], 4); at += 4; return v; }; Stamp was; if (u() != FILE_VERSION) return false; memcpy(&was, &b[at], sizeof was); at += sizeof was; if (!(was == st)) return false; f.p.resize(u()); f.pairs.resize(u());
    for (auto& p : f.p) { p.kind = u(); p.in_mask = u(); p.control = u(); p.names.resize(u()); const u32 n = u(); for (auto& [a, m] : p.names) { a = u(); m = u(); } p.code.assign(&b[at], &b[at] + n); at += n; } for (auto& [v, q] : f.pairs) { v = u(); q = u(); } return true;
}

// The programs of the game's archive, and after them those only the player's map packs (DLC) have: each archive is read once and has its own file. Without a pack nothing of one is ever looked at.
bool gather(const std::string& dir, const Sources& from, Found& f, bool& fresh) {
    std::unordered_map<u64, u32> at; std::set<std::pair<u32, u32>> pairs; if (from.size() > 1) kz_log("shaders ahead: with %zu map pack%s", from.size() - 1, from.size() > 2 ? "s" : "");
    for (auto& [n, archive] : from) {
        std::error_code ec; Stamp st; st.size = std::filesystem::file_size(archive, ec); if (ec) { kz_log("shaders ahead: %s is not there", archive.string().c_str()); if (n) continue; return false; } st.time = (u64)std::filesystem::last_write_time(archive, ec).time_since_epoch().count();
        const std::filesystem::path file = std::filesystem::path(dir) / (n ? "programs_ahead_dlc" + std::to_string(n) + ".bin" : std::string("programs_ahead.bin")); Found one; Found& to = n ? one : f;
        if (!load(file, st, to)) { to = {}; if (n) kz_log("shaders ahead: reading the shader programs of map pack %d, once", n); else kz_log("shaders ahead: reading the shader programs of the game's archive, once"); to = scan(archive); fresh = true; if (to.p.empty()) { if (n) { kz_log("shaders ahead: none found in map pack %d", n); continue; } return false; } save(file, st, to); }
        if (!n) { if (from.size() > 1) { for (u32 i = 0; i < f.p.size(); i++) at[Collect::id(f.p[i])] = i; pairs.insert(f.pairs.begin(), f.pairs.end()); } continue; }
        std::vector<u32> now; for (auto& p : one.p) { auto [it, first] = at.try_emplace(Collect::id(p), (u32)f.p.size()); if (first) f.p.push_back(std::move(p)); now.push_back(it->second); } for (auto [v, q] : one.pairs) if (pairs.insert({ now[v], now[q] }).second) f.pairs.push_back({ now[v], now[q] });
    }
    return !f.p.empty();
}

// ---- what goes with which name
std::unordered_set<u64> archive_has; std::atomic<bool> archive_read{ false }; // foresee_has
struct Vp { u64 hash = 0, sig = 0; VpInfo info; const std::vector<u8>* code = nullptr; bool ok = false; };
struct Fp { u64 hash[2]{}, sig = 0; FpInfo info; const std::vector<u8>* code = nullptr; bool ok = false; };
u64 signature(const Program& p) { std::vector<u32> w = { p.kind ? p.control : p.in_mask }; for (auto [a, n] : p.names) if (p.kind || p.in_mask >> a & 1) { w.push_back(a); w.push_back(n); } return hash_bytes(w.data(), w.size() * 4); }
struct State { u32 control; u8 tex[16]; u8 alpha_func, srgb; u16 color[4]; u16 depth; u16 sample_mask; u8 samples; u64 expand; bool operator<(const State& o) const { return memcmp(this, &o, sizeof *this) < 0; } }; // of a fragment half
State state_of(const PipeKey& k) { State s; memset(&s, 0, sizeof s); s.control = k.control; memcpy(s.tex, k.tex, 16); s.alpha_func = k.alpha_func; s.srgb = k.srgb; memcpy(s.color, k.color, 8); s.depth = k.depth; s.sample_mask = k.sample_mask; s.samples = k.samples; s.expand = k.expand; return s; }
struct Layout { u8 attr[16][4]; u8 clamp; bool operator<(const Layout& o) const { return memcmp(this, &o, sizeof *this) < 0; } };

u32 work(std::string dir, Sources from, std::vector<Drawn> lists) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); SetThreadDescription(GetCurrentThread(), L"shaders ahead"); const u64 t0 = GetTickCount64(); static Found f; bool fresh = false; if (!gather(dir, from, f, fresh)) return 0;
    static std::vector<Vp> vp(f.p.size()); static std::vector<Fp> fp(f.p.size()); static std::deque<std::vector<u8>> keep; std::unordered_map<u64, std::vector<u32>> vat, fat; u32 nv = 0, nf = 0, odd = 0;
    static const bool whole = getenv("KZ_AHEAD_WHOLE") != nullptr; // tests: every program of the archive as fprog_get looks at one it has not met; "left out" below has to stay the same (docs/RENDERER.md)
    for (u32 i = 0; i < f.p.size(); i++) { const Program& p = f.p[i]; try {
            if (!p.kind) { Vp& v = vp[i]; v.info = vp_scan(p.code.data(), (u32)p.code.size() / 16); v.hash = hash_bytes(p.code.data(), v.info.count * 16); v.sig = signature(p); v.code = &p.code; v.ok = true; vat[v.hash].push_back(i); }
            else { Fp& q = fp[i]; q.info = fp_scan(p.code.data(), (u32)p.code.size(), p.control); fp_check(p.code.data(), q.info, p.control, whole); for (int w = 0; w < 2; w++) q.hash[w] = fprog_hash(p.code.data(), q.info, w); fat[q.hash[0]].push_back(i); if (q.hash[1] != q.hash[0]) fat[q.hash[1]].push_back(i); q.sig = signature(p); q.code = &p.code; q.ok = true; } } catch (Unhandled&) { odd++; } }
    if (!archive_read) { for (auto& q : fp) if (q.ok) archive_has.insert({ q.hash[0], q.hash[1] }); archive_read.store(true, std::memory_order_release); }
    { std::set<u64> one; for (auto& q : fp) if (q.ok) one.insert(q.hash[0]); nv = (u32)vat.size(); nf = (u32)one.size(); } // different programs, whatever their names
    std::unordered_map<u64, std::set<Layout>> layouts; std::unordered_map<u64, std::set<State>> by_sig, by_prog; std::unordered_map<u32, std::map<u8, u32>> kinds; std::map<u32, std::map<State, u32>> targets; std::unordered_map<u64, std::set<u16>> clamps; u32 learnt = 0; // targets: by what a program writes
    for (auto& d : lists) { const auto a = vat.find(d.vhash), b = fat.find(d.fhash); if (d.k.points || d.k.stipple > 1 || !d.k.topology_class) continue;
        if (a != vat.end()) { Layout l; memcpy(l.attr, d.k.attr, 64); l.clamp = d.k.depth_clamp; for (u32 i : a->second) layouts[vp[i].sig].insert(l); } if (b == fat.end()) continue; learnt++;
        State s = state_of(d.k); by_prog[d.fhash & ~(1ull << 63)].insert(s); for (u32 i : b->second) { by_sig[fp[i].sig].insert(s); for (auto [unit, name] : f.p[i].names) if (unit < 16) kinds[name][s.tex[unit]]++; } memset(s.tex, 0, 16); s.expand = 0; targets[f.p[b->second[0]].control][s]++; }
    std::unordered_map<u32, std::vector<const State*>> states; std::deque<State> guessed; u32 unknown = 0;
    auto states_of = [&](u32 i) -> std::vector<const State*>& { auto [it, first] = states.try_emplace(i); if (!first) return it->second; auto& r = it->second; const Fp& q = fp[i]; std::set<const State*> had; auto take = [&](std::unordered_map<u64, std::set<State>>& m, u64 k) { if (auto j = m.find(k); j != m.end()) for (auto& s : j->second) { bool twice = false; for (auto* h : r) twice |= !memcmp(h, &s, sizeof s); if (!twice) r.push_back(&s); } };
        take(by_prog, q.hash[0] & ~(1ull << 63)); take(by_sig, q.sig); if (!r.empty()) return r; unknown++; // never seen the like: each unit as its name says, the three most frequent targets of programs with the same outputs
        std::vector<std::pair<u32, State>> t; for (auto& [s, n] : targets[f.p[i].control]) t.push_back({ n, s }); std::sort(t.begin(), t.end(), [](auto& x, auto& y) { return x.first > y.first; }); if (t.size() > 3) t.resize(3);
        for (auto& [n, s] : t) { State g = s; for (auto [unit, name] : f.p[i].names) if (unit < 16) if (auto k = kinds.find(name); k != kinds.end()) g.tex[unit] = std::max_element(k->second.begin(), k->second.end(), [](auto& x, auto& y) { return x.second < y.second; })->first; guessed.push_back(g); r.push_back(&guessed.back()); } return r; };
    u32 wv = 0, wf = 0; auto apply = [](PipeKey& k, const State& s) { k.control = s.control; memcpy(k.tex, s.tex, 16); k.alpha_func = s.alpha_func; k.srgb = s.srgb; memcpy(k.color, s.color, 8); k.depth = s.depth; k.sample_mask = s.sample_mask; k.samples = s.samples; k.expand = s.expand; };
    // The world first (four targets), then the rest; the pattern of a fade between two levels of detail is another program half, so both.
    for (int turn = 0; turn < 2; turn++) for (auto [v, i] : f.pairs) { if (!vp[v].ok || !fp[i].ok) continue; const Fp& q = fp[i]; for (const State* s : states_of(i)) { if ((s->color[3] != 0) == (turn != 0)) continue;
            PipeKey k; apply(k, *s); k.topology_class = 2; k.reads = q.info.in_mask & 0x3FFE; const bool wide = s->control & 0x40;
            for (int fade = 0; fade < 2; fade++) { k.stipple = (u8)fade; wf += lib_want(LIB_FRAGMENT, k, q.hash[wide], { q.code->data(), nullptr, &q.info, &q.info.consts, wide }); }
            if (auto l = layouts.find(vp[v].sig); l != layouts.end()) for (auto& y : l->second) { memcpy(k.attr, y.attr, 64); k.depth_clamp = y.clamp; wv += lib_want(LIB_VERTEX, k, vp[v].hash, { vp[v].code->data(), &vp[v].info }); } } }
    const u32 make = lib_begin();
    kz_log("shaders ahead: %u vertex and %u fragment programs in %zu pairs%s (%.1f s%s); learnt from %u of %zu pipelines drawn so far; %u vertex and %u fragment halves, %u of them to make now; %u programs guessed by their names", nv, nf, f.pairs.size(), odd ? (", " + std::to_string(odd) + " left out").c_str() : "", (GetTickCount64() - t0) / 1e3, fresh ? ", from the archive" : "", learnt, lists.size(), wv, wf, make, unknown); return make;
}

// ---- the list K3XPC ships (sdk/shaders/pipelines.k3x): what every level draws, without any program: "K3PL", the version of the keys, how many; then {hash of the vertex program, hash of the fragment
// program with its constants at zero, constants | wide << 30, key}. The programs themselves come from the player's own archive and EBOOT, on the player's PC.
constexpr u32 LIST_MAGIC = 0x4C50334B; struct Entry { u64 v, f; u32 flags; PipeKey k; };
bool read_file(const std::filesystem::path& p, std::vector<u8>& d) { FILE* f = _wfopen(p.c_str(), L"rb"); if (!f) return false; _fseeki64(f, 0, SEEK_END); d.resize((size_t)_ftelli64(f)); rewind(f); const bool ok = fread(d.data(), 1, d.size(), f) == d.size(); fclose(f); return ok; }
u64 zeroed_hash(const u8* code, size_t n, const std::vector<u16>& q, bool wide) { std::vector<u8> c(code, code + n); for (u16 x : q) if (x * 16u + 16 <= n) memset(&c[x * 16], 0, 16); return hash_bytes(c.data(), c.size()) * 3 + wide; }
}
bool foresee_has(u64 h) { return archive_read.load(std::memory_order_acquire) && archive_has.count(h); }
void foresee_start(const std::string& dir, const Sources& from, std::vector<Drawn> lists) { std::thread([=] { work(dir, from, lists); }).detach(); }
bool foresee_read(const std::string& dir, const Sources& from, u32 threads) { scan_workers = threads; Found f; bool fresh = false; return gather(dir, from, f, fresh); }
u32 foresee_now(const std::string& dir, const Sources& from, std::vector<Drawn> lists) { return work(dir, from, std::move(lists)); }
// For the package (tools/package/make_package.sh): the lists of test games, their programs named by hash
int list_make(const std::filesystem::path& out, const std::vector<std::filesystem::path>& from) {
    std::set<std::vector<u8>> had; std::vector<u8> o; u32 n = 0; auto put = [&](const void* p, size_t k) { o.insert(o.end(), (const u8*)p, (const u8*)p + k); }; const u32 head[3] = { LIST_MAGIC, pipeline_key_version(), 0 }; put(head, 12);
    for (auto& p : from) { std::vector<u8> d; if (!read_file(p, d)) { kz_log("list: %s cannot be read", p.string().c_str()); return -1; } const int bad = pipeline_records(d, [&](const PipeKey& k, const u8* vc, u32 vn, const u8* fc, u32 fn, const std::vector<u16>& q, u32 flags) {
            Entry e; e.v = hash_bytes(vc, vn); e.f = zeroed_hash(fc, fn, q, flags >> 30 & 1); e.flags = flags; e.k = k; e.k.vprog = e.k.fprog = 0; std::vector<u8> b((const u8*)&e.v, (const u8*)&e.v + 8); b.insert(b.end(), (const u8*)&e.f, (const u8*)&e.f + 8); b.insert(b.end(), (const u8*)&e.flags, (const u8*)&e.flags + 4); b.insert(b.end(), (const u8*)&e.k, (const u8*)&e.k + sizeof e.k);
            if (had.insert(b).second) { put(b.data(), b.size()); n++; } }); if (bad) { kz_log("list: %s is damaged or of another version", p.string().c_str()); return -1; } }
    memcpy(&o[8], &n, 4); FILE* f = _wfopen(out.c_str(), L"wb"); if (!f) return -1; const bool ok = fwrite(o.data(), 1, o.size(), f) == o.size(); return !fclose(f) && ok ? (int)n : -1;
}
Filled list_fill(const std::vector<std::filesystem::path>& lists, const std::string& dir, const Sources& from, const std::filesystem::path& eboot, const std::filesystem::path& out) {
    Filled r; std::vector<u8> d; u32 head[3]; for (auto& list : lists) { if (!read_file(list, d) || d.size() < 12) { r.why = "the pipeline list of this K3XPC is missing"; return r; } memcpy(head, d.data(), 12); constexpr size_t each = 20 + sizeof(PipeKey); if (head[0] != LIST_MAGIC || head[1] != pipeline_key_version() || d.size() != 12 + head[2] * each) { r.why = "the pipeline list of this K3XPC is damaged or of another version"; return r; } } constexpr size_t each = 20 + sizeof(PipeKey);
    Found f; if (bool fresh = false; !gather(dir, from, f, fresh)) { r.why = "no shader programs were found in the game's archive"; return r; }
    Collect all; for (auto& p : f.p) all.add(std::move(p)); // and those in the EBOOT: the engine's own small ones (start-up pictures, films, fonts)
    if (read_file(eboot, d) && d.size() > 64) for (size_t p = 0; p + 32 < d.size();) { const u8* s = (const u8*)memchr(&d[p], 'S', d.size() - p - 32); if (!s) break; p = s - d.data(); if (s[1] != 'H' || s[2] != 'O' || s[3] != 8 || s[4] || s[5] || s[6] || s[7] > 1) { p++; continue; } all.blob(s, (u32)std::min<size_t>(d.size() - p, 1 << 20), ~0ull - 1); p += 4; }
    struct P { std::vector<u8> code; std::vector<u16> q; }; std::unordered_map<u64, P> v, w; // by hash
    for (auto& p : all.f.p) { if (!p.kind) { v[hash_bytes(p.code.data(), p.code.size())] = { p.code, {} }; r.vertex++; continue; } r.fragment++; for (u32 wide = 0; wide < 2; wide++) try { const FpInfo i = fp_scan(p.code.data(), (u32)p.code.size(), wide ? 0x40 : 0); w[zeroed_hash(p.code.data(), i.size, i.consts, wide)] = { { p.code.begin(), p.code.begin() + i.size }, i.consts };
                if (std::vector<u8> c; fprog_ungraded_code(p.code, i, c)) w[zeroed_hash(c.data(), c.size(), i.consts, wide)] = { c, i.consts }; } catch (Unhandled&) {} } // COLOR GRADING off draws a program of ours, made from the game's
    std::vector<u8> o; const u32 kv = pipeline_key_version(); o.insert(o.end(), (const u8*)&kv, (const u8*)&kv + 4);
    for (auto& list : lists) if (read_file(list, d) && d.size() >= 12) { memcpy(head, d.data(), 12); if (d.size() != 12 + head[2] * each) continue; for (u32 i = 0; i < head[2]; i++) { const u8* e = &d[12 + i * each]; Entry x; memcpy(&x.v, e, 8); memcpy(&x.f, e + 8, 8); memcpy(&x.flags, e + 16, 4); memcpy(&x.k, e + 20, sizeof x.k); auto a = v.find(x.v); auto b = w.find(x.f); r.listed++; if (a == v.end() || b == w.end() || b->second.q.size() != (x.flags & 0xFFFF)) { r.missing++; continue; }
        pipeline_record(o, x.k, a->second.code, b->second.code, b->second.q, x.flags); r.filled++; } }
    std::filesystem::path t = out; t += ".tmp"; FILE* g = _wfopen(t.c_str(), L"wb"); const bool ok = g && fwrite(o.data(), 1, o.size(), g) == o.size(); if (g && !fclose(g) && ok && MoveFileExW(t.c_str(), out.c_str(), MOVEFILE_REPLACE_EXISTING)) return r; r.why = "cannot write " + out.string() + " (is the drive full?)"; return r;
}
}
