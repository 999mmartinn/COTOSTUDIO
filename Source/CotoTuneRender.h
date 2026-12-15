#pragma once
#include "CotoTune.h"
#include <atomic>
#include <vector>

namespace cototune
{
enum class Style { classic, rap };

struct RapSettings
{
    double hopMs = 5, consonantThreshold = 0.60, overlap = 0.5;
};

// Offline mono preview. The dry take stays available for A/B playback.
// Never run on an audio callback: this allocates the result and looks ahead.
inline std::vector<float> renderCopy (std::span<const float> dry, double rate,
                                      int tonic, Scale scale, double amount,
                                      Style style = Style::classic,
                                      const std::atomic<bool>* cancelled = nullptr,
                                      RapSettings settings = {})
{
    std::vector<float> output (dry.begin(), dry.end());
    if (! (rate >= 8000 && rate <= 96000 && amount > 0 && std::isfinite (amount))
        || ! std::all_of (dry.begin(), dry.end(), [] (float v) { return std::isfinite (v); }))
        return output;

    const bool rap = style == Style::rap;
    if (! std::isfinite (settings.hopMs) || ! std::isfinite (settings.consonantThreshold)
        || ! std::isfinite (settings.overlap)) settings = {};
    // The local check needs 15.44 ms of period + 3 ms radius + half a hop.
    const double interval = std::clamp (settings.hopMs, 2.5, 10.0) * 0.001;
    const double threshold = std::clamp (settings.consonantThreshold, 0.0, 0.95);
    const double width = std::clamp (settings.overlap, 0.25, 1.0);
    const size_t hop = (size_t) std::round (rate * (rap ? interval : 0.01));
    const size_t half = (size_t) std::ceil (rate * 0.025);
    if (dry.size() < 2 * half + hop) return output;

    // Check both neighbouring periods around the render position. A long analysis
    // window may still report a vowel when the current sound is already a hiss.
    auto hasLocalPeriod = [&] (size_t centre, double period)
    {
        const auto lag = (size_t) std::round (period);
        const auto radius = (size_t) std::round (rate * 0.003);
        double cross = 0, power = 0;
        for (size_t i = centre - radius; i < centre + radius; ++i)
        {
            const double a = dry[i], b = dry[i - lag], c = dry[i + lag];
            cross += 2 * a * (b + c);
            power += 2 * a * a + b * b + c * c;
        }
        return power > 0 && cross > threshold * power;
    };

    auto sample = [&] (double pos)
    {
        const auto i = (size_t) pos;
        return std::lerp ((double) dry[i], (double) dry[i+1], pos - i);
    };
    double phase = 0, period = 0, change = 0;
    for (size_t start = half; start + half + hop <= dry.size(); start += hop)
    {
        if (cancelled && cancelled->load (std::memory_order_relaxed)) return {};
        const auto window = dry.subspan (start - half, 2 * half);
        auto pitch = start + half + 2 * hop > dry.size() ? Pitch{} : detect (window, rate);
        // The 25 ms margins cover a full period plus the local check.
        if (rap && pitch.voiced() && ! hasLocalPeriod (start + hop / 2, rate / pitch.hz))
            pitch = {};
        const double next = pitch.voiced() ? rate / pitch.hz : 0;
        if (next == 0 && period == 0) continue;
        const double shift = std::exp2 (correctionCents (pitch, tonic, scale, amount) / 1200) - 1;

        // A period is always shorter than the untouched 25 ms margins.
        // Fade to dry on a loss of voicing or a discontinuous pitch jump.
        const bool entering = period == 0;
        const bool leaving = ! entering && (next < period * 0.85 || next > period * 1.15);
        for (size_t j = 0; j < hop; ++j)
        {
            const size_t i = start + j;
            const double t = (j + 1.0) / hop;
            const double length = entering ? next : leaving ? period : std::lerp (period, next, t);
            const double delta = leaving ? change : std::lerp (change, shift, t);
            phase += delta / length;
            phase -= std::floor (phase);

            // Crossfade two reads one input period apart. At each wrap the
            // discontinuous read has zero weight. The timeline never moves.
            const double pos = i + length * phase;
            // Shorter overlaps limit comb filtering between dissimilar cycles.
            const double u = rap ? std::clamp ((phase - 0.5) / width + 0.5, 0.0, 1.0) : phase;
            const double blend = u * u * (3 - 2 * u);
            const double tuned = std::lerp (sample (pos), sample (pos - length), blend);
            output[i] = (float) std::lerp ((double) dry[i], tuned, entering ? t : leaving ? 1 - t : 1);
        }
        period = leaving ? 0 : next;
        change = leaving ? 0 : shift;
        if (leaving) phase = 0;
    }
    return output;
}
}
