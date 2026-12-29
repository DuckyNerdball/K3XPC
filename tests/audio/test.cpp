// Which sound reaches which Windows speaker (audio_out.cpp, mix_down). One channel of the game at a time, every pair of game and device layout.
// Run: bash tests/audio/run.sh. No sound is played.
#include "../../runtime/src/audio_out.h"
#include "../../runtime/src/sound_gap.h"
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
void kz_log(const char*, ...) {}
// Blocks missing from a sound (sound_gap.h): without gaps nothing is changed; in a gap no step is larger than the sound's own, it ends in silence, and the next block goes on as it was mixed after 2 ms
static int gaps() {
    int bad = 0, cases = 0; const int N = 256;
    for (int ch : { 2, 8 }) for (int kind = 0; kind < 4; kind++) for (int from : { 0, 1, 7, 40, 41, 43 }) for (int miss : { 0, 1, 2, 3, 5, 6, 8, 20 }) {
        auto snd = [&](int t, int c) -> float { const double x = t / 48000.0 * 6.2831853; unsigned r = (unsigned)(t * 8 + c) * 2654435761u; r ^= r >> 15; r *= 2246822519u; r ^= r >> 13;
            return kind == 0 ? .5f * (float)sin(x * (200 + c * 37)) : kind == 1 ? (float)(.3 * sin(x * 97) + .2 * sin(x * 1234 + c)) : kind == 2 ? .4f * ((float)(r & 0xFFFF) / 32768 - 1) : 0; };
        static SoundGap g; g.start(ch); std::vector<float> out; const int total = 70; bool ok = true;
        for (int b = 0; b < total; b++) { std::vector<float> s(N * ch); const bool gone = b >= from && b < from + miss; for (int f = 0; f < N; f++) for (int c = 0; c < ch; c++) s[f * ch + c] = gone ? 99 : snd(b * N + f, c); if (gone) g.missing(s.data()); else g.good(s.data()); out.insert(out.end(), s.begin(), s.end()); }
        float own = 0, step = 0, top = 0, most = 0; for (int c = 0; c < ch; c++) for (int t = 1; t < total * N; t++) { own = std::max(own, fabsf(snd(t, c) - snd(t - 1, c))); most = std::max(most, fabsf(snd(t, c))); step = std::max(step, fabsf(out[t * ch + c] - out[(t - 1) * ch + c])); top = std::max(top, fabsf(out[t * ch + c])); }
        if (step > own * 1.25f + most / 40 || top > most * 1.6f + 1e-6f) ok = false;
        for (int t = 0; t < total * N && ok; t++) for (int c = 0; c < ch; c++) { const int b = t / N; const float v = out[t * ch + c]; const bool in = b >= from && b < from + miss, after = miss && t >= (from + miss) * N && t < (from + miss) * N + SoundGap::JOIN;
            if (!in && !after && v != snd(t, c)) ok = false; if (in && t >= from * N + SoundGap::FADE && v != 0) ok = false; }
        cases++; if (!ok) { bad++; printf("WRONG gap: %d channels, sound %d, %d missing at %d: step %g of %g, peak %g of %g\n", ch, kind, miss, from, step, own, top, most); }
    }
    printf("gaps: %d cases, %d wrong\n", cases, bad); return bad;
}
int main() {
    const char* game[8] = { "L", "R", "C", "LFE", "SL", "SR", "BL", "BR" }; // the order the engine mixes in (measured by turning on the spot, docs/STATUS.md)
    struct Case { int game, device; const char* names; const char* want; } T[] = {
        { 8, 8, "L R C LFE BL BR SL SR", "L:L R:R C:C LFE:LFE SL:SL SR:SR BL:BL BR:BR" }, { 6, 8, "L R C LFE BL BR SL SR", "L:L R:R C:C LFE:LFE SL:SL SR:SR BL: BR:" },
        { 6, 6, "L R C LFE SL SR", "L:L R:R C:C LFE:LFE SL:SL SR:SR BL: BR:" }, { 8, 6, "L R C LFE SL SR", "L:L R:R C:C LFE:LFE SL:SL SR:SR BL:SL BR:SR" },
        { 6, 4, "L R SL SR", "L:L R:R C:LR LFE: SL:SL SR:SR BL: BR:" }, { 6, 2, "L R", "L:L R:R C:LR LFE: SL:L SR:R BL: BR:" }, { 8, 2, "L R", "L:L R:R C:LR LFE: SL:L SR:R BL:L BR:R" },
        { 2, 2, "L R", "L:L R:R C:LR LFE: SL:L SR:R BL:L BR:R" }, { 2, 8, "L R C LFE BL BR SL SR", "L:L R:R C:LR LFE: SL:L SR:R BL:L BR:R" } };
    int bad = 0;
    for (auto& t : T) {
        std::string s; char names[64]; strcpy(names, t.names); const char* dev[8]{}; int n = 0; for (char* p = strtok(names, " "); p; p = strtok(nullptr, " ")) dev[n++] = p;
        for (int c = 0; c < 8; c++) { float in[8]{}, out[8]{}; in[c] = 1; mix_down(in, t.game, Downmix::none, t.device, out, 1); s += (c ? " " : "") + std::string(game[c]) + ":"; for (int i = 0; i < t.device; i++) if (std::fabs(out[i]) > .01f) s += dev[i]; }
        const bool ok = s == t.want; bad += !ok; printf("%s game %d, Windows %d: %s\n", ok ? "ok   " : "WRONG", t.game, t.device, s.c_str());
    }
    bad += gaps(); printf("%d wrong\n", bad); return bad;
}
