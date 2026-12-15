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
    const bool rec = getName() == "Grabar";
    const auto box = getLocalBounds().toFloat().reduced (down ? 3.0f : 1.0f);
    const auto x = box.getCentreX(), y = box.getCentreY();
    const float alpha = isEnabled() ? 1.0f : 0.38f;
    g.setColour ((rec ? coral : icon == folder ? lilac : Colour (0xff352b5c)).withAlpha (alpha));
    if (icon == folder)
    {
        g.fillRoundedRectangle (box, 13);
        label (g, "Abrir base", getLocalBounds().withTrimmedLeft (31), 14, ink, Justification::centredLeft, true);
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
    area = getLocalBounds();
   #if JUCE_IOS
    if (auto* display = Desktop::getInstance().getDisplays().getDisplayForRect (getScreenBounds()))
        area = display->safeAreaInsets.subtractedFrom (area);
   #endif
    area = area.reduced (area.getWidth() > 350 ? 20 : 13, 8);
    const int mid = area.getCentreX(), bottom = area.getBottom();
    load.setBounds (area.getRight() - 112, area.getY() + 4, 112, 44);
    const int spacing = jmin (104, area.getWidth() / 3);
    rewind.setBounds (mid - spacing - 28, bottom - 113, 56, 56);
    play.setBounds (mid + spacing - 28, bottom - 113, 56, 56);
    record.setBounds (mid - 40, bottom - 125, 80, 80);
    lanes = area.withTrimmedTop (area.getHeight() < 630 ? 151 : 184).withTrimmedBottom (200);
    const int nav = lanes.getCentreY() + 6;
    previous.setBounds (area.getRight() - 94, nav, 44, 44);
    next.setBounds (area.getRight() - 49, nav, 44, 44);
}

void Studio::paint (Graphics& g)
{
    g.fillAll (ink);
    g.setGradientFill (ColourGradient (Colour (0xff251841), getWidth() * 0.5f, 0,
                                       ink, getWidth() * 0.5f, 340, false));
    g.fillRect (getLocalBounds());
    const int x = area.getX(), y = area.getY(), w = area.getWidth(), bottom = area.getBottom();
    const auto centre = Justification::centred;
    const auto rightAlign = Justification::centredRight;
    const bool compact = area.getHeight() < 630;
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
    label (g, clockText (position), { x, y + (compact ? 59 : 71), w, 58 },
           compact ? 43 : 54, writing ? coral : text, centre, true);
    label (g, status, { x, lanes.getY() - 37, w, 24 }, 14, writing ? coral : soft, centre);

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
        label (g, i == 0 ? "Instrumental" : "Voz seca", { x + 31, top + 8, w - 125, 28 },
               17, text, Justification::centredLeft, true);
        if (i == 0)
            label (g, clockText (base ? base->length() : 0).substring (0, 5),
                   { x + w - 90, top + 8, 74, 28 }, 15, soft, rightAlign);
        if (laneHeight > 103)
        {
            const String subtitle = i == 0 ? (base ? base->name : "WAV, FLAC, MP3 o AIFF")
                : writing ? String ("Entrada mono") : voice ? "Toma " + String (selected + 1)
                  + " de " + String ((int) takes.size()) + String::fromUTF8 ("   ·   WAV 24 bits") : "Sin tomas";
            label (g, subtitle, { x + 15, top + 33, inner, 19 }, 13.5f, soft);
        }
        const int first = top + (laneHeight > 103 ? 56 : 42), last = top + laneHeight - 12;
        const int middle = (first + last) / 2;
        g.setColour (line);
        g.fillRect (x + 14, middle, inner, 1);
        for (int k = 1; k < 8; ++k)
            g.fillRect (x + 14 + k * inner / 8, first, 1, jmax (1, last - first));
        if (base && (clip || (i == 1 && writing)))
        {
            const auto& peaks = clip ? clip->peaks : trace;
            const int bars = jmax (1, (int) (inner / 3 * (clip ? clip->length() / base->length() : 1.0)));
            g.setColour (tint);
            for (int k = 0; k < bars; ++k)
            {
                if (! clip && k * base->length() > bars * position) break;
                const float amplitude = peaks[(size_t) (k * Clip::bins / bars)];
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
    label (g, "ENTRADA", { x, bottom - 186, 78, 23 }, 12, soft, Justification::centredLeft, true);
    label (g, level > 0.0001f ? String (Decibels::gainToDecibels (level), 1) + " dB" : "-- dB",
           { x + w - 75, bottom - 186, 75, 23 }, 13, soft, rightAlign);
    for (int k = 0; k < 36; ++k)
    {
        const bool lit = level > Decibels::decibelsToGain (-54.0f + 1.5f*k);
        g.setColour (! lit ? line : k > 32 ? coral : lilac);
        g.fillRoundedRectangle (x + k * w / 36.0f, bottom - 159.0f, w / 36.0f - 2, 7, 2);
    }
    for (auto* b : { &rewind, &record, &play })
        label (g, b == &rewind ? "Inicio" : b->getTitle(),
               { b->getX() - 22, bottom - 39, b->getWidth() + 44, 25 }, 14,
               b == &record ? coral : soft, centre, true);
}
}
