# Kaleidrome

A sound-design effects plugin (VST3) built for Cakewalk: an 8-slot rack of spectral, vocal, rhythmic and
two-source effects, driven by 8 automatable macros, controller modules (LFO, envelope follower, MIDI controller,
randomizer), a scale definer and MIDI input.

Kaleidrome began as a browser prototype (kept in [`prototype/`](prototype/)). This repository ports its DSP to C++
with JUCE 8 and uses the prototype's interface as the plugin editor, so the sound, the presets and the layout
carry over.

## Install (Windows)

1. Open the latest successful run under **Actions → Build** (or a release, once tagged) and download
   **Kaleidrome-Windows.zip**.
2. Unzip it and copy `Kaleidrome.vst3` to `C:\Program Files\Common Files\VST3\`.
3. In Cakewalk: **Utilities → Cakewalk Plug-in Manager → Scan VST Plug-ins**. Kaleidrome appears under audio effects.

`Kaleidrome.exe` is a standalone version for trying it outside the DAW. The editor uses Microsoft Edge WebView2,
which Windows 10 and 11 already include.

## Using it in Cakewalk

- **Macros → envelopes.** Macro 1–8 are the plugin's automatable parameters. Add an automation envelope on the
  track and pick *Kaleidrome → Macro N*. Turning a knob with automation write-enabled records it.
- **MIDI.** Insert a MIDI track, set its output to Kaleidrome, and enable MIDI input on the plugin (the MIDI
  button in its header). The arpeggiator, voicebox, comb filter, resonator bank, LFO restart and the source synth
  each follow their own MIDI channel. The *MIDI routing* panel shows every module's channel. The on-screen keyboard
  plays the plugin too.
- **Source track (two-source effects).** Ring mod, cross FM, reshape and spectral morph read a second signal. Pick
  *Sidechain input* and send another track to Kaleidrome's sidechain input, or use the built-in synth or the
  main input.
- **Tempo** follows the project; tempo-synced effects lock to Cakewalk's bar position.

Presets you save live in the editor's storage (`%APPDATA%\Kaleidrome\WebView2`), so they are shared by every
Kaleidrome instance. Each project saves its own complete patch.

## What changed from the browser prototype

- The DAW provides the audio, tempo, transport and MIDI, so demo tracks, file loading and Web MIDI are gone.
- The source track can be *Sidechain input* (new), the built-in synth, or the main input.
- Controller slots (LFO, envelope follower, MIDI controller, randomizer) pass audio through at unity.
- The safety limiter looks ahead 2 ms (part of the reported latency) and never lets peaks above 0 dBFS.
- Latency is reported to the host, so Cakewalk's delay compensation keeps tracks aligned. It depends on the rack
  and the *Spectral* quality setting (about 66 ms for the heaviest presets at 48 kHz).

## Building

Needs CMake 3.22+ and a C++17 compiler. JUCE 8.0.10 is downloaded automatically.

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target Kaleidrome_VST3 Kaleidrome_Standalone
```

On Windows, JUCE links WebView2 statically and needs the WebView2 SDK; see
[`.github/workflows/build.yml`](.github/workflows/build.yml) for the two-line download, and pass
`-DJUCE_WEBVIEW2_PACKAGE_LOCATION=<folder>`. On Linux, install the packages listed in the same workflow
(`libwebkit2gtk-4.1-dev` and friends). Add `-DKD_JUCE_PATH=<path>` to use a local JUCE checkout.

## How it is organised

| Path | What |
| --- | --- |
| `Source/dsp/` | The 23 modules, ported from `prototype/fx-worklet.js` and the prototype's WebAudio graphs |
| `Source/engine/` | Snapshot (preset) parsing, routing, modulation, controllers, MIDI, voicebox language, source synth, master |
| `Source/PluginProcessor.*` | Host side: buses (stereo in/out plus a sidechain), 8 macro parameters, state |
| `Source/PluginEditor.*` | Hosts the interface in a web view and streams meters, spectra and controller values to it |
| `Resources/ui/` | The editor page, generated from the prototype by `tools/make_plugin_ui.py`; don't edit by hand |
| `Resources/specs.json` | Every module's parameters (ids, ranges, defaults), exported from the prototype |
| `prototype/` | The browser prototype: the reference for sound and behaviour |

To change the interface, edit `prototype/index.html`, then run `python3 tools/make_plugin_ui.py`.

## Testing

```
cmake -B build -DKD_BUILD_TESTS=ON && cmake --build build --target KaleidromeTests
node tools/null_test.js build/KaleidromeTests_artefacts/Release/KaleidromeTests      # C++ vs the prototype's JS DSP
build/KaleidromeTests_artefacts/Release/KaleidromeTests presets tests/data/preset_snapshots.json
```

- **Null tests** run each module in C++ and in the original JavaScript on the same input and measure the
  difference. Most modules cancel to between −48 and −139 dB. The phase-vocoder arpeggiator engines land around
  −28 to −40 dB: on noise bursts they pick between near-equal frequency bins, and float rounding can tip the choice.
  It isn't audible.
- **Preset renders** play 16 s of test music through all 40 factory presets with the macros sweeping. The test
  checks for NaNs, silence and peaks, and reports CPU (4.4% of one core on average, 8.8% at most).
- **pluginval** at strictness 8 runs in CI on Windows and Linux (audio, state, automation, buses, fuzzing).
  Locally the editor tests pass as well.

## Licence notes

Fonts: Syne and Manrope, SIL Open Font License (see `Resources/ui/fonts/`). JUCE is used under its own licence
terms (AGPLv3 or a commercial JUCE licence).
