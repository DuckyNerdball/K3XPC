// A renderer as seen by rsx_main.cpp. KZ_GPU selects one: vulkan (default) or null.
#pragma once
#include "runtime.h"
enum { RSX_IDLE, RSX_NEW_COMMANDS, RSX_ACQUIRED };                     // reasons for tick
struct RsxBackend {
    void (*init)();
    void (*method)(u32 method, u32 value);
    void (*methods)(u32 method, const u32* values, u32 count, bool same); // big-endian values for consecutive methods, or all for the same one
    void (*sync)();                                                    // results of everything so far are in guest memory on return
    void (*flip)(u32 offset, u32 pitch, u32 width, u32 height);
    void (*tick)(int why);                                             // the queue is waiting, or the guest may have changed memory since the last command
    void (*report)();                                                  // print what was recorded but not acted on
    void (*discard)(u32 ea, u32 size);                                 // guest memory was released or remapped (any thread)
    bool (*release)(u32 ea, u32 value);                                // a label follows everything so far. True: the renderer stores it once results before it exist; false: store it now
    bool (*aside_begin)(const u32* pairs, u32 count);                  // the end of a frame is set aside (gcm.cpp): its methods change the registers for what follows, and run later
    void (*aside_play)(bool begin);                                    // before and after its methods run
    unsigned (*run)(const u32* words, u32 count);                      // command words in one piece: how many it used, 0 for none; stops before what the queue reader handles itself and after a draw
    void (*registers)(void (*each)(u32 method, u32 value), const u32*& programs, u32& program_at, const u32*& constants, u32& constant_at); // the state a recording starts with
};
inline void (*rsx_need_aside)();                                       // the renderer needs that part done: waits for the job and runs it
constexpr u32 RSX_USER_SIGNAL = 1;                                      // in place of a label: the user interrupt with this value, through rsx_user_signal
inline void (*rsx_user_signal)(u32 value);
inline void (*rsx_where)(char* text, size_t size);                     // for the log: where the queue is in the commands and how far the engine has written
extern const RsxBackend rsx_null, rsx_vulkan;

// Capture (KZ_CAPTURE=file [KZ_CAPTURE_FROM=flip KZ_CAPTURE_FLIPS=count]): the command stream and the memory the renderer reads.
bool rsx_capturing();
void rsx_capture_memory(u32 ea, u32 size);                             // called by the renderer before it reads guest memory

// The first launch (game_build.cpp runs K3XPC.exe --prepare-shaders): what the renderer needs to compile everything ahead of play
#include <filesystem>
#include <vector>
namespace rsx { struct PrepareShaders { std::string gpu; std::filesystem::path archive, eboot, list, known; unsigned threads = 0; std::vector<std::pair<int, std::filesystem::path>> packs; }; int prepare_pipelines(const PrepareShaders& w, void (*progress)(unsigned done, unsigned total)); bool read_programs(const PrepareShaders& w); } // gpu: the cache folder; list: sdk/shaders/pipelines.k3x; known: that list with the player's own programs, written here. How many; below 0: failed, the log says why
