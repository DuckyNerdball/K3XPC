// Killzone 3: the port's texts in every language (runtime/src/port_text.cpp) against the game's own hints, collected from the player's archive
// (tools/kz3/hints.py, by tests/text/run_kz3.sh). In each of the 20 languages exactly the five hints that speak of turning the wireless controller
// are exchanged for an Xbox controller, every one of the five is found, and nothing else; the Motion Controller (Move) versions stay.
#include "../../runtime/src/port_text.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
void kz_log(const char* f, ...) { va_list v; va_start(v, f); vprintf(f, v); va_end(v); puts(""); }
int main(int argc, char** argv) {
    int bad = text_check(), cases = 0; static const char* const want[5] = { "Hold both {L} & {R} and turn the left stick anti-clockwise {LS}, then let go of both and repeat", "Hold both {L} & {R} to grab onto the valve",
        "Keep {L} & {R} held and turn the left stick anti-clockwise {LS} to turn the valve, then let go. Grab and turn until the valve dial points all the way down.", "Hold both {L} & {R} to begin activating the D-Charge", "Keep {L} & {R} held and turn the left stick anti-clockwise {LS} to arm the D-Charge" };
    std::map<int, std::map<std::string, int>> got; std::ifstream f(argc > 1 ? argv[1] : ""); std::string line; int lines = 0;
    while (std::getline(f, line)) {
        const size_t a = line.find('\t'); const int lang = atoi(line.c_str()); const std::string t = line.substr(a + 1); lines++; const std::wstring w = text_wide(t.c_str());
        const char* n = hint_for_kz3(w); const bool move = w.find(L"id=6]") != w.npos || w.find(L"id=7]") != w.npos || w.find(L"id=8]") != w.npos;
        if (n && move) { printf("language %d: a Move hint is exchanged: %s\n", lang, t.c_str()); bad++; }
        if (n) { got[lang][n]++; cases++; const std::wstring say = hint_text(n, lang); if (say.empty() || say.find(L'{') != say.npos || say.find(L"[ICON group=axisfunction id=MoveX]") == say.npos && strstr(n, "{LS}")) { printf("language %d: %s is not made right\n", lang, n); bad++; } if (argc > 2) printf("%2d  %s\n    -> %s\n", lang, t.substr(0, 140).c_str(), text_utf8(say).c_str()); }
    }
    for (int l = 0; l < LANG_COUNT; l++) for (const char* w : want) if (!got[l][w]) { printf("language %d: not found: %s\n", l, w); bad++; }
    // the hints that name the d-pad (argv[2]): in every language some with SelectUp speak of the zoom and some of the objective; with keys no word for a way of the d-pad stays before the picture
    if (argc > 2) { std::ifstream g(argv[2]); std::map<int, int> zoom, way; int n = 0; while (std::getline(g, line)) { const size_t a = line.find('\t'); const int lang = atoi(line.c_str()); std::wstring w = text_wide(line.substr(a + 1).c_str()); n++; cases++;
            if (w.find(L"id=SelectUp]") != w.npos) (hint_zooms(w) ? zoom : way)[lang]++; else if (hint_zooms(w)) { printf("language %d: zoom? %s\n", lang, line.c_str()); bad++; }
            if (hint_no_dpad(w)) { cases++; if (argc > 4) printf("  %s\n    -> %s\n", line.c_str(), text_utf8(w).c_str()); if (w.find(L"  ") != w.npos || w.find(L"[ICON group=gamefunction id=Select") == w.npos) { printf("language %d: badly cut: %s\n", lang, text_utf8(w).c_str()); bad++; } } }
        for (int l = 0; l < LANG_COUNT; l++) if (!zoom[l] || way[l] != zoom[l] && !way[l]) { printf("language %d: %d zoom, %d objective\n", l, zoom[l], way[l]); bad++; } printf("%d hints with the d-pad\n", n); }
    // the warning at the start, in each language: its words for the PS3 are found, and nothing of it is left
    if (argc > 3) { std::ifstream g(argv[3]); std::map<int, int> found; while (std::getline(g, line)) { const size_t a = line.find('\t'); const int lang = atoi(line.c_str()); std::string w = line.substr(a + 1); cases++; const bool ok = warning_says_pc(w); found[lang] += ok; const size_t at = w.find("PC") != w.npos ? w.find("PC") : w.find("ПК");
            if (!ok || at == w.npos || w.find("PS3") != w.npos || w.find('<') != w.npos) { printf("language %d: the warning: %s\n", lang, w.c_str()); bad++; } if (argc > 4) printf("  %d ..%s\n", lang, w.c_str() + (w.size() > 170 ? w.size() - 170 : 0)); }
        for (int l = 0; l < LANG_COUNT; l++) if (found[l] != 1) { printf("language %d: %d warnings\n", l, found[l]); bad++; } }
    for (auto& [p, l] : { std::pair<const char*, int>{ "/dev_hdd0/game/BCUS98234/USRDIR/MOVIES/SUBS/KZ3_INTR/KZ3_INTR_ENGLISH.SUB", LANG_EN }, { "/x/MOVIES/SUBS/SS_POST/SS_POST_UK.SUB", LANG_EN_GB }, { "/x/MOVIES/SUBS/A_B/A_B_TRADITIONAL.SUB", LANG_ZH },
        { "/x/MOVIES/SUBS/K/K_LATAMPOR.SUB", LANG_PT_BR }, { "/x/MOVIES/SUBS/K/K_TUR.SUB", LANG_TR }, { "/x/MOVIES/SUBS/K/K_GERMAN.SUB", LANG_DE } }) { cases++; text_lang_seen(p); if (text_lang() != l) { printf("%s: language %d\n", p, text_lang()); bad++; } }
    printf("%d hint lines, %d cases, %d wrong\n", lines, cases, bad); return bad != 0 || !lines;
}
