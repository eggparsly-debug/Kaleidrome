#include "Engine.h"
#include "../dsp/Tables.h"
#include <climits>
#include <cstring>

namespace kd
{
// ---------------------------------------------------------------- helpers
static const double CURVE_EXP = 2.6;
static inline float applyCurve (int cv, float x)
{
    switch (cv)
    {
        case 1: return (float) std::pow (x, CURVE_EXP);
        case 2: return (float) (1 - std::pow (1 - x, CURVE_EXP));
        case 3: return x * x * (3 - 2 * x);
        case 4: return std::min (1.f, std::floor (x * 8) / 7);
        default: return x;
    }
}
static int euclidAt (int k, int n, int r, long long idx)
{
    k = clampv (k, 0, n);
    r = (int) (std::lround ((double) r) % n);
    // result = o.slice(n-r).concat(o.slice(0,n-r)) → element j = o[(j + n - r) % n]
    const int j = (int) (((idx % n) + n) % n);
    const int i = (j + n - r) % n;
    return (int) (std::floor ((i + 1.0) * k / n) - std::floor ((double) i * k / n));
}
static const double RMAT[6][7] = { { 1, 2, 3, 4, 5, 6, 0 }, { .5, 1, 1.2, 1.5, 2, 2.5, 3 }, { 1, 3.93, 9.54, 0, 0, 0, 0 }, { 1, 2.32, 4.25, 6.63, 0, 0, 0 }, { 1, 1.47, 1.98, 2.56, 3.19, 4.1, 0 }, { 1, 1.58, 2, 2.59, 3, 3.7, 4.4 } };
static const int RMATN[6] = { 6, 7, 3, 4, 6, 7 };
static const double CLOS[22] = { .06, .045, .055, .04, .06, .045, 0, 0, 0, .045, .035, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }; // by kConsNames index
static inline bool inConset (int c) { return c >= 0 && c <= 17; } // p b t d k g s z sh ch j f v th h m n ng
static double liqPos (const std::string& on) { if (on == "w") return 0; if (on == "y") return 4; if (on == "l") return 1.4; if (on == "r") return 1.7; return -1; }
static double locusPos (const std::string& on)
{
    static const std::map<std::string, double> L = { { "p", .4 }, { "b", .4 }, { "m", .4 }, { "f", .7 }, { "v", .7 }, { "t", 3.2 }, { "d", 3.2 }, { "n", 3.2 }, { "s", 3.2 }, { "z", 3.2 }, { "th", 3 }, { "sh", 3.4 }, { "ch", 3.4 }, { "j", 3.4 } };
    auto it = L.find (on); return it == L.end() ? -1 : it->second;
}
static int vowelIndex (char v) { const char* p = std::strchr (VPATH, v); return p && v ? (int) (p - VPATH) : -1; }

// ---------------------------------------------------------------- bundle & per-slot runtime
struct Engine::Bundle
{
    std::unique_ptr<EngineState> st;
    Module::Ptr mod[8], modR[8];
    bool fresh[8] {};
    int lat[8] {};
    int fftN = 2048;
};

struct Engine::SlotRT
{
    float eff[32] {}, effR[32] {};
    double wet = 0, dry = 1; bool gainInit = false;
    std::vector<float> dryL, dryR, alL, alR; int dw = 0, aw = 0;
    float cval[8] {};
    // controller states
    struct { double ph = 0, off = 0, out = 0, fadeT = 99; long long bar = LLONG_MIN; bool trig = false; } lfo;
    struct { double env = 0, hold = 0; } envf;
    struct { double o[7] {}; } mc;
    struct { long long k = LLONG_MIN; double val = .5, out = .5, walk = .5, chaos = .37, ph = 0; } rnd;
    // voicebox
    struct { double pos = 2, tgt = 2, fast = -1, sent = -9; long long lastK = LLONG_MIN, next = LLONG_MIN; int mk = INT_MIN; } vb;
    float resoLast[48][3] {}; int resoN = -1;
    void init()
    {
        dryL.assign (8192, 0.f); dryR.assign (8192, 0.f); alL.assign (8192, 0.f); alR.assign (8192, 0.f);
    }
    void reset()
    {
        std::fill (dryL.begin(), dryL.end(), 0.f); std::fill (dryR.begin(), dryR.end(), 0.f);
        std::fill (alL.begin(), alL.end(), 0.f); std::fill (alR.begin(), alR.end(), 0.f);
        lfo = {}; envf = {}; mc = {}; rnd = {}; vb = {}; resoN = -1; gainInit = false;
        for (auto& c : cval) c = 0;
    }
};

Engine::Engine()
{
    rt.reset (new SlotRT[8]);
    for (int i = 0; i < 8; ++i) rt[i].init();
    for (auto& m : macroOut) m = 0;
    for (auto& r : ctrlOut) for (auto& c : r) c = 0;
    for (auto& v : vowelPos) v = 2;
    for (auto& c : macroCell) c = LLONG_MIN;
    limBuf[0].assign (kLimLook, 0.f); limBuf[1].assign (kLimLook, 0.f);
}

Engine::~Engine()
{
    collectGarbage();
    delete pending.exchange (nullptr);
    delete cur_;
}

void Engine::prepare (double sampleRate, int maxBlock_)
{
    const bool srChanged = std::abs (sampleRate - sr) > .5;
    sr = sampleRate; maxBlock = maxBlock_;
    outGain.reset (sr, .03 * 3); // ~setTargetAtTime(τ=.03)
    for (auto& d : dc) d.c = waCoefs (WAType::highpass, 8, .5, 0, sr);
    if (srChanged || ! cur_) rebuild();
}

// ---------------------------------------------------------------- message thread
void Engine::setState (std::unique_ptr<EngineState> st)
{
    if (! st) return;
    const int fftN = fftSizeFor (quality.load());
    auto* b = new Bundle();
    b->fftN = fftN;
    int rack = 0;
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = st->slots[i];
        const bool stereo = s.stereo();
        const std::string key = s.type + (stereo ? "|st" : "") + ((s.type == "spectral" || s.type == "morph") ? "|" + std::to_string (fftN) : "") + "|" + std::to_string ((int) sr);
        if (key != heldKey[i] || ! heldMod[i])
        {
            heldMod[i] = makeModule (s.info->spec, sr, fftN);
            heldModR[i] = stereo ? makeModule (s.info->spec, sr, fftN) : nullptr;
            heldKey[i] = key; b->fresh[i] = true;
            keepAlive.add (heldMod[i]); if (heldModR[i]) keepAlive.add (heldModR[i]);
        }
        b->mod[i] = heldMod[i]; b->modR[i] = heldModR[i];
        b->lat[i] = heldMod[i] ? heldMod[i]->latency() : 0;
    }
    for (int i = 0; i < 8;)
    {
        int j = i + 1; while (j < 8 && st->slots[j].par) ++j;
        int mx = 0; for (int k = i; k < j; ++k) mx = std::max (mx, b->lat[k]);
        rack += mx; i = j;
    }
    reportedLatency = rack + kLimLook;
    lastState = std::make_unique<EngineState> (*st);
    b->st = std::move (st);
    delete pending.exchange (b);
    collectGarbage();
}

void Engine::rebuild()
{
    for (auto& k : heldKey) k.clear();
    if (lastState) setState (std::make_unique<EngineState> (*lastState));
    else
    {
        auto st = std::make_unique<EngineState>();
        for (auto& s : st->slots) { s.info = SpecTable::get().none(); s.type = "none"; s.vals.resize (s.info->spec.params.size()); for (size_t k = 0; k < s.vals.size(); ++k) s.vals[k].base = s.info->spec.params[k].def; }
        setState (std::move (st));
    }
}

void Engine::collectGarbage()
{
    int s1, n1, s2, n2;
    retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
    for (int i = 0; i < n1; ++i) delete retireBuf[s1 + i];
    for (int i = 0; i < n2; ++i) delete retireBuf[s2 + i];
    retireFifo.finishedRead (n1 + n2);
    // release modules nothing else references any more
    for (int i = keepAlive.size(); --i >= 0;)
        if (keepAlive.getObjectPointerUnchecked (i)->getReferenceCount() == 1) keepAlive.remove (i);
}

void Engine::injectMidi (const MidiMsg& m)
{
    int s1, n1, s2, n2; injFifo.prepareToWrite (1, s1, n1, s2, n2);
    if (n1) injBuf[s1] = m; else if (n2) injBuf[s2] = m;
    injFifo.finishedWrite (n1 + n2);
}
bool Engine::popUiMidi (MidiMsg& m)
{
    int s1, n1, s2, n2; uiFifo.prepareToRead (1, s1, n1, s2, n2);
    if (n1 + n2 == 0) return false;
    m = n1 ? uiBuf[s1] : uiBuf[s2]; uiFifo.finishedRead (1); return true;
}

// ---------------------------------------------------------------- audio thread
void Engine::swapIn (Bundle* b)
{
    if (cur_)
    {
        int s1, n1, s2, n2; retireFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1) retireBuf[s1] = cur_; else if (n2) retireBuf[s2] = cur_;
        // if the fifo were ever full we'd leak rather than free on the audio thread
        retireFifo.finishedWrite (n1 + n2);
    }
    const bool first = cur_ == nullptr;
    cur_ = b;
    for (int i = 0; i < 8; ++i)
        if (b->fresh[i])
        {
            const bool wasInit = rt[i].gainInit; const double w = rt[i].wet, d = rt[i].dry;
            rt[i].reset();
            if (wasInit) { rt[i].wet = w; rt[i].dry = d; rt[i].gainInit = true; } // no gain jump on module change
        }
    if (first || b->st->macroHasInit)
        for (int i = 0; i < 8; ++i) if (b->st->macroAuto[i]) macroVal[i] = b->st->macroInit[i];
    outGain.setTargetValue ((float) dbToGain (b->st->outDb));
    if (first) outGain.setCurrentAndTargetValue ((float) dbToGain (b->st->outDb));
}

float Engine::cur (int slot, PKey k) const
{
    const int ix = cur_->st->slots[slot].info->ix[k];
    return ix < 0 ? 0.f : rt[slot].eff[ix];
}

float Engine::srcVal (int code) const
{
    if (code < 0) return 0;
    if (code < 8) return macroVal[code];
    const int s = (code - kSrcBase) / 8, o = (code - kSrcBase) % 8;
    if (s < 0 || s >= 8 || ! cur_->st->slots[s].info->spec.ctrl) return 0;
    return rt[s].cval[o];
}

void Engine::handleMidi (const MidiMsg& m, bool fromHost)
{
    auto& M = midiState; const int ch = clampv ((int) m.ch, 1, 16);
    if (fromHost) // forward host MIDI to the editor's display (its own keyboard already shows what it plays)
    {
        int s1, n1, s2, n2; uiFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1) uiBuf[s1] = m; else if (n2) uiBuf[s2] = m;
        uiFifo.finishedWrite (n1 + n2);
    }
    const auto* st = cur_ ? cur_->st.get() : nullptr;
    auto chOk = [] (int f, int c) { return f == 0 || f == c; };
    if (m.type == 0 && m.b > 0)
    {
        M.held[ch][m.a] = { true, m.b, ++M.order };
        M.last[ch] = { true, m.a, m.b, ch }; M.last[0] = M.last[ch];
        if (! st) return;
        if (st->srcType == "synth" && st->synth.mode == 2 && chOk (st->synth.mch, ch))
        {
            const auto& S = st->synth;
            const double f = S.mapk ? 440 * std::pow (2.0, (st->scale.root - 69 + S.oct * 12) / 12.0 + st->scale.deg (m.a - 60) / 1200) : 440 * std::pow (2.0, (m.a - 69 + S.oct * 12 + 12) / 12.0);
            synthRelease (m.a);
            synthNote (f, m.b / 127.0, m.a, -1);
        }
        for (int i = 0; i < 8; ++i)
        {
            const auto& s = st->slots[i];
            if (s.type == "voice" && (int) cur (i, kTrig) == 2 && chOk ((int) cur (i, kMch), ch)) voiceAdvance (i, time);
            if (s.type == "lfo" && (int) cur (i, kRetrig) == 2 && chOk ((int) cur (i, kMch), ch)) rt[i].lfo.trig = true;
        }
    }
    else if (m.type == 0 || m.type == 1)
    {
        M.held[ch][m.a].on = false;
        if (! st) return;
        synthRelease (m.a);
        for (int i = 0; i < 8; ++i)
        {
            const auto& s = st->slots[i];
            if (s.type == "voice" && (int) cur (i, kTrig) == 2 && chOk ((int) cur (i, kMch), ch) && rt[i].vb.mk != INT_MIN)
            {
                const auto& stp = vbStep (i, rt[i].vb.mk);
                if (inConset (stp.co)) { VoiceEvent ev { time, stp.co, true }; cur_->mod[i]->addVoiceEvents (&ev, 1); if (cur_->modR[i]) cur_->modR[i]->addVoiceEvents (&ev, 1); }
            }
        }
    }
    else if (m.type == 2) { M.cc[ch][m.a] = m.b; M.cc[0][m.a] = m.b; }
    else if (m.type == 3) { M.bend[ch] = M.bend[0] = m.f; }
    else if (m.type == 4) { M.at[ch] = M.at[0] = m.f; }
}

// ---- voicebox language state (prototype vbInfo / vbWord / vbStep)
const VStep& Engine::vbStep (int i, long long k) const
{
    static const VStep EMPTY;
    const auto& s = cur_->st->slots[i];
    const double rate = (int) cur (i, kRate) == 1 ? .5 : .25; const int bar = (int) std::lround (4 / rate), mode = (int) cur (i, kMode);
    const int total = mode ? bar : bar * ((int) cur (i, kLen) + 1);
    if (! mode) { const int ix = (int) (((k % total) + total) % total); return ix < (int) s.vsteps.size() ? s.vsteps[(size_t) ix] : EMPTY; }
    if (s.words.empty()) return EMPTY;
    const long long barN = (long long) std::floor ((double) k / bar);
    const int nw = (int) s.words.size(); int wi;
    if (mode == 1) wi = (int) (((barN % nw) + nw) % nw);
    else { const double r = std::fmod (std::abs (std::sin (barN * 12.9898 + i * 7.13) * 43758.5453), 1.0); wi = (int) std::floor (r * nw); }
    const auto& tab = bar == 16 ? s.wordSteps16 : s.wordSteps8;
    auto it = tab.find (s.words[(size_t) clampv (wi, 0, nw - 1)]);
    if (it == tab.end() || it->second.empty()) return EMPTY;
    return it->second[(size_t) (((k % bar) + bar) % bar)];
}
void Engine::voiceAdvance (int i, double t)
{
    auto& vb = rt[i].vb;
    const double rate = (int) cur (i, kRate) == 1 ? .5 : .25; const int bar = (int) std::lround (4 / rate), mode = (int) cur (i, kMode);
    const int total = mode ? bar : bar * ((int) cur (i, kLen) + 1);
    long long k = vb.mk == INT_MIN ? -1 : vb.mk;
    for (int j = 0; j < total; ++j) { ++k; const auto& st = vbStep (i, k); if (st.v || st.on >= 0 || ! st.onName.empty()) break; }
    vb.mk = (int) k; vb.lastK = LLONG_MIN;
    const auto& st = vbStep (i, k);
    if (inConset (st.on)) { VoiceEvent ev { t, st.on, true }; cur_->mod[i]->addVoiceEvents (&ev, 1); if (cur_->modR[i]) cur_->modR[i]->addVoiceEvents (&ev, 1); }
}

// ---- once per 32-sample control block: the prototype's tick()
void Engine::controlTick (int m)
{
    const auto& S = *cur_->st;
    const double dt = m / sr, b = beat;
    // controllers
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = S.slots[i]; auto& r = rt[i];
        if (! s.info->spec.ctrl) continue;
        double raw[8] {}; int nOut = s.info->spec.outs;
        if (s.bypass) { for (auto& c : r.cval) c = 0; continue; }
        if (s.type == "lfo")
        {
            auto& st = r.lfo; const int sync = (int) cur (i, kSync); double ph;
            if (sync) ph = b / LSB[clampv (sync, 1, 14)]; else { st.ph += dt * rateHz (cur (i, kRate)); ph = st.ph; }
            const int rtg = (int) cur (i, kRetrig);
            if (rtg == 1) { const long long bar = (long long) std::floor (b / 4); if (bar != st.bar) { st.bar = bar; st.off = sync ? bar * 4 / LSB[clampv (sync, 1, 14)] : ph; st.fadeT = 0; } }
            if (rtg == 2 && st.trig) { st.trig = false; st.off = ph; st.fadeT = 0; }
            if (rtg == 0) st.off = 0;
            const double p = ph - st.off + cur (i, kPhase), f = p - std::floor (p), w = cur (i, kWidth);
            double v;
            switch ((int) cur (i, kShape))
            {
                case 0: v = .5 + .5 * std::sin (2 * PI * f); break;
                case 1: v = f < w ? f / w : 1 - (f - w) / (1 - w); break;
                case 2: v = f; break;
                case 3: v = 1 - f; break;
                case 4: v = f < .5 ? 1 : 0; break;
                case 5: v = f < w ? 1 : 0; break;
                case 6: { const double nn = std::floor (p), u = (1 - std::cos (PI * (p - nn))) / 2, a = h01 (nn * 1.7 + i + 1), bb = h01 ((nn + 1) * 1.7 + i + 1); v = a + (bb - a) * u; break; }
                case 7: v = h01 (std::floor (p) * 1.7 + i + 1); break;
                default:
                {
                    const auto& P = s.pts; v = P.empty() ? 0 : P.back().second;
                    for (size_t q = 1; q < P.size(); ++q) if (f <= P[q].first) { const auto& a = P[q - 1]; const auto& bb = P[q]; const double u = (f - a.first) / std::max (1e-6, (double) (bb.first - a.first)); v = a.second + (bb.second - a.second) * u; break; }
                }
            }
            const double tau = std::pow (cur (i, kSmooth), 2) * .5;
            st.out += (v - st.out) * (tau > 0 ? 1 - std::exp (-dt / tau) : 1); st.fadeT += dt;
            const double fd = cur (i, kFade);
            raw[0] = st.out * (fd > 0 ? std::min (1.0, st.fadeT / fd) : 1);
        }
        else if (s.type == "envf")
        {
            auto& st = r.envf;
            const float lev = cur_->mod[i]->envLevel ((int) cur (i, kDet) == 1, (int) cur (i, kSrc) == 1);
            const double db = 20 * std::log10 (lev + 1e-9) + cur (i, kSens);
            double x = clampv ((db + 60) / 60, 0.0, 1.0); const double thr = cur (i, kThr);
            x = thr < 1 ? std::max (0.0, (x - thr) / (1 - thr)) : 0;
            const double at = .5 + 300 * std::pow (cur (i, kAtt), 2), rl = 10 + 3000 * std::pow (cur (i, kRelt), 2);
            if (x >= st.env) { st.env += (x - st.env) * (1 - std::exp (-dt * 1000 / at)); st.hold = cur (i, kHold); }
            else if (st.hold > 0) st.hold -= dt * 1000;
            else st.env += (x - st.env) * (1 - std::exp (-dt * 1000 / rl));
            raw[0] = st.env;
        }
        else if (s.type == "midictl")
        {
            auto& st = r.mc; const int f = clampv ((int) cur (i, kMch), 0, 16); const auto& M = midiState; const auto& ln = M.last[f];
            bool held = false;
            for (int c = 1; c <= 16 && ! held; ++c) if (f == 0 || f == c) for (int nn = 0; nn < 128; ++nn) if (M.held[c][nn].on) { held = true; break; }
            const double klo = cur (i, kKlo), khi = cur (i, kKhi);
            const double t[7] = { M.cc[f][1] / 127.0, M.bend[f], ln.valid ? ln.vel / 127.0 : 0, ln.valid ? clampv ((ln.note - klo) / std::max (1.0, khi - klo), 0.0, 1.0) : 0, M.at[f], held ? 1.0 : 0.0, M.cc[f][clampv ((int) std::lround (cur (i, kCc)), 0, 127)] / 127.0 };
            const double tau = std::pow (cur (i, kSmooth), 2) * .4, k = tau > 0 ? 1 - std::exp (-dt / tau) : 1;
            for (int q = 0; q < 7; ++q) { st.o[q] += (t[q] - st.o[q]) * k; raw[q] = st.o[q]; }
        }
        else if (s.type == "rand")
        {
            auto& st = r.rnd; const int sync = (int) cur (i, kSync); long long k;
            if (sync) k = (long long) std::floor (b / LSB[clampv (sync, 1, 14)]); else { st.ph += dt * rateHz (cur (i, kRate)); k = (long long) std::floor (st.ph); }
            if (k != st.k)
            {
                st.k = k;
                static const int LOOPS[5] = { 0, 4, 8, 16, 32 };
                const int Lp = LOOPS[clampv ((int) cur (i, kLoop), 0, 4)];
                const long long idx = Lp ? ((k % Lp) + Lp) % Lp : k; const double seed = cur (i, kSeed);
                auto R = [&] (int jj) { return h01 ((double) idx * 7.13 + jj * 3.71 + seed * 101.3 + (Lp ? 0 : (i + 1) * 17.1) + 1); };
                if (Lp && idx == 0) { st.walk = .5; st.chaos = .31 + std::fmod (seed, 7.0) * .05; }
                if (R (0) <= cur (i, kChance))
                {
                    double u; const int mode = (int) cur (i, kMode);
                    if (mode <= 1) u = R (1);
                    else if (mode == 2) { st.walk += (R (1) * 2 - 1) * cur (i, kStep); if (st.walk < 0) st.walk = -st.walk; if (st.walk > 1) st.walk = 2 - st.walk; u = st.walk; }
                    else if (mode == 3) { const double g = std::sqrt (-2 * std::log (std::max (1e-6, R (1)))) * std::cos (2 * PI * R (2)); u = clampv (.5 + cur (i, kBias) * .5 + g * cur (i, kSpread) * .28, 0.0, 1.0); }
                    else if (mode == 4) { const int nl = (int) std::lround (cur (i, kLevels)); u = std::round (R (1) * (nl - 1)) / std::max (1, nl - 1); }
                    else { st.chaos = (3.57 + cur (i, kSpread) * .43) * st.chaos * (1 - st.chaos); u = st.chaos; }
                    st.val = cur (i, kLo) + u * (cur (i, kHi) - cur (i, kLo));
                }
            }
            const double sm = cur (i, kSmooth), stepS = sync ? LSB[clampv (sync, 1, 14)] * 60 / bpm : 1 / std::max (.01, rateHz (cur (i, kRate)));
            const double tau = (int) cur (i, kMode) == 1 ? std::max (.02, sm * stepS) : sm * sm * stepS * .5;
            st.out += (st.val - st.out) * (tau > 0 ? 1 - std::exp (-dt / tau) : 1);
            raw[0] = st.out;
        }
        const double a = cur (i, kAmt), rr = (int) cur (i, kRest) ? .5 : 0;
        for (int q = 0; q < nOut && q < 8; ++q) r.cval[q] = (float) clampv (rr + (raw[q] - rr) * a, 0.0, 1.0);
    }
    // macros: motions, controller drivers, sequencer drivers
    for (int q = 0; q < 8; ++q)
    {
        const int au = S.macroAuto[q];
        if (au >= kSrcBase) { macroVal[q] = srcVal (au); continue; }
        if (! au) continue; // manual: set from the host parameter in process()
        if (! playing) continue;
        if (au < 5) { static const double P[5] = { 0, 4, 8, 16, 32 }; const double ph = pmod (b / P[au], 1.0); macroVal[q] = (float) (.5 - .5 * std::cos (ph * PI * 2)); }
        else
        {
            const long long cell = (long long) std::floor (b);
            if (macroCell[q] != cell) { macroCell[q] = cell; macroTgt[q] = rng.next(); }
            macroVal[q] += (macroTgt[q] - macroVal[q]) * (float) (1 - std::pow (1 - .18, dt * 60));
        }
    }
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = S.slots[i]; if (s.type != "seq" || ! playing) continue;
        const int t = (int) cur (i, kTarget); if (t < 1 || t > 8) continue;
        const int pat = (int) cur (i, kPat);
        const long long k = (long long) std::floor (b / divBeats ((int) cur (i, kRate)));
        float val;
        if (pat) { const int nn = (int) std::lround (cur (i, kElen)); val = (float) euclidAt ((int) std::lround (cur (i, kHits)), std::max (2, nn), (int) cur (i, kRot), k); }
        else { const int nn = (int) s.steps.size(); val = nn ? s.steps[(size_t) (((k % nn) + nn) % nn)] : 0; }
        const double sm = cur (i, kSmooth);
        macroVal[t - 1] += (val - macroVal[t - 1]) * (float) (sm < .02 ? 1 : std::min (1.0, dt / (.004 + sm * .06)));
    }
    // voicebox: vowel paths, onsets, scheduled consonants
    double vOv[8]; for (auto& v : vOv) v = -1;
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = S.slots[i]; if (s.type != "voice") continue;
        auto& vb = rt[i].vb; auto* mod = cur_->mod[i].get(); auto* modR = cur_->modR[i].get();
        double onset; while (mod->popOnset (onset)) { if ((int) cur (i, kTrig) == 1) voiceAdvance (i, onset); }
        const int trg = (int) cur (i, kTrig);
        const double rate = (int) cur (i, kRate) == 1 ? .5 : .25;
        if (playing || trg)
        {
            const long long k = trg ? (vb.mk == INT_MIN ? 0 : vb.mk) : (long long) std::floor (b / rate);
            if (k != vb.lastK)
            {
                vb.lastK = k; const auto& st = vbStep (i, k);
                char f = 0; for (int j = 0; j < 64 && ! f; ++j) f = vbStep (i, k - j).v;
                if (f) vb.tgt = vowelIndex (f);
                const double lq = liqPos (st.onName), lc = locusPos (st.onName);
                if (lq >= 0) vb.pos = lq; else if (lc >= 0) vb.pos = vb.tgt + (lc - vb.tgt) * .55;
                if (! st.onName.empty()) vb.fast = time + .07;
            }
            const double gT = .01 + cur (i, kGlide) * .29;
            vb.pos += (vb.tgt - vb.pos) * (1 - std::exp (-dt / (vb.fast > time ? std::min (gT, .022) : gT)));
        }
        const int t = (int) cur (i, kTarget); int ti = -1;
        if (t == 0) { for (int q = 0; q < 8; ++q) if (S.slots[q].type == "formant") { ti = q; break; } }
        else if (t <= 8 && S.slots[t - 1].type == "formant") ti = t - 1;
        if (ti >= 0) vOv[ti] = vb.pos;
        vowelPos[i] = (float) vb.pos;
        if (! (std::abs (vb.pos - vb.sent) < .004))
        {
            vb.sent = vb.pos; float form[5][3];
            formantAt (ti >= 0 ? (int) cur (ti, kVoice) : (int) cur (i, kVoice), vb.pos, ti >= 0 ? cur (ti, kShift) : 0, form);
            mod->setForm (form); if (modR) modR->setForm (form);
        }
        // tempo-driven roll: schedule consonants up to 220 ms ahead (closures start early so releases land on the step)
        if (playing && ! trg)
        {
            const double spb = 60 / bpm, sd = rate * spb, clen = cur (i, kClen);
            long long k = vb.next; if (k == LLONG_MIN) k = (long long) std::ceil (b / rate - 1e-9);
            VoiceEvent ev[16]; int ne = 0;
            while (ne < 14)
            {
                const double tk = time + (k * rate - b) * spb; if (! (tk < time + .22)) break;
                const auto& st = vbStep (i, k);
                if (inConset (st.on)) ev[ne++] = { tk - CLOS[st.on] * clen, st.on, false };
                if (inConset (st.co)) ev[ne++] = { std::max (tk, tk + sd - .13 * clen), st.co, false };
                ++k;
            }
            vb.next = k;
            if (ne) { mod->addVoiceEvents (ev, ne); if (modR) modR->addVoiceEvents (ev, ne); }
        }
    }
    // arpeggiator notes, resonator tunings, step patterns, comb tuning follow scale and MIDI
    const double rootHz = S.scale.rootHz();
    auto heldSorted = [&] (int f, bool byOrder, int* out, int maxN) -> int
    {
        struct H { int note, order; } hs[128]; int nh = 0;
        for (int c = 1; c <= 16; ++c) if (f == 0 || f == c) for (int nn = 0; nn < 128; ++nn) if (midiState.held[c][nn].on && nh < 128) hs[nh++] = { nn, midiState.held[c][nn].order };
        std::sort (hs, hs + nh, [byOrder] (const H& a, const H& bb) { return byOrder ? a.order < bb.order : a.note < bb.note; });
        const int k = std::min (nh, maxN); for (int q = 0; q < k; ++q) out[q] = hs[q].note; return k;
    };
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = S.slots[i]; auto* mod = cur_->mod[i].get(); auto* modR = cur_->modR[i].get();
        if (s.type == "arp")
        {
            ArpNote nb[64]; int nn = 0; const int md = (int) cur (i, kMidi), f = (int) cur (i, kMch); int L;
            if (! md) { for (auto& x : s.notes) if (nn < 64) nb[nn++] = x; L = (int) cur (i, kLen) + 1; }
            else if (md == 3) { const auto& ln = midiState.last[clampv (f, 0, 16)]; const double tr = ln.valid ? (ln.note - S.scale.root) * 100.0 : 0; for (auto& x : s.notes) if (nn < 64) { nb[nn] = x; nb[nn].c += tr; ++nn; } L = (int) cur (i, kLen) + 1; }
            else { int notes[64]; const int k = heldSorted (f, md == 2, notes, 64); for (int q = 0; q < k; ++q) nb[nn++] = { q, (notes[q] - S.scale.root) * 100.0, 1 }; L = std::max (1, nn); }
            mod->setNotes (nb, nn, rootHz, L); if (modR) modR->setNotes (nb, nn, rootHz, L);
        }
        else if (s.type == "reso")
        {
            const auto& sc = S.scale; const int n = (int) sc.cents.size();
            double C[64]; int nc = 0; const int mode = (int) cur (i, kNotes);
            if (mode == 5) { int notes[64]; const int k = heldSorted ((int) cur (i, kMch), false, notes, 16); for (int q = 0; q < k; ++q) C[nc++] = (notes[q] - sc.root) * 100.0; }
            else if (mode == 4) { for (int q = 0; q < n && nc < 64; ++q) C[nc++] = sc.cents[(size_t) q]; }
            else { static const int D[4][4] = { { 0, -1, -1, -1 }, { 0, 4, -1, -1 }, { 0, 2, 4, -1 }, { 0, 2, 4, 6 } }; for (int q = 0; q < 4; ++q) if (D[mode][q] >= 0) C[nc++] = q == 0 ? 0 : sc.deg (D[mode][q]); }
            const int vo = (int) cur (i, kVoicing);
            if (vo) for (int q = 0; q < nc; ++q) C[q] += (q % 2) ? sc.period * vo : 0;
            const int mat = clampv ((int) cur (i, kMat), 0, 5); const double br = cur (i, kBright), dec = cur (i, kDecay), oct = cur (i, kOct);
            float list[48][3]; int nl = 0;
            for (int q = 0; q < nc; ++q)
            {
                const double f0 = rootHz * std::pow (2.0, (C[q] + oct * 1200) / 1200);
                for (int k = 0; k < RMATN[mat]; ++k)
                    if (nl < 48) { list[nl][0] = (float) (f0 * RMAT[mat][k]); list[nl][1] = (float) (1 / std::pow (k + 1.0, .3 + 1.5 * (1 - br)) / std::sqrt ((double) nc)); list[nl][2] = (float) (dec / (1 + k * (1 - br) * 1.5)); ++nl; }
            }
            bool same = nl == rt[i].resoN;
            for (int q = 0; q < nl && same; ++q) for (int z = 0; z < 3; ++z) if (std::abs (list[q][z] - rt[i].resoLast[q][z]) > 1e-4f * std::max (1.f, std::abs (list[q][z]))) { same = false; break; }
            if (! same) { rt[i].resoN = nl; std::memcpy (rt[i].resoLast, list, sizeof (float) * 3 * (size_t) nl); mod->setResonators (list, nl); if (modR) modR->setResonators (list, nl); }
        }
        else if (s.type == "seq")
        {
            float st[64]; int nn;
            if ((int) cur (i, kPat)) { nn = clampv ((int) std::lround (cur (i, kElen)), 2, 64); for (int q = 0; q < nn; ++q) st[q] = (float) euclidAt ((int) std::lround (cur (i, kHits)), nn, (int) cur (i, kRot), q); }
            else { nn = std::min (64, (int) s.steps.size()); for (int q = 0; q < nn; ++q) st[q] = s.steps[(size_t) q]; }
            if (nn) { mod->setSteps (st, nn); if (modR) modR->setSteps (st, nn); }
        }
        else if (s.type == "comb")
        {
            const auto& sc = S.scale; const int n = (int) sc.cents.size(); double pc = cur (i, kPitch) * 100, chord[3];
            const auto& ln = midiState.last[clampv ((int) cur (i, kMch), 0, 16)];
            if ((int) cur (i, kMidi) && ln.valid)
            {
                const double r = pmod ((ln.note - sc.root) * 100.0, sc.period); int d0 = 0; double bd = 1e9;
                for (int q = 0; q < n; ++q) { const double x = std::abs (sc.cents[(size_t) q] - r); if (x < bd) { bd = x; d0 = q; } }
                pc = (ln.note - sc.root) * 100.0; chord[0] = 0; chord[1] = sc.deg (d0 + 2) - sc.deg (d0); chord[2] = sc.deg (d0 + 4) - sc.deg (d0);
            }
            else
            {
                int d0 = 0; double bd = 1e9;
                for (int d = -4 * n; d <= 5 * n; ++d) { const double x = std::abs (sc.deg (d) - pc); if (x < bd) { bd = x; d0 = d; } }
                if ((int) cur (i, kSnap)) pc = sc.deg (d0);
                chord[0] = 0; chord[1] = sc.deg (d0 + 2) - sc.deg (d0); chord[2] = sc.deg (d0 + 4) - sc.deg (d0);
            }
            mod->setTune (pc, chord, rootHz); if (modR) modR->setTune (pc, chord, rootHz);
        }
    }
    // effective parameter values → modules
    for (int i = 0; i < 8; ++i)
    {
        const auto& s = S.slots[i]; auto& r = rt[i]; const auto& sp = s.info->spec;
        const int np = std::min ((int) sp.params.size(), 32);
        for (int k = 0; k < np; ++k)
        {
            const auto& p = sp.params[(size_t) k]; const auto& v = s.vals[(size_t) k];
            float e = v.base, eR = e;
            if (! p.sel && v.m >= 0)
            {
                const float R = p.max - p.min, mv = applyCurve (v.cv, clampv (srcVal (v.m), 0.f, 1.f)), M = v.d * R * (v.bi ? 2 * mv - 1 : mv);
                e = clampv (v.base + M, p.min, p.max); eR = v.st ? clampv (v.base - M, p.min, p.max) : e;
            }
            r.eff[k] = e; r.effR[k] = eR;
        }
        if ((s.type == "repeat" || s.type == "glitch") && (int) std::lround (r.eff[s.info->ix[kAuto]]) == 1)
        {
            const int on = s.info->ix[kOn];
            const long long cell = (long long) std::floor (b / .25);
            r.eff[on] = r.effR[on] = (playing && euclidAt ((int) std::lround (r.eff[s.info->ix[kHits]]), 16, (int) r.eff[s.info->ix[kRot]], cell)) ? 1.f : 0.f;
        }
        if (s.type == "formant" && vOv[i] >= 0) { const int vi = s.info->ix[kVowel]; r.eff[vi] = r.effR[vi] = (float) vOv[i]; }
        cur_->mod[i]->setParams (r.eff);
        if (cur_->modR[i]) cur_->modR[i]->setParams (r.effR);
    }
}

// ---- source synth (prototype synthVoice)
void Engine::synthNote (double freq, double vel, int key, double offAfter)
{
    const auto& sy = cur_->st->synth;
    SynthVoice* v = nullptr;
    for (auto& x : voices) if (! x.active) { v = &x; break; }
    if (! v) { v = &voices[0]; for (auto& x : voices) if (x.t > v->t) v = &x; }
    *v = SynthVoice();
    v->active = true; v->key = key; v->f = freq; v->peak = .22 * (vel < 0 ? 1 : .35 + .65 * vel);
    v->offAt = offAfter >= 0 ? offAfter : 1e18;
    v->lp.c = waCoefs (WAType::lowpass, std::min (20 * std::pow (1000.0, sy.cut), sr * .45), sy.res * 18, 0, sr);
}
void Engine::synthRelease (int key)
{
    for (auto& v : voices) if (v.active && v.key == key && v.relStart < 0) v.offAt = std::min (v.offAt, v.t);
}
void Engine::synthRender (float* L, float* R, int m)
{
    const auto& sy = cur_->st->synth;
    const double att = std::max (1e-4, (double) sy.att), rel = sy.rel, tauR = std::max (.005, rel / 4);
    for (auto& v : voices)
    {
        if (! v.active) continue;
        const double f1 = v.f * std::pow (2.0, -sy.detune * 10 / 1200), f2 = v.f * std::pow (2.0, sy.detune * 40 / 1200);
        const double d1 = f1 / sr, d2 = f2 / sr;
        auto blep = [] (double t, double dt) { if (t < dt) { t /= dt; return t + t - t * t - 1; } if (t > 1 - dt) { t = (t - 1) / dt; return t * t + t + t + 1; } return 0.0; };
        auto osc = [&] (int wave, double ph, double dtt)
        {
            switch (wave)
            {
                case 0: return 2 * ph - 1 - blep (ph, dtt);
                case 1: { double v2 = ph < .5 ? 1.0 : -1.0; v2 += blep (ph, dtt); v2 -= blep (pmod (ph + .5, 1.0), dtt); return v2; }
                case 2: return 4 * std::abs (ph - .5) - 1;
                default: return std::sin (TAU * ph);
            }
        };
        for (int i = 0; i < m; ++i)
        {
            if (v.relStart < 0 && v.t >= v.offAt) { v.relStart = std::max (v.t, att); v.stopAt = v.relStart + rel * 1.5 + .05; }
            double g;
            if (v.t < att) g = v.peak * v.t / att; else g = v.peak;
            if (v.relStart >= 0 && v.t >= v.relStart) { v.env = v.env == 0 ? g : v.env; v.env *= std::exp (-1 / (sr * tauR)); g = v.env; }
            else v.env = g;
            const double s = osc (sy.wave, v.ph1, d1) + osc (sy.wave2, v.ph2, d2);
            v.ph1 += d1; if (v.ph1 >= 1) v.ph1 -= 1; v.ph2 += d2; if (v.ph2 >= 1) v.ph2 -= 1;
            const float y = v.lp.run ((float) s) * (float) g;
            L[i] += y; R[i] += y;
            v.t += 1 / sr;
            if (v.t >= v.stopAt) { v.active = false; break; }
        }
    }
}

// ---- one slot: module (or a stereo pair), dry path delayed by the module's latency, mix and trim
void Engine::runSlot (int i, const float* inL, const float* inR, float* outL, float* outR, int m)
{
    auto& r = rt[i]; const auto& s = cur_->st->slots[i]; const int lat = cur_->lat[i];
    float* wL = scratch[i][0]; float* wR = scratch[i][1];
    std::copy (inL, inL + m, wL); std::copy (inR, inR + m, wR);
    if (s.info->spec.ctrl) { cur_->mod[i]->process (wL, wR, m, ProcCtx { sr, time, beat, bpm, playing, srcBufL, srcBufR, &cur_->st->scale }); std::copy (inL, inL + m, outL); std::copy (inR, inR + m, outR); return; }
    ProcCtx c { sr, time, beat, bpm, playing, srcBufL, srcBufR, &cur_->st->scale };
    if (cur_->modR[i])
    {
        float tL[64], tR[64]; std::copy (inL, inL + m, tL); std::copy (inR, inR + m, tR);
        cur_->mod[i]->process (wL, wR, m, c);
        cur_->modR[i]->process (tL, tR, m, c);
        std::copy (tR, tR + m, wR);
    }
    else cur_->mod[i]->process (wL, wR, m, c);
    const int mixI = s.info->ix[kMix], trimI = s.info->ix[kTrim];
    const double mx = s.bypass ? 0.0 : (mixI >= 0 ? r.eff[mixI] : 1.0), t = trimI >= 0 ? dbToGain (r.eff[trimI]) : 1.0;
    const bool ep = s.info->spec.ep;
    const double wgT = (ep ? std::sin (mx * PI / 2) : mx) * t, dgT = ep ? std::cos (mx * PI / 2) : 1 - mx;
    if (! r.gainInit) { r.wet = wgT; r.dry = dgT; r.gainInit = true; }
    const double k = 1 - std::exp (-1 / (sr * .02));
    const int L = (int) r.dryL.size();
    for (int q = 0; q < m; ++q)
    {
        r.dryL[(size_t) r.dw] = inL[q]; r.dryR[(size_t) r.dw] = inR[q];
        const int rd = pmodi (r.dw - lat, L);
        r.dw = (r.dw + 1) % L;
        r.wet += (wgT - r.wet) * k; r.dry += (dgT - r.dry) * k;
        outL[q] = (float) (r.dryL[(size_t) rd] * r.dry + wL[q] * r.wet);
        outR[q] = (float) (r.dryR[(size_t) rd] * r.dry + wR[q] * r.wet);
    }
}

void Engine::render (float* L, float* R, int m, const float* scL, const float* scR)
{
    const auto& S = *cur_->st;
    // source-track bus
    std::fill (srcBufL, srcBufL + m, 0.f); std::fill (srcBufR, srcBufR + m, 0.f);
    const auto& st = S.srcType;
    if (st == "synth") synthRender (srcBufL, srcBufR, m);
    else if (st == "self") { std::copy (L, L + m, srcBufL); std::copy (R, R + m, srcBufR); }
    else if ((st == "sidechain" || st == "demo" || st == "file") && scL) { std::copy (scL, scL + m, srcBufL); std::copy (scR ? scR : scL, (scR ? scR : scL) + m, srcBufR); }
    const float lvl = srcLevel.load();
    for (int q = 0; q < m; ++q) { srcBufL[q] *= lvl; srcBufR[q] *= lvl; ringSrc.push ((srcBufL[q] + srcBufR[q]) * .5f); }

    // rack: series, with "parallel" slots sharing the previous input and summed (shorter branches delayed)
    float aL[64], aR[64], oL[64], oR[64], sumL[64], sumR[64];
    std::copy (L, L + m, aL); std::copy (R, R + m, aR);
    for (int i = 0; i < 8;)
    {
        int j = i + 1; while (j < 8 && S.slots[j].par) ++j;
        if (j - i == 1)
        {
            runSlot (i, aL, aR, oL, oR, m);
            std::copy (oL, oL + m, aL); std::copy (oR, oR + m, aR);
            for (int q = 0; q < m; ++q) ringSlot[i].push ((oL[q] + oR[q]) * .5f);
        }
        else
        {
            int mx = 0; for (int k = i; k < j; ++k) mx = std::max (mx, cur_->lat[k]);
            std::fill (sumL, sumL + m, 0.f); std::fill (sumR, sumR + m, 0.f);
            for (int k = i; k < j; ++k)
            {
                runSlot (k, aL, aR, oL, oR, m);
                for (int q = 0; q < m; ++q) ringSlot[k].push ((oL[q] + oR[q]) * .5f);
                const int d = mx - cur_->lat[k]; auto& r = rt[k]; const int Ln = (int) r.alL.size();
                for (int q = 0; q < m; ++q)
                {
                    r.alL[(size_t) r.aw] = oL[q]; r.alR[(size_t) r.aw] = oR[q];
                    const int rd = pmodi (r.aw - d, Ln); r.aw = (r.aw + 1) % Ln;
                    sumL[q] += r.alL[(size_t) rd]; sumR[q] += r.alR[(size_t) rd];
                }
            }
            const float g = 1.f / (j - i);
            for (int q = 0; q < m; ++q) { aL[q] = sumL[q] * g; aR[q] = sumR[q] * g; }
        }
        i = j;
    }
    // master: source monitor, preset output level, DC blocker, limiter, mono check
    const bool mon = srcMonitor.load(), lim = limit.load(), mo = mono.load();
    const float thr = -1.f, makeup = (float) dbToGain (.57);
    // attack settles within the look-ahead window so peaks are caught before they leave; 120 ms release as in the prototype
    const float aCoef = (float) std::exp (-4.6 / kLimLook), rCoef = (float) std::exp (-1 / (sr * .12));
    for (int q = 0; q < m; ++q)
    {
        float l = aL[q] + (mon ? srcBufL[q] : 0.f), r = aR[q] + (mon ? srcBufR[q] : 0.f);
        const float g = outGain.getNextValue(); l *= g; r *= g;
        l = dc[0].run (l); r = dc[1].run (r);
        // look-ahead limiter (WebAudio DynamicsCompressor: −1 dB, 20:1, hard knee, 1 ms / 120 ms)
        const float pk = std::max (std::abs (l), std::abs (r));
        const float lvlDb = 20 * std::log10 (pk + 1e-9f);
        const float over = lvlDb - thr, want = over > 0 ? -(over - over / 20) : 0.f;
        limGainDb = want < limGainDb ? want + (limGainDb - want) * aCoef : want + (limGainDb - want) * rCoef;
        const float dl = limBuf[0][(size_t) limW], dr = limBuf[1][(size_t) limW];
        limBuf[0][(size_t) limW] = l; limBuf[1][(size_t) limW] = r; limW = (limW + 1) % kLimLook;
        float ol = dl, orr = dr;
        if (lim)
        {
            const float lg = (float) dbToGain (limGainDb) * makeup; ol *= lg; orr *= lg;
            ol = clampv (ol, -1.f, 1.f); orr = clampv (orr, -1.f, 1.f); // last-resort ceiling at 0 dBFS
        }
        if (mo) { const float mm = (ol + orr) * .5f; ol = orr = mm; }
        L[q] = ol; R[q] = orr;
        ringL.push (ol); ringR.push (orr);
    }
}

void Engine::process (float* L, float* R, int n, const float* scL, const float* scR,
                      const juce::MidiBuffer& midi, const HostInfo& host, const float* macroParams)
{
    if (auto* b = pending.exchange (nullptr)) swapIn (b);
    if (! cur_) return;
    const auto& S = *cur_->st;
    bpm = host.bpm > 1 ? host.bpm : 120;
    playing = host.hasPlayhead ? host.playing : true;
    double blockBeat = (host.hasPlayhead && host.playing && host.ppqValid) ? host.ppq : freeBeat;
    // jumps (loops, relocation): restart look-ahead scheduling
    if (std::abs (blockBeat - lastBlockBeat) > .05) for (int i = 0; i < 8; ++i) { rt[i].vb.next = LLONG_MIN; }
    // source synth: drone follows transport, pattern steps on the grid
    const bool synthOn = S.srcType == "synth";
    const bool wantDrone = synthOn && S.synth.mode == 0 && playing;
    if (wantDrone && ! droneOn)
    {
        int fifth = 0; double bd = 1e9; for (size_t q = 0; q < S.scale.cents.size(); ++q) { const double d = std::abs (S.scale.cents[q] - 702); if (d < bd) { bd = d; fifth = (int) q; } }
        auto deg = [&] (int d) { return 440 * std::pow (2.0, (S.scale.root - 69 + S.synth.oct * 12) / 12.0 + S.scale.deg (d) / 1200); };
        synthNote (deg (0), -1, 1000, -1); synthNote (deg (fifth), -1, 1001, -1); droneOn = true;
    }
    else if (! wantDrone && droneOn) { synthRelease (1000); synthRelease (1001); droneOn = false; }
    wasPlaying = playing;

    // injected (on-screen) MIDI first, then host MIDI per sub-block
    {
        int s1, n1, s2, n2; injFifo.prepareToRead (injFifo.getNumReady(), s1, n1, s2, n2);
        for (int i = 0; i < n1; ++i) handleMidi (injBuf[s1 + i], false);
        for (int i = 0; i < n2; ++i) handleMidi (injBuf[s2 + i], false);
        injFifo.finishedRead (n1 + n2);
    }
    auto it = midi.begin();
    for (int off = 0; off < n; off += 32)
    {
        const int m = std::min (32, n - off);
        beat = blockBeat + off * bpm / 60 / sr;
        for (; it != midi.end() && (*it).samplePosition < off + m; ++it)
        {
            const auto msg = (*it).getMessage(); MidiMsg mm {};
            mm.ch = (uint8_t) std::max (1, msg.getChannel());
            if (msg.isNoteOn()) { mm.type = 0; mm.a = (uint8_t) msg.getNoteNumber(); mm.b = msg.getVelocity(); }
            else if (msg.isNoteOff()) { mm.type = 1; mm.a = (uint8_t) msg.getNoteNumber(); }
            else if (msg.isController()) { mm.type = 2; mm.a = (uint8_t) msg.getControllerNumber(); mm.b = (uint8_t) msg.getControllerValue(); }
            else if (msg.isPitchWheel()) { mm.type = 3; mm.f = msg.getPitchWheelValue() / 16383.f; }
            else if (msg.isChannelPressure()) { mm.type = 4; mm.f = msg.getChannelPressureValue() / 127.f; }
            else continue;
            handleMidi (mm, true);
        }
        // pattern synth steps
        if (synthOn && S.synth.mode == 1 && playing && ! S.synth.pat.empty())
        {
            const double div = divBeats (S.synth.rate); const long long k = (long long) std::floor (beat / div);
            if (k != patCell)
            {
                patCell = k; const int np = (int) S.synth.pat.size(); const int d = S.synth.pat[(size_t) (((k % np) + np) % np)];
                if (d != -1000)
                {
                    const double f = 440 * std::pow (2.0, (S.scale.root - 69 + S.synth.oct * 12) / 12.0 + S.scale.deg (d) / 1200);
                    synthNote (f, -1, 2000 + (int) (k & 255), div * 60 / bpm * .8);
                }
            }
        }
        for (int q = 0; q < 8; ++q) if (! S.macroAuto[q]) macroVal[q] = macroParams[q];
        controlTick (m);
        render (L + off, R + off, m, scL ? scL + off : nullptr, scR ? scR + off : nullptr);
        time += m / sr;
    }
    lastBlockBeat = blockBeat + n * bpm / 60 / sr;
    freeBeat = lastBlockBeat;
    // display feed
    for (int q = 0; q < 8; ++q) macroOut[q].store (macroVal[q], std::memory_order_relaxed);
    for (int i = 0; i < 8; ++i) for (int o = 0; o < 8; ++o) ctrlOut[i][o].store (rt[i].cval[o], std::memory_order_relaxed);
    dispBeat = beat; dispBpm = bpm; dispPlaying = playing;
}
} // namespace kd
