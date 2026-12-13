#pragma once
#include "SongModel.h"

// A pass is a sample window into the single verified take. Playlist fragments
// retain ordinary asset references, routing, waveform rendering and undo.
namespace vocal
{
using Sample = juce::int64;

struct Group
{
    juce::String id, hash;
    Sample period = 0, first = 0, samples = 0;
    double rate = 0.0, origin = 0.0;
    std::vector<juce::ValueTree> clips;

    int count() const { return period > 0 ? (int) (1 + (samples - 1) / period) : 0; }
    Sample length (int pass) const { return std::min (period, samples - pass * period); }
    Sample offset (int pass) const { return first + pass * period; }

    bool load (te::Edit& edit, const juce::String& group)
    {
        clips.clear();
        if (group.isEmpty())
            return false;
        id = group;
        for (auto clip : song::getClips (edit))
            if (clip["compGroup"].toString() == id && song::isAudioClip (clip))
                clips.push_back (clip);
        if (clips.empty())
            return false;
        std::sort (clips.begin(), clips.end(), [] (auto a, auto b) { return (Sample) a["compFrom"] < (Sample) b["compFrom"]; });
        auto c = clips.front();
        period = c["compPeriod"];
        first = c["compFirst"];
        samples = c["compSamples"];
        rate = c["compRate"];
        hash = c[song::ids::asset].toString();
        origin = song::beatsToSeconds (edit, c[song::ids::start]);
        if (rate < 1000 || rate > 768000 || ! std::isfinite (rate) || first < 0 || first > 1LL << 46
            || period < 1 || period > 1LL << 46 || samples < 1 || samples > 1LL << 46
            || samples / period > 100000 || hash.isEmpty())
            return false;

        // A remote trim, stretch, deletion or move must never be painted over.
        Sample next = 0;
        for (auto piece : clips)
        {
            const int pass = piece["compPass"];
            const double seconds = song::beatsToSeconds (edit, piece[song::ids::start]);
            const auto size = (Sample) std::llround ((double) piece[song::ids::duration] * rate);
            if (! juce::isPositiveAndBelow (pass, count()) || size <= 0 || next + size > length (pass)
                || (Sample) piece["compFrom"] != next || (Sample) piece["compPeriod"] != period
                || (Sample) piece["compFirst"] != first || (Sample) piece["compSamples"] != samples
                || (double) piece["compRate"] != rate || song::getClipSpeed (piece) != 1.0
                || piece[song::ids::asset].toString() != hash || piece[song::ids::ch] != c[song::ids::ch]
                || piece[song::ids::lane] != c[song::ids::lane]
                || std::abs ((seconds - origin) * rate - next) > 0.5
                || std::abs ((double) piece[song::ids::offset] * rate - offset (pass) - next) > 0.5)
                return false;
            next += size;
        }
        return next == length (0);
    }

    bool choose (te::Edit& edit, int pass, Sample a, Sample b, double fadeSeconds)
    {
        if (! load (edit, id) || ! juce::isPositiveAndBelow (pass, count()))
            return false;
        a = juce::jlimit ((Sample) 0, length (pass), a);
        b = juce::jlimit ((Sample) 0, length (pass), b);
        if (a >= b)
            return false;
        // Preflight both cuts before starting the transaction. splitClip refuses
        // sub-millisecond fragments and cuts within 0.0001 beat of an edge.
        auto beat = [&] (Sample s) { return song::secondsToBeats (edit, origin + (double) s / rate); };
        for (auto c : clips)
        {
            Sample lo = c["compFrom"];
            const auto hi = lo + (Sample) std::llround ((double) c[song::ids::duration] * rate);
            for (auto cut : { a, b })
                if (lo < cut && cut < hi)
                {
                    if (std::min (cut - lo, hi - cut) < 0.002 * rate
                        || std::min (beat (cut) - beat (lo), beat (hi) - beat (cut)) < 0.0002)
                        return false;
                    lo = cut;
                }
        }
        auto& undo = edit.getUndoManager();
        undo.beginNewTransaction();
        for (auto cut : { b, a })
            for (auto c : clips)
            {
                const Sample lo = c["compFrom"];
                const auto hi = lo + (Sample) std::llround ((double) c[song::ids::duration] * rate);
                if (lo < cut && cut < hi)
                {
                    song::splitClip (edit, c, beat (cut));
                    break;
                }
            }
        if (! load (edit, id))
        {
            undo.undoCurrentTransactionOnly();
            return false;
        }
        for (auto piece : clips)
        {
            const Sample from = piece["compFrom"];
            if (from >= a && from < b)
            {
                piece.setProperty ("compPass", pass, &undo);
                piece.setProperty (song::ids::offset, (double) (offset (pass) + from) / rate, &undo);
            }
        }
        for (size_t i = 1; i < clips.size(); ++i)
        {
            auto prev = clips[i - 1], next = clips[i];
            Sample edge = next["compFrom"];
            if (edge < a || edge > b)
                continue;
            const double fade = (int) prev["compPass"] == (int) next["compPass"] ? 0.0 :
                std::min ({ fadeSeconds, 0.5 * (double) prev[song::ids::duration], 0.5 * (double) next[song::ids::duration] });
            song::setClipFades (edit, prev, song::getClipFadeIn (prev), fade);
            song::setClipFades (edit, next, fade, song::getClipFadeOut (next));
        }
        // Leave derived Tracktion clip updates in this action until the next user gesture.
        return true;
    }
};
}
