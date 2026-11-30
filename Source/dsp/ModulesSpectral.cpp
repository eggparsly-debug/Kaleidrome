// Kaleidrome — STFT and vocal modules: spectral rack, spectral morph, voicebox, arpeggiator,
// formant filter (classic bank + spectral-vocal / vocal-tract engines). Ports of prototype/fx-worklet.js.
#include "ModulesInternal.h"

namespace kd
{
// per-channel STFT buffers used by most processors here
struct StftCh
{
    std::vector<float> inb, acc, ready; int hp = 0;
    void init (int N, int H) { inb.assign ((size_t) N, 0.f); acc.assign ((size_t) N, 0.f); ready.assign ((size_t) H, 0.f); hp = 0; }
};
static inline void shiftLeft (std::vector<float>& v, int H) { std::copy (v.begin() + H, v.end(), v.begin()); }
static inline void olaOut (StftCh& s, const float* re, const std::vector<float>& win, int N, int H, float g)
{
    for (int i = 0; i < N; ++i) s.acc[(size_t) i] += re[i] * win[(size_t) i] * g;
    for (int i = 0; i < H; ++i) s.ready[(size_t) i] = s.acc[(size_t) i];
    shiftLeft (s.acc, H); std::fill (s.acc.end() - H, s.acc.end(), 0.f);
}
static inline void mirror (float* re, float* im, int N) { for (int k = 1; k < N / 2; ++k) { re[N - k] = re[k]; im[N - k] = -im[k]; } }

// ===================================================================== Spectral rack (SpectralProc)
class SpectralMod final : public Module
{
public:
    SpectralMod (const ModSpec& s, double sr_, int N_) : sr (sr_), N (N_), H (N_ / 4), K (N_ / 2 + 1), F ((int) std::lround (200.0 * 512 / (N_ / 4))), fft (N_)
    {
        static const char* ids[] = { "freeze", "blur", "pitch", "snap", "shift", "sieve", "width", "dtime", "dmix", "fb", "tilt", "shInt", "shAmt" };
        for (int i = 0; i < 13; ++i) pi[i] = s.idx (ids[i]);
        win = hann (N); re.assign ((size_t) N, 0.f); im.assign ((size_t) N, 0.f);
        tM.assign ((size_t) K, 0.f); tF.assign ((size_t) K, 0.f); fbM.assign ((size_t) K, 0.f); fbF.assign ((size_t) K, 0.f);
        for (auto& c : ch) c.init (N, H, K, F);
    }
    int latency() const override { return N; }
    void setParams (const float* v) override
    {
        static const double SI[5] = { 12, 7, 5, 19, -12 };
        freeze = v[pi[0]]; blur = v[pi[1]]; pitch = v[pi[2]]; snap = (int) std::lround (v[pi[3]]); shift = v[pi[4]]; sieve = v[pi[5]]; width = v[pi[6]];
        dbeats = divBeats ((int) std::lround (v[pi[7]])); dmix = v[pi[8]]; fb = v[pi[9]]; tilt = v[pi[10]]; shInt = SI[clampv ((int) std::lround (v[pi[11]]), 0, 4)]; shAmt = v[pi[12]];
    }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        scale = c.scale; bpm = c.bpm;
        float* io[2] = { L, R };
        for (int cc = 0; cc < 2; ++cc)
        {
            float* y = io[cc]; auto& s = ch[cc];
            for (int i = 0; i < n; ++i)
            {
                s.st.inb[(size_t) (N - H + s.st.hp)] = y[i];
                y[i] = s.st.ready[(size_t) s.st.hp];
                if (++s.st.hp == H) { s.st.hp = 0; frame (s); }
            }
        }
    }
private:
    struct Ch
    {
        StftCh st; std::vector<float> lastPh, sumPh, mag, frq, zM, zF, bM, oM, oF, dM, dF; int dw = 0; float env = 0;
        void init (int N, int H, int K, int F)
        {
            st.init (N, H);
            for (auto* v : { &lastPh, &sumPh, &mag, &frq, &zM, &zF, &bM, &oM, &oF }) v->assign ((size_t) K, 0.f);
            dM.assign ((size_t) (F * K), 0.f); dF.assign ((size_t) (F * K), 0.f);
        }
    };
    double snapSemis (double semis) const
    {
        if (! scale) return semis;
        const double target = semis * 100; double best = 0, bd = 1e9;
        for (int o = -4; o <= 4; ++o) for (double v : scale->cents) { const double cc = o * scale->period + v, d = std::abs (cc - target); if (d < bd) { bd = d; best = cc; } }
        return best / 100;
    }
    void frame (Ch& s)
    {
        const double ex = TAU * H / N;
        for (int i = 0; i < N; ++i) { re[(size_t) i] = s.st.inb[(size_t) i] * win[(size_t) i]; im[(size_t) i] = 0; }
        shiftLeft (s.st.inb, H);
        fft.transform (re.data(), im.data(), false);
        const bool neutral = freeze < 0.01 && blur < 0.01 && std::abs (pitch) < 0.01 && ! (snap && std::abs (pitch) >= 0.01)
                             && std::abs (shift) < 0.5 && sieve < 0.01 && dmix < 0.002;
        auto& mag = s.mag; auto& frq = s.frq;
        for (int k = 0; k < K; ++k)
        {
            const double r = re[(size_t) k], q = im[(size_t) k];
            const double m = std::sqrt (r * r + q * q), ph = std::atan2 (q, r);
            const double d = wrapPhase (ph - s.lastPh[(size_t) k] - k * ex);
            s.lastPh[(size_t) k] = (float) ph; mag[(size_t) k] = (float) m; frq[(size_t) k] = (float) (k + d / ex);
            if (neutral) s.sumPh[(size_t) k] = (float) ph;
        }
        const float b = (float) (blur * 0.96);
        if (b > 0.001f) for (int k = 0; k < K; ++k) { s.bM[(size_t) k] = s.bM[(size_t) k] * b + mag[(size_t) k] * (1 - b); mag[(size_t) k] = s.bM[(size_t) k]; }
        else s.bM = mag;
        const float a = freeze;
        if (a < 0.5f) { s.zM = mag; s.zF = frq; }
        if (neutral)
        {
            const int wo = s.dw * K;
            std::copy (mag.begin(), mag.end(), s.dM.begin() + wo); std::copy (frq.begin(), frq.end(), s.dF.begin() + wo); s.dw = (s.dw + 1) % F;
            synthOut (s, true); return;
        }
        if (a > 0.001f) for (int k = 0; k < K; ++k)
        {
            mag[(size_t) k] = mag[(size_t) k] * (1 - a) + s.zM[(size_t) k] * a;
            if (a >= 0.5f) frq[(size_t) k] = s.zF[(size_t) k] + (rng.next() - 0.5f) * 0.12f;
        }
        if (sieve > 0.001f && scale)
        {
            const double P = scale->period, w = std::max (1.0, (double) width), rootHz = scale->rootHz();
            for (int k = 1; k < K; ++k)
            {
                const double f = std::abs (frq[(size_t) k]) * sr / N;
                if (f < 25) continue;
                double cc = 1200 * std::log2 (f / rootHz); cc = std::fmod (std::fmod (cc, P) + P, P);
                double dmin = 1e9;
                for (double cv : scale->cents) { double dd = std::abs (cc - cv); if (dd > P / 2) dd = P - dd; if (dd < dmin) dmin = dd; }
                const double g = std::exp (-(dmin / w) * (dmin / w));
                mag[(size_t) k] *= (float) (1 - sieve * (1 - g));
            }
        }
        double semis = pitch; if (snap) semis = snapSemis (semis);
        const double ratio = std::pow (2.0, semis / 12), sb = shift * N / sr;
        auto& oM = s.oM; auto& oF = s.oF;
        if (std::abs (ratio - 1) > 1e-4 || std::abs (sb) > 0.01)
        {
            std::fill (oM.begin(), oM.end(), 0.f); std::fill (oF.begin(), oF.end(), 0.f);
            const float comp = ratio > 1 ? (float) (std::sqrt (ratio) * 1.1) : 1.f;
            for (int k = 0; k < K; ++k)
            {
                const int nk = (int) std::lround (k * ratio + sb);
                if (nk > 0 && nk < K) { if (mag[(size_t) k] > oM[(size_t) nk]) oF[(size_t) nk] = (float) (frq[(size_t) k] * ratio + sb); oM[(size_t) nk] += mag[(size_t) k] * comp; }
            }
        }
        else { oM = mag; oF = frq; }
        float sumIn = 0; for (int k = 0; k < K; ++k) sumIn += oM[(size_t) k];
        // spectral delay with per-bin time tilt and shimmer in the feedback loop
        const double base = std::max (1.0, std::min ((double) F - 2, dbeats * 60 / bpm * sr / H));
        const int dw = s.dw;
        std::fill (fbM.begin(), fbM.end(), 0.f); std::fill (fbF.begin(), fbF.end(), 0.f);
        const double shR = std::pow (2.0, shInt / 12); const float sa = shAmt;
        for (int k = 0; k < K; ++k)
        {
            double dk = base * (1 + tilt * 0.9 * (2.0 * k / K - 1));
            const int dki = clampv ((int) std::lround (dk), 1, F - 1);
            const size_t ri = (size_t) (((dw - dki + F) % F) * K + k);
            const float dm = s.dM[ri], df = s.dF[ri];
            tM[(size_t) k] = dm; tF[(size_t) k] = df;
            if (sa < 1) { const float v = dm * (1 - sa); if (v > fbM[(size_t) k]) fbF[(size_t) k] = df; fbM[(size_t) k] += v; }
            if (sa > 0) { const int nk = (int) std::lround (k * shR); if (nk > 0 && nk < K) { const float v = dm * sa; if (v > fbM[(size_t) nk]) fbF[(size_t) nk] = (float) (df * shR); fbM[(size_t) nk] += v; } }
        }
        const float fbv = std::min (0.97f, fb); const int wo = dw * K;
        s.env = std::max (sumIn, s.env * 0.993f);
        float sumOut = 0;
        for (int k = 0; k < K; ++k)
        {
            const float a1 = oM[(size_t) k], a2 = fbv * fbM[(size_t) k];
            s.dM[(size_t) (wo + k)] = a1 + a2; s.dF[(size_t) (wo + k)] = a1 >= a2 ? oF[(size_t) k] : fbF[(size_t) k];
            sumOut += a1 + a2;
        }
        const float cap = 3 * s.env + 1e-9f;
        if (sumOut > cap) { const float g = cap / sumOut; for (int k = 0; k < K; ++k) s.dM[(size_t) (wo + k)] *= g; }
        s.dw = (dw + 1) % F;
        const float dmv = dmix;
        if (dmv > 0.002f) for (int k = 0; k < K; ++k)
        {
            const float v = tM[(size_t) k] * dmv;
            oM[(size_t) k] *= 1 - dmv * 0.5f;
            if (v > oM[(size_t) k]) oF[(size_t) k] = tF[(size_t) k];
            oM[(size_t) k] += v;
        }
        synthOut (s, false);
    }
    void synthOut (Ch& s, bool passthrough)
    {
        if (! passthrough)
        {
            const double ex = TAU * H / N;
            for (int k = 0; k < K; ++k)
            {
                double ph = s.sumPh[(size_t) k] + s.oF[(size_t) k] * ex; ph = std::fmod (ph, TAU); s.sumPh[(size_t) k] = (float) ph;
                const float m = s.oM[(size_t) k];
                const bool ok = std::isfinite (m);
                re[(size_t) k] = ok ? m * (float) std::cos (ph) : 0.f; im[(size_t) k] = ok ? m * (float) std::sin (ph) : 0.f;
            }
            im[0] = 0; im[(size_t) N / 2] = 0;
            mirror (re.data(), im.data(), N);
        }
        fft.transform (re.data(), im.data(), true);
        olaOut (s.st, re.data(), win, N, H, 2.f / 3);
    }

    double sr; int N, H, K, F; FFT fft; std::vector<float> win, re, im, tM, tF, fbM, fbF; Ch ch[2];
    int pi[13]; float freeze = 0, blur = 0, pitch = 0, shift = 0, sieve = 0, width = 25, dmix = 0, fb = .6f, tilt = .5f, shAmt = 0; int snap = 0; double dbeats = .75, shInt = 12, bpm = 120;
    const Scale* scale = nullptr; Rng rng { 12345 };
};

// ===================================================================== Spectral morph (MorphProc)
class MorphMod final : public Module
{
public:
    MorphMod (const ModSpec& s, double, int N_) : N (N_), H (N_ / 4), K (N_ / 2 + 1), fft (N_)
    {
        pMode = s.idx ("mode"); pMorph = s.idx ("morph"); pWidth = s.idx ("width"); pGain = s.idx ("gain");
        win = hann (N);
        for (auto* v : { &ra, &ia, &rs, &is }) v->assign ((size_t) N, 0.f);
        for (auto* v : { &ma, &ms, &ea, &es }) v->assign ((size_t) K, 0.f);
        ps.assign ((size_t) K + 1, 0.0);
        for (auto& c : ch) { c.a.assign ((size_t) N, 0.f); c.s.assign ((size_t) N, 0.f); c.acc.assign ((size_t) N, 0.f); c.ready.assign ((size_t) H, 0.f); }
    }
    int latency() const override { return N; }
    void setParams (const float* v) override { mode = (int) std::lround (v[pMode]); morph = v[pMorph]; width = v[pWidth]; gain = v[pGain]; }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        float* io[2] = { L, R }; const float* sc[2] = { c.srcL, c.srcR };
        for (int cc = 0; cc < 2; ++cc)
        {
            float* y = io[cc]; const float* s = sc[cc]; auto& st = ch[cc];
            for (int i = 0; i < n; ++i)
            {
                st.a[(size_t) (N - H + st.hp)] = y[i]; st.s[(size_t) (N - H + st.hp)] = s ? s[i] * gain : 0.f;
                y[i] = st.ready[(size_t) st.hp];
                if (++st.hp == H) { st.hp = 0; frame (st); }
            }
        }
    }
private:
    struct Ch { std::vector<float> a, s, acc, ready; int hp = 0; };
    void smooth (const std::vector<float>& src, std::vector<float>& dst, int w)
    {
        ps[0] = 0; for (int k = 0; k < K; ++k) ps[(size_t) k + 1] = ps[(size_t) k] + src[(size_t) k];
        for (int k = 0; k < K; ++k) { const int a = std::max (0, k - w), b = std::min (K, k + w + 1); dst[(size_t) k] = (float) ((ps[(size_t) b] - ps[(size_t) a]) / (b - a) + 1e-7); }
    }
    void frame (Ch& st)
    {
        for (int i = 0; i < N; ++i) { ra[(size_t) i] = st.a[(size_t) i] * win[(size_t) i]; ia[(size_t) i] = 0; rs[(size_t) i] = st.s[(size_t) i] * win[(size_t) i]; is[(size_t) i] = 0; }
        shiftLeft (st.a, H); shiftLeft (st.s, H);
        fft.transform (ra.data(), ia.data(), false); fft.transform (rs.data(), is.data(), false);
        for (int k = 0; k < K; ++k) { ma[(size_t) k] = std::hypot (ra[(size_t) k], ia[(size_t) k]); ms[(size_t) k] = std::hypot (rs[(size_t) k], is[(size_t) k]); }
        const float m = morph; const int w = 1 + (int) std::lround (width * 40);
        if (mode == 1 || mode == 2 || mode == 4) { smooth (ma, ea, w); smooth (ms, es, w); }
        double meanS = 0; if (mode == 4) { for (int k = 0; k < K; ++k) meanS += ms[(size_t) k]; meanS = meanS / K + 1e-7; }
        for (int k = 0; k < K; ++k)
        {
            const float A = ma[(size_t) k] + 1e-9f, S = ms[(size_t) k] + 1e-9f;
            float rr, ri;
            if (mode == 0)
            {
                const float mg = A * (1 - m) + S * m; const bool useS = S * m > A * (1 - m);
                const float cr = useS ? rs[(size_t) k] / S : ra[(size_t) k] / A, ci = useS ? is[(size_t) k] / S : ia[(size_t) k] / A;
                ra[(size_t) k] = mg * cr; ia[(size_t) k] = mg * ci; continue;
            }
            else if (mode == 1) { const float mg = A / ea[(size_t) k] * es[(size_t) k]; rr = ra[(size_t) k] / A * mg; ri = ia[(size_t) k] / A * mg; }
            else if (mode == 2) { const float mg = S / es[(size_t) k] * ea[(size_t) k]; rr = rs[(size_t) k] / S * mg; ri = is[(size_t) k] / S * mg; }
            else if (mode == 3) { if (S > A) { rr = rs[(size_t) k]; ri = is[(size_t) k]; } else { rr = ra[(size_t) k]; ri = ia[(size_t) k]; } }
            else if (mode == 4) { const float q = (float) (S / meanS), gt = std::min (1.f, q * q * .25f); rr = ra[(size_t) k] * gt; ri = ia[(size_t) k] * gt; }
            else { rr = rs[(size_t) k] / S * A; ri = is[(size_t) k] / S * A; }
            ra[(size_t) k] = ra[(size_t) k] * (1 - m) + rr * m; ia[(size_t) k] = ia[(size_t) k] * (1 - m) + ri * m;
        }
        ia[0] = 0; ia[(size_t) N / 2] = 0;
        mirror (ra.data(), ia.data(), N);
        fft.transform (ra.data(), ia.data(), true);
        for (int i = 0; i < N; ++i) st.acc[(size_t) i] += ra[(size_t) i] * win[(size_t) i] * (2.f / 3);
        for (int i = 0; i < H; ++i) st.ready[(size_t) i] = st.acc[(size_t) i];
        shiftLeft (st.acc, H); std::fill (st.acc.end() - H, st.acc.end(), 0.f);
    }
    int N, H, K; FFT fft; std::vector<float> win, ra, ia, rs, is, ma, ms, ea, es; std::vector<double> ps; Ch ch[2];
    int pMode, pMorph, pWidth, pGain; int mode = 0; float morph = .5f, width = .3f, gain = 1;
};

// ===================================================================== Voicebox (VoiceProc)
struct ConsDef { float cl = 0; int b = -1; float bd = 0, asp = 0, bl = 0; bool vb = false; int fr = -1; float fd = 0, fl = 0; bool vo = false; float hd = 0; int na = 0; float nd = 0; char lq = 0; float ld = 0; };
// burst / fricative templates: 0 s, 1 sh, 2 f, 3 th, 4 pB, 5 tB ; burst kind 6 = kB (velar, from F2)
const char* const kConsNames[] = { "p", "b", "t", "d", "k", "g", "s", "z", "sh", "ch", "j", "f", "v", "th", "h", "m", "n", "ng", "l", "r", "w", "y" };
int consIndex (const std::string& c) { for (int i = 0; i < 22; ++i) if (c == kConsNames[i]) return i; return -1; }
static const ConsDef& consDef (int i)
{
    static ConsDef D[22];
    static bool init = false;
    if (! init)
    {
        auto stop = [] (float cl, int b, float bd, float asp, float bl, bool vb) { ConsDef d; d.cl = cl; d.b = b; d.bd = bd; d.asp = asp; d.bl = bl; d.vb = vb; return d; };
        auto fric = [] (int fr, float fd, float fl, bool vo) { ConsDef d; d.fr = fr; d.fd = fd; d.fl = fl; d.vo = vo; return d; };
        D[0] = stop (.06f, 4, .012f, .055f, 1, false); D[1] = stop (.045f, 4, .008f, .008f, .55f, true);
        D[2] = stop (.055f, 5, .014f, .06f, 1.1f, false); D[3] = stop (.04f, 5, .009f, .01f, .6f, true);
        D[4] = stop (.06f, 6, .02f, .065f, 1, false); D[5] = stop (.045f, 6, .012f, .012f, .6f, true);
        D[6] = fric (0, .13f, 1, false); D[7] = fric (0, .11f, .55f, true); D[8] = fric (1, .14f, .95f, false);
        D[9] = stop (.045f, 5, .006f, 0, .6f, false); D[9].fr = 1; D[9].fd = .09f; D[9].fl = 1;
        D[10] = stop (.035f, 5, .005f, 0, .4f, true); D[10].fr = 1; D[10].fd = .07f; D[10].fl = .55f; D[10].vo = true;
        D[11] = fric (2, .12f, .4f, false); D[12] = fric (2, .09f, .3f, true); D[13] = fric (3, .1f, .35f, false);
        D[14].hd = .11f; D[15].na = 1000; D[15].nd = .09f; D[16].na = 1800; D[16].nd = .08f; D[17].na = 3200; D[17].nd = .1f;
        D[18].lq = 'l'; D[18].ld = .07f; D[19].lq = 'r'; D[19].ld = .09f; D[20].lq = 'w'; D[20].ld = .07f; D[21].lq = 'y'; D[21].ld = .06f;
        init = true;
    }
    return D[clampv (i, 0, 21)];
}
static double linDb (double db) { return std::pow (10.0, db / 20); }
static double tplAt (const std::vector<std::pair<double, double>>& t, double f)
{
    if (f <= t[0].first) return t[0].second;
    for (size_t i = 1; i < t.size(); ++i) if (f <= t[i].first)
    {
        const auto& a = t[i - 1]; const auto& b = t[i]; const double u = std::log (f / a.first) / std::log (b.first / a.first);
        return a.second + (b.second - a.second) * u;
    }
    return t.back().second;
}
static double bump (double f, double c, double oct) { const double d = std::log2 (std::max (f, 1.0) / c) / oct; return std::exp (-d * d); }
static double nasalDB (double f, double anti) { return -4 + 5 * bump (f, 270, .5) - (f > 450 ? 9 : 0) - (f > 3500 ? 18 : 0) - 26 * bump (f, anti, .22); }
static double liqDB (double f, char q)
{
    if (q == 'l') return -15 * bump (f, 2500, .18) + 3 * bump (f, 1500, .3);
    if (q == 'r') return -16 * bump (f, 2800, .22) + 6 * bump (f, 1600, .25);
    if (q == 'w') return f > 1100 ? -12 : 2 * bump (f, 400, .5);
    return 6 * bump (f, 2300, .3) - 7 * bump (f, 900, .4);
}

class VoiceMod final : public Module
{
public:
    VoiceMod (const ModSpec& s, double sr_) : sr (sr_), fft (512)
    {
        static const char* ids[] = { "breath", "cons", "clen", "duck", "tex", "trig", "tsens" };
        for (int i = 0; i < 7; ++i) pi[i] = s.idx (ids[i]);
        win = hann (N); re.assign (N, 0.f); im.assign (N, 0.f);
        fq.resize (K); for (int k = 0; k < K; ++k) fq[(size_t) k] = (float) (k * sr / N);
        const std::vector<std::pair<double, double>> TPL[6] = {
            { { 100, -50 }, { 1500, -38 }, { 2500, -24 }, { 3800, -6 }, { 4500, 0 }, { 6000, -4 }, { 7500, 0 }, { 11000, -5 }, { 20000, -18 } },
            { { 100, -45 }, { 1500, -28 }, { 2200, -10 }, { 3000, -2 }, { 3800, 0 }, { 4800, -3 }, { 6500, -12 }, { 10000, -26 }, { 20000, -36 } },
            { { 100, -32 }, { 600, -20 }, { 2000, -11 }, { 5000, -5 }, { 8000, 0 }, { 14000, -3 }, { 20000, -12 } },
            { { 100, -32 }, { 600, -22 }, { 2000, -13 }, { 5000, -6 }, { 8000, -2 }, { 13000, 0 }, { 20000, -9 } },
            { { 100, -14 }, { 400, -3 }, { 700, 0 }, { 1500, -6 }, { 3000, -12 }, { 6000, -20 }, { 20000, -30 } },
            { { 100, -32 }, { 500, -22 }, { 1500, -13 }, { 3000, -4 }, { 4500, 0 }, { 8000, 0 }, { 16000, -6 }, { 20000, -14 } } };
        for (int t = 0; t < 6; ++t) { tpl[t].resize (K); for (int k = 0; k < K; ++k) tpl[t][(size_t) k] = (float) linDb (tplAt (TPL[t], fq[(size_t) k])); }
        const double antis[3] = { 1000, 1800, 3200 };
        for (int a = 0; a < 3; ++a) { nas[a].resize (K); for (int k = 0; k < K; ++k) nas[a][(size_t) k] = (float) linDb (nasalDB (fq[(size_t) k], antis[a])); }
        const char lq[4] = { 'l', 'r', 'w', 'y' };
        for (int q = 0; q < 4; ++q) { liq[q].resize (K); for (int k = 0; k < K; ++k) liq[q][(size_t) k] = (float) linDb (liqDB (fq[(size_t) k], lq[q])); }
        formEnv.assign (K, 1.f); kB.assign (K, 0.f); rph.assign (K, 0.f); D.assign (K, 1.f); C.assign (K, 0.f);
        const float f0[5][3] = { { 650, 80, 1 }, { 1080, 90, .5f }, { 2650, 120, .45f }, { 2900, 130, .4f }, { 3250, 140, .08f } };
        setForm (f0);
        for (auto& c : ch) { c.st.init (N, H); c.held.assign (K, 0.f); c.sm.assign (K, 0.f); c.sb.assign (K, 0.f); c.mag.assign (K, 0.f); }
        kOf = kms (1, sr); kOs = kms (60, sr); kA = kms (1, sr); kR = relc (300, sr);
        vbA = (float) (1 - std::exp (-TAU * 250 / sr)); lat = N / sr;
        xin[0].assign (8192, 0.f); xin[1].assign (8192, 0.f);
    }
    int latency() const override { return 512; }
    void setParams (const float* v) override { breath = v[pi[0]]; cons = v[pi[1]]; clen = v[pi[2]]; duck = v[pi[3]]; tex = v[pi[4]]; trig = (int) std::lround (v[pi[5]]); tsens = v[pi[6]]; }
    void setForm (const float (*form)[3]) override
    {
        for (int j = 0; j < 5; ++j) for (int q = 0; q < 3; ++q) curForm[j][q] = form[j][q];
        float mx = 1e-9f;
        for (int k = 0; k < K; ++k)
        {
            float v = .05f;
            for (int j = 0; j < 5; ++j) { const float x = (fq[(size_t) k] - form[j][0]) / std::max (40.f, form[j][1]); v += form[j][2] / (1 + x * x); }
            formEnv[(size_t) k] = v; if (v > mx) mx = v;
        }
        for (int k = 0; k < K; ++k) formEnv[(size_t) k] = std::sqrt (formEnv[(size_t) k] / mx);
        F2 = std::min (3000.f, std::max (1500.f, form[1][0]));
        for (int k = 0; k < K; ++k) kB[(size_t) k] = (float) linDb (-22 + 22 * bump (fq[(size_t) k], F2, .28) + 6 * bump (fq[(size_t) k], F2 * 2.3, .2) * .5);
    }
    void addVoiceEvents (const VoiceEvent* ev, int n) override
    {
        for (int i = 0; i < n; ++i)
        {
            const ConsDef& d = consDef (ev[i].cons);
            if (nVoices < 32) voices[nVoices++] = { ev[i].t, ev[i].cons };
            if (d.cl > 0 && nPv < 16) mkPV (pv[nPv++], ev[i].t, ev[i].cons, ev[i].ncl);
        }
    }
    bool popOnset (double& t) override { if (onRead == onWrite) return false; t = onsets[onRead]; onRead = (onRead + 1) & 15; return true; }
    void process (float* L, float* R, int n, const ProcCtx& c) override
    {
        n = std::min (n, 8192);
        std::copy (L, L + n, xin[0].begin()); std::copy (R, R + n, xin[1].begin());
        float* io[2] = { L, R };
        for (int cc = 0; cc < 2; ++cc)
        {
            float* y = io[cc]; auto& s = ch[cc];
            for (int i = 0; i < n; ++i)
            {
                s.st.inb[(size_t) (N - H + s.st.hp)] = xin[cc][(size_t) i];
                y[i] = s.st.ready[(size_t) s.st.hp];
                if (++s.st.hp == H) { s.st.hp = 0; frame (s, cc, c.time + (i + 1) / sr); }
            }
        }
        stops (L, R, n, c.time);
        if (trig == 1)
        {
            const double thr = 1.4 + (1 - tsens) * 3;
            for (int i = 0; i < n; ++i)
            {
                const float a = xin[0][(size_t) i] * xin[0][(size_t) i]; of += (a - of) * kOf; os += (a - os) * kOs;
                const double t = c.time + i / sr;
                if (of > os * thr && of > 1e-5f && t - olast > .09) { olast = t; onsets[onWrite] = t; onWrite = (onWrite + 1) & 15; }
            }
        }
    }
private:
    static constexpr int N = 512, H = 128, K = 257;
    struct PV
    {
        double t = 0; int cons = 0; float cl = 0, bd = 0, asp = 0, end = 0; bool hasB = false, hasB2 = false, hasAsp = false; int nBlp = 0;
        Bq bb, bb2, blp[2]; float bg = 0, tau = 0, dbl = 0; Bq ab[5]; float aa[5] {}; Bq ahp; bool vb = false;
    };
    void mkPV (PV& v, double t, int cons_, bool ncl)
    {
        const ConsDef& d = consDef (cons_);
        const float Lc = std::max (.3f, clen);
        v = PV(); v.t = t; v.cons = cons_; v.vb = d.vb; v.cl = ncl ? .004f : d.cl * Lc; v.bd = d.bd; v.asp = d.asp * Lc;
        if (d.b >= 0)
        {
            double f, q, g; auto rnd = [this] { return .85 + rng.next() * .3; };
            if (d.b == 4) { f = 750; q = .8; g = 3.8; }
            else if (d.b == 5) { f = 4500; q = 1.1; g = 1.9; }
            else { f = F2 > 0 ? F2 : 1800; q = 2.6; g = 3.6; }
            f *= .92 + rng.next() * .16; g *= rnd();
            v.hasB = true; v.bb = Bq (bpC (f, q, sr));
            if (d.b == 5) { v.hasB2 = true; v.bb2 = Bq (bpC (7000, 1, sr)); }
            else if (d.b == 6) { v.hasB2 = true; v.bb2 = Bq (bpC (f * 2.2, 3, sr)); }
            v.bg = (float) (g * (d.bl != 0 ? d.bl : 1)); v.tau = (float) (std::max (.003, v.bd * .45) * (.8 + rng.next() * .4)); v.dbl = d.b == 6 ? .007f + rng.next() * .004f : 0;
            if (d.b == 4) { v.nBlp = 2; v.blp[0] = Bq (lpC (1300, .7, sr)); v.blp[1] = Bq (lpC (1300, .7, sr)); }
            else if (d.b == 6) { v.nBlp = 1; v.blp[0] = Bq (lpC (std::min (4200.0, f * 1.9), .7, sr)); }
        }
        if (v.asp > .015f && ! d.vb)
        {
            v.hasAsp = true;
            for (int j = 0; j < 5; ++j) { v.ab[j] = Bq (bpC (curForm[j][0], std::max (.7, curForm[j][0] / curForm[j][1] * .6), sr)); v.aa[j] = curForm[j][2]; }
            v.ahp = Bq (hpC (900, .7, sr));
        }
        v.end = v.cl + v.bd + std::max (v.asp, .02f) + .03f;
    }
    void stops (float* L, float* R, int n, double t0)
    {
        for (int i = 0; i < n; ++i)
        {
            const float xi = (xin[0][(size_t) i] + xin[1][(size_t) i]) * .5f, a = std::abs (xi);
            lvl = a > lvl ? lvl + (a - lvl) * kA : lvl * kR;
            float g = 1, vbar = 0, add = 0;
            if (nPv)
            {
                const double tout = t0 + i / sr;
                for (int k = nPv - 1; k >= 0; --k)
                {
                    PV& v = pv[k]; const double u = tout - lat - v.t;
                    if (u > v.end) { pv[k] = pv[--nPv]; continue; }
                    if (u < 0) continue;
                    const float nz = (rng.next() * 2 - 1) * lvl * 1.1f + xi * (rng.next() < .5f ? -1.f : 1.f) * .5f;
                    if (u < v.cl)
                    {
                        const double sn = std::sin (PI / 2 * std::min (1.0, u / .008));
                        const float e = (float) std::min ({ 1.0, sn * sn, (v.cl - u) / .0015 + (v.hasB ? 1 : 0) });
                        g = std::min (g, 1 - duck * e); if (v.vb) vbar = std::max (vbar, .35f * e);
                    }
                    else
                    {
                        const double ub = u - v.cl;
                        if (v.hasB && ub < v.bd + .02)
                        {
                            const double att = ub < .0012 ? std::pow (std::sin (PI / 2 * ub / .0012), 2) : 1;
                            double env = att * std::exp (-ub / v.tau);
                            if (v.dbl > 0 && ub > v.dbl) { const double u2 = ub - v.dbl; env += .45 * std::min (1.0, u2 / .001) * std::exp (-u2 / (v.tau * .8)); }
                            float s = v.bb.run (nz) * v.bg; if (v.hasB2) s += v.bb2.run (nz) * v.bg * .45f;
                            for (int f = 0; f < v.nBlp; ++f) s = v.blp[f].run (s);
                            add += s * (float) env * cons;
                        }
                        if (ub < v.bd * .4) { g = std::min (g, 1 - duck); if (v.vb) vbar = std::max (vbar, .35f); continue; }
                        const double ua = ub - v.bd * .4;
                        if (v.hasAsp)
                        {
                            const double x2 = ua / v.asp, env = std::min (1.0, ua / .006) * (x2 < .55 ? 1 : std::max (0.0, (1 - x2) / .45));
                            float s = 0; for (int j = 0; j < 5; ++j) s += v.ab[j].run (nz) * v.aa[j];
                            add += (v.ahp.run (s) * .6f + s * .4f) * (float) env * 1.8f * cons;
                            const double on = std::pow (std::sin (PI / 2 * std::max (0.0, std::min (1.0, (ua - (v.asp - .018)) / .018))), 2);
                            g = std::min (g, (float) (1 - duck * (1 - on)));
                        }
                        else g = std::min (g, (float) (1 - duck * (1 - std::pow (std::sin (PI / 2 * std::min (1.0, ua / .014)), 2))));
                    }
                }
            }
            float* io[2] = { L, R };
            for (int c = 0; c < 2; ++c)
            {
                const float yv = io[c][i];
                vbLP[c] += (yv - vbLP[c]) * vbA;
                io[c][i] = yv * g + vbLP[c] * vbar + add;
            }
        }
    }
    bool gates (double t)
    {
        const float Lc = std::max (.3f, clen);
        std::fill (D.begin(), D.end(), 1.f); std::fill (C.begin(), C.end(), 0.f);
        float mute = 0, hiDuck = 0, h = 0; bool any = false;
        for (int i = nVoices - 1; i >= 0; --i)
        {
            const ConsDef& d = consDef (voices[i].cons); const double u = t - voices[i].t;
            const double cl = d.cl * Lc, bd = d.bd, fd = d.fd * Lc, hd = d.hd * Lc, nd = d.nd * Lc, ld = d.ld * Lc;
            const double end = std::max ({ cl + bd + fd, hd, nd, ld }) + .03;
            if (d.cl > 0 && d.fr < 0) { if (u > end) voices[i] = voices[--nVoices]; continue; }
            if (u > end) { voices[i] = voices[--nVoices]; continue; }
            if (u < -.005) continue;
            any = true;
            auto ramp = [] (double x, double a, double r, double len) { return std::max (0.0, std::min ({ 1.0, x / a, (len - x) / r })); };
            if (d.fr >= 0 && u >= cl + bd && u < cl + bd + fd)
            {
                const float e = (float) ramp (u - cl - bd, .012, .028, fd); const auto& tp = tpl[d.fr];
                for (int k = 0; k < K; ++k) C[(size_t) k] += tp[(size_t) k] * d.fl * 1.6f * e;
                if (d.vo) hiDuck = std::max (hiDuck, .8f * e); else mute = std::max (mute, .85f * e);
            }
            if (d.hd > 0 && u < hd) { const float e = (float) ramp (u, .01, .03, hd); h = std::max (h, e); mute = std::max (mute, .7f * e); }
            if (d.na > 0 && u < nd) { const float e = (float) ramp (u, .012, .02, nd); const auto& tb = nas[d.na == 1000 ? 0 : d.na == 1800 ? 1 : 2]; for (int k = 0; k < K; ++k) D[(size_t) k] *= 1 + e * (tb[(size_t) k] - 1); }
            if (d.lq && u < ld) { const float e = (float) ramp (u, .01, .03, ld); const int qi = d.lq == 'l' ? 0 : d.lq == 'r' ? 1 : d.lq == 'w' ? 2 : 3; const auto& tb = liq[qi]; for (int k = 0; k < K; ++k) D[(size_t) k] *= 1 + e * (tb[(size_t) k] - 1); }
        }
        const float m = mute * duck;
        for (int k = 0; k < K; ++k)
        {
            float g = D[(size_t) k] * (1 - m);
            if (hiDuck > 0 && fq[(size_t) k] > 600) g *= 1 - hiDuck;
            D[(size_t) k] = g;
        }
        hAmt = h; return any;
    }
    struct Ch { StftCh st; std::vector<float> held, sm, sb, mag; };
    void frame (Ch& s, int c, double tNow)
    {
        for (int i = 0; i < N; ++i) { re[(size_t) i] = s.st.inb[(size_t) i] * win[(size_t) i]; im[(size_t) i] = 0; }
        shiftLeft (s.st.inb, H);
        fft.transform (re.data(), im.data(), false);
        if (c == 0) { for (int k = 0; k < K; ++k) rph[(size_t) k] = rng.next() * (float) TAU; anyNow = gates (tNow - N / 2.0 / sr); }
        const bool any = anyNow;
        const float rl = (float) std::exp (-H / (sr * .3));
        for (int k = 0; k < K; ++k) { s.mag[(size_t) k] = std::hypot (re[(size_t) k], im[(size_t) k]); s.held[(size_t) k] = std::max (s.mag[(size_t) k], s.held[(size_t) k] * rl); }
        float lv = 0;
        for (int k = 0; k < K; ++k)
        {
            float a = 0, b = 0; int na = 0, nb = 0;
            for (int j = -8; j <= 8; ++j) { const int q = k + j; if (q < 1 || q >= K) continue; const float v = s.held[(size_t) q]; b += v; nb++; if (j >= -3 && j <= 3) { a += s.mag[(size_t) q]; na++; } }
            s.sm[(size_t) k] = na ? a / na : 0; s.sb[(size_t) k] = nb ? b / nb : 0; lv += s.sb[(size_t) k];
        }
        lv /= K;
        if (! any && breath < .001f) { synth (s); return; }
        const float hA = hAmt * 1.4f;
        for (int k = 0; k < K; ++k)
        {
            const float src = lv * (1 - tex) + s.sb[(size_t) k] * tex;
            const float noise = any ? src * C[(size_t) k] * cons : 0.f;
            const float wh = (s.sm[(size_t) k] * breath * .9f + (any ? s.held[(size_t) k] * .5f * hA * cons : 0.f)) * (.35f + .65f * formEnv[(size_t) k]);
            const float nm = noise + wh, g = any ? D[(size_t) k] : 1.f;
            re[(size_t) k] = re[(size_t) k] * g + nm * std::cos (rph[(size_t) k]);
            im[(size_t) k] = im[(size_t) k] * g + nm * std::sin (rph[(size_t) k]);
        }
        im[0] = 0; im[(size_t) N / 2] = 0;
        mirror (re.data(), im.data(), N);
        synth (s);
    }
    void synth (Ch& s) { fft.transform (re.data(), im.data(), true); olaOut (s.st, re.data(), win, N, H, 2.f / 3); }

    double sr; FFT fft; std::vector<float> win, re, im, fq, formEnv, kB, rph, D, C; std::vector<float> tpl[6], nas[3], liq[4];
    int pi[7]; float breath = .2f, cons = .8f, clen = 1, duck = .8f, tex = .5f, tsens = .5f; int trig = 0;
    float curForm[5][3] {}; float F2 = 1080;
    struct Vc { double t; int cons; } voices[32] {}; int nVoices = 0; PV pv[16]; int nPv = 0;
    Ch ch[2]; bool anyNow = false; float hAmt = 0;
    float of = 0, os = 0, kOf, kOs, kA, kR, lvl = 0, vbLP[2] {}, vbA; double olast = -1, lat;
    double onsets[16] {}; int onRead = 0, onWrite = 0;
    std::vector<float> xin[2]; Rng rng { 777 };
};

// ===================================================================== Arpeggiator (ArpProc)
class ArpMod final : public Module
{
public:
    ArpMod (const ModSpec& s, double sr_) : sr (sr_), fft (1024)
    {
        pMode = s.idx ("mode"); pPoly = s.idx ("poly"); pRate = s.idx ("rate"); pGate = s.idx ("gate"); pGlide = s.idx ("glide"); pTrans = s.idx ("trans"); pWidth = s.idx ("width"); pSnap = s.idx ("hsnap");
        win = hann (N); re.assign (N, 0.f); im.assign (N, 0.f); env2.assign (K, 0.f); ps.assign (K + 1, 0.0);
        W = (int) std::floor (sr * .045); GL = 1 << 15; gb[0].assign ((size_t) GL, 0.f); gb[1].assign ((size_t) GL, 0.f);
        od[0].assign (N, 0.f); od[1].assign (N, 0.f);
        for (auto& c : ch) { c.st.init (N, H); for (auto* v : { &c.lastPh, &c.sumPh, &c.mag, &c.frq, &c.oM, &c.oF }) v->assign (K, 0.f); }
        notes[0] = { 0, 0, 1 }; nNotes = 1;
    }
    int latency() const override { return 1024; }
    void setParams (const float* v) override
    {
        mode = (int) std::lround (v[pMode]); poly = (int) std::lround (v[pPoly]); div = divBeats ((int) std::lround (v[pRate]));
        gate = v[pGate]; glide = v[pGlide]; trans = v[pTrans] * 100; width = v[pWidth]; snap = v[pSnap];
    }
    void setNotes (const ArpNote* nn, int n, double rootHz, int L) override { nNotes = std::min (n, 64); for (int i = 0; i < nNotes; ++i) notes[i] = nn[i]; root = rootHz; Lsteps = L; }
    void process (float* Lb, float* Rb, int n, const ProcCtx& c) override
    {
        if (mode == 0)
        {
            const double glideK = glide > .001 ? 1 - std::exp (-1 / (sr * (.002 + glide * .2))) : 1;
            for (int i = 0; i < n; ++i)
            {
                if ((i & 31) == 0) { active (c.beatAt (i)); voicesFor (.6, .12, false, std::min (1.0, glideK * 32)); }
                gb[0][(size_t) gw] = Lb[i]; gb[1][(size_t) gw] = Rb[i];
                float l = 0, r = 0; const int nv = nV; const float norm = 1.f / (1 + .35f * std::max (0, nv - 1));
                for (int j = 0; j < nV; ++j)
                {
                    const int id = V[j].id; const double ratio = std::pow (2.0, (V[j].c + trans) / 1200); const double e = V[j].e;
                    double ph = gph[id] + (1 - ratio) / W; ph -= std::floor (ph); gph[id] = (float) ph;
                    const double p2 = std::fmod (ph + .5, 1.0); const float g1 = (float) std::pow (std::sin (PI * ph), 2), g2 = (float) std::pow (std::sin (PI * p2), 2);
                    const double d1 = ph * W + 1, d2 = p2 * W + 1;
                    l += (float) ((rd (gb[0], d1) * g1 + rd (gb[0], d2) * g2) * e);
                    r += (float) ((rd (gb[1], d1) * g1 + rd (gb[1], d2) * g2) * e);
                }
                gw = (gw + 1) % GL;
                const int w = odw; Lb[i] = od[0][(size_t) w]; Rb[i] = od[1][(size_t) w];
                od[0][(size_t) w] = l * norm * 1.7f; od[1][(size_t) w] = r * norm * 1.7f; odw = (w + 1) % N;
            }
            return;
        }
        float* io[2] = { Lb, Rb };
        const double backBeats = N / 2.0 / sr * c.bpm / 60.0;
        for (int cc = 0; cc < 2; ++cc)
        {
            float* y = io[cc]; auto& s = ch[cc];
            for (int i = 0; i < n; ++i)
            {
                s.st.inb[(size_t) (N - H + s.st.hp)] = y[i]; y[i] = s.st.ready[(size_t) s.st.hp];
                if (++s.st.hp == H) { s.st.hp = 0; frame (s, cc, c.beatAt (i + 1) - backBeats); }
            }
        }
    }
private:
    static constexpr int N = 1024, H = 256, K = 513;
    struct Act { int id; double c; int on; double rel; };
    struct Voice { int id; double c; double e; };
    float rd (const std::vector<float>& b, double d) const { const double r = gw - d; const double fl = std::floor (r); const float f = (float) (r - fl); const int a = pmodi ((int) fl, GL); return b[(size_t) a] * (1 - f) + b[(size_t) ((a + 1) % GL)] * f; }
    void active (double beat)
    {
        const double pos = beat / div; const int Ls = std::max (1, Lsteps); const long long st = (long long) std::floor (pos); const double fr = pos - (double) st;
        const int sm = (int) (((st % Ls) + Ls) % Ls);
        nA = 0;
        for (int i = 0; i < nNotes; ++i)
        {
            const ArpNote& nn = notes[i]; if (nn.s >= Ls) continue;
            const int rel = pmodi (sm - nn.s, Ls);
            if (rel < nn.l) A[nA++] = { i, nn.c, (rel + fr < nn.l - 1 + gate) ? 1 : 0, rel + fr };
        }
    }
    void voicesFor (double ea, double er, bool fe, double glideK)
    {
        nV = 0;
        if (poly)
        {
            int best = -1; double br = 1e9; for (int j = 0; j < nA; ++j) if (A[j].rel < br) { br = A[j].rel; best = j; }
            const int on = best >= 0 ? A[best].on : 0;
            if (best >= 0) { if (mono.e < .001) mono.c = A[best].c; mono.c += (A[best].c - mono.c) * glideK; }
            if (fe) mono.fe += (on - mono.fe) * (on > mono.fe ? ea : er); else mono.e += (on - mono.e) * (on > mono.e ? ea : er);
            const double e = fe ? mono.fe : mono.e; if (e > .0005) V[nV++] = { 64, mono.c, e };
            return;
        }
        float* envv = fe ? fenv : env;
        for (int id = 0; id < 64; ++id)
        {
            int on = 0; double cc = 0; bool found = false;
            for (int j = 0; j < nA; ++j) if (A[j].id == id) { on = A[j].on; cc = A[j].c; found = true; break; }
            if (! found && envv[id] < .0005) { envv[id] = 0; continue; }
            envv[id] = (float) (envv[id] + (on - envv[id]) * (on > envv[id] ? ea : er));
            if (envv[id] > .0005) V[nV++] = { id, found ? cc : (id < nNotes ? notes[id].c : 0), (double) envv[id] };
        }
    }
    struct Ch { StftCh st; std::vector<float> lastPh, sumPh, mag, frq, oM, oF; };
    void frame (Ch& s, int c, double beat)
    {
        const double ex = TAU * H / N, binHz = sr / N;
        for (int i = 0; i < N; ++i) { re[(size_t) i] = s.st.inb[(size_t) i] * win[(size_t) i]; im[(size_t) i] = 0; }
        shiftLeft (s.st.inb, H);
        fft.transform (re.data(), im.data(), false);
        if (c == 0) { const double gk = glide > .001 ? 1 - std::exp (-H / (sr * (.002 + glide * .2))) : 1; active (beat); voicesFor (.8, .25, true, gk); }
        auto& mag = s.mag; auto& frq = s.frq;
        for (int k = 0; k < K; ++k)
        {
            const double m = std::hypot ((double) re[(size_t) k], (double) im[(size_t) k]), ph = std::atan2 ((double) im[(size_t) k], (double) re[(size_t) k]);
            const double d = wrapPhase (ph - s.lastPh[(size_t) k] - k * ex); s.lastPh[(size_t) k] = (float) ph; mag[(size_t) k] = (float) m; frq[(size_t) k] = (float) (k + d / ex);
        }
        auto& oM = s.oM; auto& oF = s.oF; const double norm = 1.0 / (1 + .35 * std::max (0, nV - 1));
        if (mode == 3 || mode == 4)
        {
            for (int k = 0; k < K; ++k)
            {
                const double f = std::max (1.0, frq[(size_t) k] * binHz); double w = 0;
                for (int j = 0; j < nV; ++j)
                {
                    const double f0 = root * std::pow (2.0, (V[j].c + trans) / 1200); double dc;
                    if (mode == 3) { const double cc = 1200 * std::log2 (f / f0); dc = cc - 1200 * std::round (cc / 1200); }
                    else { const double hn = std::max (1.0, std::round (f / f0)); dc = 1200 * std::log2 (f / (hn * f0)); }
                    const double g = std::exp (-std::pow (dc / width, 2)) * V[j].e; if (g > w) w = g;
                }
                re[(size_t) k] = (float) (re[(size_t) k] * w); im[(size_t) k] = (float) (im[(size_t) k] * w);
            }
            mirror (re.data(), im.data(), N);
            for (int k = 0; k < K; ++k) s.sumPh[(size_t) k] = std::atan2 (im[(size_t) k], re[(size_t) k]);
        }
        else
        {
            std::fill (oM.begin(), oM.end(), 0.f); std::fill (oF.begin(), oF.end(), 0.f);
            if (mode == 2)
            {
                const int w = 6; ps[0] = 0; for (int k = 0; k < K; ++k) ps[(size_t) k + 1] = ps[(size_t) k] + mag[(size_t) k];
                for (int k = 0; k < K; ++k) { const int a = std::max (0, k - w), b = std::min (K, k + w + 1); env2[(size_t) k] = (float) ((ps[(size_t) b] - ps[(size_t) a]) / (b - a) + 1e-9); }
            }
            for (int j = 0; j < nV; ++j)
            {
                const double cents = V[j].c + trans; const double e = V[j].e * norm;
                if (mode == 5)
                {
                    const double f0 = root * std::pow (2.0, cents / 1200) / binHz; const double sn = snap;
                    for (int k = 1; k < K; ++k)
                    {
                        const double f = frq[(size_t) k], hn = std::max (1.0, std::round (f / f0)), nf = f + (hn * f0 - f) * sn; const int nk = (int) std::lround (nf);
                        if (nk > 0 && nk < K) { const double m = mag[(size_t) k] * e; if (m > oM[(size_t) nk]) oF[(size_t) nk] = (float) nf; oM[(size_t) nk] = (float) (oM[(size_t) nk] + m); }
                    }
                }
                else
                {
                    const double r = std::pow (2.0, cents / 1200); const double comp = r > 1 ? std::sqrt (r) : 1.0;
                    for (int k = 1; k < K; ++k)
                    {
                        const int nk = (int) std::lround (k * r); if (nk <= 0 || nk >= K) continue;
                        double m = mag[(size_t) k] * e * comp; if (mode == 2) m = m / env2[(size_t) k] * env2[(size_t) nk];
                        if (m > oM[(size_t) nk]) oF[(size_t) nk] = (float) (frq[(size_t) k] * r); oM[(size_t) nk] = (float) (oM[(size_t) nk] + m);
                    }
                }
            }
            if (mode == 5 && nV)
            {
                double ei = 0, eo = 0; double ev = 0;
                for (int k = 0; k < K; ++k) { ei += (double) mag[(size_t) k] * mag[(size_t) k]; eo += (double) oM[(size_t) k] * oM[(size_t) k]; }
                for (int j = 0; j < nV; ++j) ev = std::max (ev, V[j].e);
                const double g = eo > 1e-12 ? std::sqrt (ei / eo) * ev : 0.0; for (int k = 0; k < K; ++k) oM[(size_t) k] = (float) (oM[(size_t) k] * g);
            }
            for (int k = 0; k < K; ++k)
            {
                const double ph = std::fmod (s.sumPh[(size_t) k] + oF[(size_t) k] * ex, TAU); s.sumPh[(size_t) k] = (float) ph;
                re[(size_t) k] = oM[(size_t) k] * (float) std::cos (ph); im[(size_t) k] = oM[(size_t) k] * (float) std::sin (ph);
            }
            im[0] = 0; im[(size_t) N / 2] = 0;
            mirror (re.data(), im.data(), N);
        }
        fft.transform (re.data(), im.data(), true);
        olaOut (s.st, re.data(), win, N, H, (2.f / 3) * 1.7f);
    }

    double sr; FFT fft; std::vector<float> win, re, im, env2; std::vector<double> ps;
    int pMode, pPoly, pRate, pGate, pGlide, pTrans, pWidth, pSnap;
    int mode = 1, poly = 0; double div = .25, gate = .7, glide = 0, trans = 0, width = 35, snap = 1, root = 293.66; int Lsteps = 8;
    ArpNote notes[64]; int nNotes = 0; Act A[64]; int nA = 0; Voice V[65]; int nV = 0;
    float env[64] {}, fenv[64] {}; struct { double c = 0, e = 0, fe = 0; } mono;
    int W, GL, gw = 0; std::vector<float> gb[2]; float gph[65] {}; std::vector<float> od[2]; int odw = 0; // gph: Float32Array in the prototype std::vector<float> od[2]; int odw = 0;
    Ch ch[2];
};

// ===================================================================== formant engines 1 & 2 (VocalProc)
class VocalEngine
{
public:
    explicit VocalEngine (double sr_) : sr (sr_), fft (1024)
    {
        win = hann (N); re.assign (N, 0.f); im.assign (N, 0.f); env.assign (K, 0.f); ve.assign (K, 1.f); ps.assign (K + 1, 0.0);
        for (auto& c : ch) c.init (N, H);
        dia.assign (64, 1.5f); refl.assign (65, 0.f);
        for (auto& t : tr) { t.R.assign (64, 0.f); t.L.assign (64, 0.f); t.jR.assign (65, 0.f); t.jL.assign (65, 0.f); }
        tdl[0].assign (N, 0.f); tdl[1].assign (N, 0.f);
    }
    int mode = 0; double vowel = 2, shift = 0, sharp = 1;
    void setForm (const float (*form)[3])
    {
        const double bin = sr / N; double mx = 1e-9;
        for (int k = 0; k < K; ++k)
        {
            const double f = k * bin; double v = .0015;
            for (int j = 0; j < 5; ++j) { const double x = (f - form[j][0]) / std::max (30.f, form[j][1]); v += form[j][2] / (1 + x * x); }
            v /= 1 + std::pow (f / 4000, 2); ve[(size_t) k] = (float) v; if (v > mx) mx = v;
        }
        for (int k = 0; k < K; ++k) ve[(size_t) k] = (float) (ve[(size_t) k] / mx);
    }
    void process (float* L, float* R, int n)
    {
        float* io[2] = { L, R };
        if (mode == 0) { std::fill (L, L + n, 0.f); std::fill (R, R + n, 0.f); return; }
        if (mode == 2)
        {
            tract();
            for (int c = 0; c < 2; ++c)
            {
                float* y = io[c]; auto& T = tr[c];
                for (int i = 0; i < n; ++i)
                {
                    const float xi = y[i]; float o = 0;
                    for (int pass = 0; pass < 2; ++pass)
                    {
                        T.jR[0] = T.L[0] * .75f + xi * .5f; T.jL[(size_t) tn] = T.R[(size_t) tn - 1] * -.85f;
                        for (int k = 1; k < tn; ++k) { const float w = refl[(size_t) k] * (T.R[(size_t) k - 1] + T.L[(size_t) k]); T.jR[(size_t) k] = T.R[(size_t) k - 1] - w; T.jL[(size_t) k] = T.L[(size_t) k] + w; }
                        for (int k = 0; k < tn; ++k) { T.R[(size_t) k] = T.jR[(size_t) k] * .999f; T.L[(size_t) k] = T.jL[(size_t) k + 1] * .999f; }
                        o += T.R[(size_t) tn - 1] * .5f;
                    }
                    T.gi += (xi * xi - T.gi) * .0002f; T.go += (o * o - T.go) * .0002f;
                    const float g = std::min (8.f, std::sqrt ((T.gi + 1e-9f) / (T.go + 1e-9f)));
                    y[i] = o * g;
                }
            }
            for (int i = 0; i < n; ++i) { const int w = dw; for (int c = 0; c < 2; ++c) { const float v = io[c][i]; io[c][i] = tdl[c][(size_t) w]; tdl[c][(size_t) w] = v; } dw = (w + 1) % N; }
            return;
        }
        for (int c = 0; c < 2; ++c)
        {
            float* y = io[c]; auto& s = ch[c];
            for (int i = 0; i < n; ++i) { s.inb[(size_t) (N - H + s.hp)] = y[i]; y[i] = s.ready[(size_t) s.hp]; if (++s.hp == H) { s.hp = 0; frame (s); } }
        }
    }
private:
    static constexpr int N = 1024, H = 256, K = 513;
    void tract()
    {
        struct TV { double ti, td, lip; };
        auto tv = [] (char v) -> TV { switch (v) { case 'u': return { 20.5, 2.05, .45 }; case 'o': return { 15.5, 2.35, .7 }; case 'a': return { 13.5, 2.95, 1.1 }; case 'e': return { 24, 2.6, 1.15 }; default: return { 27, 2.08, 1.1 }; } };
        const int nn = tn = clampv ((int) std::lround (44 * std::pow (2.0, -shift / 12)), 30, 60);
        const double v = clampv (vowel, 0.0, 4.0); const int i0 = (int) std::min (3.0, std::floor (v)); const double f = v - i0;
        const TV A = tv (VPATH[i0]), B = tv (VPATH[i0 + 1]);
        const double ti = A.ti + (B.ti - A.ti) * f, td = A.td + (B.td - A.td) * f, lip = A.lip + (B.lip - A.lip) * f;
        const double s = nn / 44.0; const int blade = (int) std::lround (10 * s), tip = (int) std::lround (32 * s), lipS = (int) std::lround (39 * s); const double tIdx = ti * s;
        for (int i = 0; i < nn; ++i)
        {
            double d = i < (int) std::lround (7 * s) ? .6 : i < blade ? 1.1 : 1.5;
            if (i >= blade && i < lipS)
            {
                const double t = 1.1 * PI * (tIdx - i) / (tip - blade), ftd = 2 + (td - 2) / 1.5; double curve = (1.5 - ftd + 1.7) * std::cos (t);
                if (i == blade - 2 || i == lipS - 1) curve *= .8; if (i == blade || i == lipS - 2) curve *= .94; d = 1.5 - curve;
            }
            if (i >= lipS) d = 1.5 * lip;
            d = std::max (.05, d); dia[(size_t) i] += (float) ((d - dia[(size_t) i]) * .2);
        }
        for (int i = 1; i < nn; ++i) { const float a = dia[(size_t) i - 1] * dia[(size_t) i - 1], b = dia[(size_t) i] * dia[(size_t) i]; refl[(size_t) i] = (a - b) / (a + b + 1e-9f); }
    }
    void frame (StftCh& s)
    {
        const int w = 8;
        for (int i = 0; i < N; ++i) { re[(size_t) i] = s.inb[(size_t) i] * win[(size_t) i]; im[(size_t) i] = 0; }
        shiftLeft (s.inb, H); fft.transform (re.data(), im.data(), false);
        ps[0] = 0; for (int k = 0; k < K; ++k) ps[(size_t) k + 1] = ps[(size_t) k] + std::hypot (re[(size_t) k], im[(size_t) k]);
        double ei = 0, eo = 0; const double mean = ps[(size_t) K] / K + 1e-9;
        for (int k = 0; k < K; ++k) { const int a = std::max (0, k - w), b = std::min (K, k + w + 1); env[(size_t) k] = (float) std::max ((ps[(size_t) b] - ps[(size_t) a]) / (b - a), mean * .02); }
        for (int k = 0; k < K; ++k)
        {
            const double m2 = (double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k]; ei += m2;
            const float g = (float) (std::pow ((double) ve[(size_t) k], sharp) / env[(size_t) k]); re[(size_t) k] *= g; im[(size_t) k] *= g; eo += m2 * g * g;
        }
        const float gn = (float) std::sqrt (ei / (eo + 1e-12)); for (int k = 0; k < K; ++k) { re[(size_t) k] *= gn; im[(size_t) k] *= gn; }
        mirror (re.data(), im.data(), N);
        fft.transform (re.data(), im.data(), true);
        olaOut (s, re.data(), win, N, H, 2.f / 3);
    }
    double sr; FFT fft; std::vector<float> win, re, im, env, ve; std::vector<double> ps; StftCh ch[2];
    int tn = 44; struct Tr { std::vector<float> R, L, jR, jL; float gi = 0, go = 0; } tr[2];
    std::vector<float> dia, refl, tdl[2]; int dw = 0;
};

// ===================================================================== Formant filter (MODS.formant: classic bank + vocal engines)
class FormantMod final : public Module
{
public:
    FormantMod (const ModSpec& s, double sr_) : sr (sr_), vocal (sr_)
    {
        pEngine = s.idx ("engine"); pVowel = s.idx ("vowel"); pVoice = s.idx ("voice"); pShift = s.idx ("shift"); pSharp = s.idx ("sharp"); pGain = s.idx ("gain");
        pre[0].c = pre[1].c = waCoefs (WAType::highshelf, 1200, 1, 6, sr);
        for (auto& d : dl) d.assign (1024, 0.f);
        tmpL.assign (8192, 0.f); tmpR.assign (8192, 0.f);
    }
    int latency() const override { return 1024; }
    void setParams (const float* v) override
    {
        engine = (int) std::lround (v[pEngine]); vowel = clampv (v[pVowel], 0.f, 4.f); voice = (int) std::lround (v[pVoice]); shift = v[pShift]; sharp = v[pSharp]; gain = v[pGain];
        float form[5][3]; formantAt (voice, vowel, shift, form);
        for (int j = 0; j < 5; ++j)
        {
            const double f = std::min ((double) form[j][0], sr * .45);
            bf[j].set (f); bq[j].set (f / form[j][1] * sharp); bg[j].set (form[j][2] * (1 + j * .3));
        }
        cgS.set (engine == 0 ? gain : 0); vgS.set (engine ? gain : 0);
        vocal.mode = engine; vocal.vowel = vowel; vocal.shift = shift; vocal.sharp = sharp;
        if (engine == 1 && (std::abs (vowel - lastV) > 1e-4f || voice != lastVoice || std::abs (shift - lastShift) > 1e-4f))
        { lastV = vowel; lastVoice = voice; lastShift = shift; vocal.setForm (form); }
    }
    void process (float* L, float* R, int n, const ProcCtx&) override
    {
        n = std::min (n, 8192);
        const double dt = n / sr;
        for (int j = 0; j < 5; ++j)
        {
            const BqC c = waCoefs (WAType::bandpass, bf[j].step (dt, .02), bq[j].step (dt, .02), 0, sr);
            band[0][j].c = band[1][j].c = c; bg[j].step (dt, .02);
        }
        const float cg0 = (float) cgS.v, cg1 = (float) cgS.step (dt, .02), vg0 = (float) vgS.v, vg1 = (float) vgS.step (dt, .02);
        std::copy (L, L + n, tmpL.begin()); std::copy (R, R + n, tmpR.begin());
        const bool runVocal = engine != 0 || vg0 > 1e-5f;
        if (runVocal) vocal.process (tmpL.data(), tmpR.data(), n);
        float* io[2] = { L, R };
        for (int c = 0; c < 2; ++c)
        {
            float* y = io[c]; auto& d = dl[c];
            for (int i = 0; i < n; ++i)
            {
                const float x = pre[c].run (y[i]); float sum = 0;
                for (int j = 0; j < 5; ++j) sum += band[c][j].run (x) * (float) bg[j].v;
                const float delayed = d[(size_t) dw[c]]; d[(size_t) dw[c]] = sum * 11; dw[c] = (dw[c] + 1) % 1024;
                const float a = (float) (i + 1) / n;
                const float cg = cg0 + (cg1 - cg0) * a, vg = vg0 + (vg1 - vg0) * a;
                y[i] = delayed * cg + (runVocal ? (c ? tmpR[(size_t) i] : tmpL[(size_t) i]) * vg : 0.f);
            }
        }
    }
private:
    double sr; VocalEngine vocal; int pEngine, pVowel, pVoice, pShift, pSharp, pGain;
    int engine = 0, voice = 1, lastVoice = -1; float vowel = 2, shift = 0, sharp = 1, gain = 1, lastV = -9, lastShift = -99;
    Bq pre[2], band[2][5]; Smooth bf[5], bq[5], bg[5], cgS, vgS;
    std::vector<float> dl[2]; int dw[2] {}; std::vector<float> tmpL, tmpR;
};

Module::Ptr makeSpectralModule (const ModSpec& s, double sr, int fftN)
{
    const auto& t = s.type;
    if (t == "spectral") return new SpectralMod (s, sr, fftN);
    if (t == "morph") return new MorphMod (s, sr, fftN);
    if (t == "voice") return new VoiceMod (s, sr);
    if (t == "arp") return new ArpMod (s, sr);
    if (t == "formant") return new FormantMod (s, sr);
    return nullptr;
}

Module::Ptr makeModule (const ModSpec& spec, double sr, int fftN)
{
    if (auto m = makeTimeModule (spec, sr)) return m;
    if (auto m = makeSpectralModule (spec, sr, fftN)) return m;
    return makeTimeModule ({ "none" }, sr);
}
} // namespace kd
