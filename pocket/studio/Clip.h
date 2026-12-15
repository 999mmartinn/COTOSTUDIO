#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "Arrangement.h"

namespace pocket
{
using namespace juce;

struct Clip
{
    AudioBuffer<float> data;
    double rate = 0;
    String name;
    static constexpr int bins = 320;
    std::array<float, bins> peaks {};

    double length() const { return rate > 0 ? data.getNumSamples() / rate : 0; }

    Result read (const URL& url)
    {
        if (! url.isLocalFile()) return Result::fail ("Choose a local audio file");
        AudioFormatManager formats;
        formats.registerBasicFormats();
        auto stream = url.createInputStream (URL::InputStreamOptions (URL::ParameterHandling::inAddress));
        if (! stream) return Result::fail ("Could not open the file");
        std::unique_ptr<AudioFormatReader> reader (formats.createReaderFor (std::move (stream)));
        if (! reader || reader->lengthInSamples <= 0 || reader->numChannels < 1
            || reader->numChannels > 2 || ! (reader->sampleRate >= 8000 && reader->sampleRate <= 96000))
            return Result::fail (String::fromUTF8 ("Use mono or stereo audio at 8–96 kHz"));
        if (reader->lengthInSamples > jmin (reader->sampleRate * 300, 28800000.0 / reader->numChannels))
            return Result::fail (String::fromUTF8 ("Audio exceeds the current length limit"));
        const auto n = (int) reader->lengthInSamples;
        data.setSize ((int) reader->numChannels, n);
        if (! reader->read (&data, 0, n, 0, true, true))
            return Result::fail ("Could not read the entire audio file");
        rate = reader->sampleRate;
        name = url.getLocalFile().getFileName();
        for (int i = 0; i < bins; ++i)
        {
            const int a = (int) ((int64) i * n / bins);
            const int b = (int) ((int64) (i + 1) * n / bins);
            peaks[(size_t) i] = data.getMagnitude (a, jmax (1, b - a));
        }
        return Result::ok();
    }

    float sample (int channel, double seconds, const float* alternate = nullptr) const
    {
        const double pos = seconds * rate;
        const int i = (int) pos;
        if (i >= data.getNumSamples()) return 0;
        const float* p = alternate ? alternate : data.getReadPointer (jmin (channel, data.getNumChannels() - 1));
        return p[i] + (float) (pos - i) * (p[jmin (i + 1, data.getNumSamples() - 1)] - p[i]);
    }
};
}
