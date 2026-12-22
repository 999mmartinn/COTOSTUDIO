#pragma once

#include "Theme.h"

namespace theme
{
// Previews and live controls use the same palette. Building one never changes the active skin.
inline Palette paletteFor (Skin skin)
{
    Palette next;
    if (skin == Skin::prisma)
    {
        // Greys with no hue at all, ivory for what is switched on. The channel colours below
        // (sky, pink, mint...) keep their values: they belong to the song.
        next.bg          = juce::Colour (0xff0b0c0d);
        next.panel       = juce::Colour (0xff17191b);
        next.well        = juce::Colour (0xff0f1011);
        next.wellAlt     = juce::Colour (0xff131416);
        next.button      = juce::Colour (0xff25282b);
        next.buttonHover = juce::Colour (0xff33373b);
        next.raised      = juce::Colour (0xff2c2f33);
        next.line        = juce::Colour (0xff292c2f);
        next.menu        = juce::Colour (0xff1f2224);
        next.text        = juce::Colour (0xfff4f2ea);
        next.muted       = juce::Colour (0xffb7b8b6);
        next.dim         = juce::Colour (0xffa8aaa9);
        next.accent      = juce::Colour (0xfff1ecdd);
        next.accentSoft  = juce::Colour (0xff383c40);
        next.accentText  = juce::Colour (0xff101112);
        next.lcd         = juce::Colour (0xff0f1011);
        next.lcdText     = next.text;
        next.lcdMuted    = next.dim;
        next.lane1       = juce::Colour (0xff17191b);
        next.lane2       = juce::Colour (0xff131416);
        next.grid        = juce::Colour (0xff1f2224);
        next.gridBar     = juce::Colour (0xff34383b);
        next.stepOff     = juce::Colour (0xff2a2d30);
        next.stepOffAlt  = juce::Colour (0xff383c40);
        next.red         = juce::Colour (0xffff4f5e);
        next.redSoft     = juce::Colour (0xff43201f);
        next.green       = juce::Colour (0xff4ccb8b);
    }
    else if (skin == Skin::orbita)
    {
        // Enamel chassis, printed ivory legends and amber vacuum display.
        next.bg          = juce::Colour (0xff071516);
        next.panel       = juce::Colour (0xff193337);
        next.well        = juce::Colour (0xff0c2022);
        next.wellAlt     = juce::Colour (0xff11292c);
        next.button      = juce::Colour (0xff254348);
        next.buttonHover = juce::Colour (0xff315256);
        next.raised      = juce::Colour (0xff36575a);
        next.line        = juce::Colour (0xff365358);
        next.menu        = juce::Colour (0xff183034);
        next.text        = juce::Colour (0xffffefd6);
        next.muted       = juce::Colour (0xffc2d4cb);
        next.dim         = juce::Colour (0xffabc3bb);
        next.accent      = juce::Colour (0xffff8c50);
        next.accentSoft  = juce::Colour (0xff703921);
        next.accentText  = next.bg;
        next.lcd         = juce::Colour (0xff1d1610);
        next.lcdText     = juce::Colour (0xffffbf58);
        next.lcdMuted    = juce::Colour (0xffdabd93);
        next.lane1       = juce::Colour (0xff152f32);
        next.lane2       = next.wellAlt;
        next.grid        = juce::Colour (0xff244144);
        next.gridBar     = juce::Colour (0xff4b6967);
        next.stepOff     = juce::Colour (0xff416264);
        next.stepOffAlt  = juce::Colour (0xff597471);
    }
    else if (skin == Skin::boreal)
    {
        next.bg          = juce::Colour (0xff030d20);
        next.panel       = juce::Colour (0xff10274b);
        next.well        = juce::Colour (0xff051631);
        next.wellAlt     = juce::Colour (0xff0c1d3c);
        next.button      = juce::Colour (0xff193966);
        next.buttonHover = juce::Colour (0xff22497b);
        next.raised      = juce::Colour (0xff244976);
        next.line        = juce::Colour (0xff2b5081);
        next.menu        = juce::Colour (0xff10264a);
        next.text        = juce::Colour (0xffedf9ff);
        next.muted       = juce::Colour (0xffc7dcf8);
        next.dim         = juce::Colour (0xffabc9f2);
        next.accent      = juce::Colour (0xff64ecff);
        next.accentSoft  = juce::Colour (0xff174974);
        next.accentText  = juce::Colour (0xff05132e);
        next.lcd         = juce::Colour (0xff03142a);
        next.lcdText     = juce::Colour (0xffa5f8ff);
        next.lcdMuted    = juce::Colour (0xff90bee8);
        next.lane1       = juce::Colour (0xff0d2345);
        next.lane2       = juce::Colour (0xff091c39);
        next.grid        = juce::Colour (0xff16325a);
        next.gridBar     = juce::Colour (0xff325887);
        next.stepOff     = juce::Colour (0xff254874);
        next.stepOffAlt  = juce::Colour (0xff376197);
    }
    else if (skin == Skin::cabaret)
    {
        next.bg          = juce::Colour (0xff180b15);
        next.panel       = juce::Colour (0xff361527);
        next.well        = juce::Colour (0xff210e1b);
        next.wellAlt     = juce::Colour (0xff291021);
        next.button      = juce::Colour (0xff542139);
        next.buttonHover = juce::Colour (0xff692d46);
        next.raised      = juce::Colour (0xff63243d);
        next.line        = juce::Colour (0xff70324b);
        next.menu        = juce::Colour (0xff361627);
        next.text        = juce::Colour (0xfffff0db);
        next.muted       = juce::Colour (0xffe8c8c0);
        next.dim         = juce::Colour (0xffdfafa9);
        next.accent      = juce::Colour (0xfff8cc80);
        next.accentSoft  = juce::Colour (0xff703146);
        next.accentText  = juce::Colour (0xff210e19);
        next.lcd         = juce::Colour (0xff200913);
        next.lcdText     = juce::Colour (0xffffaecb);
        next.lcdMuted    = juce::Colour (0xfff2bc94);
        next.lane1       = juce::Colour (0xff341627);
        next.lane2       = juce::Colour (0xff2c1021);
        next.grid        = juce::Colour (0xff472039);
        next.gridBar     = juce::Colour (0xff75405a);
        next.stepOff     = juce::Colour (0xff602440);
        next.stepOffAlt  = juce::Colour (0xff823454);
    }
    else if (skin == Skin::vector)
    {
        next.bg          = juce::Colour (0xff070808);
        next.panel       = juce::Colour (0xff161818);
        next.well        = juce::Colour (0xff0b0c0d);
        next.wellAlt     = juce::Colour (0xff111314);
        next.button      = juce::Colour (0xff292d2e);
        next.buttonHover = juce::Colour (0xff404647);
        next.raised      = juce::Colour (0xff373c3c);
        next.line        = juce::Colour (0xff383f40);
        next.menu        = juce::Colour (0xff16191a);
        next.text        = juce::Colour (0xfff4f8f6);
        next.muted       = juce::Colour (0xffc3cfca);
        next.dim         = juce::Colour (0xffafbcb6);
        next.accent      = juce::Colour (0xffc0ff37);
        next.accentSoft  = juce::Colour (0xff304715);
        next.accentText  = juce::Colour (0xff101506);
        next.lcd         = juce::Colour (0xff090c08);
        next.lcdText     = juce::Colour (0xffc0ff37);
        next.lcdMuted    = juce::Colour (0xffc0d49c);
        next.lane1       = juce::Colour (0xff171919);
        next.lane2       = juce::Colour (0xff121415);
        next.grid        = juce::Colour (0xff222627);
        next.gridBar     = juce::Colour (0xff454d4e);
        next.stepOff     = juce::Colour (0xff292e30);
        next.stepOffAlt  = juce::Colour (0xff383f40);
    }
    return next;
}
}
