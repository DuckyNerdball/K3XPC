#include <atomic>
#include <fstream>
// cellFs: guest paths map to host folders. The disc is strictly read-only; saves and caches go to port/userdata.
#include "game_build.h"
#include "runtime.h"
#include "hle.h"
#include "port_menu.h"
#include "services.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
namespace fs = std::filesystem;

// The game runs as on a console with update 1.29 installed: the EBOOT is the update's (<update>/USRDIR/EBOOT.elf, the folder
// <TITLE_ID> of the console's /dev_hdd0/game: BCES00081 or BCUS98116), the disc (the folder holding PS3_GAME) is /dev_bdvd. KZ_DISC names the disc;
// otherwise it is looked for next to the update: a folder whose PS3_GAME/PARAM.SFO has the same TITLE_ID. An EBOOT inside a
// disc's PS3_GAME/USRDIR runs that disc without an update.
static bool patch_folder(const fs::path& f) { return f == "patch_data_ps3" || f == "patch_data_ps3_sp" || f == "patch_data_ps3_mp"; } // Killzone 3 has one for single player and one for multiplayer, with the same patches of the menu pages
static fs::path disc_root, update_root, user_root; static std::string title_id = "BCES00081", update_mount = "/dev_hdd0/game/BCES00081"; // the copy's own
static std::string sfo_string(const fs::path& sfo, const char* key);
void fs_init(const char* eboot, const char* user) {
    const fs::path usrdir = fs::absolute(eboot).parent_path(), top = usrdir.parent_path();
    if (top.filename() == "PS3_GAME") disc_root = top.parent_path();
    else {
        update_root = top; const std::string id = sfo_string(top / "PARAM.SFO", "TITLE_ID"); if (!id.empty()) { title_id = id; update_mount = "/dev_hdd0/game/" + id; }
        if (const char* e = getenv("KZ_DISC")) disc_root = fs::absolute(e);
        else { std::error_code ec; for (auto& d : fs::directory_iterator(top.parent_path(), ec)) if (d.is_directory() && fs::exists(d.path() / "PS3_GAME/PARAM.SFO") && sfo_string(d.path() / "PS3_GAME/PARAM.SFO", "TITLE_ID") == id) { disc_root = d.path(); break; } }
        if (disc_root.empty()) kz_fatal(nullptr, "the disc of %s is not next to %s: KZ_DISC names it", id.c_str(), top.string().c_str());
        if (KZ_GAME == 2 && !update_has_data(update_root)) kz_fatal(nullptr, "your 1.29 folder needs update 1.28's data: copy 1.28's added_data_ps3.psarc and patch_data_ps3 folder into %s", (update_root / "USRDIR").string().c_str());
    }
    user_root = fs::absolute(user);
    fs::create_directories(user_root / "dev_hdd0"); fs::create_directories(user_root / "dev_hdd1");
    kz_log("disc: %s", disc_root.string().c_str()); if (!update_root.empty()) kz_log("update: %s (version %s)", update_root.string().c_str(), sfo_string(update_root / "PARAM.SFO", "APP_VER").c_str());
}
bool fs_updated() { return !update_root.empty(); }
const char* fs_title_id() { return title_id.c_str(); }

// Resolves a guest path. Returns an lv2 error for unknown mounts and for paths that climb out of their mount.
static u32 resolve_path(u32 gp, fs::path& out, bool& writable);
static u32 resolve(u32 gp, fs::path& out, bool& writable) { // KZ_FS_LOG=1: every path the game asks for, and whether it is there
    const u32 e = resolve_path(gp, out, writable);
    if (static const bool log = getenv("KZ_FS_LOG") != nullptr; log) { std::error_code ec; kz_log("fs: %s -> %s", (const char*)P(gp), e ? "no such mount" : fs::exists(out, ec) ? "found" : "missing"); }
    return e;
}
// Killzone 3's update has its extra files in USRDIR/added_data_ps3.psarc.edat, which is encrypted and stays so. When the player has put
// a decrypted copy of it beside it (added_data_ps3.psarc, begins with PSAR), the game gets that one under the name it asks for.
fs::path fs_added_data() { // the archive when it can be read, else empty
    static const fs::path found = [] { if (update_root.empty()) return fs::path(); if (const wchar_t* e = _wgetenv(L"KZ_ADDED_DATA")) { kz_log("update: added data %s", *e == L'-' ? "not used (the launcher found no whole, decrypted copy)" : "from the file the launcher found"); return *e == L'-' ? fs::path() : fs::path(e); } // the launcher looked through it
        for (const char* n : { "added_data_ps3.psarc.edat", "added_data_ps3.psarc" }) { const fs::path p = update_root / "USRDIR" / n; char m[4] = {}; std::ifstream s(p, std::ios::binary); if (s && s.read(m, 4) && !memcmp(m, "PSAR", 4)) { kz_log("update: added data from %s", n); return p; } }
        return fs::path(); }();
    return found;
}
// The map packs (DLC), optional: 1.14 asks for USRDIR/dlc_N_data_ps3.psarc.edat beside its own archives, and offers in BOTZONE the maps it then finds. The player's decrypted copies may lie anywhere: the launcher
// finds them and names them in KZ_DLC_1 to KZ_DLC_3 ("-": none). Without the launcher those variables, or files in the update's own USRDIR. The game never sees an encrypted or damaged one.
fs::path fs_dlc(int n) {
    static const std::vector<fs::path> found = [] { std::vector<fs::path> r(10); if (update_root.empty() || KZ_GAME != 3) return r;
        for (int k = 1; k <= 3; k++) { const std::wstring no = std::to_wstring(k); std::vector<fs::path> c; if (const wchar_t* e = _wgetenv((L"KZ_DLC_" + no).c_str())) { if (*e != L'-') c.push_back(fs::absolute(e)); } else for (const wchar_t* tail : { L"_data_ps3.psarc", L"_data_ps3.psarc.edat" }) c.push_back(update_root / "USRDIR" / (L"dlc_" + no + tail));
            for (const fs::path& f : c) { std::error_code ec; if (!fs::is_regular_file(f, ec)) continue; int is = 0; const PackState s = dlc_check(f, is); if (s == PackState::whole && is == k) { r[k] = f; kz_log("map pack %d: %s", k, (const char*)f.u8string().c_str()); break; } kz_log("map pack %d: %s is %s: not used", k, (const char*)f.u8string().c_str(), s == PackState::encrypted ? "still encrypted" : is ? "another one of the packs" : "damaged or not Killzone 3's"); } }
        return r; }();
    return n >= 1 && n <= 9 ? found[n] : fs::path();
}
static int dlc_name(const std::string& f) { return (f.size() == 20 || f.size() == 25) && !f.compare(0, 4, "dlc_") && f[4] >= '1' && f[4] <= '9' && !f.compare(5, 15, "_data_ps3.psarc") && (f.size() == 20 || !f.compare(20, 5, ".edat")) ? f[4] - '0' : 0; }
static u32 resolve_path(u32 gp, fs::path& out, bool& writable) {
    std::string p = (const char*)P(gp);
    enum Root { DISC, UPDATE, USER };
    static const struct { const char* pre; Root root; const char* sub; } mounts[] = { // the first that matches; the update before the rest of dev_hdd0
        {"/dev_bdvd", DISC, ""}, {"/app_home", DISC, "PS3_GAME/USRDIR"}, {update_mount.c_str(), UPDATE, ""}, {"/dev_hdd0", USER, "dev_hdd0"}, {"/dev_hdd1", USER, "dev_hdd1"} };
    for (auto& m : mounts) {
        if (m.root == UPDATE && update_root.empty()) continue;
        size_t n = strlen(m.pre);
        if (p.compare(0, n, m.pre) || (p.size() > n && p[n] != '/')) continue;
        fs::path rel; int depth = 0; std::string part;
        for (size_t i = n; i <= p.size(); i++) {
            char c = i < p.size() ? p[i] : '/';
            if (c != '/') { if (c == ':' || c == '\\') return ENOENT_; part += c; continue; }
            if (part == "..") { if (--depth < 0) return ENOENT_; rel = rel.parent_path(); }
            else if (!part.empty() && part != ".") { rel /= part; depth++; }
            part.clear();
        }
        out = (m.root == DISC ? disc_root : m.root == UPDATE ? update_root : user_root) / m.sub / rel; writable = m.root == USER;
        // The update lies over the disc: 1.29 looks for all its archives (data_ps3, added_data_ps3, patch_data_ps3, LocalCachePS3) in the
        // one folder its content paths name. What the update does not have comes from the disc's PS3_GAME/USRDIR.
        if (m.root == UPDATE && rel.has_parent_path() && patch_folder(rel.parent_path().filename()) && port_menu_hides(rel.filename().string())) { out = update_root / "USRDIR" / "patch_data_ps3" / "(taken over by the port menu)"; return OK; } // port_menu.cpp applied it
        if (KZ_GAME == 3 && m.root == UPDATE && rel.filename() == "added_data_ps3.psarc.edat" && !fs_added_data().empty()) { out = fs_added_data(); return OK; }
        if (KZ_GAME == 3 && (m.root == UPDATE || m.root == DISC)) if (const int n = dlc_name(rel.filename().string())) { const fs::path d = fs_dlc(n); out = d.empty() ? update_root / "USRDIR" / "(no such map pack)" : d; return OK; }
        if (m.root == UPDATE) { std::error_code ec; auto it = rel.begin(); if (it != rel.end() && *it == "USRDIR" && !fs::exists(out, ec)) { fs::path d = disc_root / "PS3_GAME" / "USRDIR"; for (++it; it != rel.end(); ++it) d /= *it; out = d; } }
        return OK;
    }
    return ENOENT_;
}
static u32 last_error() {
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: return ENOENT_;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return 0x80010014; // EEXIST
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return 0x80010029; // EACCES
    case ERROR_DISK_FULL: return 0x80010023; // ENOSPC
    case ERROR_DIR_NOT_EMPTY: return 0x80010036; // ENOTEMPTY
    default: return 0x8001002B; // EIO
    }
}

struct File { HANDLE h = INVALID_HANDLE_VALUE; std::mutex m; bool append = false, cache = false, archive = false; const ArchiveOverlay* over = nullptr; ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
struct Dir { std::vector<std::pair<std::string, bool>> e; size_t at = 0; };
static std::mutex tab; static u32 next_fd = 3;
static std::map<u32, std::shared_ptr<File>> files; static std::map<u32, std::shared_ptr<Dir>> dirs;
template <class M> static typename M::mapped_type get(M& m, u32 fd) { std::lock_guard g(tab); auto i = m.find(fd); return i == m.end() ? nullptr : i->second; }
static constexpr u32 EBADF_ = 0x8001002A, EROFS_ = 0x80010026;

static void put_stat(u32 sb, const WIN32_FILE_ATTRIBUTE_DATA& a, bool writable) {
    auto t = [](FILETIME f) { return (u64)(((s64)((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000ll) / 10000000); };
    bool d = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    st32(P(sb), (d ? 0040000 : 0100000) | (writable ? 0777 : 0555)); st32(P(sb + 4), 0); st32(P(sb + 8), 0);
    st64(P(sb + 12), t(a.ftLastAccessTime)); st64(P(sb + 20), t(a.ftLastWriteTime)); st64(P(sb + 28), t(a.ftCreationTime));
    st64(P(sb + 36), d ? 4096 : (u64)a.nFileSizeHigh << 32 | a.nFileSizeLow); st64(P(sb + 44), 4096);
}

#include "port_text.h"
void movie_opened(const char* path); // movie_pause.cpp
HLE(cellFsOpen) { // (path, flags, fd*, arg, size)
    if (const char* n = (const char*)P(A32(0)); strstr(n, "/MOVIES/")) { movie_opened(n); if (KZ_GAME == 3) text_lang_seen(n); } // Killzone 3: a film's subtitles name the language of the texts (port_text.cpp)
    fs::path h; bool w; u32 e = resolve(A32(0), h, w), f = A32(1), acc = f & 3;
    if (!e && !w && (acc || f & 01100)) e = EROFS_;
    if (!e && fs::is_directory(h)) e = 0x80010012; // EISDIR
    if (!e) {
        DWORD how = f & 0100 ? (f & 0200 ? CREATE_NEW : f & 01000 ? CREATE_ALWAYS : OPEN_ALWAYS) : f & 01000 ? TRUNCATE_EXISTING : OPEN_EXISTING;
        auto x = std::make_shared<File>(); x->append = f & 02000; x->cache = strncmp((const char*)P(A32(0)), "/dev_hdd1/", 10) == 0; x->archive = strstr((const char*)P(A32(0)), ".psarc") != nullptr;
        x->h = CreateFileW(h.c_str(), acc == 0 ? GENERIC_READ : acc == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, how, 0, nullptr);
        if (x->h == INVALID_HANDLE_VALUE) e = last_error();
        else { if (!w) x->over = port_menu_overlay(h); std::lock_guard g(tab); st32(P(A(2)), next_fd); files[next_fd++] = x; }
    }
    kz_log("open %s -> %08X", (const char*)P(A(0)), e); RET(e);
}
HLE(cellFsClose) { std::lock_guard g(tab); RET(files.erase(A32(0)) ? OK : EBADF_); }
static void xfer(PPUContext& ctx, bool wr) { // (fd, buffer, bytes, done*)
    auto x = get(files, A32(0)); if (!x) RET(EBADF_);
    std::lock_guard g(x->m); u64 left = A(2), done = 0; u8* b = P(A(1)); u32 e = OK;
    if (wr && x->append) { LARGE_INTEGER z{}; SetFilePointerEx(x->h, z, nullptr, FILE_END); }
    if (x->over) { // an archive with additions
        LARGE_INTEGER z{}, at; SetFilePointerEx(x->h, z, &at, FILE_CURRENT); const ArchiveOverlay& o = *x->over; u64 pos = (u64)at.QuadPart, end = o.size + o.tail.size();
        if (o.touches(pos, left)) {
            u64 n = pos < end ? std::min(left, end - pos) : 0, real = pos < o.size ? std::min(n, o.size - pos) : 0; std::vector<u8> t((size_t)n); for (u64 k = 0; k < real && !e;) { DWORD r = 0; if (!ReadFile(x->h, t.data() + k, (DWORD)std::min<u64>(real - k, 64 << 20), &r, nullptr) || !r) e = last_error(); k += r; }
            if (!e) { o.apply(pos, t.data(), n); memcpy(b, t.data(), (size_t)n); at.QuadPart = (s64)(pos + n); SetFilePointerEx(x->h, at, nullptr, FILE_BEGIN); done = n; } left = 0;
        }
    }
    while (left) {
        DWORD n = 0, want = (DWORD)std::min<u64>(left, 64 << 20);
        LARGE_INTEGER z{}, at; SetFilePointerEx(x->h, z, &at, FILE_CURRENT);
        if (!(wr ? WriteFile(x->h, b + done, want, &n, nullptr) : ReadFile(x->h, b + done, want, &n, nullptr))) {
            if (GetLastError() != ERROR_NOACCESS) { e = last_error(); break; }
            // The renderer write-protects memory it has cached (gpu/watch.cpp). The kernel does not raise the fault that lifts it, a copy does.
            static thread_local std::vector<u8> t; t.resize(1 << 20); want = std::min<DWORD>(want, 1 << 20); SetFilePointerEx(x->h, at, nullptr, FILE_BEGIN); if (wr) memcpy(t.data(), b + done, want);
            if (!(wr ? WriteFile(x->h, t.data(), want, &n, nullptr) : ReadFile(x->h, t.data(), want, &n, nullptr))) { e = last_error(); break; }
            if (!wr) memcpy(b + done, t.data(), n);
        }
        done += n; left -= n; if (n < want) break;
    }
    if (A32(3)) st64(P(A(3)), done); RET(e);
}
// How long the game has not been loading (movie_pause.cpp): since the last time it read more than 256 KB from its archives within half a second. Music and speech take about 60 KB every 1.6 s.
static std::atomic<u64> archive_busy_ms{ 0 }, archive_from{ 0 }, archive_bytes{ 0 }; u64 fs_archive_quiet_ms() { return GetTickCount64() - archive_busy_ms; }
static void archive_read(u64 n) { const u64 t = GetTickCount64(); u64 from = archive_from; if (t - from > 500 && archive_from.compare_exchange_strong(from, t)) archive_bytes = 0; if ((archive_bytes += n) > 256 << 10) archive_busy_ms = t; }
static void logged(PPUContext& ctx, bool wr) { // KZ_FS_READS=1: every read and write of the game, with its place in the file, size and time
    static const bool log = getenv("KZ_FS_READS") != nullptr; if (!log) { xfer(ctx, wr); return; }
    LARGE_INTEGER z{}, at{}, a, b, fq; const u32 fd = A32(0); const u64 want = A(2); if (auto x = get(files, fd)) SetFilePointerEx(x->h, z, &at, FILE_CURRENT);
    QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&a); xfer(ctx, wr); QueryPerformanceCounter(&b);
    kz_log("%s fd %u at %llX, %llu bytes, %lld us, from %lld us", wr ? "write" : "read", fd, (unsigned long long)at.QuadPart, (unsigned long long)want, (b.QuadPart - a.QuadPart) * 1000000 / fq.QuadPart, a.QuadPart * 1000000 / fq.QuadPart);
}
HLE(cellFsRead) { if (auto x = get(files, A32(0)); x && x->archive) archive_read(A(2)); logged(ctx, false); }
HLE(cellFsWrite) { logged(ctx, true); }
HLE(cellFsLseek) { // (fd, offset, whence, position*)
    auto x = get(files, A32(0)); if (!x) RET(EBADF_); if (A32(2) > 2) RET(EINVAL_);
    std::lock_guard g(x->m); LARGE_INTEGER o, r; o.QuadPart = (s64)A(1); if (x->over && A32(2) == 2) o.QuadPart += (s64)x->over->tail.size();
    if (!SetFilePointerEx(x->h, o, &r, A32(2))) RET(EINVAL_); st64(P(A(3)), (u64)r.QuadPart); RET(OK);
}
HLE(cellFsStat) {
    fs::path h; bool w; u32 e = resolve(A32(0), h, w); WIN32_FILE_ATTRIBUTE_DATA a;
    if (!e && !GetFileAttributesExW(h.c_str(), GetFileExInfoStandard, &a)) e = last_error();
    if (!e && !w) if (auto* o = port_menu_overlay(h)) { u64 n = o->size + o->tail.size(); a.nFileSizeHigh = (DWORD)(n >> 32); a.nFileSizeLow = (DWORD)n; }
    if (!e) put_stat(A32(1), a, w); RET(e);
}
HLE(cellFsFstat) {
    auto x = get(files, A32(0)); if (!x) RET(EBADF_); BY_HANDLE_FILE_INFORMATION i; if (!GetFileInformationByHandle(x->h, &i)) RET(last_error());
    WIN32_FILE_ATTRIBUTE_DATA a{ i.dwFileAttributes, i.ftCreationTime, i.ftLastAccessTime, i.ftLastWriteTime, i.nFileSizeHigh, i.nFileSizeLow }; if (x->over) { u64 n = x->over->size + x->over->tail.size(); a.nFileSizeHigh = (DWORD)(n >> 32); a.nFileSizeLow = (DWORD)n; } put_stat(A32(1), a, true); RET(OK);
}
HLE(cellFsGetFreeSize) { // (directory, block size*, block count*): the free space of the PC's drive under it, at most what a PS3's could have (32-bit counts)
    fs::path h; bool w; u32 e = resolve(A32(0), h, w); if (e) RET(e); std::error_code ec; auto sp = fs::space(h, ec); if (ec) sp = fs::space(fs_user_root(), ec);
    const u64 blocks = std::min<u64>(ec ? 0 : sp.available / 4096, 0xFFFFFFFFull); if (A32(1)) st32(P(A(1)), 4096); if (A32(2)) st64(P(A(2)), blocks); RET(OK);
}
// Killzone 3's file library (FIOS) asks for this about 1,700 times while the game starts, after each piece it copies to its cache in /dev_hdd1. Each took Windows 1.5 to 3 ms on an NVMe drive and
// everything else waited: 4 of the 5 seconds of the start. A cache may be lost at any time and the game empties it at every start, so nothing in it has to be safe on the drive.
HLE(cellFsFsync) { auto x = get(files, A32(0)); if (!x) RET(EBADF_); static const bool all = getenv("KZ_CACHE_FSYNC") != nullptr; if (!x->cache || all) FlushFileBuffers(x->h); RET(OK); }
template <class Op> static void change(PPUContext& ctx, Op op) { fs::path h; bool w; u32 e = resolve(A32(0), h, w); if (!e && !w) e = EROFS_; if (!e && !op(h)) e = last_error(); RET(e); }
HLE(cellFsMkdir) { change(ctx, [](const fs::path& h) { return CreateDirectoryW(h.c_str(), nullptr); }); }
HLE(cellFsRmdir) { change(ctx, [](const fs::path& h) { return RemoveDirectoryW(h.c_str()); }); }
HLE(cellFsUnlink) { change(ctx, [](const fs::path& h) { return DeleteFileW(h.c_str()); }); }
HLE(cellFsChmod) { change(ctx, [](const fs::path& h) { return GetFileAttributesW(h.c_str()) != INVALID_FILE_ATTRIBUTES; }); } // PS3 mode bits have no host meaning
HLE(cellFsUtime) { // (path, {s64 access, s64 modification}*)
    fs::path h; bool w; u32 e = resolve(A32(0), h, w); if (!e && !w) e = EROFS_; if (e) RET(e); HANDLE f = CreateFileW(h.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr); if (f == INVALID_HANDLE_VALUE) RET(last_error());
    auto t = [&](u32 o) { u64 v = ld64(P(A(1) + o)) * 10000000 + 116444736000000000ull; return FILETIME{ (DWORD)v, (DWORD)(v >> 32) }; }; FILETIME a = t(0), m = t(8); e = SetFileTime(f, nullptr, &a, &m) ? OK : last_error(); CloseHandle(f); RET(e);
}
void fs_rename(PPUContext& ctx) {
    fs::path a, b; bool wa, wb; u32 e = resolve(A32(0), a, wa); if (!e) e = resolve(A32(1), b, wb);
    if (!e && !(wa && wb)) e = EROFS_; if (!e && !MoveFileExW(a.c_str(), b.c_str(), 0)) e = last_error(); RET(e);
}
HLE(cellFsOpendir) {
    fs::path h; bool w; u32 e = resolve(A32(0), h, w); std::error_code ec; fs::directory_iterator it;
    if (!e) { it = fs::directory_iterator(h, ec); if (ec) e = ENOENT_; }
    if (!e) {
        auto d = std::make_shared<Dir>(); d->e = { {".", true}, {"..", true} };
        for (auto& i : it) { const std::string n = i.path().filename().string(); if (patch_folder(h.filename()) && port_menu_hides(n)) continue; d->e.push_back({ n, i.is_directory() }); } // patches the port menu took over
        std::lock_guard g(tab); st32(P(A(1)), next_fd); dirs[next_fd++] = d;
    }
    RET(e);
}
HLE(cellFsReaddir) { // (fd, dirent*, bytes read*): {u8 type, u8 length, char name[256]}
    auto d = get(dirs, A32(0)); if (!d) RET(EBADF_); if (d->at >= d->e.size()) { st64(P(A(2)), 0); RET(OK); }
    auto& [n, isdir] = d->e[d->at++]; size_t l = std::min<size_t>(n.size(), 255); u8* o = P(A(1));
    memset(o, 0, 258); o[0] = isdir ? 1 : 2; o[1] = (u8)l; memcpy(o + 2, n.data(), l); st64(P(A(2)), 258); RET(OK);
}
HLE(cellFsClosedir) { std::lock_guard g(tab); RET(dirs.erase(A32(0)) ? OK : EBADF_); }

// ---- cellGame parameters, read from the disc's own PARAM.SFO (little-endian index, key table, data table)
bool sfo_parse(const std::vector<u8>& d, const char* key, std::vector<u8>& out) {
    auto u = [&](size_t o) -> u32 { u32 v = 0; if (o + 4 <= d.size()) memcpy(&v, &d[o], 4); return v; };
    if (d.size() < 20 || u(0) != 0x46535000) return false;
    u32 keys = u(8), data = u(12), n = u(16);
    for (u32 i = 0; i < n && 20 + (i + 1) * 16ull <= d.size(); i++) {
        size_t e = 20 + i * 16, k = keys + (u(e) & 0xFFFF), v = (size_t)data + u(e + 12), len = u(e + 4);
        if (k >= d.size() || v + len > d.size() || strnlen((char*)&d[k], d.size() - k) == d.size() - k) continue;
        if (!strcmp((char*)&d[k], key)) { out.assign(d.begin() + v, d.begin() + v + len); return true; }
    }
    return false;
}
// The update's PARAM.SFO first (APP_VER 01.29), as the console reads a patched game's; then the disc's
static bool sfo_find(const char* key, std::vector<u8>& out) { std::vector<u8> d; return (!update_root.empty() && read_file(update_root / "PARAM.SFO", d) && sfo_parse(d, key, out)) || (read_file(disc_root / "PS3_GAME/PARAM.SFO", d) && sfo_parse(d, key, out)); }
static std::string sfo_string(const fs::path& sfo, const char* key) { std::vector<u8> d, v; if (!read_file(sfo, d) || !sfo_parse(d, key, v)) return {}; return std::string((const char*)v.data(), strnlen((const char*)v.data(), v.size())); }
HLE(cellGameGetParamString) { // (id, buffer, size)
    const char* k; u32 id = A32(0);
    switch (id) { case 0: k = "TITLE"; break; case 100: k = "TITLE_ID"; break; case 101: k = "VERSION"; break; case 105: k = "PS3_SYSTEM_VER"; break; case 106: k = "APP_VER"; break;
    default: if (id >= 1 && id <= 20) { k = "TITLE"; break; } RET(0x8002CB07); }
    std::vector<u8> v; if (!sfo_find(k, v)) RET(0x8002CB04); v.push_back(0);
    if (!A32(1) || !A32(2)) RET(0x8002CB07);
    snprintf((char*)P(A(1)), A32(2), "%s", (char*)v.data()); kz_log("game param %s = %s", k, (char*)P(A(1))); RET(OK);
}
HLE(cellGameGetParamInt) { // (id, value*)
    const char* k = A32(0) == 102 ? "PARENTAL_LEVEL" : A32(0) == 103 ? "RESOLUTION" : A32(0) == 104 ? "SOUND_FORMAT" : nullptr; if (!k) RET(0x8002CB07);
    std::vector<u8> v; u32 x; if (!sfo_find(k, v) || v.size() < 4) RET(0x8002CB04); memcpy(&x, v.data(), 4); st32(P(A(1)), x); RET(OK);
}

// The engine keeps parts of its archives here, the menu pages among them. What was read from an archive with other additions (port_menu.cpp) must not come
// back, so the folder is emptied when they have changed. It is a cache on the console as well: the system may clear it at any time. Saves are elsewhere.
bool fs_cache_dir(const char* n) {
    const fs::path dir = user_root / "dev_hdd1" / n, mark = user_root / "dev_hdd1" / (std::string(n) + ".version"); const ArchiveOverlay* o = port_menu_overlay(disc_root / "PS3_GAME" / "USRDIR" / "data_ps3.psarc");
    u64 h = 14695981039346656037ull; if (o) for (auto* v : { &o->head, &o->tail }) for (u8 b : *v) h = (h ^ b) * 1099511628211ull;
    const std::string want = o ? std::to_string(h) : "original"; std::vector<u8> have; read_file(mark, have); std::error_code ec;
    // Killzone 3 keeps its archive cache in fios/ and other things beside it (savegame/savedata.dat): only fios/ goes.
    const fs::path gone = KZ_GAME == 3 ? dir / "fios" : dir;
    if (fs::exists(gone, ec) && std::string(have.begin(), have.end()) != want) { u64 k = fs::remove_all(gone, ec); if (ec) kz_log("cache %s cannot be cleared: %s", gone.string().c_str(), ec.message().c_str()); else kz_log("cache %s belongs to another version of the menu and was cleared (%llu entries)", gone.string().c_str(), k); }
    bool fresh = fs::create_directories(dir); if (!ec) write_file_synced(mark, want.data(), want.size()); return fresh;
}

fs::path fs_user_root() { return user_root; }
fs::path fs_disc_root() { return disc_root; }
bool fs_guest_file(u32 guest_path, fs::path& host) { bool w; return resolve(guest_path, host, w) == OK; }
fs::path fs_update_root() { return update_root; }
bool read_file(const fs::path& p, std::vector<u8>& out) {
    FILE* f = _wfopen(p.c_str(), L"rb"); if (!f) return false;
    _fseeki64(f, 0, SEEK_END); s64 n = _ftelli64(f); rewind(f); out.resize((size_t)n); bool ok = fread(out.data(), 1, out.size(), f) == out.size(); fclose(f); return ok;
}
bool write_file_synced(const fs::path& p, const void* d, size_t n) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; bool ok = WriteFile(h, d, (DWORD)n, &w, nullptr) && w == n && FlushFileBuffers(h); CloseHandle(h); return ok;
}
bool replace_file(const fs::path& p, const void* d, size_t n) {
    fs::path t = p; t += L".tmp"; return write_file_synced(t, d, n) && MoveFileExW(t.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
