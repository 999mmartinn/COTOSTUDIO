#include "Recorder.h"
#include "AppData.h"
#if JUCE_WINDOWS
 #include "HardLinkWin.h"
#else
 #include <unistd.h>
#endif
#include "SongModel.h"

//==============================================================================
// Where each Edit's raw takes go (the engine asks through AppEngineBehaviour).
static juce::CriticalSection& folderLock()
{
    static juce::CriticalSection lock;
    return lock;
}

static std::map<te::Edit*, juce::File>& recordingFolders()
{
    static std::map<te::Edit*, juce::File> folders;
    return folders;
}

static juce::File recordingFolderFor (AssetStore& assets)
{
    // Keep originals outside Cache, separated by the instance's asset slot.
    return appdata::getRoot().getChildFile ("Recordings").getChildFile (assets.getFolder().getFileName());
}

juce::File Recorder::newRecordingFile (te::Edit& e, const juce::String& extension)
{
    juce::File folder;

    {
        const juce::ScopedLock sl (folderLock());
        auto it = recordingFolders().find (&e);

        if (it != recordingFolders().end())
            folder = it->second;
    }

    if (folder == juce::File())
        folder = appdata::getRoot().getChildFile ("Recordings");

    folder.createDirectory();
    return folder.getChildFile ("take-" + juce::Uuid().toString() + extension);
}

//==============================================================================
Recorder::Recorder (te::Engine& e, AssetStore& a) : engine (e), assets (a)
{
}

Recorder::~Recorder()
{
    stopping.store (true);
    pool.removeAllJobs (true, -1);
    attachTo (nullptr);
}

void Recorder::attachTo (te::Edit* newEdit)
{
    stopTimer();

    if (edit != nullptr)
    {
        edit->getTransport().removeListener (this);
        const juce::ScopedLock sl (folderLock());
        recordingFolders().erase (edit);
    }

    skippedMaster.clear();
    quickTake = false;
    ++editGeneration;
    loopTakes = false;
    edit = newEdit;
    recentTakes.clear();

    if (edit == nullptr)
        return;

    edit->getTransport().addListener (this);
    const auto folder = recordingFolderFor (assets);

    // Which remembered choices belong to this song's inserts is decided again.
    for (auto& [id, choice] : choices)
        choice.live = false;

    {
        const juce::ScopedLock sl (folderLock());
        recordingFolders()[edit] = folder;
    }

    applyChoices();
    applyProfile();
}

//==============================================================================
juce::Array<Recorder::Input> Recorder::getInputs() const
{
    auto& dm = engine.getDeviceManager();

    // After switching interfaces the engine may pair inputs up as stereo again:
    // a mic is mono, so keep one input per socket.
    for (auto* d : dm.getWaveInputDevices())
    {
        if (d->getChannels().getNumChannels() > 1 && ! isRecording() && ! isBusy())
        {
            dm.setAllWaveInputsToNumChannels (1);
            dm.dispatchPendingUpdates();
            break;
        }
    }

    juce::Array<Input> list;

    for (auto* d : dm.getWaveInputDevices())
        list.add ({ d->getDeviceID(), d->getName() });

    return list;
}

te::InputDeviceInstance* Recorder::findInstance (const juce::String& inputID) const
{
    if (edit == nullptr || inputID.isEmpty())
        return nullptr;

    edit->getTransport().ensureContextAllocated();

    for (auto* idi : edit->getAllInputDevices())
        if (idi->getInputDevice().getDeviceID() == inputID)
            return idi;

    return nullptr;
}

void Recorder::applyChoices()
{
    if (edit == nullptr)
        return;

    for (auto& [insertID, choice] : choices)
    {
        auto* insert = song::findInsert (*edit, insertID);

        // Another song's insert with the same ID isn't this one (a renamed insert of
        // this song still is: it was matched before it was renamed).
        if (insert == nullptr || (! choice.live && choice.insertName.isNotEmpty() && insert->getName() != choice.insertName))
        {
            choice.live = false;
            continue;
        }

        choice.live = true;
        choice.insertName = insert->getName();
        auto* idi = findInstance (choice.inputID);

        if (idi == nullptr)
            continue;

        // Heard through the insert's effects (like FL), unless monitoring is off (overall or for it).
        idi->getInputDevice().setMonitorMode (inputMonitored (choice.inputID) ? te::InputDevice::MonitorMode::on : te::InputDevice::MonitorMode::off);

        if (! idi->getTargets().contains (insert->itemID))
            if (auto dest = idi->setTarget (insert->itemID, true, nullptr); ! dest)
                log ("Could not connect the input: " + dest.error());

        if (idi->isRecordingEnabled (insert->itemID) != choice.armed)
            idi->setRecordingEnabled (insert->itemID, choice.armed);
    }
}

const Recorder::Choice* Recorder::liveChoice (const juce::String& insertID) const
{
    auto it = choices.find (insertID);
    return it != choices.end() && it->second.live ? &it->second : nullptr;
}

juce::String Recorder::getInputFor (const juce::String& insertID) const
{
    auto* c = liveChoice (insertID);
    return c != nullptr ? c->inputID : juce::String();
}

void Recorder::enableInput (const juce::String& inputID)
{
    auto& dm = engine.getDeviceManager();

    for (auto* d : dm.getWaveInputDevices())
        if (d->getDeviceID() == inputID && ! d->isEnabled())
            dm.setDeviceEnabled (*d, true);
}

void Recorder::setInputFor (const juce::String& insertID, const juce::String& inputID)
{
    if (isRecording() || isBusy())
    {
        log (TRANS ("Finish recording and wait for the take to save before changing audio settings"));
        return;
    }

    auto* insert = edit != nullptr ? song::findInsert (*edit, insertID) : nullptr;

    // Disconnect whatever fed this insert before.
    if (auto it = choices.find (insertID); it != choices.end())
    {
        if (auto* old = findInstance (it->second.inputID); old != nullptr && insert != nullptr)
            if (old->getTargets().contains (insert->itemID))
                (void) old->removeTarget (insert->itemID, nullptr);

        choices.erase (it);
    }

    if (inputID.isEmpty())
        return;

    // One input feeds one insert of this song (selecting it here takes it away from
    // another one; other songs keep theirs).
    for (auto it = choices.begin(); it != choices.end();)
    {
        if (it->second.inputID == inputID && it->second.live)
        {
            if (auto* other = edit != nullptr ? song::findInsert (*edit, it->first) : nullptr)
                if (auto* old = findInstance (inputID); old != nullptr && old->getTargets().contains (other->itemID))
                    (void) old->removeTarget (other->itemID, nullptr);

            it = choices.erase (it);
        }
        else
        {
            ++it;
        }
    }

    enableInput (inputID);
    choices[insertID] = { inputID, true, insert != nullptr ? insert->getName() : juce::String(), true, true };
    applyChoices();
}

bool Recorder::isArmed (const juce::String& insertID) const
{
    auto* c = liveChoice (insertID);
    return c != nullptr && c->armed;
}

void Recorder::setArmed (const juce::String& insertID, bool shouldBeArmed)
{
    auto it = choices.find (insertID);

    if (it == choices.end() || ! it->second.live)
        return;

    it->second.armed = shouldBeArmed;
    applyChoices();
}

int Recorder::getNumArmed() const
{
    int n = 0;

    if (edit != nullptr)
        for (auto& [insertID, choice] : choices)
            if (choice.live && choice.armed && song::findInsert (*edit, insertID) != nullptr && findInstance (choice.inputID) != nullptr)
                ++n;

    return n;
}

juce::StringArray Recorder::getDisarmedWithInput() const
{
    juce::StringArray list;

    if (edit != nullptr)
        for (auto& [insertID, choice] : choices)
            if (choice.live && ! choice.armed && song::findInsert (*edit, insertID) != nullptr && findInstance (choice.inputID) != nullptr)
                list.add (insertID);

    return list;
}

void Recorder::disarmAll()
{
    for (auto& [insertID, choice] : choices)
        if (choice.live)
            choice.armed = false;

    applyChoices();
}

void Recorder::armAllWithInput()
{
    for (auto& [insertID, choice] : choices)
        if (choice.live)
            choice.armed = true;

    applyChoices();
}

void Recorder::setMonitoring (bool shouldMonitor)
{
    monitoring = shouldMonitor;

    if (edit == nullptr)
        return;

    for (auto& [insertID, choice] : choices)
        if (choice.live)
            if (auto* idi = findInstance (choice.inputID))
                idi->getInputDevice().setMonitorMode (inputMonitored (choice.inputID) ? te::InputDevice::MonitorMode::on : te::InputDevice::MonitorMode::off);
}

bool Recorder::inputMonitored (const juce::String& inputID) const
{
    if (! isMonitoring())
        return false;

    for (auto& [insertID, choice] : choices)
        if (choice.live && choice.inputID == inputID && choice.monitored)
            return true;

    return false;
}

bool Recorder::isMonitored (const juce::String& insertID) const
{
    auto* c = liveChoice (insertID);
    return c == nullptr || c->monitored;
}

void Recorder::setMonitored (const juce::String& insertID, bool shouldBeMonitored)
{
    auto it = choices.find (insertID);

    if (it == choices.end() || ! it->second.live)
        return;

    it->second.monitored = shouldBeMonitored;
    applyChoices();
}

juce::String Recorder::saveChoices (bool onlyThisSong) const
{
    juce::StringArray lines;

    for (auto& [insertID, choice] : choices)
        if (choice.live || ! onlyThisSong)
            lines.add (insertID + "\t" + choice.insertName + "\t" + choice.inputID + "\t" + (choice.armed ? "1" : "0")
                         + (choice.monitored ? juce::String() : juce::String ("\tm0")));   // (1.12: monitoring off)

    return lines.joinIntoString ("\n");
}

void Recorder::restoreChoices (const juce::String& text)
{
    for (auto& line : juce::StringArray::fromLines (text))
    {
        auto parts = juce::StringArray::fromTokens (line, "\t", {});

        if (parts.size() < 4 || parts[0].isEmpty() || parts[2].isEmpty())
            continue;

        // A choice made here in this run wins over a remembered one.
        if (auto it = choices.find (parts[0]); it != choices.end() && it->second.live)
            continue;

        choices[parts[0]] = { parts[2], parts[3] == "1", parts[1], false, parts[4] != "m0" };
        enableInput (parts[2]);
    }

    applyChoices();
}

//==============================================================================
bool Recorder::canChangeProfile() const
{
    return edit != nullptr && ! isBusy() && ! isRecording() && ! edit->getTransport().isPlaying();
}

void Recorder::setProfile (Profile next)
{
    if (! canChangeProfile())
        return;

    profile = next;
    applyChoices();
    applyProfile();
    log (profile == Profile::mix ? TRANS ("Mix mode: master effects restored")
                                 : TRANS ("Recording mode: external and latency-inducing master effects bypassed locally. Check listening level."));
}

void Recorder::applyProfile()
{
    if (! canChangeProfile())
        return;

    // Like instrument Freeze, the playback graph alone honours 'frozen'.
    // EditSync excludes it from sync and project snapshots. Do not use
    // Edit::setLowLatencyMonitoring, which modifies shared enabled flags.
    std::vector<juce::ValueTree> next;
    if (profile != Profile::mix)
        for (auto* p : song::getMasterEffects (*edit))
            if ((p->getLatencySeconds() > 0.0 || dynamic_cast<te::ExternalPlugin*> (p) != nullptr)
                && (! p->isFrozen() || std::find (skippedMaster.begin(), skippedMaster.end(), p->state) != skippedMaster.end()))
                next.push_back (p->state);

    bool changed = false;
    for (auto& old : skippedMaster)
        if (std::find (next.begin(), next.end(), old) == next.end())
        {
            old.removeProperty (te::IDs::frozen, nullptr);
            changed = true;
        }

    for (auto& state : next)
        if (! (bool) state[te::IDs::frozen])
        {
            state.setProperty (te::IDs::frozen, true, nullptr);
            changed = true;
        }
    skippedMaster = std::move (next);
    if (changed)
        edit->restartPlayback();
}

void Recorder::setQuickPunchEnabled (bool enabled)
{
    if (isRecording())
        return;

    quickPunch = enabled;
    if (enabled)
    {
        punch.on = false;
        loopTakes = false;
    }
}

bool Recorder::quickPunchOut()
{
    if (! quickTake || ! isRecording())
        return false;

    edit->getTransport().stopRecording (false);
    quickTake = false;
    return true;
}

bool Recorder::isRecording() const
{
    return edit != nullptr && edit->getTransport().isRecording();
}

bool Recorder::start (double startSeconds)
{
    if (edit == nullptr || isRecording())
        return false;

    applyChoices();

    if (getNumArmed() == 0)
        return false;

    applyProfile();
    quickTake = false;
    recordingPeriod = 0;
    continuousStop = false;
    loopSource = emergencySource = juce::File();
    te::TimeRange captureRange;
    if (loopTakes)
    {
        bool mono = false;
        for (auto& [insert, choice] : choices)
            if (choice.live && choice.armed && findInstance (choice.inputID) != nullptr)
                for (auto* device : engine.getDeviceManager().getWaveInputDevices())
                    if (device->getDeviceID() == choice.inputID)
                        mono = device->getChannels().getNumChannels() == 1;

        if (! mono || getNumArmed() != 1 || ! punch.hasRange() || punch.inBeat < 0.0)
        {
            log (TRANS ("Loop recording needs a range and one armed mono input."));
            return false;
        }
        captureRange = edit->tempoSequence.toTime ({ te::BeatPosition::fromBeats (punch.inBeat),
                                                    te::BeatPosition::fromBeats (punch.outBeat) });
        if (captureRange.getLength().inSeconds() < 2.0)
        {
            log (TRANS ("The loop must be at least 2 seconds long."));
            return false;
        }
        startSeconds = captureRange.getStart().inSeconds();
    }

    auto& transport = edit->getTransport();

    auto confirmQuickTake = [&]
    {
        // The engine can set its transport flag even if opening the
        // recording file failed. Never show a red light for an empty stream.
        if (transport.isRecording())
        {
            for (auto* input : edit->getAllInputDevices())
                if (input->isRecording())
                {
                    quickTake = true;
                    return true;
                }
            transport.stopRecording (false);
        }
        log (TRANS ("Could not start QuickPunch. Check the input and recording folder."));
        return false;
    };

    if (quickPunch && transport.isPlaying())
    {
        // Tracktion's live record path prepares armed inputs at the current
        // stream position. No stop, play, seek, pre-roll or count-in.
        auto* ctx = transport.getCurrentPlaybackContext();
        if (ctx == nullptr || ! ctx->getSyncPoint() || ctx->getNodePlayHead() == nullptr)
        {
            log (TRANS ("Wait for playback to start before punching in."));
            return false;
        }

        takePunchIn = takePunchOut = -1.0;
        // SONG playback normally wraps. Disable that before arming the
        // stream, rather than waiting one transport timer tick and risking
        // a wrap inside a take near the end of the song.
        const bool wasLooping = transport.looping;
        transport.looping = false;
        ctx->getNodePlayHead()->setLoopRange (false, {});
        transport.record (false, false);
        if (confirmQuickTake())
            return true;
        transport.looping = wasLooping;
        return false;
    }

    if (transport.isPlaying())
        transport.stop (false, false);

    // The file starts at the song marker or the fixed loop start and simply runs
    // on past the end of the song if you keep going. With a count-in, the engine starts
    // that many bars earlier with the click, and the take still starts at the marker.
    auto countIn = countInBars == 2 ? te::Edit::CountIn::twoBar
                 : countInBars == 1 ? te::Edit::CountIn::oneBar : te::Edit::CountIn::none;
    takePunchIn = takePunchOut = -1.0;

    if (punch.isActive())
    {
        // Punch in / out: the song plays from the pre-roll before the punch-in (you hear
        // what leads into it) and recording starts exactly at the punch-in, the same way
        // as after a count-in (lined up to the sample); recording stops at the punch-out.
        auto& ts = edit->tempoSequence;
        takePunchIn = ts.toTime (te::BeatPosition::fromBeats (punch.inBeat)).inSeconds();
        takePunchOut = ts.toTime (te::BeatPosition::fromBeats (punch.outBeat)).inSeconds();
        startSeconds = takePunchIn;
        countIn = punch.preRollBars >= 2 ? te::Edit::CountIn::twoBar
                : punch.preRollBars == 1 ? te::Edit::CountIn::oneBar : te::Edit::CountIn::none;
    }

    edit->setCountInMode (quickPunch ? te::Edit::CountIn::none : countIn);
    if (loopTakes)
        transport.setLoopRange (captureRange);
    transport.looping = loopTakes;
    transport.setPosition (te::TimePosition::fromSeconds (juce::jmax (0.0, startSeconds)));
    transport.record (false, false);
    if (quickPunch)
        return confirmQuickTake();

    if (loopTakes)
    {
        auto* ctx = transport.getCurrentPlaybackContext();
        if (ctx == nullptr || ! transport.isRecording())
        {
            transport.stop (false, false);
            log (TRANS ("Could not start loop recording."));
            return false;
        }
        recordingPeriod = te::toSamples (captureRange, ctx->getSampleRate()).getLength();
        for (auto* in : edit->getAllInputDevices())
            for (auto target : in->getTargets())
                if (in->isRecording (target))
                    loopSource = in->getRecordingFile (target);
    }

    if (takePunchOut >= 0.0)
    {
        // The pre-roll is just the song: no count-in clicks (the metronome, if on, still clicks).
        edit->setClickTrackRange ({});
        startTimerHz (60);   // watches for the punch-out
    }

    return true;
}

void Recorder::finishLoop()
{
    if (recordingPeriod <= 0 || ! isRecording())
        return;

    // The transport loops; the microphone writes the unlooped stream. Stop
    // this input once, bypassing the engine's destructive split into takes.
    if (auto* ctx = edit->getTransport().getCurrentPlaybackContext())
        for (auto* in : edit->getAllInputDevices())
            if (in->isRecording())
            {
                te::InputDeviceInstance::StopRecordingParameters params;
                params.unloopedTimeToEndRecording = ctx->getUnloopedPosition();
                params.markedRange = edit->getTransport().getLoopRange();
                params.isLooping = false;
                continuousStop = true;
                in->prepareToStopRecording ({});
                if (auto result = in->stopRecording (params); ! result)
                    log (result.error());
                break;
            }
}

void Recorder::recordingAboutToStop (te::InputDeviceInstance&, te::EditItemID)
{
    // An external stop (e.g. device loss) bypasses finishLoop. Preserve the
    // continuous file before the engine renames a shorter copy over it.
    if (recordingPeriod <= 0 || continuousStop || ! loopSource.existsAsFile())
        return;
    auto backup = loopSource.getSiblingFile ("loop-" + juce::Uuid().toString() + loopSource.getFileExtension());
   #if JUCE_WINDOWS
    const auto linked = hardlink::create (backup.getFullPathName().toWideCharPointer(), loopSource.getFullPathName().toWideCharPointer());
   #else
    const auto linked = ::link (loopSource.getFullPathName().toRawUTF8(), backup.getFullPathName().toRawUTF8()) == 0;
   #endif
    if (linked)
        emergencySource = backup;
    else
        log (TRANS ("Interrupted loop. Check the original recordings folder.") + " " + loopSource.getParentDirectory().getFullPathName());
}

void Recorder::timerCallback()
{
    if (edit == nullptr || ! isRecording() || takePunchOut < 0.0)
    {
        stopTimer();
        return;
    }

    // Past the punch-out: recording stops, the song plays on (like FL).
    auto* ctx = edit->getTransport().getCurrentPlaybackContext();
    const double position = ctx != nullptr ? ctx->getPosition().inSeconds() : edit->getTransport().getPosition().inSeconds();

    if (position >= takePunchOut + 0.05)
    {
        stopTimer();
        edit->getTransport().stopRecording (false);
        log ("Punch out: recording stopped, the song plays on");
    }
}

double Recorder::getPreRollStart (double startSeconds) const
{
    if (edit == nullptr || countInBars == 0)
        return startSeconds;

    // Same as the engine: the count-in beats plus half a beat before the start.
    auto& ts = edit->tempoSequence;
    const double beats = ts.getTimeSig (0)->numerator * countInBars + 0.5;
    const auto start = ts.toBeats (te::TimePosition::fromSeconds (startSeconds));
    return ts.toTime (start - te::BeatDuration::fromBeats (beats)).inSeconds();
}

//==============================================================================
void Recorder::recordingFinished (te::InputDeviceInstance&, te::EditItemID targetID,
                                  const juce::ReferenceCountedArray<te::Clip>& recordedClips)
{
    for (auto* clip : recordedClips)
    {
        auto* wave = dynamic_cast<te::WaveAudioClip*> (clip);

        if (wave == nullptr)
            continue;

        const auto file = emergencySource.existsAsFile() ? emergencySource : wave->getSourceFileReference().getFile();
        const auto position = wave->getPosition();
        double start = position.getStart().inSeconds();
        double offset = position.getOffset().inSeconds();
        double length = position.getLength().inSeconds();
        const auto insertID = targetID.toString();

        // Punch in / out: keep only the part between the punch points (the rest of the
        // recording stays in the file: drag the clip's edges out to get it back).
        if (takePunchIn >= 0.0 && takePunchOut > takePunchIn)
        {
            const double from = juce::jmax (start, takePunchIn);
            const double to = juce::jmin (start + length, takePunchOut);
            offset += from - start;
            start = from;
            length = to - from;
        }

        juce::WeakReference<Recorder> weak (this);   // made here, on the message thread
        const auto generation = editGeneration;

        // Remove the engine clip after Tracktion finishes notifying its listeners.
        // Look it up in the original edit, without keeping the clip alive past it.
        juce::MessageManager::callAsync ([weak, generation, clipID = wave->itemID]
        {
            if (weak == nullptr || weak->edit == nullptr || weak->editGeneration != generation)
                return;

            if (te::Clip::Ptr temporary = te::findClipForID (*weak->edit, clipID))
                temporary->removeFromParent();
        });

        const auto period = recordingPeriod;
        if (length < 0.05 && period == 0)
        {
            // Never drop a take without a word: stopped before the punch-in, or nothing came in.
            log (TRANS ("Nothing was recorded there (too short, or stopped before the punch-in). The original recording is kept at") + " " + file.getFullPathName());
            continue;
        }

        ++pendingTakes;
        log ("Saving the take (" + juce::String (length, 1) + " s)...");

        pool.addJob ([this, weak, generation, file, insertID, start, offset, length, period]
        {
            auto result = assets.importRecording (file, [this] { return stopping.load(); });

            juce::MessageManager::callAsync ([weak, generation, result, file, insertID, start, offset, length, period]
            {
                if (weak != nullptr)
                    weak->addTake (result, file, generation, insertID, start, offset, length, period);
            });
        });
    }
}

void Recorder::addTake (const AssetStore::ImportResult& result, const juce::File& original,
                        uint64_t generation, const juce::String& insertID,
                        double startSeconds, double offsetSeconds, double durationSeconds, juce::int64 period)
{
    --pendingTakes;

    if (! result.ok())
    {
        log ("Could not save the take: " + result.error + ". Original kept at " + original.getFullPathName());
        return;
    }

    // The edit may have been replaced while the worker was converting the take.
    if (edit == nullptr || generation != editGeneration)
    {
        log ("The song changed before the take could be added. Original kept at " + original.getFullPathName());
        return;
    }

    edit->getUndoManager().beginNewTransaction();
    // One verified FLAC contains every pass. The first is audible by default.
    const auto first = (juce::int64) std::llround (offsetSeconds * result.sampleRate);
    const auto samples = (juce::int64) std::llround (result.lengthSeconds * result.sampleRate) - first;
    if (period > 0 && samples <= 0)
    {
        log (TRANS ("Empty loop. Original recording retained.") + " " + original.getFullPathName());
        return;
    }
    if (period > 0)
    {
        durationSeconds = (double) std::min (samples, period) / result.sampleRate;
        offsetSeconds = (double) first / result.sampleRate;
    }
    auto clip = song::addRecordedTake (*edit, result, insertID, startSeconds, offsetSeconds, durationSeconds);

    if (! clip.isValid())
    {
        log ("Could not add the take to the song. Original kept at " + original.getFullPathName());
        return;
    }

    if (period > 0)
    {
        auto* um = &edit->getUndoManager();
        clip.setProperty ("compGroup", clip[song::ids::sid], um);
        clip.setProperty ("compPeriod", period, um);
        clip.setProperty ("compFirst", first, um);
        clip.setProperty ("compSamples", samples, um);
        clip.setProperty ("compRate", result.sampleRate, um);
        clip.setProperty ("compPass", 0, um);
        clip.setProperty ("compFrom", 0, um);
        log (TRANS ("Loop takes") + ": " + juce::String (1 + (samples - 1) / period)
             + (samples % period != 0 ? " " + TRANS ("(last pass partial)") : juce::String()));
    }

    // Retain the source even after a successful conversion. A clip in the live edit
    // is not a saved project, and the derived FLAC can be removed with the cache.
    if (auto* channel = song::findChannel (*edit, clip[song::ids::ch].toString()))
        log ("Take added: " + channel->getName() + " (" + juce::String (durationSeconds, 1)
              + " s) - it is being sent to the others");

    if (auto* channel = song::findChannel (*edit, clip[song::ids::ch].toString()))
        recentTakes.push_back ({ clip, channel->getName(), juce::Time::getMillisecondCounter() });
    takeWatch.startTimer (500);

    if (onTakeAdded)
        onTakeAdded (clip);
}

void Recorder::watchTakes()
{
    const auto now = juce::Time::getMillisecondCounter();

    for (auto it = recentTakes.begin(); it != recentTakes.end();)
    {
        if (edit != nullptr && ! it->clip.isAChildOf (edit->state))
        {
            const bool undone = edit->getUndoManager().canRedo();
            log ("The take " + it->name + " left the playlist " + juce::String ((now - it->addedAt) / 1000.0, 1) + " s after it was added"
                  + (undone ? " (undone: Ctrl+Y brings it back)" : ""));
            it = recentTakes.erase (it);
        }
        else if (now - it->addedAt > 60000)
            it = recentTakes.erase (it);
        else
            ++it;
    }

    if (recentTakes.empty())
        takeWatch.stopTimer();
}
