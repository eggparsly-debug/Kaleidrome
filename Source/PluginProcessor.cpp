#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <BinaryData.h>

KaleidromeProcessor::KaleidromeProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                          .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false))
{
    for (int i = 0; i < 8; ++i)
    {
        auto* p = new juce::AudioParameterFloat (juce::ParameterID { "macro" + juce::String (i + 1), 1 }, "Macro " + juce::String (i + 1),
                                                 juce::NormalisableRange<float> (0.f, 1.f), 0.f);
        macros[(size_t) i] = p;
        addParameter (p);
    }
    snapshotJson = juce::String::fromUTF8 (BinaryData::default_json, BinaryData::default_jsonSize);
    engine.setState (kd::EngineState::fromJson (snapshotJson));
    if (auto st = kd::EngineState::fromJson (snapshotJson))
        for (int i = 0; i < 8; ++i) if (! st->macroAuto[i]) macros[(size_t) i]->setValueNotifyingHost (st->macroInit[i]);
    startTimerHz (10);
}

KaleidromeProcessor::~KaleidromeProcessor() { stopTimer(); }

void KaleidromeProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    engine.prepare (sampleRate, samplesPerBlock);
    scratch.setSize (2, std::max (1, samplesPerBlock));
    setLatencySamples (engine.latencySamples());
    lastLatency = engine.latencySamples();
}

bool KaleidromeProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet(), in = layouts.getMainInputChannelSet();
    if (out != juce::AudioChannelSet::stereo()) return false;
    if (in != juce::AudioChannelSet::stereo() && in != juce::AudioChannelSet::mono()) return false;
    if (layouts.inputBuses.size() > 1)
    {
        const auto sc = layouts.getChannelSet (true, 1);
        if (! sc.isDisabled() && sc != juce::AudioChannelSet::stereo() && sc != juce::AudioChannelSet::mono()) return false;
    }
    return true;
}

void KaleidromeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    auto mainIn = getBusBuffer (buffer, true, 0);
    auto mainOut = getBusBuffer (buffer, false, 0);
    // mono input: duplicate into the right channel
    if (mainIn.getNumChannels() == 1 && mainOut.getNumChannels() > 1) mainOut.copyFrom (1, 0, mainIn, 0, 0, n);

    const float* scL = nullptr; const float* scR = nullptr;
    if (getBusCount (true) > 1 && getBus (true, 1)->isEnabled())
    {
        auto sc = getBusBuffer (buffer, true, 1);
        if (sc.getNumChannels() > 0)
        {
            if (scratch.getNumSamples() < n) scratch.setSize (2, n, false, false, true); // only if the host broke its promise
            scratch.copyFrom (0, 0, sc, 0, 0, n);
            scratch.copyFrom (1, 0, sc, sc.getNumChannels() > 1 ? 1 : 0, 0, n);
            scL = scratch.getReadPointer (0); scR = scratch.getReadPointer (1);
        }
    }
    kd::HostInfo host;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            host.hasPlayhead = true;
            if (auto b = pos->getBpm()) host.bpm = *b;
            if (auto p = pos->getPpqPosition()) { host.ppq = *p; host.ppqValid = true; }
            host.playing = pos->getIsPlaying();
        }
    float mv[8];
    for (int i = 0; i < 8; ++i) mv[i] = macros[(size_t) i]->get();
    engine.process (mainOut.getWritePointer (0), mainOut.getWritePointer (1), n, scL, scR, midi, host, mv);
    for (int c = 2; c < buffer.getNumChannels(); ++c) buffer.clear (c, 0, n);
    midi.clear();
}

void KaleidromeProcessor::timerCallback()
{
    engine.collectGarbage();
    const int lat = engine.latencySamples();
    if (lat != lastLatency) { lastLatency = lat; setLatencySamples (lat); }
}

// ---------------------------------------------------------------- state
void KaleidromeProcessor::applySnapshot (const juce::String& json)
{
    {
        const juce::ScopedLock sl (snapLock);
        if (json == snapshotJson) return;
        snapshotJson = json;
    }
    engine.setState (kd::EngineState::fromJson (json));
}

juce::String KaleidromeProcessor::getSnapshot() const { const juce::ScopedLock sl (snapLock); return snapshotJson; }

juce::var KaleidromeProcessor::getSettings() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("limit", engine.limit.load()); o->setProperty ("mono", engine.mono.load());
    o->setProperty ("quality", engine.quality.load()); o->setProperty ("srcLevel", engine.srcLevel.load());
    o->setProperty ("srcMonitor", engine.srcMonitor.load()); o->setProperty ("uiScale", uiScale);
    return juce::var (o);
}

void KaleidromeProcessor::applySettings (const juce::var& s)
{
    if (s.hasProperty ("limit")) engine.limit = (bool) s["limit"];
    if (s.hasProperty ("mono")) engine.mono = (bool) s["mono"];
    if (s.hasProperty ("srcLevel")) engine.srcLevel = (float) (double) s["srcLevel"];
    if (s.hasProperty ("srcMonitor")) engine.srcMonitor = (bool) s["srcMonitor"];
    if (s.hasProperty ("uiScale")) uiScale = (float) (double) s["uiScale"];
    if (s.hasProperty ("quality"))
    {
        const int q = juce::jlimit (0, 2, (int) s["quality"]);
        if (q != engine.quality.load()) { engine.quality = q; engine.rebuild(); }
    }
}

void KaleidromeProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("v", 1);
    o->setProperty ("snapshot", getSnapshot());
    o->setProperty ("settings", getSettings());
    juce::Array<juce::var> mv; for (auto* p : macros) mv.add (p->get());
    o->setProperty ("macros", mv);
    const auto text = juce::JSON::toString (juce::var (o), true);
    destData.replaceAll (text.toRawUTF8(), text.getNumBytesAsUTF8());
}

void KaleidromeProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    const auto text = juce::String::fromUTF8 (static_cast<const char*> (data), sizeInBytes);
    const auto v = juce::JSON::parse (text);
    if (! v.isObject()) return;
    applySettings (v["settings"]);
    const auto snap = v["snapshot"].toString();
    if (snap.isNotEmpty())
    {
        { const juce::ScopedLock sl (snapLock); snapshotJson = snap; }
        engine.setState (kd::EngineState::fromJson (snap));
    }
    if (auto* mv = v["macros"].getArray())
        for (int i = 0; i < 8 && i < mv->size(); ++i) macros[(size_t) i]->setValueNotifyingHost ((float) (double) (*mv)[i]);
    ++stateSerial;
}

juce::AudioProcessorEditor* KaleidromeProcessor::createEditor() { return new KaleidromeEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KaleidromeProcessor(); }
