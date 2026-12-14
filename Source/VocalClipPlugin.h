#pragma once
#include "VocalEdits.h"
#include "CotoReverb.h"

namespace vocal
{
struct Processor
{
    Edits edits { juce::ValueTree() };
    double start = 0, offset = 0, speed = 1, duration = 0, bpm = 120, outFade = 0;

    void prepare (double sampleRate)
    {
        rate = sampleRate > 0 ? sampleRate : 44100.0;
        verb.reset();
        for (auto w : edits.words)
        {
            if (w.fx == Edits::hall && ! verb)
            {
                verb = std::make_unique<rvb::Processor>();
                verb->prepare (rate);
                rvb::Settings s;
                s.dry = 0;
                s.wet = 0.45;
                verb->setSettings (s);
            }
            if (w.fx == Edits::quarter || w.fx == Edits::eighth)
            {
                auto& d = delays[w.fx - 1];
                int n = std::max (1, juce::roundToInt (rate * 60.0 / juce::jlimit (40.0, 400.0, bpm) / w.fx));
                if (d.buffer.getNumSamples() != n)
                    d.buffer.setSize (2, n);
            }
        }
        hp = (float) rvb::onePoleCoef (480.0, rate);
        lp = (float) rvb::onePoleCoef (3100.0, rate);
        reset();
    }

    void reset()
    {
        for (auto& d : delays) { d.buffer.clear(); d.pos = 0; }
        if (verb) verb->reset();
        for (auto& f : filters) f = {};
        nextTime = -1;
    }

    void process (juce::AudioBuffer<float>& buffer, int startSample, int numSamples, double at)
    {
        if (numSamples <= 0) return;
        const juce::ScopedNoDenormals noDenormals;
        const int channels = std::min (2, buffer.getNumChannels());
        if (! channels) return;
        if (nextTime >= 0 && std::abs (nextTime - at) > 2.0 / rate)
            reset();
        nextTime = at + numSamples / rate;

        constexpr int block = 256;
        float left[block], right[block];
        float* send[] { left, right };
        for (int base = 0; base < numSamples; base += block)
        {
            const int count = std::min (block, numSamples - base);

            // For dense edits only, reject words outside this block once.
            // Clip speed is positive, so source time increases. Use the exact
            // source-time arithmetic below at both endpoints.
            Edits::Word active[Edits::maxWords];
            auto* words = edits.words.data();
            size_t numWords = edits.words.size();
            if (numWords > 8 && numWords <= Edits::maxWords && count > 1)
            {
                const double first = offset + ((at - start) + base / rate) * speed;
                const double last = offset + ((at - start) + (base + count - 1) / rate) * speed;
                numWords = 0;
                for (const auto& w : edits.words)
                    if (w.to > first && w.from <= last)
                        active[numWords++] = w;
                words = active;
            }

            for (int i = 0; i < count; ++i)
            {
                const double t = (at - start) + (base + i) / rate;
                const double source = offset + t * speed;
                // The engine clip includes room for tails. Never pass any later
                // source samples (e.g. the next take of a continuous recording).
                const bool inside = t >= -0.5 / rate && t < duration - 0.5 / rate;
                float gain = inside ? juce::Decibels::decibelsToGain ((float) edits.dbAt (source)) : 0.0f;
                if (outFade > 0 && t > duration - outFade)
                {
                    const double a = juce::jlimit (0.0, 1.0, (duration - t) / outFade);
                    gain *= (float) (a * a * (3.0 - 2.0 * a));
                }

                float level[5] {};
                for (size_t j = 0; j < numWords; ++j)
                {
                    const auto& w = words[j];
                    if (source >= w.from && source < w.to)
                    {
                        const double edge = std::min (source - w.from, w.to - source) / speed;
                        level[w.fx] = std::max (level[w.fx], (float) std::min (1.0, edge / 0.004));
                    }
                }
                for (int ch = 0; ch < channels; ++ch)
                {
                    auto& sample = buffer.getWritePointer (ch, startSample + base)[i];
                    const float input = sample * gain;
                    auto& f = filters[ch];
                    f.low += hp * (input - f.low);
                    f.mid += lp * (input - f.low - f.mid);
                    sample = input + (1.5f * f.mid - input) * level[Edits::phone];
                    send[ch][i] = sample * level[Edits::hall];
                    for (int k = 0; k < 2; ++k)
                    {
                        auto& d = delays[k];
                        if (d.buffer.getNumSamples() == 0) continue;
                        auto& echo = d.buffer.getWritePointer (ch)[d.pos];
                        sample += echo;
                        echo = input * level[k + 1] * 0.48f + echo * 0.32f;
                    }
                }
                for (auto& d : delays)
                    if (++d.pos >= d.buffer.getNumSamples()) d.pos = 0;
            }
            if (verb)
            {
                verb->process (send, channels, count);
                for (int ch = 0; ch < channels; ++ch)
                    buffer.addFrom (ch, startSample + base, send[ch], count);
            }
        }
    }

private:
    struct Echo { juce::AudioBuffer<float> buffer; int pos = 0; } delays[2];
    struct Filter { float low = 0, mid = 0; } filters[2];
    std::unique_ptr<rvb::Processor> verb;
    float hp = 0, lp = 0;
    double rate = 44100.0, nextTime = -1.0;
};
}

// A local processor on a generated WaveAudioClip, upstream of channel and insert FX.
// Configured before attachment. The compiler replaces the node when its recipe changes,
// so the audio thread never reads the shared song or takes a lock.
class VocalClipPlugin final : public te::Plugin
{
public:
    explicit VocalClipPlugin (te::PluginCreationInfo info) : te::Plugin (info) {}
    ~VocalClipPlugin() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return NEEDS_TRANS ("Word effects"); }
    static inline const char* xmlTypeName = "cotovocalclip";
    juce::String getName() const override { return "Word effects"; }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getShortName (int) override { return getName(); }
    juce::String getSelectableDescription() override { return getName(); }
    int getNumOutputChannelsGivenInputs (int n) override { return n; }
    BusLayout getBusses() const override { return BusLayout::singleStereoInOut(); }
    bool takesMidiInput() override { return false; }
    bool takesAudioInput() override { return true; }
    bool producesAudioWhenNoAudioInput() override { return true; }
    void restorePluginStateFromValueTree (const juce::ValueTree&) override {}
    void deinitialise() override {}

    vocal::Processor processor;
    void initialise (const te::PluginInitialisationInfo& info) override { processor.prepare (info.sampleRate); }
    void reset() override { processor.reset(); }
    void applyToBuffer (const te::PluginRenderContext& rc) override
    {
        if (rc.destBuffer)
            processor.process (*rc.destBuffer, rc.bufferStartSample, rc.bufferNumSamples, rc.editTime.getStart().inSeconds());
    }
};
