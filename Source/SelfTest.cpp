// Automatic test: one host and two joiners in the same process, talking over
// real TCP sockets on 127.0.0.1. Run with:
//   SyncTest --selftest [--plugin=<path to a VST3 effect>] [--dump=<dir>]

#include "Comp.h"
#include "SelfTest.h"
#include "Invitation.h"
#include "Sections.h"
#include "PianoRoll.h"
#include "Recovery.h"
#include "Watchdog.h"
#include "Bouncer.h"
#include "QuietBuffersTest.h"
#include "VocalTests.h"
#include "PrivateLyrics.h"
#include "Backups.h"
#include <iostream>
#include <thread>
#include <mutex>
#include "Session.h"
#include "SongModel.h"
#include "PatternCompiler.h"
#include "DrumSynthPlugin.h"
#include "ParametricEQPlugin.h"
#include "LimiterPlugin.h"
#include "DelayPlugin.h"
#include "ReverbPlugin.h"
#include "SidechainPlugin.h"
#include "MixerRouter.h"
#include "Mixer.h"
#include "ProjectFile.h"
#include "Scales.h"
#include "Exporter.h"
#include "SamplerPlugin.h"
#include "EditorState.h"
#include "ChannelRack.h"
#include "Playlist.h"
#include "SamplePreviewer.h"
#include "SoundLibrary.h"
#include "FileImport.h"
#include "AppData.h"
#include "FlpImport.h"
#include "MoreFx.h"
#include "ExtraFx.h"
#include "NoteTools.h"
#include "AudioTools.h"
#include "SelfTestMp3.h"
#if JUCE_LINUX
 #include "PluginScanProcess.h"
#endif

namespace
{
    /** Writes a small FL Studio project (.flp) the way FL does, for the import test. */
    struct FlpWriter
    {
        juce::MemoryOutputStream events;

        void byteEvent (int id, int v)               { events.writeByte ((char) id); events.writeByte ((char) v); }
        void wordEvent (int id, int v)               { events.writeByte ((char) id); events.writeShort ((short) v); }
        void dwordEvent (int id, juce::uint32 v)     { events.writeByte ((char) id); events.writeInt ((int) v); }

        void dataEvent (int id, const void* data, size_t size)
        {
            events.writeByte ((char) id);

            for (auto n = size;;)
            {
                auto b = (juce::uint8) (n & 0x7f);
                n >>= 7;
                events.writeByte ((char) (n > 0 ? (b | 0x80) : b));
                if (n == 0) break;
            }

            events.write (data, size);
        }

        void dataEvent (int id, const juce::MemoryBlock& m)    { dataEvent (id, m.getData(), m.getSize()); }

        void textEvent (int id, const juce::String& s)          // UTF-16, as FL writes texts
        {
            juce::MemoryOutputStream t;
            for (auto p = s.getCharPointer(); ! p.isEmpty();)
                t.writeShort ((short) p.getAndAdvance());
            t.writeShort (0);
            dataEvent (id, t.getData(), t.getDataSize());
        }

        static void record (juce::MemoryOutputStream& o, int id, const juce::MemoryBlock& m)
        {
            o.writeInt (id);
            o.writeInt64 ((juce::int64) m.getSize());
            o.write (m.getData(), m.getSize());
        }

        static juce::MemoryBlock text8 (const juce::String& s)  { return juce::MemoryBlock (s.toRawUTF8(), s.getNumBytesAsUTF8()); }

        juce::MemoryBlock finish()
        {
            juce::MemoryOutputStream f;
            f.write ("FLhd", 4);  f.writeInt (6);  f.writeShort (0);  f.writeShort (1);  f.writeShort (96);
            f.write ("FLdt", 4);  f.writeInt ((int) events.getDataSize());
            f.write (events.getData(), events.getDataSize());
            return f.getMemoryBlock();
        }
    };

    struct Step
    {
        juce::String name;
        std::function<void()> action;
        std::function<bool()> done;
        int timeoutMs = 8000;
        int minWaitMs = 0;
        bool optional = false;
    };
}

namespace
{
    /** A sound card simulated through the engine's "hosted" audio device: one mono
        input (the "microphone") that the test feeds by hand, and a stereo output. */
    struct SimulatedSoundCard
    {
        static constexpr double sampleRate = 44100.0;
        static constexpr int blockSize = 512;

        explicit SimulatedSoundCard (te::Engine& e)
            : engine (e), io (e.getDeviceManager().getHostedAudioDeviceInterface())
        {
            // Blocks are fed faster than real time: don't let the CPU guard mute them.
            engine.getDeviceManager().setCpuLimitBeforeMuting (1000.0);

            te::HostedAudioDeviceInterface::Parameters p;
            p.sampleRate = sampleRate;
            p.blockSize = blockSize;
            p.inputChannels = 1;
            p.outputChannels = 2;
            io.initialise (p);
            io.prepareToPlay (sampleRate, blockSize);
            engine.getDeviceManager().dispatchPendingUpdates();
        }

        ~SimulatedSoundCard()
        {
            stopFeeding();
            engine.getDeviceManager().deviceManager.closeAudioDevice();
            engine.getDeviceManager().removeHostedAudioDeviceInterface();
        }

        /** Sings into the "mic": a sine of this level for this long (level 0 = silence).
            Always whole blocks, like a real sound card (the hosted device holds back
            partial blocks, which would blur the timing checks). 437.31 Hz so the wave's
            phase never repeats within the test and identifies each input sample. */
        void feed (double seconds, float level, double frequency = 437.31)
        {
            const int total = juce::jmax (1, (int) std::ceil (seconds * sampleRate / blockSize)) * blockSize;
            juce::MidiBuffer midi;

            for (int done = 0; done < total;)
            {
                const int n = juce::jmin (blockSize, total - done);
                juce::AudioBuffer<float> buffer (2, n);
                buffer.clear();

                for (int i = 0; i < n; ++i)
                    buffer.setSample (0, i, level * (float) std::sin (juce::MathConstants<double>::twoPi * frequency
                                                                       * (double) (samplesFed + i) / sampleRate));

                io.processBlock (buffer, midi);
                samplesFed += n;
                done += n;
            }
        }

        /** Feeds silence into the mic and returns the loudest sample that came out
            of the "speakers" (what the engine and anything else on the card played). */
        float feedSilenceAndMeasure (double seconds)
        {
            const int total = juce::jmax (1, (int) std::ceil (seconds * sampleRate / blockSize)) * blockSize;
            juce::MidiBuffer midi;
            float peak = 0.0f;

            for (int done = 0; done < total; done += blockSize)
            {
                juce::AudioBuffer<float> buffer (2, blockSize);
                buffer.clear();
                io.processBlock (buffer, midi);
                peak = juce::jmax (peak, buffer.getMagnitude (0, blockSize));
                samplesFed += blockSize;
            }

            return peak;
        }

        /** Like a real interface: keeps processing blocks of tone on its own thread
            (a little faster than real time) until stopFeeding(). After each block it notes
            where this Edit's playhead was, so the test can tell which input sample was
            going in at any song position. */
        void startFeeding (float level, te::Edit& editToWatch)
        {
            stopFeeding();
            keepFeeding = true;
            watched = &editToWatch;

            feeder = std::thread ([this, level]
            {
                while (keepFeeding)
                {
                    feed ((double) blockSize / sampleRate, level);

                    if (auto* ctx = watched->getTransport().getCurrentPlaybackContext())
                    {
                        const std::lock_guard<std::mutex> lock (marksLock);
                        marks.push_back ({ samplesFed, ctx->getPosition().inSeconds() });
                    }

                    std::this_thread::sleep_for (std::chrono::milliseconds (5));
                }
            });
        }

        void stopFeeding()
        {
            keepFeeding = false;

            if (feeder.joinable())
                feeder.join();
        }

        /** The input sample going in when the playhead was at this time (from a block
            played after that time, while the song ran without jumps). -1 if unknown. */
        juce::int64 inputSampleAt (double seconds)
        {
            const std::lock_guard<std::mutex> lock (marksLock);

            for (auto& m : marks)
                if (m.second > seconds + 0.05)
                    return m.first - (juce::int64) std::llround ((m.second - seconds) * sampleRate);

            return -1;
        }

        double lastPosition()
        {
            const std::lock_guard<std::mutex> lock (marksLock);
            return marks.empty() ? -1.0 : marks.back().second;
        }

        te::Engine& engine;
        te::HostedAudioDeviceInterface& io;
        std::atomic<juce::int64> samplesFed { 0 };
        std::thread feeder;
        std::atomic<bool> keepFeeding { false };
        te::Edit* watched = nullptr;
        std::mutex marksLock;
        std::vector<std::pair<juce::int64, double>> marks;
    };
}

class SelfTest::Impl  : private juce::Timer
{
public:
    Impl (te::Engine& e, const juce::StringArray& args, std::function<void (int)> onFinished)
        : engine (e), finished (std::move (onFinished))
    {
        for (auto& a : args)
        {
            if (a.startsWith ("--plugin="))   pluginFile = juce::File (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
            if (a.startsWith ("--dump="))     dumpDir = juce::File (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
            if (a.startsWith ("--only="))     onlySteps = a.fromFirstOccurrenceOf ("=", false, false).unquoted();
            if (a.startsWith ("--plugin2="))  vst2File = juce::File (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
            if (a.startsWith ("--bridged="))  bridgedFile = juce::File (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
            if (a.startsWith ("--flp="))      probeFlp = juce::File (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
        }

        // The test plugin's VST2 build sits next to its VST3 one (.../VST3/x.vst3 -> .../VST/).
        if (! vst2File.exists() && pluginFile.exists())
            for (auto& f : pluginFile.getParentDirectory().getParentDirectory().getChildFile ("VST")
                                     .findChildFiles (juce::File::findFiles, false, "*.dll;*.so"))
                vst2File = f;

        // Each simulated PC gets its own folder of audio files, like separate computers.
        testRoot = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("synctest-selftest");
        testRoot.deleteRecursively();   // leftovers from an earlier run (ignored if locked)
        testRoot.createDirectory();

        for (auto* s : { &host, &peer1, &peer2 })
        {
            auto* label = s == &host ? "host" : (s == &peer1 ? "peer1" : "peer2");
            s->peerName = label;
            s->onLog = [label] (const juce::String& m) { std::cout << "    [" << label << "] " << m << std::endl; };
            s->setAssetFolder (testRoot.getChildFile (juce::String (label) + "-assets"));
            s->onTempoQuestion = [this, s] (const collab::Session::TempoQuestion& q) { tempoAsked[s].add (q); };
            s->onTempoQuestionClosed = [this, s] (int id) { tempoClosed[s].add (id); };
            s->onSharedPatternOffered = [this, s] (const juce::String& sid, const juce::String&) { patternOffers[s].add (sid); };
        }

        toneFile  = writeTestWav (testRoot.getChildFile ("tone.wav"), 2.0, 440.0, false);
        voiceFile = writeTestWav (testRoot.getChildFile ("voice.wav"), 1.0, 220.0, false);
        bigFile   = writeTestWav (testRoot.getChildFile ("big.wav"), 60.0, 0.0, true);   // ~10 MB as FLAC

        buildSteps();

        // Developer: --only=<text> runs just the steps whose name contains it (for the
        // measurement steps, which need no network); several texts: separated by "|".
        if (onlySteps.isNotEmpty())
        {
            const auto wanted = juce::StringArray::fromTokens (onlySteps, "|", {});
            steps.erase (std::remove_if (steps.begin(), steps.end(), [&wanted] (const Step& st)
                         {
                             for (auto& w : wanted)
                                 if (w.isNotEmpty() && st.name.contains (w))
                                     return false;

                             return true;
                         }),
                         steps.end());
        }

        startTimer (20);
    }

private:
    te::Engine& engine;
    std::function<void (int)> finished;
    juce::File pluginFile, vst2File, dumpDir, probeFlp, bridgedFile;   // bridgedFile: a real plugin behind yabridge
    int probeResyncs = 0;
    juce::String onlySteps;
    std::unique_ptr<SimulatedSoundCard> soundCard;   // declared first: outlives the sessions
    std::unique_ptr<SamplePreviewer> previewer;       // the sound browser's preview (on the simulated card)
    double previewFed = 0.0;
    float previewLoudAt4 = -1.0f;
    collab::Session host { engine }, peer1 { engine }, peer2 { engine };
    collab::Session fourth { engine };   // a PC that only opens a saved song
    std::vector<Step> steps;
    size_t current = 0;
    bool actionRun = false;
    // Longest time between two ticks of this timer: how long the message thread was busy in one go.
    // Evidence for the watchdog threshold (the Watchdog steps sleep on purpose and are left out).
    juce::uint32 lastTick = 0;
    int worstGapMs = 0;
    juce::String worstGapStep;
    juce::uint32 stepStart = 0;
    int passed = 0, failed = 0, skipped = 0;
    juce::StringArray failures;
    juce::String deletedChannelID;
    juce::String rejoinRefusal;
    bool loopRefused = false;

    // Audio file sharing
    juce::File testRoot, toneFile, voiceFile, bigFile;
    bool pointerHidden = false;
    int playCompilesBefore = 0, playResult = -1;
    int bigSongResult = -1;                          // 2.2 speed test (1 = passed)
    int playlistDrawResult = -1;                     // 2.6 playlist drawing speed (1 = done)
    int playheadClockResult = -1;                    // 2.6 the playhead's clock (1 = even)
    juce::String bigFake;                            // 2.2: a damaged big transfer
    bool bigFakeAccepted = false, bigFakeChecking = false;
    juce::String secondHash;
    juce::uint32 secondAskedAt = 0;
    int secondHostTook = -1;
    struct DragTest { int before = 0, duringHold = -1; double original = 0.0; bool released = false; } dragTest;
    juce::String toneHash, voiceHash, bigHash;
    bool bigStillTransferring = false;

    // People, chat, browser
    juce::StringArray compiledBeforeSplit;

    // 1.8: cutting, fades, stretch
    juce::String cutsHash;
    float duckRatio = 0.0f;
    bool loopRuleOk = false;
    juce::String groupSid;
    juce::StringArray compiledBeforeMarker;
    float cutsBaseline = 0.0f;
    juce::StringArray compiledBeforeCut;
    std::unique_ptr<Bouncer> testBouncer;
    Bouncer::Result bounceResult;
    bool bounceDone = false, bounceApplied = false;

    // Song files
    juce::File projectFile, legacyFile;
    appdata::MigrationResult migrationResult;
    juce::String migrationHash;
    project::SaveResult saveResult;
    bool saveDone = false, openDone = false;
    juce::String openError { "not done" }, newError { "not done" };
    int openedBefore = 0, notAdded = 0;
    int resyncsBefore = 0, channelsBefore = 0, clipsBefore = 0, insertsBefore = 0;
    int inPlaceBefore = 0;
    double playFed = 0.0;
    juce::ValueTree playAutoClip;
    bool playWasSong = false;

    /** Counts writes to a song's tree, and how many of them are song changes. */
    struct PlayWriteCounter  : juce::ValueTree::Listener
    {
        explicit PlayWriteCounter (collab::EditSync& s) : sync (s) {}
        collab::EditSync& sync;
        int raw = 0, song = 0;
        juce::StringArray what;

        void note (bool isSong, const juce::String& text)
        {
            ++raw;
            what.addIfNotAlreadyThere ((isSong ? "SONG " : "") + text);

            if (isSong)
                ++song;
        }

        void valueTreePropertyChanged (juce::ValueTree& v, const juce::Identifier& p) override
        { note (sync.isSongChange (v, p), v.getType().toString() + "." + p.toString()); }
        void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& c) override
        { note (sync.isSongChange (parent, c), "+" + c.getType().toString()); }
        void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& c, int) override
        { note (sync.isSongChange (parent, c), "-" + c.getType().toString()); }
    };

    std::unique_ptr<PlayWriteCounter> playCounter;
    bool rejoinedAlone = false;
    te::Edit* driftEdit = nullptr;
    te::Plugin* driftPlugin = nullptr;
    bool eqEdited = false, limiterEdited = false, delayEdited = false, reverbEdited = false;

    // Tempo approval, sharing playback
    std::map<collab::Session*, juce::Array<collab::Session::TempoQuestion>> tempoAsked;
    std::map<collab::Session*, juce::Array<int>> tempoClosed;
    std::map<collab::Session*, juce::StringArray> patternOffers;
    juce::String shareError { "not done" };
    double shareOffset = 0.0;

    // Solo, sends, export, count-in
    juce::String sendsCheck;
    float sendOpen = 0.0f, sendClosed = 0.0f;
    std::unique_ptr<Exporter> exporter;
    bool exportDone = false;
    Exporter::Result exportResult;
    juce::int64 fedAtTake2Start = -1;

    // Punch in / out, templates
    juce::int64 fedAtTake3Start = -1;
    bool punchStoppedWhilePlaying = false, disarmCheck = false;
    juce::File templateFile;
    juce::String templateChoices, templateVocalsID;
    bool emptySongHadInput = false, scaleCheck = false;

    // FL Studio template import
    bool flpCheck = false, cleanupCheck = false, backupCheck = false;
    std::map<juce::String, bool> checks;   // results worked out once, in a step's action
    juce::String masterAutoSid;

    // Your sounds (sound browser): preview, sampler channels, MIDI files
    juce::File beatsFolder, boomFile, longFile, midiFile;
    juce::String boomHash, longHash, midiLogOnSynth, midiLogNew;
    juce::int64 contentBeforePreview = 0;
    int assetsBeforePreview = 0;
    bool p2WasSongMode = true, exportCopyLoaded = false;

    /** A mono drum-like hit: a sine that fades out over the file. */
    static juce::File writeHitWav (juce::File f, double seconds, double freq)
    {
        f.getParentDirectory().createDirectory();
        f.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out (f.createOutputStream());
        auto writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions{}
                                                    .withSampleRate (44100.0).withNumChannels (1).withBitsPerSample (16));

        if (writer == nullptr)
            return f;

        const int n = (int) (seconds * 44100.0);
        juce::AudioBuffer<float> buffer (1, n);

        for (int i = 0; i < n; ++i)
        {
            const double t = i / 44100.0;
            buffer.setSample (0, i, (float) (0.6 * std::exp (-t / (seconds * 0.25)) * std::sin (juce::MathConstants<double>::twoPi * freq * t)));
        }

        writer->writeFromAudioSampleBuffer (buffer, 0, n);
        return f;
    }

    /** A MIDI file with 4 notes in the first 2 bars, and one far away at bar 11. */
    static juce::File writeTestMidi (juce::File f)
    {
        f.getParentDirectory().createDirectory();
        f.deleteFile();
        juce::MidiMessageSequence seq;
        struct N { int pitch; double beat, length; int velocity; };

        for (auto n : { N { 60, 0.0, 1.0, 100 }, N { 64, 1.0, 1.0, 90 }, N { 67, 2.0, 0.5, 80 }, N { 72, 4.0, 2.0, 110 },
                        N { 48, 40.0, 1.0, 100 } })
        {
            seq.addEvent (juce::MidiMessage::noteOn (1, n.pitch, (juce::uint8) n.velocity), n.beat * 960.0);
            seq.addEvent (juce::MidiMessage::noteOff (1, n.pitch), (n.beat + n.length) * 960.0);
        }

        seq.updateMatchedPairs();
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote (960);
        midi.addTrack (seq);
        juce::FileOutputStream out (f);
        midi.writeTo (out);
        return f;
    }

    /** A channel's notes in Pattern 1 as sorted "pitch@beat+length v velocity" strings. */
    static juce::StringArray notesIn (te::Edit& e, const juce::String& channelName)
    {
        juce::StringArray list;

        if (auto* t = ch (e, channelName))
            for (auto& n : song::getNotes (pat (e, "Pattern 1"), song::getChannelID (*t)))
                list.add (juce::String ((int) n[song::ids::p]) + "@" + juce::String ((double) n[song::ids::b], 2)
                           + "+" + juce::String ((double) n[song::ids::l], 2) + "v" + juce::String ((int) n[song::ids::v]));

        list.sort (true);
        return list;
    }

    /** Renders some channels of an Edit (its loop range) and measures the peak in several beat windows. */
    juce::Array<float> renderPeaks (te::Edit& e, juce::StringArray trackNames, std::initializer_list<std::pair<double, double>> windows)
    {
        juce::Array<float> peaks;
        auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("synctest-render", ".wav");
        juce::BigInteger tracks;
        auto all = te::getAllTracks (e);

        for (int i = 0; i < all.size(); ++i)
            if (trackNames.contains (all[i]->getName()))
                tracks.setBit (i);

        const bool ok = te::Renderer::renderToFile ("test", file, e, e.getTransport().getLoopRange(), tracks, true, true, {}, false);

        for (auto& w : windows)
            peaks.add (ok ? peakOf (file, timeOfBeat (e, w.first), timeOfBeat (e, w.second)) : -1.0f);

        file.deleteFile();
        return peaks;
    }

    // Automation
    juce::String autoSid;
    int sentBeforeAutomation = 0;
    float autoEarly = -1.0f, autoLate = -1.0f, autoQuiet = -1.0f, autoLoud = -1.0f;

    juce::ValueTree autoClip (te::Edit& e)
    {
        for (auto& c : song::getClips (e))
            if (c[song::ids::sid].toString() == autoSid)
                return c;

        return {};
    }

    static te::AutomatableParameter* kickVolume (te::Edit& e)
    {
        return song::getVolumePlugin (*ch (e, "Kick"))->volParam.get();
    }

    float renderPeakBetween (te::Edit& e, juce::StringArray trackNames, double fromBeat, double toBeat)
    {
        auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("synctest-render", ".wav");
        juce::BigInteger tracks;
        auto all = te::getAllTracks (e);

        for (int i = 0; i < all.size(); ++i)
            if (trackNames.contains (all[i]->getName()))
                tracks.setBit (i);

        if (! te::Renderer::renderToFile ("test", file, e, e.getTransport().getLoopRange(), tracks, true, true, {}, false))
            return -1.0f;

        const float peak = peakOf (file, timeOfBeat (e, fromBeat), timeOfBeat (e, toBeat));
        file.deleteFile();
        return peak;
    }
    double preRollSeconds = 0.0;

    static juce::String outputOf (te::Edit& e, te::AudioTrack* t)
    {
        return t != nullptr ? t->getOutput().getOutputName() : juce::String ("?");
    }

    static int countGenerated (te::AudioTrack* t, bool sends)
    {
        int n = 0;

        if (t != nullptr)
            for (auto* p : t->pluginList.getPlugins())
                if (song::isGeneratedPlugin (p) && (sends ? dynamic_cast<te::AuxSendPlugin*> (p) != nullptr
                                                          : dynamic_cast<te::AuxReturnPlugin*> (p) != nullptr))
                    ++n;

        return n;
    }

    void startExport (const juce::File& dest, bool song, Exporter::Format format, bool stems)
    {
        exportDone = false;
        exportResult = {};
        exporter = std::make_unique<Exporter> (engine, host.getAssetStore());

        Exporter::Options o;
        o.wholeSong = song;
        o.patternSid = pat (H(), "Pattern 1")[song::ids::sid].toString();
        o.format = format;
        o.stems = stems;
        o.destination = dest;
        auto folder = dest.getParentDirectory();
        folder.deleteRecursively();
        if (stems)
        {
            folder.createDirectory();
            folder.getChildFile ("mix.rendering.wav").replaceWithText ("unrelated");
            dest.replaceWithText ("previous");
        }

        auto error = exporter->start (host.getSync()->createSnapshot(), o, [this] (const Exporter::Result& r)
        {
            exportResult = r;
            exportDone = true;
        });

        if (error.isNotEmpty())
        {
            exportResult.error = error;
            exportDone = true;
        }
    }

    static double lengthOf (const juce::File& f)
    {
        double length = -1.0;
        peakOf (f, 0.0, 0.01, &length);
        return length;
    }
    juce::int64 newSongHash = 0;

    int lastQuestion (collab::Session& s) { auto& a = tempoAsked[&s]; return a.isEmpty() ? 0 : a.getLast().id; }
    bool questionOpen (collab::Session& s)
    {
        const int id = lastQuestion (s);
        return id != 0 && ! tempoClosed[&s].contains (id);
    }

    static double bpmOf (te::Edit& e)       { return e.tempoSequence.getTempo (0)->getBpm(); }
    static double beatOf (te::Edit& e)      { return e.tempoSequence.toBeats (e.getTransport().getPosition()).inBeats(); }
    static double timeOfBeat (te::Edit& e, double beat) { return e.tempoSequence.toTime (te::BeatPosition::fromBeats (beat)).inSeconds(); }

    bool compiledEqual (collab::Session& a, collab::Session& b)
    {
        for (auto* t : song::getChannels (*a.getEdit()))
            if (compiled (a, t->getName()) != compiled (b, t->getName())
                 || compiledAudio (a, t->getName()) != compiledAudio (b, t->getName()))
                return false;

        return true;
    }

    // Recording
    juce::String vocalsID, takeHash;
    bool recordStarted = false;
    juce::int64 fedAtTakeStart = -1;   // which input sample was playing at the take's start (measured)
    static constexpr int port = 47811;

    te::Edit& H()  { return *host.getEdit(); }
    te::Edit& P1() { return *peer1.getEdit(); }
    te::Edit& P2() { return *peer2.getEdit(); }

    //==============================================================================
    static te::AudioTrack* ch (te::Edit& e, const juce::String& name)
    {
        for (auto* t : song::getChannels (e))
            if (t->getName() == name)
                return t;

        return nullptr;
    }

    static juce::ValueTree pat (te::Edit& e, const juce::String& name)
    {
        for (auto& p : song::getPatterns (e))
            if (p[song::ids::name].toString() == name)
                return p;

        return {};
    }

    static bool hasStep (te::Edit& e, const juce::String& patternName, const juce::String& channelName, int step)
    {
        auto p = pat (e, patternName);
        auto* t = ch (e, channelName);
        return p.isValid() && t != nullptr && song::hasStep (p, song::getChannelID (*t), step);
    }

    static juce::ValueTree note (te::Edit& e, const juce::String& patternName, const juce::String& channelName, int pitch, double beat)
    {
        auto p = pat (e, patternName);
        auto* t = ch (e, channelName);
        return p.isValid() && t != nullptr ? song::findNoteAt (p, song::getChannelID (*t), pitch, beat) : juce::ValueTree();
    }

    static te::AutomatableParameter* drumParam (te::Edit& e, const juce::String& channelName, const juce::String& paramID)
    {
        if (auto* t = ch (e, channelName))
            if (auto* inst = song::getInstrument (*t))
                if (auto ap = inst->getAutomatableParameterByID (paramID))
                    return ap.get();

        return nullptr;
    }

    static float effectKnob (te::Edit& e)
    {
        if (auto* t = ch (e, "Synth"))
            for (auto* p : song::getEffects (*t))
                if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p))
                    if (auto* pi = ext->getAudioPluginInstance())
                        if (! pi->getParameters().isEmpty())
                            return pi->getParameters()[0]->getValue();

        return -1.0f;
    }

    static void setEffectKnob (te::Edit& e, float v)
    {
        if (auto* t = ch (e, "Synth"))
            for (auto* p : song::getEffects (*t))
                if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p))
                    if (auto* pi = ext->getAudioPluginInstance())
                        pi->getParameters()[0]->setValueNotifyingHost (v);
    }

    juce::StringArray compiled (collab::Session& s, const juce::String& channelName)
    {
        if (auto* t = ch (*s.getEdit(), channelName))
            if (auto* c = s.getCompiler())
                return c->describeCompiledNotes (*t);

        return {};
    }

    /** A 16-bit stereo WAV: a sine tone, or noise (noise hardly compresses, so it makes a big transfer). */
    static juce::File writeTestWav (juce::File f, double seconds, double freq, bool noise)
    {
        f.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out (f.createOutputStream());
        auto writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions{}
                                                    .withSampleRate (44100.0).withNumChannels (2).withBitsPerSample (16));

        if (writer == nullptr)
            return f;

        const int n = (int) (seconds * 44100.0);
        juce::AudioBuffer<float> buffer (2, n);
        juce::Random random (1234);

        for (int i = 0; i < n; ++i)
        {
            const float v = noise ? (random.nextFloat() * 2.0f - 1.0f) * 0.3f
                                  : 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * freq * i / 44100.0);
            buffer.setSample (0, i, v);
            buffer.setSample (1, i, noise ? (random.nextFloat() * 2.0f - 1.0f) * 0.3f : v);   // noise: different per side
        }

        writer->writeFromAudioSampleBuffer (buffer, 0, n);
        return f;
    }

    /** True if this PC has the file and its content matches the fingerprint. */
    static bool hasVerified (collab::Session& s, const juce::String& hash)
    {
        auto& store = s.getAssetStore();
        return hash.isNotEmpty() && store.has (hash) && AssetStore::fingerprint (store.getFile (hash)) == hash;
    }

    static juce::ValueTree audioClipOf (te::Edit& e, const juce::String& hash)
    {
        for (auto& c : song::getClips (e))
            if (song::isAudioClip (c) && c[song::ids::asset].toString() == hash)
                return c;

        return {};
    }

    static int chatCount (collab::Session& s, const juce::String& text)
    {
        int n = 0;

        for (auto& line : s.getChat())
            if (line.text == text)
                ++n;

        return n;
    }

    /** A person's roster id (as the host lists them). */
    juce::String idOf (const juce::String& name)
    {
        for (auto& p : host.getPeople())
            if (p.name == name)
                return p.id;

        return {};
    }

    static juce::StringArray peopleNames (collab::Session& s)
    {
        juce::StringArray names;

        for (auto& p : s.getPeople())
            names.add (p.name + (p.isHost ? "*" : "") + (p.isMe ? "(me)" : ""));

        return names;
    }

    /** Every channel's compiled notes, as one list (to compare what the song plays). */
    juce::StringArray allCompiled (collab::Session& s)
    {
        juce::StringArray all;

        for (auto* t : song::getChannels (*s.getEdit()))
            for (auto& n : compiled (s, t->getName()))
                all.add (t->getName() + ":" + n);

        all.sort (false);
        return all;
    }

    static juce::ValueTree clipOfChannel (te::Edit& e, const juce::String& channelName)
    {
        if (auto* t = ch (e, channelName))
            for (auto& c : song::getClips (e))
                if (song::isAudioClip (c) && c[song::ids::ch].toString() == song::getChannelID (*t))
                    return c;

        return {};
    }

    /** Peak level of an audio file between two times (seconds); -1 if unreadable. */
    static float peakOf (const juce::File& f, double from, double to, double* lengthOut = nullptr)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (f));

        if (reader == nullptr)
            return -1.0f;

        if (lengthOut != nullptr)
            *lengthOut = (double) reader->lengthInSamples / reader->sampleRate;

        const auto start = (juce::int64) (from * reader->sampleRate);
        const int num = (int) ((to - from) * reader->sampleRate);
        juce::AudioBuffer<float> buffer ((int) reader->numChannels, num);
        reader->read (&buffer, 0, num, start, true, true);
        return buffer.getMagnitude (0, num);
    }

    juce::StringArray compiledAudio (collab::Session& s, const juce::String& channelName)
    {
        if (auto* t = ch (*s.getEdit(), channelName))
            if (auto* c = s.getCompiler())
                return c->describeCompiledAudio (*t);

        return {};
    }

    bool allJoined() const
    {
        return peer1.getMode() == collab::Session::Mode::joined && peer2.getMode() == collab::Session::Mode::joined;
    }

    bool hashesEqual()
    {
        auto h = host.getSync()->computeHash();
        return peer1.getSync() != nullptr && peer2.getSync() != nullptr
                && peer1.getSync()->computeHash() == h && peer2.getSync()->computeHash() == h;
    }

    bool everywhere (std::function<bool (te::Edit&)> pred)
    {
        return pred (H()) && pred (P1()) && pred (P2());
    }

    bool compiledEqualEverywhere()
    {
        // (only once every PC has compiled the latest changes: before that, all of them still
        // holding the previous version looks "equal" too)
        for (auto* s : { &host, &peer1, &peer2 })
            if (s->getCompiler() != nullptr && s->getCompiler()->hasPendingChanges())
                return false;

        for (auto* t : song::getChannels (H()))
        {
            auto a = compiled (host, t->getName());

            if (a != compiled (peer1, t->getName()) || a != compiled (peer2, t->getName()))
                return false;

            auto au = compiledAudio (host, t->getName());

            if (au != compiledAudio (peer1, t->getName()) || au != compiledAudio (peer2, t->getName()))
                return false;
        }

        return true;
    }

    static bool idsUnique (te::Edit& e)
    {
        auto list = te::EditItemID::findAllIDs (e.state);
        std::sort (list.begin(), list.end());
        return std::adjacent_find (list.begin(), list.end()) == list.end();
    }

    void dump (const juce::String& name, te::Edit& e)
    {
        if (dumpDir == juce::File())
            return;

        dumpDir.createDirectory();
        dumpDir.getChildFile (name + "-full.xml").replaceWithText (e.state.toXmlString());
        dumpDir.getChildFile (name + "-shared.xml").replaceWithText (collab::EditSync::filteredCopy (e.state, true).toXmlString());
    }

    //==============================================================================
    // 2.2: speed with a big song, made here on its own (not shared). It times what runs all
    // the time on the window's thread - comparing copies (the host, every 1.5 s), the
    // unsaved-changes check (every 2 s while editing), compiling the song in SONG mode (after
    // every change) - and checks that the comparison is still exactly 2.1's, so 2.1 and 2.2
    // PCs in one session don't keep fetching fresh copies.

    /** The shared part of a song exactly as 2.1 builds it for the comparison. */
    static juce::ValueTree filteredCopyAs21 (const juce::ValueTree& v, const juce::StringArray& automated)
    {
        juce::ValueTree copy (v.getType());
        const bool skipKnobs = v.hasType (te::IDs::PLUGIN) && automated.contains (v[te::IDs::id].toString());
        juce::Array<juce::Identifier> names;

        for (int i = 0; i < v.getNumProperties(); ++i)
            names.add (v.getPropertyName (i));

        std::sort (names.begin(), names.end(), [] (const juce::Identifier& a, const juce::Identifier& b)
                   { return a.toString() < b.toString(); });

        for (auto& name : names)
            if (! (skipKnobs && name != te::IDs::type && name != te::IDs::id) && ! collab::EditSync::isLocalProperty (v, name, true))
                copy.setProperty (name, v.getProperty (name), nullptr);

        for (const auto& child : v)
            if (! collab::EditSync::isLocalNode (child))
                copy.appendChild (filteredCopyAs21 (child, automated), nullptr);

        if (v.hasType (te::IDs::SEQUENCE) || v.hasType ("PATTERN") || v.hasType ("PLAYLIST") || v.hasType ("ASSETS")
             || v.hasType ("PCLIP") || v.hasType ("SENDS"))
        {
            struct ByKey
            {
                static juce::String key (const juce::ValueTree& c)
                {
                    const auto stable = c.hasProperty (te::IDs::id) ? c.getType().toString() + ":" + c[te::IDs::id].toString()
                                      : c.hasProperty (collab::ids::sid) ? c.getType().toString() + "~" + c[collab::ids::sid].toString()
                                      : juce::String();
                    return c.getType().toString() + stable + c.toXmlString();
                }

                static int compareElements (const juce::ValueTree& a, const juce::ValueTree& b)   { return key (a).compare (key (b)); }
            };

            ByKey sorter;
            copy.sort (sorter, nullptr, true);
        }

        return copy;
    }

    static juce::int64 hashAs21 (const juce::ValueTree& root)
    {
        return filteredCopyAs21 (root, collab::EditSync::findAutomatedPlugins (root)).toXmlString().hashCode64();
    }

    /** 2.6: how long the playlist takes to draw a big song (ms a frame, median), zoomed
        out, at the normal zoom while scrolling, while zooming, zoomed into audio, and the
        playhead's strip while playing. Prints the numbers; fails only if a frame takes
        absurdly long (the numbers are for comparing builds on one machine). */
    bool runPlaylistDrawTest()
    {
        auto& store = fourth.getAssetStore();
        const auto longTake = store.importAudioFile (bigFile);
        const auto shortTake = store.importAudioFile (toneFile);

        if (! longTake.ok() || ! shortTake.ok())
            return false;

        const auto error = fourth.newProject ([&] (te::Edit& e)
        {
            song::createDefaultSong (e);

            while (song::getChannels (e).size() < 40)
                song::addChannel (e, (song::InstrumentKind) (song::getChannels (e).size() % 4));

            auto channels = song::getChannels (e);
            juce::Random rng (2602);
            juce::Array<juce::ValueTree> patterns;

            for (int i = 0; i < 80; ++i)
            {
                auto p = song::addPattern (e, "Pattern " + juce::String (i + 1), 4);
                patterns.add (p);

                for (int c = 0; c < 8; ++c)
                {
                    const auto channelID = song::getChannelID (*channels[(i * 7 + c * 3) % channels.size()]);

                    for (int n = 0; n < 24; ++n)
                        song::addNote (e, p, channelID, 36 + rng.nextInt (48), rng.nextInt (64) * 0.25, 0.25 + rng.nextInt (4) * 0.25,
                                       40 + rng.nextInt (80));
                }
            }

            // 150 bars: 36 tracks of pattern clips, one every bar or two.
            for (int lane = 0; lane < 36; ++lane)
            {
                song::setLaneColour (e, lane, juce::Colour::fromHSV ((float) lane / 36.0f, 0.6f, 0.8f, 1.0f));

                for (int bar = lane % 2; bar < 150; bar += 1 + lane % 2)
                    song::addClip (e, patterns[(lane * 13 + bar) % patterns.size()][song::ids::sid].toString(), lane, bar * 4.0);
            }

            // Audio: a minute-long take every 32 bars on four tracks, a short one every 2 bars on four more.
            for (int lane = 36; lane < 40; ++lane)
                for (int bar = 0; bar < 150; bar += 32)
                    song::addImportedAudio (e, longTake, "long take.flac", lane, bar * 4.0);

            for (int lane = 40; lane < 44; ++lane)
                for (int bar = 0; bar < 150; bar += 2)
                    song::addImportedAudio (e, shortTake, "tone.wav", lane, bar * 4.0);

            // Automation with many points (I-8): 6 clips of 64 bars, 400 points each.
            auto& master = *e.getMasterVolumePlugin();
            const auto paramID = EditorState::automationParamID (master, "volume");
            for (int i = 0; i < 6; ++i)
            {
                auto clip = song::addAutomationClip (e, master.itemID.toString(), paramID, 44 + i, (i % 2) * 256.0, 256.0, 0.5f);
                for (int k = 0; k < 400; ++k)
                    song::addAutomationPoint (e, clip, k * 0.64, 0.5f + 0.4f * std::sin ((float) k * 0.3f));
            }
        }, "Playlist drawing test");

        if (error.isNotEmpty())
        {
            std::cout << "    could not make the test song: " << error << std::endl;
            return false;
        }

        EditorState st (fourth);
        Playlist playlist (st);
        playlist.setSize (1718, 1000);
        playlist.refresh();

        const juce::Rectangle<int> all;
        auto frames = [&] (float ppb, std::initializer_list<int> xs, int y = 0, juce::Rectangle<int> area = {})
        {
            std::vector<double> ms;
            for (int x : xs)
                ms.push_back (playlist.timeDrawingForTest (ppb, { x, y }, area, 5));
            std::sort (ms.begin(), ms.end());
            return ms[ms.size() / 2];
        };

        // Warm up: the waveforms load in the background.
        frames (22.0f, { 0, 4000, 8000 });
        for (int i = 0; i < 30; ++i)
        {
            juce::Thread::sleep (100);
            frames (2.0f, { 0 });
        }

        const double out = frames (2.0f, { 0 });
        const double normal = frames (22.0f, { 0, 1500, 3000, 4500, 6000, 7500, 9000, 10500 });
        const double normalLow = frames (22.0f, { 0, 3000, 6000 }, 700);
        std::vector<double> zoom;
        for (float ppb = 4.0f; ppb < 160.0f; ppb *= 1.25f)
            zoom.push_back (playlist.timeDrawingForTest (ppb, { (int) (ppb * 200.0f), 0 }, all, 1));
        std::sort (zoom.begin(), zoom.end());
        const double zooming = zoom[zoom.size() / 2];
        const double audioIn = frames (400.0f, { 400 * 128, 400 * 256 + 3000 }, 1000);
        const double strip = frames (22.0f, { 3000 }, 0, { 600, 0, 6, 900 });
        const double worst = std::max ({ out, normal, normalLow, zooming, audioIn, strip });

        auto f = [] (double v) { return juce::String (v, 1) + " ms"; };
        std::cout << "    whole song: " << f (out) << ", normal zoom scrolling: " << f (normal) << " (lower tracks: " << f (normalLow)
                  << "), zooming: " << f (zooming) << ", zoomed into audio: " << f (audioIn) << ", playhead strip: " << f (strip) << std::endl;

        // 2.6: the view following the playhead (Settings), at the normal zoom.
        const auto saved = Playlist::follow;
        bool followOk = true;
        auto check = [&] (bool ok, const char* what) { if (! ok) { std::cout << "    follow: " << what << std::endl; followOk = false; } };
        playlist.timeDrawingForTest (22.0f, { 0, 0 }, { 0, 0, 4, 4 }, 1);

        Playlist::follow = Playlist::Follow::smooth;
        check (playlist.followForTest (2.0) == 0, "smooth: the song's start should stay at the left");
        const int a = playlist.followForTest (200.0), b = playlist.followForTest (210.0);
        check (std::abs ((b - a) - 220) <= 1, "smooth: the view should move with the playhead");
        check (4400 - a > 0 && 4400 - a < 1600, "smooth: the playhead should stay on screen");

        Playlist::follow = Playlist::Follow::pages;
        playlist.timeDrawingForTest (22.0f, { 0, 0 }, { 0, 0, 4, 4 }, 1);
        check (playlist.followForTest (10.0) == 0, "pages: no move while the playhead is on screen");
        check (playlist.followForTest (100.0) == 2200 - 24, "pages: a new page when it leaves the screen");

        Playlist::follow = Playlist::Follow::off;
        check (playlist.followForTest (300.0) == 2200 - 24, "off: the view should stay");
        Playlist::follow = saved;

        return worst < 2000.0 && followOk;
    }

    /** 2.6: the playhead's clock, fed like the engine feeds it (50 steps a second) and read
        on every frame of a 60 Hz screen: it should move evenly, close to the real time. */
    static bool runPlayheadClockTest()
    {
        Playlist::PlayheadClock clock;
        double previous = -1.0, worstStep = 0.0, worstError = 0.0;
        bool backwards = false;

        for (int frame = 0; frame < 300; ++frame)
        {
            const double now = 100.0 + frame / 60.0 + (frame % 3) * 0.0007;   // (a little jitter)
            const double truth = now - 100.0;
            const double reported = std::floor (truth * 50.0) / 50.0;   // the engine's position: 20 ms steps
            const double shown = clock.step (reported, now);

            if (previous >= 0.0 && shown < previous)
                backwards = true;

            if (frame > 60)
            {
                worstStep = std::max (worstStep, std::abs ((shown - previous) - 1.0 / 60.0 - ((frame % 3) - ((frame - 1) % 3)) * 0.0007));
                worstError = std::max (worstError, std::abs (shown - truth));
            }

            previous = shown;
        }

        const double afterJump = clock.step (42.0, 105.1);
        const double afterLoop = clock.step (1.0, 105.12);

        std::cout << "    steps off even by at most " << juce::String (worstStep * 1000.0, 2) << " ms (the engine's: 20 ms steps), "
                  << "at most " << juce::String (worstError * 1000.0, 1) << " ms from the real time" << std::endl;

        return ! backwards && worstStep < 0.002 && worstError < 0.03 && afterJump == 42.0 && afterLoop == 1.0;
    }

    bool runBigSongSpeedTest()
    {
        auto edit = te::createEmptyEdit (engine, juce::File());
        song::createDefaultSong (*edit);

        // 40 channels, 60 patterns of 4 bars with 480 notes each (12 channels x 40), 600 clips.
        while (song::getChannels (*edit).size() < 40)
            song::addChannel (*edit, (song::InstrumentKind) (song::getChannels (*edit).size() % 4));

        auto channels = song::getChannels (*edit);
        juce::Random rng (2202);
        juce::Array<juce::ValueTree> patterns;
        int numNotes = 0;

        for (int i = 0; i < 60; ++i)
        {
            auto p = song::addPattern (*edit, "Big " + juce::String (i + 1), 4);
            patterns.add (p);

            for (int c = 0; c < 12; ++c)
            {
                const auto channelID = song::getChannelID (*channels[(i * 7 + c * 3) % channels.size()]);

                for (int n = 0; n < 40; ++n, ++numNotes)
                    song::addNote (*edit, p, channelID, 36 + rng.nextInt (48), rng.nextInt (64) * 0.25, 0.25 + rng.nextInt (4) * 0.25,
                                   40 + rng.nextInt (80));
            }
        }

        for (int i = 0; i < 600; ++i)
            song::addClip (*edit, patterns[i % patterns.size()][song::ids::sid].toString(), i % 30, (double) (i / 30) * 16.0);

        edit->getUndoManager().clearUndoHistory();

        auto sync = std::make_unique<collab::EditSync> (*edit);
        auto compiler = std::make_unique<PatternCompiler> (*edit, host.getAssetStore());
        auto now = [] { return juce::Time::getMillisecondCounterHiRes(); };

        auto t = now();
        const auto hash = sync->computeHash();
        const double hashMs = now() - t;

        // (where the time goes: the shared copy, its XML)
        t = now();
        const auto sharedCopy = collab::EditSync::filteredCopy (edit->state, true);
        const double copyMs = now() - t;
        t = now();
        const auto sharedXml = sharedCopy.toXmlString();
        const double xmlMs = now() - t;
        t = now();
        juce::ignoreUnused (sharedXml.hashCode64());
        const double hashCodeMs = now() - t;

        t = now();
        const auto oldHash = hashAs21 (edit->state);
        const double oldHashMs = now() - t;

        t = now();
        const auto again = sync->computeHash();
        const double unchangedMs = now() - t;

        t = now();
        const auto content = sync->computeContentHash();
        const double contentMs = now() - t;

        t = now();
        compiler->setSongMode (true);   // (compiles the whole song)
        const double compileMs = now() - t;
        const int compiledNotes = compiler->describeCompiledNotes (*channels[0]).size();

        // A change is seen (also by the cached hashes), and undoing it gives the same fingerprint back.
        auto note = patterns[3].getChild (17);
        const int velocity = note[song::ids::v];
        note.setProperty (song::ids::v, velocity == 100 ? 101 : 100, nullptr);
        const bool changeSeen = sync->computeHash() != hash && sync->computeContentHash() != content;

        t = now();
        compiler->compileNow();
        const double recompileMs = now() - t;

        note.setProperty (song::ids::v, velocity, nullptr);
        const bool backToSame = sync->computeHash() == hash && sync->computeContentHash() == content;

        // The order of notes in a pattern still doesn't count (2.1 and now).
        patterns[5].moveChild (0, patterns[5].getNumChildren() - 1, nullptr);
        const bool orderIgnored = sync->computeHash() == hash && hashAs21 (edit->state) == oldHash;

        std::cout << "    big song: " << channels.size() << " channels, " << numNotes << " notes, 600 clips" << std::endl
                  << "    comparing copies: " << juce::String (hashMs, 1) << " ms (2.1's way: " << juce::String (oldHashMs, 1)
                  << " ms, same result: " << (hash == oldHash ? "yes" : "NO") << "), unchanged since: "
                  << juce::String (unchangedMs, 3) << " ms (copy " << juce::String (copyMs, 1) << " ms, XML "
                  << juce::String (xmlMs, 1) << " ms, " << juce::String (sharedXml.length() / 1024) << " KB, hash "
                  << juce::String (hashCodeMs, 1) << " ms)" << std::endl
                  << "    unsaved-changes check: " << juce::String (contentMs, 1) << " ms; SONG compile: "
                  << juce::String (compileMs, 1) << " ms, after a change: " << juce::String (recompileMs, 1) << " ms ("
                  << compiledNotes << " notes on the first channel)" << std::endl;

        compiler.reset();
        sync.reset();
        edit.reset();

        // And the session's own song (audio, automation, sends, markers...) compares as in 2.1 too.
        const bool sessionSongAs21 = host.getSync() == nullptr || host.getSync()->computeHash() == hashAs21 (H().state);
        std::cout << "    the session's song compares as in 2.1: " << (sessionSongAs21 ? "yes" : "NO") << std::endl;

        return hash == oldHash && again == hash && unchangedMs < 1.0 && changeSeen && backToSame && orderIgnored
            && sessionSongAs21 && compiledNotes > 0
            // (generous limits for slower PCs and CI machines; 2.1 took ~2-2.7 s / ~0.7 s / ~4.5 s here)
            && hashMs < 1500.0 && recompileMs < 500.0 && compileMs < 10000.0;
    }

    static te::AudioTrack* insert (te::Edit& e, const juce::String& name)
    {
        for (auto* t : song::getInserts (e))
            if (t->getName() == name)
                return t;

        return nullptr;
    }

    /** Where the engine on this PC actually sends a track: the insert's name or "Master". */
    static juce::String engineDest (te::Edit& e, te::AudioTrack* t)
    {
        if (t == nullptr)
            return "?";

        auto* d = t->getOutput().getDestinationTrack();
        return d != nullptr ? d->getName() : juce::String ("Master");
    }

    bool engineRoutingMatchesEverywhere()
    {
        for (auto* t : te::getAudioTracks (H()))
        {
            auto find = [t] (te::Edit& e) -> te::AudioTrack*
            {
                for (auto* o : te::getAudioTracks (e))
                    if (o->itemID == t->itemID)
                        return o;
                return nullptr;
            };

            auto a = engineDest (H(), t);

            if (a != engineDest (P1(), find (P1())) || a != engineDest (P2(), find (P2())))
                return false;
        }

        return true;
    }

    /** Renders only the named tracks (by name) over the loop range; returns the peak. */
    float renderPeakOf (te::Edit& e, juce::StringArray trackNames)
    {
        auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("synctest-render", ".wav");
        juce::BigInteger tracks;
        auto all = te::getAllTracks (e);

        for (int i = 0; i < all.size(); ++i)
            if (trackNames.contains (all[i]->getName()))
                tracks.setBit (i);

        if (! te::Renderer::renderToFile ("test", file, e, e.getTransport().getLoopRange(), tracks, true, true, {}, false))
            return -1.0f;

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        float peak = 0.0f;

        if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (file) })
        {
            juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
            reader->read (&buffer, 0, (int) reader->lengthInSamples, 0, true, true);
            peak = buffer.getMagnitude (0, buffer.getNumSamples());
        }

        file.deleteFile();
        return peak;
    }

    /** Renders some tracks (as the song plays them) between two times; returns the left channel
        (or the right one). */
    static juce::AudioBuffer<float> renderTracks (te::Edit& e, const juce::StringArray& trackNames, double from, double to,
                                                  bool rightSide = false)
    {
        auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("synctest-render", ".wav");
        juce::BigInteger tracks;
        auto all = te::getAllTracks (e);

        for (int i = 0; i < all.size(); ++i)
            if (trackNames.contains (all[i]->getName()))
                tracks.setBit (i);

        juce::AudioBuffer<float> result;
        const te::TimeRange range (te::TimePosition::fromSeconds (from), te::TimePosition::fromSeconds (to));

        // Like Renderer::renderToFile with a set of tracks, but without the master's effects
        // (earlier steps put a delay and a reverb there, which would blur these measurements).
        {
            const te::Edit::ScopedRenderStatus srs (e, true);
            te::Track::Array chosen;

            for (auto bit = tracks.findNextSetBit (0); bit != -1; bit = tracks.findNextSetBit (bit + 1))
                chosen.add (all[bit]);

            const te::FreezePointPlugin::ScopedTrackSoloIsolator isolator (e, chosen);
            te::TransportControl::stopAllTransports (e.engine, false, true);
            te::Renderer::Parameters r (e);
            r.destFile = file;
            r.audioFormat = e.engine.getAudioFileFormatManager().getDefaultFormat();
            r.bitDepth = 24;
            r.sampleRateForAudio = 44100.0;
            r.blockSizeForAudio = 512;
            r.time = range;
            r.usePlugins = true;
            r.useMasterPlugins = false;
            r.tracksToDo = tracks;

            if (auto task = te::render_utils::createRenderTask (r, "test", nullptr, nullptr))
                while (task->runJob() == juce::ThreadPoolJob::jobNeedsRunningAgain) {}
        }

        if (file.existsAsFile())
        {
            juce::AudioFormatManager fm;
            fm.registerBasicFormats();

            if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (file) })
            {
                juce::AudioBuffer<float> both (2, (int) reader->lengthInSamples);
                reader->read (&both, 0, (int) reader->lengthInSamples, 0, true, true);
                result.setSize (1, both.getNumSamples());
                result.copyFrom (0, 0, both, rightSide && reader->numChannels > 1 ? 1 : 0, 0, both.getNumSamples());
            }
        }

        file.deleteFile();
        return result;
    }

    /** True once the engine can read every audio clip of these tracks (a compressed file
        first gets a cached WAV copy, made on the message thread: rendering before it
        exists, on the message thread, would wait for it forever). */
    static bool audioReady (te::Edit& e, const juce::StringArray& trackNames)
    {
        for (auto* t : te::getAudioTracks (e))
            if (trackNames.contains (t->getName()))
                for (auto* c : t->getClips())
                    if (auto* wc = dynamic_cast<te::WaveAudioClip*> (c))
                        if (wc->getPlaybackFile().getSampleRate() <= 0.0)
                            return false;

        return true;
    }

    /** Peak level of part of a rendered buffer (seconds, at 44.1 kHz). */
    static float peakIn (const juce::AudioBuffer<float>& b, double from, double to)
    {
        const int start = juce::jlimit (0, b.getNumSamples(), (int) (from * 44100.0));
        const int end = juce::jlimit (start, b.getNumSamples(), (int) (to * 44100.0));
        return end > start ? b.getMagnitude (0, start, end - start) : 0.0f;
    }

    /** Pitch of a tone in part of a rendered buffer (Hz, by counting upward zero crossings). */
    static double frequencyIn (const juce::AudioBuffer<float>& b, double from, double to)
    {
        const int start = juce::jlimit (1, b.getNumSamples(), (int) (from * 44100.0));
        const int end = juce::jlimit (start, b.getNumSamples(), (int) (to * 44100.0));
        int first = -1, last = -1, count = 0;
        const float* d = b.getReadPointer (0);

        for (int i = start; i < end; ++i)
            if (d[i - 1] < 0.0f && d[i] >= 0.0f)
            {
                if (first < 0) first = i;
                last = i;
                ++count;
            }

        return count > 1 ? (count - 1) * 44100.0 / (double) (last - first) : 0.0;
    }

    /** Where the sound in a rendered buffer starts after a time (seconds; the first sample above a level). */
    static double soundStartIn (const juce::AudioBuffer<float>& b, double after, float level)
    {
        for (int i = juce::jmax (0, (int) (after * 44100.0)); i < b.getNumSamples(); ++i)
            if (std::abs (b.getSample (0, i)) > level)
                return i / 44100.0;

        return -1.0;
    }

    /** Where the sound in a rendered buffer stops (seconds; the last sample above -40 dB). */
    static double soundEndIn (const juce::AudioBuffer<float>& b)
    {
        for (int i = b.getNumSamples(); --i >= 0;)
            if (std::abs (b.getSample (0, i)) > 0.01f)
                return i / 44100.0;

        return 0.0;
    }

    float renderPeak (te::Edit& e)
    {
        // Renders the playing pattern offline and returns the loudest sample.
        auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("synctest-render", ".wav");
        juce::BigInteger tracks;
        tracks.setRange (0, te::getAllTracks (e).size(), true);
        auto range = e.getTransport().getLoopRange();

        if (! te::Renderer::renderToFile ("test", file, e, range, tracks, true, true, {}, false))
            return -1.0f;

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        float peak = 0.0f;

        if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (file) })
        {
            juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
            reader->read (&buffer, 0, (int) reader->lengthInSamples, 0, true, true);
            peak = buffer.getMagnitude (0, buffer.getNumSamples());
        }

        file.deleteFile();
        return peak;
    }

    //==============================================================================
    Step safeModeRoundTrip (const juce::String& format, const juce::File& module)
    {
        struct RoundTrip
        {
            juce::File original, copy;
            juce::String originalFingerprint, takeHash;
            juce::ValueTree expectedPlugins, expectedPreset;
            bool passed = false;
        };

        const auto trial = std::make_shared<RoundTrip>();
        auto pluginOrder = [] (const juce::ValueTree& root)
        {
            // Tracktion reorders top-level non-track objects on open. Compare
            // plugin order within each track, rack, or other owning list.
            std::map<juce::String, juce::ValueTree> byOwner;
            auto collect = [&byOwner] (auto&& visit, const juce::ValueTree& node, const juce::String& owner) -> void
            {
                if (node.hasType (te::IDs::PLUGIN))
                {
                    auto& plugins = byOwner[owner];
                    if (! plugins.isValid())
                    {
                        plugins = juce::ValueTree ("TESTPLUGINLIST");
                        plugins.setProperty ("owner", owner, nullptr);
                    }
                    plugins.appendChild (node.createCopy(), nullptr);
                }

                const auto here = owner + "/" + node.getType().toString() + ":" + node[te::IDs::id].toString();
                for (const auto& child : node)
                    visit (visit, child, here);
            };
            collect (collect, root, {});

            juce::ValueTree order ("TESTPLUGINORDER");
            for (const auto& [owner, plugins] : byOwner)
                order.appendChild (plugins, nullptr);
            return order;
        };

        return { "Safe mode: " + format + " stays unloaded and survives save and reopen",
            [this, format, module, trial, pluginOrder]
            {
                auto& pm = engine.getPluginManager();
                juce::OwnedArray<juce::PluginDescription> found;
                for (auto* candidate : pm.pluginFormatManager.getFormats())
                    if (candidate->getName() == (format == "VST2" ? "VST" : format))
                        candidate->findAllTypesForFile (found, module.getFullPathName());

                if (found.isEmpty() || fourth.newProject().isNotEmpty())
                {
                    std::cout << "    could not prepare the test project or scan " << module.getFullPathName() << std::endl;
                    return;
                }

                pm.knownPluginList.addType (*found[0]);
                auto& edit = *fourth.getEdit();
                auto* insert = song::addInsert (edit, "Safe mode bus");
                if (insert == nullptr)
                    return;

                song::getVolumePlugin (*insert)->setVolumeDb (-12.0f);
                const auto plugin = song::addInsertEffect (*insert, *found[0]);
                auto* external = dynamic_cast<te::ExternalPlugin*> (plugin.get());
                if (external == nullptr || external->getAudioPluginInstance() == nullptr)
                    return;

                juce::String gainID;
                for (auto* param : external->getAutomatableParameters())
                    if (param->getParameterName().equalsIgnoreCase ("Gain"))
                    {
                        gainID = param->paramID;
                        param->setParameter (0.43f, juce::sendNotificationSync);
                        param->getCurve().addPoint (te::TimePosition::fromSeconds (0.25), 0.43f, 0.0f, nullptr);
                        param->getCurve().addPoint (te::TimePosition::fromSeconds (1.25), 0.71f, 0.0f, nullptr);
                    }

                auto& store = fourth.getAssetStore();
                const auto take = store.importRecording (voiceFile, {});
                trial->takeHash = take.hash;
                song::addRecordedTake (edit, take, insert->itemID.toString(), 0.0, 0.0, 1.0);

                // Construct the observer after the fixture's synchronous plugin load. In
                // the application its timer attaches listeners as new instances appear.
                collab::EditSync observer (edit);
                auto snapshot = observer.createSnapshot();
                auto savedInsert = snapshot.getChildWithProperty (te::IDs::id, insert->state[te::IDs::id]);
                auto savedPlugin = savedInsert.getChildWithProperty (te::IDs::id, external->state[te::IDs::id]);
                if (! savedPlugin.isValid() || gainID.isEmpty())
                    return;

                auto* sync = &observer;
                const auto captured = sync->describePluginStates (snapshot);
                const auto sequence = sync->getPluginChangeSequence();
                auto gain = external->getAutomatableParameterByID (gainID);
                if (captured.size() != 1 || captured.front().freshness != project::PluginFreshness::captured
                    || captured.front().capturedAt.toMilliseconds() <= 0 || gain == nullptr)
                {
                    std::cout << "    did not record the fixture's plugin capture" << std::endl;
                    return;
                }

                gain->setParameter (0.61f, juce::sendNotificationSync);
                const auto cached = sync->copyPersistableState();
                const auto cachedPlugin = cached.getChildWithProperty (te::IDs::id, insert->state[te::IDs::id])
                                                .getChildWithProperty (te::IDs::id, external->state[te::IDs::id]);
                const auto reported = sync->describePluginStates (cached);
                if (! sync->hasPluginChangesSince (sequence) || reported.size() != 1
                    || reported.front().freshness != project::PluginFreshness::changeReported
                    || reported.front().capturedAt != captured.front().capturedAt
                    || cachedPlugin[te::IDs::state] != savedPlugin[te::IDs::state])
                {
                    std::cout << "    cached checkpoint did not keep both the old chunk and the new change report" << std::endl;
                    return;
                }

                const auto capturedAgain = sync->describePluginStates (sync->createSnapshot());
                if (capturedAgain.size() != 1 || capturedAgain.front().freshness != project::PluginFreshness::captured
                    || ! sync->hasPluginChangesSince (sequence))
                {
                    std::cout << "    capturing for export must not acknowledge a change as backed up" << std::endl;
                    return;
                }

                // Replaced states that pile up past the limit are handed to the file worker, never dropped.
                {
                    std::vector<project::PluginStateCandidate> handed;
                    int handovers = 0;
                    sync->takePreviousPluginStates();
                    sync->setPreviousStatesOverflow ([&] (std::vector<project::PluginStateCandidate> states)
                    {
                        ++handovers;
                        for (auto& state : states)
                            handed.push_back (std::move (state));
                    });

                    const auto original = external->state[te::IDs::state].toString();
                    const juce::String block = juce::String::repeatedString ("A", 9 * 1024 * 1024);
                    constexpr int replacements = 6;
                    for (int i = 0; i < replacements; ++i)
                        external->state.setProperty (te::IDs::state, block + juce::String (i), nullptr);
                    external->state.setProperty (te::IDs::state, original, nullptr);

                    // The last replacement sat in the pending list. Everything is accounted for.
                    const auto rest = sync->takePreviousPluginStates();
                    sync->setPreviousStatesOverflow ({});
                    const auto replaced = replacements + 1;   // the original chunk and every block but the restored one
                    const bool accounted = handed.size() + rest.size() == static_cast<size_t> (replaced)
                                        && ! handed.empty() && handed.front().chunk == original;
                    if (handovers == 0 || ! accounted)
                    {
                        std::cout << "    replaced plugin states were dropped or never handed over (" << handed.size() << " handed in "
                                  << handovers << " calls, " << rest.size() << " pending)" << std::endl;
                        return;
                    }

                    std::cout << "    " << handed.size() << " replaced states handed over in " << handovers << " calls, "
                              << rest.size() << " still pending, none dropped" << std::endl;
                }

                // A plugin that enters the song already carrying a state (undo of a delete, paste,
                // duplicate) is known from that moment, so replacing its state keeps the one it came with.
                {
                    std::vector<project::PluginStateCandidate> handedLate;
                    sync->takePreviousPluginStates();
                    sync->setPreviousStatesOverflow ([&] (std::vector<project::PluginStateCandidate> states)
                    {
                        for (auto& state : states)
                            handedLate.push_back (std::move (state));
                    });

                    const juce::String arrived = "arrived-with-a-state";
                    juce::ValueTree late (te::IDs::PLUGIN);
                    late.setProperty (te::IDs::type, "vst", nullptr);
                    late.setProperty (te::IDs::id, "late-plugin", nullptr);
                    late.setProperty (te::IDs::uniqueId, "4c415445", nullptr);
                    late.setProperty (te::IDs::state, arrived, nullptr);
                    edit.state.appendChild (late, nullptr);
                    const juce::String block = juce::String::repeatedString ("B", 9 * 1024 * 1024);
                    for (int i = 0; i < 4; ++i)
                        late.setProperty (te::IDs::state, block + juce::String (i), nullptr);
                    edit.state.removeChild (late, nullptr);
                    sync->setPreviousStatesOverflow ({});
                    sync->takePreviousPluginStates();

                    if (handedLate.empty() || handedLate.front().chunk != arrived)
                    {
                        std::cout << "    a plugin that arrived with a state lost it when the state was replaced" << std::endl;
                        return;
                    }
                }

                const auto probe = juce::SystemStats::getEnvironmentVariable ("COTO_TEST_STATE_PROBE", {});
                if (probe.isNotEmpty())
                {
                    const juce::File probeFolder (probe);
                    const auto captures = probeFolder.getChildFile ("captures");
                    const auto marker = probeFolder.getChildFile ("return-empty");
                    const auto beforeCopy = captures.getSize();
                    sync->copyPersistableState();
                    if (beforeCopy <= 0 || captures.getSize() != beforeCopy || ! marker.create())
                    {
                        std::cout << "    could not verify the zero-capture checkpoint" << std::endl;
                        return;
                    }

                    const auto stateBefore = external->state[te::IDs::state].toString();
                    const auto emptyCapture = sync->createSnapshot();
                    const auto calls = (captures.getSize() - beforeCopy) / 8;
                    if (! marker.deleteFile() || calls <= 0)
                    {
                        std::cout << "    full pass did not reach the instrumented plugin" << std::endl;
                        return;
                    }

                    const auto emptyPlugin = emptyCapture.getChildWithProperty (te::IDs::id, insert->state[te::IDs::id])
                                                         .getChildWithProperty (te::IDs::id, external->state[te::IDs::id]);
                    juce::MemoryBlock hostState;
                    hostState.fromBase64Encoding (emptyPlugin[te::IDs::state].toString());
                    const auto trace = probeFolder.getChildFile ("host-state-after-empty-return.bin");
                    if (! trace.replaceWithData (hostState.getData(), hostState.getSize()))
                        return;

                    // A4 end to end with the real plugin: EditSync tracked the state it replaced, the
                    // backup keeps it, and recovery restores it into a copy.
                    {
                        const auto retention = testRoot.getChildFile ("retention-real-" + juce::Uuid().toString());
                        const auto file = retention.getChildFile ("Real.cotosong");
                        project::RetainedPluginStates history;
                        const auto previous = sync->takePreviousPluginStates();
                        const auto infos = sync->describePluginStates (emptyCapture);
                        const auto saved = project::save (file, emptyCapture, store, {}, false, "test", {}, false,
                                                          { project::PluginCapture::fullPass, sync->getLastFullCapturePass(), infos },
                                                          &history, previous);
                        const auto described = project::readPluginCaptureInfo (file);
                        juce::File copy;
                        const auto copied = project::copyForRecovery (file, retention.getChildFile ("Recovered"), copy, true);
                        juce::String restoredState;
                        if (copied.isEmpty())
                        {
                            std::function<void (const juce::ValueTree&)> find = [&] (const juce::ValueTree& node)
                            {
                                if (node.hasType (te::IDs::PLUGIN) && node[te::IDs::id] == external->state[te::IDs::id])
                                    restoredState = node[te::IDs::state].toString();
                                for (const auto& child : node)
                                    find (child);
                            };
                            find (project::load (copy, store).song);
                        }

                        const bool kept = saved.ok() && described.plugins.size() == 1 && described.plugins.front().hasRetainedState
                                       && described.plugins.front().outcome != project::PluginCaptureOutcome::valid;
                        const bool restored = copied.isEmpty() && stateBefore.isNotEmpty() && restoredState == stateBefore;
                        retention.deleteRecursively();
                        if (! kept || ! restored)
                        {
                            std::cout << "    retention through EditSync did not keep and restore the state before the empty capture (kept "
                                      << (kept ? 1 : 0) << ", restored " << (restored ? 1 : 0) << ")" << std::endl;
                            return;
                        }

                        std::cout << "    retention: the state before an empty capture was kept and restored" << std::endl;
                    }

                    std::cout << "    cached checkpoint made 0 captures; full pass made " << calls << " and stored "
                              << hostState.getSize() << " bytes after the plugin returned empty" << std::endl;
                }

                // Simulate an existing project whose portable path differs from the local catalog.
                savedPlugin.setProperty (te::IDs::filename, "/other-system/" + module.getFileName(), nullptr);
                juce::MemoryOutputStream explicitParameters;
                explicitParameters.writeString (gainID);
                explicitParameters.writeFloat (0.43f);
                savedPlugin.setProperty (te::IDs::parameters, explicitParameters.getMemoryBlock(), nullptr);
                auto order = pluginOrder (snapshot);
                bool hasChunkAndAutomation = false;
                for (const auto& list : order)
                    for (const auto& node : list)
                        if (node[te::IDs::type].toString() == te::ExternalPlugin::xmlTypeName)
                            hasChunkAndAutomation = node[te::IDs::state].toString().isNotEmpty()
                                                 && node.getChildWithName (te::IDs::AUTOMATIONCURVE).isValid();

                if (! hasChunkAndAutomation || take.hash.isEmpty())
                {
                    std::cout << "    missing plugin chunk, automation or test take" << std::endl;
                    return;
                }

                const auto folder = testRoot.getChildFile ("safe-mode-" + format);
                trial->original = folder.getChildFile ("Original/Original.cotosong");
                trial->copy = folder.getChildFile ("Copy/Copy.cotosong");
                const std::vector<project::AudioFile> takes { { take.hash, song::getAssetName (edit, take.hash), true } };
                const auto result = project::save (trial->original, snapshot, store, takes, true, "test");
                auto fixture = project::load (trial->original, store);
                if (! result.ok() || ! fixture.ok())
                    return;

                trial->originalFingerprint = AssetStore::fingerprint (trial->original);
                trial->expectedPlugins = pluginOrder (fixture.song);
                for (const auto& list : trial->expectedPlugins)
                    for (const auto& node : list)
                        if (node[te::IDs::type].toString() == te::ExternalPlugin::xmlTypeName)
                            trial->expectedPreset = node.createCopy();

                if (! trial->expectedPreset.isValid())
                    return;

                trial->expectedPreset.removeProperty (te::IDs::id, nullptr);
                const auto noExternalInstances = [this]
                {
                    if (! fourth.isProjectInSafeMode())
                        return false;

                    int seen = 0;
                    for (auto p : te::getAllPlugins (*fourth.getEdit(), true))
                        if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p))
                        {
                            ++seen;
                            if (ext->getAudioPluginInstance() != nullptr)
                                return false;
                        }
                    return seen == 1;
                };

                fourth.openProject (trial->original, [this, trial, pluginOrder, noExternalInstances] (juce::String error)
                {
                    if (error.isNotEmpty() || ! noExternalInstances())
                    {
                        std::cout << "    safe opening failed: " << error << std::endl;
                        return;
                    }

                    const auto* sync = fourth.getSync();
                    const auto states = sync->describePluginStates (sync->copyPersistableState());
                    if (states.size() != 1 || states.front().freshness != project::PluginFreshness::notLoaded)
                    {
                        std::cout << "    a safe-mode instance was not marked as unloaded" << std::endl;
                        return;
                    }

                    const auto rejected = std::make_shared<bool> (false);
                    fourth.saveProject (trial->original, true, [rejected] (project::SaveResult r) { *rejected = ! r.ok(); });
                    if (! *rejected)
                        return;

                    const auto inserts = song::getInserts (*fourth.getEdit());
                    if (inserts.size() != 1 || ! chains::save (*inserts[0], "Safe mode chain"))
                    {
                        std::cout << "    could not save the test chain preset" << std::endl;
                        return;
                    }

                    const auto presetFile = appdata::settingsFolder().getChildFile ("Chains/Safe mode chain.cotochain");
                    const auto preset = juce::ValueTree::fromXml (presetFile.loadFileAsString());
                    const auto effect = preset.getChildWithProperty (te::IDs::type, te::ExternalPlugin::xmlTypeName);
                    if (! effect.isEquivalentTo (trial->expectedPreset))
                    {
                        std::cout << "    the chain preset lost the portable plug-in state" << std::endl;
                        return;
                    }

                    fourth.saveProject (trial->copy, true, [this, trial, pluginOrder, noExternalInstances] (project::SaveResult saved)
                    {
                        auto& store = fourth.getAssetStore();
                        const auto copy = project::load (trial->copy, store);
                        if (! saved.ok() || ! copy.ok() || AssetStore::fingerprint (trial->original) != trial->originalFingerprint
                            || ! pluginOrder (copy.song).isEquivalentTo (trial->expectedPlugins)
                            || project::readAudioList (trial->copy) != project::readAudioList (trial->original))
                        {
                            std::cout << "    the safe-mode copy changed plugin state, order, automation or take references: "
                                      << saved.error << std::endl;
                            return;
                        }

                        fourth.setAssetFolder (trial->copy.getParentDirectory().getSiblingFile ("restored-assets"));
                        fourth.openProject (trial->copy, [this, trial, noExternalInstances] (juce::String error)
                        {
                            if (error.isNotEmpty() || ! noExternalInstances() || ! hasVerified (fourth, trial->takeHash))
                                return;

                            fourth.openProject (trial->copy, [this, trial] (juce::String normalError)
                            {
                                if (normalError.isNotEmpty() || fourth.isProjectInSafeMode())
                                    return;

                                for (auto p : te::getAllPlugins (*fourth.getEdit(), true))
                                    if (auto* ext = dynamic_cast<te::ExternalPlugin*> (p))
                                        if (ext->getAudioPluginInstance() != nullptr)
                                            for (auto* param : ext->getAutomatableParameters())
                                                if (param->getParameterName().equalsIgnoreCase ("Gain")
                                                    && param->getCurve().getNumPoints() == 2)
                                                    trial->passed = true;
                            });
                        }, {}, collab::Session::ProjectOpenMode::safe);
                    });
                }, {}, collab::Session::ProjectOpenMode::safe);
            },
            [trial] { return trial->passed; }, 12000, 0, ! module.exists() };
    }

    void buildSteps()
    {
        steps.push_back ({ "Host creates the default song (Kick, Clap, Hat, Snare, Synth + a beat) and hosts",
            [this]
            {
                host.createLocalEdit();
                newSongHash = host.getSync()->computeContentHash();   // what the window remembers as "saved"
                host.startHosting (port);
            },
            [this]
            {
                return host.getMode() == collab::Session::Mode::hosting
                    && song::getChannels (H()).size() == 5 && song::getPatterns (H()).size() == 1
                    && compiled (host, "Kick").size() == 4 && compiled (host, "Hat").size() == 4;
            } });

        steps.push_back ({ "2.7 invitations: manual Join, Unicode, invalid addresses and incompatible protocol",
            {}, []
            {
                using collab::Invitation;
                Invitation invite { "100.85.1.2", juce::String::fromUTF8 ("Música + uno"), 47800, collab::Session::protocolVersion };
                auto parsed = Invitation::parse (invite.encode(), "1");
                return parsed.name == invite.name && parsed.address == invite.address && parsed.port == 47800
                    && parsed.protocol == collab::Session::protocolVersion
                    && Invitation::parse ("127.0.0.1", "47800").port == 47800
                    && Invitation::parse ("cotostudio://100.64.1.1:42/13/test", "1").protocol == 13
                    && ! Invitation::parse ("cotostudio://100.64.0.256:42/14/test", "1").port
                    && ! Invitation::parse ("cotostudio://bad", "1").port
                    && ! Invitation::parse ("invalid text", "1").port
                    && ! Invitation::parse ("localhost", "65536").port;
            } });

        steps.push_back ({ "2.7 wheel: a wide one-bar Piano Roll keeps the beat under the pointer",
            {}, [this]
            {
                EditorState st (host);
                PianoRoll piano (st);
                return piano.checkWheelAnchorForTest();
            } });

        steps.push_back ({ "2.7 sections: coincident markers, edge clips, late collision, new IDs, references and one Undo",
            {}, [this]
            {
                auto songEdit = te::createEmptyEdit (engine, juce::File());
                auto& e = *songEdit;
                song::createDefaultSong (e);
                auto pat = song::addPattern (e, "Section", 1)[song::ids::sid].toString();
                auto a = song::addMarker (e, 64, "A", "test")[song::ids::sid].toString();
                song::addMarker (e, 64, "B", "test");
                auto c = song::addMarker (e, 72, "C", "test")[song::ids::sid].toString();
                auto r = sections::rangeFor (e, a);
                auto cl = song::addClip (e, pat, 2, 65);
                song::addClip (e, pat, 3, 70);
                auto preview = sections::inspect (e, r, 80);
                if (r.end != 72 || sections::rangeFor (e, c, 92).end != 92 || preview.clips.size() != 1
                    || preview.excluded != 1 || ! preview.allowed()) return false;
                auto late = song::addClip (e, pat, 2, 80);
                if (sections::duplicate (e, r, 80)) return false;
                song::removeClip (e, late);
                auto n = song::getClips (e).size();
                if (! sections::duplicate (e, r, 80)) return false;
                auto copy = song::getClips (e).getLast();
                return copy[song::ids::sid] != cl[song::ids::sid] && copy[song::ids::pattern].toString() == pat
                       && (double) copy[song::ids::start] == 81 && e.getUndoManager().undo()
                       && song::getClips (e).size() == n;
            } });

        steps.push_back ({ "An untouched new song still counts as unchanged once the engine has settled (no '*' in the title)",
            {},
            [this] { return host.getSync()->computeContentHash() == newSongHash; },
            4000, 1500 });

        steps.push_back ({ "Vocal Studio: gain envelope and word FX with tails", {}, [] { return vocal::testClipEdits(); } });
        #include "VocalStudioTests.inl"

        struct FreezeTrial
        {
            std::unique_ptr<collab::Session> session;
            std::unique_ptr<Bouncer> renderer;
            Bouncer::Result result;
            juce::String revision;
            float peak = 0;
            bool finished = false, pass = false;
        };
        auto trial = std::make_shared<FreezeTrial>();
        steps.push_back ({ "2.7 freeze: exclusive insert, offline render, local playback, stale notes, unfreeze",
            [this, trial]
            {
                trial->session = std::make_unique<collab::Session> (engine);
                auto& local = *trial->session;
                local.createLocalEdit();
                auto& e = *local.getEdit();
                auto* kick = ch (e, "Kick");
                auto* clap = ch (e, "Clap");
                auto* bus = song::addInsert (e, "Test bus");
                song::setRoute (e, *kick, bus->itemID.toString());
                song::setRoute (e, *clap, bus->itemID.toString());
                if (freeze::blocked (e, *kick, true).isEmpty())
                    return;
                song::setRoute (e, *clap, {});
                local.setSongMode (true);
                MixerRouter router (e);
                router.applyNow();
                trial->peak = peakIn (renderTracks (e, { "Kick", "Test bus" }, 0, 0.4), 0.0, 0.4);
                auto snapshot = local.getSync()->createSnapshot();
                trial->revision = freeze::revision (e, *kick);
                trial->renderer = std::make_unique<Bouncer> (engine, local.getAssetStore());
                auto error = trial->renderer->freeze (snapshot, song::getChannelID (*kick),
                    [weak = std::weak_ptr<FreezeTrial> (trial)] (const Bouncer::Result& result)
                    {
                        if (auto t = weak.lock())
                        {
                            t->result = result;
                            t->finished = true;
                        }
                    });
                if (error.isNotEmpty())
                    std::cout << "    freeze: " << error << std::endl;
            },
            [trial]
            {
                if (! trial->finished || ! trial->session)
                    return trial->pass;
                auto& local = *trial->session;
                auto& e = *local.getEdit();
                auto& store = local.getAssetStore();
                auto* kick = ch (e, "Kick");
                auto& compiler = *local.getCompiler();
                if (trial->result.ok())
                {
                    const auto& file = trial->result.parts.front().audio;
                    const float rendered = peakOf (store.getFile (file.hash), 0, 0.4);
                    const auto id = song::getChannelID (*kick);
                    freeze::Render r { file.hash, trial->revision, song::getRoute (*kick), file.lengthSeconds };
                    auto before = local.getSync()->computeContentHash();
                    bool selected = compiler.frozen.choose (*kick, r, store);
                    compiler.compileNow();
                    bool playing = compiler.frozen.audible (id) && song::getInstrument (*kick)->isFrozen();
                    compiler.compileNow();
                    int localCopies = 0;
                    for (auto* clip : kick->getClips())
                        if (clip->state.hasProperty ("freezeSource"))
                            ++localCopies;
                    auto saved = local.getSync()->copyPersistableState();
                    auto text = saved.toXmlString();
                    bool privateChoice = before == local.getSync()->computeContentHash() && localCopies == 1
                                         && ! text.contains (" frozen=") && ! text.contains ("freezeSource");
                    saved.setProperty (te::IDs::projectID, te::ProjectItemID::createNewID (te::ProjectID {}).toString(), nullptr);
                    {
                        auto reopened = te::loadEditFromState (e.engine, saved);
                        if (reopened)
                        {
                            PatternCompiler restored (*reopened, store);
                            restored.setSongMode (true);
                            privateChoice = privateChoice && restored.frozen.audible (id);
                        }
                        else
                            privateChoice = false;
                    }
                    auto plugin = song::getInstrument (*kick)->state;
                    auto original = plugin["state"];
                    auto networkHash = local.getSync()->computeHash();
                    plugin.setProperty ("state", "changed-preset", nullptr);
                    r.publish (*kick, file);
                    const bool invalidated = freeze::revision (e, *kick) != r.source
                        && ! freeze::Render::published (*kick).valid() && networkHash == local.getSync()->computeHash();
                    if (original.isVoid()) plugin.removeProperty ("state", nullptr);
                    else plugin.setProperty ("state", original, nullptr);
                    r.publish (*kick, file);
                    bool published = freeze::Render::published (*kick).hash == r.hash && song::getAssetUseCount (e, r.hash) > 0;
                    song::setStep (e, pat (e, "Pattern 1"), *kick, 1, true);
                    bool stale = freeze::revision (e, *kick) != r.source;
                    compiler.frozen.release (*kick);
                    compiler.compileNow();
                    trial->pass = selected && playing && privateChoice && published && invalidated && stale
                                  && ! song::getInstrument (*kick)->isFrozen() && ! compiler.frozen.audible (id)
                                  && trial->peak > 0.05f && std::abs (trial->peak - rendered) < 0.03f
                                  && std::abs (file.lengthSeconds - song::beatsToSeconds (e, song::getSongLengthBeats (e)) - 8.0) < 0.001;
                    std::cout << "    peak " << trial->peak << " -> " << rendered << ", seconds " << file.lengthSeconds
                              << ", selected/playing/local/published/stale " << selected << playing << privateChoice << published << stale << std::endl;
                }
                else
                    std::cout << "    freeze failed: " << trial->result.error << std::endl;
                trial->renderer.reset();
                trial->session.reset();
                return trial->pass;
            }, 20000 });

        steps.push_back ({ "The default beat makes sound (offline render of the drum synth)",
            {},
            [this] { auto peak = renderPeak (H()); std::cout << "    peak level " << peak << std::endl; return peak > 0.05f; },
            8000, 0, true });

        steps.push_back ({ "Two peers join and receive the song",
            [this] { peer1.join ("127.0.0.1", port); peer2.join ("127.0.0.1", port); },
            [this] { return allJoined() && hashesEqual() && compiledEqualEverywhere(); } });

        steps.push_back ({ "Session RTT: ignore stale and duplicate replies, expire samples and report both directions",
            {},
            [this]
            {
                collab::PeerConnection::RoundTrip probe;
                const int id = probe.start (100);
                probe.acknowledge (id + 1, 120);
                if (probe.read (121) != -1 || probe.start (125) != 0)
                    return false;
                probe.acknowledge (id, 132);
                probe.acknowledge (id, 145);
                if (probe.read (146) != 32 || probe.read (6132) != -1)
                    return false;

                return host.getRoundTripMs() >= 0 && peer1.getRoundTripMs() >= 0
                    && peer2.getRoundTripMs() >= 0 && hashesEqual();
            }, 12000 });

        steps.push_back ({ "Every drum channel plays its own sound on every PC (host included)",
            {},
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    const char* names[] = { "Kick", "Clap", "Hat", "Snare" };

                    for (int i = 0; i < 4; ++i)
                    {
                        auto* t = ch (e, names[i]);
                        auto* drum = t != nullptr ? dynamic_cast<DrumSynthPlugin*> (song::getInstrument (*t)) : nullptr;

                        if (drum == nullptr || juce::roundToInt (drum->soundParam->getCurrentValue()) != i
                             || drum->soundValue.get() != i)
                            return false;
                    }

                    return true;
                });
            } });

        steps.push_back ({ "Copies stay identical for 4 s with nobody editing (no resyncs needed)",
            [this] { dump ("host-after-join", H()); dump ("peer1-after-join", P1()); },
            [this] { return hashesEqual() && peer1.getResyncCount() == 0 && peer2.getResyncCount() == 0; },
            8000, 4000 });

        // 1.12.2: a copy that drifted gets the host's copy merged in place: the song isn't
        // reloaded (that reloads every plugin - the freeze people saw with 3 PCs).
        steps.push_back ({ "1.12.2: peer 1's copy drifts -> the fresh copy is merged in place (same song object, same plugins, no reload) and copies agree",
            [this]
            {
                driftEdit = &P1();
                driftPlugin = nullptr;

                for (auto* t : te::getAudioTracks (P1()))
                    if (t->getName() == "Kick")
                        driftPlugin = t->pluginList[0];

                inPlaceBefore = peer1.getInPlaceResyncCount();
                resyncsBefore = peer1.getResyncCount();
                openedBefore = peer1.getOpenedSongs();

                // A change on peer 1 that never leaves it (as if lost on the way).
                auto* sync = peer1.getSync();
                auto send = sync->onLocalOp;
                sync->onLocalOp = [] (const juce::ValueTree&) {};

                for (auto* t : te::getAudioTracks (P1()))
                    if (t->getName() == "Clap")
                        t->setName ("Clap (only here)");

                sync->flushNow();
                sync->onLocalOp = send;
            },
            [this]
            {
                bool clapBack = false;

                for (auto* t : te::getAudioTracks (P1()))
                    clapBack = clapBack || t->getName() == "Clap";

                bool samePlugin = false;

                for (auto* t : te::getAudioTracks (P1()))
                    if (t->getName() == "Kick")
                        samePlugin = driftPlugin != nullptr && t->pluginList[0] == driftPlugin;

                const bool ok = hashesEqual() && clapBack && &P1() == driftEdit && samePlugin
                             && peer1.getInPlaceResyncCount() == inPlaceBefore + 1 && peer1.getResyncCount() == resyncsBefore + 1
                             && peer1.getOpenedSongs() == openedBefore;   // still the same song

                if (ok)
                    std::cout << "    merged in place: same song object, Kick's instrument still loaded, Clap renamed back" << std::endl;

                return ok;
            },
            12000 });

        //==============================================================================
        // People and chat
        steps.push_back ({ "People: everyone sees the same 3 people (host marked, 'me' marked on each PC)",
            {},
            [this]
            {
                auto h = peopleNames (host), a = peopleNames (peer1), b = peopleNames (peer2);
                const bool ok = h.size() == 3 && a.size() == 3 && b.size() == 3
                    && h[0] == "host*(me)" && a.contains ("peer1(me)") && b.contains ("peer2(me)")
                    && a.contains ("host*") && b.contains ("peer1") && h.contains ("peer2");

                if (ok)
                    std::cout << "    peer 1 sees: " << a.joinIntoString (", ") << std::endl;

                return ok;
            } });

        steps.push_back ({ "People: peer 2 opens Pattern 1 -> host and peer 1 see where peer 2 is",
            [this] { peer2.setViewingPattern (pat (P2(), "Pattern 1")[song::ids::sid].toString()); },
            [this]
            {
                const auto sid = pat (H(), "Pattern 1")[song::ids::sid].toString();

                auto seesPeer2There = [&sid] (collab::Session& s)
                {
                    for (auto& p : s.getPeople())
                        if (p.name == "peer2")
                            return p.viewing == sid;

                    return false;
                };

                return seesPeer2There (host) && seesPeer2There (peer1);
            } });

        steps.push_back ({ "Chat: peer 2 and the host write -> every message reaches everyone exactly once",
            [this]
            {
                peer2.sendChat ("hello from peer 2");
                host.sendChat ("hi, host here");
            },
            [this]
            {
                for (auto* sess : { &host, &peer1, &peer2 })
                    if (chatCount (*sess, "hello from peer 2") != 1 || chatCount (*sess, "hi, host here") != 1)
                        return false;

                // Names come from who really sent it.
                for (auto& line : peer1.getChat())
                    if (line.text == "hello from peer 2" && line.name != "peer2")
                        return false;

                return chatCount (host, "peer2 joined") == 1;
            },
            8000, 600 });

        steps.push_back ({ "Host clicks a step (Kick, step 3) -> lit everywhere and compiled into playback",
            [this] { song::setStep (H(), pat (H(), "Pattern 1"), *ch (H(), "Kick"), 2, true); },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return hasStep (e, "Pattern 1", "Kick", 2); })
                    && compiled (peer2, "Kick").size() == 5 && compiledEqualEverywhere();
            } });

        steps.push_back ({ "Peer 1 draws a note in the piano roll (Synth) -> everywhere",
            [this] { song::addNote (P1(), pat (P1(), "Pattern 1"), song::getChannelID (*ch (P1(), "Synth")), 67, 1.0, 0.5); },
            [this] { return everywhere ([] (te::Edit& e) { return note (e, "Pattern 1", "Synth", 67, 1.0).isValid(); }); } });

        steps.push_back ({ "Peer 2 turns off a step (Kick, step 1) -> off everywhere",
            [this] { song::setStep (P2(), pat (P2(), "Pattern 1"), *ch (P2(), "Kick"), 0, false); },
            [this] { return everywhere ([] (te::Edit& e) { return ! hasStep (e, "Pattern 1", "Kick", 0); }); } });

        steps.push_back ({ "Peer 2 drags that piano-roll note to another time and pitch -> moves everywhere",
            [this]
            {
                auto n = note (P2(), "Pattern 1", "Synth", 67, 1.0);
                n.setProperty (song::ids::p, 69, &P2().getUndoManager());
                n.setProperty (song::ids::b, 2.0, &P2().getUndoManager());
            },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return note (e, "Pattern 1", "Synth", 69, 2.0).isValid()
                                                             && ! note (e, "Pattern 1", "Synth", 67, 1.0).isValid(); });
            } });

        steps.push_back ({ "Peer 1 makes 'Pattern 2' (2 bars), peer 2 adds a Hat step in bar 2 -> everywhere",
            [this] { song::addPattern (P1(), "Pattern 2", 2); },
            [this] { return everywhere ([] (te::Edit& e) { return song::getBars (pat (e, "Pattern 2")) == 2; }); } });

        steps.push_back ({ "  ...and the Hat step in bar 2 arrives everywhere",
            [this] { song::setStep (P2(), pat (P2(), "Pattern 2"), *ch (P2(), "Hat"), 20, true); },
            [this] { return everywhere ([] (te::Edit& e) { return hasStep (e, "Pattern 2", "Hat", 20); }); } });

        steps.push_back ({ "Peer 1 changes the Kick's drum-synth Decay knob -> same value everywhere",
            [this] { drumParam (P1(), "Kick", "decay")->setNormalisedParameter (0.75f, juce::sendNotification); },
            [this]
            {
                auto* a = drumParam (H(), "Kick", "decay");
                auto* c = drumParam (P2(), "Kick", "decay");
                return a && c && std::abs (a->getCurrentNormalisedValue() - 0.75f) < 1.0e-4f
                        && std::abs (c->getCurrentNormalisedValue() - 0.75f) < 1.0e-4f;
            } });

        steps.push_back ({ "Tempo: peer 2 asks for 140 BPM -> host and peer 1 are asked; the song stays at 120 until they agree",
            [this] { peer2.requestTempo (140.0); },
            [this]
            {
                return questionOpen (host) && questionOpen (peer1) && tempoAsked[&peer2].isEmpty()
                    && std::abs (tempoAsked[&host].getLast().bpm - 140.0) < 0.01
                    && std::abs (peer2.getPendingTempo() - 140.0) < 0.01
                    && everywhere ([] (te::Edit& e) { return std::abs (bpmOf (e) - 120.0) < 0.01; });
            },
            8000, 600 });

        steps.push_back ({ "Tempo: host and peer 1 accept -> 140 BPM everywhere, and everyone reads why in the chat",
            [this]
            {
                host.answerTempo (lastQuestion (host), true);
                peer1.answerTempo (lastQuestion (peer1), true);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return std::abs (bpmOf (e) - 140.0) < 0.01; })
                    && peer2.getPendingTempo() == 0.0 && hashesEqual()
                    && chatCount (host, "Tempo changed to 140 BPM (everyone agreed)") == 1
                    && chatCount (peer2, "Tempo changed to 140 BPM (everyone agreed)") == 1;
            } });

        steps.push_back ({ "Tempo: peer 1 asks for 150 BPM -> host and peer 2 are asked",
            [this] { peer1.requestTempo (150.0); },
            [this] { return questionOpen (host) && questionOpen (peer2) && std::abs (peer1.getPendingTempo() - 150.0) < 0.01; } });

        steps.push_back ({ "Tempo: the host declines -> stays at 140; peer 2's question closes; everyone is told who declined",
            [this] { host.answerTempo (lastQuestion (host), false); },
            [this]
            {
                return ! questionOpen (peer2) && peer1.getPendingTempo() == 0.0
                    && everywhere ([] (te::Edit& e) { return std::abs (bpmOf (e) - 140.0) < 0.01; })
                    && chatCount (peer1, "host declined the tempo change to 150 BPM - it stays at 140") == 1;
            },
            8000, 600 });

        steps.push_back ({ "Tempo: the host asks for 100 BPM and nobody answers (2 s to answer here) -> cancelled, stays at 140",
            [this]
            {
                host.setTempoAnswerTimeout (2000);
                host.requestTempo (100.0);
            },
            [this]
            {
                return ! questionOpen (peer1) && ! questionOpen (peer2) && host.getPendingTempo() == 0.0
                    && everywhere ([] (te::Edit& e) { return std::abs (bpmOf (e) - 140.0) < 0.01; })
                    && chatCount (peer2, "Tempo change to 100 BPM cancelled: peer1, peer2 didn't answer in time") == 1;
            },
            8000 });

        steps.push_back ({ "Host turns the Snare volume knob and peer 1 mutes the Clap -> everywhere",
            [this]
            {
                song::getVolumePlugin (*ch (H(), "Snare"))->volParam->setNormalisedParameter (0.5f, juce::sendNotification);
                ch (P1(), "Clap")->setMute (true);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return std::abs (song::getVolumePlugin (*ch (e, "Snare"))->volParam->getCurrentNormalisedValue() - 0.5f) < 1.0e-4f
                        && ch (e, "Clap")->isMuted (false);
                });
            } });

        const bool havePlugin = pluginFile.exists();

        steps.push_back ({ "Host adds a third-party VST3 effect to the Synth channel -> loads everywhere",
            [this]
            {
                juce::VST3PluginFormat format;
                juce::OwnedArray<juce::PluginDescription> found;
                format.findAllTypesForFile (found, pluginFile.getFullPathName());

                if (! found.isEmpty())
                {
                    engine.getPluginManager().knownPluginList.addType (*found[0]);
                    song::addEffect (*ch (H(), "Synth"), *found[0]);
                }
            },
            [this]
            {
                // Loaded on every PC, and every PC is watching its knobs (so moves are sent).
                return effectKnob (H()) >= 0 && effectKnob (P1()) >= 0 && effectKnob (P2()) >= 0
                    && host.getSync()->getNumListenedParameters() > 0
                    && peer1.getSync()->getNumListenedParameters() > 0
                    && peer2.getSync()->getNumListenedParameters() > 0;
            },
            15000, 600, ! havePlugin });

        steps.push_back ({ "Knob turned in that plugin's window on the host -> peers follow",
            [this] { setEffectKnob (H(), 0.8f); },
            [this] { return std::abs (effectKnob (P1()) - 0.8f) < 1.0e-4f && std::abs (effectKnob (P2()) - 0.8f) < 1.0e-4f; },
            8000, 0, ! havePlugin });

        steps.push_back ({ "Fast knob drag (200 moves) on peer 2 -> everyone ends on the last value",
            [this] { for (int i = 0; i <= 200; ++i) setEffectKnob (P2(), i / 200.0f * 0.3f); },
            [this] { return std::abs (effectKnob (H()) - 0.3f) < 1.0e-4f && std::abs (effectKnob (P1()) - 0.3f) < 1.0e-4f; },
            8000, 0, ! havePlugin });

        steps.push_back ({ "Peer 2 sets a knob then closes the plugin window (full state sent) -> host has it",
            [this]
            {
                setEffectKnob (P2(), 0.42f);

                if (auto* t = ch (P2(), "Synth"))
                    for (auto* p : song::getEffects (*t))
                    {
                        collab::EditSync::ScopedPluginStateCommit commit;
                        p->edit.flushPluginStateIfNeeded (*p);
                    }
            },
            [this] { return std::abs (effectKnob (H()) - 0.42f) < 1.0e-4f && std::abs (effectKnob (P1()) - 0.42f) < 1.0e-4f; },
            8000, 0, ! havePlugin });

        steps.push_back ({ "All three edit at the same instant (two steps + a new channel) -> everyone converges",
            [this]
            {
                song::setStep (H(),  pat (H(),  "Pattern 1"), *ch (H(),  "Kick"), 6, true);
                song::setStep (P1(), pat (P1(), "Pattern 1"), *ch (P1(), "Kick"), 10, true);
                song::addChannel (P2(), song::InstrumentKind::clap)->setName ("Clap 2");
            },
            [this]
            {
                return hashesEqual()
                    && everywhere ([] (te::Edit& e) { return hasStep (e, "Pattern 1", "Kick", 6) && hasStep (e, "Pattern 1", "Kick", 10)
                                                             && song::getChannels (e).size() == 6 && ch (e, "Clap 2") != nullptr; });
            },
            20000, 3500 });

        steps.push_back ({ "Item IDs are unique (no clashes between peers)",
            {},
            [this] { return idsUnique (H()) && idsUnique (P1()) && idsUnique (P2()); } });

        //==============================================================================
        // Playback is personal; listening along with someone is each person's choice (2.0)
        steps.push_back ({ "Playback is personal: peer 2 plays Pattern 2 -> only peer 2 plays",
            [this]
            {
                host.setTempoAnswerTimeout (30000);
                peer1.setViewingPattern (pat (P1(), "Pattern 1")[song::ids::sid].toString());
                peer2.setPlayingPattern (pat (P2(), "Pattern 2")[song::ids::sid].toString());
                peer2.setPlaying (true, 0.0);
            },
            [this]
            {
                auto sid = pat (H(), "Pattern 2")[song::ids::sid].toString();
                return P2().getTransport().isPlaying() && peer2.getPlayingPattern() == sid
                    && ! H().getTransport().isPlaying() && ! P1().getTransport().isPlaying()
                    && host.getPlayingPattern() != sid && peer1.getPlayingPattern() != sid;
            },
            4000, 800 });

        steps.push_back ({ "Peer 1 switches to SONG and moves its playhead to beat 2 -> only on peer 1",
            [this]
            {
                peer1.setSongMode (true);
                peer1.seek (timeOfBeat (P1(), 2.0));
            },
            [this]
            {
                return peer1.isSongMode() && ! host.isSongMode() && ! peer2.isSongMode()
                    && std::abs (beatOf (P1()) - 2.0) < 0.01;
            },
            4000, 800 });

        steps.push_back ({ "Peer 1 listens along with peer 2 -> follows into Pattern 2, playing in sync; nobody else is pulled in",
            [this] { shareError = peer1.joinShare (idOf ("peer2")); },
            [this]
            {
                auto sid = pat (H(), "Pattern 2")[song::ids::sid].toString();

                if (! (shareError.isEmpty() && peer2.isSharing() && peer1.isFollowingShare()
                        && P1().getTransport().isPlaying() && peer1.getPlayingPattern() == sid && ! peer1.isSongMode()
                        && ! host.isFollowingShare() && ! H().getTransport().isPlaying()
                        && compiled (peer1, "Hat").contains ("60@5.000+0.250*100")))
                    return false;

                // Same spot in the loop (Pattern 2 is 2 bars long).
                const double loop = timeOfBeat (P1(), 8.0);
                auto d = std::fmod (P1().getTransport().getPosition().inSeconds() - P2().getTransport().getPosition().inSeconds() + loop, loop);
                shareOffset = juce::jmin (d, loop - d);
                std::cout << "    peer 1 is " << juce::roundToInt (shareOffset * 1000.0) << " ms from peer 2" << std::endl;

                return shareOffset < 0.25
                    && chatCount (host, "peer1 is listening along with peer2") == 1
                    && chatCount (peer2, "peer1 is listening along with peer2") == 1;
            },
            6000 });

        steps.push_back ({ "  ...peer 1 (looking at Pattern 1) is asked whether to go to Pattern 2",
            {},
            [this] { return patternOffers[&peer1].contains (pat (P1(), "Pattern 2")[song::ids::sid].toString()); } });

        steps.push_back ({ "While following, peer 1 can't change the playback (Stop, PAT/SONG, moving the playhead are ignored)",
            [this]
            {
                peer1.setPlaying (false, 0.0);
                peer1.setSongMode (true);
                peer1.seek (timeOfBeat (P1(), 6.0));
            },
            [this]
            {
                return P1().getTransport().isPlaying() && ! peer1.isSongMode()
                    && P2().getTransport().isPlaying() && ! peer2.isSongMode();
            },
            4000, 800 });

        steps.push_back ({ "Peer 2 jumps to beat 3 -> peer 1 jumps there too",
            [this] { peer2.seek (timeOfBeat (P2(), 3.0)); },
            [this]
            {
                return beatOf (P1()) >= 2.99 && beatOf (P1()) < 4.5 && beatOf (P2()) >= 2.99 && beatOf (P2()) < 4.5;
            },
            4000 });

        steps.push_back ({ "What peer 1 plays is identical to peer 2 (compiled notes of every channel)",
            {},
            [this] { return compiledEqual (peer1, peer2); } });

        steps.push_back ({ "Note preview (guide note) plays and stops on the selected channel, locally only",
            [this]
            {
                auto* synth = ch (P1(), "Synth");
                synth->playGuideNote (64, te::MidiChannel (1), 100, true, true, false);
                synth->turnOffGuideNotes();
            },
            [this] { return hashesEqual(); } });

        steps.push_back ({ "Peer 1 leaves the share -> back where it was (SONG, stopped, beat 2); everyone reads it in the chat",
            [this] { peer1.leaveShare(); },
            [this]
            {
                return ! peer1.isFollowingShare() && ! P1().getTransport().isPlaying() && peer1.isSongMode()
                    && std::abs (beatOf (P1()) - 2.0) < 0.01 && P2().getTransport().isPlaying()
                    && chatCount (host, "peer1 left peer2's playback") == 1 && chatCount (peer2, "peer1 left peer2's playback") == 1;
            } });

        steps.push_back ({ "Peer 1 joins again -> follows peer 2 again (playing Pattern 2)",
            [this] { peer1.joinShare(); },
            [this]
            {
                return peer1.isFollowingShare() && P1().getTransport().isPlaying() && ! peer1.isSongMode()
                    && peer1.getPlayingPattern() == pat (P1(), "Pattern 2")[song::ids::sid].toString()
                    && chatCount (peer2, "peer1 is listening along with peer2") == 2;
            } });

        steps.push_back ({ "The host listens along with peer 1 -> goes straight to peer 2 (whom peer 1 listens to)",
            [this] { shareError = host.joinShare (idOf ("peer1")); },
            [this]
            {
                return shareError.isEmpty() && host.isFollowingShare() && host.getShareOwnerName() == "peer2"
                    && H().getTransport().isPlaying()
                    && host.getPlayingPattern() == pat (H(), "Pattern 2")[song::ids::sid].toString();
            } });

        steps.push_back ({ "Peer 2 can't listen along with the host, who listens to peer 2 (it would go round in a circle)",
            [this] { shareError = peer2.joinShare ("0"); },
            [this] { return shareError.isNotEmpty() && ! peer2.isFollowingShare() && P2().getTransport().isPlaying(); } });

        steps.push_back ({ "Peer 2 presses Stop -> everyone following stops",
            [this] { peer2.setPlaying (false, 0.0); },
            [this] { return ! H().getTransport().isPlaying() && ! P1().getTransport().isPlaying() && ! P2().getTransport().isPlaying(); },
            4000 });

        steps.push_back ({ "The host and peer 1 leave peer 2's playback -> back to their own playback, as before",
            [this] { host.leaveShare(); peer1.leaveShare(); },
            [this]
            {
                return ! host.isFollowingShare() && ! peer1.isFollowingShare()
                    && peer1.isSongMode() && std::abs (beatOf (P1()) - 2.0) < 0.01
                    && ! host.isSongMode() && host.getPlayingPattern() == pat (H(), "Pattern 1")[song::ids::sid].toString()
                    && chatCount (peer2, "host left peer2's playback") == 1;
            } });

        steps.push_back ({ "Playlist: host and peer 1 place clips at the same instant -> both everywhere",
            [this]
            {
                song::addClip (H(),  pat (H(),  "Pattern 1")[song::ids::sid].toString(), 1, 4.0);   // lane 2, bar 2
                song::addClip (P1(), pat (P1(), "Pattern 2")[song::ids::sid].toString(), 0, 8.0);   // lane 1, bar 3
            },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e) { return song::getClips (e).size() == 3; });
            },
            8000, 1600 });

        steps.push_back ({ "Playlist: peer 2 moves the Pattern 2 clip to bar 5 / lane 3 and shortens it to 1 bar",
            [this]
            {
                for (auto& c : song::getClips (P2()))
                    if (c[song::ids::pattern].toString() == pat (P2(), "Pattern 2")[song::ids::sid].toString())
                    {
                        c.setProperty (song::ids::start, 16.0, &P2().getUndoManager());
                        c.setProperty (song::ids::lane, 2, &P2().getUndoManager());
                        c.setProperty (song::ids::length, 4.0, &P2().getUndoManager());
                    }
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    for (auto& c : song::getClips (e))
                        if (c[song::ids::pattern].toString() == pat (e, "Pattern 2")[song::ids::sid].toString())
                            return (double) c[song::ids::start] == 16.0 && (int) c[song::ids::lane] == 2
                                    && song::getClipLength (e, c) == 4.0;
                    return false;
                }) && std::abs (song::getSongLengthBeats (H()) - 20.0) < 1.0e-6;
            } });

        steps.push_back ({ "Playlist: 200 tracks - peer 2 places a clip on track 150 -> on track 150 everywhere",
            [this]
            {
                clipsBefore = song::getClips (H()).size();
                song::addClip (P2(), pat (P2(), "Pattern 1")[song::ids::sid].toString(), 149, 0.0);
            },
            [this]
            {
                return hashesEqual() && everywhere ([this] (te::Edit& e)
                {
                    int onTrack150 = 0;

                    for (auto& c : song::getClips (e))
                        if ((int) c[song::ids::lane] == 149)
                            ++onTrack150;

                    return song::getClips (e).size() == clipsBefore + 1 && onTrack150 == 1;
                });
            },
            8000, 600 });

        steps.push_back ({ "Playlist: peer 2 removes the track-150 clip again -> gone everywhere",
            [this]
            {
                for (auto& c : song::getClips (P2()))
                    if ((int) c[song::ids::lane] == 149)
                    {
                        song::removeClip (P2(), c);
                        break;
                    }
            },
            [this]
            {
                return hashesEqual() && everywhere ([this] (te::Edit& e) { return song::getClips (e).size() == clipsBefore; });
            },
            8000, 600 });

        steps.push_back ({ "The host and peer 2 listen along with peer 1, who plays in SONG mode -> everyone plays the arrangement",
            [this]
            {
                peer1.setSongMode (true);
                shareError = host.joinShare (idOf ("peer1")) + peer2.joinShare (idOf ("peer1"));
                peer1.setPlaying (true, 0.0);
            },
            [this]
            {
                // Pattern 1 placed at bar 2 (beat 4): its Kick step 3 (beat 0.5) plays at beat 4.5.
                return host.isSongMode() && peer2.isSongMode()
                    && H().getTransport().isPlaying() && P2().getTransport().isPlaying()
                    && compiled (host, "Kick").contains ("60@4.500+0.250*100")
                    && compiledEqualEverywhere();
            },
            4000 });

        steps.push_back ({ "SONG mode: the shortened Pattern 2 clip only plays its first bar",
            {},
            [this]
            {
                // Pattern 2's Hat step 21 (beat 5) is in its 2nd bar, cut off by the 1-bar clip.
                for (auto& n : compiled (host, "Hat"))
                    if (n.startsWith ("60@21.000"))
                        return false;

                return std::abs (H().getTransport().getLoopRange().getEnd().inSeconds()
                                 - H().tempoSequence.toTime (te::BeatPosition::fromBeats (20.0)).inSeconds()) < 1.0e-6;
            } });

        steps.push_back ({ "Playlist: host deletes the lane-2 clip; peer 2 deletes Pattern 2 (its clip goes too)",
            [this]
            {
                for (auto& c : song::getClips (H()))
                    if ((int) c[song::ids::lane] == 1)
                        song::removeClip (H(), c);

                song::removePattern (P2(), pat (P2(), "Pattern 2"));
            },
            [this]
            {
                return hashesEqual()
                    && everywhere ([] (te::Edit& e) { return song::getClips (e).size() == 1 && ! pat (e, "Pattern 2").isValid(); })
                    && compiledEqualEverywhere();
            },
            8000, 1600 });

        steps.push_back ({ "Peer 1 stops; the host and peer 2 leave -> everyone back to their own playback, stopped",
            [this] { peer1.setPlaying (false, 0.0); host.leaveShare(); peer2.leaveShare(); },
            [this]
            {
                return ! host.isFollowingShare() && ! peer2.isFollowingShare()
                    && ! H().getTransport().isPlaying() && ! P1().getTransport().isPlaying() && ! P2().getTransport().isPlaying();
            },
            4000 });

        steps.push_back ({ "(each PC picks PAT mode and Pattern 1 on its own, for the next tests)",
            [this]
            {
                for (auto* sess : { &host, &peer1, &peer2 })
                {
                    sess->setSongMode (false);
                    sess->setPlayingPattern (pat (*sess->getEdit(), "Pattern 1")[song::ids::sid].toString());
                }
            },
            [this] { return ! host.isSongMode() && ! peer1.isSongMode() && ! peer2.isSongMode() && compiledEqualEverywhere(); } });

        steps.push_back ({ "Mixer: host makes insert 'Drums' and routes Kick + Clap into it -> applied on every PC",
            [this]
            {
                auto* ins = song::addInsert (H(), "Drums");
                song::setRoute (H(), *ch (H(), "Kick"), ins->itemID.toString());
                song::setRoute (H(), *ch (H(), "Clap"), ins->itemID.toString());
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return song::getInserts (e).size() == 1 && insert (e, "Drums") != nullptr
                        && engineDest (e, ch (e, "Kick")) == "Drums" && engineDest (e, ch (e, "Clap")) == "Drums"
                        && engineDest (e, ch (e, "Hat")) == "Master";
                }) && hashesEqual();
            },
            8000, 600 });

        steps.push_back ({ "Mixer: the Kick really plays through the insert (insert fader down = Kick silent)",
            [this] { host.getRouter()->applyNow(); },
            [this]
            {
                // Rendering specific tracks ignores mute on purpose (like freezing),
                // so use the insert's volume fader, which the render does respect.
                auto vol = song::getVolumePlugin (*insert (H(), "Drums"))->volParam;
                const float original = vol->getCurrentValue();
                const float open = renderPeakOf (H(), { "Kick", "Drums" });
                vol->setNormalisedParameter (0.0f, juce::dontSendNotification);
                const float closed = renderPeakOf (H(), { "Kick", "Drums" });
                vol->setParameter (original, juce::dontSendNotification);
                std::cout << "    kick through insert: peak " << open << ", insert fader down: " << closed << std::endl;
                return open > 0.05f && closed < 0.001f;
            } });

        steps.push_back ({ "Mixer: peer 1 adds a built-in Compressor to 'Drums' and a VST3 effect to the master",
            [this]
            {
                auto* ins = insert (P1(), "Drums");
                song::putEffect (P1(), ins, song::createEffect (P1(), te::CompressorPlugin::xmlTypeName, nullptr), -1);

                auto types = engine.getPluginManager().knownPluginList.getTypes();

                for (auto& d : types)
                    if (d.name == "SyncTestGain")
                        song::putEffect (P1(), nullptr, song::createEffect (P1(), {}, &d), -1);
            },
            [this]
            {
                const bool vst = pluginFile.exists();

                return everywhere ([vst] (te::Edit& e)
                {
                    auto fx = song::getInsertEffects (*insert (e, "Drums"));
                    auto master = song::getMasterEffects (e);
                    return fx.size() == 1 && dynamic_cast<te::CompressorPlugin*> (fx[0]) != nullptr
                        && (! vst || (master.size() == 1 && master[0]->getName() == "SyncTestGain"));
                });
            },
            15000, 600 });

        steps.push_back ({ "Mixer: master volume (host) and the insert's pan (peer 2) -> same everywhere",
            [this]
            {
                H().getMasterVolumePlugin()->volParam->setNormalisedParameter (0.6f, juce::sendNotification);
                song::getVolumePlugin (*insert (P2(), "Drums"))->panParam->setNormalisedParameter (0.2f, juce::sendNotification);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return std::abs (e.getMasterVolumePlugin()->volParam->getCurrentNormalisedValue() - 0.6f) < 1.0e-4f
                        && std::abs (song::getVolumePlugin (*insert (e, "Drums"))->panParam->getCurrentNormalisedValue() - 0.2f) < 1.0e-4f;
                });
            } });

        steps.push_back ({ "Mixer: a routing loop is refused (Drums -> Bus is fine, Bus -> Drums is not)",
            [this]
            {
                auto* bus = song::addInsert (H(), "Bus");
                song::setRoute (H(), *insert (H(), "Drums"), bus->itemID.toString());
                loopRefused = ! song::setRoute (H(), *bus, insert (H(), "Drums")->itemID.toString());
            },
            [this]
            {
                return loopRefused
                    && everywhere ([] (te::Edit& e) { return engineDest (e, insert (e, "Drums")) == "Bus"
                                                             && engineDest (e, insert (e, "Bus")) == "Master"; });
            },
            8000, 600 });

        steps.push_back ({ "Mixer: peer 1 deletes 'Bus' while the host routes Snare into it -> all end up on master",
            [this]
            {
                song::setRoute (H(), *ch (H(), "Snare"), insert (H(), "Bus")->itemID.toString());
                song::removeInsert (P1(), *insert (P1(), "Bus"));
            },
            [this]
            {
                return hashesEqual()
                    && everywhere ([] (te::Edit& e)
                       {
                           return insert (e, "Bus") == nullptr
                               && engineDest (e, ch (e, "Snare")) == "Master" && engineDest (e, insert (e, "Drums")) == "Master"
                               && engineDest (e, ch (e, "Kick")) == "Drums";
                       })
                    && engineRoutingMatchesEverywhere();
            },
            8000, 1600 });

        //==============================================================================
        // Solo (personal), sends (shared), metronome (personal)
        steps.push_back ({ "Solo: peer 1 solos the Kick -> on peer 1 only the Kick (through Drums) sounds; the others hear everything; the song didn't change",
            [this] { peer1.toggleSolo (song::getChannelID (*ch (P1(), "Kick")), false); },
            [this]
            {
                return outputOf (P1(), ch (P1(), "Hat")) == "(none)" && outputOf (P1(), ch (P1(), "Clap")) == "(none)"
                    && outputOf (P1(), ch (P1(), "Synth")) == "(none)" && engineDest (P1(), ch (P1(), "Kick")) == "Drums"
                    && peer1.isSilencedBySolo (song::getChannelID (*ch (P1(), "Hat")))
                    && outputOf (H(), ch (H(), "Hat")) != "(none)" && outputOf (P2(), ch (P2(), "Clap")) != "(none)"
                    && hashesEqual();
            },
            8000, 600 });

        steps.push_back ({ "Solo: peer 1 un-solos the Kick and solos insert 'Drums' -> Kick + Clap sound there, Hat/Snare/Synth don't",
            [this]
            {
                peer1.toggleSolo (song::getChannelID (*ch (P1(), "Kick")), false);
                peer1.toggleSolo (insert (P1(), "Drums")->itemID.toString(), true);
            },
            [this]
            {
                return engineDest (P1(), ch (P1(), "Kick")) == "Drums" && engineDest (P1(), ch (P1(), "Clap")) == "Drums"
                    && outputOf (P1(), ch (P1(), "Hat")) == "(none)" && outputOf (P1(), ch (P1(), "Snare")) == "(none)"
                    && outputOf (P1(), insert (P1(), "Drums")) != "(none)" && hashesEqual();
            } });

        steps.push_back ({ "Solo while listening along: the host and peer 2 listen along with peer 1 -> they hear peer 1's solo too",
            [this] { shareError = host.joinShare (idOf ("peer1")) + peer2.joinShare (idOf ("peer1")); },
            [this]
            {
                return shareError.isEmpty() && host.isFollowingShare() && peer2.isFollowingShare()
                    && outputOf (H(), ch (H(), "Hat")) == "(none)" && outputOf (P2(), ch (P2(), "Synth")) == "(none)"
                    && engineDest (H(), ch (H(), "Kick")) == "Drums";
            } });

        steps.push_back ({ "Peer 1 clears its solo; the host and peer 2 leave -> everyone hears everything again, routing as before",
            [this] { peer1.clearSolo(); host.leaveShare(); peer2.leaveShare(); },
            [this]
            {
                return ! host.isFollowingShare() && ! peer2.isFollowingShare()
                    && everywhere ([] (te::Edit& e) { return outputOf (e, ch (e, "Hat")) != "(none)" && engineDest (e, ch (e, "Kick")) == "Drums"; })
                    && engineRoutingMatchesEverywhere();
            } });

        steps.push_back ({ "Sends: peer 2 makes insert 'Reverb' and sends 'Drums' to it at -6 dB -> everywhere; each PC builds the send itself",
            [this]
            {
                auto* reverb = song::addInsert (P2(), "Reverb");
                song::addSend (P2(), insert (P2(), "Drums")->itemID.toString(), reverb->itemID.toString(), -6.0);
            },
            [this]
            {
                auto ok = everywhere ([] (te::Edit& e)
                {
                    auto sends = song::getSends (e);
                    auto* drums = insert (e, "Drums");
                    auto* reverb = insert (e, "Reverb");

                    if (sends.size() != 1 || drums == nullptr || reverb == nullptr
                         || std::abs (song::getSendLevel (sends[0]) + 6.0) > 1.0e-6
                         || countGenerated (drums, true) != 1 || countGenerated (reverb, false) != 1)
                        return false;

                    for (auto* p : drums->pluginList.getPlugins())
                        if (auto* send = dynamic_cast<te::AuxSendPlugin*> (p))
                            return std::abs (send->getGainDb() + 6.0f) < 0.05f;

                    return false;
                });

                // The engine's send/return plugins are never part of the shared song.
                const bool notShared = ! collab::EditSync::filteredCopy (H().state, false).toXmlString().contains ("auxsend")
                                    && song::getInsertEffects (*insert (H(), "Drums")).size() == 1;
                return ok && notShared && hashesEqual();
            },
            8000, 600 });

        steps.push_back ({ "Sends: loops are refused (Reverb can't send or route back into Drums)",
            {},
            [this]
            {
                const auto drums = insert (H(), "Drums")->itemID.toString(), reverb = insert (H(), "Reverb")->itemID.toString();
                return ! song::canSendTo (H(), reverb, drums) && ! song::canRouteTo (H(), *insert (H(), "Reverb"), drums)
                    && ! song::canSendTo (H(), drums, reverb)        // already sending there
                    && song::canRouteTo (H(), *insert (H(), "Drums"), reverb);
            } });

        steps.push_back ({ "Sends: the Kick really reaches 'Reverb' through the send (Reverb fader down = quieter)",
            [this] { host.getRouter()->applyNow(); },
            [this]
            {
                auto vol = song::getVolumePlugin (*insert (H(), "Reverb"))->volParam;
                const float original = vol->getCurrentValue();
                sendOpen = renderPeakOf (H(), { "Kick", "Drums", "Reverb" });
                vol->setNormalisedParameter (0.0f, juce::dontSendNotification);
                sendClosed = renderPeakOf (H(), { "Kick", "Drums", "Reverb" });
                vol->setParameter (original, juce::dontSendNotification);
                std::cout << "    kick with the send: peak " << sendOpen << ", Reverb fader down: " << sendClosed << std::endl;
                return sendOpen > sendClosed * 1.2f && sendClosed > 0.05f;
            } });

        steps.push_back ({ "Sends: the host turns the send down to -20 dB, peer 1 moves the Compressor in 'Drums' -> same everywhere",
            [this]
            {
                song::setSendLevel (H(), song::getSends (H())[0], -20.0);
                song::moveEffect (*song::getInsertEffects (*insert (P1(), "Drums"))[0], 1);   // nothing to pass: stays put
            },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    for (auto* p : insert (e, "Drums")->pluginList.getPlugins())
                        if (auto* send = dynamic_cast<te::AuxSendPlugin*> (p))
                            return std::abs (send->getGainDb() + 20.0f) < 0.05f
                                && song::getInsertEffects (*insert (e, "Drums")).size() == 1;

                    return false;
                });
            },
            8000, 600 });

        steps.push_back ({ "Sends: peer 1 deletes 'Reverb' -> its send goes too, and so do the engine's send/return everywhere",
            [this] { song::removeInsert (P1(), *insert (P1(), "Reverb")); },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    return insert (e, "Reverb") == nullptr && song::getSends (e).isEmpty()
                        && countGenerated (insert (e, "Drums"), true) == 0;
                });
            },
            8000, 600 });

        steps.push_back ({ "Metronome: peer 2 turns it on -> only on peer 2; the song didn't change",
            [this] { peer2.setMetronome (true); },
            [this] { return P2().clickTrackEnabled.get() && ! H().clickTrackEnabled.get() && ! P1().clickTrackEnabled.get() && hashesEqual(); },
            8000, 600 });

        //==============================================================================
        // Automation clips (shared; each PC plays them in SONG mode)
        steps.push_back ({ "Automation: peer 1 makes an automation clip for the Kick's volume (a ramp up across bar 1, track 10) -> everywhere",
            [this]
            {
                auto* vp = song::getVolumePlugin (*ch (P1(), "Kick"));
                auto clip = song::addAutomationClip (P1(), vp->itemID.toString(), "volume", 9, 0.0, 4.0, 0.0f);
                autoSid = clip[song::ids::sid].toString();
                auto points = song::getAutomationPoints (clip);
                song::moveAutomationPoint (P1(), points.getLast(), 4.0, 1.0f);
            },
            [this]
            {
                return hashesEqual() && everywhere ([this] (te::Edit& e)
                {
                    auto clip = autoClip (e);
                    auto points = song::getAutomationPoints (clip);
                    return song::isAutomationClip (clip) && points.size() == 2
                        && (float) points.getLast()[song::ids::v] == 1.0f
                        && song::findAutomationTarget (e, clip) == kickVolume (e)
                        && song::describeAutomationTarget (e, clip) == "Kick - Volume";
                });
            },
            8000, 600 });

        steps.push_back ({ "Automation plays in SONG mode: the host and peer 2 switch to SONG and build the Kick's volume curve themselves; peer 1 (PAT) has none",
            [this] { host.setSongMode (true); peer2.setSongMode (true); },
            [this]
            {
                auto h = host.getCompiler()->describeCompiledAutomation (*kickVolume (H()));
                auto p2 = peer2.getCompiler()->describeCompiledAutomation (*kickVolume (P2()));
                const bool local = (bool) kickVolume (H())->getCurve().state[song::ids::generated]
                                && ! collab::EditSync::filteredCopy (H().state, false).toXmlString().contains ("AUTOMATIONCURVE");

                if (h.size() >= 2)
                    std::cout << "    host's curve: " << h.joinIntoString (", ") << std::endl;

                return h.size() >= 2 && h == p2 && kickVolume (P1())->getCurve().getNumPoints() == 0 && local && hashesEqual();
            },
            8000, 600 });

        steps.push_back ({ "Automation: the host's Kick volume follows the curve as the song plays; nothing is sent; the copies stay identical",
            [this]
            {
                sentBeforeAutomation = host.getSync()->getStats().sent + host.getSync()->getStats().paramsSent;
                resyncsBefore = peer1.getResyncCount() + peer2.getResyncCount();
                auto* vol = kickVolume (H());

                vol->updateToFollowCurve (te::TimePosition::fromSeconds (timeOfBeat (H(), 0.5)));
                autoEarly = vol->getCurrentNormalisedValue();
                vol->updateToFollowCurve (te::TimePosition::fromSeconds (timeOfBeat (H(), 3.5)));
                autoLate = vol->getCurrentNormalisedValue();
            },
            [this]
            {
                const int sent = host.getSync()->getStats().sent + host.getSync()->getStats().paramsSent;
                std::cout << "    kick volume at beat 0.5: " << autoEarly << ", at beat 3.5: " << autoLate
                          << "; ops sent meanwhile: " << (sent - sentBeforeAutomation) << std::endl;
                return std::abs (autoEarly - 0.125f) < 0.02f && std::abs (autoLate - 0.875f) < 0.02f
                    && sent == sentBeforeAutomation && hashesEqual()
                    && peer1.getResyncCount() + peer2.getResyncCount() == resyncsBefore;
            },
            8000, 2000 });

        steps.push_back ({ "Automation: peer 2 adds a point (beat 2, 50%) -> everywhere, and the SONG-mode PCs rebuild the curve",
            [this] { song::addAutomationPoint (P2(), autoClip (P2()), 2.0, 0.5f); },
            [this]
            {
                auto h = host.getCompiler()->describeCompiledAutomation (*kickVolume (H()));
                return hashesEqual() && everywhere ([this] (te::Edit& e) { return song::getAutomationPoints (autoClip (e)).size() == 3; })
                    && h == peer2.getCompiler()->describeCompiledAutomation (*kickVolume (P2()))
                    && h.joinIntoString (",").contains (juce::String (timeOfBeat (H(), 2.0), 3) + "=0.500");
            },
            8000, 600 });

        steps.push_back ({ "Automation is audible: rendering the Kick on the host, the kicks early in the bar are much quieter than the late ones",
            {},
            [this]
            {
                autoQuiet = renderPeakBetween (H(), { "Kick", "Drums" }, 0.4, 1.2);
                autoLoud = renderPeakBetween (H(), { "Kick", "Drums" }, 2.9, 3.7);
                std::cout << "    kick peak early in the bar " << autoQuiet << ", late " << autoLoud << std::endl;
                return autoLoud > 0.05f && autoQuiet < autoLoud * 0.5f;
            } });

        steps.push_back ({ "Automation: peer 1 deletes the clip -> gone everywhere, and nobody's Kick volume has a curve any more",
            [this] { song::removeClip (P1(), autoClip (P1())); },
            [this]
            {
                return hashesEqual() && everywhere ([this] (te::Edit& e) { return ! autoClip (e).isValid(); })
                    && kickVolume (H())->getCurve().getNumPoints() == 0 && kickVolume (P2())->getCurve().getNumPoints() == 0;
            },
            8000, 600 });

        steps.push_back ({ "Back in PAT mode, the host moves the Kick's volume by hand -> sent to everyone again",
            [this]
            {
                host.setSongMode (false);
                peer2.setSongMode (false);
                kickVolume (H())->setNormalisedParameter (0.3f, juce::sendNotification);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return std::abs (kickVolume (e)->getCurrentNormalisedValue() - 0.3f) < 1.0e-4f; })
                    && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        //==============================================================================
        // Audio clips and file sharing
        steps.push_back ({ "Automation evaluation: sorted points match clip evaluation at repeated beats and both ends",
            [] {},
            []
            {
                juce::ValueTree clip (song::ids::PCLIP);
                for (auto [beat, value] : { std::pair { 3.0, 0.8f }, { 1.0, 0.2f }, { 2.0, 0.6f }, { 2.0, 0.4f } })
                {
                    juce::ValueTree point (song::ids::APOINT);
                    point.setProperty (song::ids::b, beat, nullptr);
                    point.setProperty (song::ids::v, value, nullptr);
                    clip.appendChild (point, nullptr);
                }
                const auto points = song::getAutomationPoints (clip);
                for (double beat : { 0.0, 1.0, 1.5, 2.0, 2.00001, 2.5, 3.0, 4.0 })
                    if (song::getAutomationValueAt (points, beat) != song::getAutomationValueAt (clip, beat))
                        return false;
                return song::getAutomationValueAt (points, 2.0) == 0.6f;
            } });

        steps.push_back ({ "Bounce import: trim across blocks, preserve silence and reject missing, cancelled or truncated WAVs",
            [this]
            {
                AssetStore store (testRoot.getChildFile ("bounce-verified"));
                const auto raw = testRoot.getChildFile ("bounce-check.wav");
                auto make = [&] (int impulse)
                {
                    raw.deleteFile();
                    juce::WavAudioFormat wav;
                    std::unique_ptr<juce::OutputStream> out (raw.createOutputStream());
                    auto writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions{}.withSampleRate (48000)
                                                            .withNumChannels (2).withBitsPerSample (24));
                    juce::AudioBuffer<float> data (2, 32768);
                    data.clear();
                    if (impulse >= 0)
                        data.setSample (1, impulse, 0.5f);
                    data.setSample (0, 32767, 0.0009f);
                    return writer && writer->writeFromAudioSampleBuffer (data, 0, data.getNumSamples());
                };
                bool ok = store.importBounce (raw, 0.0, {}).error.isNotEmpty() && make (-1);
                auto silence = store.importBounce (raw, 0.0, {});
                ok = ok && silence.error.isEmpty() && ! silence.ok();
                for (int i : { 0, 8191, 8192, 16383, 16384, 32767 })
                {
                    ok = ok && make (i);
                    const auto sound = store.importBounce (raw, 0.125, {});
                    const int keep = juce::jlimit (6000, 32768, i + 2400);
                    ok = ok && sound.ok() && juce::roundToInt (sound.lengthSeconds * 48000) == keep;
                }
                ok = ok && store.importBounce (raw, 0.0, [] { return true; }).error.isNotEmpty();
                {
                    juce::FileOutputStream stream (raw);
                    ok = ok && stream.setPosition (raw.getSize() / 2) && stream.truncate().wasOk();
                }
                checks["bounceImport"] = ok && store.importBounce (raw, 0.0, {}).error.isNotEmpty();
            },
            [this] { return checks["bounceImport"]; }, 4000 });

        steps.push_back ({ "Recording import: a verified FLAC is published and a cancelled conversion leaves the raw take intact",
            [this]
            {
                const auto raw = writeTestWav (testRoot.getChildFile ("recording-import.wav"), 1.0, 997.0, false);
                const auto before = AssetStore::fingerprint (raw);
                AssetStore verified (testRoot.getChildFile ("recording-verified"));
                AssetStore cancelled (testRoot.getChildFile ("recording-cancelled"));

                const auto imported = verified.importRecording (raw, {});
                int cancellationChecks = 0;
                const auto aborted = cancelled.importRecording (raw, [&] { return ++cancellationChecks >= 3; });

                checks["recordingImport"] = imported.ok() && verified.has (imported.hash)
                    && AssetStore::fingerprint (verified.getFile (imported.hash)) == imported.hash
                    && cancellationChecks >= 3 && ! aborted.ok()
                    && cancelled.getFolder().findChildFiles (juce::File::findFiles, false).isEmpty()
                    && raw.existsAsFile() && AssetStore::fingerprint (raw) == before;
            },
            [this] { return checks["recordingImport"]; },
            4000 });

        steps.push_back ({ "Audio: host imports a 2 s WAV -> new audio channel + clip; the file reaches both peers (fingerprint checked)",
            [this]
            {
                auto r = host.getAssetStore().importAudioFile (toneFile);
                toneHash = r.hash;
                std::cout << "    imported: " << r.hash << " " << r.bytes << " bytes, " << r.lengthSeconds << " s "
                          << (r.error.isNotEmpty() ? r.error : juce::String()) << std::endl;

                if (r.ok())
                    song::addImportedAudio (H(), r, "tone.wav", 2, 0.0);
            },
            [this]
            {
                return toneHash.isNotEmpty()
                    && everywhere ([this] (te::Edit& e)
                       {
                           auto* t = ch (e, "tone");
                           return t != nullptr && song::isAudioChannel (*t) && audioClipOf (e, toneHash).isValid()
                               && std::abs (song::getAssetSeconds (e, toneHash) - 2.0) < 0.01;
                       })
                    && hasVerified (peer1, toneHash) && hasVerified (peer2, toneHash) && hashesEqual();
            },
            15000 });

        steps.push_back ({ "2.1 MP3 import: an MP3 with fewer frames than its header says (cut-off download) still imports (about 1.5 s, no error)",
            {},
            [this]
            {
                auto file = testRoot.getChildFile ("cut.mp3");
                file.replaceWithData (selfTestCutMp3, sizeof (selfTestCutMp3));
                auto r = host.getAssetStore().importAudioFile (file);
                std::cout << "    cut MP3: " << (r.ok() ? juce::String (r.lengthSeconds, 3) + " s" : r.error) << std::endl;

                if (! r.ok())
                    return false;

                // The FLAC copy holds real sound right up to its end (no long stretch of padding).
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (host.getAssetStore().getFile (r.hash)));

                if (reader == nullptr)
                    return false;

                juce::AudioBuffer<float> tail (1, 4410);
                reader->read (&tail, 0, 4410, reader->lengthInSamples - 4410 - 1200, true, false);
                const float tailPeak = tail.getMagnitude (0, 0, 4410);
                reader->read (&tail, 0, 4410, 22050, true, false);
                const float middlePeak = tail.getMagnitude (0, 0, 4410);
                std::cout << "    FLAC copy " << reader->lengthInSamples << " samples, peak at 0.5 s " << middlePeak
                          << ", in the last 0.1 s " << tailPeak << std::endl;
                return r.lengthSeconds > 1.3 && r.lengthSeconds < 1.7 && middlePeak > 0.05f && tailPeak > middlePeak * 0.8f
                    && std::abs ((double) reader->lengthInSamples / reader->sampleRate - r.lengthSeconds) < 0.001;
            },
            3000 });

        steps.push_back ({ "Audio: everyone switches to SONG mode -> the audio clip is put into playback the same way on every PC",
            [this] { for (auto* sess : { &host, &peer1, &peer2 }) sess->setSongMode (true); },
            [this]
            {
                auto a = compiledAudio (host, "tone");
                return peer1.isSongMode() && peer2.isSongMode() && a.size() == 1 && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "Audio: the received file really plays (offline render of peer 1's audio channel)",
            {},
            [this]
            {
                const float peak = renderPeakOf (P1(), { "tone" });
                std::cout << "    peer 1 audio channel peak " << peak << std::endl;
                return peak > 0.2f;
            } });

        steps.push_back ({ "2.1 Pointers: host and peer 1 in the playlist see each other's (with names); peer 2 on an instrument in the piano roll sees neither",
            [this]
            {
                host.setMyCursor (collab::Session::playlistPlace(), 4.25, 1.5);
                peer1.setMyCursor (collab::Session::playlistPlace(), 8.5, 2.75);
                peer2.setMyCursor (collab::Session::pianoPlace ("patternA", "channelB"), 1.0, 60.5);
            },
            [this]
            {
                auto in = [] (collab::Session& s, const juce::String& place) { return s.getCursorsIn (place); };
                auto h = in (host, collab::Session::playlistPlace()), p1 = in (peer1, collab::Session::playlistPlace());
                auto p2 = in (peer2, collab::Session::pianoPlace ("patternA", "channelB"));
                auto p2list = in (peer2, collab::Session::playlistPlace());

                return h.size() == 1 && h[0].name == peer1.getUserName() && std::abs (h[0].x - 8.5) < 1e-9 && std::abs (h[0].y - 2.75) < 1e-9
                    && p1.size() == 1 && p1[0].name == host.getUserName() && std::abs (p1[0].x - 4.25) < 1e-9
                    && p2.isEmpty() && p2list.isEmpty();
            },
            4000 });

        steps.push_back ({ "2.1 Pointers: peer 1 moves to peer 2's instrument -> they see each other, the host no longer sees peer 1; peer 1 leaves the view -> hidden",
            [this] { peer1.setMyCursor (collab::Session::pianoPlace ("patternA", "channelB"), 2.0, 64.25); },
            [this]
            {
                const auto piano = collab::Session::pianoPlace ("patternA", "channelB");
                auto p2 = peer2.getCursorsIn (piano), p1 = peer1.getCursorsIn (piano);
                const bool together = p2.size() == 1 && p2[0].name == peer1.getUserName() && std::abs (p2[0].y - 64.25) < 1e-9
                                   && p1.size() == 1 && p1[0].name == peer2.getUserName()
                                   && host.getCursorsIn (collab::Session::playlistPlace()).isEmpty()
                                   && peer1.getCursorsIn (collab::Session::playlistPlace()).isEmpty();

                if (together && ! pointerHidden)
                {
                    pointerHidden = true;
                    peer1.setMyCursor ({}, 0.0, 0.0);   // the mouse leaves the notes
                    return false;
                }

                return pointerHidden && peer2.getCursorsIn (piano).isEmpty();
            },
            4000 });

        steps.push_back ({ "2.1 Dragging a clip's edge: while held, 10 changes don't recompile the song; letting go compiles once",
            [this]
            {
                dragTest = {};
                dragTest.before = host.getCompiler()->getCompileCount();
                dragTest.original = audioClipOf (H(), toneHash)[song::ids::duration];
                host.holdCompile (true);

                for (int i = 1; i <= 10; ++i)
                    juce::Timer::callAfterDelay (i * 25, [this, i]
                    {
                        auto clip = audioClipOf (H(), toneHash);
                        clip.setProperty (song::ids::duration, i == 10 ? dragTest.original : dragTest.original - 0.01 * i, nullptr);
                    });

                juce::Timer::callAfterDelay (450, [this]
                {
                    dragTest.duringHold = host.getCompiler()->getCompileCount() - dragTest.before;
                    host.holdCompile (false);
                    dragTest.released = true;
                });
            },
            [this]
            {
                if (! dragTest.released)
                    return false;

                const int after = host.getCompiler()->getCompileCount() - dragTest.before;
                std::cout << "    compiles while held " << dragTest.duringHold << ", after letting go " << after << std::endl;
                return dragTest.duringHold == 0 && after == 1 && ! host.getCompiler()->isHeld();
            },
            4000, 900 });

        steps.push_back ({ "2.1 A burst of 20 changes from peer 1 (someone dragging) compiles at most a few times on the host, and every PC ends up the same",
            [this]
            {
                dragTest = {};
                dragTest.before = host.getCompiler()->getCompileCount();
                dragTest.original = audioClipOf (P1(), toneHash)[song::ids::duration];

                for (int i = 1; i <= 20; ++i)
                    juce::Timer::callAfterDelay (i * 12, [this, i]
                    {
                        auto clip = audioClipOf (P1(), toneHash);
                        clip.setProperty (song::ids::duration, i == 20 ? dragTest.original : dragTest.original - 0.005 * i, nullptr);
                    });

                juce::Timer::callAfterDelay (1200, [this] { dragTest.released = true; });
            },
            [this]
            {
                if (! dragTest.released)
                    return false;

                const int compiles = host.getCompiler()->getCompileCount() - dragTest.before;
                std::cout << "    host compiles for 20 changes: " << compiles << std::endl;
                return compiles >= 1 && compiles <= 6 && hashesEqual() && compiledEqualEverywhere();
            },
            6000, 1300 });

        steps.push_back ({ "Audio: peer 2 imports a file -> the host fetches it from peer 2 and passes it on to peer 1",
            [this]
            {
                auto r = peer2.getAssetStore().importAudioFile (voiceFile);
                voiceHash = r.hash;

                if (r.ok())
                    song::addImportedAudio (P2(), r, "voice.wav", 3, 4.0);
            },
            [this]
            {
                return voiceHash.isNotEmpty()
                    && everywhere ([this] (te::Edit& e) { return ch (e, "voice") != nullptr && audioClipOf (e, voiceHash).isValid(); })
                    && hasVerified (host, voiceHash) && hasVerified (peer1, voiceHash)
                    && hashesEqual() && compiledEqualEverywhere();
            },
            15000 });

        steps.push_back ({ "2.1 Files: peer 2 adds another file; a peer asked for it who doesn't have it says so, and the host gets it from peer 2 within 2.5 s",
            [this]
            {
                auto r = peer2.getAssetStore().importAudioFile (writeTestWav (testRoot.getChildFile ("second.wav"), 1.0, 550.0, false));
                secondHash = r.hash;
                secondAskedAt = juce::Time::getMillisecondCounter();

                if (r.ok())
                    song::addImportedAudio (P2(), r, "second.wav", 5, 12.0);
            },
            [this]
            {
                if (secondHash.isEmpty() || ! host.getAssetStore().has (secondHash))
                    return false;

                if (secondHostTook < 0)
                {
                    secondHostTook = (int) (juce::Time::getMillisecondCounter() - secondAskedAt);
                    std::cout << "    the host had it after " << secondHostTook << " ms" << std::endl;
                }

                return secondHostTook < 2500 && hasVerified (peer1, secondHash);
            },
            12000 });

        steps.push_back ({ "Audio: host imports a 60 s file (about 10 MB) with its upload capped at 3 MB/s; the peers start receiving it",
            [this]
            {
                host.setUploadLimit (3 * 1024 * 1024);   // like a home internet upload

                auto r = host.getAssetStore().importAudioFile (bigFile);
                bigHash = r.hash;
                std::cout << "    big file: " << juce::File::descriptionOfSizeInBytes (r.bytes) << " as FLAC" << std::endl;

                if (r.ok())
                    song::addImportedAudio (H(), r, "big.wav", 4, 8.0);
            },
            [this]
            {
                auto receiving = [this] (collab::Session& s) { return s.getAssetStore().isDownloading (bigHash); };
                return bigHash.isNotEmpty() && receiving (peer1) && receiving (peer2);
            },
            15000 });

        steps.push_back ({ "Audio: in the middle of that transfer, a step click still reaches both peers within 1.5 s",
            [this]
            {
                bigStillTransferring = peer1.getAssetStore().isDownloading (bigHash) && peer2.getAssetStore().isDownloading (bigHash);
                song::setStep (H(), pat (H(), "Pattern 1"), *ch (H(), "Hat"), 9, true);
            },
            [this]
            {
                if (! (hasStep (P1(), "Pattern 1", "Hat", 9) && hasStep (P2(), "Pattern 1", "Hat", 9)))
                    return false;

                // The step must have overtaken the file: both are still receiving it.
                const double p1 = peer1.getAssetStore().getProgress (bigHash), p2 = peer2.getAssetStore().getProgress (bigHash);
                std::cout << "    step arrived while the file was at " << juce::roundToInt (p1 * 100) << "% / "
                          << juce::roundToInt (p2 * 100) << "% on the peers" << std::endl;
                return bigStillTransferring && p1 < 1.0 && p2 < 1.0;
            },
            1500 });

        steps.push_back ({ "Audio: the 60 s file arrives complete and verified on both peers",
            {},
            [this] { return hasVerified (peer1, bigHash) && hasVerified (peer2, bigHash) && compiledEqualEverywhere(); },
            40000 });

        steps.push_back ({ "Audio: peer 1 moves + trims the start of the tone clip, host trims the end of the voice clip -> same everywhere",
            [this]
            {
                host.setUploadLimit (0);
                auto* um1 = &P1().getUndoManager();
                auto tone = audioClipOf (P1(), toneHash);
                tone.setProperty (song::ids::start, 2.0, um1);
                tone.setProperty (song::ids::offset, 0.5, um1);
                tone.setProperty (song::ids::duration, 1.0, um1);

                audioClipOf (H(), voiceHash).setProperty (song::ids::duration, 0.5, &H().getUndoManager());
            },
            [this]
            {
                return hashesEqual() && compiledEqualEverywhere()
                    && everywhere ([this] (te::Edit& e)
                       {
                           auto tone = audioClipOf (e, toneHash);
                           auto voice = audioClipOf (e, voiceHash);
                           return std::abs ((double) tone[song::ids::start] - 2.0) < 1.0e-9
                               && std::abs ((double) tone[song::ids::offset] - 0.5) < 1.0e-9
                               && std::abs ((double) tone[song::ids::duration] - 1.0) < 1.0e-9
                               && std::abs ((double) voice[song::ids::duration] - 0.5) < 1.0e-9;
                       })
                    && compiledAudio (peer2, "tone").joinIntoString (",").contains (">0.500");
            },
            8000, 600 });

        steps.push_back ({ "Audio: peer 2 deletes the tone clip, then places it again from its channel, off the grid (beat 1.37)",
            [this]
            {
                song::removeClip (P2(), audioClipOf (P2(), toneHash));
                P2().getUndoManager().beginNewTransaction();
                song::placeAudioChannel (P2(), *ch (P2(), "tone"), 5, 1.37);
            },
            [this]
            {
                return hashesEqual() && compiledEqualEverywhere()
                    && everywhere ([this] (te::Edit& e)
                       {
                           auto tone = audioClipOf (e, toneHash);
                           return song::getChannelAsset (e, *ch (e, "tone")) == toneHash
                               && std::abs ((double) tone[song::ids::start] - 1.37) < 1.0e-9
                               && (int) tone[song::ids::lane] == 5
                               && (double) tone[song::ids::offset] == 0.0
                               && std::abs ((double) tone[song::ids::duration] - 2.0) < 0.01;
                       });
            },
            8000, 600 });

        steps.push_back ({ "Audio: a damaged transfer is rejected (fingerprint check) and never used",
            {},
            [this]
            {
                auto& store = peer1.getAssetStore();
                const juce::String fake ("0123456789abcdef0123456789abcdef");
                juce::MemoryBlock junk ("not the right audio", 19);
                const bool ignoredMidway = store.receiveChunk (fake, 5, 19, junk, 999) == AssetStore::ChunkResult::ignored;
                const bool rejected = store.receiveChunk (fake, 0, 19, junk, 999) == AssetStore::ChunkResult::failed;
                return ignoredMidway && rejected && ! store.has (fake) && ! store.isDownloading (fake);
            } });

        steps.push_back ({ "2.2 audio: a big damaged transfer (3 MB) is checked in the background, then rejected and never used",
            [this]
            {
                auto& store = peer1.getAssetStore();
                bigFake = "fedcba9876543210fedcba9876543210";
                juce::MemoryBlock junk ((size_t) (3 * 1024 * 1024), true);
                const auto total = (juce::int64) junk.getSize();
                bigFakeAccepted = true;

                for (juce::int64 offset = 0; offset < total; offset += collab::PeerConnection::assetChunkBytes)
                {
                    const auto size = (size_t) juce::jmin ((juce::int64) collab::PeerConnection::assetChunkBytes, total - offset);
                    juce::MemoryBlock chunk (juce::addBytesToPointer (junk.getData(), offset), size);
                    bigFakeAccepted = bigFakeAccepted && store.receiveChunk (bigFake, offset, total, chunk, 998) == AssetStore::ChunkResult::accepted;
                }

                bigFakeChecking = store.isDownloading (bigFake) && store.getProgress (bigFake) == 1.0;   // all there, being checked
            },
            [this]
            {
                auto& store = peer1.getAssetStore();
                return bigFakeAccepted && bigFakeChecking && ! store.has (bigFake) && ! store.isDownloading (bigFake)
                    && ! store.getFolder().getChildFile (bigFake + ".part").existsAsFile();
            },
            8000 });

        steps.push_back ({ "Audio: host deletes the voice channel -> it and its clip are gone everywhere",
            [this] { song::removeChannel (H(), *ch (H(), "voice")); },
            [this]
            {
                return hashesEqual() && compiledEqualEverywhere()
                    && everywhere ([this] (te::Edit& e) { return ch (e, "voice") == nullptr && ! audioClipOf (e, voiceHash).isValid(); });
            },
            8000, 600 });

        //==============================================================================
        // Recording (a simulated sound card with one mic input; peer 2 records)
        steps.push_back ({ "Recording: simulated sound card; peer 2 makes insert 'Vocals', picks the mic input and arms it (stays on peer 2)",
            [this]
            {
                soundCard = std::make_unique<SimulatedSoundCard> (engine);
                auto* vocals = song::addInsert (P2(), "Vocals");
                vocalsID = vocals->itemID.toString();
                auto inputs = peer2.getRecorder().getInputs();
                std::cout << "    inputs on this PC: " << inputs.size() << (inputs.isEmpty() ? juce::String() : " (" + inputs[0].name + ")")
                          << std::endl;

                if (! inputs.isEmpty())
                    peer2.getRecorder().setInputFor (vocalsID, inputs[0].id);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return insert (e, "Vocals") != nullptr; })
                    && peer2.getRecorder().getNumArmed() == 1
                    && host.getRecorder().getNumArmed() == 0 && host.getRecorder().getInputFor (vocalsID).isEmpty()
                    && peer1.getRecorder().getNumArmed() == 0
                    && hashesEqual();   // choosing an input changed nothing in the shared song
            },
            8000, 600 });

        steps.push_back ({ "Recording: peer 2 presses Rec at beat 8 -> recording on peer 2 only (not sharing); everyone reads it in the chat",
            [this] { recordStarted = peer2.startRecording (P2().tempoSequence.toTime (te::BeatPosition::fromBeats (8.0)).inSeconds()); },
            [this]
            {
                return recordStarted && peer2.isRecording() && peer2.isSongMode()
                    && ! H().getTransport().isPlaying() && ! P1().getTransport().isPlaying()
                    && chatCount (host, "peer2 started recording") == 1 && chatCount (peer1, "peer2 started recording") == 1;
            },
            8000 });

        steps.push_back ({ "Recording: 1 s of loud tone goes in; meanwhile host and peer 1 edit -> arrives at peer 2, still recording",
            [this]
            {
                const juce::int64 fedBefore = soundCard->samplesFed;

                soundCard->feed (1.0, 0.5f);

                // Where the song really was after that second: from that, which input sample
                // was going in while the song played the take's start position (beat 8).
                if (auto* ctx = P2().getTransport().getCurrentPlaybackContext())
                {
                    const double played = ctx->getPosition().inSeconds()
                                           - P2().tempoSequence.toTime (te::BeatPosition::fromBeats (8.0)).inSeconds();
                    fedAtTakeStart = soundCard->samplesFed - (juce::int64) std::llround (played * SimulatedSoundCard::sampleRate);
                    std::cout << "    playhead moved " << played << " s while " << (soundCard->samplesFed - fedBefore)
                              << " samples went in -> the song's beat 8 met input sample " << fedAtTakeStart << std::endl;
                }

                song::setStep (H(), pat (H(), "Pattern 1"), *ch (H(), "Hat"), 11, true);
                song::setStep (P1(), pat (P1(), "Pattern 1"), *ch (P1(), "Clap"), 13, true);
            },
            [this]
            {
                return hasStep (P2(), "Pattern 1", "Hat", 11) && hasStep (P2(), "Pattern 1", "Clap", 13)
                    && peer2.isRecording() && hashesEqual();
            },
            8000, 600 });

        steps.push_back ({ "Recording: 1 s of quieter tone, peer 2 stops -> 'Vocals take 1' routed to 'Vocals', clip at beat 8, on every PC",
            [this]
            {
                soundCard->feed (1.0, 0.25f);
                peer2.setPlaying (false, P2().tempoSequence.toTime (te::BeatPosition::fromBeats (8.0)).inSeconds());
            },
            [this]
            {
                soundCard->feed (0.01, 0.0f);   // keep the (stopped) engine ticking

                auto clip = clipOfChannel (P2(), "Vocals take 1");
                takeHash = clip[song::ids::asset].toString();

                if (! clip.isValid())
                    return false;

                const bool ok = everywhere ([this] (te::Edit& e)
                {
                    auto* take = ch (e, "Vocals take 1");
                    auto c = clipOfChannel (e, "Vocals take 1");
                    return take != nullptr && song::isAudioChannel (*take) && c.isValid()
                        && song::resolveRoute (e, *take) == insert (e, "Vocals")
                        && c[song::ids::asset].toString() == takeHash
                        && std::abs ((double) c[song::ids::start] - 8.0) < 0.01
                        && std::abs ((double) c[song::ids::duration] - 2.0) < 0.03;
                })
                && hasVerified (host, takeHash) && hasVerified (peer1, takeHash)
                && ! peer2.isRecording() && ! H().getTransport().isPlaying()
                && hashesEqual() && compiledEqualEverywhere();

                if (ok)
                    std::cout << "    take: start beat " << (double) clip[song::ids::start] << ", "
                              << (double) clip[song::ids::duration] << " s, offset " << (double) clip[song::ids::offset] << " s" << std::endl;

                return ok;
            },
            20000 });

        steps.push_back ({ "Recording: the take holds exactly what went in and lines up to the sample with what was playing - host's copy",
            {},
            [this]
            {
                auto file = host.getAssetStore().getFile (takeHash);
                double length = 0.0;
                const float start = peakOf (file, 0.0, 0.02, &length);
                const float first = peakOf (file, 0.1, 0.9);
                const float second = peakOf (file, 1.1, 1.9);
                std::cout << "    length " << length << " s, peak in first 20 ms " << start << ", first second "
                          << first << ", second second " << second << std::endl;

                // Alignment: which input sample is the take's first one? (match the sine's phase)
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
                juce::int64 firstSample = -1;

                if (reader != nullptr)
                {
                    juce::AudioBuffer<float> b (1, 256);
                    reader->read (&b, 0, 256, 0, true, false);
                    double bestError = 1.0e9;

                    for (int k = 0; k < 4096; ++k)
                    {
                        double err = 0.0;

                        for (int j = 0; j < 256; ++j)
                            err += std::abs (b.getSample (0, j) - 0.5 * std::sin (juce::MathConstants<double>::twoPi * 437.31
                                                                                   * (double) (k + j) / SimulatedSoundCard::sampleRate));

                        if (err < bestError)
                        {
                            bestError = err;
                            firstSample = k;
                        }
                    }
                }

                auto clip = clipOfChannel (H(), "Vocals take 1");
                const auto expected = fedAtTakeStart + (juce::int64) std::llround ((double) clip[song::ids::offset] * SimulatedSoundCard::sampleRate);
                std::cout << "    the take starts with input sample " << firstSample << "; the song was at beat 8 at input sample "
                          << expected << " -> " << (firstSample == expected ? "lined up exactly" : "OFF") << std::endl;

                return std::abs (length - 2.0) < 0.03 && start > 0.4f
                    && std::abs (first - 0.5f) < 0.03f && std::abs (second - 0.25f) < 0.03f
                    && firstSample == expected;
            } });

        steps.push_back ({ "Recording with a 1-bar count-in: the interface runs on its own; peer 2 presses Rec at beat 16 -> the count-in plays first",
            [this]
            {
                peer2.setMetronome (false);
                peer2.setCountInBars (1);
                soundCard->startFeeding (0.5f, P2());   // like a real interface: blocks keep coming
                juce::Thread::sleep (100);
                recordStarted = peer2.startRecording (timeOfBeat (P2(), 16.0));
            },
            [this]
            {
                return recordStarted && peer2.isRecording() && soundCard->lastPosition() >= 0.0
                    && soundCard->lastPosition() < timeOfBeat (P2(), 16.0 - 3.9);
            },
            8000 });

        steps.push_back ({ "Count-in: after the count-in and 1 s of singing, peer 2 stops -> 'Vocals take 2' starts exactly at beat 16",
            {},
            [this]
            {
                if (fedAtTake2Start < 0)
                {
                    if (soundCard->lastPosition() < timeOfBeat (P2(), 16.0) + 1.0)
                        return false;   // still counting in / singing

                    fedAtTake2Start = soundCard->inputSampleAt (timeOfBeat (P2(), 16.0));
                    peer2.setPlaying (false, timeOfBeat (P2(), 16.0));
                    return false;
                }

                auto clip = clipOfChannel (P2(), "Vocals take 2");

                if (clip.isValid())
                    soundCard->stopFeeding();

                return clip.isValid() && std::abs ((double) clip[song::ids::start] - 16.0) < 0.01
                    && (double) clip[song::ids::duration] > 0.9
                    && hasVerified (host, clip[song::ids::asset].toString()) && hashesEqual();
            },
            30000 });

        steps.push_back ({ "Count-in: take 2 lines up to the sample with what was playing (host's copy)",
            {},
            [this]
            {
                auto clip = clipOfChannel (H(), "Vocals take 2");
                auto file = host.getAssetStore().getFile (clip[song::ids::asset].toString());
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
                const auto expected = fedAtTake2Start + (juce::int64) std::llround ((double) clip[song::ids::offset] * SimulatedSoundCard::sampleRate);
                juce::int64 firstSample = -1;

                if (reader != nullptr)
                {
                    juce::AudioBuffer<float> b (1, 256);
                    reader->read (&b, 0, 256, 0, true, false);
                    double bestError = 1.0e9;

                    for (juce::int64 k = expected - 4096; k < expected + 4096; ++k)
                    {
                        double err = 0.0;

                        for (int j = 0; j < 256; ++j)
                            err += std::abs (b.getSample (0, j) - 0.5 * std::sin (juce::MathConstants<double>::twoPi * 437.31
                                                                                   * (double) (k + j) / SimulatedSoundCard::sampleRate));

                        if (err < bestError)
                        {
                            bestError = err;
                            firstSample = k;
                        }
                    }
                }

                std::cout << "    with count-in: the take starts with input sample " << firstSample << "; the song was at beat 16 at input sample "
                          << expected << " -> " << (firstSample == expected ? "lined up exactly" : "OFF") << std::endl;
                peer2.setCountInBars (0);
                return firstSample == expected;
            } });

        // Punch in / out (like FL): only the range is kept; recording stops by itself at the punch-out.
        steps.push_back ({ "Punch in/out: range beats 24-28, 1 bar pre-roll; peer 2 presses Rec -> the song starts about a bar early (no click), recording",
            [this]
            {
                Recorder::Punch punch;
                punch.on = true;
                punch.inBeat = 24.0;
                punch.outBeat = 28.0;
                punch.preRollBars = 1;
                peer2.getRecorder().setPunch (punch);
                soundCard->startFeeding (0.5f, P2());
                juce::Thread::sleep (100);
                recordStarted = peer2.startRecording (timeOfBeat (P2(), 0.0));   // (the start marker doesn't count with punch on)
            },
            [this]
            {
                const double pos = soundCard->lastPosition();
                return recordStarted && peer2.isRecording() && pos >= timeOfBeat (P2(), 19.0) && pos < timeOfBeat (P2(), 23.0);
            },
            8000 });

        steps.push_back ({ "Punch: past the punch-out recording stops by itself while the song plays on; 'Vocals take 3' covers exactly beats 24-28",
            {},
            [this]
            {
                const double pos = soundCard->lastPosition();

                if (fedAtTake3Start < 0)
                {
                    if (pos < timeOfBeat (P2(), 24.0) + 0.3)
                        return false;

                    fedAtTake3Start = soundCard->inputSampleAt (timeOfBeat (P2(), 24.0));
                    return false;
                }

                if (! punchStoppedWhilePlaying)
                {
                    if (pos < timeOfBeat (P2(), 28.0) + 0.4)
                        return false;

                    punchStoppedWhilePlaying = ! peer2.isRecording() && P2().getTransport().isPlaying();
                    std::cout << "    at beat " << P2().tempoSequence.toBeats (te::TimePosition::fromSeconds (pos)).inBeats()
                              << ": recording " << (peer2.isRecording() ? "STILL ON" : "stopped") << ", song "
                              << (P2().getTransport().isPlaying() ? "playing on" : "STOPPED") << std::endl;

                    if (! punchStoppedWhilePlaying)
                        return false;

                    peer2.setPlaying (false, timeOfBeat (P2(), 0.0));
                }

                auto clip = clipOfChannel (P2(), "Vocals take 3");

                if (! clip.isValid())
                    return false;

                soundCard->stopFeeding();
                const double expectedLength = timeOfBeat (P2(), 28.0) - timeOfBeat (P2(), 24.0);
                std::cout << "    take 3: start beat " << (double) clip[song::ids::start] << ", " << (double) clip[song::ids::duration]
                          << " s (punch range " << expectedLength << " s), offset " << (double) clip[song::ids::offset] << " s" << std::endl;

                return std::abs ((double) clip[song::ids::start] - 24.0) < 0.01
                    && std::abs ((double) clip[song::ids::duration] - expectedLength) < 0.01
                    && hasVerified (host, clip[song::ids::asset].toString()) && hashesEqual();
            },
            30000 });

        steps.push_back ({ "Punch: take 3 lines up to the sample with what was playing at the punch-in (host's copy)",
            {},
            [this]
            {
                auto clip = clipOfChannel (H(), "Vocals take 3");
                auto file = host.getAssetStore().getFile (clip[song::ids::asset].toString());
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));

                // The file sample the clip starts on (its offset) must be the input sample
                // that went in while the song played the punch-in.
                const auto offsetSamples = (juce::int64) std::llround ((double) clip[song::ids::offset] * SimulatedSoundCard::sampleRate);
                juce::int64 found = -1;

                if (reader != nullptr)
                {
                    juce::AudioBuffer<float> b (1, 256);
                    reader->read (&b, 0, 256, offsetSamples, true, false);
                    double bestError = 1.0e9;

                    for (juce::int64 k = fedAtTake3Start - 4096; k < fedAtTake3Start + 4096; ++k)
                    {
                        double err = 0.0;

                        for (int j = 0; j < 256; ++j)
                            err += std::abs (b.getSample (0, j) - 0.5 * std::sin (juce::MathConstants<double>::twoPi * 437.31
                                                                                   * (double) (k + j) / SimulatedSoundCard::sampleRate));

                        if (err < bestError)
                        {
                            bestError = err;
                            found = k;
                        }
                    }
                }

                std::cout << "    the clip starts on input sample " << found << "; the song was at the punch-in at input sample "
                          << fedAtTake3Start << " -> " << (found == fedAtTake3Start ? "lined up exactly" : "OFF") << std::endl;
                peer2.getRecorder().setPunch ({});
                return found == fedAtTake3Start;
            } });

        #include "RecorderTests.inl"
        steps.push_back ({ "Silent returns preserve tails, clock phase and wake-up transients", {}, [] { return quiet::testReturns(); } });
        steps.push_back ({ "2.7 loop takes: mono capture keeps three complete passes and a partial one",
            [this]
            {
                Recorder::Punch p;
                p.inBeat = 4;
                p.outBeat = 36;
                peer2.setCountInBars (0);
                auto& rec = peer2.getRecorder();
                rec.setPunch (p);
                rec.setLoopEnabled (true);
                recordStarted = peer2.startRecording (0.0);
            },
            [this] { return recordStarted && peer2.isRecording(); }, 5000 });

        steps.push_back ({ "2.7 loop takes: first pass plays, all passes arrive as a single verified asset",
            [this]
            {
                auto& transport = P2().getTransport();
                const auto from = timeOfBeat (P2(), 4);
                const auto period = timeOfBeat (P2(), 36) - from;
                soundCard->feed (3.5 * period, 0.42f);
                auto* ctx = transport.getCurrentPlaybackContext();
                recordStarted = ctx != nullptr && ctx->isLooping()
                       && std::abs (ctx->getPosition().inSeconds() - from - period * 0.5) < 0.1
                       && std::abs (ctx->getUnloopedPosition().inSeconds() - from - period * 3.5) < 0.1;
                peer2.setPlaying (false, from);
                peer2.getRecorder().setPunch ({});
            },
            [this]
            {
                soundCard->feed (0.01, 0.0f);
                for (auto clip : song::getClips (P2()))
                {
                    if (! clip.hasProperty ("compGroup"))
                        continue;
                    vocal::Group g;
                    if (! g.load (P2(), clip["compGroup"].toString()))
                        return false;
                    return recordStarted && g.count() == 4 && g.length (3) < g.period && g.length (3) > g.period / 3
                        && hasVerified (host, g.hash) && hasVerified (peer1, g.hash) && hashesEqual();
                }
                return false;
            }, 60000 });

        steps.push_back ({ "2.7 loop takes: reference tone stays sample-continuous across all three boundaries",
            {},
            [this]
            {
                vocal::Group g;
                for (auto clip : song::getClips (H()))
                    if (clip.hasProperty ("compGroup") && g.load (H(), clip["compGroup"].toString()))
                        break;
                if (g.count() != 4)
                    return false;
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (host.getAssetStore().getFile (g.hash)));
                if (reader == nullptr || reader->lengthInSamples != g.first + g.samples)
                    return false;
                // The input is a sine at 437.31 Hz. A repeated or dropped sample breaks
                // its recurrence, regardless of the initial phase or the input latency.
                const double factor = 2.0 * std::cos (juce::MathConstants<double>::twoPi * 437.31 / g.rate);
                juce::AudioBuffer<float> block (1, 512);
                for (int pass = 1; pass < 4; ++pass)
                {
                    if (! reader->read (&block, 0, 512, g.offset (pass) - 256, true, false)
                        || block.getMagnitude (0, 0, 512) < 0.3f)
                        return false;
                    auto* data = block.getReadPointer (0);
                    for (int i = 1; i < 511; ++i)
                        if (std::abs (data[i - 1] + data[i + 1] - factor * data[i]) > 0.0002)
                            return false;
                }
                return true;
            }, 5000 });

        steps.push_back ({ "2.7 loop takes: choose pass two then pass three and verify on all peers",
            [this]
            {
                for (auto clip : song::getClips (P2()))
                    if (clip.hasProperty ("compGroup"))
                    {
                        vocal::Group g;
                        recordStarted = g.load (P2(), clip["compGroup"].toString())
                                     && g.choose (P2(), 1, 0, g.period / 2, 0.005)
                                     && g.choose (P2(), 2, g.period / 2, g.period, 0.005);
                        break;
                    }
            },
            [this]
            {
                return recordStarted && hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    for (auto clip : song::getClips (e))
                        if (clip.hasProperty ("compGroup"))
                        {
                            vocal::Group g;
                            return g.load (e, clip["compGroup"].toString()) && g.clips.size() == 2
                                && (int) g.clips[0]["compPass"] == 1 && (int) g.clips[1]["compPass"] == 2
                                && song::getClipFadeIn (g.clips[1]) > 0;
                        }
                    return false;
                });
            }, 15000 });

        steps.push_back ({ "2.7 loop takes: Undo last phrase retains first choice and source",
            [this] { P2().undo(); },
            [this]
            {
                for (auto clip : song::getClips (P2()))
                    if (clip.hasProperty ("compGroup"))
                    {
                        vocal::Group g;
                        return g.load (P2(), clip["compGroup"].toString()) && g.clips.size() == 2
                            && (int) g.clips[0]["compPass"] == 1 && (int) g.clips[1]["compPass"] == 0
                            && hasVerified (peer2, g.hash) && hashesEqual();
                    }
                return false;
            }, 15000 });

        steps.push_back ({ "Recording: Disarm all disarms (the input stays), Arm all arms again; monitoring off and on; nothing shared changes",
            [this]
            {
                auto& rec = peer2.getRecorder();
                rec.disarmAll();
                disarmCheck = rec.getNumArmed() == 0 && rec.getDisarmedWithInput().size() == 1
                              && rec.getInputFor (vocalsID).isNotEmpty();
                rec.setMonitoring (false);
                rec.setMonitoring (true);
                rec.armAllWithInput();
                disarmCheck = disarmCheck && rec.getNumArmed() == 1 && rec.isArmed (vocalsID);
            },
            [this] { return disarmCheck && hashesEqual(); } });

        steps.push_back ({ "Host deletes the Snare channel -> gone everywhere, its notes too",
            [this]
            {
                auto* snare = ch (H(), "Snare");
                deletedChannelID = song::getChannelID (*snare);
                H().getUndoManager().beginNewTransaction();
                song::setStep (H(), pat (H(), "Pattern 1"), *snare, 4, true);
                H().getUndoManager().beginNewTransaction();
                song::removeChannel (H(), *snare);
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e)
                {
                    return ch (e, "Snare") == nullptr && song::getNotes (pat (e, "Pattern 1"), deletedChannelID).isEmpty();
                }) && hashesEqual();
            },
            8000, 1600 });

        steps.push_back ({ "Host presses Undo -> the Snare channel and its step come back everywhere",
            [this] { H().undo(); },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return hasStep (e, "Pattern 1", "Snare", 4); }) && hashesEqual();
            },
            8000, 1600 });

        steps.push_back ({ "Peer 1 leaves (and loses its audio files); host keeps editing with peer 2",
            [this]
            {
                peer1.leave();
                peer1.setAssetFolder (testRoot.getChildFile ("peer1-new-pc-assets"));   // like a different PC
                song::setStep (H(), pat (H(), "Pattern 1"), *ch (H(), "Hat"), 15, true);
            },
            [this] { return hasStep (P2(), "Pattern 1", "Hat", 15) && host.getNumConnectedPeers() == 1; },
            8000, 1600 });

        steps.push_back ({ "People: host and peer 2 see that peer 1 left (list and chat)",
            {},
            [this]
            {
                return peopleNames (host).size() == 2 && peopleNames (peer2).size() == 2
                    && ! peopleNames (peer2).contains ("peer1")
                    && chatCount (host, "peer1 left") == 1 && chatCount (peer2, "peer1 left") == 1;
            } });

        steps.push_back ({ "Meanwhile peer 2 listens along with the host, who plays the song -> peer 2 plays it too",
            [this] { shareError = peer2.joinShare ("0"); host.setPlaying (true, 0.0); },
            [this] { return shareError.isEmpty() && peer2.isFollowingShare() && P2().getTransport().isPlaying(); } });

        steps.push_back ({ "Peer 1 rejoins and gets the latest song -> its own playback (nobody is pulled into anyone's), then listens along with the host",
            [this] { peer1.join ("127.0.0.1", port); },
            [this]
            {
                if (! (allJoined() && hashesEqual() && hasStep (P1(), "Pattern 1", "Hat", 15)))
                    return false;

                if (! rejoinedAlone)
                {
                    rejoinedAlone = ! peer1.isFollowingShare() && ! P1().getTransport().isPlaying();
                    return false;
                }

                // (Asked again until it takes: the list of people can reach a rejoiner a moment
                // after the song does, and until then there is nobody to listen along with.)
                if (! peer1.isFollowingShare())
                {
                    const auto refused = peer1.joinShare ("0");

                    if (refused.isNotEmpty() && refused != rejoinRefusal)
                        std::cout << "    not yet: " << refused << std::endl;

                    rejoinRefusal = refused;
                    return false;
                }

                return peer1.isFollowingShare() && P1().getTransport().isPlaying() && peer1.isSongMode();
            },
            20000 });

        steps.push_back ({ "People: peer 1 is back in everyone's list and got the earlier chat",
            {},
            [this]
            {
                return peopleNames (host).size() == 3 && peopleNames (peer2).contains ("peer1")
                    && chatCount (peer1, "hello from peer 2") == 1 && chatCount (peer2, "peer1 joined") >= 2;
            } });

        steps.push_back ({ "Audio: the rejoined peer (no files) receives every audio file in the song",
            {},
            [this]
            {
                for (auto& h : song::getAssetHashes (P1()))
                    if (! hasVerified (peer1, h))
                        return false;

                return hasVerified (peer1, toneHash) && hasVerified (peer1, bigHash) && compiledEqualEverywhere();
            },
            40000 });

        steps.push_back ({ "The host stops; peers 1 and 2 leave its playback -> nobody plays or follows any more",
            [this] { host.setPlaying (false, 0.0); peer1.leaveShare(); peer2.leaveShare(); },
            [this]
            {
                return ! peer1.isFollowingShare() && ! peer2.isFollowingShare()
                    && ! H().getTransport().isPlaying() && ! P1().getTransport().isPlaying() && ! P2().getTransport().isPlaying();
            } });

        //==============================================================================
        // Browser: split by channel, deleting audio from the project
        steps.push_back ({ "Browser: host makes pattern 'Beat' (Kick + Hat) and places it twice (bar 11, lane 7 and bar 13, lane 9)",
            [this]
            {
                for (auto* sess : { &host, &peer1, &peer2 })
                    sess->setSongMode (true);

                auto beat = song::addPattern (H(), "Beat", 1);

                for (int step : { 0, 4, 8, 12 })
                    song::setStep (H(), beat, *ch (H(), "Kick"), step, true);

                for (int step : { 2, 6, 10, 14 })
                    song::setStep (H(), beat, *ch (H(), "Hat"), step, true);

                song::addClip (H(), beat[song::ids::sid].toString(), 6, 40.0);
                auto second = song::addClip (H(), beat[song::ids::sid].toString(), 8, 48.0);
                second.setProperty (song::ids::length, 2.0, &H().getUndoManager());   // a shortened placement
            },
            [this]
            {
                return everywhere ([] (te::Edit& e) { return pat (e, "Beat").isValid(); })
                    && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "Browser: peer 1 splits 'Beat' by channel -> 'Beat - Kick' + 'Beat - Hat' everywhere, the song plays the same notes",
            [this]
            {
                if (auto* c = host.getCompiler())
                    c->compileNow();

                compiledBeforeSplit = allCompiled (host);
                P1().getUndoManager().beginNewTransaction();
                auto parts = song::splitPatternByChannel (P1(), pat (P1(), "Beat"));
                std::cout << "    split into " << parts.size() << " patterns" << std::endl;
            },
            [this]
            {
                const bool structure = everywhere ([] (te::Edit& e)
                {
                    auto kick = pat (e, "Beat - Kick"), hat = pat (e, "Beat - Hat");
                    int kickClips = 0, hatClips = 0;

                    for (auto& c : song::getClips (e))
                    {
                        if (c[song::ids::pattern].toString() == kick[song::ids::sid].toString())  ++kickClips;
                        if (c[song::ids::pattern].toString() == hat[song::ids::sid].toString())   ++hatClips;
                    }

                    // Each placement: Kick and Hat parts at the same time, on different tracks.
                    bool separateTracks = true;

                    for (auto& k : song::getClips (e))
                    {
                        if (k[song::ids::pattern].toString() != kick[song::ids::sid].toString())
                            continue;

                        bool found = false;

                        for (auto& h : song::getClips (e))
                            if (h[song::ids::pattern].toString() == hat[song::ids::sid].toString()
                                 && (double) h[song::ids::start] == (double) k[song::ids::start]
                                 && (int) h[song::ids::lane] != (int) k[song::ids::lane])
                                found = true;

                        separateTracks = separateTracks && found;
                    }

                    return ! pat (e, "Beat").isValid() && kick.isValid() && hat.isValid()
                        && song::getNotes (kick, song::getChannelID (*ch (e, "Kick"))).size() == 4
                        && song::getNotes (hat, song::getChannelID (*ch (e, "Hat"))).size() == 4
                        && kickClips == 2 && hatClips == 2 && separateTracks;
                });

                if (! structure || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (auto* c = host.getCompiler())
                    c->compileNow();

                const auto after = allCompiled (host);
                std::cout << "    notes the song plays: " << compiledBeforeSplit.size() << " before, " << after.size()
                          << " after, identical: " << (after == compiledBeforeSplit ? "yes" : "NO") << std::endl;
                return after == compiledBeforeSplit && ! compiledBeforeSplit.isEmpty();
            },
            8000, 600 });

        steps.push_back ({ "Browser: peer 2 drags the unused 'voice' file back in -> a new 'voice' channel and clip everywhere",
            [this]
            {
                if (auto* channel = song::findOrCreateChannelForAsset (P2(), voiceHash))
                    song::placeAudioChannel (P2(), *channel, 10, 60.0);
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e) { return ch (e, "voice") != nullptr && audioClipOf (e, voiceHash).isValid(); })
                    && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "Browser: host deletes 'voice' and 'tone' from the project -> clips, channels and files gone everywhere",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::removeAsset (H(), voiceHash);
                song::removeAsset (H(), toneHash);
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e)
                {
                    const auto hashes = song::getAssetHashes (e);
                    return ch (e, "voice") == nullptr && ch (e, "tone") == nullptr
                        && ! audioClipOf (e, voiceHash).isValid() && ! audioClipOf (e, toneHash).isValid()
                        && ! hashes.contains (voiceHash) && ! hashes.contains (toneHash)
                        && hashes.contains (bigHash);
                })
                && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        //==============================================================================
        // Song files
        steps.push_back ({ "Song file: host names the song and saves it -> a project folder: the song, Audio\\ and Takes\\ with readable names",
            [this]
            {
                song::setTitle (H(), "test song");
                projectFile = appdata::projectSongFile (testRoot.getChildFile ("Projects").getChildFile ("test song.cotosong"));
                host.saveProject (projectFile, true, [this] (project::SaveResult r) { saveResult = r; saveDone = true; });
            },
            [this]
            {
                if (! saveDone)
                    return false;

                const auto folder = projectFile.getParentDirectory();
                juce::StringArray audioFiles, takeFiles;

                for (auto& f : folder.getChildFile ("Audio").findChildFiles (juce::File::findFiles, false))  audioFiles.add (f.getFileName());
                for (auto& f : folder.getChildFile ("Takes").findChildFiles (juce::File::findFiles, false))  takeFiles.add (f.getFileName());

                audioFiles.sort (true);
                takeFiles.sort (true);
                std::cout << "    " << (saveResult.ok() ? "saved " + juce::File::descriptionOfSizeInBytes (saveResult.bytes)
                                                          + " in " + folder.getFileName() + ", " + juce::String (saveResult.audioIncluded) + " audio files"
                                                        : "error: " + saveResult.error) << std::endl;
                std::cout << "    Audio: " << audioFiles.joinIntoString (", ") << "  |  Takes: " << takeFiles.joinIntoString (", ") << std::endl;

                return saveResult.ok() && projectFile.existsAsFile() && folder.getFileName() == "test song"
                    && saveResult.audioMissing == 0
                    && saveResult.audioIncluded == song::getAssetHashes (H()).size()
                    && audioFiles.size() + takeFiles.size() == saveResult.audioIncluded
                    && takeFiles.contains ("Vocals take 1.flac") && audioFiles.contains ("big.flac")
                    && hashesEqual();
            },
            30000, 600 });

        steps.push_back ({ "Song file: saving again copies no audio twice",
            [this]
            {
                saveDone = false;
                host.saveProject (projectFile, true, [this] (project::SaveResult r) { saveResult = r; saveDone = true; });
            },
            [this]
            {
                if (! saveDone)
                    return false;

                const int files = projectFile.getParentDirectory().getChildFile ("Audio").getNumberOfChildFiles (juce::File::findFiles)
                                + projectFile.getParentDirectory().getChildFile ("Takes").getNumberOfChildFiles (juce::File::findFiles);
                std::cout << "    new audio files written: " << saveResult.audioWritten << ", files in the folder: " << files << std::endl;
                return saveResult.ok() && saveResult.audioWritten == 0 && files == saveResult.audioIncluded;
            },
            30000 });

        steps.push_back ({ "Song file: a 4th PC (alone, empty audio folder) opens it -> identical song, audio restored and checked, same notes",
            [this]
            {
                fourth.peerName = "fourth";
                fourth.setAssetFolder (testRoot.getChildFile ("fourth-assets"));
                fourth.openProject (projectFile, [this] (juce::String error) { openError = error; openDone = true; });
            },
            [this]
            {
                if (! openDone || fourth.getEdit() == nullptr)
                    return false;

                if (openError.isNotEmpty())
                {
                    std::cout << "    error: " << openError << std::endl;
                    return false;
                }

                for (auto& h : song::getAssetHashes (*fourth.getEdit()))
                    if (! hasVerified (fourth, h))
                        return false;

                fourth.setSongMode (host.isSongMode());

                if (auto* c = fourth.getCompiler())     c->compileNow();
                if (auto* c = host.getCompiler())       c->compileNow();

                const bool sameSong = fourth.getSync()->computeHash() == host.getSync()->computeHash();
                const bool sameNotes = allCompiled (fourth) == allCompiled (host);
                std::cout << "    same song: " << (sameSong ? "yes" : "NO") << ", same notes: " << (sameNotes ? "yes" : "NO")
                          << ", title: " << song::getTitle (*fourth.getEdit()) << std::endl;
                return sameSong && sameNotes && song::getTitle (*fourth.getEdit()) == "test song";
            },
            30000 });

        // Templates: a song to start new ones from, with this PC's recording inputs.
        steps.push_back ({ "Template: the 4th PC gives insert 'Vocals' an input and saves the song as a template (folder + Inputs.txt)",
            [this]
            {
                auto* vocals = insert (*fourth.getEdit(), "Vocals");
                templateVocalsID = vocals != nullptr ? vocals->itemID.toString() : juce::String();
                fourth.getRecorder().setInputFor (templateVocalsID, "test-mic");
                templateChoices = fourth.getRecorder().saveChoices (true);
                templateFile = testRoot.getChildFile ("Templates").getChildFile ("Recording").getChildFile ("Recording.cotosong");
                saveDone = false;
                fourth.saveProject (templateFile, true, [this] (project::SaveResult r)
                {
                    saveResult = r;
                    templateFile.getSiblingFile ("Inputs.txt").replaceWithText (templateChoices);
                    saveDone = true;
                });
            },
            [this]
            {
                return saveDone && saveResult.ok() && templateFile.existsAsFile()
                    && templateFile.getSiblingFile ("Inputs.txt").loadFileAsString().contains ("test-mic")
                    && templateChoices.contains ("Vocals");
            },
            30000 });

        steps.push_back ({ "Template: a new empty song forgets the input (no 'Vocals' insert); a new song from the template is the same song, 'Untitled', input back",
            [this]
            {
                fourth.newProject();
                emptySongHadInput = fourth.getRecorder().getInputFor (templateVocalsID).isNotEmpty();
                openDone = false;
                fourth.openProject (templateFile, [this] (juce::String error)
                {
                    openError = error;
                    fourth.getRecorder().restoreChoices (templateFile.getSiblingFile ("Inputs.txt").loadFileAsString());
                    openDone = true;
                }, "Untitled");
            },
            [this]
            {
                if (! openDone || fourth.getEdit() == nullptr)
                    return false;

                auto& e = *fourth.getEdit();
                auto* vocals = insert (e, "Vocals");
                const bool sameParts = song::getChannels (e).size() == song::getChannels (H()).size()
                                    && song::getInserts (e).size() == song::getInserts (H()).size()
                                    && song::getPatterns (e).size() == song::getPatterns (H()).size();
                std::cout << "    title \"" << song::getTitle (e) << "\", same channels/inserts/patterns as the song: " << (sameParts ? "yes" : "NO")
                          << ", empty song had the input: " << (emptySongHadInput ? "YES" : "no")
                          << ", input back on 'Vocals': " << fourth.getRecorder().getInputFor (templateVocalsID) << std::endl;

                return openError.isEmpty() && ! emptySongHadInput && sameParts && song::getTitle (e) == "Untitled"
                    && vocals != nullptr && vocals->itemID.toString() == templateVocalsID
                    && fourth.getRecorder().getInputFor (templateVocalsID) == "test-mic" && fourth.getRecorder().isArmed (templateVocalsID);
            },
            30000 });

        steps.push_back ({ "FL template import: an .flp's inserts, routing, sends, faders, effects (VST3 with its saved settings), tempo and track names",
            [this]
            {
                // The test plugin's VST3 state with its knob at 0.3: what FL would have saved.
                juce::PluginDescription gainDesc;
                juce::MemoryBlock component, controller;

                if (pluginFile.exists())
                {
                    juce::VST3PluginFormat format;
                    juce::OwnedArray<juce::PluginDescription> found;
                    format.findAllTypesForFile (found, pluginFile.getFullPathName());

                    if (! found.isEmpty())
                    {
                        gainDesc = *found[0];
                        engine.getPluginManager().knownPluginList.addType (gainDesc);
                        juce::String error;

                        if (auto instance = format.createInstanceFromDescription (gainDesc, 44100.0, 512, error))
                        {
                            instance->getParameters()[0]->setValue (0.3f);
                            juce::MemoryBlock state;
                            instance->getStateInformation (state);

                            if (auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()))
                            {
                                if (auto* c = xml->getChildByName ("IComponent"))     component.fromBase64Encoding (c->getAllSubText());
                                if (auto* c = xml->getChildByName ("IEditController")) controller.fromBase64Encoding (c->getAllSubText());
                            }
                        }
                    }
                }

                const bool havePlugin = component.getSize() > 0;

                // master; 1 "Vocals" -> 2 "Bus" (main route) + 4 "FX" (closed send);
                // 2 "Bus" -> master at FL's 16000 (+5.6 dB); 3 unnamed, empty, plain: not used; 4 "FX" -> master.
                FlpWriter w;
                auto version = FlpWriter::text8 ("26.1.5.0");
                version.append ("\0", 1);
                w.dataEvent (199, version);
                w.dwordEvent (156, 140000);
                w.byteEvent (17, 4);
                w.byteEvent (18, 4);

                for (auto [track, name] : { std::pair<int, const char*> { 1, "GRABAR VOCALES" }, { 3, "CHORUS 1" } })
                {
                    juce::MemoryBlock info (70, true);
                    info.copyFrom (&track, 0, 4);

                    // Track colours (R, G, B, 0): track 1 keeps FL's default grey, track 3 is pink.
                    const juce::uint8 grey[] = { 0x48, 0x51, 0x56, 0 }, pink[] = { 200, 40, 90, 0 };
                    info.copyFrom (track == 1 ? grey : pink, 4, 4);
                    w.dataEvent (238, info);
                    w.textEvent (239, name);
                }

                // A channel (its plugin must not end up in the master's slots).
                w.textEvent (201, "Fruity Wrapper");
                w.dataEvent (212, juce::MemoryBlock (52, true));

                auto slot = [&w] (int number) { w.wordEvent (98, number); };
                auto header = [&w] (const juce::String& name)
                {
                    if (name.isNotEmpty())
                        w.textEvent (204, name);
                    w.dataEvent (236, juce::MemoryBlock (12, true));
                };
                auto routing = [&w] (std::initializer_list<int> to)
                {
                    juce::MemoryBlock r (8, true);
                    for (auto t : to)
                        r[(size_t) t] = 1;
                    w.dataEvent (235, r);
                };

                header ("The Master");
                w.textEvent (201, "Fruity Limiter");  slot (0);
                for (int i = 1; i < 10; ++i) slot (i);
                routing ({});

                header ("Vocals");
                {
                    juce::MemoryOutputStream wrapper, state;
                    wrapper.writeInt (12);
                    juce::MemoryBlock kind (4, true);  kind[0] = 7;
                    FlpWriter::record (wrapper, 50, kind);
                    FlpWriter::record (wrapper, 54, FlpWriter::text8 (gainDesc.name.isNotEmpty() ? gainDesc.name : juce::String ("SyncTestGain")));
                    FlpWriter::record (wrapper, 55, FlpWriter::text8 (pluginFile.getFullPathName()));
                    FlpWriter::record (wrapper, 56, FlpWriter::text8 ("SyncTest contributors"));
                    state.writeRepeatedByte (0, 80);
                    FlpWriter::record (state, 3, component);
                    FlpWriter::record (state, 2, controller);
                    FlpWriter::record (wrapper, 53, state.getMemoryBlock());

                    w.textEvent (201, "Fruity Wrapper");
                    w.dataEvent (212, juce::MemoryBlock (52, true));
                    w.textEvent (203, "my gain");
                    w.dataEvent (213, wrapper.getMemoryBlock());
                    slot (0);
                }
                {
                    // The same plugin renamed "brighter" inside a "WaveShell": only its VST3 class ID can
                    // find it (like a renamed Waves plugin). A JUCE plugin's class: 0xABCDEF01 0x9182FAEB
                    // <maker code> <plugin code>, laid out in memory the way this platform does it.
                    const juce::uint32 words[4] = { 0xABCDEF01u, 0x9182FAEBu, 0x53796E74u /* Synt */, 0x5374476Eu /* StGn */ };
                    juce::MemoryBlock cid (16, true);
                    auto* b = (juce::uint8*) cid.getData();
                    auto bigEndian = [b] (int at, juce::uint32 v) { for (int i = 0; i < 4; ++i) b[at + i] = (juce::uint8) (v >> (24 - 8 * i)); };
                   #if JUCE_WINDOWS
                    for (int i = 0; i < 4; ++i) b[i] = (juce::uint8) (words[0] >> (8 * i));                // COM layout
                    b[4] = (juce::uint8) (words[1] >> 16);  b[5] = (juce::uint8) (words[1] >> 24);
                    b[6] = (juce::uint8) words[1];          b[7] = (juce::uint8) (words[1] >> 8);
                   #else
                    bigEndian (0, words[0]);
                    bigEndian (4, words[1]);
                   #endif
                    bigEndian (8, words[2]);
                    bigEndian (12, words[3]);

                    juce::MemoryOutputStream wrapper, state;
                    wrapper.writeInt (12);
                    juce::MemoryBlock kind (4, true);  kind[0] = 7;
                    FlpWriter::record (wrapper, 50, kind);
                    FlpWriter::record (wrapper, 52, cid);
                    FlpWriter::record (wrapper, 54, FlpWriter::text8 ("WaveShell1-VST3 99.0_x64"));
                    FlpWriter::record (wrapper, 55, FlpWriter::text8 ("C:\\Program Files\\Common Files\\VST3\\WaveShell1-VST3 99.0_x64.vst3"));
                    state.writeRepeatedByte (0, 80);
                    FlpWriter::record (state, 3, component);
                    FlpWriter::record (wrapper, 53, state.getMemoryBlock());

                    w.textEvent (201, "Fruity Wrapper");
                    w.textEvent (203, "brighter");
                    w.dataEvent (213, wrapper.getMemoryBlock());
                    slot (1);
                }
                w.textEvent (201, "Fruity Parametric EQ 2");  slot (2);
                w.textEvent (201, "Fruity Reeverb 2");        slot (3);
                for (int i = 4; i < 10; ++i) slot (i);
                routing ({ 2, 4 });

                header ("Bus");   for (int i = 0; i < 10; ++i) slot (i);  routing ({ 0 });
                header ({});      for (int i = 0; i < 10; ++i) slot (i);  routing ({ 0 });
                header ("FX");    for (int i = 0; i < 10; ++i) slot (i);  routing ({ 0 });

                juce::MemoryOutputStream params;
                auto param = [&params] (int what, int kind, int insert, int sub, int value)
                {
                    params.writeInt (0);
                    params.writeByte ((char) what);
                    params.writeByte ((char) kind);
                    params.writeShort ((short) (0x7000 + insert * 64 + sub));
                    params.writeInt (value);
                };
                param (0xc0, 0x1f, 2, 0, 16000);    // Bus fader at FL's maximum
                param (0, 0x1f, 1, 2, 0);           // Vocals slot 2 (the EQ) off
                param (4, 0x20, 1, 0, 0);           // Vocals -> FX closed
                w.dataEvent (225, params.getMemoryBlock());

                // Read it back and build a song from it.
                flimport::Project project;
                const auto error = flimport::parse (w.finish(), project);
                const auto used = project.getUsedInserts();

                auto edit = te::createEmptyEdit (engine, juce::File());
                for (auto* t : te::getAudioTracks (*edit))
                    edit->deleteTrack (t);

                flimport::Options options;
                options.inserts = used;
                const auto report = flimport::apply (*edit, project, options);

                auto* vocals = insert (*edit, "Vocals");
                auto* bus = insert (*edit, "Bus");
                auto* fx = insert (*edit, "FX");
                auto vocalSends = vocals != nullptr ? song::getSendsFrom (*edit, vocals->itemID.toString()) : juce::Array<juce::ValueTree>();
                auto effects = vocals != nullptr ? song::getInsertEffects (*vocals) : juce::Array<te::Plugin*>();
                const float busDb = bus != nullptr ? song::getVolumePlugin (*bus)->getVolumeDb() : -1000.0f;

                auto gainOf = [&effects] (int index)
                {
                    if (auto* ext = dynamic_cast<te::ExternalPlugin*> (effects[index]))
                        if (auto* pi = ext->getAudioPluginInstance())
                            return pi->getParameters()[0]->getValue();

                    return -1.0f;
                };

                const float gain = gainOf (0), gainByClass = gainOf (1);
                // Vocals: [gain, brighter,] the EQ (off, as in FL), then our Reverb for Fruity Reeverb 2.
                const int eqIndex = effects.size() - 2;
                const bool eqOff = effects.size() == (havePlugin ? 4 : 2) && eqIndex >= 0
                                && ! effects[eqIndex]->isEnabled()
                                && effects[eqIndex]->getPluginType() == juce::String (ParametricEQPlugin::xmlTypeName);
                const bool reverbIn = ! effects.isEmpty() && effects.getLast()->isEnabled()
                                && effects.getLast()->getPluginType() == juce::String (ReverbPlugin::xmlTypeName);
                bool limiterOnMaster = false;

                for (auto* mp : edit->getMasterPluginList())
                    limiterOnMaster = limiterOnMaster || dynamic_cast<LimiterPlugin*> (mp) != nullptr;

                std::cout << "    parse: " << (error.isEmpty() ? "ok" : error) << ", " << project.bpm << " BPM, used inserts "
                          << juce::String (used.size()) << ", inserts made " << report.insertsMade
                          << ", Vocals -> " << (vocals != nullptr && bus != nullptr && song::getRoute (*vocals) == bus->itemID.toString() ? "Bus" : "?")
                          << ", sends " << vocalSends.size() << (vocalSends.size() == 1 ? " at " + juce::String (song::getSendLevel (vocalSends[0])) + " dB" : juce::String())
                          << ", Bus fader " << busDb << " dB, gain knob " << gain << " / found by class ID " << gainByClass
                          << " (want 0.3), EQ in and off: " << (eqOff ? "yes" : "NO")
                          << ", our Reverb for Reeverb 2: " << (reverbIn ? "yes" : "NO")
                          << ", our Limiter on the master: " << (limiterOnMaster ? "yes" : "NO")
                          << ", not available: " << report.notAvailable.joinIntoString ("; ")
                          << ", track 1 \"" << song::getLaneName (*edit, 0) << "\", track 3 \"" << song::getLaneName (*edit, 2) << "\""
                          << " colours " << song::getLaneColour (*edit, 0).toString() << " / " << song::getLaneColour (*edit, 2).toString() << std::endl;

                flpCheck = error.isEmpty() && std::abs (project.bpm - 140.0) < 1.0e-6
                        && used == juce::Array<int> { 1, 2, 4 } && report.insertsMade == 3
                        && vocals != nullptr && bus != nullptr && fx != nullptr && song::getInserts (*edit).size() == 3
                        && song::getRoute (*vocals) == bus->itemID.toString() && song::getRoute (*bus).isEmpty()
                        && vocalSends.size() == 1 && vocalSends[0][song::ids::to].toString() == fx->itemID.toString()
                        && std::abs (song::getSendLevel (vocalSends[0]) - song::minSendDb) < 1.0e-6
                        && std::abs (busDb - 5.6f) < 0.05f
                        && eqOff
                        && (! havePlugin || (std::abs (gain - 0.3f) < 1.0e-3f && std::abs (gainByClass - 0.3f) < 1.0e-3f))
                        && (! havePlugin || report.effectsWithSettings == 2)
                        && reverbIn && limiterOnMaster
                        && report.notAvailable.isEmpty()   // Fruity Limiter and Reeverb 2 now have ours
                        && edit->tempoSequence.getTempo (0)->getBpm() == 140.0
                        && song::getLaneName (*edit, 0) == "GRABAR VOCALES" && song::getLaneName (*edit, 2) == "CHORUS 1"
                        && song::getLaneName (*edit, 1).isEmpty()
                        && song::getLaneColour (*edit, 0).isTransparent() && song::getLaneColour (*edit, 2) == juce::Colour (200, 40, 90);
            },
            [this] { return flpCheck; },
            30000 });

        steps.push_back ({ "Playlist track names: the host names track 6 -> every PC shows it",
            [this] { song::setLaneName (H(), 5, "Hook"); },
            [this] { return everywhere ([] (te::Edit& e) { return song::getLaneName (e, 5) == "Hook"; }); } });

        steps.push_back ({ "Playlist track names: clearing the name removes it on every PC",
            [this] { song::setLaneName (H(), 5, {}); },
            [this] { return everywhere ([] (te::Edit& e) { return song::getLaneName (e, 5).isEmpty(); }); } });

        steps.push_back ({ "Playlist tracks: the host colours track 6 and sends its takes to the master -> every PC has both",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::setLaneColour (H(), 5, juce::Colour (0xff3fa2db));
                song::setLaneInsertSetting (H(), 5, song::laneToMaster);
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return song::getLaneColour (e, 5) == juce::Colour (0xff3fa2db) && song::getLaneInsertSetting (e, 5) == song::laneToMaster;
                });
            } });

        steps.push_back ({ "Playlist tracks: clearing the colour and the setting removes the track's entry on every PC",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::setLaneColour (H(), 5, juce::Colours::transparentBlack);
                song::setLaneInsertSetting (H(), 5, {});
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    int entries = 0;

                    for (auto l : song::getModel (e).getChildWithName (song::ids::LANES))
                        if ((int) l[song::ids::lane] == 5)
                            ++entries;

                    return entries == 0 && song::getLaneColour (e, 5).isTransparent();
                });
            } });

        steps.push_back ({ "Takes follow their track: dropped on a track named like an insert (or set to one) they play through it; 'leave as is' keeps it; new takes go to their insert's track",
            [] {},
            [this]
            {
                auto edit = te::createEmptyEdit (engine, juce::File());
                auto* chorus = song::addInsert (*edit, "CHORUS 1");
                auto* verse = song::addInsert (*edit, "VERSO 1");
                auto* vocals = song::addInsert (*edit, "GRABAR VOCALES");

                if (chorus == nullptr || verse == nullptr || vocals == nullptr)
                    return false;

                const auto chorusID = chorus->itemID.toString(), verseID = verse->itemID.toString(), vocalsID = vocals->itemID.toString();
                song::setLaneName (*edit, 1, "GRABAR VOCALES");
                song::setLaneName (*edit, 2, "chorus 1");                 // same name, other case: linked
                song::setLaneInsertSetting (*edit, 3, verseID);           // set by hand
                song::setLaneName (*edit, 4, "VERSO 1");
                song::setLaneInsertSetting (*edit, 4, song::laneKeepsInsert);   // named like one, but told to leave takes alone
                song::setLaneInsertSetting (*edit, 5, song::laneToMaster);

                auto* take = song::addAudioChannel (*edit, "GRABAR VOCALES take 1");
                song::setRoute (*edit, *take, vocalsID);
                auto clip = song::addAudioClip (*edit, "0123456789abcdef0123456789abcdef", song::getChannelID (*take), 0, 0.0, 0.0, 2.0);

                auto routeAfterMoveTo = [&] (int lane)
                {
                    clip.setProperty (song::ids::lane, lane, nullptr);
                    song::routeTakeToLane (*edit, clip);
                    return song::getRoute (*take);
                };

                const auto onChorus = routeAfterMoveTo (2);
                const auto onKeep = routeAfterMoveTo (4);
                const auto onVerse = routeAfterMoveTo (3);
                const auto onPlain = routeAfterMoveTo (8);   // a track with no setting and no matching insert
                const auto onMaster = routeAfterMoveTo (5);

                // A new take recorded through GRABAR VOCALES lands on the free track linked to it (track 2).
                AssetStore::ImportResult r;
                r.hash = "fedcba9876543210fedcba9876543210";
                r.lengthSeconds = 1.0;
                r.sampleRate = 44100.0;
                r.numChannels = 1;
                auto recorded = song::addRecordedTake (*edit, r, vocalsID, 0.0, 0.0, 1.0);
                const int recordedLane = recorded[song::ids::lane];

                std::cout << "    chorus " << (onChorus == chorusID) << ", keep " << (onKeep == chorusID) << ", verse " << (onVerse == verseID)
                          << ", plain track " << (onPlain == verseID) << ", master " << onMaster.isEmpty() << ", new take on track " << (recordedLane + 1) << std::endl;

                // 1.12.1: a duplicated take (same channel) moved to a track going elsewhere gets a
                // channel of its own; the first clip keeps its insert. "Make unique" does it by hand.
                routeAfterMoveTo (3);   // the first clip: VERSO 1
                const auto takeID = song::getChannelID (*take);
                auto dup = song::addAudioClip (*edit, "0123456789abcdef0123456789abcdef", takeID, 3, 8.0, 0.0, 2.0);
                auto same = song::addAudioClip (*edit, "0123456789abcdef0123456789abcdef", takeID, 3, 16.0, 0.0, 2.0);
                same.setProperty (song::ids::lane, 7, nullptr);   // a track linked to nothing: no split
                const bool sameKept = ! song::routeTakeToLane (*edit, same) && same[song::ids::ch].toString() == takeID;
                same.setProperty (song::ids::lane, 3, nullptr);
                dup.setProperty (song::ids::lane, 2, nullptr);
                song::routeTakeToLane (*edit, dup);
                auto* dupChannel = song::findChannel (*edit, dup[song::ids::ch].toString());
                const bool split = dupChannel != nullptr && dupChannel != take && song::getRoute (*dupChannel) == chorusID
                                && song::getRoute (*take) == verseID && dupChannel->getName() == "GRABAR VOCALES take 1 #2"
                                && song::getChannelAsset (*edit, *dupChannel) == "0123456789abcdef0123456789abcdef";
                const bool aloneStays = song::makeAudioClipUnique (*edit, dup) == nullptr;   // already its own
                auto* byHand = song::makeAudioClipUnique (*edit, same);
                const bool madeByHand = byHand != nullptr && byHand->getName() == "GRABAR VOCALES take 1 #3"
                                     && song::getRoute (*byHand) == verseID && song::countClipsOfChannel (*edit, takeID) == 1;
                std::cout << "    duplicate moved: own channel " << split << ", same-insert move kept " << sameKept
                          << ", lone clip left alone " << aloneStays << ", make unique " << madeByHand << std::endl;
                edit = nullptr;
                return onChorus == chorusID && onKeep == chorusID && onVerse == verseID && onPlain == verseID
                    && onMaster.isEmpty() && recordedLane == 1 && split && sameKept && aloneStays && madeByHand;
            } });

        steps.push_back ({ "Scale helper: notes snap to the scale (C major, A minor, C minor pentatonic), off-scale ties go down unless dragging up",
            [this]
            {
                scaleCheck = scales::nearest (0, 0, 61) == 60 && scales::nearest (0, 0, 61, true) == 62     // C# in C major
                          && scales::contains (9, 1, 60) && ! scales::contains (9, 1, 61)                       // A minor: C yes, C# no
                          && scales::nearest (0, 10, 64) == 63 && scales::nearest (0, 10, 64, true) == 65      // E in C minor pentatonic
                          && scales::nearest (0, 0, 64) == 64                                                   // already in the scale
                          && scales::describe (9, 1) == "A minor";
            },
            [this] { return scaleCheck; } });

        steps.push_back ({ "Song file: an older .syncsong (audio inside the file) still opens on a PC without the audio",
            [this]
            {
                // Built the way older versions saved: song.xml + audio/<fingerprint>.flac in one zip.
                legacyFile = testRoot.getChildFile ("legacy").getChildFile ("test song.syncsong");   // (same name: same song title)
                legacyFile.getParentDirectory().createDirectory();
                juce::ZipFile::Builder zip;
                juce::XmlElement info ("SYNCSONG");
                info.setAttribute ("format", 1);
                const auto infoText = info.toString(), songText = host.getSync()->createSnapshot().toXmlString();
                zip.addEntry (new juce::MemoryInputStream (infoText.toRawUTF8(), infoText.getNumBytesAsUTF8(), true), 9, "info.xml", {});
                zip.addEntry (new juce::MemoryInputStream (songText.toRawUTF8(), songText.getNumBytesAsUTF8(), true), 9, "song.xml", {});

                for (auto& h : song::getAssetHashes (H()))
                    zip.addFile (host.getAssetStore().getFile (h), 0, "audio/" + h + ".flac");

                juce::FileOutputStream out (legacyFile);
                zip.writeToStream (out, nullptr);
                out.flush();

                openDone = false;
                openError = "not done";
                fourth.setAssetFolder (testRoot.getChildFile ("fourth-assets-2"));   // empty again
                fourth.openProject (legacyFile, [this] (juce::String error) { openError = error; openDone = true; });
            },
            [this]
            {
                if (! openDone || fourth.getEdit() == nullptr)
                    return false;

                for (auto& h : song::getAssetHashes (*fourth.getEdit()))
                    if (! hasVerified (fourth, h))
                        return false;

                return openError.isEmpty() && fourth.getSync()->computeHash() == host.getSync()->computeHash();
            },
            30000 });

        steps.push_back ({ "Data folder: settings, assets and projects move to the new folder, while legacy raw takes stay intact",
            [this]
            {
                // An old PC: %APPDATA%\\SyncTest and Documents\\SyncTest Songs.
                const auto old = testRoot.getChildFile ("old-pc");
                const auto appData = old.getChildFile ("AppData").getChildFile ("SyncTest");
                const auto songs = old.getChildFile ("Documents").getChildFile ("SyncTest Songs");
                const auto hash = song::getAssetHashes (H())[0];
                appData.getChildFile ("Assets").createDirectory();
                host.getAssetStore().getFile (hash).copyFileTo (appData.getChildFile ("Assets").getChildFile (hash + ".flac"));
                const auto raw = appData.getChildFile ("Assets-recordings").getChildFile ("take1.wav");
                raw.getParentDirectory().createDirectory();
                toneFile.copyFileTo (raw);
                appData.getChildFile ("Temporary").getChildFile ("x.tmp").create();
                appData.getChildFile ("Autosave").createDirectory();
                appData.getChildFile ("Autosave").getChildFile ("a (backup).syncsong").replaceWithText ("backup");
                appData.getChildFile ("Settings.xml").replaceWithText ("<PROPERTIES/>");
                songs.createDirectory();
                legacyFile.copyFileTo (songs.getChildFile ("My Song.syncsong"));
                songs.getChildFile ("Exports").getChildFile ("My Song - stems").createDirectory();
                songs.getChildFile ("Exports").getChildFile ("My Song.wav").replaceWithText ("wav");
                songs.getChildFile ("Exports").getChildFile ("My Song - stems").getChildFile ("01 Drums.wav").replaceWithText ("wav");

                {
                    juce::PropertiesFile oldSettings (appData.getChildFile ("SyncTest.settings"), juce::PropertiesFile::Options());
                    oldSettings.setValue ("userName", "Martin");
                    oldSettings.setValue ("recentSongs", songs.getChildFile ("My Song.syncsong").getFullPathName());
                    oldSettings.saveIfNeeded();
                }

                const auto root = testRoot.getChildFile ("new-data-folder");
                const auto plan = appdata::planMigration (appData, songs, root);
                migrationResult = appdata::runMigration (plan, {});
                migrationHash = hash;
            },
            [this]
            {
                const auto old = testRoot.getChildFile ("old-pc");
                const auto root = testRoot.getChildFile ("new-data-folder");
                const auto song = root.getChildFile ("Projects").getChildFile ("My Song").getChildFile ("My Song.syncsong");
                const auto oldProfile = old.getChildFile ("AppData").getChildFile ("SyncTest");
                const auto oldSongs = old.getChildFile ("Documents").getChildFile ("SyncTest Songs");
                juce::PropertiesFile settings (root.getChildFile ("Settings").getChildFile ("COTOSTUDIO.settings"), juce::PropertiesFile::Options());

                std::cout << "    moved " << migrationResult.filesMoved << " files (" << migrationResult.bytesMoved << " bytes), "
                          << migrationResult.failures << " failures; recent songs: " << settings.getValue ("recentSongs") << std::endl;

                return migrationResult.failures == 0
                    && song.existsAsFile()
                    && settings.getValue ("userName") == "Martin" && settings.getValue ("recentSongs") == song.getFullPathName()
                    && root.getChildFile ("Settings").getChildFile ("Settings.xml").existsAsFile()
                    && AssetStore::fingerprint (root.getChildFile ("Cache").getChildFile ("Audio").getChildFile (migrationHash + ".flac")) == migrationHash
                    && root.getChildFile ("Backups").getChildFile ("a (backup).syncsong").existsAsFile()
                    && root.getChildFile ("Exports").getChildFile ("My Song.wav").existsAsFile()
                    && root.getChildFile ("Exports").getChildFile ("My Song - stems").getChildFile ("01 Drums.wav").existsAsFile()
                    && AssetStore::fingerprint (oldProfile.getChildFile ("Assets-recordings").getChildFile ("take1.wav"))
                       == AssetStore::fingerprint (toneFile)
                    && ! oldSongs.exists()
                    && ! appdata::planMigration (oldProfile, oldSongs, root).isNeeded();
            },
            4000 });

        steps.push_back ({ "Song file: host starts a new song with both peers connected -> everyone gets it (no resync)",
            [this]
            {
                resyncsBefore = peer1.getResyncCount() + peer2.getResyncCount();
                newError = host.newProject();
            },
            [this]
            {
                return newError.isEmpty()
                    && everywhere ([] (te::Edit& e)
                       {
                           return song::getChannels (e).size() == 5 && song::getPatterns (e).size() == 1
                               && song::getClips (e).size() == 1 && song::getTitle (e) == "Untitled";
                       })
                    && hashesEqual() && peer1.getResyncCount() + peer2.getResyncCount() == resyncsBefore
                    && everywhere ([] (te::Edit& e) { return idsUnique (e); });
            },
            10000, 600 });

        steps.push_back ({ "Song file: host opens the saved song again -> both peers get it back with its audio, IDs stay unique",
            [this]
            {
                openDone = false;
                openError = "not done";
                host.openProject (projectFile, [this] (juce::String error) { openError = error; openDone = true; });
            },
            [this]
            {
                if (! openDone || openError.isNotEmpty())
                    return false;

                for (auto* s : { &peer1, &peer2 })
                    for (auto& h : song::getAssetHashes (*s->getEdit()))
                        if (! hasVerified (*s, h))
                            return false;

                return hashesEqual() && compiledEqualEverywhere()
                    && everywhere ([] (te::Edit& e)
                       {
                           return pat (e, "Beat - Kick").isValid() && song::getTitle (e) == "test song" && idsUnique (e);
                       })
                    && peer1.getResyncCount() + peer2.getResyncCount() == resyncsBefore;
            },
            30000, 600 });

        steps.push_back ({ "Song file: afterwards peer 1 adds a channel and peer 2 a note -> everywhere, no ID clashes; the channel plays into the master (no insert made for it)",
            [this]
            {
                channelsBefore = song::getChannels (H()).size();
                insertsBefore = song::getInserts (H()).size();
                song::addChannel (P1(), song::InstrumentKind::synth);
                song::setStep (P2(), pat (P2(), "Beat - Kick"), *ch (P2(), "Kick"), 6, true);
            },
            [this]
            {
                return hashesEqual() && compiledEqualEverywhere()
                    && everywhere ([this] (te::Edit& e)
                       {
                           auto channels = song::getChannels (e);
                           return channels.size() == channelsBefore + 1 && idsUnique (e)
                               && hasStep (e, "Beat - Kick", "Kick", 6)
                               && song::getRoute (*channels.getLast()).isEmpty()
                               && song::getInserts (e).size() == insertsBefore;
                       });
            },
            8000, 600 });

        //==============================================================================
        // Export (on a private copy of the song, in the background)
        steps.push_back ({ "Export: the host exports the song as 24-bit WAV + stems -> the mix and one file per insert; the shared song is untouched",
            [this]
            {
                resyncsBefore = peer1.getResyncCount() + peer2.getResyncCount();
                startExport (testRoot.getChildFile ("export").getChildFile ("mix.wav"), true, Exporter::Format::wav24, true);
            },
            [this]
            {
                if (! exportDone)
                    return false;

                if (! exportResult.ok())
                {
                    std::cout << "    error: " << exportResult.error << std::endl;
                    return false;
                }

                auto mix = testRoot.getChildFile ("export").getChildFile ("mix.wav");
                auto stems = testRoot.getChildFile ("export").getChildFile ("mix - stems");
                const double songSeconds = timeOfBeat (H(), song::getSongLengthBeats (H()));
                double length = 0.0;
                const float peak = peakOf (mix, 0.0, juce::jmin (songSeconds, 20.0), &length);
                const int numStems = stems.getNumberOfChildFiles (juce::File::findFiles, "*.wav");
                const float drumsPeak = peakOf (stems.getChildFile ("01 Drums.wav"), 0.0, juce::jmin (songSeconds, 20.0));

                std::cout << "    mix: " << length << " s (song " << songSeconds << " s), peak " << peak << "; "
                          << numStems << " stems, Drums stem peak " << drumsPeak << std::endl;

                return length >= songSeconds - 0.01 && length < songSeconds + 10.5 && peak > 0.05f
                    && numStems == 1 + song::getInserts (H()).size() && drumsPeak > 0.01f
                    && exportResult.files.size() == numStems + 1
                    && mix.getSiblingFile ("mix.rendering.wav").loadFileAsString() == "unrelated"
                    && hashesEqual() && peer1.getResyncCount() + peer2.getResyncCount() == resyncsBefore;
            },
            60000 });

        steps.push_back ({ "Export: Pattern 1 as FLAC -> a seamless loop exactly one pattern long",
            [this] { startExport (testRoot.getChildFile ("export-pattern").getChildFile ("loop.flac"), false, Exporter::Format::flac, false); },
            [this]
            {
                if (! exportDone)
                    return false;

                auto file = testRoot.getChildFile ("export-pattern").getChildFile ("loop.flac");
                const double expected = timeOfBeat (H(), song::getBars (pat (H(), "Pattern 1")) * 4.0);
                const double length = lengthOf (file);
                std::cout << "    loop: " << length << " s, pattern " << expected << " s" << std::endl;
                return exportResult.ok() && std::abs (length - expected) < 0.001 && peakOf (file, 0.0, length) > 0.05f;
            },
            60000 });

        steps.push_back ({ "Export: MP3 320 kbps (Windows' encoder) -> plays back at the right length",
            [this] { startExport (testRoot.getChildFile ("export-mp3").getChildFile ("song.mp3"), true, Exporter::Format::mp3_320, false); },
            [this]
            {
                if (! exportDone)
                    return false;

                if (! exportResult.ok())
                {
                    std::cout << "    error: " << exportResult.error << std::endl;
                    return false;
                }

                auto file = testRoot.getChildFile ("export-mp3").getChildFile ("song.mp3");
                const double songSeconds = timeOfBeat (H(), song::getSongLengthBeats (H()));
                double length = 0.0;
                const float peak = peakOf (file, 0.0, juce::jmin (songSeconds, 20.0), &length);
                std::cout << "    mp3: " << juce::File::descriptionOfSizeInBytes (file.getSize()) << ", " << length << " s, peak " << peak << std::endl;
                return length >= songSeconds - 0.05 && peak > 0.05f;
            },
            90000, 0, ! Exporter::canExportMp3() });

        //==============================================================================
        // Your sounds (the sound browser): previewing is only yours; a sound or MIDI file
        // dropped into the song is shared like everything else.
        steps.push_back ({ "Sounds: clicking a sound in your folders plays it to your speakers only - the song doesn't change",
            [this]
            {
                beatsFolder = testRoot.getChildFile ("My Beats");
                boomFile = writeHitWav (beatsFolder.getChildFile ("Kit 1").getChildFile ("Boom 01.wav"), 0.3, 70.0);
                longFile = writeHitWav (beatsFolder.getChildFile ("Kit 1").getChildFile ("808 long.wav"), 1.5, 50.0);
                midiFile = writeTestMidi (beatsFolder.getChildFile ("MIDI").getChildFile ("melody.mid"));
                contentBeforePreview = host.getSync()->computeContentHash();
                assetsBeforePreview = song::getAssets (H()).size();
                previewer = std::make_unique<SamplePreviewer> (engine);
                previewer->play (longFile);
            },
            [this]
            {
                const float playing = soundCard->feedSilenceAndMeasure (0.3);

                if (playing < 0.05f)
                {
                    previewer->play (longFile);   // the read-ahead wasn't ready yet: try again
                    return false;
                }

                previewer->stop();
                soundCard->feedSilenceAndMeasure (0.05);   // (the stop fades out within a block)
                const float stopped = soundCard->feedSilenceAndMeasure (0.2);
                std::cout << "    speakers while previewing: peak " << playing << "; after Stop: " << stopped << std::endl;

                return stopped < 0.001f && host.getSync()->computeContentHash() == contentBeforePreview
                    && song::getAssets (H()).size() == assetsBeforePreview && hashesEqual();
            },
            8000 });

        steps.push_back ({ "2.7 sounds: offline favourites, corrections, filters and double-tempo bars",
            [] {},
            [this]
            {
                soundlibrary::Library library, reopened;
                auto& sound = library.entries[longFile.getFullPathName()];
                sound.favourite = true;
                sound.correction = { 75.0, "F# min" };
                sound.collections.add ("Kit & Beats");
                reopened.load (library.save());
                const auto moved = beatsFolder.getSiblingFile ("Offline Beats");
                if (! reopened.relocate (beatsFolder, moved, true))
                    return false;
                const auto entry = reopened.lookup (moved.getChildFile (longFile.getRelativePathFrom (beatsFolder)));
                const auto tags = entry.apply ({ 140.0, "C" });
                return entry.favourite && entry.collections == sound.collections && reopened.lookup (longFile).empty()
                    && tags.matches (74.0, 76.0, "f#") && ! tags.matches (80.0, 90.0, "f#")
                    && ! soundlibrary::Tags().matches (0.0, 90.0, "")
                    && tags.interpretedBpm (3) == 37.5 && tags.interpretedBpm (4) == 150.0
                    && std::abs (3.2 * tags.interpretedBpm (4) / 60.0 / 4.0 - 2.0) < 1.0e-6;
            },
            2000 });

        steps.push_back ({ "2.7 sounds: latest sync preview wins, half speed doubles the duration locally",
            [this]
            {
                previewer->play (boomFile, 2.0);
                previewer->play (longFile, 0.5);
            },
            [this]
            {
                if (! previewer->isPlaying() || previewer->getFile() != longFile
                    || std::abs (previewer->getLengthSeconds() - 3.0) > 0.05)
                    return false;
                if (soundCard->feedSilenceAndMeasure (0.25) < 0.001f)
                    return false;
                previewer->stop();
                return host.getSync()->computeContentHash() == contentBeforePreview
                    && song::getAssets (H()).size() == assetsBeforePreview && hashesEqual();
            },
            8000 });

        // 2.0: a preview stops by itself after 5 s (a whole beat no longer plays until you stop it).
        steps.push_back ({ "2.0 sounds: a long sound's preview stops by itself after 5 s (with a fade); before that it plays",
            [this]
            {
                previewFed = 0.0;
                previewLoudAt4 = -1.0f;
                previewer->play (writeHitWav (testRoot.getChildFile ("Long beat.wav"), 28.0, 220.0));   // (a slow fade: still loud at 4 s)
            },
            [this]
            {
                // Feed the simulated card a little at a time, so the previewer's own timer can run in between.
                const float peak = soundCard->feedSilenceAndMeasure (0.1);
                previewFed += 0.1;

                if (previewFed > 3.9 && previewFed < 4.1)
                    previewLoudAt4 = peak;

                if (previewFed < 6.0)
                    return false;

                std::cout << "    at 4 s: peak " << previewLoudAt4 << ", at 6 s: " << peak << ", still playing: " << previewer->isPlaying() << std::endl;
                return previewLoudAt4 > 0.05f && peak < 0.001f && ! previewer->isPlaying();
            },
            15000 });

        steps.push_back ({ "Sounds: peer 1 drops 'Boom 01.wav' on the channel rack -> a new sampler channel everywhere; the file reaches every PC and each loads it",
            [this]
            {
                auto r = peer1.getAssetStore().importAudioFile (boomFile);
                boomHash = r.hash;
                P1().getUndoManager().beginNewTransaction();
                song::addSamplerChannel (P1(), r, boomFile.getFileName());
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e)
                {
                    auto* t = ch (e, "Boom 01");
                    return t != nullptr && song::isSamplerChannel (*t) && song::getSamplerAsset (*t) == boomHash
                        && PatternCompiler::describeLoadedSample (*t) == boomHash;
                })
                && hasVerified (host, boomHash) && hasVerified (peer2, boomHash) && hashesEqual();
            },
            10000, 600 });

        steps.push_back ({ "Sounds: peer 2 puts 'Boom 01' on steps 1 and 9 of Pattern 1 -> everywhere; it sounds exactly on those steps (render)",
            [this]
            {
                auto p = pat (P2(), "Pattern 1");

                if (auto* t = ch (P2(), "Boom 01"))
                {
                    P2().getUndoManager().beginNewTransaction();
                    song::setStep (P2(), p, *t, 0, true);
                    song::setStep (P2(), p, *t, 8, true);
                }

                p2WasSongMode = peer2.isSongMode();
                peer2.setSongMode (false);   // only peer 2's own playback
                peer2.setPlayingPattern (p[song::ids::sid].toString());
            },
            [this]
            {
                if (! everywhere ([] (te::Edit& e) { return hasStep (e, "Pattern 1", "Boom 01", 0) && hasStep (e, "Pattern 1", "Boom 01", 8); })
                     || ! hashesEqual())
                    return false;

                peer2.getCompiler()->compileNow();
                auto peaks = renderPeaks (P2(), { "Boom 01" }, { { 0.0, 0.4 }, { 1.2, 1.9 }, { 2.0, 2.4 }, { 3.2, 3.9 } });
                std::cout << "    peaks: step 1 " << peaks[0] << ", between " << peaks[1] << ", step 9 " << peaks[2]
                          << ", after " << peaks[3] << std::endl;
                return peaks[0] > 0.2f && peaks[2] > 0.2f && peaks[1] >= 0.0f && peaks[1] < 0.01f && peaks[3] < 0.01f;
            },
            15000, 600 });

        steps.push_back ({ "Sounds: the host drops '808 long.wav' on that channel -> it plays the new sound everywhere (same channel, same steps)",
            [this]
            {
                peer2.setSongMode (p2WasSongMode);
                auto r = host.getAssetStore().importAudioFile (longFile);
                longHash = r.hash;

                if (auto* t = ch (H(), "Boom 01"))
                {
                    H().getUndoManager().beginNewTransaction();
                    song::setSamplerSample (H(), *t, r, longFile.getFileName());
                }
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e)
                {
                    auto* t = ch (e, "808 long");
                    return t != nullptr && ch (e, "Boom 01") == nullptr && song::getSamplerAsset (*t) == longHash
                        && PatternCompiler::describeLoadedSample (*t) == longHash
                        && hasStep (e, "Pattern 1", "808 long", 0) && hasStep (e, "Pattern 1", "808 long", 8);
                })
                && hasVerified (peer1, longHash) && hasVerified (peer2, longHash) && hashesEqual();
            },
            10000, 600 });

        steps.push_back ({ "Sounds: peer 1 turns on 'Cut itself' for the 808 -> everywhere; a copy made for exporting loads the sound too",
            [this]
            {
                if (auto* t = ch (P1(), "808 long"))
                    if (auto* sampler = dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)))
                    {
                        P1().getUndoManager().beginNewTransaction();
                        sampler->cutValue = true;
                    }

                // What the exporter does: a private copy of the song, compiled on its own.
                auto copyState = host.getSync()->createSnapshot();
                copyState.setProperty (te::IDs::projectID, te::ProjectItemID::createNewID (te::ProjectID {}).toString(), nullptr);

                if (auto copy = te::loadEditFromState (engine, copyState, te::Edit::forRendering))
                {
                    PatternCompiler compiler (*copy, host.getAssetStore());
                    auto* t = ch (*copy, "808 long");
                    exportCopyLoaded = t != nullptr && PatternCompiler::describeLoadedSample (*t) == longHash;
                }
            },
            [this]
            {
                return exportCopyLoaded && hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    auto* t = ch (e, "808 long");
                    auto* sampler = t != nullptr ? dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)) : nullptr;
                    return sampler != nullptr && sampler->cutValue.get();
                });
            },
            8000, 600 });

        steps.push_back ({ "Edit sound: peer 2 trims the 808 (end 40%), fades it out 50 ms, turns on the envelope and a 800 Hz low pass -> same everywhere",
            [this]
            {
                if (auto* t = ch (P2(), "808 long"))
                    if (auto* s = dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)))
                    {
                        P2().getUndoManager().beginNewTransaction();
                        s->endParam->setParameter (0.4f, juce::sendNotification);
                        s->fadeOutParam->setParameter (50.0f, juce::sendNotification);
                        s->envOnParam->setParameter (1.0f, juce::sendNotification);
                        s->filterTypeParam->setParameter (1.0f, juce::sendNotification);
                        s->cutoffParam->setParameter (800.0f, juce::sendNotification);
                    }
            },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    auto* t = ch (e, "808 long");
                    auto* s = t != nullptr ? dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)) : nullptr;
                    return s != nullptr && std::abs (s->endParam->getCurrentValue() - 0.4f) < 1.0e-4f
                        && std::abs (s->fadeOutParam->getCurrentValue() - 50.0f) < 1.0e-3f
                        && s->envOnParam->getCurrentValue() > 0.5f && juce::roundToInt (s->filterTypeParam->getCurrentValue()) == 1
                        && std::abs (s->cutoffParam->getCurrentValue() - 800.0f) < 0.5f && s->cutValue.get();
                });
            },
            8000, 600 });

        steps.push_back ({ "Edit sound: measured (trim, reverse, fades, tune, envelope and release at the note's end, one-shot without it, stop at note end, cut itself, filters)",
            [] {},
            [this]
            {
                const double sr = 44100.0;
                const int n = 44100;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi && ! std::isnan (got);
                    std::cout << "    " << what << ": " << juce::String (got, 5) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                // Two test sounds: a ramp 0 -> 1 over one second (each sample tells where it was read), and a 5 kHz sine.
                auto writeWav = [] (const juce::File& f, std::function<float (int)> wave, int length)
                {
                    juce::AudioBuffer<float> b (1, length);
                    for (int i = 0; i < length; ++i) b.setSample (0, i, wave (i));
                    f.deleteFile();
                    std::unique_ptr<juce::AudioFormatWriter> w (juce::WavAudioFormat().createWriterFor (new juce::FileOutputStream (f), 44100.0, 1, 32, {}, 0));
                    if (w != nullptr) w->writeFromAudioSampleBuffer (b, 0, length);
                };
                const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cotostudio-sampler-test");
                dir.createDirectory();
                writeWav (dir.getChildFile ("ramp.wav"), [n] (int i) { return (float) i / (float) n; }, n);
                writeWav (dir.getChildFile ("sine.wav"), [] (int i) { return 0.5f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 5000.0 * i / 44100.0); }, n);

                auto edit = te::createEmptyEdit (engine, juce::File());
                auto plugin = edit->getPluginCache().createNewPlugin (SamplerPlugin::xmlTypeName, {});
                auto* s = dynamic_cast<SamplerPlugin*> (plugin.get());

                if (s == nullptr)
                    return false;

                AssetStore samples (dir.getChildFile ("samples"));
                auto sample = samples.importAudioFile (dir.getChildFile ("ramp.wav"));
                if (! sample.ok())
                    return false;
                song::addAsset (*edit, sample, "sample");
                const auto broken = dir.getChildFile ("broken.flac");
                if (! samples.getFile (sample.hash).copyFileTo (broken))
                    return false;
                {
                    juce::FileOutputStream stream (broken);
                    if (! stream.setPosition (broken.getSize() / 2) || stream.truncate().failed())
                        return false;
                }
                s->loadSample (sample.hash, broken);
                if (s->getLoadedHash().isNotEmpty() || ! s->hasLoadError())
                    return false;
                s->loadSample (sample.hash, samples.getFile (sample.hash));
                if (s->getLoadedHash() != sample.hash || s->hasLoadError())
                    return false;

                s->initialise ({ te::TimePosition(), sr, 512 });
                s->loadSample ("ramp", dir.getChildFile ("ramp.wav"));

                auto defaults = [s]
                {
                    for (auto* p : s->params())
                        p->setParameter (p->getDefaultValue().value_or (0.0f), juce::sendNotificationSync);

                    s->cutValue = false;
                    s->noteLengthValue = false;
                };

                // Plays notes (sample position, on / off) and returns the left output.
                auto render = [s, sr] (int total, std::vector<std::pair<int, bool>> notes)
                {
                    s->reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    std::vector<float> out;

                    for (int pos = 0; pos < total; pos += 512)
                    {
                        midi.clear();

                        for (auto& note : notes)
                            if (note.first >= pos && note.first < pos + 512)
                                midi.addMidiMessage (note.second ? juce::MidiMessage::noteOn (1, 60, 1.0f) : juce::MidiMessage::noteOff (1, 60),
                                                     (note.first - pos) / sr, te::MPESourceID {});

                        buffer.clear();
                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        s->applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                            out.push_back (buffer.getSample (0, i));
                    }

                    return out;
                };

                auto ramp = [n] (double i) { return i / n; };
                const std::vector<std::pair<int, bool>> hit { { 0, true } };

                defaults();
                auto o = render (n + 2048, hit);
                check ("plain: sample 1000 plays the file's sample 1000", o[1000], ramp (1000) - 1e-5, ramp (1000) + 1e-5);
                check ("plain: the whole file plays, then silence (sample 44200)", o[30000] - ramp (30000) + std::abs (o[44200]), -1e-4, 1e-4);

                defaults(); s->startParam->setParameter (0.5f, juce::sendNotificationSync);
                o = render (4096, hit);
                check ("start 50%: first sample", o[0], 0.4999, 0.5001);

                defaults(); s->endParam->setParameter (0.25f, juce::sendNotificationSync);
                o = render (16384, hit);
                check ("end 25%: still playing at 11000", o[11000], ramp (11000) - 1e-4, ramp (11000) + 1e-4);
                check ("end 25%: silent from 11030 (250 ms)", std::abs (o[11030]) + std::abs (o[12000]), 0.0, 1e-9);

                defaults(); s->reverseParam->setParameter (1.0f, juce::sendNotificationSync);
                o = render (n + 2048, hit);
                check ("reverse: starts at the file's end", o[0], 0.9995, 1.0001);
                check ("reverse: half way = the file's middle", o[22050], 0.4995, 0.5005);

                defaults(); s->reverseParam->setParameter (1.0f, juce::sendNotificationSync); s->endParam->setParameter (0.5f, juce::sendNotificationSync);
                o = render (n, hit);
                check ("reverse + end 50%: plays the file's second half backwards, then stops", (o[22000] > 0.49 ? 1.0 : 0.0) + std::abs (o[22100]), 0.9999, 1.0001);

                defaults(); s->fadeInParam->setParameter (100.0f, juce::sendNotificationSync);
                o = render (8192, hit);
                check ("fade in 100 ms: half volume at 50 ms", o[2205] / ramp (2205), 0.49, 0.51);
                check ("fade in 100 ms: full volume at 150 ms", o[6615] / ramp (6615), 0.999, 1.001);

                defaults(); s->fadeOutParam->setParameter (100.0f, juce::sendNotificationSync);
                o = render (n + 2048, hit);
                check ("fade out 100 ms: half volume 50 ms before the end", o[n - 1 - 2205] / ramp (n - 1 - 2205), 0.49, 0.51);

                defaults(); s->tuneParam->setParameter (12.0f, juce::sendNotificationSync);
                o = render (n, hit);
                check ("tune +12: twice as fast (sample 1000 plays 2000)", o[1000], ramp (2000) - 1e-4, ramp (2000) + 1e-4);
                check ("tune +12: over after half a second", std::abs (o[22060]), 0.0, 1e-9);

                // 2.4 Glide: C5 held, C6 starts 0.1 s in with a 100 ms glide -> no new hit: the
                // sounding note speeds up evenly to twice as fast (the ramp tells where it reads).
                defaults(); s->glideParam->setParameter (100.0f, juce::sendNotificationSync);
                {
                    s->reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    std::vector<float> glided;

                    for (int pos = 0; pos < 12288; pos += 512)
                    {
                        midi.clear();

                        if (pos == 0)
                            midi.addMidiMessage (juce::MidiMessage::noteOn (1, 60, 1.0f), 0.0, te::MPESourceID {});

                        if (4410 >= pos && 4410 < pos + 512)
                            midi.addMidiMessage (juce::MidiMessage::noteOn (1, 72, 1.0f), (4410 - pos) / sr, te::MPESourceID {});

                        buffer.clear();
                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        s->applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                            glided.push_back (buffer.getSample (0, i));
                    }

                    check ("glide 100 ms: before the second note, as recorded (sample 4000)", glided[4000], ramp (4000) - 1e-4, ramp (4000) + 1e-4);
                    check ("glide 100 ms: half way through the glide (sample 6615 reads about 7167)", glided[6615], ramp (7167) - 3e-4, ramp (7167) + 3e-4);
                    check ("glide 100 ms: after it, twice as fast and no second hit (sample 10000 reads about 13385)", glided[10000], ramp (13385) - 3e-4, ramp (13385) + 3e-4);
                }

                defaults(); s->fineParam->setParameter (100.0f, juce::sendNotificationSync);
                o = render (4096, hit);
                check ("fine +100 cents = one semitone", o[1000], ramp (1000 * std::pow (2.0, 1.0 / 12.0)) - 1e-4, ramp (1000 * std::pow (2.0, 1.0 / 12.0)) + 1e-4);

                const std::vector<std::pair<int, bool>> shortNote { { 0, true }, { 4410, false } };
                defaults();
                o = render (16384, shortNote);
                check ("envelope off: a 100 ms note still plays the whole sound (one-shot)", o[8820], ramp (8820) - 1e-4, ramp (8820) + 1e-4);

                defaults(); s->noteLengthValue = true;
                o = render (16384, shortNote);
                check ("stop at note end: full volume while the note lasts", o[4000] / ramp (4000), 0.999, 1.001);
                check ("stop at note end: half volume 5 ms after the note ends (10 ms fade)", o[4410 + 220] / ramp (4410 + 220), 0.47, 0.53);
                check ("stop at note end: silent from 10 ms after it", std::abs (o[4410 + 450]) + std::abs (o[8820]), 0.0, 1e-9);

                defaults(); s->envOnParam->setParameter (1.0f, juce::sendNotificationSync); s->releaseParam->setParameter (100.0f, juce::sendNotificationSync);
                o = render (16384, shortNote);
                check ("envelope on: full volume while the note lasts", o[4000] / ramp (4000), 0.999, 1.001);
                check ("release 100 ms: half volume 50 ms after the note ends", o[4410 + 2205] / ramp (4410 + 2205), 0.48, 0.52);
                check ("release 100 ms: silent after it", std::abs (o[4410 + 4410 + 50]) + std::abs (o[12000]), 0.0, 1e-9);

                defaults(); s->envOnParam->setParameter (1.0f, juce::sendNotificationSync); s->attackParam->setParameter (100.0f, juce::sendNotificationSync);
                o = render (8192, hit);
                check ("attack 100 ms: half volume at 50 ms", o[2205] / ramp (2205), 0.49, 0.51);

                defaults(); s->envOnParam->setParameter (1.0f, juce::sendNotificationSync);
                s->decayParam->setParameter (100.0f, juce::sendNotificationSync); s->sustainParam->setParameter (0.5f, juce::sendNotificationSync);
                o = render (12288, hit);
                check ("decay 100 ms to sustain 50%: 75% half way", o[2205] / ramp (2205), 0.74, 0.76);
                check ("sustain 50% held", o[10000] / ramp (10000), 0.499, 0.501);

                const std::vector<std::pair<int, bool>> twoHits { { 0, true }, { 1000, true } };
                defaults();
                o = render (4096, twoHits);
                check ("without cut itself: both hits sound together", o[3000], ramp (3000) + ramp (2000) - 1e-4, ramp (3000) + ramp (2000) + 1e-4);
                s->cutValue = true;
                o = render (4096, twoHits);
                check ("cut itself: only the new hit after 5 ms", o[3000], ramp (2000) - 1e-4, ramp (2000) + 1e-4);

                // 1.8 note properties: pan / fine pitch arrive as key pressure on channel 16 / 15
                // for the note's key at its start (in any order with the note-on); release
                // velocity is the note-off's velocity.
                auto renderMessages = [s, sr] (int total, std::vector<std::pair<int, juce::MidiMessage>> messages, bool rightSide)
                {
                    s->reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    std::vector<float> out;

                    for (int pos = 0; pos < total; pos += 512)
                    {
                        midi.clear();

                        for (auto& [at, m] : messages)
                            if (at >= pos && at < pos + 512)
                                midi.addMidiMessage (m, (at - pos) / sr, te::MPESourceID {});

                        buffer.clear();
                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        s->applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                            out.push_back (buffer.getSample (rightSide ? 1 : 0, i));
                    }

                    return out;
                };

                const auto on60 = juce::MidiMessage::noteOn (1, 60, 1.0f);
                defaults();
                o = renderMessages (4096, { { 0, on60 }, { 0, juce::MidiMessage::aftertouchChange (16, 60, 1) } }, true);
                check ("note pan -100 (sent after the note-on): right side silent", std::abs (o[1000]), 0.0, 1e-9);
                o = renderMessages (4096, { { 0, on60 }, { 0, juce::MidiMessage::aftertouchChange (16, 60, 1) } }, false);
                check ("note pan -100: left side untouched", o[1000], ramp (1000) - 1e-5, ramp (1000) + 1e-5);
                o = renderMessages (4096, { { 0, juce::MidiMessage::aftertouchChange (16, 60, 96) }, { 0, on60 } }, false);
                check ("note pan +51 (value 96): left side at 49%", o[1000] / ramp (1000), 0.48, 0.50);
                o = renderMessages (4096, { { 0, juce::MidiMessage::aftertouchChange (15, 60, 127) }, { 0, on60 } }, false);
                check ("note fine pitch +100 cents = one semitone", o[1000], ramp (1000 * std::pow (2.0, 1.0 / 12.0)) - 1e-4, ramp (1000 * std::pow (2.0, 1.0 / 12.0)) + 1e-4);
                o = renderMessages (4096, { { 0, juce::MidiMessage::aftertouchChange (16, 61, 1) }, { 0, on60 } }, true);
                check ("another key's pan doesn't touch this note", o[1000], ramp (1000) - 1e-5, ramp (1000) + 1e-5);
                o = renderMessages (4096, { { 0, juce::MidiMessage::aftertouchChange (16, 60, 1) }, { 2000, on60 } }, true);
                check ("a pan from an earlier moment doesn't stick to a later note", o[3000], ramp (1000) - 1e-5, ramp (1000) + 1e-5);
                defaults(); s->envOnParam->setParameter (1.0f, juce::sendNotificationSync); s->releaseParam->setParameter (100.0f, juce::sendNotificationSync);
                o = renderMessages (16384, { { 0, on60 }, { 4410, juce::MidiMessage::noteOff (1, 60, (juce::uint8) 32) } }, false);
                check ("release velocity 32 = half the release: half volume 25 ms after the note ends", o[4410 + 1102] / ramp (4410 + 1102), 0.48, 0.52);

                // Filters on the 5 kHz sine (level measured once it has settled).
                s->loadSample ("sine", dir.getChildFile ("sine.wav"));
                auto rmsDb = [&render, &hit]
                {
                    auto out = render (24576, hit);
                    double sum = 0.0;
                    for (int i = 10000; i < 20000; ++i) sum += out[(size_t) i] * out[(size_t) i];
                    return juce::Decibels::gainToDecibels (std::sqrt (sum / 10000.0), -200.0);
                };

                defaults();
                const double plain = rmsDb();
                check ("5 kHz sine, no filter (0.5 peak = -9 dB RMS)", plain, -9.1, -8.9);
                s->filterTypeParam->setParameter (1.0f, juce::sendNotificationSync); s->cutoffParam->setParameter (500.0f, juce::sendNotificationSync);
                check ("low pass 500 Hz: 5 kHz down by", rmsDb() - plain, -60.0, -30.0);
                s->filterTypeParam->setParameter (2.0f, juce::sendNotificationSync);
                check ("high pass 500 Hz: 5 kHz untouched", rmsDb() - plain, -0.3, 0.3);
                s->filterTypeParam->setParameter (3.0f, juce::sendNotificationSync); s->cutoffParam->setParameter (5000.0f, juce::sendNotificationSync);
                check ("band pass at 5 kHz: 0 dB at its centre", rmsDb() - plain, -0.5, 0.3);
                s->cutoffParam->setParameter (500.0f, juce::sendNotificationSync);
                check ("band pass at 500 Hz (soft, 6 dB/oct each side): 5 kHz down by", rmsDb() - plain, -16.0, -12.0);

                plugin = nullptr;
                edit = nullptr;
                return ok;
            },
            30000 });

        steps.push_back ({ "Piano roll in SONG mode: the playhead finds the viewed pattern's clip under the song position",
            [] {},
            [this]
            {
                auto edit = te::createEmptyEdit (engine, juce::File());
                auto a = song::addPattern (*edit, "A", 1);
                auto b = song::addPattern (*edit, "B", 2);
                song::addClip (*edit, a[song::ids::sid].toString(), 0, 8.0);
                song::addClip (*edit, b[song::ids::sid].toString(), 1, 0.0);
                song::addClip (*edit, a[song::ids::sid].toString(), 2, 16.0);

                const double inA = EditorState::beatInPattern (*edit, a, 9.5);
                const double gapA = EditorState::beatInPattern (*edit, a, 12.5);
                const double secondA = EditorState::beatInPattern (*edit, a, 19.75);
                const double inB = EditorState::beatInPattern (*edit, b, 6.0);
                const double before = EditorState::beatInPattern (*edit, a, 2.0);
                std::cout << "    A at 9.5: " << inA << ", A at 12.5: " << gapA << ", A at 19.75: " << secondA
                          << ", B at 6: " << inB << ", A at 2: " << before << std::endl;
                edit = nullptr;
                return std::abs (inA - 1.5) < 1e-9 && gapA < 0.0 && std::abs (secondA - 3.75) < 1e-9
                    && std::abs (inB - 6.0) < 1e-9 && before < 0.0;
            } });

        steps.push_back ({ "Sounds: peer 2 drops melody.mid on the Synth, the host drops it on empty rack space -> the notes replace Synth's, a new 'melody' channel; everywhere",
            [this]
            {
                if (auto* synth = ch (P2(), "Synth"))
                {
                    P2().getUndoManager().beginNewTransaction();
                    auto id = song::getChannelID (*synth);
                    midiLogOnSynth = fileimport::applyMidiFile (P2(), pat (P2(), "Pattern 1"), midiFile, id);
                }

                H().getUndoManager().beginNewTransaction();
                juce::String none;
                midiLogNew = fileimport::applyMidiFile (H(), pat (H(), "Pattern 1"), midiFile, none);
                std::cout << "    peer 2: " << midiLogOnSynth << "\n    host: " << midiLogNew << std::endl;
            },
            [this]
            {
                const juce::StringArray expected { "60@0.00+1.00v100", "64@1.00+1.00v90", "67@2.00+0.50v80", "72@4.00+2.00v110" };

                return midiLogOnSynth.contains ("left out") && hashesEqual()
                    && everywhere ([&expected] (te::Edit& e)
                       {
                           return notesIn (e, "Synth") == expected && notesIn (e, "melody") == expected
                               && song::getBars (pat (e, "Pattern 1")) >= 2;
                       });
            },
            8000, 600 });

        steps.push_back ({ "Sounds: the host deletes '808 long.wav' from the project -> its sampler channel goes too, everywhere",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::removeAsset (H(), longHash);
            },
            [this]
            {
                return everywhere ([this] (te::Edit& e) { return ch (e, "808 long") == nullptr && ! song::getAssetHashes (e).contains (longHash); })
                    && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "Same moment, same channel, different things: host renames Clap and turns its volume down while peer 2 mutes it and pans it -> all four kept everywhere",
            [this]
            {
                auto* hostClap = ch (H(), "Clap");
                auto* p2Clap = ch (P2(), "Clap");

                if (hostClap == nullptr || p2Clap == nullptr)
                    return;

                // Both before either change has been sent: they cross on the network.
                H().getUndoManager().beginNewTransaction();
                hostClap->setName ("Clap 2");
                song::getVolumePlugin (*hostClap)->volParam->setNormalisedParameter (0.5f, juce::sendNotification);

                P2().getUndoManager().beginNewTransaction();
                p2Clap->setMute (true);
                song::getVolumePlugin (*p2Clap)->panParam->setNormalisedParameter (0.2f, juce::sendNotification);
            },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    auto* t = ch (e, "Clap 2");
                    auto* v = t != nullptr ? song::getVolumePlugin (*t) : nullptr;
                    return v != nullptr && t->isMuted (false)
                        && std::abs (v->volParam->getCurrentNormalisedValue() - 0.5f) < 0.001f
                        && std::abs (v->panParam->getCurrentNormalisedValue() - 0.2f) < 0.001f;
                });
            },
            8000, 600 });

        //==============================================================================
        // Parametric EQ (our own built-in effect)
        steps.push_back ({ "Parametric EQ: measured with test tones (peak +6 dB at 1 kHz, 48 dB/oct low cut, shelf, notch, main level, curve = sound)",
            [] {},
            []
            {
                const double sr = 48000.0;

                // Gain in dB of a sine at `hz` through the EQ (steady state).
                auto measure = [sr] (const std::array<peq::Band, peq::numBands>& bands, double mainDb, double hz)
                {
                    peq::Processor proc;
                    proc.prepare (sr);
                    proc.setTarget (bands, mainDb);
                    const int n = (int) sr;   // 1 s
                    juce::AudioBuffer<float> buf (2, n);

                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < n; ++i)
                            buf.setSample (ch, i, 0.25f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / sr));

                    proc.process (buf.getArrayOfWritePointers(), 2, n);
                    const int from = n / 2;   // skip the start
                    const float in = 0.25f / std::sqrt (2.0f);
                    return juce::Decibels::gainToDecibels (buf.getRMSLevel (0, from, n - from) / in, -200.0f);
                };

                auto flat = [] { std::array<peq::Band, peq::numBands> b; for (int i = 0; i < peq::numBands; ++i) b[(size_t) i] = ParametricEQPlugin::defaultBand (i); return b; };
                bool ok = true;
                auto check = [&ok] (const char* what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi;
                    std::cout << "    " << what << ": " << juce::String (got, 2) << " dB" << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                auto bands = flat();
                check ("flat EQ at 1 kHz", measure (bands, 0.0, 1000.0), -0.05, 0.05);

                bands[3] = { peq::peak, 0, 1000.0, 6.0, 1.0 };
                check ("peak +6 dB @ 1 kHz, at 1 kHz", measure (bands, 0.0, 1000.0), 5.8, 6.2);
                check ("same peak, at 100 Hz", measure (bands, 0.0, 100.0), -0.1, 0.3);
                check ("curve drawn at 1 kHz", peq::responseDb (bands, 0.0, 1000.0, sr), 5.95, 6.05);

                bands = flat();
                bands[0] = { peq::highPass, 3, 1000.0, 0.0, 0.707 };
                check ("48 dB/oct low cut @ 1 kHz, at 250 Hz", measure (bands, 0.0, 250.0), -200.0, -60.0);
                check ("same low cut, at 8 kHz", measure (bands, 0.0, 8000.0), -0.2, 0.2);
                check ("same low cut, at the cut-off (Butterworth: -3 dB)", measure (bands, 0.0, 1000.0), -3.3, -2.7);

                bands = flat();
                bands[6] = { peq::highShelf, 0, 4000.0, -6.0, 0.707 };
                check ("high shelf -6 dB @ 4 kHz, at 16 kHz", measure (bands, 0.0, 16000.0), -6.3, -5.5);
                check ("same shelf, at 200 Hz", measure (bands, 0.0, 200.0), -0.1, 0.1);

                bands = flat();
                bands[2] = { peq::notch, 0, 500.0, 0.0, 4.0 };
                check ("notch @ 500 Hz, at 500 Hz", measure (bands, 0.0, 500.0), -200.0, -30.0);

                check ("main level -6 dB", measure (flat(), -6.0, 1000.0), -6.05, -5.95);
                return ok;
            } });

        steps.push_back ({ "Parametric EQ: host puts one on the master, peer 1 boosts band 4 (+6 dB @ 1.2 kHz) and makes band 1 a 48 dB/oct low cut at 80 Hz -> the same on every PC",
            [this]
            {
                song::putEffect (H(), nullptr, song::createEffect (H(), ParametricEQPlugin::xmlTypeName, nullptr), -1);
            },
            [this]
            {
                auto findEq = [] (te::Edit& e) -> ParametricEQPlugin*
                {
                    for (auto* p : e.getMasterPluginList())
                        if (auto* eq = dynamic_cast<ParametricEQPlugin*> (p))
                            return eq;
                    return nullptr;
                };

                // Peer 1 edits once its copy has the EQ.
                if (auto* eq = findEq (P1()); eq != nullptr && ! eqEdited)
                {
                    P1().getUndoManager().beginNewTransaction();
                    eq->setBand (3, { peq::peak, 0, 1200.0, 6.0, 1.0 });
                    eq->setBand (0, { peq::highPass, 3, 80.0, 0.0, 0.707 });
                    eqEdited = true;
                    return false;
                }

                return eqEdited && hashesEqual() && everywhere ([&findEq] (te::Edit& e)
                {
                    auto* eq = findEq (e);

                    if (eq == nullptr)
                        return false;

                    auto b = eq->getBands();
                    return b[3].type == peq::peak && std::abs (b[3].gain - 6.0) < 1.0e-3 && std::abs (b[3].freq - 1200.0) < 0.5
                        && b[0].type == peq::highPass && b[0].order == 3 && std::abs (b[0].freq - 80.0) < 0.5;
                });
            },
            8000, 600 });

        //==============================================================================
        // Limiter (our own built-in effect)
        steps.push_back ({ "Limiter: measured (brickwall ceiling, look-ahead delay, compressor 4:1, gate, saturation)",
            [] {},
            []
            {
                const double sr = 48000.0;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi;
                    std::cout << "    " << what << ": " << juce::String (got, 3) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                // Runs a signal through a limiter with these settings (look-ahead in samples).
                juce::int64 clamps = 0;
                auto run = [sr, &clamps] (const lim::Settings& s, int lookahead, std::function<float (int, int)> signal, int n)
                {
                    lim::Processor proc;
                    proc.prepare (sr, 512);
                    proc.setSettings (s);
                    proc.setLookaheadSamples (lookahead);
                    juce::AudioBuffer<float> buf (2, n);

                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < n; ++i)
                            buf.setSample (ch, i, signal (ch, i));

                    for (int pos = 0; pos < n; pos += 512)   // in blocks, like the engine
                    {
                        float* chans[2] = { buf.getWritePointer (0, pos), buf.getWritePointer (1, pos) };
                        proc.process (chans, 2, juce::jmin (512, n - pos));
                    }

                    clamps = proc.safetyClamps;
                    return buf;
                };

                auto sine = [sr] (double hz, double amp) { return [=] (int, int i) { return (float) (amp * std::sin (juce::MathConstants<double>::twoPi * hz * i / sr)); }; };
                auto dbOf = [] (float v) { return (double) juce::Decibels::gainToDecibels (v, -200.0f); };
                const int n = (int) sr;

                // 1. Brickwall: +6 dBFS sine plus single-sample spikes of +12 dBFS; ceiling -1 dB, 2 ms look-ahead.
                lim::Settings s;
                s.ceilingDb = -1.0;
                s.limReleaseMs = 50.0;
                auto spiky = [sr] (int ch, int i)
                {
                    double v = 2.0 * std::sin (juce::MathConstants<double>::twoPi * 997.0 * i / sr);
                    if (i % 4801 == 100 + ch) v = (i / 4801) % 2 == 0 ? 4.0 : -4.0;
                    return (float) v;
                };
                auto out = run (s, 96, spiky, n);
                check ("brickwall: loudest output sample (dBFS, ceiling -1)", dbOf (out.getMagnitude (0, n)), -200.0, -1.0 + 1.0e-4);
                check ("brickwall: steady sine level after limiting (dBFS peak)", dbOf (out.getMagnitude (0, n / 2, n / 2 - 2000)), -1.6, -1.0 + 1.0e-4);
                check ("brickwall: samples the safety clamp had to catch (want 0)", (double) clamps, 0.0, 0.0);

                // 2. Look-ahead: a quiet click comes out exactly 96 samples later.
                lim::Settings quiet;
                auto click = run (quiet, 96, [] (int, int i) { return i == 1000 ? 0.1f : 0.0f; }, 4096);
                int at = 0;
                for (int i = 0; i < 4096; ++i) if (std::abs (click.getSample (0, i)) > 0.05f) at = i;
                check ("look-ahead: click comes out at sample (want 1096)", at, 1096, 1096);

                // 3. Compressor: -10 dB RMS in, threshold -20 dB, 4:1, hard knee -> -17.5 dB RMS out.
                lim::Settings c;
                c.compThreshDb = -20.0;  c.compRatio = 4.0;  c.compKneeDb = 0.0;
                c.compAttackMs = 1.0;    c.compReleaseMs = 50.0;  c.compSustainMs = 50.0;
                c.ceilingDb = 12.0;   // limiter out of the way
                const double amp = std::sqrt (2.0) * juce::Decibels::decibelsToGain (-10.0);
                auto comp = run (c, 0, sine (1000.0, amp), n);
                check ("compressor: output RMS (dB, want -17.5)", dbOf (comp.getRMSLevel (0, n / 2, n / 2)), -18.0, -17.0);

                // 4. Gate: closes on -60 dB, passes -20 dB.
                lim::Settings gt;
                gt.gateGain = 0.0;  gt.gateThreshDb = -40.0;  gt.gateReleaseMs = 20.0;  gt.ceilingDb = 12.0;
                auto low = run (gt, 0, sine (440.0, juce::Decibels::decibelsToGain (-60.0)), n);
                auto high = run (gt, 0, sine (440.0, juce::Decibels::decibelsToGain (-20.0)), n);
                check ("gate: -60 dB in -> out (dB)", dbOf (low.getMagnitude (0, n / 2, n / 2)), -200.0, -100.0);
                check ("gate: -20 dB in -> out (dB)", dbOf (high.getMagnitude (0, n / 2, n / 2)), -20.1, -19.9);

                // 5. Saturation (12 dB below a 0 dB ceiling): never over, quiet audio untouched.
                lim::Settings st;
                st.satDb = 12.0;  st.limReleaseMs = 50.0;
                auto loud = run (st, 0, sine (200.0, 2.0), n);
                auto soft = run (st, 0, sine (200.0, juce::Decibels::decibelsToGain (-30.0)), n);
                check ("saturation: loudest sample (dBFS)", dbOf (loud.getMagnitude (0, n)), -200.0, 1.0e-4);
                check ("saturation: -30 dB passes (dB)", dbOf (soft.getMagnitude (0, n / 2, n / 2)), -30.05, -29.95);
                return ok;
            } });

        steps.push_back ({ "Limiter: host puts one on the master, peer 2 sets the ceiling to -3 dB and look-ahead to 5 ms -> same everywhere, latency reported",
            [this]
            {
                song::putEffect (H(), nullptr, song::createEffect (H(), LimiterPlugin::xmlTypeName, nullptr), -1);
            },
            [this]
            {
                auto find = [] (te::Edit& e) -> LimiterPlugin*
                {
                    for (auto* p : e.getMasterPluginList())
                        if (auto* l = dynamic_cast<LimiterPlugin*> (p))
                            return l;
                    return nullptr;
                };

                if (auto* l = find (P2()); l != nullptr && ! limiterEdited)
                {
                    P2().getUndoManager().beginNewTransaction();
                    l->ceiling->setParameter (-3.0f, juce::sendNotification);
                    l->limAttack->setParameter (5.0f, juce::sendNotification);
                    limiterEdited = true;
                    return false;
                }

                return limiterEdited && hashesEqual() && everywhere ([&find] (te::Edit& e)
                {
                    auto* l = find (e);
                    return l != nullptr && std::abs (l->ceiling->getCurrentValue() + 3.0f) < 1.0e-4f
                        && std::abs (l->limAttack->getCurrentValue() - 5.0f) < 1.0e-4f
                        && std::abs (l->getLatencySeconds() - 0.005) < 0.0002;   // after the knob settles
                });
            },
            8000, 1200 });

        //==============================================================================
        #include "ProfileTest.inl"
        // Delay (our own built-in effect)
        steps.push_back ({ "Delay: measured (echo times and levels, ping pong, tempo sync, offset, feedback filter, 120% feedback stays bounded, model off)",
            [] {},
            []
            {
                const double sr = 48000.0;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi && ! std::isnan (got);
                    std::cout << "    " << what << ": " << juce::String (got, 4) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                auto run = [sr] (const dly::Settings& s, std::function<float (int, int)> signal, int n)
                {
                    dly::Processor proc;
                    proc.prepare (sr);
                    proc.setSettings (s);
                    juce::AudioBuffer<float> buf (2, n);

                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < n; ++i)
                            buf.setSample (ch, i, signal (ch, i));

                    for (int pos = 0; pos < n; pos += 480)
                    {
                        float* chans[2] = { buf.getWritePointer (0, pos), buf.getWritePointer (1, pos) };
                        proc.process (chans, 2, juce::jmin (480, n - pos));
                    }

                    return buf;
                };

                // Plain echoes: wet only, no filter, limiter out of the way.
                dly::Settings base;
                base.tempoSync = false;  base.timeMs = 100.0;  base.feedback = 0.5;
                base.filterType = dly::filterOff;  base.wet = 1.0;  base.dry = 0.0;  base.offset = 0.0;
                auto click = [] (int, int i) { return i == 1000 ? 0.5f : 0.0f; };
                auto peakAt = [] (const juce::AudioBuffer<float>& b, int ch, int at) { return (double) b.getSample (ch, at); };
                auto loudestOutside = [] (const juce::AudioBuffer<float>& b, int ch, std::initializer_list<int> expected)
                {
                    float m = 0.0f;
                    for (int i = 0; i < b.getNumSamples(); ++i)
                    {
                        bool near = false;
                        for (auto e : expected) near = near || std::abs (i - e) <= 2;
                        if (! near) m = juce::jmax (m, std::abs (b.getSample (ch, i)));
                    }
                    return (double) m;
                };

                auto st = run (base, click, 20000);
                check ("stereo: 1st echo at 100 ms (level)", peakAt (st, 0, 5800), 0.495, 0.505);
                check ("stereo: 2nd echo at 200 ms", peakAt (st, 0, 10600), 0.245, 0.255);
                check ("stereo: 3rd echo at 300 ms", peakAt (st, 1, 15400), 0.12, 0.13);
                check ("stereo: anything between the echoes", loudestOutside (st, 0, { 5800, 10600, 15400 }), 0.0, 1.0e-4);

                // Ping pong: a click on the left only -> L, R, L.
                auto pp = base;
                pp.model = dly::pingPong;
                auto ping = run (pp, [] (int ch, int i) { return ch == 0 && i == 1000 ? 0.5f : 0.0f; }, 20000);
                check ("ping pong: 1st echo left", peakAt (ping, 0, 5800), 0.495, 0.505);
                check ("ping pong: 1st echo not on the right", std::abs (peakAt (ping, 1, 5800)), 0.0, 1.0e-4);
                check ("ping pong: 2nd echo right", peakAt (ping, 1, 10600), 0.245, 0.255);
                check ("ping pong: 3rd echo left", peakAt (ping, 0, 15400), 0.12, 0.13);

                // Tempo sync: a 1/4 note at 120 BPM = 0.5 s.
                auto ts = base;
                ts.tempoSync = true;  ts.division = 10;  ts.bpm = 120.0;  ts.feedback = 0.0;
                auto sync = run (ts, click, 30000);
                check ("tempo sync: 1/4 at 120 BPM lands at sample 25000", peakAt (sync, 0, 25000), 0.495, 0.505);

                // Offset +50% (stereo): the right side's echoes come half an echo later.
                auto of = base;
                of.offset = 0.5;  of.feedback = 0.0;
                auto offs = run (of, click, 20000);
                check ("offset: left echo at 100 ms", peakAt (offs, 0, 5800), 0.495, 0.505);
                check ("offset: right echo at 150 ms", peakAt (offs, 1, 8200), 0.495, 0.505);

                // Feedback filter (low pass 1 kHz): 200 Hz passes, 8 kHz is cut about 36 dB.
                auto lp = base;
                lp.feedback = 0.0;  lp.filterType = dly::lowPass;  lp.cutoffHz = 1000.0;
                auto tone = [sr] (double hz) { return [=] (int, int i) { return (float) (0.5 * std::sin (juce::MathConstants<double>::twoPi * hz * i / sr)); }; };
                auto low = run (lp, tone (200.0), 48000), high = run (lp, tone (8000.0), 48000);
                const float inRms = 0.5f / std::sqrt (2.0f);
                check ("filter LP 1 kHz: 200 Hz (dB)", juce::Decibels::gainToDecibels (low.getRMSLevel (0, 24000, 24000) / inRms), -0.5, 0.1);
                check ("filter LP 1 kHz: 8 kHz (dB)", juce::Decibels::gainToDecibels (high.getRMSLevel (0, 24000, 24000) / inRms), -45.0, -30.0);

                // 120% feedback with the limit at 0 dB: grows but stays bounded, never NaN.
                auto hot = base;
                hot.feedback = 1.2;  hot.distType = dly::limit;  hot.distLevelDb = 0.0;
                juce::Random rnd (7);
                auto noise = [&rnd] (int, int i) { return i < 4800 ? rnd.nextFloat() - 0.5f : 0.0f; };
                auto runaway = run (hot, noise, 48000 * 4);
                const double hotPeak = juce::jmax (runaway.getMagnitude (0, 0, runaway.getNumSamples()), runaway.getMagnitude (1, 0, runaway.getNumSamples()));
                check ("120% feedback: loudest sample after 4 s (bounded by the limit)", hotPeak, 0.2, 1.0 + 1.0e-6);

                // Model off, filter off: the audio passes untouched.
                auto offModel = base;
                offModel.model = dly::off;
                auto passed = run (offModel, tone (440.0), 9600);
                double maxDiff = 0.0;
                for (int i = 0; i < 9600; ++i)
                    maxDiff = juce::jmax (maxDiff, (double) std::abs (passed.getSample (0, i) - tone (440.0) (0, i)));
                check ("model off: difference from the input", maxDiff, 0.0, 1.0e-6);
                return ok;
            } });

        steps.push_back ({ "Delay: host puts one on the master, peer 1 sets ping pong and 65% feedback -> same everywhere",
            [this]
            {
                song::putEffect (H(), nullptr, song::createEffect (H(), DelayPlugin::xmlTypeName, nullptr), -1);
            },
            [this]
            {
                auto find = [] (te::Edit& e) -> DelayPlugin*
                {
                    for (auto* p : e.getMasterPluginList())
                        if (auto* d = dynamic_cast<DelayPlugin*> (p))
                            return d;
                    return nullptr;
                };

                if (auto* d = find (P1()); d != nullptr && ! delayEdited)
                {
                    P1().getUndoManager().beginNewTransaction();
                    d->model->setParameter ((float) dly::pingPong, juce::sendNotification);
                    d->feedback->setParameter (0.65f, juce::sendNotification);
                    delayEdited = true;
                    return false;
                }

                return delayEdited && hashesEqual() && everywhere ([&find] (te::Edit& e)
                {
                    auto* d = find (e);
                    return d != nullptr && d->getSettings().model == dly::pingPong
                        && std::abs (d->feedback->getCurrentValue() - 0.65f) < 1.0e-4f;
                });
            },
            8000, 600 });

        //==============================================================================
        // Reverb (our own built-in effect)
        steps.push_back ({ "Reverb: measured (RT60 = the decay knob, bass multiplier, damping, pre-delay, dry / side exact, 20 s decay stays bounded)",
            [] {},
            []
            {
                const double sr = 48000.0;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi && ! std::isnan (got);
                    std::cout << "    " << what << ": " << juce::String (got, 3) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                auto run = [sr] (const rvb::Settings& s, std::function<float (int, int)> signal, int n)
                {
                    rvb::Processor proc;
                    proc.prepare (sr);
                    proc.setSettings (s);
                    juce::AudioBuffer<float> buf (2, n);

                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < n; ++i)
                            buf.setSample (ch, i, signal (ch, i));

                    for (int pos = 0; pos < n; pos += 512)
                    {
                        float* chans[2] = { buf.getWritePointer (0, pos), buf.getWritePointer (1, pos) };
                        proc.process (chans, 2, juce::jmin (512, n - pos));
                    }

                    return buf;
                };

                // RT60 from an impulse response: Schroeder backward integration, T30 (-5 to -35 dB) x 2.
                // `band`: 0 = whole, 1 = lows (2 x one-pole low pass at 150 Hz), 2 = highs (2 x high pass at 5 kHz).
                auto rt60 = [sr] (const juce::AudioBuffer<float>& ir, int band)
                {
                    const int n = ir.getNumSamples();
                    std::vector<double> e ((size_t) n);
                    const double c150 = rvb::onePoleCoef (150.0, sr), c5k = rvb::onePoleCoef (5000.0, sr);
                    double a = 0, b = 0;

                    for (int i = 0; i < n; ++i)
                    {
                        double x = ir.getSample (0, i);

                        if (band == 1) { a += (x - a) * c150; b += (a - b) * c150; x = b; }
                        if (band == 2) { a += (x - a) * c5k; x -= a; b += (x - b) * c5k; x -= b; }

                        e[(size_t) i] = x * x;
                    }

                    for (int i = n - 2; i >= 0; --i)
                        e[(size_t) i] += e[(size_t) i + 1];

                    const double total = e[0];
                    double t5 = -1.0, t35 = -1.0;

                    for (int i = 0; i < n; ++i)
                    {
                        const double db = 10.0 * std::log10 (juce::jmax (1.0e-30, e[(size_t) i] / total));
                        if (t5 < 0.0 && db <= -5.0)  t5 = i / sr;
                        if (t35 < 0.0 && db <= -35.0) { t35 = i / sr; break; }
                    }

                    return t5 >= 0.0 && t35 > t5 ? 2.0 * (t35 - t5) : -1.0;
                };

                rvb::Settings late;   // only the late reverb
                late.dry = 0.0;  late.early = 0.0;  late.wet = 1.0;  late.predelayMs = 0.0;
                late.lowCutHz = 10.0;  late.highCutHz = 20000.0;  late.dampHz = 20000.0;
                late.modDepth = 0.0;  late.bassMultiplier = 1.0;
                auto impulse = [] (int, int i) { return i == 0 ? 1.0f : 0.0f; };

                for (double rt : { 0.5, 2.0, 6.0 })
                {
                    auto s = late;
                    s.decaySeconds = rt;
                    auto ir = run (s, impulse, (int) (sr * (rt * 1.2 + 0.5)));
                    check ("RT60 measured, decay " + juce::String (rt, 1) + " s", rt60 (ir, 0), rt * 0.9, rt * 1.1);
                }

                {
                    auto s = late;
                    s.decaySeconds = 2.0;  s.modDepth = 0.2;  s.modSpeedHz = 0.6;   // the default modulation
                    auto ir = run (s, impulse, (int) (sr * 2.9));
                    check ("RT60 measured, decay 2.0 s with modulation", rt60 (ir, 0), 1.8, 2.2);
                }

                {
                    auto s = late;
                    s.decaySeconds = 1.0;  s.bassMultiplier = 3.0;  s.crossoverHz = 300.0;
                    auto ir = run (s, impulse, (int) (sr * 4.5));
                    const double lows = rt60 (ir, 1), highs = rt60 (ir, 2);
                    check ("bass x3: lows last this many times longer than highs", lows / juce::jmax (1.0e-6, highs), 2.0, 4.0);
                }

                {
                    auto s = late;
                    s.decaySeconds = 2.0;  s.dampHz = 2000.0;
                    auto ir = run (s, impulse, (int) (sr * 3.0));
                    const double lows = rt60 (ir, 1), highs = rt60 (ir, 2);
                    check ("damping 2 kHz: highs / lows decay time", highs / juce::jmax (1.0e-6, lows), 0.0, 0.6);
                }

                {
                    auto s = late;
                    s.early = 1.0;  s.wet = 0.0;  s.predelayMs = 100.0;
                    auto ir = run (s, [] (int, int i) { return i == 0 ? 1.0f : 0.0f; }, 24000);
                    int first = -1;
                    for (int i = 0; i < 24000 && first < 0; ++i) if (std::abs (ir.getSample (0, i)) > 1.0e-6f) first = i;
                    check ("pre-delay 100 ms: first sound at sample", first, 4800, 4800 + 0.08 * sr);
                }

                auto tone = [sr] (int ch, int i) { return (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * (ch == 0 ? 440.0 : 550.0) * i / sr)); };
                auto maxDiff = [] (const juce::AudioBuffer<float>& b, std::function<float (int, int)> f)
                {
                    double m = 0.0;
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < b.getNumSamples(); ++i)
                            m = juce::jmax (m, (double) std::abs (b.getSample (ch, i) - f (ch, i)));
                    return m;
                };

                {
                    auto s = late;
                    s.dry = 1.0;  s.wet = 0.0;  s.early = 0.0;
                    check ("dry only: difference from the input", maxDiff (run (s, tone, 9600), tone), 0.0, 1.0e-7);
                }

                {
                    auto s = late;
                    s.dry = 1.0;  s.wet = 1.0;  s.early = 1.0;  s.side = true;
                    auto mono = [sr] (int, int i) { return (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * 440.0 * i / sr)); };
                    check ("side mode, mono input: no reverb added", maxDiff (run (s, mono, 9600), mono), 0.0, 1.0e-7);
                }

                {
                    auto s = late;
                    s.decaySeconds = 20.0;  s.bassMultiplier = 4.0;  s.modDepth = 1.0;  s.size = 1.0;
                    juce::Random rnd (3);
                    auto noise = [&rnd] (int, int i) { return i < 96000 ? 0.25f * (rnd.nextFloat() * 2.0f - 1.0f) : 0.0f; };
                    auto out = run (s, noise, 48000 * 10);
                    const double peak = juce::jmax (out.getMagnitude (0, 0, out.getNumSamples()), out.getMagnitude (1, 0, out.getNumSamples()));
                    const double during = out.getRMSLevel (0, 48000, 48000), end = out.getRMSLevel (0, 9 * 48000, 48000);
                    check ("20 s decay, bass x4: loudest sample (bounded)", peak, 0.0, 2.0);
                    check ("20 s decay, bass x4: last second vs noise second (dB, decays)", juce::Decibels::gainToDecibels (end / juce::jmax (1.0e-9, during)), -60.0, -6.0);
                }

                return ok;
            } });

        steps.push_back ({ "Reverb: host puts one on the master, peer 2 sets a 4 s decay and 40% wet -> same everywhere",
            [this]
            {
                song::putEffect (H(), nullptr, song::createEffect (H(), ReverbPlugin::xmlTypeName, nullptr), -1);
            },
            [this]
            {
                auto find = [] (te::Edit& e) -> ReverbPlugin*
                {
                    for (auto* p : e.getMasterPluginList())
                        if (auto* r = dynamic_cast<ReverbPlugin*> (p))
                            return r;
                    return nullptr;
                };

                if (auto* r = find (P2()); r != nullptr && ! reverbEdited)
                {
                    P2().getUndoManager().beginNewTransaction();
                    r->decay->setParameter (4.0f, juce::sendNotification);
                    r->wet->setParameter (0.4f, juce::sendNotification);
                    reverbEdited = true;
                    return false;
                }

                return reverbEdited && hashesEqual() && everywhere ([&find] (te::Edit& e)
                {
                    auto* r = find (e);
                    return r != nullptr && std::abs (r->decay->getCurrentValue() - 4.0f) < 1.0e-4f
                        && std::abs (r->wet->getCurrentValue() - 0.4f) < 1.0e-4f;
                });
            },
            8000, 600 });

        steps.push_back ({ "Mixer: the master and an insert take all 10 effect slots (the insert with 6 sends too) -> on every PC",
            [this]
            {
                // The engine's own default allowed only 4 plugins on the master and 16 on a track.
                while (song::getMasterEffects (H()).size() < 10)
                    song::putEffect (H(), nullptr, song::createEffect (H(), ParametricEQPlugin::xmlTypeName, nullptr), -1);

                auto* full = song::addInsert (H(), "Full");

                for (int i = 0; i < 6; ++i)
                    if (auto* target = song::addInsert (H(), "Send " + juce::String (i + 1)))
                        song::addSend (H(), full->itemID.toString(), target->itemID.toString(), -6.0);

                for (int i = 0; i < 10; ++i)
                    song::putEffect (H(), full, song::createEffect (H(), ParametricEQPlugin::xmlTypeName, nullptr), -1);
            },
            [this]
            {
                return hashesEqual() && everywhere ([] (te::Edit& e)
                {
                    auto* full = insert (e, "Full");
                    return full != nullptr && song::getMasterEffects (e).size() == 10
                        && song::getInsertEffects (*full).size() == 10
                        && song::getSendsFrom (e, full->itemID.toString()).size() == 6;
                });
            },
            8000, 600 });

        steps.push_back ({ "Cache clean-up: audio of a song closed without saving leaves this PC's cache; audio the saved project keeps, or the next song uses, stays",
            [this]
            {
                fourth.newProject();
                auto folder = testRoot.getChildFile ("fourth-cleanup-assets");
                folder.deleteRecursively();
                fourth.setAssetFolder (folder);
                auto& store = fourth.getAssetStore();
                auto* e = fourth.getEdit();

                // Two files come in: one gets saved in the project, the other never does.
                const auto unsavedTake = store.importAudioFile (toneFile);
                const auto savedTake = store.importAudioFile (voiceFile);
                song::addImportedAudio (*e, unsavedTake, "tone.wav", 0, 0.0);
                song::addImportedAudio (*e, savedTake, "voice.wav", 1, 0.0);

                const auto projectFile = testRoot.getChildFile ("cleanup").getChildFile ("cleanup.cotosong");
                std::vector<project::AudioFile> audio { { savedTake.hash, "voice.wav", false } };
                const auto saved = project::save (projectFile, e->state, store, audio, true, "test");
                fourth.setSongFile (projectFile);

                const auto unsaved = fourth.getUnsavedAudio();
                fourth.forgetUnsavedAudio();
                fourth.newProject();   // closes it ("don't save")

                const bool firstOK = saved.ok() && unsaved.contains (unsavedTake.hash) && ! unsaved.contains (savedTake.hash)
                                      && ! store.has (unsavedTake.hash) && store.has (savedTake.hash)
                                      && projectFile.getSiblingFile ("Audio").getChildFile ("voice.flac").existsAsFile()
                                      && store.getAddedSinceMark().isEmpty();

                // A file the next song also uses stays.
                const auto shared = store.importAudioFile (writeTestWav (testRoot.getChildFile ("shared.wav"), 0.5, 330.0, false));
                song::addImportedAudio (*fourth.getEdit(), shared, "shared.wav", 0, 0.0);
                fourth.setSongFile ({});
                fourth.forgetUnsavedAudio();
                fourth.newProject ([shared] (te::Edit& ed) { song::addImportedAudio (ed, shared, "shared.wav", 0, 0.0); }, "next");
                const bool secondOK = store.has (shared.hash);

                std::cout << "    unsaved file gone: " << ! store.has (unsavedTake.hash) << ", saved one kept: " << store.has (savedTake.hash)
                          << ", used by the next song kept: " << secondOK << std::endl;
                cleanupCheck = firstOK && secondOK;
            },
            [this] { return cleanupCheck; } });

        steps.push_back ({ "Delete unused takes: finds the takes with no clip (not imported files, not used ones)",
            [] {},
            [this]
            {
                auto edit = te::createEmptyEdit (engine, juce::File());
                auto* insert = song::addInsert (*edit, "Vocals");

                auto result = [] (const char* hash)
                {
                    AssetStore::ImportResult r;
                    r.hash = hash;
                    r.lengthSeconds = 1.0;
                    r.sampleRate = 44100.0;
                    r.numChannels = 1;
                    return r;
                };

                const auto kept = result ("11111111111111111111111111111111"), unused = result ("22222222222222222222222222222222");
                song::addRecordedTake (*edit, kept, insert->itemID.toString(), 0.0, 0.0, 1.0);
                auto clip = song::addRecordedTake (*edit, unused, insert->itemID.toString(), 4.0, 0.0, 1.0);
                song::removeClip (*edit, clip);
                song::addAsset (*edit, result ("33333333333333333333333333333333"), "imported.wav");   // not a take

                const auto found = song::findUnusedTakes (*edit);
                std::cout << "    found: " << found.joinIntoString (", ") << std::endl;
                edit = nullptr;
                return found.size() == 1 && found[0] == unused.hash;
            } });

        //==============================================================================
        // 1.8: cutting and fading clips, time-stretch and pitch
        steps.push_back ({ "1.8 clips: host imports a 2 s tone onto track 15 at beat 400 -> everyone has it",
            [this]
            {
                for (auto* sess : { &host, &peer1, &peer2 })
                    sess->setSongMode (true);

                auto r = host.getAssetStore().importAudioFile (writeTestWav (testRoot.getChildFile ("cuts.wav"), 2.0, 330.0, false));
                cutsHash = r.hash;

                if (r.ok())
                    song::addImportedAudio (H(), r, "cuts.wav", 14, 400.0);
            },
            [this]
            {
                if (cutsHash.isEmpty() || ! everywhere ([this] (te::Edit& e) { return audioClipOf (e, cutsHash).isValid(); })
                     || ! hasVerified (peer1, cutsHash) || ! hasVerified (peer2, cutsHash) || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                // Its level as imported (to compare the clip volume with).
                if (! audioReady (H(), { "cuts" }))
                    return false;

                const double start = song::beatsToSeconds (H(), 400.0);
                cutsBaseline = peakIn (renderTracks (H(), { "cuts" }, start, start + 2.0), 0.5, 0.9);
                std::cout << "    level as imported: " << cutsBaseline << std::endl;
                return cutsBaseline > 0.1f;
            },
            15000 });

        steps.push_back ({ "1.8 clips: host fades it (0.25 s in, 0.5 s out), turns it up 6 dB and cuts it at 1 s -> two parts everywhere, it sounds the same",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                auto clip = audioClipOf (H(), cutsHash);
                song::setClipFades (H(), clip, 0.25, 0.5);
                clip.setProperty (song::ids::gain, 6.0, &H().getUndoManager());
                const double cutBeat = song::secondsToBeats (H(), song::beatsToSeconds (H(), 400.0) + 1.0);
                auto right = song::splitClip (H(), clip, cutBeat);
                std::cout << "    cut: " << (right.isValid() ? "yes" : "NO") << std::endl;
            },
            [this]
            {
                const bool structure = everywhere ([this] (te::Edit& e)
                {
                    int parts = 0;

                    for (auto& c : song::getClips (e))
                        if (song::isAudioClip (c) && c[song::ids::asset].toString() == cutsHash)
                            ++parts;

                    return parts == 2;
                });

                if (! structure || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                const auto engine = compiledAudio (host, "cuts");
                std::cout << "    engine: " << engine.joinIntoString (" | ") << std::endl;

                if (engine.size() != 2 || ! engine[0].contains ("+1.000>0.000 fi=0.250 g=6.00") || engine[0].contains ("fo=")
                     || ! engine[1].contains ("+1.000>1.000 fo=0.500 g=6.00") || engine[1].contains ("fi="))
                    return false;

                if (! audioReady (H(), { "cuts" }))
                    return false;

                const double start = song::beatsToSeconds (H(), 400.0);
                const auto b = renderTracks (H(), { "cuts" }, start, start + 2.0);
                const float atStart = peakIn (b, 0.0, 0.02), middle = peakIn (b, 0.5, 1.4), atEnd = peakIn (b, 1.97, 2.0);
                std::cout << "    level: start " << atStart << ", middle " << middle << " (x" << middle / cutsBaseline
                          << "), end " << atEnd << std::endl;
                return atStart < 0.1f * middle && atEnd < 0.1f * middle
                    && middle / cutsBaseline > 1.9f && middle / cutsBaseline < 2.1f;
            },
            8000, 600 });

        steps.push_back ({ "1.8 clips: peer 1 cuts a pattern clip in two, then trims the right part's start -> the song plays the same notes, minus the trimmed one",
            [this]
            {
                auto cut = song::addPattern (P1(), "Cut", 1);

                for (int step : { 0, 4, 8, 12 })
                    song::setStep (P1(), cut, *ch (P1(), "Kick"), step, true);

                song::addClip (P1(), cut[song::ids::sid].toString(), 15, 408.0);
            },
            [this]
            {
                if (! everywhere ([] (te::Edit& e) { return pat (e, "Cut").isValid(); }) || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (auto* c = peer1.getCompiler())
                    c->compileNow();

                compiledBeforeCut = compiled (peer1, "Kick");
                juce::ValueTree clip;

                for (auto& c : song::getClips (P1()))
                    if (c[song::ids::pattern].toString() == pat (P1(), "Cut")[song::ids::sid].toString())
                        clip = c;

                P1().getUndoManager().beginNewTransaction();
                auto right = song::splitClip (P1(), clip, 410.0);

                if (auto* c = peer1.getCompiler())
                    c->compileNow();

                const bool same = compiled (peer1, "Kick") == compiledBeforeCut;
                std::cout << "    after the cut: " << (right.isValid() ? "2 clips" : "NOT CUT") << ", same notes: " << same
                          << ", right part starts " << (double) right[song::ids::poff] << " beats into the pattern" << std::endl;

                // Trim the right part's start by one beat (like dragging its left edge).
                right.setProperty (song::ids::start, 411.0, &P1().getUndoManager());
                right.setProperty (song::ids::poff, 3.0, &P1().getUndoManager());
                right.setProperty (song::ids::length, 1.0, &P1().getUndoManager());
                return same && right.isValid() && std::abs ((double) right[song::ids::poff] - 3.0) < 1.0e-9;
            },
            8000, 600 });

        steps.push_back ({ "1.8 clips: ...everyone plays the kick at 408, 409 and 411 (not 410)",
            {},
            [this]
            {
                if (! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                const auto notes = compiled (host, "Kick").joinIntoString (" ");
                return notes.contains ("@408.000") && notes.contains ("@409.000") && notes.contains ("@411.000") && ! notes.contains ("@410.000");
            },
            8000, 600 });

        steps.push_back ({ "1.8 stretch: peer 2 pitches the right part +12 (and turns the left part down) -> an octave higher (660 Hz), exactly in place and as long as before",
            [this]
            {
                for (auto& c : song::getClips (P2()))
                    if (song::isAudioClip (c) && c[song::ids::asset].toString() == cutsHash)
                    {
                        if ((double) c[song::ids::offset] > 0.5)
                        {
                            c.setProperty (song::ids::pitch, 12.0, &P2().getUndoManager());
                            song::setClipFades (P2(), c, 0.0, 0.0);   // to see exactly where it starts and ends
                        }
                        else
                        {
                            c.setProperty (song::ids::gain, -36.0, &P2().getUndoManager());
                        }
                    }
            },
            [this]
            {
                if (! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (! audioReady (H(), { "cuts" }))
                    return false;

                const double start = song::beatsToSeconds (H(), 400.0);
                const auto b = renderTracks (H(), { "cuts" }, start, start + 2.2);
                const double left = frequencyIn (b, 0.4, 0.9), right = frequencyIn (b, 1.2, 1.4);
                const double from = soundStartIn (b, 0.5, 0.1), to = soundEndIn (b);
                std::cout << "    left part " << left << " Hz, right part " << right << " Hz, from " << from << " s to " << to << " s" << std::endl;
                return std::abs (left - 330.0) < 3.0 && std::abs (right - 660.0) < 8.0
                    && std::abs (from - 1.0) < 0.005 && std::abs (to - 2.0) < 0.005;
            },
            8000, 600 });

        steps.push_back ({ "1.8 stretch: host plays 0.6 s of the right part at 2x speed, keeping the pitch -> 0.3 s long, exactly in place, still 660 Hz",
            [this]
            {
                for (auto& c : song::getClips (H()))
                    if (song::isAudioClip (c) && c[song::ids::asset].toString() == cutsHash && (double) c[song::ids::offset] > 0.5)
                    {
                        // (Not to the file's very end: there the engine's stretcher stops about
                        // a tenth of a second early - a known limit, see the README.)
                        song::setClipSpeed (H(), c, 2.0);
                        c.setProperty (song::ids::duration, 0.3, &H().getUndoManager());
                    }
            },
            [this]
            {
                if (! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (! audioReady (H(), { "cuts" }))
                    return false;

                const double start = song::beatsToSeconds (H(), 400.0);
                const auto b = renderTracks (H(), { "cuts" }, start, start + 2.2);
                const double right = frequencyIn (b, 1.1, 1.35);
                const double from = soundStartIn (b, 0.5, 0.1), to = soundEndIn (b);
                std::cout << "    right part " << right << " Hz, from " << from << " s to " << to << " s" << std::endl;
                return std::abs (right - 660.0) < 8.0 && std::abs (from - 1.0) < 0.005 && std::abs (to - 1.3) < 0.005;
            },
            8000, 600 });

        steps.push_back ({ "1.8 stretch: peer 1 switches it to 'resample' at half speed, no pitch -> like a slow record: 165 Hz, 1.2 s long",
            [this]
            {
                for (auto& c : song::getClips (P1()))
                    if (song::isAudioClip (c) && c[song::ids::asset].toString() == cutsHash && (double) c[song::ids::offset] > 0.5)
                    {
                        c.removeProperty (song::ids::pitch, &P1().getUndoManager());
                        c.setProperty (song::ids::smode, "resample", &P1().getUndoManager());
                        song::setClipSpeed (P1(), c, 0.5);
                    }
            },
            [this]
            {
                if (! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (! audioReady (H(), { "cuts" }))
                    return false;

                const double start = song::beatsToSeconds (H(), 400.0);
                const auto b = renderTracks (H(), { "cuts" }, start, start + 3.4);
                const double right = frequencyIn (b, 1.2, 2.1);
                const double from = soundStartIn (b, 0.5, 0.1), to = soundEndIn (b);
                std::cout << "    right part " << right << " Hz, from " << from << " s to " << to << " s" << std::endl;
                return std::abs (right - 165.0) < 3.0 && std::abs (from - 1.0) < 0.005 && std::abs (to - 2.2) < 0.005;
            },
            8000, 600 });

        steps.push_back ({ "1.8 time signature: host picks 3/4 -> everyone's patterns are 3 beats a bar (12 steps), the metronome counts 3",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::setTimeSignature (H(), { 3, 4 });
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return song::getTimeSignature (e) == song::TimeSignature { 3, 4 }
                        && std::abs (song::getLengthBeats (pat (e, "Cut")) - 3.0) < 1.0e-9
                        && song::getNumSteps (pat (e, "Cut")) == 12
                        && e.tempoSequence.getTimeSig (0)->numerator == 3
                        && std::fmod (song::getSongLengthBeats (e), 3.0) < 1.0e-9;
                }) && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "1.8 time signature: peer 1 picks 6/8 (3 beats a bar too), then back to 4/4 -> 16 steps a bar again everywhere",
            [this]
            {
                P1().getUndoManager().beginNewTransaction();
                song::setTimeSignature (P1(), { 6, 8 });
                P1().getUndoManager().beginNewTransaction();
                song::setTimeSignature (P1(), { 4, 4 });
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    return song::getTimeSignature (e) == song::TimeSignature()
                        && song::getNumSteps (pat (e, "Cut")) == 16
                        && e.tempoSequence.getTimeSig (0)->numerator == 4
                        && ! e.state.getChildWithName (song::ids::SONGMODEL).hasProperty (song::ids::tsNum);
                }) && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "1.8 tempo changes: peer 2 adds a jump to 180 BPM at beat 144 -> everyone plays beat 160 at the same, earlier time",
            [this]
            {
                P2().getUndoManager().beginNewTransaction();
                song::addTempoChange (P2(), 144.0, 180.0);
            },
            [this]
            {
                const double base = H().tempoSequence.getTempo (0)->getBpm();
                const double expected = song::beatsToSeconds (H(), 144.0) + 16.0 * 60.0 / 180.0;
                const bool ok = everywhere ([expected] (te::Edit& e)
                {
                    const auto changes = song::getTempoChanges (e);
                    return changes.size() == 1 && std::abs (changes[0].bpm - 180.0) < 1.0e-6 && ! changes[0].ramp
                        && std::abs (song::beatsToSeconds (e, 160.0) - expected) < 1.0e-6
                        && std::abs (song::beatsToSeconds (e, 144.0) - 144.0 * 60.0 / e.tempoSequence.getTempo (0)->getBpm()) < 1.0e-6;
                });
                std::cout << "    song tempo " << base << ", beat 160 at " << song::beatsToSeconds (H(), 160.0) << " s (expected " << expected << ")" << std::endl;
                return ok && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "1.8 tempo changes: host makes it a ramp (beat 160 lands later than with the jump), moves it to beat 148, then removes it",
            [this]
            {
                H().getUndoManager().beginNewTransaction();
                song::setTempoChange (H(), 0, 144.0, 180.0, true);
            },
            [this]
            {
                // A ramp speeds up gradually from the tempo before it (from the song's start here),
                // so beat 144 comes sooner than at a steady tempo.
                const bool ramped = everywhere ([] (te::Edit& e)
                {
                    const auto changes = song::getTempoChanges (e);
                    const double steady = 144.0 * 60.0 / e.tempoSequence.getTempo (0)->getBpm();
                    return changes.size() == 1 && changes[0].ramp && song::beatsToSeconds (e, 144.0) < steady - 0.5;
                }) && hashesEqual();

                if (! ramped)
                    return false;

                song::setTempoChange (H(), 0, 148.0, 180.0, true);
                const bool moved = song::getTempoChanges (H()).size() == 1 && std::abs (song::getTempoChanges (H())[0].beat - 148.0) < 1.0e-9;
                song::removeTempoChange (H(), 0);
                std::cout << "    ramp: yes, moved: " << (moved ? "yes" : "NO") << std::endl;
                return moved && song::getTempoChanges (H()).isEmpty();
            },
            8000, 600 });

        steps.push_back ({ "1.8 tempo changes: ...gone everywhere, one steady tempo again",
            {},
            [this]
            {
                return everywhere ([] (te::Edit& e) { return song::getTempoChanges (e).isEmpty() && e.tempoSequence.getNumTempos() == 1; })
                    && hashesEqual() && compiledEqualEverywhere();
            },
            8000, 600 });

        steps.push_back ({ "1.8 bounce: host bounces the first part of the 'Cut' pattern clip -> its kick, as audio",
            [this]
            {
                juce::String sid;

                for (auto& c : song::getClips (H()))
                    if (c[song::ids::pattern].toString() == pat (H(), "Cut")[song::ids::sid].toString()
                         && std::abs ((double) c[song::ids::start] - 408.0) < 1.0e-9)
                        sid = c[song::ids::sid].toString();

                bounceDone = bounceApplied = false;
                testBouncer = std::make_unique<Bouncer> (engine, host.getAssetStore());
                const auto error = testBouncer->start (host.getSync()->createSnapshot(), sid,
                                                       [this] (const Bouncer::Result& r) { bounceResult = r; bounceDone = true; });
                std::cout << "    started: " << (error.isEmpty() ? juce::String ("yes") : error) << std::endl;
            },
            [this]
            {
                if (! bounceDone)
                    return false;

                if (! bounceApplied)
                {
                    H().getUndoManager().beginNewTransaction();
                    const auto clips = Bouncer::apply (H(), bounceResult);
                    bounceApplied = true;
                    std::cout << "    parts: " << (int) bounceResult.parts.size() << ", silent: " << bounceResult.silentChannels
                              << (bounceResult.error.isNotEmpty() ? ", error: " + bounceResult.error : juce::String())
                              << ", clips added: " << clips.size() << std::endl;

                    if (clips.size() != 1)
                        return false;
                }

                return bounceResult.parts.size() == 1 && bounceResult.parts[0].seconds >= song::beatsToSeconds (H(), 410.0) - song::beatsToSeconds (H(), 408.0) - 1.0e-3;
            },
            30000 });

        steps.push_back ({ "1.8 bounce: ...everyone has the 'Cut - Kick' audio clip in its place (same insert as the kick), the pattern clip is gone, and it sounds",
            {},
            [this]
            {
                const auto hash = bounceResult.parts.empty() ? juce::String() : bounceResult.parts[0].audio.hash;
                const bool structure = everywhere ([hash] (te::Edit& e)
                {
                    auto* kick = ch (e, "Kick");
                    auto* audio = ch (e, "Cut - Kick");
                    bool patternClipAt128 = false;

                    for (auto& c : song::getClips (e))
                        if (! song::isAudioClip (c) && std::abs ((double) c[song::ids::start] - 408.0) < 1.0e-9 && (int) c[song::ids::lane] == 15)
                            patternClipAt128 = true;

                    auto clip = audioClipOf (e, hash);
                    return kick != nullptr && audio != nullptr && clip.isValid() && ! patternClipAt128
                        && (int) clip[song::ids::lane] == 15 && std::abs ((double) clip[song::ids::start] - 408.0) < 1.0e-9
                        && song::getRoute (*audio) == song::getRoute (*kick);
                });

                if (! structure || ! hasVerified (peer1, hash) || ! hasVerified (peer2, hash) || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                // With the inserts it plays through (rendered alone, a routed channel is silent).
                juce::StringArray chain { "Cut - Kick" };

                for (auto* t = song::resolveRoute (H(), *ch (H(), "Cut - Kick")); t != nullptr && ! chain.contains (t->getName()); t = song::resolveRoute (H(), *t))
                    chain.add (t->getName());

                if (! audioReady (H(), chain))
                    return false;

                const double start = song::beatsToSeconds (H(), 408.0);
                const float peak = peakIn (renderTracks (H(), chain, start, start + 1.0), 0.0, 1.0);
                std::cout << "    bounced kick peak " << peak << std::endl;
                return peak > 0.05f;
            },
            15000, 600 });

        steps.push_back ({ "1.8 bounce: peer 1 bounces the first part of the tone (fade-in, +6 dB) -> the new file has them built in",
            [this]
            {
                juce::String sid;

                for (auto& c : song::getClips (P1()))
                    if (song::isAudioClip (c) && c[song::ids::asset].toString() == cutsHash && (double) c[song::ids::offset] < 0.5)
                    {
                        sid = c[song::ids::sid].toString();
                        c.setProperty (song::ids::gain, 6.0, &P1().getUndoManager());   // back to +6 dB
                    }

                bounceDone = bounceApplied = false;
                testBouncer = std::make_unique<Bouncer> (engine, peer1.getAssetStore());
                testBouncer->start (peer1.getSync()->createSnapshot(), sid,
                                    [this] (const Bouncer::Result& r) { bounceResult = r; bounceDone = true; });
            },
            [this]
            {
                if (! bounceDone)
                    return false;

                if (! bounceApplied)
                {
                    P1().getUndoManager().beginNewTransaction();
                    bounceApplied = true;

                    if (Bouncer::apply (P1(), bounceResult).size() != 1)
                        return false;
                }

                const auto& part = bounceResult.parts[0];
                const auto file = peer1.getAssetStore().getFile (part.audio.hash);
                const float atStart = peakOf (file, 0.0, 0.02), middle = peakOf (file, 0.5, 0.9);
                std::cout << "    bounced: " << part.seconds << " s, start " << atStart << ", middle " << middle << std::endl;
                return part.seconds >= 0.999 && atStart < 0.1f * middle && middle > 0.1f && ch (P1(), "cuts (bounce)") != nullptr;
            },
            30000 });

        steps.push_back ({ "1.8 bounce: ...everyone has it",
            {},
            [this]
            {
                const auto hash = bounceResult.parts.empty() ? juce::String() : bounceResult.parts[0].audio.hash;

                if (! everywhere ([hash] (te::Edit& e) { return audioClipOf (e, hash).isValid() && ch (e, "cuts (bounce)") != nullptr; })
                     || ! hasVerified (host, hash) || ! hasVerified (peer2, hash) || ! hashesEqual() || ! compiledEqualEverywhere()
                     || ! audioReady (H(), { "cuts (bounce)" }))
                    return false;

                // Played in the song, it sounds like the clip did: faded in, 6 dB up.
                const double start = song::beatsToSeconds (H(), 400.0);
                const auto b = renderTracks (H(), { "cuts (bounce)" }, start, start + 1.0);
                const float atStart = peakIn (b, 0.0, 0.02), middle = peakIn (b, 0.5, 0.9);
                std::cout << "    in the song: start " << atStart << ", middle " << middle << " (x" << middle / cutsBaseline << " the tone as imported)" << std::endl;
                return atStart < 0.1f * middle && middle / cutsBaseline > 1.95f && middle / cutsBaseline < 2.05f;
            },
            15000, 600 });

        steps.push_back ({ "1.8 note properties: peer 2 pans the 'Cut' kick notes hard left, tunes them +50 cents and sets their release -> the same everywhere, the kick plays on the left only",
            [this]
            {
                P2().getUndoManager().beginNewTransaction();

                // Straight to the master (an insert's stereo effects would spread it), so the
                // kick's own left / right is what's measured.
                song::setRoute (P2(), *ch (P2(), "Kick"), {});

                for (auto& n : song::getNotes (pat (P2(), "Cut"), song::getChannelID (*ch (P2(), "Kick"))))
                {
                    song::setNoteProperty (P2(), n, song::NoteProperty::pan, -100);
                    song::setNoteProperty (P2(), n, song::NoteProperty::fine, 50);
                    song::setNoteProperty (P2(), n, song::NoteProperty::release, 20);
                }
            },
            [this]
            {
                const bool everywhereSet = everywhere ([] (te::Edit& e)
                {
                    const auto notes = song::getNotes (pat (e, "Cut"), song::getChannelID (*ch (e, "Kick")));

                    for (auto& n : notes)
                        if (song::getNoteProperty (n, song::NoteProperty::pan) != -100 || song::getNoteProperty (n, song::NoteProperty::fine) != 50
                             || song::getNoteProperty (n, song::NoteProperty::release) != 20)
                            return false;

                    return ! notes.isEmpty();
                });

                if (! everywhereSet || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                const auto notes = compiled (host, "Kick").joinIntoString (" | ");

                if (! notes.contains ("@411.000+0.250*100 rv=20 pan=-100 fine=50"))
                {
                    std::cout << "    compiled: " << notes << std::endl;
                    return false;
                }

                const double start = song::beatsToSeconds (H(), 411.0);
                // The kick and the inserts it plays through (rendered alone, a routed channel is silent).
                juce::StringArray chain { "Kick" };

                for (auto* t = song::resolveRoute (H(), *ch (H(), "Kick")); t != nullptr && ! chain.contains (t->getName()); t = song::resolveRoute (H(), *t))
                    chain.add (t->getName());

                if (! audioReady (H(), chain))
                    return false;

                const float left = peakIn (renderTracks (H(), chain, start, start + 0.4, false), 0.0, 0.4);
                const float right = peakIn (renderTracks (H(), chain, start, start + 0.4, true), 0.0, 0.4);
                std::cout << "    kick at beat 411: left " << left << ", right " << right << std::endl;
                return left > 0.05f && right < 0.02f * left;
            },
            8000, 600 });

        steps.push_back ({ "1.8 backups: they carry their audio (shared, not copied twice), keep the newest, drop audio only old ones used, and open after the working copy is gone",
            [this]
            {
                fourth.newProject();
                auto assetFolder = testRoot.getChildFile ("fourth-backup-assets");
                assetFolder.deleteRecursively();
                fourth.setAssetFolder (assetFolder);
                auto& store = fourth.getAssetStore();
                auto* e = fourth.getEdit();
                const auto tone = store.importAudioFile (toneFile), voice = store.importAudioFile (voiceFile);
                song::addImportedAudio (*e, tone, "tone.wav", 0, 0.0);
                song::addImportedAudio (*e, voice, "voice.wav", 1, 0.0);

                const auto folder = backups::folderForUnsaved ("Backup test", juce::Time::getCurrentTime());
                folder.deleteRecursively();
                auto audioOf = [e] { std::vector<project::AudioFile> a;
                                     for (auto& h : song::getAssetHashes (*e)) a.push_back ({ h, song::getAssetName (*e, h), false });
                                     return a; };

                // 1: both files; 2: the voice gone from the song (the tone is already there).
                const auto first = folder.getChildFile (juce::String ("Backup test (backup 1)") + appdata::songExtension);
                const auto r1 = project::save (first, e->state, store, audioOf(), true, "test", backups::knownAudio (folder), false);
                first.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::minutes (5));
                song::removeAsset (*e, voice.hash);
                const auto second = folder.getChildFile (juce::String ("Backup test (backup 2)") + appdata::songExtension);
                const auto r2 = project::save (second, e->state, store, audioOf(), true, "test", backups::knownAudio (folder), false);
                const bool bothFiles = folder.getChildFile ("Audio/voice.flac").existsAsFile() && folder.getChildFile ("Audio/tone.flac").existsAsFile();

                // Keep only the newest: the first backup and the voice (only it used) go.
                backups::prune (folder, 1);
                const bool pruned = ! first.existsAsFile() && second.existsAsFile()
                                     && ! folder.getChildFile ("Audio/voice.flac").existsAsFile() && folder.getChildFile ("Audio/tone.flac").existsAsFile();

                // The working copy goes (as when a never-saved song closes): the backup still opens with its sound.
                store.deleteFiles ({ tone.hash });
                const bool goneHere = ! store.has (tone.hash);
                const auto loaded = project::load (second, store);
                const bool restored = loaded.ok() && store.has (tone.hash) && loaded.audioRestored == 1;
                const bool listed = backups::list (folder).size() >= 1 && backups::list (folder)[0].thisSong
                                     && backups::list (folder)[0].song == "Backup test" && appdata::isBackup (second);

                std::cout << "    saved: " << r1.ok() << r2.ok() << " (2nd wrote " << r2.audioWritten << " new files), both files: " << bothFiles
                          << ", pruned: " << pruned << ", gone from the cache: " << goneHere << ", restored from the backup: " << restored
                          << ", listed: " << listed << std::endl;
                backupCheck = r1.ok() && r1.audioWritten == 2 && r2.ok() && r2.audioWritten == 0 && bothFiles && pruned && goneHere && restored && listed;
                folder.deleteRecursively();
                fourth.newProject();
            },
            [this] { return backupCheck; } });

        steps.push_back ({ "Recovery: retained plugin state survives failed, empty and cached captures",
            {},
            [this]
            {
                const auto folder = testRoot.getChildFile ("retained-" + juce::Uuid().toString());
                const auto file = folder.getChildFile ("States.cotosong");
                juce::ValueTree snapshot ("EDIT"), plugin ("PLUGIN");
                plugin.setProperty (te::IDs::type, "vst", nullptr);
                plugin.setProperty (te::IDs::id, "1234", nullptr);
                plugin.setProperty (te::IDs::uniqueId, "53544731", nullptr);
                snapshot.appendChild (plugin, nullptr);

                const auto vst3State = [] (const char* encodedComponent)
                {
                    juce::XmlElement state ("VST3PluginState");
                    if (encodedComponent != nullptr)
                        state.createNewChildElement ("IComponent")->addTextElement (encodedComponent);
                    juce::MemoryBlock bytes;
                    juce::AudioProcessor::copyXmlToBinary (state, bytes);
                    return bytes.toBase64Encoding();
                };
                const auto original = vst3State ("1.AA");
                const auto empty = vst3State ("0.");
                const auto failed = vst3State (nullptr);
                const auto key = project::pluginStateKey (plugin);
                auto& store = fourth.getAssetStore();
                project::RetainedPluginStates history;
                using Outcome = project::PluginCaptureOutcome;
                const auto now = juce::Time::getCurrentTime();
                const auto save = [&] (const juce::String& chunk, project::PluginCapture mode)
                {
                    plugin.setProperty (te::IDs::state, chunk, nullptr);
                    const project::PluginCaptureInfo capture {
                        mode, now, { { "1234", "Test VST3", project::PluginFreshness::captured, now } }
                    };
                    return project::save (file, snapshot, store, {}, false, "test", {}, false, capture, &history).ok();
                };
                const auto hasOutcome = [&] (Outcome expected, bool retained)
                {
                    const auto capture = project::readPluginCaptureInfo (file);
                    return capture.plugins.size() == 1 && capture.plugins.front().outcome == expected
                        && capture.plugins.front().hasRetainedState == retained;
                };
                const auto full = project::PluginCapture::fullPass;
                const bool valid = save (original, full) && hasOutcome (Outcome::valid, false);
                const bool keptFailed = save (failed, full) && hasOutcome (Outcome::failed, true);
                const auto reopened = project::load (file, store);
                const auto old = reopened.retainedPluginStates.find (key);
                const bool independent = reopened.ok() && reopened.song.getChild (0)[te::IDs::state].toString() == failed
                                      && old != reopened.retainedPluginStates.end() && old->second == original;
                juce::File restored;
                const auto copied = project::copyForRecovery (file, folder.getChildFile ("Recovered"), restored, true);
                const auto recover = project::load (restored, store);
                const bool explicitRestore = copied.isEmpty() && recover.ok()
                    && recover.song.getChild (0)[te::IDs::state].toString() == original
                    && project::load (file, store).song.getChild (0)[te::IDs::state].toString() == failed;
                history = reopened.retainedPluginStates;
                const bool keptEmpty = save (empty, full) && hasOutcome (Outcome::empty, true);
                const bool keptCached = save (empty, project::PluginCapture::cached) && hasOutcome (Outcome::reused, true);
                // Tracktion rewrites these on every flush (a Windows project opened on Linux, a rescan).
                const auto keyBefore = project::pluginStateKey (plugin);
                plugin.setProperty (te::IDs::filename, "/usr/lib/vst3/Other.vst3", nullptr);
                plugin.setProperty (te::IDs::name, "Renamed", nullptr);
                plugin.setProperty (te::IDs::manufacturer, "Someone else", nullptr);
                plugin.setProperty (te::IDs::uid, "ffee", nullptr);
                const bool movedSystem = project::pluginStateKey (plugin) == keyBefore
                                      && save (failed, full) && hasOutcome (Outcome::failed, true);
                plugin.setProperty (te::IDs::uniqueId, "aabbcc", nullptr);
                const bool isolated = save (failed, full) && hasOutcome (Outcome::failed, false);
                folder.deleteRecursively();
                return valid && keptFailed && independent && explicitRestore && keptEmpty && keptCached
                    && movedSystem && isolated;
            } });

        steps.push_back ({ "Recovery: retention rejects tampered archives, keeps instances apart and reports its limits",
            {},
            [this]
            {
                const auto folder = testRoot.getChildFile ("retention-hardening-" + juce::Uuid().toString());
                auto& store = fourth.getAssetStore();
                using Outcome = project::PluginCaptureOutcome;
                const auto full = project::PluginCapture::fullPass;
                const auto now = juce::Time::getCurrentTime();
                juce::StringArray problems;
                const auto expect = [&] (bool ok, const char* what) { if (! ok) problems.add (what); };

                // Synthetic plugin states, built from the layouts the wrappers write.
                const auto fxb = [] (const char* magic, size_t offset, const juce::MemoryBlock& payload, int declared = -1)
                {
                    juce::MemoryBlock header (offset, true);
                    std::memcpy (header.getData(), "CcnK", 4);
                    std::memcpy (static_cast<char*> (header.getData()) + 8, magic, 4);
                    juce::MemoryOutputStream out;
                    out.write (header.getData(), header.getSize());
                    out.writeIntBigEndian (declared >= 0 ? declared : static_cast<int> (payload.getSize()));
                    out.write (payload.getData(), payload.getSize());
                    return out.getMemoryBlock().toBase64Encoding();
                };
                const auto component = [] (const juce::MemoryBlock& processor)
                {
                    juce::MemoryOutputStream out;
                    out.write (processor.getData(), processor.getSize());
                    out.write ("PRIV", 4);
                    out.writeInt64 (0);
                    out.writeInt64 (4);
                    out.write ("JUCEPrivateData", 15);
                    return out.getMemoryBlock().toBase64Encoding();
                };
                const auto vst3 = [] (const juce::String& encodedComponent, bool withComponent = true)
                {
                    juce::XmlElement state ("VST3PluginState");
                    if (withComponent)
                        state.createNewChildElement ("IComponent")->addTextElement (encodedComponent);
                    juce::MemoryBlock bytes;
                    juce::AudioProcessor::copyXmlToBinary (state, bytes);
                    return bytes.toBase64Encoding();
                };
                const auto bytes = [] (const char* text) { return juce::MemoryBlock (text, std::strlen (text)); };
                const auto isValid = [] (const juce::String& chunk)
                {
                    project::RetainedPluginStates history;
                    project::absorbPluginStates (history, { { "k", chunk } });
                    return history.count ("k") != 0;
                };

                const auto fxbBank = fxb ("FBCh", 156, bytes ("DDDD"));
                expect (isValid (fxbBank), "an FXB bank with chunk data is valid");
                expect (isValid (fxb ("FPCh", 56, bytes ("PPPP"))), "an FXB program with chunk data is valid");
                expect (! isValid (fxb ("FBCh", 156, {})), "an FXB bank with a zero length chunk is not valid");
                expect (! isValid (fxb ("FBCh", 156, bytes ("DDDD"), 9)), "an FXB length that disagrees with its size is not valid");
                expect (! isValid (fxb ("FxBk", 156, bytes ("DDDD"))), "an FXB bank without chunk data is not valid");
                expect (! isValid (fxbBank.dropLastCharacters (6)), "a truncated FXB state is not valid");
                expect (isValid (vst3 (component (bytes ("processor")))), "a VST3 state with processor bytes is valid");
                expect (! isValid (vst3 (component ({}))), "a VST3 state with only JUCE private data is not valid");
                expect (! isValid (vst3 ({}, false)), "a VST3 state without its component is not valid");
                expect (! isValid ("3.AAAA") && ! isValid ("garbage") && ! isValid ({}), "unrecognised bytes are never valid");

                // Newest valid wins. A failed, empty or unrecognised candidate never replaces it.
                {
                    const auto first = vst3 (component (bytes ("one"))), second = vst3 (component (bytes ("two")));
                    project::RetainedPluginStates history;
                    project::absorbPluginStates (history, { { "k", first }, { "k", vst3 ({}, false) }, { "k", "garbage" } });
                    expect (history["k"] == first, "invalid candidates do not replace a valid state");
                    project::absorbPluginStates (history, { { "k", second }, { "k", component ({}) } });
                    expect (history["k"] == second, "the newest valid candidate is kept");
                }

                // Five instances: two of the same plugin, one legitimately empty, one unrecognised after a valid state.
                juce::ValueTree snapshot ("EDIT");
                const auto addPlugin = [&] (const char* id, const char* uniqueId)
                {
                    juce::ValueTree plugin ("PLUGIN");
                    plugin.setProperty (te::IDs::type, "vst", nullptr);
                    plugin.setProperty (te::IDs::id, id, nullptr);
                    plugin.setProperty (te::IDs::uniqueId, uniqueId, nullptr);
                    plugin.setProperty (te::IDs::name, id, nullptr);
                    snapshot.appendChild (plugin, nullptr);
                    return plugin;
                };
                auto a = addPlugin ("A", "53544731"), b = addPlugin ("B", "53544731"), c = addPlugin ("C", "43434343"),
                     d = addPlugin ("D", "44444444"), e = addPlugin ("E", "53544731");
                expect (project::pluginStateKey (a) != project::pluginStateKey (e), "instances of one plugin have different keys");

                const auto aOriginal = vst3 (component (bytes ("state of A"))), eOriginal = vst3 (component (bytes ("state of E")));
                const auto bFirst = vst3 (component (bytes ("B first"))), bSecond = vst3 (component (bytes ("B second")));
                const auto emptyState = vst3 ("0.");
                const auto failedState = vst3 ({}, false);
                const auto save = [&] (const juce::File& file, project::RetainedPluginStates& history, project::PluginCapture mode)
                {
                    std::vector<project::PluginStateInfo> infos;
                    for (auto child : snapshot)
                        infos.push_back ({ child[te::IDs::id].toString(), child[te::IDs::name].toString(),
                                           project::PluginFreshness::captured, now });
                    return project::save (file, snapshot, store, {}, false, "test", {}, false, { mode, now, infos }, &history).ok();
                };
                const auto info = [] (const juce::File& file, const char* id)
                {
                    for (const auto& plugin : project::readPluginCaptureInfo (file).plugins)
                        if (plugin.id == id)
                            return plugin;
                    return project::PluginStateInfo {};
                };

                const auto file1 = folder.getChildFile ("First.cotosong"), file2 = folder.getChildFile ("Second.cotosong"),
                           limited = folder.getChildFile ("Limited.cotosong");
                project::RetainedPluginStates history;
                a.setProperty (te::IDs::state, aOriginal, nullptr);
                b.setProperty (te::IDs::state, bFirst, nullptr);
                c.setProperty (te::IDs::state, emptyState, nullptr);
                d.setProperty (te::IDs::state, fxbBank, nullptr);
                e.setProperty (te::IDs::state, eOriginal, nullptr);
                expect (save (file1, history, full), "the first backup is written");
                expect (info (file1, "C").outcome == Outcome::empty && ! info (file1, "C").hasRetainedState,
                        "a legitimately empty first capture claims no retained state");
                const auto afterFirst = history;

                b.setProperty (te::IDs::state, bSecond, nullptr);
                a.setProperty (te::IDs::state, failedState, nullptr);
                d.setProperty (te::IDs::state, "3.AAAA", nullptr);
                e.setProperty (te::IDs::state, failedState, nullptr);
                expect (save (file2, history, full), "the second backup is written");
                expect (info (file2, "A").outcome == Outcome::failed && info (file2, "A").hasRetainedState, "a failed capture keeps the valid state");
                expect (info (file2, "D").outcome == Outcome::unknown && info (file2, "D").hasRetainedState, "an unrecognised capture keeps the valid state");
                expect (info (file2, "B").outcome == Outcome::valid && ! info (file2, "B").hasRetainedState, "a valid capture needs no retained state");
                expect (info (file2, "C").outcome == Outcome::empty && ! info (file2, "C").hasRetainedState, "an empty state stays empty");

                // Restoring replaces only the instances that retained a state, each with its own.
                const auto songOf = [&] (const juce::File& archive) { return project::load (archive, store).song; };
                const auto stateOf = [] (const juce::ValueTree& song, const char* id)
                {
                    for (auto child : song)
                        if (child[te::IDs::id].toString() == id)
                            return child[te::IDs::state].toString();
                    return juce::String();
                };
                const auto readText = [] (const juce::File& archive, const juce::String& name) -> juce::String
                {
                    juce::ZipFile zip (archive);
                    if (auto* entry = zip.getEntry (name))
                        if (std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (*entry) })
                            return in->readEntireStreamAsString();
                    return {};
                };
                int destinations = 0;
                const auto restore = [&] (const juce::File& archive, juce::File& copy)
                {
                    return project::copyForRecovery (archive, folder.getChildFile ("Out" + juce::String (destinations++)), copy, true);
                };
                {
                    juce::File copy;
                    const auto error = restore (file2, copy);
                    const auto song = error.isEmpty() ? songOf (copy) : juce::ValueTree();
                    expect (error.isEmpty() && song.isValid(), "an intact archive restores");
                    expect (stateOf (song, "A") == aOriginal && stateOf (song, "E") == eOriginal,
                            "two instances of one plugin each get their own retained state");
                    expect (stateOf (song, "D") == fxbBank, "a VST2 state is restored");
                    expect (stateOf (song, "B") == bSecond && stateOf (song, "C") == emptyState, "other instances keep the backup's state");
                    const auto applied = juce::parseXML (readText (copy, "info.xml"));
                    const auto* list = applied != nullptr ? applied->getChildByName ("RESTOREDPLUGINS") : nullptr;
                    expect (list != nullptr && list->getNumChildElements() == 3, "the copy records which plugins were restored");
                    expect (stateOf (songOf (file2), "A") == failedState, "the backup itself is untouched");
                }

                // The same archive after tampering: nothing is restored and nothing is half-applied.
                const auto sha = [] (const juce::String& text) { return juce::SHA256 (text.toRawUTF8(), text.getNumBytesAsUTF8()).toHexString(); };
                const auto rewrite = [&] (const juce::File& source, const juce::File& out,
                                          const std::function<void (const juce::String&, juce::String&)>& change)
                {
                    juce::ZipFile zip (source);
                    juce::ZipFile::Builder builder;
                    for (int i = 0; i < zip.getNumEntries(); ++i)
                    {
                        const auto* entry = zip.getEntry (i);
                        std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (*entry) };
                        auto text = in->readEntireStreamAsString();
                        change (entry->filename, text);
                        builder.addEntry (new juce::MemoryInputStream (text.toRawUTF8(), text.getNumBytesAsUTF8(), true), 9,
                                          entry->filename, entry->fileTime);
                    }
                    out.deleteFile();
                    juce::FileOutputStream stream (out);
                    return stream.openedOk() && builder.writeToStream (stream, nullptr);
                };
                const auto rejected = [&] (const juce::File& archive, const char* what)
                {
                    juce::File copy;
                    const auto error = restore (archive, copy);
                    expect (error.isNotEmpty() && ! copy.exists(), what);
                    expect (folder.getChildFile ("Out" + juce::String (destinations - 1))
                                .findChildFiles (juce::File::findFiles, true, "*.cotosong").isEmpty(),
                            "a rejected archive leaves no half-written copy behind");
                    // The loaded history may hold the song's own valid states, but never the retained original.
                    const auto loaded = project::load (archive, store).retainedPluginStates;
                    const auto found = loaded.find (project::pluginStateKey (a));
                    expect (found == loaded.end() || found->second != aOriginal, what);
                };
                const auto retainedXml = readText (file2, "retained-plugin-states.xml");
                expect (retainedXml.isNotEmpty(), "the archive carries a retained entry");

                // 1. A byte of the retained entry changes, the checksum in info.xml no longer matches.
                expect (rewrite (file2, folder.getChildFile ("T1.cotosong"), [&] (const juce::String& name, juce::String& text)
                        { if (name == "retained-plugin-states.xml") text += " "; }), "T1 is built");
                // 2. The entry is replaced by garbage and info.xml agrees with it.
                expect (rewrite (file2, folder.getChildFile ("T2.cotosong"), [&] (const juce::String& name, juce::String& text)
                        {
                            if (name == "retained-plugin-states.xml")
                                text = "<RETAINEDPLUGINSTATES><PLUGIN key=\"x\" replaces=\"y\">garbage</PLUGIN></RETAINEDPLUGINSTATES>";
                            if (name == "info.xml")
                                text = text.replace (sha (retainedXml), sha ("<RETAINEDPLUGINSTATES><PLUGIN key=\"x\" replaces=\"y\">garbage</PLUGIN></RETAINEDPLUGINSTATES>"));
                        }), "T2 is built");
                // 3. The state to replace is no longer the one the entry was written for.
                juce::String replaced;
                expect (rewrite (file2, folder.getChildFile ("T3.cotosong"), [&] (const juce::String& name, juce::String& text)
                        {
                            if (name == "retained-plugin-states.xml")
                            {
                                text = text.replaceFirstOccurrenceOf ("replaces=\"", "replaces=\"0");
                                replaced = text;
                            }
                        }), "T3 is built");
                expect (rewrite (folder.getChildFile ("T3.cotosong"), folder.getChildFile ("T3b.cotosong"),
                                 [&] (const juce::String& name, juce::String& text)
                                 { if (name == "info.xml") text = text.replace (sha (retainedXml), sha (replaced)); }), "T3b is built");
                // 4. song.xml changes and info.xml is not updated.
                expect (rewrite (file2, folder.getChildFile ("T4.cotosong"), [&] (const juce::String& name, juce::String& text)
                        { if (name == "song.xml") text += "\n"; }), "T4 is built");
                // 5. A truncated file.
                {
                    juce::MemoryBlock all;
                    expect (file2.loadFileAsData (all), "the archive can be read");
                    all.setSize (all.getSize() / 2, false);
                    expect (folder.getChildFile ("T5.cotosong").replaceWithData (all.getData(), all.getSize()), "T5 is built");
                }
                rejected (folder.getChildFile ("T1.cotosong"), "a retained entry that fails its checksum restores nothing");
                rejected (folder.getChildFile ("T2.cotosong"), "an entry with unrecognised or unmatched states restores nothing");
                {
                    // One entry written for a different state is skipped alone. The others still apply.
                    juce::File copy;
                    const auto error = restore (folder.getChildFile ("T3b.cotosong"), copy);
                    const auto song = error.isEmpty() ? songOf (copy) : juce::ValueTree();
                    expect (error.isEmpty() && stateOf (song, "A") == failedState && stateOf (song, "E") == eOriginal
                                && stateOf (song, "D") == fxbBank,
                            "a state written for another captured state is skipped and only that one");
                }
                rejected (folder.getChildFile ("T4.cotosong"), "a song changed behind info.xml is not a valid recovery source");
                rejected (folder.getChildFile ("T5.cotosong"), "a truncated archive is not a valid recovery source");

                // Size limit: what does not fit is reported, stays in memory and is kept by the next backup.
                {
                    struct Restore
                    {
                        ~Restore() { project::retainedArchiveLimit() = value; }
                        juce::int64 value = project::retainedArchiveLimit();
                    } guard;
                    project::retainedArchiveLimit() = aOriginal.getNumBytesAsUTF8() + 1;
                    auto smaller = afterFirst;
                    b.setProperty (te::IDs::state, bSecond, nullptr);
                    expect (save (limited, smaller, full), "a backup over the size limit is still written");
                    const auto kept = info (limited, "A"), droppedD = info (limited, "D"), droppedE = info (limited, "E");
                    const int fitted = (kept.hasRetainedState ? 1 : 0) + (droppedD.hasRetainedState ? 1 : 0) + (droppedE.hasRetainedState ? 1 : 0);
                    const int omitted = (kept.retentionOmitted ? 1 : 0) + (droppedD.retentionOmitted ? 1 : 0) + (droppedE.retentionOmitted ? 1 : 0);
                    expect (fitted == 1 && omitted == 2, "one state fits and the others are reported as omitted");
                    expect (smaller.count (project::pluginStateKey (a)) == 1 && smaller.count (project::pluginStateKey (d)) == 1
                                && smaller.count (project::pluginStateKey (e)) == 1,
                            "the states that did not fit stay in memory");
                    const auto raw = juce::parseXML (readText (limited, "info.xml"));
                    expect (raw != nullptr && raw->getIntAttribute ("retainedPluginStatesOmitted") == 2, "info.xml counts the omitted states");
                    project::retainedArchiveLimit() = guard.value;
                    const auto again = folder.getChildFile ("Again.cotosong");
                    expect (save (again, smaller, full) && info (again, "A").hasRetainedState && info (again, "D").hasRetainedState
                                && info (again, "E").hasRetainedState && ! info (again, "E").retentionOmitted,
                            "the next backup keeps every state that did not fit before");
                }

                folder.deleteRecursively();
                for (const auto& problem : problems)
                    std::cout << "    retention: " << problem << std::endl;
                return problems.isEmpty();
            } });

        auto followPassed = std::make_shared<bool> (false);
        steps.push_back ({ "Recovery: retention follows a plugin through a resync and through delete, undo and an empty capture",
            [this, followPassed]
            {
                auto& store = fourth.getAssetStore();
                if (fourth.newProject().isNotEmpty() || fourth.getEdit() == nullptr)
                {
                    std::cout << "    could not start a project for the retention test" << std::endl;
                    return;
                }

                auto& edit = *fourth.getEdit();
                collab::EditSync sync (edit);
                const auto folder = testRoot.getChildFile ("retention-follow-" + juce::Uuid().toString());
                const auto now = juce::Time::getCurrentTime();
                juce::StringArray problems;
                const auto expect = [&] (bool ok, const char* what) { if (! ok) problems.add (what); };

                const auto vst3 = [] (const char* text, bool withComponent)
                {
                    juce::MemoryOutputStream component;
                    component.write (text, std::strlen (text));
                    component.write ("PRIV", 4);
                    component.writeInt64 (0);
                    component.writeInt64 (4);
                    component.write ("JUCEPrivateData", 15);
                    juce::XmlElement state ("VST3PluginState");
                    if (withComponent)
                        state.createNewChildElement ("IComponent")->addTextElement (component.getMemoryBlock().toBase64Encoding());
                    juce::MemoryBlock bytes;
                    juce::AudioProcessor::copyXmlToBinary (state, bytes);
                    return bytes.toBase64Encoding();
                };
                const auto first = vst3 ("state one", true), second = vst3 ("state two", true), failed = vst3 ("", false);

                juce::ValueTree plugin (te::IDs::PLUGIN);
                plugin.setProperty (te::IDs::type, "vst", nullptr);
                plugin.setProperty (te::IDs::id, "follow-plugin", nullptr);
                plugin.setProperty (te::IDs::name, "Follow", nullptr);
                plugin.setProperty (te::IDs::uniqueId, "464f4c4c", nullptr);
                plugin.setProperty (te::IDs::state, first, nullptr);
                edit.state.appendChild (plugin, nullptr);
                // Force the notification order with a second valid ID. During a real insertion
                // Tracktion replaces the provisional ID only when it is invalid.
                edit.createNewItemID().writeID (plugin, nullptr);

                // A backup of the plugin carrying `chunk`, written the way Session writes one.
                const auto backup = [&] (const juce::File& file, const juce::String& chunk, project::RetainedPluginStates& history,
                                         const std::vector<project::PluginStateCandidate>& previous)
                {
                    juce::ValueTree snapshot ("EDIT");
                    auto copy = plugin.createCopy();
                    copy.setProperty (te::IDs::state, chunk, nullptr);
                    snapshot.appendChild (copy, nullptr);
                    // Tracktion can rewrite a node's id when it joins the edit, so describe the id it really has.
                    const project::PluginCaptureInfo capture {
                        project::PluginCapture::fullPass, now,
                        { { copy[te::IDs::id].toString(), "Follow", project::PluginFreshness::captured, now } }
                    };
                    return project::save (file, snapshot, store, {}, false, "test", {}, false, capture, &history, previous).ok();
                };
                int destinations = 0;
                const auto restoredState = [&] (const juce::File& file)
                {
                    juce::File copy;
                    if (project::copyForRecovery (file, folder.getChildFile ("Out" + juce::String (destinations++)), copy, true).isNotEmpty())
                        return juce::String ("<not restored>");

                    return project::load (copy, store).song.getChild (0)[te::IDs::state].toString();
                };
                const auto retained = [] (const juce::File& file)
                {
                    const auto info = project::readPluginCaptureInfo (file);
                    const bool ok = info.plugins.size() == 1 && info.plugins.front().hasRetainedState
                                 && info.plugins.front().outcome != project::PluginCaptureOutcome::valid;
                    if (! ok)
                        std::cout << "    " << file.getFileName() << ": " << info.plugins.size() << " plugins described"
                                  << (info.plugins.empty() ? juce::String()
                                                           : ", retained " + juce::String (info.plugins.front().hasRetainedState ? 1 : 0)
                                                             + ", outcome " + juce::String (static_cast<int> (info.plugins.front().outcome)))
                                  << std::endl;
                    return ok;
                };

                // 1. The song is replaced by a fresh copy of itself (a resync). The plugin went from
                //    one valid state to another, and the copy arrives with a failed capture.
                project::RetainedPluginStates history;
                expect (backup (folder.getChildFile ("One.cotosong"), first, history, sync.takePreviousPluginStates()),
                        "the first backup is written");
                plugin.setProperty (te::IDs::state, second, nullptr);
                const auto handover = sync.takePluginStatesForHandover();
                expect (handover.size() == 2 && handover[0].chunk == first && handover[1].chunk == second,
                        "the handover carries the replaced state and then the current one");
                project::absorbPluginStates (history, handover);   // what Session::installEdit queues for the file worker
                const auto afterResync = folder.getChildFile ("AfterResync.cotosong");
                expect (backup (afterResync, failed, history, {}) && retained (afterResync),
                        "a failed capture after a resync keeps a state");
                expect (restoredState (afterResync) == second,
                        "the last valid state survives a resync, not only the one before it");

                // 2. Delete the plugin, undo the delete, then an empty capture arrives.
                auto& undo = edit.getUndoManager();
                undo.beginNewTransaction();
                edit.state.removeChild (plugin, &undo);
                sync.takePreviousPluginStates();   // the plugin is gone, so the tracker forgets it
                undo.undo();
                expect (plugin.getParent() == edit.state, "undo brings the plugin back");
                plugin.setProperty (te::IDs::state, failed, nullptr);
                const auto previous = sync.takePreviousPluginStates();
                expect (previous.size() == 1 && previous.front().chunk == second,
                        "the state a plugin came back with is known when it is replaced");
                project::RetainedPluginStates fresh;
                const auto afterUndo = folder.getChildFile ("AfterUndo.cotosong");
                expect (backup (afterUndo, failed, fresh, previous) && retained (afterUndo),
                        "an empty capture after delete and undo keeps a state");
                expect (restoredState (afterUndo) == second, "the state from before the delete is restored");

                edit.state.removeChild (plugin, nullptr);
                folder.deleteRecursively();
                for (const auto& problem : problems)
                    std::cout << "    retention: " << problem << std::endl;
                *followPassed = problems.isEmpty();
            },
            [followPassed] { return *followPassed; }, 15000 });

        // A real plugin behind yabridge (--bridged=<module>): real captures through the bridge, a failed
        // capture simulated with the empty wrapper the host writes, and the state restored into the plugin.
        auto bridgedPassed = std::make_shared<bool> (false);
        if (bridgedFile.exists())
            steps.push_back ({ "Recovery: retention with a bridged plugin",
                [this, bridgedPassed]
                {
                    auto& pm = engine.getPluginManager();
                    const juce::String formatName = bridgedFile.hasFileExtension ("vst3") ? "VST3" : "VST";
                    juce::OwnedArray<juce::PluginDescription> found;
                    for (auto* candidate : pm.pluginFormatManager.getFormats())
                        if (candidate->getName() == formatName)
                            candidate->findAllTypesForFile (found, bridgedFile.getFullPathName());

                    if (found.isEmpty() || fourth.newProject().isNotEmpty())
                    {
                        std::cout << "    could not scan " << bridgedFile.getFullPathName() << std::endl;
                        return;
                    }

                    pm.knownPluginList.addType (*found[0]);
                    auto& edit = *fourth.getEdit();
                    auto* insert = song::addInsert (edit, "Bridged bus");
                    te::Plugin::Ptr plugin;
                    if (insert != nullptr)
                        plugin = song::addInsertEffect (*insert, *found[0]);

                    auto* external = dynamic_cast<te::ExternalPlugin*> (plugin.get());
                    if (external == nullptr || external->getAudioPluginInstance() == nullptr)
                    {
                        std::cout << "    the bridged plugin did not load" << std::endl;
                        return;
                    }

                    auto& store = fourth.getAssetStore();
                    collab::EditSync sync (edit);
                    const auto folder = testRoot.getChildFile ("retention-bridged-" + juce::Uuid().toString());
                    const auto now = juce::Time::getCurrentTime();
                    juce::StringArray problems;
                    const auto expect = [&] (bool ok, const char* what) { if (! ok) problems.add (what); };
                    const auto id = external->state[te::IDs::id].toString();
                    const auto stateIn = [&] (const juce::ValueTree& song)
                    {
                        juce::String result;
                        const auto find = [&] (const auto& self, const juce::ValueTree& node) -> void
                        {
                            if (node.hasType (te::IDs::PLUGIN) && node[te::IDs::id].toString() == id)
                                result = node[te::IDs::state].toString();
                            for (const auto& child : node)
                                self (self, child);
                        };
                        find (find, song);
                        return result;
                    };
                    const auto isValid = [] (const juce::String& chunk)
                    {
                        project::RetainedPluginStates history;
                        project::absorbPluginStates (history, { { "k", chunk } });
                        return history.count ("k") != 0;
                    };

                    // Prefer a global control even when the initial preset has no active bands.
                    auto& instance = *external->getAudioPluginInstance();
                    const auto& liveParameters = instance.getParameters();
                    auto selected = std::find_if (liveParameters.begin(), liveParameters.end(), [] (auto* parameter)
                    {
                        const auto name = parameter->getName (64);
                        return name.equalsIgnoreCase ("Output Level") || name.equalsIgnoreCase ("Output Gain");
                    });
                    if (selected == liveParameters.end())
                        selected = std::find_if (liveParameters.begin(), liveParameters.end(), [] (auto* parameter)
                        {
                            return parameter->isAutomatable() && ! parameter->isMetaParameter();
                        });
                    auto* liveParameter = selected != liveParameters.end() ? *selected : nullptr;

                    // Capture a non-default value so resetting the active preset cannot pass the test.
                    constexpr int blockSize = 256;
                    instance.prepareToPlay (44100.0, blockSize);
                    juce::AudioBuffer<float> block (juce::jmax (1, instance.getTotalNumInputChannels(),
                                                                   instance.getTotalNumOutputChannels()), blockSize);
                    const auto processParameterChange = [&]
                    {
                        // VST3 delivers queued parameter changes to its processor in an audio block.
                        block.clear();
                        juce::MidiBuffer midi;
                        instance.processBlock (block, midi);
                    };
                    const auto chunk1 = stateIn (sync.createSnapshot());
                    expect (isValid (chunk1), "the first capture through the bridge is a recognised state");
                    if (liveParameter != nullptr)
                    {
                        const auto defaultValue = liveParameter->getDefaultValue();
                        const auto initialValue = liveParameter->getValue();
                        const auto target = defaultValue > 0.5f ? 0.27f : 0.73f;
                        liveParameter->setValueNotifyingHost (target);
                        processParameterChange();
                        expect (std::abs (liveParameter->getValue() - defaultValue) > 0.05f
                                    && std::abs (liveParameter->getValue() - initialValue) > 0.05f,
                                "the live parameter is set away from its initial and default values");
                    }
                    else
                        std::cout << "    live parameter check skipped: the plugin exposes no suitable parameter" << std::endl;

                    const auto chunk2 = stateIn (sync.createSnapshot());
                    expect (isValid (chunk2), "the second capture through the bridge is a recognised state");
                    if (liveParameter != nullptr)
                        expect (chunk1 != chunk2, "the parameter edit produces a different state");
                    const auto savedValue = liveParameter != nullptr ? liveParameter->getValue() : 0.0f;

                    // A failed capture: what the host wrapper stores when the plugin returns nothing.
                    juce::String failed;
                    if (formatName == "VST3")
                    {
                        juce::XmlElement empty ("VST3PluginState");
                        juce::MemoryBlock bytes;
                        juce::AudioProcessor::copyXmlToBinary (empty, bytes);
                        failed = bytes.toBase64Encoding();
                    }
                    else
                    {
                        juce::MemoryBlock header (156, true), bank;
                        std::memcpy (header.getData(), "CcnK", 4);
                        std::memcpy (static_cast<char*> (header.getData()) + 8, "FBCh", 4);
                        bank = header;
                        const char zeroLength[4] = { 0, 0, 0, 0 };
                        bank.append (zeroLength, 4);
                        failed = bank.toBase64Encoding();
                    }

                    external->state.setProperty (te::IDs::state, failed, nullptr);
                    const auto previous = sync.takePreviousPluginStates();
                    expect (! previous.empty() && previous.back().chunk == chunk2, "the state before the failure is tracked");

                    const auto cached = sync.copyPersistableState();
                    expect (stateIn (cached) == failed && ! isValid (failed), "the failed capture is not mistaken for a valid state");
                    project::RetainedPluginStates history;
                    const auto file = folder.getChildFile ("Bridged.cotosong");
                    const auto saved = project::save (file, cached, store, {}, false, "test", {}, false,
                                                      { project::PluginCapture::fullPass, now, sync.describePluginStates (cached) },
                                                      &history, previous);
                    const auto described = project::readPluginCaptureInfo (file);
                    expect (saved.ok() && described.plugins.size() == 1 && described.plugins.front().hasRetainedState,
                            "the backup keeps the last valid state of the bridged plugin");

                    juce::File copy;
                    const auto copied = project::copyForRecovery (file, folder.getChildFile ("Recovered"), copy, true);
                    const auto restored = copied.isEmpty() ? stateIn (project::load (copy, store).song) : juce::String();
                    expect (restored == chunk2, "the recovered copy holds the state from before the failure");

                    // Move a live parameter to prove that reapplying the block changes the instance.
                    if (liveParameter != nullptr)
                    {
                        liveParameter->setValueNotifyingHost (savedValue > 0.5f ? 0.1f : 0.9f);
                        processParameterChange();
                        const auto movedValue = liveParameter->getValue();
                        std::cout << "    bridged " << liveParameter->getName (64) << ": saved " << savedValue
                                  << ", moved to " << movedValue << std::endl;
                        expect (std::abs (movedValue - savedValue) > 0.05f, "a live parameter changes before restoring");
                    }

                    external->state.setProperty (te::IDs::state, restored, nullptr);
                    external->restorePluginStateFromValueTree (external->state);
                    const auto again = stateIn (sync.createSnapshot());
                    expect (again.isNotEmpty() && isValid (again), "the plugin accepts the restored state and captures it again");
                    if (liveParameter != nullptr)
                    {
                        const auto restoredValue = liveParameter->getValue();
                        std::cout << "    bridged " << liveParameter->getName (64) << ": restored " << restoredValue << std::endl;
                        expect (std::abs (restoredValue - savedValue) < 0.005f, "the live parameter returns to its saved value");
                    }

                    folder.deleteRecursively();
                    for (const auto& problem : problems)
                        std::cout << "    retention: " << problem << std::endl;
                    *bridgedPassed = problems.isEmpty();
                },
                [bridgedPassed] { return *bridgedPassed; }, 90000 });

        steps.push_back ({ "Recovery: valid backup survives corruption and copies plugin state, automation and audio",
            {},
            [this]
            {
                const auto folder = testRoot.getChildFile ("recovery-fixture-" + juce::Uuid().toString());
                const auto backup = folder.getChildFile ("Backups/Synthetic.cotosong");
                const auto broken = backup.getSiblingFile ("Truncated.cotosong");
                const auto original = folder.getChildFile ("Projects/Synthetic/Synthetic.cotosong");
                juce::ValueTree snapshot ("EDIT"), plugin ("PLUGIN"), curve ("AUTOMATIONCURVE");
                plugin.setProperty ("type", "vst", nullptr);
                plugin.setProperty ("uniqueId", "aabbcc", nullptr);
                plugin.setProperty ("state", "4.ABCDE", nullptr);
                curve.setProperty ("paramID", "Gain", nullptr);
                curve.appendChild (te::createValueTree ("POINT", "t", 0.75, "v", 0.42), nullptr);
                plugin.appendChild (curve, nullptr);
                snapshot.appendChild (plugin, nullptr);

                auto& store = fourth.getAssetStore();
                const auto tone = store.importAudioFile (toneFile);
                const std::vector<project::AudioFile> audio { { tone.hash, "Recorded tone.wav", true } };
                const auto previousCapture = juce::Time (2026, 11, 7, 9, 30, 0, 0, false);
                const project::PluginCaptureInfo capture {
                    project::PluginCapture::cached, previousCapture,
                    { { "17", "Test VST", project::PluginFreshness::changeReported, previousCapture } }
                };
                const auto saved = project::save (backup, snapshot, store, audio, true, "test", {}, true, capture);
                const auto bytes = AssetStore::fingerprint (backup);
                const auto take = backup.getParentDirectory().getChildFile ("Takes/Recorded tone.flac");
                if (! saved.ok() || saved.audioIncluded != 1 || ! broken.replaceWithText ("PK incomplete")
                    || ! original.getParentDirectory().createDirectory() || ! original.replaceWithText ("original sentinel"))
                    return false;

                broken.setLastModificationTime (juce::Time::getCurrentTime() + juce::RelativeTime::seconds (2));
                const auto badSave = project::save (backup, juce::ValueTree ("BROKEN"), store, audio, true, "test");
                backups::prune (backup.getParentDirectory(), 1);
                if (badSave.ok() || AssetStore::fingerprint (backup) != bytes
                    || backups::latestValid (backup.getParentDirectory()) != backup
                    || project::isValidRecoveryArchive (broken) || ! take.existsAsFile())
                    return false;

                juce::File copy;
                const auto copied = project::copyForRecovery (backup, original.getParentDirectory().getParentDirectory(), copy);
                const auto result = project::load (copy, store);
                const auto copiedCapture = project::readPluginCaptureInfo (copy);
                const auto copiedTake = copy.getParentDirectory().getChildFile ("Takes/Recorded tone.flac");
                const bool intact = copied.isEmpty() && result.ok() && result.song.isEquivalentTo (snapshot)
                                 && AssetStore::fingerprint (copy) == bytes && AssetStore::fingerprint (copiedTake) == tone.hash
                                 && AssetStore::fingerprint (take) == tone.hash && original.loadFileAsString() == "original sentinel"
                                 && copiedCapture.capture == project::PluginCapture::cached
                                 && copiedCapture.lastFullPass == previousCapture
                                 && copiedCapture.plugins.size() == 1
                                 && copiedCapture.plugins.front().id == "17"
                                 && copiedCapture.plugins.front().freshness == project::PluginFreshness::changeReported
                                 && copiedCapture.plugins.front().capturedAt == previousCapture;

                // The recovered take must have independent bytes even when source and destination share a drive.
                const bool independent = copiedTake.replaceWithText ("changed copy") && AssetStore::fingerprint (take) == tone.hash;

                const std::vector<project::AudioFile> unavailable { { juce::Uuid().toString(), "Still arriving.wav", false } };
                const auto olderPartial = backup.getSiblingFile ("Partial 1.cotosong");
                const auto newerPartial = backup.getSiblingFile ("Partial 2.cotosong");
                const auto p1 = project::save (olderPartial, snapshot, store, unavailable, true, "test");
                const auto p2 = project::save (newerPartial, snapshot, store, unavailable, true, "test");
                const auto legacyCapture = project::readPluginCaptureInfo (newerPartial);
                olderPartial.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::seconds (60));
                backups::prune (backup.getParentDirectory(), 1);
                const bool keptFullAndLatestPartial = p1.ok() && p2.ok() && p1.audioMissing == 1 && p2.audioMissing == 1
                                                  && ! olderPartial.existsAsFile() && newerPartial.existsAsFile()
                                                  && project::isValidRecoveryArchive (backup, true)
                                                  && AssetStore::fingerprint (take) == tone.hash
                                                  && legacyCapture.capture == project::PluginCapture::unknown
                                                  && legacyCapture.lastFullPass == juce::Time();
                folder.deleteRecursively();
                return intact && independent && keptFullAndLatestPartial;
            } });

        steps.push_back ({ "Watchdog: responsive, possible stall, recovery and suspended sampling", {},
            []
            {
                using recovery::Watchdog;
                using namespace std::chrono_literals;
                const auto started = Watchdog::Clock::time_point {};
                const auto at = [started] (Watchdog::Duration elapsed) { return started + elapsed; };
                Watchdog::Monitor monitor (started, 1500ms, 1000ms, 750ms);
                for (std::uint64_t beat = 1; beat <= 2400; ++beat)
                    if (monitor.sample (at (250ms * static_cast<int> (beat)), beat))
                        return false;

                auto now = at (600000ms);
                const auto wake = [&] (Watchdog::Duration gap, std::uint64_t beat = 2400)
                {
                    now += gap;
                    return monitor.sample (now, beat);
                };

                // Near the threshold, then a long scheduling gap (as on suspend).
                if (wake (500ms) || wake (500ms) || wake (500ms, 2401)
                    || wake (500ms, 2401) || wake (30000ms, 2401)
                    || wake (500ms, 2401) || wake (500ms, 2401))
                    return false;

                const auto suspected = wake (500ms, 2401);
                if (! suspected || ! suspected->first || suspected->recovered || suspected->duration != 1500ms
                    || wake (500ms, 2401) || wake (30000ms, 2401))
                    return false;

                const auto ongoing = wake (500ms, 2401);
                if (! ongoing || ongoing->first || ongoing->recovered || ongoing->duration != 2500ms)
                    return false;

                const auto recovered = wake (500ms, 2402);
                return recovered && recovered->recovered && ! recovered->first && recovered->duration == 3000ms
                       && ! wake (500ms, 2403);
            } });

        steps.push_back ({ "Watchdog: a real worker reports a stall and its recovery, and stops cleanly", {},
            []
            {
                using recovery::Watchdog;
                using namespace std::chrono_literals;
                std::mutex mutex;
                std::vector<Watchdog::Report> reports;
                Watchdog watchdog ([&] (Watchdog::Report report)
                                   {
                                       std::lock_guard lock (mutex);
                                       reports.push_back (report);
                                       return true;
                                   },
                                   { 100ms, 600ms, 400ms });

                const auto count = [&] { std::lock_guard lock (mutex); return reports.size(); };

                // A responsive interface (a pulse every 100 ms) must stay silent.
                for (int i = 0; i < 20; ++i)
                {
                    watchdog.pulse();
                    juce::Thread::sleep (100);
                }

                if (count() != 0)
                    return false;

                // Then a stall: no pulses until the worker reports it.
                const auto waitFor = [] (const std::function<bool()>& done)
                {
                    for (int i = 0; i < 200 && ! done(); ++i)
                        juce::Thread::sleep (50);
                    return done();
                };

                if (! waitFor ([&] { return count() >= 2; }))
                    return false;

                watchdog.pulse();   // the interface answers again
                if (! waitFor ([&]
                               {
                                   std::lock_guard lock (mutex);
                                   return reports.back().recovered;
                               }))
                    return false;

                watchdog.stop();
                watchdog.stop();   // stopping twice is harmless

                std::lock_guard lock (mutex);
                return reports.front().first && ! reports.front().recovered
                       && reports.front().duration >= 600ms
                       && ! reports.back().first && reports.back().recovered
                       && watchdog.peakSilence() >= 600ms && ! watchdog.failedToPersist();
            } });

        steps.push_back ({ "Recovery: abandoned temporaries and orphan locks are swept, live ones are kept", {},
            []
            {
                const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cotostudio-sweep-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
                if (! folder.createDirectory())
                    return false;

                const auto make = [&] (const char* name) { auto f = folder.getChildFile (name); f.replaceWithText ("x"); return f; };
                const auto staleTemporary = make ("old.json.tmp");
                const auto freshTemporary = make ("new.json.tmp");
                const auto marker = make ("live.json");
                staleTemporary.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::hours (2));

                recovery::sweepAbandonedFiles (folder, juce::RelativeTime::minutes (10));
                bool ok = ! staleTemporary.exists() && freshTemporary.existsAsFile() && marker.existsAsFile();

               #if JUCE_LINUX
                const auto orphan = make ("orphan.lock");
                const auto freshOrphan = make ("starting.lock");   // a session that is starting right now
                const auto withMarker = make ("live.lock");
                orphan.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::hours (2));
                const auto orphanReport = make ("gone.stall");
                orphanReport.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::hours (2));
                const auto liveReport = make ("live.stall");
                // (A lock held by another process is checked with two real instances: fcntl locks
                // never conflict inside one process, so this test cannot stand in for that.)
                recovery::sweepAbandonedFiles (folder, juce::RelativeTime::minutes (10));
                ok = ok && ! orphan.exists() && freshOrphan.existsAsFile() && withMarker.existsAsFile()
                       && ! orphanReport.exists() && liveReport.existsAsFile();
               #endif

                folder.deleteRecursively();
                return ok;
            } });

        steps.push_back (safeModeRoundTrip ("VST2", vst2File));
        steps.push_back (safeModeRoundTrip ("VST3", pluginFile));

        //==============================================================================
        // 1.10: importing a beat from FL Studio
        steps.push_back ({ "1.10 FL beat import: an .flp with a sampler (its sound next to the .flp), an audio clip, a pattern with note properties and a trimmed clip -> the same beat here",
            {},
            [this]
            {
                // The project's folder: the .flp, and its sounds in Samples\ and Audio\ (FL saved other paths).
                auto folder = testRoot.getChildFile ("fl-beat");
                folder.deleteRecursively();
                folder.getChildFile ("Samples").createDirectory();
                folder.getChildFile ("Audio").createDirectory();
                writeTestWav (folder.getChildFile ("Samples").getChildFile ("Sad 808.wav"), 1.0, 55.0, false);
                writeTestWav (folder.getChildFile ("Audio").getChildFile ("vox.wav"), 3.0, 330.0, false);

                FlpWriter w;
                auto version = FlpWriter::text8 ("26.1.5.0");
                version.append ("\0", 1);
                w.dataEvent (199, version);
                w.dwordEvent (156, 120000);

                // A pattern's notes come first (as FL writes them): two 808 notes.
                auto note = [] (juce::MemoryOutputStream& o, int pos, int channel, int length, int key, int fine, int pan, int velocity)
                {
                    o.writeInt (pos);  o.writeShort (0x4000);  o.writeShort ((short) channel);  o.writeInt (length);
                    o.writeShort ((short) key);  o.writeShort (0);
                    o.writeByte ((char) fine);  o.writeByte (0);  o.writeByte (64);  o.writeByte (0);
                    o.writeByte ((char) pan);  o.writeByte ((char) velocity);  o.writeByte ((char) 128);  o.writeByte ((char) 128);
                };
                juce::MemoryOutputStream notes;
                note (notes, 0, 0, 48, 62, 120, 64, 100);      // beat 0, half a beat, D5
                note (notes, 96, 0, 96, 65, 240, 0, 90);       // beat 1, one beat, F5, +100 cents, hard left
                w.wordEvent (65, 1);
                w.dataEvent (224, notes.getMemoryBlock());

                // Channel 0: a sampler with FL's volume envelope on, through insert 1.
                juce::MemoryBlock levels (24, true), envelope (68, true), envelopeOn (68, true);
                const int pan = 6400, vol = 10000, on = -1;
                levels.copyFrom (&pan, 0, 4);  levels.copyFrom (&vol, 4, 4);
                envelopeOn.copyFrom (&on, 4, 4);

                w.wordEvent (64, 0);
                w.byteEvent (21, 0);
                w.textEvent (201, "");
                w.textEvent (203, "Sad 808");
                w.textEvent (196, "%FLStudioFactoryData%\\Projects\\my beat\\Samples\\Sad 808.wav");
                w.wordEvent (104, 1);
                w.dataEvent (219, levels);
                w.dataEvent (218, envelope);
                w.dataEvent (218, envelopeOn);
                w.wordEvent (65, 1);
                w.textEvent (193, "808 line");

                // Channel 1: an audio clip channel to the master.
                w.wordEvent (64, 1);
                w.byteEvent (21, 4);
                w.textEvent (201, "");
                w.textEvent (203, "Vox");
                w.textEvent (196, "%FLStudioFactoryData%\\Projects\\my beat\\Audio\\vox.wav");
                w.wordEvent (104, 0);
                w.dataEvent (219, levels);

                // The playlist: the pattern on track 3 at beat 4, trimmed to start 1 beat in and
                // last 6 beats; the audio on track 4 at beat 2, starting 0.5 s into the file, 2 beats long.
                auto item = [] (juce::MemoryOutputStream& o, int pos, int what, int length, int track, const void* trim)
                {
                    o.writeInt (pos);  o.writeShort (20480);  o.writeShort ((short) what);  o.writeInt (length);
                    o.writeShort ((short) (499 - track));  o.writeShort (0);
                    for (int i = 0; i < 8; ++i) o.writeByte (0);
                    o.write (trim, 8);
                    for (int i = 32; i < 88; ++i) o.writeByte (0);
                };
                juce::MemoryOutputStream items;
                const int patternTrim[] = { 96, 672 };
                const float audioTrim[] = { 500.0f, 1500.0f };
                item (items, 384, 20480 + 1, 576, 2, patternTrim);
                item (items, 192, 1, 192, 3, audioTrim);
                w.wordEvent (99, 0);
                w.dataEvent (233, items.getMemoryBlock());

                // A mixer: the master and insert 1 (where the 808 plays).
                auto header = [&w] (const juce::String& name) { if (name.isNotEmpty()) w.textEvent (204, name); w.dataEvent (236, juce::MemoryBlock (12, true)); };
                auto routing = [&w] (std::initializer_list<int> to) { juce::MemoryBlock r (4, true); for (auto t : to) r[(size_t) t] = 1; w.dataEvent (235, r); };
                header ({});   routing ({});
                header ({});   routing ({ 0 });

                const auto flp = folder.getChildFile ("my beat.flp");
                const auto bytes = w.finish();
                flp.replaceWithData (bytes.getData(), bytes.getSize());

                flimport::Project project;
                const auto error = flimport::parse (flp, project);
                project.findSamples (flp);

                auto edit = te::createEmptyEdit (engine, juce::File());
                for (auto* t : te::getAudioTracks (*edit))
                    edit->deleteTrack (t);

                flimport::Options options;
                options.inserts = project.getUsedInserts();
                options.assets = &fourth.getAssetStore();
                const auto report = flimport::apply (*edit, project, options);

                auto* bass = ch (*edit, "Sad 808");
                auto* vox = ch (*edit, "Vox");
                auto* sampler = bass != nullptr ? dynamic_cast<SamplerPlugin*> (song::getInstrument (*bass)) : nullptr;
                auto pattern = pat (*edit, "808 line");
                auto* insert1 = song::findInsertNamed (*edit, "Insert 1");
                const auto bassNotes = bass != nullptr && pattern.isValid() ? song::getNotes (pattern, song::getChannelID (*bass)) : juce::Array<juce::ValueTree>();

                juce::ValueTree patternClip, audioClip;
                for (auto& c : song::getClips (*edit))
                    (song::isAudioClip (c) ? audioClip : patternClip) = c;

                auto near = [] (double a, double b) { return std::abs (a - b) < 1.0e-6; };
                const bool channels = bass != nullptr && vox != nullptr && sampler != nullptr && sampler->getAsset().isNotEmpty()
                                      && sampler->noteLengthValue.get() && insert1 != nullptr && song::getRoute (*bass) == insert1->itemID.toString();
                const bool notesOk = bassNotes.size() == 2 && near (bassNotes[0][song::ids::b], 0.0) && near (bassNotes[0][song::ids::l], 0.5)
                                     && (int) bassNotes[0][song::ids::p] == 62 && near (bassNotes[1][song::ids::b], 1.0)
                                     && (int) bassNotes[1][song::ids::p] == 65 && (int) bassNotes[1][song::ids::v] == 90
                                     && song::getNoteProperty (bassNotes[1], song::NoteProperty::pan) == -100
                                     && song::getNoteProperty (bassNotes[1], song::NoteProperty::fine) == 100;
                const bool clipsOk = patternClip.isValid() && (int) patternClip[song::ids::lane] == 2 && near (patternClip[song::ids::start], 4.0)
                                     && near (song::getClipLength (*edit, patternClip), 6.0) && near (song::getPatternOffset (patternClip), 1.0)
                                     && audioClip.isValid() && (int) audioClip[song::ids::lane] == 3 && near (audioClip[song::ids::start], 2.0)
                                     && near (audioClip[song::ids::offset], 0.5) && near (audioClip[song::ids::duration], 1.0)   // 2 beats at 120 BPM
                                     && audioClip[song::ids::ch].toString() == song::getChannelID (*vox);

                std::cout << "    parse: " << (error.isEmpty() ? "ok" : error) << ", sounds found " << project.countSamples (true) << "/" << project.countSamples (false)
                          << ", channels " << (channels ? "right" : "WRONG") << ", notes " << (notesOk ? "right" : "WRONG")
                          << ", clips " << (clipsOk ? "right" : "WRONG") << "\n    " << report.toText().upToFirstOccurrenceOf ("\n\n", false, false).replace ("\n", " | ") << std::endl;
                return error.isEmpty() && project.countSamples (true) == 2 && channels && notesOk && clipsOk;
            },
            10000 });

        //==============================================================================
        // 1.11: VST2 plugins, and FL's own effects with their settings
        steps.push_back ({ "1.11 VST2: the test plugin's VST2 loads from an FL beat (found by FL's path, with FL's saved chunk), sounds right and keeps its state",
            [this] { checks["vst2"] = [this]
            {
                auto& pm = engine.getPluginManager();
                juce::AudioPluginFormat* vst2 = nullptr;

                for (auto* f : pm.pluginFormatManager.getFormats())
                    if (f->getName() == "VST")
                        vst2 = f;

                juce::OwnedArray<juce::PluginDescription> found;
                std::cout << "    .. VST2 file: " << vst2File.getFullPathName() << std::endl;

                if (vst2 != nullptr)
                    vst2->findAllTypesForFile (found, vst2File.getFullPathName());

                if (found.isEmpty())
                {
                    std::cout << "    no VST2 host or plugin: " << (vst2 == nullptr ? "VST format missing" : vst2File.getFullPathName()) << std::endl;
                    return false;
                }

                const auto desc = *found[0];
                std::cout << "    .. scanned: " << desc.name << " (" << desc.pluginFormatName << ", id " << desc.uniqueId << ")" << std::endl;

                // The plugin's own chunk with the knob at 0.35 (what FL saves, inside its header).
                juce::MemoryBlock chunk;
                juce::String error;

                if (auto instance = vst2->createInstanceFromDescription (desc, 44100.0, 512, error))
                {
                    std::cout << "    .. instance made" << std::endl;
                    instance->getParameters()[0]->setValue (0.35f);
                    juce::MemoryBlock fxb;
                    instance->getStateInformation (fxb);
                    std::cout << "    .. state: " << (int) fxb.getSize() << " bytes" << std::endl;

                    if (fxb.getSize() > 160)
                        chunk = juce::MemoryBlock (addBytesToPointer (fxb.getData(), 160), fxb.getSize() - 160);
                }

                juce::MemoryOutputStream flState;
                flState.writeInt (-9);  flState.writeInt (0);  flState.writeByte (0);
                flState.writeInt ((int) chunk.getSize());
                flState.writeRepeatedByte (0, 8);
                flState.write (chunk.getData(), chunk.getSize());

                juce::MemoryOutputStream wrapper;
                wrapper.writeInt (12);
                juce::MemoryBlock kind (4, true), id (4, true);
                const auto uid = (juce::uint32) desc.uniqueId;
                id.copyFrom (&uid, 0, 4);
                FlpWriter::record (wrapper, 50, kind);                 // 0 = VST2
                FlpWriter::record (wrapper, 51, id);
                FlpWriter::record (wrapper, 54, FlpWriter::text8 ("SyncTestGain"));
                FlpWriter::record (wrapper, 55, FlpWriter::text8 (vst2File.getFullPathName()));
                FlpWriter::record (wrapper, 53, flState.getMemoryBlock());

                FlpWriter w;
                w.dwordEvent (156, 120000);
                auto header = [&w] (const juce::String& name) { w.textEvent (204, name); w.dataEvent (236, juce::MemoryBlock (12, true)); };
                auto routing = [&w] (bool toMaster) { juce::MemoryBlock r (8, true); r[0] = toMaster ? 1 : 0; w.dataEvent (235, r); };
                header ("Master");  for (int i = 0; i < 10; ++i) w.wordEvent (98, i);  routing (false);
                header ("Keys");
                w.textEvent (201, "Fruity Wrapper");
                w.dataEvent (213, wrapper.getMemoryBlock());
                w.wordEvent (98, 0);
                for (int i = 1; i < 10; ++i) w.wordEvent (98, i);
                routing (true);

                // Not scanned yet: the import finds it where FL had it.
                for (auto& d : pm.knownPluginList.getTypes())
                    if (d.pluginFormatName == "VST")
                        pm.knownPluginList.removeType (d);

                flimport::Project project;
                const auto parseError = flimport::parse (w.finish(), project);
               #if JUCE_LINUX
                // Linux prepares the FLP's local VST2s before apply(), using the same
                // isolated discovery as the interactive import. This test has no UI.
                const std::atomic<bool> cancelled { false };
                for (const auto& module : flimport::localVST2sToScan (engine, project))
                {
                    auto scan = pluginscan::scanModule (module, "VST", testRoot, false, cancelled);
                    if (scan.status != "valid")
                    {
                        std::cout << "    isolated FLP preflight: " << scan.reason << " " << scan.log << std::endl;
                        return false;
                    }
                    for (const auto& type : scan.types)
                        pm.knownPluginList.addType (type);
                }
               #endif
                auto edit = te::createEmptyEdit (engine, juce::File());
                for (auto* t : te::getAudioTracks (*edit))
                    edit->deleteTrack (t);

                flimport::Options options;
                options.inserts = project.getUsedInserts();
                std::cout << "    .. importing" << std::endl;
                const auto report = flimport::apply (*edit, project, options);
                std::cout << "    .. imported" << std::endl;

                auto* keys = insert (*edit, "Keys");
                auto effects = keys != nullptr ? song::getInsertEffects (*keys) : juce::Array<te::Plugin*>();
                auto* ext = effects.size() == 1 ? dynamic_cast<te::ExternalPlugin*> (effects[0]) : nullptr;
                auto* pi = ext != nullptr ? ext->getAudioPluginInstance() : nullptr;
                const float knob = pi != nullptr ? pi->getParameters()[0]->getValue() : -1.0f;
                const bool isVST2 = ext != nullptr && ext->desc.pluginFormatName == "VST";

                // Its sound: the gain doubles the knob (0.35 -> x0.7).
                float out = -1.0f;

                if (pi != nullptr)
                {
                    juce::AudioBuffer<float> buffer (2, 256);
                    juce::MidiBuffer midi;
                    buffer.clear();
                    for (int c = 0; c < 2; ++c)
                        juce::FloatVectorOperations::fill (buffer.getWritePointer (c), 0.5f, 256);

                    std::cout << "    .. playing" << std::endl;
                    pi->prepareToPlay (44100.0, 256);
                    pi->processBlock (buffer, midi);
                    out = buffer.getSample (0, 100);
                }

                // Its state as the song saves it reloads into a new instance with the same knob.
                float reloaded = -1.0f;

                if (ext != nullptr)
                {
                    std::cout << "    .. saving" << std::endl;
                    pi->getParameters()[0]->setValue (0.6f);
                    ext->flushPluginStateToValueTree();
                    juce::MemoryBlock saved;
                    saved.fromBase64Encoding (ext->state[te::IDs::state].toString());

                    if (auto again = vst2->createInstanceFromDescription (desc, 44100.0, 512, error))
                    {
                        again->setStateInformation (saved.getData(), (int) saved.getSize());
                        reloaded = again->getParameters()[0]->getValue();
                    }
                }

                const bool inList = [&pm, &desc]
                {
                    for (auto& d : pm.knownPluginList.getTypes())
                        if (d.pluginFormatName == "VST" && d.uniqueId == desc.uniqueId)
                            return true;
                    return false;
                }();

                std::cout << "    parse: " << (parseError.isEmpty() ? "ok" : parseError) << ", chunk " << (int) chunk.getSize()
                          << " bytes, scanned from FL's path: " << (inList ? "yes" : "NO") << ", loaded as VST2: " << (isVST2 ? "yes" : "NO")
                          << ", knob " << knob << " (want 0.35), 0.5 in -> " << out << " out (want 0.35)"
                          << ", saved and reloaded knob " << reloaded << " (want 0.6), with settings " << report.effectsWithSettings << std::endl;

                return parseError.isEmpty() && chunk.getSize() > 0 && inList && isVST2
                    && std::abs (knob - 0.35f) < 1.0e-3f && std::abs (out - 0.35f) < 1.0e-3f
                    && std::abs (reloaded - 0.6f) < 1.0e-3f && report.effectsWithSettings == 1;
            }(); },
            [this] { return checks["vst2"]; },
            20000, 0, ! vst2File.exists() });

        steps.push_back ({ "1.11 FL effects: Fruity Delay 3, Reeverb 2 and Parametric EQ 2 come in as ours with the settings FL saved (a real hi-hat delay)",
            [this] { checks["flfx"] = [this]
            {
                auto ints = [] (std::initializer_list<int> values)
                {
                    juce::MemoryOutputStream o;
                    for (auto v : values)
                        o.writeInt (v);
                    return o.getMemoryBlock();
                };

                // From a real project (FL 26.1.5): a 1/4 tempo delay on hats, 42% feedback, 32% wet.
                auto delay = ints ({ 1, 6000, 1, 1, 0, 192, 3000, 500, 6000, 3000, 0, 0, 0, 0, 1, 2550, 0, 6000, 0, 0, 0, 0, 60000, 6000, 1894, 0, 6000 });
                auto reverb = ints ({ 10001, 75, 40, 192, 50, 100, 15, 40, 100, 500, 0, 117, 64, 106, 684, 0 });
                const char reverbSwitches[] = { 1, 0 };
                reverb.append (reverbSwitches, 2);

                std::vector<int> eq (72, 0);
                eq[0] = 8;
                eq[1] = -1800;                                                    // band 1: -18 dB
                const int freqs[] = { 0, 18204, 25486, 32768, 40050, 47332, 54613 };
                const int types[] = { 5, 6, 6, 6, 6, 6, 7 };
                for (int b = 0; b < 7; ++b)
                {
                    eq[(size_t) (8 + b)] = freqs[b];
                    eq[(size_t) (15 + b)] = b == 0 || b == 6 ? 40124 : 25412;
                    eq[(size_t) (22 + b)] = types[b];
                }
                eq[(size_t) (8 + 3)] = 32768;
                eq[(size_t) (1 + 3)] = 450;                                       // band 4: +4.5 dB at 632 Hz
                juce::MemoryOutputStream eqData;
                for (auto v : eq) eqData.writeInt (v);

                FlpWriter w;
                w.dwordEvent (156, 158000);
                auto header = [&w] (const juce::String& name) { w.textEvent (204, name); w.dataEvent (236, juce::MemoryBlock (12, true)); };
                auto routing = [&w] (bool toMaster) { juce::MemoryBlock r (8, true); r[0] = toMaster ? 1 : 0; w.dataEvent (235, r); };
                header ("Master");  for (int i = 0; i < 10; ++i) w.wordEvent (98, i);  routing (false);
                header ("Hats");
                w.textEvent (201, "Fruity Delay 3");          w.dataEvent (213, delay);                    w.wordEvent (98, 0);
                w.textEvent (201, "Fruity Reeverb 2");        w.dataEvent (213, reverb);                   w.wordEvent (98, 1);
                w.textEvent (201, "Fruity Parametric EQ 2");  w.dataEvent (213, eqData.getMemoryBlock());  w.wordEvent (98, 2);
                for (int i = 3; i < 10; ++i) w.wordEvent (98, i);
                routing (true);

                flimport::Project project;
                const auto parseError = flimport::parse (w.finish(), project);
                auto edit = te::createEmptyEdit (engine, juce::File());
                for (auto* t : te::getAudioTracks (*edit))
                    edit->deleteTrack (t);

                flimport::Options options;
                options.inserts = project.getUsedInserts();
                const auto report = flimport::apply (*edit, project, options);

                auto* hats = insert (*edit, "Hats");
                auto fx = hats != nullptr ? song::getInsertEffects (*hats) : juce::Array<te::Plugin*>();
                auto value = [&fx] (int index, const char* id) -> float
                {
                    if (auto* p = fx[index])
                        if (auto param = p->getAutomatableParameterByID (id))
                            return param->getCurrentValue();
                    return -1000.0f;
                };
                auto near = [] (float a, float b, float within) { return std::abs (a - b) <= within; };

                const bool kinds = fx.size() == 3 && dynamic_cast<DelayPlugin*> (fx[0]) != nullptr
                                && dynamic_cast<ReverbPlugin*> (fx[1]) != nullptr && dynamic_cast<ParametricEQPlugin*> (fx[2]) != nullptr;
                const bool delayOk = kinds && value (0, "sync") == 1.0f && juce::String (dly::divisions[(int) value (0, "division")].name) == "1/4"
                                  && value (0, "model") == (float) dly::stereo && value (0, "distType") == (float) dly::saturate
                                  && near (value (0, "feedback"), 0.425f * 1.2f, 0.01f) && near (value (0, "wet"), 0.316f, 0.01f)
                                  && near (value (0, "dry"), 1.0f, 0.001f) && near (value (0, "cutoff"), 20000.0f, 1.0f)
                                  && value (0, "filterType") == (float) dly::lowPass && near (value (0, "distLevel"), 0.0f, 0.001f);
                const bool reverbOk = kinds && value (1, "tempo") == 1.0f && near (value (1, "decay"), 1.5f, 0.01f)
                                   && near (value (1, "wet"), 106.0f / 128.0f, 0.01f) && near (value (1, "dry"), 117.0f / 128.0f, 0.01f)
                                   && near (value (1, "predelay"), 380.0f, 1.0f) && near (value (1, "lowCut"), 75.0f, 0.5f);
                const bool eqOk = kinds && value (2, "type1") == (float) peq::lowShelf && near (value (2, "gain1"), -18.0f, 0.01f)
                               && near (value (2, "freq1"), 20.0f, 0.5f) && near (value (2, "gain4"), 4.5f, 0.01f)
                               && near (value (2, "freq4"), 632.0f, 2.0f) && value (2, "type7") == (float) peq::highShelf;

                std::cout << "    parse: " << (parseError.isEmpty() ? "ok" : parseError) << ", ours in place: " << (kinds ? "yes" : "NO")
                          << ", delay " << (delayOk ? "right" : "WRONG") << " (feedback " << value (0, "feedback") << ", wet " << value (0, "wet") << ")"
                          << ", reverb " << (reverbOk ? "right" : "WRONG") << " (predelay " << value (1, "predelay") << " ms)"
                          << ", EQ " << (eqOk ? "right" : "WRONG") << ", with settings " << report.effectsWithSettings << std::endl;

                return parseError.isEmpty() && delayOk && reverbOk && eqOk && report.effectsWithSettings == 3 && report.defaultSettings.isEmpty();
            }(); },
            [this] { return checks["flfx"]; },
            10000 });

        //==============================================================================
        // 1.12: four more effects of our own (measured), and FL's versions of them imported
        steps.push_back ({ "1.12 effects measured: Compressor turns a loud tone down by its ratio, Filter muffles highs, Enhancer brings a quiet sound up, Flanger sweeps",
            {},
            [this]
            {
                const double sr = 44100.0;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi && ! std::isnan (got);
                    std::cout << "    " << what << ": " << juce::String (got, 4) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                auto edit = te::createEmptyEdit (engine, juce::File());

                // A sine through a plugin for a second; returns the peak of the last 0.2 s.
                auto peakThrough = [&] (te::Plugin& plugin, double hz, float level, std::vector<float>* all = nullptr)
                {
                    plugin.initialise ({ te::TimePosition(), sr, 512 });
                    plugin.reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    float peak = 0.0f;
                    const int total = (int) sr;

                    for (int pos = 0; pos < total; pos += 512)
                    {
                        for (int i = 0; i < 512; ++i)
                            for (int c = 0; c < 2; ++c)
                                buffer.setSample (c, i, level * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (pos + i) / sr));

                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        plugin.applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                        {
                            if (pos + i > total - (int) (0.2 * sr))
                                peak = juce::jmax (peak, std::abs (buffer.getSample (0, i)));

                            if (all != nullptr)
                                all->push_back (buffer.getSample (0, i));
                        }
                    }

                    return peak;
                };
                auto set = [] (te::Plugin& p, const char* id, float v) { p.getAutomatableParameterByID (id)->setParameter (v, juce::sendNotificationSync); };
                auto db = [] (float g) { return juce::Decibels::gainToDecibels (g, -100.0f); };

                auto comp = edit->getPluginCache().createNewPlugin (CompressorFxPlugin::xmlTypeName, {});
                set (*comp, "threshold", -20.0f);  set (*comp, "ratio", 4.0f);  set (*comp, "compType", 0.0f);
                set (*comp, "attack", 1.0f);  set (*comp, "release", 50.0f);  set (*comp, "gain", 0.0f);
                // A 0 dB peak sine is 20 dB over: 4:1 leaves 5 dB over, so about -15 dB.
                check ("compressor 4:1 at -20 dB, 0 dB in -> dB out", db (peakThrough (*comp, 200.0, 1.0f)), -16.5, -13.5);
                check ("compressor, -30 dB in (under the threshold) -> dB out", db (peakThrough (*comp, 200.0, juce::Decibels::decibelsToGain (-30.0f))), -30.5, -29.5);

                auto filter = edit->getPluginCache().createNewPlugin (FilterFxPlugin::xmlTypeName, {});
                set (*filter, "cutoff", 500.0f);  set (*filter, "resonance", 0.0f);  set (*filter, "stages", 2.0f);
                check ("filter low pass 500 Hz x2: 100 Hz -> dB", db (peakThrough (*filter, 100.0, 0.5f) / 0.5f), -2.0, 1.0);
                check ("filter low pass 500 Hz x2: 5 kHz -> dB", db (peakThrough (*filter, 5000.0, 0.5f) / 0.5f), -100.0, -30.0);
                set (*filter, "low", 0.0f);  set (*filter, "high", 1.0f);
                check ("filter high pass 500 Hz x2: 100 Hz -> dB", db (peakThrough (*filter, 100.0, 0.5f) / 0.5f), -100.0, -20.0);

                auto enhancer = edit->getPluginCache().createNewPlugin (EnhancerPlugin::xmlTypeName, {});
                set (*enhancer, "amount", 0.0f);
                const float quietPlain = peakThrough (*enhancer, 1000.0, 0.03f);
                set (*enhancer, "amount", 1.0f);  set (*enhancer, "mode", 2.0f);
                const float quietUp = peakThrough (*enhancer, 1000.0, 0.03f);
                check ("enhancer amount 0: a -30 dB tone comes out at (dB)", db (quietPlain) - db (0.03f), -0.5, 0.5);
                check ("enhancer C 100%: the same tone comes up by (dB)", db (quietUp) - db (0.03f), 3.0, 14.0);
                check ("enhancer C 100%: a 0 dB tone stays under the ceiling (peak)", peakThrough (*enhancer, 1000.0, 1.0f), 0.5, 0.99);

                auto flanger = edit->getPluginCache().createNewPlugin (FlangerPlugin::xmlTypeName, {});
                std::vector<float> swept;
                peakThrough (*flanger, 3000.0, 0.5f, &swept);
                // A comb filter sweeping over the tone: its loudness goes up and down over time.
                float lo = 10.0f, hi = 0.0f;

                for (size_t start = (size_t) (0.2 * sr); start + 441 < swept.size(); start += 441)
                {
                    float p = 0.0f;
                    for (size_t i = start; i < start + 441; ++i) p = juce::jmax (p, std::abs (swept[i]));
                    lo = juce::jmin (lo, p);  hi = juce::jmax (hi, p);
                }

                check ("flanger: a steady tone swings by (dB)", db (hi) - db (juce::jmax (1.0e-6f, lo)), 3.0, 100.0);
                return ok;
            },
            15000 });

        steps.push_back ({ "1.12 FL effects: a vocal chain's Limiter (gate), Compressor, Soundgoodizer, Flangus (33% mix) and Love Philter come in as ours with their settings",
            [this] { checks["flfx2"] = [this]
            {
                auto ints = [] (std::initializer_list<int> values)
                {
                    juce::MemoryOutputStream o;
                    for (auto v : values)
                        o.writeInt (v);
                    return o.getMemoryBlock();
                };

                // From the user's template (FL 26.1.5): the Adlib insert's chain.
                auto limiter = ints ({ 7, 1000, 1000, 1000, 1115, 3, 5000, 3, 2882, 1000, 568, 386, 0, 6666, 1, 650, 0, 39, 6523,
                                       1000, 1000, 1000, 1115, 3, 5000, 3, 2882, 1000, 0, 0, 0, 6666, 1, 650, 1000, 0, 4187 });
                auto compressor = ints ({ 3, -181, 80, 71, 99, 493, 3, 1, 0 });
                auto goodizer = ints ({ 3, 2, 467 });
                auto flangus = ints ({ 4, 512, 768, 8, 128, -32, 96, 96 });

                // Love Philter: u32 version, then zlib: 62 bytes, a preset name, the first unit.
                juce::MemoryOutputStream philter;
                philter.writeInt (786435);
                {
                    juce::MemoryOutputStream raw;
                    raw.writeRepeatedByte (0, 62);
                    const juce::String name ("Preset name");
                    raw.writeByte ((char) name.length());
                    for (auto p = name.getCharPointer(); ! p.isEmpty();)
                        raw.writeShort ((short) p.getAndAdvance());
                    for (int v : { 128, 128, 128, 128, 0, 0, 128, 128, 0, 128, 128, 0, 1, 0 })
                        raw.writeInt (v);
                    raw.writeRepeatedByte (0, 64);

                    juce::GZIPCompressorOutputStream zlib (philter, 9, juce::GZIPCompressorOutputStream::windowBitsRaw + 15);
                    zlib.write (raw.getData(), raw.getDataSize());
                }

                FlpWriter w;
                w.dwordEvent (156, 156000);
                auto header = [&w] (const juce::String& name) { w.textEvent (204, name); w.dataEvent (236, juce::MemoryBlock (12, true)); };
                auto routing = [&w] (bool toMaster) { juce::MemoryBlock r (8, true); r[0] = toMaster ? 1 : 0; w.dataEvent (235, r); };
                header ("Master");  for (int i = 0; i < 10; ++i) w.wordEvent (98, i);  routing (false);
                header ("Adlib");
                int slot = 0;

                for (auto [kind, data] : { std::pair<const char*, juce::MemoryBlock> { "Fruity Limiter", limiter }, { "Fruity Compressor", compressor },
                                           { "Soundgoodizer", goodizer }, { "Fruity Love Philter", philter.getMemoryBlock() }, { "Fruity Flangus", flangus } })
                {
                    w.textEvent (201, kind);
                    w.dataEvent (213, data);
                    w.wordEvent (98, slot++);
                }

                for (int i = slot; i < 10; ++i) w.wordEvent (98, i);
                routing (true);

                // The Flangus at 33% (FL's slot mix, in the mixer's parameter table: slot 4 mix).
                juce::MemoryOutputStream params;
                params.writeInt (0);  params.writeByte (1);  params.writeByte (0x1f);
                params.writeShort ((short) (0x7000 + 1 * 64 + 4));  params.writeInt (4224);
                w.dataEvent (225, params.getMemoryBlock());

                flimport::Project project;
                const auto parseError = flimport::parse (w.finish(), project);
                auto edit = te::createEmptyEdit (engine, juce::File());
                for (auto* t : te::getAudioTracks (*edit))
                    edit->deleteTrack (t);

                flimport::Options options;
                options.inserts = project.getUsedInserts();
                const auto report = flimport::apply (*edit, project, options);

                auto* adlib = insert (*edit, "Adlib");
                auto fx = adlib != nullptr ? song::getInsertEffects (*adlib) : juce::Array<te::Plugin*>();
                auto value = [&fx] (int index, const char* id) -> float
                {
                    if (auto* p = fx[index])
                        if (auto param = p->getAutomatableParameterByID (id))
                            return param->getCurrentValue();
                    return -1000.0f;
                };
                auto near = [] (float a, float b, float within) { return std::abs (a - b) <= within; };
                const double flangusMix = project.inserts[1].effects.size() == 5 ? project.inserts[1].effects[4].mix : -1.0;

                const bool kinds = fx.size() == 5 && dynamic_cast<LimiterPlugin*> (fx[0]) != nullptr && dynamic_cast<CompressorFxPlugin*> (fx[1]) != nullptr
                                && dynamic_cast<EnhancerPlugin*> (fx[2]) != nullptr && dynamic_cast<FilterFxPlugin*> (fx[3]) != nullptr
                                && dynamic_cast<FlangerPlugin*> (fx[4]) != nullptr;
                const bool limiterOk = kinds && near (value (0, "gateGain"), 0.0f, 0.001f) && near (value (0, "gateThresh"), -28.2f, 0.2f)
                                    && near (value (0, "limGain"), 0.0f, 0.01f) && near (value (0, "ceiling"), 0.0f, 0.01f);
                const bool compOk = kinds && near (value (1, "threshold"), -18.1f, 0.01f) && near (value (1, "ratio"), 8.0f, 0.01f)
                                 && near (value (1, "gain"), 7.1f, 0.01f) && near (value (1, "attack"), 9.9f, 0.05f)
                                 && near (value (1, "release"), 493.0f, 0.5f) && value (1, "compType") == 3.0f;
                const bool goodOk = kinds && value (2, "mode") == 2.0f && near (value (2, "amount"), 0.467f, 0.001f);
                const bool filterOk = kinds && value (3, "stages") == 1.0f && near (value (3, "low"), 1.0f, 0.001f) && near (value (3, "band"), 0.0f, 0.001f)
                                   && near (fx[3]->getAutomatableParameterByID ("cutoff")->getCurrentNormalisedValue(), 0.5f, 0.01f)
                                   && near (value (3, "inVol"), 0.0f, 0.01f) && near (value (3, "outVol"), 0.0f, 0.01f);
                const float m = (float) flangusMix;
                const bool flangerOk = kinds && value (4, "order") == 4.0f && near (value (4, "depth"), 0.5f, 0.001f)
                                    && near (value (4, "wet"), 0.75f * m, 0.01f) && near (value (4, "dry"), (1.0f - m) + 0.75f * m, 0.01f);

                std::cout << "    parse: " << (parseError.isEmpty() ? "ok" : parseError) << ", ours: " << (kinds ? "yes" : "NO")
                          << ", limiter " << (limiterOk ? "right" : "WRONG") << " (gate " << value (0, "gateThresh") << " dB)"
                          << ", compressor " << (compOk ? "right" : "WRONG") << ", enhancer " << (goodOk ? "right" : "WRONG")
                          << ", filter " << (filterOk ? "right" : "WRONG") << ", flanger " << (flangerOk ? "right" : "WRONG")
                          << " (slot mix " << flangusMix << ", wet " << value (4, "wet") << "), with settings " << report.effectsWithSettings << std::endl;

                return parseError.isEmpty() && limiterOk && compOk && goodOk && filterOk && flangerOk && report.effectsWithSettings == 5
                    && report.notAvailable.isEmpty();
            }(); },
            [this] { return checks["flfx2"]; },
            10000 });

        //==============================================================================
        // 1.12: a playlist track's arm and monitor buttons (this PC's recording)
        steps.push_back ({ "1.12 track buttons: peer 2's track 'Vocals' records through its insert; its monitor switch turns the input's monitoring off and on, and is remembered",
            {},
            [this]
            {
                auto& rec = peer2.getRecorder();
                auto inputs = rec.getInputs();

                if (inputs.isEmpty() || insert (P2(), "Vocals") == nullptr)
                {
                    std::cout << "    no input or no Vocals insert" << std::endl;
                    return false;
                }

                if (rec.getInputFor (vocalsID).isEmpty())
                    rec.setInputFor (vocalsID, inputs[0].id);

                // The track named like the insert records through it (what the header's arm uses).
                song::setLaneName (P2(), 40, "Vocals");
                const auto target = song::getLaneTarget (P2(), 40);
                song::setLaneName (P2(), 40, {});

                auto monitorMode = [this, &rec]
                {
                    for (auto* d : engine.getDeviceManager().getWaveInputDevices())
                        if (d->getDeviceID() == rec.getInputFor (vocalsID))
                            return d->getMonitorMode();

                    return te::InputDevice::MonitorMode::automatic;
                };

                const bool wasOn = monitorMode() == te::InputDevice::MonitorMode::on;
                rec.setMonitored (vocalsID, false);
                const bool off = monitorMode() == te::InputDevice::MonitorMode::off && ! rec.isMonitored (vocalsID);
                const auto saved = rec.saveChoices();
                rec.setMonitored (vocalsID, true);
                const bool backOn = monitorMode() == te::InputDevice::MonitorMode::on && rec.isMonitored (vocalsID);

                std::cout << "    track -> insert: " << (target.routes && target.insertID == vocalsID ? "Vocals" : "WRONG")
                          << ", monitoring on / off / on: " << (wasOn ? "on" : "OFF") << " / " << (off ? "off" : "ON") << " / " << (backOn ? "on" : "OFF")
                          << ", remembered: " << (saved.contains ("\tm0") ? "yes" : "NO") << std::endl;

                return target.routes && target.insertID == vocalsID && wasOn && off && backOn && saved.contains ("\tm0");
            },
            8000 });

        //==============================================================================
        // 1.12: the master volume's automation clip (its knob is "master volume" in the engine)

        steps.push_back ({ "1.12 master automation: 'Create automation clip' on the master fader makes a clip for the master volume -> on every PC",
            [this]
            {
                host.setSongMode (true);
                auto& master = *H().getMasterVolumePlugin();
                const auto paramID = EditorState::automationParamID (master, "volume");
                auto clip = song::addAutomationClip (H(), master.itemID.toString(), paramID, song::findFreeLane (H(), 1000.0, 4.0), 1000.0, 4.0, 1.0f);
                masterAutoSid = clip[song::ids::sid].toString();
                song::moveAutomationPoint (H(), song::getAutomationPoints (clip).getLast(), 4.0, 0.0f);
            },
            [this]
            {
                return hashesEqual() && everywhere ([this] (te::Edit& e)
                {
                    for (auto c : song::getClips (e))
                        if (c[song::ids::sid].toString() == masterAutoSid)
                            return song::findAutomationTarget (e, c) == e.getMasterVolumePlugin()->volParam.get();

                    return false;
                });
            },
            8000, 600 });

        steps.push_back ({ "1.12 master automation: ...the master volume follows it in SONG mode (then the clip goes)",
            {},
            [this]
            {
                auto& vol = *H().getMasterVolumePlugin()->volParam;
                const auto curve = host.getCompiler()->describeCompiledAutomation (vol);

                if (curve.size() < 2)
                    return false;

                const float original = vol.getCurrentValue();
                vol.updateToFollowCurve (te::TimePosition::fromSeconds (timeOfBeat (H(), 1000.5)));
                const float early = vol.getCurrentNormalisedValue();
                vol.updateToFollowCurve (te::TimePosition::fromSeconds (timeOfBeat (H(), 1003.5)));
                const float late = vol.getCurrentNormalisedValue();
                std::cout << "    master volume at beat 1000.5: " << early << ", at 1003.5: " << late << std::endl;

                for (auto c : song::getClips (H()))
                    if (c[song::ids::sid].toString() == masterAutoSid)
                    {
                        song::removeClip (H(), c);
                        break;
                    }

                vol.setParameter (original, juce::dontSendNotification);
                return std::abs (early - 0.875f) < 0.02f && std::abs (late - 0.125f) < 0.02f;
            },
            8000, 600 });

        //==============================================================================
        // 1.9: the playlist opens a pattern on the instrument last edited in it
        steps.push_back ({ "1.9 pattern click: a pattern opens on the instrument you last edited in it (else the first one with notes)",
            {},
            [this]
            {
                EditorState st (host);
                auto cut = pat (H(), "Cut");
                const auto kickID = song::getChannelID (*ch (H(), "Kick"));

                // Never edited here: the first instrument with notes in it (the kick).
                st.selectedChannel = {};
                st.viewPattern (cut[song::ids::sid].toString());
                const bool first = st.selectedChannel == kickID;

                // Edit another instrument in it, look elsewhere, come back: that one again.
                te::AudioTrack* other = nullptr;

                for (auto* c : song::getChannels (H()))
                    if (! song::isAudioChannel (*c) && song::getChannelID (*c) != kickID)
                        other = c;

                if (other == nullptr)
                    return false;

                st.selectedChannel = song::getChannelID (*other);
                st.rememberChannel();
                st.selectedChannel = kickID;
                st.viewPattern (song::getPatterns (H()).getFirst()[song::ids::sid].toString());
                st.viewPattern (cut[song::ids::sid].toString());
                const bool remembered = st.selectedChannel == song::getChannelID (*other);
                std::cout << "    first open: " << (first ? "kick" : "WRONG") << ", after editing another: "
                          << (remembered ? other->getName() : juce::String ("WRONG")) << std::endl;
                return first && remembered;
            },
            2000 });

        //==============================================================================
        // 1.9: sidechain
        steps.push_back ({ "1.9 sidechain: peer 1 sends a tone through a 'Duck' insert with a Sidechain listening to the kick (4 hits) -> everyone has it",
            [this]
            {
                auto& e = P1();
                auto r = peer1.getAssetStore().importAudioFile (writeTestWav (testRoot.getChildFile ("duck.wav"), 4.0, 330.0, false));

                if (! r.ok())
                    return;

                song::addImportedAudio (e, r, "duck.wav", 17, 440.0);
                auto* duck = song::addInsert (e, "Duck");
                song::setRoute (e, *ch (e, "duck"), duck->itemID.toString());

                auto kicks = song::addPattern (e, "Duck kicks", 1);

                for (int step : { 0, 4, 8, 12 })
                    song::setStep (e, kicks, *ch (e, "Kick"), step, true);

                song::addClip (e, kicks[song::ids::sid].toString(), 16, 440.0);

                auto plugin = song::createEffect (e, SidechainPlugin::xmlTypeName, nullptr);
                song::putEffect (e, duck, plugin, -1);

                if (auto* sc = dynamic_cast<SidechainPlugin*> (plugin.get()))
                {
                    sc->applyPreset (2);   // hard: down to silence, back fast
                    song::setSidechainSource (e, *sc, ch (e, "Kick"));
                }
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    auto* duck = song::findInsertNamed (e, "Duck");
                    auto* kick = ch (e, "Kick");

                    if (duck == nullptr || kick == nullptr || ch (e, "duck") == nullptr)
                        return false;

                    for (auto* p : song::getInsertEffects (*duck))
                        if (auto* sc = dynamic_cast<SidechainPlugin*> (p))
                            return song::getSidechainSource (e, *sc) == kick && sc->getNumWires() == 4
                                && std::abs (sc->amount->getCurrentValue() - 1.0f) < 1.0e-4f;

                    return false;
                }) && hashesEqual() && compiledEqualEverywhere();
            },
            15000 });

        steps.push_back ({ "1.9 sidechain: ...the tone dips at every kick and comes back (measured), and passes untouched with nothing to listen to",
            {},
            [this]
            {
                auto& e = H();
                auto* kick = ch (e, "Kick");
                juce::StringArray tracks { "duck", "Duck", "Kick" };

                if (kick == nullptr || ! audioReady (e, tracks))
                    return false;

                SidechainPlugin* sc = nullptr;

                for (auto* p : song::getInsertEffects (*song::findInsertNamed (e, "Duck")))
                    if (auto* s2 = dynamic_cast<SidechainPlugin*> (p))
                        sc = s2;

                if (sc == nullptr)
                    return false;

                // The kick itself is muted so only the tone is heard: a muted track still
                // triggers a sidechain (the "ghost kick" trick).
                const bool wasMuted = kick->isMuted (false);
                kick->setMute (true);

                const double start = song::beatsToSeconds (e, 440.0);
                const double hit = song::beatsToSeconds (e, 441.0) - start;

                // Just before the second hit, just after it, and once it's back (the release is 150 ms).
                auto measure = [&] (float& before, float& after, float& back)
                {
                    const auto b = renderTracks (e, tracks, start, start + hit + 0.5);
                    before = peakIn (b, hit - 0.12, hit - 0.02);
                    after = peakIn (b, hit + 0.005, hit + 0.03);
                    back = peakIn (b, hit + 0.2, hit + 0.3);
                };

                float before = 0.0f, after = 0.0f, back = 0.0f, plainBefore = 0.0f, plainAfter = 0.0f, plainBack = 0.0f;
                measure (before, after, back);

                // Nothing to listen to: no dip (then back as it was).
                sc->setSidechainSourceID ({});
                measure (plainBefore, plainAfter, plainBack);
                song::setSidechainSource (e, *sc, kick);
                kick->setMute (wasMuted);

                duckRatio = before > 0.0f ? after / before : 1.0f;
                std::cout << "    with the kick: " << before << " before the hit, " << after << " just after (x" << duckRatio
                          << "), " << back << " once back; listening to nothing: " << plainBefore << " / " << plainAfter << std::endl;
                return before > 0.1f && duckRatio < 0.2f && back > 0.9f * before
                    && plainBefore > 0.1f && plainAfter > 0.85f * plainBefore && std::abs (before - plainBefore) < 0.1f * plainBefore;
            },
            10000, 600 });

        steps.push_back ({ "1.9 sidechain: it can't listen to anything that would loop (its own track, or a track waiting for it)",
            [this]
            {
                auto& e = H();
                auto* duck = song::findInsertNamed (e, "Duck");
                auto* kick = ch (e, "Kick");
                SidechainPlugin* sc = nullptr;
                loopRuleOk = false;

                if (duck != nullptr)
                    for (auto* p : song::getInsertEffects (*duck))
                        if (auto* s2 = dynamic_cast<SidechainPlugin*> (p))
                            sc = s2;

                if (sc == nullptr || kick == nullptr)
                    return;

                const auto sources = song::getSidechainSources (e, *sc);

                // A Sidechain on the kick channel itself (only for a moment): the Duck insert
                // waits for the kick, so the kick can't wait for it.
                auto onKick = song::createEffect (e, SidechainPlugin::xmlTypeName, nullptr);
                kick->pluginList.insertPlugin (onKick, 0, nullptr);
                const auto kickSources = song::getSidechainSources (e, *onKick);
                const bool refused = ! song::setSidechainSource (e, *onKick, duck);
                onKick->deleteFromParent();

                loopRuleOk = ! sources.contains (duck) && sources.contains (kick) && sources.contains (ch (e, "duck"))
                              && ! kickSources.contains (duck) && ! kickSources.contains (kick) && refused;
                std::cout << "    Duck may listen to " << sources.size() << " tracks (not itself); a sidechain on the kick may not listen to Duck: "
                          << (! kickSources.contains (duck) && refused ? "right" : "WRONG") << std::endl;
            },
            [this] { return loopRuleOk && hashesEqual(); },
            8000 });

        //==============================================================================
        // 1.9: playlist track groups, track mute, markers
        steps.push_back ({ "1.9 track groups: peer 2 groups tracks 17-18 (the Duck kicks and tone) and mutes the group -> everyone has it, and nothing on them plays",
            [this]
            {
                auto& e = P2();
                groupSid = song::addLaneGroup (e, 16, 2, "Duck", juce::Colours::orange);
                song::setLaneGroupMuted (e, groupSid, true);
            },
            [this]
            {
                const bool shared = everywhere ([this] (te::Edit& e)
                {
                    const auto g = song::getLaneGroupOf (e, 17);
                    return g.sid == groupSid && g.first == 16 && g.count == 2 && g.name == "Duck" && g.muted
                        && ! song::isLaneAudible (e, 16) && song::isLaneAudible (e, 15) && ! song::canGroupLanes (e, 17, 2)
                        && song::canGroupLanes (e, 18, 2);
                });

                if (! shared || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (auto* c = host.getCompiler())
                    c->compileNow();

                const auto kicks = compiled (host, "Kick").joinIntoString (" | ");
                const bool kicksGone = ! kicks.contains ("@440.000") && ! kicks.contains ("@443.000");
                const bool toneGone = compiledAudio (host, "duck").isEmpty();
                std::cout << "    muted group: kicks at 440 " << (kicksGone ? "gone" : "STILL THERE") << ", tone " << (toneGone ? "gone" : "STILL THERE") << std::endl;
                return kicksGone && toneGone;
            },
            8000 });

        steps.push_back ({ "1.9 track groups: the host unmutes the group but mutes only track 17 (the kicks) -> the tone plays again, the kicks don't",
            [this]
            {
                song::setLaneGroupMuted (H(), groupSid, false);
                song::setLaneMuted (H(), 16, true);
            },
            [this]
            {
                const bool shared = everywhere ([] (te::Edit& e)
                {
                    return song::isLaneMuted (e, 16) && ! song::isLaneAudible (e, 16) && song::isLaneAudible (e, 17)
                        && ! song::getLaneGroupOf (e, 16).muted;
                });

                if (! shared || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (auto* c = host.getCompiler())
                    c->compileNow();

                const bool kicksGone = ! compiled (host, "Kick").joinIntoString (" | ").contains ("@440.000");
                const bool toneBack = ! compiledAudio (host, "duck").isEmpty();
                std::cout << "    kicks " << (kicksGone ? "muted" : "PLAYING") << ", tone " << (toneBack ? "back" : "MISSING") << std::endl;
                return kicksGone && toneBack;
            },
            8000 });

        steps.push_back ({ "1.9 track groups: peer 1 unmutes the track and ungroups -> everything plays as before, the tracks keep their clips",
            [this]
            {
                song::setLaneMuted (P1(), 16, false);
                song::removeLaneGroup (P1(), groupSid);
            },
            [this]
            {
                const bool shared = everywhere ([] (te::Edit& e)
                {
                    bool clipsThere = false;

                    for (auto& c : song::getClips (e))
                        if ((int) c[song::ids::lane] == 16 && std::abs ((double) c[song::ids::start] - 440.0) < 1.0e-9)
                            clipsThere = true;

                    return ! song::getLaneGroupOf (e, 16).isValid() && song::isLaneAudible (e, 16) && clipsThere
                        && song::getLaneGroups (e).isEmpty();
                });

                if (! shared || ! hashesEqual() || ! compiledEqualEverywhere())
                    return false;

                if (auto* c = host.getCompiler())
                    c->compileNow();

                return compiled (host, "Kick").joinIntoString (" | ").contains ("@440.000") && ! compiledAudio (host, "duck").isEmpty();
            },
            8000 });

        steps.push_back ({ "1.9 markers: the host marks bar 111 'Drop' -> everyone sees it with the host's name; the song plays the same",
            [this]
            {
                compiledBeforeMarker = compiled (host, "Kick");
                song::addMarker (H(), 440.0, "Drop", host.getUserName());
            },
            [this]
            {
                const auto author = host.getUserName();
                const bool shared = everywhere ([author] (te::Edit& e)
                {
                    const auto markers = song::getMarkers (e);
                    return markers.size() == 1 && markers[0][song::ids::text].toString() == "Drop"
                        && std::abs (song::getMarkerBeat (markers[0]) - 440.0) < 1.0e-9 && markers[0][song::ids::author].toString() == author;
                });

                if (auto* c = host.getCompiler())
                    c->compileNow();

                return shared && hashesEqual() && compiledEqualEverywhere() && compiled (host, "Kick") == compiledBeforeMarker;
            },
            8000 });

        steps.push_back ({ "1.9 markers: peer 1 renames it 'Drop!', moves it two bars on and colours it; peer 2 adds 'Verse' at the start -> in order everywhere",
            [this]
            {
                auto m = song::getMarkers (P1()).getFirst();
                song::setMarkerText (P1(), m, "Drop!");
                song::setMarkerBeat (P1(), m, 448.0);
                song::setMarkerColour (P1(), m, juce::Colours::red);
                song::addMarker (P2(), 0.0, "Verse", peer2.getUserName());
            },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    const auto markers = song::getMarkers (e);
                    return markers.size() == 2 && markers[0][song::ids::text].toString() == "Verse"
                        && markers[1][song::ids::text].toString() == "Drop!" && std::abs (song::getMarkerBeat (markers[1]) - 448.0) < 1.0e-9
                        && song::getMarkerColour (markers[1]) == juce::Colours::red;
                }) && hashesEqual();
            },
            8000 });

        steps.push_back ({ "1.9 markers: the host deletes 'Verse' -> gone everywhere",
            [this] { song::removeMarker (H(), song::getMarkers (H()).getFirst()); },
            [this]
            {
                return everywhere ([] (te::Edit& e)
                {
                    const auto markers = song::getMarkers (e);
                    return markers.size() == 1 && markers[0][song::ids::text].toString() == "Drop!";
                }) && hashesEqual();
            },
            8000 });

        // 2.0: while a song plays, the engine writes the playhead, the clips it builds and
        // automated knobs into the song's tree many times a second. None of it may count as a
        // change to the song (each one made the window redraw every panel: big songs froze).
        steps.push_back ({ "2.0: while the host plays its song the engine's own writes don't count as song changes (no redraw storms), and (2.1) don't recompile it",
            [this]
            {
                // An automation clip on the Kick's volume (a ramp over the first 2 bars), so knobs move as it plays.
                auto* vol = kickVolume (H());
                playAutoClip = song::addAutomationClip (H(), vol->getPlugin()->itemID.toString(), vol->paramID,
                                                        song::findFreeLane (H(), 0.0, 8.0), 0.0, 8.0, 0.1f);
                song::moveAutomationPoint (H(), song::getAutomationPoints (playAutoClip).getLast(), 8.0, 1.0f);

                playCounter = std::make_unique<PlayWriteCounter> (*host.getSync());
                playWasSong = host.isSongMode();
                host.setSongMode (true);
                host.getCompiler()->compileNow();
                H().state.addListener (playCounter.get());
                host.setPlaying (true, 0.0);
                playCompilesBefore = host.getCompiler()->getCompileCount();   // (Play compiles once on purpose)
                playFed = 0.0;
                playResult = -1;
            },
            [this]
            {
                if (playResult >= 0)
                    return playResult == 1;   // (measured once)

                soundCard->feedSilenceAndMeasure (0.1);
                playFed += 0.1;

                if (playFed < 2.0)
                    return false;

                const bool played = H().getTransport().isPlaying();
                const float knob = kickVolume (H())->getCurrentNormalisedValue();
                const int compiles = host.getCompiler()->getCompileCount() - playCompilesBefore;
                host.setPlaying (false, 0.0);
                H().state.removeListener (playCounter.get());
                song::removeClip (H(), playAutoClip);
                host.setSongMode (playWasSong);
                std::cout << "    the automated Kick volume moved to " << knob << std::endl;
                std::cout << "    while playing: " << playCounter->raw << " writes to the song's tree, " << playCounter->song
                          << " of them song changes (" << playCounter->what.joinIntoString (", ") << "); recompiles: " << compiles << std::endl;
                playResult = played && playCounter->song == 0 && compiles == 0 ? 1 : 0;
                return playResult == 1;
            },
            20000 });

        // 2.2: big messages (the song itself, pasted patterns...) travel compressed between 2.2 PCs.
        steps.push_back ({ "2.2 network: messages between these PCs travel compressed (far fewer bytes on the line)",
            {},
            [this]
            {
                bool ok = true;

                for (auto* s : { &host, &peer1, &peer2 })
                {
                    const auto t = s->getMessageTraffic();
                    std::cout << "    " << s->peerName << " sent " << juce::File::descriptionOfSizeInBytes (t.raw) << " of messages as "
                              << juce::File::descriptionOfSizeInBytes (t.sent) << std::endl;
                    ok = ok && t.raw > 0 && t.sent < t.raw;
                }

                return ok;
            } });

        //==============================================================================
        // 2.3: five more effects of our own (measured) and the piano roll's tools
        steps.push_back ({ "2.3 effects measured: De-esser turns a harsh high tone down and leaves a low one, Multiband squeezes only its own band, Distortion clips, Stereo shaper narrows to nothing, Loudness meter reads LUFS",
            {},
            [this]
            {
                const double sr = 44100.0;
                bool ok = true;
                auto check = [&ok] (const juce::String& what, double got, double lo, double hi)
                {
                    const bool good = got >= lo && got <= hi && ! std::isnan (got);
                    std::cout << "    " << what << ": " << juce::String (got, 4) << (good ? "" : "   <-- expected " + juce::String (lo) + " .. " + juce::String (hi)) << std::endl;
                    ok = ok && good;
                };

                auto edit = te::createEmptyEdit (engine, juce::File());

                // A sine (the same on both sides) through a plugin for a second; returns the
                // left side's peak in the last 0.2 s.
                auto peakThrough = [&] (te::Plugin& plugin, double hz, float level)
                {
                    plugin.initialise ({ te::TimePosition(), sr, 512 });
                    plugin.reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    float peak = 0.0f;
                    const int total = (int) sr;

                    for (int pos = 0; pos < total; pos += 512)
                    {
                        for (int i = 0; i < 512; ++i)
                            for (int c = 0; c < 2; ++c)
                                buffer.setSample (c, i, level * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (pos + i) / sr));

                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        plugin.applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                            if (pos + i > total - (int) (0.2 * sr))
                                peak = juce::jmax (peak, std::abs (buffer.getSample (0, i)));
                    }

                    return peak;
                };
                auto set = [] (te::Plugin& p, const char* id, float v) { p.getAutomatableParameterByID (id)->setParameter (v, juce::sendNotificationSync); };
                auto db = [] (float g) { return juce::Decibels::gainToDecibels (g, -100.0f); };
                auto change = [&] (te::Plugin& p, double hz, float level) { return (double) (db (peakThrough (p, hz, level)) - db (level)); };
                auto make = [&] (const char* type) { return edit->getPluginCache().createNewPlugin (type, {}); };

                auto deEsser = make (DeEsserPlugin::xmlTypeName);
                auto multiband = make (MultibandPlugin::xmlTypeName);
                auto distortion = make (DistortionPlugin::xmlTypeName);
                auto stereo = make (StereoShaperPlugin::xmlTypeName);
                auto meterPlugin = make (LoudnessMeterPlugin::xmlTypeName);

                if (deEsser == nullptr || multiband == nullptr || distortion == nullptr || stereo == nullptr || meterPlugin == nullptr)
                {
                    std::cout << "    one of the new effects could not be made" << std::endl;
                    return false;
                }

                set (*deEsser, "frequency", 5000.0f);  set (*deEsser, "threshold", -30.0f);  set (*deEsser, "range", 12.0f);
                check ("de-esser (5 kHz, -30 dB, range 12): an 8 kHz tone at -6 dB changes by (dB)", change (*deEsser, 8000.0, 0.5f), -13.0, -11.0);
                check ("de-esser: a 200 Hz tone changes by (dB)", change (*deEsser, 200.0, 0.5f), -0.5, 0.5);

                for (auto* id : { "lowRatio", "midRatio", "highRatio" })
                    set (*multiband, id, 1.0f);

                check ("multiband, every ratio 1 : 1: a 1 kHz tone changes by (dB)", change (*multiband, 1000.0, 0.5f), -0.3, 0.3);
                check ("multiband, every ratio 1 : 1: a 200 Hz tone (on the crossover) changes by (dB)", change (*multiband, 200.0, 0.5f), -0.3, 0.3);
                set (*multiband, "lowThresh", -30.0f);  set (*multiband, "lowRatio", 20.0f);
                check ("multiband, low band 20 : 1 at -30 dB: a 60 Hz tone at -6 dB changes by (dB)", change (*multiband, 60.0, 0.5f), -24.0, -18.0);
                check ("multiband, the same: a 1 kHz tone (mid band) changes by (dB)", change (*multiband, 1000.0, 0.5f), -0.3, 0.3);

                set (*distortion, "drive", 0.0f);  set (*distortion, "shape", 0.0f);
                check ("distortion, no drive: a quiet 1 kHz tone changes by (dB)", change (*distortion, 1000.0, 0.05f), -0.6, 0.3);
                set (*distortion, "drive", 24.0f);  set (*distortion, "shape", 1.0f);
                // Clipped flat at 0 dB, then half the drive (12 dB) taken back: -12 dB, from -6 dB.
                check ("distortion, hard, drive 24 dB: a -6 dB tone changes by (dB)", change (*distortion, 1000.0, 0.5f), -7.0, -5.0);

                check ("stereo shaper as it comes: a tone changes by (dB)", change (*stereo, 1000.0, 0.5f), -0.1, 0.1);
                set (*stereo, "chanMode", 3.0f);  set (*stereo, "width", 0.0f);
                // The right side flipped: the two sides cancel in the middle, and width 0 keeps only the middle.
                check ("stereo shaper, right side flipped, width 0: what is left (dB)", db (peakThrough (*stereo, 1000.0, 0.5f)), -101.0, -60.0);

                // 2.4 Track delay: a click comes out exactly 100 ms (4410 samples) later.
                if (auto trackDelay = make (TrackDelayPlugin::xmlTypeName))
                {
                    set (*trackDelay, "time", 100.0f);
                    trackDelay->initialise ({ te::TimePosition(), sr, 512 });
                    trackDelay->reset();
                    juce::AudioBuffer<float> buffer (2, 512);
                    te::MidiMessageArray midi;
                    int clickAt = -1;
                    float clickLevel = 0.0f;

                    for (int pos = 0; pos < 8192; pos += 512)
                    {
                        buffer.clear();

                        if (pos == 0)
                            buffer.setSample (0, 0, 1.0f);

                        te::PluginRenderContext rc (&buffer, 0, 512, &midi, 0.0, {}, true, false, false, false);
                        trackDelay->applyToBuffer (rc);

                        for (int i = 0; i < 512; ++i)
                            if (std::abs (buffer.getSample (0, i)) > clickLevel)
                            {
                                clickLevel = std::abs (buffer.getSample (0, i));
                                clickAt = pos + i;
                            }
                    }

                    check ("track delay 100 ms: a click comes out at sample", clickAt, 4410.0, 4410.0);
                    check ("track delay: at full level", clickLevel, 0.999, 1.001);
                }
                else
                {
                    ok = false;
                }

                peakThrough (*meterPlugin, 1000.0, 0.1f);

                if (auto* meter = dynamic_cast<LoudnessMeterPlugin*> (meterPlugin.get()))
                {
                    check ("loudness meter, a -20 dB 1 kHz tone on both sides: now (LUFS)", meter->momentary.load(), -20.5, -19.5);
                    check ("loudness meter: whole song (LUFS)", meter->integrated.load(), -20.5, -19.5);
                    check ("loudness meter: peak (dB)", meter->peak.load(), -20.2, -19.8);
                }
                else
                {
                    ok = false;
                }

                return ok;
            },
            15000 });

        steps.push_back ({ "2.3 piano roll tools: a chord on a note, an arpeggio from it, a note chopped into a roll, a strum, flip, reverse, half length, a velocity ramp, humanize",
            {},
            [this]
            {
                auto edit = te::createEmptyEdit (engine, juce::File());
                song::createDefaultSong (*edit);

                if (song::getChannels (*edit).isEmpty())
                    song::addChannel (*edit, song::InstrumentKind::synth);

                const auto id = song::getChannelID (*song::getChannels (*edit).getFirst());
                auto pattern = song::addPattern (*edit, "Tools", 1);
                bool ok = true;
                auto check = [&ok] (const juce::String& what, bool good)
                {
                    std::cout << "    " << what << ": " << (good ? "yes" : "NO") << std::endl;
                    ok = ok && good;
                };
                auto near = [] (double a, double b) { return std::abs (a - b) < 1.0e-6; };
                auto notesNow = [&] { return song::getNotes (pattern, id); };
                auto has = [&] (int pitch, double beat, double length)
                {
                    for (auto& n : notesNow())
                        if ((int) n[song::ids::p] == pitch && near (n[song::ids::b], beat) && near (n[song::ids::l], length))
                            return true;

                    return false;
                };

                // A minor chord on C5, for a beat.
                juce::Array<juce::ValueTree> one;
                one.add (song::addNote (*edit, pattern, id, 60, 0.0, 1.0, 100));
                const int added = notetools::addChord (*edit, pattern, id, one, 1, 24, 96).size();
                const int addedAgain = notetools::addChord (*edit, pattern, id, one, 1, 24, 96).size();
                check ("minor chord on C5 adds D#5 and G5, once", added == 2 && addedAgain == 0 && notesNow().size() == 3
                                                                     && has (63, 0.0, 1.0) && has (67, 0.0, 1.0));

                // Up and down, a step each: C D# G D#.
                const int arp = notetools::arpeggiate (*edit, pattern, id, notesNow(), 0.25, notetools::Arp::upDown).size();
                check ("arpeggio up and down: C D# G D#, a step each", arp == 4 && notesNow().size() == 4 && has (60, 0.0, 0.25) && has (63, 0.25, 0.25)
                                                                          && has (67, 0.5, 0.25) && has (63, 0.75, 0.25));

                // Back to front: G is still third, the two D# swap, C comes last.
                notetools::reverse (*edit, notesNow());
                check ("reverse: D# G D# C", has (63, 0.0, 0.25) && has (67, 0.25, 0.25) && has (63, 0.5, 0.25) && has (60, 0.75, 0.25));

                // Upside down: C (lowest) <-> G (highest), D# stays 3 above the low one -> E.
                notetools::flip (*edit, notesNow());
                check ("flip: the highest and lowest swap", has (64, 0.0, 0.25) && has (60, 0.25, 0.25) && has (64, 0.5, 0.25) && has (67, 0.75, 0.25));

                notetools::velocityRamp (*edit, notesNow(), 40, 127);
                int firstVelocity = 0, lastVelocity = 0;

                for (auto& n : notesNow())
                {
                    if (near (n[song::ids::b], 0.0))    firstVelocity = n[song::ids::v];
                    if (near (n[song::ids::b], 0.75))   lastVelocity = n[song::ids::v];
                }

                check ("velocity ramp: 40 at the first note, 127 at the last", firstVelocity == 40 && lastVelocity == 127);

                notetools::scaleLengths (*edit, notesNow(), 0.5, 4.0);
                check ("half as long: every note an eighth of a beat", has (64, 0.0, 0.125) && has (67, 0.75, 0.125));

                for (auto& n : notesNow())
                    song::removeNote (*edit, n);

                // A beat-long note chopped into four steps.
                juce::Array<juce::ValueTree> longNote;
                longNote.add (song::addNote (*edit, pattern, id, 72, 2.0, 1.0, 90));
                const int pieces = notetools::chop (*edit, pattern, id, longNote, 0.25).size();
                check ("chop: a beat becomes 4 steps", pieces == 4 && notesNow().size() == 4 && has (72, 2.0, 0.25) && has (72, 2.75, 0.25));

                for (auto& n : notesNow())
                    song::removeNote (*edit, n);

                // A strummed chord: later starts going up, the same end.
                for (int pitch : { 48, 52, 55 })
                    song::addNote (*edit, pattern, id, pitch, 3.0, 1.0, 100);

                notetools::strum (*edit, notesNow(), 0.05, false, 4.0);
                check ("strum up: each note 0.05 beats after the one below, all ending together",
                       has (48, 3.0, 1.0) && has (52, 3.05, 0.95) && has (55, 3.1, 0.9));

                juce::Random random (23);
                notetools::humanize (*edit, notesNow(), random, 0.02, 10, 4.0);
                bool humanOk = notesNow().size() == 3;

                for (auto& n : notesNow())
                {
                    const int pitch = n[song::ids::p];
                    const double wanted = pitch == 48 ? 3.0 : pitch == 52 ? 3.05 : 3.1;
                    const int velocity = n[song::ids::v];
                    humanOk = humanOk && std::abs ((double) n[song::ids::b] - wanted) <= 0.02 + 1.0e-9 && velocity >= 90 && velocity <= 110;
                }

                check ("humanize: starts within 0.02 beats, velocities within 10", humanOk);
                edit = nullptr;
                return ok;
            },
            10000 });

        steps.push_back ({ "2.4 listening tools: quiet parts of a take found (strip silence), a 140 BPM loop's tempo, no tempo in noise, the key of an A minor and a G major melody",
            {},
            [this]
            {
                bool ok = true;
                auto check = [&ok] (const juce::String& what, bool good, const juce::String& got)
                {
                    std::cout << "    " << what << ": " << got << (good ? "" : "   <-- WRONG") << std::endl;
                    ok = ok && good;
                };

                // Strip silence: sound at 1.0-2.0 s and 4.0-4.5 s (with a 0.1 s dip at 1.5 s) in 6 s.
                std::vector<float> peaks (600, 0.0005f);

                for (int i = 100; i < 200; ++i)  peaks[(size_t) i] = i >= 150 && i < 160 ? 0.001f : 0.5f;
                for (int i = 400; i < 450; ++i)  peaks[(size_t) i] = 0.3f;

                const auto regions = audiotools::findSoundRegions (peaks, 0.01, audiotools::silenceThresholdDb (0.5f));
                juce::String found;

                for (auto& r : regions)
                    found << juce::String (r.getStart(), 2) << "-" << juce::String (r.getEnd(), 2) << " ";

                check ("strip silence finds two parts (0.96-2.15 and 3.96-4.65 s)",
                       regions.size() == 2 && std::abs (regions[0].getStart() - 0.96) < 0.011 && std::abs (regions[0].getEnd() - 2.15) < 0.011
                         && std::abs (regions[1].getStart() - 3.96) < 0.011 && std::abs (regions[1].getEnd() - 4.65) < 0.011, found);

                // A drum loop at 140 BPM: noise bursts on a kick-like pattern of 16ths, 8 s.
                const double sr = 11025.0;
                juce::Random random (140);
                std::vector<float> loop ((size_t) (sr * 8.0), 0.0f);
                const float pattern[16] = { 1.0f, 0, 0, 0, 0.5f, 0, 0, 0, 1.0f, 0, 0.3f, 0, 0.5f, 0, 0, 0 };

                for (int k = 0;; ++k)
                {
                    const auto start = (size_t) (k * 60.0 / 140.0 / 4.0 * sr);

                    if (start >= loop.size())
                        break;

                    if (pattern[k % 16] > 0.0f)
                        for (size_t i = 0; i < (size_t) (sr * 0.03) && start + i < loop.size(); ++i)
                            loop[start + i] += pattern[k % 16] * std::exp (-(float) i / (float) (sr * 0.006)) * (random.nextFloat() * 2.0f - 1.0f);
                }

                const double bpm = audiotools::estimateBpm (loop.data(), (int) loop.size(), sr);
                check ("a 140 BPM loop's tempo", bpm > 139.0 && bpm < 141.0, juce::String (bpm, 2));

                std::vector<float> noise ((size_t) (sr * 6.0));

                for (auto& s : noise)
                    s = random.nextFloat() * 2.0f - 1.0f;

                const double noiseBpm = audiotools::estimateBpm (noise.data(), (int) noise.size(), sr);
                check ("steady noise has no tempo", noiseBpm == 0.0, juce::String (noiseBpm, 2));

                // Melodies of plucked notes (three harmonics each), a quarter of a second a note.
                auto melody = [sr] (std::initializer_list<int> pitches)
                {
                    std::vector<float> out;

                    for (int pitch : pitches)
                    {
                        const double hz = 440.0 * std::pow (2.0, (pitch - 69) / 12.0);

                        for (int i = 0; i < (int) (sr * 0.25); ++i)
                        {
                            const double t = i / sr, w = juce::MathConstants<double>::twoPi * hz * t;
                            out.push_back ((float) (0.4 * std::exp (-3.0 * t) * (std::sin (w) + 0.4 * std::sin (2.0 * w) + 0.2 * std::sin (3.0 * w))));
                        }
                    }

                    return out;
                };

                const auto aMinor = melody ({ 57, 60, 64, 69, 67, 65, 64, 62, 60, 59, 57, 64, 57, 60, 64, 57 });
                const auto gMajor = melody ({ 55, 59, 62, 67, 66, 64, 62, 60, 59, 57, 55, 62, 55, 59, 62, 55 });
                const auto keyA = audiotools::estimateKey (aMinor.data(), (int) aMinor.size(), sr);
                const auto keyG = audiotools::estimateKey (gMajor.data(), (int) gMajor.size(), sr);
                check ("an A minor melody's key", keyA.note == 9 && keyA.minor, keyA.toString() + " (" + juce::String (keyA.confidence, 2) + ")");
                check ("a G major melody's key", keyG.note == 7 && ! keyG.minor, keyG.toString() + " (" + juce::String (keyG.confidence, 2) + ")");
                return ok;
            },
            15000 });

        steps.push_back ({ "2.2 speed: a big song (40 channels, 60 patterns of 480 notes, 600 clips) - comparing copies, the unsaved-changes check and a SONG-mode compile are fast; copies compare exactly as in 2.1",
            [this] { bigSongResult = runBigSongSpeedTest() ? 1 : 0; },
            [this] { return bigSongResult == 1; },
            120000 });

        steps.push_back ({ "2.6 playhead: moves evenly on every frame, between the engine's 50 Hz positions",
            [this] { playheadClockResult = runPlayheadClockTest() ? 1 : 0; },
            [this] { return playheadClockResult == 1; },
            5000 });

        steps.push_back ({ "2.6 speed: drawing a big song's playlist (1200 pattern clips, audio, automation with 400 points) - ms a frame zoomed out, scrolling, zooming, zoomed into audio, the playhead strip",
            [this] { playlistDrawResult = runPlaylistDrawTest() ? 1 : 0; },
            [this] { return playlistDrawResult == 1; },
            120000 });

        steps.push_back ({ "Final check: all copies identical, and so is what they play",
            [this] { dump ("host-final", H()); dump ("peer1-final", P1()); dump ("peer2-final", P2()); },
            [this] { return hashesEqual() && compiledEqualEverywhere() && engineRoutingMatchesEverywhere(); }, 4000, 1600 });

        // 1.12.2 (after the final check: it replaces the song): the host starts a new song and,
        // a moment later, another one - the others' follow-up changes to the first one arrive
        // after the second. They used to fail there and make everyone fetch a fresh copy.
        steps.push_back ({ "1.12.2: the host starts two new songs in a row -> late changes to the first one are dropped, nobody needs a fresh copy",
            [this]
            {
                resyncsBefore = peer1.getResyncCount() + peer2.getResyncCount();
                host.newProject();
                juce::Timer::callAfterDelay (40, [this]
                {
                    // A different song (no channels, other track IDs): the late changes can't land on it.
                    host.newProject ([] (te::Edit& e) { song::addInsert (e, "Vox"); }, "Second song");
                });
            },
            [this]
            {
                return hashesEqual() && peer1.getResyncCount() + peer2.getResyncCount() == resyncsBefore
                    && everywhere ([] (te::Edit& e) { return song::getTitle (e) == "Second song"; });
            },
            8000, 4000 });

        //==============================================================================
        // Developer probe (--flp=<file>; last, as it replaces the song): the host imports a real FL template, the others get it;
        // nobody touches anything for 15 s, then copies must still agree with no fresh copies.
        if (probeFlp.existsAsFile())
        {
            steps.push_back ({ "Probe: a real FL template on 3 PCs stays in step while idle (no fresh copies)",
                [this]
                {
                    flimport::Project project;
                    const auto error = flimport::parse (probeFlp, project);
                    std::cout << "    parse: " << (error.isEmpty() ? "ok" : error) << std::endl;
                    flimport::Options options;
                    options.inserts = project.getUsedInserts();
                    host.newProject ([&] (te::Edit& e) { flimport::apply (e, project, options); }, "probe");
                    probeResyncs = peer1.getResyncCount() + peer2.getResyncCount();
                },
                [this]
                {
                    const int resyncs = peer1.getResyncCount() + peer2.getResyncCount() - probeResyncs;
                    std::cout << "    after 15 s: hashes equal " << hashesEqual() << ", fresh copies " << resyncs << std::endl;

                    if (! hashesEqual())
                    {
                        std::cout << "    peer1 vs host: " << collab::EditSync::describeFirstDifference (H().state, P1().state) << std::endl;
                        std::cout << "    peer2 vs host: " << collab::EditSync::describeFirstDifference (H().state, P2().state) << std::endl;
                    }

                    return hashesEqual() && resyncs == 0;
                },
                16000, 15000 });
        }

        // These interruptions deliberately create chat events. Run them after
        // the roster and chat tests, which check the exact number of events.
        steps.push_back ({ "2.7 reconnect: an interrupted TCP session rejoins the same song exactly once",
            [this] {},
            [this, interrupted = false, reported = juce::String()] () mutable
            {
                // An interrupted link rejoins by itself only when nothing is left to
                // save; a guest still sending changes keeps a local draft instead, as
                // the draft tests below expect. Wait for that quiet moment so the cut
                // lands on the same state on every machine.
                if (! interrupted)
                {
                    const auto pending = peer1.describePendingLocalChanges();

                    if (pending.isNotEmpty())
                    {
                        if (reported != pending)
                        {
                            reported = pending;
                            std::cout << "    waiting for peer1: " << pending << std::endl;
                        }

                        return false;
                    }

                    interrupted = true;
                    host.interruptPeerForTest (peer1);
                }

                return allJoined() && hashesEqual() && host.getNumConnectedPeers() == 2
                                 && peer1.getLastReplaceReason() == "reconnect";
            }, 20000, 2400 });

        steps.push_back ({ "2.7 reconnect: interrupted FLAC restarts and verifies, Listen remains optional",
            [this]
            {
                peer1.joinShare ("0");
                host.setUploadLimit (512 * 1024);
                auto audio = host.getAssetStore().importAudioFile (writeTestWav (testRoot.getChildFile ("retry.wav"), 17.0, 0, true));
                bigHash = audio.hash;
                if (audio.ok()) song::addImportedAudio (H(), audio, "retry.wav", 9, 0);
            },
            [this, interrupted = false] () mutable
            {
                auto& store = peer1.getAssetStore();
                if (! interrupted && store.isDownloading (bigHash) && store.getProgress (bigHash) > 0.02
                    && store.getProgress (bigHash) < 0.95 && peer1.isFollowingShare())
                {
                    interrupted = true;
                    host.interruptPeerForTest (peer1);
                    host.setUploadLimit (0);
                }
                return interrupted && allJoined() && ! peer1.isFollowingShare() && peer1.canResumeListen ("0")
                    && hasVerified (peer1, bigHash) && hasVerified (peer2, bigHash) && hashesEqual();
            }, 20000 });

        steps.push_back ({ "2.7 reconnect: edits during an outage stay local, and the draft reopens",
            [this] { host.interruptPeerForTest (peer1); },
            [this, added = false, started = false, opened = std::make_shared<bool> (false)] () mutable
            {
                if (! added && peer1.isReconnecting())
                {
                    song::addMarker (P1(), 109.0, "offline-only", "test");
                    added = true;
                }
                if (! started && added && ! peer1.isReconnecting() && peer1.lastDraft().existsAsFile())
                {
                    started = true;
                    fourth.setAssetFolder (testRoot.getChildFile ("draft-check-assets"));
                    fourth.openProject (peer1.lastDraft(), [opened] (auto error) { *opened = error.isEmpty(); });
                }
                if (! *opened || ! fourth.getEdit()) return false;
                auto count = [] (te::Edit& e)
                {
                    int n = 0;
                    for (auto m : song::getMarkers (e))
                        if (m[song::ids::text].toString() == "offline-only") ++n;
                    return n;
                };
                return count (P1()) == 1 && count (*fourth.getEdit()) == 1 && count (H()) == 0 && count (P2()) == 0;
            }, 20000 });

        steps.push_back ({ "2.7 reconnect: explicit Join returns to shared copy with no duplicate",
            [this] { peer1.join ("127.0.0.1", port); },
            [this] { return allJoined() && hashesEqual() && song::getClips (P1()).size() == song::getClips (H()).size(); } });

        steps.push_back ({ "2.7 reconnect: a preset-only edit cannot be lost to a matching network hash",
            [this] { host.interruptPeerForTest (peer1); },
            [this, changed = false, previous = juce::File()] () mutable
            {
                if (! changed && peer1.isReconnecting())
                {
                    previous = peer1.lastDraft();
                    auto plugins = te::getAllPlugins (P1(), true);
                    if (plugins.isEmpty()) return false;
                    plugins.getFirst()->state.setProperty ("state", "test-change-while-offline", nullptr);
                    changed = true;
                }
                return changed && ! peer1.isReconnecting() && peer1.getMode() == collab::Session::Mode::offline
                    && previous != peer1.lastDraft() && peer1.lastDraft().existsAsFile();
            }, 20000 });

        steps.push_back ({ "2.7 reconnect: explicit return after preserving preset",
            [this] { peer1.join ("127.0.0.1", port); },
            [this] { return allJoined() && hashesEqual(); } });

        steps.push_back ({ "2.7 reconnect: cancellation stays offline past first retry",
            [this] { host.interruptPeerForTest (peer1); },
            [this, cancelled = false, at = juce::uint32()] () mutable
            {
                if (! cancelled && peer1.isReconnecting())
                {
                    peer1.leave();
                    at = juce::Time::getMillisecondCounter();
                    cancelled = true;
                }
                return cancelled && juce::Time::getMillisecondCounter() - at > 2400
                    && ! peer1.isReconnecting() && peer1.getMode() == collab::Session::Mode::offline;
            } });

        steps.push_back ({ "2.7 reconnect: manual Join before song replacement",
            [this] { peer1.join ("127.0.0.1", port); },
            [this] { return allJoined() && hashesEqual(); } });

        steps.push_back ({ "2.7 reconnect: changed host project cannot silently replace the guest's song",
            [this] { host.interruptPeerForTest (peer1); },
            [this, changed = false, original = juce::ValueTree(), previous = juce::File()] () mutable
            {
                if (! changed && peer1.isReconnecting())
                {
                    original = P1().state;
                    previous = peer1.lastDraft();
                    changed = host.newProject().isEmpty();
                }
                return changed && ! peer1.isReconnecting() && peer1.getMode() == collab::Session::Mode::offline
                    && previous != peer1.lastDraft() && peer1.lastDraft().existsAsFile() && P1().state == original;
            }, 20000 });

        steps.push_back ({ "2.7 reconnect: recording survives loss, draft includes the finished local take",
            [this]
            {
                if (! soundCard) soundCard = std::make_unique<SimulatedSoundCard> (engine);
                auto& rec = peer2.getRecorder();
                rec.setLoopEnabled (false);
                rec.setPunch ({});
                auto* vocals = song::addInsert (P2(), "Offline voice");
                auto inputs = rec.getInputs();
                peer2.setCountInBars (0);
                if (! inputs.isEmpty()) rec.setInputFor (vocals->itemID.toString(), inputs[0].id);
                recordStarted = peer2.startRecording (0.0);
            },
            [this, stage = 0, opened = std::make_shared<bool> (false)] () mutable
            {
                if (stage == 0 && recordStarted && peer2.isRecording())
                {
                    soundCard->feed (0.5, 0.25f);
                    host.interruptPeerForTest (peer2);
                    ++stage;
                }
                if (stage == 1 && peer2.isReconnecting() && peer2.isRecording())
                {
                    soundCard->feed (1.0, 0.25f);
                    peer2.setPlaying (false);
                    ++stage;
                }
                if (stage == 2 && ! peer2.isReconnecting() && peer2.lastDraft().existsAsFile())
                {
                    fourth.openProject (peer2.lastDraft(), [opened] (auto err) { *opened = err.isEmpty(); });
                    ++stage;
                }
                if (! *opened || ! fourth.getEdit()) return false;
                for (auto c : song::getClips (*fourth.getEdit()))
                {
                    auto hash = c[song::ids::asset].toString();
                    if (song::isAudioClip (c) && song::isTakeAsset (*fourth.getEdit(), hash)
                        && hasVerified (fourth, hash) && ! audioClipOf (H(), hash).isValid())
                        return true;
                }
                return false;
            }, 24000, 300 });

        steps.push_back ({ "2.7 reconnect: manual Join before simulated disk failure",
            [this] { peer1.join ("127.0.0.1", port); },
            [this] { return peer1.getMode() == collab::Session::Mode::joined; } });

        steps.push_back ({ "2.7 reconnect: a failed draft blocks replacement until saved",
            [this]
            {
                auto blockedRoot = testRoot.getChildFile ("unwritable-root");
                blockedRoot.replaceWithText ("a file, not a directory");
                appdata::setRootForThisRun (blockedRoot);
                host.interruptPeerForTest (peer1);
            },
            [this, changed = false] () mutable
            {
                if (! changed && peer1.isReconnecting())
                {
                    song::addMarker (P1(), 113, "not saved", "test");
                    changed = true;
                }
                return changed && peer1.needsDraftSave() && ! peer1.join ("127.0.0.1", port)
                    && peer1.getMode() == collab::Session::Mode::offline;
            }, 12000 });
        steps.push_back ({ "2.7 reconnect: saving a copy unlocks manual recovery",
            [this, root = appdata::getRoot()]
            {
                appdata::setRootForThisRun (root);
                peer1.saveProject (testRoot.getChildFile ("recovered/recovered.cotosong"), true, [] (auto) {});
            },
            [this] { return ! peer1.isBusyWithFile() && ! peer1.needsDraftSave()
                         && testRoot.getChildFile ("recovered/recovered.cotosong").existsAsFile(); } });

        // 3.0: a sound still being converted when another song is opened used to land in that one.
        struct Panels
        {
            Panels (te::Engine& e, collab::Session& s) : state (s), rack (e, state), playlist (state) {}
            EditorState state;
            ChannelRack rack;
            Playlist playlist;
        };
        auto panels = std::make_shared<std::unique_ptr<Panels>>();

        steps.push_back ({ "3.0 import: sounds dropped on the rack and the playlist join the open song",
            [this, panels]
            {
                newError = fourth.newProject();
                *panels = std::make_unique<Panels> (engine, fourth);
                channelsBefore = song::getChannels (*fourth.getEdit()).size();
                (*panels)->rack.addSoundFile (voiceFile);
                (*panels)->playlist.importFiles ({ toneFile }, 3, 0.0);
            },
            [this]
            {
                auto& e = *fourth.getEdit();
                int audio = 0;
                for (auto& c : song::getClips (e))
                    audio += song::isAudioClip (c) ? 1 : 0;
                return newError.isEmpty() && audio == 1 && song::getChannels (e).size() == channelsBefore + 2;
            },
            10000 });

        steps.push_back ({ "3.0 import: another song opened while they are converted -> they stay out of it, and it says so",
            [this, panels]
            {
                notAdded = 0;
                fourth.onLog = [this] (const juce::String& m) { notAdded += m.contains ("The song changed before this could be added") ? 1 : 0; };
                (*panels)->rack.addSoundFile (bigFile);
                (*panels)->playlist.importFiles ({ bigFile }, 3, 0.0);
                newError = fourth.newProject();     // (the answers can only arrive after this)
                fourth.getEdit()->getUndoManager().clearUndoHistory();
                channelsBefore = song::getChannels (*fourth.getEdit()).size();
            },
            [this, panels]
            {
                if (notAdded < 2)
                    return false;

                auto& e = *fourth.getEdit();
                const bool ok = newError.isEmpty() && song::getChannels (e).size() == channelsBefore && song::getAssets (e).size() == 0;
                fourth.onLog = nullptr;
                panels->reset();
                return ok;
            },
            20000 });
    }

    void timerCallback() override
    {
        if (current >= steps.size())
        {
            stopTimer();
            std::cout << "\nLongest message-thread gap: " << worstGapMs << " ms (" << worstGapStep << ")" << std::endl;
            std::cout << "\n" << passed << " passed, " << failed << " failed, " << skipped << " skipped" << std::endl;

            for (auto& f : failures)
                std::cout << "  FAILED: " << f << std::endl;

            for (auto* sess : { &host, &peer1, &peer2 })
                if (auto* es = sess->getSync())
                {
                    auto st = es->getStats();
                    std::cout << sess->peerName << ": sent " << st.sent << ", applied " << st.applied
                              << ", failed " << st.failed << ", knobs sent " << st.paramsSent
                              << " / applied " << st.paramsApplied << "; top sent:" << std::endl;

                    for (auto& line : es->getTopSentKinds (6))
                        std::cout << "      " << line << std::endl;
                }

            std::cout << "resyncs: peer1 " << peer1.getResyncCount() << ", peer2 " << peer2.getResyncCount() << std::endl;
            finished (failed == 0 ? 0 : 1);
            return;
        }

        auto& step = steps[current];
        auto now = juce::Time::getMillisecondCounter();

        if (lastTick != 0 && ! step.name.startsWith ("Watchdog:"))
        {
            const auto gap = (int) (now - lastTick);
            if (gap > worstGapMs)
            {
                worstGapMs = gap;
                worstGapStep = step.name;
            }

            if (gap >= 1000)
                std::cout << "    note: the message thread was busy for " << gap << " ms" << std::endl;
        }

        lastTick = now;

        if (! actionRun)
        {
            std::cout << "\n> " << step.name << std::endl;

            if (step.optional && ((step.name.contains ("VST3") && ! pluginFile.exists())
                                  || (step.name.contains ("VST2") && ! vst2File.exists())))
            {
                std::cout << "  SKIPPED (no --plugin given)" << std::endl;
                ++skipped;
                advance();
                return;
            }

            actionRun = true;
            stepStart = now;

            if (step.action)
                step.action();

            return;
        }

        const auto elapsed = (int) (now - stepStart);

        if (elapsed >= step.minWaitMs && step.done())
        {
            std::cout << "  PASS (" << elapsed << " ms)" << std::endl;
            ++passed;
            advance();
        }
        else if (elapsed > step.timeoutMs)
        {
            if (step.optional)
            {
                std::cout << "  SKIPPED (optional; not supported in this environment)" << std::endl;
                ++skipped;
            }
            else
            {
                std::cout << "  FAIL (timed out after " << elapsed << " ms)" << std::endl;
                ++failed;
                failures.add (step.name);
            }

            advance();
        }
    }

    void advance()
    {
        ++current;
        actionRun = false;
    }
};

SelfTest::SelfTest (te::Engine& e, const juce::StringArray& args, std::function<void (int)> onFinished)
    : impl (std::make_unique<Impl> (e, args, std::move (onFinished)))
{
}

SelfTest::~SelfTest() = default;
