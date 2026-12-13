#pragma once
#include "SongModel.h"

namespace sections
{
struct Range
{
    double start = 0, end = 0;
    bool last = false;
    bool valid() const { return end > start; }
};

inline Range rangeFor (te::Edit& edit, const juce::String& sid, double lastEnd = 0)
{
    auto m = song::findMarker (edit, sid);
    if (! m.isValid()) return {};
    auto start = song::getMarkerBeat (m);
    for (auto next : song::getMarkers (edit))
        if (song::getMarkerBeat (next) > start)
            return { start, song::getMarkerBeat (next), false };
    return { start, lastEnd > start ? lastEnd : juce::jmax (start + song::getBeatsPerBar (edit), song::getSongLengthBeats (edit)), true };
}

struct Preview
{
    juce::Array<juce::ValueTree> clips;
    juce::SortedSet<int> lanes;
    int excluded = 0, collisions = 0;
    bool allowed() const { return collisions == 0 && ! clips.isEmpty(); }
};

inline Preview inspect (te::Edit& edit, Range range, double destination)
{
    Preview p;
    if (! range.valid() || destination < 0) return p;
    auto all = song::getClips (edit);
    for (auto clip : all)
    {
        double start = clip[song::ids::start], end = start + song::getClipLength (edit, clip);
        if (start >= range.end || end <= range.start) continue;
        if (start < range.start || end > range.end || song::isAutomationClip (clip) || clip.hasProperty ("compGroup"))
        {
            ++p.excluded;
            continue;
        }
        p.clips.add (clip);
        p.lanes.add ((int) clip[song::ids::lane]);
    }

    for (auto clip : all)
    {
        double start = clip[song::ids::start];
        if (p.lanes.contains ((int) clip[song::ids::lane]) && start < destination + (range.end - range.start)
            && start + song::getClipLength (edit, clip) > destination)
            ++p.collisions;
    }
    return p;
}

inline bool duplicate (te::Edit& edit, Range range, double destination)
{
    auto p = inspect (edit, range, destination);
    if (! p.allowed()) return false;
    edit.getUndoManager().beginNewTransaction();
    for (auto clip : p.clips)
        song::copyClip (edit, clip, (int) clip[song::ids::lane], destination + ((double) clip[song::ids::start] - range.start));
    // Leave derived Tracktion clip updates in this action until the next user gesture.
    return true;
}
}
