#include "Bouncer.h"
#include "Freeze.h"
#include "PatternCompiler.h"
#include "MixerRouter.h"

Bouncer::Bouncer (te::Engine& e, AssetStore& a) : engine (e), assets (a) {}

Bouncer::~Bouncer()
{
    cancelled = true;
    if (queue != nullptr)
        queue->cancelAll();

    pool.removeAllJobs (true, 30000);
    queue.reset();
    cleanUp();
}

static juce::ValueTree findClipIn (te::Edit& edit, const juce::String& sid)
{
    for (auto& c : song::getClips (edit))
        if (c[song::ids::sid].toString() == sid)
            return c;

    return {};
}

juce::String Bouncer::start (const juce::ValueTree& songState, const juce::String& clipSid, std::function<void (const Result&)> done, Mode mode)
{
    if (running || queue)
        return "Still bouncing the last clip";

    result = {};
    cancelled = false;
    result.mode = mode;
    result.clipSid = clipSid;
    planned.clear();
    onDone = std::move (done);

    // 1. A private copy of the song (its own ID, so the engine doesn't mix it up with yours).
    auto state = songState.createCopy();
    state.setProperty (te::IDs::projectID, te::ProjectItemID::createNewID (te::ProjectID {}).toString(), nullptr);
    copy = te::loadEditFromState (engine, state, te::Edit::forRendering);

    if (copy == nullptr)
        return "Couldn't make a copy of the song to bounce";

    auto clip = findClipIn (*copy, clipSid);

    if (! clip.isValid() || song::isAutomationClip (clip))
    {
        cleanUp();
        return "That clip doesn't exist any more";
    }

    const double startBeat = clip[song::ids::start];
    const double length = song::getClipLength (*copy, clip);
    result.startBeat = startBeat;

    // 2. Which channels it plays, and what the new audio will be called.
    struct Source { te::AudioTrack* track; juce::String name; };
    std::vector<Source> sources;

    if (song::isAudioClip (clip))
    {
        if (auto* t = song::findChannel (*copy, clip[song::ids::ch].toString()))
            sources.push_back ({ t, song::getAssetName (*copy, clip[song::ids::asset].toString())
                                      .upToLastOccurrenceOf (".", false, false) + " (bounce)" });
    }
    else
    {
        auto pattern = song::findPattern (*copy, clip[song::ids::pattern].toString());
        const double from = song::getPatternOffset (clip);

        for (auto* t : song::getChannels (*copy))
        {
            bool plays = false;

            for (auto& n : song::getNotes (pattern, song::getChannelID (*t)))
                if ((double) n[song::ids::b] >= from - 1.0e-6 && (double) n[song::ids::b] < from + length - 1.0e-6)
                    plays = true;

            if (plays)
                sources.push_back ({ t, pattern[song::ids::name].toString() + " - " + t->getName() });
        }
    }

    if (sources.empty())
    {
        cleanUp();
        return "Nothing plays in that clip";
    }

    // 3. Only this clip plays (automation clips stay: they shape the sound).
    for (auto& c : song::getClips (*copy))
        if (c != clip && ! song::isAutomationClip (c))
            song::removeClip (*copy, c);

    // (Even on a muted track or group: you asked for this clip's sound.)
    {
        const int lane = clip[song::ids::lane];
        song::setLaneMuted (*copy, lane, false);

        if (const auto g = song::getLaneGroupOf (*copy, lane); g.isValid())
            song::setLaneGroupMuted (*copy, g.sid, false);
    }

    // Quick renders are single stereo files, ready for a clean route on every PC.
    // Keep instrument synthesis, clip edits and automation, never the master chain.
    juce::Array<te::EditItemID> selectedTracks;
    if (mode != Mode::replace)
    {
        if (mode == Mode::dry) clip.removeProperty ("wordFx", nullptr);
        clip.removeProperty ("bounceMuted", nullptr);
        for (auto& src : sources)
        {
            src.track->setMute (false);
            if (mode == Mode::dry)
            {
                for (auto* fx : song::getEffects (*src.track))
                    fx->deleteFromParent();
                song::setRoute (*copy, *src.track, {});
            }
        }
        if (mode != Mode::wetWithSends)
            for (auto send : song::getSends (*copy))
                song::removeSend (*copy, send);

        // Restrict rendering to this clip's actual signal path. An unrelated
        // analogue-modelled synth or noisy return can produce audio without notes.
        juce::Array<te::AudioTrack*> path;
        for (auto& src : sources) path.addIfNotAlreadyThere (src.track);
        for (int i = 0; i < path.size(); ++i)
        {
            auto* t = path[i];
            selectedTracks.add (t->itemID);
            if (auto* destination = song::resolveRoute (*copy, *t))
                path.addIfNotAlreadyThere (destination);
            for (auto send : song::getSendsFrom (*copy, t->itemID.toString()))
                if (song::getSendLevel (send) > song::minSendDb)
                    if (auto* target = song::findInsert (*copy, send[song::ids::to].toString()))
                        path.addIfNotAlreadyThere (target);
            for (auto* p : t->pluginList.getPlugins())
                if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p); ext && ext->isEnabled() && ! ext->getAudioPluginInstance())
                {
                    cleanUp();
                    return TRANS ("A plugin is missing on this computer");
                }
            const auto sample = song::getSamplerAsset (*t);
            if (sample.isNotEmpty() && ! assets.has (sample))
            {
                cleanUp();
                return TRANS ("Wait for the sample to arrive");
            }
        }
    }

    // Each channel plays straight out in the copy: rendered on its own, a channel routed into
    // an insert would be silent (its sound goes on into the insert, which isn't rendered).
    // The new audio goes through that same insert afterwards (see apply).
    if (mode == Mode::replace)
        for (auto& src : sources)
            song::setRoute (*copy, *src.track, {});

    compiler = std::make_unique<PatternCompiler> (*copy, assets);
    compiler->setSongMode (true);
    compiler->compileNow();
    router = std::make_unique<MixerRouter> (*copy);
    router->applyNow();

    const double startSeconds = song::beatsToSeconds (*copy, startBeat);
    clipSeconds = song::beatsToSeconds (*copy, startBeat + length) - startSeconds;
    constexpr double tailSeconds = 8.0;   // room for releases and reverbs (trimmed afterwards)

    // The original command keeps separate stems. Quick modes yield one file.
    te::RenderSpecification spec;
    spec.time = te::TimeRange (te::TimePosition::fromSeconds (startSeconds),
                               te::TimePosition::fromSeconds (startSeconds + clipSeconds + tailSeconds));
    spec.tracks = selectedTracks;
    spec.sampleRate = 44100.0;
    spec.channelLayout = "stereo";
    spec.format = te::RenderFormat::wav;
    spec.bitDepth = 24;
    spec.includeTails = false;
    spec.useMasterPlugins = false;

    queue = std::make_unique<te::RenderQueue>();
    const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("COTOSTUDIO bounce");
    folder.createDirectory();

    for (auto& s : sources)
    {
        auto job = spec;
        if (mode == Mode::replace)
            job.tracks = { s.track->itemID };
        else
            s.name = (song::isAudioClip (clip) ? s.name : song::findPattern (*copy, clip[song::ids::pattern].toString())[song::ids::name].toString())
                     + (mode == Mode::dry ? " (Dry)" : " (Wet)");
        job.destination = folder.getChildFile ("bounce-" + juce::Uuid().toString() + ".wav");

        if (te::validateRenderSpecification (*copy, job).failed())
            continue;

        auto planned_ = te::createRenderJob (*copy, job);

        if (! planned_.has_value())
            continue;

        planned_->params.checkNodesForAudio = false;   // a silent channel still gives a (silent) file
        planned_->name = s.name;
        queue->addJob (std::move (*planned_));
        planned.push_back ({ song::getChannelID (*s.track), s.name, job.destination });
        if (mode != Mode::replace) break;
    }

    if (planned.empty())
    {
        cleanUp();
        return "Couldn't set up the bounce";
    }

    queue->onFinished = [this] { rendersFinished(); };
    running = true;
    queue->start();
    return {};
}

void Bouncer::cancel()
{
    cancelled = true;
    if (queue != nullptr)
        queue->cancelAll();
}

juce::String Bouncer::freeze (const juce::ValueTree& snapshot, const juce::String& id,
                              std::function<void (const Result&)> done, int through)
{
    if (running || queue != nullptr)
        return TRANS ("A render is already running");

    auto state = snapshot.createCopy();
    state.setProperty (te::IDs::projectID, te::ProjectItemID::createNewID (te::ProjectID {}).toString(), nullptr);
    copy = te::loadEditFromState (engine, state, te::Edit::forRendering);
    auto* channel = copy ? song::findChannel (*copy, id) : nullptr;
    auto fail = [this] (juce::String error) { cleanUp(); return error; };
    if (channel == nullptr)
        return fail (TRANS ("Cannot open the instrument in the render copy"));
    if (auto reason = ::freeze::blocked (*copy, *channel, true); reason.isNotEmpty())
        return fail (reason);

    auto* insert = song::resolveRoute (*copy, *channel);
    // Print the sum entering this bus. Leave sends and downstream buses live.
    song::setRoute (*copy, *insert, {});
    for (auto s : song::getSendsFrom (*copy, insert->itemID.toString()))
        song::removeSend (*copy, s);
    if (through >= 0)
    {
        auto fx = song::getInsertEffects (*insert);
        if (through > fx.size()) return fail (TRANS ("Chain changed"));
        for (int i = through; i < fx.size(); ++i) fx[i]->deleteFromParent();
    }
    for (auto* member : ::freeze::sources (*copy, *channel))
        for (auto c : song::getClips (*copy))
            if (song::isAudioClip (c) && c[song::ids::ch].toString() == song::getChannelID (*member)
                && ! assets.has (c[song::ids::asset].toString()))
                return fail (TRANS ("Wait for the sample to arrive"));
    // Remove only the copy's insert fader, including its automation. The live
    // fader and master continue to act on the resulting file exactly once.
    if (auto* fader = song::getVolumePlugin (*insert))
        fader->deleteFromParent();
    channel->setMute (false);
    insert->setMute (false);
    compiler = std::make_unique<PatternCompiler> (*copy, assets);
    compiler->setSongMode (true);
    compiler->compileNow();
    router = std::make_unique<MixerRouter> (*copy);
    router->applyNow();

    te::RenderSpecification spec;
    spec.tracks = { insert->itemID };
    spec.includeSourceTracks = true;
    spec.useMasterPlugins = false;
    spec.includeTails = false;
    spec.channelLayout = "stereo";
    spec.sampleRate = 48000;
    spec.format = te::RenderFormat::wav;
    spec.bitDepth = 24;
    clipSeconds = song::beatsToSeconds (*copy, song::getSongLengthBeats (*copy)) + 8.0;
    spec.time = te::TimeRange (te::TimePosition(), te::TimePosition::fromSeconds (clipSeconds));
    spec.destination = juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getChildFile ("coto-freeze-" + juce::Uuid().toString() + ".wav");
    if (auto checked = te::validateRenderSpecification (*copy, spec); checked.failed())
        return fail (checked.getErrorMessage());
    auto job = te::createRenderJob (*copy, spec);
    if (! job)
        return fail (TRANS ("Cannot prepare the render"));
    cancelled = false;
    result = {};
    planned = { { id, channel->getName(), spec.destination } };
    onDone = std::move (done);
    queue = std::make_unique<te::RenderQueue>();
    queue->addJob (std::move (*job));
    queue->onFinished = [this]
    {
        auto jobs = queue->getJobs();
        if (cancelled || jobs.empty() || jobs.front()->getState() != te::RenderQueue::Job::State::completed)
        {
            result.error = cancelled ? TRANS ("Render cancelled") : TRANS ("Render failed");
            finish();
            return;
        }
        // Stream the full song in blocks. Do not allocate a song-sized AudioBuffer.
        const auto part = planned.front();
        pool.addJob ([this, part, weak = juce::WeakReference<Bouncer> (this)]
        {
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (part.file));
            bool sound = false;
            if (reader && reader->lengthInSamples >= (juce::int64) (clipSeconds * reader->sampleRate) - 1)
            {
                juce::AudioBuffer<float> block (2, 8192);
                for (juce::int64 pos = 0; pos < reader->lengthInSamples && ! cancelled && ! sound; pos += 8192)
                {
                    const int n = (int) std::min<juce::int64> (8192, reader->lengthInSamples - pos);
                    if (! reader->read (&block, 0, n, pos, true, true))
                        break;
                    sound = block.getMagnitude (0, n) > 0.0001f;
                }
            }
            reader.reset();
            const auto imported = sound && ! cancelled ? assets.importRecording (part.file, [this] { return cancelled.load(); })
                                                      : AssetStore::ImportResult {};
            juce::MessageManager::callAsync ([weak, part, imported]
            {
                if (weak == nullptr)
                    return;
                if (weak->cancelled)
                    weak->result.error = TRANS ("Render cancelled");
                else if (! imported.ok())
                    weak->result.error = imported.error.isNotEmpty() ? imported.error : TRANS ("Silent or incomplete render");
                else
                    weak->result.parts.push_back ({ part.channelID, part.channelName, imported, imported.lengthSeconds });
                weak->finish();
            });
        });
    };
    running = true;
    queue->start();
    return {};
}

void Bouncer::rendersFinished()
{
    if (! running)
        return;

    if (result.mode != Mode::replace)
        for (auto& job : queue->getJobs())
            if (cancelled || job->getState() != te::RenderQueue::Job::State::completed)
            {
                result.error = cancelled ? TRANS ("Render cancelled") : TRANS ("Render failed");
                finish();
                return;
            }

    // Trimming and adding to the store reads and writes whole files: in the background.
    pool.addJob ([this, weak = juce::WeakReference<Bouncer> (this), jobs = planned, minSeconds = clipSeconds]
    {
        std::vector<Part> parts;
        int silent = 0;
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        for (auto& p : jobs)
        {
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (p.file));

            if (reader == nullptr || reader->lengthInSamples <= 0)
            {
                ++silent;
                p.file.deleteFile();
                continue;
            }

            const int numChannels = (int) juce::jmax (1u, reader->numChannels);
            const int length = (int) reader->lengthInSamples;
            juce::AudioBuffer<float> audio (numChannels, length);
            reader->read (&audio, 0, length, 0, true, true);
            const double rate = reader->sampleRate;
            reader = nullptr;
            p.file.deleteFile();

            // Where the sound ends (-60 dB): the clip lasts at least as long as the original.
            int last = -1;

            for (int ch = 0; ch < numChannels; ++ch)
                for (int i = length; --i > last;)
                    if (std::abs (audio.getSample (ch, i)) > 0.001f)
                    {
                        last = i;
                        break;
                    }

            if (last < 0)
            {
                ++silent;
                continue;
            }

            const int keep = juce::jlimit (1, length, juce::jmax ((int) std::ceil (minSeconds * rate), last + (int) (0.05 * rate)));
            const auto trimmed = p.file.getSiblingFile (p.file.getFileNameWithoutExtension() + " trimmed.wav");

            {
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::OutputStream> out (trimmed.createOutputStream());

                if (out == nullptr)
                    continue;

                auto writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions{}.withSampleRate (rate)
                                                          .withNumChannels (numChannels).withBitsPerSample (24));

                if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, keep))
                {
                    trimmed.deleteFile();
                    continue;
                }
            }

            auto imported = weak != nullptr ? assets.importAudioFile (trimmed) : AssetStore::ImportResult();
            trimmed.deleteFile();

            if (imported.ok())
                parts.push_back ({ p.channelID, p.channelName, imported, keep / rate });
        }

        juce::MessageManager::callAsync ([weak, parts, silent]
        {
            if (weak == nullptr)
                return;

            weak->result.parts = parts;
            weak->result.silentChannels = silent;

            if (parts.empty())
                weak->result.error = silent > 0 ? "The clip renders silent on this PC (a plugin missing here?)" : "The bounce failed";

            weak->finish();
        });
    });
}

void Bouncer::finish()
{
    running = false;

    for (auto& job : queue != nullptr ? queue->getJobs() : std::vector<te::RenderQueue::JobPtr>())
        if (job->getState() == te::RenderQueue::Job::State::failed && result.parts.empty() && result.error.isEmpty())
            result.error = "The bounce failed: " + job->getError();

    // The render queue and the copy go once we're out of its callback.
    juce::MessageManager::callAsync ([weak = juce::WeakReference<Bouncer> (this), r = result, cb = onDone]
    {
        if (weak != nullptr)
        {
            weak->queue.reset();
            weak->cleanUp();
        }

        if (cb)
            cb (r);
    });
}

void Bouncer::cleanUp()
{
    for (auto& p : planned)
        p.file.deleteFile();

    router.reset();
    compiler.reset();
    copy.reset();
}

//==============================================================================
juce::Array<juce::ValueTree> Bouncer::apply (te::Edit& edit, const Result& r)
{
    juce::Array<juce::ValueTree> added;

    if (! r.ok())
        return added;

    // The original clip goes (if nobody deleted it meanwhile); its track takes the first part.
    auto original = findClipIn (edit, r.clipSid);

    if (! original.isValid())
        return added;   // deleted meanwhile (or another song): nothing to replace

    const int firstLane = original[song::ids::lane];
    const bool quick = r.mode != Mode::replace;
    if (! quick)
        song::removeClip (edit, original);

    auto laneIsFree = [&edit] (int lane, double start, double end)
    {
        for (auto& c : song::getClips (edit))
            if ((int) c[song::ids::lane] == lane && (double) c[song::ids::start] < end
                 && (double) c[song::ids::start] + song::getClipLength (edit, c) > start)
                return false;

        return true;
    };

    const auto audible = song::getAudibleLanes (edit);
    int nextLane = firstLane + (quick ? 1 : 0);

    for (size_t i = 0; i < r.parts.size(); ++i)
    {
        auto& part = r.parts[i];
        const double endBeat = song::secondsToBeats (edit, song::beatsToSeconds (edit, r.startBeat) + part.seconds);
        int lane = ! quick && i == 0 ? firstLane : -1;

        for (int l = nextLane; lane < 0 && l < song::numLanes; ++l)
            if ((! quick || audible[(size_t) l]) && laneIsFree (l, r.startBeat, endBeat))
                lane = l;

        if (quick && lane < 0) return {};
        if (lane < 0)
            lane = juce::jmin (song::numLanes - 1, firstLane + (int) i);

        nextLane = lane + 1;
        auto clip = song::addImportedAudio (edit, part.audio, part.channelName + ".wav", lane, r.startBeat);

        if (! clip.isValid())
            continue;

        clip.setProperty (song::ids::duration, juce::jmax (0.01, part.seconds), &edit.getUndoManager());

        if (quick)
        {
            if (auto* ch = song::findChannel (edit, clip[song::ids::ch].toString()))
                song::setRoute (edit, *ch, {});
            original.setProperty ("bounceMuted", true, &edit.getUndoManager());
            added.add (clip);
            break;
        }
        // Through the same insert as the channel it came from.
        if (auto* source = song::findChannel (edit, part.channelID))
            if (auto* channel = song::findChannel (edit, clip[song::ids::ch].toString()))
                song::setRoute (edit, *channel, song::getRoute (*source));

        added.add (clip);
    }

    return added;
}
