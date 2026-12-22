#pragma once

#include "Session.h"

/** Developer option for screenshots and measurements (--demo-song, or --demo-song=<audio file>):
    a made-up song with something of everything, always the same. */
namespace demosong
{
inline void fill (collab::Session& session, const juce::File& vocal)
{
    using namespace song;
    auto& edit = *session.getEdit();
    juce::Random random (7);

    juce::String keys[3];
    int n = 0;

    for (auto* name : { "Bass", "Keys", "Lead" })
        if (auto* t = addChannel (edit, InstrumentKind::synth))
        {
            t->setName (name);
            keys[n++] = getChannelID (*t);
        }

    // A bar of each drum pattern, then what the instruments play over four bars.
    auto pattern = [&] (const char* name, int bars) { return addPattern (edit, name, bars)[ids::sid].toString(); };
    auto drums = [&] (const juce::String& sid, int bars, bool full)
    {
        auto p = findPattern (edit, sid);

        for (auto* t : getChannels (edit))
        {
            const auto name = t->getName();

            for (int s = 0; s < bars * 16; ++s)
            {
                const int in = s % 16;
                const bool on = name == "Kick" ? in == 0 || in == 7 || in == 10
                              : name == "Clap" ? in == 4 || in == 12
                              : name.contains ("at") ? full && s % 2 == 0 : false;

                if (on)
                    setStep (edit, p, *t, s, true);
            }
        }
    };

    static constexpr int roots[] = { 45, 41, 48, 43 };
    const auto beat = pattern ("Drums", 1), sparse = pattern ("Drums break", 1), bass = pattern ("Bass", 4),
               chords = pattern ("Chords", 4), lead = pattern ("Lead", 4), hook = pattern ("Hook", 4);
    drums (beat, 1, true);
    drums (sparse, 1, false);

    for (int bar = 0; bar < 4; ++bar)
    {
        for (double b : { 0.0, 1.5, 2.5, 3.5 })
            addNote (edit, findPattern (edit, bass), keys[0], roots[bar] - 12, bar * 4 + b, b == 0.0 ? 1.25 : 0.5, 90 + random.nextInt (30));

        for (int k : { 0, 3, 7, 10 })
            addNote (edit, findPattern (edit, chords), keys[1], roots[bar] + 12 + k, bar * 4, 3.5, 80);

        for (int i = 0; i < 8; ++i)
        {
            static constexpr int scale[] = { 0, 3, 5, 7, 10, 12 };
            addNote (edit, findPattern (edit, lead), keys[2], 69 + scale[random.nextInt (6)], bar * 4 + i * 0.5, 0.45, 70 + random.nextInt (57));

            if (i % 2 == 0)
                addNote (edit, findPattern (edit, hook), keys[2], 72 + scale[random.nextInt (6)], bar * 4 + i * 0.5, 0.9, 100);
        }
    }

    // Intro, verse, hook, verse, hook, outro (bars).
    auto place = [&] (const juce::String& sid, int lane, int fromBar, int toBar, int bars)
    {
        for (int b = fromBar; b < toBar; b += bars)
            addClip (edit, sid, lane, b * 4.0);
    };
    place (chords, 2, 0, 44, 4);
    place (sparse, 0, 4, 8, 1);
    place (beat, 0, 8, 40, 1);
    place (bass, 1, 8, 40, 4);
    place (hook, 3, 16, 24, 4);
    place (hook, 3, 32, 40, 4);
    place (lead, 4, 12, 16, 4);
    place (lead, 4, 24, 32, 4);

    static constexpr const char* names[] = { "Drums", "Bass", "Chords", "Hook", "Lead", "Vocal", "Doubles", "Filter" };

    for (int i = 0; i < 8; ++i)
        setLaneName (edit, i, names[i]);

    for (auto [bar, text] : { std::pair<int, const char*> { 0, "Intro" }, { 8, "Verse 1" }, { 16, "Hook" }, { 24, "Verse 2" }, { 32, "Hook" }, { 40, "Outro" } })
        addMarker (edit, bar * 4.0, text, {});

    if (vocal.existsAsFile())
        if (auto file = session.getAssetStore().importAudioFile (vocal); file.ok())
        {
            auto clip = addImportedAudio (edit, file, vocal.getFileName(), 5, 32.0);

            if (auto* t = findChannel (edit, clip[ids::ch].toString()))
                for (auto [lane, bar] : { std::pair<int, int> { 5, 16 }, { 6, 16 }, { 5, 24 }, { 5, 32 }, { 6, 32 } })
                    placeAudioChannel (edit, *t, lane, bar * 4.0);
        }

    // Inserts, effects and a filter opening into the hook.
    for (auto* name : { "Drums", "Bass", "Keys", "Lead", "Vocal", "Reverb" })
        if (auto* insert = addInsert (edit, name))
        {
            putEffect (edit, insert, createEffect (edit, te::EqualiserPlugin::xmlTypeName, nullptr), -1);

            if (juce::String (name) != "Reverb")
                putEffect (edit, insert, createEffect (edit, te::CompressorPlugin::xmlTypeName, nullptr), -1);

            for (auto* t : getChannels (edit))
                if (t->getName() == name || (juce::String (name) == "Drums" && getChannels (edit).indexOf (t) < 3))
                    setRoute (edit, *t, insert->itemID.toString());

            if (juce::String (name) == "Keys")
                if (auto* v = getVolumePlugin (*insert))
                    for (int bar : { 12, 28 })
                    {
                        auto clip = addAutomationClip (edit, v->itemID.toString(), "volume", 7, bar * 4.0, 16.0, 0.3f);
                        addAutomationPoint (edit, clip, 8.0, 0.45f);
                        addAutomationPoint (edit, clip, 16.0, 0.8f);
                    }
        }
}
}
