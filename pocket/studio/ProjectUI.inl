    // Version 1 stores labelled parameter values, never host structs or pointers.
    // Called on the message thread only. Loading uses a fully validated snapshot.
    void projectControls (PocketProject& project, bool restore)
    {
        size_t cursor = 0;
        auto value = [&] (String key, double v, double lo, double hi, double step = 0.0)
        {
            if (restore) return project.controls[cursor++].value;
            project.controls.push_back ({ key.toStdString(), v, lo, hi, step });
            return v;
        };
        auto slider = [&] (String key, Slider& f)
        {
            const auto v = value (key, f.getValue(), f.getMinimum(), f.getMaximum(), f.getInterval());
            if (restore) f.setValue (v, dontSendNotification);
        };
        auto panel = [&] (String name, EffectControls& fx)
        {
            for (auto* row : fx.rows)
                slider (name + "." + row->getName(), row->slider);
            if (restore) fx.repaint();
        };
        auto toggle = [&] (String key, Button& b)
        {
            const auto v = value (key, b.getToggleState(), 0, 1, 1);
            if (restore) b.setToggleState (v != 0, dontSendNotification);
        };
        auto choice = [&] (String key, ComboBox& box)
        {
            // The version 1 choice IDs are contiguous and one-based.
            const auto v = value (key, box.getSelectedId(), 1, box.getNumItems(), 1);
            if (restore) box.setSelectedId ((int) v, dontSendNotification);
        };
        auto flag = [&] (String key, bool& on)
        {
            const auto v = value (key, on, 0, 1, 1);
            if (restore) on = v != 0;
        };
        slider ("beat", beatGain);
        slider ("vocal", vocalGain);
        toggle ("tune", tune);
        choice ("key", tonic);
        choice ("scale", scale);
        slider ("intensity", intensity);
        panel ("tune", tuneControls);
        flag ("limiter", settings.limitOn);
        panel ("limiter", limitControls);
        flag ("compressor", settings.compOn);
        choice ("type", compType);
        panel ("compressor", compControls);
        flag ("enhancer", settings.enhanceOn);
        choice ("mode", enhanceMode);
        panel ("enhancer", enhanceControls);
        flag ("delay", settings.delayOn);
        choice ("model", delayModel);
        choice ("time", delayTime);
        panel ("delay", delayControls);
        flag ("eq", settings.eqOn);
        const auto output = value ("output", settings.output, -18, 18, 0.1);
        for (size_t i = 0; i < settings.bands.size(); ++i)
        {
            auto& b = settings.bands[i];
            const auto prefix = "eq" + String ((int) i) + ".";
            const auto type = value (prefix + "type", b.type, 0, peq::numTypes - 1, 1);
            const auto order = value (prefix + "order", b.order, 0, 3, 1);
            const auto freq = value (prefix + "freq", b.freq, 10, 22000);
            const auto gain = value (prefix + "gain", b.gain, -18, 18);
            const auto q = value (prefix + "q", b.q, 0.1, 24);
            if (restore) b = { (int) type, (int) order, freq, gain, q };
        }
        toggle ("reverb", reverb);
        slider ("reverb.mix", amount);
        panel ("reverb", roomControls);
        if (! restore) return;

        settings.output = output;
        limitControls.read (settings);
        compControls.read (settings);
        settings.type = compType.getSelectedItemIndex();
        settings.mode = enhanceMode.getSelectedItemIndex();
        settings.amount = (float) (enhanceControls.rows[0]->slider.getValue() / 100);
        auto& d = settings.echo;
        delayControls.read (d);
        d.model = delayModel.getSelectedItemIndex();
        d.tempoSync = delayTime.getSelectedItemIndex() < dly::numDivisions;
        if (d.tempoSync) d.division = delayTime.getSelectedItemIndex();
        delayControls.sync (d.tempoSync);
        syncDelayMix();
        showBand();
        applyMix();
        setPage (ambience);
    }

    std::shared_ptr<PocketProject> snapshotProject (bool saving)
    {
        auto p = std::make_shared<PocketProject>();
        projectControls (*p, false);
        if (saving)
        {
            p->base = base;
            p->takes = takes;
            p->hashes = takeHashes;
            p->selected = selected;
            for (const auto& [id, track] : tracks)
            {
                auto& dest = p->tracks.try_emplace (id, track.current.originalLength).first->second;
                dest.current = track.current;
                dest.layer = track.layer;
            }
        }
        return p;
    }

    void adoptProject (PocketProject& p)
    {
        cancelPreview();
        preview.reset();
        mixing = editing = false;
        cue = position = 0;
        level = 0;
        trace.fill (0);
        base = std::move (p.base);
        takes = std::move (p.takes);
        takeHashes = std::move (p.hashes);
        tracks = std::move (p.tracks);
        settings = {};
        projectControls (p, true);
        setTake (std::move (p.voice), p.selected);
    }

    static File projectsFolder()
    {
        return File::getSpecialLocation (File::userDocumentsDirectory)
            .getChildFile ("CotoStudio Pocket/Projects");
    }

    void projectJob (bool saving, File path)
    {
        if (busy || waiting || running || clips.isVisible() || (saving && ! base)) return;
        auto p = snapshotProject (saving);
        busy = true;
        mixing = false;
        status = saving ? "Saving and verifying..." : "Checking project...";
        update();
        pool.addJob ([p, path, saving, safe = SafePointer<Studio> (this)]
        {
            File saved;
            const auto result = saving ? p->save (path, saved) : p->read (path);
            MessageManager::callAsync ([p, result, saving, safe]
            {
                if (! safe) return;
                safe->busy = false;
                if (result.failed()) safe->status = result.getErrorMessage();
                else
                {
                    if (! saving) safe->adoptProject (*p);
                    safe->status = saving ? "Version saved and verified" : "Project loaded";
                }
                safe->update();
            });
        });
    }

   #if JUCE_LINUX
    std::unique_ptr<pocketui::TransferWindow> transferWindow;
   #endif
    std::unique_ptr<direct::Panel> directPanel;
    void directTransfer (bool sending)
    {
        if (busy || running || waiting || clips.isVisible() || (sending && ! base)) return;
        busy = true;
        update();
        directPanel = std::make_unique<direct::Panel> (false, sending, projectsFolder(),
                                                       sending ? snapshotProject (true) : nullptr);
        directPanel->dismiss = [this]
        {
            busy = false;
            update();
        };
        addAndMakeVisible (*directPanel);
        directPanel->setBounds (lastSafe);
        directPanel->toFront (true);
    }

    ScopedMessageBox replacePrompt;

    void projectMenu()
    {
        if (running || busy || waiting || clips.isVisible()) return;
        const auto root = projectsFolder();
        auto dirs = root.findChildFiles (File::findDirectories, false, "*.pocket");
        std::sort (dirs.begin(), dirs.end(), [] (const File& a, const File& b)
                   { return a.getFileName() > b.getFileName(); });
        PopupMenu menu;
        menu.addItem (1, "Open Beat...");
        menu.addItem (2, "Save Version", base != nullptr);
        menu.addItem (dirs.size() + 4, "Send to CotoStudio...", base != nullptr);
        menu.addItem (dirs.size() + 5, "Receive from CotoStudio...");
       #if JUCE_LINUX
        const int referenceAction = dirs.size() + 3;
        menu.addItem (referenceAction, "Create PC Reference...", ! transferWindow || ! transferWindow->isVisible());
       #endif
        menu.addSeparator();
        menu.addSectionHeader ("Open Project");
        int shown = 0;
        for (int i = 0; i < dirs.size(); ++i)
        {
            if (dirs[i].isSymbolicLink()) continue;
            const auto title = dirs[i].getFileNameWithoutExtension();
            // Include the year and a short version identifier, even on compact screens.
            const auto label = title.length() > 30 && title[10] == ' ' && title[19] == ' '
                ? title.substring (20, title.length() - 9).substring (0, 12) + "  "
                    + title.substring (2, 10) + " " + title.substring (11, 16).replaceCharacter ('-', ':')
                    + "  #" + title.getLastCharacters (4)
                : title.substring (0, 32);
            menu.addItem (i + 3, label);
            ++shown;
        }
        if (! shown) menu.addItem (-1, "No versions yet", false);
        menu.showMenuAsync (PopupMenu::Options().withTargetComponent (&load)
                                .withStandardItemHeight (46).withMinimumWidth (250).withMaximumNumColumns (1),
            [safe = SafePointer<Studio> (this), dirs, root] (int action)
            {
                if (! safe || ! action || safe->busy || safe->running || safe->waiting) return;
                if (action == 2) return safe->projectJob (true, root);
                if (action == dirs.size() + 4 || action == dirs.size() + 5)
                    return safe->directTransfer (action == dirs.size() + 4);
               #if JUCE_LINUX
                if (action == dirs.size() + 3)
                {
                    using Window = pocketui::TransferWindow;
                    if (! safe->transferWindow || ! safe->transferWindow->isVisible())
                        safe->transferWindow = std::make_unique<Window> (Window::reference);
                    return;
                }
               #endif
                auto open = [safe, action, dirs] (int ok)
                {
                    if (ok != 1 || ! safe || safe->running || safe->waiting || safe->busy || safe->clips.isVisible()) return;
                    if (action == 1) safe->choose();
                    else if (isPositiveAndBelow (action - 3, dirs.size()))
                        safe->projectJob (false, dirs[action - 3]);
                };
                if (! safe->base) return open (1);
                safe->replacePrompt = AlertWindow::showScopedAsync (MessageBoxOptions()
                    .withTitle ("Replace session?")
                    .withMessage ("Unsaved edits will be lost.\nCancel to save first.")
                    .withButton ("Continue", 1).withButton ("Cancel", 0).withAssociatedComponent (safe.getComponent()), open);
            });
    }
