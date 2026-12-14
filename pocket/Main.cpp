#include <JuceHeader.h>
#include "CotoReverb.h"
#include "ProjectFile.h"
#include "ProjectTransfer.h"

namespace te = tracktion::engine;

namespace
{
struct Offline final : te::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override { return false; }
    bool shouldOpenAudioInputByDefault() override { return false; }
};

juce::Result probe (const juce::File& root)
{
    using juce::Result;
    te::Engine engine ("CotoPocketProbe", std::make_unique<te::UIBehaviour>(), std::make_unique<Offline>());
    auto song = te::createEmptyEdit (engine);
    juce::ValueTree track (te::IDs::TRACK);
    song.addChild (track, -1, nullptr);

    juce::PluginDescription description;
    description.name = "PocketMissing";
    description.pluginFormatName = "VST3";
    description.fileOrIdentifier = "PocketMissing.vst3";
    description.uniqueId = 12345;
    auto plugin = te::ExternalPlugin::create (engine, description);
    auto chunk = juce::MemoryBlock ("Pocket", 6).toBase64Encoding();
    plugin.setProperty (te::IDs::state, chunk, nullptr);
    track.addChild (plugin, 0, nullptr);

    // Check the delayed signal, independently of the direct impulse.
    rvb::Processor reverb;
    reverb.prepare (48000);
    juce::AudioBuffer<float> buffer (2, 12032);
    buffer.clear();
    buffer.setSample (0, 0, 0.5f);
    for (int i = 0; i < buffer.getNumSamples(); i += 128)
    {
        float* channels[] = { buffer.getWritePointer (0, i), buffer.getWritePointer (1, i) };
        reverb.process (channels, 2, 128);
    }
    const auto tail = buffer.getMagnitude (128, buffer.getNumSamples() - 128);
    if (! std::isfinite (tail) || tail < 0.0001f) return Result::fail ("reverb tail");

    auto file = [&] (const char* path) { return root.getChildFile (path); };
    auto wav = file ("Impulse.wav");
    {
        std::unique_ptr<juce::OutputStream> out = wav.createOutputStream();
        juce::WavAudioFormat format;
        auto writer = format.createWriterFor (out, juce::AudioFormatWriterOptions{}
            .withSampleRate (48000).withNumChannels (2).withBitsPerSample (24));
        if (! writer || ! writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples()))
            return Result::fail ("write impulse");
    }

    AssetStore from (file ("source")), to (file ("target"));
    auto audio = from.importAudioFile (wav);
    if (! audio.ok()) return Result::fail ("import impulse " + audio.error);
    auto source = file ("pc/Test.cotosong");
    auto saved = project::save (source, song, from, { { audio.hash, "Impulse.wav", true } }, true, "probe");
    if (! saved.ok()) return Result::fail ("save " + saved.error);
    auto packed = transfer::pack (source, file ("package"));
    if (packed.failed()) return packed;
    bool conflict = false;
    auto unpacked = transfer::unpack (file ("package/Project.cotopack"), file ("mobile"), {}, conflict);
    if (unpacked.failed()) return unpacked;
    auto copy = file ("mobile/Project.cotosong");
    if (conflict || juce::SHA256 (source) != juce::SHA256 (copy))
        return Result::fail ("project mismatch");
    auto loaded = project::load (copy, to);
    if (! loaded.ok() || loaded.audioRestored != 1 || AssetStore::fingerprint (to.getFile (audio.hash)) != audio.hash)
        return Result::fail ("restore FLAC");
    auto openWithState = [&] (const juce::ValueTree& state) -> std::unique_ptr<te::Edit>
    {
        auto edit = te::loadEditFromState (engine, state, te::Edit::forEditing);
        if (edit)
            for (auto* t : te::getAudioTracks (*edit))
                for (auto* fx : t->pluginList.getPlugins())
                    if (auto* ext = dynamic_cast<te::ExternalPlugin*> (fx))
                        if (! ext->getAudioPluginInstance() && ext->state[te::IDs::state].toString() == chunk)
                            return edit;
        return {};
    };
    auto edit = openWithState (loaded.song);
    if (! edit) return Result::fail ("missing plugin state on import");
    auto next = file ("saved/Project.cotosong");
    auto resaved = project::save (next, edit->state.createCopy(), to,
                                  { { audio.hash, "Impulse.wav", true } }, true, "offline");
    if (! resaved.ok()) return Result::fail ("resave " + resaved.error);
    edit.reset();
    AssetStore fresh (file ("fresh"));
    auto reopened = project::load (next, fresh);
    if (! reopened.ok() || reopened.audioRestored != 1 || ! openWithState (reopened.song))
        return Result::fail ("reopen offline save");
    return Result::ok();
}

class ProbeApp final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "CotoPocketProbe"; }
    const juce::String getApplicationVersion() override { return "0.1.0"; }
    void shutdown() override {}
    void initialise (const juce::String&) override
    {
        juce::MessageManager::callAsync ([this]
        {
            auto root = juce::File::getSpecialLocation (juce::File::tempDirectory)
                            .getChildFile ("Pocket-" + juce::Uuid().toString());
            auto result = root.createDirectory();
            if (result.wasOk())
            {
                result = probe (root);
                root.deleteRecursively();
            }
            auto report = result.wasOk() ? juce::String ("PASS") : "FAIL " + result.getErrorMessage();
           #if JUCE_IOS
            juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                .getChildFile ("probe.txt").replaceWithText (report);
           #else
            std::cout << report << std::endl;
            setApplicationReturnValue (result.wasOk() ? 0 : 1);
            quit();
           #endif
        });
    }
};
}

START_JUCE_APPLICATION (ProbeApp)
