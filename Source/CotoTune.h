#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <span>

// Monophonic analysis for a dry vocal. No allocation, I/O or change to the input.
// Analysis uses ~50 ms of history. It is not a measurement of monitoring latency.
namespace cototune
{
struct Pitch
{
    double hz = 0, confidence = 0;
    bool voiced() const { return hz > 0; }
};

inline Pitch detect (std::span<const float> input, double rate)
{
    if (! (rate >= 8000 && rate <= 96000)) return {};
    // Average small groups to bound the number of lags for 65–1000 Hz.
    const int stride = std::max (1, (int) (rate / 11000));
    const double fs = rate / stride;
    const int shortest = (int) (fs / 1000), longest = (int) std::ceil (fs / 65);
    const int window = 3 * longest + 2;
    if (input.size() < (size_t) (window * stride)) return {};
    input = input.last ((size_t) (window * stride));
    // fs < 22000 Hz, so longest <= 339, window <= 1019 and lag <= 340.
    std::array<double, 1024> data {};
    double mean = 0;
    for (int i = 0; i < window; ++i)
    {
        double sum = 0;
        for (int j = 0; j < stride; ++j) sum += input[(size_t) (i * stride + j)];
        data[i] = sum / stride;
        mean += data[i];
    }
    mean /= window;
    double energy = 0;
    for (int i = 0; i < window; ++i)
    {
        data[i] -= mean;
        energy += data[i] * data[i];
    }
    if (! std::isfinite (energy) || energy < window * 1.0e-6) return {};

    std::array<double, 344> score {};
    double best = 0;
    for (int lag = shortest - 1; lag <= longest + 1; ++lag)
    {
        double dot = 0, norm = 0;
        for (int i = 0; i < 2 * longest; ++i)
        {
            const double a = data[i], b = data[i + lag];
            dot += a * b;
            norm += a * a + b * b;
        }
        score[lag] = norm > 0 ? 2 * dot / norm : 0;
        best = std::max (best, score[lag]);
    }
    // Prefer the first strong period over its multiples. Refine between samples.
    for (int lag = shortest; lag <= longest; ++lag)
    {
        const double a = score[lag - 1], b = score[lag], c = score[lag + 1];
        if (b < std::max (0.72, 0.90 * best) || b <= a || b < c) continue;
        const double period = lag + 0.5 * (a - c) / (a - 2 * b + c);
        const double hz = fs / period;
        if (hz >= 64.8 && hz <= 1002) return { hz, b };
        return {};
    }
    return {};
}

enum class Scale { chromatic, major, naturalMinor };

// Tonic is a pitch class (C = 0). Exact ties resolve to the lower note.
inline double correctionCents (Pitch pitch, int tonic, Scale scale, double amount)
{
    if (! pitch.voiced() || ! std::isfinite (pitch.hz) || ! std::isfinite (amount)) return 0;
    constexpr std::array<int, 12> major { 1,0,1,0,1,1,0,1,0,1,0,1 };
    constexpr std::array<int, 12> minor { 1,0,1,1,0,1,0,1,1,0,1,0 };
    const double midi = 69 + 12 * std::log2 (pitch.hz / 440.0);
    if (! std::isfinite (midi)) return 0;
    double delta = 12;
    const int note = (int) std::floor (midi);
    for (int i = note - 2; i <= note + 2; ++i)
    {
        const int step = ((i - tonic % 12) % 12 + 12) % 12;
        if (scale == Scale::major && ! major[step]) continue;
        if (scale == Scale::naturalMinor && ! minor[step]) continue;
        if (std::abs (i - midi) + 1e-9 < std::abs (delta)) delta = i - midi;
    }
    return delta * 100 * std::clamp (amount, 0.0, 1.0);
}
}
