// Kaleidrome test harness (build with -DKD_BUILD_TESTS=ON)
//   KaleidromeTests presets <preset_snapshots.json> [outDir]   render every preset, check level / NaN / CPU
//   KaleidromeTests module <type> <paramsJson> <in.f32> <out.f32> [srcIn.f32]
//        run one module (params by id, others default) on a mono float32 file, 128-sample blocks,
//        beat clock starting at 0 at 120 BPM — matches tools/null_test.js driving the JS worklet
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <cstring>
#include "../Source/engine/Engine.h"

using namespace kd;

static std::vector<float> readF32 (const juce::File& f)
{
    juce::MemoryBlock mb; f.loadFileAsData (mb);
    std::vector<float> v (mb.getSize() / 4); std::memcpy (v.data(), mb.getData(), v.size() * 4); return v;
}
static void writeF32 (const juce::File& f, const std::vector<float>& v) { f.replaceWithData (v.data(), v.size() * 4); }

// deterministic test music: kick, hats, saw chord stabs, bass (stereo-ish), 120 BPM
static void makeMusic (std::vector<float>& L, std::vector<float>& R, double sr, int n)
{
    L.assign ((size_t) n, 0.f); R.assign ((size_t) n, 0.f);
    Rng rng (5);
    const double spb = .5;
    const double chords[4][3] = { { 50, 53, 57 }, { 46, 50, 53 }, { 43, 46, 50 }, { 45, 50, 52 } };
    double ph[6] {};
    for (int i = 0; i < n; ++i)
    {
        const double t = i / sr, beat = t / spb, fb = beat - std::floor (beat);
        const int bar = (int) std::floor (beat / 4) % 4;
        // kick
        const double tk = fb * spb; double kick = std::sin (TAU * (42 * tk + 108 * (1 - std::exp (-tk * 25)) / 25)) * std::exp (-tk * 9) * .8;
        // hat on off-beats
        const double fh = std::fmod (beat + .5, 1.0) * spb; double hat = (rng.next() * 2 - 1) * std::exp (-fh * 60) * .15;
        // saw chord stabs on 16ths with decay
        const double f16 = std::fmod (beat * 4, 1.0) * spb / 4; double ch = 0;
        for (int k = 0; k < 3; ++k) { const double f = 440 * std::pow (2.0, (chords[bar][k] + 12 - 69) / 12.0); ph[k] += f / sr; ph[k] -= std::floor (ph[k]); ch += (2 * ph[k] - 1) * .08; }
        ch *= std::exp (-f16 * 14);
        // bass
        const double fbass = 440 * std::pow (2.0, (chords[bar][0] - 24 - 69) / 12.0); ph[3] += fbass / sr; ph[3] -= std::floor (ph[3]);
        const double bass = (2 * ph[3] - 1) * .18 * (std::fmod (beat, 1.0) > .25 ? 1 : 0);
        L[(size_t) i] = (float) (kick + hat * .7 + ch * 1.1 + bass);
        R[(size_t) i] = (float) (kick + hat * 1.3 + ch * .9 + bass);
    }
}

static double rms (const std::vector<float>& v, size_t a = 0) { double s = 0; for (size_t i = a; i < v.size(); ++i) s += (double) v[i] * v[i]; return std::sqrt (s / std::max<size_t> (1, v.size() - a)); }

static int runPresets (const juce::File& json, const juce::File& outDir)
{
    const auto arr = juce::JSON::parse (json);
    if (! arr.isArray()) { std::printf ("bad presets file\n"); return 1; }
    const double sr = 48000; const int block = 512, secs = 16, n = (int) sr * secs;
    std::vector<float> inL, inR; makeMusic (inL, inR, sr, n);
    const double inRms = 20 * std::log10 (std::sqrt ((rms (inL) * rms (inL) + rms (inR) * rms (inR)) / 2));
    std::printf ("input RMS %.1f dBFS\n%-28s %8s %8s %8s %7s %6s\n", inRms, "preset", "RMS dB", "peak dB", "vs in", "CPU %", "NaN");
    int failures = 0;
    if (outDir != juce::File()) outDir.createDirectory();
    for (auto& p : *arr.getArray())
    {
        Engine eng; eng.prepare (sr, block);
        eng.setState (EngineState::fromJson (juce::JSON::toString (p)));
        auto st = EngineState::fromJson (juce::JSON::toString (p));
        float macros[8] {}; for (int i = 0; i < 8; ++i) macros[i] = st->macroInit[i];
        std::vector<float> L = inL, R = inR; juce::MidiBuffer midi;
        // hold a D minor chord on channel 1 for MIDI-driven modules
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        for (int off = 0; off < n; off += block)
        {
            const int m = std::min (block, n - off);
            HostInfo h; h.bpm = 120; h.ppq = off / sr * 2; h.ppqValid = true; h.playing = true; h.hasPlayhead = true;
            midi.clear();
            if (off == 0) for (int note : { 50, 53, 57 }) midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), 0);
            // sweep macros slowly so modulated paths are exercised
            for (int k = 0; k < 8; ++k) macros[k] = (float) (.5 - .5 * std::cos (TAU * (off / sr) / (6 + k)));
            eng.process (L.data() + off, R.data() + off, m, nullptr, nullptr, midi, h, macros);
        }
        const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
        bool nan = false; float pk = 0;
        for (int i = 0; i < n; ++i) { if (! std::isfinite (L[(size_t) i]) || ! std::isfinite (R[(size_t) i])) nan = true; pk = std::max ({ pk, std::abs (L[(size_t) i]), std::abs (R[(size_t) i]) }); }
        const size_t skip = (size_t) sr; const double r = std::sqrt ((rms (L, skip) * rms (L, skip) + rms (R, skip) * rms (R, skip)) / 2);
        const double rdb = 20 * std::log10 (r + 1e-12), cpu = ms / (secs * 1000.0) * 100;
        const bool bad = nan || r < 1e-5 || pk > 4;
        failures += bad;
        std::printf ("%-28s %8.1f %8.1f %8.1f %7.1f %6s%s\n", p["name"].toString().toRawUTF8(), rdb, 20 * std::log10 (pk + 1e-12), rdb - inRms, cpu, nan ? "NaN" : "-", bad ? "  <-- FAIL" : "");
        if (outDir != juce::File())
        {
            juce::WavAudioFormat wav; auto file = outDir.getChildFile (juce::File::createLegalFileName (p["name"].toString()) + ".wav"); file.deleteFile();
            if (auto os = std::unique_ptr<juce::OutputStream> (file.createOutputStream()))
                if (auto w = std::unique_ptr<juce::AudioFormatWriter> (wav.createWriterFor (os.get(), sr, 2, 24, {}, 0)))
                {
                    os.release(); const float* ch[2] = { L.data(), R.data() }; w->writeFromFloatArrays (ch, 2, n);
                }
        }
    }
    std::printf ("%d failures\n", failures);
    return failures ? 2 : 0;
}

static int runModule (const juce::String& type, const juce::String& paramsJson, const juce::File& in, const juce::File& out, const juce::File& srcIn)
{
    const auto* mi = SpecTable::get().find (type.toStdString());
    if (! mi) { std::printf ("unknown module %s\n", type.toRawUTF8()); return 1; }
    const double sr = 48000;
    const auto pj = juce::JSON::parse (paramsJson);
    auto mod = makeModule (mi->spec, sr, pj.hasProperty ("_fft") ? (int) pj["_fft"] : 2048);
    std::vector<float> v (mi->spec.params.size());
    for (size_t i = 0; i < v.size(); ++i) v[i] = mi->spec.params[i].def;
    if (auto* o = pj.getDynamicObject())
        for (auto& p : o->getProperties()) { const int k = mi->spec.idx (p.name.toString().toRawUTF8()); if (k >= 0) v[(size_t) k] = (float) (double) p.value; }
    // hook payloads
    Scale scale;
    if (pj.hasProperty ("_notes"))
    {
        std::vector<ArpNote> nn; for (auto& q : *pj["_notes"].getArray()) nn.push_back ({ (int) q["s"], (double) q["c"], (int) q["l"] });
        mod->setNotes (nn.data(), (int) nn.size(), (double) pj["_root"], (int) pj["_L"]);
    }
    if (pj.hasProperty ("_steps")) { std::vector<float> st; for (auto& q : *pj["_steps"].getArray()) st.push_back ((float) (double) q); mod->setSteps (st.data(), (int) st.size()); }
    if (pj.hasProperty ("_res")) { std::vector<std::array<float, 3>> rs; for (auto& q : *pj["_res"].getArray()) rs.push_back ({ (float) (double) q[0], (float) (double) q[1], (float) (double) q[2] }); mod->setResonators (reinterpret_cast<const float (*)[3]> (rs.data()), (int) rs.size()); }
    if (pj.hasProperty ("_tune")) { const auto t = pj["_tune"]; const double ch[3] = { (double) t["chord"][0], (double) t["chord"][1], (double) t["chord"][2] }; mod->setTune ((double) t["pc"], ch, (double) t["root"]); }
    if (pj.hasProperty ("_form")) { float f[5][3]; for (int j = 0; j < 5; ++j) for (int q = 0; q < 3; ++q) f[j][q] = (float) (double) pj["_form"][j][q]; mod->setForm (f); }
    if (pj.hasProperty ("_ev")) { std::vector<VoiceEvent> ev; for (auto& q : *pj["_ev"].getArray()) ev.push_back ({ (double) q["t"], consIndex (q["c"].toString().toStdString()), (bool) q["ncl"] }); mod->addVoiceEvents (ev.data(), (int) ev.size()); }
    mod->setParams (v.data());
    const auto x = readF32 (in); const auto sx = srcIn.existsAsFile() ? readF32 (srcIn) : std::vector<float> (x.size(), 0.f);
    std::vector<float> y (x.size() * 2);
    const int B = 128; float L[B], R[B], sL[B], sR[B];
    for (size_t off = 0; off + B <= x.size(); off += B)
    {
        for (int i = 0; i < B; ++i) { L[i] = R[i] = x[off + (size_t) i]; sL[i] = sR[i] = sx[off + (size_t) i]; }
        ProcCtx c { sr, off / sr, off / sr * 2, 120, true, sL, sR, &scale };
        mod->process (L, R, B, c);
        for (int i = 0; i < B; ++i) { y[(off + (size_t) i) * 2] = L[i]; y[(off + (size_t) i) * 2 + 1] = R[i]; }
    }
    writeF32 (out, y);
    return 0;
}

int main (int argc, char** argv)
{
    juce::StringArray a; for (int i = 1; i < argc; ++i) a.add (argv[i]);
    if (a[0] == "presets") return runPresets (juce::File (a[1]), a.size() > 2 ? juce::File (a[2]) : juce::File());
    if (a[0] == "module") return runModule (a[1], a[2], juce::File (a[3]), juce::File (a[4]), a.size() > 5 ? juce::File (a[5]) : juce::File());
    std::printf ("usage: KaleidromeTests presets <json> [outDir] | module <type> <paramsJson> <in.f32> <out.f32> [src.f32]\n");
    return 1;
}
