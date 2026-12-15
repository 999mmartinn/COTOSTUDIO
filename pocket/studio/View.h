#pragma once
#include "Studio.h"
#include <PocketArt.h>

namespace pocket
{
// Nocturno colours from Source/Theme.h, with a second violet for the dry lane.
const Colour ink (0xff0b0a11), surface (0xff1a1725), line (0xff332e45),
             text (0xfff6f3ff), soft (0xffb0a8cc), lilac (0xffa98bff), coral (0xffff5c7a);

void label (Graphics& g, String title, Rectangle<int> r, float size, Colour colour,
            Justification align = Justification::centredLeft, bool bold = false)
{
    g.setColour (colour);
    g.setFont (Font (FontOptions (size, bold ? Font::bold : Font::plain)));
    g.drawText (title, r, align, true);
}

void Studio::Key::paintButton (Graphics& g, bool hover, bool down)
{
    const bool rec = getName() == "Record";
    const auto box = getLocalBounds().toFloat().reduced (down ? 3.0f : 1.0f);
    const auto x = box.getCentreX(), y = box.getCentreY();
    const float alpha = isEnabled() ? 1.0f : 0.38f;
    g.setColour ((rec ? coral : icon == folder ? lilac : Colour (0xff352b5c)).withAlpha (alpha));
    if (icon == folder)
    {
        g.fillRoundedRectangle (box, 13);
        label (g, "Projects", getLocalBounds().withTrimmedLeft (31), 14, ink, Justification::centredLeft, true);
        g.setColour (ink);
        g.fillRoundedRectangle (13, y - 1, 13, 2, 1);
        g.fillRoundedRectangle (18.5f, y - 6.5f, 2, 13, 1);
        return;
    }
    if (icon != left && icon != right)
    {
        if (rec)
        {
            g.drawEllipse (box, 1.6f);
            g.fillEllipse (box.reduced (5));
        }
        else g.fillEllipse (box);
    }
    g.setColour ((rec ? ink : hover ? lilac : pocket::text).withAlpha (alpha));
    if (icon == triangle || icon == back)
    {
        Path p;
        const float k = icon == back ? -0.8f : 1.0f;
        p.addTriangle (x - 7*k, y - 11*k, x - 7*k, y + 11*k, x + 11*k, y);
        g.fillPath (p);
        if (icon == back) g.fillRoundedRectangle (x - 11, y - 9, 3, 18, 1);
    }
    if (icon == left || icon == right)
    {
        const float k = icon == left ? -1.0f : 1.0f;
        g.drawLine (x - 3*k, y - 6, x + 3*k, y, 2);
        g.drawLine (x - 3*k, y + 6, x + 3*k, y, 2);
    }
    if (icon == square) g.fillRoundedRectangle (x - 9, y - 9, 18, 18, 4);
    if (icon == mic)
    {
        g.fillRoundedRectangle (x - 6, y - 14, 12, 19, 6);
        Path arc;
        arc.addCentredArc (x, y - 1, 10.5f, 10.5f, 0, MathConstants<float>::halfPi,
                           3 * MathConstants<float>::halfPi, true);
        g.strokePath (arc, PathStrokeType (2.3f));
        g.fillRect (x - 1.2f, y + 9, 2.4f, 5.0f);
        g.fillRoundedRectangle (x - 6, y + 13, 12, 2.3f, 1);
    }
}

void Studio::resized()
{
   #if JUCE_IOS
    layoutStudio (safeBounds (*this));
   #else
    layoutStudio (getLocalBounds());
   #endif
}

void Studio::layoutStudio (Rectangle<int> safe)
{
    lastSafe = safe;
    repaint();
    area = safe.reduced (safe.getWidth() > 350 ? 20 : 13, 8);
    clips.setBounds (area);
    const int mid = area.getCentreX(), bottom = area.getBottom();
    load.setBounds (area.getRight() - 112, area.getY() + 4, 112, 44);
    monitor.setBounds (load.getBounds());
    const int spacing = jmin (104, area.getWidth() / 3);
    rewind.setBounds (mid - spacing - 28, bottom - 113, 56, 56);
    play.setBounds (mid + spacing - 28, bottom - 113, 56, 56);
    record.setBounds (mid - 40, bottom - 125, 80, 80);
    const int top = area.getHeight() < 630 ? (showTune() ? 130 : 151) : 184;
    lanes = area.withTrimmedTop (top).withTrimmedBottom (showTune() ? 248 : 200);
    auto row = area.withY (bottom - 239).withHeight (44);
    tune.setBounds (row.removeFromLeft (area.getWidth() > 320 ? 108 : 91));
    row.removeFromLeft (6);
    tonic.setBounds (row.removeFromLeft (area.getWidth() > 320 ? 76 : 64));
    scale.setBounds (row.withTrimmedLeft (6));
    intensity.setBounds (area.getX() + 73, bottom - 193, area.getWidth() - 115, 44);
    mixButton.setBounds (area.getRight() - 92, lanes.getY(), 88, 44);
    const int header = area.getY() + 64;
    closeMix.setBounds (area.getRight() - 78, header, 78, 44);
    resetMix.setBounds (closeMix.getX() - 94, header, 88, 44);
    settingsButton.setBounds (area.getX(), header, resetMix.getX() - area.getX() - 6, 44);
    effect.setBounds (area.getX(), header + 50, area.getWidth() - (editingInsert() ? 82 : 0), 44);
    enabledFx.setBounds (area.getRight() - 76, header + 50, 76, 44);
    const int panelEnd = page == enhancer ? header + 153 : editingInsert() ? bottom - 248 : lanes.getBottom();
    editor.setBounds (area.getX(), header + 99, area.getWidth(), jmax (1, panelEnd - header - 99));
    for (EffectControls* panel : std::array<EffectControls*, 7> { &delayControls, &limitControls, &enhanceControls, &roomControls, &tuneControls, &compControls, &eqControls })
        panel->setSize (jmax (1, area.getWidth() - 10), panel->rows.size() * EffectControls::rowHeight);
    const int half = (area.getWidth() - 8) / 2;
    delayPreset.setBounds (area.getX(), bottom - 240, half, 44);
    delayModel.setBounds (area.getRight() - half, bottom - 240, half, 44);
    delayTime.setBounds (area.getX(), bottom - 190, half, 44);
    band.setBounds (area.getX(), bottom - 240, 104, 44);
    shape.setBounds (area.getX() + 110, bottom - 240, area.getWidth() - 110, 44);
    slope.setBounds (shape.getX(), bottom - 190, shape.getWidth(), 44);
    enhanceMode.setBounds (area.getX() + 90, header + 163, area.getWidth() - 90, 44);
    compType.setBounds (area.getX() + 90, bottom - 225, area.getWidth() - 90, 44);
    const int stride = jlimit (44, 94, (lanes.getBottom() - header - 44) / 4);
    const int padding = area.getWidth() > 320 ? 102 : 90;
    int rowY = header + 44 + (stride - 44) / 2;
    for (auto* f : { &beatGain, &vocalGain, &delayWet, &amount })
    {
        f->setBounds (area.getX() + padding, rowY, area.getWidth() - padding - 70, 44);
        rowY += stride;
    }
    if (editingRoom()) amount.setTopLeftPosition (amount.getX(), bottom - 197);
    delayButton.setBounds (area.getX(), delayWet.getY(), padding, 44);
    reverb.setBounds (area.getX(), amount.getY(), padding, 44);
    const int nav = lanes.getCentreY() + 6;
    editClips.setBounds (area.getRight() - 166, nav, 66, 44);
    previous.setBounds (area.getRight() - 94, nav, 44, 44);
    next.setBounds (area.getRight() - 49, nav, 44, 44);
}

void Studio::paintMixer (Graphics& g)
{
    const int x = area.getX(), right = area.getRight();
    if (editing)
    {
        if (page == enhancer)
        {
            label (g, "Mode", { x, enhanceMode.getY(), 82, 44 }, 15, soft, Justification::centredLeft, true);
            if (area.getBottom() - enhanceMode.getBottom() >= 370)
            {
                const char* names[] { "Low", "Mid", "High" };
                for (int i = 0; i < 3; ++i)
                {
                    const int y = enhanceMode.getBottom() + 25 + i * 32;
                    const float w = (float) (area.getWidth() - 100);
                    label (g, names[i], { x, y, 80, 24 }, 14, soft, Justification::centredLeft);
                    g.setColour (surface);
                    g.fillRoundedRectangle ((float) x + 90, (float) y + 8, w, 8, 4);
                    g.setColour (settings.enhanceOn ? lilac : soft);
                    const float weight = morefx::Enhancer::weights[settings.mode][i];
                    g.fillRoundedRectangle ((float) x + 90, (float) y + 8, w * weight / 1.35f, 8, 4);
                }
            }
        }
        if (page == compressor || page == equalizer)
        {
            const int top = editor.getY() + editor.getViewedComponent()->getHeight() + 5;
            const int h = editor.getBottom() - top - 4;
            if (h < 48) return;
            const int w = area.getWidth();
            g.setColour (surface);
            g.fillRoundedRectangle ((float) x, (float) top, (float) w, (float) h, 10);
            const auto yFor = [&] (double db)
            {
                const double range = page == equalizer ? 42 : 72;
                return (float) (top + h * jlimit (0.02, 0.98, ((page == equalizer ? 21 : 6) - db) / range));
            };
            g.setColour (line);
            g.drawHorizontalLine (roundToInt (yFor (0)), (float) x, (float) right);
            const bool eq = page == equalizer;
            const auto marker = eq ? std::log (settings.bands[(size_t) band.getSelectedItemIndex()].freq / 20) / std::log (1000.0)
                                   : (settings.threshold + 66) / 72;
            const int selectedX = jlimit (4, w - 5, roundToInt (marker * (w - 1)));
            g.drawVerticalLine (x + selectedX, (float) top, (float) (top+h));
            float selectedY = 0;
            Path curve;
            for (int i = 0; i < w; ++i)
            {
                const double fraction = (double) i / (w - 1);
                double db;
                if (page == equalizer)
                    db = peq::responseDb (settings.bands, settings.output, 20 * std::pow (1000.0, fraction),
                                          running && hz > 0 ? hz : 48000);
                else
                {
                    constexpr float knees[] { 0, 3, 6, 12 };
                    const float in = (float) (fraction * 72 - 66);
                    db = in + morefx::compressDb (in, settings.threshold, settings.ratio,
                                                  knees[settings.type % 4]) + settings.gain;
                }
                if (i == selectedX) selectedY = yFor (db);
                if (i == 0) curve.startNewSubPath ((float) x, yFor (db));
                else curve.lineTo ((float) (x + i), yFor (db));
            }
            g.setColour (enabledFx.getToggleState() ? lilac : soft);
            g.strokePath (curve, PathStrokeType (2));
            g.setColour (text);
            g.fillEllipse (x + selectedX - 4.0f, selectedY - 4, 8, 8);
        }
        if (page == tuning && editor.getHeight() >= tuneControls.getHeight() + 55)
        {
            const auto hint = ! voice ? "Record a take to hear the effect"
                            : ! wantsTune() ? "Enable CotoTune to hear your changes"
                            : ! preview || stale ? "Rendering tuned vocal..." : "Rap v2";
            label (g, hint, { x, editor.getY() + tuneControls.getHeight() + 10, area.getWidth(), 34 },
                   13, soft, Justification::centred);
        }
        return;
    }
    for (auto* f : { &beatGain, &vocalGain, &delayWet, &amount })
    {
        const auto v = f->getValue();
        const int y = f->getY();
        if (f != &amount && f != &delayWet)
            label (g, f == &beatGain ? "Beat" : "Vocal", { x + 5, y, 80, 44 }, 16, text,
                   Justification::centredLeft, true);
        const auto value = f == &delayWet ? (settings.delayOn ? String (v, 1) + "%" : String ("Off"))
                         : f == &amount ? (reverb.getToggleState() ? String (v, 1) + "%" : String ("Off"))
                         : v <= -60 ? String ("Mute") : String (v, 1) + " dB";
        label (g, value, { right - 70, y, 70, 44 }, 14, lilac, Justification::centredRight, true);
    }
    const int y = amount.getBottom() + 6;
    if (lanes.getBottom() - y > 45)
    {
        g.setColour (surface);
        g.fillRoundedRectangle ((float) x, (float) y, (float) area.getWidth(), 44, 12);
        label (g, clockText (position), { x + 12, y, 80, 44 }, 15, lilac, Justification::centredLeft, true);
        label (g, base ? base->name : String(), { x + 99, y, area.getWidth() - 112, 44 }, 14, text);
        if (lanes.getBottom() - y > 78)
            label (g, wantsTune() && (! preview || stale) ? String::fromUTF8 ("Tuning…") : status,
                   { x, y + 47, area.getWidth(), 28 }, 13, soft, Justification::centred);
    }
}

void Studio::paint (Graphics& g)
{
    g.fillAll (ink);
    g.setGradientFill (ColourGradient (Colour (0xff251841), getWidth() * 0.5f, 0,
                                       ink, getWidth() * 0.5f, 340, false));
    g.fillRect (getLocalBounds());
    const int x = area.getX(), y = area.getY(), w = area.getWidth();
    const auto badge = ImageCache::getFromMemory (PocketArt::logobadge_jpg, PocketArt::logobadge_jpgSize);
    const int badgeWidth = jmin (124, w - 178);
    const auto badgeBox = Rectangle<float> ((float) x, y + 26.0f - badgeWidth * 0.205f,
                                            (float) badgeWidth, badgeWidth * 0.41f);
    {
        Graphics::ScopedSaveState save (g);
        Path frame;
        frame.addRoundedRectangle (badgeBox, 9.0f);
        g.reduceClipRegion (frame);
        g.drawImage (badge, badgeBox, RectanglePlacement::fillDestination);
    }
    label (g, "POCKET", { x + badgeWidth + 8, y + 12, 57, 28 }, 12, lilac, Justification::centredLeft, true);
    g.setColour (line);
    g.fillRect (x, y + 58, w, 1);
    if (mixing) paintMixer (g);
    else paintTracks (g);
    paintTransport (g);
}

void Studio::paintTracks (Graphics& g)
{
    const int x = area.getX(), y = area.getY(), w = area.getWidth();
    const auto centre = Justification::centred;
    const auto rightAlign = Justification::centredRight;
    const bool compact = area.getHeight() < 630;
    label (g, clockText (position), { x, y + (compact ? 59 : 71), w, compact && showTune() ? 40 : 58 },
           compact ? (showTune() ? 35 : 43) : 54, writing ? coral : text, centre, true);
    const bool tuning = wantsTune() && (! preview || stale);
    label (g, tuning && ! busy && ! waiting ? String::fromUTF8 ("Tuning…") : status, { x, lanes.getY() - 37, w, 24 }, 14, writing ? coral : soft, centre);

    const int laneHeight = (lanes.getHeight() - 10) / 2;
    const int inner = w - 28;
    for (int i = 0; i < 2; ++i)
    {
        const int top = lanes.getY() + i * (laneHeight + 10);
        const auto* clip = i == 0 ? base.get() : writing ? nullptr : voice.get();
        const auto tint = i == 0 ? lilac : writing ? coral : Colour (0xffdd97ff);
        g.setGradientFill (ColourGradient (i == 0 ? Colour (0xff2b2245) : Colour (0xff291c39),
                                            (float) x, (float) top, surface,
                                            (float) (x + w), (float) (top + laneHeight), false));
        g.fillRoundedRectangle ((float) x, (float) top, (float) w, (float) laneHeight, 18);
        g.setColour (tint.withAlpha (0.18f));
        g.drawRoundedRectangle (x + 0.5f, top + 0.5f, w - 1.0f, laneHeight - 1.0f, 18, 1);
        g.setColour (tint);
        g.fillEllipse ((float) x + 15, top + 18.0f, 8, 8);
        const bool hasEditor = i == 1 && editClips.isVisible();
        label (g, hasEditor ? (tracks.count (selected) && tracks.at (selected).layer ? "Layer" : "Vocal")
                       : i == 0 ? "Instrumental" : wantsTune() && ! tuning ? "Tuned Vocal"
                       : showTune() && currentMix().reverb > 0 ? "Vocal" : "Dry Vocal", { x + 31, top + 8, w - (hasEditor ? 201 : 125), 28 },
               17, text, Justification::centredLeft, true);
        if (i == 0 && ! mixButton.isVisible())
            label (g, clockText (base ? base->length() : 0).substring (0, 5),
                   { x + w - 90, top + 8, 74, 28 }, 15, soft, rightAlign);
        if (laneHeight > 103)
        {
            const bool muted = hasEditor && tracks.count (selected) && tracks.at (selected).current.muted;
            const String subtitle = i == 0 ? (base ? base->name : "WAV, FLAC, MP3 or AIFF")
                : writing ? String ("Mono input") : voice ? "Take " + String (selected + 1)
                  + " of " + String ((int) takes.size()) + (muted ? "   /   Muted"
                  : layers() ? "   /   Layers " + String (layers()) : String::fromUTF8 ("   ·   24-bit WAV")) : "No takes";
            label (g, subtitle, { x + 15, top + (hasEditor ? 41 : 33), inner, 19 }, 13.5f, soft);
        }
        const int first = top + (laneHeight > 103 ? (hasEditor ? 64 : 56) : 44), last = top + laneHeight - 12;
        const int middle = (first + last) / 2;
        g.setColour (line);
        g.fillRect (x + 14, middle, inner, 1);
        for (int k = 1; k < 8; ++k)
            g.fillRect (x + 14 + k * inner / 8, first, 1, jmax (1, last - first));
        if (base && (clip || (i == 1 && writing)))
        {
            const auto& peaks = clip ? clip->peaks : trace;
            const auto* edit = i == 1 && clip && tracks.count (selected) ? &tracks.at (selected).current : nullptr;
            const int bars = jmax (1, inner / 3);
            g.setColour (tint);
            for (int k = 0; k < bars; ++k)
            {
                if (! clip && k * base->length() > bars * position) break;
                float gain = 1;
                const double t = k * base->length() / bars;
                const auto source = edit ? edit->mapTime (t, gain) : t;
                const double length = clip ? clip->length() : base->length();
                if (source < 0 || source >= length) continue;
                const float amplitude = gain * peaks[(size_t) jmin (Clip::bins - 1, (int) (source * Clip::bins / length))];
                const float h = jmax (1.0f, (last - first) * jmin (1.0f, std::sqrt (amplitude)));
                g.fillRoundedRectangle (x + 14.0f + 3*k, middle - h/2, 2, h, 1);
            }
        }
        if (base)
        {
            g.setColour (text);
            g.fillRect (x + 14 + (int) (inner * position / base->length()), first, 2, jmax (1, last - first));
        }
    }
}

void Studio::paintTransport (Graphics& g)
{
    const int x = area.getX(), w = area.getWidth(), bottom = area.getBottom();
    const auto centre = Justification::centred;
    const auto rightAlign = Justification::centredRight;
    if (editing && page == delayPage)
    {
        label (g, String (settings.echo.seconds() * 1000, 1) + " ms",
               { delayModel.getX(), bottom - 190, delayModel.getWidth(), 44 }, 16, lilac, centre, true);
    }
    else if (editing && (page == limiter || page == enhancer))
    {
        const auto hint = page == limiter ? "Lookahead applies on next play"
                        : bottom - enhanceMode.getBottom() >= 370 ? "Bars show relative band emphasis"
                        : "Amount controls the effect strength";
        label (g, hint,
               { x, bottom - 225, w, 44 }, 13, soft, centre);
    }
    else if (editingInsert())
    {
        const bool eq = page == equalizer;
        label (g, eq ? "Slope" : "Type", { x, bottom - (eq ? 190 : 225), 82, 44 }, 15, soft,
               Justification::centredLeft, true);
    }
    else if (editingRoom())
    {
        if (showTune())
            label (g, "Vocal Mix", { x, bottom - 240, w, 38 }, 15, soft, Justification::centredLeft, true);
        label (g, reverb.getToggleState() ? String (amount.getValue(), 1) + "%" : String ("Off"),
               { x + w - 70, bottom - 197, 70, 44 }, 15, lilac, rightAlign, true);
    }
    else if (showTune())
    {
        label (g, "Rap v2", { x, bottom - 193, 72, 44 }, 15, lilac, Justification::centredLeft, true);
        label (g, String ((int) intensity.getValue()) + "%", { x + w - 45, bottom - 193, 45, 44 },
               15, text, rightAlign, true);
    }
    else
    {
        label (g, "INPUT", { x, bottom - 186, 78, 23 }, 12, soft, Justification::centredLeft, true);
        label (g, level > 0.0001f ? String (Decibels::gainToDecibels (level), 1) + " dB" : "-- dB",
               { x + w - 75, bottom - 186, 75, 23 }, 13, soft, rightAlign);
        for (int k = 0; k < 36; ++k)
        {
            const bool lit = level > Decibels::decibelsToGain (-54.0f + 1.5f*k);
            g.setColour (! lit ? line : k > 32 ? coral : lilac);
            g.fillRoundedRectangle (x + k * w / 36.0f, bottom - 159.0f, w / 36.0f - 2, 7, 2);
        }
    }
    for (auto* b : { &rewind, &record, &play })
        label (g, b == &rewind ? "Start" : b->getTitle(),
               { b->getX() - 22, bottom - 39, b->getWidth() + 44, 25 }, 14,
               b == &record ? coral : soft, centre, true);
}
}
