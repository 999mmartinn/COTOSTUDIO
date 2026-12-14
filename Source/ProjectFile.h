#pragma once

#include <JuceHeader.h>
#include <atomic>
#include "AssetStore.h"

/**
    A saved song is a project folder:

      <song>\<song>.cotosong   the song (a small zip):
                                 - song.xml: everything everyone shares (channels, patterns,
                                   notes, playlist, mixer, plugin settings, tempo...)
                                 - info.xml: which version saved it, when and who
                                 - audio.xml: which audio file is which (by fingerprint)
      <song>\Audio\            the sounds it uses, with readable names ("Kick Hard.flac")
      <song>\Takes\            its recordings ("Vocals take 1.flac")

    Saving again reuses the files that are already there (nothing is copied twice);
    on the same drive the files share their bytes with the app's working copy, so
    they take no extra space. Files the song no longer uses go to the recycle bin.

    Opening checks every audio file against its fingerprint, so a damaged or edited
    file never gets into the song. Older ".syncsong" files (one zip with the audio
    inside) still open. Both functions only touch the disk and the given data, so
    they can run on a background thread.
*/
namespace project
{
    constexpr int formatVersion = 4;  // 4: muted clips, gain envelopes and word effects
     // 2.7: comps and published renders

    /** One audio file of the song, as the song calls it. */
    struct AudioFile
    {
        juce::String hash, name;   // name: e.g. "Kick Hard.wav", "Vocals take 1.flac"
        bool isTake = false;
    };

    struct SaveResult
    {
        juce::String error;
        int audioIncluded = 0, audioMissing = 0;   // missing: still arriving on this PC
        int audioWritten = 0;                      // new files written this time (the rest were there already)
        juce::int64 bytes = 0;
        juce::int64 songHash = 0;                  // fingerprint of the song exactly as saved (set by the Session)
        bool ok() const noexcept                   { return error.isEmpty(); }
    };

    enum class PluginCapture { unknown, cached, fullPass };

    enum class PluginFreshness { unknown, captured, changeReported, notLoaded };

    enum class PluginCaptureOutcome { unknown, valid, failed, empty, reused };

    // Keys bind a state to its project instance and plugin identity.
    struct PluginStateCandidate
    {
        juce::String key, chunk;
    };
    using RetainedPluginStates = std::map<juce::String, juce::String>;
    juce::String pluginStateKey (const juce::ValueTree&);

    /** Keeps, per plugin, the newest candidate whose payload is recognised as valid. Anything
        else (failed, empty, unrecognised) never replaces a state already known to be valid.
        Runs on the file worker: classifying a chunk decodes it. */
    void absorbPluginStates (RetainedPluginStates& history, const std::vector<PluginStateCandidate>& candidates);

    /** Most bytes of previous plugin states one backup carries. Mutable only so the self-test
        can reach the limit with small fixtures. */
    std::atomic<juce::int64>& retainedArchiveLimit() noexcept;

    struct PluginStateInfo
    {
        juce::String id, name;
        PluginFreshness freshness = PluginFreshness::unknown;
        juce::Time capturedAt;
        PluginCaptureOutcome outcome = PluginCaptureOutcome::unknown;
        bool hasRetainedState = false;
        bool retentionOmitted = false;   // a previous valid state exists but did not fit in this backup
    };

    struct PluginCaptureInfo
    {
        PluginCapture capture = PluginCapture::unknown;
        // A completed pass can skip unavailable plugins. This does not date individual states.
        juce::Time lastFullPass;
        std::vector<PluginStateInfo> plugins;
    };

    /** Writes the song file (replacing the old one only once the new one is complete) and,
        if asked, its audio into the Audio / Takes folders next to it.
        alreadyThere: files in that folder known to hold a sound (path -> fingerprint), so they
        are reused without being read again (backups: from the folder's other backups).
        tidy: files the last save of this same song file put there and that it no longer
        uses go to the recycle bin (off for backups: the other backups may use them). */
    SaveResult save (const juce::File& target, const juce::ValueTree& song, const AssetStore&,
                     const std::vector<AudioFile>& audio, bool includeAudio, const juce::String& savedBy,
                     const std::map<juce::String, juce::String>& alreadyThere = {}, bool tidy = true,
                     PluginCaptureInfo pluginCapture = {},
                     RetainedPluginStates* history = nullptr,
                     const std::vector<PluginStateCandidate>& previous = {});

    struct LoadResult
    {
        juce::String error;
        juce::ValueTree song;
        RetainedPluginStates retainedPluginStates;
        int audioRestored = 0, audioAlreadyHere = 0, audioDamaged = 0, audioMissing = 0;
        bool ok() const noexcept                   { return error.isEmpty() && song.isValid(); }
    };

    /** Reads a song file and puts its audio files into the asset store (verified). */
    LoadResult load (const juce::File& source, AssetStore&);

    bool isValidRecoveryArchive (const juce::File&, bool requireCompleteAudio = false);
    PluginCaptureInfo readPluginCaptureInfo (const juce::File&);
    juce::String copyForRecovery (const juce::File& source, const juce::File& projectsFolder, juce::File& copy,
                                  bool applyRetainedStates = false);

    /** Which audio file is which in a saved song: path (relative to the song file) -> fingerprint. */
    std::map<juce::String, juce::String> readAudioList (const juce::File& songFile);
}
