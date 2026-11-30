// Kaleidrome — engine state, parsed from the prototype's snapshot format (presets are interchangeable).
#pragma once

#include <juce_core/juce_core.h>
#include <map>
#include "../dsp/Module.h"

namespace kd
{
// keys the engine reads by name, resolved once per module type
enum PKey
{
    kMix, kTrim, kAmt, kRest, kSync, kRate, kPhase, kWidth, kSmooth, kRetrig, kFade, kMch, kShape, kSrc, kBand, kDet, kAtt, kRelt,
    kSens, kThr, kHold, kKlo, kKhi, kCc, kMode, kChance, kBias, kSpread, kLo, kHi, kStep, kLevels, kLoop, kSeed, kTarget, kPat,
    kHits, kElen, kRot, kAuto, kOn, kVowel, kVoice, kShift, kGlide, kTrig, kLen, kMidi, kNotes, kOct, kVoicing, kMat, kBright,
    kDecay, kPitch, kSnap, kClen, kKeyCount
};

struct ModInfo
{
    ModSpec spec;
    int ix[kKeyCount];
    int get (PKey k) const { return ix[k]; }
};

// all module specs (Resources/specs.json)
class SpecTable
{
public:
    static const SpecTable& get();
    const ModInfo* find (const std::string& type) const;
    const ModInfo* none() const { return find ("none"); }
private:
    SpecTable();
    std::map<std::string, ModInfo> mods;
};

struct ValState { float base = 0; int m = -1; float d = .5f; bool bi = false, st = false; int cv = 0; };
struct VStep { char v = 0; int on = -1, co = -1; std::string onName; }; // on/co: consonant index (kConsNames), -1 none; onName keeps liquids/loci

constexpr int kSrcBase = 100; // modulation source code for controller outputs: 100 + slot*8 + out

struct SlotState
{
    const ModInfo* info = nullptr;
    std::string type = "none";
    std::vector<ValState> vals;
    bool bypass = false, par = false;
    // extras
    std::vector<ArpNote> notes;
    std::vector<float> steps;              // step sequencer
    std::vector<VStep> vsteps;             // voicebox roll (32 steps)
    std::vector<std::string> words;        // voicebox word bank
    std::map<std::string, std::vector<VStep>> wordSteps16, wordSteps8; // precomputed wordSteps(word, bar)
    std::vector<std::pair<float, float>> pts; // LFO custom shape
    bool stereo() const { for (auto& v : vals) if (v.st && v.m >= 0) return true; return false; }
};

struct SynthState
{
    int mch = 0, mapk = 0, wave = 0, wave2 = 1, oct = -1, mode = 0, rate = 4;
    float detune = .15f, cut = .55f, res = .2f, att = .02f, rel = .4f;
    std::vector<int> pat; // -1000 = rest
};

struct EngineState
{
    SlotState slots[8];
    std::string macroName[8];
    int macroAuto[8] {}; // 0 manual, 1-4 sweeps, 5 random ¼, or controller code
    float macroInit[8] {};
    bool macroHasInit = false;
    Scale scale;
    std::string srcType = "off";
    SynthState synth;
    float outDb = 0;

    // parse a snapshot (as produced by the editor's snapshot() function); returns false if unusable
    static std::unique_ptr<EngineState> fromJson (const juce::String& json);
};

// voicebox language helpers (prototype: g2p, wordSteps)
std::vector<VStep> wordSteps (const std::string& word, int n);
} // namespace kd
