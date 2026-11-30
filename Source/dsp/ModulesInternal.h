// Kaleidrome — internal header shared by the module implementation files
#pragma once
#include <juce_dsp/juce_dsp.h>
#include <climits>
#include "Module.h"
#include "Tables.h"

namespace kd
{
Module::Ptr makeTimeModule (const ModSpec& s, double sr);
Module::Ptr makeSpectralModule (const ModSpec& s, double sr, int fftN);
}
