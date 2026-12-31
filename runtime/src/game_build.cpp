// See game_build.h. The compile and link commands are those of CMakeLists.txt for kz_ppu, kz_spu and k3xpc_game (Release): the
// module built here is the one built for development, so it runs the same and as fast.
#include "game_build.h"
#include "runtime.h"
#include "kz/game_link.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#ifdef _WIN32
#include <bcrypt.h>
#else
#include "hashes.h"
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#ifdef _WIN32
#pragma comment(lib, "bcrypt.lib")
#endif

namespace fs = std::filesystem;

namespace {
#ifndef _WIN32
constexpr char CLANG[] = "toolchain/llvm/bin/clang", LINKER[] = "toolchain/llvm/bin/ld.lld", RECOMPILER[] = "tools/ppurecomp", MODULE[] = KZ_GAME_MODULE_FILE, MODULE_DEF[] = "sdk/game/exports.cpp", PROFILE[] = "sdk/game_linux_k3.profdata"; // counted on a Steam Deck
#else
constexpr char CLANG[] = "toolchain/llvm/bin/clang-cl.exe", LINKER[] = "toolchain/llvm/bin/lld-link.exe", RECOMPILER[] = "tools/ppurecomp.exe", MODULE[] = KZ_GAME_MODULE_FILE, MODULE_DEF[] = "sdk/game/k3xpc_game.def", PROFILE[] = "sdk/game_k3.profdata";
// SHA-256 with the system's provider
struct Sha256 {
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
    Sha256() { BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0); BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0); }
    ~Sha256() { if (h) BCryptDestroyHash(h); if (alg) BCryptCloseAlgorithmProvider(alg, 0); }
    void add(const void* p, size_t n) { BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0); }
    std::string hex() { unsigned char d[32]; BCryptFinishHash(h, d, 32, 0); std::string s; char b[3]; for (unsigned char c : d) { snprintf(b, 3, "%02x", c); s += b; } return s; }
};
#endif
bool read_all(const fs::path& p, std::vector<uint8_t>& d) { std::ifstream f(p, std::ios::binary); if (!f) return false; d.assign(std::istreambuf_iterator<char>(f), {}); return true; }
uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | p[i]; return v; }

// What was built from what: the EBOOT's segments, this K3XPC's game link and the bytes of everything the build uses
std::string stamp_of(const fs::path& root, const std::string& segments) {
    Sha256 s; s.add(segments.data(), segments.size()); s.add(&kGameLinkVersion, sizeof kGameLinkVersion);
    std::vector<fs::path> files;
    for (const char* d : { "sdk", "tools" }) for (auto& e : fs::recursive_directory_iterator(root / d, fs::directory_options::skip_permission_denied)) if (e.is_regular_file()) files.push_back(e.path());
    for (const char* t : { CLANG, LINKER }) files.push_back(root / t);
    std::sort(files.begin(), files.end());
    for (auto& f : files) { std::vector<uint8_t> d; if (!read_all(f, d)) continue; auto n = fs::relative(f, root).generic_string(); s.add(n.data(), n.size()); s.add(d.data(), d.size()); }
    return s.hex();
}

// Runs a program, its output into a file; the exit code, or -1 when it cannot start
#ifndef _WIN32
std::string narrow(const std::wstring& w) { const auto u = fs::path(w).u8string(); return { u.begin(), u.end() }; }
int run(const std::wstring& cmd, const fs::path& log, const fs::path& dir = {}, const std::function<bool()>& stop = {}) { // the same command lines as on Windows: words apart by spaces, "quoted" where they hold some
    std::vector<std::string> w; bool in = false, quoted = false; std::string t; for (const char c : narrow(cmd)) { if (c == '"') { quoted = !quoted; in = true; } else if (c == ' ' && !quoted) { if (in) w.push_back(std::move(t)); t.clear(); in = false; } else { t += c; in = true; } } if (in) w.push_back(std::move(t));
    std::vector<char*> a; for (auto& x : w) a.push_back(x.data()); a.push_back(nullptr); int gone[2]; if (pipe2(gone, O_CLOEXEC)) return -1; const std::string to = log.string(), at = dir.string();
    const pid_t p = fork(); if (p < 0) { close(gone[0]); close(gone[1]); return -1; }
    if (!p) { setpgid(0, 0); prctl(PR_SET_PDEATHSIG, SIGKILL); /* the thread that starts it waits for it, so this is the end of K3XPC */ const int o = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644), n = open("/dev/null", O_RDONLY); dup2(n, 0); dup2(o, 1); dup2(o, 2); if (nice(10)) {} if (at.empty() || !chdir(at.c_str())) execv(a[0], a.data()); const char bad = 1; if (write(gone[1], &bad, 1)) {} _exit(127); }
    close(gone[1]); char bad = 0; const bool failed = read(gone[0], &bad, 1) == 1; close(gone[0]); int st = 0; bool asked = false;
    for (;;) { const pid_t r = waitpid(p, &st, stop ? WNOHANG : 0); if (r == p) break; if (r < 0 && errno != EINTR) return -1; if (r) continue; if (stop() && !asked) { asked = true; kill(-p, SIGKILL); kill(p, SIGKILL); } usleep(20000); }
    return failed ? -1 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
#else
int run(const std::wstring& cmd, const fs::path& log, const fs::path& dir = {}, const std::function<bool()>& stop = {}) {
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{ sizeof si }; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = out; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{}; std::wstring c = cmd;
    const BOOL ok = CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | (stop ? CREATE_SUSPENDED : 0), nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi);
    CloseHandle(out); if (!ok) return -1;
    HANDLE all = nullptr; if (stop) { if ((all = CreateJobObjectW(nullptr, nullptr))) AssignProcessToJobObject(all, pi.hProcess); ResumeThread(pi.hThread); } // so that CANCEL also ends the programs this one starts
    while (WaitForSingleObject(pi.hProcess, stop ? 200 : INFINITE) == WAIT_TIMEOUT) if (stop()) { if (all) TerminateJobObject(all, 1); TerminateProcess(pi.hProcess, 1); } if (all) CloseHandle(all); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return (int)code; // stop: CANCEL
}
#endif
// The same, reading the last "prepared N of M" of its output meanwhile
int run_counting(const std::wstring& cmd, const fs::path& log, GameBuild& b) {
    std::atomic<int> code{ INT_MIN }; std::thread t([&] { code = run(cmd, log, {}, [&] { return b.cancel.load(); }); });
    while (code == INT_MIN) {
        Sleep(200); std::ifstream f(log); std::string l, last; while (std::getline(f, l)) if (!l.compare(0, 9, "prepared ")) last = l;
        unsigned d, n; if (sscanf(last.c_str(), "prepared %u of %u", &d, &n) == 2) { b.done = d; b.total = n; b.stage = BuildStage::pipelines; }
    }
    t.join(); return code;
}
std::wstring q(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }
std::string tail(const fs::path& log) { std::ifstream f(log); std::string s((std::istreambuf_iterator<char>(f)), {}); if (s.size() > 1500) s = "..." + s.substr(s.size() - 1500); return s; }

uint64_t free_memory_mb() { if (const char* e = getenv("KZ_FREE_MB")) return strtoull(e, nullptr, 10); MEMORYSTATUSEX m{ sizeof m }; // KZ_FREE_MB: tests, a PC with less
    GlobalMemoryStatusEx(&m); return std::min(m.ullAvailPhys, m.ullAvailPageFile) >> 20; }
unsigned jobs_for_this_pc() {
    const unsigned cpus = std::max(1u, std::thread::hardware_concurrency());
    const uint64_t free_mb = free_memory_mb(); const unsigned by_memory = (unsigned)std::max<uint64_t>(1, (free_mb > 1024 ? free_mb - 1024 : 0) / 256); // measured: 239 MB for the one that needs most, half of them less than 61 (docs/LAUNCHER.md); 1 GB stays free
    return std::max(1u, std::min(cpus, by_memory));
}
}

unsigned game_build_threads() { return std::max(1u, std::thread::hardware_concurrency()); }
unsigned game_build_auto_jobs() { return jobs_for_this_pc(); }
fs::path game_install_root() {
    if (const wchar_t* e = _wgetenv(L"KZ_SDK_ROOT")) return e;
#ifndef _WIN32 // the program is in an AppImage, which nothing can be written to: what is the player's has a folder of its own
    const char* h = getenv("HOME"); return fs::path(h && *h ? h : "/tmp") / "K3XPC";
#else
    wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return fs::path(b).parent_path();
#endif
}
fs::path game_tools_root() { // sdk, tools, toolchain
#ifndef _WIN32
    if (const char* e = getenv("KZ_TOOLS_ROOT")) return e; std::error_code ec; return fs::read_symlink("/proc/self/exe", ec).parent_path();
#else
    return game_install_root();
#endif
}

EbootState eboot_check(const fs::path& eboot, std::string* segments) {
    std::vector<uint8_t> d; if (!read_all(eboot, d)) return EbootState::missing;
    if (d.size() >= 4 && !memcmp(d.data(), "SCE\0", 4)) return EbootState::encrypted;   // a SELF: still as on the disc
    if (d.size() < 64 || be(d.data(), 4) != 0x7F454C46 || d[4] != 2) return EbootState::not_elf;
    Sha256 s; s.add(&d[24], 8);                                                         // entry, then every loaded segment
    const uint64_t ph = be(&d[32], 8); const unsigned n = (unsigned)be(&d[56], 2);
    for (unsigned i = 0; i < n; i++) {
        if (ph + (i + 1) * 56ull > d.size()) return EbootState::not_elf;
        const uint8_t* p = &d[ph + i * 56]; const uint64_t off = be(p + 8, 8), fsz = be(p + 32, 8);
        if (be(p, 4) != 1) continue; if (off + fsz > d.size()) return EbootState::not_elf;
        uint8_t h[24]; memcpy(h, p + 16, 8); memcpy(h + 8, p + 32, 8); memcpy(h + 16, p + 40, 8); s.add(h, 24); s.add(&d[off], fsz);
    }
    const std::string got = s.hex(); if (segments) *segments = got;
    return got == kGameRequired.segments_sha256 ? EbootState::ok : EbootState::other_copy;
}

// gpu/translator.txt: the translator the driver's cache was filled with (kShaderTranslator)
static bool translator_current(const fs::path& gpu) { std::ifstream f(gpu / "translator.txt"); int v = 0; return f >> v && v == kShaderTranslator; }
std::string packs_id(const fs::path* files) { std::string s; std::error_code ec; for (int n = 1; n <= 9; n++) if (!files[n].empty()) if (const auto z = fs::file_size(files[n], ec); !ec) s += (s.empty() ? "" : " ") + std::to_string(n) + ":" + std::to_string(z); return s; }
bool packs_prepared(const fs::path& gpu, const std::string& id) {
    if (id.empty()) return true; std::vector<std::string> have; { std::ifstream f(gpu / "packs.txt"); for (std::string s; f >> s;) have.push_back(s); }
    std::istringstream want(id); for (std::string s; want >> s;) if (std::find(have.begin(), have.end(), s) == have.end()) return false; return true;
}
bool game_shaders_ready(const fs::path& out, const fs::path& gpu, const std::string& packs) {
    std::error_code ec; const auto size = fs::file_size(out / "shaders/pipelines_known.bin", ec); if (ec || size < 1000000) return false; // about 16 MB
    return fs::exists(gpu / "driver_cache.bin", ec) && translator_current(gpu) && packs_prepared(gpu, packs);
}
void game_shaders_clear(const fs::path& out, const fs::path& gpu) {
    std::error_code ec; for (const fs::path& p : { out / "shaders/pipelines_known.bin", gpu / "pipelines.bin", gpu / "driver_cache.bin", gpu / "ahead_ready.bin", gpu / "programs_ahead.bin", gpu / "translator.txt", gpu / "refused.txt", gpu / "packs.txt", gpu / "programs_ahead_dlc1.bin", gpu / "programs_ahead_dlc2.bin", gpu / "programs_ahead_dlc3.bin" }) fs::remove(p, ec);
    kz_log("game build: shader cache cleared");
}
bool game_build_current(const fs::path& root, const fs::path& eboot, const fs::path& out) {
    std::string seg; if (eboot_check(eboot, &seg) != EbootState::ok || !fs::exists(out / MODULE)) return false;
    std::ifstream f(out / "k3xpc_game.stamp"); std::string s; f >> s; return s == stamp_of(game_tools_root(), seg);
}

static PackState pack_check(const fs::path& file, uint64_t whole_size = 0) { // whole_size: of all pieces, when the file is the first one of a split archive
    std::error_code ec; uint64_t size = fs::file_size(file, ec); if (!ec && whole_size) size = whole_size; if (ec || size < 32) return PackState::damaged; std::ifstream f(file, std::ios::binary); std::vector<uint8_t> h(32); if (!f.read((char*)h.data(), 32)) return PackState::damaged;
    if (!memcmp(h.data(), "NPD", 4) || !memcmp(h.data(), "SCE", 4)) return PackState::encrypted; if (memcmp(h.data(), "PSAR", 4)) return PackState::damaged;
    auto be = [&](size_t at, int n) { uint64_t v = 0; while (n--) v = v << 8 | h[at++]; return v; }; const uint64_t toc = be(12, 4), each = be(16, 4), count = be(20, 4), block = be(24, 4);
    if (each != 30 || !count || !block || toc > size || toc > (64u << 20) || 32 + count * each > toc) return PackState::damaged;
    h.resize((size_t)toc); if (!f.read((char*)h.data() + 32, (std::streamsize)toc - 32)) return PackState::damaged;
    const int w = block <= 0x10000 ? 2 : block <= 0x1000000 ? 3 : 4; const size_t sizes = 32 + (size_t)(count * each), blocks = (h.size() - sizes) / w; // after the entries: the packed size of every block, 0 for a full one
    for (uint64_t i = 0; i < count; i++) { const size_t e = 32 + (size_t)(i * each); uint64_t b = be(e + 16, 4), left = be(e + 20, 5), at = be(e + 25, 5);
        for (; left; b++) { if (b >= blocks) return PackState::damaged; const uint64_t n = be(sizes + (size_t)b * w, w), want = std::min(left, block); at += n ? n : block; if (at > size) return PackState::damaged; left -= want; } }
    return PackState::whole;
}
// Which archive it is, by its table: the MD5 of every file's name in capitals, as the engine looks them up
enum class Archive { game, update, pack1, pack2, pack3, other };
static Archive archive_kind(std::ifstream& f) {
    unsigned char h[32]; f.clear(); f.seekg(0); if (!f.read((char*)h, 32)) return Archive::other; auto be = [](const unsigned char* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; };
    const uint32_t toc = be(h + 12), each = be(h + 16), count = be(h + 20); if (each != 30 || toc > (64u << 20) || 32 + (uint64_t)count * each > toc) return Archive::other;
    std::vector<unsigned char> t((size_t)count * each); if (!f.read((char*)t.data(), (std::streamsize)t.size())) return Archive::other;
    static const struct { unsigned char name[17]; Archive is; } known[] = {
        { "\xd0\xaa\xf7\xea\x0f\x35\xfb\xeb\x19\x30\x64\xe6\x92\x71\x32\x2b", Archive::game },     // LocalCachePS3/lumps/assets_description.system_system.core
        { "\xb7\x8f\x70\x65\xf0\x72\xa3\xe3\xd9\x65\x5c\x85\x40\x55\xd5\xd7", Archive::update },   // Levels/Multi_Player/MP_09/Scripts/MainFlow.lua
        { "\x5f\xc1\x4e\x6c\x9d\x0d\xc6\xb9\x87\xc2\x54\x30\xc4\x79\x17\x03", Archive::update }, // the same of MP_10
        { "\x7c\x8c\x9f\xdc\xc7\xa0\x5a\x54\xfc\x16\xbf\xfc\x94\xde\x2d\x5f", Archive::pack1 },    // LocalCachePS3/lumps/levels.multi_player.mp_11.leveldescription_warzone.core
        { "\xc4\x51\xf9\x6a\x06\x1f\x8d\x2e\xaf\x92\x8a\xbf\xb2\xa8\x66\x50", Archive::pack2 },    // the same of mp_09, _skirmish
        { "\x51\x99\x88\x0c\x3b\xf2\xf5\xa6\x8d\x83\xb9\x36\x44\x26\x4b\xdb", Archive::pack3 } };  // and of mp_13
    Archive is = Archive::other; for (uint32_t i = 0; i < count; i++) for (auto& k : known) if (!memcmp(&t[(size_t)i * each], k.name, 16)) { if (k.is == Archive::game) return k.is; is = k.is; } return is;
}
PackState added_check(const fs::path& file) { const PackState s = pack_check(file); if (s != PackState::whole) return s; std::ifstream f(file, std::ios::binary); return archive_kind(f) == Archive::update ? s : PackState::damaged; }
PackState dlc_check(const fs::path& file, int& number) { number = 0; const PackState s = pack_check(file); if (s != PackState::whole) return s; std::ifstream f(file, std::ios::binary); const Archive a = archive_kind(f); if (a >= Archive::pack1 && a <= Archive::pack3) number = 1 + (int)a - (int)Archive::pack1; return number ? s : PackState::damaged; }
// What is wrong with the game's data_ps3.psarc, in words for the player; empty when it is the game's
std::string archive_problem(const fs::path& a) {
    const auto u8 = a.u8string(); const std::string path(u8.begin(), u8.end()); // the launcher shows it as UTF-8
    std::error_code ec; const auto size = fs::file_size(a, ec); char gb[32]; snprintf(gb, sizeof gb, size >= 1u << 30 ? "%.1f GB" : "%.0f MB", size >= 1u << 30 ? size / 1073741824. : std::max(1., size / 1048576.)); // as Explorer counts
    if (ec) return "The game's data_ps3.psarc is missing. Copy it from PS3_GAME\\USRDIR on your Killzone 3 disc (about 9 GB) to " + path;
    if (size == 0) return "data_ps3.psarc is empty (0 bytes): " + path + "\nCopy it again from your game.";
    std::ifstream f(a, std::ios::binary); unsigned char h[4096]{}; f.read((char*)h, sizeof h); const size_t n = (size_t)f.gcount();
    if (n >= 4 && !memcmp(h, "PSAR", 4)) {
        const Archive is = archive_kind(f); if (is != Archive::game) return std::string("The game's data_ps3.psarc is the wrong file: ") + (is == Archive::update ? "the update's added_data_ps3.psarc under another name" : is != Archive::other ? "a map pack (DLC) under another name" : "another archive") + " (" + gb + "; the real one is about 9 GB). Replace it with the data_ps3.psarc from PS3_GAME\\USRDIR on your Killzone 3 disc.";
        if (pack_check(a) == PackState::whole) return {}; return std::string("data_ps3.psarc is cut off: ") + gb + " are there, about 9 GB are needed: " + path + "\nCopy it again from your game."; // a copy that stopped half way starts like a good one
    }
    char first[64]; snprintf(first, sizeof first, "%02X %02X %02X %02X", h[0], h[1], h[2], h[3]);
    const std::string where = path + " (" + std::to_string(size) + " bytes, it starts with " + first + ")";
    if (n >= 4 && (!memcmp(h, "NPD", 4) || !memcmp(h, "SCE", 4))) return "data_ps3.psarc is still encrypted: " + where + "\nK3XPC never decrypts game files. Decrypt it with your own tools first, as with the EBOOT.";
    if (std::all_of(h, h + n, [](unsigned char c) { return c == 0; })) return "data_ps3.psarc starts with zeros, so the copy is incomplete or damaged: " + where + "\nCopy it again from your game.";
    return "data_ps3.psarc is not a PSARC archive, so it is damaged or not this game's: " + where + "\nCopy it again from your game.";
}

SplitArchive split_find(const fs::path& usrdir) {
    static const std::string name = "data_ps3.psarc."; struct Part { uint32_t n; size_t digits; fs::path p; uint64_t size; }; std::vector<Part> all; SplitArchive r; std::error_code ec;
    for (fs::directory_iterator i(usrdir, ec), e; !ec && i != e; i.increment(ec)) {
        const fs::path file = i->path().filename(); std::string n; for (const auto c : file.native()) n += (unsigned)c < 128 ? (char)tolower((int)c) : '?'; std::error_code x; if (n.compare(0, name.size(), name) || !i->is_regular_file(x)) continue;
        const std::string t = n.substr(name.size()); if (t.empty() || t.size() > 6 || !std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; })) continue; const uint64_t size = i->file_size(x); all.push_back({ (uint32_t)std::stoul(t), t.size(), i->path(), x ? 0 : size });
    }
    if (all.empty()) return r; std::sort(all.begin(), all.end(), [](const Part& a, const Part& b) { return a.n < b.n; });
    auto called = [&](uint32_t n) { std::string t = std::to_string(n); while (t.size() < all[0].digits) t = "0" + t; return name + t; }; const std::string again = ". Copy the pieces again from your game.";
    for (auto& p : all) { r.part.push_back(p.p); r.size += p.size; }
    const uint32_t first = all[0].n >= 66600 ? 66600 : all[0].n > 1 ? 0 : all[0].n; // 66600 on: PS3 tools; 0 or 1 on: other splitters
    for (size_t k = 0; k < all.size(); k++) {
        if (all[k].n != first + k) { r.problem = "The game's data_ps3.psarc is split into pieces, and " + called(first + (uint32_t)k) + " is missing" + again; return r; }
        if (!all[k].size || (k + 1 < all.size() ? all[k].size != all[0].size : all[k].size > all[0].size)) { r.problem = "The game's data_ps3.psarc is split into pieces, and they do not fit together: " + called(all[k].n) + " has another size than the first one" + again; return r; }
    }
    std::ifstream f(all[0].p, std::ios::binary); char h[4]{}; f.read(h, 4);
    if (f && (!memcmp(h, "NPD", 3) || !memcmp(h, "SCE", 3))) r.problem = "The game's data_ps3.psarc is split into pieces and still encrypted. K3XPC never decrypts game files. Decrypt it with your own tools first, as with the EBOOT.";
    else if (!f || memcmp(h, "PSAR", 4) || archive_kind(f) != Archive::game) r.problem = "The pieces of data_ps3.psarc are damaged, or not Killzone 3's" + again;
    else if (pack_check(all[0].p, r.size) != PackState::whole) { char gb[32]; snprintf(gb, sizeof gb, "%.1f GB", r.size / 1073741824.); r.problem = "The game's data_ps3.psarc is split into pieces, and the last ones are missing: " + std::to_string(all.size()) + " pieces with " + gb + " are there, about 9 GB are needed" + again; }
    return r;
}
std::string split_join(const SplitArchive& s, std::atomic<uint64_t>& done, const std::atomic<bool>& cancel) {
    done = 0; if (s.part.empty() || !s.problem.empty()) return s.problem.empty() ? "there are no pieces" : s.problem;
    const fs::path to = s.part[0].parent_path() / "data_ps3.psarc", tmp = s.part[0].parent_path() / "data_ps3.psarc.joining"; std::error_code ec; if (fs::exists(to, ec)) return "there is a data_ps3.psarc already";
    fs::remove(tmp, ec); char b[200]; auto gb = [](uint64_t n) { return n / 1073741824.; };
    if (const auto room = fs::space(to.parent_path(), ec); !ec && room.available < s.size + (64u << 20)) { snprintf(b, sizeof b, "%.1f GB of free space are needed on this drive, and %.1f GB are there", gb(s.size) + .1, gb(room.available)); return b; }
    auto undo = [&](std::string why) { std::error_code x; fs::remove(tmp, x); return why; };
    { std::ofstream o(tmp, std::ios::binary | std::ios::trunc); if (!o) return undo("K3XPC may not write into this folder"); std::vector<char> buf(8u << 20);
        for (const fs::path& p : s.part) { std::ifstream f(p, std::ios::binary); uint64_t left = fs::file_size(p, ec); if (!f || ec) return o.close(), undo(p.filename().string() + " cannot be read");
            while (left) { if (cancel) return o.close(), undo("cancelled"); const size_t n = (size_t)std::min<uint64_t>(left, buf.size()); if (!f.read(buf.data(), (std::streamsize)n)) return o.close(), undo(p.filename().string() + " cannot be read to its end");
                if (!o.write(buf.data(), (std::streamsize)n)) { o.close(); return undo(done > (3900ull << 20) && done < (4100ull << 20) ? "this drive takes no file over 4 GB (FAT32). Move the game to another drive" : "writing the file failed"); } left -= n; done += n; } }
        o.close(); if (!o) return undo("writing the file failed"); }
    if (const uint64_t n = fs::file_size(tmp, ec); ec || n != s.size) return undo("the joined file has the wrong size");
    if (std::string why = archive_problem(tmp); !why.empty()) return undo("the joined file is not whole"); if (cancel) return undo("cancelled");
    fs::rename(tmp, to, ec); return ec ? undo("the joined file could not be given its name") : std::string();
}

bool game_build_run(GameBuild& b) {
    auto fail = [&](std::string why) { if (b.cancel) why = "cancelled"; { std::lock_guard g(b.lock); b.error = std::move(why); } b.stage = b.cancel ? BuildStage::cancelled : BuildStage::failed; kz_log("game build: %s", b.message().c_str()); return false; };
    const fs::path& R = b.root; const fs::path T = game_tools_root(), work = b.out / "build";
#ifdef _WIN32
    struct Quiet { UINT was = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); ~Quiet() { SetErrorMode(was); } } quiet; // a program started from here that crashes is handled here: no box of Windows' that waits for a click
#endif
    b.stage = BuildStage::check; b.done = 0; b.total = 0;
    std::string seg;
    switch (eboot_check(b.eboot, &seg)) {
    case EbootState::missing: return fail("EBOOT.elf cannot be read: " + b.eboot.string());
    case EbootState::encrypted: return fail("EBOOT is still encrypted (as on the disc). Decrypt it with your own tools to EBOOT.elf first.");
    case EbootState::not_elf: return fail("EBOOT.elf is not a PS3 executable");
    case EbootState::other_copy: return fail("this EBOOT is not the one K3XPC is made for (Killzone 3, BCUS98234, BCES01007 or BCAS25008, with update " + std::string(kGameRequired.app_ver) + " installed)");
    case EbootState::ok: break;
    }
#ifndef _WIN32
    const fs::path implib = T / "sdk/game/game_module.cpp";
#else
    wchar_t self_path[MAX_PATH]; GetModuleFileNameW(nullptr, self_path, MAX_PATH); const fs::path implib = T / "sdk/lib" / (fs::path(self_path).stem().wstring() + L".lib"); // the exe's own: the module imports from it by name
#endif
    for (const fs::path& p : { T / RECOMPILER, T / "tools/hooks.txt", T / CLANG, T / LINKER, implib, T / MODULE_DEF, T / PROFILE, T / "sdk/shaders/pipelines.k3x" })
        if (!fs::exists(p)) return fail("this K3XPC is incomplete: " + p.string() + " is missing");
    std::error_code ec; fs::remove_all(work, ec); fs::create_directories(work / "ppu"); fs::create_directories(work / "spu"); fs::create_directories(work / "obj");
    const fs::path ppu = work / "ppu", spu = work / "spu", obj = work / "obj";
    // The game's archive, checked before the long build: the shaders come from it at the end
    if (b.disc.empty() && b.eboot.parent_path().parent_path().filename() != "PS3_GAME") { // the update's EBOOT: its disc is KZ_DISC, or the folder next to the update that holds PS3_GAME, as the game finds it (fs.cpp)
        if (const wchar_t* e = _wgetenv(L"KZ_DISC")) b.disc = e;
        else for (auto& d : fs::directory_iterator(fs::absolute(b.eboot).parent_path().parent_path().parent_path(), ec)) if (fs::exists(d.path() / "PS3_GAME/USRDIR/data_ps3.psarc")) { b.disc = d.path(); break; }
    }
    const fs::path archive = b.disc.empty() ? b.eboot.parent_path() / "data_ps3.psarc" : b.disc / "PS3_GAME/USRDIR/data_ps3.psarc";
    if (std::string why = archive_problem(archive); !why.empty()) return fail(why);

    const unsigned workers = b.jobs ? b.jobs : game_build_threads(); // for what needs little memory per worker: all but the compilers
    const fs::path gpu = b.gpu.empty() ? R / "userdata/gpu" : b.gpu; fs::create_directories(gpu, ec);
    std::wstring packs; for (int n = 1; n <= 9; n++) if (!b.dlc[n].empty()) packs += L" --pack " + std::to_wstring(n) + L" " + q(b.dlc[n]); // the map packs the player has; without any, nothing of them is prepared
#ifndef _WIN32
    const fs::path self = fs::read_symlink("/proc/self/exe");
#else
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
#endif
    if (!b.shaders_only) { // the game code; a shaders-only run (after CLEAR SHADER CACHE) goes straight to the shaders
    // As much as possible at the same time: both recompilers; the compilers as soon as there is something for them; and the game's archive (9.7 GB, slow on a hard drive) is read for its shader programs
    // meanwhile. Few threads chosen by the player, or little free memory (the PPU recompiler needs 1.4 GB for its few seconds): the recompilers one after the other, then the compilers.
    std::atomic<bool> halt{ false }; const std::function<bool()> stop = [&] { return halt || b.cancel; };
    struct Threads { std::vector<std::thread> t; std::atomic<bool>& halt; std::condition_variable& wake; ~Threads() { halt = true; wake.notify_all(); for (auto& x : t) x.join(); } }; // whatever way this block is left
    std::mutex qm; std::condition_variable wake; std::string first_error; // under qm, with the queue below
    const bool side_by_side = workers >= game_build_threads() && workers > 2 && free_memory_mb() >= 3072;
    std::atomic<int> read{ 0 }; std::thread reader([&] { read = run(q(self) + L" --read-shaders " + q(gpu) + L" " + q(archive) + L" " + std::to_wstring(side_by_side ? std::clamp(workers / 4, 1u, 4u) : 0u) + packs, work / "read_shaders.log", {}, stop); });
    Threads reading{ {}, halt, wake }; reading.t.push_back(std::move(reader)); // if it fails, the shader step reads the archive itself, as it does when it runs alone

    b.stage = BuildStage::ppu;
    // Compile: the flags of CMakeLists.txt (Release), PPU and SPU each with their own
#ifndef _WIN32
    // Small code above all: a Steam Deck's processor has room for 32 KB of instructions beside it, and the jobs run through far more in every frame. What each of these brought: docs/STEAMDECK.md
    const std::wstring small = L" -fprofile-use=" + q(T / PROFILE) + L" -fsplit-machine-functions -mtune=znver2 -fno-unroll-loops -fno-vectorize -fno-slp-vectorize -mllvm -enable-ext-tsp-block-placement=1 -falign-loops=1 -DKZ_RARE_KEEPS_ALL -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin";
    const std::wstring common = small + L" -std=c++20 -O2 -DNDEBUG -DKZ_GAME=3 -march=x86-64-v3 -ffp-contract=off -fno-strict-aliasing -fno-math-errno -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti -fno-stack-protector -fno-crash-diagnostics -DKZ_GAME_DLL -D__MM_MALLOC_H -Wno-unused-label -Wno-unused-variable -nostdlibinc -I" + q(T / "sdk/game") + L" -I" + q(T / "sdk/include") + L" -include " + q(T / "sdk/game/prefix.h");
    const std::wstring ppu_flags = common, spu_flags = common + L" -frounding-math -fdenormal-fp-math=preserve-sign";
#else
    const std::wstring common = L" /nologo -TP -DKZ_GAME=3 /DWIN32 /D_WINDOWS /EHsc /O2 /Ob2 /DNDEBUG -std:c++20 -MT -march=x86-64-v3 -clang:-ffp-contract=off -fno-strict-aliasing -clang:-fno-crash-diagnostics"; // the last: a crash leaves no copy of the source in the temporary folder
    const std::wstring game = L" /X -D__MM_MALLOC_H /clang:-fno-math-errno -Zl \"/clang:-fprofile-use=" + (T / PROFILE).generic_wstring() + L"\" -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin -I" + q(T / "sdk/include");
    const std::wstring ppu_flags = common + L" -DKZ_GAME_DLL -O2 -GS- -EHs-c- -Wno-unused-label -Wno-unused-variable /clang:-fno-slp-vectorize" + game;
    const std::wstring spu_flags = common + L" -DKZ_GAME_DLL /O2 /arch:AVX2 /EHs-c- /GR- /GS- -Wno-unused-label /clang:-frounding-math /clang:-fdenormal-fp-math=preserve-sign /clang:-ffp-contract=off" + game;
#endif
    // Every file of the PPU part begins with the same 50,000 declarations, every one of the SPU part with the same instructions: read once here, they save each of them a quarter and a seventh of its time.
    // The code that comes out is the same, byte for byte (docs/LAUNCHER.md).
    const fs::path pch = work / "ppu_funcs.pch", spu_pch = work / "spu_ops.pch";
#ifndef _WIN32
    const std::wstring ppu_pch_flags = ppu_flags + L" -include-pch " + q(pch) + L" -I" + q(ppu), spu_pch_flags = spu_flags + L" -include-pch " + q(spu_pch);
    const std::wstring OBJ_TO = L" -o ";
#else
    const std::wstring ppu_pch_flags = ppu_flags + L" -Yuppu_funcs.h -Fp" + q(pch) + L" -I" + q(ppu), spu_pch_flags = spu_flags + L" -FIkz/spu_ops.h -Yukz/spu_ops.h -Fp" + q(spu_pch);
    const std::wstring OBJ_TO = L" /Fo";
#endif
    struct Unit { fs::path src; const std::wstring* flags; uintmax_t size; fs::path o; bool failed = false; };
    auto larger = [](const Unit& x, const Unit& y) { return x.size > y.size; };
    auto ppu_units = [&](std::vector<Unit>& u) { std::error_code e2; for (auto& e : fs::directory_iterator(ppu, e2)) if (e.path().extension() == ".cpp") u.push_back({ e.path(), &ppu_pch_flags, e.file_size(), obj / (L"ppu_" + e.path().stem().wstring() + L".obj") }); };
    auto spu_units = [&](std::vector<Unit>& u) { std::error_code e2; for (auto& e : fs::directory_iterator(spu, e2)) if (e.path().extension() == ".cpp") u.push_back({ e.path(), &spu_pch_flags, e.file_size(), obj / (L"spu_" + e.path().stem().wstring() + L".obj") }); };
    // What waits for a compiler: the PPU files, and the SPU files as soon as they are there; the one that takes longest first, so that none is left alone at the end (an SPU file takes 1.7 times as long as a PPU file of its size)
    std::vector<Unit> queue, again; bool more = true; size_t given = 0; auto cost = [&](const Unit& u) { return u.failed ? 0 : u.flags == &spu_pch_flags ? u.size * 17 / 10 : u.size; };
    auto give = [&](std::vector<Unit>&& u, bool last) { std::lock_guard g(qm); given += u.size(); if (last) more = false; b.total = (uint32_t)(more ? given * 7 / 4 : given); for (auto& x : u) queue.push_back(std::move(x)); std::sort(queue.begin(), queue.end(), [&](const Unit& x, const Unit& y) { return cost(x) < cost(y); }); wake.notify_all(); }; // how many SPU files there will be is only guessed until they are there
    auto broken = [&](std::string why) { { std::lock_guard g(qm); if (first_error.empty()) first_error = std::move(why); } halt = true; wake.notify_all(); };

    auto translate_spu = [&]() -> bool {
#ifndef _WIN32
        { std::ofstream(work / "spu_pch.h") << "#include \"kz/spu_ops.h\"\n#include \"spu_after.h\"\n"; }
        if (int r = run(q(T / CLANG) + spu_flags + L" -x c++-header " + q(work / "spu_pch.h") + L" -o " + q(spu_pch), work / "spu_pch.log", {}, stop); r) { broken("compiling spu_ops.h failed (" + std::to_string(r) + "):\n" + tail(work / "spu_pch.log")); return false; }
#else
        { std::ofstream(work / "spu_pch.cpp") << "#include \"kz/spu_ops.h\"\n"; }
        if (int r = run(q(T / CLANG) + spu_flags + L" -Yckz/spu_ops.h -Fp" + q(spu_pch) + L" -c " + q(work / "spu_pch.cpp") + L" /Fo" + q(work / "spu_pch.obj"), work / "spu_pch.log", {}, stop); r) { broken("compiling spu_ops.h failed (" + std::to_string(r) + "):\n" + tail(work / "spu_pch.log")); return false; }
#endif
        // 8 at most: more are not faster, and take the processor from the compilers
        if (int r = run(q(T / RECOMPILER) + L" --spu " + q(b.eboot) + L" " + q(spu) + L" --jobs " + std::to_wstring(std::min(workers, 8u)), work / "spurecomp.log", {}, stop); r) { broken("the SPU recompiler failed (" + std::to_string(r) + "):\n" + tail(work / "spurecomp.log")); return false; }
        std::vector<Unit> u; spu_units(u); if (u.size() < 50) { broken("the SPU recompiler wrote too little (" + std::to_string(u.size()) + " files)"); return false; }
        u.push_back({ T / "sdk/game/game_module.cpp", &ppu_flags, 0, obj / "game_module.obj" });
#ifndef _WIN32
        u.push_back({ T / "sdk/game/exports.cpp", &ppu_flags, 0, obj / "exports.obj" });
#else
        u.push_back({ T / "sdk/game/fltused.cpp", &ppu_flags, 0, obj / "fltused.obj" });
#endif
        give(std::move(u), true); return true;
    };
    Threads spu_side{ {}, halt, wake }; if (side_by_side) spu_side.t.emplace_back(translate_spu);
    auto why_not = [&] { std::lock_guard g(qm); return first_error; };
    if (int r = run(q(T / RECOMPILER) + L" " + q(b.eboot) + L" " + q(ppu) + L" " + q(T / "tools/hooks.txt") + L" --jobs " + std::to_wstring(workers), work / "ppurecomp.log", {}, stop); r) return fail("the PPU recompiler failed (" + std::to_string(r) + "):\n" + tail(work / "ppurecomp.log"));
    if (b.cancel) return fail("cancelled");
    if (!side_by_side) { b.stage = BuildStage::spu; if (!translate_spu()) return fail(why_not()); if (b.cancel) return fail("cancelled"); }
#ifndef _WIN32
    { std::ofstream(work / "ppu_pch.h") << "#include \"ppu_funcs.h\"\n"; }
    if (int r = run(q(T / CLANG) + ppu_flags + L" -I" + q(ppu) + L" -x c++-header " + q(work / "ppu_pch.h") + L" -o " + q(pch), work / "ppu_pch.log"); r)
#else
    { std::ofstream(work / "ppu_pch.cpp") << "#include \"ppu_funcs.h\"\n"; }
    if (int r = run(q(T / CLANG) + ppu_flags + L" -Ycppu_funcs.h -Fp" + q(pch) + L" -I" + q(ppu) + L" -c " + q(work / "ppu_pch.cpp") + L" /Fo" + q(work / "ppu_pch.obj"), work / "ppu_pch.log"); r)
#endif
        return fail("compiling ppu_funcs.h failed (" + std::to_string(r) + "):\n" + tail(work / "ppu_pch.log"));
    { std::vector<Unit> u; ppu_units(u); if (u.size() < 100) return fail("the PPU recompiler wrote too little (" + std::to_string(u.size()) + " files)");
      give(std::move(u), false); }

    b.stage = BuildStage::compile; const unsigned jobs = b.jobs ? b.jobs : jobs_for_this_pc(); kz_log("game build: %u compilers at once, %llu MB of memory free%s", jobs, (unsigned long long)free_memory_mb(), side_by_side ? "" : ", one step after the other");
    auto compile = [&](const Unit& u) { return run(q(T / CLANG) + *u.flags + L" -c " + q(u.src) + OBJ_TO + q(u.o), u.o.wstring() + L".log"); };
    auto failure = [&](const Unit& u, int r) { return "compiling " + u.src.filename().string() + " failed (" + std::to_string(r) + "):\n" + tail(u.o.wstring() + L".log"); };
    // A compiler that fails must not end the whole build when it was too little memory, or a file another program held for a moment. Then a quarter fewer run at once from there on, and the file waits for a
    // second try; one that fails twice is tried with nothing beside it at the end. What fails alone is the file's or the PC's fault, and ends the build.
    std::vector<std::thread> pool; unsigned alive = jobs, allowed = jobs, running = 0, round = 0, alone = 0; // under qm. round: how often fewer were allowed; one started before that says nothing about the new number
    for (unsigned j = 0; j < jobs; j++) pool.emplace_back([&] {
        for (std::unique_lock g(qm);;) {
            wake.wait(g, [&] { return stop() || (running < allowed && !queue.empty()) || (!more && queue.empty() && !running); }); if (stop() || queue.empty()) { alive--; return; }
            Unit u = std::move(queue.back()); queue.pop_back(); running++; const unsigned mine = round; g.unlock(); const int r = compile(u); g.lock(); running--; wake.notify_all();
            if (!r) { b.done++; continue; } if (stop()) continue;
            if (allowed == 1 && mine == round && (u.failed || ++alone > 3)) { if (first_error.empty()) first_error = failure(u, r); halt = true; continue; }
            if (allowed > 1 && mine == round) { allowed = std::max(1u, allowed * 3 / 4); round++; kz_log("game build: %s failed (%d), %u compilers at once from here on", u.src.filename().string().c_str(), r, allowed); }
            const bool twice = u.failed; u.failed = true; if (twice) again.push_back(std::move(u)); else queue.insert(queue.begin(), std::move(u));
        } });
    for (;;) { { std::lock_guard g(qm); if (!alive) break; } if (b.cancel) wake.notify_all(); Sleep(20); } for (auto& t : pool) t.join();
    if (b.cancel) return fail("cancelled");
    if (std::string why = why_not(); !why.empty()) return fail(why);
    for (auto& u : again) { kz_log("game build: %s once more, alone", u.src.filename().string().c_str()); if (int r = compile(u); r) return fail(failure(u, r)); b.done++; if (b.cancel) return fail("cancelled"); }

    // Link against the exe only: no C library, no entry point. The order of the files is always the same, whichever was compiled first
    b.stage = BuildStage::link;
    std::vector<Unit> units; ppu_units(units); spu_units(units);
    units.push_back({ T / "sdk/game/game_module.cpp", &ppu_flags, 0, obj / "game_module.obj" });
#ifndef _WIN32
    units.push_back({ T / "sdk/game/exports.cpp", &ppu_flags, 0, obj / "exports.obj" });
#else
    units.push_back({ T / "sdk/game/fltused.cpp", &ppu_flags, 0, obj / "fltused.obj" });
#endif
    std::sort(units.begin(), units.end(), larger); kz_log("game build: %zu files compiled", units.size());
    const fs::path dll = work / MODULE;
    { std::ofstream rsp(work / "link.rsp", std::ios::binary); auto put = [&](const fs::path& p) { const auto u = p.u8string(); rsp << '"' << std::string(u.begin(), u.end()) << "\"\n"; }; for (auto& u : units) put(u.o);
#ifdef _WIN32
      put(implib);
#endif
    } // the linker reads it as UTF-8: a folder may have any name
#ifndef _WIN32
    if (int r = run(q(T / LINKER) + L" -shared -O1 --gc-sections --icf=safe -z now -z relro -z noexecstack --hash-style=gnu -soname k3xpc_game.so -o " + q(dll) + L" @" + q(work / "link.rsp"), work / "link.log"); r)
#else
    if (int r = run(q(T / LINKER) + L" /nologo /dll /machine:x64 /INCREMENTAL:NO /NODEFAULTLIB /NOENTRY /OPT:REF /OPT:ICF /DEF:" + q(T / MODULE_DEF) +
                    L" /implib:" + q(work / "k3xpc_game.lib") + L" /out:" + q(dll) + L" @" + q(work / "link.rsp"), work / "link.log"); r)
#endif
        return fail("linking failed (" + std::to_string(r) + "):\n" + tail(work / "link.log"));
    if (reading.t[0].joinable()) { b.done = 0; b.total = 0; b.stage = BuildStage::shaders; reading.t[0].join(); reading.t.clear(); } if (b.cancel) return fail("cancelled"); if (read) kz_log("game build: the archive was not read ahead (%d)", read.load()); // done long ago, unless the drive is slow
    fs::rename(dll, b.out / MODULE, ec); if (ec) { fs::copy_file(dll, b.out / MODULE, fs::copy_options::overwrite_existing, ec); if (ec) return fail("cannot write " + (b.out / MODULE).string()); }
    if (!_wgetenv(L"KZ_KEEP_BUILD")) fs::remove_all(work / "ppu", ec), fs::remove_all(work / "spu", ec), fs::remove_all(work / "obj", ec), fs::remove(pch, ec), fs::remove(spu_pch, ec); // 300 MB of sources and objects
    }

    // The shaders: K3XPC.exe --prepare-shaders takes the programs from the player's copy, fills K3XPC's list of pipelines in with them and has this PC's graphics driver compile all of it
    b.done = 0; b.total = 0; b.stage = BuildStage::shaders;
    const fs::path known = b.out / "shaders/pipelines_known.bin"; fs::create_directories(known.parent_path(), ec);
    if (!translator_current(gpu)) { fs::remove(gpu / "driver_cache.bin", ec); fs::remove(gpu / "ahead_ready.bin", ec); fs::remove(gpu / "translator.txt", ec); } // made with other shader code: nothing of it would be used again
    // A shader that stops the graphics driver takes that process with it, not the launcher. It is started again and finds out which one it was (pipeline.cpp, Flight); that one is left out.
    for (const char* n : { "compiling.bin", "suspects.txt" }) fs::remove(gpu / n, ec); int r = 0;
    for (int go = 0; go < 24; go++) {
        r = run_counting(q(self) + L" --prepare-shaders " + q(gpu) + L" " + q(archive) + L" " + q(b.eboot) + L" " + q(T / "sdk/shaders/pipelines.k3x") + L" " + q(known) + L" " + std::to_wstring(workers) + packs, work / "pipelines.log", b);
    { std::ifstream f(work / "pipelines.log"); for (std::string l; std::getline(f, l);) if (l.compare(0, 9, "prepared ")) kz_log("prepare: %s", l.c_str()); } // for a player's report: what was compiled, and what could not be
        if (b.cancel || !r || !fs::exists(gpu / "compiling.bin", ec)) break; bool any = false; { std::ifstream f(gpu / "compiling.bin", std::ios::binary); std::vector<char> d((std::istreambuf_iterator<char>(f)), {}); for (size_t i = 8; i < d.size(); i++) any |= d[i] != 0; } if (!any) break; // it ended for another reason
        kz_log("game build: preparing the shaders ended with %X in the middle of the graphics driver's work, once more", r);
    }
    for (const char* n : { "compiling.bin", "suspects.txt" }) fs::remove(gpu / n, ec);
    if (b.cancel) return fail("cancelled"); if (r) return fail("preparing the shaders failed (" + std::to_string(r) + "):\n" + tail(work / "pipelines.log"));
    { std::ofstream s(gpu / "translator.txt"); s << kShaderTranslator << "\n"; } { std::ofstream s(gpu / "packs.txt"); s << packs_id(b.dlc) << "\n"; }

    { std::ofstream s(b.out / "k3xpc_game.stamp"); s << stamp_of(T, seg) << "\n"; }
    if (!_wgetenv(L"KZ_KEEP_BUILD")) fs::remove_all(work, ec);
    b.stage = BuildStage::done; kz_log("game build: done");
    return true;
}
