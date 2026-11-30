// Kaleidrome — lookup tables shared by modules and the engine (copied from the prototype)
#pragma once
#include <array>
#include <cmath>
#include <algorithm>

namespace kd
{
// tempo divisions in beats: 1/32, 1/16T, 1/16, 1/8T, 1/8, 1/8., 1/4, 1/4., 1/2, 1 bar
constexpr double DIVS[10] = { .125, 1.0 / 6, .25, 1.0 / 3, .5, .75, 1, 1.5, 2, 4 };
inline double divBeats (int i) { return DIVS[i < 0 ? 0 : (i > 9 ? 9 : i)]; }
// LFO sync for flanger/phaser/comb (index 0 = free)
constexpr double SYNCB[8] = { 0, .25, .5, 1, 2, 4, 8, 16 };
// controller sync (LFO / randomizer)
constexpr double LSB[15] = { 0, .125, 1.0 / 6, .25, 1.0 / 3, .5, .75, 2.0 / 3, 1, 1.5, 2, 4, 8, 16, 32 };
inline double rateHz (double v) { return .01 * std::pow (1000.0, v); }

// formant table: voice (Bass, Tenor, Alto, Soprano) × vowel (u o a e i order handled by VPATH) → 5 × {freq, dB, bw}
struct Formant5 { double f[5], db[5], bw[5]; };
// vowel order in the table: a e i o u
inline const Formant5& formantTable (int voice, char vowel)
{
    static const Formant5 T[4][5] = {
        { // Bass
          { { 600, 1040, 2250, 2450, 2750 }, { 0, -7, -9, -9, -20 }, { 60, 70, 110, 120, 130 } },
          { { 400, 1620, 2400, 2800, 3100 }, { 0, -12, -9, -12, -18 }, { 40, 80, 100, 120, 120 } },
          { { 250, 1750, 2600, 3050, 3340 }, { 0, -30, -16, -22, -28 }, { 60, 90, 100, 120, 120 } },
          { { 400, 750, 2400, 2600, 2900 }, { 0, -11, -21, -20, -40 }, { 40, 80, 100, 120, 120 } },
          { { 350, 600, 2400, 2675, 2950 }, { 0, -20, -32, -28, -36 }, { 40, 80, 100, 120, 120 } } },
        { // Tenor
          { { 650, 1080, 2650, 2900, 3250 }, { 0, -6, -7, -8, -22 }, { 80, 90, 120, 130, 140 } },
          { { 400, 1700, 2600, 3200, 3580 }, { 0, -14, -12, -14, -20 }, { 70, 80, 100, 120, 120 } },
          { { 290, 1870, 2800, 3250, 3540 }, { 0, -15, -18, -20, -30 }, { 40, 90, 100, 120, 120 } },
          { { 400, 800, 2600, 2800, 3000 }, { 0, -10, -12, -12, -26 }, { 40, 80, 100, 120, 120 } },
          { { 350, 600, 2700, 2900, 3300 }, { 0, -20, -17, -14, -26 }, { 40, 60, 100, 120, 120 } } },
        { // Alto
          { { 800, 1150, 2800, 3500, 4950 }, { 0, -4, -20, -36, -60 }, { 80, 90, 120, 130, 140 } },
          { { 400, 1600, 2700, 3300, 4950 }, { 0, -24, -30, -35, -60 }, { 60, 80, 120, 150, 200 } },
          { { 350, 1700, 2700, 3700, 4950 }, { 0, -20, -30, -36, -60 }, { 50, 100, 120, 150, 200 } },
          { { 450, 800, 2830, 3500, 4950 }, { 0, -9, -16, -28, -55 }, { 70, 80, 100, 130, 135 } },
          { { 325, 700, 2530, 3500, 4950 }, { 0, -12, -30, -40, -64 }, { 50, 60, 170, 180, 200 } } },
        { // Soprano
          { { 800, 1150, 2900, 3900, 4950 }, { 0, -6, -32, -20, -50 }, { 80, 90, 120, 130, 140 } },
          { { 350, 2000, 2800, 3600, 4950 }, { 0, -20, -15, -40, -56 }, { 60, 100, 120, 150, 200 } },
          { { 270, 2140, 2950, 3900, 4950 }, { 0, -12, -26, -26, -44 }, { 60, 90, 100, 120, 120 } },
          { { 450, 800, 2830, 3800, 4950 }, { 0, -11, -22, -22, -50 }, { 40, 80, 100, 120, 120 } },
          { { 325, 700, 2700, 3800, 4950 }, { 0, -16, -35, -40, -60 }, { 50, 60, 170, 180, 200 } } } };
    const int vi = voice < 0 ? 1 : (voice > 3 ? 3 : voice);
    int k = 0;
    switch (vowel) { case 'a': k = 0; break; case 'e': k = 1; break; case 'i': k = 2; break; case 'o': k = 3; break; default: k = 4; }
    return T[vi][k];
}
constexpr const char* VPATH = "uoaei";

// formantAt(voice, pos, shift) → five {freq, bandwidth, linear amplitude}
inline void formantAt (int voice, double pos, double shift, float out[5][3])
{
    const double v = pos < 0 ? 0 : (pos > 4 ? 4 : pos);
    const int i0 = (int) std::min (3.0, std::floor (v));
    const double fr = v - i0, sh = std::pow (2.0, shift / 12.0);
    const Formant5& A = formantTable (voice, VPATH[i0]);
    const Formant5& B = formantTable (voice, VPATH[i0 + 1]);
    for (int j = 0; j < 5; ++j)
    {
        out[j][0] = (float) (std::exp (std::log (A.f[j]) * (1 - fr) + std::log (B.f[j]) * fr) * sh);
        out[j][1] = (float) (A.bw[j] * (1 - fr) + B.bw[j] * fr);
        out[j][2] = (float) std::pow (10.0, (A.db[j] * (1 - fr) + B.db[j] * fr) / 20.0);
    }
}
} // namespace kd
