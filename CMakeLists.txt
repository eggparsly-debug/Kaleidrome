cmake_minimum_required (VERSION 3.22)

project (Kaleidrome VERSION 0.9.0 LANGUAGES C CXX)

set (CMAKE_CXX_STANDARD 17)
set (CMAKE_CXX_STANDARD_REQUIRED ON)
set_property (GLOBAL PROPERTY USE_FOLDERS YES)

option (KD_BUILD_TESTS "Build the command-line test harness" OFF)
set (KD_JUCE_PATH "" CACHE PATH "Use a local JUCE checkout instead of downloading it")

if (KD_JUCE_PATH)
    add_subdirectory ("${KD_JUCE_PATH}" JUCE)
else ()
    include (FetchContent)
    FetchContent_Declare (JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.10
        GIT_SHALLOW ON)
    FetchContent_MakeAvailable (JUCE)
endif ()

juce_add_plugin (Kaleidrome
    COMPANY_NAME "eggparsly"
    COMPANY_WEBSITE "https://github.com/eggparsly-debug/Kaleidrome"
    PLUGIN_MANUFACTURER_CODE Eggp
    PLUGIN_CODE Kldr
    FORMATS VST3 Standalone
    PRODUCT_NAME "Kaleidrome"
    DESCRIPTION "Sound-design FX station: 8 macros, spectral, vocal and two-source effects"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    NEEDS_WEB_BROWSER TRUE
    NEEDS_WEBVIEW2 TRUE
    VST3_CATEGORIES Fx
    COPY_PLUGIN_AFTER_BUILD FALSE)

file (GLOB KD_FONTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/ui/fonts/*.woff2")
file (GLOB KD_UI_PARTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/ui/app-*.js")
juce_add_binary_data (KaleidromeData
    NAMESPACE BinaryData
    SOURCES
        Resources/specs.json
        Resources/default.json
        Resources/ui/index.html
        ${KD_UI_PARTS}
        ${KD_FONTS})

set (KD_ENGINE_SOURCES
    Source/dsp/ModulesTime.cpp
    Source/dsp/ModulesSpectral.cpp
    Source/engine/State.cpp
    Source/engine/Engine.cpp)

target_sources (Kaleidrome PRIVATE
    ${KD_ENGINE_SOURCES}
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)

target_compile_definitions (Kaleidrome PUBLIC
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

# NEEDS_WEBVIEW2 links the WebView2 loader statically on Windows (no extra DLL to ship; see .github/workflows/build.yml).
# The definition below switches JUCE's web view to that loader, which also enables the in-memory resource provider.
if (WIN32)
    target_compile_definitions (Kaleidrome PUBLIC JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
endif ()

target_link_libraries (Kaleidrome
    PRIVATE
        KaleidromeData
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

if (KD_BUILD_TESTS)
    juce_add_console_app (KaleidromeTests PRODUCT_NAME "KaleidromeTests")
    target_sources (KaleidromeTests PRIVATE ${KD_ENGINE_SOURCES} tests/TestMain.cpp)
    target_compile_definitions (KaleidromeTests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
    target_link_libraries (KaleidromeTests
        PRIVATE KaleidromeData juce::juce_audio_basics juce::juce_dsp juce::juce_audio_formats
        PUBLIC juce::juce_recommended_config_flags)
endif ()
