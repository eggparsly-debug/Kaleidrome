// Kaleidrome — module interface. One Module instance processes one stereo signal in place.
#pragma once

#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include "DspCommon.h"

namespace kd
{
struct Scale
{
    std::vector<double> cents { 0, 200, 300, 500, 700, 900, 1000 };
    double period = 1200;
    int root = 62; // MIDI note of the root
    double rootHz() const { return 440.0 * std::pow (2.0, (root - 69) / 12.0); }
    double deg (int d) const
    {
        const int n = (int) cents.size();
        const int o = (int) std::floor ((double) d / n), i = pmodi (d, n);
        return o * period + cents[(size_t) i];
    }
};

struct ProcCtx
{
    double sr = 48000;
    double time = 0;   // engine clock (seconds) at the first sample of this block
    double beat = 0;   // beat position at the first sample
    double bpm = 120;
    bool playing = true;
    const float* srcL = nullptr; // source-track bus for this block (two-source modules)
    const float* srcR = nullptr;
    const Scale* scale = nullptr;
    double beatAt (int i) const { return beat + i * bpm / 60.0 / sr; }
};

struct ParamSpec { std::string id; bool sel = false; float min = 0, max = 1, def = 0; int nopts = 0; };

struct ModSpec
{
    std::string type, name;
    bool ep = false, src = false, ctrl = false;
    int outs = 0, lat = 0; // lat -1 = set by the FFT size
    std::vector<ParamSpec> params;
    int idx (const char* id) const
    {
        for (size_t i = 0; i < params.size(); ++i) if (params[i].id == id) return (int) i;
        return -1;
    }
};

struct ArpNote { int s = 0; double c = 0; int l = 1; };
struct VoiceEvent { double t; int cons; bool ncl; }; // cons = index into consonant table

class Module : public juce::ReferenceCountedObject
{
public:
    using Ptr = juce::ReferenceCountedObjectPtr<Module>;
    ~Module() override = default;

    // effective parameter values, in spec order (selects as integer-valued floats)
    virtual void setParams (const float* v) = 0;
    virtual void process (float* L, float* R, int n, const ProcCtx& c) = 0;
    virtual int latency() const { return 0; }

    // hooks the engine drives for particular modules (default: ignored)
    virtual void setNotes (const ArpNote*, int, double /*rootHz*/, int /*L*/) {}
    virtual void setResonators (const float (*)[3], int) {}
    virtual void setTune (double /*pc*/, const double* /*chord3*/, double /*rootHz*/) {}
    virtual void setSteps (const float*, int) {}
    virtual void addVoiceEvents (const VoiceEvent*, int) {}
    virtual void setForm (const float (*)[3]) {}       // five formants: freq, bandwidth, amplitude
    virtual bool popOnset (double& /*t*/) { return false; }
    virtual float envLevel (bool /*rms*/, bool /*fromSource*/) { return 0; }
};

Module::Ptr makeModule (const ModSpec& spec, double sr, int fftN);

// consonant names, in the order used by VoiceEvent::cons
extern const char* const kConsNames[];
int consIndex (const std::string& c);
} // namespace kd
