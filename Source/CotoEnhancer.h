#pragma once
#include "CotoComp.h"

namespace morefx
{
class Enhancer
{
public:
    void prepare (double hz, float initial)
    {
        sampleRate = hz;
        for (int c = 0; c < 2; ++c)
            lowA[c] = lowB[c] = highA[c] = highB[c] = 0.0f;

        for (auto& b : bands)
            b.value = 0.0f;

        limiter.value = 0.0f;
        smoothedAmount = initial;
    }

    // Each flavour leans on different bands (low, mid, high): A even, B fuller low end,
    // C brighter and more present (vocals), D strongest overall.
    static constexpr float weights[4][3] = { { 1.0f, 1.0f, 1.0f }, { 1.35f, 0.9f, 0.8f }, { 0.8f, 1.05f, 1.35f }, { 1.35f, 1.25f, 1.35f } };

    void process (float* const* data, int channels, int n, int mode, float target)
    {
        const auto& w = weights[juce::jlimit (0, 3, mode)];

        auto onePole = [this] (float hz) { return 1.0f - std::exp (-juce::MathConstants<float>::twoPi * hz / (float) sampleRate); };
        const float lowCoef = onePole (200.0f), highCoef = onePole (3000.0f);

        for (auto& b : bands)
            b.setTimes (sampleRate, 10.0f, 150.0f);

        limiter.setTimes (sampleRate, 0.0f, 120.0f);

        for (int i = 0; i < n; ++i)
        {
            smoothedAmount += (target - smoothedAmount) * 0.001f;
            float split[2][3];
            float level[3] = {};

            for (int c = 0; c < channels; ++c)
            {
                const float x = data[c][i];
                lowA[c] += (x - lowA[c]) * lowCoef;          lowB[c] += (lowA[c] - lowB[c]) * lowCoef;
                highA[c] += (x - highA[c]) * highCoef;       highB[c] += (highA[c] - highB[c]) * highCoef;
                split[c][0] = lowB[c];
                split[c][1] = highB[c] - lowB[c];
                split[c][2] = x - highB[c];

                for (int b = 0; b < 3; ++b)
                    level[b] = juce::jmax (level[b], std::abs (split[c][b]));
            }

            // Upward compression: quiet parts of each band come up (up to +12 dB); loud ones are
            // only eased a little (2 dB at most), so it gets fuller and louder, never quieter.
            float bandGain[3];

            for (int b = 0; b < 3; ++b)
            {
                const float envDb = juce::Decibels::gainToDecibels (bands[b].process (level[b]), -80.0f);
                const float wanted = juce::jlimit (-2.0f, 12.0f, (-20.0f - envDb) * 0.5f);
                bandGain[b] = juce::Decibels::decibelsToGain (wanted * smoothedAmount * w[b] * (envDb > -70.0f ? 1.0f : 0.0f));
            }

            float out[2];
            float peak = 0.0f;

            for (int c = 0; c < channels; ++c)
            {
                out[c] = split[c][0] * bandGain[0] + split[c][1] * bandGain[1] + split[c][2] * bandGain[2];
                peak = juce::jmax (peak, std::abs (out[c]));
            }

            // A safety limiter at about -0.3 dB.
            const float env = limiter.process (peak);
            const float g = env > 0.966f ? 0.966f / env : 1.0f;

            for (int c = 0; c < channels; ++c)
                data[c][i] = out[c] * g;
        }
    }
private:
    double sampleRate = 44100.0;
    float lowA[2] {}, lowB[2] {}, highA[2] {}, highB[2] {};   // band splitting (two one-pole stages each)
    morefx::Follower bands[3], limiter;
    float smoothedAmount = 0.0f;
};
}
