#pragma once
#include <array>
#include <vector>
#include <map>
#include <memory>
#include <algorithm>
#include <cmath>

namespace pocket
{
struct Clip;

// Seconds on the beat and in the unmodified source, independent of the output rate.
struct Region
{
    double start = 0, source = 0, duration = 0;
    double end() const { return start + duration; }
};

struct Arrangement
{
    static constexpr int maxLayers = 3;
    std::vector<Region> parts;
    int index = 0;
    int db = 0;
    bool muted = false;
    float gain = 1;

    // Find the active region without scanning all preceding cuts per sample.
    double mapTime (double time, float& level) const
    {
        if (muted || parts.empty()) return -1;
        auto it = std::upper_bound (parts.begin(), parts.end(), time,
                                    [] (double t, const Region& r) { return t < r.start; });
        if (it == parts.begin()) return -1;
        --it;
        if (time >= it->end()) return -1;
        const double local = time - it->start;
        level = gain;
        // A split alone is transparent. Fade only exposed cut edges.
        auto joined = [] (const Region& a, const Region& b)
        {
            return std::abs (a.end() - b.start) < 1.e-9
                && std::abs (a.source + a.duration - b.source) < 1.e-9;
        };
        if (local < 0.003 && (it->source > 0 || it->start > 0)
            && (it == parts.begin() || ! joined (it[-1], *it)))
            level *= (float) (local / 0.003);
        if (it->end() - time < 0.003 && (it + 1 == parts.end() || ! joined (*it, it[1]))
            && it->source + it->duration < originalLength - 1.e-9)
            level *= (float) ((it->end() - time) / 0.003);
        return it->source + local;
    }

    double originalLength = 0;
};

struct TrackEdit
{
    Arrangement current;
    std::vector<Arrangement> undo, redo;
    std::shared_ptr<Clip> layer;
    enum Action { split, trimIn, trimOut, move, remove, reset, quieter, louder, mute, level };

    explicit TrackEdit (double length)
    {
        current.originalLength = length;
        current.parts.push_back ({ 0, 0, length });
    }

    bool apply (Action op, double at, double beatLength, int db = 0)
    {
        if (! std::isfinite (at) || at < 0 || at > beatLength) return false;
        auto next = current;
        auto& parts = next.parts;
        const int i = next.index;
        auto& part = parts[(size_t) i];
        constexpr double minLength = 0.01;
        const auto left = at - part.start, right = part.end() - at;
        switch (op)
        {
            case split:
                if (left < minLength || right < minLength || parts.size() >= 64) return false;
                part.duration = left;
                parts.insert (parts.begin() + i + 1, Region { at, part.source + left, right });
                ++next.index;
                break;
            case trimIn:
                if (left <= 0 || right < minLength) return false;
                part.source += left;
                part.start = at;
                part.duration = right;
                break;
            case trimOut:
                if (left < minLength || right <= 0) return false;
                part.duration = left;
                break;
            case move:
                if (at == part.start || (i > 0 && at < parts[(size_t) i - 1].end())
                    || at + part.duration > (i + 1 < (int) parts.size() ? parts[(size_t) i + 1].start : beatLength) + 1.e-9)
                    return false;
                part.start = at;
                break;
            case remove:
                if (parts.size() == 1) return false;
                parts.erase (parts.begin() + i);
                next.index = std::min (i, (int) parts.size() - 1);
                break;
            case reset:
                next = TrackEdit (current.originalLength).current;
                break;
            case mute: next.muted = ! next.muted; break;
            case quieter:
            case louder:
            case level:
                next.db = std::clamp (op == level ? db : next.db + (op == louder ? 1 : -1), -48, 6);
                if (next.db == current.db) return false;
                next.gain = std::pow (10.f, next.db / 20.f);
                break;
        }
        if (undo.size() >= 32) undo.erase (undo.begin());
        undo.push_back (std::move (current));
        current = std::move (next);
        redo.clear();
        return true;
    }

    void history (bool forward)
    {
        auto& from = forward ? redo : undo;
        auto& to = forward ? undo : redo;
        if (from.empty()) return;
        to.push_back (std::move (current));
        current = std::move (from.back());
        from.pop_back();
    }
};
}
