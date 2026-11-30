#include "PluginEditor.h"
#include <BinaryData.h>
#include <map>
#include <cstring>

std::optional<juce::WebBrowserComponent::Resource> KaleidromeEditorResource (const juce::String& url);

namespace
{
juce::WebBrowserComponent::Options webOptions (std::function<void (const juce::var&)> onEvent)
{
    using Opt = juce::WebBrowserComponent::Options;
    return Opt {}
        .withBackend (Opt::Backend::webview2)
        .withWinWebView2Options (Opt::WinWebView2 {}
                                     .withUserDataFolder (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                                              .getChildFile ("Kaleidrome").getChildFile ("WebView2"))
                                     .withBackgroundColour (juce::Colour (0xff140b10)))
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withResourceProvider ([] (const juce::String& url) { return KaleidromeEditorResource (url); })
        .withEventListener ("kd", [onEvent] (const juce::var& v) { onEvent (v); });
}
} // namespace

KaleidromeEditor::KaleidromeEditor (KaleidromeProcessor& p)
    : AudioProcessorEditor (p), proc (p), web (webOptions ([this] (const juce::var& v) { onUiEvent (v); }))
{
    for (int i = 0; i < 8; ++i) slots.push_back (std::make_unique<Analyser> (2048, .8f));
    addAndMakeVisible (web);
    setResizable (true, true);
    setResizeLimits (760, 540, 1600, 1100);
    setSize (1000, 680);
   #if JUCE_LINUX
    // JUCE's Linux web view runs in a helper process and would pipe every page file through it; files over
    // 4 KB can be corrupted on the way, so on Linux the page is unpacked to a temp folder and loaded from disk.
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Kaleidrome-ui-" JucePlugin_VersionString);
    dir.createDirectory();
    for (int i = 0; i < BinaryData::namedResourceListSize; ++i)
    {
        const juce::String name (BinaryData::getNamedResourceOriginalFilename (BinaryData::namedResourceList[i]));
        if (! (name.endsWith (".html") || name.endsWith (".js") || name.endsWith (".woff2"))) continue;
        int size = 0; const char* data = BinaryData::getNamedResource (BinaryData::namedResourceList[i], size);
        dir.getChildFile (name).replaceWithData (data, (size_t) size);
    }
    web.goToURL (juce::URL (dir.getChildFile ("index.html")).toString (false));
   #else
    web.goToURL (juce::WebBrowserComponent::getResourceProviderRoot());
   #endif
    startTimerHz (30);
}

KaleidromeEditor::~KaleidromeEditor() { stopTimer(); }

void KaleidromeEditor::resized() { web.setBounds (getLocalBounds()); }

std::optional<juce::WebBrowserComponent::Resource> KaleidromeEditorResource (const juce::String& url)
{
    auto path = url.fromFirstOccurrenceOf ("/", false, false).upToFirstOccurrenceOf ("?", false, false);
    if (url == "/" || path.isEmpty()) path = "index.html";
    const auto name = path.fromLastOccurrenceOf ("/", false, false);
    for (int i = 0; i < BinaryData::namedResourceListSize; ++i)
    {
        if (name != BinaryData::getNamedResourceOriginalFilename (BinaryData::namedResourceList[i])) continue;
        int size = 0;
        const char* data = BinaryData::getNamedResource (BinaryData::namedResourceList[i], size);
        if (! data) return std::nullopt;
        std::vector<std::byte> bytes ((size_t) size);
        std::memcpy (bytes.data(), data, (size_t) size);
        juce::String mime = "application/octet-stream";
        if (name.endsWith (".html")) mime = "text/html";
        else if (name.endsWith (".js")) mime = "text/javascript";
        else if (name.endsWith (".css")) mime = "text/css";
        else if (name.endsWith (".woff2")) mime = "font/woff2";
        else if (name.endsWith (".json")) mime = "application/json";
        return juce::WebBrowserComponent::Resource { std::move (bytes), mime };
    }
    return std::nullopt;
}

std::optional<juce::WebBrowserComponent::Resource> KaleidromeEditor::getResource (const juce::String& url) { return KaleidromeEditorResource (url); }

// ---------------------------------------------------------------- analysers (WebAudio AnalyserNode style: Blackman window, smoothing, dB)
KaleidromeEditor::Analyser::Analyser (int n, float t) : N (n), tau (t)
{
    int order = 0; while ((1 << order) < n) ++order;
    fft = std::make_unique<juce::dsp::FFT> (order);
    win.resize ((size_t) n); buf.assign ((size_t) n * 2, 0.f); smooth.assign ((size_t) n / 2, 0.f);
    const double a = .16, a0 = .5 * (1 - a), a1 = .5, a2 = a * .5;
    for (int i = 0; i < n; ++i) win[(size_t) i] = (float) (a0 - a1 * std::cos (kd::TAU * i / n) + a2 * std::cos (2 * kd::TAU * i / n));
}

juce::String KaleidromeEditor::Analyser::spectrum (const kd::Engine::Ring& r, double sr)
{
    const int w = r.w.load (std::memory_order_acquire);
    for (int i = 0; i < N; ++i) buf[(size_t) i] = r.d[(w - N + i + kd::Engine::kRing) & (kd::Engine::kRing - 1)] * win[(size_t) i];
    std::fill (buf.begin() + N, buf.end(), 0.f);
    fft->performFrequencyOnlyForwardTransform (buf.data(), true);
    for (int k = 0; k < N / 2; ++k) smooth[(size_t) k] = tau * smooth[(size_t) k] + (1 - tau) * buf[(size_t) k] / (float) N;
    uint8_t out[256];
    const double nyq = sr / 2;
    for (int j = 0; j < 256; ++j)
    {
        const double f = 20 * std::pow (nyq / 20, j / 255.0), kf = f / nyq * (N / 2);
        const int k0 = juce::jlimit (0, N / 2 - 1, (int) kf), k1 = std::min (N / 2 - 1, k0 + 1); const float fr = (float) (kf - k0);
        const float mag = smooth[(size_t) k0] * (1 - fr) + smooth[(size_t) k1] * fr;
        const float db = 20 * std::log10 (mag + 1e-12f);
        out[j] = (uint8_t) juce::jlimit (0, 255, (int) std::lround ((db + 140) / 140 * 255));
    }
    return juce::Base64::toBase64 (out, sizeof (out));
}

juce::String KaleidromeEditor::wave (const kd::Engine::Ring& r, int count, int stride)
{
    const int w = r.w.load (std::memory_order_acquire);
    std::vector<int16_t> s ((size_t) count);
    for (int i = 0; i < count; ++i)
    {
        const float v = r.d[(w - (count - i) * stride + kd::Engine::kRing) & (kd::Engine::kRing - 1)];
        s[(size_t) i] = (int16_t) juce::jlimit (-32767, 32767, (int) std::lround (v * 16384)); // ±2.0 full scale
    }
    return juce::Base64::toBase64 (s.data(), s.size() * sizeof (int16_t));
}

// ---------------------------------------------------------------- page ↔ plugin
// Messages travel as UTF-8 JSON, base64-encoded in chunks of 2400 bytes (3200 characters). JUCE's Linux web view
// pipes messages between processes and loses any message that is not fully in the pipe when read (only writes up to
// 4 KB are atomic); small ASCII chunks keep every platform on the same, safe path.
void KaleidromeEditor::emit (const juce::var& v)
{
    const auto s = juce::JSON::toString (v, true);
    const auto* bytes = s.toRawUTF8(); const size_t len = s.getNumBytesAsUTF8();
    const size_t step = 2400; const int n = (int) std::max<size_t> (1, (len + step - 1) / step), id = ++chunkId;
    for (int i = 0; i < n; ++i)
    {
        const size_t off = (size_t) i * step, sz = std::min (step, len - std::min (len, off));
        auto* o = new juce::DynamicObject();
        o->setProperty ("type", "chunk"); o->setProperty ("id", id); o->setProperty ("i", i); o->setProperty ("n", n);
        o->setProperty ("d", juce::Base64::toBase64 (bytes + off, sz));
        web.emitEventIfBrowserIsVisible ("kd", juce::var (o));
    }
}

void KaleidromeEditor::sendInit()
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("type", "init");
    o->setProperty ("snapshot", proc.getSnapshot());
    o->setProperty ("settings", proc.getSettings());
    juce::Array<juce::var> mv; for (int i = 0; i < 8; ++i) mv.add (proc.macroParam (i)->get());
    o->setProperty ("macros", mv);
    o->setProperty ("sr", proc.getSampleRate() > 0 ? proc.getSampleRate() : 48000.0);
    o->setProperty ("version", JucePlugin_VersionString);
    emit (juce::var (o));
    seenSerial = proc.stateSerial.load();
}

void KaleidromeEditor::onUiEvent (const juce::var& v)
{
    const auto t = v["t"].toString();
    if (t == "chunk")
    {
        const int id = (int) v["id"], i = (int) v["i"], n = (int) v["n"];
        auto& parts = inChunks[id];
        if (parts.isEmpty()) for (int k = 0; k < n; ++k) parts.add ({});
        if (i >= 0 && i < parts.size()) parts.set (i, v["d"].toString().isEmpty() ? "=" : v["d"].toString());
        bool done = true; for (auto& p : parts) if (p.isEmpty()) { done = false; break; }
        if (done)
        {
            juce::MemoryOutputStream mo;
            for (auto& p : parts) if (p != "=") juce::Base64::convertFromBase64 (mo, p);
            inChunks.erase (id);
            onUiEvent (juce::JSON::parse (juce::String::fromUTF8 (static_cast<const char*> (mo.getData()), (int) mo.getDataSize())));
        }
        if (inChunks.size() > 64) inChunks.clear(); // drop anything that never completed
        return;
    }
    if (t == "ready") { ready = true; awaitingAck = false; sendInit(); }
    else if (t == "ack") awaitingAck = false;
    else if (t == "state") proc.applySnapshot (v["json"].toString());
    else if (t == "macro")
    {
        const int i = (int) v["i"];
        if (i >= 0 && i < 8) proc.macroParam (i)->setValueNotifyingHost ((float) (double) v["v"]);
    }
    else if (t == "gesture")
    {
        const int i = (int) v["i"];
        if (i >= 0 && i < 8) { if ((bool) v["on"]) proc.macroParam (i)->beginChangeGesture(); else proc.macroParam (i)->endChangeGesture(); }
    }
    else if (t == "midi")
    {
        kd::MidiMsg m {}; const auto ty = v["type"].toString();
        m.ch = (uint8_t) juce::jlimit (1, 16, (int) v["ch"]); m.a = (uint8_t) juce::jlimit (0, 127, (int) v["a"]); m.b = (uint8_t) juce::jlimit (0, 127, (int) v["b"]);
        m.f = (float) (double) v["a"];
        if (ty == "on") m.type = 0; else if (ty == "off") m.type = 1; else if (ty == "cc") m.type = 2; else if (ty == "bend") m.type = 3; else if (ty == "at") m.type = 4; else return;
        proc.getEngine().injectMidi (m);
    }
    else if (t == "settings") proc.applySettings (v["settings"]);
}

void KaleidromeEditor::timerCallback()
{
    if (! ready) return;
    if (proc.stateSerial.load() != seenSerial) sendInit();
    // never queue frames faster than the page draws them (slow machines, hidden windows)
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (awaitingAck && now - lastSendMs < 1000) return;
    auto& e = proc.getEngine();
    const double sr = proc.getSampleRate() > 0 ? proc.getSampleRate() : 48000.0;
    auto* o = new juce::DynamicObject();
    o->setProperty ("type", "frame");
    o->setProperty ("beat", e.dispBeat.load()); o->setProperty ("bpm", e.dispBpm.load()); o->setProperty ("playing", e.dispPlaying.load());
    o->setProperty ("lat", e.latencySamples()); o->setProperty ("sr", sr);
    juce::Array<juce::var> mv, ctrl, vow;
    for (int i = 0; i < 8; ++i)
    {
        mv.add (e.macroOut[i].load());
        juce::Array<juce::var> c; for (int k = 0; k < 7; ++k) c.add (e.ctrlOut[i][k].load()); ctrl.add (c);
        vow.add (e.vowelPos[i].load());
    }
    o->setProperty ("macros", mv); o->setProperty ("ctrl", ctrl); o->setProperty ("vowel", vow);
    // meter over the last 2048 samples
    {
        const int w = e.ringL.w.load (std::memory_order_acquire); double pl = 0, pr = 0, sl = 0, s2 = 0, lr = 0;
        for (int i = 0; i < 2048; ++i)
        {
            const int k = (w - 2048 + i + kd::Engine::kRing) & (kd::Engine::kRing - 1);
            const double a = e.ringL.d[k], b = e.ringR.d[k];
            pl = std::max (pl, std::abs (a)); pr = std::max (pr, std::abs (b)); sl += a * a; s2 += b * b; lr += a * b;
        }
        auto* m = new juce::DynamicObject();
        m->setProperty ("pl", pl); m->setProperty ("pr", pr); m->setProperty ("sl", sl); m->setProperty ("sr", s2); m->setProperty ("lr", lr);
        o->setProperty ("meter", juce::var (m));
    }
    o->setProperty ("spec", master.spectrum (e.ringL, sr)); // left channel stands in for the AnalyserNode's downmix
    o->setProperty ("srcSpec", src.spectrum (e.ringSrc, sr));
    o->setProperty ("srcWave", wave (e.ringSrc, 256, 8));
    if (++frameCount % 15 == 1) // which slots hold audio modules (refreshed twice a second)
        if (auto st = kd::EngineState::fromJson (proc.getSnapshot()))
            for (int i = 0; i < 8; ++i) slotUsed[i] = st->slots[i].type != "none" && ! st->slots[i].info->spec.ctrl;
    juce::Array<juce::var> ss, sw;
    const auto snapNow = proc.getSnapshot();
    for (int i = 0; i < 8; ++i)
    {
        const bool used = slotUsed[i];
        ss.add (used ? juce::var (slots[(size_t) i]->spectrum (e.ringSlot[i], sr)) : juce::var());
        sw.add (used ? juce::var (wave (e.ringSlot[i], 256, 8)) : juce::var());
    }
    o->setProperty ("slotSpec", ss); o->setProperty ("slotWave", sw);
    juce::Array<juce::var> midi; kd::MidiMsg mm;
    while (e.popUiMidi (mm)) midi.add (juce::Array<juce::var> { (int) mm.type, (int) mm.ch, (int) mm.a, (int) mm.b, mm.f });
    if (! midi.isEmpty()) o->setProperty ("midi", midi);
    emit (juce::var (o));
    awaitingAck = true; lastSendMs = now;
}
