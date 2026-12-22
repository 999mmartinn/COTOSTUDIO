#include "DemoSong.h"
#include "ThemePalettes.h"
#include "Recovery.h"
#if JUCE_LINUX
 #include "PluginScanner.h"
#endif
#include "MainComponent.h"
#include "ActionSearch.h"
#include "Sections.h"
#include "PrivateLyrics.h"
#include "PluginPerformance.h"
#include "FileDialogs.h"
#include "PopupMenuOptions.h"
#include "Backups.h"
#include "PatternCompiler.h"
#include "ProjectFile.h"
#include "AppData.h"
#include "FlpImportDialog.h"
#include "PluginWindow.h"

static const juce::Colour& background = theme::colours::bg, &accent = theme::colours::accent;

//==============================================================================
//==============================================================================
/** Developer option for testing without a sound card: SyncTest --simulate-mic.
    A fake interface (engine "hosted" device) with one input that sings a
    wobbling tone, fed in real time. */
struct MainComponent::SimulatedMic  : private juce::Timer
{
    explicit SimulatedMic (te::Engine& e) : engine (e), io (e.getDeviceManager().getHostedAudioDeviceInterface())
    {
        te::HostedAudioDeviceInterface::Parameters p;
        p.sampleRate = 44100.0;
        p.blockSize = 512;
        p.inputChannels = 1;
        p.outputChannels = 2;
        io.initialise (p);
        io.prepareToPlay (p.sampleRate, p.blockSize);
        engine.getDeviceManager().dispatchPendingUpdates();
        startTime = juce::Time::getMillisecondCounterHiRes();
        startTimer (10);
    }

    ~SimulatedMic() override
    {
        stopTimer();
        engine.getDeviceManager().deviceManager.closeAudioDevice();
        engine.getDeviceManager().removeHostedAudioDeviceInterface();
    }

    void timerCallback() override
    {
        const auto due = (juce::int64) ((juce::Time::getMillisecondCounterHiRes() - startTime) * 44.1);
        juce::MidiBuffer midi;

        while (fed + 512 <= due)
        {
            juce::AudioBuffer<float> buffer (2, 512);
            buffer.clear();

            for (int i = 0; i < 512; ++i)
            {
                const double t = (double) (fed + i) / 44100.0;
                const double wobble = 0.5 + 0.5 * std::sin (juce::MathConstants<double>::twoPi * 1.5 * t);
                buffer.setSample (0, i, (float) (0.4 * wobble * std::sin (juce::MathConstants<double>::twoPi * 220.0 * t)));
            }

            io.processBlock (buffer, midi);
            fed += 512;
        }
    }

    te::Engine& engine;
    te::HostedAudioDeviceInterface& io;
    double startTime = 0.0;
    juce::int64 fed = 0;
};


//==============================================================================
/** A panel (mixer, piano roll, channel rack) in a window of its own - e.g. full
    screen on a second monitor. Closing it puts the panel back in the main window. */
class MainComponent::PanelWindow  : public juce::DocumentWindow
{
public:
    PanelWindow (MainComponent& o, Panel p)
        : DocumentWindow (o.panelName (p) + "  -  COTOSTUDIO", theme::colours::bg, DocumentWindow::allButtons),
          owner (o), panel (p)
    {
        setUsingNativeTitleBar (true);
        filedialogs::attach (*this);   // (Linux: kept above the main window)
        setResizable (true, false);
        setResizeLimits (480, 220, 8000, 5000);
        setContentNonOwned (&owner.panelComponent (panel), false);

        const auto saved = owner.settings()->getValue (owner.panelKey (panel) + "Window");

        if (saved.isEmpty() || ! restoreWindowStateFromString (saved))
        {
            // First time: on the second screen if there is one, otherwise over the main window.
            auto& displays = juce::Desktop::getInstance().getDisplays();
            auto area = displays.getPrimaryDisplay() != nullptr ? displays.getPrimaryDisplay()->userArea : juce::Rectangle<int> (0, 0, 1280, 800);

            for (auto& d : displays.displays)
                if (! d.isMain)
                    area = d.userArea;

            const auto size = panel == Panel::rack ? juce::Point<int> (1100, 600)
                            : panel == Panel::pianoRoll ? juce::Point<int> (1500, 820)
                                                        : juce::Point<int> (1400, 700);
            setBounds (area.withSizeKeepingCentre (juce::jmin (size.x, area.getWidth() - 80), juce::jmin (size.y, area.getHeight() - 80)));
        }

        setVisible (true);
        ready = true;
    }

    ~PanelWindow() override
    {
        clearContentComponent();   // the panel belongs to the main window
    }

    void closeButtonPressed() override                        { owner.setPanelDetached (panel, false); }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::escapeKey && isFullScreen())
        {
            setFullScreen (false);
            return true;
        }

        return owner.keyPressed (key);   // Space, Ctrl+S... work here too
    }

    void moved() override                                     { DocumentWindow::moved(); remember(); }

    void resized() override
    {
        DocumentWindow::resized();
        remember();

        if (ready)
            owner.updateFullScreenButtons();
    }

private:
    MainComponent& owner;
    const Panel panel;
    bool ready = false;

    void remember()
    {
        if (ready)
            owner.settings()->setValue (owner.panelKey (panel) + "Window", getWindowStateAsString());
    }
};

/** What a detached panel's place in the main window shows meanwhile: a note and
    "Show the window" / "Bring it back here". The rack's is a slim strip. */
class MainComponent::PanelPlaceholder  : public juce::Component
{
public:
    PanelPlaceholder (MainComponent& o, Panel p) : owner (o), panel (p)
    {
        theme::setStyle (showButton, "accent");
        theme::setIcon (backButton, theme::Icon::attach);
        backButton.onClick = [this] { owner.setPanelDetached (panel, false); };
        showButton.onClick = [this] { owner.showPanel (panel); };
        addAndMakeVisible (backButton);
        addAndMakeVisible (showButton);
    }

    bool isStrip() const        { return panel == Panel::rack; }

    juce::String message() const
    {
        if (owner.isFloating (panel))
            return panel == Panel::rack      ? TRANS ("The channel rack is floating (F6 shows it).")
                 : panel == Panel::pianoRoll ? TRANS ("The piano roll is floating (F7 shows it).")
                                             : TRANS ("The mixer is floating (F9 shows it).");

        return panel == Panel::rack      ? TRANS ("The channel rack is in its own window.")
             : panel == Panel::pianoRoll ? TRANS ("The piano roll is in its own window.")
                                         : TRANS ("The mixer is in its own window.");
    }

    void updateTexts()
    {
        showButton.setButtonText (owner.isFloating (panel) ? TRANS ("Show it") : TRANS ("Show the window"));
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        if (isStrip())
        {
            auto r = getLocalBounds().withTrimmedBottom (6);
            theme::fillPanel (g, r);
            r.reduce (14, 0);
            theme::drawIcon (g, theme::Icon::detach, r.removeFromLeft (18).toFloat().withSizeKeepingCentre (16.0f, 16.0f),
                             theme::colours::accent, 1.6f);
            r.removeFromLeft (10);
            g.setColour (theme::colours::muted);
            g.setFont (theme::ui (12.5f, theme::Weight::medium));
            g.drawText (message(), r.withRight (showButton.getX() - 10), juce::Justification::centredLeft, true);
            return;
        }

        // The icon, the note under it, then the buttons (see resized).
        g.fillAll (theme::colours::wellAlt);
        const int cy = getHeight() / 2;
        theme::drawIcon (g, theme::Icon::detach, juce::Rectangle<float> (22.0f, 22.0f).withCentre ({ getWidth() * 0.5f, (float) cy - 52.0f }),
                         theme::colours::accent, 1.8f);
        g.setColour (theme::colours::muted);
        g.setFont (theme::ui (13.5f, theme::Weight::medium));
        g.drawFittedText (message(), getLocalBounds().withY (cy - 34).withHeight (22), juce::Justification::centred, 1);
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        if (isStrip())
            theme::framePanel (g, getLocalBounds().withTrimmedBottom (6));
    }

    void resized() override
    {
        if (isStrip())
        {
            auto r = getLocalBounds().withTrimmedBottom (6).reduced (10, 0);
            r = r.withSizeKeepingCentre (r.getWidth(), 28);
            backButton.setBounds (r.removeFromRight (170));
            r.removeFromRight (8);
            showButton.setBounds (r.removeFromRight (160));
            return;
        }

        auto r = getLocalBounds().withTrimmedTop (getHeight() / 2).removeFromTop (30).withSizeKeepingCentre (380, 30);
        showButton.setBounds (r.removeFromLeft (170));
        r.removeFromLeft (10);
        backButton.setBounds (r);
    }

private:
    MainComponent& owner;
    const Panel panel;
    juce::TextButton backButton { TRANS ("Bring it back here") }, showButton { TRANS ("Show the window") };
};

//==============================================================================
/** A panel floating over the main window, like FL's windows: drag it by its title bar,
    size it from any edge or corner, double-click the title to fill the space (and again
    to go back), x to hide it (F6 / F7 / F9 or the top bar's buttons bring it back).
    It stays inside the area below the top bar. Kept simple to draw (no shadows). */
class MainComponent::FloatingPanel  : public juce::Component
{
public:
    static constexpr int titleHeight = 24, edge = 5;

    FloatingPanel (MainComponent& o, Panel p) : owner (o), panel (p), resizer (this, &limits)
    {
        limits.owner = this;
        limits.setMinimumSize (380, 170);
        content = &owner.panelComponent (panel);
        addAndMakeVisible (content);
        addAndMakeVisible (resizer);

        theme::setIcon (closeButton, theme::Icon::close);
        closeButton.getProperties().set ("iconOnly", true);
        theme::setStyle (closeButton, "flat");
        closeButton.setTooltip (TRANS ("Hide (it keeps floating: the top bar's button or its F key brings it back)"));
        closeButton.onClick = [this] { owner.setFloatShown (panel, false); };
        addAndMakeVisible (closeButton);

        theme::setIcon (maxButton, theme::Icon::fullScreen);
        maxButton.getProperties().set ("iconOnly", true);
        theme::setStyle (maxButton, "flat");
        maxButton.setTooltip (TRANS ("Fill the space (double-click the title does the same)"));
        maxButton.onClick = [this] { toggleMaximised(); };
        addAndMakeVisible (maxButton);

        // Clicks anywhere on it (its panel's own controls too) bring it to the front.
        raiser.onDown = [this] { bringForward(); };
        addMouseListener (&raiser, true);
    }

    ~FloatingPanel() override
    {
        removeMouseListener (&raiser);

        if (content != nullptr)
            removeChildComponent (content);   // the panel belongs to the main window
    }

    Panel getPanel() const noexcept     { return panel; }
    bool isMaximised() const noexcept   { return ! restoreBounds.isEmpty(); }

    void toggleMaximised()
    {
        if (isMaximised())
        {
            const auto r = restoreBounds;
            restoreBounds = {};
            setBounds (r);
        }
        else
        {
            restoreBounds = getBounds();
            setBounds (owner.floatArea);
        }

        theme::setIcon (maxButton, isMaximised() ? theme::Icon::exitFullScreen : theme::Icon::fullScreen);
        owner.updateFullScreenButtons();
        remember();
    }

    /** Back inside the area after the main window changed size. */
    void keepInside()
    {
        if (isMaximised())
            setBounds (owner.floatArea);
        else
            setBounds (fit (getBounds()).constrainedWithin (owner.floatArea));
    }

    juce::Rectangle<int> fit (juce::Rectangle<int> r) const
    {
        const auto area = owner.floatArea;

        if (area.isEmpty())
            return r;

        r.setWidth (juce::jlimit (juce::jmin (380, area.getWidth()), area.getWidth(), r.getWidth()));
        r.setHeight (juce::jlimit (juce::jmin (170, area.getHeight()), area.getHeight(), r.getHeight()));
        // At least 80 pixels of it across, and the whole title bar, stay in the area.
        r.setX (juce::jlimit (area.getX() - r.getWidth() + 80, area.getRight() - 80, r.getX()));
        r.setY (juce::jlimit (area.getY(), area.getBottom() - titleHeight - 20, r.getY()));
        return r;
    }

    void restore (const juce::String& saved, juce::Rectangle<int> fallback)
    {
        auto parts = juce::StringArray::fromTokens (saved, " ", {});
        auto r = fallback;

        if (parts.size() == 4)
            r = { owner.floatArea.getX() + parts[0].getIntValue(), owner.floatArea.getY() + parts[1].getIntValue(),
                  parts[2].getIntValue(), parts[3].getIntValue() };

        setBounds (fit (r));
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds();
        g.setColour (theme::colours::panel);
        g.fillRect (r);

        auto title = r.removeFromTop (titleHeight);
        g.setColour (owner.floaters[(int) panel].get() == this && isFrontmost() ? theme::colours::wellAlt.brighter (0.08f)
                                                                                  : theme::colours::wellAlt);
        g.fillRect (title);
        if (theme::isCabaret())
        {
            g.setColour (theme::colours::accent);
            g.setFont (theme::ui (13, theme::Weight::bold).withExtraKerningFactor (0.12f));
            g.drawText (owner.panelName (panel).toUpperCase(), title.reduced (72, 0), juce::Justification::centred, true);
            return;
        }
        if (theme::isOrbita() || theme::isVector() || theme::isBoreal())
        {
            g.setColour (theme::colours::accent);
            g.fillRect (title.removeFromLeft (4));
            g.setColour (theme::colours::text);
            g.setFont (theme::mono (13, true));
        }
        else
        {
            g.setColour (theme::colours::muted);
            g.setFont (theme::ui (12.0f, theme::Weight::bold));
        }
        g.drawText (owner.panelName (panel), title.reduced (10, 0).withRight (maxButton.getX() - 6),
                    juce::Justification::centredLeft, true);
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        g.setColour (theme::colours::line.brighter (0.25f));
        g.drawRect (getLocalBounds(), 1);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto title = r.removeFromTop (titleHeight);
        closeButton.setBounds (title.removeFromRight (titleHeight + 6).reduced (3, 2));
        maxButton.setBounds (title.removeFromRight (titleHeight + 6).reduced (3, 2));
        resizer.setBounds (getLocalBounds());
        resizer.setBorderThickness (juce::BorderSize<int> (0, edge, edge, edge));

        if (content != nullptr)
            content->setBounds (r.reduced (1, 0).withTrimmedBottom (1));

    }

    void moved() override       { remember(); }

    void bringForward()
    {
        if (! isFrontmost())
        {
            toFront (false);
            repaintTitles();
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.y < titleHeight)
            dragger.startDraggingComponent (this, e);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (e.getMouseDownY() < titleHeight && ! isMaximised())
            dragger.dragComponent (this, e, &limits);
    }

    void mouseUp (const juce::MouseEvent&) override   { remember(); }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (e.y < titleHeight)
            toggleMaximised();
    }

    void remember()
    {
        if (isMaximised() || owner.floatArea.isEmpty() || getWidth() <= 0)
            return;

        const auto r = getBounds() - owner.floatArea.getPosition();
        owner.settings()->setValue (owner.panelKey (panel) + "Float",
                                    juce::String (r.getX()) + " " + juce::String (r.getY()) + " "
                                      + juce::String (r.getWidth()) + " " + juce::String (r.getHeight()));
    }

private:
    MainComponent& owner;
    const Panel panel;
    juce::Component* content = nullptr;
    juce::TextButton closeButton, maxButton;
    juce::ComponentDragger dragger;
    juce::Rectangle<int> restoreBounds;   // not empty while it fills the space

    struct Raiser  : juce::MouseListener
    {
        std::function<void()> onDown;
        void mouseDown (const juce::MouseEvent&) override   { if (onDown) onDown(); }
    } raiser;

    struct Limits  : juce::ComponentBoundsConstrainer
    {
        FloatingPanel* owner = nullptr;

        void checkBounds (juce::Rectangle<int>& bounds, const juce::Rectangle<int>& previous, const juce::Rectangle<int>& limit,
                          bool top, bool left, bool bottom, bool right) override
        {
            ComponentBoundsConstrainer::checkBounds (bounds, previous, limit, top, left, bottom, right);
            bounds = owner->fit (bounds);
        }
    } limits;

    juce::ResizableBorderComponent resizer;

    bool isFrontmost() const
    {
        if (auto* parent = getParentComponent())
            for (int i = parent->getNumChildComponents(); --i >= 0;)
                if (auto* f = dynamic_cast<FloatingPanel*> (parent->getChildComponent (i)))
                    return f == this;

        return false;
    }

    void repaintTitles()
    {
        for (auto& f : owner.floaters)
            if (f != nullptr)
                f->repaint (0, 0, f->getWidth(), titleHeight);
    }
};

//==============================================================================
/** The logo at the top left (click: About). */
class MainComponent::Logo  : public juce::Component,
                             public juce::SettableTooltipClient
{
public:
    explicit Logo (MainComponent& o) : owner (o), image (theme::logoBadge())
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTooltip ("COTOSTUDIO " + juce::JUCEApplication::getInstance()->getApplicationVersion() + "  -  " + TRANS ("About"));
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();

        if (theme::isBoreal() || theme::isCabaret() || theme::isVector())
        {
            g.setColour (theme::colours::accent);
            auto mark = r.removeFromLeft (23).withSizeKeepingCentre (20, 20);
            const auto centre = mark.getCentre();
            if (theme::isBoreal())
                for (int i = 0; i < 6; ++i)
                    g.drawLine ({ centre, centre.getPointOnCircumference (10, i * juce::MathConstants<float>::pi / 3) }, 2);
            else if (theme::isVector())
                for (int i = 0; i < 3; ++i)
                    g.drawLine (mark.getX() + i * 6, mark.getBottom(), mark.getX() + i * 6 + 7, mark.getY(), 3);
            else
                for (int i = -3; i <= 3; ++i)
                    g.drawLine ({ mark.getBottomLeft().translated (10, 0), centre.getPointOnCircumference (10, i * 0.45f) }, 1.5f);
            g.setFont (theme::isVector() ? theme::mono (13, true) : theme::ui (14, theme::Weight::bold));
            g.drawFittedText ("COTOSTUDIO", r.toNearestInt().withTrimmedLeft (4), juce::Justification::centredLeft, 1);
        }
        else if (theme::isOrbita())
        {
            const auto centre = r.removeFromLeft (26).getCentre();
            for (int i = 0; i < 3; ++i)
            {
                const float diameter = 11.0f + i * 6.0f;
                g.setColour (i == 0 ? theme::colours::text : i == 1 ? theme::colours::lcdText : theme::colours::accent);
                g.drawEllipse (juce::Rectangle<float> (diameter, diameter).withCentre (centre), 2);
            }
            g.setFont (theme::ui (14, theme::Weight::bold));
            g.setColour (theme::colours::text);
            g.drawFittedText ("COTOSTUDIO", r.toNearestInt().withTrimmedLeft (4), juce::Justification::centredLeft, 1);
        }
        else if (image.isValid())
        {
            // The badge, scaled to fit, with rounded corners.
            const auto fit = juce::RectanglePlacement (juce::RectanglePlacement::centred)
                                 .appliedTo (image.getBounds().toFloat(), r);
            juce::Path clip;
            clip.addRoundedRectangle (fit, theme::studio::large);
            g.saveState();
            g.reduceClipRegion (clip);
            g.drawImage (sharpAt (juce::roundToInt (fit.getWidth() * g.getInternalContext().getPhysicalPixelScaleFactor())),
                         fit, juce::RectanglePlacement::stretchToFit);
            g.restoreState();
        }
        else
        {
            g.setColour (theme::colours::accent);
            g.setFont (theme::ui (16.0f, theme::Weight::bold));
            g.drawText ("COTOSTUDIO", getLocalBounds(), juce::Justification::centredLeft, false);
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (getLocalBounds().contains (e.getPosition()))
            owner.showAbout();
    }

private:
    MainComponent& owner;
    juce::Image image, small;
    int smallWidth = 0;

    /** The badge at the size it's shown: halved step by step, as one big reduction leaves its letters jagged. */
    const juce::Image& sharpAt (int width)
    {
        if (width != smallWidth)
        {
            smallWidth = width;
            small = image;

            while (small.getWidth() >= width * 2 && small.getWidth() > 2)
                small = small.rescaled (small.getWidth() / 2, small.getHeight() / 2, juce::Graphics::mediumResamplingQuality);
        }

        return small;
    }
};

/** The rounded panel around the Piano roll / Mixer / Automation tabs. */
class MainComponent::Dock  : public juce::Component
{
public:
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (theme::isPrisma() ? theme::colours::panel : theme::colours::wellAlt);
        g.fillRoundedRectangle (r, theme::isPrisma() ? theme::panelRadius() : theme::studio::large);
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        if (theme::isPrisma())
        {
            theme::framePanel (g, getLocalBounds());
            return;
        }

        g.setColour (theme::colours::line);
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), theme::studio::large, 1.0f);
    }

    void resized() override
    {
        if (auto* tabs = getChildComponent (0))
            tabs->setBounds (getLocalBounds().reduced (1));
    }
};

//==============================================================================
MainComponent::MainComponent (te::Engine& e)
    : engine (e),
      simulatedMic (juce::JUCEApplication::getCommandLineParameterArray().contains ("--simulate-mic")
                      ? std::make_unique<SimulatedMic> (e) : nullptr)
{
    filedialogs::setMainContent (this);   // (where Linux draws the built-in file chooser)

    // Settings live in the data folder (D:\COTOSTUDIO\Settings), like everything else.
    juce::PropertiesFile::Options opts;
    opts.applicationName = appdata::appName;
    opts.filenameSuffix = ".settings";
    opts.osxLibrarySubFolder = "Application Support";
    opts.millisecondsBeforeSaving = 2000;
    userSettings = std::make_unique<juce::PropertiesFile> (appdata::settingsFolder().getChildFile ("COTOSTUDIO.settings"), opts);

    auto* prefs = userSettings.get();
    session.setUserName (prefs->getValue ("userName", juce::SystemStats::getComputerName()));
    browserVisible = prefs->getBoolValue ("browserVisible", true);
    soundsVisible = prefs->getBoolValue ("soundsVisible", true);
    recentFiles.setMaxNumberOfItems (8);
    recentFiles.restoreFromString (prefs->getValue ("recentSongs"));
    session.setMetronome (prefs->getBoolValue ("metronome", false));
    session.setCountInBars (prefs->getIntValue ("countInBars", 0));

    // The counter's big number: bars (default) or minutes:seconds (right-click it to switch).
    lcd.setTimeFirst (prefs->getBoolValue ("counterShowsTime", false));
    lcd.onTimeFirstChanged = [this] (bool timeFirst)
    {
        userSettings->setValue ("counterShowsTime", timeFirst);
        appendLog (timeFirst ? TRANS ("Counter: minutes and seconds (right-click it to switch back)")
                               : TRANS ("Counter: bars and beats (right-click it to show minutes and seconds)"));
    };

    logo = std::make_unique<Logo> (*this);
    dock = std::make_unique<Dock>();
    dock->addAndMakeVisible (bottomTabs);

    for (auto* c : std::initializer_list<juce::Component*> {
             logo.get(), &fileButton, &soundsButton, &sessionPill, &lcd, &settingsButton,
             &patModeButton, &songModeButton, &shareButton, &focusButton, &playButton, &recordButton, &clickButton, &tempoSlider, &timeSigButton, &tapButton, &patternBox, &newPatternButton, &patternMenuButton,
             &lengthBox, &undoButton, &redoButton,
             &sounds, &browser, &showBrowserButton, &playlist, &divider1, &rack, &divider2, &dividerNoRack, &dividerRackFloating, dock.get(), &statusBar })
        addAndMakeVisible (c);

    logView.setMultiLine (true);
    logView.setReadOnly (true);
    logView.setScrollbarsShown (true);
    logView.setFont (theme::mono (12.5f));
    logView.setIndents (10, 8);
    logView.setColour (juce::TextEditor::backgroundColourId, theme::colours::well);

    // Top bar look: icons, styles, help texts.
    theme::setIcon (fileButton, theme::Icon::chevronDown);
    fileButton.getProperties().set ("iconRight", true);
    fileButton.setButtonText (TRANS ("File"));
    theme::setIcon (soundsButton, theme::Icon::sounds);
    soundsButton.setButtonText (TRANS ("Sounds"));
    theme::setIcon (playButton, theme::Icon::play);
    theme::setStyle (playButton, "play");
    playButton.setTooltip (TRANS ("Play / stop (Space). Play starts at the green marker; Stop goes back to it"));
    theme::setIcon (recordButton, theme::Icon::record);
    theme::setStyle (recordButton, "record");
    theme::setIcon (clickButton, theme::Icon::metronome);
    theme::setIcon (shareButton, theme::Icon::share);
    theme::setIcon (focusButton, theme::Icon::focus);
    theme::setIcon (undoButton, theme::Icon::undo);
    theme::setIcon (redoButton, theme::Icon::redo);
    theme::setIcon (settingsButton, theme::Icon::gear);
    theme::setIcon (newPatternButton, theme::Icon::plus);
    theme::setIcon (patternMenuButton, theme::Icon::menu);
    theme::setIcon (showBrowserButton, theme::Icon::chevronRight);
    theme::setStyle (showBrowserButton, "flat");
    showBrowserButton.setButtonText ({});
    settingsButton.setTooltip (TRANS ("Settings: sound card, plugins, language, data folder"));
    settingsButton.onClick = [this] { showSettingsMenu(); };
    sessionPill.onClick = [this] { showSessionPanel(); };
    statusBar.onShowLog = [this] { showLog(); };
    patternBox.setTooltip (TRANS ("The pattern you're editing (piano roll and channel rack)"));

    // The tempo lives in the counter.
    tempoSlider.setColour (juce::Slider::textBoxTextColourId, theme::colours::lcdText);
    tempoSlider.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    tempoSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    tempoSlider.setColour (juce::TextButton::textColourOffId, theme::colours::lcdText);

    tempoSlider.setRange (40.0, 250.0, 1.0);
    tempoSlider.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 46, 22);
    tempoSlider.setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_Vertical);
    tempoSlider.setTooltip (TRANS ("Tempo. In a session everyone else has to accept a change (it is part of the song)"));
    tempoSlider.onValueChange = [this]
    {
        if (! session.tempoNeedsApproval())
        {
            session.requestTempo (tempoSlider.getValue());   // alone: right away
            return;
        }

        // In a session: wait until you stop clicking, then ask everyone once.
        tempoAskCountdown = 4;
        refreshTempo();
    };

    // Time signature and tap tempo, in the counter's right column.
    for (auto* b : { &timeSigButton, &tapButton })
    {
        theme::setStyle (*b, "flat");
        b->setColour (juce::TextButton::textColourOffId, theme::colours::lcdText);
        b->setColour (juce::TextButton::textColourOnId, theme::colours::lcdText);
        b->setWantsKeyboardFocus (true);
        b->setMouseClickGrabsKeyboardFocus (false);
    }

    timeSigButton.setButtonText ("4/4");
    timeSigButton.setTooltip (TRANS ("Time signature (part of the song): beats in a bar. Patterns, grids, bar numbers and the metronome follow it"));
    timeSigButton.onClick = [this] { showTimeSignatureMenu(); };
    tapButton.setTooltip (TRANS ("Tap tempo: click here in time with the music (4 or more times); the tempo is set when you stop"));
    tapButton.onClick = [this] { tapTempo(); };
    tapButton.setTriggeredOnMouseDown (true);   // the click lands exactly when you press

    lengthBox.addItem (TRANS ("1 bar"), 1);
    lengthBox.addItem (TRANS ("2 bars"), 2);
    lengthBox.addItem (TRANS ("4 bars"), 4);
    lengthBox.addItem (TRANS ("8 bars"), 8);
    lengthBox.addItem (TRANS ("16 bars"), 16);
    lengthBox.addItem (TRANS ("32 bars"), 32);
    lengthBox.setTooltip (TRANS ("Length of the viewed pattern"));
    lengthBox.onChange = [this]
    {
        auto pattern = state.getPattern();
        auto* edit = state.getEdit();

        if (edit != nullptr && pattern.isValid() && lengthBox.getSelectedId() != song::getBars (pattern))
        {
            state.beginAction();
            song::setBars (*edit, pattern, lengthBox.getSelectedId());
        }
    };

    patternBox.onChange = [this]
    {
        auto patterns = state.getEdit() != nullptr ? song::getPatterns (*state.getEdit()) : juce::Array<juce::ValueTree>();
        auto index = patternBox.getSelectedItemIndex();

        if (juce::isPositiveAndBelow (index, patterns.size()))
            selectPattern (patterns[index][song::ids::sid].toString());
    };

    newPatternButton.setTooltip (TRANS ("New pattern"));
    newPatternButton.onClick = [this]
    {
        if (auto* edit = state.getEdit())
        {
            state.beginAction();
            auto p = song::addPattern (*edit, song::nextPatternName (*edit), song::getBars (state.getPattern()));
            selectPattern (p[song::ids::sid].toString());
        }
    };

    patternMenuButton.setTooltip (TRANS ("Rename / clone / delete pattern"));
    patternMenuButton.onClick = [this] { showPatternMenu(); };

    state.onSelectionChanged = [this] { refresh(); };
    playlist.showSections = [this] { showActions (true); };
    state.showPianoRoll = [this] { showPanel (Panel::pianoRoll); };
    state.showPianoRollFullScreen = [this] { showPianoRollFullScreen(); };

    // Browser (left): patterns, audio files, people + chat.
    browser.onPatternChosen = [this] (const juce::String& sid) { selectPattern (sid); };
    browser.onCollapse = [this] { setBrowserVisible (false); };
    browser.onImportAudio = [this] { playlist.showImportDialog(); };
    browser.onDeleteUnusedTakes = [this] { deleteUnusedTakes(); };
    browser.onUserNameChanged = [this] (const juce::String& name) { settings()->setValue ("userName", name); };
    showBrowserButton.setTooltip (TRANS ("Show the browser (F8)"));
    showBrowserButton.onClick = [this] { setBrowserVisible (true); };
    // Your sounds (far left): folders saved on this PC only; a sound joins the song when dropped in.
    sounds.restoreLibrary (prefs->getValue ("localSoundLibrary"));
    sounds.onLibraryChanged = [this] (const juce::String& xml) { settings()->setValue ("localSoundLibrary", xml); };
    sounds.beatsPerBar = [this] { return state.getBeatsPerBar(); };
    sounds.songTempo = [this]
    {
        if (auto* edit = state.getEdit())
        {
            const auto& ts = edit->tempoSequence;
            return ts.getTempoAt (ts.toTime (te::BeatPosition::fromBeats (state.songStartBeat))).getBpm();
        }
        return 0.0;
    };
    playlist.browserDragSpeed = [this] (const juce::File& file) { return sounds.dragSpeed (file); };
    sounds.setFolders (juce::StringArray::fromLines (prefs->getValue ("soundFolders")));
    sounds.setPreviewVolume ((float) prefs->getDoubleValue ("previewVolume", 0.8));
    sounds.restoreState (lastSoundsState = prefs->getValue ("soundsState"));   // where you left it
    sounds.onFoldersChanged = [this] (const juce::StringArray& folders)
    {
        settings()->setValue ("soundFolders", folders.joinIntoString ("\n"));
    };
    sounds.onCollapse = [this] { setSoundsVisible (false); };
    sounds.onAddToRack = [this] (const juce::File& f) { rack.addSoundFile (f); };
    sounds.onAddToPlaylist = [this] (const juce::File& f)
    {
        if (auto* edit = state.getEdit())
            playlist.importFiles ({ f }, song::findFreeLane (*edit, state.songStartBeat, state.songStartBeat + 4.0), state.songStartBeat);
    };
    sounds.onMidiToSelectedChannel = [this] (const juce::File& f)
    {
        auto* channel = state.getSelectedChannel();
        rack.importMidiFile (f, channel != nullptr ? song::getChannelID (*channel) : juce::String());
    };
    sounds.onMidiToNewChannel = [this] (const juce::File& f) { rack.importMidiFile (f); };

    // Window buttons, like FL's: what each one shows lights up.
    auto windowButton = [this] (juce::TextButton& b, theme::Icon icon, const juce::String& tip, std::function<void()> action)
    {
        theme::setIcon (b, icon);
        theme::setStyle (b, "toggle");
        b.setClickingTogglesState (false);
        b.setTooltip (tip);
        b.onClick = std::move (action);
        addAndMakeVisible (b);
    };
    windowButton (playlistWindowButton, theme::Icon::playlist, TRANS ("Playlist (leaves the piano roll's full screen)"),
                  [this] { if (maximised == Maximised::pianoRoll) setMaximised (Maximised::none); });
    windowButton (rackWindowButton, theme::Icon::rack, TRANS ("Channel rack (F6): shows or hides it"),
                  [this] { toggleRack(); });
    windowButton (pianoWindowButton, theme::Icon::pianoRoll, TRANS ("Piano roll (F7)"),
                  [this] { isFloating (Panel::pianoRoll) ? toggleFloat (Panel::pianoRoll) : showPanel (Panel::pianoRoll); });
    windowButton (mixerWindowButton, theme::Icon::mixer, TRANS ("Mixer (F9)"),
                  [this] { isFloating (Panel::mixer) ? toggleFloat (Panel::mixer) : showMixer(); });

    // The rail's other buttons (only Prisma shows them).
    auto railButton = [this] (juce::TextButton& b, theme::Icon icon, const juce::String& tip, int tab)
    {
        theme::setIcon (b, icon);
        b.setTooltip (tip);
        b.setClickingTogglesState (false);
        b.onClick = [this, tab] { openSidePanel (tab); };
        addChildComponent (b);
    };
    railButton (patternsRailButton, theme::Icon::patterns, TRANS ("The song's patterns (F8)"), Browser::patternsTab);
    railButton (audioRailButton, theme::Icon::wave, TRANS ("The song's audio files and takes"), Browser::audioTab);
    railButton (sessionRailButton, theme::Icon::people, TRANS ("Who is here, and the chat"), Browser::sessionTab);
    browser.onTabChanged = [this] { updateRail(); };

    // Opening a panel with the mouse leaves the keyboard where it was (Tab still reaches these).
    for (auto* b : { &soundsButton, &patternsRailButton, &audioRailButton, &sessionRailButton, &playlistWindowButton,
                     &rackWindowButton, &pianoWindowButton, &mixerWindowButton })
        b->setMouseClickGrabsKeyboardFocus (false);

    soundsButton.setClickingTogglesState (false);
    soundsButton.setTooltip (TRANS ("Your folders of sounds and MIDI (Alt+F8). Only on this PC until you drag a sound into the song"));
    soundsButton.onClick = [this] { theme::isPrisma() ? openSidePanel (-1) : setSoundsVisible (! soundsVisible); };

    session.onPeopleChanged = [this] { browser.refreshPeople(); triggerAsyncUpdate(); };
    session.onSharedPatternOffered = [this] (const juce::String& sid, const juce::String& owner) { showPatternOffer (sid, owner); };
    session.onTempoQuestion = [this] (const collab::Session::TempoQuestion& q) { showTempoQuestion (q); };
    session.onTempoQuestionClosed = [this] (int id) { closeTempoQuestion (id); };
    session.onChatChanged = [this] { browser.refreshChat(); };
    browser.refreshPeople();

    session.onLog = [this] (const juce::String& s) { appendLog (s); };
    const auto refreshSessionView = [this] { playlist.modelChanged ({}); triggerAsyncUpdate(); };
    session.onStatusChanged = refreshSessionView;
    session.onRemoteChange = refreshSessionView;
    session.onRemoteModelChange = [this] { triggerAsyncUpdate(); };
    session.onTransportChanged = refreshSessionView;
    session.onEditAboutToBeReplaced = [this]
    {
        if (lyrics)
        {
            if (lyrics->flush()) lyrics.reset();
            else lyrics->setVisible (false);
            resized();
        }
        unwatchEdit();
    };
    session.onEditReplaced = [this]
    {
        history.clear();
        sectionEnds.clear();
        watchEdit();
        playlist.modelChanged ({});
        songStartedAt = juce::Time::getCurrentTime();
        lastCheckpointHash = 0;
        lastCheckpointPluginSequence = lastAutosavePluginSequence = 0;
        lastCheckpointAttempt = 0;
        ++recoveryGeneration;

        // A song from somewhere else (joining, or the host switched songs) isn't the
        // file this PC was saving to; a fresh copy of the same song (resync) still is.
        const auto reason = session.getLastReplaceReason();
        if (reason == "join" || reason == "newSong" || reason == "own")
            templateLyricsKey.clear();

        if (! expectingOwnSong && (reason == "join" || reason == "newSong" || reason == "own"))
        {
            currentFile = juce::File();
            savedHash = lastAutosaveHash = currentHash();
            dirty = false;
        }

        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (safe != nullptr)
                safe->updateRecoveryProject();
        });
        triggerAsyncUpdate();
    };

    fileButton.setTooltip (TRANS ("New, open and save songs (Ctrl+N / Ctrl+O / Ctrl+S)"));
    fileButton.onClick = [this] { showFileMenu(); };

    playButton.onClick = [this]
    {
        if (auto* edit = state.getEdit())
        {
            const bool play = ! edit->getTransport().isPlaying();

            if (play && ! session.isSongMode())
                session.setPlayingPattern (state.getPattern()[song::ids::sid].toString());

            // Play starts from the green marker (piano roll in PAT mode, playlist in SONG mode);
            // Stop returns to it, like FL.
            session.setPlaying (play, state.beatsToSeconds (state.getPlayStartBeat()));
        }

        refresh();
    };

    recordButton.setTooltip (TRANS ("Record (R): records every armed mixer insert from the song start marker (or the punch range). Press Stop or Space to finish. Right-click: recording options (count-in, punch in/out, disarm all...)"));

    clickButton.setClickingTogglesState (false);
    clickButton.setTooltip (TRANS ("Metronome on/off (only you hear it). Right-click: count-in before recording"));
    clickButton.onClick = [this]
    {
        if (clickButton.wasRightClick())
        {
            showRecordOptionsMenu (&clickButton);
            return;
        }

        session.setMetronome (! session.isMetronomeOn());
        settings()->setValue ("metronome", session.isMetronomeOn());
        refresh();
    };
    recordButton.onClick = [this]
    {
        if (recordButton.wasRightClick())
        {
            showRecordOptionsMenu (&recordButton);
            return;
        }

        if (session.isRecording())
        {
            if (! session.getRecorder().quickPunchOut())
                session.setPlaying (false, state.beatsToSeconds (state.songStartBeat));
            refresh();
            return;
        }

        if (audioSettingsDialog != nullptr)
        {
            if (audioSettingsDialog->isVisible())
            {
                appendLog (TRANS ("Close Audio settings before recording"));
                return;
            }

            audioSettingsDialog.reset();
            // Apply the last device change before the new take uses the inputs.
            auto& devices = engine.getDeviceManager();
            devices.deviceManager.dispatchPendingMessages();
            devices.dispatchPendingUpdates();

            if (auto* edit = session.getEdit())
                edit->dispatchPendingUpdatesSynchronously();
        }

        if (session.getRecorder().getNumArmed() == 0)
            showRecordSetupMenu();
        else if (session.startRecording (state.beatsToSeconds (state.songStartBeat)))
        {
            const auto& punch = session.getRecorder().getPunch();
            const double barBeats = state.getBeatsPerBar();
            auto bar = [barBeats] (double beat) { return juce::String (beat / barBeats + 1.0, std::abs (std::fmod (beat, barBeats)) < 0.001 ? 0 : 2); };

            if (session.getRecorder().isQuickPunchEnabled())
                appendLog (TRANS ("QuickPunch: press Record again to finish the take and keep playing."));
            else if (session.getRecorder().isLoopEnabled())
                appendLog (TRANS ("Recording loop takes. Press Stop to keep the last partial pass."));
            else if (punch.isActive())
                appendLog (TRANS ("Punch recording bars {FROM} to {TO}: the song plays from bar {START}; recording stops by itself at the punch-out")
                             .replace ("{FROM}", bar (punch.inBeat)).replace ("{TO}", bar (punch.outBeat))
                             .replace ("{START}", bar (juce::jmax (0.0, punch.inBeat - barBeats * punch.preRollBars))));
            else
                appendLog (TRANS ("Recording... press Stop or Space to finish"));
        }

        refresh();
    };

    const auto tabColour = theme::colours::wellAlt;
    bottomTabs.addTab (TRANS ("Piano roll"), tabColour, &pianoRoll, false);
    bottomTabs.addTab (TRANS ("Mixer"), tabColour, &mixer, false);
    bottomTabs.addTab (TRANS ("Automation"), tabColour, &automationEditor, false);

    state.createAutomation = [this] (const juce::String& pluginID, const juce::String& paramID) { createAutomation (pluginID, paramID); };
    state.onAutomationSelected = [this]
    {
        bottomTabs.setCurrentTabIndex (2);
        refresh();
    };
    tabWatcher.onChange = [this] { updateWindowButtons(); };
    bottomTabs.getTabbedButtonBar().addChangeListener (&tabWatcher);
    bottomTabs.setTabBarDepth (32);
    bottomTabs.setOutline (0);
    bottomTabs.setIndent (0);

    // The mixer, piano roll and channel rack can each have a window of their own
    // (e.g. full screen on a second monitor); the playlist and the piano roll can
    // also fill the main window.
    for (int i = 0; i < numPanels; ++i)
        placeholders[i] = std::make_unique<PanelPlaceholder> (*this, (Panel) i);

    mixer.onDetachToggle    = [this] { showPlacementMenu (Panel::mixer); };
    mixer.onFullScreenToggle = [this] { togglePanelFullScreen (Panel::mixer); };
    pianoRoll.onDetachToggle = [this] { showPlacementMenu (Panel::pianoRoll); };
    pianoRoll.onFullScreenToggle = [this] { togglePanelFullScreen (Panel::pianoRoll); };
    rack.onDetachToggle     = [this] { showPlacementMenu (Panel::rack); };
    rack.onFullScreenToggle = [this] { togglePanelFullScreen (Panel::rack); };
    rack.onOpenPianoRoll = [this] (const juce::String& channelID)
    {
        // That channel's notes in the pattern you're viewing, with the piano roll full
        // screen: filling the main window, or its own window if it has one. Esc goes back.
        state.selectedChannel = channelID;
        state.placeAudioChannel = {};

        if (state.onSelectionChanged)
            state.onSelectionChanged();

        showPianoRollFullScreen();
    };
    playlist.onFullScreenToggle = [this]
    {
        setMaximised (maximised == Maximised::playlist ? Maximised::none : Maximised::playlist);
    };

    // The playlist's track height is remembered (this PC only).
    playlist.setLaneHeight (prefs->getIntValue ("playlistTrackHeight", Playlist::normalLaneHeight));
    playlist.onLaneHeightChanged = [this] { settings()->setValue ("playlistTrackHeight", Playlist::laneHeight); };

    // The scale helper is remembered (this PC only).
    state.scaleSnap = prefs->getBoolValue ("scaleSnap", false);
    state.scaleKey = juce::jlimit (0, 11, prefs->getIntValue ("scaleKey", 0));
    state.scaleType = prefs->getIntValue ("scaleType", 1);
    state.pianoSnapBeats = juce::jlimit (EditorState::snapBar, 4.0, prefs->getDoubleValue ("pianoSnap", song::stepBeats));

    if (state.pianoSnapBeats >= 4.0 - 1.0e-9)
        state.pianoSnapBeats = EditorState::snapBar;   // "Bar" (saved as 4 beats before 1.8)

    // Automatic backups (Settings): how often; old ones of never-saved songs go (in the background).
    backupMinutes = juce::jlimit (0, 10, prefs->getIntValue ("backupMinutes", 2));
    theme::setAnimations (prefs->getBoolValue ("animations", true));   // (Settings: the short fades of menus and buttons)
    Playlist::follow = (Playlist::Follow) juce::jlimit (0, 2, prefs->getIntValue ("playlistFollow", (int) Playlist::Follow::smooth));
    if (! recovery::hasPending())
        juce::Thread::launch ([] { backups::pruneOldUnsaved(); });

    state.ghostNotes = prefs->getBoolValue ("ghostNotes", true);
    state.laneProperty = (song::NoteProperty) juce::jlimit (0, 3, prefs->getIntValue ("noteLane", 0));
    pianoRoll.refreshTools();

    pianoRoll.onScaleChanged = [this]
    {
        settings()->setValue ("ghostNotes", state.ghostNotes);
        settings()->setValue ("noteLane", (int) state.laneProperty);
        settings()->setValue ("pianoSnap", state.pianoSnapBeats);
        settings()->setValue ("scaleSnap", state.scaleSnap);
        settings()->setValue ("scaleKey", state.scaleKey);
        settings()->setValue ("scaleType", state.scaleType);
    };

    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
    {
        if (safe == nullptr)
            return;

        // Where each panel was (1.11: the rack and the piano roll float by default, like FL;
        // a window of its own from 1.10 and before stays one).
        for (int i = 0; i < numPanels; ++i)
        {
            const auto p = (Panel) i;
            auto* prefs = safe->settings();
            const auto key = panelKey (p) + "Placement";
            const auto placement = prefs->containsKey (key) ? (Placement) juce::jlimit (0, 2, prefs->getIntValue (key))
                                 : prefs->getBoolValue (panelKey (p) + "Detached", false) ? Placement::window
                                 : p == Panel::mixer ? Placement::docked : Placement::floating;

            safe->setPanelPlacement (p, placement);

            if (placement == Placement::floating)
                safe->setFloatShown (p, prefs->getBoolValue (panelKey (p) + "FloatShown", p == Panel::rack));
        }
    });

    // Panels: playlist, divider, rack, divider, piano roll / mixer tabs (sizes are proportions or pixels).
    panelLayout.setItemLayout (0, 110, -0.7, -0.30);
    panelLayout.setItemLayout (1, 6, 6, 6);
    panelLayout.setItemLayout (2, 110, -0.6, -0.31);
    panelLayout.setItemLayout (3, 6, 6, 6);
    panelLayout.setItemLayout (4, 120, -0.8, -0.39);

    panelLayoutNoRack.setItemLayout (0, 110, -0.8, -0.45);
    panelLayoutNoRack.setItemLayout (1, 6, 6, 6);
    panelLayoutNoRack.setItemLayout (2, 50, 50, 50);
    panelLayoutNoRack.setItemLayout (3, 120, -0.85, -0.55);

    panelLayoutRackFloating.setItemLayout (0, 110, -0.85, -0.6);
    panelLayoutRackFloating.setItemLayout (1, 6, 6, 6);
    panelLayoutRackFloating.setItemLayout (2, 120, -0.85, -0.4);

    for (auto* b : { &patModeButton, &songModeButton })
    {
        b->setClickingTogglesState (false);
        theme::setStyle (*b, "toggle");
    }

    patModeButton.setButtonText (TRANS ("PAT"));
    songModeButton.setButtonText (TRANS ("SONG"));
    patModeButton.setConnectedEdges (juce::Button::ConnectedOnRight);
    songModeButton.setConnectedEdges (juce::Button::ConnectedOnLeft);

    patModeButton.setTooltip (TRANS ("Pattern mode: Play loops the pattern you are editing"));
    songModeButton.setTooltip (TRANS ("Song mode: Play plays the playlist"));
    patModeButton.onClick = [this] { session.setSongMode (false); refresh(); };
    songModeButton.onClick = [this] { session.setSongMode (true); refresh(); };

    // Share: everyone (except people in Focus) hears your playback. Focus: nobody's share pulls you in.
    for (auto* b : { &shareButton, &focusButton })
        b->setClickingTogglesState (false);

    // Listen (2.0): everyone's playback is shared in a session; listening along with someone
    // is your choice. The button lists the others; while you listen it takes you back.
    shareButton.onClick = [this]
    {
        if (session.isFollowingShare())
        {
            session.leaveShare();
            refresh();
            return;
        }

        juce::PopupMenu m;
        juce::StringArray ids;

        for (auto& p : session.getPeople())
        {
            if (p.isMe)
                continue;

            ids.add (p.id);
            const auto busy = p.recording ? "  (" + TRANS ("recording") + ")" : juce::String();
            m.addColouredItem (ids.size(), (session.canResumeListen (p.id) ? TRANS ("Resume listening to {NAME}") : TRANS ("Listen along with {NAME}")).replace ("{NAME}", p.name) + busy, p.colour);
        }

        if (ids.isEmpty())
            m.addItem (-1, TRANS ("(nobody else is here yet)"), false);

        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (shareButton),
                         [safe = juce::Component::SafePointer<MainComponent> (this), ids] (int r)
        {
            if (safe == nullptr || r <= 0 || r > ids.size())
                return;

            const auto error = safe->session.joinShare (ids[r - 1]);

            if (error.isNotEmpty())
                safe->appendLog (TRANS (error));

            safe->refresh();
        });
    };

    focusButton.setButtonText (TRANS ("Focus"));
    focusButton.setTooltip (TRANS ("Focus: when someone shares their playback, you keep working on your own and aren't pulled in"));
    focusButton.onClick = [this] { session.setFocus (! session.isFocus()); refresh(); };

    undoButton.onClick = [this] { undo (false); };
    redoButton.onClick = [this] { undo (true); };
    undoButton.setTooltip (TRANS ("Undo your last change (Ctrl+Z)"));
    redoButton.setTooltip (TRANS ("Redo (Ctrl+Y)"));

    setWantsKeyboardFocus (true);

    // Space (and the other shortcuts) work while a plugin's window has the keyboard.
    pluginwindows::beforeExternalEditor = [this] (te::Edit& edit)
    {
        if (&edit == session.getEdit())
            checkpoint();
    };
    pluginwindows::forwardKey = [this] (const juce::KeyPress& key) { return keyPressed (key); };

    // Two copies on one PC (testing alone) each get their own folder of audio
    // files, so the second copy really receives files like a second PC would.
    {
        for (int i = 1; i <= 8; ++i)
        {
            auto lock = std::make_unique<juce::InterProcessLock> ("COTOSTUDIO-assets-" + juce::String (i));

            if (lock->enter (0))
            {
                assetFolderLock = std::move (lock);
                auto folder = appdata::audioCacheFolder (i);
                session.setAssetFolder (folder);

                if (i > 1)
                    appendLog ("Copy " + juce::String (i) + " running on this PC: its audio files are kept apart in "
                                + folder.getFullPathName() + ", like a separate PC");
                break;
            }
        }
    }

    session.createLocalEdit();

    // Recording: your inputs (which input feeds which insert, armed or not), monitoring
    // and punch settings are remembered on this PC.
    {
        auto& rec = session.getRecorder();
        rec.setMonitoring (prefs->getBoolValue ("monitorInputs", true));
        rec.restoreChoices (lastRecordChoices = prefs->getValue ("recordInputs"));
        lastRecordChoices = rec.saveChoices();
        Recorder::Punch punch;
        punch.preRollBars = prefs->getIntValue ("punchPreRoll", 1);
        rec.setPunch (punch);
    }

    playlist.previewTake = [safe = juce::Component::SafePointer<MainComponent> (this)] (juce::File file, double start, double length)
    {
        if (safe == nullptr)
            return;
        if (length <= 0.0)
            safe->previewer.stop();
        else if (! safe->previewer.playRange (file, start, length))
            safe->appendLog (TRANS ("Cannot preview this take."));
    };
    playlist.onPunchChanged = [this] { refresh(); };

    // Developer option for screenshots: SyncTest --demo-mixer
    if (juce::JUCEApplication::getCommandLineParameterArray().contains ("--demo-mixer"))
    {
        auto& edit = *session.getEdit();

        if (auto* ins = song::addInsert (edit, "Drums"))
        {
            for (auto* name : { "Kick", "Clap" })
                for (auto* t : song::getChannels (edit))
                    if (t->getName() == name)
                        song::setRoute (edit, *t, ins->itemID.toString());

            song::putEffect (edit, ins, song::createEffect (edit, te::CompressorPlugin::xmlTypeName, nullptr), -1);
            song::putEffect (edit, ins, song::createEffect (edit, te::EqualiserPlugin::xmlTypeName, nullptr), -1);
            state.selectedInsert = ins->itemID.toString();
        }

        song::addInsert (edit, "Vocals");
        bottomTabs.setCurrentTabIndex (1);
    }

    // Developer options for screenshots and measurements: --demo-song[=<audio file>], --demo-play
    for (auto& a : juce::JUCEApplication::getCommandLineParameterArray())
        if (a == "--demo-song" || a.startsWith ("--demo-song="))
        {
            demosong::fill (session, juce::File::getCurrentWorkingDirectory().getChildFile (a.fromFirstOccurrenceOf ("=", false, false).unquoted()));
            session.setSongMode (true);
        }
        else if (a == "--demo-play")
            juce::Timer::callAfterDelay (3000, [safe = juce::Component::SafePointer<MainComponent> (this)]
            {
                if (safe != nullptr)
                    safe->playButton.onClick();
            });

    // Developer option for screenshots: SyncTest --demo-audio=<file>
    // (one real audio clip, plus one whose file "hasn't arrived yet").
    for (auto& a : juce::JUCEApplication::getCommandLineParameterArray())
    {
        if (! a.startsWith ("--demo-audio="))
            continue;

        auto& edit = *session.getEdit();
        const juce::File file (a.fromFirstOccurrenceOf ("=", false, false).unquoted());
        auto r = session.getAssetStore().importAudioFile (file);

        if (r.ok())
        {
            auto clip = song::addImportedAudio (edit, r, file.getFileName(), 1, 4.0);
            state.selectedChannel = clip[song::ids::ch].toString();
        }

        AssetStore::ImportResult missing;
        missing.hash = "00000000000000000000000000000000";
        missing.lengthSeconds = 6.0;
        song::addImportedAudio (edit, missing, "friend-vocal.wav", 2, 8.0);
        session.setSongMode (true);
    }

    appendLog ("COTOSTUDIO " + juce::JUCEApplication::getInstance()->getApplicationVersion() + " - "
                + TRANS ("first time? Settings (the gear) > Find my plugins, so your VST3 and VST2 plugins can be used"));
    setSize (1600, 940);
    refreshLater.callback = [this] { refresh (true); };
    updateRecoveryProject();
    startTimerHz (5);
}

MainComponent::~MainComponent()
{
   #if JUCE_LINUX
    pluginScannerDialog.reset();
    pluginScanner.reset();
   #endif
    pluginwindows::forwardKey = nullptr;
    pluginwindows::beforeExternalEditor = nullptr;
    bottomTabs.getTabbedButtonBar().removeChangeListener (&tabWatcher);
    stopTimer();
    refreshLater.stopTimer();
    refreshLater.callback = nullptr;
    saveSoundsState();
    settings()->setValue ("recordInputs", session.getRecorder().saveChoices());

    for (auto& w : panelWindows)
        w.reset();

    for (auto& f : floaters)
        f.reset();

    logWindow.reset();   // shows logView, which goes first otherwise
    settings()->setValue ("previewVolume", (double) previewer.getGain());
    session.clearCallbacks();   // the session goes after the window's parts: it must not call into them
    unwatchEdit();
}

void MainComponent::appendLog (const juce::String& s)
{
    // A long session (or a chatty connection) can't make the log grow for ever.
    if (logView.getTotalNumChars() > 200000)
        logView.setText (logView.getText().substring (100000).fromFirstOccurrenceOf ("\n", false, false), false);

    logView.moveCaretToEnd();
    logView.insertTextAtCaret (juce::Time::getCurrentTime().toString (false, true, true, true) + "  " + s + "\n");
    statusBar.setMessage (s);
   #if COTOSTUDIO_EXPERIMENTAL
    juce::Logger::writeToLog (s);
   #endif
}

void MainComponent::watchEdit()
{
    if (auto* edit = session.getEdit())
    {
        watchedState = edit->state;
        watchedState.addListener (this);
    }
}

void MainComponent::unwatchEdit()
{
    watchedState.removeListener (this);
    watchedState = {};
}

//==============================================================================
void MainComponent::selectPattern (const juce::String& sid)
{
    state.viewPattern (sid);   // (on the instrument last edited in it; the playlist places this pattern again)

    // FL pattern mode: while playing, switching pattern switches what plays (for everyone).
    if (auto* edit = state.getEdit())
        if (edit->getTransport().isPlaying() && ! session.isSongMode())
            session.setPlayingPattern (sid);

    refresh();
}

void MainComponent::refreshPatternControls()
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    auto patterns = song::getPatterns (*edit);
    auto viewed = state.getPattern();

    patternBox.clear (juce::dontSendNotification);

    for (int i = 0; i < patterns.size(); ++i)
        patternBox.addItem (patterns[i][song::ids::name].toString(), i + 1);

    patternBox.setSelectedItemIndex (patterns.indexOf (viewed), juce::dontSendNotification);
    lengthBox.setSelectedId (song::getBars (viewed), juce::dontSendNotification);

    const bool playing = edit->getTransport().isPlaying();
    auto playingPattern = song::findPattern (*edit, session.getPlayingPattern());
    const auto what = session.isSongMode() ? TRANS ("Song") : playingPattern[song::ids::name].toString();
    const auto whose = session.isFollowingShare() ? session.getShareOwnerName() + ": " : juce::String();
    statusBar.setPlaying (playing ? juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xb6 ")) + whose + what
                                      + (session.isSharing() ? "  (" + TRANS ("shared") + ")" : juce::String())
                                  : juce::String());

    patModeButton.setToggleState (! session.isSongMode(), juce::dontSendNotification);
    songModeButton.setToggleState (session.isSongMode(), juce::dontSendNotification);
}

void MainComponent::handleAsyncUpdate()
{
    const double since = juce::Time::getMillisecondCounterHiRes() - lastRefreshMs;

    if (since >= minRefreshGapMs)
        refresh (true);
    else if (! refreshLater.isTimerRunning())
        refreshLater.startTimer (juce::jmax (1, (int) std::ceil (minRefreshGapMs - since)));
}

void MainComponent::refresh (bool allowClipChanges)
{
    lastRefreshMs = juce::Time::getMillisecondCounterHiRes();
    refreshLater.stopTimer();
    cancelPendingUpdate();   // (this is the refresh it was waiting for)

    using Mode = collab::Session::Mode;
    auto mode = session.getMode();

    sessionPill.repaint();
    lcd.refresh();

    if (auto* edit = session.getEdit())
    {
        theme::setIcon (playButton, edit->getTransport().isPlaying() ? theme::Icon::stop : theme::Icon::play);

        const bool recording = session.isRecording();
        recordButton.setToggleState (recording, juce::dontSendNotification);   // red while recording

        refreshTempo();
        timeSigButton.setButtonText (song::getTimeSignature (*edit).toString());

        undoButton.setEnabled (edit->getUndoManager().canUndo());
        redoButton.setEnabled (edit->getUndoManager().canRedo());
    }

    // Sharing / Focus
    {
        const bool inSession = mode == Mode::hosting || mode == Mode::joined;
        const auto owner = session.getShareOwnerName().substring (0, 14);
        juce::Colour on = accent;

        if (session.isFollowingShare())
        {
            on = session.getShareOwnerColour();
            shareButton.setButtonText (TRANS ("With") + " " + owner);
            shareButton.setTooltip (TRANS ("{NAME} controls the playback. Click to leave (you go back to where you were; the others keep listening)")
                                      .replace ("{NAME}", session.getShareOwnerName()));
        }
        else
        {
            shareButton.setButtonText (TRANS ("Listen"));
            shareButton.setTooltip (inSession ? TRANS ("Everyone's playback is shared in a session. Click to listen along with someone: you hear what they play, in sync, and they control it")
                                              : TRANS ("Listen along with someone's playback (in a session)"));
        }

        shareButton.setColour (juce::TextButton::buttonOnColourId, on);
        shareButton.setColour (juce::TextButton::textColourOnId, theme::colours::accentText);
        shareButton.setToggleState (session.isFollowingShare(), juce::dontSendNotification);
        shareButton.setEnabled (inSession);
        clickButton.setToggleState (session.isMetronomeOn(), juce::dontSendNotification);
        clickButton.setButtonText (session.getCountInBars() > 0 ? TRANS ("Click") + " +" + juce::String (session.getCountInBars())
                                                                : TRANS ("Click"));

        // Following someone's share: only they control playback.
        const bool control = session.canControlPlayback();

        for (auto* b : std::initializer_list<juce::Button*> { &playButton, &recordButton, &patModeButton, &songModeButton })
            b->setEnabled (control);

        if (! session.isFollowingShare() && patternOffer != nullptr)
            patternOffer->exitModalState (0);   // the share is over: the question is moot
    }

    refreshPatternControls();
    session.setViewingPattern (state.getPattern()[song::ids::sid].toString());   // the others see where you are
    updateTitle();
    browser.refresh();
    playlist.refresh (allowClipChanges);
    rack.refreshWhenShown();
    pianoRoll.refreshWhenShown();
    mixer.refreshWhenShown();
    automationEditor.refresh();
}

void MainComponent::undo (bool redo)
{
    if (auto* edit = state.getEdit())
    {
        if (redo)
            edit->redo();
        else
            edit->undo();
    }

    refresh (true);
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
   #if JUCE_LINUX
    // On Linux the built-in file chooser can be drawn inside this window: while it
    // is open, keys belong to it and must not reach the app's shortcuts behind it.
    if (auto* modal = dynamic_cast<juce::FileChooserDialogBox*> (juce::Component::getCurrentlyModalComponent()))
        if (isParentOf (modal))
            return false;
   #endif

    if (lyrics && lyrics->hasKeyboardFocus (true) && dynamic_cast<juce::TextEditor*> (getCurrentlyFocusedComponent()))
        return false;
    const auto cmd = juce::ModifierKeys::commandModifier;

    if (key == juce::KeyPress ('p', cmd | juce::ModifierKeys::shiftModifier, 0))
    {
        if (dynamic_cast<juce::TextEditor*> (getCurrentlyFocusedComponent()) != nullptr
            || getCurrentlyModalComponent() != nullptr)
            return false;
        showActions();
        return true;
    }
    if (key == juce::KeyPress ('z', cmd, 0))                                        { undo (false); return true; }
    if (key == juce::KeyPress ('s', cmd, 0))                                        { saveSong (false); return true; }
    if (key == juce::KeyPress ('s', cmd | juce::ModifierKeys::shiftModifier, 0))     { saveSong (true); return true; }
    if (key == juce::KeyPress ('o', cmd, 0))                                        { openSong(); return true; }
    if (key == juce::KeyPress ('n', cmd, 0))                                        { newSong(); return true; }
    if (key == juce::KeyPress ('r', cmd, 0))                                        { showExportDialog(); return true; }
    if (key == juce::KeyPress ('y', cmd, 0)
         || key == juce::KeyPress ('z', cmd | juce::ModifierKeys::shiftModifier, 0)) { undo (true); return true; }
    if ((key == juce::KeyPress::spaceKey || key == juce::KeyPress ('r')) && ! session.canControlPlayback())
    {
        appendLog (TRANS ("{NAME} controls the playback right now (click 'With {NAME}' to leave and play on your own)")
                     .replace ("{NAME}", session.getShareOwnerName()));
        return true;
    }

    if (key == juce::KeyPress::spaceKey)                                            { playButton.triggerClick(); return true; }
    if (key == juce::KeyPress ('r'))                                                { recordButton.triggerClick(); return true; }
    if (key == juce::KeyPress::tabKey)                                              { toggleInstrumentWindow(); return true; }
    if (key == juce::KeyPress::F6Key)                                               { toggleRack(); return true; }
    if (key == juce::KeyPress::F7Key)                                               { isFloating (Panel::pianoRoll) ? toggleFloat (Panel::pianoRoll) : showPanel (Panel::pianoRoll); return true; }
    if (key == juce::KeyPress::F9Key)                                               { isFloating (Panel::mixer) ? toggleFloat (Panel::mixer) : showMixer(); return true; }
    if (key == juce::KeyPress::escapeKey)
        for (int i = getNumChildComponents(); --i >= 0;)
            if (auto* f = dynamic_cast<FloatingPanel*> (getChildComponent (i)); f != nullptr && f->isVisible() && f->isMaximised())
            {
                f->toggleMaximised();
                return true;
            }

    if (key == juce::KeyPress::escapeKey && maximised != Maximised::none)           { setMaximised (Maximised::none); return true; }
    if (key == juce::KeyPress (juce::KeyPress::F8Key, juce::ModifierKeys::altModifier, 0)) { setSoundsVisible (! soundsVisible); return true; }
    if (key == juce::KeyPress::F8Key)                                               { setBrowserVisible (! browserShown()); return true; }

    return false;
}

void MainComponent::showPatternMenu()
{
    auto* edit = state.getEdit();
    auto pattern = state.getPattern();

    if (edit == nullptr || ! pattern.isValid())
        return;

    juce::PopupMenu m;
    m.addItem (1, TRANS ("Rename..."));
    m.addItem (2, TRANS ("Clone"));
    m.addItem (4, TRANS ("Split by channel"), song::getPatternChannels (*edit, pattern).size() >= 2);
    m.addItem (3, TRANS ("Delete"), song::getPatterns (*edit).size() > 1);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (patternMenuButton), [this, pattern] (int r)
    {
        auto* e = state.getEdit();

        if (e == nullptr || r == 0 || ! pattern.getParent().isValid())
            return;

        if (r == 1)
        {
            auto* w = new juce::AlertWindow (TRANS ("Rename pattern"), {}, juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
            w->addTextEditor ("name", pattern[song::ids::name].toString());
            w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
            w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
            w->enterModalState (true, juce::ModalCallbackFunction::create ([this, pattern, w] (int res) mutable
            {
                if (res == 1 && state.getEdit() != nullptr && pattern.getParent().isValid())
                {
                    state.beginAction();
                    pattern.setProperty (song::ids::name, w->getTextEditorContents ("name").trim().substring (0, 40),
                                         &state.getEdit()->getUndoManager());
                }
            }), true);
        }
        else if (r == 2)
        {
            state.beginAction();
            auto copy = song::clonePattern (*e, pattern);
            selectPattern (copy[song::ids::sid].toString());
        }
        else if (r == 4)
        {
            state.beginAction();
            auto parts = song::splitPatternByChannel (*e, pattern);

            if (! parts.isEmpty())
                selectPattern (parts[0][song::ids::sid].toString());
        }
        else if (r == 3)
        {
            state.beginAction();
            song::removePattern (*e, pattern);
            state.viewedPattern = {};
            refresh();
        }
    });
}

void MainComponent::saveSoundsState()
{
    const auto now = sounds.getState();

    if (now != lastSoundsState)
    {
        lastSoundsState = now;
        settings()->setValue ("soundsState", now);
    }
}

juce::Component& MainComponent::panelComponent (Panel p)
{
    switch (p)
    {
        case Panel::pianoRoll:  return pianoRoll;
        case Panel::rack:       return rack;
        case Panel::mixer:      break;
    }

    return mixer;
}

juce::String MainComponent::panelName (Panel p) const
{
    return p == Panel::pianoRoll ? TRANS ("Piano roll") : p == Panel::rack ? TRANS ("Channel rack") : TRANS ("Mixer");
}

juce::String MainComponent::panelKey (Panel p)
{
    return p == Panel::pianoRoll ? "pianoRoll" : p == Panel::rack ? "rack" : "mixer";
}

void MainComponent::toggleInstrumentWindow()
{
    // Tab (like FL): the plugin window of the instrument you're working with comes back,
    // to tweak it or pick another sound; Tab in a plugin window closes it. (Later: the key
    // may come from inside that window, which mustn't be deleted under its own feet.)
    if (auto* w = dynamic_cast<PluginEditorWindow*> (juce::TopLevelWindow::getActiveTopLevelWindow()))
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<PluginEditorWindow> (w)]
        {
            if (safe != nullptr)
                safe->closeButtonPressed();
        });
        return;
    }

    auto* channel = state.getSelectedChannel();
    auto* instrument = channel != nullptr ? song::getInstrument (*channel) : nullptr;

    if (instrument == nullptr || instrument->windowState == nullptr)
        return;

    auto& ws = *instrument->windowState;

    if (ws.isWindowShowing() && ws.pluginWindow != nullptr)
        ws.pluginWindow->toFront (true);
    else
        ws.showWindowExplicitly();
}

void MainComponent::showPanel (Panel p)
{
    if (auto& w = panelWindows[(int) p])
    {
        w->toFront (true);
        return;
    }

    if (isFloating (p))
    {
        setFloatShown (p, true);
        return;
    }

    if (p == Panel::pianoRoll)  bottomTabs.setCurrentTabIndex (0);
    if (p == Panel::mixer)      bottomTabs.setCurrentTabIndex (1);

    // A panel hidden by the other one filling the window comes back.
    if ((p == Panel::rack && maximised != Maximised::none)
         || (p != Panel::rack && maximised == Maximised::playlist))
        setMaximised (Maximised::none);
}

void MainComponent::toggleRack()
{
    if (isFloating (Panel::rack))
    {
        toggleFloat (Panel::rack);
        return;
    }

    // With the piano roll filling the window, the rack comes in above it (and goes again),
    // like FL's channel rack window over the piano roll. Otherwise: show it.
    if (maximised == Maximised::pianoRoll && ! isDetached (Panel::rack))
    {
        rackOverPianoRoll = ! rackOverPianoRoll;
        resized();
        return;
    }

    showPanel (Panel::rack);
}

void MainComponent::updateWindowButtons()
{
    const int tab = bottomTabs.getCurrentTabIndex();
    const bool dockShown = maximised != Maximised::playlist;

    playlistWindowButton.setToggleState (maximised != Maximised::pianoRoll, juce::dontSendNotification);
    rackWindowButton.setToggleState (isFloating (Panel::rack) ? isFloatShown (Panel::rack)
                                     : isDetached (Panel::rack) || (maximised == Maximised::none) || (maximised == Maximised::pianoRoll && rackOverPianoRoll),
                                     juce::dontSendNotification);
    pianoWindowButton.setToggleState (isFloating (Panel::pianoRoll) ? isFloatShown (Panel::pianoRoll)
                                      : isDetached (Panel::pianoRoll) || (dockShown && tab == 0), juce::dontSendNotification);
    mixerWindowButton.setToggleState (isFloating (Panel::mixer) ? isFloatShown (Panel::mixer)
                                      : isDetached (Panel::mixer) || (dockShown && tab == 1), juce::dontSendNotification);
}

MainComponent::Placement MainComponent::getPlacement (Panel p) const
{
    return isDetached (p) ? Placement::window : isFloating (p) ? Placement::floating : Placement::docked;
}

bool MainComponent::isFloatShown (Panel p) const
{
    auto& f = floaters[(int) p];
    return f != nullptr && f->isVisible();
}

void MainComponent::setPanelPlacement (Panel p, Placement placement)
{
    const int i = (int) p;
    const auto was = getPlacement (p);

    if (placement == was)
        return;

    if (placement != Placement::docked && p == Panel::pianoRoll && maximised == Maximised::pianoRoll)
        setMaximised (Maximised::none);

    // The panel's tab (piano roll 0, mixer 1) keeps its place, showing a note while it's out.
    const int tab = p == Panel::pianoRoll ? 0 : p == Panel::mixer ? 1 : -1;
    const auto colour = tab >= 0 ? bottomTabs.getTabBackgroundColour (tab) : juce::Colour();
    const bool wasCurrent = tab >= 0 && bottomTabs.getCurrentTabIndex() == tab;

    // 1. Out of where it was.
    panelWindows[i].reset();
    floaters[i].reset();

    if (was == Placement::docked && tab >= 0)
    {
        bottomTabs.removeTab (tab);
        bottomTabs.addTab (panelName (p), colour, placeholders[i].get(), false, tab);

        // Its tab was showing: show the next tab that still has its panel (not just the note).
        if (wasCurrent)
            bottomTabs.setCurrentTabIndex (placement == Placement::window ? tab
                                           : tab == 0 && isDocked (Panel::mixer) ? 1 : tab == 1 && isDocked (Panel::pianoRoll) ? 0 : 2);
    }

    // 2. Into its new place.
    if (placement == Placement::window)
    {
        panelWindows[i] = std::make_unique<PanelWindow> (*this, p);
        appendLog (TRANS ("{PANEL} has its own window now: move it to your other screen").replace ("{PANEL}", panelName (p))
                     + (p == Panel::rack ? " (F6)" : p == Panel::pianoRoll ? " (F7)" : " (F9)"));
    }
    else if (placement == Placement::floating)
    {
        floaters[i] = std::make_unique<FloatingPanel> (*this, p);
        addChildComponent (*floaters[i]);

        // First time: the rack in the upper part, the piano roll below it, the mixer at the bottom.
        auto a = floatArea.isEmpty() ? getLocalBounds().withTrimmedTop (topBarHeight) : floatArea;
        const auto fallback = p == Panel::rack      ? juce::Rectangle<int> (a.getX() + a.getWidth() / 5, a.getY() + 30, juce::jmin (980, a.getWidth() - 40), juce::jmin (440, a.getHeight() / 2))
                            : p == Panel::pianoRoll ? juce::Rectangle<int> (a.getX() + a.getWidth() / 8, a.getY() + a.getHeight() / 4, juce::jmin (1200, a.getWidth() - 60), juce::jmin (600, a.getHeight() * 2 / 3))
                                                    : juce::Rectangle<int> (a.getX() + 40, a.getBottom() - juce::jmin (480, a.getHeight() / 2) - 20, juce::jmin (1300, a.getWidth() - 80), juce::jmin (480, a.getHeight() / 2));
        floaters[i]->restore (settings()->getValue (panelKey (p) + "Float"), fallback);
        floaters[i]->setVisible (true);
        floaters[i]->toFront (false);
    }
    else if (tab >= 0)
    {
        bottomTabs.removeTab (tab);
        bottomTabs.addTab (panelName (p), colour, &panelComponent (p), false, tab);
        bottomTabs.setCurrentTabIndex (tab);
    }
    else
    {
        addAndMakeVisible (rack);   // back in the main window
    }

    if (p == Panel::mixer)          mixer.setDetached (placement != Placement::docked);
    if (p == Panel::pianoRoll)      pianoRoll.setDetached (placement != Placement::docked);
    if (p == Panel::rack)           rack.setDetached (placement != Placement::docked);

    if (auto& ph = placeholders[i])
        ph->updateTexts();

    settings()->setValue (panelKey (p) + "Placement", (int) placement);
    settings()->setValue (panelKey (p) + "Detached", placement == Placement::window);   // (read by 1.10 and before)
    resized();
    updateFullScreenButtons();
}

void MainComponent::showPlacementMenu (Panel p)
{
    juce::PopupMenu m;
    const auto now = getPlacement (p);
    m.addSectionHeader (panelName (p));
    m.addItem (1, TRANS ("In the main window"), true, now == Placement::docked);
    m.addItem (2, TRANS ("Floating over it, moved freely (like FL)"), true, now == Placement::floating);
    m.addItem (3, TRANS ("In a window of its own (e.g. your second screen)"), true, now == Placement::window);

    m.showMenuAsync (juce::PopupMenu::Options(), [safe = juce::Component::SafePointer<MainComponent> (this), p] (int r)
    {
        if (safe != nullptr && r > 0)
            safe->setPanelPlacement (p, (Placement) (r - 1));
    });
}

void MainComponent::setFloatShown (Panel p, bool shown)
{
    if (auto& f = floaters[(int) p])
    {
        f->setVisible (shown);

        if (shown)
        {
            f->keepInside();
            f->toFront (false);
        }

        settings()->setValue (panelKey (p) + "FloatShown", shown);
        updateWindowButtons();
    }
}

void MainComponent::toggleFloat (Panel p)
{
    // Like FL's window buttons: shows it (on top), or hides it if it's already the one on top.
    auto& f = floaters[(int) p];

    if (f == nullptr)
        return;

    bool onTop = false;

    for (int i = getNumChildComponents(); --i >= 0;)
        if (auto* c = dynamic_cast<FloatingPanel*> (getChildComponent (i)); c != nullptr && c->isVisible())
        {
            onTop = c == f.get();
            break;
        }

    setFloatShown (p, ! (f->isVisible() && onTop));
}

void MainComponent::togglePanelFullScreen (Panel p)
{
    if (auto& f = floaters[(int) p])
    {
        f->toggleMaximised();
        f->toFront (false);
    }
    else if (auto& w = panelWindows[(int) p])
    {
        w->setFullScreen (! w->isFullScreen());
        w->toFront (true);
    }
    else if (p == Panel::pianoRoll)
    {
        setMaximised (maximised == Maximised::pianoRoll ? Maximised::none : Maximised::pianoRoll);
    }

    updateFullScreenButtons();
}

void MainComponent::showPianoRollFullScreen()
{
    if (auto& w = panelWindows[(int) Panel::pianoRoll])
    {
        w->setFullScreen (true);
        w->toFront (true);
    }
    else if (auto& f = floaters[(int) Panel::pianoRoll])
    {
        setFloatShown (Panel::pianoRoll, true);

        if (! f->isMaximised())
            f->toggleMaximised();

        f->toFront (false);
        pianoRoll.focusNotes();
    }
    else
    {
        setMaximised (Maximised::pianoRoll);

        // The click came from a panel that is hidden now (rack menu, playlist): take the
        // keyboard back so Esc (leave full screen), Space and the other shortcuts work.
        grabKeyboardFocus();
        pianoRoll.focusNotes();   // (the notes pass Esc, Space... on to here)
    }

    updateFullScreenButtons();
}

void MainComponent::setMaximised (Maximised m)
{
    if (m == Maximised::pianoRoll && ! isDocked (Panel::pianoRoll))
        m = Maximised::none;

    maximised = m;

    if (m == Maximised::pianoRoll)
        bottomTabs.setCurrentTabIndex (0);

    resized();
    updateFullScreenButtons();
}

void MainComponent::updateFullScreenButtons()
{
    auto windowFull = [this] (Panel p) { auto& w = panelWindows[(int) p]; return w != nullptr && w->isFullScreen(); };

    auto floatFull = [this] (Panel p) { auto& f = floaters[(int) p]; return f != nullptr && f->isMaximised(); };

    playlist.setFullScreenState (maximised == Maximised::playlist);
    pianoRoll.setFullScreenState (isDetached (Panel::pianoRoll) ? windowFull (Panel::pianoRoll)
                                  : isFloating (Panel::pianoRoll) ? floatFull (Panel::pianoRoll) : maximised == Maximised::pianoRoll);
    rack.setFullScreenState (windowFull (Panel::rack) || floatFull (Panel::rack));
}

void MainComponent::setSoundsVisible (bool shouldBeVisible)
{
    soundsVisible = shouldBeVisible;
    settings()->setValue ("soundsVisible", soundsVisible);
    resized();
    updateRail();
}

void MainComponent::openSidePanel (int browserTab)
{
    const bool open = browserTab < 0 ? soundsVisible : browserShown() && browser.getTab() == browserTab;

    if (browserTab >= 0 && ! open)
        browser.showTab (browserTab);

    soundsVisible = browserTab < 0 && ! open;
    browserVisible = browserTab >= 0 && ! open;
    settings()->setValue ("soundsVisible", soundsVisible);
    settings()->setValue ("browserVisible", browserVisible);
    resized();
    updateRail();
}

void MainComponent::updateRail()
{
    if (! theme::isPrisma())
        return;

    const int tab = browserShown() ? browser.getTab() : -1;
    soundsButton.setToggleState (soundsVisible, juce::dontSendNotification);
    patternsRailButton.setToggleState (tab == Browser::patternsTab, juce::dontSendNotification);
    audioRailButton.setToggleState (tab == Browser::audioTab, juce::dontSendNotification);
    sessionRailButton.setToggleState (tab == Browser::sessionTab, juce::dontSendNotification);

    // Unread chat shows on the rail, as it did on the tab.
    const int unread = tab == Browser::sessionTab ? 0 : browser.getUnread();
    const auto word = unread > 0 ? TRANS ("Session") + " (" + juce::String (unread) + ")" : TRANS ("Session");

    if (sessionRailButton.getProperties().set ("rail", word))
        sessionRailButton.repaint();
}

void MainComponent::layoutRail (juce::Rectangle<int> r)
{
    const bool on = theme::isPrisma();

    for (auto* b : { &patternsRailButton, &audioRailButton, &sessionRailButton })
        b->setVisible (on);

    const std::pair<juce::TextButton*, juce::String> words[] {
        { &soundsButton, TRANS ("Sounds") }, { &patternsRailButton, TRANS ("Patterns") }, { &audioRailButton, TRANS ("Audio") },
        { &playlistWindowButton, "Playlist" }, { &rackWindowButton, TRANS ("Rack") }, { &pianoWindowButton, TRANS ("Piano") },
        { &mixerWindowButton, TRANS ("Mixer") }, { &settingsButton, TRANS ("Settings") } };

    for (auto& [button, word] : words)
    {
        if (on) button->getProperties().set ("rail", word);
        else    button->getProperties().remove ("rail");
    }

    if (! on)
    {
        sessionRailButton.getProperties().remove ("rail");
        return;
    }

    updateRail();
    r.removeFromTop (topBarHeight);     // the logo's corner (see resized)
    r.removeFromTop (4);
    r.removeFromBottom (4);

    // Shorter tiles in a low window, so that all nine always fit.
    const int tile = juce::jlimit (36, 52, (r.getHeight() - 16) / 9);

    for (auto* b : std::initializer_list<juce::Component*> { &soundsButton, &patternsRailButton, &audioRailButton, &sessionRailButton })
        b->setBounds (r.removeFromTop (tile));

    for (auto* b : std::initializer_list<juce::Component*> { &settingsButton, &mixerWindowButton, &pianoWindowButton, &rackWindowButton, &playlistWindowButton })
        b->setBounds (r.removeFromBottom (tile));
}

void MainComponent::setBrowserVisible (bool shouldBeVisible)
{
    if (theme::isPrisma() && shouldBeVisible && soundsVisible)
    {
        soundsVisible = false;      // one side panel at a time
        settings()->setValue ("soundsVisible", false);
    }

    browserVisible = shouldBeVisible;
    settings()->setValue ("browserVisible", browserVisible);
    resized();
    updateRail();
}

void MainComponent::timerCallback()
{
    sessionPill.refreshLatency();
    if (theme::animationsOn() && session.getMode() != collab::Session::Mode::offline)
        sessionPill.repaint (0, 0, 98, 24);

    // Unsaved changes: compare the song with how it was when last saved (every 2 s, if it changed).
    if (++ticksSinceHashCheck >= 10 && songChanged)
    {
        ticksSinceHashCheck = 0;
        songChanged = false;
        const bool nowDirty = currentHash() != savedHash;

        if (nowDirty != dirty)
        {
            dirty = nowDirty;
            updateTitle();
        }
    }

    // Where you are in your sounds (open folders, scroll, the sound you picked), every 2 s if it changed.
    if (++ticksSinceSoundsSave >= 10)
    {
        ticksSinceSoundsSave = 0;
        saveSoundsState();
    }

    // Which input feeds which insert (and armed or not), every 2 s if it changed.
    if (ticksSinceSoundsSave == 0)
    {
        const auto choices = session.getRecorder().saveChoices();

        if (choices != lastRecordChoices)
        {
            lastRecordChoices = choices;
            settings()->setValue ("recordInputs", choices);
        }
    }

    if (backupMinutes > 0 && ++ticksSinceCheckpoint >= 5 * 45)
    {
        ticksSinceCheckpoint = 0;
        checkpoint();
    }

    // Keep the configured cadence for complete snapshots, which call plugins.
    if (backupMinutes > 0 && ++ticksSinceAutosave >= 5 * 60 * backupMinutes)
    {
        ticksSinceAutosave = 0;
        autosave();
    }

    if (exporter.isRunning())
        exportProgress = exporter.getProgress();

    // A changed tempo is asked for once you stop clicking.
    if (tempoAskCountdown > 0 && --tempoAskCountdown == 0)
    {
        session.requestTempo (tempoSlider.getValue());
        refreshTempo();
    }

    // Recording starts/ends a moment after the button (the engine applies it).
    const bool recording = session.isRecording();

    if (recording != lastRecording)
    {
        lastRecording = recording;
        refresh();
    }
}

//==============================================================================
void MainComponent::showPatternOffer (const juce::String& sid, const juce::String& owner)
{
    auto* edit = state.getEdit();
    auto pattern = edit != nullptr ? song::findPattern (*edit, sid) : juce::ValueTree();

    if (! pattern.isValid())
        return;

    if (patternOffer != nullptr)
        patternOffer->exitModalState (0);   // an older offer (they switched pattern again)

    auto* w = new juce::AlertWindow (TRANS ("Go to the shared pattern?"),
                                     TRANS ("{NAME} is playing \"{PATTERN}\".\nGo to that pattern? (If you stay, you keep working on yours and still hear theirs.)")
                                       .replace ("{NAME}", owner).replace ("{PATTERN}", pattern[song::ids::name].toString()),
                                     juce::MessageBoxIconType::QuestionIcon, filedialogs::owner (this));
    w->addButton (TRANS ("Go there"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (TRANS ("Stay here"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    patternOffer = w;

    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, sid] (int result)
    {
        if (result == 1 && session.isFollowingShare() && state.getEdit() != nullptr
             && song::findPattern (*state.getEdit(), sid).isValid())
            selectPattern (sid);
    }), true);
}

void MainComponent::showTempoQuestion (const collab::Session::TempoQuestion& q)
{
    auto bpm = [] (double v) { return std::abs (v - std::round (v)) < 0.005 ? juce::String (juce::roundToInt (v)) : juce::String (v, 2); };

    auto* w = new juce::AlertWindow (TRANS ("Change the tempo?"),
                                     TRANS ("{NAME} wants to change the tempo from {OLD} to {NEW} BPM.\nEveryone has to agree (30 seconds to answer).")
                                       .replace ("{NAME}", q.fromName).replace ("{OLD}", bpm (q.oldBpm)).replace ("{NEW}", bpm (q.bpm)),
                                     juce::MessageBoxIconType::QuestionIcon, filedialogs::owner (this));
    w->addButton (TRANS ("Accept"), 1);
    w->addButton (TRANS ("Decline"), 0);
    tempoQuestions[q.id] = w;

    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, id = q.id] (int result)
    {
        auto it = tempoQuestions.find (id);

        if (it == tempoQuestions.end())
            return;   // closed because it was already decided

        tempoQuestions.erase (it);
        session.answerTempo (id, result == 1);
    }), true);
}

void MainComponent::closeTempoQuestion (int id)
{
    auto it = tempoQuestions.find (id);

    if (it == tempoQuestions.end())
        return;

    auto w = it->second;
    tempoQuestions.erase (it);

    if (w != nullptr)
        w->exitModalState (0);
}

void MainComponent::showTimeSignatureMenu()
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    const auto current = song::getTimeSignature (*edit);
    const auto choices = song::getTimeSignatureChoices();
    juce::PopupMenu m;
    m.addSectionHeader (TRANS ("Time signature"));

    for (int i = 0; i < choices.size(); ++i)
        m.addItem (i + 1, choices[i].toString() + "   (" + TRANS ("{N} beats a bar").replace ("{N}", juce::String (choices[i].beatsPerBar(), 0)) + ")",
                   true, choices[i] == current);

    m.addSeparator();
    m.addItem (-1, TRANS ("Tempo changes: right-click the playlist's ruler"), false);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (timeSigButton),
                     [safe = juce::Component::SafePointer<MainComponent> (this), choices] (int r)
    {
        auto* ed = safe != nullptr ? safe->state.getEdit() : nullptr;

        if (ed == nullptr || ! juce::isPositiveAndBelow (r - 1, choices.size()))
            return;

        safe->state.beginAction();
        song::setTimeSignature (*ed, choices[r - 1]);
        safe->appendLog (TRANS ("Time signature: {SIG} - patterns are now {N} beats a bar")
                           .replace ("{SIG}", choices[r - 1].toString()).replace ("{N}", juce::String (choices[r - 1].beatsPerBar(), 0)));
        safe->refresh();
        safe->playlist.refresh();
        safe->rack.refresh();
        safe->pianoRoll.refresh();
    });
}

void MainComponent::tapTempo()
{
    // The average of the last few taps; a pause of 2 seconds starts over.
    const double now = juce::Time::getMillisecondCounterHiRes();

    if (! tapTimes.isEmpty() && now - tapTimes.getLast() > 2000.0)
        tapTimes.clearQuick();

    tapTimes.add (now);

    while (tapTimes.size() > 8)
        tapTimes.remove (0);

    if (tapTimes.size() < 2)
    {
        appendLog (TRANS ("Tap tempo: keep tapping in time..."));
        return;
    }

    const double interval = (tapTimes.getLast() - tapTimes.getFirst()) / (tapTimes.size() - 1);
    const double bpm = juce::jlimit (song::minTempo, song::maxTempo, std::round (60000.0 / interval));

    // Shown at once (amber), asked for / set a moment after the last tap.
    tempoSlider.setValue (bpm, juce::dontSendNotification);
    tempoAskCountdown = 8;
    tempoSlider.setColour (juce::Slider::textBoxTextColourId, theme::colours::amber);
}

void MainComponent::refreshTempo()
{
    auto* edit = state.getEdit();
    auto* tempo = edit != nullptr ? edit->tempoSequence.getTempo (0) : nullptr;

    if (tempo == nullptr)
        return;

    // (The new tempo can arrive a moment before the "approved" notice: then it's done already.)
    const double pending = std::abs (session.getPendingTempo() - tempo->getBpm()) < 0.001 ? 0.0 : session.getPendingTempo();
    const bool waiting = tempoAskCountdown > 0 || pending != 0.0;

    if (tempoAskCountdown == 0 && ! tempoSlider.isMouseButtonDown())
        tempoSlider.setValue (pending != 0.0 ? pending : tempo->getBpm(), juce::dontSendNotification);

    // Orange: a tempo you asked for that isn't in the song yet.
    tempoSlider.setColour (juce::Slider::textBoxTextColourId, waiting ? theme::colours::amber : theme::colours::lcdText);
    tempoSlider.setTooltip (pending != 0.0 ? TRANS ("Waiting for everyone to accept {NEW} BPM (the song is still at {OLD})")
                                                 .replace ("{NEW}", juce::String (pending, 0)).replace ("{OLD}", juce::String (tempo->getBpm(), 0))
                                           : TRANS ("Tempo. In a session everyone else has to accept a change (it is part of the song)"));
}

void MainComponent::createAutomation (const juce::String& pluginID, const juce::String& paramID)
{
    auto* edit = state.getEdit();
    auto* param = edit != nullptr ? song::findParameter (*edit, pluginID, paramID) : nullptr;

    if (param == nullptr)
        return;

    // Like FL: a new clip on a free track, across the whole song, starting at the knob's current value.
    const double length = juce::jmax (16.0, song::getSongLengthBeats (*edit));
    const float value = param->getCurrentNormalisedValue();

    state.beginAction();
    auto clip = song::addAutomationClip (*edit, pluginID, paramID, song::findFreeLane (*edit, 0.0, length), 0.0, length, value);

    if (! clip.isValid())
        return;

    state.selectedAutomation = clip[song::ids::sid].toString();
    bottomTabs.setCurrentTabIndex (2);
    appendLog (TRANS ("Automation clip for {KNOB}: shape it in the Automation tab. It plays in SONG mode, for everyone")
                 .replace ("{KNOB}", song::describeParameter (*edit, pluginID, paramID)));
    refresh();
}

void MainComponent::showRecordOptionsMenu (juce::Component* target)
{
    auto& rec = session.getRecorder();
    const auto punch = rec.getPunch();
    const int bars = session.getCountInBars();
    const double barBeats = state.getBeatsPerBar();
    auto bar = [barBeats] (double beat) { return juce::String (beat / barBeats + 1.0, std::abs (std::fmod (beat, barBeats)) < 0.001 ? 0 : 2); };

    juce::PopupMenu m, countIn, punchFrom, preRoll;
    m.addSectionHeader (TRANS ("Recording options"));

    countIn.addItem (1, TRANS ("None"), true, bars == 0);
    countIn.addItem (2, TRANS ("1 bar"), true, bars == 1);
    countIn.addItem (3, TRANS ("2 bars"), true, bars == 2);
    m.addSubMenu (TRANS ("Count-in before recording") + (bars > 0 ? ": " + juce::String (bars) : juce::String()), countIn);
    m.addItem (4, TRANS ("Metronome while playing"), true, session.isMetronomeOn());

    // Punch in / out
    m.addSeparator();
    const auto barsLong = juce::String ((punch.outBeat - punch.inBeat) / barBeats, std::abs (std::fmod (punch.outBeat - punch.inBeat, barBeats)) < 0.001 ? 0 : 2);
    m.addItem (10, punch.hasRange() ? TRANS ("Punch in / out: bars {FROM} to {TO}").replace ("{FROM}", bar (punch.inBeat)).replace ("{TO}", bar (punch.outBeat))
                                        + "  (" + TRANS ("{N} bar(s)").replace ("{N}", barsLong) + ")"
                                    : TRANS ("Punch in / out (set the range first)"),
               punch.hasRange(), punch.isActive());

    for (int n : { 1, 2, 4, 8 })
        punchFrom.addItem (10 + n, TRANS ("{N} bar(s)").replace ("{N}", juce::String (n)));

    m.addSubMenu (TRANS ("Punch range from the start marker (bar {BAR})").replace ("{BAR}", bar (state.songStartBeat)), punchFrom);
    m.addItem (21, TRANS ("QuickPunch during playback"), ! rec.isRecording(), rec.isQuickPunchEnabled());
    m.addItem (20, TRANS ("Loop recording in this range (one mono input)"), punch.hasRange() && ! rec.isRecording(), rec.isLoopEnabled());
    m.addItem (19, TRANS ("Clear the punch range"), punch.hasRange());

    for (int n = 0; n <= 2; ++n)
        preRoll.addItem (30 + n, n == 0 ? TRANS ("None") : TRANS ("{N} bar(s)").replace ("{N}", juce::String (n)), true, punch.preRollBars == n);

    m.addSubMenu (TRANS ("Pre-roll before the punch-in") + ": " + (punch.preRollBars == 0 ? TRANS ("None")
                                                                                            : TRANS ("{N} bar(s)").replace ("{N}", juce::String (punch.preRollBars))), preRoll);
    m.addItem (-1, TRANS ("Tip: Ctrl + drag on the playlist ruler draws the punch range"), false);

    // Inputs
    m.addSeparator();
    const int armed = rec.getNumArmed();
    const auto disarmed = rec.getDisarmedWithInput();
    m.addItem (40, TRANS ("Disarm all") + (armed > 0 ? " (" + juce::String (armed) + ")" : juce::String()), armed > 0);
    m.addItem (41, TRANS ("Arm every insert that has an input") + (! disarmed.isEmpty() ? " (" + juce::String (disarmed.size()) + ")" : juce::String()),
               ! disarmed.isEmpty());
    m.addItem (42, TRANS ("Hear the inputs through their inserts (monitoring)"), rec.getProfile() == Recorder::Profile::mix, rec.isMonitoring());
    juce::PopupMenu profiles;
    profiles.addItem (44, TRANS (juce::String::fromUTF8 ("Mix · full master chain")), rec.canChangeProfile(), rec.getProfile() == Recorder::Profile::mix);
    profiles.addItem (45, TRANS (juce::String::fromUTF8 ("Record · direct monitoring")), rec.canChangeProfile(), rec.getProfile() == Recorder::Profile::direct);
    profiles.addItem (46, TRANS (juce::String::fromUTF8 ("Record · software monitoring")), rec.canChangeProfile(), rec.getProfile() == Recorder::Profile::software);
    profiles.addItem (-1, TRANS ("Record skips heavy master FX locally. Check volume first."), false);
    m.addSubMenu (TRANS ("Recording / mixing mode"), profiles);
    m.addItem (43, TRANS ("Sound card and MIDI..."));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target), [this] (int r)
    {
        auto& recorder = session.getRecorder();
        auto p = recorder.getPunch();

        if (r >= 1 && r <= 3)
        {
            session.setCountInBars (r - 1);
            settings()->setValue ("countInBars", r - 1);
            appendLog (r == 1 ? TRANS ("Count-in off: recording starts right away")
                              : TRANS ("Count-in: {N} bar(s) of metronome before the take (it still starts at the marker)").replace ("{N}", juce::String (r - 1)));
        }
        else if (r == 4)
        {
            session.setMetronome (! session.isMetronomeOn());
            settings()->setValue ("metronome", session.isMetronomeOn());
        }
        else if (r == 21)
            recorder.setQuickPunchEnabled (! recorder.isQuickPunchEnabled());
        else if (r >= 44 && r <= 46)
            recorder.setProfile (r == 44 ? Recorder::Profile::mix : r == 45 ? Recorder::Profile::direct : Recorder::Profile::software);
        else if (r == 20)
        {
            recorder.setLoopEnabled (! recorder.isLoopEnabled());
            appendLog (recorder.isLoopEnabled() ? TRANS ("Loop recording on. Count-in once, no punch or pre-roll.")
                                                : TRANS ("Loop recording off."));
        }
        else if (r == 10)
        {
            p.on = ! p.on;
            recorder.setPunch (p);
            appendLog (p.on ? TRANS ("Punch in / out on: Rec keeps only the punch range") : TRANS ("Punch in / out off: Rec records from the start marker"));
        }
        else if (r >= 11 && r <= 18)
        {
            setPunchFromStartMarker (r - 10);
        }
        else if (r == 19)
        {
            const int preRollBars = p.preRollBars;
            p = {};
            p.preRollBars = preRollBars;
            recorder.setPunch (p);
        }
        else if (r >= 30 && r <= 32)
        {
            p.preRollBars = r - 30;
            recorder.setPunch (p);
            savePunchSettings();
        }
        else if (r == 40)
        {
            recorder.disarmAll();
            appendLog (TRANS ("Every insert disarmed (their inputs stay, so you still hear them)"));
        }
        else if (r == 41)
        {
            recorder.armAllWithInput();
        }
        else if (r == 42)
        {
            recorder.setMonitoring (! recorder.isMonitoring());
            settings()->setValue ("monitorInputs", recorder.isMonitoring());
            appendLog (recorder.isMonitoring() ? TRANS ("Monitoring on: you hear your inputs through their inserts' effects")
                                               : TRANS ("Monitoring off: use your interface's direct monitor to hear yourself"));
        }
        else if (r == 43)
        {
            showAudioSettings();
        }

        playlist.repaint();
        refresh();
    });
}

void MainComponent::setPunchFromStartMarker (int bars)
{
    auto& recorder = session.getRecorder();
    auto p = recorder.getPunch();
    const double barBeats = state.getBeatsPerBar();
    p.inBeat = std::floor (state.songStartBeat / barBeats + 1.0e-6) * barBeats;
    p.outBeat = p.inBeat + barBeats * bars;
    p.on = true;
    recorder.setPunch (p);
    appendLog (TRANS ("Punch in / out: bars {FROM} to {TO}. Rec plays from a bar before and keeps only this part")
                 .replace ("{FROM}", juce::String (p.inBeat / barBeats + 1.0, 0)).replace ("{TO}", juce::String (p.outBeat / barBeats + 1.0, 0)));
    playlist.repaint();
}

void MainComponent::savePunchSettings()
{
    settings()->setValue ("punchPreRoll", session.getRecorder().getPunch().preRollBars);
}

//==============================================================================
juce::File MainComponent::exportsFolder() const
{
    // A saved song exports into its own project folder.
    if (currentFile != juce::File() && ! appdata::isBackup (currentFile))
        return appdata::projectFolderOf (currentFile).getChildFile ("Exports");

    return appdata::exportsFolder();
}

void MainComponent::showExportDialog()
{
    if (session.isProjectInSafeMode())
    {
        appendLog (TRANS ("Reopen the project normally to scan or render with external plugins."));
        return;
    }

    auto* edit = state.getEdit();

    if (edit == nullptr || exporter.isRunning())
        return;

    auto* w = new juce::AlertWindow (TRANS ("Export audio"),
                                     TRANS ("Renders on this PC with your plugins and audio files. Changes made meanwhile (by anyone) don't get into it."),
                                     juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));

    const auto patternName = state.getPattern()[song::ids::name].toString();
    w->addComboBox ("what", { TRANS ("The whole song (playlist)"), TRANS ("Pattern \"{NAME}\" (as a seamless loop)").replace ("{NAME}", patternName) }, TRANS ("What"));

    juce::StringArray formats;
    juce::Array<Exporter::Format> formatValues;

    for (auto f : { Exporter::Format::wav24, Exporter::Format::wav16, Exporter::Format::flac,
                    Exporter::Format::mp3_320, Exporter::Format::mp3_192 })
    {
        const bool isMp3 = f == Exporter::Format::mp3_320 || f == Exporter::Format::mp3_192;

        if (isMp3 && ! Exporter::canExportMp3())
            continue;

        formats.add (Exporter::describe (f));
        formatValues.add (f);
    }

    w->addComboBox ("format", formats, TRANS ("Format"));
    w->addComboBox ("stems", { TRANS ("Just the mix"), TRANS ("The mix + one file per mixer insert (stems)") }, TRANS ("Files"));

    auto* prefs = settings();
    w->getComboBoxComponent ("what")->setSelectedItemIndex (session.isSongMode() ? 0 : 1, juce::dontSendNotification);
    w->getComboBoxComponent ("format")->setSelectedItemIndex (juce::jlimit (0, formats.size() - 1, prefs->getIntValue ("exportFormat", 0)),
                                                              juce::dontSendNotification);
    w->getComboBoxComponent ("stems")->setSelectedItemIndex (prefs->getBoolValue ("exportStems", false) ? 1 : 0, juce::dontSendNotification);

    w->addButton (TRANS ("Export..."), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    const auto patternSid = state.getPattern()[song::ids::sid].toString();

    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, w, formatValues, patternSid, patternName] (int result)
    {
        if (result != 1)
            return;

        Exporter::Options opts;
        opts.wholeSong = w->getComboBoxComponent ("what")->getSelectedItemIndex() == 0;
        opts.patternSid = patternSid;
        opts.format = formatValues[juce::jmax (0, w->getComboBoxComponent ("format")->getSelectedItemIndex())];
        opts.stems = w->getComboBoxComponent ("stems")->getSelectedItemIndex() == 1;

        auto* s = settings();
        s->setValue ("exportFormat", w->getComboBoxComponent ("format")->getSelectedItemIndex());
        s->setValue ("exportStems", opts.stems);

        // Where: a file name (the stems go in a folder next to it).
        exportsFolder().createDirectory();
        const auto title = session.getSongTitle().isNotEmpty() ? session.getSongTitle() : juce::String ("Untitled");
        const auto base = juce::File::createLegalFileName (opts.wholeSong ? title : title + " - " + patternName);
        const auto ext = Exporter::extensionFor (opts.format);

        fileChooser = filedialogs::makeChooser (TRANS ("Export to"), exportsFolder().getChildFile (base + ext), "*" + ext, this);
        fileChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                    | juce::FileBrowserComponent::warnAboutOverwriting,
                                  [this, opts] (const juce::FileChooser& fc) mutable
        {
            if (fc.getResult() == juce::File())
                return;

            opts.destination = fc.getResult();
            startExport (opts);
        });
    }), true);
}

void MainComponent::startExport (const Exporter::Options& opts)
{
    auto* sync = session.getSync();

    if (sync == nullptr || session.isProjectInSafeMode())
        return;

    auto localOptions = opts;
    if (opts.wholeSong && session.getCompiler())
        localOptions.localRenders = session.getCompiler()->frozen.forExport();
    const auto error = exporter.start (sync->createSnapshot(), localOptions, [this] (const Exporter::Result& r) { exportFinished (r); });

    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Export"), error, {}, filedialogs::owner (this));
        return;
    }

    appendLog (TRANS ("Exporting to {FILE}...").replace ("{FILE}", opts.destination.getFileName()));
    exportProgress = 0.0;

    auto* w = new juce::AlertWindow (TRANS ("Exporting..."), opts.destination.getFileName(), juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
    w->addProgressBarComponent (exportProgress);
    w->addButton (TRANS ("Cancel"), 0);
    exportWindow = w;

    w->enterModalState (true, juce::ModalCallbackFunction::create ([this] (int)
    {
        if (exporter.isRunning())
            exporter.cancel();   // Cancel pressed (the window also closes itself when done)
    }), true);
}

void MainComponent::exportFinished (const Exporter::Result& r)
{
    if (exportWindow != nullptr)
    {
        auto w = exportWindow;
        exportWindow = nullptr;
        w->exitModalState (1);
    }

    if (r.cancelled)
    {
        appendLog (TRANS ("Export cancelled"));
        return;
    }

    if (r.error.isNotEmpty())
    {
        appendLog (TRANS ("Export failed") + ": " + r.error);
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Export failed"), r.error, {}, filedialogs::owner (this));
        return;
    }

    juce::String text;
    juce::int64 bytes = 0;

    for (auto& f : r.files)
        bytes += f.getSize();

    const auto main = r.files.isEmpty() ? juce::File() : r.files.getFirst();
    text << TRANS ("Saved") << " " << main.getFileName() << " (" << juce::File::descriptionOfSizeInBytes (main.getSize()) << ")";

    if (r.files.size() > 1)
        text << "\n+ " << TRANS ("{N} stems in {FOLDER}").replace ("{N}", juce::String (r.files.size() - 1))
                                                  .replace ("{FOLDER}", "\"" + main.getFileNameWithoutExtension() + " - stems\"");

    if (r.missingAudio > 0)
        text << "\n\n" << TRANS ("Note: {N} audio file(s) hadn't arrived on this PC yet, so they're silent in it.").replace ("{N}", juce::String (r.missingAudio));

    if (r.missingPlugins > 0)
        text << "\n\n" << TRANS ("Note: {N} plugin(s) aren't installed on this PC, so they're silent / bypassed in it.").replace ("{N}", juce::String (r.missingPlugins));

    appendLog (TRANS ("Exported") + " " + main.getFullPathName() + " (" + juce::File::descriptionOfSizeInBytes (bytes) + ")");

    auto* w = new juce::AlertWindow (TRANS ("Export finished"), text, juce::MessageBoxIconType::InfoIcon, filedialogs::owner (this));
    w->addButton (TRANS ("Show in folder"), 1);
    w->addButton (TRANS ("OK"), 0, juce::KeyPress (juce::KeyPress::returnKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([main] (int button)
    {
        if (button == 1 && main.existsAsFile())
            main.revealToUser();
    }), true);
}

void MainComponent::showRecordSetupMenu()
{
    // Nothing armed yet: offer to make a "Vocals" insert recording from an input.
    auto inputs = session.getRecorder().getInputs();

    juce::PopupMenu m;
    auto& recorder = session.getRecorder();
    const auto disarmed = recorder.getDisarmedWithInput();
    auto* edit = state.getEdit();

    if (! disarmed.isEmpty() && edit != nullptr)
    {
        m.addSectionHeader (TRANS ("Nothing is armed. Arm:"));

        for (int i = 0; i < disarmed.size(); ++i)
        {
            auto* insert = song::findInsert (*edit, disarmed[i]);
            juce::String inputName;

            for (auto& in : inputs)
                if (in.id == recorder.getInputFor (disarmed[i]))
                    inputName = in.name;

            m.addItem (200 + i, (insert != nullptr ? insert->getName() : juce::String ("?")) + "  (" + inputName + ")");
        }

        if (disarmed.size() > 1)
            m.addItem (199, TRANS ("All of them"));

        m.addSeparator();
        m.addSectionHeader (TRANS ("Or record from a new insert:"));
    }
    else
    {
        m.addSectionHeader (TRANS ("Nothing is armed. Record from:"));
    }

    for (int i = 0; i < inputs.size(); ++i)
        m.addItem (100 + i, inputs[i].name);

    if (inputs.isEmpty())
        m.addItem (-1, TRANS ("(no inputs found)"), false);

    m.addSeparator();
    m.addItem (1, TRANS ("Audio settings..."));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (recordButton), [this, inputs, disarmed] (int r)
    {
        auto* edit = state.getEdit();

        if (r == 1)
            showAudioSettings();

        if (r == 199 || juce::isPositiveAndBelow (r - 200, disarmed.size()))
        {
            auto& rec = session.getRecorder();

            if (r == 199)
                rec.armAllWithInput();
            else
                rec.setArmed (disarmed[r - 200], true);

            appendLog (TRANS ("Armed: press Rec (or R) to record"));
            refresh();
            return;
        }

        if (edit == nullptr || ! juce::isPositiveAndBelow (r - 100, inputs.size()))
            return;

        // A free name: Vocals, Vocals 2...
        juce::String name ("Vocals");

        for (int n = 2;; ++n)
        {
            bool used = false;

            for (auto* t : song::getInserts (*edit))
                if (t->getName() == name)
                    used = true;

            if (! used)
                break;

            name = "Vocals " + juce::String (n);
        }

        state.beginAction();

        if (auto* insert = song::addInsert (*edit, name))
        {
            const auto id = insert->itemID.toString();
            session.getRecorder().setInputFor (id, inputs[r - 100].id);
            state.selectedInsert = id;
            showMixer();
            appendLog (TRANS ("Insert \"{NAME}\" records from {INPUT} (you hear it through its effects). Add autotune/EQ to it if you like, then press Rec.")
                         .replace ("{NAME}", name).replace ("{INPUT}", inputs[r - 100].name));
        }

        refresh();
    });
}

//==============================================================================
// Song files
juce::File MainComponent::songsFolder()
{
    return appdata::projectsFolder();
}

juce::File MainComponent::autosaveFolder() const
{
    // A saved song keeps its backups in its own project folder; a never-saved one in a
    // folder of its own in the data folder's Backups (by its name and when it started).
    if (currentFile != juce::File() && ! appdata::isBackup (currentFile))
        return appdata::projectFolderOf (currentFile).getChildFile ("Backups");

    return backups::folderForUnsaved (const_cast<collab::Session&> (session).getSongTitle(), songStartedAt);
}

void MainComponent::valueTreePropertyChanged (juce::ValueTree& node, const juce::Identifier& prop)
{
    if (auto* sync = session.getSync(); sync != nullptr && ! sync->isSongChange (node, prop))
        return;

    playlist.modelChanged (node.hasType (song::ids::PCLIP) && prop == song::ids::sid ? juce::ValueTree() : node);
    songChanged = true;
    triggerAsyncUpdate();
}

void MainComponent::valueTreeChildOrderChanged (juce::ValueTree& parent, int, int)
{
    playlist.modelChanged (parent);
    songChanged = true;
    triggerAsyncUpdate();
}

void MainComponent::songNodeChanged (juce::ValueTree& parent, juce::ValueTree& child)
{
    if (auto* sync = session.getSync(); sync != nullptr && ! sync->isSongChange (parent, child))
        return;

    playlist.modelChanged (child, parent);
    songChanged = true;
    triggerAsyncUpdate();
}

juce::int64 MainComponent::currentHash() const
{
    auto* sync = const_cast<collab::Session&> (session).getSync();
    return sync != nullptr ? sync->computeContentHash() : 0;
}

void MainComponent::updateTitle()
{
    auto* window = findParentComponentOfClass<juce::DocumentWindow>();

    if (window == nullptr)
        return;

    auto title = session.getSongTitle() + (dirty ? " *" : "");

    if (session.getMode() == collab::Session::Mode::joined)
        title << "  (" << TRANS ("the host's song") << ")";

    if (session.isProjectInSafeMode())
        title << "  (" << TRANS ("Safe mode") << ")";

    title << "  -  COTOSTUDIO";

    if (window->getName() != title)
        window->setName (title);
}

void MainComponent::showFileMenu()
{
    const bool canReplace = session.canReplaceSong();
    juce::PopupMenu m, recent;

    auto item = [] (int id, const juce::String& text, bool enabled, const juce::String& keys)
    {
        juce::PopupMenu::Item i (text);
        i.itemID = id;
        i.isEnabled = enabled;
        i.shortcutKeyDescription = keys;
        return i;
    };

    m.addItem (item (36, TRANS ("Search actions..."), true, "Ctrl+Shift+P"));
    m.addItem (37, TRANS ("Sections"));
    m.addItem (39, TRANS ("My lyrics"), state.getEdit() != nullptr, lyrics && lyrics->isVisible());
    m.addItem (40, TRANS ("Plugin performance"));
    if (session.lastDraft().existsAsFile())
        m.addItem (38, TRANS ("Open last local draft"), canReplace);
    m.addSeparator();
    const auto templates = appdata::findTemplates();
    const auto startFrom = defaultTemplate();

    m.addItem (item (1, startFrom.existsAsFile() ? TRANS ("New song from \"{NAME}\"").replace ("{NAME}", startFrom.getFileNameWithoutExtension())
                                                 : TRANS ("New song"), canReplace, "Ctrl+N"));

    // Templates: songs to start from (e.g. your recording setup with all its plugins).
    juce::PopupMenu templateMenu, defaultMenu;

    if (templates.isEmpty())
        templateMenu.addItem (-1, TRANS ("(no templates yet: save one below)"), false);

    for (int i = 0; i < templates.size(); ++i)
        templateMenu.addItem (300 + i, TRANS ("New song from") + " \"" + templates[i].getFileNameWithoutExtension() + "\"", canReplace);

    templateMenu.addSeparator();
    templateMenu.addItem (30, TRANS ("Save this song as a template..."));
    templateMenu.addItem (34, TRANS ("Import an FL Studio project (.flp)..."), canReplace);

    defaultMenu.addItem (31, TRANS ("An empty song"), true, ! startFrom.existsAsFile());

    for (int i = 0; i < templates.size(); ++i)
        defaultMenu.addItem (400 + i, templates[i].getFileNameWithoutExtension(), true, templates[i] == startFrom);

    templateMenu.addSubMenu (TRANS ("New song (Ctrl+N) starts from"), defaultMenu);
    templateMenu.addItem (32, TRANS ("New empty song"), canReplace);
    templateMenu.addItem (33, TRANS ("Open the Templates folder"));
    m.addSubMenu (TRANS ("Templates"), templateMenu);

    m.addItem (item (2, TRANS ("Open..."), canReplace, "Ctrl+O"));
    m.addItem (36, TRANS ("Open in safe mode..."), session.getMode() == collab::Session::Mode::offline);
    m.addItem (34, TRANS ("Import an FL Studio project (.flp)..."), canReplace);

    recentFiles.createPopupMenuItems (recent, 100, false, true);

    if (recent.getNumItems() == 0)
        recent.addItem (-1, TRANS ("(none yet)"), false);

    m.addSubMenu (TRANS ("Open recent"), recent, canReplace);
    m.addSeparator();
    m.addItem (item (3, TRANS ("Save"), true, "Ctrl+S"));
    m.addItem (item (4, TRANS ("Save as..."), true, "Ctrl+Shift+S"));
    m.addSeparator();
    m.addItem (item (6, TRANS ("Export audio (WAV, FLAC, MP3)..."), ! exporter.isRunning() && ! session.isProjectInSafeMode(), "Ctrl+R"));
    m.addSeparator();
    m.addItem (5, TRANS ("Backups (open one, back up now)..."), canReplace);
    if (recovery::hasPending())
        m.addItem (35, TRANS ("Project recovery..."));
    m.addItem (7, currentFile != juce::File() ? TRANS ("Show this project's folder") : TRANS ("Show the Projects folder"));

    juce::PopupMenu data;
    data.addItem (8, TRANS ("Open") + " " + appdata::getRoot().getFullPathName());
    if (appdata::canChooseRoot())
        data.addItem (9, TRANS ("Use another data folder..."));
    m.addSubMenu (TRANS ("Data folder"), data);

    if (! canReplace)
    {
        m.addSeparator();
        m.addItem (-1, TRANS ("(only the host can open or start songs during a session)"), false);
    }

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (fileButton), [this, templates] (int r)
    {
        if (juce::isPositiveAndBelow (r - 300, templates.size()))
        {
            newSongFromTemplate (templates[r - 300]);
            return;
        }

        if (juce::isPositiveAndBelow (r - 400, templates.size()) || r == 31)
        {
            const auto chosen = r == 31 ? juce::File() : templates[r - 400];
            settings()->setValue ("newSongTemplate", chosen.getFileNameWithoutExtension());
            appendLog (r == 31 ? TRANS ("New song (Ctrl+N) starts an empty song")
                               : TRANS ("New song (Ctrl+N) starts from the template \"{NAME}\"").replace ("{NAME}", chosen.getFileNameWithoutExtension()));
            return;
        }

        if (r == 36 || r == 37) showActions (r == 37);
        else if (r == 39) toggleLyrics();
        else if (r == 40) showPluginPerformance();
        else if (r == 38 && session.canReplaceSong())
            askToSaveChanges ([this] { openSongFile (session.lastDraft()); });
        else if (r == 30)  saveAsTemplate();
        else if (r == 34)  importFlTemplate();
        else if (r == 35)  showRecovery();
        else if (r == 36)  openSong (true);
        else if (r == 32)  newEmptySong();
        else if (r == 33)  { appdata::templatesFolder().createDirectory(); appdata::templatesFolder().startAsProcess(); }
        else if (r == 1)   newSong();
        else if (r == 2)   openSong();
        else if (r == 3)   saveSong (false);
        else if (r == 4)   saveSong (true);
        else if (r == 6)   showExportDialog();
        else if (r == 7)   (currentFile != juce::File() ? appdata::projectFolderOf (currentFile) : songsFolder()).startAsProcess();
        else if (r == 8)   appdata::getRoot().startAsProcess();
        else if (r == 9)   chooseDataFolder();
        else if (r == 5)
        {
            showBackups();
        }
        else if (r >= 100)
        {
            const auto file = recentFiles.getFile (r - 100);
            askToSaveChanges ([this, file] { openSongFile (file); });
        }
    });
}

void MainComponent::chooseDataFolder()
{
    if (! appdata::canChooseRoot())
        return;

    fileChooser = filedialogs::makeChooser (TRANS ("Where COTOSTUDIO keeps everything (projects, backups, exports, settings)"),
                                                       appdata::getRoot().getParentDirectory(), {}, this);
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc)
    {
        const auto folder = fc.getResult();

        if (! folder.isDirectory() || folder == appdata::getRoot())
            return;

        appdata::chooseRoot (folder);
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, TRANS ("Data folder"),
            TRANS ("From the next start COTOSTUDIO keeps everything in\n{NEW}\n\nYour current files stay in {OLD} - move the Projects folder over yourself if you want them there too.")
                .replace ("{NEW}", folder.getFullPathName()).replace ("{OLD}", appdata::getRoot().getFullPathName()), {}, filedialogs::owner (this));
    });
}

void MainComponent::askToSaveChanges (std::function<void()> proceedIn)
{
    // Whatever closes the song next: the audio it got while open and never saved leaves
    // this PC's cache with it (unless the next song uses it).
    auto proceed = [this, proceedIn]
    {
        session.setSongFile (currentFile);
        session.forgetUnsavedAudio();
        proceedIn();
    };

    if (! dirty || session.getMode() == collab::Session::Mode::joined)
    {
        proceed();   // (a joiner's copy is the host's song: nothing of theirs to lose)
        return;
    }

    // Say what "Don't save" throws away besides the changes: recordings and imports not in the saved project.
    session.setSongFile (currentFile);
    const int unsavedAudio = session.getUnsavedAudio().size();
    auto question = TRANS ("Save the changes to \"{NAME}\" first?").replace ("{NAME}", session.getSongTitle());

    if (unsavedAudio > 0)
        question << "\n\n" << TRANS ("If you don't save, the {N} audio file(s) recorded or imported since the last save are deleted from this PC.")
                                  .replace ("{N}", juce::String (unsavedAudio));

    auto options = juce::MessageBoxOptions::makeOptionsYesNoCancel (juce::MessageBoxIconType::QuestionIcon, TRANS ("Save changes?"),
                                                                    question,
                                                                    TRANS ("Save"), TRANS ("Don't save"), TRANS ("Cancel"), this);
    juce::AlertWindow::showAsync (options, [safe = juce::Component::SafePointer<MainComponent> (this), proceed] (int result)
    {
        if (safe == nullptr)
            return;

        if (result == 1)
            safe->saveSong (false, [proceed] (bool saved) { if (saved) proceed(); });
        else if (result == 2)
            proceed();
    });
}

juce::File MainComponent::defaultTemplate() const
{
    const auto name = userSettings->getValue ("newSongTemplate");
    return name.isNotEmpty() ? appdata::templateFileForName (name) : juce::File();
}

void MainComponent::newSong()
{
    // New song starts from your chosen template, if you picked one (File > Templates).
    const auto t = defaultTemplate();

    if (t.existsAsFile())
        newSongFromTemplate (t);
    else
        newEmptySong();
}

void MainComponent::newSongFromTemplate (const juce::File& file)
{
    if (! session.canReplaceSong())
    {
        appendLog (TRANS ("Only the host can start a new song during a session"));
        return;
    }

    askToSaveChanges ([this, file]
    {
        if (session.isBusyWithFile())
        {
            appendLog (TRANS ("Still busy saving or opening the last song..."));
            return;
        }

        const auto name = file.getFileNameWithoutExtension();
        appendLog (TRANS ("New song from the template \"{NAME}\"...").replace ("{NAME}", name));
        expectingOwnSong = true;

        session.openProject (file, [safe = juce::Component::SafePointer<MainComponent> (this), file, name] (juce::String error)
        {
            if (safe == nullptr)
                return;

            auto& self = *safe;
            self.expectingOwnSong = false;

            if (error.isNotEmpty())
            {
                self.appendLog (TRANS ("Could not open {FILE}").replace ("{FILE}", file.getFileName()) + ": " + error);
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Could not open the template"), error, {}, filedialogs::owner());
                return;
            }

            self.templateLyricsKey = juce::Uuid().toString();
            // A new, untitled song: Save asks for its name (the template itself stays as it is).
            self.currentFile = juce::File();
            self.savedHash = self.lastAutosaveHash = self.currentHash();
            self.dirty = false;
            self.state.viewedPattern = self.state.selectedChannel = self.state.placeAudioChannel = self.state.selectedInsert = {};

            // The template's recording inputs (which input feeds which insert, armed or not).
            const auto inputs = file.getSiblingFile ("Inputs.txt");

            if (inputs.existsAsFile())
                self.session.getRecorder().restoreChoices (inputs.loadFileAsString());

            const int armed = self.session.getRecorder().getNumArmed();
            self.appendLog (TRANS ("New song from \"{NAME}\"").replace ("{NAME}", name)
                             + (armed > 0 ? " - " + TRANS ("{N} insert(s) armed: press Rec to record").replace ("{N}", juce::String (armed)) : juce::String()));
            self.refresh();
        }, "Untitled");
    });
}

void MainComponent::saveAsTemplate()
{
    if (session.isBusyWithFile())
    {
        appendLog (TRANS ("Still busy saving or opening the last song..."));
        return;
    }

    auto* w = new juce::AlertWindow (TRANS ("Save as a template"),
                                     TRANS ("A template is a song to start new ones from: channels, mixer inserts and their effects (with their settings), patterns, tempo and the sounds in it, plus which input records into which insert on this PC.\n\nName of the template:"),
                                     juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
    w->addTextEditor ("name", session.getSongTitle() == "Untitled" ? TRANS ("Recording") : session.getSongTitle());
    w->addButton (TRANS ("Save"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<MainComponent> (this), w] (int r)
    {
        const auto name = w->getTextEditorContents ("name").trim();

        if (safe == nullptr || r != 1 || name.isEmpty())
            return;

        const auto file = appdata::templateFileForName (name);

        auto write = [safe, file]
        {
            if (safe == nullptr)
                return;

            const auto inputs = safe->session.getRecorder().saveChoices (true);
            safe->appendLog (TRANS ("Saving the template \"{NAME}\"...").replace ("{NAME}", file.getFileNameWithoutExtension()));

            safe->session.saveProject (file, true, [safe, file, inputs] (project::SaveResult result)
            {
                if (safe == nullptr)
                    return;

                if (! result.ok())
                {
                    safe->appendLog (TRANS ("Could not save") + ": " + result.error);
                    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Could not save the template"), result.error, {}, filedialogs::owner());
                    return;
                }

                file.getSiblingFile ("Inputs.txt").replaceWithText (inputs);
                safe->appendLog (TRANS ("Template \"{NAME}\" saved. File > Templates starts a new song from it (or make it what New song starts from)")
                                   .replace ("{NAME}", file.getFileNameWithoutExtension()));
            });
        };

        if (file.existsAsFile())
        {
            auto options = juce::MessageBoxOptions::makeOptionsOkCancel (juce::MessageBoxIconType::QuestionIcon, TRANS ("Replace it?"),
                                                                         TRANS ("There is already a template called \"{NAME}\". Replace it with this song?")
                                                                           .replace ("{NAME}", file.getFileNameWithoutExtension()),
                                                                         TRANS ("Replace"), TRANS ("Cancel"), safe.getComponent());
            juce::AlertWindow::showAsync (options, [write] (int result) { if (result == 1) write(); });
            return;
        }

        write();
    }), true);
}

void MainComponent::importFlTemplate()
{
    if (! session.canReplaceSong())
    {
        appendLog (TRANS ("Only the host can start a new song during a session"));
        return;
    }

    const auto flProjects = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                                .getChildFile ("Image-Line").getChildFile ("FL Studio").getChildFile ("Projects");

    fileChooser = filedialogs::makeChooser (TRANS ("Import an FL Studio project"),
                                                       flProjects.isDirectory() ? flProjects : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory),
                                                       "*.flp", this);
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();

        if (! file.existsAsFile())
            return;

        auto project = std::make_shared<flimport::Project>();
        const auto error = flimport::parse (file, *project);

        if (error.isNotEmpty())
        {
            appendLog (TRANS ("Could not open {FILE}").replace ("{FILE}", file.getFileName()) + ": " + error);
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Import an FL Studio project"), TRANS (error), {}, filedialogs::owner (this));
            return;
        }

        // A beat's sounds: where FL saved them, or next to the .flp (more can be shown in the dialog).
        if (project->hasBeat())
            project->findSamples (file);

        if (engine.getPluginManager().knownPluginList.getNumTypes() == 0)
            appendLog (TRANS ("No plugins scanned yet: scan them first (Settings > Find my plugins) so the import finds your effects"));

        FlpImportDialog::show (*project, file, [this, file] (const flimport::Project& chosen, const flimport::Options& chosenOptions)
        {
            auto project = std::make_shared<flimport::Project> (chosen);   // (with the sounds found in the dialog)
            auto options = chosenOptions;
            options.assets = &session.getAssetStore();

            auto performImport = [this, project, file, options]
            {
                flimport::Report report;
                const auto name = file.getFileNameWithoutExtension();
                const bool beat = options.beat && project->hasBeat();
                const auto error = session.newProject ([&] (te::Edit& e)
                {
                    report = flimport::apply (e, *project, options);

                    if (song::getPatterns (e).isEmpty())
                        song::addPattern (e, "Pattern 1", 1);
                }, name);

                if (error.isNotEmpty())
                {
                    appendLog (error);
                    return;
                }

                currentFile = juce::File();
                savedHash = lastAutosaveHash = currentHash();
                dirty = false;
                state.viewedPattern = state.selectedChannel = state.placeAudioChannel = state.selectedInsert = {};
                refresh();

                appendLog (TRANS ("Imported \"{NAME}\" from FL Studio").replace ("{NAME}", name));

                // A beat plays its arrangement: SONG mode, from the start.
                if (beat)
                {
                    session.setSongMode (true);
                    state.songStartBeat = 0.0;
                    refresh();
                }

                FlpImportDialog::showText (TRANS ("Imported from FL Studio"),
                                           report.toText() + "\n\n"
                                           + (beat ? TRANS ("Next: press Play (SONG mode) to hear it, then save it (Ctrl+S). Sounds and plugins listed above need your attention.")
                                                   : TRANS ("Next: in the mixer, pick the input of the insert you record on and arm it, then File > Templates > Save this song as a template.")));
            };

           #if JUCE_LINUX
            auto files = flimport::localVST2sToScan (engine, *project);
            if (! session.isProjectInSafeMode() && ! files.isEmpty())
            {
                auto safe = juce::Component::SafePointer<MainComponent> (this);
                pluginscan::Request request;
                request.files = std::move (files);
                request.format = "VST";
                request.allow32 = settings()->getBoolValue ("linuxPluginScanAllow32");
                if (! getPluginScanner().start (std::move (request), [safe, performImport] (bool completed)
                {
                    if (safe == nullptr)
                        return;
                    if (completed)
                        safe->askToSaveChanges (performImport);
                    else
                    {
                        const auto error = safe->getPluginScanner().progress().error;
                        auto message = TRANS ("FL import stopped during plugin discovery.");
                        if (error.isNotEmpty())
                            message += " " + TRANS (error);
                        safe->appendLog (message);
                    }
                }))
                {
                    const auto error = getPluginScanner().progress().error;
                    appendLog (error.isNotEmpty() ? TRANS (error) : TRANS ("A plugin scan is already running"));
                    return;
                }
                showPluginScanner();
                return;
            }
           #endif
            askToSaveChanges (std::move (performImport));
        });
    });
}

void MainComponent::newEmptySong()
{
    if (! session.canReplaceSong())
    {
        appendLog (TRANS ("Only the host can start a new song during a session"));
        return;
    }

    askToSaveChanges ([this]
    {
        const auto error = session.newProject();

        if (error.isNotEmpty())
        {
            appendLog (error);
            return;
        }

        currentFile = juce::File();
        savedHash = lastAutosaveHash = currentHash();
        dirty = false;
        state.viewedPattern = state.selectedChannel = state.placeAudioChannel = state.selectedInsert = {};
        appendLog (TRANS ("New song"));
        refresh();
    });
}

void MainComponent::openSong (bool safeMode)
{
    if (! session.canReplaceSong())
    {
        appendLog (TRANS ("Only the host can open a song during a session (you can still save your copy)"));
        return;
    }

    askToSaveChanges ([this, safeMode]
    {
        songsFolder().createDirectory();
        fileChooser = filedialogs::makeChooser (safeMode ? TRANS ("Open in safe mode") : TRANS ("Open a song"), currentFile.existsAsFile() ? currentFile : songsFolder(),
                                                           appdata::songWildcards, this);
        fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this, safeMode] (const juce::FileChooser& fc)
        {
            if (fc.getResult().existsAsFile())
                openSongFile (fc.getResult(), safeMode);
        });
    });
}

void MainComponent::openSongFile (const juce::File& file, bool safeMode)
{
    if (session.isBusyWithFile())
    {
        appendLog (TRANS ("Still busy saving or opening the last song..."));
        return;
    }

   #if JUCE_LINUX
    if (safeMode && pluginScanner != nullptr)
    {
        pluginScanner->cancel();
        if (pluginScannerDialog != nullptr)
            pluginScannerDialog->setVisible (false);
    }
   #endif
    appendLog (TRANS ("Opening {FILE}...").replace ("{FILE}", file.getFileName()));
    expectingOwnSong = true;

    session.openProject (file, [safe = juce::Component::SafePointer<MainComponent> (this), file, safeMode] (juce::String error)
    {
        if (safe == nullptr)
            return;

        auto& self = *safe;
        self.expectingOwnSong = false;

        if (error.isNotEmpty())
        {
            self.appendLog (TRANS ("Could not open {FILE}").replace ("{FILE}", file.getFileName()) + ": " + error);
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Could not open the song"), error, {}, filedialogs::owner());
            return;
        }

        self.currentFile = safeMode || appdata::isBackup (file) ? juce::File() : file;
        if (safeMode)
            self.appendLog (TRANS ("Safe mode: external plugins are disabled. Save creates a separate copy."));
        self.updateRecoveryProject();
        self.savedHash = self.lastAutosaveHash = self.currentHash();
        self.dirty = false;
        self.state.viewedPattern = self.state.selectedChannel = self.state.placeAudioChannel = self.state.selectedInsert = {};

        if (self.currentFile != juce::File())
        {
            self.recentFiles.addFile (file);
            self.settings()->setValue ("recentSongs", self.recentFiles.toString());
        }

        self.refresh();
    }, {}, safeMode ? collab::Session::ProjectOpenMode::safe : collab::Session::ProjectOpenMode::normal);
}

void MainComponent::saveSong (bool saveAs, std::function<void (bool)> then)
{
    if (session.isBusyWithManualFile())
    {
        appendLog (TRANS ("Still busy saving or opening the last song..."));

        if (then)
            then (false);

        return;
    }

    if (! saveAs && currentFile != juce::File())
    {
        // Songs from older versions (.syncsong) are saved as a project from now on.
        writeSong (currentFile.hasFileExtension (appdata::songExtension)
                     ? currentFile : appdata::projectSongFile (currentFile.withFileExtension (appdata::songExtension)),
                   then);
        return;
    }

    // Save as: a name, and the song gets its own folder in Projects.
    auto* w = new juce::AlertWindow (TRANS ("Save the song"), TRANS ("Name of the project (it gets its own folder in {FOLDER})")
                                                                .replace ("{FOLDER}", songsFolder().getFullPathName()), juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
    w->addTextEditor ("name", session.getSongTitle()
                      + (session.isProjectInSafeMode() && currentFile == juce::File() ? " " + TRANS ("(safe copy)") : juce::String()));
    w->addButton (TRANS ("Save"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<MainComponent> (this), w, then] (int r)
    {
        if (safe == nullptr)
            return;

        const auto name = w->getTextEditorContents ("name").trim();

        if (r != 1 || name.isEmpty())
        {
            if (then)
                then (false);

            return;
        }

        const auto file = appdata::songFileForName (name);

        if (file.existsAsFile() && file != safe->currentFile)
        {
            if (safe->session.isProjectInSafeMode())
            {
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Save the song"),
                    TRANS ("Choose a new project name for the safe-mode copy."), {}, filedialogs::owner (safe.getComponent()));
                if (then)
                    then (false);
                return;
            }

            auto options = juce::MessageBoxOptions::makeOptionsOkCancel (juce::MessageBoxIconType::QuestionIcon, "Replace it?",
                                                                         "There is already a project called \"" + file.getFileNameWithoutExtension()
                                                                          + "\". Replace its song with this one?",
                                                                         "Replace", "Cancel", safe.getComponent());
            juce::AlertWindow::showAsync (options, [safe, file, then] (int result)
            {
                if (safe != nullptr && result == 1)
                    safe->writeSong (file, then);
                else if (then)
                    then (false);
            });
            return;
        }

        safe->writeSong (file, then);
    }), true);
}

void MainComponent::writeSong (const juce::File& file, std::function<void (bool)> then)
{
    // The file name is the song's name (everyone sees it in their title bar).
    const auto title = file.getFileNameWithoutExtension();

    if (auto* edit = state.getEdit(); edit != nullptr && song::getTitle (*edit) != title)
        song::setTitle (*edit, title);

    appendLog (TRANS ("Saving \"{NAME}\"...").replace ("{NAME}", title));

    session.saveProject (file, true, [safe = juce::Component::SafePointer<MainComponent> (this), file, title, then]
                                     (project::SaveResult result)
    {
        if (safe == nullptr)
            return;

        auto& self = *safe;

        if (! result.ok())
        {
            self.appendLog (TRANS ("Could not save") + ": " + result.error);
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, TRANS ("Could not save the song"), result.error, {}, filedialogs::owner());

            if (then)
                then (false);

            return;
        }

        if (auto* edit = self.state.getEdit(); edit && self.currentFile != file)
        {
            bool ok = true;
            if (self.lyrics && self.lyrics->belongsTo (*edit))
                ok = self.lyrics->open (*edit, file, true);
            else
            {
                auto from = PrivateLyrics::location (*edit, self.currentFile, self.templateLyricsKey);
                auto to = PrivateLyrics::location (*edit, file);
                if (from.existsAsFile()) ok = PrivateLyrics::saveCopy (to, from.loadFileAsString());
            }
            if (! ok) self.appendLog (TRANS ("Cannot save lyrics. Copy your text."));
        }
        self.currentFile = file;
        self.updateRecoveryProject();
        self.savedHash = result.songHash;
        self.dirty = self.currentHash() != self.savedHash;   // changes made while it was saving stay unsaved
        self.recentFiles.addFile (file);
        self.settings()->setValue ("recentSongs", self.recentFiles.toString());
        self.updateTitle();

        self.appendLog (TRANS ("Saved \"{NAME}\" in {FOLDER}").replace ("{NAME}", title).replace ("{FOLDER}", file.getParentDirectory().getFullPathName())
                         + (result.audioIncluded > 0 ? " (" + TRANS ("{N} audio files in Audio / Takes").replace ("{N}", juce::String (result.audioIncluded))
                                                         + (result.audioWritten > 0 ? ", " + TRANS ("{N} new").replace ("{N}", juce::String (result.audioWritten)) + ")" : juce::String (")"))
                                                     : juce::String()));

        if (result.audioMissing > 0)
            self.appendLog (TRANS ("{N} audio file(s) hadn't arrived on this PC yet and aren't in it").replace ("{N}", juce::String (result.audioMissing)));

        if (then)
            then (true);
    });
}

juce::File MainComponent::checkpointFolder() const
{
    return autosaveFolder().getChildFile ("Recovery");
}

void MainComponent::updateRecoveryProject()
{
    const auto recordings = appdata::getRoot().getChildFile ("Recordings")
                              .getChildFile (session.getAssetStore().getFolder().getFileName());
    const auto source = currentFile != juce::File() ? currentFile : session.getSafeModeSource();
    recovery::setProject (session.getSongTitle(), source, autosaveFolder(), checkpointFolder(), recordings);
}

void MainComponent::checkpoint()
{
    if (backupMinutes == 0 || state.getEdit() == nullptr || session.isBusyWithFile() || session.isRecording())
        return;

    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (lastCheckpointAttempt != 0 && now - lastCheckpointAttempt < 15000.0)
        return;

    const auto hash = currentHash();
    auto* sync = session.getSync();
    if (sync == nullptr)
        return;

    if ((hash == savedHash || hash == lastAutosaveHash || hash == lastCheckpointHash)
        && ! sync->hasPluginChangesSince (lastCheckpointPluginSequence))
        return;

    updateRecoveryProject();
    lastCheckpointAttempt = now;
    const auto file = backups::newBackupFile (checkpointFolder(), session.getSongTitle());
    session.saveProject (file, true, [safe = juce::Component::SafePointer<MainComponent> (this),
                                    generation = recoveryGeneration,
                                    pluginSequence = sync->getPluginChangeSequence()] (project::SaveResult result)
    {
        if (safe == nullptr || safe->recoveryGeneration != generation)
            return;

        if (result.ok())
        {
            safe->lastCheckpointHash = result.songHash;
            safe->lastCheckpointPluginSequence = pluginSequence;
        }
        else
            safe->appendLog (TRANS ("Recovery checkpoint failed") + " · " + result.error);
    }, true, true, recovery::hasPending());
}

void MainComponent::autosave (bool byHand)
{
    auto* edit = state.getEdit();

    if (edit == nullptr || session.isBusyWithFile() || session.isRecording())
    {
        if (byHand)
            appendLog (TRANS ("Not now: the song is being saved, opened or recorded"));

        return;
    }

    const auto hash = currentHash();

    const auto* sync = session.getSync();
    if ((hash == lastAutosaveHash || (hash == savedHash && ! byHand))
        && (sync == nullptr || ! sync->hasPluginChangesSince (lastAutosavePluginSequence)))
    {
        if (byHand)
            appendLog (TRANS ("Nothing changed since the last backup"));

        return;   // nothing new since the last save / backup
    }

    updateRecoveryProject();
    auto folder = autosaveFolder();
    folder.createDirectory();
    const auto file = backups::newBackupFile (folder, session.getSongTitle());

    // With its audio (shared with the other backups of this song, see Backups.h), so it opens
    // even once this PC's working copies are gone.
    session.saveProject (file, true, [safe = juce::Component::SafePointer<MainComponent> (this), byHand, file,
                                    generation = recoveryGeneration,
                                    pluginSequence = sync != nullptr ? sync->getPluginChangeSequence() : 0] (project::SaveResult result)
    {
        if (safe == nullptr || safe->recoveryGeneration != generation)
            return;

        if (! result.ok())
        {
            safe->appendLog (TRANS ("Automatic backup failed") + ": " + result.error);
            return;
        }

        safe->lastAutosaveHash = result.songHash;
        safe->lastAutosavePluginSequence = pluginSequence;

        if (byHand)
            safe->appendLog (TRANS ("Backed up: {FILE}").replace ("{FILE}", file.getFileName()));
    }, true, false, recovery::hasPending());
}

void MainComponent::showBackups()
{
    // The list of backups, newest first (this song's first), to open one.
    struct BackupsPanel  : public juce::Component,
                           private juce::ListBoxModel
    {
        BackupsPanel (MainComponent& o) : owner (o)
        {
            entries = backups::list (owner.autosaveFolder());
            list.setModel (this);
            list.setRowHeight (34);
            list.setColour (juce::ListBox::backgroundColourId, theme::colours::well);
            addAndMakeVisible (list);

            for (auto* b : { &openButton, &nowButton, &folderButton })
                addAndMakeVisible (b);

            openButton.setButtonText (TRANS ("Open"));
            theme::setStyle (openButton, "accent");
            openButton.onClick = [this] { openSelected(); };
            nowButton.setButtonText (TRANS ("Back up now"));
            nowButton.onClick = [this] { owner.autosave (true); refreshSoon(); };
            folderButton.setButtonText (TRANS ("Show the folder"));
            folderButton.onClick = [this]
            {
                const auto row = list.getSelectedRow();
                (juce::isPositiveAndBelow (row, entries.size()) ? entries[row].file.getParentDirectory() : owner.autosaveFolder()).startAsProcess();
            };

            if (! entries.isEmpty())
                list.selectRow (0);

            updateButtons();
            setSize (560, 440);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (theme::colours::panel);
            auto r = getLocalBounds().reduced (16, 12);
            g.setColour (theme::colours::muted);
            g.setFont (theme::ui (12.0f));
            const auto minutes = owner.backupMinutes;
            g.drawFittedText (minutes > 0 ? TRANS ("A backup every {N} min while the song changes, with its audio. The last {K} of each song are kept; "
                                                   "never-saved songs' backups are deleted after {D} days.")
                                                .replace ("{N}", juce::String (minutes)).replace ("{K}", juce::String (backups::keepPerSong))
                                                .replace ("{D}", juce::String (backups::unsavedDays))
                                            : TRANS ("Automatic backups are off (Settings > Automatic backups)."),
                              r.removeFromTop (36), juce::Justification::topLeft, 2, 1.0f);

            if (entries.isEmpty())
            {
                g.setColour (theme::colours::dim);
                g.drawText (TRANS ("No backups yet"), list.getBounds(), juce::Justification::centred);
            }
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (16, 12);
            r.removeFromTop (40);
            auto buttons = r.removeFromBottom (32);
            r.removeFromBottom (10);
            list.setBounds (r);
            openButton.setBounds (buttons.removeFromRight (110));
            buttons.removeFromRight (8);
            nowButton.setBounds (buttons.removeFromRight (130));
            folderButton.setBounds (buttons.removeFromLeft (140));
        }

        int getNumRows() override   { return entries.size(); }

        void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
        {
            if (! juce::isPositiveAndBelow (row, entries.size()))
                return;

            const auto& e = entries.getReference (row);
            auto r = juce::Rectangle<int> (width, height).reduced (10, 0);

            if (selected)
            {
                g.setColour (theme::colours::accent.withAlpha (0.22f));
                g.fillRect (0, 0, width, height);
            }

            g.setColour (theme::colours::line);
            g.fillRect (0, height - 1, width, 1);

            g.setColour (theme::colours::muted);
            g.setFont (theme::mono (11.5f));
            g.drawText (backups::describeWhen (e.when), r.removeFromRight (150), juce::Justification::centredRight);

            if (e.thisSong)
            {
                auto tag = r.removeFromRight (80).reduced (4, 9).toFloat();
                g.setColour (theme::colours::accent.withAlpha (0.3f));
                g.fillRoundedRectangle (tag, theme::studio::medium);
                g.setColour (theme::colours::text);
                g.setFont (theme::ui (10.0f, theme::Weight::bold));
                g.drawText (TRANS ("this song"), tag, juce::Justification::centred);
            }

            g.setColour (theme::colours::text);
            g.setFont (theme::ui (13.0f, theme::Weight::semibold));
            g.drawText (e.song, r, juce::Justification::centredLeft, true);
        }

        void selectedRowsChanged (int) override       { updateButtons(); }
        void listBoxItemDoubleClicked (int, const juce::MouseEvent&) override   { openSelected(); }

        void updateButtons()  { openButton.setEnabled (juce::isPositiveAndBelow (list.getSelectedRow(), entries.size())); }

        void refreshSoon()
        {
            juce::Timer::callAfterDelay (1500, [safe = juce::Component::SafePointer<BackupsPanel> (this)]
            {
                if (safe != nullptr)
                {
                    safe->entries = backups::list (safe->owner.autosaveFolder());
                    safe->list.updateContent();
                    safe->list.selectRow (0);
                    safe->repaint();
                }
            });
        }

        void openSelected()
        {
            const auto row = list.getSelectedRow();

            if (! juce::isPositiveAndBelow (row, entries.size()))
                return;

            const auto file = entries[row].file;

            if (auto* window = findParentComponentOfClass<juce::DialogWindow>())
                window->exitModalState (0);

            auto& o = owner;
            o.askToSaveChanges ([&o, file] { o.openSongFile (file); });
        }

        MainComponent& owner;
        juce::Array<backups::Entry> entries;
        juce::ListBox list;
        juce::TextButton openButton, nowButton, folderButton;
    };

    juce::DialogWindow::LaunchOptions o;
    o.associatedComponent = filedialogs::owner (this);
    o.content.setOwned (new BackupsPanel (*this));
    o.dialogTitle = TRANS ("Backups");
    o.dialogBackgroundColour = theme::colours::panel;
    o.useNativeTitleBar = true;
    o.resizable = false;
    o.componentToCentreAround = this;
    o.launchAsync();
}

void MainComponent::deleteUnusedTakes()
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    if (session.isRecording() || session.getRecorder().isBusy())
    {
        appendLog (TRANS ("Stop recording first"));
        return;
    }

    const auto unused = song::findUnusedTakes (*edit);

    if (unused.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, TRANS ("Delete unused takes"),
                                                TRANS ("There are no unused takes: every recorded take has a clip in the playlist."), {}, filedialogs::owner (this));
        return;
    }

    double seconds = 0.0;

    for (auto& h : unused)
        seconds += song::getAssetSeconds (*edit, h);

    const auto text = TRANS ("Delete {N} take(s) that have no clip in the playlist ({TIME} of audio)? They leave the song (for everyone in the session) and their files are deleted from this PC. This can't be undone.")
                        .replace ("{N}", juce::String (unused.size()))
                        .replace ("{TIME}", seconds < 60.0 ? juce::String (juce::roundToInt (seconds)) + " s"
                                                           : juce::String (seconds / 60.0, 1) + " min");
    auto options = juce::MessageBoxOptions::makeOptionsOkCancel (juce::MessageBoxIconType::WarningIcon, TRANS ("Delete unused takes"),
                                                                 text, TRANS ("Delete"), TRANS ("Cancel"), this);

    juce::AlertWindow::showAsync (options, [safe = juce::Component::SafePointer<MainComponent> (this), unused] (int result)
    {
        if (safe == nullptr || result != 1)
            return;

        auto* e = safe->state.getEdit();

        if (e == nullptr)
            return;

        // (Still unused? Someone may have placed one meanwhile.)
        juce::StringArray gone;

        for (auto& h : song::findUnusedTakes (*e))
            if (unused.contains (h))
                gone.add (h);

        e->getUndoManager().beginNewTransaction();

        for (auto& h : gone)
            song::removeAsset (*e, h);

        // For good: Undo can't bring back files that are deleted (the rest of Undo goes too).
        e->getUndoManager().clearUndoHistory();

        safe->engine.getAudioFileManager().releaseAllFiles();
        safe->session.getAssetStore().deleteFiles (gone);
        safe->appendLog (TRANS ("Deleted {N} unused take(s)").replace ("{N}", juce::String (gone.size())));
        safe->refresh();
    });
}

void MainComponent::requestQuit()
{
    askToSaveChanges ([] { juce::JUCEApplication::getInstance()->quit(); });
}

void MainComponent::showRecovery()
{
    const juce::Component::SafePointer<MainComponent> safe (this);
    recovery::showPending (*this, [safe] (const juce::File& copy)
    {
        if (safe != nullptr)
            safe->askToSaveChanges ([safe, copy]
            {
                if (safe != nullptr)
                    safe->openSongFile (copy, true);
            });
    });
}

#if JUCE_LINUX
pluginscan::Scanner& MainComponent::getPluginScanner()
{
    if (pluginScanner == nullptr)
        pluginScanner = std::make_unique<pluginscan::Scanner> (engine.getPluginManager(), appdata::settingsFolder(),
                                                               [this] { return ! session.isProjectInSafeMode(); });
    return *pluginScanner;
}
#endif

void MainComponent::showPluginScanner()
{
    if (session.isProjectInSafeMode())
    {
        appendLog (TRANS ("Reopen the project normally to scan or render with external plugins."));
        return;
    }

   #if JUCE_LINUX
    if (pluginScannerDialog == nullptr)
        pluginScannerDialog.reset (pluginscan::createPanel (getPluginScanner(), *settings(), filedialogs::owner (this)));
    pluginScannerDialog->setVisible (true);
    pluginScannerDialog->toFront (true);
   #else
    auto& pm = engine.getPluginManager();
    auto deadMansPedal = appdata::settingsFolder().getChildFile ("PluginScanCrashes.txt");

    // VST2 plugins live in no single place: the first scan looks in the usual folders
    // (and FL Studio's), on top of the ones Windows lists. The scan window can add more.
    if (! settings()->containsKey ("lastPluginScanPath_VST"))
        for (auto* format : pm.pluginFormatManager.getFormats())
            if (format->getName() == "VST")
            {
                auto paths = format->getDefaultLocationsToSearch();
               #if JUCE_WINDOWS
                const auto programFiles = juce::File::getSpecialLocation (juce::File::globalApplicationsDirectory).getFullPathName();

                for (auto folder : { "\\Common Files\\VST2", "\\Common Files\\Steinberg\\VST2", "\\VSTPlugins",
                                     "\\Steinberg\\VSTPlugins", "\\Image-Line\\Shared\\VST" })
                    if (juce::File (programFiles + folder).isDirectory())
                        paths.addIfNotAlreadyThere (juce::File (programFiles + folder));
               #endif
                paths.removeRedundantPaths();
                settings()->setValue ("lastPluginScanPath_VST", paths.toString());
            }

    recovery::noteScannerOpened();
    auto* scanner = new juce::PluginListComponent (pm.pluginFormatManager, pm.knownPluginList, deadMansPedal,
                                                   settings(), true);
    scanner->setSize (700, 500);

    juce::DialogWindow::LaunchOptions o;
    o.associatedComponent = filedialogs::owner (this);
    o.content.setOwned (scanner);
    o.dialogTitle = TRANS ("Plugins - use Options > Scan for new or updated VST3 / VST plug-ins (VST = VST2)");
    o.dialogBackgroundColour = theme::colours::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    o.launchAsync();
   #endif
}

void MainComponent::showAudioSettings()
{
    if (session.isRecording() || session.getRecorder().isBusy())
    {
        appendLog (TRANS ("Finish recording and wait for the take to save before changing audio settings"));
        return;
    }

    if (audioSettingsDialog != nullptr && audioSettingsDialog->isVisible())
    {
        audioSettingsDialog->toFront (true);
        return;
    }

    auto* selector = new juce::AudioDeviceSelectorComponent (engine.getDeviceManager().deviceManager,
                                                             0, 2, 0, 2, true, true, true, false);
    selector->setSize (500, 450);

    juce::DialogWindow::LaunchOptions o;
    o.associatedComponent = filedialogs::owner (this);
    o.content.setOwned (selector);
    o.dialogTitle = TRANS ("Audio settings");
    o.dialogBackgroundColour = theme::colours::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    audioSettingsDialog.reset (o.create());
    audioSettingsDialog->enterModalState (true);
}

void MainComponent::showSessionPanel()
{
    SessionPanel::Callbacks callbacks;
    callbacks.host = [this] (int port) { session.startHosting (port); refresh(); };
    callbacks.join = [this] (const juce::String& address, int port)
    {
        auto join = [safe = juce::Component::SafePointer<MainComponent> (this), address, port]
        {
            if (safe && safe->session.getMode() == collab::Session::Mode::offline)
            {
                safe->session.join (address, port);
                safe->refresh();
            }
        };
        if (session.needsDraftSave())
            saveSong (true, [join] (bool saved) { if (saved) join(); });
        else if (dirty) askToSaveChanges (join);
        else join();
    };
    callbacks.leave = [this] { session.leave(); refresh(); };

    auto panel = std::make_unique<SessionPanel> (session, *settings(), std::move (callbacks));
    // Inside the main window when menus are embedded (Linux): as a window of its own its
    // see-through edges showed garbage without a compositor.
    auto* parent = menus::embedded() ? getTopLevelComponent() : nullptr;
    const auto anchor = parent != nullptr ? parent->getLocalArea (&sessionPill, sessionPill.getLocalBounds())
                                          : sessionPill.getScreenBounds();
    theme::fadeIn (juce::CallOutBox::launchAsynchronously (std::move (panel), anchor, parent));
}

void MainComponent::showSettingsMenu()
{
    juce::PopupMenu m, language;
    const auto current = settings()->getValue ("language", "en");

    m.addSectionHeader (TRANS ("Settings"));
    m.addItem (1, TRANS ("Sound card and MIDI..."));
    m.addItem (2, TRANS ("Find my plugins (VST3, VST2)..."));
    m.addSeparator();

    language.addItem (10, juce::String ("English"), true, current != "es");
    language.addItem (11, juce::String::fromUTF8 ("Espa\xc3\xb1ol"), true, current == "es");
    m.addSubMenu (TRANS ("Language"), language);

    juce::PopupMenu themes;
    juce::String activeName;
    int themeId = 100;
    for (auto choice : theme::choices)
    {
        const bool selected = choice.skin == theme::currentSkin();
        if (selected)
            activeName = juce::String::fromUTF8 (choice.name);
        const auto swatch = theme::paletteFor (choice.skin);
        juce::Image icon (juce::Image::ARGB, 32, 32, true);
        juce::Graphics preview (icon);
        preview.setColour (swatch.accent);
        preview.fillRoundedRectangle (2, 2, 28, 28, 7);
        preview.setColour (choice.skin == theme::Skin::nocturno ? swatch.panel : swatch.lcdText);
        preview.fillRoundedRectangle (6, 16, 20, 10, 3);
        themes.addItem (themeId++, juce::String::fromUTF8 (choice.name), true, selected, icon);
    }
    m.addSubMenu (TRANS ("Theme") + "  /  " + activeName, themes);

    juce::PopupMenu data;
    data.addItem (20, TRANS ("Open") + " " + appdata::getRoot().getFullPathName());
    if (appdata::canChooseRoot())
        data.addItem (21, TRANS ("Use another data folder..."));
    m.addSubMenu (TRANS ("Data folder"), data);

    juce::PopupMenu backupEvery;
    backupEvery.addItem (40, TRANS ("Off"), true, backupMinutes == 0);

    for (int minutes : { 1, 2, 5, 10 })
        backupEvery.addItem (40 + minutes, TRANS ("Every {N} min").replace ("{N}", juce::String (minutes)), true, backupMinutes == minutes);

    backupEvery.addSeparator();
    backupEvery.addItem (39, TRANS ("Backups (open one, back up now)..."));
    m.addSubMenu (backupMinutes == 0 ? TRANS ("Automatic backups: off")
                                     : TRANS ("Automatic backups: every {N} min").replace ("{N}", juce::String (backupMinutes)),
                  backupEvery);

    m.addItem (5, TRANS ("Animations (short fades in menus and buttons)"), true, theme::animationsOn());

    juce::PopupMenu follow;
    follow.addItem (60, TRANS ("Smooth (the view glides along, like FL Studio)"), true, Playlist::follow == Playlist::Follow::smooth);
    follow.addItem (61, TRANS ("A page at a time"), true, Playlist::follow == Playlist::Follow::pages);
    follow.addItem (62, TRANS ("Off (the view stays where it is)"), true, Playlist::follow == Playlist::Follow::off);
    m.addSubMenu (TRANS ("Playlist follows the playhead"), follow);
    m.addSeparator();
    m.addItem (3, TRANS ("Show every message"));
    m.addItem (4, TRANS ("About COTOSTUDIO"));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (settingsButton), [this, current] (int r)
    {
        if (r >= 100 && r < 100 + (int) std::size (theme::choices))
        {
            auto choice = theme::choices[r - 100];
            if (choice.skin != theme::currentSkin())
            {
                settings()->setValue ("theme", choice.id);
                settings()->saveIfNeeded();
                theme::applySkin (choice.id);
                resized();
                mixer.refresh();
                refreshTempo();
                tempoSlider.setColour (juce::TextButton::textColourOffId, theme::colours::lcdText);
                for (auto* b : { &timeSigButton, &tapButton })
                {
                    b->setColour (juce::TextButton::textColourOffId, theme::colours::lcdText);
                    b->setColour (juce::TextButton::textColourOnId, theme::colours::lcdText);
                }
            }
        }
        else if (r == 1)   showAudioSettings();
        else if (r == 2)   showPluginScanner();
        else if (r == 3)   showLog();
        else if (r == 4)   showAbout();
        else if (r == 5)
        {
            theme::setAnimations (! theme::animationsOn());
            settings()->setValue ("animations", theme::animationsOn());
        }
        else if (r >= 60 && r <= 62)
        {
            Playlist::follow = r == 60 ? Playlist::Follow::smooth : r == 61 ? Playlist::Follow::pages : Playlist::Follow::off;
            settings()->setValue ("playlistFollow", (int) Playlist::follow);
        }
        else if (r == 20)  appdata::getRoot().startAsProcess();
        else if (r == 39)  showBackups();
        else if (r >= 40 && r <= 50)
        {
            backupMinutes = r - 40;
            ticksSinceAutosave = 0;
            settings()->setValue ("backupMinutes", backupMinutes);
            appendLog (backupMinutes == 0 ? TRANS ("Automatic backups: off")
                                          : TRANS ("Automatic backups: every {N} min").replace ("{N}", juce::String (backupMinutes)));
        }
        else if (r == 21)  chooseDataFolder();
        else if (r == 10 || r == 11)
        {
            const juce::String code = r == 11 ? "es" : "en";

            if (code == current)
                return;

            settings()->setValue ("language", code);
            settings()->saveIfNeeded();

            // Both languages, so whoever reads it understands.
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                code == "es" ? juce::String::fromUTF8 ("Espa\xc3\xb1ol") : juce::String ("English"),
                code == "es" ? juce::String::fromUTF8 ("COTOSTUDIO estar\xc3\xa1 en espa\xc3\xb1ol la pr\xc3\xb3xima vez que lo abras.\n"
                                                       "(COTOSTUDIO will be in Spanish the next time you open it.)")
                             : juce::String::fromUTF8 ("COTOSTUDIO will be in English the next time you open it.\n"
                                                       "(COTOSTUDIO estar\xc3\xa1 en ingl\xc3\xa9s la pr\xc3\xb3xima vez que lo abras.)"), {}, filedialogs::owner (this));
        }
    });
}

void MainComponent::showAbout()
{
    struct About  : public juce::Component
    {
        About()
        {
            setSize (420, 350);
        }

        void paint (juce::Graphics& g) override
        {
            using namespace theme::colours;
            g.fillAll (panel);
            auto r = getLocalBounds().reduced (20);

            const auto centre = r.removeFromTop (132).getCentre().toFloat();
            // The open ring and waveform form a C around a stereo pulse.
            juce::Path ring;
            ring.addCentredArc (centre.x, centre.y, 43, 43, 0, 2.15f, 7.28f, true);
            g.setColour (theme::colours::accent);
            g.strokePath (ring, juce::PathStrokeType (7, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour (lcdText);
            float x = centre.x - 19;
            for (float height : { 10.f, 24.f, 44.f, 18.f, 30.f, 14.f, 6.f })
            {
                g.fillRoundedRectangle (x, centre.y - height / 2, 4, height, theme::studio::small);
                x += 8;
            }
            g.setColour (text);
            g.setFont (theme::ui (24, theme::Weight::bold).withExtraKerningFactor (0.10f));
            g.drawText ("COTOSTUDIO", r.removeFromTop (30), juce::Justification::centred);
            g.setColour (theme::colours::accent);
            g.setFont (theme::mono (13));
            g.drawText (juce::JUCEApplication::getInstance()->getApplicationVersion(),
                        r.removeFromTop (24), juce::Justification::centred);
            r.removeFromTop (12);
            g.setColour (muted);
            g.setFont (theme::ui (12.5f));
            g.drawFittedText (TRANS ("Make music together, in sync, over Tailscale.") + "\n"
                              + TRANS ("Free software (GNU AGPLv3). Built on Tracktion Engine and JUCE.") + "\n"
                              + TRANS ("Fonts: Inter and JetBrains Mono (SIL Open Font License).") + "\n"
                              + "ASIO is a trademark and software of Steinberg Media Technologies GmbH.\n"
                              + "VST is a trademark of Steinberg Media Technologies GmbH.",
                              r, juce::Justification::centredTop, 8);
        }

    };

    juce::DialogWindow::LaunchOptions o;
    o.associatedComponent = filedialogs::owner (this);
    o.content.setOwned (new About());
    o.dialogTitle = TRANS ("About COTOSTUDIO");
    o.dialogBackgroundColour = theme::colours::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    o.launchAsync();
}

void MainComponent::showLog()
{
    if (logWindow == nullptr)
    {
        struct LogWindow  : public juce::DocumentWindow
        {
            LogWindow() : DocumentWindow (TRANS ("Messages") + "  -  COTOSTUDIO", theme::colours::panel, DocumentWindow::closeButton) {}
            void closeButtonPressed() override   { setVisible (false); }
        };

        logWindow = std::make_unique<LogWindow>();
        logWindow->setUsingNativeTitleBar (true);
        logWindow->setResizable (true, false);
        logWindow->setContentNonOwned (&logView, false);
        logWindow->centreAroundComponent (this, 760, 420);
    }

    logView.moveCaretToEnd();
    logWindow->setVisible (true);
    logWindow->toFront (true);
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (theme::colours::bg);

    if (theme::isPrisma())
        return;     // one chassis: the bar, the rail and the gaps are the same surface

    const auto bar = getLocalBounds().removeFromTop (topBarHeight).toFloat();
    g.setColour (theme::studio::surface2);
    g.fillRect (bar);
    theme::topLight (g, bar, 0, theme::Elevation::raised);
    g.setColour (theme::studio::strong());
    g.fillRect (bar.withTrimmedTop (bar.getHeight() - theme::pixel (g)));

    if (theme::isOrbita())
    {
        auto stripe = bar.withTop (bar.getBottom() - 3);
        for (auto ink : { theme::colours::accent, theme::colours::lcdText, theme::colours::text })
        {
            g.setColour (ink);
            g.fillRect (stripe.removeFromLeft (bar.getWidth() * (ink == theme::colours::accent ? 0.7f : 0.15f)));
        }
    }

    if (theme::isBoreal())
    {
        g.setGradientFill (juce::ColourGradient (theme::colours::accent, 0, 0, theme::colours::sky,
                                                 bar.getWidth(), 0, false));
        g.fillRect (bar.withTop (bar.getBottom() - 2));
    }
    else if (theme::isCabaret())
    {
        g.setColour (theme::colours::accent);
        for (int dy : { 1, 4 })
            g.fillRect (0, topBarHeight - dy, getWidth(), 1);
    }
    else if (theme::isVector())
    {
        g.setColour (theme::colours::accent);
        for (int x = 0; x < getWidth(); x += 16)
            g.fillRect (x, topBarHeight - 3, 5, 2);
    }

    // Separators between groups in the top bar
    g.setColour (theme::colours::line);

    for (auto x : topBarSeparators)
        g.fillRect (x, 14, 1, topBarHeight - 28);
}

void MainComponent::toggleLyrics()
{
    auto* edit = state.getEdit();
    if (! edit) return;
    if (! lyrics)
    {
        lyrics = std::make_unique<PrivateLyrics>();
        addChildComponent (*lyrics);
        lyrics->onClose = [this] { toggleLyrics(); };
    }
    const bool show = ! lyrics->isVisible();
    if (show ? ! lyrics->open (*edit, currentFile, false, templateLyricsKey) : ! lyrics->flush())
    {
        appendLog (TRANS ("Cannot save lyrics. Copy your text."));
        return;
    }
    lyrics->setVisible (show);
    resized();
    repaint();
}

void MainComponent::showPluginPerformance()
{
    juce::CallOutBox::launchAsynchronously (std::make_unique<PluginPerformancePanel> (session),
                                           fileButton.getBounds(), this);
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    statusBar.setBounds (r.removeFromBottom (StatusBar::height));
    const bool prisma = theme::isPrisma();
    layoutRail (prisma ? r.removeFromLeft (railWidth) : juce::Rectangle<int>());

    // Top bar. Narrow windows drop words first, then whole items, so it always fits:
    // level 0 is everything; each level up is more compact.
    auto fullBar = r.removeFromTop (topBarHeight).reduced (10, 0);
    const int h = 30;

    struct Widths
    {
        int logo, sounds, song, click, lcd, pattern, length, session, focus, share;
        bool undoRedo, separators;
    };

    auto widthsFor = [] (int level) -> Widths
    {
        switch (level)
        {
            case 0:  return { 112, 98, 72, 80, LcdDisplay::preferredWidth, 150, 84, SessionPill::preferredWidth, 84, 122, true, true };
            case 1:  return { 112, 36, 62, 66, LcdDisplay::preferredWidth, 124, 84, 196, 36, 108, true, true };
            case 2:  return { 0,   36, 62, 66, LcdDisplay::preferredWidth, 116, 80, 150, 36, 104, true, true };
            case 3:  return { 0,   36, 62, 36, LcdDisplay::compactWidth,   110, 74, 150, 36, 100, true, true };
            default: return { 0,   36, 62, 36, LcdDisplay::compactWidth,   104, 70, 64,  36, 96,  false, false };
        }
    };

    auto needed = [prisma] (const Widths& x)
    {
        if (prisma)     // (no logo, sounds, views or settings: they're on the rail)
            return 74 + 6 + (x.undoRedo ? 32 + 4 + 32 + 10 : 0) + x.pattern + 4 + 30 + 4 + 30 + 4 + x.length + 14
                   + 50 + x.song + 10 + 40 + 6 + 40 + 6 + x.click + 10 + x.lcd + 24 + x.session + 10 + x.share + 6;

        return (x.logo > 0 ? x.logo + 10 : 0) + 74 + 6 + x.sounds + 6 + (x.separators ? 10 : 0)
               + 50 + x.song + 10 + 48 + 4 + 36 + 4 + x.click + 10 + x.lcd + 10
               + x.pattern + 4 + 30 + 4 + 30 + 4 + x.length + 8
               + 4 * 28 + 3 * 2 + 8
               + 32 + 4 + (x.undoRedo ? 32 + 4 + 32 + 10 : 0) + (x.separators ? 10 : 0)
               + x.session + 10 + x.focus + 6 + x.share + 6;
    };

    int level = 0;

    while (level < 4 && needed (widthsFor (level)) > fullBar.getWidth())
        ++level;

    const auto x = widthsFor (level);
    auto bar = fullBar;

    if (prisma)
    {
        // Our badge stands over the rail and a little into the bar; only the rail's width in a window with no room.
        const bool roomy = needed (x) + 62 <= fullBar.getWidth();
        logo->setVisible (true);
        logo->setBounds (roomy ? juce::Rectangle<int> (8, (topBarHeight - 46) / 2, 112, 46)
                               : juce::Rectangle<int> (4, 0, railWidth - 8, topBarHeight));

        if (roomy)
            bar.removeFromLeft (62);
    }

    topBarSeparators.clearQuick();

    auto place = [&bar, h] (juce::Component& c, int width, int gapAfter = 6)
    {
        c.setBounds (bar.removeFromLeft (width).withSizeKeepingCentre (width, h));
        bar.removeFromLeft (gapAfter);
    };

    auto placeRight = [&bar, h] (juce::Component& c, int width, int gapBefore = 6)
    {
        c.setBounds (bar.removeFromRight (width).withSizeKeepingCentre (width, h));
        bar.removeFromRight (gapBefore);
    };

    auto separator = [this, &bar, &x] (bool left)
    {
        if (! x.separators)
            return;

        topBarSeparators.add (left ? bar.getX() + 4 : bar.getRight() - 5);

        if (left) bar.removeFromLeft (10);
        else      bar.removeFromRight (10);
    };

    if (! prisma)
        logo->setVisible (x.logo > 0);

    if (! prisma && x.logo > 0)
    {
        logo->setBounds (bar.removeFromLeft (x.logo).withSizeKeepingCentre (x.logo, 46));
        bar.removeFromLeft (10);
    }

    place (fileButton, 74);

    if (! prisma)
    {
        soundsButton.setButtonText (x.sounds < 60 ? juce::String() : TRANS ("Sounds"));
        place (soundsButton, x.sounds);
        soundsButton.setToggleState (soundsVisible, juce::dontSendNotification);
        separator (true);
    }

    auto placePattern = [&]
    {
        place (patternBox, x.pattern, 4);
        place (newPatternButton, 30, 4);
        place (patternMenuButton, 30, 4);
        place (lengthBox, x.length, 8);
    };

    auto placeTransport = [&]
    {
        place (patModeButton, 50, 0);
        place (songModeButton, x.song, 10);
        place (playButton, 48, 4);
        place (recordButton, 36, 4);
        clickButton.getProperties().set ("iconOnly", x.click < 60);
        place (clickButton, x.click, 10);
    };
    auto placeCounter = [&]
    {
        lcd.setCompact (x.lcd < LcdDisplay::preferredWidth);
        lcd.setBounds (bar.removeFromLeft (x.lcd).withSizeKeepingCentre (x.lcd, 44));
        tempoSlider.setBounds (lcd.getTempoArea() + lcd.getPosition());
        {
            auto side = lcd.getSideArea() + lcd.getPosition();
            timeSigButton.setBounds (side.removeFromTop (side.getHeight() / 2).withTrimmedBottom (1));
            tapButton.setBounds (side.withTrimmedTop (1));
        }
        bar.removeFromLeft (10);
    };
    auto placeViews = [&]
    {
        place (playlistWindowButton, 28, 2);
        place (rackWindowButton, 28, 2);
        place (pianoWindowButton, 28, 2);
        place (mixerWindowButton, 28, 8);
    };

    if (prisma)
    {
        undoButton.setVisible (x.undoRedo);
        redoButton.setVisible (x.undoRedo);

        if (x.undoRedo)
        {
            place (undoButton, 32, 4);
            place (redoButton, 32, 10);
        }

        placePattern();
        placeRight (shareButton, x.share, 8);
        sessionPill.setBounds (bar.removeFromRight (x.session).withSizeKeepingCentre (x.session, 38));
        bar.removeFromRight (10);

        // The transport in the middle of the window when there's room, else right after the pattern.
        const int deck = 50 + x.song + 10 + 40 + 6 + 40 + 6 + x.click + 10 + x.lcd;
        bar.setLeft (juce::jlimit (bar.getX(), juce::jmax (bar.getX(), bar.getRight() - deck), getWidth() / 2 - deck / 2));
        place (patModeButton, 50, 0);
        place (songModeButton, x.song, 10);

        for (auto* b : std::initializer_list<juce::Component*> { &playButton, &recordButton })
        {
            b->setBounds (bar.removeFromLeft (40).withSizeKeepingCentre (40, 40));
            bar.removeFromLeft (6);
        }

        clickButton.getProperties().set ("iconOnly", x.click < 60);
        place (clickButton, x.click, 10);
        placeCounter();
    }
    else switch (theme::currentSkin())
    {
        case theme::Skin::orbita:  placePattern();   placeTransport(); placeCounter();   placeViews(); break;
        case theme::Skin::boreal:  placeCounter();   placeTransport(); placeViews();     placePattern(); break;
        case theme::Skin::cabaret: placeViews();     placePattern();   placeTransport(); placeCounter(); break;
        case theme::Skin::vector:  placeTransport(); placeViews();     placePattern();   placeCounter(); break;
        default:                   placeTransport(); placeCounter();   placePattern();   placeViews(); break;
    }

    // From the right: settings, undo/redo, session, focus, share.
    if (! prisma)
    {
        placeRight (settingsButton, 32, 4);
        undoButton.setVisible (x.undoRedo);
        redoButton.setVisible (x.undoRedo);

        if (x.undoRedo)
        {
            placeRight (redoButton, 32, 4);
            placeRight (undoButton, 32, 10);
        }

        separator (false);
        sessionPill.setBounds (bar.removeFromRight (x.session).withSizeKeepingCentre (x.session, 38));
        bar.removeFromRight (10);
        placeRight (shareButton, x.share, 6);
    }

    focusButton.setVisible (false);   // (2.0: nobody is pulled into anyone's playback, so Focus has gone)

    if (lyrics && lyrics->isVisible())
        lyrics->setBounds (r.removeFromRight (juce::jlimit (245, 460, r.getWidth() / 4)).reduced (3, 6));

    // Body (floating panels can go anywhere in it)
    floatArea = r;

    if (prisma)
        r = r.withTrimmedRight (6).withTrimmedBottom (2);   // (the rail and the bar already leave their space)
    else
        r.reduce (8, 8);

    sounds.setVisible (soundsVisible);

    if (soundsVisible)
    {
        if (theme::isOrbita() || theme::isCabaret())
        {
            sounds.setBounds (r.removeFromRight (SoundBrowser::defaultWidth));
            r.removeFromRight (8);
        }
        else
        {
            sounds.setBounds (r.removeFromLeft (SoundBrowser::defaultWidth));
            r.removeFromLeft (8);
        }
    }

    const bool showBrowser = browserShown();
    browser.setVisible (showBrowser);
    showBrowserButton.setVisible (! showBrowser && ! prisma);

    const bool browserOnRight = theme::isBoreal() || theme::isCabaret();
    const int browserWidth = showBrowser ? (prisma ? SoundBrowser::defaultWidth : Browser::defaultWidth) : prisma ? 0 : 20;
    auto browserArea = browserOnRight ? r.removeFromRight (browserWidth) : r.removeFromLeft (browserWidth);
    if (showBrowser)
        browser.setBounds (browserArea);
    else
    {
        theme::setIcon (showBrowserButton, browserOnRight ? theme::Icon::chevronLeft : theme::Icon::chevronRight);
        showBrowserButton.setBounds (browserArea);
    }
    if (browserOnRight)         r.removeFromRight (8);
    else if (browserWidth > 0)  r.removeFromLeft (8);

    // Playlist, rack and the piano roll / mixer / automation tabs - or one of them
    // filling the space (full screen), or the rack's note while it has its own window.
    const bool rackHere = isDocked (Panel::rack), rackFloating = isFloating (Panel::rack);
    auto* rackStrip = placeholders[(int) Panel::rack].get();
    const bool normal = maximised == Maximised::none;

    playlist.setVisible (maximised != Maximised::pianoRoll);
    dock->setVisible (maximised != Maximised::playlist);
    divider1.setVisible (normal && rackHere);
    divider2.setVisible (normal && rackHere);
    dividerNoRack.setVisible (normal && isDetached (Panel::rack));
    dividerRackFloating.setVisible (normal && rackFloating);

    const bool rackOverRoll = rackHere && maximised == Maximised::pianoRoll && rackOverPianoRoll;

    if (rackHere)
        rack.setVisible (normal || rackOverRoll);

    if (rackStrip != nullptr)
    {
        if (isDetached (Panel::rack) && normal)
            addAndMakeVisible (rackStrip);
        else
            rackStrip->setVisible (false);
    }

    if (maximised == Maximised::playlist)
    {
        playlist.setBounds (r);
    }
    else if (maximised == Maximised::pianoRoll)
    {
        // The rack above it if asked for (F6 / the rack button), at most 45% of the height.
        if (rackOverRoll)
        {
            rack.setBounds (r.removeFromTop (juce::jmax (140, juce::roundToInt (r.getHeight() * 0.45))));
            r.removeFromTop (8);
        }

        dock->setBounds (r);
    }
    else if (rackHere)
    {
        juce::Component* panels[] = { &playlist, &divider1, &rack, &divider2, dock.get() };
        panelLayout.layOutComponents (panels, 5, r.getX(), r.getY(), r.getWidth(), r.getHeight(), true, true);
    }
    else if (rackFloating)
    {
        juce::Component* panels[] = { &playlist, &dividerRackFloating, dock.get() };
        panelLayoutRackFloating.layOutComponents (panels, 3, r.getX(), r.getY(), r.getWidth(), r.getHeight(), true, true);
    }
    else
    {
        juce::Component* panels[] = { &playlist, &dividerNoRack, rackStrip, dock.get() };
        panelLayoutNoRack.layOutComponents (panels, 4, r.getX(), r.getY(), r.getWidth(), r.getHeight(), true, true);
    }

    bottomTabs.setBounds (dock->getLocalBounds().reduced (1));

    // Floating panels stay on top (in the order they were), inside the body.
    juce::Array<juce::Component*> floating;

    for (auto* c : getChildren())
        if (auto* f = dynamic_cast<FloatingPanel*> (c))
        {
            f->keepInside();
            floating.add (f);
        }

    for (auto* f : floating)
        f->toFront (false);

    statusBar.toFront (false);   // (a floating panel dragged low goes under it)

    updateWindowButtons();
}

void MainComponent::rememberView()
{
    if (history.size() >= 24) history.erase (history.begin());
    history.push_back ({ state.viewedPattern, state.selectedChannel, state.selectedInsert,
                         state.placeAudioChannel, state.placeAudioClip, playlist.currentView(),
                         bottomTabs.getCurrentTabIndex(), maximised, state.songStartBeat, getCurrentlyFocusedComponent() });
}

void MainComponent::goBack()
{
    auto* edit = state.getEdit();
    if (! edit || history.empty()) return;
    auto h = history.back();
    history.pop_back();
    if (h.pattern.isEmpty() || song::findPattern (*edit, h.pattern).isValid()) state.viewedPattern = h.pattern;
    if (h.channel.isEmpty() || song::findChannel (*edit, h.channel)) state.selectedChannel = h.channel;
    if (h.insert.isEmpty() || song::findInsert (*edit, h.insert)) state.selectedInsert = h.insert;
    if (h.audioChannel.isEmpty() || song::findChannel (*edit, h.audioChannel))
    {
        state.placeAudioChannel = h.audioChannel;
        state.placeAudioClip = h.audioClip;
    }
    state.songStartBeat = h.beat;
    setMaximised (h.size);
    bottomTabs.setCurrentTabIndex (h.tab);
    refresh();
    playlist.restoreView (h.view);
    if (h.focus && h.focus->isShowing())
        h.focus->grabKeyboardFocus();
}

void MainComponent::showActions (bool sectionsOnly)
{
    auto* edit = state.getEdit();
    if (! edit) return;
    auto search = std::make_unique<ActionSearch>();
    auto safe = juce::Component::SafePointer<MainComponent> (this);
    auto root = edit->state;
    auto command = [safe, root] (auto action)
    {
        return [safe, root, action]
        {
            if (safe && safe->state.getEdit() && safe->state.getEdit()->state == root)
                action (*safe, *safe->state.getEdit());
        };
    };
    const juce::String ok;
    if (! sectionsOnly)
    {
        search->add (TRANS ("My lyrics"), "letras estructura lyrics", command ([] (auto& m, auto&) { m.toggleLyrics(); }), {}, ok);
        search->add (TRANS ("Plugin performance"), "cpu performance plugins latencia", command ([] (auto& m, auto&) { m.showPluginPerformance(); }), {}, ok);
        search->add (TRANS ("Back to previous view"), "back volver", command ([] (auto& m, auto&) { m.goBack(); }),
                     {}, history.empty() ? TRANS ("No previous view") : ok);
        search->add (TRANS ("Export audio"), "stems export audio exportar pistas wav mp3 flac",
                     command ([] (auto& m, auto&) { m.showExportDialog(); }), "Ctrl+R",
                     exporter.isRunning() ? TRANS ("Export in progress") : session.isProjectInSafeMode() ? TRANS ("Reopen the project normally to scan or render with external plugins.") : ok);
        search->add (TRANS ("Open song..."), "open project abrir proyecto", command ([] (auto& m, auto&)
        {
            if (m.session.canReplaceSong()) m.openSong();
        }), "Ctrl+O", session.canReplaceSong() ? ok : TRANS ("Only the host can open a song"));
        auto clip = playlist.actionClip();
        auto sid = clip[song::ids::sid].toString();
        search->add (TRANS ("Strip silence (cut the quiet parts out)"), "strip silence quitar silencios recortar",
                     command ([sid] (auto& m, auto&) { m.playlist.stripSelected (sid); }), {},
                     song::isAudioClip (clip) && ! clip.hasProperty ("compGroup") ? ok : TRANS ("Select one audio clip"));
        const auto patternID = clip.isValid() ? clip[song::ids::pattern].toString() : state.getPattern()[song::ids::sid].toString();
        auto pattern = song::findPattern (*edit, patternID);
        juce::StringArray channels;
        if (clip.isValid() && pattern.isValid())
        {
            for (auto* track : song::getChannels (*edit))
                if (! song::isAudioChannel (*track) && ! song::getNotes (pattern, song::getChannelID (*track)).isEmpty())
                    channels.add (song::getChannelID (*track));
        }
        else if (song::isAudioClip (clip))
            channels.add (clip[song::ids::ch].toString());
        else if (! clip.isValid() && state.selectedChannel.isNotEmpty())
            channels.add (state.selectedChannel);

        if (channels.isEmpty())
            search->add (TRANS ("Open insert"), "insert mixer mezclador", {}, {}, TRANS ("Select a channel or pattern clip"));
        for (auto id : channels)
        {
            auto* channel = song::findChannel (*edit, id);
            if (! channel) continue;
            auto label = "  ·  " + channel->getName();
            auto valid = [sid, id, patternID] (auto& m, auto& e)
            {
                if (! song::findChannel (e, id)) return false;
                if (sid.isEmpty()) return true;
                auto c = m.playlist.actionClip();
                if (c[song::ids::sid].toString() != sid) return false;
                if (song::isAudioClip (c)) return c[song::ids::ch].toString() == id;
                return c[song::ids::pattern].toString() == patternID && ! song::getNotes (song::findPattern (e, patternID), id).isEmpty();
            };
            search->add (TRANS ("Open insert") + label, "insert mixer mezclador canal channel",
                         command ([valid, id] (auto& m, auto& e)
            {
                if (! valid (m, e)) return;
                m.rememberView();
                auto* insert = song::resolveRoute (e, *song::findChannel (e, id));
                m.state.selectedChannel = id;
                m.state.selectedInsert = insert ? insert->itemID.toString() : juce::String();
                m.showMixer();
                m.refresh();
            }));
            if (! song::isAudioChannel (*channel) && pattern.isValid())
                search->add (TRANS ("Piano roll") + label, "pattern canal channel patron patrón piano",
                             command ([id, patternID, valid] (auto& m, auto& e)
                {
                    if (! valid (m, e) || ! song::findPattern (e, patternID).isValid()) return;
                    m.rememberView();
                    m.state.viewPattern (patternID);
                    m.state.selectedChannel = id;
                    m.state.rememberChannel();
                    m.showPanel (Panel::pianoRoll);
                    m.refresh();
                }), pattern[song::ids::name].toString());
        }
    }

    auto markers = song::getMarkers (*edit);
    if (markers.isEmpty())
        search->add (TRANS ("Sections"), "markers marcadores", {}, {}, TRANS ("Add a marker on the Playlist ruler"));
    for (auto marker : markers)
    {
        auto id = marker[song::ids::sid].toString();
        auto range = sections::rangeFor (*edit, id, sectionEnds[id]);
        auto name = marker[song::ids::text].toString();
        auto colour = song::getMarkerColour (marker);
        auto bars = state.getBeatsPerBar();
        auto hint = TRANS ("Bars") + " " + juce::String (1 + range.start / bars, 2) + " – " + juce::String (1 + range.end / bars, 2);
        auto title = name + "   ·   ";
        auto keyword = "marker marcador section sección " + name;
        search->add (title + TRANS ("Go to marker"), keyword + " ir go", command ([id] (auto& m, auto& e)
        {
            auto markerNow = song::findMarker (e, id);
            if (! markerNow.isValid()) return;
            m.rememberView();
            if (m.maximised == Maximised::pianoRoll) m.setMaximised (Maximised::none);
            m.playlist.revealBeat (song::getMarkerBeat (markerNow));
        }), hint, {}, colour);
        search->add (title + TRANS ("Loop locally"), keyword + " loop bucle", command ([id] (auto& m, auto& e)
        {
            auto section = sections::rangeFor (e, id, m.sectionEnds[id]);
            if (section.valid()) m.session.playSection (section.start, section.end);
        }), hint, session.isFollowingShare() || session.isRecording() || session.getRecorder().getPunch().isActive()
                      ? TRANS ("Stop recording, Listen and punch first") : ok, colour);
        search->add (title + TRANS ("Duplicate section"), keyword + " duplicate duplicar", command ([id] (auto& m, auto&)
        {
            m.playlist.duplicateSection (id, m.sectionEnds[id]);
        }), hint, {}, colour);
        if (range.last)
            search->add (title + TRANS ("Set end bar"), keyword + " end final", command ([id, safe, root] (auto& m, auto& e)
            {
                auto section = sections::rangeFor (e, id, m.sectionEnds[id]);
                if (! section.last) return;
                auto* w = new juce::AlertWindow (TRANS ("Set end bar"), TRANS ("Loop ends at the start of this bar"),
                                                 juce::MessageBoxIconType::NoIcon, filedialogs::owner (&m));
                w->addTextEditor ("bar", juce::String (1 + (int) std::ceil (section.end / m.state.getBeatsPerBar())));
                w->getTextEditor ("bar")->setInputRestrictions (5, "0123456789");
                w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
                w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
                w->enterModalState (true, juce::ModalCallbackFunction::create ([w, safe, root, id] (int result)
                {
                    if (! safe || result != 1 || ! safe->state.getEdit() || safe->state.getEdit()->state != root) return;
                    auto last = sections::rangeFor (*safe->state.getEdit(), id);
                    double end = (w->getTextEditorContents ("bar").getIntValue() - 1) * safe->state.getBeatsPerBar();
                    if (last.last && end > last.start) safe->sectionEnds[id] = end;
                }), true);
            }), hint, {}, colour);
    }
    auto anchor = sectionsOnly ? juce::Rectangle<int> (8, getHeight() / 2, 1, 1)
                               : juce::Rectangle<int> (getWidth() / 2, 48, 1, 1);
    search.release()->open (*this, anchor);
}
