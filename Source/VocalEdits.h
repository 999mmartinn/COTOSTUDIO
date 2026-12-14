#pragma once
#include "SongModel.h"

// Positions live in file seconds, like the clip offset. Trimming, splitting, duplicating
// and stretching a clip keep the edits attached to the same part of the recording.
// One property per gesture, avoiding partial curves arriving over the network.
namespace vocal
{
struct Edits
{
    struct Point { double time, db; };
    enum Effect { quarter = 1, eighth, hall, phone };
    struct Word { double from, to; int fx; };
    static constexpr int maxPoints = 256, maxWords = 48;
    std::vector<Point> points;
    std::vector<Word> words;

    explicit Edits (const juce::ValueTree& clip)
    {
        const auto read = [&] (const char* key, int limit, auto add)
        {
            auto value = clip[key].toString();
            if (value.isEmpty() || value.length() > limit * 64)
                return;
            auto entries = juce::StringArray::fromTokens (value, ";", {});
            if (entries.size() > limit)
                return;
            for (auto& entry : entries)
            {
                auto p = juce::StringArray::fromTokens (entry, ",", {});
                if (p.size() < 2)
                    continue;
                auto a = p[0].getDoubleValue(), b = p[1].getDoubleValue();
                if (a >= 0.0 && a < 1.0e8 && std::isfinite (b))
                    add (a, b, p.size() >= 3 ? p[2].getIntValue() : 0);
            }
        };
        read ("gainPoints", maxPoints, [&] (double t, double db, int)
        {
            if (db >= song::minClipGainDb && db <= song::maxClipGainDb
                && (points.empty() || t > points.back().time))
                points.push_back ({ t, db });
        });
        read ("wordFx", maxWords, [&] (double a, double b, int fx)
        {
            if (a < b && b < 1.0e8 && fx >= quarter && fx <= phone)
                words.push_back ({ a, b, fx });
        });
    }

    juce::String encode (bool gain) const
    {
        juce::StringArray values;
        if (gain)
        {
            for (auto p : points)
                values.add (juce::String (p.time, 9) + "," + juce::String (p.db, 3));
        }
        else
        {
            for (auto w : words)
                values.add (juce::String (w.from, 9) + "," + juce::String (w.to, 9) + "," + juce::String (w.fx));
        }
        return values.joinIntoString (";");
    }

    double dbAt (double t) const noexcept
    {
        if (points.empty()) return 0.0;
        auto next = std::lower_bound (points.begin(), points.end(), t, [] (Point p, double s) { return p.time < s; });
        if (next == points.end()) return points.back().db;
        if (next == points.begin()) return next->db;
        auto prev = next - 1;
        return prev->db + (next->db - prev->db) * (t - prev->time) / (next->time - prev->time);
    }

    double tail (double offset, double duration, double speed) const noexcept
    {
        double seconds = 0.0;
        for (auto w : words)
            if (w.fx != phone && w.to > offset && w.from < offset + duration * speed)
                seconds = std::max (seconds, std::min (duration, (w.to - offset) / speed) + 6.0 - duration);
        return seconds;
    }
};
}
