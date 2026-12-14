#pragma once
#include "CotoReverb.h"

namespace quiet
{
    template<class Processor, class Settings>
    bool compareReturns (const Settings& settings)
    {
        constexpr int block = 127;
        Processor reference, dynamic;
        reference.prepare (16000.0);
        dynamic.prepare (16000.0);
        reference.setSettings (settings);
        dynamic.setSettings (settings);
        juce::AudioBuffer<float> a (2, block), b (2, block);
        bool hasTail = false;
        for (int step = 0; step < 1730; ++step)
        {
            a.clear();
            const bool hit = step == 51 || step == 1651;
            if (hit) a.setSample (1, 41, 0.75f);
            b.makeCopyOf (a);
            enabled.store (false);
            reference.process (a.getArrayOfWritePointers(), 2, block);
            enabled.store (true);
            dynamic.process (b.getArrayOfWritePointers(), 2, block);

            if (reference.sleeping() || (hit && dynamic.sleeping())
                || ((step == 50 || step == 1650) && ! dynamic.sleeping()))
                return false;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < block; ++i)
                {
                    if (a.getSample (c, i) != b.getSample (c, i))
                        return false;
                    if (step > 51 && step < 1651 && std::abs (a.getSample (c, i)) > 1.0e-5f)
                        hasTail = true;
                }
        }
        return hasTail;
    }

    inline bool testReturns()
    {
        const auto previous = enabled.load();
        dly::Settings echo;
        echo.tempoSync = false;
        echo.timeMs = 57;
        echo.feedback = 0.18;
        echo.modTime = 0.3;
        echo.diffusion = 0.15;
        echo.offset = 0.4;
        rvb::Settings room;
        room.decaySeconds = 0.15;
        room.predelayMs = 320;
        const auto passed = compareReturns<dly::Processor> (echo)
                         && compareReturns<rvb::Processor> (room);
        enabled.store (previous);
        return passed;
    }
}
