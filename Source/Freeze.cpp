#include "Freeze.h"
#include "EditSync.h"
#include "AppData.h"

namespace freeze
{
juce::String blocked (te::Edit& edit, te::AudioTrack& track, bool rendering)
{
    auto* insert = song::resolveRoute (edit, track);
    if (! insert || song::isAudioChannel (track) || song::resolveRoute (edit, *insert))
        return TRANS ("Choose an instrument with its own insert feeding the master");
    if (edit.shouldPlay())
        for (auto* device : edit.getAllInputDevices())
            if (device->getTargets().contains (insert->itemID))
                return TRANS ("Disconnect the live input from this insert");

    for (auto* other : song::getChannels (edit))
        if (other != &track && song::resolveRoute (edit, *other) == insert)
            return TRANS ("Another channel uses this insert");
    for (auto* other : song::getInserts (edit))
        if (song::resolveRoute (edit, *other) == insert)
            return TRANS ("Another insert feeds this insert");

    for (auto send : song::getSends (edit))
        if (send[song::ids::from].toString() == insert->itemID.toString()
            || send[song::ids::to].toString() == insert->itemID.toString())
            return TRANS ("This insert has a send or return");

    if (rendering && (! edit.shouldLoadPlugins() || song::getInstrument (track) == nullptr))
        return TRANS ("Instrument unavailable on this computer");

    for (auto p : te::getAllPlugins (edit, true))
    {
        const auto side = p->getSidechainSourceID();
        const bool here = p->getOwnerTrack() == insert || p->getOwnerTrack() == &track;
        if (side == track.itemID || side == insert->itemID || (here && side.isValid()))
            return TRANS ("A sidechain depends on this route");
        if (rendering && here)
            if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p); ext && ! ext->getAudioPluginInstance())
                return TRANS ("A plugin is missing on this computer");
    }
    return {};
}

// Keep the session hash independent of opaque plugin data. Only the render
// fingerprint includes the captured sound. Other notes and the live fader are outside
// this stem, so editing them does not invalidate it.
juce::String revision (te::Edit& e, te::AudioTrack& track)
{
    auto* insert = song::resolveRoute (e, track);
    if (! insert)
        return {};
    auto automated = collab::EditSync::findAutomatedPlugins (e.state);
    juce::ValueTree root ("STEM");
    auto append = [&] (const juce::ValueTree& value)
    {
        root.appendChild (collab::EditSync::filteredCopy (value, true, &automated), nullptr);
    };
    append (e.tempoSequence.getState());
    root.setProperty ("beats", song::getBeatsPerBar (e), nullptr);
    root.setProperty ("route", insert->itemID.toString(), nullptr);
    root.setProperty ("sample", song::getSamplerAsset (track), nullptr);
    juce::StringArray plugins, patterns;
    for (auto* source : { &track, insert })
        for (auto* p : source->pluginList.getPlugins())
        {
            if (song::isGeneratedPlugin (p) || (source == insert && p == song::getVolumePlugin (*insert)))
                continue;
            plugins.add (p->itemID.toString());
            append (p->state);
            auto copy = root.getChild (root.getNumChildren() - 1);
            const auto chunk = p->state["state"].toString();
            if (chunk.isNotEmpty())
                copy.setProperty ("renderPreset", juce::SHA256 (chunk.toRawUTF8(), chunk.getNumBytesAsUTF8()).toHexString(), nullptr);
            if ((bool) p->state["renderParamPending"])
                copy.setProperty ("uncaptured", true, nullptr);
        }
    for (auto pattern : song::getPatterns (e))
    {
        auto notes = song::getNotes (pattern, song::getChannelID (track));
        if (notes.isEmpty())
            continue;
        patterns.add (pattern[song::ids::sid].toString());
        for (auto n : notes)
            append (n);
    }
    auto audible = song::getAudibleLanes (e);
    for (auto c : song::getClips (e))
        if (patterns.contains (c[song::ids::pattern].toString()) || plugins.contains (c[song::ids::plugin].toString()))
        {
            append (c);
            auto copy = root.getChild (root.getNumChildren() - 1);
            copy.setProperty ("lengthInBeats", song::getClipLength (e, c), nullptr);
            copy.setProperty ("audible", (bool) audible[(size_t) juce::jlimit (0, song::numLanes - 1, (int) c[song::ids::lane])], nullptr);
        }
    const auto xml = root.toXmlString();
    return juce::SHA256 (xml.toRawUTF8(), xml.getNumBytesAsUTF8()).toHexString();
}

Render Render::published (te::AudioTrack& track)
{
    return { track.state["renderHash"].toString(), track.state["renderRevision"].toString(),
             track.state["renderInsert"].toString(), song::getAssetSeconds (track.edit, track.state["renderHash"].toString()) };
}

bool Render::valid() const
{
    return hash.length() == 32 && hash.containsOnly ("0123456789abcdef") && source.isNotEmpty()
           && insert.isNotEmpty() && std::isfinite (seconds) && seconds > 0;
}

void Render::publish (te::AudioTrack& track, const AssetStore::ImportResult& imported) const
{
    if (! valid() || hash != imported.hash || source != revision (track.edit, track))
        return;
    auto& undo = track.edit.getUndoManager();
    undo.beginNewTransaction();
    song::addAsset (track.edit, imported, "Freeze " + track.getName() + ".flac");
    track.state.setProperty ("renderInsert", insert, &undo);
    track.state.setProperty ("renderRevision", source, &undo);
    track.state.setProperty ("renderHash", hash, &undo);
    undo.beginNewTransaction();
}

// Scoped to the pattern family as engine item IDs alone can recur across songs.
static juce::File preference (te::Edit& edit, const juce::String& id)
{
    auto patterns = song::getPatterns (edit);
    if (patterns.isEmpty())
        return {};
    auto key = patterns.getFirst()[song::ids::sid].toString() + "-" + id;
    return appdata::settingsFolder().getChildFile ("Freeze")
           .getChildFile (juce::String::toHexString (key.hashCode64()) + ".xml");
}

// Local-only bounces are deliberately absent from the project's asset list.
// Keep a link outside the unsaved-audio cache so reopening can restore them.
static juce::File retained (const Render& r)
{
    return appdata::cacheFolder().getChildFile ("Freeze").getChildFile (r.hash + ".flac");
}

// Transfers and recording imports have already checked the complete hash.
// Re-check the file header before switching a live instrument off, including
// reopened local preferences and the separate export graph.
static bool usable (const juce::File& file, const Render& r)
{
    if (! r.valid() || ! file.existsAsFile())
        return false;
    juce::FlacAudioFormat flac;
    auto input = file.createInputStream();
    if (! input)
        return false;
    std::unique_ptr<juce::AudioFormatReader> reader (flac.createReaderFor (input.release(), true));
    return reader && reader->numChannels == 2 && reader->sampleRate == 48000
           && std::abs (reader->lengthInSamples / reader->sampleRate - r.seconds) < 0.001;
}

// Render graphs ignore Plugin::isFrozen(). Remove the printed processors
// only in the export copy, leaving live mixer gain, pan and master intact.
bool applyToExport (te::Edit& copy, AssetStore& store, const juce::String& id, const Render& render)
{
    auto* track = song::findChannel (copy, id);
    if (! track || copy.shouldPlay() || ! render.valid() || render.insert != song::getRoute (*track)
        || blocked (copy, *track, false).isNotEmpty())
        return false;
    auto audio = store.has (render.hash) ? store.getFile (render.hash) : retained (render);
    if (! usable (audio, render))
        return false;
    auto* insert = song::resolveRoute (copy, *track);
    for (auto* p : track->pluginList.getPlugins())
        p->deleteFromParent();
    for (auto* p : song::getInsertEffects (*insert))
        p->deleteFromParent();
    const te::TimeRange time (te::TimePosition(), te::TimeDuration::fromSeconds (render.seconds));
    auto wave = track->insertWaveClip ("Freeze", audio, { time, {} }, false);
    if (! wave)
        return false;
    wave->setAutoTempo (false);
    wave->state.setProperty (song::ids::generated, true, nullptr);
    return true;
}

Render Playback::selected (const juce::String& id) const
{
    auto it = choices.find (id);
    return it != choices.end() ? it->second : Render {};
}

void Playback::restore (te::Edit& edit, AssetStore& store)
{
    if (! edit.shouldPlay())
        return;
    if (! appdata::settingsFolder().getChildFile ("Freeze").isDirectory())
        return;
    for (auto* t : song::getChannels (edit))
    {
        auto key = song::getChannelID (*t);
        auto file = preference (edit, key);
        if (! file.existsAsFile())
            continue;
        if (auto xml = juce::XmlDocument::parse (file))
        {
            Render r { xml->getStringAttribute ("hash"), xml->getStringAttribute ("revision"),
                       xml->getStringAttribute ("insert"), xml->getDoubleAttribute ("seconds") };
            if (r.valid() && usable (store.has (r.hash) ? store.getFile (r.hash) : retained (r), r)
                && (revision (edit, *t) == r.source || Render::published (*t).hash == r.hash))
                choices[key] = r;
        }
    }
}

bool Playback::choose (te::AudioTrack& t, const Render& r, AssetStore& store)
{
    if (! r.valid() || ! store.has (r.hash) || r.insert != song::getRoute (t)
        || blocked (t.edit, t, false).isNotEmpty())
        return false;
    if (! usable (store.getFile (r.hash), r))
        return false;
    if (! usable (retained (r), r) && ! appdata::linkOrCopy (store.getFile (r.hash), retained (r)))
        return false;
    auto key = song::getChannelID (t);
    auto file = preference (t.edit, key);
    juce::XmlElement xml ("FREEZE");
    xml.setAttribute ("hash", r.hash);
    xml.setAttribute ("revision", r.source);
    xml.setAttribute ("insert", r.insert);
    xml.setAttribute ("seconds", r.seconds);
    if (file == juce::File() || ! file.getParentDirectory().createDirectory() || ! xml.writeTo (file))
        return false;
    choices[key] = r;
    return true;
}

void Playback::release (te::AudioTrack& track)
{
    auto id = song::getChannelID (track);
    choices.erase (id);
    preference (track.edit, id).deleteFile();
}

void Playback::update (te::Edit& edit, AssetStore& store, bool songMode)
{
    if (! edit.shouldPlay() || (choices.empty() && active.empty()))
        return;

    std::erase_if (choices, [&] (const auto& pair) { return ! song::findChannel (edit, pair.first); });
    std::map<juce::String, juce::String> next;
    std::vector<juce::ValueTree> bypass;
    for (auto* t : song::getChannels (edit))
    {
        const auto id = song::getChannelID (*t);
        auto r = selected (id);
        if (! active.contains (id) && ! r.valid())
            continue;
        auto* insert = song::resolveRoute (edit, *t);
        auto audio = r.valid() && store.has (r.hash) ? store.getFile (r.hash) : r.valid() ? retained (r) : juce::File();
        bool enabled = songMode && r.valid() && audio.existsAsFile() && insert
                       && r.insert == insert->itemID.toString() && blocked (edit, *t, false).isEmpty();

        te::WaveAudioClip* existing = nullptr;
        for (auto* clip : t->getClips())
            if (clip->state.hasProperty ("freezeSource"))
                existing = dynamic_cast<te::WaveAudioClip*> (clip);

        if (enabled && ! existing && ! usable (audio, r))
            enabled = false;
        if (enabled && (! existing || existing->state["freezeSource"].toString() != r.hash))
        {
            const te::TimeRange time (te::TimePosition(), te::TimeDuration::fromSeconds (r.seconds));
            auto wave = t->insertWaveClip ("Freeze", audio, { time, {} }, false);
            if (wave == nullptr)
                enabled = false;
            else
            {
                wave->state.setProperty (song::ids::generated, true, nullptr);
                wave->state.setProperty ("freezeSource", r.hash, nullptr);
                wave->setAutoTempo (false);
            }
        }
        if (existing && (! enabled || existing->state["freezeSource"].toString() != r.hash))
            existing->removeFromParent();
        if (! enabled)
            continue;

        next[id] = r.hash;
        for (auto* p : t->pluginList.getPlugins())
            if (! song::isGeneratedPlugin (p))
                bypass.push_back (p->state);
        for (auto* p : song::getInsertEffects (*insert))
            bypass.push_back (p->state);
    }

    // Tracktion omits frozen plugins from its playback graph. Change the
    // property without creating undo steps, and only for this computer.
    bool changed = next != active;
    for (auto& old : suspended)
        if (std::find (bypass.begin(), bypass.end(), old) == bypass.end())
        {
            old.removeProperty (te::IDs::frozen, nullptr);
            changed = true;
        }
    for (auto& plugin : bypass)
        if (! (bool) plugin[te::IDs::frozen])
        {
            plugin.setProperty (te::IDs::frozen, true, nullptr);
            changed = true;
        }
    active = std::move (next);
    suspended = std::move (bypass);
    if (changed)
        edit.restartPlayback();
}
}
