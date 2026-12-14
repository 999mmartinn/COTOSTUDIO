#pragma once
#include "VocalClipPlugin.h"

namespace vocal
{
inline bool testClipEdits()
{
    juce::ValueTree source ("PCLIP");
    source.setProperty ("gainPoints", "1,0;1.4,-12;1.8,0", nullptr);
    source.setProperty ("wordFx", "1.1,1.3,1", nullptr);
    Edits envelope (source);
    if (std::abs (envelope.dbAt (1.2) + 6.0) > 1.0e-6
        || envelope.tail (1, 0.4, 2) <= 0 || envelope.tail (1.4, 0.2, 1) != 0)
        return false;

    auto copy = source.createCopy();
    copy.setProperty ("gainPoints", envelope.encode (true), nullptr);
    copy.setProperty ("wordFx", envelope.encode (false), nullptr);
    Processor fx;
    fx.edits = Edits (copy);
    fx.start = 7;
    fx.speed = 2;
    fx.offset = 1;
    fx.duration = 0.4;
    fx.bpm = 120;
    fx.prepare (48000);

    juce::AudioBuffer<float> data (1, 32000);
    data.clear();
    auto* p = data.getWritePointer (0);
    p[4800] = 1;    // selected at file second 1.2
    p[9600] = 1;    // outside the word
    p[21600] = 1;   // after the clip, never pass into an FX tail
    fx.process (data, 0, 16384, 7);
    fx.process (data, 16384, 32000 - 16384, 7 + 16384.0 / 48000);
    auto matches = [] (float a, float b) { return std::abs (a - b) < 1.0e-5f; };
    return matches (p[4800], juce::Decibels::decibelsToGain (-6.0f))
        && matches (p[9600], juce::Decibels::decibelsToGain (-12.0f))
        && matches (p[21600], 0) && matches (p[28800], 0.48f * p[4800]);
}
}
