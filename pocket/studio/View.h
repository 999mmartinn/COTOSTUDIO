#pragma once
#include "Studio.h"
#include <PocketArt.h>

namespace pocket
{
// Nocturno colours from Source/Theme.h, with a second violet for the dry lane.
const Colour ink (0xff0c0b14), surface (0xff1a1725), line (0xff332e45),
             text (0xfff6f3ff), soft (0xffb0a8cc), lilac (0xffb49aff), coral (0xffff5c7a);

void label (Graphics& g, String title, Rectangle<int> r, float size, Colour colour,
            Justification align = Justification::centredLeft, bool bold = false)
{
    g.setColour (colour);
    g.setFont (Font (FontOptions (size, bold ? Font::bold : Font::plain)));
    g.drawText (title, r, align, true);
}

void Studio::Skin::drawButtonBackground (Graphics& g, Button& b, const Colour& colour, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (1, down ? 6 : 4);
    auto c = colour.getBrightness() > 0.8f ? colour : Colour (0xff302943);
    if (! b.isEnabled() && ! b.getToggleState()) c = c.withAlpha (0.50f);
    g.setColour (down ? c.brighter (0.14f) : over ? c.brighter (0.06f) : c);
    g.fillRoundedRectangle (r, 11);
    g.setColour (Colours::white.withAlpha (b.isEnabled() ? 0.09f : 0.04f));
    g.drawRoundedRectangle (r.reduced (0.5f), 11, 1);
}

void Studio::Skin::drawComboBox (Graphics& g, int w, int h, bool, int, int, int, int, ComboBox& box)
{
    auto r = Rectangle<int> (0, 0, w, h).toFloat().reduced (1, 4);
    g.setColour (Colour (0xff231f33));
    g.fillRoundedRectangle (r, 11);
    g.setColour (box.isEnabled() ? soft : soft.withAlpha (0.4f));
    const auto x = w - 15.0f, y = h / 2.0f;
    g.drawLine (x - 4, y - 2, x, y + 2, 1.6f);
    g.drawLine (x, y + 2, x + 4, y - 2, 1.6f);
}

void Studio::Skin::drawLinearSlider (Graphics& g, int x, int y, int w, int h, float pos, float lo,
                                     float hi, Slider::SliderStyle style, Slider& slider)
{
    if (style != Slider::LinearHorizontal)
        return LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, lo, hi, style, slider);
    const auto mid = y + h * 0.5f;
    g.setColour (line);
    g.fillRoundedRectangle ((float) x, mid - 3, (float) w, 6, 3);
    if (! slider.isEnabled()) return;
    g.setGradientFill (ColourGradient (Colour (0xff8261ff), (float) x, mid, Colour (0xffdd9eff), x + w, mid, false));
    g.fillRoundedRectangle ((float) x, mid - 3, jmax (0.f, pos - x), 6, 3);
    g.setColour (lilac.withAlpha (0.22f));
    g.fillEllipse (pos - 12, mid - 12, 24, 24);
    g.setColour (text);
    g.fillEllipse (pos - 7, mid - 7, 14, 14);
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
        g.setColour (Colour (0xff352c51).withAlpha (alpha));
        g.fillRoundedRectangle (box.reduced (0, 3), 12);
        label (g, "Projects", getLocalBounds().withTrimmedLeft (31), 14, pocket::text.withAlpha (alpha), Justification::centredLeft, true);
        g.setColour (lilac.withAlpha (alpha));
        g.fillRoundedRectangle (11, y - 5, 16, 11, 2);
        g.fillRoundedRectangle (11, y - 7, 8, 5, 1.5f);
        return;
    }
    if (icon != left && icon != right)
    {
        if (rec)
        {
            g.drawEllipse (box, 2);
            g.setGradientFill (ColourGradient (Colour (0xffff8a99).withAlpha (alpha), x, 0,
                                               Colour (0xfffa395e).withAlpha (alpha), x, 76, false));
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
    if (icon == undoArrow || icon == redoArrow)
    {
        const float k = icon == undoArrow ? 1.f : -1.f;
        Path arrow;
        arrow.startNewSubPath (x + 9*k, y + 7);
        arrow.quadraticTo (x + 10*k, y - 5, x - 9*k, y - 5);
        arrow.lineTo (x - 3*k, y - 11);
        arrow.startNewSubPath (x - 9*k, y - 5);
        arrow.lineTo (x - 3*k, y + 1);
        g.strokePath (arrow, PathStrokeType (2.5f));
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
    if (directPanel) directPanel->setBounds (safe);
    repaint();
    area = safe.reduced (safe.getWidth() > 350 ? 20 : 13, 8);
    clips.setBounds (area);
    const int mid = area.getCentreX(), bottom = area.getBottom();
    load.setBounds (area.getRight() - 112, area.getY() + 4, 112, 44);
    monitor.setBounds (load.getBounds());
    const int buttonWidth = jmin (272, area.getWidth() - 24);
    openBeat.setBounds (mid - buttonWidth / 2, area.getY() + area.getHeight() * 65 / 100, buttonWidth, 56);
    const int third = (area.getWidth() - 12) / 3;
    earlier.setBounds (area.getX(), bottom - 239, third, 44);
    lead.setBounds (mid - third / 2, bottom - 239, third, 44);
    later.setBounds (area.getRight() - third, bottom - 239, third, 44);
    const int spacing = jmin (104, area.getWidth() / 3);
    rewind.setBounds (mid - spacing - 28, bottom - 113, 56, 56);
    play.setBounds (mid + spacing - 28, bottom - 113, 56, 56);
    record.setBounds (mid - 40, bottom - 125, 80, 80);
    const int top = area.getHeight() < 630 ? 132 : 166;
    lanes = area.withTrimmedTop (top).withTrimmedBottom (showTune() || shortcuts() ? 248 : 200);
    auto row = area.withY (bottom - 239).withHeight (44);
    tune.setBounds (row.removeFromLeft (area.getWidth() > 320 ? 108 : 91));
    row.removeFromLeft (6);
    tonic.setBounds (row.removeFromLeft (area.getWidth() > 320 ? 76 : 64));
    scale.setBounds (row.withTrimmedLeft (6));
    intensity.setBounds (area.getX() + 73, bottom - 193, area.getWidth() - 115, 44);
    mixButton.setBounds (area.getRight() - 83, lanes.getY() + 2, 77, 44);
    punch.setBounds (mixButton.getX() - 90, lanes.getY() + 2, 85, 44);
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
    const int padding = area.getWidth() > 320 ? 102 : 90;
    if (editingRoom())
    {
        amount.setBounds (area.getX() + padding, bottom - 197, area.getWidth() - padding - 70, 44);
        reverb.setBounds (area.getX(), amount.getY(), padding, 44);
    }
    const int nav = lanes.getCentreY() + 6;
    editClips.setBounds (area.getRight() - 166, nav, 66, 44);
    previous.setBounds (area.getRight() - 94, nav, 44, 44);
    next.setBounds (area.getRight() - 49, nav, 44, 44);
    if (mixing && ! editing && ! layerView)
    {
        const int unit = area.getWidth() / 4;
        settingsButton.setBounds (area.getX(), header, unit - 4, 44);
        showLayers.setBounds (area.getX() + unit, header, unit - 4, 44);
        resetMix.setBounds (area.getX() + unit * 2, header, unit - 4, 44);
        closeMix.setBounds (area.getX() + unit * 3, header, area.getWidth() - unit * 3, 44);
        const bool compact = area.getHeight() < 630;
        for (Component* c : std::array<Component*, 4> { &tune, &tonic, &scale, &intensity })
            c->setVisible (showTune() && ! compact);
        const int start = header + (compact ? 49 : 81);
        const int end = bottom - (compact ? 143 : showTune() ? 248 : 200);
        const int step = jlimit (44, 80, (end - start - 46) / 4);
        for (int i = 0; i < 3; ++i)
            spaceButtons[i].setBounds (area.getX() + i * (third + 6), start, third, 44);
        int row = start + 46 + (step - 44) / 2;
        for (auto* f : { &beatGain, &vocalGain, &delayWet, &amount })
        {
            f->setBounds (area.getX() + padding, row, area.getWidth() - padding - 70, 44);
            row += step;
        }
        delayButton.setBounds (area.getX(), delayWet.getY(), padding, 44);
        reverb.setBounds (area.getX(), amount.getY(), padding, 44);
    }
    if (layerView)
    {
        settingsButton.setBounds (area.getX(), header, 79, 44);
        const int leadY = header + (area.getHeight() < 630 ? 48 : 67);
        previous.setBounds (area.getRight() - 94, leadY, 44, 44);
        next.setBounds (area.getRight() - 44, leadY, 44, 44);
        for (int i = 0; i < 3; ++i)
            roleButtons[i].setBounds (area.getX() + i * (third + 6), leadY + 46, third, 44);
        const int first = leadY + (area.getHeight() < 630 ? 94 : 120);
        const int step = jlimit (45, 80, (bottom - first - 88) / 4);
        int row = first;
        for (auto& item : layerRows)
        {
            item.pick.setBounds (area.getX(), row, area.getWidth() - 204, 44);
            item.up.setBounds (area.getRight() - 44, row, 44, 44);
            item.down.setBounds (area.getRight() - 91, row, 44, 44);
            item.mute.setBounds (area.getRight() - 151, row, 57, 44);
            item.pin.setBounds (area.getRight() - 203, row, 49, 44);
            row += step;
        }
        audition.setBounds (area.getX(), bottom - 52, area.getWidth() / 3, 48);
        overdubButton.setBounds (audition.getRight() + 6, bottom - 52, area.getRight() - audition.getRight() - 6, 48);
    }

}

void Studio::paintLayers (Graphics& g)
{
    const int x = area.getX(), w = area.getWidth();
    label (g, "Layers", { x + 80, settingsButton.getY(), w - 160, 44 }, 18, text, Justification::centred, true);
    label (g, "Take " + String (selected + 1) + "   /   " + String (int (takes.size())),
           { x + 3, previous.getY(), w - 102, 44 }, 17, text, Justification::centredLeft, true);
    const int first = layerRows[0].pin.getY();
    if (area.getHeight() >= 630)
        label (g, "PINNED   " + String (layers()) + " / 3", { x + 4, first - 28, w, 22 }, 12, soft, Justification::centredLeft, true);
    for (const auto& row : layerRows)
    {
        if (row.id < 0) continue;
        const auto& edit = tracks.at (row.id).current;
        const int y = row.pin.getY();
        const auto tint = row.id == selected ? lilac : soft;
        g.setColour (tint.withAlpha (row.id == selected ? .12f : .05f));
        const bool waveform = layerRows[1].pin.getY() - first >= 72;
        g.fillRoundedRectangle ((float) x, (float) y, (float) w, waveform ? 68.f : 44.f, 11);
        if (waveform)
        {
            const auto* audio = row.id == selected ? voice.get() : tracks.at (row.id).layer.get();
            const int bars = (w - 16) / 3;
            g.setColour (tint.withAlpha (.84f));
            for (int k = 0; k < bars; ++k)
            {
                float gain = 1;
                const auto t = edit.mapTime (base->length() * k / bars, gain);
                const auto peak = t < 0 || t >= audio->length() ? 0.f
                                  : audio->peaks[(size_t) jmin (Clip::bins - 1, (int) (t * Clip::bins / audio->length()))];
                const auto height = jlimit (1.f, 18.f, 18.f * std::sqrt (gain * peak));
                g.fillRoundedRectangle (x + 8.f + k*3, y + 54.f - height/2, 2, height, 1);
            }
            if (running)
            {
                g.setColour (text);
                g.fillRect (x + 8 + (int) ((w - 16) * position / base->length()), y + 44, 2, 20);
            }
        }
        label (g, "Take " + String (row.id + 1), { x + 8, y + 3, w - 213, 20 }, 14, tint, Justification::centredLeft, true);
        label (g, String (edit.db) + " dB", { x + 8, y + 22, w - 213, 18 }, 13, edit.muted ? coral : soft);
    }
    const auto hint = busy ? status : running ? clockText (position) + "    /    Stop to edit"
                    : layerMessage.isNotEmpty() ? layerMessage : "Pin takes to hear them while recording";
    label (g, hint, { x, audition.getY() - 32, w, 28 }, 13, soft, Justification::centred);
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
        if (f == &beatGain && area.getHeight() >= 630)
        {
            label (g, "VOCAL SPACE", { x + 3, spaceButtons[0].getY() - 29, area.getWidth(), 24 },
                   12, soft, Justification::centredLeft, true);
            label (g, "All voices", { x, spaceButtons[0].getY() - 29, area.getWidth() - 3, 24 },
                   13, lilac, Justification::centredRight);
        }
        const auto v = f->getValue();
        const int y = f->getY();
        g.setColour (f == &beatGain || f == &vocalGain ? Colour (0xff1a1727) : Colour (0xff211b30));
        g.fillRoundedRectangle ((float) x, (float) y, (float) area.getWidth(), 44, 11);
        if (f != &amount && f != &delayWet)
            label (g, f == &beatGain ? "Beat" : "Vocal", { x + 5, y, 80, 44 }, 16, text,
                   Justification::centredLeft, true);
        const auto value = f == &delayWet ? (settings.delayOn ? String (v, 1) + "%" : String ("Off"))
                         : f == &amount ? (reverb.getToggleState() ? String (v, 1) + "%" : String ("Off"))
                         : v <= -60 ? String ("Mute") : String (v, 1) + " dB";
        label (g, value, { right - 70, y, 65, 44 }, 14, lilac, Justification::centredRight, true);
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
    g.setGradientFill (ColourGradient (Colour (0xff211934), getWidth() * 0.5f, 0,
                                       ink, getWidth() * 0.5f, 340, false));
    g.fillRect (getLocalBounds());
    const int x = area.getX(), y = area.getY(), w = area.getWidth();
    const auto badge = ImageCache::getFromMemory (PocketArt::CotoStudio_jpg, PocketArt::CotoStudio_jpgSize);
    const Rectangle<float> badgeBox ((float) x, y + 6.f, 40.f, 40.f);
    {
        Graphics::ScopedSaveState save (g);
        Path frame;
        frame.addRoundedRectangle (badgeBox, 12);
        g.reduceClipRegion (frame);
        g.drawImage (badge, badgeBox, RectanglePlacement::fillDestination);
    }
    label (g, "CotoStudio", { x + 50, y + 4, w - 163, 25 }, 19, text, Justification::centredLeft, true);
    label (g, "P O C K E T", { x + 51, y + 26, 100, 19 }, 12, lilac, Justification::centredLeft, true);
    if (! base)
    {
        const int cy = openBeat.getY() - (area.getHeight() < 630 ? 165 : 221);
        const auto cx = (float) area.getCentreX();
        g.setGradientFill (ColourGradient (Colour (0xff482478), cx, cy, ink.withAlpha (0.f), cx + w * .62f, cy, true));
        g.fillRect (area.withTrimmedTop (59));
        for (int i = 0; i < 36; ++i)
        {
            Path wave;
            for (int k = 0; k <= w; k += 2)
            {
                const float t = (float) k / w, f = i / 35.f;
                const float env = std::sin (MathConstants<float>::pi * t);
                const auto point = Point<float> (x + k, cy + env * (35.f * (f - .5f) +
                    (area.getHeight() < 630 ? 41.f : 64.f) * std::sin (t * 10.f + f * 3.9f)));
                if (k == 0) wave.startNewSubPath (point);
                else wave.lineTo (point);
            }
            g.setColour (lilac.interpolatedWith (Colour (0xffff85cc), i / 35.f).withAlpha (.75f));
            g.strokePath (wave, PathStrokeType (1.f));
        }
        const int button = openBeat.getY();
        label (g, "Start a session", { x, button - 91, w, 42 }, 31, text, Justification::centred, true);
        label (g, "Choose a beat to record your first line.", { x, button - 50, w, 29 }, 15, soft, Justification::centred);
        label (g, busy || status != "Open a beat to get started" ? status : "WAV    MP3    FLAC    AIFF",
               { x, button + 62, w, 36 }, 14, soft, Justification::centred);
        return;
    }
    g.setColour (line);
    g.fillRect (x, y + 58, w, 1);
    if (layerView) return paintLayers (g);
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
    const bool live = writing && (! punching() || pass.active);
    const bool tuning = wantsTune() && (! preview || stale);
    const auto accent = live ? coral : running ? Colour (0xff77e7cb) : lilac;
    const auto state = busy ? "WORKING" : live ? "REC" : writing ? "ARMED" : running ? "PLAYING" : "READY";
    const int row = y + (compact ? 56 : 68);
    const int digits = compact ? 38 : 54;
    const auto time = clockText (position);
    const Font clockFont (FontOptions ((float) digits, Font::bold));
    const auto mainTime = time.substring (0, 5);
    const int width = jmin (w - 153, GlyphArrangement::getStringWidthInt (clockFont, mainTime) + 1);
    label (g, mainTime, { x, row, width, digits + 5 }, (float) digits, text, Justification::centredLeft, true);
    label (g, time.substring (5), { x + width, row + digits / 4, 63, digits * 3 / 4 + 3 },
           digits * .64f, accent, Justification::centredLeft, true);
    const int end = x + w;
    const auto stateWidth = GlyphArrangement::getStringWidthInt (Font (FontOptions (13.f, Font::bold)), state);
    g.setColour (accent);
    g.fillEllipse (end - stateWidth - 14.f, row + 10.f, 7, 7);
    label (g, state, { end - 80, row + 2, 80, 23 }, 13, accent, rightAlign, true);
    label (g, clockText (base->length()).substring (0, 5) + " total", { end - 95, row + 23, 95, 20 }, 13, soft, rightAlign);
    label (g, tuning && ! busy && ! waiting ? String::fromUTF8 ("Tuning…") : status,
           { x, lanes.getY() - 31, w, 24 }, 14, live ? coral : soft);
    const int laneHeight = (lanes.getHeight() - 10) / 2;
    const int inner = w - 28;
    for (int i = 0; i < 2; ++i)
    {
        const int top = lanes.getY() + i * (laneHeight + 10);
        const Clip* clip = i == 0 ? base.get() : writing ? nullptr : voice.get();
        const auto tint = i == 0 ? lilac : writing ? coral : Colour (0xffdd97ff);
        g.setGradientFill (ColourGradient (i == 0 ? Colour (0xff292342) : Colour (0xff2c1e39),
                                            (float) x, (float) top, surface,
                                            (float) (x + w), (float) (top + laneHeight), false));
        g.fillRoundedRectangle ((float) x, (float) top, (float) w, (float) laneHeight, 18);
        g.setColour (tint.withAlpha (0.18f));
        g.drawRoundedRectangle (x + 0.5f, top + 0.5f, w - 1.0f, laneHeight - 1.0f, 18, 1);
        g.setColour (tint);
        for (int n = 0; n < 5; ++n)
        {
            constexpr int sizes[] { 6, 14, 21, 11, 6 };
            g.fillRoundedRectangle (x + 12.f + 3*n, top + 23.f - sizes[n]*.5f, 2, (float) sizes[n], 1);
        }
        const bool hasEditor = i == 1 && editClips.isVisible();
        label (g, hasEditor ? (tracks.count (selected) && tracks.at (selected).layer ? "Layer" : "Vocal")
                       : i == 0 ? (punch.isVisible() ? "Beat" : "Instrumental") : wantsTune() && ! tuning ? "Tuned Vocal"
                       : showTune() && currentMix().reverb > 0 ? "Vocal" : "Dry Vocal", { x + 31, top + 8, w - (hasEditor ? 201 : i == 0 && punch.isVisible() ? 205 : 40), 28 },
               17, text, Justification::centredLeft, true);
        if (i == 1 && writing && punching() && ! pass.active && position < cue)
            label (g, "Cue in " + String (std::ceil ((cue - position) * 10) / 10, 1) + " s",
                   { x + w - 136, top + 8, 120, 28 }, 16, Colour (0xffffca75), rightAlign, true);
        if (laneHeight > 103)
        {
            const bool muted = hasEditor && tracks.count (selected) && tracks.at (selected).current.muted;
            const String subtitle = i == 0 ? base->name
                : writing ? (punching() ? "Phrases   /   " + String (pass.count) : String ("Mono input")) : voice ? "Take " + String (selected + 1)
                  + " of " + String ((int) takes.size()) + (muted ? "   /   Muted"
                  : layers() ? "   /   Layers " + String (layers()) : String::fromUTF8 ("   ·   24-bit WAV")) : "No takes";
            label (g, subtitle, { x + 15, top + (hasEditor ? 41 : 33), inner, 19 }, 13.5f, soft);
        }
        const int first = top + (laneHeight > 103 ? (hasEditor ? 64 : 56) : 44), last = top + laneHeight - (laneHeight > 145 ? 24 : 9);
        if (laneHeight > 145)
            for (int tick = 0; tick <= 4; ++tick)
            {
                const int tx = x + 14 + jlimit (0, inner - 36, inner * tick / 4 - 18);
                label (g, clockText (base->length() * tick / 4).substring (0, 5),
                       { tx, last + 1, 36, 19 }, 12, soft, centre);
            }
        const int middle = (first + last) / 2;
        g.setColour (line);
        g.fillRect (x + 14, middle, inner, 1);
        for (int k = 1; k < 8; ++k)
            g.fillRect (x + 14 + k * inner / 8, first, 1, jmax (1, last - first));
        {
            const bool overdub = i == 1 && writing && punching();
            const auto* edit = i == 1 && tracks.count (selected) ? &tracks.at (selected).current : nullptr;
            const int bars = jmax (1, inner / 3);
            int phrase = 0;
            for (int k = 0; k < bars; ++k)
            {
                const double t = k * base->length() / bars;
                auto* sourceClip = clip;
                auto colour = tint;
                if (overdub)
                {
                    const auto frame = t * hz;
                    while (phrase < pass.count && frame >= pass.phrases[phrase].last) ++phrase;
                    const bool captured = t <= position && phrase < pass.count
                        && ! pass.phrases[phrase].skipped && frame >= pass.phrases[phrase].first;
                    if (! captured)
                    {
                        if (! voice) continue;
                        sourceClip = voice.get();
                        colour = Colour (0xffb98ad9);
                    }
                }
                else if (! sourceClip && (! writing || t > position)) break;
                float gain = 1;
                const auto source = sourceClip && edit ? edit->mapTime (t, gain) : t;
                const double length = sourceClip ? sourceClip->length() : base->length();
                if (source < 0 || source >= length) continue;
                const auto& peaks = sourceClip ? sourceClip->peaks : trace;
                const float amplitude = gain * peaks[(size_t) jmin (Clip::bins - 1, (int) (source * Clip::bins / length))];
                const float h = jmax (1.0f, (last - first) * jmin (1.0f, std::sqrt (amplitude)));
                g.setColour (colour.interpolatedWith (text, t < position ? .20f : 0.f));
                g.fillRoundedRectangle (x + 14.0f + 3*k, middle - h/2, 2, h, 1);
            }
        }
        {
            if (cue > 0 && (punching() || ! writing))
            {
                const auto mark = x + 14.f + (float) (inner * cue / base->length());
                if (punching() && position < cue)
                {
                    const float from = x + 14.f + (float) (inner * position / base->length());
                    g.setColour (Colour (0x18ffca75));
                    g.fillRect (from, (float) first, mark - from, (float) (last - first));
                }
                g.setColour (Colour (0xffffca75));
                g.fillRect (mark, (float) first, 1.f, (float) (last - first));
                Path flag;
                flag.addTriangle (mark - 5, first, mark + 5, first, mark, first + 7);
                g.fillPath (flag);
            }
            const auto px = x + 14 + (int) (inner * position / base->length());
            g.setColour (live ? coral : text);
            g.fillRect (px, first, 2, jmax (1, last - first));
            g.fillRoundedRectangle (px - 2.f, first - 2.f, 6, 5, 2);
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
    else if (mixing && ! editing && area.getHeight() < 630)
    {
        // Compact mixers use the space above transport for all four faders.
    }
    else if (shortcuts())
    {
        label (g, "Cue  " + clockText (cue), { x, bottom - 193, w / 2, 44 }, 15, Colour (0xffffca75), Justification::centredLeft, true);
        label (g, "From  " + clockText (launchPoint()), { x + w / 2, bottom - 193, w / 2, 44 }, 14, soft, rightAlign);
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
    g.setColour (line);
    g.fillRect (x, bottom - 140, w, 1);
    for (auto* b : { &rewind, &record, &play })
        label (g, b->getTitle(),
               { b->getX() - 22, bottom - 39, b->getWidth() + 44, 25 }, 14,
               b == &record ? coral : soft, centre, true);
}
}
