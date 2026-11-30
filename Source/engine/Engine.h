// Kaleidrome — the audio engine: rack routing, modulation, controllers, MIDI, source track and master.
// Message thread builds immutable "bundles" (state + module instances); the audio thread swaps them in
// lock-free and hands old ones back for deletion, so nothing is allocated or freed on the audio thread.
#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <memory>
#include <climits>
#include "State.h"

namespace kd
{
struct HostInfo
{
    double bpm = 120; double ppq = 0; bool ppqValid = false; bool playing = true; bool hasPlayhead = false;
};

struct MidiMsg { uint8_t type; uint8_t ch; uint8_t a; uint8_t b; float f; }; // type: 0 on, 1 off, 2 cc, 3 bend (f 0..1), 4 aftertouch (f 0..1)

class Engine
{
public:
    Engine();
    ~Engine();

    void prepare (double sampleRate, int maxBlock);

    // ---- message thread
    void setState (std::unique_ptr<EngineState> st);           // builds and queues a bundle
    void rebuild();                                             // e.g. after a spectral-quality change
    void collectGarbage();                                      // delete retired bundles
    int latencySamples() const { return reportedLatency.load(); }
    void injectMidi (const MidiMsg& m);                         // on-screen keyboard
    bool popUiMidi (MidiMsg& m);                                // host MIDI for the editor's display

    std::atomic<bool> limit { true }, mono { false }, srcMonitor { false };
    std::atomic<float> srcLevel { 1.f };
    std::atomic<int> quality { 1 };                             // 0/1/2 → FFT 1024/2048/4096

    // ---- audio thread
    void process (float* L, float* R, int n, const float* scL, const float* scR,
                  const juce::MidiBuffer& midi, const HostInfo& host, const float* macroParams);

    // ---- display feed (read by the editor; values written by the audio thread)
    std::atomic<float> macroOut[8];
    std::atomic<float> ctrlOut[8][8];
    std::atomic<float> vowelPos[8];
    std::atomic<double> dispBeat { 0 }, dispBpm { 120 };
    std::atomic<bool> dispPlaying { false };
    static constexpr int kRing = 4096;
    struct Ring { float d[kRing] {}; std::atomic<int> w { 0 }; void push (float x) { const int i = w.load (std::memory_order_relaxed); d[i] = x; w.store ((i + 1) & (kRing - 1), std::memory_order_release); } };
    Ring ringL, ringR, ringSrc, ringSlot[8];

    static int fftSizeFor (int q) { return q <= 0 ? 1024 : q >= 2 ? 4096 : 2048; }

private:
    struct Bundle;
    struct SlotRT;
    struct SynthVoice;
    void swapIn (Bundle* b);
    void controlTick (int m);
    void render (float* L, float* R, int m, const float* scL, const float* scR);
    void runSlot (int i, const float* inL, const float* inR, float* outL, float* outR, int m);
    void handleMidi (const MidiMsg& m, bool fromHost);
    float srcVal (int code) const;
    float cur (int slot, PKey k) const;
    void voiceAdvance (int slot, double t);
    const VStep& vbStep (int slot, long long k) const;
    void synthRender (float* L, float* R, int m);
    void synthNote (double freq, double vel, int key, double offAfter);
    void synthRelease (int key);

    double sr = 48000; int maxBlock = 512;
    std::unique_ptr<SlotRT[]> rt;
    Bundle* cur_ = nullptr;
    std::atomic<Bundle*> pending { nullptr };
    juce::AbstractFifo retireFifo { 64 }; Bundle* retireBuf[64] {};
    juce::AbstractFifo injFifo { 256 }; MidiMsg injBuf[256] {};
    juce::AbstractFifo uiFifo { 512 }; MidiMsg uiBuf[512] {};

    // message-thread copies used to decide which modules can be reused
    std::unique_ptr<EngineState> lastState;
    juce::ReferenceCountedArray<Module> keepAlive;
    Module::Ptr heldMod[8], heldModR[8]; std::string heldKey[8];
    std::atomic<int> reportedLatency { 0 };

    // runtime
    double time = 0, beat = 0, freeBeat = 0, bpm = 120, lastBlockBeat = -1e9; bool playing = true, wasPlaying = false;
    float macroVal[8] {}, macroTgt[8] {}; long long macroCell[8];
    double master[2][2] {}; // DC blocker state (x1,y1 per channel... see render)
    juce::SmoothedValue<float> outGain;
    Bq dc[2]; float limGainDb = 0; std::vector<float> limBuf[2]; int limW = 0; static constexpr int kLimLook = 96;
    float scratch[8][2][64] {};
    float srcBufL[64] {}, srcBufR[64] {};
    struct Midi
    {
        struct Held { bool on = false; int vel = 0, order = 0; } held[17][128]; // [channel][note], channel 0 unused here
        int order = 0;
        float cc[17][128] {}; float bend[17]; float at[17] {};
        struct Last { bool valid = false; int note = 0, vel = 0, ch = 0; } last[17];
        Midi() { for (auto& b : bend) b = .5f; }
    } midiState;
    // source synth
    struct SynthVoice { bool active = false; int key = -1; double f = 0, ph1 = 0, ph2 = 0, env = 0, peak = .22, t = 0, offAt = 1e18, relStart = -1, stopAt = 1e18; Bq lp; };
    SynthVoice voices[24];
    long long patCell = LLONG_MIN; bool droneOn = false;
    Rng rng { 99 };
};
} // namespace kd
