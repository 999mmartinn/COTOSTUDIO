#pragma once

#include "SongModel.h"
#include "Freeze.h"

/**
    Turns the song model into what the engine plays, on this PC only.

    Pattern mode: for the pattern being played, song mode: for the whole
    playlist (every placed pattern, shifted to its position), it keeps one
    generated MIDI clip on every channel track (marked generated="1", which the sync layer treats as
    local, so it is never sent). In song mode, audio channels get one generated
    audio clip per audio clip in the playlist, reading this PC's copy of the file. When patterns, notes or channels change it
    updates those clips; if nothing differs it changes nothing.
*/
class PatternCompiler  : private juce::ValueTree::Listener,
                         private juce::AsyncUpdater,
                         private juce::Timer
{
public:
    PatternCompiler (te::Edit&, AssetStore&);
    ~PatternCompiler() override;

    /** Which pattern plays in pattern mode (empty = the first one). */
    void setPattern (const juce::String& patternSid);
    juce::String getPattern() const;

    /** Song mode plays the playlist; pattern mode loops one pattern. */
    void setSongMode (bool);
    double sectionStart = 0.0, sectionEnd = 0.0;
    freeze::Playback frozen;
    bool isSongMode() const noexcept                    { return songMode; }

    /** Brings the generated clips up to date right away. */
    void compileNow();

    /** Compiles soon, at most once per gapMs: for bursts that don't need an immediate
        compile, such as many audio files arriving one after another while joining. */
    void compileSoon (int gapMs);

    /** While held (a clip edge being dragged on this PC), changes don't recompile the song:
        each recompile can make the engine rebuild its playback, and doing that on every
        mouse move made dragging lag in big songs. Letting go compiles once. */
    void setHeld (bool);
    bool isHeld() const noexcept                         { return held; }

    /** Changes are waiting to be compiled (an update coming, a burst being spaced out, or held). */
    bool hasPendingChanges() const                       { return isUpdatePending() || isTimerRunning() || heldChanges; }

    /** How many times the song was compiled (for tests). */
    int getCompileCount() const noexcept                 { return compileCount; }

    /** Changes coming in a burst (someone else dragging a clip) compile at most this often. */
    static constexpr int minGapMs = 150;

    /** The notes the engine will play for a channel, as "pitch@beat+len*vel" strings (for tests). */
    juce::StringArray describeCompiledNotes (te::AudioTrack&) const;

    static te::MidiClip* findGeneratedClip (te::AudioTrack&);

    /** Note pan and fine pitch (song::NoteProperty) for our own instruments: adds them to the
        MIDI the engine plays from a generated clip (called by the app's EngineBehaviour) as
        key-pressure messages for the note's key, channel 16 = pan, 15 = fine pitch, value 64
        = none (-100..100 maps to 1..127). SamplerPlugin and DrumSynthPlugin read them. */
    static void notePropertiesInto (juce::MidiMessageSequence&, const te::MidiList&, te::MidiClip&, te::MidiList::TimeBase);
    static const juce::Identifier notePanID, noteFineID;

    /** The sound a sampler channel has loaded on this PC ("" = none yet), for tests. */
    static juce::String describeLoadedSample (te::AudioTrack&);

    /** The audio this PC plays for an audio channel, as "asset@start+duration>offset" strings (for tests). */
    juce::StringArray describeCompiledAudio (te::AudioTrack&) const;

    /** Automation this PC plays for a knob, as "seconds=value" strings (for tests). */
    juce::StringArray describeCompiledAutomation (te::AutomatableParameter&) const;

private:
    te::Edit& edit;
    AssetStore& assets;
    juce::String patternSid;
    bool compiling = false, songMode = false, held = false, heldChanges = false;
    int compileCount = 0;
    double lastCompileMs = -1.0e9;
    void timerCallback() override;

    void handleAsyncUpdate() override                       { compileNow(); }
    void compileAudio (te::AudioTrack&, const std::vector<juce::ValueTree>&);
    void compileAutomation();
    void compileSamplers();
    std::map<juce::String, juce::String> compiledCurves;   // "plugin|param" -> what its curve holds now
    void changed (const juce::ValueTree&);

    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override;
    void valueTreeChildAdded (juce::ValueTree& p, juce::ValueTree&) override               { changed (p); }
    void valueTreeChildRemoved (juce::ValueTree& p, juce::ValueTree&, int) override        { changed (p); }
    void valueTreeChildOrderChanged (juce::ValueTree& p, int, int) override                { changed (p); }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PatternCompiler)
};
