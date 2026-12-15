    // Mixer shortcuts only use existing Pocket controls. No extra project state.
    struct SpacePreset
    {
        const char* name;
        double echo, room;
    };
    static constexpr SpacePreset spaces[] {
        { "Tight", 4, 4 }, { "Rap", 10, Mix::templateMix }, { "Air", 16, 18 }
    };
    std::array<TextButton, 3> spaceButtons, roleButtons;
    static constexpr int trims[] { 0, -6, -10 };
    bool layerView = false;
    TextButton showLayers { "Layers" }, overdubButton { "Keep & overdub" }, audition { "Listen" };
    struct LayerRow
    {
        struct Select : Button
        {
            Select() : Button ("Select take") {}
            void paintButton (Graphics& g, bool over, bool down) override
            {
                if (down || over || hasKeyboardFocus (true))
                {
                    g.setColour (Colours::white.withAlpha (down ? .12f : .06f));
                    g.fillRoundedRectangle (getLocalBounds().toFloat(), 10);
                }
            }
        } pick;
        int id = -1;
        TextButton pin { "Pin" }, mute { "Mute" }, down { "-" }, up { "+" };
    };
    std::array<LayerRow, Arrangement::maxLayers + 1> layerRows;
    String layerMessage;

    void syncSpaces()
    {
        for (size_t i = 0; i < spaceButtons.size(); ++i)
            spaceButtons[i].setToggleState (settings.delayOn && reverb.getToggleState()
                && std::abs (settings.echo.wet * 100 - spaces[i].echo) < .001
                && std::abs (amount.getValue() - spaces[i].room) < .001, dontSendNotification);
    }

    bool setPinned (int id, bool on)
    {
        if (running || busy || waiting || ! voice || ! tracks.count (id)) return false;
        auto& pin = tracks.at (id).layer;
        if (! on) { pin.reset(); return true; }
        if (pin) return true;
        if (id != selected) return false;
        int64 frames = voice->data.getNumSamples();
        for (const auto& entry : tracks)
            if (entry.second.layer) frames += entry.second.layer->data.getNumSamples();
        if (layers() >= Arrangement::maxLayers || frames > 28800000) return false;
        pin = voice;
        return true;
    }

    void setupLayers()
    {
        auto add = [this] (TextButton& b)
        {
            addChildComponent (b);
            b.setColour (TextButton::buttonOnColourId, Colour (0xffb49aff));
            b.setColour (TextButton::textColourOnId, Colour (0xff140e26));
        };
        for (auto* b : { &showLayers, &overdubButton, &audition }) add (*b);
        overdubButton.setColour (TextButton::buttonColourId, Colour (0xffb49aff));
        overdubButton.setColour (TextButton::textColourOffId, Colour (0xff140e26));
        showLayers.onClick = [this]
        {
            layerMessage.clear();
            layerView = true;
            update();
        };
        audition.onClick = [this]
        {
            layerMessage.clear();
            if (running) finish();
            else
            {
                start (false);
                if (! running) layerMessage = status;
            }
        };
        overdubButton.onClick = [this]
        {
            if (! layerView || ! voice || running || busy || waiting) return;
            if (currentTrack().current.muted) layerMessage = "Unmute the selected take first";
            else if (! setPinned (selected, true)) layerMessage = "Layer limit reached. Unpin a take.";
            else
            {
                punch.setToggleState (false, dontSendNotification);
                mixing = false;
                seekTo (0);
                status = "Pinned take " + String (selected + 1) + " / Record a new vocal";
            }
            update();
        };
        const char* roles[] { "Lead 0", "Double -6", "Adlib -10" };
        for (size_t i = 0; i < spaceButtons.size(); ++i)
        {
            auto& space = spaceButtons[i];
            add (space);
            space.setButtonText (spaces[i].name);
            space.onClick = [this, i]
            {
                settings.delayOn = true;
                settings.echo.wet = spaces[i].echo / 100;
                delayControls.load (settings.echo);
                reverb.setToggleState (true, dontSendNotification);
                amount.setValue (spaces[i].room, dontSendNotification);
                updateChain();
                applyMix();
            };
            auto& role = roleButtons[i];
            add (role);
            role.setButtonText (roles[i]);
            role.onClick = [this, i]
            {
                if (! layerView || running || busy || waiting || ! voice) return;
                currentTrack().apply (TrackEdit::level, 0, base->length(), trims[i]);
                layerMessage.clear();
                update();
            };
        }
        for (auto& row : layerRows)
        {
            addChildComponent (row.pick);
            row.pick.onClick = [this, &row]
            {
                if (layerView && ! waiting && row.id >= 0 && row.id != selected) select (row.id);
            };
            for (auto* b : { &row.pin, &row.mute, &row.down, &row.up })
            {
                add (*b);
                b->onClick = [this, &row, b]
                {
                    if (! layerView || running || waiting || busy || row.id < 0) return;
                    auto& track = tracks.at (row.id);
                    layerMessage.clear();
                    if (b == &row.pin)
                    {
                        if (! setPinned (row.id, ! track.layer))
                            layerMessage = "Layer limit reached. Unpin a take.";
                    }
                    else track.apply (b == &row.mute ? TrackEdit::mute :
                            b == &row.down ? TrackEdit::quieter : TrackEdit::louder, 0, base->length());
                    update();
                };
            }
            row.mute.setColour (TextButton::buttonOnColourId, Colour (0xffff8a99));
        }
    }

    void refreshLayers (bool ready)
    {
        const bool main = mixing && ! editing && ! layerView;
        showLayers.setVisible (main);
        showLayers.setEnabled (ready && voice);
        for (auto& b : spaceButtons) b.setVisible (main);
        syncSpaces();
        audition.setVisible (layerView);
        audition.setEnabled (! busy && ! waiting);
        audition.setButtonText (running ? "Stop" : "Listen");
        overdubButton.setVisible (layerView);
        overdubButton.setEnabled (ready);
        for (size_t i = 0; i < roleButtons.size(); ++i)
        {
            auto& b = roleButtons[i];
            b.setVisible (layerView);
            b.setEnabled (ready);
            b.setToggleState (layerView && currentTrack().current.db == trims[i], dontSendNotification);
        }
        for (auto& row : layerRows) row.id = -1;
        if (layerView)
        {
            layerRows[0].id = selected;
            size_t index = 1;
            for (auto& [id, track] : tracks)
                if (id != selected && track.layer && index < layerRows.size()) layerRows[index++].id = id;
        }
        for (auto& row : layerRows)
        {
            for (auto* b : { &row.pin, &row.mute, &row.down, &row.up })
            {
                b->setVisible (row.id >= 0);
                b->setEnabled (ready);
            }
            row.pick.setVisible (row.id >= 0);
            row.pick.setEnabled (ready && row.id != selected);
            if (row.id < 0) continue;
            const auto& track = tracks.at (row.id);
            row.pin.setToggleState (track.layer != nullptr, dontSendNotification);
            row.mute.setToggleState (track.current.muted, dontSendNotification);
            row.down.setEnabled (ready && track.current.db > -48);
            row.up.setEnabled (ready && track.current.db < 6);
            const auto name = "Take " + String (row.id + 1);
            row.pick.setTitle ("Select " + name);
            row.pin.setTitle (name + " pin");
            row.mute.setTitle (name + " mute");
            row.down.setTitle (name + " down 1 dB");
            row.up.setTitle (name + " up 1 dB");
        }
    }
