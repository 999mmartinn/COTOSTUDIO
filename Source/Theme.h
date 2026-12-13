#pragma once

#include <JuceHeader.h>

/**
    COTOSTUDIO's look ("Nocturno"): near-black violet, a lilac accent and aqua read-outs.

    Nocturno Studio uses matte surfaces and light from above. Keep the
    moving parts independent of static artwork and the song model.
*/
namespace theme
{
    //==============================================================================
    namespace colours
    {
        inline const juce::Colour bg          { 0xff0b0a11 };   // window
        inline const juce::Colour panel       { 0xff1a1725 };   // panels
        inline const juce::Colour well        { 0xff100e17 };   // fields (sunk into the panel)
        inline const juce::Colour wellAlt     { 0xff14121c };   // inside panels (dock, grids)
        inline const juce::Colour button      { 0xff2a2539 };   // buttons: a soft fill with a thin lighter edge
        inline const juce::Colour buttonHover { 0xff373049 };
        inline const juce::Colour raised      { 0xff2b2640 };   // hover
        inline const juce::Colour line        { 0xff332e45 };   // borders
        inline const juce::Colour menu        { 0xff211d2e };   // pop-up menus, tooltips
        inline const juce::Colour text        { 0xfff6f3ff };
        inline const juce::Colour muted       { 0xffb0a8cc };
        inline const juce::Colour dim         { 0xffaaa1c5 };
        inline const juce::Colour accent      { 0xffa98bff };   // light lilac
        inline const juce::Colour accentSoft  { 0xff352b5c };   // selection background
        inline const juce::Colour accentText  { 0xff17131f };   // text on the accent
        inline const juce::Colour lcd         { 0xff07060b };
        inline const juce::Colour lcdText     { 0xff86ecd6 };
        inline const juce::Colour lcdMuted    { 0xff9490ae };
        inline const juce::Colour lane1       { 0xff1b1826 };
        inline const juce::Colour lane2       { 0xff14121c };
        inline const juce::Colour grid        { 0xff272336 };
        inline const juce::Colour gridBar     { 0xff4a4268 };
        inline const juce::Colour stepOff     { 0xff2a2639 };
        inline const juce::Colour stepOffAlt  { 0xff3d3556 };
        inline const juce::Colour red         { 0xffff5c7a };
        inline const juce::Colour redSoft     { 0xff3d2232 };
        inline const juce::Colour green       { 0xff34c987 };
        inline const juce::Colour teal        { 0xff38c9b6 };
        inline const juce::Colour amber       { 0xffe8b530 };
        inline const juce::Colour sky         { 0xff3fa2db };
        inline const juce::Colour pink        { 0xffe0559a };
        inline const juce::Colour orange      { 0xfff08a3c };
        inline const juce::Colour mint        { 0xff38b37c };
        inline const juce::Colour violet      { 0xff9b7bf0 };
        inline const juce::Colour lilac       { 0xffc9b6ff };
    }

    namespace studio
    {
        using namespace colours;
        inline const auto surface0 = bg, surface1 = wellAlt, surface2 = panel, surface3 = button;
        inline const auto subtle = line.interpolatedWith (panel, 0.45f), stroke = line,
                          strong = line.interpolatedWith (muted, 0.32f);
        inline const auto glowLilac = accent.withAlpha (0.22f), glowAqua = lcdText.withAlpha (0.14f),
                          glowRed = red.withAlpha (0.24f), glowGreen = green.withAlpha (0.20f);
        inline juce::Colour hover (juce::Colour c)    { return c.interpolatedWith (text, 0.09f); }
        inline juce::Colour pressed (juce::Colour c)  { return c.interpolatedWith (bg, 0.19f); }
        inline juce::Colour disabled (juce::Colour c) { return c.interpolatedWith (panel, 0.55f); }
        constexpr float small = 2, medium = 4, large = 6, card = 10, hairline = 1, iconStroke = 1.5f;
        constexpr int unit = 4, compact = 24, control = 28, tall = 32;
    }

    enum class Elevation { flat, raised, floating };
    /** Pick readable ink for opaque user colours using WCAG relative luminance. */
    juce::Colour inkOn (juce::Colour background);
    std::unique_ptr<juce::FocusChangeListener> watchFocus (juce::Component&);
    float pixel (juce::Graphics&);
    void topLight (juce::Graphics&, juce::Rectangle<float>, float radius, Elevation);
    void surface (juce::Graphics&, juce::Rectangle<float>, juce::Colour, float radius, Elevation);

    /** Colours for channels, patterns, people (in order). */
    juce::Colour channelColour (int index);

    //==============================================================================
    // Fonts: Inter for the interface, JetBrains Mono for numbers (both built in).
    enum class Weight { regular, medium, semibold, bold };
    juce::Font ui (float height, Weight = Weight::regular);
    juce::Font mono (float height, bool bold = false);

    //==============================================================================
    namespace type
    {
        inline auto caption() { return ui (11); }
        inline auto body()    { return ui (13); }
        inline auto label()   { return ui (12, Weight::semibold); }
        inline auto title()   { return ui (15, Weight::semibold); }
        inline auto display() { return mono (19, true); }
    }

    // Icons, drawn (no image files), designed on a 16 x 16 grid.
    enum class Icon
    {
        none = 0, play, stop, record, metronome, undo, redo, gear, share, focus, folder, plus, close,
        chevronDown, chevronLeft, chevronRight, detach, attach, fullScreen, note, wave, search, file,
        people, automation, mixer, pianoRoll, check, sounds, menu, link, exitFullScreen,
        pencil, select, slice, magnet, playlist, rack
    };

    void drawIcon (juce::Graphics&, Icon, juce::Rectangle<float> area, juce::Colour, float strokeWidth = studio::iconStroke);

    /** Puts an icon on a TextButton (drawn by the look; the text, if any, follows it). */
    void setIcon (juce::Button&, Icon);
    /** Button styles (drawn by the look): "accent", "play", "record", "flat", "toggle" (accent when on). */
    void setStyle (juce::Button&, const char* style);

    //==============================================================================
    // Panels are rounded cards (like the design): fillPanel in paint(), framePanel in
    // paintOverChildren() so the corners and border stay clean over scrolling content.
    constexpr float panelRadius = studio::card;
    void fillPanel (juce::Graphics&, juce::Rectangle<int> area, juce::Colour fill = colours::panel);
    void framePanel (juce::Graphics&, juce::Rectangle<int> area);
    /** A panel's title row text: bold title, then a muted note. Returns what's left of the row. */
    juce::Rectangle<int> drawPanelTitle (juce::Graphics&, juce::Rectangle<int> row, const juce::String& title, const juce::String& note = {});
    /** Small caps heading (PATTERNS, CHAT...). */
    void drawHeading (juce::Graphics&, juce::Rectangle<int> area, const juce::String& text, juce::Justification = juce::Justification::centredLeft);

    //==============================================================================
    // Motion: short fades, local to the control (see the note at the top).
    void setAnimations (bool shouldAnimate);
    bool animationsOn();
    /** Fades in something that has its own window (a menu, a call-out). Does nothing for the rest. */
    void fadeIn (juce::Component&, int milliseconds = 120);

    //==============================================================================
    /** The look of every standard control: buttons, menus, lists, sliders, fields... */
    class Look  : public juce::LookAndFeel_V4
    {
    public:
        Look();

        juce::Typeface::Ptr getTypefaceForFont (const juce::Font&) override;

        // Buttons
        void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
        void drawButtonText (juce::Graphics&, juce::TextButton&, bool over, bool down) override;
        juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
        void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool over, bool down) override;

        // Combo boxes and menus
        void drawComboBox (juce::Graphics&, int w, int h, bool down, int bx, int by, int bw, int bh, juce::ComboBox&) override;
        juce::Font getComboBoxFont (juce::ComboBox&) override;
        void positionComboBoxText (juce::ComboBox&, juce::Label&) override;
        juce::Component* getParentComponentForMenuOptions (const juce::PopupMenu::Options&) override;
        void drawResizableFrame (juce::Graphics&, int w, int h, const juce::BorderSize<int>&) override;
        void drawPopupMenuBackground (juce::Graphics&, int w, int h) override;
        void drawPopupMenuItem (juce::Graphics&, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                                bool isHighlighted, bool isTicked, bool hasSubMenu, const juce::String& text,
                                const juce::String& shortcutKeyText, const juce::Drawable* icon, const juce::Colour* textColour) override;
        void drawPopupMenuSectionHeader (juce::Graphics&, const juce::Rectangle<int>&, const juce::String&) override;
        juce::Font getPopupMenuFont() override;
        void getIdealPopupMenuItemSize (const juce::String&, bool isSeparator, int standardHeight, int& w, int& h) override;
        int getPopupMenuBorderSize() override                              { return 5; }
        int getMenuWindowFlags() override                                  { return 0; }   // (no square system shadow: menus are rounded)
        void preparePopupMenuWindow (juce::Component&) override;

        // Text
        void fillTextEditorBackground (juce::Graphics&, int w, int h, juce::TextEditor&) override;
        void drawTextEditorOutline (juce::Graphics&, int w, int h, juce::TextEditor&) override;
        juce::Font getLabelFont (juce::Label&) override;
        juce::Font getAlertWindowMessageFont() override;
        juce::Font getAlertWindowTitleFont() override;
        juce::Font getAlertWindowFont() override;
        void drawAlertBox (juce::Graphics&, juce::AlertWindow&, const juce::Rectangle<int>& textArea, juce::TextLayout&) override;
        int getAlertWindowButtonHeight() override                          { return 30; }
        void drawTooltip (juce::Graphics&, const juce::String& text, int w, int h) override;
        juce::Rectangle<int> getTooltipBounds (const juce::String& text, juce::Point<int> screenPos, juce::Rectangle<int> parentArea) override;

        // Sliders and knobs
        void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
        void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float pos, float minPos, float maxPos,
                               juce::Slider::SliderStyle, juce::Slider&) override;
        juce::Label* createSliderTextBox (juce::Slider&) override;
        int getSliderThumbRadius (juce::Slider&) override;
        juce::Button* createSliderButton (juce::Slider&, bool isIncrement) override;

        // Scroll bars, tabs, trees, dividers, progress
        void drawScrollbar (juce::Graphics&, juce::ScrollBar&, int x, int y, int w, int h, bool vertical, int thumbStart,
                            int thumbSize, bool over, bool down) override;
        int getDefaultScrollbarWidth() override                            { return 10; }
        int getTabButtonBestWidth (juce::TabBarButton&, int depth) override;
        void drawTabButton (juce::TabBarButton&, juce::Graphics&, bool over, bool down) override;
        void drawTabbedButtonBarBackground (juce::TabbedButtonBar&, juce::Graphics&) override;
        void drawTabAreaBehindFrontButton (juce::TabbedButtonBar&, juce::Graphics&, int w, int h) override;
        void drawTreeviewPlusMinusBox (juce::Graphics&, const juce::Rectangle<float>& area, juce::Colour, bool isOpen, bool over) override;
        void drawStretchableLayoutResizerBar (juce::Graphics&, int w, int h, bool vertical, bool over, bool dragging) override;
        void drawProgressBar (juce::Graphics&, juce::ProgressBar&, int w, int h, double progress, const juce::String& text) override;
        void drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics&, const juce::Path&, juce::Image&) override;

       #if JUCE_LINUX
        // The file browser's icons (Linux can show JUCE's built-in file chooser). They are
        // kept here and let go at shutdown, before JUCE checks for leaked objects: this look
        // itself lives until the very end of the program.
        const juce::Drawable* getDefaultFolderImage() override          { return icon (folderIcon, true); }
        const juce::Drawable* getDefaultDocumentFileImage() override    { return icon (documentIcon, false); }
        void releaseCachedImages()                                      { folderIcon.reset(); documentIcon.reset(); }
       #else
        void releaseCachedImages()                                      {}
       #endif

    private:
        juce::Typeface::Ptr inter[4], monoRegular, monoBold;

       #if JUCE_LINUX
        std::unique_ptr<juce::Drawable> folderIcon, documentIcon;

        static const juce::Drawable* icon (std::unique_ptr<juce::Drawable>& slot, bool folder)
        {
            if (slot == nullptr)
            {
                juce::LookAndFeel_V2 plain;   // (JUCE's own icons, copied before it goes)
                const auto* d = folder ? plain.getDefaultFolderImage() : plain.getDefaultDocumentFileImage();
                slot = d != nullptr ? d->createCopy() : nullptr;
            }

            return slot.get();
        }
       #endif
    };

    /** The one shared look (set as the default for the whole app). */
    Look& look();

    /** The COTOSTUDIO logo badge (from the artwork). */
    juce::Image logoBadge();
    juce::Image logoFull();
}
