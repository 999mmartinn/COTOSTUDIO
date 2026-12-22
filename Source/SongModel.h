#pragma once

#include <JuceHeader.h>
#include "AssetStore.h"

namespace te = tracktion;

/**
    The FL-style song model, stored inside the Edit's ValueTree so it syncs
    like everything else.

      EDIT
        TRACK channel="1" routeTo=...    <- a channel (instrument + effects + volume/pan)
        TRACK insert="1" routeTo=...     <- a mixer insert (effects + volume/pan); routeTo = insert ID or "" (master)
        SONGMODEL
          PATTERNS
            PATTERN sid name bars colour
              PNOTE sid ch p b l v rv pn fp   <- channel (track ID), pitch, start beat, length beats, velocity,
                                                 release velocity, pan, fine pitch (the last three optional)
          PLAYLIST
            PCLIP sid pattern lane start length   <- a pattern placed in the song (beats)
            PCLIP sid pattern lane start length poff   <- poff: where in the pattern it starts (beats)
            PCLIP sid kind="audio" asset ch lane start offset duration fi fo gain pitch speed smode
                                                  <- an audio clip: start in beats, duration in seconds on the
                                                     timeline, offset in seconds of the file; optional fades,
                                                     volume, pitch and speed (see getClipSpeed)
          ASSETS
            ASSET sid=<fingerprint> name seconds rate numChannels bytes   <- shared audio files (the bytes travel separately)
          LANES
            LANE sid lane name colour insert muted          <- a playlist track's settings
          LANEGROUPS
            LANEGROUP sid name colour first count muted    <- playlist tracks grouped together
          MARKERS
            MARKER sid b text colour author                 <- a note on the playlist's ruler

    Patterns are the truth. What the engine actually plays is generated from
    them on each PC (see PatternCompiler) and never sent over the network.
*/
namespace song
{
    namespace ids
    {
        #define SONG_DECLARE_ID(name) inline const juce::Identifier name { #name };
        SONG_DECLARE_ID (SONGMODEL)
        SONG_DECLARE_ID (PATTERNS)
        SONG_DECLARE_ID (PATTERN)
        SONG_DECLARE_ID (PNOTE)
        SONG_DECLARE_ID (sid)
        SONG_DECLARE_ID (name)
        SONG_DECLARE_ID (bars)
        SONG_DECLARE_ID (colour)
        SONG_DECLARE_ID (ch)
        SONG_DECLARE_ID (p)
        SONG_DECLARE_ID (b)
        SONG_DECLARE_ID (l)
        SONG_DECLARE_ID (v)
        SONG_DECLARE_ID (channel)
        SONG_DECLARE_ID (rootNote)
        SONG_DECLARE_ID (generated)
        SONG_DECLARE_ID (PLAYLIST)
        SONG_DECLARE_ID (PCLIP)
        SONG_DECLARE_ID (pattern)
        SONG_DECLARE_ID (lane)
        SONG_DECLARE_ID (start)
        SONG_DECLARE_ID (length)
        SONG_DECLARE_ID (insert)
        SONG_DECLARE_ID (routeTo)
        SONG_DECLARE_ID (kind)
        SONG_DECLARE_ID (ASSETS)
        SONG_DECLARE_ID (ASSET)
        SONG_DECLARE_ID (asset)
        SONG_DECLARE_ID (offset)
        SONG_DECLARE_ID (duration)
        SONG_DECLARE_ID (seconds)
        SONG_DECLARE_ID (rate)
        SONG_DECLARE_ID (numChannels)
        SONG_DECLARE_ID (bytes)
        SONG_DECLARE_ID (title)
        SONG_DECLARE_ID (SENDS)
        SONG_DECLARE_ID (SEND)
        SONG_DECLARE_ID (from)
        SONG_DECLARE_ID (to)
        SONG_DECLARE_ID (db)
        SONG_DECLARE_ID (APOINT)
        SONG_DECLARE_ID (plugin)
        SONG_DECLARE_ID (param)
        SONG_DECLARE_ID (LANES)
        SONG_DECLARE_ID (LANE)
        // Audio clip settings (1.8): fades in seconds, volume in dB, pitch in semitones,
        // speed (1 = as recorded, 2 = twice as fast), stretch mode ("" = keep the pitch,
        // "resample" = faster also sounds higher, like a record)
        SONG_DECLARE_ID (fi)
        SONG_DECLARE_ID (fo)
        SONG_DECLARE_ID (gain)
        SONG_DECLARE_ID (pitch)
        SONG_DECLARE_ID (speed)
        SONG_DECLARE_ID (smode)
        // Pattern clips: where in the pattern the clip starts (beats; set by cutting it)
        SONG_DECLARE_ID (poff)
        // Note properties (PNOTE, like FL's): release velocity 0..127 (64 = normal),
        // pan -100..100, fine pitch in cents -100..100. Not set = the default.
        SONG_DECLARE_ID (rv)
        SONG_DECLARE_ID (pn)
        SONG_DECLARE_ID (fp)
        // Time signature (SONGMODEL), e.g. 6/8: tsNum = 6, tsDen = 8
        SONG_DECLARE_ID (tsNum)
        SONG_DECLARE_ID (tsDen)
        // Playlist track groups, track mute and markers (1.9)
        SONG_DECLARE_ID (LANEGROUPS)
        SONG_DECLARE_ID (LANEGROUP)
        SONG_DECLARE_ID (first)
        SONG_DECLARE_ID (count)
        SONG_DECLARE_ID (muted)
        SONG_DECLARE_ID (MARKERS)
        SONG_DECLARE_ID (MARKER)
        SONG_DECLARE_ID (text)
        SONG_DECLARE_ID (author)
        #undef SONG_DECLARE_ID
    }

    constexpr double stepBeats = 0.25;      // a step is a 1/16 note (a beat is always a quarter note)

    //==============================================================================
    // Time signature (shared, like FL's project time signature). A bar is
    // numerator * 4 / denominator beats: 4/4 = 4 beats (16 steps), 3/4 and 6/8 = 3 beats
    // (12 steps), 12/8 = 6 beats. Pattern lengths, the step sequencer, the grids, bar
    // numbers, the metronome and the count-in all follow it.
    struct TimeSignature
    {
        int numerator = 4, denominator = 4;
        bool operator== (const TimeSignature& o) const   { return numerator == o.numerator && denominator == o.denominator; }
        juce::String toString() const                     { return juce::String (numerator) + "/" + juce::String (denominator); }
        double beatsPerBar() const                        { return numerator * 4.0 / denominator; }
    };

    /** The ones you can pick (whole beats per bar, so bars always line up with the beat grid). */
    juce::Array<TimeSignature> getTimeSignatureChoices();
    TimeSignature getTimeSignature (te::Edit&);
    /** Also sets the engine's (metronome, count-in). Undoable, shared. */
    void setTimeSignature (te::Edit&, TimeSignature);
    /** Beats in a bar (4 in 4/4). The ValueTree version works from any part of the song. */
    double getBeatsPerBar (te::Edit&);
    double getBeatsPerBar (const juce::ValueTree& anyPartOfTheSong);
    /** Steps (1/16 notes) in a bar: 16 in 4/4, 12 in 3/4. */
    int getStepsPerBar (te::Edit&);
    int getStepsPerBar (const juce::ValueTree& anyPartOfTheSong);

    //==============================================================================
    // Tempo changes (FL's tempo automation, simplified to markers): the song's tempo
    // is the first one (changed with everyone's OK, see Session::requestTempo); later
    // ones jump (or ramp) to a new tempo at a beat. Shared and undoable, part of the
    // engine's tempo map, so everything (playback, recording, export) follows them.
    struct TempoChange
    {
        double beat = 0.0, bpm = 120.0;
        bool ramp = false;   // true: glides there from the previous tempo instead of jumping
    };
    juce::Array<TempoChange> getTempoChanges (te::Edit&);          // not including the first tempo
    void addTempoChange (te::Edit&, double beat, double bpm, bool ramp = false);
    /** index into getTempoChanges(). */
    void setTempoChange (te::Edit&, int index, double beat, double bpm, bool ramp);
    void removeTempoChange (te::Edit&, int index);
    constexpr double minTempo = 40.0, maxTempo = 250.0;

    juce::String newSyncID();

    /** The song's name (shared, shown in everyone's window title). */
    juce::String getTitle (te::Edit&);
    void setTitle (te::Edit&, const juce::String&);

    //==============================================================================
    // Patterns
    juce::ValueTree getModel (te::Edit&);                       // created if missing
    juce::Array<juce::ValueTree> getPatterns (te::Edit&);
    juce::ValueTree findPattern (te::Edit&, const juce::String& sid);
    constexpr int maxBars = 32;   // a pattern's longest length (FL patterns from an import can be long)
    juce::ValueTree addPattern (te::Edit&, const juce::String& name, int bars);
    void removePattern (te::Edit&, const juce::ValueTree& pattern);
    /** A copy of a pattern with all its notes ("<name> copy"). */
    juce::ValueTree clonePattern (te::Edit&, const juce::ValueTree& pattern);
    juce::String nextPatternName (te::Edit&);
    int getBars (const juce::ValueTree& pattern);
    int getNumSteps (const juce::ValueTree& pattern);
    double getLengthBeats (const juce::ValueTree& pattern);
    void setBars (te::Edit&, juce::ValueTree pattern, int bars);

    //==============================================================================
    // Channels (= audio tracks marked channel="1")
    juce::Array<te::AudioTrack*> getChannels (te::Edit&);
    te::AudioTrack* findChannel (te::Edit&, const juce::String& channelID);
    juce::String getChannelID (const te::AudioTrack&);
    int getRootNote (const te::AudioTrack&);

    enum class InstrumentKind { kick, clap, hat, snare, synth };
    te::AudioTrack* addChannel (te::Edit&, InstrumentKind);
    te::AudioTrack* addChannel (te::Edit&, const juce::PluginDescription& instrument);
    /** A channel playing an instrument plugin made beforehand (e.g. with saved settings). */
    te::AudioTrack* addChannel (te::Edit&, te::Plugin::Ptr instrument, const juce::String& name);
    void removeChannel (te::Edit&, te::AudioTrack&);

    /** The channel's instrument: its first plugin. */
    te::Plugin* getInstrument (te::AudioTrack&);
    /** Effects: plugins after the instrument, before volume/meter. */
    juce::Array<te::Plugin*> getEffects (te::AudioTrack&);
    te::Plugin::Ptr addEffect (te::AudioTrack&, const juce::PluginDescription&);
    te::VolumeAndPanPlugin* getVolumePlugin (te::AudioTrack&);

    //==============================================================================
    // Notes
    juce::Array<juce::ValueTree> getNotes (const juce::ValueTree& pattern, const juce::String& channelID);
    bool hasStep (const juce::ValueTree& pattern, const juce::String& channelID, int step);

    /** Every step of a channel at once: the rack draws whole rows, and asking hasStep() for each
        step walks all the pattern's notes each time. */
    std::vector<bool> getSteps (const juce::ValueTree& pattern, const juce::String& channelID, int numSteps);
    void setStep (te::Edit&, juce::ValueTree pattern, const te::AudioTrack& channel, int step, bool on);
    juce::ValueTree addNote (te::Edit&, juce::ValueTree pattern, const juce::String& channelID,
                             int pitch, double beat, double lengthBeats, int velocity = 100);
    void removeNote (te::Edit&, juce::ValueTree note);
    juce::ValueTree findNoteAt (const juce::ValueTree& pattern, const juce::String& channelID, int pitch, double beat);

    /** FL's note properties, edited in the piano roll's lane below the notes. Velocity and
        release velocity reach every instrument (MIDI note-on / note-off velocity); pan and
        fine pitch reach the built-in Sampler and Drum Synth (VST instruments don't get them). */
    enum class NoteProperty { velocity, release, pan, fine };
    int getNoteProperty (const juce::ValueTree& note, NoteProperty);
    /** Sets it (undoable, shared); the default value removes it. */
    void setNoteProperty (te::Edit&, juce::ValueTree note, NoteProperty, int value);
    juce::Range<int> getNotePropertyRange (NoteProperty);   // inclusive: { min, max }
    int getNotePropertyDefault (NoteProperty);
    /** Copies release, pan and fine pitch to another note (velocity is passed to addNote). */
    void copyNoteProperties (te::Edit&, const juce::ValueTree& from, juce::ValueTree to);

    /** A note to add (e.g. read from a MIDI file). */
    struct NoteSpec
    {
        int pitch = 60, velocity = 100;
        double beat = 0.0, length = stepBeats;
    };

    /** Replaces a channel's notes in a pattern (a MIDI file dropped on it). The pattern
        grows to fit them, up to its 8-bar maximum; notes that start later are left out.
        Returns how many notes were added. */
    int setChannelNotes (te::Edit&, juce::ValueTree pattern, const juce::String& channelID,
                         const juce::Array<NoteSpec>& notes);

    //==============================================================================
    // Playlist (song arrangement)
    constexpr int numLanes = 200;   // playlist tracks (was 16 before 1.2)

    juce::Array<juce::ValueTree> getClips (te::Edit&);
    juce::ValueTree addClip (te::Edit&, const juce::String& patternSid, int lane, double startBeat);
    void removeClip (te::Edit&, juce::ValueTree clip);
    /** A copy of any playlist clip (pattern, audio, automation) on another track / beat:
        everything about it is kept, it and its points get new IDs. An audio copy shares
        the original's channel (like duplicating in FL; see makeAudioClipUnique). */
    juce::ValueTree copyClip (te::Edit&, const juce::ValueTree& clip, int lane, double startBeat);
    /** Length in beats: the clip's own length if set, otherwise its pattern's length. */
    double getClipLength (te::Edit&, const juce::ValueTree& clip);
    /** End of the last clip, rounded up to a whole bar (at least one bar). */
    double getSongLengthBeats (te::Edit&);

    /** Where in its pattern a pattern clip starts (beats; > 0 once its start was cut off). */
    double getPatternOffset (const juce::ValueTree& clip);

    /** Cuts a clip in two at a beat (any kind: pattern, audio, automation), FL's slice tool.
        The left part keeps the clip; the right part is a new clip, returned. Audio keeps
        playing exactly as before (the right part starts later in the file), the fade-in
        stays on the left part and the fade-out on the right one. Returns {} if the beat
        isn't inside the clip. */
    juce::ValueTree splitClip (te::Edit&, juce::ValueTree clip, double beat);

    //==============================================================================
    // Audio clip settings (FL's clip properties / Pro Tools clip gain): all optional.
    double getClipFadeIn (const juce::ValueTree& clip);       // seconds
    double getClipFadeOut (const juce::ValueTree& clip);      // seconds
    double getClipGainDb (const juce::ValueTree& clip);
    double getClipPitch (const juce::ValueTree& clip);        // semitones (fractions = cents)
    /** How fast the file plays: 1 = as recorded, 2 = twice as fast (half as long), 0.5 = half
        speed. The clip lasts `duration` seconds on the timeline and uses duration * speed
        seconds of the file, from `offset`. */
    double getClipSpeed (const juce::ValueTree& clip);
    /** True (the default): a speed change keeps the pitch (time-stretch). False ("resample"):
        faster also sounds higher, like speeding up a record. */
    bool getClipKeepsPitch (const juce::ValueTree& clip);
    constexpr double minClipSpeed = 0.25, maxClipSpeed = 4.0, maxClipPitch = 24.0;
    constexpr double minClipGainDb = -36.0, maxClipGainDb = 18.0;
    /** The longest the clip can be on the timeline (seconds) with its offset and speed. */
    double getMaxClipDuration (te::Edit&, const juce::ValueTree& clip);
    /** Sets the fades (seconds), keeping them inside the clip and not overlapping. */
    void setClipFades (te::Edit&, juce::ValueTree clip, double fadeInSeconds, double fadeOutSeconds);
    /** Changes the speed and keeps the same part of the file (so the clip gets longer or
        shorter), or keeps the clip's length when keepLength is set (then it uses more or less
        of the file). The fades shrink to fit. */
    void setClipSpeed (te::Edit&, juce::ValueTree clip, double speed, bool keepLength = false);

    /** Playlist track names (shared): SONGMODEL/LANES/LANE (sid, lane = 0-based, name).
        "" = no name (the header shows "Track <n>"). */
    juce::String getLaneName (te::Edit&, int lane);
    void setLaneName (te::Edit&, int lane, const juce::String& name);

    /** A playlist track's colour (LANE colour), transparent = none. Shared. */
    juce::Colour getLaneColour (te::Edit&, int lane);
    void setLaneColour (te::Edit&, int lane, juce::Colour);

    /** Where audio clips (takes) dropped on a track play: LANE insert = an insert's ID,
        laneToMaster, laneKeepsInsert (leave them as they are) or "" (not set: the insert
        with the track's name, if any - so an FL template's tracks work straight away). */
    inline const juce::String laneToMaster { "master" }, laneKeepsInsert { "-" };
    juce::String getLaneInsertSetting (te::Edit&, int lane);
    void setLaneInsertSetting (te::Edit&, int lane, const juce::String& setting);
    /** The insert with this name (any case), or nullptr. */
    te::AudioTrack* findInsertNamed (te::Edit&, const juce::String& name);

    struct LaneTarget
    {
        bool routes = false;      // false: takes put on this track keep their insert
        juce::String insertID;    // "" = master
    };
    LaneTarget getLaneTarget (te::Edit&, int lane);

    /** A playlist track muted (LANE muted = 1): its clips don't play. Shared. */
    bool isLaneMuted (te::Edit&, int lane);
    void setLaneMuted (te::Edit&, int lane, bool);

    /** Playlist track groups (shared): a run of tracks under one name and colour, that can
        be muted together and folded away (folding is personal: see EditorState).
        SONGMODEL/LANEGROUPS/LANEGROUP sid name colour first count muted. They never overlap. */
    struct LaneGroup
    {
        juce::String sid, name;
        juce::Colour colour;
        int first = 0, count = 0;
        bool muted = false;

        bool isValid() const noexcept                 { return sid.isNotEmpty(); }
        bool contains (int lane) const noexcept       { return lane >= first && lane < first + count; }
        int last() const noexcept                     { return first + count - 1; }
    };

    juce::Array<LaneGroup> getLaneGroups (te::Edit&);     // by first track
    LaneGroup getLaneGroup (te::Edit&, const juce::String& sid);
    LaneGroup getLaneGroupOf (te::Edit&, int lane);       // invalid if the track isn't in one
    /** False if the tracks are outside the playlist or another group has some of them. */
    bool canGroupLanes (te::Edit&, int first, int count, const juce::String& exceptGroup = {});
    /** Returns the new group's sid ("" if it can't). */
    juce::String addLaneGroup (te::Edit&, int first, int count, const juce::String& name, juce::Colour);
    void removeLaneGroup (te::Edit&, const juce::String& sid);   // the tracks and their clips stay
    void setLaneGroupName (te::Edit&, const juce::String& sid, const juce::String& name);
    void setLaneGroupColour (te::Edit&, const juce::String& sid, juce::Colour);
    void setLaneGroupMuted (te::Edit&, const juce::String& sid, bool);
    /** Grows or shrinks a group (false if that would overlap another one). */
    bool setLaneGroupRange (te::Edit&, const juce::String& sid, int first, int count);

    /** True if a track's clips play: it isn't muted, nor is its group. */
    bool isLaneAudible (te::Edit&, int lane);
    /** The same for every track at once (index = track). */
    std::vector<bool> getAudibleLanes (te::Edit&);

    //==============================================================================
    /** Markers on the playlist's ruler (shared): a note at a point of the song - "drop",
        "verse 2", "fix the hats here" - so everyone finds their way around it.
        SONGMODEL/MARKERS/MARKER sid beat text colour author. */
    juce::Array<juce::ValueTree> getMarkers (te::Edit&);    // by beat
    juce::ValueTree findMarker (te::Edit&, const juce::String& sid);
    juce::ValueTree addMarker (te::Edit&, double beat, const juce::String& text, const juce::String& author,
                               juce::Colour = juce::Colours::transparentBlack);
    void setMarkerText (te::Edit&, juce::ValueTree marker, const juce::String& text);
    void setMarkerBeat (te::Edit&, juce::ValueTree marker, double beat);
    void setMarkerColour (te::Edit&, juce::ValueTree marker, juce::Colour);
    void removeMarker (te::Edit&, juce::ValueTree marker);
    double getMarkerBeat (const juce::ValueTree& marker);
    juce::Colour getMarkerColour (const juce::ValueTree& marker);   // transparent = the default
    /** An audio clip was put on a track: its channel now plays through that track's insert.
        True if the route changed. */
    bool routeTakeToLane (te::Edit&, const juce::ValueTree& clip);
    /** Gives an audio clip a channel of its own (FL's "Make unique"): a copy of its channel
        (same file, insert, volume and pan) that only this clip uses, so it can go through
        another insert than the clips it was duplicated from. Also done by routeTakeToLane
        when such a clip is moved to a track going elsewhere. nullptr if the clip already
        has its channel to itself. */
    te::AudioTrack* makeAudioClipUnique (te::Edit&, const juce::ValueTree& clip);
    /** How many audio clips play through this channel. */
    int countClipsOfChannel (te::Edit&, const juce::String& channelID);

    //==============================================================================
    // Mixer. Routing is stored as the destination insert's ID ("" = master) in our
    // own property; each PC applies it to the engine locally (see MixerRouter).
    juce::Array<te::AudioTrack*> getInserts (te::Edit&);
    te::AudioTrack* findInsert (te::Edit&, const juce::String& insertID);
    te::AudioTrack* addInsert (te::Edit&, const juce::String& name);
    void removeInsert (te::Edit&, te::AudioTrack&);
    int getInsertNumber (te::Edit&, const te::AudioTrack&);        // 1-based, 0 if not an insert

    juce::String getRoute (const te::AudioTrack&);                 // "" = master
    /** The insert this track really feeds (nullptr = master), ignoring dangling or looping routes. */
    te::AudioTrack* resolveRoute (te::Edit&, const te::AudioTrack&);
    bool canRouteTo (te::Edit&, const te::AudioTrack& source, const juce::String& targetID);
    bool setRoute (te::Edit&, te::AudioTrack& source, const juce::String& targetID);

    /** Sends: an insert also feeds another insert, at its own level (like a reverb bus).
        Stored as SONGMODEL/SENDS/SEND (from = insert ID, to = insert ID, db = level).
        Each PC builds the engine's send/return plugins from these (see MixerRouter). */
    juce::Array<juce::ValueTree> getSends (te::Edit&);
    juce::Array<juce::ValueTree> getSendsFrom (te::Edit&, const juce::String& insertID);
    /** False if it would make a loop (with routes and other sends), duplicates a send,
        or either insert doesn't exist. */
    bool canSendTo (te::Edit&, const juce::String& fromID, const juce::String& toID);
    juce::ValueTree addSend (te::Edit&, const juce::String& fromID, const juce::String& toID, double db = 0.0);
    void removeSend (te::Edit&, juce::ValueTree send);
    void setSendLevel (te::Edit&, juce::ValueTree send, double db);
    double getSendLevel (const juce::ValueTree& send);
    constexpr double minSendDb = -60.0, maxSendDb = 6.0;   // minSendDb counts as off

    //==============================================================================
    // Automation clips (FL-style): playlist clips (PCLIP kind="auto") that move one
    // knob over time: plugin = the plugin's ID, param = the knob's ID, length in beats,
    // APOINT children: b = beat within the clip, v = value 0..1 (of the knob's range).
    // Shared like any clip; each PC turns them into engine automation in SONG mode
    // (see PatternCompiler), so they play in SONG mode only, like FL.
    bool isAutomationClip (const juce::ValueTree& clip);
    juce::ValueTree addAutomationClip (te::Edit&, const juce::String& pluginID, const juce::String& paramID,
                                       int lane, double startBeat, double lengthBeats, float startValue01);
    /** The clip's points, sorted by time. */
    juce::Array<juce::ValueTree> getAutomationPoints (const juce::ValueTree& clip);
    juce::ValueTree addAutomationPoint (te::Edit&, juce::ValueTree clip, double beat, float value01);
    void moveAutomationPoint (te::Edit&, juce::ValueTree point, double beat, float value01);
    void removeAutomationPoint (te::Edit&, juce::ValueTree point);
    /** The clip's value (0..1) at a beat within it (straight lines between points, held at the ends). */
    float getAutomationValueAt (const juce::ValueTree& clip, double beatInClip);
    float getAutomationValueAt (const juce::Array<juce::ValueTree>& sortedPoints, double beatInClip);
    /** The knob a clip moves (nullptr if its plugin is gone). */
    te::AutomatableParameter* findAutomationTarget (te::Edit&, const juce::ValueTree& clip);
    te::AutomatableParameter* findParameter (te::Edit&, const juce::String& pluginID, const juce::String& paramID);
    /** "Kick - Volume", "Master - Volume", "Synth - Reverb: Room Size"... */
    juce::String describeParameter (te::Edit&, const juce::String& pluginID, const juce::String& paramID);
    juce::String describeAutomationTarget (te::Edit&, const juce::ValueTree& clip);
    /** Plugins that automation clips move (their knob values differ between PCs while they play). */
    juce::StringArray getAutomatedPlugins (te::Edit&);

    /** True if sound from insert fromID reaches insert toID (through routes and sends). */
    bool feeds (te::Edit&, const juce::String& fromID, const juce::String& toID);

    //==============================================================================
    // Sidechain: an effect that also listens to another track (a channel or an insert) -
    // our Sidechain effect ducks when it hits; a VST with a sidechain input gets it there.
    // Stored by the engine in the plugin's state (its source track's ID and its wiring),
    // so it's shared like the rest of the plugin.

    /** The channels and inserts a plugin can listen to: not its own track, nor anything its
        sound already reaches (through routes, sends or other sidechains): that would loop. */
    juce::Array<te::AudioTrack*> getSidechainSources (te::Edit&, te::Plugin&);
    /** Makes a plugin listen to a track (nullptr = nothing). False if it can't. */
    bool setSidechainSource (te::Edit&, te::Plugin&, te::AudioTrack* source);
    /** What a plugin listens to (nullptr = nothing, or a track that's gone). */
    te::AudioTrack* getSidechainSource (te::Edit&, te::Plugin&);

    /** Plugins MixerRouter builds on each PC (send/return): never sent, never an effect slot. */
    bool isGeneratedPlugin (const te::Plugin*);

    /** Effect slots of an insert: every plugin except volume/meter. */
    juce::Array<te::Plugin*> getInsertEffects (te::AudioTrack&);
    te::Plugin::Ptr addInsertEffect (te::AudioTrack&, const juce::PluginDescription&);
    juce::Array<te::Plugin*> getMasterEffects (te::Edit&);
    te::Plugin::Ptr addMasterEffect (te::Edit&, const juce::PluginDescription&);
    /** Built-in effects offered in the slot menu: { xmlTypeName, display name }. */
    juce::Array<std::pair<juce::String, juce::String>> getBuiltInEffects();
    /** Creates a built-in effect (type name) or a third-party one (description). */
    te::Plugin::Ptr createEffect (te::Edit&, const juce::String& builtInType, const juce::PluginDescription* external);
    /** Puts an effect into an insert's chain (or the master's when insert is nullptr)
        at a slot index; -1 or past the end = after the last effect. */
    void putEffect (te::Edit&, te::AudioTrack* insert, te::Plugin::Ptr, int slot);

    /** Moves an effect one slot up (-1) or down (+1) within its chain. */
    void moveEffect (te::Plugin&, int direction);

    //==============================================================================
    // Audio: audio channels (no instrument, their clips live in the playlist),
    // shared audio files ("assets", identified by their content fingerprint)
    // and audio clips.
    bool isAudioChannel (const te::AudioTrack&);
    te::AudioTrack* addAudioChannel (te::Edit&, const juce::String& name);

    void addAsset (te::Edit&, const AssetStore::ImportResult&, const juce::String& name);
    juce::String getAssetName (te::Edit&, const juce::String& hash);
    /** True if the file is a recording (saved in the project's Takes folder). */
    bool isTakeAsset (te::Edit&, const juce::String& hash);
    double getAssetSeconds (te::Edit&, const juce::String& hash);
    /** Every file the song needs (from the asset list and the clips). */
    juce::StringArray getAssetHashes (te::Edit&);

    bool isAudioClip (const juce::ValueTree& clip);
    juce::ValueTree addAudioClip (te::Edit&, const juce::String& hash, const juce::String& channelID,
                                  int lane, double startBeat, double offsetSeconds, double durationSeconds);
    /** Adds an imported file to the song: its asset entry, a new audio channel and a clip. */
    /** The audio file an audio channel plays (remembered even when all its clips are deleted). */
    juce::String getChannelAsset (te::Edit&, const te::AudioTrack& channel);
    /** Places a full-length clip of an audio channel's file on the playlist. */
    juce::ValueTree placeAudioChannel (te::Edit&, const te::AudioTrack& channel, int lane, double startBeat);

    //==============================================================================
    // Sampler channels (FL-style): a sound from your folders dropped onto the channel
    // rack becomes a channel that plays it on every step / note (see SamplerPlugin).
    // The file itself is shared like any other audio file of the song.
    bool isSamplerChannel (te::AudioTrack&);
    /** The file a sampler channel plays ("" if it isn't one). */
    juce::String getSamplerAsset (te::AudioTrack&);
    /** A new channel named after the file, playing it. */
    te::AudioTrack* addSamplerChannel (te::Edit&, const AssetStore::ImportResult&, const juce::String& fileName);
    /** A sampler channel with no sound yet (drop one on it later). */
    te::AudioTrack* addEmptySamplerChannel (te::Edit&, const juce::String& name);
    /** Gives a sampler channel a new sound (a file dropped on its row). False if it isn't one. */
    bool setSamplerSample (te::Edit&, te::AudioTrack&, const AssetStore::ImportResult&, const juce::String& fileName);
    /** Names of the sampler channels playing this file. */
    juce::StringArray getSamplerChannelsUsing (te::Edit&, const juce::String& hash);
    /** "Kick 01.wav" -> "Kick 01" (for channel names). */
    juce::String channelNameForFile (const juce::String& fileName);

    /** First playlist lane with nothing between these beats (the last lane if all are busy). */
    int findFreeLane (te::Edit&, double startBeat, double endBeat);
    /** Where a new take recorded through an insert goes: a free track that sends takes to
        that insert, else a free one that sends them nowhere, else any free one. */
    int findLaneForTake (te::Edit&, const juce::String& insertID, double startBeat, double endBeat);

    /** A finished recording: its file, a new audio channel ("<insert> take N") routed to
        that insert, and a playlist clip exactly where it was recorded. */
    juce::ValueTree addRecordedTake (te::Edit&, const AssetStore::ImportResult&, const juce::String& insertID,
                                     double startSeconds, double offsetSeconds, double durationSeconds);

    juce::ValueTree addImportedAudio (te::Edit&, const AssetStore::ImportResult&, const juce::String& name,
                                      int lane, double startBeat);

    double beatsToSeconds (te::Edit&, double beats);
    double secondsToBeats (te::Edit&, double seconds);

    //==============================================================================
    // Browser (left panel)
    /** Every audio file in the song (ASSET entries), in the order they were added. */
    juce::Array<juce::ValueTree> getAssets (te::Edit&);
    /** How many playlist clips play this file. */
    int getAssetUseCount (te::Edit&, const juce::String& hash);
    /** Renames a file in the song, and the audio channel(s) playing it. */
    void renameAsset (te::Edit&, const juce::String& hash, const juce::String& newName);
    /** The audio channel playing this file; a new one if its channel was deleted. */
    te::AudioTrack* findOrCreateChannelForAsset (te::Edit&, const juce::String& hash);
    /** Deletes a file from the song for good: its clips, its audio and sampler channel(s) and its entry. */
    void removeAsset (te::Edit&, const juce::String& hash);
    /** Recorded takes nothing plays: no clip in the playlist and no sampler channel. */
    juce::StringArray findUnusedTakes (te::Edit&);

    /** Channels that have notes in a pattern, in channel-rack order. */
    juce::StringArray getPatternChannels (te::Edit&, const juce::ValueTree& pattern);
    /** FL's "Split by channel": one new pattern per channel ("<name> - <channel>"); every
        playlist clip of the old pattern is replaced by clips of the new ones on that track
        and the ones below, so the song sounds the same. The old pattern is deleted.
        Returns the new patterns (empty if the pattern uses fewer than two channels). */
    juce::Array<juce::ValueTree> splitPatternByChannel (te::Edit&, const juce::ValueTree& pattern);

    //==============================================================================
    /** Fills an empty Edit with the default song: Kick, Clap, Hat, Snare, Synth and a beat. */
    void createDefaultSong (te::Edit&);
}
