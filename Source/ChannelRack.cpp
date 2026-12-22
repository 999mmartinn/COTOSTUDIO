#include "ChannelRack.h"
#include "PatternCompiler.h"
#include "FileDialogs.h"
#include "DrumSynthPlugin.h"
#include "SamplerPlugin.h"
#include "FileImport.h"
#include "Look.h"
#include "Mixer.h"

static const juce::Colour& stepOff = theme::colours::stepOff, &stepOffAlt = theme::colours::stepOffAlt;


namespace
{
void drawPad (juce::Graphics& g, juce::Rectangle<float> r, int step, juce::Colour ink, bool on, bool playing)
{
    using namespace theme::colours;
    const auto centre = r.getCentre();
    const float diameter = juce::jmin (r.getWidth(), r.getHeight()) - 2;
    const auto base = step % 8 < 4 ? theme::colours::stepOff : theme::colours::stepOffAlt;
    if (theme::isBoreal())
    {
        const auto disc = r.withSizeKeepingCentre (diameter, diameter);
        g.setColour (playing ? text : base);
        g.fillEllipse (disc);
        g.setGradientFill (juce::ColourGradient (on ? ink.brighter (0.25f) : button, centre.x, disc.getY(),
                                                 on ? ink : well, centre.x, disc.getBottom(), false));
        g.fillEllipse (disc.reduced (2));
        g.setColour (on ? bg : muted.withAlpha (0.5f));
        const float dot = on ? 6.0f : 2.0f;
        g.fillEllipse (disc.withSizeKeepingCentre (dot, dot));
    }
    else if (theme::isCabaret())
    {
        auto jewel = r.reduced (1, 2);
        g.setColour (on ? ink : base);
        g.fillRoundedRectangle (jewel, 5);
        g.setColour (playing ? text : on ? accent : lcdText.withAlpha (0.22f));
        g.drawRoundedRectangle (jewel.reduced (1), 4, playing ? 2 : 1);
        const float size = on ? 5.0f : 2.5f;
        juce::Path diamond;
        diamond.addPolygon (centre, 4, size);
        g.setColour (on ? bg : accent.withAlpha (0.65f));
        g.fillPath (diamond);
    }
    else
    {
        const auto pad = r.reduced (0, 2);
        g.setColour (on ? ink : base);
        g.fillRect (pad);
        g.setColour (on ? bg : dim.withAlpha (0.55f));
        g.fillRect (pad.reduced (2).withHeight (on ? 4.0f : 1.0f));
        if (on && pad.getWidth() > 14)
            for (int i = 0; i < 3; ++i)
                g.fillRect (pad.getX() + 3 + i * 4, pad.getBottom() - 7, 2.0f, 4.0f);
        if (playing)
        {
            g.setColour (accent);
            g.drawRect (r, 2);
        }
    }
}

// Printed details stay below the hit targets and adapt to the unused rack height.
void drawSignature (juce::Graphics& g, juce::Rectangle<float> area, int steps)
{
    using namespace theme::colours;
    const auto mid = area.getCentre();
    g.setFont (theme::mono (14, true).withExtraKerningFactor (0.16f));
    g.setColour (accent);
    if (theme::isBoreal())
    {
        g.drawText ("BOREAL", area.removeFromLeft (108), juce::Justification::centredLeft);
        for (int i = 0; i < 9; ++i)
        {
            juce::Path wave;
            const float h = area.getHeight() * 0.06f * (i - 4);
            wave.startNewSubPath (area.getX(), mid.y + h * 0.28f);
            wave.cubicTo (area.getX() + area.getWidth() * 0.35f, mid.y + h * 3.2f,
                          area.getRight() - area.getWidth() * 0.34f, mid.y - h * 3.2f,
                          area.getRight(), mid.y - h * 0.28f);
            g.setColour (accent.interpolatedWith (sky, i / 8.0f).withAlpha (0.78f));
            g.strokePath (wave, juce::PathStrokeType (1.25f));
        }
    }
    else if (theme::isCabaret())
    {
        g.setFont (theme::ui (15, theme::Weight::bold).withExtraKerningFactor (0.28f));
        g.drawText ("CABARET", area, juce::Justification::centred);
        for (float dir : { -1.0f, 1.0f })
            for (int i = -2; i <= 2; ++i)
            {
                const float end = area.getWidth() / 2 - std::abs (i) * 24;
                g.setColour (i == 0 ? accent : lcdText.withAlpha (0.66f));
                g.drawLine (mid.x + dir * 65, mid.y + i * 2, mid.x + dir * end, mid.y + i * 6, 1);
                juce::Path gem;
                gem.addPolygon ({ mid.x + dir * end, mid.y + i * 6 }, 4, 3);
                g.fillPath (gem);
            }
    }
    else
    {
        g.drawText ("VECTOR  /  " + juce::String (steps).paddedLeft ('0', 2), area.removeFromLeft (160),
                    juce::Justification::centredLeft);
        for (int i = 0; i < steps && i < 128; ++i)
        {
            const float pitch = area.getWidth() / juce::jmin (128, steps);
            g.setColour (i % 4 == 0 ? accent : line);
            g.fillRect (area.getX() + pitch * i, mid.y - 7, juce::jmax (1.0f, pitch - 3), 14.0f);
        }
    }
}
}

//==============================================================================
class ChannelRack::Row  : public juce::Component
{
public:
    Row (ChannelRack& r, const juce::String& id, int idx) : rack (r), channelID (id), index (idx)
    {
        for (auto* s : { &volume, &pan })
        {
            s->setWantsKeyboardFocus (true);
            s->setMouseClickGrabsKeyboardFocus (false);
            s->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            s->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            s->setRange (0.0, 1.0);
            s->setColour (juce::Slider::rotarySliderFillColourId, EditorState::channelColour (index));
            s->onDragStart = [this] { rack.state.beginAction(); };
            s->setLookAndFeel (&knobLook());
            addAndMakeVisible (s);
        }

        volume.setTooltip (TRANS ("Volume (right-click: reset to 0 dB, or automate it)"));
        pan.setTooltip (TRANS ("Pan (right-click: reset to centre, or automate it)"));
        pan.getProperties().set ("bipolar", true);
        pan.removeColour (juce::Slider::rotarySliderFillColourId);
        rack.state.enableAutomation (volume, [this] { return (te::Plugin*) getVolume(); }, "volume");
        rack.state.enableAutomation (pan, [this] { return (te::Plugin*) getVolume(); }, "pan");
        volume.describeDefault = [] { return juce::String ("0 dB"); };
        pan.describeDefault = [] { return TRANS ("centre"); };
        volume.setDoubleClickReturnValue (true, 0.0);   // replaced in refresh() with the real default
        pan.setDoubleClickReturnValue (true, 0.5);

        volume.onValueChange = [this]
        {
            if (auto* v = getVolume())
                v->volParam->setNormalisedParameter ((float) volume.getValue(), juce::sendNotification);
        };

        pan.onValueChange = [this]
        {
            if (auto* v = getVolume())
                v->panParam->setNormalisedParameter ((float) pan.getValue(), juce::sendNotification);
        };

        mute.setClickingTogglesState (false);
        theme::setStyle (mute, "led");
        mute.setTooltip (TRANS ("Click: mute (for everyone). Right-click: solo (only what you hear)"));
        mute.onClick = [this]
        {
            auto* t = getTrack();

            if (t == nullptr)
                return;

            if (mute.wasRightClick())
            {
                // Solo is personal, like FL's right-click on the mute light.
                if (! rack.state.session.toggleSolo (channelID, false))
                    rack.state.session.logMessage (rack.state.session.getShareOwnerName()
                                                    + " controls what you hear right now (leave their share to solo)");

                rack.refresh();
                return;
            }

            rack.state.beginAction();
            t->setMute (! t->isMuted (false));
        };

        name.onClick = [this]
        {
            if (name.wasRightClick())
                rack.showChannelMenu (channelID);
            else
                select();
        };

        name.setTooltip (TRANS ("Click: select (piano roll below). Right-click: edit sound, effects, rename, delete. Audio channels: drag onto the playlist to place the file. Drop a sound from your folders here to give a sampler channel a new sound"));
        name.addMouseListener (this, false);   // to start dragging audio channels
        addAndMakeVisible (mute);
        addAndMakeVisible (name);

        route.setTooltip (TRANS ("Mixer insert this channel plays into (M = master). Click to change, or make a new insert"));
        route.onClick = [this]
        {
            if (auto* t = getTrack())
                Mixer::showRouteMenu (rack.state, *t, &route);
        };
        addAndMakeVisible (route);
    }

    te::AudioTrack* getTrack() const
    {
        auto* edit = rack.state.getEdit();
        return edit != nullptr ? song::findChannel (*edit, channelID) : nullptr;
    }

    te::VolumeAndPanPlugin* getVolume() const
    {
        auto* t = getTrack();
        return t != nullptr ? song::getVolumePlugin (*t) : nullptr;
    }

    void select()
    {
        rack.state.selectedChannel = channelID;

        // An audio channel becomes what the playlist places on click; any other
        // channel means you're working on patterns again.
        rack.state.placeAudioChannel = isAudio() ? channelID : juce::String();
        rack.state.placeAudioClip = {};   // (picked in the rack: the whole file)

        if (rack.state.onSelectionChanged)
            rack.state.onSelectionChanged();
    }

    void refresh()
    {
        auto* t = getTrack();

        if (t == nullptr)
            return;

        auto* compiler = rack.state.session.getCompiler();
        const bool frozen = compiler && compiler->frozen.audible (channelID);
        if (frozen && juce::Time::getMillisecondCounter() - revisionChecked > 1000)
        {
            revisionChecked = juce::Time::getMillisecondCounter();
            outdated = compiler->frozen.selected (channelID).source != freeze::revision (t->edit, *t);
        }
        const auto* sampler = dynamic_cast<SamplerPlugin*> (song::getInstrument (*t));
        const bool unreadable = sampler && sampler->hasLoadError();
        name.setButtonText (juce::String (unreadable ? "! " : "") + (frozen ? (outdated ? TRANS ("Outdated") : TRANS ("Render")) + juce::String::fromUTF8 (" · ")
                                    : juce::String()) + t->getName());
        const bool selected = rack.state.getSelectedChannel() == t;
        name.setColour (juce::TextButton::buttonColourId,
                        selected ? EditorState::channelColour (index) : theme::colours::well);
        name.setColour (juce::TextButton::textColourOffId, selected ? theme::colours::accentText : theme::colours::text);
        theme::setIcon (name, (sampler || song::isAudioChannel (*t)) ? theme::Icon::wave : theme::Icon::none);

        if (auto* edit = rack.state.getEdit())
        {
            auto* dest = song::resolveRoute (*edit, *t);
            route.setButtonText (dest != nullptr ? juce::String (song::getInsertNumber (*edit, *dest)) : juce::String ("M"));
            route.setColour (juce::TextButton::buttonColourId, dest != nullptr ? theme::colours::accentSoft : theme::colours::well);
            route.setColour (juce::TextButton::textColourOffId, dest != nullptr ? theme::mark() : theme::colours::muted);
        }

        // Light: green = on, grey = muted, yellow = soloed, dark = silent here because of a solo.
        const bool muted = t->isMuted (false);
        const bool soloed = rack.state.session.isSoloed (channelID);
        const bool silenced = rack.state.session.isSilencedBySolo (channelID);
        mute.setButtonText ({});
        mute.setColour (juce::TextButton::buttonColourId, muted ? theme::colours::dim.withAlpha (0.6f)
                                                        : soloed ? theme::colours::amber
                                                        : silenced ? theme::colours::green.withAlpha (0.25f)
                                                                   : theme::colours::green);

        if (auto* v = getVolume())
        {
            if (! volume.isMouseButtonDown())
                volume.setValue (v->volParam->getCurrentNormalisedValue(), juce::dontSendNotification);

            if (! pan.isMouseButtonDown())
                pan.setValue (v->panParam->getCurrentNormalisedValue(), juce::dontSendNotification);

            auto range = v->volParam->getValueRange();
            volume.setDoubleClickReturnValue (true, (te::decibelsToVolumeFaderPosition (0.0f) - range.getStart()) / juce::jmax (0.0001f, range.getLength()));
        }

        // Only what changed is drawn again: this runs for every row, several times a second.
        const auto pattern = rack.state.getPattern();
        const bool audio = song::isAudioChannel (*t);
        auto steps = audio || ! pattern.isValid() ? std::vector<bool>()
                                                  : song::getSteps (pattern, channelID, song::getNumSteps (pattern));

        if (audio != shownAudio || steps != shownSteps)
        {
            shownAudio = audio;
            shownSteps = std::move (steps);
            repaint();
        }

        movePlayhead();
    }

    /** Draws again only the two steps the playhead left and reached. */
    void movePlayhead()
    {
        const int playhead = rack.state.getPlayheadStep();

        if (playhead == shownPlayhead)
            return;

        const int numSteps = (int) shownSteps.size();

        for (int s : { shownPlayhead, playhead })
            if (juce::isPositiveAndBelow (s, numSteps))
                repaint (stepBounds (s, numSteps).getSmallestIntegerContainer().expanded (1, 3));

        shownPlayhead = playhead;
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (2, 3);
        mute.setBounds (r.removeFromLeft (16).withSizeKeepingCentre (16, 16));
        r.removeFromLeft (4);
        volume.setBounds (r.removeFromLeft (28));
        pan.setBounds (r.removeFromLeft (28));
        r.removeFromLeft (6);
        route.setBounds (r.removeFromLeft (30));
        r.removeFromLeft (6);
        name.setBounds (r.removeFromLeft (stepsX - 2 - 16 - 4 - 56 - 6 - 30 - 6 - 10));
    }

    juce::Rectangle<float> stepBounds (int step, int numSteps) const
    {
        const float x0 = (float) stepsX, w = (float) (getWidth() - stepsX - 4) / (float) numSteps;
        return { x0 + step * w, 3.0f, w, (float) getHeight() - 6.0f };
    }

    int stepAt (juce::Point<float> p, int numSteps) const
    {
        if (p.x < stepsX)
            return -1;

        const float w = (float) (getWidth() - stepsX - 4) / (float) numSteps;
        return juce::jlimit (0, numSteps - 1, (int) ((p.x - stepsX) / w));
    }

    bool isAudio() const
    {
        auto* t = getTrack();
        return t != nullptr && song::isAudioChannel (*t);
    }

    void paint (juce::Graphics& g) override
    {
        auto pattern = rack.state.getPattern();

        if (isAudio())
        {
            // Audio channels play their clips from the playlist, not from patterns.
            auto r = getLocalBounds().withTrimmedLeft (stepsX).reduced (2, 3).toFloat();
            g.setColour (EditorState::channelColour (index).withAlpha (0.14f));
            g.fillRoundedRectangle (r, theme::studio::medium);
            g.setColour (theme::colours::muted);
            g.setFont (theme::ui (11.5f));
            g.drawText (TRANS ("Audio channel - its clips are in the playlist (SONG mode)"), r.reduced (10.0f, 0.0f).toNearestInt(),
                        juce::Justification::centredLeft, true);
            return;
        }

        if (! pattern.isValid())
            return;

        const int numSteps = song::getNumSteps (pattern);
        const int playhead = rack.state.getPlayheadStep();
        const auto colour = EditorState::channelColour (index);
        const auto steps = song::getSteps (pattern, channelID, numSteps);
        const auto clip = g.getClipBounds().toFloat();

        for (int s = 0; s < numSteps; ++s)
        {
            auto r = stepBounds (s, numSteps).reduced (1.5f, 0.0f);

            if (r.getRight() < clip.getX() - 2.0f || r.getX() > clip.getRight() + 2.0f)
                continue;   // (the playhead moves: only two steps need drawing)

            const bool on = steps[(size_t) s];
            if ((theme::isBoreal() || theme::isCabaret() || theme::isVector()) && r.getWidth() >= 10)
            {
                drawPad (g, r, s, colour, on, s == playhead);
                continue;
            }
            if (theme::isOrbita() && r.getWidth() > 5)
            {
                // Dark sockets, recessed active keys and a pilot light that also works in greyscale.
                using namespace theme::colours;
                const auto key = r.reduced (0, 1);
                const auto face = key.withTrimmedBottom (on ? 1.0f : 4.0f);
                const auto plastic = (s / 4) % 2 == 0 ? text : muted;
                g.setColour (bg);
                g.fillRoundedRectangle (r, 3);
                g.setColour (on ? colour : plastic.interpolatedWith (panel, 0.38f));
                g.fillRoundedRectangle (key, 3);
                g.setColour (on ? colour : plastic);
                g.fillRoundedRectangle (face, 3);
                g.setColour (on ? bg : panel.withAlpha (0.32f));
                if (on)
                    g.fillEllipse (face.withSizeKeepingCentre (6, 6));
                else
                    g.fillRect (face.withSizeKeepingCentre (juce::jmin (9.0f, r.getWidth() * 0.4f), 1.0f));
                if (s == playhead)
                {
                    g.setColour (bg);
                    g.fillRect (face.withHeight (5));
                    g.setColour (accent);
                    g.fillRect (face.withHeight (3));
                }
                continue;
            }

            if (theme::isPrisma())
            {
                // Beats are told apart by the space between them, not by a second colour.
                auto key = r;

                if (numSteps <= 64 && r.getWidth() > 8.0f)
                {
                    if (s % 4 == 0) key.removeFromLeft (3.0f);
                    if (s % 4 == 3) key.removeFromRight (3.0f);
                }

                const float corner = juce::jmin (5.0f, key.getWidth() * 0.3f);
                g.setColour (on ? colour : s % 4 == 0 ? theme::colours::stepOffAlt : stepOff);
                g.fillRoundedRectangle (key, corner);

                if (s == playhead)
                {
                    g.setColour (theme::colours::text.withAlpha (on ? 0.55f : 0.28f));
                    g.fillRoundedRectangle (key, corner);
                }

                continue;
            }

            const auto base = on ? colour : (s / 4) % 2 == 0 ? stepOff : stepOffAlt;
            if (theme::currentSkin() == theme::Skin::nocturno)
            {
                g.setColour (base);
                g.fillRoundedRectangle (r, theme::studio::medium);
            }
            else
            {
                g.setColour (theme::colours::lcd);
                g.fillRoundedRectangle (r, theme::studio::medium);
                auto face = r.withTrimmedBottom (on ? 1.0f : 3.0f);
                g.setColour (base);
                g.fillRoundedRectangle (face, theme::studio::medium);
                theme::topLight (g, face, theme::studio::medium, theme::Elevation::raised);
                if (on)
                {
                    g.setColour (colour.withAlpha (0.28f));
                    g.drawRoundedRectangle (face, theme::studio::medium, theme::studio::small);
                    g.setColour (theme::colours::text.withAlpha (0.65f));
                    g.fillRoundedRectangle (face.withSizeKeepingCentre (face.getWidth() * 0.36f, 2).translated (0, -face.getHeight() * 0.25f), 1);
                }
            }

            if (s == playhead)
            {
                g.setColour (theme::colours::text.withAlpha (on ? 0.85f : 0.35f));
                g.drawRoundedRectangle (r.reduced (0.75f), theme::studio::medium, 1.5f);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.eventComponent != this)
            return;   // events from the name button (only listened to for dragging)

        auto pattern = rack.state.getPattern();
        const int step = stepAt (e.position, song::getNumSteps (pattern));
        auto* t = getTrack();
        lastStep = -1;

        if (step < 0 || t == nullptr || ! pattern.isValid())
            return;

        if (song::isAudioChannel (*t))
        {
            select();
            return;
        }

        rack.state.beginAction();
        paintValue = ! song::hasStep (pattern, channelID, step);
        lastStep = step;
        song::setStep (*rack.state.getEdit(), pattern, *t, step, paintValue);
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        // Dragging an audio channel's name onto the playlist places its file.
        if (e.eventComponent == &name)
        {
            if (e.getDistanceFromDragStart() > 6 && isAudio())
                if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor (this))
                    if (! container->isDragAndDropActive())
                        container->startDragging ("audioChannel:" + channelID, &name);

            return;
        }

        if (e.eventComponent != this)
            return;

        // Drag across steps to paint them like in FL.
        auto pattern = rack.state.getPattern();
        const int step = stepAt (e.position, song::getNumSteps (pattern));
        auto* t = getTrack();

        if (step < 0 || step == lastStep || lastStep < 0 || t == nullptr || ! pattern.isValid() || song::isAudioChannel (*t))
            return;

        lastStep = step;
        song::setStep (*rack.state.getEdit(), pattern, *t, step, paintValue);
        repaint();
    }

    ~Row() override
    {
        volume.setLookAndFeel (nullptr);
        pan.setLookAndFeel (nullptr);
    }

    ChannelRack& rack;
    const juce::String channelID;
    const int index;
    MenuButton mute;
    juce::TextButton route;
    MenuButton name;
    ResetSlider volume, pan;
    bool paintValue = true, outdated = false;
    juce::uint32 revisionChecked = 0;
    int lastStep = -1;

    // What the row shows now, to draw only what changes.
    std::vector<bool> shownSteps;
    bool shownAudio = false;
    int shownPlayhead = -1;
};

//==============================================================================
ChannelRack::ChannelRack (te::Engine& e, EditorState& s) : engine (e), state (s)
{
    viewport.setViewedComponent (&content, false);
    viewport.setScrollBarsShown (true, false);
    addAndMakeVisible (viewport);
    addAndMakeVisible (addButton);
    addButton.onClick = [this] { showAddChannelMenu(); };

    // Like FL's channel filter: see only the instruments (your patterns) or only the audio (your takes).
    filterBox.addItem (TRANS ("Show: all channels"), 1);
    filterBox.addItem (TRANS ("Show: instruments"), 2);
    filterBox.addItem (TRANS ("Show: audio (takes)"), 3);
    filterBox.setSelectedId (1, juce::dontSendNotification);
    filterBox.setTooltip (TRANS ("Which channels the rack shows (only on your screen)"));
    theme::setIcon (addButton, theme::Icon::plus);
    filterBox.onChange = [this]
    {
        const int id = filterBox.getSelectedId();
        state.rackFilter = id == 2 ? EditorState::RackFilter::instruments
                         : id == 3 ? EditorState::RackFilter::audio : EditorState::RackFilter::all;
        refresh();
    };
    addAndMakeVisible (filterBox);

    for (auto* b : { &detachButton, &fullScreenButton })
        b->getProperties().set ("iconOnly", true);

    detachButton.onClick = [this] { if (onDetachToggle) onDetachToggle(); };
    fullScreenButton.onClick = [this] { if (onFullScreenToggle) onFullScreenToggle(); };
    addAndMakeVisible (detachButton);
    addChildComponent (fullScreenButton);
    setDetached (false);
    startTimerHz (30);
}

void ChannelRack::setDetached (bool detached)
{
    theme::setIcon (detachButton, detached ? theme::Icon::attach : theme::Icon::detach);
    detachButton.setTooltip (TRANS ("Where the channel rack goes: in the main window, floating over it (like FL) or in a window of its own"));
    fullScreenButton.setVisible (detached);
    setFullScreenState (false);
    resized();
}

void ChannelRack::setFullScreenState (bool isFullScreen)
{
    theme::setIcon (fullScreenButton, isFullScreen ? theme::Icon::exitFullScreen : theme::Icon::fullScreen);
    fullScreenButton.setTooltip (isFullScreen ? TRANS ("Back to the normal size") : TRANS ("Fill the whole screen with the channel rack"));
    fullScreenButton.repaint();
}

ChannelRack::~ChannelRack()
{
    stopTimer();
    importPool.removeAllJobs (true, 10000);
}

void ChannelRack::refresh()
{
    stale = false;
    auto* edit = state.getEdit();
    juce::StringArray ids;
    juce::Array<int> colourIndexes;   // position in the full list, so colours don't change with the filter

    if (edit != nullptr)
    {
        auto channels = song::getChannels (*edit);

        for (int i = 0; i < channels.size(); ++i)
        {
            const bool audio = song::isAudioChannel (*channels[i]);

            if ((state.rackFilter == EditorState::RackFilter::instruments && audio)
                 || (state.rackFilter == EditorState::RackFilter::audio && ! audio))
                continue;

            ids.add (song::getChannelID (*channels[i]));
            colourIndexes.add (i);
        }
    }

    if (ids != rowIDs || colourIndexes != rowColourIndexes)
    {
        rows.clear();
        rowIDs = ids;
        rowColourIndexes = colourIndexes;

        for (int i = 0; i < ids.size(); ++i)
            content.addAndMakeVisible (rows.add (new Row (*this, ids[i], colourIndexes[i])));

        layoutRows();
        repaint(); // The scale moves when the last visible row changes.
    }

    const auto pattern = state.getPattern();
    const int steps = pattern.isValid() ? song::getNumSteps (pattern) : 0;
    if (steps != scaleSteps)
    {
        scaleSteps = steps;
        repaint();
    }

    // A channel just added from a file: bring it into view.
    if (scrollToChannel.isNotEmpty())
    {
        const int index = rowIDs.indexOf (scrollToChannel);

        if (index >= 0)
        {
            const int top = index * rowHeight;
            const int viewTop = viewport.getViewPositionY();

            if (top < viewTop || top + rowHeight > viewTop + viewport.getViewHeight())
                viewport.setViewPosition (0, juce::jmax (0, top + rowHeight - viewport.getViewHeight()));

            scrollToChannel = {};
        }
    }

    for (auto* r : rows)
        r->refresh();

    repaint (getLocalBounds().removeFromBottom (bottomHeight));
}

void ChannelRack::paint (juce::Graphics& g)
{
    theme::fillPanel (g, getLocalBounds());

    // The bar at the bottom: a line above it, and what you're editing on the right.
    auto bottom = getLocalBounds().removeFromBottom (bottomHeight);
    g.setColour (theme::isPrisma() ? theme::colours::panel : theme::colours::line);
    g.fillRect (bottom.removeFromTop (1).reduced (1, 0));

    auto pattern = state.getPattern();

    if (pattern.isValid())
    {
        const int bars = song::getBars (pattern);
        if (! theme::isPrisma() && theme::currentSkin() != theme::Skin::studio && theme::currentSkin() != theme::Skin::nocturno && ! rows.isEmpty())
        {
            // Fixed scale under the last row, only when there is room in the rack.
            using namespace theme::colours;
            const int y = viewport.getY() + content.getHeight() + 4;
            const int steps = song::getNumSteps (pattern);
            const int space = viewport.getBottom() - y;
            if (space >= 22 && steps > 0)
            {
                const int start = viewport.getX() + stepsX;
                const float pitch = (float) (content.getWidth() - stepsX - 4) / steps;
                g.setFont (theme::mono (11, true));
                for (int i = 0; i < steps && pitch >= 6; ++i)
                {
                    const int x = start + juce::roundToInt ((i + 0.5f) * pitch);
                    g.setColour (i % 4 == 0 ? accent : muted);
                    g.fillRect (x, y, 1, i % 4 == 0 ? 6 : 3);
                    if (pitch >= 26 || i % 4 == 0)
                        g.drawText (juce::String (i + 1).paddedLeft ('0', 2), x - 12, y + 6, 24, 14, juce::Justification::centred);
                }
                if (! theme::isOrbita() && space >= 66 && getWidth() > 420)
                {
                    const float height = juce::jmin (76.0f, (float) space - 24);
                    drawSignature (g, { 22.0f, (float) viewport.getBottom() - height, (float) getWidth() - 44, height }, steps);
                }
                else if (space >= 66 && getWidth() > 420)
                {
                    const int baseline = viewport.getBottom() - 23;
                    g.setFont (theme::mono (15, true).withExtraKerningFactor (0.17f));
                    g.setColour (text);
                    g.drawText (juce::String::fromUTF8 ("\xc3\x93RBITA"), 22, baseline - 10, 104, 20, juce::Justification::centredLeft);
                    for (int i = 0; i < 3; ++i)
                    {
                        g.setColour (i == 0 ? accent : i == 1 ? lcdText : text);
                        juce::Path band;
                        const float cy = (float) baseline + 4 * (i - 1);
                        const float bend = (float) getWidth() - 164;
                        band.startNewSubPath (120, cy);
                        band.lineTo (bend, cy);
                        band.cubicTo (bend + 20, cy, bend + 16, cy - 14, bend + 36, cy - 14);
                        band.lineTo ((float) getWidth() - 22, cy - 14);
                        g.strokePath (band, juce::PathStrokeType (3));
                    }
                }
            }
        }
        g.setColour (theme::colours::muted);
        g.setFont (theme::ui (11.0f));
        g.drawText (pattern[song::ids::name].toString() + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (bars) + " "
                      + (bars == 1 ? TRANS ("bar") : TRANS ("bars")) + juce::String::fromUTF8 (" \xc2\xb7 ")
                      + juce::String (song::getNumSteps (pattern)) + " " + TRANS ("steps"),
                    bottom.reduced (12, 0).withTrimmedLeft (filterBox.getRight()).withRight (detachButton.getX() - 8),
                    juce::Justification::centredRight, true);
    }
}

void ChannelRack::resized()
{
    auto r = getLocalBounds().reduced (1);
    auto bottom = r.removeFromBottom (bottomHeight - 1).reduced (10, 5);
    addButton.setBounds (bottom.removeFromLeft (112));
    bottom.removeFromLeft (8);
    filterBox.setBounds (bottom.removeFromLeft (170));

    if (fullScreenButton.isVisible())
    {
        fullScreenButton.setBounds (bottom.removeFromRight (30));
        bottom.removeFromRight (4);
    }

    detachButton.setBounds (bottom.removeFromRight (30));
    viewport.setBounds (r.reduced (8, 6));
    layoutRows();
}

void ChannelRack::layoutRows()
{
    const int w = viewport.getWidth() - (rows.size() * rowHeight > viewport.getHeight() ? viewport.getScrollBarThickness() : 0);
    content.setSize (juce::jmax (100, w), rows.size() * rowHeight);

    for (int i = 0; i < rows.size(); ++i)
        rows[i]->setBounds (0, i * rowHeight, content.getWidth(), rowHeight);
}

void ChannelRack::refreshWhenShown()
{
    if (isShowing())
        refresh();
    else
        stale = true;
}

void ChannelRack::visibilityChanged()
{
    if (stale && isShowing())
        refresh();
}

void ChannelRack::timerCallback()
{
    if (! isShowing())
        return;     // hidden or minimised: caught up when it's back

    if (stale)
        refresh();

    // Playhead and knobs moved by other people.
    const bool follow = ++ticks % 6 == 0;

    for (auto* r : rows)
    {
        if (follow)
            r->refresh();
        else
            r->movePlayhead();
    }
}

void ChannelRack::paintOverChildren (juce::Graphics& g)
{
    theme::framePanel (g, getLocalBounds());

    if (! drop.active)
        return;

    // Where the dragged file would go: onto a channel, or a new channel at the end.
    const bool midi = fileimport::isMidiFile (drop.file);
    juce::Rectangle<int> area;
    juce::String text;
    auto* edit = state.getEdit();
    auto* target = edit != nullptr && drop.channelID.isNotEmpty() ? song::findChannel (*edit, drop.channelID) : nullptr;

    if (target != nullptr)
    {
        for (auto* row : rows)
            if (row->channelID == drop.channelID)
                area = getLocalArea (&content, row->getBounds()).getIntersection (viewport.getBounds());

        text = midi ? TRANS ("Notes into") + " " + target->getName() + " (" + TRANS ("this pattern") + ")" : TRANS ("New sound for") + " " + target->getName();
    }
    else
    {
        // A new channel: the whole rack lights up, the label sits at the bottom.
        area = viewport.getBounds().reduced (1);
        text = midi ? TRANS ("New Synth channel:") + " " + song::channelNameForFile (drop.file.getFileName())
                    : TRANS ("New channel:") + " " + song::channelNameForFile (drop.file.getFileName());
    }

    if (area.isEmpty())
        return;

    const auto colour = theme::colours::accent;
    g.setColour (theme::colours::accentSoft.withAlpha (target != nullptr ? 0.85f : 0.5f));
    g.fillRoundedRectangle (area.toFloat(), theme::studio::large);
    g.setColour (colour);
    juce::Path outline;
    outline.addRoundedRectangle (area.toFloat().reduced (1.0f), theme::studio::large);
    juce::Path dashed;
    const float dashes[] = { 6.0f, 4.0f };
    juce::PathStrokeType (2.0f).createDashedStroke (dashed, outline, dashes, 2);
    g.fillPath (dashed);

    auto label = target != nullptr ? area.withTrimmedLeft (stepsX).reduced (8, 0)
                                   : area.removeFromBottom (rowHeight).withTrimmedLeft (stepsX).reduced (8, 0);

    if (label.getWidth() < 120)
        label = area.reduced (8, 0);

    const auto font = theme::ui (12.5f, theme::Weight::bold);
    const auto textWidth = juce::jmin (label.getWidth(), juce::GlyphArrangement::getStringWidthInt (font, text) + 18);
    g.setColour (theme::colours::accent);
    g.fillRoundedRectangle (label.withWidth (textWidth).withSizeKeepingCentre (textWidth, 22).toFloat(), theme::studio::large);
    g.setColour (theme::colours::accentText);
    g.setFont (font);
    g.drawText (text, label.withWidth (textWidth), juce::Justification::centred, true);
}

ChannelRack::DropTarget ChannelRack::dropTargetAt (const juce::File& file, juce::Point<int> pos) const
{
    DropTarget t;
    t.file = file;
    t.active = fileimport::isAudioFile (file) || fileimport::isMidiFile (file);
    auto* edit = state.getEdit();

    if (! t.active || edit == nullptr || ! viewport.getBounds().contains (pos))
        return t;

    const auto inContent = content.getLocalPoint (this, pos);
    const int index = inContent.y / rowHeight;

    if (! juce::isPositiveAndBelow (index, rows.size()))
        return t;   // below the last channel: a new one

    auto* track = song::findChannel (*edit, rows[index]->channelID);

    if (track == nullptr)
        return t;

    // A sound replaces a sampler channel's sound; MIDI goes onto any channel that plays notes.
    // Anything else makes a new channel.
    if (fileimport::isMidiFile (file) ? ! song::isAudioChannel (*track) : song::isSamplerChannel (*track))
        t.channelID = rows[index]->channelID;

    return t;
}

void ChannelRack::setDrop (DropTarget t)
{
    if (t.active != drop.active || t.channelID != drop.channelID || t.file != drop.file)
    {
        drop = t;
        repaint();
    }
}

void ChannelRack::dropFile (const juce::File& file, juce::Point<int> pos)
{
    const auto target = dropTargetAt (file, pos);

    if (! target.active)
        return;

    if (fileimport::isMidiFile (file))
        importMidiFile (file, target.channelID);
    else
        addSoundFile (file, target.channelID);
}

bool ChannelRack::isInterestedInDragSource (const SourceDetails& d)
{
    const auto f = fileimport::draggedFile (d.description);
    return fileimport::isAudioFile (f) || fileimport::isMidiFile (f);
}

void ChannelRack::itemDragMove (const SourceDetails& d)     { setDrop (dropTargetAt (fileimport::draggedFile (d.description), d.localPosition.toInt())); }
void ChannelRack::itemDragExit (const SourceDetails&)       { setDrop ({}); }

void ChannelRack::itemDropped (const SourceDetails& d)
{
    setDrop ({});
    dropFile (fileimport::draggedFile (d.description), d.localPosition.toInt());
}

bool ChannelRack::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (auto& f : files)
        if (fileimport::isAudioFile (juce::File (f)) || fileimport::isMidiFile (juce::File (f)))
            return true;

    return false;
}

void ChannelRack::fileDragMove (const juce::StringArray& files, int x, int y)
{
    for (auto& f : files)
        if (fileimport::isAudioFile (juce::File (f)) || fileimport::isMidiFile (juce::File (f)))
        {
            setDrop (dropTargetAt (juce::File (f), { x, y }));
            return;
        }
}

void ChannelRack::fileDragExit (const juce::StringArray&)   { setDrop ({}); }

void ChannelRack::filesDropped (const juce::StringArray& files, int x, int y)
{
    setDrop ({});
    bool first = true;

    for (auto& f : files)
    {
        const juce::File file (f);

        if (! fileimport::isAudioFile (file) && ! fileimport::isMidiFile (file))
            continue;

        // The first file goes where it was dropped; any others become new channels.
        if (first)
            dropFile (file, { x, y });
        else if (fileimport::isMidiFile (file))
            importMidiFile (file);
        else
            addSoundFile (file);

        first = false;
    }
}

void ChannelRack::addSoundFile (const juce::File& file, const juce::String& ontoChannelID)
{
    if (state.getEdit() == nullptr)
        return;

    const int openedSong = state.session.getOpenedSongs();
    auto* store = &state.session.getAssetStore();
    state.session.logMessage ("Adding " + file.getFileName() + " to the channel rack...");
    juce::Component::SafePointer<ChannelRack> safe (this);   // made here, on the message thread

    importPool.addJob ([safe, file, ontoChannelID, store, openedSong]
    {
        auto result = store->importAudioFile (file);   // converts to FLAC (background thread)

        juce::MessageManager::callAsync ([safe, file, ontoChannelID, result, openedSong]
        {
            if (safe == nullptr)
                return;

            // Another song was opened while it was being converted: it doesn't belong in that one.
            if (safe->state.session.getOpenedSongs() != openedSong)
                safe->state.session.logMessage (TRANS ("The song changed before this could be added:") + " " + file.getFileName());
            else
                safe->soundImported (file, result, ontoChannelID);
        });
    });
}

void ChannelRack::soundImported (const juce::File& file, const AssetStore::ImportResult& result, const juce::String& ontoChannelID)
{
    auto* edit = state.getEdit();

    if (! result.ok() || edit == nullptr)
    {
        state.session.logMessage (result.error.isNotEmpty() ? result.error : "Couldn't add " + file.getFileName());
        return;
    }

    state.beginAction();
    auto* target = ontoChannelID.isNotEmpty() ? song::findChannel (*edit, ontoChannelID) : nullptr;
    const auto oldName = target != nullptr ? target->getName() : juce::String();

    if (target != nullptr && song::setSamplerSample (*edit, *target, result, file.getFileName()))
    {
        state.session.logMessage ("New sound for " + oldName + ": " + file.getFileName()
                                   + " - it is being sent to the others");
    }
    else
    {
        target = song::addSamplerChannel (*edit, result, file.getFileName());

        if (target != nullptr)
            state.session.logMessage ("Added " + file.getFileName() + " to the channel rack ("
                                       + juce::String (result.lengthSeconds, 2) + " s) - it is being sent to the others");
    }

    if (target != nullptr)
    {
        state.selectedChannel = scrollToChannel = song::getChannelID (*target);
        state.placeAudioChannel = {};

        if (state.onSelectionChanged)
            state.onSelectionChanged();
    }
}

void ChannelRack::importMidiFile (const juce::File& file, const juce::String& ontoChannelID)
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    state.beginAction();
    auto channelID = ontoChannelID;
    state.session.logMessage (fileimport::applyMidiFile (*edit, state.getPattern(), file, channelID));

    if (song::findChannel (*edit, channelID) != nullptr)
    {
        state.selectedChannel = scrollToChannel = channelID;
        state.placeAudioChannel = {};

        if (state.onSelectionChanged)
            state.onSelectionChanged();
    }
}

void ChannelRack::showAddChannelMenu()
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    juce::PopupMenu m, vst;
    m.addSectionHeader (TRANS ("Built-in"));
    m.addItem (1, TRANS ("Kick (Drum Synth)"));
    m.addItem (2, TRANS ("Clap (Drum Synth)"));
    m.addItem (3, TRANS ("Hat (Drum Synth)"));
    m.addItem (4, TRANS ("Snare (Drum Synth)"));
    m.addItem (5, TRANS ("Synth (4OSC)"));
    m.addItem (6, TRANS ("Sampler: choose a sound file..."));

    juce::Array<juce::PluginDescription> instruments;

    for (auto& d : engine.getPluginManager().knownPluginList.getTypes())
        if (d.isInstrument)
            instruments.add (d);

    if (instruments.isEmpty())
        vst.addItem (-1, TRANS ("(none found - use Scan plugins...)"), false);
    else
        juce::KnownPluginList::addToMenu (vst, instruments, juce::KnownPluginList::sortByManufacturer);

    m.addSubMenu (TRANS ("Your instruments (VST3, VST2)"), vst);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (addButton),
                     [this, instruments] (int result)
    {
        auto* e = state.getEdit();

        if (e == nullptr || result == 0)
            return;

        if (result == 6)
        {
            chooser = filedialogs::makeChooser (TRANS ("Sound for the new channel"), juce::File(),
                                                           "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg", this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this] (const juce::FileChooser& fc)
            {
                if (fc.getResult().existsAsFile())
                    addSoundFile (fc.getResult());
            });
            return;
        }

        state.beginAction();
        te::AudioTrack* track = nullptr;

        if (result >= 1 && result <= 5)
        {
            const song::InstrumentKind kinds[] = { song::InstrumentKind::kick, song::InstrumentKind::clap,
                                                   song::InstrumentKind::hat, song::InstrumentKind::snare,
                                                   song::InstrumentKind::synth };
            track = song::addChannel (*e, kinds[result - 1]);
        }
        else
        {
            auto index = juce::KnownPluginList::getIndexChosenByMenu (instruments, result);

            if (juce::isPositiveAndBelow (index, instruments.size()))
                track = song::addChannel (*e, instruments[index]);
        }

        if (track != nullptr)
        {
            state.selectedChannel = song::getChannelID (*track);

            if (state.onSelectionChanged)
                state.onSelectionChanged();
        }
    });
}

void ChannelRack::freezeChannel (te::AudioTrack& track, bool publish, int through)
{
    auto& session = state.session;
    if (freezer.isRunning() || session.isRecording() || ! session.getSync())
        return;
    if (auto reason = freeze::blocked (track.edit, track, true); reason.isNotEmpty())
        return session.logMessage (reason);
    auto sample = song::getSamplerAsset (track);
    if (sample.isNotEmpty() && ! session.getAssetStore().has (sample))
        return session.logMessage (TRANS ("Wait for the sample to arrive"));

    const auto id = song::getChannelID (track);
    auto snapshot = session.getSync()->createSnapshot();
    const auto source = freeze::revision (track.edit, track);
    const auto sequence = session.getSync()->getPluginChangeSequence();
    const auto selected = session.getCompiler()->frozen.selected (id);
    auto& store = session.getAssetStore();
    if (publish && selected.through < 0 && selected.valid() && selected.source == source && store.has (selected.hash))
    {
        // Publish the exact audio in use, including non-deterministic instruments.
        AssetStore::ImportResult file;
        file.hash = selected.hash;
        file.lengthSeconds = selected.seconds;
        file.sampleRate = 48000;
        file.numChannels = 2;
        file.bytes = store.getFile (selected.hash).getSize();
        selected.publish (track, file);
        return session.logMessage (TRANS ("Render published. Each participant selects playback locally."));
    }
    auto error = freezer.freeze (snapshot, id,
        [safe = juce::Component::SafePointer<ChannelRack> (this), root = track.edit.state, id, source, sequence, publish, through]
        (const Bouncer::Result& result)
    {
        if (! safe)
            return;
        auto& current = safe->state.session;
        auto* edit = current.getEdit();
        if (! result.ok())
            return current.logMessage (result.error);
        auto* channel = edit && edit->state == root ? song::findChannel (*edit, id) : nullptr;
        // Some VST programs expose no parameter notifications. Capture them
        // once more before accepting the asynchronous result.
        if (channel && current.getSync() && ! current.isRecording())
            current.getSync()->createSnapshot();
        if (! channel || ! current.getCompiler() || current.isRecording()
            || ! current.getSync() || current.getSync()->hasPluginChangesSince (sequence)
            || source != freeze::revision (*edit, *channel) || freeze::blocked (*edit, *channel, false).isNotEmpty())
            return current.logMessage (TRANS ("Source changed during rendering. Render discarded."));

        const auto& file = result.parts.front().audio;
        freeze::Render render { file.hash, source, song::getRoute (*channel), file.lengthSeconds, through };
        if (publish)
        {
            render.publish (*channel, file);
            current.logMessage (TRANS ("Render published. Each participant selects playback locally."));
        }
        else
        {
            auto& compiler = *current.getCompiler();
            if (! compiler.frozen.choose (*channel, render, current.getAssetStore()))
                return current.logMessage (TRANS ("Cannot use this render"));
            compiler.compileNow();
            current.logMessage (TRANS ("Local render selected for SONG playback"));
        }
        safe->refresh();
    }, through);
    session.logMessage (error.isNotEmpty() ? error : TRANS ("Rendering the song and eight seconds of tail..."));
}

void ChannelRack::showChannelMenu (const juce::String& channelID)
{
    auto* edit = state.getEdit();
    auto* track = edit != nullptr ? song::findChannel (*edit, channelID) : nullptr;

    if (track == nullptr)
        return;

    juce::PopupMenu m, addFx, fx;
    auto* instrument = song::getInstrument (*track);
    const bool missing = [instrument]
    {
        auto* ext = dynamic_cast<te::ExternalPlugin*> (instrument);
        return ext != nullptr && ext->getAudioPluginInstance() == nullptr;
    }();

    const auto unavailable = edit->shouldLoadPlugins() ? TRANS ("not installed here") : TRANS ("disabled in safe mode");

    // Like FL: jump straight to this channel's notes, with the piano roll full screen.
    m.addItem (6, TRANS ("Piano roll (full screen)"), ! song::isAudioChannel (*track));
    m.addSeparator();

    if (state.session.getCompiler())
    {
        juce::PopupMenu menu;
        auto& playback = state.session.getCompiler()->frozen;
        const auto local = playback.selected (channelID);
        const auto shared = freeze::Render::published (*track);
        const auto why = freeze::blocked (*edit, *track, true);
        const auto current = local.valid() || shared.valid() ? freeze::revision (*edit, *track) : juce::String();
        menu.addItem (-1, TRANS (juce::String::fromUTF8 ("SONG + 8 s · After insert FX, before fader")), false);
        if (local.valid())
        {
            auto label = playback.audible (channelID) ? TRANS ("Playing render") : TRANS ("Playing source");
            label << juce::String::fromUTF8 (" · ") << local.hash.substring (0, 8);
            if (local.source != current)
                label << juce::String::fromUTF8 (" · ") << TRANS ("Outdated");
            menu.addItem (-1, label, false);
            menu.addItem (12, TRANS ("Unfreeze on this computer"));
        }
        if (why.isNotEmpty())
            menu.addItem (-1, why, false);
        const bool ready = why.isEmpty() && ! freezer.isRunning() && ! state.session.isRecording();
        if (song::isAudioChannel (*track))
            menu.addItem (-1, TRANS ("All vocal takes on this insert") + juce::String::fromUTF8 (" · ") + juce::String (freeze::sources (*edit, *track).size()), false);
        menu.addItem (10, TRANS ("Freeze on this computer"), ready);
        if (ready)
            if (auto* insert = song::resolveRoute (*edit, *track))
            {
                juce::PopupMenu prefix;
                int n = 0;
                for (auto* fx : song::getInsertEffects (*insert))
                {
                    ++n;
                    prefix.addItem (30000 + n, juce::String (n) + juce::String::fromUTF8 (" · ") + fx->getName());
                }
                if (n > 0) menu.addSubMenu (TRANS ("Freeze through effect locally"), prefix);
            }
        menu.addItem (11, TRANS ("Publish render for session"), ready);
        if (freezer.isRunning())
            menu.addItem (14, TRANS ("Cancel render"));
        if (shared.valid())
        {
            const bool here = state.session.getAssetStore().has (shared.hash);
            auto text = TRANS ("Use published render") + juce::String::fromUTF8 (" · ") + shared.hash.substring (0, 8);
            if (! here)
                text << juce::String::fromUTF8 (" · ") << TRANS ("still arriving...");
            if (shared.source != current)
                text << juce::String::fromUTF8 (" · ") << TRANS ("Outdated");
            menu.addItem (13, text, here && freeze::blocked (*edit, *track, false).isEmpty()
                                         && shared.insert == song::getRoute (*track));
        }
        m.addSubMenu (song::isAudioChannel (*track) ? TRANS ("Freeze vocal insert") : TRANS ("Freeze instrument"), menu);
    }

    // Our own instruments: "Edit sound..." (FL's channel settings). Plugins: their own window.
    const bool ours = dynamic_cast<SamplerPlugin*> (instrument) != nullptr || dynamic_cast<DrumSynthPlugin*> (instrument) != nullptr;
    m.addItem (1, ours ? TRANS ("Edit sound...")
                       : instrument != nullptr ? TRANS ("Open instrument") + " (" + instrument->getName() + (missing ? ", " + unavailable + ")" : ")")
                                               : (song::isAudioChannel (*track) ? TRANS ("Audio channel (no instrument)") : TRANS ("No instrument")),
               instrument != nullptr && ! missing);

    if (auto* sampler = dynamic_cast<SamplerPlugin*> (instrument))
    {
        const auto hash = sampler->getAsset();
        const bool here = state.session.getAssetStore().has (hash);
        m.addItem (-2, TRANS ("Sound:") + " " + song::getAssetName (*edit, hash) + (here ? juce::String() : "  (" + TRANS ("still arriving...") + ")"), false);
        m.addItem (4, TRANS ("Cut itself (a new hit stops the last one, for 808s)"), true, sampler->cutValue.get());
        m.addItem (7, TRANS ("Stop at note end (the sound lasts only as long as its note)"), true, sampler->noteLengthValue.get());
        m.addItem (5, TRANS ("Replace the sound...  (or drop one on this channel)"));
    }

    auto effects = song::getEffects (*track);

    for (int i = 0; i < effects.size(); ++i)
    {
        juce::PopupMenu one;
        one.addItem (100 + i, TRANS ("Open"));
        one.addItem (200 + i, TRANS ("Remove"));
        fx.addSubMenu (effects[i]->getName(), one);
    }

    if (effects.isEmpty())
        fx.addItem (-1, TRANS ("(no effects yet)"), false);

    juce::Array<juce::PluginDescription> effectTypes;

    for (auto& d : engine.getPluginManager().knownPluginList.getTypes())
        if (! d.isInstrument)
            effectTypes.add (d);

    if (effectTypes.isEmpty())
        addFx.addItem (-1, TRANS ("(none found - use Scan plugins...)"), false);
    else
        juce::KnownPluginList::addToMenu (addFx, effectTypes, juce::KnownPluginList::sortByManufacturer);

    m.addSubMenu (TRANS ("Effects"), fx);
    m.addSubMenu (TRANS ("Add effect (Waves, FabFilter...)"), addFx);
    m.addSeparator();
    m.addItem (2, TRANS ("Rename..."));
    m.addItem (3, TRANS ("Delete channel"), song::getChannels (*edit).size() > 1);

    m.showMenuAsync ({}, [this, channelID, effectTypes, root = edit->state, shown = freeze::Render::published (*track)] (int result)
    {
        auto* e = state.getEdit();
        auto* t = e != nullptr ? song::findChannel (*e, channelID) : nullptr;

        if (t == nullptr || result == 0)
            return;

        if (result > 30000 && root == e->state)
            return freezeChannel (*t, false, result - 30000);
        if (result >= 10 && result <= 14)
        {
            auto* compiler = state.session.getCompiler();
            if (! compiler || root != e->state)
                return;
            if (result == 14)
                return freezer.cancel();
            if (state.session.isRecording())
                return;
            if (result == 10 || result == 11)
                return freezeChannel (*t, result == 11);
            if (result == 12)
                compiler->frozen.release (*t);
            else if (shown.hash != freeze::Render::published (*t).hash
                     || ! compiler->frozen.choose (*t, shown, state.session.getAssetStore()))
                return state.session.logMessage (TRANS ("Cannot use this render"));
            compiler->compileNow();
            refresh();
            return;
        }
        if (result == 6)
        {
            if (onOpenPianoRoll)
                onOpenPianoRoll (channelID);
        }
        else if (result == 1)
        {
            if (auto* inst = song::getInstrument (*t))
                inst->showWindowExplicitly();
        }
        else if (result == 2)
        {
            auto* w = new juce::AlertWindow (TRANS ("Rename channel"), {}, juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
            w->addTextEditor ("name", t->getName());
            w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
            w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
            w->enterModalState (true, juce::ModalCallbackFunction::create ([this, channelID, w] (int r)
            {
                auto* e2 = state.getEdit();

                if (r == 1 && e2 != nullptr)
                    if (auto* t2 = song::findChannel (*e2, channelID))
                    {
                        state.beginAction();
                        t2->setName (w->getTextEditorContents ("name").trim().substring (0, 40));
                    }
            }), true);
        }
        else if (result == 3)
        {
            state.beginAction();
            song::removeChannel (*e, *t);
        }
        else if (result == 4)
        {
            if (auto* sampler = dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)))
            {
                state.beginAction();
                sampler->cutValue = ! sampler->cutValue.get();
            }
        }
        else if (result == 7)
        {
            if (auto* sampler = dynamic_cast<SamplerPlugin*> (song::getInstrument (*t)))
            {
                state.beginAction();
                sampler->noteLengthValue = ! sampler->noteLengthValue.get();
            }
        }
        else if (result == 5)
        {
            chooser = filedialogs::makeChooser (TRANS ("New sound for") + " " + t->getName(), juce::File(),
                                                           "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg", this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this, channelID] (const juce::FileChooser& fc)
            {
                if (fc.getResult().existsAsFile())
                    addSoundFile (fc.getResult(), channelID);
            });
        }
        else if (result >= 100 && result < 200)
        {
            if (auto* p = song::getEffects (*t)[result - 100])
                p->showWindowExplicitly();
        }
        else if (result >= 200 && result < 300)
        {
            if (auto* p = song::getEffects (*t)[result - 200])
            {
                state.beginAction();
                p->deleteFromParent();
            }
        }
        else
        {
            auto index = juce::KnownPluginList::getIndexChosenByMenu (effectTypes, result);

            if (juce::isPositiveAndBelow (index, effectTypes.size()))
            {
                state.beginAction();
                song::addEffect (*t, effectTypes[index]);
            }
        }
    });
}
