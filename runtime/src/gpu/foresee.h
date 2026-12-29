// Shaders the player has not met yet: read from the game's own archive and prepared as halves (vertex, fragment) that a draw only has to join. docs/RENDERER.md, "Shaders ahead of time".
#pragma once
#include "pipeline.h"
#include <filesystem>
#include <functional>

namespace rsx {
// ---- pipeline.cpp: the parts a pipeline is joined from (VK_EXT_graphics_pipeline_library)
enum LibStage : u32 { LIB_VERTEX, LIB_FRAGMENT, LIB_INPUT, LIB_OUTPUT };
struct LibSource { const u8* code = nullptr; const VpInfo* vi = nullptr; const FpInfo* fi = nullptr; const std::vector<u16>* buffered = nullptr; bool wide = false; }; // has to stay where it is
bool lib_want(LibStage s, const PipeKey& k, u64 hash, const LibSource& src); // true: a new one
u32 lib_begin();                                                       // after the last lib_want: makes in the background, once nothing else is waiting, what no earlier start has made; how many
u64 fprog_hash(const u8* code, const FpInfo& i, bool wide);            // as FProg::hash of a program whose constants all go through the buffer
struct Drawn { PipeKey k; u64 vhash, fhash; };                         // a pipeline of the lists
std::vector<Drawn> pipelines_drawn();                                  // the lists read at the start and what was drawn since
struct Joined { u32 count, late; float ms, longest; u32 left; }; Joined pipelines_joined(); // since the last question: joined at a draw, how many of them lacked a half; halves still to be made
// ---- foresee.cpp
bool foresee_has(u64 fhash);                                           // FProg::hash of a program in the game's archive; false also as long as the archive has not been read
using Sources = std::vector<std::pair<int, std::filesystem::path>>; // the archives that hold programs: {0, the game's data_ps3.psarc}, then {n, map pack n} for each the player has
void foresee_start(const std::string& gpu_dir, const Sources& archives, std::vector<Drawn> lists); // returns at once
bool foresee_read(const std::string& gpu_dir, const Sources& archives, u32 threads);             // only collects the programs (programs_ahead.bin), with so many threads; what is there already stays
u32 foresee_now(const std::string& gpu_dir, const Sources& archives, std::vector<Drawn> lists);    // the same on this thread; how many halves are to be made
// ---- the shipped list of pipelines, which names programs by hash only, and the player's own programs put into it
u32 pipeline_key_version(); bool fprog_ungraded_code(const std::vector<u8>& in, const FpInfo& i, std::vector<u8>& out);
int pipeline_records(const std::vector<u8>& file, const std::function<void(const PipeKey&, const u8* vc, u32 vn, const u8* fc, u32 fn, const std::vector<u16>& q, u32 flags)>& take); // 0: a whole list of this version
void pipeline_record(std::vector<u8>& out, const PipeKey& k, const std::vector<u8>& vc, const std::vector<u8>& fc, const std::vector<u16>& q, u32 flags);
int list_make(const std::filesystem::path& out, const std::vector<std::filesystem::path>& from);                // how many; -1: failed
struct Filled { u32 vertex = 0, fragment = 0, listed = 0, filled = 0, missing = 0; std::string why; };          // why: it failed
Filled list_fill(const std::vector<std::filesystem::path>& lists, const std::string& gpu_dir, const Sources& archives, const std::filesystem::path& eboot, const std::filesystem::path& out);
}
