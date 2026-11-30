// Kaleidrome — time-domain modules (filter, drive, tape delay, split, beat repeat, tempo glitch,
// step gate, flanger, phaser, comb, resonator bank, two-source ring/FM/reshape, controller taps).
// Each is a direct port of the matching prototype code; comments name the original.
#include "ModulesInternal.h"

namespace kd
{
// ===================================================================== Filter (index.html MODS.filter)
class FilterMod final : public Module
{
public:
    FilterMod (const ModSpec& s, double sr_) : sr (sr_), os (2, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, false, false)
    {
        pType = s.idx ("type"); pCut = s.idx ("cut"); pRes = s.idx ("res"); pDrive = s.idx ("drive");
        os.initProcessing (4096);
        setDrive (0);
    }
    void setParams (const float* v) override
    {
        type = (int) std::lround (v[pType]); cut = v[pCut]; res = v[pRes];
        if (std::abs (v[pDrive] - lastDrive) >= .004f) setDrive (v[pDrive]);
        const double fr = std::min (20.0 * std::pow (1000.0, cut), sr * .45);
        fS.set (fr);
        const double q = type <= 2 ? res * 24 : type == 5 ? .7 + res * 6 : .5 + res * res * 20;
        qS.set (q);
    }
    void process (float* L, float* R, int n, const ProcCtx&) override
    {
        // waveshaper (2x oversampled), then two biquads, then make-up gain
        float* ch[2] = { L, R };
        juce::dsp::AudioBlock<float> blk (ch, 2, (size_t) n);
        auto up = os.processSamplesUp (blk);
        for (size_t c = 0; c < 2; ++c)
        {
            float* d = up.getChannelPointer (c);
            for (size_t i = 0; i < up.getNumSamples(); ++i) { const float x = clampv (d[i], -1.f, 1.f); d[i] = (float) (std::tanh (k * x) / tk); }
        }
        os.processSamplesDown (blk);
        const double dt = n / sr;
        const double f = fS.step (dt, .015), q = qS.step (dt, .015);
        static const WAType T1[6] = { WAType::lowpass, WAType::lowpass, WAType::highpass, WAType::bandpass, WAType::notch, WAType::peaking };
        static const bool AP2[6] = { true, false, false, true, true, true };
        static const WAType T2[6] = { WAType::allpass, WAType::lowpass, WAType::highpass, WAType::allpass, WAType::allpass, WAType::allpass };
        const int t = clampv (type, 0, 5);
        const BqC c1 = waCoefs (T1[t], f, q, t == 5 ? 6 + res * 18 : 0, sr);
        const BqC c2 = waCoefs (T2[t], f, AP2[t] ? .5 : -3, 0, sr);
        for (int c = 0; c < 2; ++c) { f1[c].c = c1; f2[c].c = c2; }
        for (int i = 0; i < n; ++i)
        {
            L[i] = f2[0].run (f1[0].run (L[i])) * mk;
            R[i] = f2[1].run (f1[1].run (R[i])) * mk;
        }
    }
private:
    void setDrive (float d)
    {
        lastDrive = d; k = 1 + d * 24; tk = std::tanh (k);
        const double kk = k, tkk = tk;
        mk = (float) (driveMk ([=] (double x) { return std::tanh (kk * x) / tkk; }) * .9);
    }
    double sr; int pType, pCut, pRes, pDrive;
    int type = 1; float cut = 1, res = .25, lastDrive = -1;
    double k = 1, tk = 1; float mk = 1;
    Smooth fS, qS; Bq f1[2], f2[2];
    juce::dsp::Oversampling<float> os;
};

// ===================================================================== Drive (index.html MODS.drive)
class DriveMod final : public Module
{
public:
    DriveMod (const ModSpec& s, double sr_) : sr (sr_), os (2, 2, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, false, false)
    {
        pMode = s.idx ("mode"); pAmt = s.idx ("amt"); pBits = s.idx ("bits"); pOut = s.idx ("out");
        os.initProcessing (4096);
    }
    void setParams (const float* v) override
    {
        const int m = (int) std::lround (v[pMode]); const float a = v[pAmt], b = v[pBits];
        if (m != mode || std::abs (a - amt) > .0005f || std::abs (b - bits) > .005f)
        {
            mode = m; amt = a; bits = b;
            mk = (float) driveMk ([this] (double x) { return shape (x); });
        }
        outS.set (v[pOut] * mk);
    }
    double shape (double x) const
    {
        x = clampv (x, -1.0, 1.0); // WaveShaper curves only cover -1..1
        if (mode == 0) { const double k = 1 + amt * 30; return std::tanh (k * x) / std::tanh (k); }
        if (mode == 1) { const double k = 1 + amt * 20; return clampv (k * x, -1.0, 1.0); }
        if (mode == 2) { const double k = 1 + amt * 8; return std::sin (x * k * PI / 2); }
        const double Lv = std::pow (2.0, bits) / 2, k = 1 + amt * 3;
        return std::round (clampv (x * k, -1.0, 1.0) * Lv) / Lv;
    }
    void process (float* L, float* R, int n, const ProcCtx&) override
    {
        float* ch[2] = { L, R };
        juce::dsp::AudioBlock<float> blk (ch, 2, (size_t) n);
        auto up = os.processSamplesUp (blk);
        for (size_t c = 0; c < 2; ++c)
        {
            float* d = up.getChannelPointer (c);
            for (size_t i = 0; i < up.getNumSamples(); ++i) d[i] = (float) shape (d[i]);
        }
        os.processSamplesDown (blk);
        const double g0 = outS.v, g1 = outS.step (n / sr, .02);
        for (int i = 0; i < n; ++i) { const float g = (float) (g0 + (g1 - g0) * (i + 1) / n); L[i] *= g; R[i] *= g; }
    }
private:
    double sr; int pMode, pAmt, pBits, pOut;
    int mode = -1; float amt = -1, bits = -1, mk = 1;
    Smooth outS;
    juce::dsp::Oversampling<float> os;
};

// ===================================================================== Tape delay (index.html MODS.delay)
class TapeDelayMod final : public Module
{
public:
    TapeDelayMod (const ModSpec& s, double sr_) : sr (sr_)
    {
        pTime = s.idx ("time"); pFb = s.idx ("fb"); pTone = s.idx ("tone"); pWow = s.idx ("wow"); pSat = s.idx ("sat");
        for (auto& d : dl) d.init ((int) (sr * 5) + 8);
    }
    void setParams (const float* v) override
    {
        timeIdx = (int) std::lround (v[pTime]);
        fbS.set (v[pFb]); lpS.set (700 * std::pow (2.0, v[pTone] * 4.6)); wowS.set (v[pWow] * .004);
        if (std::abs (v[pSat] - sat) > .004f) { sat = v[pSat]; k = 1 + sat * 5; }
    }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        const double dt = n / sr;
        dS.set (std::min (4.5, divBeats (timeIdx) * 60 / c.bpm));
        const double d = dS.step (dt, .05), fb = fbS.step (dt, .02), lpf = lpS.step (dt, .02), wow = wowS.step (dt, .05);
        const BqC lc = waCoefs (WAType::lowpass, lpf, -3, 0, sr), hc = waCoefs (WAType::highpass, 140, -3, 0, sr);
        for (int ch = 0; ch < 2; ++ch) { lp[ch].c = lc; hp[ch].c = hc; }
        float* io[2] = { L, R };
        for (int i = 0; i < n; ++i)
        {
            lfoPh += .65 / sr; if (lfoPh >= 1) lfoPh -= 1;
            const double delaySamples = std::max (1.0, (d + std::sin (TAU * lfoPh) * wow) * sr);
            for (int ch = 0; ch < 2; ++ch)
            {
                auto& line = dl[ch];
                const float r = line.readFrac (line.w, delaySamples);
                const float shp = (float) (std::tanh (k * clampv (r, -1.f, 1.f)) / k);
                const float y = hp[ch].run (lp[ch].run (shp));
                line.push (io[ch][i] + (float) fb * y);
                io[ch][i] = y;
            }
        }
    }
private:
    double sr; int pTime, pFb, pTone, pWow, pSat;
    int timeIdx = 5; float sat = -1; double k = 1, lfoPh = 0;
    Smooth dS, fbS, lpS, wowS; Bq lp[2], hp[2];
    DelayLine dl[2];
};

// ===================================================================== Split (SplitProc)
static const float SPAN[6] = { 0, -.8f, .8f, -.42f, .46f, -.12f }, STF[6] = { 0, .55f, .8f, .3f, 1, .15f }, SDF[6] = { 0, .5f, .3f, .9f, .7f, 1 }, SDT[6] = { 0, -1, 1, -.55f, .6f, -.25f };
class SplitMod final : public Module
{
public:
    SplitMod (const ModSpec& s, double sr_) : sr (sr_)
    {
        pi[0] = s.idx ("copies"); pi[1] = s.idx ("spread"); pi[2] = s.idx ("depth"); pi[3] = s.idx ("offset"); pi[4] = s.idx ("div"); pi[5] = s.idx ("detune");
        const float d0[6] = { 1, .85f, .4f, 22, .6f, 0 };
        for (int i = 0; i < 6; ++i) { p[i] = sm[i] = d0[i]; }
        L = 1 << 15; for (auto& b : buf) b.assign ((size_t) L, 0.f);
        W = (int) std::floor (sr * .04); k = 1 - std::exp (-1000.0 / (sr * 30));
        for (int i = 0; i < 6; ++i) for (int j = 0; j < 3; ++j) apf[i * 3 + j] = 180.f * (float) std::pow (2.0, ((i * 7 + j * 3) % 10) / 10.0 * 6);
    }
    void setParams (const float* v) override { for (int i = 0; i < 6; ++i) p[i] = v[pi[i]]; }
    float rd (const std::vector<float>& b, double d) const { const double r = w - d; const int i0 = (int) std::floor (r); const float f = (float) (r - i0); const int a = pmodi (i0, L); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % L)] * f; }
    void process (float* Lb, float* Rb, int n, const ProcCtx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            for (int q = 0; q < 6; ++q) sm[q] += (p[q] - sm[q]) * k;
            const double copies = sm[0], spread = sm[1], depth = sm[2], offset = sm[3], div = sm[4], detune = sm[5];
            const float l = Lb[i], r = Rb[i]; buf[0][(size_t) w] = l; buf[1][(size_t) w] = r;
            double gains[6], tot = 0;
            for (int c = 0; c < 6; ++c) { const double a = clampv (copies - c, 0.0, 1.0), g = a * (1 - SDF[c] * depth * .55); gains[c] = g; tot += g * g; }
            const double norm = 1.0 / std::sqrt (std::max (tot, 1e-3));
            double oL = 0, oR = 0;
            for (int c = 0; c < 6; ++c)
            {
                const double g = gains[c] * norm; if (g < 1e-5 && c) continue;
                const double dist = SDF[c] * depth; const double d = (STF[c] * offset / 1000.0 + dist * .006) * sr + 1;
                const double cents = SDT[c] * detune, ratio = std::pow (2.0, cents / 1200);
                double vl, vr;
                if (std::abs (cents) < .01) { vl = rd (buf[0], d); vr = rd (buf[1], d); }
                else
                {
                    double ph2 = ph[c] + (1 - ratio) / W; ph2 -= std::floor (ph2); ph[c] = (float) ph2;
                    const double p2 = std::fmod (ph2 + .5, 1.0); const double g1 = std::pow (std::sin (PI * ph2), 2), g2 = 1 - g1;
                    vl = rd (buf[0], d + ph2 * W) * g1 + rd (buf[0], d + p2 * W) * g2;
                    vr = rd (buf[1], d + ph2 * W) * g1 + rd (buf[1], d + p2 * W) * g2;
                }
                if (c == 0) { oL += vl * g; oR += vr * g; continue; }
                double v = (vl + vr) * .5;
                for (int j = 0; j < 3; ++j)
                {
                    const int q = c * 3 + j; const double t = std::tan (PI * std::min ((double) apf[q] * (.5 + div), sr * .45) / sr), a = (t - 1) / (t + 1);
                    const double y = a * v + x1[q] - a * y1[q]; x1[q] = (float) v; y1[q] = (float) y; v = v * (1 - div * .8) + y * div * .8;
                }
                const double fc = std::min (20000 * std::pow (.1, dist), sr * .45); lp[c] = (float) (lp[c] + (v - lp[c]) * (1 - std::exp (-TAU * fc / sr))); v = lp[c];
                const double pan = SPAN[c] * spread, ang = (pan + 1) * PI / 4;
                oL += v * std::cos (ang) * g * 1.41; oR += v * std::sin (ang) * g * 1.41;
            }
            Lb[i] = (float) oL; Rb[i] = (float) oR;
            w = (w + 1) % L;
        }
    }
private:
    double sr; int pi[6]; double p[6], sm[6]; double k; // plain JS numbers (double) in the prototype
    int L, w = 0, W; std::vector<float> buf[2];
    float ph[6] {}, lp[6] {}, x1[18] {}, y1[18] {}, apf[18] {}; // Float32Arrays in the prototype
};

// ===================================================================== Beat repeat (RepeatProc)
class RepeatMod final : public Module
{
public:
    RepeatMod (const ModSpec& s, double sr_) : sr (sr_)
    {
        pOn = s.idx ("on"); pDiv = s.idx ("div"); pGate = s.idx ("gate"); pDrift = s.idx ("drift"); pDecay = s.idx ("decay");
        L = (int) std::floor (sr * 8); for (auto& b : buf) b.assign ((size_t) L, 0.f);
        kMix = kms (5, sr);
    }
    void setParams (const float* v) override { on = v[pOn]; div = divBeats ((int) std::lround (v[pDiv])); gate = v[pGate]; drift = v[pDrift]; decay = v[pDecay]; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const double spb = 60 / c.bpm;
        for (int i = 0; i < n; ++i)
        {
            const double beat = c.beatAt (i);
            const long long cell = (long long) std::floor (beat / div);
            const float l = Lb[i], r = Rb[i];
            if (! (rep && idx > 0)) { buf[0][(size_t) w] = l; buf[1][(size_t) w] = r; }
            if (cell != lastCell)
            {
                lastCell = cell;
                if (on > .5f) { if (! rep) { rep = true; start = w; idx = 0; } else idx++; slice = std::max (64.0, std::round (div * spb * sr)); ph = 0; }
                else rep = false;
            }
            mixG += ((rep ? 1.f : 0.f) - mixG) * kMix;
            float wl = 0, wr = 0;
            if (mixG > 1e-4f)
            {
                const double rate = std::pow (2.0, drift * idx / 12.0);
                const double pos = std::fmod (ph * rate, slice);
                const double gl = gate * slice;
                const double env = pos < gl ? std::min ({ 1.0, pos / 48, (gl - pos) / 96 }) : 0;
                const float g = (float) (std::pow (decay, idx) * std::max (0.0, env));
                const double rp = start + pos; const double fl = std::floor (rp); const float fr = (float) (rp - fl);
                const int a = pmodi ((int) fl, L), b2 = (a + 1) % L;
                wl = (buf[0][(size_t) a] * (1 - fr) + buf[0][(size_t) b2] * fr) * g;
                wr = (buf[1][(size_t) a] * (1 - fr) + buf[1][(size_t) b2] * fr) * g;
            }
            ph++;
            Lb[i] = l * (1 - mixG) + wl * mixG;
            Rb[i] = r * (1 - mixG) + wr * mixG;
            if (! (rep && idx > 0)) w = (w + 1) % L;
        }
    }
private:
    double sr; int pOn, pDiv, pGate, pDrift, pDecay;
    float on = 0, gate = 1, drift = 0, decay = 1; double div = .25;
    int L, w = 0; std::vector<float> buf[2];
    float kMix, mixG = 0; bool rep = false; int start = 0, idx = 0; double slice = 1, ph = 0; long long lastCell = LLONG_MIN;
};

// ===================================================================== Tempo glitch (GlitchProc)
class GlitchMod final : public Module
{
public:
    GlitchMod (const ModSpec& s, double sr_) : sr (sr_)
    {
        pMode = s.idx ("mode"); pOn = s.idx ("on"); pLen = s.idx ("len"); pDiv = s.idx ("div"); pChance = s.idx ("chance"); pRev = s.idx ("rev"); pTime = s.idx ("time"); pSeed = s.idx ("seed");
        L = (int) std::floor (sr * 20); for (auto& b : buf) b.assign ((size_t) L, 0.f);
        k = kms (6, sr);
    }
    void setParams (const float* v) override
    {
        static const double LENS[5] = { 1, 2, 4, 8, 16 };
        mode = (int) std::lround (v[pMode]); on = v[pOn]; len = LENS[clampv ((int) std::lround (v[pLen]), 0, 4)];
        div = divBeats ((int) std::lround (v[pDiv])); chance = v[pChance]; rev = v[pRev]; time = v[pTime]; seed = v[pSeed];
    }
    double rnd (double nn) const { const double x = std::sin ((nn + seed * 1013) * 12.9898) * 43758.5453; return x - std::floor (x); }
    float rd (const std::vector<float>& b, double pos) const { const double fl = std::floor (pos); const float f = (float) (pos - fl); const int a = pmodi ((int) (long long) fl, L); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % L)] * f; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const double spb = 60 / c.bpm, Ls = len * spb * sr, sl = std::max (64.0, div * spb * sr);
        for (int i = 0; i < n; ++i)
        {
            const float l = Lb[i], r = Rb[i]; const bool engaged = on > .5f;
            buf[0][(size_t) w] = l; buf[1][(size_t) w] = r;
            float wl = l, wr = r, tgt = engaged ? 1.f : 0.f;
            if (mode == 0) { const double pos = w - Ls; wl = rd (buf[0], pos); wr = rd (buf[1], pos); }
            else if (mode == 1 || mode == 3)
            {
                const double beat = c.beatAt (i); const long long cl = (long long) std::floor (beat / div); const double ph = (beat / div - (double) cl) * sl;
                if (cl != cell)
                {
                    cell = cl; cellStart = w;
                    const int nS = std::max (1, (int) std::lround (len / div)); const double roll = rnd ((double) cl);
                    if (mode == 1) { active = roll < chance; src = (int) std::floor (rnd ((double) cl + .5) * nS); revNow = rnd ((double) cl + .25) < rev; }
                    else { active = roll < chance; revNow = true; }
                }
                if (active)
                {
                    double pos;
                    if (mode == 1) { const double base = cellStart - Ls + src * sl; pos = revNow ? base + sl - ph : base + ph; }
                    else pos = cellStart - ph;
                    const float env = (float) std::min ({ 1.0, ph / 96, (sl - ph) / 96 });
                    wl = rd (buf[0], pos) * env; wr = rd (buf[1], pos) * env;
                }
                else tgt = 0;
            }
            else
            {
                const double T = std::max (.05, time * spb);
                if (engaged && ! stopping) { stopping = true; rp = w; rate = 1; }
                if (stopping)
                {
                    rate = engaged ? std::max (0.0, rate - 1 / (T * sr)) : std::min (1.0, rate + 2 / (T * sr));
                    rp += rate;
                    wl = rd (buf[0], rp - 1); wr = rd (buf[1], rp - 1);
                    tgt = (engaged || rate < 1) ? 1.f : 0.f;
                    if (! engaged && rate >= 1 && g < .01f) stopping = false;
                }
                else tgt = 0;
            }
            g += (tgt - g) * k;
            Lb[i] = l * (1 - g) + wl * g; Rb[i] = r * (1 - g) + wr * g;
            w = (w + 1) % L;
        }
    }
private:
    double sr; int pMode, pOn, pLen, pDiv, pChance, pRev, pTime, pSeed;
    int mode = 0; float on = 0, chance = .7f, rev = .2f, time = 1; double len = 4, div = .25, seed = 1;
    int L, w = 0; std::vector<float> buf[2];
    float g = 0, k; long long cell = LLONG_MIN; int src = 0, cellStart = 0; bool active = false, revNow = false;
    double rate = 1, rp = 0; bool stopping = false;
};

// ===================================================================== Step sequencer gate (GateProc)
class GateMod final : public Module
{
public:
    GateMod (const ModSpec& s, double sr_) : sr (sr_)
    {
        pRate = s.idx ("rate"); pDepth = s.idx ("depth"); pSmooth = s.idx ("smooth");
        const float d[16] = { 1, .15f, .7f, .15f, 1, .15f, .45f, .9f, 1, .15f, .7f, .15f, 1, .6f, .3f, .8f };
        setSteps (d, 16);
    }
    void setParams (const float* v) override { div = divBeats ((int) std::lround (v[pRate])); depth = v[pDepth]; smooth = v[pSmooth]; }
    void setSteps (const float* st, int n) override { nSteps = clampv (n, 1, 64); for (int i = 0; i < nSteps; ++i) steps[i] = st[i]; }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        const float cc = (float) std::exp (-1 / (sr * (.001 + smooth * .06)));
        for (int i = 0; i < n; ++i)
        {
            const long long st = (long long) std::floor (c.beatAt (i) / div); const int ix = (int) (((st % nSteps) + nSteps) % nSteps);
            g = g * cc + steps[ix] * (1 - cc);
            const float gain = 1 - depth * (1 - g);
            L[i] *= gain; R[i] *= gain;
        }
    }
private:
    double sr; int pRate, pDepth, pSmooth;
    double div = .25; float depth = .8f, smooth = .1f, g = 1; float steps[64] {}; int nSteps = 16;
};

// ===================================================================== LFO-driven effects (ModBase)
static double lfoShapeFx (int shape, double ph, double env)
{
    const double f = ph - std::floor (ph);
    switch (shape)
    {
        case 0: return std::sin (TAU * f);
        case 1: return 1 - 4 * std::abs (f - .5);
        case 2: return 2 * f - 1;
        case 3: return 1 - 2 * f;
        case 4: { const double nn = std::floor (ph); auto hsh = [] (double x) { const double y = std::sin (x * 12.9898 + 78.233) * 43758.5453; return (y - std::floor (y)) * 2 - 1; };
                  const double a = hsh (nn), b = hsh (nn + 1), u = (1 - std::cos (PI * f)) / 2; return a + (b - a) * u; }
        default: return std::min (1.0, env * 6) * 2 - 1;
    }
}
struct ModBase : public Module
{
    explicit ModBase (double sr_) : sr (sr_) { kA = kms (2, sr); kR = kms (50, sr); }
    double basePhase (int i, const ProcCtx& c)
    {
        if (sync > 0) return c.beatAt (i) / SYNCB[clampv (sync, 1, 7)];
        ph += rate / sr; return ph;
    }
    void follow (float x) { const float a = std::abs (x); envF += (a - envF) * (a > envF ? kA : kR); }
    float dampK (double d) const { return (float) (1 - std::exp (-TAU * (500 + 18000 * (1 - d) * (1 - d)) / sr)); }
    void readLfo (const float* v, int pRate, int pSync, int pShape, int pStereo)
    {
        rate = rateHz (v[pRate]); sync = (int) std::lround (v[pSync]); shape = (int) std::lround (v[pShape]); stereo = v[pStereo];
    }
    double sr, ph = 0, rate = .25; int sync = 0, shape = 0; float stereo = .25f, envF = 0, kA, kR;
};

class FlangerMod final : public ModBase
{
public:
    FlangerMod (const ModSpec& s, double sr_) : ModBase (sr_)
    {
        pMode = s.idx ("mode"); pC = s.idx ("center"); pD = s.idx ("depth"); pFb = s.idx ("fb"); pDamp = s.idx ("damp"); pDrv = s.idx ("drive");
        pRate = s.idx ("rate"); pSync = s.idx ("sync"); pShape = s.idx ("shape"); pSt = s.idx ("stereo");
        L = 8192; for (auto& b : buf) b.assign ((size_t) L, 0.f); kS = kms (25, sr);
    }
    void setParams (const float* v) override
    {
        mode = (int) std::lround (v[pMode]); center = v[pC]; depth = v[pD]; fb = v[pFb]; damp = v[pDamp]; drive = v[pDrv];
        readLfo (v, pRate, pSync, pShape, pSt);
    }
    float rd (const std::vector<float>& b, double ms) const { const double r = w - std::max (.02, ms) * sr / 1000; const double fl = std::floor (r); const float f = (float) (r - fl); const int a = pmodi ((int) fl, L); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % L)] * f; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const float dk = dampK (damp), dr = 1 + drive * 5;
        float* io[2] = { Lb, Rb };
        for (int i = 0; i < n; ++i)
        {
            const double ph0 = basePhase (i, c); follow (Lb[i]);
            smC += (center - smC) * kS; smD += (depth - smD) * kS; smFb += (fb - smFb) * kS;
            const double C = smC, Dp = smD; const float FB = smFb;
            float outs[2];
            for (int ch = 0; ch < 2; ++ch)
            {
                const float x = io[ch][i]; auto& b = buf[ch]; const double ph = ph0 + ch * stereo * .5;
                float wet, dry = x;
                if (mode <= 1)
                {
                    const double l = lfoShapeFx (shape, ph, envF);
                    if (mode == 0) wet = rd (b, C + Dp * (l * .5 + .5));
                    else { const double fixed = C + Dp * .5; dry = rd (b, fixed); wet = rd (b, fixed + Dp * .5 * l); }
                }
                else
                {
                    wet = 0;
                    for (int kk = 0; kk < 2; ++kk)
                    {
                        const double sp = (ph + kk * .5) - std::floor (ph + kk * .5); const float ww = (float) std::pow (std::sin (PI * sp), 2);
                        wet += rd (b, C + Dp * (mode == 2 ? 1 - sp : sp)) * ww;
                    }
                }
                lp[ch] += (wet - lp[ch]) * dk;
                b[(size_t) w] = x + FB * std::tanh (lp[ch] * dr) / dr;
                outs[ch] = .75f * (dry + wet) * (1 - std::abs (FB) * .3f);
            }
            Lb[i] = outs[0]; Rb[i] = outs[1];
            w = (w + 1) % L;
        }
    }
private:
    int pMode, pC, pD, pFb, pDamp, pDrv, pRate, pSync, pShape, pSt;
    int mode = 0; float center = 1, depth = 3, fb = .5f, damp = .3f, drive = 0;
    float smC = 1, smD = 3, smFb = .5f, kS; int L, w = 0; std::vector<float> buf[2]; float lp[2] {};
};

class PhaserMod final : public ModBase
{
public:
    PhaserMod (const ModSpec& s, double sr_) : ModBase (sr_)
    {
        pMode = s.idx ("mode"); pStages = s.idx ("stages"); pC = s.idx ("center"); pRange = s.idx ("range"); pSpread = s.idx ("spread"); pFb = s.idx ("fb");
        pRate = s.idx ("rate"); pSync = s.idx ("sync"); pShape = s.idx ("shape"); pSt = s.idx ("stereo");
        kS = kms (25, sr);
    }
    void setParams (const float* v) override
    {
        static const int ST[7] = { 2, 4, 6, 8, 12, 16, 24 };
        mode = (int) std::lround (v[pMode]); stages = ST[clampv ((int) std::lround (v[pStages]), 0, 6)];
        center = v[pC]; range = v[pRange]; spread = v[pSpread]; fb = v[pFb];
        readLfo (v, pRate, pSync, pShape, pSt);
    }
    void coefs (int ch, double pos, int bank, int nst)
    {
        const double fc = 50 * std::pow (160.0, smC);
        for (int i = 0; i < nst; ++i)
        {
            const double f = std::min (sr * .45, std::max (20.0, fc * std::pow (2.0, smR * .5 * pos + spread * (nst > 1 ? (double) i / (nst - 1) - .5 : 0))));
            const double t = std::tan (PI * f / sr); st[ch].a[bank * 24 + i] = (float) ((t - 1) / (t + 1));
        }
    }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const int S = clampv (stages, 1, 24), banks = mode == 0 ? 1 : 2;
        float* io[2] = { Lb, Rb };
        for (int i = 0; i < n; ++i)
        {
            const double ph0 = basePhase (i, c); follow (Lb[i]);
            smC += (center - smC) * kS; smR += (range - smR) * kS; smFb += (fb - smFb) * kS;
            float outs[2];
            for (int ch = 0; ch < 2; ++ch)
            {
                auto& s = st[ch]; const double ph = ph0 + ch * stereo * .5; const float x = io[ch][i];
                float wts[2] = { 1, 0 };
                if ((cnt & 15) == 0)
                {
                    if (mode == 0) coefs (ch, lfoShapeFx (shape, ph, envF), 0, S);
                    else for (int b = 0; b < 2; ++b) { const double sp = (ph + b * .5) - std::floor (ph + b * .5); coefs (ch, (mode == 1 ? sp : 1 - sp) * 2 - 1, b, S); }
                }
                if (mode) for (int b = 0; b < 2; ++b) { const double sp = (ph + b * .5) - std::floor (ph + b * .5); wts[b] = (float) std::pow (std::sin (PI * sp), 2); }
                const float vin = x + smFb * s.fb; float ap = 0;
                for (int b = 0; b < banks; ++b)
                {
                    float vv = vin;
                    for (int kk = 0; kk < S; ++kk) { const int j = b * 24 + kk; const float a = s.a[j], y = a * vv + s.x1[j] - a * s.y1[j]; s.x1[j] = vv; s.y1[j] = y; vv = y; }
                    ap += vv * wts[b];
                }
                s.fb = std::tanh (ap);
                outs[ch] = .72f * (x + ap) * (1 - std::abs (smFb) * .25f);
            }
            Lb[i] = outs[0]; Rb[i] = outs[1];
            ++cnt;
        }
    }
private:
    int pMode, pStages, pC, pRange, pSpread, pFb, pRate, pSync, pShape, pSt;
    int mode = 0, stages = 8; float center = .45f, range = 3, spread = 0, fb = .4f;
    float smC = .45f, smR = 3, smFb = .4f, kS; unsigned cnt = 0;
    struct St { float x1[48] {}, y1[48] {}, a[48] {}; float fb = 0; } st[2];
};

class CombMod final : public ModBase
{
public:
    CombMod (const ModSpec& s, double sr_) : ModBase (sr_)
    {
        pMode = s.idx ("mode"); pFb = s.idx ("fb"); pDamp = s.idx ("damp"); pSpread = s.idx ("spread"); pSweep = s.idx ("sweep"); pDrv = s.idx ("drive");
        pRate = s.idx ("rate"); pSync = s.idx ("sync"); pShape = s.idx ("shape"); pSt = s.idx ("stereo");
        L = 8192; for (auto& c : buf) for (auto& b : c) b.assign ((size_t) L, 0.f); for (auto& b : xb) b.assign ((size_t) L, 0.f);
        kS = kms (30, sr); dcR = (float) (1 - TAU * 10 / sr);
    }
    void setParams (const float* v) override
    {
        mode = (int) std::lround (v[pMode]); fb = v[pFb]; damp = v[pDamp]; spread = v[pSpread]; sweep = v[pSweep]; drive = v[pDrv];
        readLfo (v, pRate, pSync, pShape, pSt);
    }
    void setTune (double pc_, const double* chord3, double root_) override { pc = pc_; for (int i = 0; i < 3; ++i) chord[i] = chord3[i]; root = root_; }
    float rd (const std::vector<float>& b, double d) const { const double r = w - d; const double fl = std::floor (r); const float f = (float) (r - fl); const int a = pmodi ((int) fl, L); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % L)] * f; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const float dk = dampK (damp), dr = 1 + drive * 6; const int nc = mode == 3 ? 3 : 1;
        float* io[2] = { Lb, Rb };
        for (int i = 0; i < n; ++i)
        {
            const double ph0 = basePhase (i, c); follow (Lb[i]);
            smPc += (pc - smPc) * kS; smFb += (fb - smFb) * kS;
            const double g = mode == 2 ? -std::abs (smFb) : smFb, norm = std::sqrt (std::max (.02, 1 - g * g));
            float outs[2];
            for (int ch = 0; ch < 2; ++ch)
            {
                const float x = io[ch][i]; const double ph = ph0 + ch * stereo * .5, l = sweep ? lfoShapeFx (shape, ph, envF) : 0;
                xb[ch][(size_t) w] = x;
                double y = 0;
                for (int kk = 0; kk < nc; ++kk)
                {
                    const double cents = smPc + (nc > 1 ? chord[kk] : 0) + l * sweep * 100 + (ch ? .5 : -.5) * spread;
                    const double d = std::min ((double) L - 4, std::max (2.0, sr / (root * std::pow (2.0, cents / 1200))));
                    if (mode == 1) y += x + g * rd (xb[ch], d);
                    else { auto& b = buf[ch][kk]; const float vv = rd (b, d); lp[ch][kk] += (vv - lp[ch][kk]) * dk; const double yy = x + g * lp[ch][kk]; b[(size_t) w] = (float) yy; y += yy * norm; }
                }
                y /= nc;
                const float yo = (float) (std::tanh (y * dr * 1.9) / dr * (mode == 1 ? .6 : 1));
                const float dcy = yo - dcx[ch] + dcR * dcyS[ch]; dcx[ch] = yo; dcyS[ch] = dcy;
                outs[ch] = dcy;
            }
            Lb[i] = outs[0]; Rb[i] = outs[1];
            w = (w + 1) % L;
        }
    }
private:
    int pMode, pFb, pDamp, pSpread, pSweep, pDrv, pRate, pSync, pShape, pSt;
    int mode = 0; float fb = .85f, damp = .2f, spread = 8, sweep = 0, drive = .2f;
    double pc = 0, root = 293.66, chord[3] = { 0, 300, 700 }, smPc = 0; double smFb = .85;
    float kS, dcR, dcx[2] {}, dcyS[2] {};
    int L, w = 0; std::vector<float> buf[2][3], xb[2]; float lp[2][3] {};
};

// ===================================================================== Resonator bank (ResoProc)
class ResoMod final : public Module
{
public:
    ResoMod (const ModSpec& s, double sr_) : sr (sr_) { pDrive = s.idx ("drive"); }
    void setParams (const float* v) override { drive = v[pDrive]; }
    void setResonators (const float (*list)[3], int n) override
    {
        nr = 0;
        for (int i = 0; i < n && nr < 48; ++i)
        {
            const double f = list[i][0], g = list[i][1], t = list[i][2];
            if (! (f > 20 && f < sr * .45)) continue;
            const double rr = std::exp (-6.91 / (std::max (.02, t) * sr)), ww = TAU * f / sr;
            R[nr++] = { (float) (-2 * rr * std::cos (ww)), (float) (rr * rr), (float) ((1 - rr * rr) * .5 * g) };
        }
    }
    void process (float* L, float* Rb, int n, const ProcCtx&) override
    {
        const float dr = 1 + drive * 6, sq = std::sqrt (dr);
        float* io[2] = { L, Rb };
        for (int c = 0; c < 2; ++c)
        {
            float* y = io[c]; float* st = state[c];
            for (int i = 0; i < n; ++i)
            {
                const float xi = std::tanh (y[i] * dr) / sq; float s = 0;
                for (int k = 0; k < nr; ++k) { const auto& q = R[k]; const float y1 = st[k * 2], y2 = st[k * 2 + 1], v = q.b0 * xi - q.a1 * y1 - q.a2 * y2; st[k * 2 + 1] = y1; st[k * 2] = v; s += v; }
                y[i] = std::tanh (s * 3) * .6f;
            }
        }
    }
private:
    double sr; int pDrive; float drive = .3f;
    struct Res { float a1, a2, b0; } R[48] {}; int nr = 0; float state[2][96] {};
};

// ===================================================================== Two-source ring / cross FM / reshape (XmodProc)
class XmodMod final : public Module
{
public:
    enum Kind { ring, fm, shape };
    XmodMod (const ModSpec& s, double sr_, Kind k) : sr (sr_), kind (k)
    {
        pMode = s.idx ("mode"); pAmt = s.idx ("amt"); pGain = s.idx ("gain"); pTone = s.idx ("tone"); pDepth = s.idx ("depth"); pFb = s.idx ("fb"); pDrive = s.idx ("drive");
        L = 8192; for (int c = 0; c < 2; ++c) { bm[c].assign ((size_t) L, 0.f); bs[c].assign ((size_t) L, 0.f); }
        kA = kms (2, sr); kR = kms (35, sr); kP = kms (80, sr); kS = kms (20, sr);
    }
    void setParams (const float* v) override
    {
        mode = (int) std::lround (v[pMode]); amt = v[pAmt]; gain = v[pGain]; tone = v[pTone];
        if (pDepth >= 0) depth = v[pDepth]; if (pFb >= 0) fb = v[pFb]; if (pDrive >= 0) drive = v[pDrive];
    }
    float rd (const std::vector<float>& b, int ww, double d) const { const double r = ww - d; const double fl = std::floor (r); const float f = (float) (r - fl); const int a = pmodi ((int) fl, L); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % L)] * f; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        const float ta = (float) (1 - std::exp (-TAU * std::min (20 * std::pow (1000.0, tone), sr * .45) / sr));
        float* io[2] = { Lb, Rb }; const float* sc[2] = { c.srcL, c.srcR };
        for (int ch = 0; ch < 2; ++ch)
        {
            float* y = io[ch]; const float* s = sc[ch];
            for (int i = 0; i < n; ++i)
            {
                const float xs = y[i];
                if (ch == 0) { smAmt += (amt - smAmt) * kS; smGain += (gain - smGain) * kS; smDepth += (depth - smDepth) * kS; }
                const float sa = smAmt, sg = smGain, sd = smDepth; // channel 1 sees the end-of-block values, as in the prototype
                lp[ch] += ((s ? s[i] * sg : 0.f) - lp[ch]) * ta;
                const float ss = lp[ch];
                sp[ch] += (ss * ss - sp[ch]) * kP;
                float r = 0;
                if (kind == ring)
                {
                    const float nn = 1.f / (std::sqrt (sp[ch]) * 1.41f + .02f), u = clampv (ss * nn, -1.f, 1.f);
                    r = mode == 0 ? xs * u * 1.3f : mode == 1 ? xs * (.5f + .5f * u) * 1.25f : xs * std::abs (u) * 1.8f;
                }
                else if (kind == fm)
                {
                    const int ww = wpos[ch]; const double maxD = sd * .008 * sr + 2;
                    bm[ch][(size_t) ww] = xs + fo[ch] * fb; bs[ch][(size_t) ww] = ss + fs[ch] * fb;
                    const float mS = clampv (ss, -1.f, 1.f), mX = clampv (xs * 2, -1.f, 1.f);
                    const float a = rd (bm[ch], ww, maxD * (1 + mS) + 1), b = rd (bs[ch], ww, maxD * (1 + mX) + 1);
                    fo[ch] = a; fs[ch] = b;
                    r = mode == 0 ? a : mode == 1 ? b : (a + b) * .5f;
                    wpos[ch] = (ww + 1) % L;
                }
                else
                {
                    if (mode == 0)
                    {
                        const int cw = cwp[ch]; cyc[ch][cw] = ss; cwp[ch] = (cw + 1) % W;
                        pk[ch] = std::max (std::abs (ss), pk[ch] * .9999f);
                        const float u = (clampv (xs * (1 + drive * 6), -1.f, 1.f) * .5f + .5f) * (W - 2); const int i0 = (int) std::floor (u); const float f = u - i0;
                        const float a = cyc[ch][(cwp[ch] + i0) % W], b = cyc[ch][(cwp[ch] + i0 + 1) % W];
                        r = (a * (1 - f) + b * f) / (pk[ch] + 1e-4f) * .32f;
                    }
                    else if (mode == 1)
                    {
                        const float ax = std::abs (xs), as = std::abs (ss);
                        ex[ch] += (ax - ex[ch]) * (ax > ex[ch] ? kA : kR);
                        es[ch] += (as - es[ch]) * (as > es[ch] ? kA : kR);
                        r = xs * std::min (8.f, es[ch] / (ex[ch] + 1e-4f)) * (.6f + drive);
                        r = std::tanh (r);
                    }
                    else if (mode == 2) r = std::tanh (xs * (20 + drive * 200)) * std::abs (ss) * 1.2f;
                    else r = std::abs (xs) * (1 + drive) < std::abs (ss) ? xs * (1 + drive) : ss;
                }
                y[i] = xs * (1 - sa) + r * sa;
            }
        }
    }
private:
    double sr; Kind kind; int pMode, pAmt, pGain, pTone, pDepth, pFb, pDrive;
    int mode = 0; float amt = 1, gain = 1, tone = 1, depth = .3f, fb = 0, drive = .5f;
    int L; std::vector<float> bm[2], bs[2]; int wpos[2] {}; float lp[2] {}, fo[2] {}, fs[2] {};
    static constexpr int W = 1024; float cyc[2][W] {}; int cwp[2] {}; float pk[2] { 1e-3f, 1e-3f };
    float ex[2] {}, es[2] {}, sp[2] {}; float kA, kR, kP, kS;
    float smAmt = 1, smGain = 1, smDepth = .3f;
};

// ===================================================================== controller taps
class ThruMod final : public Module
{
public:
    void setParams (const float*) override {}
    void process (float*, float*, int, const ProcCtx&) override {}
};

// Envelope follower: audio passes through untouched; band-filtered copies of the slot input and of the
// source track fill 1024-sample buffers that the controller reads (prototype: analysers on f1/f2 and f3/f4)
class EnvFollowMod final : public Module
{
public:
    EnvFollowMod (const ModSpec& s, double sr_) : sr (sr_) { pBand = s.idx ("band"); setBand (0); }
    void setParams (const float* v) override { const int b = (int) std::lround (v[pBand]); if (b != band) setBand (b); }
    void setBand (int b)
    {
        band = b;
        static const double T[4][2] = { { 10, 22000 }, { 10, 250 }, { 250, 2500 }, { 2500, 22000 } };
        const int i = clampv (b, 0, 3);
        const BqC h = waCoefs (WAType::highpass, T[i][0], 1, 0, sr), l = waCoefs (WAType::lowpass, std::min (T[i][1], sr * .45), 1, 0, sr);
        for (int k = 0; k < 2; ++k) { hpf[k].c = h; lpf[k].c = l; }
    }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        for (int i = 0; i < n; ++i)
        {
            bufA[pos] = lpf[0].run (hpf[0].run ((L[i] + R[i]) * .5f));
            const float sv = c.srcL ? (c.srcL[i] + c.srcR[i]) * .5f : 0.f;
            bufS[pos] = lpf[1].run (hpf[1].run (sv));
            pos = (pos + 1) & 1023;
        }
    }
    float envLevel (bool rms, bool fromSource) override
    {
        const float* b = fromSource ? bufS : bufA; float pk = 0; double ss = 0;
        for (int i = 0; i < 1024; ++i) { pk = std::max (pk, std::abs (b[i])); ss += (double) b[i] * b[i]; }
        return rms ? (float) (std::sqrt (ss / 1024) * 1.414) : pk;
    }
private:
    double sr; int pBand, band = -1; Bq hpf[2], lpf[2];
    float bufA[1024] {}, bufS[1024] {}; int pos = 0;
};

// factory for this file's modules
Module::Ptr makeTimeModule (const ModSpec& s, double sr)
{
    const auto& t = s.type;
    if (t == "filter") return new FilterMod (s, sr);
    if (t == "drive") return new DriveMod (s, sr);
    if (t == "delay") return new TapeDelayMod (s, sr);
    if (t == "split") return new SplitMod (s, sr);
    if (t == "repeat") return new RepeatMod (s, sr);
    if (t == "glitch") return new GlitchMod (s, sr);
    if (t == "seq") return new GateMod (s, sr);
    if (t == "flanger") return new FlangerMod (s, sr);
    if (t == "phaser") return new PhaserMod (s, sr);
    if (t == "comb") return new CombMod (s, sr);
    if (t == "reso") return new ResoMod (s, sr);
    if (t == "ring") return new XmodMod (s, sr, XmodMod::ring);
    if (t == "xfm") return new XmodMod (s, sr, XmodMod::fm);
    if (t == "reshape") return new XmodMod (s, sr, XmodMod::shape);
    if (t == "envf") return new EnvFollowMod (s, sr);
    if (t == "none" || t == "lfo" || t == "midictl" || t == "rand") return new ThruMod();
    return nullptr;
}
} // namespace kd
