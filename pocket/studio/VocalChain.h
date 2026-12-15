#pragma once
#include "../../Source/CotoEnhancer.h"
#include "../../Source/CotoLimiter.h"
#include "../../Source/CotoDelay.h"
#include "../../Source/ParametricEQ.h"

namespace pocket
{
// Main insert values. The standalone app requires neither Tracktion nor a VST host.
struct VocalSettings
{
    static dly::Settings delayPreset (bool adlib = false)
    {
        dly::Settings d;
        d.bpm = 156;
        d.division = adlib ? 10 : 13;
        d.timeMs = d.seconds() * 1000;
        d.smoothing = 0.5;
        d.modRateHz = 2;
        d.modTime = adlib ? 0.044666667 : 0;
        d.diffusionSpread = 0;
        d.distType = dly::saturate;
        d.feedback = adlib ? 0.48900002 : 0.45847279;
        d.cutoffHz = adlib ? 2989.87793 : 4232.87744;
        d.resonance = adlib ? 0.054 : 0.059;
        d.distLevelDb = adlib ? -1.675 : -1.52726936;
        d.distKnee = 0;
        d.sampleRateHz = 1.e9; // Desktop's maximum setting disables downsampling.
        d.wet = adlib ? 0.5 : 0.149921879;
        d.tone = adlib ? 0.138 : 0.206666663;
        return d;
    }
    bool delayOn = true;
    dly::Settings echo = delayPreset();
    bool limitOn = true, compOn = true, enhanceOn = true, eqOn = true;
    int mode = 2;
    float amount = 0.047f;
    double lookaheadMs = 1.115;
    lim::Settings limiter = []
    {
        lim::Settings s;
        s.limGainDb = 0.077823326;
        s.limReleaseMs = 150;
        s.limSustainMs = 16.037701;
        s.compThreshDb = -0.026096834;
        s.compKneeDb = 13.632;
        s.compRatio = 5.3208842;
        s.compAttackMs = 0;
        s.compReleaseMs = 438.55316;
        s.compSustainMs = 0.11391553;
        s.gateGain = 0;
        s.gateThreshDb = -33.151546;
        s.gateReleaseMs = 404.41522;
        return s;
    }();
    float threshold = 0, ratio = 6.4f, gain = 0, attack = 9.9f, release = 268;
    int type = 3;
    double output = 0;
    std::array<peq::Band, peq::numBands> bands {{
        { peq::lowShelf,  0,   69.6515274, -18, 0.707 },
        { peq::peak,      0,  136.2520294,   0, 0.88682568 },
        { peq::peak,      0,  293.5529785,   0, 0.88682568 },
        { peq::peak,      0,  632.4555054,   0, 0.88682568 },
        { peq::peak,      0, 1394.2888184, 0.61, 0.88682568 },
        { peq::peak,      0, 2949.0720215, -3.52, 0.88682568 },
        { peq::highShelf, 0, 9737.9814453, -6.59, 0.707 }
    }};
};

// Run the same transfer curve and detector as the desktop compressor on the
// mono take. Keep filters warm during bypass and ramp each switch.
class VocalChain
{
public:
    void prepare (double hz, const VocalSettings& initial)
    {
        rate = hz;
        limiter.prepare (hz, 256);
        limiter.setLookaheadSamples (juce::roundToInt (initial.lookaheadMs * 0.001 * hz));
        bypassDelay.assign ((size_t) latency(), 0.f);
        pos = 0;
        enhancer.prepare (hz, initial.amount);
        echo.prepare (hz);
        eq.prepare (hz);
        follower = {};
        set (initial);
        for (auto* f : { &echoLevel, &limitWet, &enhanceWet, &compWet, &eqWet, &makeup, &threshold, &ratio })
            f->reset (hz, 0.015);
    }

    void set (const VocalSettings& s)
    {
        limiter.setSettings (s.limiter);
        limitWet.setTargetValue (s.limitOn ? 1.f : 0.f);
        enhanceWet.setTargetValue (s.enhanceOn ? 1.f : 0.f);
        mode = s.mode;
        amount = s.amount;
        auto d = s.echo;
        echoLevel.setTargetValue (s.delayOn ? (float) d.wet : 0.f);
        // Keep the dry signal independent of the smoothed stereo return.
        d.dry = 0;
        d.wet = 1;
        echo.setSettings (d);
        const double repeats = d.feedback > 0 ? 1 + std::ceil (std::log (0.001) / std::log (d.feedback)) : 1;
        tail = s.delayOn && s.echo.wet > 0
            ? juce::jmin (12.0, d.seconds() * (repeats + std::abs (d.offset)) + 0.05) : 0;
        eq.setTarget (s.bands, s.output);
        if ((type >= 4) != (s.type >= 4)) follower.value = 0;
        type = s.type;
        follower.setTimes (rate, s.attack, s.release);
        threshold.setTargetValue (s.threshold);
        ratio.setTargetValue (s.ratio);
        makeup.setTargetValue (s.gain);
        compWet.setTargetValue (s.compOn ? 1.f : 0.f);
        eqWet.setTargetValue (s.eqOn ? 1.f : 0.f);
    }

    int latency() const { return limiter.getLookaheadSamples(); }

    // Keep both paths aligned, including during a live bypass crossfade.
    void limit (float* samples, float* scratch, int n)
    {
        if (bypassDelay.empty())
            std::copy_n (samples, n, scratch);
        else
            for (int i = 0; i < n; ++i)
            {
                scratch[i] = std::exchange (bypassDelay[pos], samples[i]);
                if (++pos == bypassDelay.size()) pos = 0;
            }
        limiter.process (&samples, 1, n);
        for (int i = 0; i < n; ++i)
            samples[i] = std::lerp (scratch[i], samples[i], limitWet.getNextValue());
    }

    double echoTail() const { return tail; }

    void process (float* samples, float* right, float* const* stereo, int n)
    {
        float* scratch = stereo[0];
        const juce::ScopedNoDenormals noDenormals;
        constexpr float knees[] { 0, 3, 6, 12 };
        const bool rms = type >= 4;
        for (int i = 0; i < n; ++i)
        {
            const float x = samples[i];
            const float env = follower.process (rms ? x*x : std::abs (x));
            const float db = rms ? 10.f * std::log10 (juce::jmax (1.e-12f, env))
                                 : juce::Decibels::gainToDecibels (env, -120.f);
            const float reduction = morefx::compressDb (db, threshold.getNextValue(),
                                                        ratio.getNextValue(), knees[type % 4]);
            const float g = juce::Decibels::decibelsToGain (reduction + makeup.getNextValue());
            samples[i] = scratch[i] = std::lerp (x, x*g, compWet.getNextValue());
        }
        enhancer.process (&scratch, 1, n, mode, amount);
        for (int i = 0; i < n; ++i)
            samples[i] = scratch[i] = std::lerp (samples[i], scratch[i], enhanceWet.getNextValue());
        std::copy_n (samples, n, stereo[1]);
        echo.process (stereo, 2, n);
        for (int i = 0; i < n; ++i)
        {
            const float level = echoLevel.getNextValue();
            right[i] = stereo[1][i] = samples[i] + level * stereo[1][i];
            samples[i] = stereo[0][i] = samples[i] + level * stereo[0][i];
        }
        eq.process (stereo, 2, n);
        for (int i = 0; i < n; ++i)
        {
            const float level = eqWet.getNextValue();
            samples[i] = std::lerp (samples[i], stereo[0][i], level);
            right[i] = std::lerp (right[i], stereo[1][i], level);
        }
    }
private:
    lim::Processor limiter;
    std::vector<float> bypassDelay;
    size_t pos = 0;
    morefx::Enhancer enhancer;
    int mode = 2;
    float amount = 0;
    juce::SmoothedValue<float> limitWet, enhanceWet;
    dly::Processor echo;
    double tail = 0;
    juce::SmoothedValue<float> echoLevel;
    peq::Processor eq;
    morefx::Follower follower;
    juce::SmoothedValue<float> compWet, eqWet, makeup, threshold, ratio;
    double rate = 48000;
    int type = 3;
};
}
