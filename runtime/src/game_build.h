// Builds the game module (k3xpc_game.dll) on the player's PC from the player's own decrypted EBOOT: the recompilers translate it,
// the bundled clang compiles the result and lld links it against the exe. Nothing of the game is in what K3XPC ships.
// The install folder holds what it needs (docs/K3XPC.md):
//   sdk/include/kz/*.h  sdk/game/*.cpp, k3xpc_game.def  sdk/game_k3.profdata  sdk/lib/K3XPC.lib    the runtime's side; which paths of the game's code run often (counts, no code)
//   tools/ppurecomp.exe  tools/hooks.txt                                    both recompilers: the main program, and with --spu the SPU programs
//   toolchain/llvm/bin/clang-cl.exe, lld-link.exe, lib/clang/*/include      the compiler
//   sdk/shaders/pipelines.k3x                                               the shaders: render states and program hashes, no code
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

// The copy K3XPC is made for: the disc with update 1.14 installed, whose decrypted EBOOT is the one built (its loaded segments' SHA-256)
struct GameRequired { const char* title_id; const char* app_ver; const char* segments_sha256; };
constexpr GameRequired kGameRequired{ "BCUS98234", "01.14", "ba0bb4d78c2fc3dd093e5db3612993ca3e28df0179261b2d0dd24b9b9d1834c4" };
// The discs known to be this game. The USA, the European and the Asian one: data_ps3.psarc, EBOOT.elf and added data are byte for byte the same (28 and 29 December 2026, docs/STATUS.md). Any other disc of Killzone 3 runs as well when its own update holds this EBOOT: the EBOOT decides, not the title ID.
struct GameVersion { const char* title_id; const wchar_t* region; bool tested, alike; };
constexpr GameVersion kGameVersions[] = { { "BCUS98234", L"USA", true, true }, { "BCES01007", L"Europe", true, true }, { "BCAS25008", L"Asia", true, true } };
// What update 1.14 brings besides its EBOOT: patches of the disc's archive, for single player (USRDIR/patch_data_ps3_sp) and multiplayer (patch_data_ps3_mp). Its added_data_ps3.psarc.edat is encrypted
// and optional: only with a decrypted copy (added_data_ps3.psarc) does BOTZONE get the update's versions of the maps.
inline bool update_has_data(const std::filesystem::path& update) {
    std::error_code ec; int n = 0; for (const char* d : { "patch_data_ps3_sp", "patch_data_ps3_mp" }) for (auto& f : std::filesystem::directory_iterator(update / "USRDIR" / d, ec)) if (f.path().extension() == ".pspatch") { n++; break; } return n == 2;
}
inline const GameVersion* game_version(const std::string& id) { for (auto& v : kGameVersions) if (id == v.title_id) return &v; return nullptr; }

enum class EbootState { missing, encrypted, not_elf, other_copy, ok };
EbootState eboot_check(const std::filesystem::path& eboot, std::string* segments_sha256 = nullptr);

enum class BuildStage { idle, check, ppu, spu, compile, link, shaders, pipelines, done, failed, cancelled };
struct GameBuild {
    std::filesystem::path root;            // the install folder
    std::filesystem::path eboot;           // the player's EBOOT.elf: the update's (<update>/USRDIR/EBOOT.elf)
    std::filesystem::path disc;            // the folder holding the disc's PS3_GAME (data_ps3.psarc is there; the update patches it)
    std::filesystem::path out;             // where k3xpc_game.dll goes (and shaders/pipelines_known.bin); out/build while building
    std::filesystem::path dlc[10];         // map packs (DLC) 1 to 3, where the player has them: their shaders are prepared too; optional
    std::filesystem::path gpu;             // the renderer's cache folder (<user>/gpu): the pipelines prepared for this PC
    unsigned jobs = 0;                     // threads the build may use (compilers at once, SPU recompiler and shader workers); 0: AUTO, compilers from processors and free memory
    bool shaders_only = false;             // the game code is there: only the shaders again
    // read by the launcher's window while the build runs
    std::atomic<BuildStage> stage{ BuildStage::idle };
    std::atomic<uint32_t> done{ 0 }, total{ 0 };
    std::atomic<bool> cancel{ false };
    std::mutex lock; std::string error;    // under lock
    std::string message() { std::lock_guard g(lock); return error; }
};
bool game_build_run(GameBuild& b);         // blocks; false: b.error says why
bool game_build_current(const std::filesystem::path& root, const std::filesystem::path& eboot, const std::filesystem::path& out); // the module is there and was built from this EBOOT by this K3XPC
constexpr int kShaderTranslator = 2; // raise when the shader translator writes other code for the same programs: the driver's cache is of no use then, and the launcher has the shaders prepared again
// data_ps3.psarc: what is wrong with it, in words for the player (missing, encrypted, cut off, or another archive under its name); empty when it is the game's
std::string archive_problem(const std::filesystem::path& file);
// data_ps3.psarc in pieces (data_ps3.psarc.66600, .66601 ..): PS3 tools split it for FAT32 drives, which hold no file over 4 GB (issue 60). All of them are looked at before anything is offered.
struct SplitArchive { std::vector<std::filesystem::path> part; uint64_t size = 0; std::string problem; }; // part: in order, empty without pieces; problem: why they cannot be joined, in words for the player
SplitArchive split_find(const std::filesystem::path& usrdir);
// Puts them together as data_ps3.psarc beside them, and leaves the pieces as they are. Empty when it worked, else why not; nothing half done stays under the game's name.
std::string split_join(const SplitArchive& s, std::atomic<uint64_t>& done, const std::atomic<bool>& cancel);
// The update's added data, decrypted by the player: whole, still encrypted, or neither (damaged, or another archive)
enum class PackState { whole, encrypted, damaged };
PackState added_check(const std::filesystem::path& file);
// The map packs (DLC), dlc_N_data_ps3.psarc, decrypted by the player; optional. number: which of Killzone 3's three packs it is, told by what is in it (0: none of them, for example Killzone 2's, which have the same names)
PackState dlc_check(const std::filesystem::path& file, int& number);
std::string packs_id(const std::filesystem::path* files);                          // the packs there, "1:365123843 3:752171555" (number and size), from files[1] to files[9]
bool packs_prepared(const std::filesystem::path& gpu, const std::string& id);      // the shaders of all of them were compiled on this PC (gpu/packs.txt)
bool game_shaders_ready(const std::filesystem::path& out, const std::filesystem::path& gpu, const std::string& packs);
// CLEAR SHADER CACHE: they are deleted; PREPARE SHADERS makes them again
void game_shaders_clear(const std::filesystem::path& out, const std::filesystem::path& gpu);
std::filesystem::path game_install_root(); // the exe's folder; KZ_SDK_ROOT names another
std::filesystem::path game_tools_root();   // the folder of sdk, tools and toolchain: the same
unsigned game_build_threads();             // this PC's processor threads
unsigned game_build_auto_jobs();           // what AUTO takes for the compilers: the threads, as far as the free memory allows (256 MB each)
