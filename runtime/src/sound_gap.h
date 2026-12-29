// What is heard when a block of the game's sound is not there in time. The console plays its ring of 8 blocks round and round, so a block that the game has not mixed anew sounds again as it was 43 ms ago,
// and with several in a row everything has an echo. Here the last sound goes on instead: its tail repeated at the length where it fits itself best (5 to 25 ms), fading out within 27 ms, and faded over into the
// next block that comes. Tested by tests/audio.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>

struct SoundGap {
    static constexpr int N = 256, KEEP = 6 * N, LOOK = 240, NEAR_ = 240, FAR_ = 1200, FADE = 5 * N, JOIN = 96, SOFT = 48; // frames
    float past[KEEP * 8] = {}; int ch = 0, lag = 0, at = 0; float peak = 0; bool on = false;
    void start(int channels) { ch = channels; on = false; std::memset(past, 0, sizeof past); }
    // s: a block that is new, to be heard: after a gap its beginning is changed
    void good(float* s) {
        if (on) { float t[JOIN * 8]; more(t, JOIN); for (int f = 0; f < JOIN; f++) { const float k = (f + .5f) / JOIN; for (int c = 0; c < ch; c++) { float& x = s[f * ch + c]; x = x * k + t[f * ch + c] * (1 - k); } } on = false; }
        std::memmove(past, past + N * ch, (KEEP - N) * ch * sizeof(float)); std::memcpy(past + (KEEP - N) * ch, s, N * ch * sizeof(float));
    }
    // out: a block for one that is missing
    void missing(float* out) { if (!on) { lag = fits(); at = 0; on = true; peak = 0; for (int i = 0; i < KEEP * ch; i++) peak = std::max(peak, std::fabs(past[i])); } more(out, N); }
private:
    void more(float* out, int n) {
        for (int f = 0; f < n; f++, at++) { const float g = at < FADE ? 1 - (float)at / FADE : 0; const int i = at % (lag ? lag : 1);
            for (int c = 0; c < ch; c++) { if (g <= 0) { out[f * ch + c] = 0; continue; } // the step from the end of the tail to its beginning is spread over 1 ms
                float v = past[(KEEP - lag + i) * ch + c]; if (i < SOFT) v += (past[(KEEP - 1) * ch + c] - past[(KEEP - lag - 1) * ch + c]) * (1 - (float)(i + 1) / SOFT); out[f * ch + c] = std::clamp(v, -peak, peak) * g; } }
    }
    int fits() const { // how far back the last 5 ms are found again most alike
        float m[KEEP]; for (int f = 0; f < KEEP; f++) { m[f] = 0; for (int c = 0; c < ch; c++) if (c != 3 || ch < 6) m[f] += past[f * ch + c]; }
        int best = FAR_; float most = 0; const float* e = m + KEEP - LOOK; float own = 1e-9f; for (int i = 0; i < LOOK; i++) own += e[i] * e[i];
        for (int l = NEAR_; l <= FAR_; l++) { float s = 0, p = 1e-9f; const float* q = e - l; for (int i = 0; i < LOOK; i++) { s += e[i] * q[i]; p += q[i] * q[i]; } if (s <= 0) continue; const float a = s * s / (p * own); if (a > most) { most = a; best = l; } }
        return best;
    }
};
