// The disc's second set of films, for the game's 3D mode only (issue 10): MOVIES/STEREO/<name>_3D.BIK and MOVIES/TABOO/STEREO/<name>_3D.BIK, 62 files, 16 GB. The launcher can remove them from the player's
// own folder, after asking. In 2D the game never opens them; in 3D it then plays the normal film flat (kz3_films.cpp). A 3D film only counts, and is only ever deleted, when the normal film it belongs to is there.
#pragma once
#include <windows.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <sys/statvfs.h>
#endif
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>
struct Films3d { std::vector<std::filesystem::path> file; uint64_t bytes = 0; };
// The normal film of a 3D one (empty: the path is not that of a 3D film, or the normal film is not there): <..>/STEREO/NAME_3D.BIK -> <..>/NAME.BIK
inline std::filesystem::path films3d_flat(const std::filesystem::path& p) {
    auto upper = [](std::wstring s) { for (wchar_t& c : s) c = (wchar_t)towupper(c); return s; }; const std::wstring n = p.filename().wstring(); std::error_code ec;
    if (n.size() <= 7 || upper(n.substr(n.size() - 7)) != L"_3D.BIK" || upper(p.parent_path().filename().wstring()) != L"STEREO") return {};
    const std::filesystem::path f = p.parent_path().parent_path() / (n.substr(0, n.size() - 7) + n.substr(n.size() - 4)); const bool there = std::filesystem::is_regular_file(f, ec) && std::filesystem::file_size(f, ec) > 0 && !ec; return there ? f : std::filesystem::path();
}
inline Films3d films3d_find(const std::filesystem::path& ps3_game) { // none on a disc or an opened .iso: nothing can be deleted there
    Films3d r; std::error_code ec; if (ps3_game.empty()) return r;
#ifndef _WIN32
    struct statvfs v; if (statvfs(ps3_game.c_str(), &v) || v.f_flag & ST_RDONLY) return r;
#else
    wchar_t vol[MAX_PATH + 1]{}; DWORD flags = 0;
    if (GetVolumePathNameW(ps3_game.c_str(), vol, MAX_PATH) && (GetDriveTypeW(vol) == DRIVE_CDROM || (GetVolumeInformationW(vol, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) && (flags & FILE_READ_ONLY_VOLUME)))) return r;
#endif
    for (const wchar_t* d : { L"USRDIR/MOVIES/STEREO", L"USRDIR/MOVIES/TABOO/STEREO" })
        for (std::filesystem::directory_iterator i(ps3_game / d, ec), e; !ec && i != e; i.increment(ec)) { std::error_code x; if (!i->is_regular_file(x) || films3d_flat(i->path()).empty()) continue; const uint64_t n = i->file_size(x); if (!x) { r.file.push_back(i->path()); r.bytes += n; } }
    return r;
}
struct Films3dGone { int files = 0, left = 0; uint64_t bytes = 0; DWORD why = 0; }; // why: Windows' reason for the first one that stayed
inline Films3dGone films3d_remove(const Films3d& f) {
    Films3dGone g; for (const std::filesystem::path& p : f.file) {
        std::error_code ec; if (films3d_flat(p).empty() || !std::filesystem::is_regular_file(p, ec)) continue; const uint64_t n = std::filesystem::file_size(p, ec); // looked at again: only what still is a 3D film with its normal one beside it
#ifndef _WIN32
        if (DeleteFileW(p.c_str())) { g.files++; g.bytes += n; } else { const DWORD w = GetLastError(); if (!g.why) g.why = w; g.left++; } // a read-only file does not matter there, only a read-only folder
#else
        const DWORD a = GetFileAttributesW(p.c_str()); const bool ro = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY); if (ro) SetFileAttributesW(p.c_str(), a & ~FILE_ATTRIBUTE_READONLY); // files taken off a disc often are read-only
        if (DeleteFileW(p.c_str())) { g.files++; g.bytes += n; } else { const DWORD w = GetLastError(); if (!g.why) g.why = w; g.left++; if (ro) SetFileAttributesW(p.c_str(), a); }
#endif
    }
    return g;
}
