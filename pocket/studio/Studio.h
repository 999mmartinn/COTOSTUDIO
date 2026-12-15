#pragma once
#include "Deck.h"
#include "Effects.h"
#include "ClipEditor.h"
#include "PocketProject.h"
#include "DirectPanel.h"
#if JUCE_LINUX
 #include "../../Source/PocketTransferWindow.h"
#endif

namespace pocket
{
#if JUCE_IOS
Rectangle<int> safeBounds (Component&);
bool wiredOutput();
#endif

class Studio : public Component, private AudioIODeviceCallback, private Timer
{
public:
    Studio()
    {
        setLookAndFeel (&skin);
        setupTune();
        setupLayers();
        setupMixer();
        setupClips();
        disk.startThread();
        devices.addAudioCallback (this);
        for (auto* b : { &load, &record, &play, &rewind, &previous, &next })
        {
            addAndMakeVisible (b);
            b->setTitle (b->getName());
        }
        load.onClick = [this] { projectMenu(); };
        for (auto* b : { &punch, &earlier, &later, &lead, &openBeat })
        {
            addChildComponent (b);
            b->setColour (TextButton::buttonColourId, Colour (0xff302943));
        }
        openBeat.setColour (TextButton::buttonColourId, Colour (0xffbcafff));
        openBeat.setColour (TextButton::textColourOffId, Colour (0xff140e26));
        openBeat.onClick = [this] { if (! base && ! busy && ! waiting) choose(); };
        earlier.onClick = [this] { seekTo (cue - 1); };
        later.onClick = [this] { seekTo (cue + 1); };
        lead.onClick = [this]
        {
            leadSeconds = leadSeconds == 4 ? 1 : leadSeconds * 2;
            lead.setButtonText ("Lead " + String (leadSeconds) + "s");
            seekTo (cue);
        };
        punch.setClickingTogglesState (true);
        punch.setColour (TextButton::buttonOnColourId, Colour (0xffa995ff));
        punch.setColour (TextButton::textColourOnId, Colours::black);
        punch.onClick = [this]
        {
            seekTo (cue);
            status = punching() ? "Drag to cue, then listen or arm" : "Ready to play";
            update();
        };
        record.onClick = [this]
        {
            if (punching() && running && writing)
            {
                {
                    const ScopedLock lock (devices.getAudioCallbackLock());
                    if (deck.mode != Deck::recording) return;
                    if (! pass.toggle (deck.cursor))
                    {
                        status = "End or phrase limit reached / Stop";
                        repaint();
                        return;
                    }
                }
                status = pass.active ? "Recording phrase " + String (pass.count) : "Listening / Tap In for next phrase";
                update();
            }
            else if (punching() && running)
            {
                finish(); // Leave listen-only playback before requesting microphone access.
                arm();
            }
            else if (running) finish();
            else arm();
        };
        play.onClick = [this] { if (running) finish(); else start (false); };
        rewind.onClick = [this]
        {
            if (writing && punching() && ! pass.active && pass.count)
            {
                {
                    const ScopedLock lock (devices.getAudioCallbackLock());
                    auto& skip = pass.phrases[pass.count - 1].skipped;
                    skip = ! skip;
                }
                status = pass.phrases[pass.count - 1].skipped ? "Last phrase undone" : "Last phrase restored";
                update();
                return;
            }
            if (running) finish();
            seekTo (0);
        };
        previous.onClick = [this] { select (selected - 1); };
        next.onClick = [this] { select (selected + 1); };
        update();
        startTimerHz (30);
    }

    ~Studio() override
    {
        directPanel.reset();
        setLookAndFeel (nullptr);
        stopTimer();
        cancelPreview();
        devices.removeAudioCallback (this);
        devices.closeAudioDevice();
        pool.removeAllJobs (true, -1);
        capture.writer.reset();
        disk.stopThread (-1);
    }

    void suspend()
    {
        if (directPanel && directPanel->isVisible()) directPanel->close();
        ++request;
        if (running)
        {
            {
                const ScopedLock lock (devices.getAudioCallbackLock());
                deck.stop (Deck::interrupted);
            }
            // iOS may suspend worker threads as soon as this callback returns.
            // Drain the writer now, outside the audio lock. Verification can wait.
            capture.writer.reset();
            finish();
        }
        if (waiting) { waiting = false; update(); }
    }

    void paint (Graphics&) override;
    void resized() override;
    static String clockText (double seconds)
    {
        const int n = (int) (seconds * 100);
        return String::formatted ("%02d:%02d.%02d", n / 6000, n / 100 % 60, n % 100);
    }

   #if JUCE_LINUX || POCKET_SIMULATOR_TEST
    bool test (const File&);
   #if JUCE_LINUX
    bool overlayTest (const File&, const File&, const File&);
    std::shared_ptr<PocketProject> referenceProject()
    {
        beatGain.setValue (0, dontSendNotification);
        auto p = snapshotProject (false);
        p->base = std::make_shared<Clip>();
        return p;
    }
   #endif
   #endif
private:
    struct Skin : LookAndFeel_V4
    {
        void drawButtonBackground (Graphics&, Button&, const Colour&, bool, bool) override;
        Font getTextButtonFont (TextButton&, int) override { return Font (FontOptions (14.f, Font::bold)); }
        void drawComboBox (Graphics&, int, int, bool, int, int, int, int, ComboBox&) override;
        void drawLinearSlider (Graphics&, int, int, int, int, float, float, float,
                               Slider::SliderStyle, Slider&) override;
    } skin;
    enum Icon { folder, mic, triangle, back, left, right, square, undoArrow, redoArrow };
    struct Key : Button
    {
        Key (const String& label, Icon shape) : Button (label), icon (shape) {}
        Icon icon;
        void paintButton (Graphics&, bool, bool) override;
    };
    Key load { "Projects", folder }, record { "Record", mic },
        play { "Play", triangle }, rewind { "Return to start", back },
        previous { "Previous take", left }, next { "Next take", right };
    AudioDeviceManager devices;
    TimeSliceThread disk { "Pocket WAV" };
    ThreadPool pool { 1 };
    Deck deck;
    rvb::Processor room;
    TextButton mixButton { "Mixer" }, closeMix { "Done" }, resetMix { "Preset" }, reverb { "CotoReverb" };
    TextButton delayButton { "CotoDelay" }, monitor { "Monitor Off" };
    Slider beatGain, vocalGain, amount, delayWet;
    bool mixing = false, editing = false;
    enum Page { tuning = 1, limiter, compressor, enhancer, delayPage, equalizer, ambience };
    Page page = ambience;
    ComboBox effect, enhanceMode, compType, band, shape, slope;
    TextButton enabledFx { "On" };
    ComboBox delayPreset, delayModel, delayTime;
    DelayControls delayControls;
    LimiterControls limitControls;
    EffectControls enhanceControls;
    CompControls compControls;
    EqControls eqControls;
    VocalSettings settings;
    VocalChain chain;
    TextButton settingsButton { "Settings" };
    RoomControls roomControls;
    TuneControls tuneControls;
    Viewport editor;

    bool editingInsert() const { return editing && page != tuning && page != ambience; }

    bool& insertOn()
    {
        if (page == delayPage) return settings.delayOn;
        if (page == limiter) return settings.limitOn;
        if (page == enhancer) return settings.enhanceOn;
        return page == compressor ? settings.compOn : settings.eqOn;
    }

    void syncDelayMix()
    {
        delayButton.setToggleState (settings.delayOn, dontSendNotification);
        delayWet.setEnabled (settings.delayOn);
        delayWet.setValue (settings.echo.wet * 100, dontSendNotification);
    }

    void updateChain()
    {
        syncDelayMix();
        syncSpaces();
        repaint();
        const ScopedLock lock (devices.getAudioCallbackLock());
        if (deck.inserts) chain.set (settings);
    }

    void showBand()
    {
        const auto index = band.getSelectedItemIndex();
        const auto& b = settings.bands[(size_t) index];
        shape.setSelectedId (b.type + 1, dontSendNotification);
        slope.setSelectedId (b.order + 1, dontSendNotification);
        eqControls.loadBand (settings, index);
        repaint();
        eqControls.rows[1]->slider.setEnabled (peq::hasGain (b.type));
        slope.setEnabled (b.type != peq::off && b.type != peq::peak);
    }

    void setPage (Page p)
    {
        page = p;
        effect.setSelectedId (p, dontSendNotification);
        auto* panel = static_cast<EffectControls*> (&roomControls);
        if (page == tuning) panel = &tuneControls;
        if (page == delayPage) panel = &delayControls;
        if (page == limiter) panel = &limitControls;
        if (page == enhancer) panel = &enhanceControls;
        if (page == compressor) panel = &compControls;
        if (page == equalizer) panel = &eqControls;
        const bool on = insertOn();
        enabledFx.setToggleState (on, dontSendNotification);
        enabledFx.setButtonText (on ? "On" : "Off");
        editor.setViewedComponent (panel, false);
        editor.setViewPosition (0, 0);
        if (! getLocalBounds().isEmpty()) update();
        repaint();
    }

    void loadDelay (bool adlib)
    {
        settings.echo = VocalSettings::delayPreset (adlib);
        delayControls.load (settings.echo);
        delayTime.setSelectedId (settings.echo.division + 1, dontSendNotification);
        delayModel.setSelectedId (settings.echo.model + 1, dontSendNotification);
        delayPreset.setSelectedId (0, dontSendNotification);
    }

    void setupChain()
    {
        for (auto* box : { &effect, &delayPreset, &delayTime, &delayModel, &enhanceMode, &compType, &band, &shape, &slope })
        {
            addChildComponent (box);
            box->setColour (ComboBox::backgroundColourId, Colour (0xff292239));
            box->setColour (ComboBox::outlineColourId, Colour (0xff493d68));
        }
        effect.setTitle ("Vocal effects");
        effect.addItemList ({ "CotoTune", "CotoLimiter", "CotoComp", "CotoEnhancer", "CotoDelay", "CotoEQ", "CotoReverb" }, 1);
        effect.onChange = [this] { setPage ((Page) effect.getSelectedId()); };
        enabledFx.setClickingTogglesState (true);
        enabledFx.onClick = [this]
        {
            const bool on = enabledFx.getToggleState();
            insertOn() = on;
            enabledFx.setButtonText (on ? "On" : "Off");
            updateChain();
        };
        delayControls.setup ([this] { delayControls.read (settings.echo); updateChain(); });
        delayPreset.setTitle ("Delay preset");
        delayPreset.setTextWhenNothingSelected ("Load preset");
        delayPreset.addItemList ({ "Main", "Adlib" }, 1);
        delayPreset.onChange = [this]
        {
            loadDelay (delayPreset.getSelectedId() == 2);
            editor.setViewPosition (0, 0);
            updateChain();
        };
        delayModel.setTitle ("Delay model");
        delayModel.addItemList ({ "Mono", "Stereo", "Ping Pong" }, 1);
        delayModel.onChange = [this]
        {
            auto& d = settings.echo;
            const int model = delayModel.getSelectedItemIndex();
            // A centred mono vocal would produce identical repeats on both sides.
            if (model == dly::pingPong && d.offset == 0) d.offset = -1;
            else if (d.model == dly::pingPong && d.offset == -1) d.offset = 0;
            d.model = model;
            delayControls.load (d);
            updateChain();
        };
        delayTime.setTitle ("Delay time");
        for (int i = 0; i < dly::numDivisions; ++i) delayTime.addItem (dly::divisions[i].name, i + 1);
        delayTime.addItem ("Free", dly::numDivisions + 1);
        delayTime.onChange = [this]
        {
            auto& d = settings.echo;
            d.tempoSync = delayTime.getSelectedItemIndex() < dly::numDivisions;
            if (d.tempoSync) d.division = delayTime.getSelectedItemIndex();
            delayControls.sync (d.tempoSync);
            updateChain();
        };
        loadDelay (false);
        limitControls.setup ([this] { limitControls.read (settings); updateChain(); });
        enhanceMode.setTitle ("Enhancer mode");
        enhanceMode.addItemList ({ "A   Balanced", "B   Warm", "C   Presence", "D   Full" }, 1);
        enhanceMode.setSelectedId (settings.mode + 1, dontSendNotification);
        enhanceMode.onChange = [this] { settings.mode = enhanceMode.getSelectedItemIndex(); updateChain(); };
        enhanceControls.add ("Amount", settings.amount * 100, 0, 100, 0.1, "%", 1, [this]
        {
            settings.amount = (float) (enhanceControls.rows[0]->slider.getValue() / 100);
            updateChain();
        });
        compType.setTitle ("Compressor type");
        compType.addItemList ({ "Hard", "Medium Hard", "Medium", "Soft", "Hard RMS",
                                "Medium Hard RMS", "Medium RMS", "Soft RMS" }, 1);
        compType.setSelectedId (settings.type + 1, dontSendNotification);
        compType.onChange = [this] { settings.type = compType.getSelectedItemIndex(); updateChain(); };
        compControls.setup ([this] { compControls.read (settings); updateChain(); });
        band.setTitle ("EQ band");
        for (int i = 1; i <= peq::numBands; ++i) band.addItem ("Band " + String (i), i);
        band.setSelectedId (1, dontSendNotification);
        band.onChange = [this] { showBand(); editor.setViewPosition (0, 0); };
        shape.setTitle ("Filter type");
        shape.addItemList ({ "Off", "High Pass", "Low Shelf", "Peak", "Notch", "Band Pass", "High Shelf", "Low Pass" }, 1);
        slope.setTitle ("Slope");
        slope.addItemList ({ "12 dB/oct", "24 dB/oct", "36 dB/oct", "48 dB/oct" }, 1);
        shape.onChange = slope.onChange = [this]
        {
            auto& b = settings.bands[(size_t) band.getSelectedItemIndex()];
            b.type = shape.getSelectedItemIndex();
            b.order = slope.getSelectedItemIndex();
            showBand();
            updateChain();
        };
        eqControls.setup ([this]
        {
            auto& b = settings.bands[(size_t) band.getSelectedItemIndex()];
            b.freq = eqControls.rows[0]->slider.getValue();
            b.gain = eqControls.rows[1]->slider.getValue();
            b.q = eqControls.rows[2]->slider.getValue();
            settings.output = eqControls.rows[3]->slider.getValue();
            updateChain();
        });
        showBand();
    }

    void updateRoom()
    {
        const auto params = roomControls.settings();
        const ScopedLock lock (devices.getAudioCallbackLock());
        deck.changeRoom (params);
    }

    void restoreRoom()
    {
        roomControls.reset();
        amount.setValue (Mix::templateMix, dontSendNotification);
        reverb.setToggleState (true, dontSendNotification);
        updateRoom();
        applyMix();
    }

    void restoreEffect()
    {
        if (page == ambience) return restoreRoom();
        if (editingInsert())
        {
            insertOn() = true;
            if (page == delayPage) loadDelay (false);
            else if (page == limiter)
            {
                limitControls.reset();
                limitControls.read (settings);
            }
            else if (page == enhancer)
            {
                enhanceControls.reset();
                settings.amount = VocalSettings{}.amount;
                settings.mode = VocalSettings{}.mode;
                enhanceMode.setSelectedId (settings.mode + 1, dontSendNotification);
            }
            else if (page == compressor)
            {
                compControls.reset();
                compControls.read (settings);
                settings.type = VocalSettings{}.type;
                compType.setSelectedId (settings.type + 1, dontSendNotification);
            }
            else
            {
                settings.bands = VocalSettings{}.bands;
                settings.output = 0;
                showBand();
            }
            setPage (page);
            updateChain();
            return;
        }
        tuneControls.reset();
        intensity.setValue (85, dontSendNotification);
        syncPreview (true);
    }

    Mix currentMix() const
    {
        return { Decibels::decibelsToGain ((float) beatGain.getValue(), -60.0f),
                 Decibels::decibelsToGain ((float) vocalGain.getValue(), -60.0f),
                 reverb.getToggleState() ? (float) (amount.getValue() / 100) : 0.0f };
    }

    void applyMix()
    {
        const auto mix = currentMix();
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            if (deck.mode != Deck::idle) deck.setMix (mix);
        }
        syncSpaces();
        amount.setEnabled (reverb.getToggleState());
        repaint();
    }

    void resetLevels()
    {
        beatGain.setValue (Mix::baseDb, dontSendNotification);
        vocalGain.setValue (Mix::mainDb, dontSendNotification);
        restoreRoom();
    }

   #include "Mixer.inl"

    void setupMixer()
    {
        for (auto* b : { &delayButton, &monitor, &mixButton, &closeMix, &resetMix, &reverb, &settingsButton, &enabledFx })
        {
            addChildComponent (b);
            b->setColour (TextButton::buttonColourId, Colour (0xff352b5c));
            b->setColour (TextButton::buttonOnColourId, Colour (0xffa98bff));
            b->setColour (TextButton::textColourOnId, Colour (0xff100c20));
        }
        for (auto* f : { &beatGain, &vocalGain, &delayWet, &amount })
        {
            addChildComponent (f);
            f->setSliderStyle (Slider::LinearHorizontal);
            f->setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
            f->setRange (-60, 6);
            f->setSkewFactorFromMidPoint (-12);
            f->setColour (Slider::thumbColourId, Colour (0xffdd97ff));
            f->setColour (Slider::trackColourId, Colour (0xffa98bff));
            f->setColour (Slider::backgroundColourId, Colour (0xff43375d));
            f->onValueChange = [this] { applyMix(); };
        }
        beatGain.setTitle ("Beat level in dB");
        vocalGain.setTitle ("Vocal level in dB");
        delayWet.setTitle ("CotoDelay wet mix in percent");
        delayWet.setRange (0, 100, 0.1);
        delayWet.setSkewFactorFromMidPoint (15);
        delayWet.setDoubleClickReturnValue (true, 10);
        delayWet.onValueChange = [this]
        {
            settings.echo.wet = delayWet.getValue() / 100;
            delayControls.load (settings.echo);
            updateChain();
        };
        delayButton.setClickingTogglesState (true);
        delayButton.onClick = [this]
        {
            settings.delayOn = delayButton.getToggleState();
            updateChain();
        };
        monitor.onClick = [this] { toggleMonitor(); };
        amount.setTitle ("CotoReverb wet mix in percent");
        amount.setRange (0, 100, 0.1);
        amount.setSkewFactorFromMidPoint (25);
        reverb.setClickingTogglesState (true);
        reverb.onClick = [this] { applyMix(); };
        mixButton.onClick = [this] { mixing = true; update(); };
        closeMix.onClick = [this] { mixing = false; update(); };
        resetMix.onClick = [this] { if (editing) restoreEffect(); else resetLevels(); };
        settingsButton.onClick = [this]
        {
            if (layerView) layerView = false;
            else editing = ! editing;
            update();
        };
        setupChain();
        // Keep the original Main and Adlib presets available from the editor.
        settings.echo.wet = 0.10;
        delayControls.load (settings.echo);
        syncDelayMix();
        roomControls.setup ([this] { updateRoom(); });
        tuneControls.setup ([this] { syncPreview (true); });
        addChildComponent (editor);
        editor.setScrollBarsShown (true, false);
        editor.setScrollBarThickness (7);
        editor.getVerticalScrollBar().setColour (ScrollBar::thumbColourId, Colour (0xffa98bff));
        editor.setScrollOnDragMode (Viewport::ScrollOnDragMode::all);
        setPage (ambience);
        resetLevels();
    }
    void paintMixer (Graphics&);
    void paintTracks (Graphics&);
    void paintTransport (Graphics&);
    Capture capture;
    std::shared_ptr<Clip> base, voice;
    std::vector<File> takes;
    std::vector<String> takeHashes;
    std::map<int, TrackEdit> tracks;
    ClipEditor clips;
    TextButton editClips { "Clips" };

    int layers() const
    {
        int count = 0;
        for (const auto& entry : tracks)
            if (entry.second.layer) ++count;
        return count;
    }

    TrackEdit& currentTrack()
    {
        return tracks.try_emplace (selected, jmin (voice->length(), base->length())).first->second;
    }

    void setupClips()
    {
        addChildComponent (editClips);
        addChildComponent (clips);
        editClips.setColour (TextButton::buttonColourId, Colour (0xff493d68));
        editClips.onClick = [this]
        {
            if (! voice || running || busy || waiting) return;
            clips.open (currentTrack(), *voice, base->length(), selected);
            update();
        };
        clips.done.onClick = [this]
        {
            clips.setVisible (false);
            clips.track = nullptr;
            clips.audio = nullptr;
            status = layers() ? "Layers " + String (layers()) + "  /  Record to overdub" : "Ready to play";
            update();
        };
        clips.play.onClick = [this]
        {
            if (running) finish();
            else start (false);
            if (! running) { clips.hint = status; clips.refresh(); }
        };
        clips.layer.onClick = [this]
        {
            const bool on = ! currentTrack().layer;
            if (! setPinned (selected, on)) clips.hint = "Layer limit reached. Unpin another take.";
            else clips.hint = ! on ? "Removed from overdubs"
                            : currentTrack().current.muted ? "Layer on  /  Unmute to hear it"
                                                           : "Layer on  /  Plays during recording";
            clips.refresh();
        };
    }
    std::unique_ptr<FileChooser> chooser;
    bool running = false, writing = false, busy = false, waiting = false;
    int selected = -1, request = 0;
    double position = 0, hz = 0, cue = 0;
    int leadSeconds = 2;
    TextButton earlier { "-1 s" }, later { "+1 s" }, lead { "Lead 2s" }, openBeat { "Open Beat" };
    bool shortcuts() const { return base && punching() && ! mixing && ! writing; }
    double launchPoint() const { return punching() ? jmax (0.0, cue - leadSeconds) : cue; }

    void seekTo (double seconds)
    {
        if (running || busy || waiting || ! base) return;
        cue = jlimit (0.0, jmax (0.0, base->length() - 0.001), seconds);
        position = launchPoint();
        repaint();
    }

    // Only keep the position of a phrase that made it into the saved take.
    void recallPhrase()
    {
        int64 offset = 0;
        for (int i = 0; i < pass.count && offset < pass.written; ++i)
        {
            const auto& phrase = pass.phrases[i];
            if (! phrase.skipped) cue = phrase.first / hz;
            offset += phrase.last - phrase.first;
        }
    }
    float level = 0;
    std::array<float, Clip::bins> trace {};
    String status = "Open a beat to get started";
    void layoutStudio (Rectangle<int> safe);
    void paintLayers (Graphics&);
    Rectangle<int> lastSafe, area, lanes;

    enum { chromatic = 1, major, minor };
    struct Preview
    {
        std::atomic<bool> cancelled { false }, done { false };
        std::vector<float> samples;
    };
    std::shared_ptr<Preview> pending, preview;
    TextButton tune { "CotoTune" };
    ComboBox tonic, scale;
    Slider intensity;
    int debounce = 0;
    bool showTune() const { return voice && ! writing; }
    bool wantsTune() const { return showTune() && tune.getToggleState() && intensity.getValue() > 0; }

    void setupTune()
    {
        addChildComponent (tune);
        addChildComponent (tonic);
        addChildComponent (scale);
        addChildComponent (intensity);
        tune.setClickingTogglesState (true);
        tune.setColour (TextButton::buttonOnColourId, Colour (0xffa98bff));
        tune.setColour (TextButton::textColourOnId, Colour (0xff100c20));
        tune.setColour (TextButton::buttonColourId, Colour (0xff332e45));
        tonic.setTitle ("Key");
        scale.setTitle ("Scale");
        for (auto* box : { &tonic, &scale })
        {
            box->setColour (ComboBox::backgroundColourId, Colour (0xff292239));
            box->setColour (ComboBox::outlineColourId, Colour (0xff493d68));
        }
        tonic.addItemList ({ "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 1);
        scale.addItemList ({ String::fromUTF8 ("Chromatic"), "Major", "Natural Minor" }, 1);
        tonic.setSelectedId (1, dontSendNotification);
        scale.setSelectedId (chromatic, dontSendNotification);
        intensity.setTitle ("Amount");
        intensity.setSliderStyle (Slider::LinearHorizontal);
        intensity.setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
        intensity.setRange (0, 100, 1);
        intensity.setValue (85, dontSendNotification);
        intensity.setColour (Slider::thumbColourId, Colour (0xffdd97ff));
        intensity.setColour (Slider::trackColourId, Colour (0xffa98bff));
        intensity.setColour (Slider::backgroundColourId, Colour (0xff43375d));
        tune.onClick = [this] { syncPreview(); };
        tonic.onChange = scale.onChange = intensity.onValueChange = [this] { syncPreview (true); };
    }

    void cancelPreview()
    {
        if (pending) pending->cancelled = true;
        pending.reset();
    }

    void setTake (std::shared_ptr<Clip> take, int index)
    {
        voice = std::move (take);
        selected = index;
        if (voice) currentTrack();
        syncPreview (true);
    }

    bool stale = false;
    void syncPreview (bool invalidate = false)
    {
        if (invalidate || ! wantsTune()) cancelPreview();
        stale = stale || invalidate;
        debounce = invalidate ? 4 : 0;
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            if (deck.mode == Deck::playing && preview && ! stale)
                deck.tuned = preview->samples.data();
            deck.useTune = deck.tuned && wantsTune() && ! stale;
        }
        update();
    }

    void servicePreview()
    {
        // Keep the old buffer alive until the callback has faded back to dry.
        if (stale)
        {
            {
                const ScopedLock lock (devices.getAudioCallbackLock());
                if (deck.wet > 0) return;
                deck.tuned = nullptr;
            }
            preview.reset();
            stale = false;
        }
        if (! wantsTune() || busy || waiting) return;
        if (debounce > 0) { --debounce; return; }
        if (pending && pending->done.load())
        {
            preview = std::move (pending);
            {
                const ScopedLock lock (devices.getAudioCallbackLock());
                if (deck.mode == Deck::playing)
                {
                    deck.tuned = preview->samples.data();
                    deck.useTune = true;
                }
            }
            repaint();
        }
        if (preview || pending) return;

        const auto key = tonic.getSelectedId() - 1;
        const auto mode = scale.getSelectedId() == major ? cototune::Scale::major
                        : scale.getSelectedId() == minor ? cototune::Scale::naturalMinor
                        : cototune::Scale::chromatic;
        pending = std::make_shared<Preview>();
        pool.addJob ([job = pending, source = voice, key, mode, amount = intensity.getValue() / 100.0,
                      params = tuneControls.settings()]
        {
            if (job->cancelled) return;
            const std::span<const float> mono (source->data.getReadPointer (0), (size_t) source->data.getNumSamples());
            job->samples = cototune::renderCopy (mono, source->rate, key, mode, amount,
                                                 cototune::Style::rap, &job->cancelled, params);
            job->done = true;
        });
    }

    bool editingRoom() const { return editing && page == ambience; }

    void update()
    {
        const bool arranging = clips.isVisible();
        const bool available = ! busy && ! waiting && ! arranging;
        editClips.setVisible (voice && ! writing && ! mixing && ! arranging);
        editClips.setEnabled (available && ! running);
        if (arranging)
        {
            clips.running = running;
            clips.playhead = position;
            clips.refresh();
        }
        const bool ready = available && ! running;
        if (! base) mixing = false;
        effect.setItemEnabled (tuning, ! writing);
        if (writing && page == tuning)
        {
            setPage (delayPage);
            return;
        }
        if (! mixing) editing = false;
        if (! mixing || ! voice || writing || editing) layerView = false;
        refreshLayers (ready);
        const bool quickTune = showTune() && ! shortcuts() && ! layerView && (! editing || page == tuning);
        openBeat.setVisible (! base);
        openBeat.setEnabled (ready);
        for (auto* b : { &earlier, &lead, &later })
        {
            b->setVisible (shortcuts());
            b->setEnabled (ready);
        }
        tune.setVisible (quickTune);
        tonic.setVisible (quickTune);
        scale.setVisible (quickTune);
        intensity.setVisible (quickTune);
        tune.setEnabled (available);
        scale.setEnabled (available);
        tonic.setEnabled (available && scale.getSelectedId() != chromatic);
        intensity.setEnabled (available);
        mixButton.setVisible (base && ! mixing);
        load.setVisible (! writing);
        monitor.setVisible (writing);
        mixButton.setEnabled (available);
        closeMix.setVisible (mixing);
        resetMix.setVisible (mixing && ! layerView);
        settingsButton.setVisible (mixing);
        settingsButton.setButtonText (editing || layerView ? "Mixer" : "FX");
        resetMix.setButtonText ("Reset");
        effect.setVisible (editing);
        enabledFx.setVisible (editingInsert());
        for (auto* box : { &delayPreset, &delayTime, &delayModel }) box->setVisible (editing && page == delayPage);
        enhanceMode.setVisible (editing && page == enhancer);
        compType.setVisible (editing && page == compressor);
        for (auto* box : { &band, &shape, &slope }) box->setVisible (editing && page == equalizer);
        editor.setVisible (editing);
        reverb.setVisible (mixing && ! layerView && (! editing || editingRoom()));
        amount.setVisible (reverb.isVisible());
        beatGain.setVisible (mixing && ! editing && ! layerView);
        vocalGain.setVisible (mixing && ! editing && ! layerView);
        delayWet.setVisible (mixing && ! editing && ! layerView);
        delayButton.setVisible (delayWet.isVisible());
        if (! getLocalBounds().isEmpty()) resized();
        previous.setVisible (voice && (! mixing || layerView) && ! writing && ! arranging);
        next.setVisible (previous.isVisible());
        load.setEnabled (ready);
        punch.setVisible (base && ! mixing && ! arranging);
        punch.setEnabled (ready);
        const bool armed = writing && punching();
        punch.setButtonText (armed ? (pass.active ? "Recording" : "Armed") : "Punch");
        play.setEnabled (available && base && (! writing || armed));
        record.setEnabled (available && base && (punching() || ! running || writing));
        const bool undoPhrase = armed && ! pass.active && pass.count;
        rewind.setEnabled (available && base && (! writing || undoPhrase));
        rewind.icon = undoPhrase ? (pass.phrases[pass.count - 1].skipped ? redoArrow : undoArrow) : back;
        rewind.setTitle (undoPhrase ? (pass.phrases[pass.count - 1].skipped ? "Redo" : "Undo") : "Start");
        previous.setEnabled (ready && selected > 0);
        next.setEnabled (ready && selected + 1 < (int) takes.size());
        play.icon = running && (! writing || armed) ? square : triangle;
        record.icon = writing && (! armed || pass.active) ? square : mic;
        record.setTitle (punching() ? (! armed ? (voice ? "Retake" : "Arm") : pass.active ? "Punch Out" : "Punch In") : writing ? "Stop" : "Record");
        play.setTitle (play.icon == square ? "Stop" : punching() ? "Listen" : "Play");
        for (auto* b : { &rewind, &play, &record }) b->setVisible (base && ! arranging && ! layerView);
        repaint();
    }

   #include "ProjectUI.inl"

    void choose()
    {
        chooser = std::make_unique<FileChooser> ("Open instrumental", File(), "*.wav;*.flac;*.mp3;*.aif;*.aiff");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
            [safe = SafePointer<Studio> (this)] (const FileChooser& fc)
            {
                auto url = fc.getURLResult();
                if (safe && ! safe->running && ! safe->busy && ! safe->waiting && ! url.isEmpty())
                    safe->readClip (url, -1);
            });
    }

    void select (int index)
    {
        if (running || busy || clips.isVisible() || ! isPositiveAndBelow (index, (int) takes.size())) return;
        const auto it = tracks.find (index);
        if (it != tracks.end() && it->second.layer)
        {
            setTake (it->second.layer, index);
            position = launchPoint();
            status = "Layer selected";
            layerMessage.clear();
            update();
        }
        else readClip (URL (takes[(size_t) index]), index);
    }

    void readClip (URL url, int index)
    {
        if (! layerView || index < 0) mixing = false;
        layerMessage.clear();
        busy = true;
        status = String::fromUTF8 ("Loading audio…");
        update();
        const auto expected = index < 0 ? String() : takeHashes.at ((size_t) index);
        pool.addJob ([safe = SafePointer<Studio> (this), url, index, expected]
        {
            auto clip = std::make_shared<Clip>();
            auto result = index < 0 ? clip->read (url)
                : PocketProject::readAudio (url.getLocalFile(), expected, *clip)
                    ? Result::ok() : Result::fail ("Missing or changed take");
            MessageManager::callAsync ([safe, clip, result, index]
            {
                if (! safe) return;
                safe->busy = false;
                if (result.failed()) safe->layerMessage = safe->status = result.getErrorMessage();
                else
                {
                    if (index < 0)
                    {
                        safe->cue = 0;
                        safe->base = clip;
                        safe->takes.clear();
                        safe->takeHashes.clear();
                        safe->tracks.clear();
                    }
                    safe->setTake (index < 0 ? nullptr : clip, index);
                    safe->position = safe->launchPoint();
                    safe->status = index < 0 ? "Drag the waveform to cue" : "Ready to play";
                }
                safe->update();
            });
        });
    }

    TextButton punch { "Punch" };
    PunchPass pass;
    bool punchStarted = false;
    bool punching() const { return punch.getToggleState() && ! clips.isVisible(); }

    void mouseDown (const MouseEvent& e) override { mouseDrag (e); }
    void mouseDrag (const MouseEvent& e) override
    {
        if (! mixing && ! clips.isVisible() && base && lanes.contains (e.getMouseDownPosition()))
            seekTo (base->length() * (e.x - area.getX() - 14.0) / jmax (1, area.getWidth() - 28));
    }

    void arm()
    {
        if (punching() && ((voice && (currentTrack().layer || currentTrack().current.muted))
                           || takes.size() >= PocketProject::maxTakes))
        {
            status = takes.size() >= PocketProject::maxTakes ? "Take limit reached" : "Unpin and unmute this take first";
            repaint();
            return;
        }
        if (RuntimePermissions::isGranted (RuntimePermissions::recordAudio)) return start (true);
        mixing = false;
        waiting = true;
        status = String::fromUTF8 ("Allow microphone access");
        update();
        RuntimePermissions::request (RuntimePermissions::recordAudio,
            [safe = SafePointer<Studio> (this), ticket = ++request] (bool granted)
            {
                if (! safe || ticket != safe->request) return;
                safe->waiting = false;
                if (granted) safe->start (true);
                else { safe->status = String::fromUTF8 ("Enable the microphone in Settings"); safe->update(); }
            });
    }

    static bool canMonitor()
    {
       #if JUCE_IOS && ! POCKET_SIMULATOR_TEST
        return wiredOutput();
       #else
        return false;
       #endif
    }

    void showMonitor (bool on)
    {
        monitor.setToggleState (on, dontSendNotification);
        monitor.setButtonText (on ? "Monitor On" : "Monitor Off");
    }

    void toggleMonitor()
    {
        if (! writing) return;
        const bool enable = ! monitor.getToggleState();
        if (enable && canMonitor())
        {
            // No lookahead for live input. Playback retains the user's setting.
            auto live = settings;
            live.lookaheadMs = 0;
            chain.prepare (hz, live);
            room.prepare (hz);
            room.setSettings (roomControls.settings());
        }
        else if (enable)
        {
            status = "Connect wired headphones to monitor";
            monitor.setButtonText ("Wired only");
            return;
        }
        const bool active = enable && canMonitor();
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            if (deck.mode != Deck::recording) return;
            deck.monitorInput (active ? &chain : nullptr, active ? &room : nullptr);
        }
        showMonitor (active);
        status = punching() && ! pass.active ? "Listening / Tap Punch In"
                 : active ? "Monitoring FX  /  Recording dry" : "Recording dry vocal";
    }

    void start (bool write)
    {
        if (! base || running || busy) return;
        auto error = devices.initialise (write ? 1 : 0, 2, nullptr, true);
        auto* device = devices.getCurrentAudioDevice();
        auto fail = [&] (String reason)
        {
            devices.closeAudioDevice();
            mixing = false;
            status = reason;
            update();
        };
        if (error.isNotEmpty() || ! device || ! device->isPlaying()
            || device->getActiveOutputChannels().isZero())
            return fail ("No audio output available");
        if (write && device->getActiveInputChannels().isZero()) return fail (String::fromUTF8 ("No microphone input"));
       #if JUCE_IOS
        if (write) device->setAudioPreprocessingEnabled (false);
       #endif
        hz = device->getCurrentSampleRate();
        if (! (hz >= 8000 && hz <= 96000)) return fail ("Unsupported sample rate");
        const int delay = jmax (0, device->getInputLatencyInSamples()) + jmax (0, device->getOutputLatencyInSamples());
        if (write)
        {
            const auto folder = File::getSpecialLocation (File::userDocumentsDirectory)
                                .getChildFile ("CotoStudio Pocket/Tomas");
            auto result = capture.open (folder, hz, disk, base->length() * (punching() ? 2 : 1), delay);
            if (result.failed()) return fail (result.getErrorMessage());
        }
        if (! write && voice)
        {
            chain.prepare (hz, settings);
            room.prepare (hz);
            room.setSettings (roomControls.settings());
        }
        const auto levels = currentMix();
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            deck.start (*base, voice.get(), hz, write ? capture.writer.get() : nullptr, delay, &room, levels, roomControls.settings().decaySeconds, &chain);
            deck.arrange (tracks, selected);
            punchStarted = write && punching();
            if (punchStarted)
            {
                deck.frames = deck.cursor = jmin<int64> (deck.length - 1, (int64) (launchPoint() * hz));
                pass.prepare (deck.cursor, deck.length, hz, voice.get(), voice ? &tracks.at (selected).current : nullptr);
                deck.pass = &pass;
            }
            if (! write)
                deck.cursor = jmin<int64> (deck.length - 1, (int64) ((clips.isVisible() ? clips.cursor : launchPoint()) * hz));
            if (! write && wantsTune() && preview && ! stale)
            {
                deck.tuned = preview->samples.data();
                deck.useTune = true;
            }
        }
        if (write) cancelPreview();
        trace.fill (0);
        running = true;
        writing = write;
        if (write)
        {
            mixing = false;
            showMonitor (false);
        }
        position = clips.isVisible() ? clips.cursor : write && ! punching() ? 0 : launchPoint();
        level = 0;
        status = write ? (punching() ? "Listening / Tap Punch In" : "Recording dry vocal") : "Playing";
        update();
    }

    void finish()
    {
        if (! running) return;
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            deck.stop (Deck::complete);
        }
        devices.closeAudioDevice();
        running = false;
        level = 0;
        if (writing)
        {
            writing = false;
            mixing = false;
            showMonitor (false);
            busy = true;
            status = String::fromUTF8 ("Saving WAV…");
            const auto reason = deck.end;
            const auto frames = deck.frames;
            pool.addJob ([this, safe = SafePointer<Studio> (this), frames, reason, rate = hz, punched = punchStarted]
            {
                auto clip = std::make_shared<Clip>();
                auto result = punched ? capture.finishPass (pass, *clip, rate, reason == Deck::complete)
                                      : capture.finish (*clip, frames, rate, reason == Deck::complete);
                const auto hash = result.wasOk() ? PocketProject::digest (capture.path) : String();
                if (result.wasOk() && hash.isEmpty()) result = Result::fail ("Cannot verify saved WAV");
                MessageManager::callAsync ([safe, clip, result, reason, hash]
                {
                    if (! safe) return;
                    safe->busy = false;
                    if (result.failed()) safe->status = result.getErrorMessage();
                    else
                    {
                        safe->takes.push_back (safe->capture.path);
                        safe->takeHashes.push_back (hash);
                        if (reason == Deck::complete || ! safe->voice)
                            safe->setTake (clip, (int) safe->takes.size() - 1);
                        safe->status = reason == Deck::complete ? "WAV saved to the takes folder"
                                                               : String::fromUTF8 ("Recording interrupted · Partial WAV saved");
                    }
                    if (safe->punchStarted && result.wasOk() && reason == Deck::complete)
                        safe->recallPhrase();
                    safe->position = safe->launchPoint();
                    safe->update();
                });
            });
        }
        else
        {
            position = launchPoint();
            status = deck.end == Deck::complete ? "Ready to play" : String::fromUTF8 ("Playback interrupted");
        }
        update();
    }

    void timerCallback() override
    {
       #if JUCE_IOS
        // UIKit can update insets after attachment without resizing the window.
        if (auto safe = safeBounds (*this); safe != lastSafe)
            layoutStudio (safe);
       #endif
        servicePreview();
        if (! running) return;
        // JUCE also stops the deck on device errors and route changes.
        if (writing && monitor.getToggleState() && ! canMonitor()) toggleMonitor();
        bool finished;
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            finished = deck.mode == Deck::idle;
            position = jmin (base->length(), deck.cursor / hz);
            level = jmax (level * 0.85f, deck.peak);
            deck.peak = 0;
            if (writing) trace = deck.trace;
        }
        if (clips.isVisible()) clips.playhead = position;
        if (finished) finish();
        else repaint();
    }

    void audioDeviceIOCallbackWithContext (const float* const* in, int ni, float* const* out,
                                           int no, int n, const AudioIODeviceCallbackContext&) override
    {
        deck.process (ni > 0 ? in[0] : nullptr, out, no, n);
    }
    void audioDeviceAboutToStart (AudioIODevice*) override { deck.stop (Deck::interrupted); }
    void audioDeviceError (const String&) override { deck.stop (Deck::interrupted); }
    void audioDeviceStopped() override { deck.stop (Deck::interrupted); }
};
}
