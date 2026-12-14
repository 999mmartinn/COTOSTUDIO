// Disposable visual CI probe. The private root is created before loading preferences.

bool MainComponent::captureThemes (const juce::File& folder)
{
    if (! folder.createDirectory() || ! state.getEdit()) return false;
    auto& edit = *state.getEdit();
    auto input = appdata::getRoot().getChildFile ("tone.wav");
    {
        std::unique_ptr<juce::OutputStream> out (input.createOutputStream());
        auto writer = juce::WavAudioFormat().createWriterFor (out, juce::AudioFormatWriterOptions{}
            .withSampleRate (44100).withNumChannels (1).withBitsPerSample (16));
        if (! writer) return false;
        juce::AudioBuffer<float> data (1, 88200);
        for (int i = 0; i < data.getNumSamples(); ++i)
            data.setSample (0, i, (float) (0.7 * std::sin (i * 0.04) * std::sin (i * 0.00017)));
        if (! writer->writeFromAudioSampleBuffer (data, 0, data.getNumSamples())) return false;
    }
    auto asset = session.getAssetStore().importAudioFile (input);
    if (! asset.ok()) return false;
    auto clip = song::addImportedAudio (edit, asset, "Adlib.wav", 2, 0.0);
    if (! clip.isValid()) return false;
    clip.setProperty ("gainPoints", "0,0;0.5,-12;1,5;1.5,-15;2,0", nullptr);
    clip.setProperty ("wordFx", "0,0.42,1;0.5,0.97,2;1,1.48,3;1.55,1.98,4", nullptr);
    auto note = PrivateLyrics::location (edit, {});
    if (! PrivateLyrics::saveCopy (note, "[Verso]\nPrueba de voz\n\n[Estribillo]\nLa segunda toma")) return false;
    refresh (true);
    toggleLyrics();
    if (! lyrics || ! lyrics->isVisible()) return false;
    auto save = [&] (const juce::String& name, const juce::Image& img)
    {
        juce::FileOutputStream stream (folder.getChildFile (name + ".png"));
        return stream.openedOk() && juce::PNGImageFormat().writeImageToStream (img, stream);
    };
    vocal::VocalPanel gain (session, clip);
    juce::Thread::sleep (250);
    for (auto choice : theme::choices)
    {
        const juce::String prefix = juce::String (choice.id) + "-";
        theme::applySkin (choice.id);
        sendLookAndFeelChange();
        gain.sendLookAndFeelChange();
        PluginPerformancePanel cpu (session);
        for (auto w : { 1240, 1280, 1366, 1440, 1536, 1600, 1920 })
        {
            setSize (w, w == 1280 ? 800 : 1080);
            resized();
            if (playlist.getBounds().intersects (lyrics->getBounds()) || ! getLocalBounds().contains (lyrics->getBounds())) return false;
            juce::Array<juce::Rectangle<int>> controls;
            for (auto* child : playlist.getChildren())
                if (dynamic_cast<juce::Button*> (child) || dynamic_cast<juce::ComboBox*> (child))
                {
                    auto bounds = child->getBounds();
                    if (bounds.getWidth() < 30 || bounds.getHeight() < 20 || ! playlist.getLocalBounds().contains (bounds)) return false;
                    for (auto other : controls)
                        if (other.intersects (bounds)) return false;
                    controls.add (bounds);
                }
            if (controls.size() != 7) return false;
            if (w != 1280 && w != 1920) continue;
            if (! save (prefix + juce::String (w), createComponentSnapshot (getLocalBounds()))) return false;
        }
        for (float scale : { 1.0f, 1.5f })
        {
            auto suffix = scale > 1 ? "-150" : "-100";
            if (! save (prefix + "gain" + suffix, gain.createComponentSnapshot (gain.getLocalBounds(), true, scale))
                || ! save (prefix + "cpu" + suffix, cpu.createComponentSnapshot (cpu.getLocalBounds(), true, scale))) return false;
        }
        // Render the translated menu labels with the product's actual menu metrics.
        juce::StringArray items { TRANS ("Quickly bounce to audio"), TRANS ("Without effects (Dry)"),
            TRANS ("With effects (Wet)"), TRANS ("With effects and sends (Wet)"), TRANS ("Clip gain and word effects..."),
            TRANS ("Save track preset..."), TRANS ("Create track from preset"), TRANS ("Select all clips in this group"),
            TRANS ("Freeze on this computer"), TRANS ("Freeze through effect locally"), TRANS ("Publish render for session"),
            TRANS ("QuickPunch during playback"), TRANS ("Recording / mixing mode"), TRANS (juce::String::fromUTF8 ("Mix · full master chain")),
            TRANS (juce::String::fromUTF8 ("Record · direct monitoring")), TRANS (juce::String::fromUTF8 ("Record · software monitoring")),
            TRANS ("Record skips heavy master FX locally. Check volume first.") };
        int width = 0, height = 0;
        for (auto label : items)
        {
            int w = 0;
            theme::look().getIdealPopupMenuItemSize (label, false, 0, w, height);
            width = juce::jmax (width, w);
        }
        juce::Image image (juce::Image::RGB, width, height * items.size(), true);
        // End the Direct2D draw before reading the backing pixels for the PNG.
        {
            juce::Graphics g (image);
            g.fillAll (theme::colours::menu);
            for (int i = 0; i < items.size(); ++i)
                theme::look().drawPopupMenuItem (g, { 0, i * height, width, height }, false, i != 16,
                    i == 2, i == 11, i == 0 || i == 9 || i == 12, items[i], {}, nullptr, nullptr);
        }
        if (image.getPixelAt (0, 0).getBrightness() == 0.0f) return false;
        if (! save (prefix + "labels", image)) return false;
    }
    return true;
}
