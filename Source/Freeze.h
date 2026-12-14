#pragma once

#include "SongModel.h"
#include <map>

// Only the published descriptor belongs to the song. The playback choice
// and Tracktion's generated clip are private to this computer.
namespace freeze
{
    juce::Array<te::AudioTrack*> sources (te::Edit&, te::AudioTrack&);
    juce::String blocked (te::Edit&, te::AudioTrack&, bool rendering);
    juce::String revision (te::Edit&, te::AudioTrack&);
    struct Render
    {
        juce::String hash, source, insert;
        double seconds = 0;
        int through = -1; // local partial freeze, -1 prints the entire insert

        static Render published (te::AudioTrack&);
        bool valid() const;
        void publish (te::AudioTrack&, const AssetStore::ImportResult&) const;
    };

    bool applyToExport (te::Edit&, AssetStore&, const juce::String&, const Render&);

    class Playback
    {
    public:
        void restore (te::Edit&, AssetStore&);
        void update (te::Edit&, AssetStore&, bool songMode);
        bool choose (te::AudioTrack&, const Render&, AssetStore&);
        void release (te::AudioTrack&);
        Render selected (const juce::String&) const;
        std::map<juce::String, Render> forExport() const { return choices; }
        bool audible (const juce::String& id) const { return active.contains (id); }

    private:
        std::map<juce::String, Render> choices;
        std::map<juce::String, juce::String> active;
        std::vector<juce::ValueTree> suspended;
    };
}
