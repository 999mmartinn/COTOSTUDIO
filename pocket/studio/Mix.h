#pragma once
#include "../../Source/CotoReverb.h"

namespace pocket
{
// Tracktion faders use 6 + 20 * ln(position). Use the Main bus for vocal
// playback, independently of the recording input and its muted send.
struct Mix
{
    static constexpr double baseDb = -8.62828, mainDb = 0, templateMix = 9.2;
    static constexpr double decay = 2.5;
    float base = juce::Decibels::decibelsToGain ((float) baseDb);
    float vocal = 1, reverb = (float) (templateMix / 100);

    static rvb::Settings room()
    {
        rvb::Settings s;
        s.bpm = 156;
        s.size = s.diffusion = 1;
        s.modDepth = 0.38;
        s.decaySeconds = decay;
        // Parallel wet bus. Keep native time and filter defaults where the
        // source only stores a normalised control with no physical units.
        s.dry = 0;
        s.early = 0.4;
        s.wet = 1;
        return s;
    }
};
}
