#include "Invitation.h"
#include "Chrome.h"

using namespace theme::colours;

//==============================================================================
LcdDisplay::LcdDisplay (EditorState& s) : state (s)
{
    setOpaque (false);
    setTooltip (TRANS ("Song position. Right-click: show bars and beats or minutes and seconds"));
    startTimerHz (25);
}

LcdDisplay::~LcdDisplay()   { stopTimer(); }

juce::Rectangle<int> LcdDisplay::getTempoArea() const
{
    return getLocalBounds().withTrimmedLeft (positionWidth()).withTrimmedRight (sideWidth).reduced (6, 0)
                           .withTrimmedTop (15).withTrimmedBottom (3);
}

juce::Rectangle<int> LcdDisplay::getSideArea() const
{
    return getLocalBounds().removeFromRight (sideWidth).reduced (4, 3).withTrimmedLeft (1);
}

juce::String LcdDisplay::positionText (juce::String& timeText) const
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
    {
        timeText = "-:--.---";
        return "---:-:-";
    }

    const bool playing = edit->getTransport().isPlaying();
    const double beat = playing ? juce::jmax (0.0, edit->tempoSequence.toBeats (edit->getTransport().getPosition()).inBeats())
                                : state.getPlayStartBeat();
    const double seconds = playing ? edit->getTransport().getPosition().inSeconds() : state.beatsToSeconds (beat);

    const double barBeats = song::getBeatsPerBar (*edit);
    const int bar = (int) std::floor (beat / barBeats + 1.0e-9) + 1;
    const int beatInBar = (int) std::floor (std::fmod (beat, barBeats) + 1.0e-9) + 1;
    const int step = (int) std::floor (std::fmod (beat, 1.0) * 4.0 + 1.0e-9) + 1;

    const int ms = (int) std::floor (juce::jmax (0.0, seconds) * 1000.0);
    timeText = juce::String (ms / 60000) + ":" + juce::String ((ms / 1000) % 60).paddedLeft ('0', 2) + "."
                + juce::String (ms % 1000).paddedLeft ('0', 3);

    return juce::String (bar).paddedLeft ('0', 3) + ":" + juce::String (beatInBar) + ":" + juce::String (step);
}

void LcdDisplay::timerCallback()
{
    juce::String time;
    const auto text = positionText (time) + time;

    if (text != lastText)
    {
        lastText = text;
        repaint (getLocalBounds().withWidth (positionWidth()));
    }
}

void LcdDisplay::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    const auto scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int w = juce::roundToInt (getWidth() * scale), h = juce::roundToInt (getHeight() * scale);
    if (w <= 0 || h <= 0)
        return;

    // Share the glass across counters, independent of the changing digits.
    const auto key = juce::String ("CotoLCD/") + juce::String ((int) theme::currentSkin()) + "/" + juce::String (w) + "/" + juce::String (h) + "/" + juce::String (scale, 3);
    auto glass = juce::ImageCache::getFromHashCode (key.hashCode64());
    if (theme::isPrisma())
    {
        // No display: the numbers stand on the bar itself.
    }
    else if (theme::isVector() || theme::isCabaret())
    {
        g.setColour (lcd);
        g.fillRect (r);
        g.setColour (accent.withAlpha (theme::isVector() ? 0.5f : 0.75f));
        if (theme::isVector())
            g.fillRect (r.withWidth (3));
        else
        {
            g.drawRect (r, 1);
            g.drawRect (r.reduced (3), 1);
        }
    }
    else if (theme::isOrbita())
    {
        g.setColour (bg);
        g.fillRoundedRectangle (r, 3);
        g.setColour (lcd);
        g.fillRect (r.reduced (2));
        g.setColour (lcdText.withAlpha (0.055f));
        for (int y = 3; y < getHeight() - 2; y += 3)
            g.fillRect (3, y, getWidth() - 6, 1);
    }
    else if (theme::currentSkin() == theme::Skin::nocturno)
    {
        g.setColour (lcd);
        g.fillRoundedRectangle (r, theme::studio::large);
    }
    else if (! glass.isValid())
    {
        glass = juce::Image (juce::Image::ARGB, w, h, true);
        juce::Graphics face (glass);
        face.addTransform (juce::AffineTransform::scale (scale));
        face.setGradientFill (juce::ColourGradient (lcd, 0, 0, lcd.overlaidWith (theme::studio::glowAqua()), 0, r.getBottom() * 1.7f, false));
        face.fillRoundedRectangle (r, theme::studio::large);
        juce::ColourGradient reflection (lcdText.withAlpha (0.0f), 0, 0, lcdText.withAlpha (0.0f),
                                         r.getWidth() * 0.7f, r.getHeight(), false);
        reflection.addColour (0.28, lcdText.withAlpha (0.055f));
        reflection.addColour (0.31, lcdText.withAlpha (0.008f));
        face.setGradientFill (reflection);
        face.fillRoundedRectangle (r, theme::studio::large);
        face.setColour (theme::studio::strong());
        face.drawRoundedRectangle (r, theme::studio::large, 1.0f / scale);
        juce::ImageCache::addImageToCache (glass, key.hashCode64());
    }
    if (glass.isValid())
        g.drawImage (glass, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);

    juce::String time;
    const auto pos = positionText (time);
    auto area = getLocalBounds().reduced (12, 3);

    auto label = [&g] (juce::Rectangle<int> a, const juce::String& t)
    {
        g.setColour (lcdMuted);
        g.setFont (theme::type::caption());
        g.drawText (t, a.removeFromTop (12), juce::Justification::bottomLeft, false);
    };

    // The big number is bars (default) or minutes:seconds; the small box shows the other.
    const auto bigText   = timeFirst ? time : pos;
    const auto smallText = timeFirst ? pos : time;
    const auto bigLabel   = timeFirst ? TRANS ("TIME") : TRANS ("BAR");
    const auto smallLabel = timeFirst ? TRANS ("BAR") : TRANS ("TIME");

    auto posArea = area.removeFromLeft (104);
    label (posArea, bigLabel);
    g.setColour (lcdText);
    g.setFont (theme::isPrisma() ? theme::mono (24.0f, true) : theme::type::display());
    g.drawFittedText (bigText, posArea.withTrimmedTop (12), juce::Justification::centredLeft, 1, 0.8f);

    g.setColour (juce::Colours::white.withAlpha (0.08f));
    g.fillRect (area.removeFromLeft (1).withTrimmedTop (4).withTrimmedBottom (4));

    if (! compact)
    {
        area.removeFromLeft (10);
        auto timeArea = area.removeFromLeft (86);
        label (timeArea, smallLabel);
        g.setColour (lcdText);
        g.setFont (theme::mono (15.0f));
        g.drawFittedText (smallText, timeArea.withTrimmedTop (12), juce::Justification::centredLeft, 1, 0.8f);

        g.setColour (juce::Colours::white.withAlpha (0.08f));
        g.fillRect (area.removeFromLeft (1).withTrimmedTop (4).withTrimmedBottom (4));
    }

    area.removeFromLeft (8);
    label (area, "BPM");

    // The column with the time signature and tap tempo buttons.
    g.setColour (juce::Colours::white.withAlpha (0.08f));
    g.fillRect (getLocalBounds().removeFromRight (sideWidth).removeFromLeft (1).withTrimmedTop (7).withTrimmedBottom (7));
}

void LcdDisplay::mouseDown (const juce::MouseEvent& e)
{
    if (! e.mods.isPopupMenu())
        return;

    juce::PopupMenu m;
    m.addSectionHeader (TRANS ("Counter shows"));
    m.addItem (1, TRANS ("Bars and beats (bar.beat.step)"), true, ! timeFirst);
    m.addItem (2, TRANS ("Minutes and seconds (min:sec.ms)"), true, timeFirst);

    juce::Component::SafePointer<LcdDisplay> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int result)
    {
        if (safe == nullptr || result == 0)
            return;

        safe->setTimeFirst (result == 2);

        if (safe->onTimeFirstChanged)
            safe->onTimeFirstChanged (safe->timeFirst);
    });
}

//==============================================================================
SessionPill::SessionPill (collab::Session& s) : juce::Button ("session"), session (s)
{
    setTooltip (TRANS ("Your session: host one or join a friend's (click)"));
}

void SessionPill::refreshLatency()
{
    const int latency = session.getRoundTripMs();
    if (latency != lastLatency)
    {
        lastLatency = latency;
        repaint();
    }
}

// Asking the system for its network interfaces is slow, and the badge blinks while it waits.
juce::String SessionPill::tailscaleAddress()
{
    const auto now = juce::Time::getMillisecondCounter();

    if (tailscaleChecked == 0 || now - tailscaleChecked > 5000)
    {
        tailscaleChecked = juce::jmax ((juce::uint32) 1, now);
        tailscale = collab::Session::findTailscaleAddress();
    }

    return tailscale;
}

void SessionPill::paintButton (juce::Graphics& g, bool over, bool down)
{
    using Mode = collab::Session::Mode;
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    const auto back = theme::isPrisma() ? panel : well;
    theme::surface (g, r, down ? theme::studio::pressed (back) : over ? theme::studio::hover (back) : back,
                    theme::isPrisma() ? r.getHeight() * 0.5f : theme::studio::large, theme::Elevation::raised);
    if (hasKeyboardFocus (true))
    {
        g.setColour (accent);
        g.drawRoundedRectangle (r, theme::studio::large, theme::studio::iconStroke);
    }

    auto area = getLocalBounds().reduced (6, 4);
    const auto people = session.getPeople();
    const auto mode = session.getMode();

    // Coloured initials, overlapping a little.
    auto avatars = area.removeFromLeft (juce::jmin (4, juce::jmax (1, people.size())) * 17 + 7).toFloat();
    float x = avatars.getX();

    for (int i = 0; i < juce::jmin (4, people.size()); ++i)
    {
        const auto circle = juce::Rectangle<float> (x, avatars.getCentreY() - 12.0f, 24.0f, 24.0f);
        g.setColour (well);
        g.fillEllipse (circle);
        auto tint = people[i].colour.isTransparent() ? accent : people[i].colour;
        g.setColour (tint);
        g.fillEllipse (circle.reduced (2.0f));
        g.setColour (theme::inkOn (tint));
        g.setFont (theme::ui (11.0f, theme::Weight::bold));
        g.drawText (people[i].name.substring (0, 1).toUpperCase(), circle, juce::Justification::centred, false);
        x += 17.0f;
    }

    area.removeFromLeft (6);
    auto top = area.removeFromTop (area.getHeight() / 2);

    // Status: green dot = connected and in sync, amber = checking, grey = offline.
    const auto dot = mode == Mode::offline ? dim : (mode == Mode::connecting || ! session.isInSync()) ? amber : green;
    const auto led = area.getWidth() < 48 ? juce::Rectangle<float> (7, 7).withCentre (area.getUnion (top).toFloat().getCentre())
                                          : top.removeFromLeft (8).toFloat().withSizeKeepingCentre (7, 7).translated (0, 1);
    if (dot == green)
    {
        const float pulse = theme::animationsOn() ? (float) std::sin (juce::Time::getMillisecondCounterHiRes() * 0.004) : 0;
        g.setColour (theme::studio::glowGreen().withMultipliedAlpha (1.0f + 0.5f * pulse));
        g.fillEllipse (led.expanded (2.0f + pulse));
    }
    g.setColour (dot);
    g.fillEllipse (led);
    top.removeFromLeft (5);

    if (area.getWidth() < 48)
        return;     // a narrow window: the faces and the light say it (a click opens the words)

    juce::String status, detail;

    const int ms = session.getRoundTripMs();
    switch (mode)
    {
        case Mode::offline:     status = session.getStatusText();  detail = TRANS ("Click to host or join"); break;
        case Mode::connecting:  status = session.getStatusText(); break;
        case Mode::hosting:
        {
            status = TRANS ("Hosting") + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (people.size()) + " "
                      + (people.size() == 1 ? TRANS ("person") : TRANS ("people"));
            const auto ts = ms < 0 ? tailscaleAddress() : juce::String();
            detail = ts.isNotEmpty() ? ts : TRANS ("waiting for friends");
            break;
        }
        case Mode::joined:
            status = TRANS ("Joined") + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (people.size()) + " " + TRANS ("people");
            detail = session.isInSync() ? TRANS ("in sync") : TRANS ("checking sync...");
            break;
    }

    const bool showRtt = ms >= 0 && (mode == Mode::hosting || session.isInSync());
    if (showRtt)
    {
        const auto value = ms == 0 ? juce::String ("<1") : juce::String (ms);
        detail = TRANS ("{N} ms").replace ("{N}", value);
        if (area.getWidth() >= 82)
            detail = (mode == Mode::hosting ? TRANS ("Max RTT") : TRANS ("RTT")) + " " + detail;
    }

    g.setColour (theme::colours::text);
    g.setFont (theme::ui (11.5f, theme::Weight::bold));
    g.drawText (status, top, juce::Justification::bottomLeft, true);
    g.setColour (muted);
    g.setFont (showRtt || mode == Mode::hosting ? theme::mono (10.5f) : theme::ui (10.5f));
    g.drawText (detail, area, juce::Justification::topLeft, true);
}

//==============================================================================
SessionPanel::SessionPanel (collab::Session& s, juce::PropertiesFile& p, Callbacks c)
    : session (s), settings (p), callbacks (std::move (c))
{
    using Mode = collab::Session::Mode;
    const bool offline = session.getMode() == Mode::offline && ! session.isReconnecting();

    portEditor.setText (settings.getValue ("port", "47800"), false);
    portEditor.setInputRestrictions (5, "0123456789");
    portEditor.setJustification (juce::Justification::centred);
    addressEditor.setText (settings.getValue ("address", "127.0.0.1"), false);
    addressEditor.setTextToShowWhenEmpty ("100.x.y.z", dim);

    theme::setStyle (hostButton, "accent");
    theme::setIcon (hostButton, theme::Icon::share);
    theme::setIcon (joinButton, theme::Icon::link);

    auto close = [this]
    {
        if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };

    hostButton.onClick = [this, close]
    {
        settings.setValue ("port", portEditor.getText());

        if (callbacks.host)
            callbacks.host (portEditor.getText().getIntValue());

        close();
    };

    auto preview = [this, offline]
    {
        auto target = collab::Invitation::parse (addressEditor.getText().trim(), portEditor.getText());
        auto label = target.address + ":" + juce::String (target.port);
        if (target.protocol != 0)
            label = target.name + "  " + label + "  ·  " + TRANS ("Protocol") + " " + juce::String (target.protocol)
                    + (target.protocol == collab::Session::protocolVersion ? " (OK)" : " != " + juce::String (collab::Session::protocolVersion));
        destination.setText (target.port == 0 ? TRANS ("Invalid invitation or port") : label, juce::dontSendNotification);
        joinButton.setEnabled (offline && target.port != 0 && ! session.isRecording() && ! session.getRecorder().isBusy());
        hostButton.setEnabled (offline && collab::Invitation::validPort (portEditor.getText()));
    };
    addressEditor.onTextChange = portEditor.onTextChange = preview;
    recent.setTextWhenNothingSelected (TRANS ("Recent hosts"));
    for (int i = 0; i < 5; ++i)
    {
        auto key = "recentHost" + juce::String (i);
        auto address = settings.getValue (key);
        auto port = settings.getValue (key + "Port");
        if (address.isEmpty() || ! collab::Invitation::validPort (port))
            continue;
        endpoints.add (address + "\t" + port);
        recent.addItem (settings.getValue (key + "Name") + "  " + address + ":" + port, endpoints.size());
    }
    recent.onChange = [this]
    {
        auto item = endpoints[recent.getSelectedItemIndex()];
        addressEditor.setText (item.upToFirstOccurrenceOf ("\t", false, false));
        portEditor.setText (item.fromFirstOccurrenceOf ("\t", false, false));
    };
    joinButton.onClick = [this, close]
    {
        auto target = collab::Invitation::parse (addressEditor.getText().trim(), portEditor.getText());
        if (target.port == 0 || session.isRecording() || session.getRecorder().isBusy())
            return;

        settings.setValue ("port", target.port);
        settings.setValue ("address", target.address);
        auto name = target.name;
        int index = endpoints.indexOf (target.address + "\t" + juce::String (target.port));
        if (index >= 0 && name.isEmpty())
            name = settings.getValue ("recentHost" + juce::String (index) + "Name");
        for (int i = index < 0 ? 4 : index; i > 0; --i)
            for (auto suffix : { "", "Name", "Port" })
                settings.setValue ("recentHost" + juce::String (i) + suffix,
                                   settings.getValue ("recentHost" + juce::String (i - 1) + suffix));
        settings.setValue ("recentHost0", target.address);
        settings.setValue ("recentHost0Port", target.port);
        settings.setValue ("recentHost0Name", name);
        if (callbacks.join)
            callbacks.join (target.address, target.port);
        close();
    };

    leaveButton.onClick = [this, close]
    {
        if (callbacks.leave)
            callbacks.leave();

        close();
    };

    invite = collab::Session::findTailscaleAddress();
    copyButton.onClick = [this] { juce::SystemClipboard::copyTextToClipboard (
        collab::Invitation { invite, session.getUserName(), session.hostPort(), collab::Session::protocolVersion }.encode()); };
    copyButton.setButtonText (TRANS ("Copy invitation"));
    copyButton.setTooltip (TRANS ("Private network address only. Anyone on the network may connect."));
    addAndMakeVisible (destination);
    addAndMakeVisible (recent);
    recent.setEnabled (offline);
    if (session.isReconnecting())
        leaveButton.setButtonText (TRANS ("Cancel reconnect"));

    for (auto* c : std::initializer_list<juce::Component*> { &portEditor, &addressEditor, &hostButton, &joinButton, &leaveButton, &copyButton })
        addAndMakeVisible (c);

    hostButton.setEnabled (offline);
    joinButton.setEnabled (offline);
    portEditor.setEnabled (offline);
    addressEditor.setEnabled (offline);
    leaveButton.setVisible (! offline);
    copyButton.setVisible (invite.isNotEmpty() && session.getMode() == Mode::hosting);
    preview();
    setSize (410, offline ? 280 : 326);
}

void SessionPanel::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().reduced (16, 12);
    g.setColour (text);
    g.setFont (theme::ui (15.0f, theme::Weight::bold));
    g.drawText (TRANS ("Session"), r.removeFromTop (22), juce::Justification::centredLeft, false);

    g.setColour (muted);
    g.setFont (theme::ui (12.0f));
    g.drawFittedText (session.getStatusText(), r.removeFromTop (34), juce::Justification::topLeft, 2);

    auto heading = [&g] (juce::Rectangle<int> a, const juce::String& t)
    {
        g.setColour (muted);
        g.setFont (theme::ui (10.5f, theme::Weight::bold));
        g.drawText (t.toUpperCase(), a, juce::Justification::bottomLeft, false);
    };

    heading (juce::Rectangle<int> (16, 76, 200, 16), TRANS ("Host - your friends join you"));
    heading (juce::Rectangle<int> (16, 150, 200, 16), TRANS ("Join a friend"));

    g.setColour (muted);
    g.setFont (theme::ui (12.0f));
    g.drawText (TRANS ("Port"), 16, 98, 40, 28, juce::Justification::centredLeft);

    if (invite.isNotEmpty())
    {
        g.setColour (text);
        g.setFont (theme::ui (12.0f));
        g.drawText (TRANS ("They type:"), 16, 128, 70, 18, juce::Justification::centredLeft);
        g.setColour (accent);
        g.setFont (theme::mono (12.5f, true));
        g.drawText (invite, 86, 128, 140, 18, juce::Justification::centredLeft);
    }
    else
    {
        g.setColour (dim);
        g.setFont (theme::ui (11.5f));
        g.drawText (TRANS ("(over the internet: Tailscale, see the README)"), 16, 128, 300, 18, juce::Justification::centredLeft);
    }
}

void SessionPanel::resized()
{
    portEditor.setBounds (56, 98, 70, 28);
    hostButton.setBounds (getWidth() - 16 - 120, 98, 120, 28);
    copyButton.setBounds (getWidth() - 16 - 148, 127, 148, 22);
    destination.setBounds (12, 203, getWidth() - 24, 30);
    recent.setBounds (16, 236, getWidth() - 32, 26);
    addressEditor.setBounds (16, 172, getWidth() - 32 - 96, 30);
    joinButton.setBounds (getWidth() - 16 - 88, 172, 88, 30);
    leaveButton.setBounds (16, getHeight() - 16 - 30, getWidth() - 32, 30);
}

//==============================================================================
StatusBar::StatusBar (te::Engine& e, collab::Session& s) : engine (e), session (s)
{
    setOpaque (true);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip (TRANS ("Click to see every message"));
    timerCallback();
    startTimerHz (2);
}

StatusBar::~StatusBar()   { stopTimer(); }

void StatusBar::setMessage (const juce::String& m)
{
    message = m;
    repaint (messageArea);
}

void StatusBar::setPlaying (const juce::String& p)
{
    if (p != playing)
    {
        playing = p;
        repaint();
    }
}

void StatusBar::timerCallback()
{
    const auto cpu = TRANS ("CPU") + " " + juce::String (juce::roundToInt (engine.getDeviceManager().getCpuUsage() * 100.0)) + "%";
    juce::String device = TRANS ("no sound card");

    if (auto* d = engine.getDeviceManager().deviceManager.getCurrentAudioDevice())
        device = d->getTypeName() + juce::String::fromUTF8 (" \xc2\xb7 ") + d->getName().substring (0, 28)
                  + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (d->getCurrentSampleRate() / 1000.0, 1) + " kHz"
                  + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (d->getCurrentBufferSizeSamples());

    if (cpu != cpuText || device != deviceText)
    {
        cpuText = cpu;
        deviceText = device;
        repaint();
    }
}

void StatusBar::paint (juce::Graphics& g)
{
    using Mode = collab::Session::Mode;
    g.fillAll (theme::isPrisma() ? bg : panel);
    g.setColour (theme::isPrisma() ? bg : line);
    g.fillRect (0, 0, getWidth(), 1);

    auto r = getLocalBounds().reduced (12, 0).withTrimmedTop (1);
    g.setFont (theme::ui (11.5f));

    // Right side, from the right.
    auto item = [&r, &g] (const juce::String& t, juce::Colour c, juce::Font f)
    {
        const int w = (int) juce::GlyphArrangement::getStringWidth (f, t) + 2;
        g.setColour (c);
        g.setFont (f);
        g.drawText (t, r.removeFromRight (w), juce::Justification::centredRight, false);
        r.removeFromRight (16);
    };

    item ("COTOSTUDIO " + juce::JUCEApplicationBase::getInstance()->getApplicationVersion(), text, theme::ui (11.5f, theme::Weight::bold));
    item (deviceText, muted, theme::ui (11.5f));
    item (cpuText, muted, theme::ui (11.5f));

    const auto mode = session.getMode();
    const bool synced = mode != Mode::offline && session.isInSync();

    if (mode != Mode::offline)
    {
        const auto t = synced ? TRANS ("In sync") : TRANS ("Checking sync...");
        const auto f = theme::ui (11.5f, theme::Weight::semibold);
        const int w = (int) juce::GlyphArrangement::getStringWidth (f, t) + 16;
        auto a = r.removeFromRight (w);
        g.setColour (synced ? green : amber);
        theme::drawIcon (g, synced ? theme::Icon::check : theme::Icon::wave, a.removeFromLeft (14).toFloat().withSizeKeepingCentre (12.0f, 12.0f),
                         synced ? green : amber, 2.0f);
        g.setFont (f);
        g.drawText (t, a, juce::Justification::centredRight, false);
        r.removeFromRight (16);
    }

    if (playing.isNotEmpty())
        item (playing, accent, theme::ui (11.5f, theme::Weight::semibold));

    messageArea = r;
    g.setColour (text.withAlpha (0.85f));
    g.setFont (theme::ui (11.5f));
    g.drawText (message, r, juce::Justification::centredLeft, true);
}

void StatusBar::mouseUp (const juce::MouseEvent& e)
{
    if (messageArea.contains (e.getPosition()) && onShowLog)
        onShowLog();
}
