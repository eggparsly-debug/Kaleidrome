#include "State.h"
#include <BinaryData.h>
#include <cctype>

namespace kd
{
static const char* const kKeyNames[kKeyCount] = {
    "mix", "trim", "amt", "rest", "sync", "rate", "phase", "width", "smooth", "retrig", "fade", "mch", "shape", "src", "band", "det", "att", "relt",
    "sens", "thr", "hold", "klo", "khi", "cc", "mode", "chance", "bias", "spread", "lo", "hi", "step", "levels", "loop", "seed", "target", "pat",
    "hits", "elen", "rot", "auto", "on", "vowel", "voice", "shift", "glide", "trig", "len", "midi", "notes", "oct", "voicing", "mat", "bright",
    "decay", "pitch", "snap", "clen" };

SpecTable::SpecTable()
{
    const auto json = juce::JSON::parse (juce::String::fromUTF8 (BinaryData::specs_json, BinaryData::specs_jsonSize));
    if (auto* obj = json.getDynamicObject())
    {
        for (auto& p : obj->getProperties())
        {
            ModInfo mi;
            auto& s = mi.spec;
            s.type = p.name.toString().toStdString();
            const auto& d = p.value;
            s.name = d["name"].toString().toStdString();
            s.ep = (bool) d["ep"]; s.src = (bool) d["src"]; s.ctrl = (bool) d["ctrl"];
            s.outs = (int) d["outs"]; s.lat = (int) d["lat"];
            if (auto* arr = d["params"].getArray())
                for (auto& q : *arr)
                {
                    ParamSpec ps; ps.id = q["id"].toString().toStdString(); ps.sel = (bool) q["sel"];
                    ps.min = (float) (double) q["min"]; ps.max = (float) (double) q["max"]; ps.def = (float) (double) q["def"]; ps.nopts = (int) q["n"];
                    s.params.push_back (ps);
                }
            for (int k = 0; k < kKeyCount; ++k) mi.ix[k] = s.idx (kKeyNames[k]);
            mods[s.type] = std::move (mi);
        }
    }
    jassert (mods.count ("none") && mods.size() == 24);
}
const SpecTable& SpecTable::get() { static SpecTable t; return t; }
const ModInfo* SpecTable::find (const std::string& type) const { auto it = mods.find (type); return it == mods.end() ? nullptr : &it->second; }

// ---------------------------------------------------------------- voicebox language (prototype g2p / wordSteps)
namespace
{
struct Syl { std::string on; std::vector<char> v; std::string co; };
std::vector<Syl> g2p (const std::string& word)
{
    std::string w; for (char c : word) { const char l = (char) std::tolower ((unsigned char) c); if (l >= 'a' && l <= 'z') w += l; }
    if (w.empty()) return {};
    static const std::map<std::string, std::vector<char>> VD = { { "oo", { 'u' } }, { "ee", { 'i' } }, { "ea", { 'i' } }, { "ie", { 'a', 'i' } }, { "ai", { 'e', 'i' } }, { "ay", { 'e', 'i' } },
        { "ou", { 'a', 'u' } }, { "ow", { 'a', 'u' } }, { "oi", { 'o', 'i' } }, { "oy", { 'o', 'i' } }, { "au", { 'o' } }, { "aw", { 'o' } }, { "ue", { 'u' } }, { "ew", { 'i', 'u' } },
        { "oa", { 'o', 'u' } }, { "ei", { 'e', 'i' } }, { "ey", { 'e', 'i' } } };
    static const std::map<std::string, std::string> CD = { { "sh", "sh" }, { "ch", "ch" }, { "th", "th" }, { "ng", "ng" }, { "ph", "f" }, { "ck", "k" }, { "wh", "w" }, { "gh", "" } };
    struct Tok { std::string c; std::vector<char> v; };
    std::vector<Tok> toks; size_t i = 0;
    auto isV = [] (char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; };
    while (i < w.size())
    {
        const std::string two = w.substr (i, 2);
        if (w.compare (i, 3, "igh") == 0) { toks.push_back ({ "", { 'a', 'i' } }); i += 3; continue; }
        if (auto it = VD.find (two); two.size() == 2 && it != VD.end()) { toks.push_back ({ "", it->second }); i += 2; continue; }
        if (two == "qu") { toks.push_back ({ "k", {} }); toks.push_back ({ "w", {} }); i += 2; continue; }
        if (auto it = CD.find (two); two.size() == 2 && it != CD.end()) { if (! it->second.empty()) toks.push_back ({ it->second, {} }); i += 2; continue; }
        const char ch = w[i]; const char nx = i + 1 < w.size() ? w[i + 1] : 0;
        // JS: !'aeiou'.includes(w[i+1]||'') — includes('') is true, so a final y is not a vowel
        if (isV (ch) || (ch == 'y' && i > 0 && nx != 0 && ! isV (nx)))
        {
            bool anyV = false; for (auto& t : toks) if (! t.v.empty()) anyV = true;
            if (ch == 'e' && i == w.size() - 1 && w.size() > 2 && anyV) { i++; continue; }
            toks.push_back ({ "", { ch == 'y' ? 'i' : ch } }); i++; continue;
        }
        if (ch == 'x') { toks.push_back ({ "k", {} }); toks.push_back ({ "s", {} }); i++; continue; }
        std::string c (1, ch);
        if (ch == 'c') c = (nx == 0 || nx == 'e' || nx == 'i' || nx == 'y') ? "s" : "k"; // final c reads as s in the prototype
        else if (ch == 'q') c = "k";
        toks.push_back ({ c, {} }); i++;
    }
    std::vector<Syl> syl; std::vector<std::string> pend;
    for (auto& t : toks)
    {
        if (! t.c.empty()) { pend.push_back (t.c); continue; }
        if (pend.empty() && ! syl.empty()) { syl.back().v.insert (syl.back().v.end(), t.v.begin(), t.v.end()); continue; }
        if (pend.size() > 1 && ! syl.empty()) syl.back().co = pend[0];
        syl.push_back ({ pend.empty() ? "" : pend.back(), t.v, "" }); pend.clear();
    }
    if (! pend.empty() && ! syl.empty())
    {
        std::string co; for (auto& c : pend) if (c != "h" && c != "w" && c != "y") { co = c; break; }
        syl.back().co = co;
    }
    return syl;
}
VStep mkStep (char v, const std::string& on, const std::string& co)
{
    VStep s; s.v = v; s.onName = on; s.on = on.empty() ? -1 : consIndex (on); s.co = co.empty() ? -1 : consIndex (co); return s;
}
} // namespace

std::vector<VStep> wordSteps (const std::string& word, int n)
{
    std::vector<VStep> out ((size_t) n);
    std::vector<Syl> sy;
    juce::StringArray parts; parts.addTokens (juce::String (word), " \t\n", ""); parts.removeEmptyStrings();
    for (auto& p : parts) { auto g = g2p (p.toStdString()); sy.insert (sy.end(), g.begin(), g.end()); }
    if (sy.empty()) return out;
    const int ns = (int) sy.size();
    const double slot = ns <= 1 ? n : ns <= 2 ? n / 2.0 : ns <= 4 ? n / 4.0 : std::max (1, (int) std::floor ((double) n / ns));
    for (int j = 0; j < ns; ++j)
    {
        const auto& s = sy[(size_t) j]; const int st = (int) std::floor (j * slot); if (st >= n) continue;
        out[(size_t) st] = mkStep (s.v.empty() ? 0 : s.v[0], s.on, "");
        if (s.v.size() > 1) { const int k = std::min (n - 1, st + std::max (1, (int) std::floor (slot / 2))); out[(size_t) k].v = s.v[1]; }
        if (! s.co.empty()) { const int k = std::min (n - 1, st + std::max (1, (int) std::floor (slot)) - 1); out[(size_t) k].co = consIndex (s.co); }
    }
    return out;
}

// ---------------------------------------------------------------- snapshot parser
std::unique_ptr<EngineState> EngineState::fromJson (const juce::String& jsonText)
{
    juce::var j;
    if (juce::JSON::parse (jsonText, j).failed() || ! j.isObject()) return nullptr;
    auto st = std::make_unique<EngineState>();
    const auto& T = SpecTable::get();

    if (j.hasProperty ("out")) st->outDb = (float) (double) j["out"];
    // scale
    if (auto sc = j["scale"]; sc.isObject())
    {
        std::vector<double> cents;
        if (auto* arr = sc["cents"].getArray()) for (auto& c : *arr) cents.push_back ((double) c);
        if (! cents.empty()) st->scale.cents = cents;
        if (sc.hasProperty ("period")) st->scale.period = (double) sc["period"];
        st->scale.root = 60 + (sc.hasProperty ("root") ? (int) sc["root"] : 2);
    }
    // source
    if (auto src = j["source"]; src.isObject())
    {
        st->srcType = src["type"].toString().toStdString();
        if (auto sy = src["synth"]; sy.isObject())
        {
            auto& S = st->synth;
            auto gi = [&] (const char* k, int& v) { if (sy.hasProperty (k)) v = (int) sy[k]; };
            auto gf = [&] (const char* k, float& v) { if (sy.hasProperty (k)) v = (float) (double) sy[k]; };
            gi ("mch", S.mch); gi ("mapk", S.mapk); gi ("wave", S.wave); gi ("wave2", S.wave2); gi ("oct", S.oct); gi ("mode", S.mode); gi ("rate", S.rate);
            gf ("detune", S.detune); gf ("cut", S.cut); gf ("res", S.res); gf ("att", S.att); gf ("rel", S.rel);
            juce::StringArray tk; tk.addTokens (sy["pat"].toString(), " \t\n", ""); tk.removeEmptyStrings();
            for (auto& t : tk) S.pat.push_back (t.containsOnly ("-0123456789") && t != "-" ? t.getIntValue() : -1000);
        }
    }
    // slots
    auto decodeRef = [&] (const juce::var& r, const juce::var& slotsArr) -> int
    {
        if (r.isString())
        {
            const auto s = r.toString();
            if (! s.startsWithChar ('S') || ! s.containsChar (':')) return -1;
            const int si = s.substring (1).upToFirstOccurrenceOf (":", false, false).getIntValue();
            const int o = s.fromFirstOccurrenceOf (":", false, false).getIntValue();
            if (auto* arr = slotsArr.getArray(); arr && si >= 0 && si < arr->size())
            {
                const auto t = (*arr)[si][0].toString().toStdString();
                if (auto* mi = T.find (t); mi && mi->spec.ctrl) return kSrcBase + si * 8 + o;
            }
            return -1;
        }
        const int m = (int) r; return m >= 0 && m < 8 ? m : -1;
    };
    const auto slotsArr = j["slots"];
    for (int i = 0; i < 8; ++i)
    {
        auto& s = st->slots[i];
        juce::var d; if (auto* arr = slotsArr.getArray(); arr && i < arr->size()) d = (*arr)[i];
        const auto type = d.isArray() ? d[0].toString().toStdString() : std::string ("none");
        s.info = T.find (type); if (! s.info) s.info = T.none();
        s.type = s.info->spec.type;
        s.vals.resize (s.info->spec.params.size());
        for (size_t k = 0; k < s.vals.size(); ++k) s.vals[k].base = s.info->spec.params[k].def;
        if (! d.isArray()) continue;
        if (auto* vo = d[1].getDynamicObject())
            for (auto& p : vo->getProperties())
            {
                const int k = s.info->spec.idx (p.name.toString().toRawUTF8());
                if (k < 0 || ! p.value.isArray()) continue;
                auto& v = s.vals[(size_t) k]; const auto& a = p.value;
                v.base = (float) (double) a[0];
                if (a.size() > 1)
                {
                    const int m = a[1].isVoid() ? -1 : decodeRef (a[1], slotsArr);
                    if (m >= 0) { v.m = m; v.d = a.size() > 2 ? (float) (double) a[2] : .5f; v.bi = a.size() > 3 && (int) a[3]; v.st = a.size() > 4 && (int) a[4]; v.cv = a.size() > 5 ? (int) a[5] : 0; }
                }
            }
        s.bypass = (int) d[3] != 0; s.par = (int) d[4] != 0;
        const auto x = d[2];
        if (auto* notes = x["notes"].getArray())
            for (auto& nt : *notes) s.notes.push_back ({ (int) nt["s"], (double) nt["c"], std::max (1, (int) nt["l"]) });
        if (auto* steps = x["steps"].getArray())
        {
            if (s.type == "voice")
                for (auto& q : *steps) { const auto v = q["v"].toString(); s.vsteps.push_back (mkStep (v.isEmpty() ? 0 : (char) v[0], q["on"].toString().toStdString(), q["co"].toString().toStdString())); }
            else for (auto& q : *steps) s.steps.push_back ((float) (double) q);
        }
        if (s.type == "voice")
        {
            while (s.vsteps.size() < 32) s.vsteps.push_back ({});
            juce::StringArray ws; ws.addTokens (x["words"].toString(), ",\n", ""); ws.trim(); ws.removeEmptyStrings();
            for (auto& w : ws) { const auto sw = w.toStdString(); s.words.push_back (sw); s.wordSteps16[sw] = wordSteps (sw, 16); s.wordSteps8[sw] = wordSteps (sw, 8); }
        }
        if (s.type == "seq" && s.steps.empty()) s.steps = { 1, .15f, .7f, .15f, 1, .15f, .45f, .9f, 1, .15f, .7f, .15f, 1, .6f, .3f, .8f };
        if (auto* pts = x["pts"].getArray()) for (auto& q : *pts) s.pts.push_back ({ (float) (double) q[0], (float) (double) q[1] });
        if (s.type == "lfo" && s.pts.empty()) s.pts = { { 0, 0 }, { .18f, 1 }, { .4f, .35f }, { .62f, .8f }, { .85f, .15f }, { 1, 0 } };
    }
    // macros
    if (auto* ms = j["macros"].getArray())
        for (int i = 0; i < 8 && i < ms->size(); ++i)
        {
            const auto& m = (*ms)[i];
            if (m.isArray())
            {
                st->macroName[i] = m[0].toString().toStdString();
                const auto a = m[1];
                st->macroAuto[i] = a.isString() ? std::max (0, decodeRef (a, slotsArr)) : (int) a;
                if (m.size() > 2) { st->macroInit[i] = (float) (double) m[2]; st->macroHasInit = true; }
            }
            else st->macroName[i] = m.toString().toStdString();
        }
    return st;
}
} // namespace kd
