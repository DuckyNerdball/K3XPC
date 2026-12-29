// System services: exit-spawn hooks, user settings, system callbacks, game data paths.
#include <filesystem>
#include "hle.h"
#include "port_settings.h"
#include "services.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>

// Handlers run only when the process replaces itself with another executable, which this port does not support
// (sys_prx_exitspawn_with_level is unimplemented and stops the program), so registering them has no other effect.
HLE(_sys_process_atexitspawn) { RET(OK); }
HLE(_sys_process_at_Exitspawn) { RET(OK); }
// (which area 0..7?, {u32 address, u32 size}): where the game keeps text for the console's crash reports (layout as RPCS3's sys_crashdump). A PC has no
// such report, so the area is only written to the log, when it changes (Killzone 3 sets it again every frame).
HLE(sys_crash_dump_set_user_log_area) {
    static u64 seen[256]; const u32 i = A32(0) & 255, e = A32(1), a = ld32(P(e)), n = ld32(P(e + 4)); const u64 v = (u64)a << 32 | n;
    if (seen[i] != v) { seen[i] = v; kz_log("crash dump: the game's log area %u is %08X, %u bytes", i, a, n); }
    RET(OK);
}
HLE(sys_process_is_stack) { u32 a = A32(0); ctx.r[3] = a >= 0xD0000000 && a < 0xE0000000; }

// ---- cellSysutil settings (events are in sysutil.cpp)
HLE(cellSysutilGetSystemParamInt) {
    u32 v;
    switch (A32(0)) {
    case 0x0111: v = 1; break;    // language: English (US)
    case 0x0112: v = 1; break;    // confirm button: cross
    case 0x0114: v = 1; break;    // date format: DD/MM/YYYY
    case 0x0115: v = 1; break;    // time format: 24 hours
    case 0x0116: v = 0; break;    // time zone, minutes
    case 0x0117: v = 0; break;    // summer time
    case 0x0121: v = 11; break;   // parental level: no restriction
    case 0x0123: v = 0; break;    // parental restriction for internet: off
    case 0x0131: v = 0; break;    // current user has no PSN account
    case 0x0141: v = 10; break;   // camera power-line frequency
    case 0x0151: v = 0; break;    // camera
    case 0x0156: v = port_settings().vibration; break; // pad rumble: as in PC SETTINGS > CONTROLLER
    case 0x0157: v = 0; break;    // keyboard type
    case 0x0158: v = 0; break;    // Japanese keyboard entry
    case 0x0159: v = 0; break;    // Japanese keyboard kana
    case 0x0163: v = 0; break;    // pad auto-off
    default: kz_fatal(&ctx, "cellSysutilGetSystemParamInt: unknown id %X", A32(0));
    }
    kz_log("system param %X = %u", A32(0), v); st32(P(A(1)), v); RET(OK);
}

// ---- cellGame
HLE(cellGameBootCheck) { // (type*, attributes*, size*, directory name[32])
    if (A32(0)) st32(P(A(0)), 1);                        // disc game
    if (A32(1)) st32(P(A(1)), fs_updated() ? 1 : 0);     // CELL_GAME_ATTRIBUTE_PATCH: booted with an update. 1.29 registers its "patch:" mount only then
    if (A32(2)) { st32(P(A(2)), 20 << 20); st32(P(A(2) + 4), 0); st32(P(A(2) + 8), 4); } // free KB, size KB, system KB
    if (A32(3)) strcpy((char*)P(A(3)), "");
    RET(OK);
}
// Update 1.29 is installed (fs.cpp). As on a console booted with a patch: the boot check says so (attribute 1), the first content
// permit gives the disc's paths (1.29 opens data_ps3.psarc there), then the patch check succeeds and the next content permit gives the
// update's, which 1.29 mounts as "patch:" for added_data_ps3 and patch_data_ps3/*.pspatch (sub_00063CA0).
static bool patched;
HLE(cellGamePatchCheck) { // (size*, reserved)
    if (!fs_updated()) RET(0x8002CB27);                  // no update: the disc as it is
    if (A32(0)) { st32(P(A(0)), 20 << 20); st32(P(A(0) + 4), 0); st32(P(A(0) + 8), 4); } patched = true; kz_log("game: the update is installed"); RET(OK);
}
HLE(cellGameGetBootGameInfo) { // (type*, directory name[32], exec data*): booted from the disc, by the system, not by another game
    if (A32(0)) st32(P(A(0)), 1); if (A32(1)) *(char*)P(A(1)) = 0; if (A32(2)) st32(P(A(2)), 0); RET(OK);
}
// Game data (Killzone 3: type 3, a folder of its own under /dev_hdd0/game). cellGameDataCheck says whether it exists; when not, the game
// makes it with cellGameCreateGameData. Either way the next content permit names that folder.
static std::string data_dir; // "" or the folder name of the last cellGameDataCheck
static std::filesystem::path data_path(const std::string& d) { return fs_user_root() / "dev_hdd0" / "game" / d; }
HLE(cellGameDataCheck) { // (type, directory name, size*)
    const u32 type = A32(0); if (type != 3 || !A32(1)) kz_fatal(&ctx, "cellGameDataCheck: type %u is not handled", type);
    data_dir = (const char*)P(A(1)); if (A32(2)) { st32(P(A(2)), 20 << 20); st32(P(A(2) + 4), 0); st32(P(A(2) + 8), 4); }
    std::error_code ec; const bool there = (data_dir == fs_title_id() && fs_updated()) || std::filesystem::exists(data_path(data_dir) / "PARAM.SFO", ec); // the update is there where a console installs it
    kz_log("game data %s: %s", data_dir.c_str(), there ? "there" : "not there yet"); RET(there ? 0 : 2); // CELL_GAME_RET_NONE
}
HLE(cellGameCreateGameData) { // (init*, content path[128], usrdir path[128]): made in place, so the paths are the final ones
    if (data_dir.empty()) kz_fatal(&ctx, "cellGameCreateGameData without cellGameDataCheck");
    std::error_code ec; std::filesystem::create_directories(data_path(data_dir) / "USRDIR", ec); if (ec) kz_fatal(&ctx, "cannot make %s: %s", data_path(data_dir).string().c_str(), ec.message().c_str());
    const std::string c = "/dev_hdd0/game/" + data_dir; if (A32(1)) strcpy((char*)P(A(1)), c.c_str()); if (A32(2)) strcpy((char*)P(A(2)), (c + "/USRDIR").c_str());
    kz_log("game data %s made", data_dir.c_str()); RET(OK);
}
HLE(cellGameContentPermit) { // (content path[128], usrdir path[128])
    const std::string game = std::string("/dev_hdd0/game/") + fs_title_id(); // the update, where the console installs it
    if (!data_dir.empty()) { const std::string c = "/dev_hdd0/game/" + data_dir; if (A32(0)) strcpy((char*)P(A(0)), c.c_str()); if (A32(1)) strcpy((char*)P(A(1)), (c + "/USRDIR").c_str()); kz_log("game content: %s (game data)", c.c_str()); data_dir.clear(); RET(OK); }
    if (A32(0)) strcpy((char*)P(A(0)), patched ? game.c_str() : "/dev_bdvd/PS3_GAME");
    if (A32(1)) strcpy((char*)P(A(1)), patched ? (game + "/USRDIR").c_str() : "/dev_bdvd/PS3_GAME/USRDIR");
    kz_log("game content: %s", patched ? (game + " (update)").c_str() : "/dev_bdvd/PS3_GAME"); RET(OK);
}
HLE(cellSysutilGetSystemParamString) { // (id, buffer, size): nickname or current user name
    if (A32(0) != 0x0113 && A32(0) != 0x0131) kz_fatal(&ctx, "cellSysutilGetSystemParamString: unknown id %X", A32(0));
    if (!A32(1) || !A32(2)) RET(0x8002B102);
    strncpy((char*)P(A(1)), "Player", A32(2)); P(A(1))[A32(2) - 1] = 0; RET(OK);
}

// ---- video output. The game renders 1280x720; native output scaling belongs to the renderer.
static std::atomic<u8> video_mode{ 2 }; // 2: 720p. 0x8B: the game's 3D (OPTIONS > SET UP 3D TV), both eyes 640x720 one above the other (docs/STEREO3D.md). 0x9B, SimulView, is never there
int stereo_layout() { return video_mode != 0x8B ? 0 : gfx_get(GFX_3D_FORMAT) + 1; }
HLE(cellVideoOutGetState) { // (output, device, {u8 state, colour space, pad[6], mode{u8 res, scan, conversion, aspect, pad[2], u16 rates}}*)
    u32 o = A32(2); if (A32(0)) RET(0x8002B222); memset(P(o), 0, 16);
    st8(P(o + 1), 1); st8(P(o + 8), video_mode.load()); st8(P(o + 9), 1); st8(P(o + 11), 2); st16(P(o + 14), 2); RET(OK); // enabled, RGB, 720p progressive 16:9 59.94 Hz
}
HLE(cellVideoOutGetResolution) { // (id, {u16 width, height}*)
    static const u16 r[][3] = { {1, 1920, 1080}, {2, 1280, 720}, {4, 720, 480}, {5, 720, 576}, {10, 1600, 1080}, {11, 1440, 1080}, {12, 1280, 1080}, {13, 960, 1080}, {0x8B, 640, 1470}, {0x9B, 640, 1470} };
    for (auto& e : r) if (e[0] == A32(0)) { st16(P(A(1)), e[1]); st16(P(A(1) + 2), e[2]); RET(OK); }
    RET(0x8002B224);
}
HLE(cellVideoOutGetResolutionAvailability) { ctx.r[3] = A32(0) == 0 && (A32(1) == 2 || A32(1) == 0x8B); } // (output, resolution, aspect, option)
HLE(cellVideoOutConfigure) { u32 c = A32(1); kz_log("video configure: resolution %u format %u pitch %u", ld8(P(c)), ld8(P(c + 1)), ld32(P(c + 12))); if (const u8 was = video_mode.exchange(ld8(P(c))); (was == 0x8B) != (video_mode == 0x8B)) { kz_log("3D %s", stereo_layout() ? "on" : "off"); picture_shape_changed(); } RET(OK); }
static std::string cache_id; // the folder of the last cellSysCacheMount, under /dev_hdd1
HLE(cellSysCacheClear) { // empties the mounted cache folder (Killzone 3 does when what it finds there does not fit)
    if (cache_id.empty()) RET(0x8002BC03); std::error_code ec; const std::filesystem::path d = fs_user_root() / "dev_hdd1" / cache_id; u32 n = 0; // NOTMOUNTED
    for (auto& e : std::filesystem::directory_iterator(d, ec)) { n += (u32)std::filesystem::remove_all(e.path(), ec); if (ec) { kz_log("cache %s cannot be cleared: %s", cache_id.c_str(), ec.message().c_str()); RET(0x8002BC02); } }
    kz_log("cache /dev_hdd1/%s cleared (%u files)", cache_id.c_str(), n); RET(OK);
}
HLE(cellSysCacheMount) { // {char id[32], char path[1055], reserved*}: 0 = fresh cache, 1 = earlier contents kept
    u32 p = A32(0); char id[33] = {}; memcpy(id, P(p), 32);
    for (char* c = id; *c; c++) if (!isalnum((u8)*c) && *c != '_' && *c != '-') RET(0x8002BC01);
    snprintf((char*)P(p + 32), 1055, "/dev_hdd1/%s", *id ? id : "cache"); bool fresh = fs_cache_dir(*id ? id : "cache"); cache_id = *id ? id : "cache";
    kz_log("cache %s (%s)", (char*)P(p + 32), fresh ? "new" : "existing"); RET(fresh ? 0 : 1);
}
