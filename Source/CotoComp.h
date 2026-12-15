#pragma once
#include <JuceHeader.h>

namespace morefx
{
    /** A one-pole envelope follower with separate attack and release. */
    struct Follower
    {
        float value = 0.0f, attack = 0.0f, release = 0.0f;

        void setTimes (double sampleRate, float attackMs, float releaseMs)
        {
            auto coefficient = [sampleRate] (float ms) { return ms <= 0.0f ? 0.0f : std::exp (-1.0f / (float) (ms * 0.001 * sampleRate)); };
            attack = coefficient (attackMs);
            release = coefficient (releaseMs);
        }

        float process (float x) noexcept
        {
            value = x > value ? x + (value - x) * attack : x + (value - x) * release;
            JUCE_UNDENORMALISE (value);
            return value;
        }
    };

    /** Gain reduction (dB, <= 0) of a compressor at an input level, with a soft knee. */
    inline float compressDb (float inDb, float threshold, float ratio, float knee) noexcept
    {
        const float over = inDb - threshold;
        const float slope = 1.0f / juce::jmax (1.0f, ratio) - 1.0f;

        if (knee > 0.0f && std::abs (over) <= knee * 0.5f)
        {
            const float x = over + knee * 0.5f;
            return slope * x * x / (2.0f * knee);
        }

        return over > 0.0f ? slope * over : 0.0f;
    }
}
