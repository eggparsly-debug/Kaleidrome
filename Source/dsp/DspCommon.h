// Kaleidrome — shared DSP helpers.
// Everything here mirrors the browser prototype (prototype/fx-worklet.js and the WebAudio nodes in
// prototype/index.html) closely enough that module outputs can be null-tested against the JS originals.
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <array>

namespace kd
{
constexpr double PI = 3.14159265358979323846;
constexpr double TAU = 2.0 * PI;

template <typename T> inline T clampv (T v, T a, T b) { return v < a ? a : (v > b ? b : v); }

// one-pole coefficients from time constants (prototype: kms / rel)
inline float kms (double ms, double sr) { return (float) (1.0 - std::exp (-1000.0 / (sr * ms))); }
inline float relc (double ms, double sr) { return (float) std::exp (-1000.0 / (sr * ms)); }
inline double wrapPhase (double x) { return x - TAU * std::round (x / TAU); }
inline double dbToGain (double db) { return std::pow (10.0, db / 20.0); }
// JS `a % b` keeps the sign of a; this is the usual "positive modulo"
inline double pmod (double a, double b) { return a - b * std::floor (a / b); }
inline int pmodi (int a, int b) { int r = a % b; return r < 0 ? r + b : r; }

// Small fast RNG standing in for Math.random (xorshift32, never zero)
struct Rng
{
    uint32_t s = 0x9E3779B9u;
    explicit Rng (uint32_t seed = 0x9E3779B9u) : s (seed ? seed : 1u) {}
    inline float next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float) ((s >> 8) * (1.0 / 16777216.0)); }
};

// hash used by the prototype: fract(sin(x)*43758.5453)
inline double h01 (double x) { double s = std::sin (x) * 43758.5453; return s - std::floor (s); }

// ---------- radix-2 complex FFT (straight port of the prototype's FFT class) ----------
class FFT
{
public:
    explicit FFT (int n_ = 1024) { init (n_); }
    void init (int n_)
    {
        n = n_;
        int bits = 0; while ((1 << bits) < n) ++bits;
        rev.assign ((size_t) n, 0);
        for (int i = 0; i < n; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
            rev[(size_t) i] = r;
        }
        cs.resize ((size_t) n / 2); sn.resize ((size_t) n / 2);
        for (int i = 0; i < n / 2; ++i) { cs[(size_t) i] = (float) std::cos (TAU * i / n); sn[(size_t) i] = (float) -std::sin (TAU * i / n); }
    }
    void transform (float* re, float* im, bool inv) const
    {
        for (int i = 0; i < n; ++i)
        {
            int j = rev[(size_t) i];
            if (j > i) { std::swap (re[i], re[j]); std::swap (im[i], im[j]); }
        }
        for (int size = 2; size <= n; size <<= 1)
        {
            const int half = size >> 1, step = n / size;
            for (int i = 0; i < n; i += size)
                for (int j = 0, k = 0; j < half; ++j, k += step)
                {
                    const float c = cs[(size_t) k], s = inv ? -sn[(size_t) k] : sn[(size_t) k];
                    const int a = i + j, b = a + half;
                    const float tr = re[b] * c - im[b] * s, ti = re[b] * s + im[b] * c;
                    re[b] = re[a] - tr; im[b] = im[a] - ti;
                    re[a] += tr; im[a] += ti;
                }
        }
        if (inv) { const float g = 1.0f / (float) n; for (int i = 0; i < n; ++i) { re[i] *= g; im[i] *= g; } }
    }
    int size() const { return n; }
private:
    int n = 0;
    std::vector<int> rev;
    std::vector<float> cs, sn;
};

inline std::vector<float> hann (int N)
{
    std::vector<float> w ((size_t) N);
    for (int i = 0; i < N; ++i) w[(size_t) i] = (float) (0.5 - 0.5 * std::cos (TAU * i / N));
    return w;
}

// ---------- worklet-style biquads (cookbook, Q linear) ----------
struct BqC { float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
inline BqC hpC (double f, double q, double sr) { double w = TAU * std::min (f, sr * .45) / sr, c = std::cos (w), al = std::sin (w) / (2 * q), a0 = 1 + al; return { (float) ((1 + c) / 2 / a0), (float) (-(1 + c) / a0), (float) ((1 + c) / 2 / a0), (float) (-2 * c / a0), (float) ((1 - al) / a0) }; }
inline BqC lpC (double f, double q, double sr) { double w = TAU * std::min (f, sr * .45) / sr, c = std::cos (w), al = std::sin (w) / (2 * q), a0 = 1 + al; return { (float) ((1 - c) / 2 / a0), (float) ((1 - c) / a0), (float) ((1 - c) / 2 / a0), (float) (-2 * c / a0), (float) ((1 - al) / a0) }; }
inline BqC bpC (double f, double q, double sr) { double w = TAU * std::min (f, sr * .45) / sr, al = std::sin (w) / (2 * q), a0 = 1 + al; return { (float) (al / a0), 0.f, (float) (-al / a0), (float) (-2 * std::cos (w) / a0), (float) ((1 - al) / a0) }; }

struct Bq
{
    BqC c; float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    Bq() = default;
    explicit Bq (BqC cc) : c (cc) {}
    inline float run (float x)
    {
        const float y = c.b0 * x + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y; return y;
    }
    void reset() { x1 = x2 = y1 = y2 = 0; }
};

// ---------- WebAudio BiquadFilterNode (spec formulas, including its dB-valued Q for LP/HP) ----------
enum class WAType { lowpass, highpass, bandpass, lowshelf, highshelf, peaking, notch, allpass };

inline BqC waCoefs (WAType t, double f, double Q, double gainDb, double sr)
{
    const double nyq = sr * 0.5;
    f = clampv (f, 0.0, nyq);
    const double f0 = f / sr; // normalised
    const double w0 = TAU * f0, cw = std::cos (w0), sw = std::sin (w0);
    const double A = std::pow (10.0, gainDb / 40.0);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (t)
    {
        case WAType::lowpass:
        {
            if (f >= nyq) { return {}; }
            const double al = sw / (2 * std::pow (10.0, Q / 20.0));
            b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; break;
        }
        case WAType::highpass:
        {
            if (f >= nyq) { return { 0, 0, 0, 0, 0 }; }
            const double al = sw / (2 * std::pow (10.0, Q / 20.0));
            b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; break;
        }
        case WAType::bandpass:
        {
            const double al = sw / (2 * std::max (Q, 1e-4));
            b0 = al; b1 = 0; b2 = -al; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; break;
        }
        case WAType::notch:
        {
            const double al = sw / (2 * std::max (Q, 1e-4));
            b0 = 1; b1 = -2 * cw; b2 = 1; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; break;
        }
        case WAType::allpass:
        {
            const double al = sw / (2 * std::max (Q, 1e-4));
            b0 = 1 - al; b1 = -2 * cw; b2 = 1 + al; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; break;
        }
        case WAType::peaking:
        {
            const double al = sw / (2 * std::max (Q, 1e-4));
            b0 = 1 + al * A; b1 = -2 * cw; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * cw; a2 = 1 - al / A; break;
        }
        case WAType::lowshelf:
        case WAType::highshelf:
        {
            const double al = sw / 2 * std::sqrt (2.0), sA = 2 * std::sqrt (A) * al;
            if (t == WAType::highshelf)
            {
                b0 = A * ((A + 1) + (A - 1) * cw + sA); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - sA);
                a0 = (A + 1) - (A - 1) * cw + sA; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - sA;
            }
            else
            {
                b0 = A * ((A + 1) - (A - 1) * cw + sA); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - sA);
                a0 = (A + 1) + (A - 1) * cw + sA; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - sA;
            }
            break;
        }
    }
    return { (float) (b0 / a0), (float) (b1 / a0), (float) (b2 / a0), (float) (a1 / a0), (float) (a2 / a0) };
}

// setTargetAtTime-style smoothing, advanced once per control block
struct Smooth
{
    double v = 0, t = 0; bool init = false;
    void set (double target) { t = target; if (! init) { v = target; init = true; } }
    void jump (double target) { t = v = target; init = true; }
    double step (double dt, double tau) { if (tau <= 0) v = t; else v += (t - v) * (1.0 - std::exp (-dt / tau)); return v; }
};

// WebAudio WaveShaper curve lookup: input clamped to [-1,1], linear interpolation over the table
struct ShaperCurve
{
    std::vector<float> c;
    template <typename F> void build (F fn, int n = 4096)
    {
        c.resize ((size_t) n);
        for (int i = 0; i < n; ++i) c[(size_t) i] = (float) fn (i / (double) (n - 1) * 2.0 - 1.0);
    }
    inline float operator() (float x) const
    {
        const int n = (int) c.size();
        if (n == 0) return x;
        const float v = (x + 1.0f) * 0.5f * (float) (n - 1);
        if (v <= 0) return c[0];
        if (v >= (float) (n - 1)) return c[(size_t) n - 1];
        const int i = (int) v; const float f = v - (float) i;
        return c[(size_t) i] * (1 - f) + c[(size_t) i + 1] * f;
    }
};

// level-matching gain the prototype computes for drive curves
template <typename F> inline double driveMk (F fn)
{
    double si = 0, so = 0;
    for (int i = 0; i < 512; ++i) { double x = .25 * std::sin (i / 512.0 * PI * 2); si += x * x; double y = fn (x); so += y * y; }
    return std::sqrt (si / (so + 1e-9));
}

// simple circular delay line with linear interpolation
struct DelayLine
{
    std::vector<float> b; int w = 0, L = 0;
    void init (int len) { L = len; b.assign ((size_t) len, 0.f); w = 0; }
    inline void push (float x) { b[(size_t) w] = x; w = (w + 1) % L; }
    // read d samples behind the most recently written sample (d >= 0) — JS rd(b, d) uses r = w - d where w is current write index before increment
    inline float readFrac (int wIdx, double d) const
    {
        const double r = wIdx - d; const double fl = std::floor (r); const float f = (float) (r - fl);
        const int a = pmodi ((int) fl, L), b2 = (a + 1) % L;
        return b[(size_t) a] * (1 - f) + b[(size_t) b2] * f;
    }
};

} // namespace kd
