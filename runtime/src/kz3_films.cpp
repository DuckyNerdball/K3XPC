// Killzone 3 1.14: a film whose 3D version is not on the disc any more (films3d.h, issue 10) plays flat in 3D, instead of not at all.
// 8EF5BC (film, path out, subtitles' paths, "is in 3D" out, language) puts a film's path together. In 3D a film with Has3DVariant (+4C, from the game's data) becomes MOVIES/[TABOO/]STEREO/<name>_3D.bik and the player is
// told that both eyes are in the picture; one without (LOGOGG) is shown flat to both eyes. So with the 3D version gone the path is put together again as if the film had none, and the game's own way for those does the rest.
#include "hle.h"
#if KZ_GAME == 3
#include "films3d.h"
#include "services.h"
#include <cstring>
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a); PPU_FUNC(sub_##a)
HOOK(008EF5BC) {
    const u32 film = (u32)ctx.r[3], path = (u32)ctx.r[4], in3d = (u32)ctx.r[6]; if (!in3d || !ld8(P(film + 0x4C))) { orig_008EF5BC(ctx, base); return; }
    // Asked once without subtitles (a list {count, entries} that is empty): their paths are written over their names, so that only the real call may see them.
    static const u32 none = svc_alloc(16, 16); st32(P(none), 0); st32(P(none + 4), 0); const u64 r[] = { ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7] }; auto args = [&] { for (int k = 0; k < 5; k++) ctx.r[3 + k] = r[k]; }; ctx.r[5] = none; orig_008EF5BC(ctx, base);
    const u32 s = ld8(P(in3d)) ? ld32(P(path)) : 0; const std::string p = s ? (const char*)P(s + 0x10) : ""; const size_t at = p.find("MOVIES/"); bool gone = false; // a string {uses, -1, length, room, text}
    if (at != p.npos) { const std::filesystem::path file = fs_disc_root() / "PS3_GAME" / "USRDIR" / p.substr(at); std::error_code ec; gone = !std::filesystem::is_regular_file(file, ec) && !films3d_flat(file).empty(); }
    static int said; if (gone && said++ < 40) kz_log("film: %s is not there, the normal film plays flat", p.c_str());
    if (gone) P(film + 0x4C)[0] = 0; args(); orig_008EF5BC(ctx, base); if (gone) P(film + 0x4C)[0] = 1;
}
#endif
