#include "Theme.h"
#include "ThemePalettes.h"
#include "PopupMenuOptions.h"
#include "BinaryData.h"

namespace theme
{

using namespace colours;

static Skin activeSkin = Skin::studio;
Skin currentSkin() { return activeSkin; }

static Palette& livePalette()
{
    static Palette coloursInUse;
    return coloursInUse;
}

const Palette& palette() { return livePalette(); }

juce::Colour channelColour (int index)
{
    static const juce::Colour list[] = { orange, sky, amber, pink, mint, violet, teal, lilac };
    return list[(size_t) ((index % 8) + 8) % 8];
}

//==============================================================================
static juce::Typeface::Ptr loadFont (const char* originalName)
{
    for (int i = 0; i < BinaryData::namedResourceListSize; ++i)
        if (juce::String (BinaryData::originalFilenames[i]) == originalName)
        {
            int size = 0;

            if (auto* data = BinaryData::getNamedResource (BinaryData::namedResourceList[i], size))
                return juce::Typeface::createSystemTypefaceFor (data, (size_t) size);
        }

    return {};
}

static juce::Image loadImage (const char* originalName)
{
    for (int i = 0; i < BinaryData::namedResourceListSize; ++i)
        if (juce::String (BinaryData::originalFilenames[i]) == originalName)
        {
            int size = 0;

            if (auto* data = BinaryData::getNamedResource (BinaryData::namedResourceList[i], size))
                return juce::ImageCache::getFromMemory (data, size);
        }

    return {};
}

//==============================================================================
juce::Colour inkOn (juce::Colour background)
{
    // One conversion per sRGB code, not three powers for every visible clip.
    static const auto linear = []
    {
        std::array<double, 256> table {};
        for (size_t i = 0; i < table.size(); ++i)
        {
            const double c = (double) i / 255.0;
            table[i] = c <= 0.04045 ? c / 12.92 : std::pow ((c + 0.055) / 1.055, 2.4);
        }
        return table;
    }();
    const double y = 0.2126 * linear[background.getRed()] + 0.7152 * linear[background.getGreen()]
                   + 0.0722 * linear[background.getBlue()];
    return (y + 0.05) * (y + 0.05) >= 0.0525 ? juce::Colours::black : juce::Colours::white;
}

namespace
{
    struct FocusRing final : juce::FocusOutline::OutlineWindowProperties
    {
        juce::Rectangle<int> getOutlineBounds (juce::Component& target) override
        {
            return target.getScreenBounds();
        }

        void drawOutline (juce::Graphics& g, int w, int h) override
        {
            const auto r = juce::Rectangle<float> ((float) w, (float) h);
            g.setColour (colours::lcd);
            g.drawRoundedRectangle (r.reduced (1.5f), studio::medium, 3.0f);
            g.setColour (colours::lcdText);
            g.drawRoundedRectangle (r.reduced (1.5f), studio::medium, studio::iconStroke);
        }
    };

    // Keep the outline inside the hierarchy, including scrolled list boxes.
    // Never attach an outline to a desktop window or another application's editor.
    struct FocusTracker final : juce::FocusChangeListener, juce::MouseListener
    {
        explicit FocusTracker (juce::Component& c) : root (c)
        {
            juce::Desktop::getInstance().addFocusChangeListener (this);
            juce::Desktop::getInstance().addGlobalMouseListener (this);
        }
        ~FocusTracker() override
        {
            juce::Desktop::getInstance().removeGlobalMouseListener (this);
            juce::Desktop::getInstance().removeFocusChangeListener (this);
        }
        // The ring is a keyboard aid: any mouse press hides it.
        void mouseDown (const juce::MouseEvent&) override { ring.setOwner (nullptr); }
        void globalFocusChanged (juce::Component* target) override
        {
            ring.setOwner (nullptr);
            if (! juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::tabKey))
                return;
            if (target == nullptr || target->isOnDesktop() || ! root.isParentOf (target))
                return;

            // The grid itself is much larger than its viewport.
            if (auto* view = dynamic_cast<juce::Viewport*> (target->getParentComponent() != nullptr
                                                            ? target->getParentComponent()->getParentComponent() : nullptr))
                if (view->getViewedComponent() == target)
                    target = view;

            if (! target->isOnDesktop() && target->getParentComponent() != nullptr)
                ring.setOwner (target);
        }

        juce::Component& root;
        juce::FocusOutline ring { std::make_unique<FocusRing>() };
    };
}

std::unique_ptr<juce::FocusChangeListener> watchFocus (juce::Component& root)
{
    return std::make_unique<FocusTracker> (root);
}

float pixel (juce::Graphics& g)
{
    return 1.0f / g.getInternalContext().getPhysicalPixelScaleFactor();
}

void topLight (juce::Graphics& g, juce::Rectangle<float> r, float radius, Elevation level)
{
    if (currentSkin() != Skin::studio || level == Elevation::flat || r.getWidth() <= 2 * radius)
        return;

    const float px = pixel (g);
    const auto snap = [px] (float x) { return std::round (x / px) * px; };
    g.setColour (colours::text.withAlpha (level == Elevation::floating ? 0.23f : 0.14f));
    g.fillRect (snap (r.getX() + radius), snap (r.getY()), snap (r.getWidth() - 2 * radius), px);
}

// Only the static material is cached. Tint and interaction states stay live.
// Bound the cache during resizing and release JUCE images before shutdown.
struct Materials final : juce::DeletedAtShutdown
{
    using Key = std::tuple<int, int, int, int, int>;
    std::map<Key, juce::Image> images;
    size_t pixels = 0;
    inline static Materials* instance = nullptr;
    ~Materials() override { instance = nullptr; }
};

template <typename Paint>
static void material (juce::Graphics& g, juce::Rectangle<float> r, int kind, float radius, Paint paint)
{
    const float scale = 1.0f / pixel (g);
    const int w = juce::roundToInt (r.getWidth() * scale), h = juce::roundToInt (r.getHeight() * scale);
    if (w <= 0 || h <= 0)
        return;

    if (Materials::instance == nullptr)
        Materials::instance = new Materials();
    auto& cache = *Materials::instance;
    const Materials::Key key { kind, w, h, juce::roundToInt (radius * scale), juce::roundToInt (scale * 1000) };
    if (cache.images.count (key) == 0)
    {
        if (cache.pixels + size_t (w) * h > 3000000 || cache.images.size() >= 256)
        {
            cache.images.clear();
            cache.pixels = 0;
        }
        juce::Image image (juce::Image::ARGB, w, h, true);
        juce::Graphics layer (image);
        layer.addTransform (juce::AffineTransform::scale (scale));
        paint (layer, r.withPosition (0, 0));
        cache.images.emplace (key, image);
        cache.pixels += size_t (w) * h;
    }
    g.drawImage (cache.images.at (key), r, juce::RectanglePlacement::stretchToFit);
}

void surface (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill, float radius, Elevation level)
{
    const bool floating = level == Elevation::floating;
    if (currentSkin() == Skin::studio && level != Elevation::flat)
    {
        const int blur = floating ? 6 : 2;
        material (g, r.expanded (2.0f * blur), floating ? 2 : 1, radius,
                  [=] (juce::Graphics& layer, juce::Rectangle<float> bounds)
        {
            juce::Path shape;
            shape.addRoundedRectangle (bounds.reduced (2.0f * blur), radius);
            juce::DropShadow (juce::Colours::black.withAlpha (floating ? 0.45f : 0.30f),
                              blur, { 0, blur / 2 }).drawForPath (layer, shape);
        });
    }
    g.setColour (fill);
    g.fillRoundedRectangle (r, radius);
    if (isPrisma() && ! floating)
        return;     // planes of tone, no outlines
    const float px = pixel (g);
    g.setColour (floating ? studio::strong() : studio::stroke);
    g.drawRoundedRectangle (r.reduced (px * 0.5f), radius, px);
    topLight (g, r, radius, level);
}

void fillPanel (juce::Graphics& g, juce::Rectangle<int> area, juce::Colour fill)
{
    g.setColour (colours::bg);
    g.fillRect (area);
    g.setColour (fill);
    g.fillRoundedRectangle (area.toFloat(), panelRadius());
}

void framePanel (juce::Graphics& g, juce::Rectangle<int> area)
{
    // Nearly every repaint inside a panel (the playhead, a meter, one clip) is away from its edge.
    const auto dirty = g.getClipBounds();
    const int corner = (int) std::ceil (panelRadius());

    if (area.reduced (2, corner).contains (dirty) || area.reduced (corner, 2).contains (dirty))
        return;

    const auto r = area.toFloat();
    juce::Path corners;
    corners.addRectangle (r);
    corners.addRoundedRectangle (r, panelRadius());
    corners.setUsingNonZeroWinding (false);
    g.setColour (colours::bg);
    g.fillPath (corners);

    if (isPrisma())
        return;

    g.setColour (colours::line);
    g.drawRoundedRectangle (r.reduced (0.5f), panelRadius() - 0.5f, pixel (g));
    topLight (g, r, panelRadius(), Elevation::raised);
}

juce::Rectangle<int> drawPanelTitle (juce::Graphics& g, juce::Rectangle<int> row, const juce::String& title, const juce::String& note)
{
    g.setColour (colours::accent);
    if (isPrisma())
        row.setLeft (row.getX() - 6);   // (nothing printed before the title)
    else if (isOrbita() || isBoreal())
        g.fillEllipse ((float) row.getX(), (float) row.getCentreY() - 3, 6, 6);
    else
        g.fillRoundedRectangle (juce::Rectangle<float> (3.0f, 12.0f).withCentre ({ (float) row.getX() + 1.5f, (float) row.getCentreY() }), 1.5f);
    row.removeFromLeft (9);

    auto f = type::title();
    const int w = (int) std::ceil (juce::GlyphArrangement::getStringWidth (f, title)) + 2;
    g.setColour (colours::text);
    g.setFont (f);
    g.drawText (title, row.removeFromLeft (w), juce::Justification::centredLeft, false);

    if (note.isNotEmpty())
    {
        row.removeFromLeft (6);
        auto nf = type::caption();
        const int nw = juce::jmin (row.getWidth(), (int) std::ceil (juce::GlyphArrangement::getStringWidth (nf, note)) + 2);
        g.setColour (colours::muted);
        g.setFont (nf);
        g.drawText (note, row.removeFromLeft (nw), juce::Justification::centredLeft, true);
    }

    return row;
}

void drawHeading (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& text, juce::Justification j)
{
    g.setColour (colours::muted);
    g.setFont (ui (10.0f, Weight::bold).withExtraKerningFactor (0.1f));
    g.drawText (text.toUpperCase(), area, j, true);
}

juce::Image logoBadge()   { return loadImage ("logo-badge.jpg"); }
juce::Image logoFull()    { return loadImage ("logo-full.jpg"); }

struct Fonts
{
    juce::Typeface::Ptr inter[4], monoRegular, monoBold;

    Fonts()
    {
        inter[0] = loadFont ("Inter-Regular.ttf");
        inter[1] = loadFont ("Inter-Medium.ttf");
        inter[2] = loadFont ("Inter-SemiBold.ttf");
        inter[3] = loadFont ("Inter-Bold.ttf");
        monoRegular = loadFont ("JetBrainsMono-Regular.ttf");
        monoBold = loadFont ("JetBrainsMono-Bold.ttf");
    }
};

static Fonts& fonts()
{
    static Fonts f;
    return f;
}

juce::Font ui (float height, Weight weight)
{
    if (auto t = fonts().inter[(int) weight])
        return juce::Font (juce::FontOptions (t).withHeight (height));

    return juce::Font (juce::FontOptions (height, weight >= Weight::semibold ? juce::Font::bold : juce::Font::plain));
}

juce::Font mono (float height, bool bold)
{
    if (auto t = bold ? fonts().monoBold : fonts().monoRegular)
        return juce::Font (juce::FontOptions (t).withHeight (height));

    return juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), height, bold ? juce::Font::bold : juce::Font::plain));
}

//==============================================================================
struct IconShape
{
    const char* stroke;   // SVG path data, drawn as lines
    const char* fill;     // SVG path data, filled
};

static IconShape shapeOf (Icon icon)
{
    switch (icon)
    {
        case Icon::play:          return { nullptr, "M4.5 2.5 L13.5 8 L4.5 13.5 Z" };
        case Icon::stop:          return { nullptr, "M3.5 3.5 H12.5 V12.5 H3.5 Z" };
        case Icon::record:        return { nullptr, "M8 3 A5 5 0 1 1 7.99 3 Z" };
        case Icon::metronome:     return { "M5.8 1.8 H10.2 L13.4 14.2 H2.6 Z M8 10 L11.6 3.6", nullptr };
        case Icon::undo:          return { "M5 3.5 L2 6.5 L5 9.5 M2 6.5 H10 A3.5 3.5 0 0 1 10 13.5 H7", nullptr };
        case Icon::redo:          return { "M11 3.5 L14 6.5 L11 9.5 M14 6.5 H6 A3.5 3.5 0 0 0 6 13.5 H9", nullptr };
        case Icon::gear:          return { "M6.93 3.22 L7.17 1.45 L8.83 1.45 L9.07 3.22 L10.63 3.86 L12.05 2.78 L13.22 3.95 L12.14 5.37 L12.78 6.93 L14.55 7.17 L14.55 8.83 L12.78 9.07 L12.14 10.63 L13.22 12.05 L12.05 13.22 L10.63 12.14 L9.07 12.78 L8.83 14.55 L7.17 14.55 L6.93 12.78 L5.37 12.14 L3.95 13.22 L2.78 12.05 L3.86 10.63 L3.22 9.07 L1.45 8.83 L1.45 7.17 L3.22 6.93 L3.86 5.37 L2.78 3.95 L3.95 2.78 L5.37 3.86 Z M8 5.7 A2.3 2.3 0 1 1 7.99 5.7 Z", nullptr };
        case Icon::share:         return { "M4.8 4.8 A4.5 4.5 0 0 0 4.8 11.2 M11.2 4.8 A4.5 4.5 0 0 1 11.2 11.2 "
                                           "M2.6 2.6 A7.6 7.6 0 0 0 2.6 13.4 M13.4 2.6 A7.6 7.6 0 0 1 13.4 13.4",
                                           "M8 6.2 A1.8 1.8 0 1 1 7.99 6.2 Z" };
        case Icon::focus:         return { "M8 2.8 A5.2 5.2 0 1 1 7.99 2.8 Z", "M8 6.4 A1.6 1.6 0 1 1 7.99 6.4 Z" };
        case Icon::folder:        return { "M1.5 12.5 V3.5 H6 L7.5 5 H14.5 V12.5 Z", nullptr };
        case Icon::plus:          return { "M8 3 V13 M3 8 H13", nullptr };
        case Icon::close:         return { "M4 4 L12 12 M12 4 L4 12", nullptr };
        case Icon::chevronDown:   return { "M4 6 L8 10 L12 6", nullptr };
        case Icon::chevronLeft:   return { "M10 4 L6 8 L10 12", nullptr };
        case Icon::chevronRight:  return { "M6 4 L10 8 L6 12", nullptr };
        case Icon::detach:        return { "M9 2.5 H13.5 V7 M13.5 2.5 L8 8 M11.5 9.5 V13.5 H2.5 V4.5 H6.5", nullptr };
        case Icon::attach:        return { "M13.5 2.5 L8 8 M8 4.5 V8 H11.5 M11.5 9.5 V13.5 H2.5 V4.5 H6.5", nullptr };
        case Icon::fullScreen:    return { "M2.5 6 V2.5 H6 M10 2.5 H13.5 V6 M13.5 10 V13.5 H10 M6 13.5 H2.5 V10", nullptr };
        case Icon::exitFullScreen:return { "M6 2.5 V6 H2.5 M10 2.5 V6 H13.5 M13.5 10 H10 V13.5 M2.5 10 H6 V13.5", nullptr };
        case Icon::note:
        case Icon::sounds:        return { "M6 12.5 V3.5 L13 2 V11", "M4.3 10.5 A2 2 0 1 1 4.29 10.5 Z M11.3 9 A2 2 0 1 1 11.29 9 Z" };
        case Icon::wave:          return { "M2 7.5 V8.5 M4.5 5 V11 M7 2.5 V13.5 M9.5 5.5 V10.5 M12 4 V12 M14.5 7 V9", nullptr };
        case Icon::search:        return { "M7 2.8 A4.2 4.2 0 1 1 6.99 2.8 Z M10.2 10.2 L13.5 13.5", nullptr };
        case Icon::file:          return { "M4 1.5 H9.5 L12.5 4.5 V14.5 H4 Z M9.5 1.5 V4.5 H12.5", nullptr };
        case Icon::people:        return { "M6 3 A2.5 2.5 0 1 1 5.99 3 Z M1.5 13.5 A4.5 4.5 0 0 1 10.5 13.5 M11 3.2 A2.2 2.2 0 1 1 10.99 3.2 Z "
                                           "M12 9.2 A4 4 0 0 1 14.5 13.5", nullptr };
        case Icon::automation:    return { "M1.5 12 L5 8 L8 9.5 L11 4 L14.5 3", nullptr };
        case Icon::mixer:         return { "M4 2 V14 M8 2 V14 M12 2 V14", "M2.5 9 H5.5 V11 H2.5 Z M6.5 4 H9.5 V6 H6.5 Z M10.5 7 H13.5 V9 H10.5 Z" };
        case Icon::pianoRoll:     return { "M2 2.5 H14 V13.5 H2 Z M2 6.5 H14 M2 10 H14", "M4 3.6 H8 V5.4 H4 Z M8 7.6 H13 V9 H8 Z M5 11.1 H9 V12.4 H5 Z" };
        case Icon::check:         return { "M3 8.5 L6.5 12 L13 4.5", nullptr };
        case Icon::menu:          return { nullptr, "M3 6.6 A1.4 1.4 0 1 1 2.99 6.6 Z M8 6.6 A1.4 1.4 0 1 1 7.99 6.6 Z M13 6.6 A1.4 1.4 0 1 1 12.99 6.6 Z" };
        case Icon::link:          return { "M6.5 9.5 L9.5 6.5 M7 4.5 L8.5 3 A2.8 2.8 0 0 1 13 7.5 L11.5 9 M9 11.5 L7.5 13 A2.8 2.8 0 0 1 3 8.5 L4.5 7", nullptr };
        case Icon::pencil:        return { "M2.5 13.5 L3.2 10.3 L10.8 2.7 L13.3 5.2 L5.7 12.8 Z M9.2 4.3 L11.7 6.8", nullptr };
        case Icon::select:        return { "M2 5.5 V2 H5.5 M8 2 H9.5 M2 8 V9.5 M2 12 V13.5 H3.5 M12 2 H13.5 V3.5",
                                           "M6.5 6.5 L14.5 9.6 L11.3 10.9 L13.9 13.6 L12.6 14.9 L10 12.2 L8.7 15.2 Z" };
        case Icon::slice:         return { "M4.5 10.5 A2 2 0 1 1 4.49 10.5 Z M11.5 10.5 A2 2 0 1 1 11.49 10.5 Z M5.9 11 L11.5 1.8 M10.1 11 L4.5 1.8", nullptr };
        case Icon::magnet:        return { "M3 2.5 V8.5 A5 5 0 0 0 13 8.5 V2.5 H10 V8.5 A2 2 0 0 1 6 8.5 V2.5 Z M3 5.5 H6 M10 5.5 H13", nullptr };
        case Icon::playlist:      return { "M2 2.5 H14 V13.5 H2 Z M2 6.2 H14 M2 9.8 H14", "M3.5 3.5 H8 V5.2 H3.5 Z M6.5 7.2 H12.5 V8.8 H6.5 Z M9 10.8 H13 V12.5 H9 Z" };
        case Icon::rack:          return { nullptr, "M2 2.5 H4.8 V5.3 H2 Z M6.6 2.5 H9.4 V5.3 H6.6 Z M11.2 2.5 H14 V5.3 H11.2 Z "
                                                    "M2 6.6 H4.8 V9.4 H2 Z M11.2 6.6 H14 V9.4 H11.2 Z "
                                                    "M2 10.7 H4.8 V13.5 H2 Z M6.6 10.7 H9.4 V13.5 H6.6 Z" };
        case Icon::patterns:      return { "M2 2.5 H14 V7 H2 Z M2 9 H14 V13.5 H2 Z", "M4 4 H5.6 V5.5 H4 Z M7.2 4 H8.8 V5.5 H7.2 Z M4 10.5 H5.6 V12 H4 Z M10.4 10.5 H12 V12 H10.4 Z" };
        case Icon::none:
        default:                  return { nullptr, nullptr };
    }
}

void drawIcon (juce::Graphics& g, Icon icon, juce::Rectangle<float> area, juce::Colour colour, float strokeWidth)
{
    static std::map<int, std::pair<juce::Path, juce::Path>> cache;   // parsed once
    auto it = cache.find ((int) icon);

    if (it == cache.end())
    {
        const auto shape = shapeOf (icon);
        juce::Path s, f;

        if (shape.stroke != nullptr)  s = juce::Drawable::parseSVGPath (shape.stroke);
        if (shape.fill != nullptr)    f = juce::Drawable::parseSVGPath (shape.fill);

        it = cache.emplace ((int) icon, std::make_pair (s, f)).first;
    }

    const float size = juce::jmin (area.getWidth(), area.getHeight());
    const auto raw = area.withSizeKeepingCentre (size, size);
    const float px = pixel (g);
    const auto box = raw.withPosition (std::round (raw.getX() / px) * px, std::round (raw.getY() / px) * px);
    const auto transform = juce::AffineTransform::scale (size / 16.0f).translated (box.getX(), box.getY());

    g.setColour (colour);

    if (! it->second.first.isEmpty())
        g.strokePath (it->second.first, juce::PathStrokeType (strokeWidth, juce::PathStrokeType::curved, juce::PathStrokeType::rounded),
                      transform);   // (the width is in the 16-unit grid, so it scales with the icon)

    if (! it->second.second.isEmpty())
        g.fillPath (it->second.second, transform);
}

void setIcon (juce::Button& b, Icon icon)        { if (b.getProperties().set ("icon", (int) icon)) b.repaint(); }
void setStyle (juce::Button& b, const char* s)   { if (b.getProperties().set ("style", juce::String (s))) b.repaint(); }

//==============================================================================
// Motion: short fades only. One timer, running only while something is changing; each step
// repaints (or re-blends) just that control. The amounts live in the control's own properties,
// never in the song: nothing is sent to the others and the window is not redrawn.
namespace
{
    const juce::Identifier hoverNow ("hoverNow"), hoverTo ("hoverTo");
    bool animationsEnabled = true;

    double nowMs()   { return juce::Time::getMillisecondCounterHiRes(); }

    class Motion  : private juce::Timer
    {
    public:
        /** How lit a control is under the pointer (0..1), moving towards "over" a little each frame. */
        float hover (juce::Component& c, bool over)
        {
            const float target = over ? 1.0f : 0.0f;
            auto& props = c.getProperties();
            const float current = (float) (double) props.getWithDefault (hoverNow, 0.0);

            if (! animationsEnabled || std::abs (current - target) < 0.01f)
            {
                if (! juce::approximatelyEqual (current, target))
                    props.set (hoverNow, (double) target);

                return target;
            }

            props.set (hoverTo, (double) target);

            for (auto& h : hovers)
                if (h.getComponent() == &c)
                    return current;

            hovers.push_back (&c);
            wake();
            return current;
        }

        /** Fades a window in (its whole-window alpha: the content is not redrawn for it). */
        void fade (juce::Component& c, int ms)
        {
            if (! animationsEnabled || ms <= 0)
                return;

            c.setAlpha (0.0f);
            fades.push_back ({ &c, nowMs(), (double) ms });
            wake();
        }

    private:
        struct Fade
        {
            juce::Component::SafePointer<juce::Component> target;
            double start = 0.0, length = 1.0;
        };

        std::vector<juce::Component::SafePointer<juce::Component>> hovers;
        std::vector<Fade> fades;
        double lastTick = 0.0;

        void wake()
        {
            if (! isTimerRunning())
            {
                lastTick = nowMs();
                startTimerHz (60);   // short and small; it stops as soon as nothing is changing
            }
        }

        void timerCallback() override
        {
            // By the clock, not by frames: the same speed when the message thread is busy.
            const double now = nowMs();
            const float elapsed = (float) juce::jlimit (0.0, 100.0, now - lastTick);
            lastTick = now;

            for (size_t i = hovers.size(); i-- > 0;)
            {
                auto* c = hovers[i].getComponent();
                bool done = c == nullptr;

                if (! done)
                {
                    auto& props = c->getProperties();
                    const float target = (float) (double) props.getWithDefault (hoverTo, 0.0);
                    float value = (float) (double) props.getWithDefault (hoverNow, 0.0);
                    const float step = elapsed / (target > value ? 80.0f : 150.0f);   // in quickly, out a little slower

                    value = target > value ? juce::jmin (target, value + step) : juce::jmax (target, value - step);
                    done = std::abs (value - target) < 0.005f;
                    props.set (hoverNow, (double) (done ? target : value));
                    c->repaint();   // only this control
                }

                if (done)
                    hovers.erase (hovers.begin() + (std::ptrdiff_t) i);
            }

            for (size_t i = fades.size(); i-- > 0;)
            {
                auto* c = fades[i].target.getComponent();
                const float t = (float) ((now - fades[i].start) / fades[i].length);
                const bool done = c == nullptr || t >= 1.0f;

                if (c != nullptr)
                {
                    const float u = 1.0f - juce::jlimit (0.0f, 1.0f, t);
                    c->setAlpha (done ? 1.0f : 1.0f - u * u * u);   // ease out
                }

                if (done)
                    fades.erase (fades.begin() + (std::ptrdiff_t) i);
            }

            if (hovers.empty() && fades.empty())
                stopTimer();
        }
    };

    Motion& motion()
    {
        static Motion m;
        return m;
    }
}

void setAnimations (bool shouldAnimate)   { animationsEnabled = shouldAnimate; }
bool animationsOn()                       { return animationsEnabled; }

void fadeIn (juce::Component& c, int milliseconds)
{
    if (c.isOnDesktop())   // (inside another window it would redraw what is under it every frame)
        motion().fade (c, milliseconds);
}

//==============================================================================
Look::Look()
{
    auto& f = fonts();

    for (int i = 0; i < 4; ++i)
        inter[i] = f.inter[i];

    monoRegular = f.monoRegular;
    monoBold = f.monoBold;

    refreshColours();
}

/** Colours set on a control when it was made (a label's muted text, the counter's buttons) are
    copies: when the skin changes, the ones that came from the old palette follow the new one. */
static void recolour (juce::Component& c, const Palette& before, const Palette& after)
{
    static constexpr juce::Colour Palette::* tokens[] {
        &Palette::text, &Palette::muted, &Palette::dim, &Palette::accent, &Palette::accentText, &Palette::accentSoft,
        &Palette::lcdText, &Palette::lcdMuted, &Palette::lcd, &Palette::well, &Palette::wellAlt, &Palette::panel,
        &Palette::button, &Palette::raised, &Palette::line, &Palette::bg, &Palette::red, &Palette::redSoft, &Palette::green
    };

    auto& properties = c.getProperties();

    for (int i = 0; i < properties.size(); ++i)
    {
        const auto name = properties.getName (i);

        if (! name.toString().startsWith ("jcclr_"))
            continue;

        const auto argb = (juce::uint32) (int) properties.getValueAt (i);

        for (auto token : tokens)
            if ((before.*token).getARGB() == argb)
            {
                properties.set (name, (int) (after.*token).getARGB());
                break;
            }
    }

    for (auto* child : c.getChildren())
        recolour (*child, before, after);
}

void applySkin (const juce::String& id)
{
    activeSkin = Skin::prisma;
    for (auto choice : choices)
        if (id == choice.id)
            activeSkin = choice.skin;

    const auto before = livePalette();
    livePalette() = paletteFor (activeSkin);
    look().refreshColours();
    auto& desktop = juce::Desktop::getInstance();
    for (int i = desktop.getNumComponents(); --i >= 0;)
        if (auto* window = desktop.getComponent (i))
        {
            recolour (*window, before, livePalette());
            window->sendLookAndFeelChange();
        }
}

void Look::refreshColours()
{
    setColourScheme ({ bg, panel, well, line, text, accent, accentText, panel, text });

    setColour (juce::ResizableWindow::backgroundColourId, bg);
    setColour (juce::DocumentWindow::backgroundColourId, bg);
    setColour (juce::TextButton::buttonColourId, button);
    setColour (juce::TextButton::buttonOnColourId, accentSoft);
    setColour (juce::TextButton::textColourOffId, text);
    setColour (juce::TextButton::textColourOnId, text);
    setColour (juce::ComboBox::backgroundColourId, button);
    setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    setColour (juce::ComboBox::textColourId, text);
    setColour (juce::ComboBox::arrowColourId, muted);
    // (Just short of opaque, so the menu's window can have rounded corners; it is drawn opaque.)
    setColour (juce::PopupMenu::backgroundColourId, menu.withAlpha ((juce::uint8) 254));
    setColour (juce::PopupMenu::textColourId, text);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, accentSoft);
    setColour (juce::PopupMenu::highlightedTextColourId, text);
    setColour (juce::PopupMenu::headerTextColourId, muted);
    setColour (juce::TextEditor::backgroundColourId, well);
    setColour (juce::TextEditor::textColourId, text);
    setColour (juce::TextEditor::outlineColourId, line);
    setColour (juce::TextEditor::focusedOutlineColourId, accent);
    setColour (juce::TextEditor::highlightColourId, accent.withAlpha (0.35f));
    setColour (juce::TextEditor::highlightedTextColourId, text);
    setColour (juce::CaretComponent::caretColourId, accent);
    setColour (juce::Label::textColourId, text);
    setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::ListBox::textColourId, text);
    setColour (juce::TreeView::backgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::TreeView::linesColourId, juce::Colours::transparentBlack);
    setColour (juce::ScrollBar::thumbColourId, stepOffAlt);
    setColour (juce::Slider::thumbColourId, text);
    setColour (juce::Slider::trackColourId, accent);
    setColour (juce::Slider::backgroundColourId, stepOffAlt);
    setColour (juce::Slider::rotarySliderFillColourId, accent);
    setColour (juce::Slider::rotarySliderOutlineColourId, stepOffAlt);
    setColour (juce::Slider::textBoxTextColourId, text);
    setColour (juce::Slider::textBoxBackgroundColourId, well);
    setColour (juce::Slider::textBoxOutlineColourId, line);
    setColour (juce::AlertWindow::backgroundColourId, panel);
    setColour (juce::AlertWindow::textColourId, text);
    setColour (juce::AlertWindow::outlineColourId, line);
    setColour (juce::TooltipWindow::backgroundColourId, menu.brighter (0.06f));
    setColour (juce::TooltipWindow::textColourId, text);
    setColour (juce::TooltipWindow::outlineColourId, line);
    setColour (juce::TabbedComponent::backgroundColourId, wellAlt);
    setColour (juce::TabbedComponent::outlineColourId, juce::Colours::transparentBlack);
    setColour (juce::TabbedButtonBar::tabOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::TabbedButtonBar::frontOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::ToggleButton::textColourId, text);
    setColour (juce::ToggleButton::tickColourId, accent);
    setColour (juce::ToggleButton::tickDisabledColourId, dim);
    setColour (juce::ProgressBar::backgroundColourId, stepOff);
    setColour (juce::ProgressBar::foregroundColourId, accent);
    setColour (juce::DirectoryContentsDisplayComponent::highlightColourId, accentSoft);
    setColour (juce::DirectoryContentsDisplayComponent::textColourId, text);
    setColour (juce::FileBrowserComponent::currentPathBoxBackgroundColourId, well);
    setColour (juce::FileBrowserComponent::currentPathBoxTextColourId, text);
    setColour (juce::FileBrowserComponent::filenameBoxBackgroundColourId, well);
    setColour (juce::FileBrowserComponent::filenameBoxTextColourId, text);
}

juce::Typeface::Ptr Look::getTypefaceForFont (const juce::Font& f)
{
    const auto name = f.getTypefaceName();

    if (name == juce::Font::getDefaultMonospacedFontName() && monoRegular != nullptr)
        return f.isBold() ? monoBold : monoRegular;

    if (name == juce::Font::getDefaultSansSerifFontName() && inter[0] != nullptr)
        return f.isBold() ? inter[2] : inter[0];   // "bold" reads best as SemiBold at these sizes

    return juce::LookAndFeel_V4::getTypefaceForFont (f);
}

//==============================================================================
/** A button's style: its "style" property, or "accent" for the first (main) button of a
    dialog with several (Save, OK, Export, Accept...). */
static juce::String styleOf (juce::Button& b)
{
    auto style = b.getProperties()["style"].toString();

    if (style.isEmpty())
        if (auto* aw = dynamic_cast<juce::AlertWindow*> (b.getParentComponent()))
            if (aw->getNumButtons() > 1 && aw->getButton (0) == &b)
                return "accent";

    return style;
}

static float cornerFor (juce::Rectangle<float> r)
{
    if (isVector()) return 0;
    if (isBoreal()) return juce::jmin (r.getWidth(), r.getHeight()) * 0.5f;
    if (isPrisma()) return r.getHeight() < studio::compact ? 4.0f : r.getHeight() >= 36.0f ? r.getHeight() * 0.5f : 7.0f;
    if (isCabaret()) return 3;
    if (isOrbita()) return studio::small;
    return r.getHeight() < studio::compact ? studio::medium : studio::large;
}

void Look::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& colour, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    const auto style = styleOf (b);
    const bool on = b.getToggleState();
    const float corner = cornerFor (r);
    const float glow = motion().hover (b, b.isEnabled() && (over || down));   // 0..1, fades in and out

    // Colours set by the code (lights, channel names...) win over the style.
    const bool custom = b.isColourSpecified (on ? juce::TextButton::buttonOnColourId : juce::TextButton::buttonColourId);

    if (style == "led")
    {
        // A round light (the rack's on/mute light): the button colour is the light.
        auto dot = r.withSizeKeepingCentre (11.0f, 11.0f);
        g.setColour (colour);
        g.fillEllipse (dot);

        if (glow > 0.0f || b.hasKeyboardFocus (true))
        {
            g.setColour (text.withAlpha (b.hasKeyboardFocus (true) ? 1.0f : 0.55f * glow));
            g.drawEllipse (dot.expanded (2.0f), 1.0f);
        }

        return;
    }

    // A soft fill with a thin, slightly lighter edge; what is switched on gets the accent.
    juce::Colour fill = colour, hot = colour.brighter (0.1f), border = juce::Colours::transparentBlack;

    if (style == "flat")
    {
        if (! on && glow <= 0.0f && ! b.hasKeyboardFocus (true))
            return;

        fill = on ? accentSoft : raised.withAlpha (0.0f);
        hot = on ? accentSoft.brighter (0.1f) : raised;
    }
    else if (style == "accent" || (style == "toggle" && on))
    {
        fill = accent;
        hot = accent.brighter (0.25f);
    }
    else if (style == "play")
    {
        fill = green;
        hot = green.brighter (0.18f);
    }
    else if (style == "record")
    {
        fill = on ? red : button;
        hot = on ? red.brighter (0.18f) : buttonHover;
    }
    else if (! custom)
    {
        fill = on ? accentSoft : button;
        hot = on ? accentSoft.brighter (0.1f) : buttonHover;
        border = on ? accent.withAlpha (0.6f) : juce::Colours::transparentBlack;
    }
    else
    {
        border = fill.brighter (0.15f);
    }

    if (isPrisma())
    {
        if (b.getProperties().contains ("rail"))
        {
            // The rail: just the icon and its word; a tile behind what is open.
            const auto tile = r.reduced (3.0f, 1.0f);
            const auto shade = on ? button : button.withAlpha (0.0f);
            g.setColour (down ? studio::pressed (button) : shade.interpolatedWith (on ? buttonHover : button.withAlpha (0.7f), glow));
            g.fillRoundedRectangle (tile, 8.0f);

            if (b.hasKeyboardFocus (true))
            {
                g.setColour (text);
                g.drawRoundedRectangle (tile, 8.0f, 1.0f);
            }

            return;
        }

        // Play is the one big light key; record goes red only while it records.
        if (style == "play")
        {
            fill = accent;
            hot = juce::Colours::white;
        }
    }

    fill = fill.interpolatedWith (hot, glow);

    if (! b.isEnabled())
        fill = studio::disabled (button);
    else if (down)
        fill = studio::pressed (fill);

    if (isPrisma())
        border = juce::Colours::transparentBlack;
    else if (border.isTransparent() && style != "flat")
        border = fill.brighter (0.25f).withMultipliedAlpha (0.75f);

    // Buttons joined to a neighbour (PAT|SONG) are square on that side.
    const bool left = b.isConnectedOnLeft(), right = b.isConnectedOnRight(),
               top = b.isConnectedOnTop(), bottom = b.isConnectedOnBottom();
    juce::Path shape;
    shape.addRoundedRectangle (r.getX(), r.getY(), r.getWidth(), r.getHeight(), corner, corner,
                               ! (left || top), ! (right || top), ! (left || bottom), ! (right || bottom));

    g.setColour (fill);
    g.fillPath (shape);
    if (isBoreal() && style != "flat")
    {
        g.setGradientFill (juce::ColourGradient (text.withAlpha (0.12f), 0, 0,
                                                 bg.withAlpha (0.10f), 0, r.getHeight(), false));
        g.fillPath (shape);
        if (on) border = accent;
    }
    else if (isCabaret() && style != "flat")
    {
        border = accent.withAlpha (on ? 0.85f : 0.42f);
        if (style == "accent" || style == "play" || (style == "toggle" && on))
        {
            g.setColour (bg.withAlpha (0.52f));
            g.drawRoundedRectangle (r.reduced (2), 2, 1);
        }
    }
    else if (isVector() && style != "flat")
    {
        border = juce::Colours::transparentBlack;
        if (on || over)
        {
            g.setColour (on && style == "toggle" ? bg : accent);
            g.fillRect (r.reduced (2).withWidth (2));
        }
    }
    else if (isOrbita() && style != "flat")
    {
        // A moulded key with a dark skirt. Pressing it hides the skirt.
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (shape);
        g.setColour (bg.withAlpha (down ? 0.1f : 0.48f));
        g.fillRect (r.withTop (r.getBottom() - (down ? 1.0f : 3.0f)));
        if (on && style != "toggle")
        {
            g.setColour (accent);
            g.fillRect (r.withHeight (2.0f).reduced (3.0f, 0.0f));
        }
    }
    if (currentSkin() == Skin::studio && style != "flat")
    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (shape);
        material (g, r, down ? 4 : 3, 0, [down] (juce::Graphics& layer, juce::Rectangle<float> bounds)
        {
            auto light = colours::text.withAlpha (0.075f);
            auto shade = colours::bg.withAlpha (0.14f);
            layer.setGradientFill (juce::ColourGradient (down ? shade : light, 0, 0,
                                                         down ? light : shade, 0, bounds.getHeight(), false));
            layer.fillRect (bounds);
        });
        if (on)
        {
            g.setColour (style == "record" ? studio::glowRed() : studio::glowLilac());
            g.strokePath (shape, juce::PathStrokeType (5.0f));
        }
        if (! down)
            topLight (g, r, corner, Elevation::floating);
    }
    if (b.hasKeyboardFocus (true))
        border = colours::text;

    if (! border.isTransparent())
    {
        g.setColour (border);
        g.strokePath (shape, juce::PathStrokeType (1.0f));
    }
}

juce::Font Look::getTextButtonFont (juce::TextButton& b, int h)
{
    if ((bool) b.getProperties()["small"])   // mixer strips, compact rows
        return ui (juce::jlimit (9.5f, 11.0f, (float) h * 0.5f), Weight::semibold);

    return ui (juce::jlimit (11.0f, 13.5f, (float) h * 0.5f), Weight::semibold);
}

void Look::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    const auto style = styleOf (b);
    const auto icon = (Icon) (int) b.getProperties()["icon"];
    const bool on = b.getToggleState();
    auto textColour = b.findColour (on ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);

    if (style == "accent" || (style == "toggle" && on))
        textColour = accentText;
    else if (style == "play" || (style == "record" && on))
        textColour = accentText;

    if (! b.isEnabled())
        textColour = muted;

    if (isPrisma() && b.getProperties().contains ("rail"))
    {
        auto tile = b.getLocalBounds().toFloat();
        const auto ink = on ? accent : muted.interpolatedWith (text, motion().hover (b, b.isOver()));
        const auto word = b.getProperties()["rail"].toString();
        auto top = tile.removeFromTop (tile.getHeight() * 0.62f);
        drawIcon (g, icon, top.withTrimmedTop (6.0f).withSizeKeepingCentre (18.0f, 18.0f), ink);
        g.setColour (ink);
        g.setFont (ui (10.0f, on ? Weight::semibold : Weight::medium));
        g.drawFittedText (word, tile.reduced (2.0f, 0.0f).withTrimmedBottom (5.0f).toNearestInt(), juce::Justification::centred, 1, 0.75f);
        return;
    }

    auto r = b.getLocalBounds().toFloat().reduced ((bool) b.getProperties()["small"] ? 3.0f : 6.0f, 2.0f);
    const auto text = (bool) b.getProperties()["iconOnly"] ? juce::String() : b.getButtonText();
    const auto font = getTextButtonFont (b, b.getHeight());
    const float iconSize = juce::jmin (text.isEmpty() && r.getWidth() >= 20 ? 20.0f : 16.0f, r.getHeight() - 2.0f);

    if (icon != Icon::none)
    {
        auto iconColour = textColour;

        if (style == "record" && ! on && b.isEnabled())
            iconColour = red;

        if (text.isEmpty())
        {
            drawIcon (g, icon, r.withSizeKeepingCentre (iconSize, iconSize), iconColour);
            return;
        }

        // Icon and text centred together.
        const float textWidth = juce::GlyphArrangement::getStringWidth (font, text);
        const float total = juce::jmin (r.getWidth(), iconSize + 6.0f + textWidth);
        auto group = r.withSizeKeepingCentre (total, r.getHeight());

        if ((bool) b.getProperties()["iconRight"])   // "File  v": the text, then a small chevron
        {
            const float small = juce::jmin (11.0f, iconSize);
            drawIcon (g, icon, group.removeFromRight (small).withSizeKeepingCentre (small, small), iconColour);
            group.removeFromRight (5.0f);
        }
        else
        {
            drawIcon (g, icon, group.removeFromLeft (iconSize).withSizeKeepingCentre (iconSize, iconSize), iconColour);
            group.removeFromLeft (6.0f);
        }

        g.setColour (textColour);
        g.setFont (font);
        g.drawText (text, group, juce::Justification::centredLeft, true);
        return;
    }

    g.setColour (textColour);
    g.setFont (font);
    g.drawFittedText (text, r.toNearestInt(), juce::Justification::centred, 2, 0.8f);
}

void Look::drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat();
    auto box = r.removeFromLeft (r.getHeight()).reduced (4.0f);
    auto tint = b.getToggleState() ? accent : over ? raised : well;
    surface (g, box, ! b.isEnabled() ? studio::disabled (button) : down ? studio::pressed (tint) : tint,
             studio::medium, Elevation::raised);
    if (b.hasKeyboardFocus (true))
    {
        g.setColour (text);
        g.drawRoundedRectangle (box.expanded (1), studio::medium, pixel (g));
    }

    if (b.getToggleState())
        drawIcon (g, Icon::check, box.reduced (2.0f), b.isEnabled() ? accentText : muted, 2.0f);

    g.setColour (b.isEnabled() ? b.findColour (juce::ToggleButton::textColourId) : muted);
    g.setFont (ui (13.0f));
    g.drawFittedText (b.getButtonText(), r.withTrimmedLeft (4.0f).toNearestInt(), juce::Justification::centredLeft, 2);
}

//==============================================================================
void Look::drawComboBox (juce::Graphics& g, int w, int h, bool down, int, int, int, int, juce::ComboBox& box)
{
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).reduced (0.5f);
    const float corner = cornerFor (r);
    const auto fill = box.findColour (juce::ComboBox::backgroundColourId);
    const float glow = motion().hover (box, box.isEnabled() && box.isMouseOver (true));
    const auto tint = fill.interpolatedWith (studio::hover (fill), glow);
    surface (g, r, ! box.isEnabled() ? studio::disabled (fill) : down ? studio::pressed (fill) : tint,
             corner, Elevation::raised);
    auto outline = box.hasKeyboardFocus (true) ? accent : box.findColour (juce::ComboBox::outlineColourId);
    if (! outline.isTransparent())
    {
        g.setColour (outline);
        g.drawRoundedRectangle (r, corner, pixel (g));
    }

    drawIcon (g, Icon::chevronDown, juce::Rectangle<float> ((float) w - 22.0f, 0.0f, 16.0f, (float) h).withSizeKeepingCentre (12.0f, 12.0f),
              box.findColour (juce::ComboBox::arrowColourId), 1.8f);
}

juce::Font Look::getComboBoxFont (juce::ComboBox& box)
{
    return ui (juce::jlimit (11.5f, 13.5f, (float) box.getHeight() * 0.48f), Weight::medium);
}

void Look::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    label.setBounds (4, 1, box.getWidth() - 26, box.getHeight() - 2);
    label.setFont (getComboBoxFont (box));
}

juce::Component* Look::getParentComponentForMenuOptions (const juce::PopupMenu::Options& options)
{
    return menus::parentWindow (options);
}

void Look::drawResizableFrame (juce::Graphics& g, int w, int h, const juce::BorderSize<int>& border)
{
    // Embedded PopupMenus call drawResizableFrame with their uniform menu border size;
    // skip it so rounded Nocturno menus don't get a square frame drawn over their corners.
    if (border.getTop() > 0)
        return;

    juce::LookAndFeel_V4::drawResizableFrame (g, w, h, border);
}

void Look::drawPopupMenuBackground (juce::Graphics& g, int w, int h)
{
    // A rounded card (the window around it is see-through).
    const auto r = juce::Rectangle<float> (0.0f, 0.0f, (float) w, (float) h);
    surface (g, r, menu, studio::large, Elevation::floating);

}

void Look::preparePopupMenuWindow (juce::Component& window)
{
    if (window.getParentComponent() != nullptr)
        window.setOpaque (false);   // inside our window its corners are always see-through, compositor or not

    fadeIn (window, 110);   // menus (and sub-menus, and the lists of combo boxes) fade in
}

juce::Font Look::getPopupMenuFont()    { return type::body(); }

void Look::getIdealPopupMenuItemSize (const juce::String& itemText, bool isSeparator, int standardHeight, int& w, int& h)
{
    if (isSeparator)
    {
        w = 50;
        h = 9;
        return;
    }

    // (JUCE measures the text and the shortcut together.) Room for the tick, the sub-menu arrow and the padding.
    h = standardHeight > 0 ? standardHeight : studio::control;
    w = (int) std::ceil (juce::GlyphArrangement::getStringWidth (getPopupMenuFont(), itemText)) + 4 + 6 + 18 + 16 + 38;
}

void Look::drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                              bool isHighlighted, bool isTicked, bool hasSubMenu, const juce::String& textToDraw,
                              const juce::String& shortcutKeyText, const juce::Drawable* icon, const juce::Colour* textColourToUse)
{
    if (isSeparator)
    {
        g.setColour (line);
        g.fillRect (area.reduced (8, 0).withSizeKeepingCentre (area.getWidth() - 16, 1));
        return;
    }

    auto r = area.reduced (1, 1);

    if (isHighlighted && isActive)
    {
        g.setColour (accentSoft);
        g.fillRoundedRectangle (r.toFloat(), theme::studio::large);

        if (! isPrisma())
        {
            g.setColour (accent);
            g.fillRoundedRectangle (r.toFloat().withWidth (3.0f).reduced (0.0f, 6.0f), 1.5f);   // a mark at its left
        }
    }

    r.reduce (3, 0);
    r.removeFromRight (8);   // (shortcuts and sub-menu arrows keep clear of the edge)

    auto colour = textColourToUse != nullptr ? *textColourToUse : text;

    if (! isActive)
        colour = dim;

    r.removeFromLeft (6);
    auto tickArea = r.removeFromLeft (18).toFloat();

    if (isTicked)
        drawIcon (g, Icon::check, tickArea.withSizeKeepingCentre (13.0f, 13.0f), accent, 2.0f);
    else if (icon != nullptr)
        icon->drawWithin (g, tickArea.reduced (2.0f), juce::RectanglePlacement::centred, 1.0f);

    if (hasSubMenu)
        drawIcon (g, Icon::chevronRight, r.removeFromRight (16).toFloat().withSizeKeepingCentre (11.0f, 11.0f), muted, 1.8f);

    if (shortcutKeyText.isNotEmpty())
    {
        const auto f = mono (11.5f);
        g.setFont (f);
        g.setColour (muted);
        g.drawText (shortcutKeyText, r.removeFromRight ((int) juce::GlyphArrangement::getStringWidth (f, shortcutKeyText) + 8),
                    juce::Justification::centredRight, false);
        r.removeFromRight (16);
    }

    g.setFont (getPopupMenuFont());
    g.setColour (colour);
    g.drawFittedText (textToDraw, r.withTrimmedRight (4), juce::Justification::centredLeft, 1);
}

void Look::drawPopupMenuSectionHeader (juce::Graphics& g, const juce::Rectangle<int>& area, const juce::String& sectionName)
{
    g.setFont (ui (11.0f, Weight::bold));
    g.setColour (isPrisma() ? dim : accent);
    g.drawText (sectionName.toUpperCase(), area.reduced (12, 0), juce::Justification::bottomLeft, true);
}

//==============================================================================
void Look::fillTextEditorBackground (juce::Graphics& g, int w, int h, juce::TextEditor& e)
{
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).reduced (0.5f);
    g.setColour (e.findColour (juce::TextEditor::backgroundColourId));
    g.fillRoundedRectangle (r, juce::jmin (6.0f, r.getHeight() * 0.3f));
}

void Look::drawTextEditorOutline (juce::Graphics& g, int w, int h, juce::TextEditor& e)
{
    if (! e.isEnabled())
        return;

    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).reduced (0.5f);
    g.setColour (e.hasKeyboardFocus (true) && ! e.isReadOnly() ? e.findColour (juce::TextEditor::focusedOutlineColourId)
                                                               : e.findColour (juce::TextEditor::outlineColourId));
    g.drawRoundedRectangle (r, juce::jmin (6.0f, r.getHeight() * 0.3f), 1.0f);
}

juce::Font Look::getLabelFont (juce::Label& l)
{
    const auto f = l.getFont();

    // Labels that kept the default font get the interface font.
    if (f.getTypefaceName() == juce::Font::getDefaultSansSerifFontName())
        return ui (f.getHeight(), f.isBold() ? Weight::semibold : Weight::regular);

    return f;
}

juce::Font Look::getAlertWindowMessageFont()   { return ui (14.0f); }
juce::Font Look::getAlertWindowTitleFont()     { return ui (17.0f, Weight::bold); }
juce::Font Look::getAlertWindowFont()          { return type::body(); }

void Look::drawAlertBox (juce::Graphics& g, juce::AlertWindow& w, const juce::Rectangle<int>& textArea, juce::TextLayout& layout)
{
    auto r = w.getLocalBounds().toFloat();
    surface (g, r, panel, studio::large, Elevation::floating);
    const auto strip = r.removeFromTop (3.0f).reduced (14.0f, 0.0f);

    if (! isPrisma())
    {
        g.setColour (accent);
        g.fillRoundedRectangle (strip, studio::small);
    }

    layout.draw (g, textArea.toFloat().withTrimmedTop (4.0f));
}

void Look::drawTooltip (juce::Graphics& g, const juce::String& t, int w, int h)
{
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h);
    g.fillAll (bg);
    surface (g, r, menu, studio::large, Elevation::floating);
    juce::AttributedString s;
    s.setJustification (juce::Justification::centredLeft);
    s.append (t, ui (13.0f), text);
    juce::TextLayout layout;
    layout.createLayoutWithBalancedLineLengths (s, 360.0f);
    layout.draw (g, r.reduced (10.0f, 6.0f));
}

juce::Rectangle<int> Look::getTooltipBounds (const juce::String& t, juce::Point<int> pos, juce::Rectangle<int> parent)
{
    juce::AttributedString s;
    s.append (t, ui (13.0f), text);
    juce::TextLayout layout;
    layout.createLayoutWithBalancedLineLengths (s, 360.0f);
    const auto w = (int) (layout.getWidth() + 22.0f), h = (int) (layout.getHeight() + 14.0f);

    return juce::Rectangle<int> (pos.x > parent.getCentreX() ? pos.x - (w + 12) : pos.x + 18,
                                 pos.y > parent.getCentreY() ? pos.y - (h + 8) : pos.y + 8, w, h)
             .constrainedWithin (parent);
}

//==============================================================================
void Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s)
{
    auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (2.0f);
    const float size = juce::jmin (r.getWidth(), r.getHeight());
    r = r.withSizeKeepingCentre (size, size);
    const auto c = r.getCentre();
    const float radius = size * 0.5f - 1.5f, thickness = juce::jmax (2.0f, size * 0.12f);
    const float angle = start + pos * (end - start);

    if (isPrisma())
    {
        // A solid cap with a notch, and the value as a ring around it.
        const float ring = juce::jmax (2.0f, size * 0.085f);
        const bool twoWay = (bool) s.getProperties()["bipolar"];
        const float zero = twoWay ? (start + end) * 0.5f : start;
        auto ink = s.findColour (juce::Slider::rotarySliderFillColourId);

        if (ink == lilac)
            ink = text;     // colour is for the music: a pan or an effect's knob is plain

        juce::Path track, arc;
        track.addCentredArc (c.x, c.y, radius, radius, 0.0f, start, end, true);
        g.setColour (gridBar);
        g.strokePath (track, juce::PathStrokeType (ring));

        if (std::abs (angle - zero) > 0.01f)
        {
            arc.addCentredArc (c.x, c.y, radius, radius, 0.0f, juce::jmin (zero, angle), juce::jmax (zero, angle), true);
            g.setColour (ink.withMultipliedAlpha (s.isEnabled() ? 1.0f : 0.4f));
            g.strokePath (arc, juce::PathStrokeType (ring));
        }

        const float capSize = radius - ring * 1.4f;
        g.setColour (s.isMouseOverOrDragging() || s.hasKeyboardFocus (true) ? accentSoft.brighter (0.15f) : accentSoft);
        g.fillEllipse (juce::Rectangle<float> (capSize * 2.0f, capSize * 2.0f).withCentre (c));
        g.setColour (text);
        g.drawLine ({ c.getPointOnCircumference (capSize * 0.35f, angle), c.getPointOnCircumference (capSize * 0.92f, angle) },
                    juce::jmax (1.6f, size * 0.07f));

        if (s.isMouseButtonDown() && s.isEnabled())
        {
            auto tag = r.withSizeKeepingCentre ((float) w, juce::jmin (16.0f, size));
            g.setColour (accent);
            g.fillRoundedRectangle (tag, 3.0f);
            g.setColour (accentText);
            g.setFont (mono (11, true));
            g.drawFittedText (s.getTextFromValue (s.getValue()), tag.toNearestInt(), juce::Justification::centred, 1);
        }

        return;
    }

    juce::Path back, value;
    back.addCentredArc (c.x, c.y, radius, radius, 0.0f, start, end, true);
    g.setColour (s.findColour (juce::Slider::rotarySliderOutlineColourId));
    g.strokePath (back, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Pan-style knobs (bipolar) fill from the middle.
    const bool bipolar = (bool) s.getProperties()["bipolar"];
    const float from = bipolar ? (start + end) * 0.5f : start;

    if (std::abs (angle - from) > 0.01f)
    {
        value.addCentredArc (c.x, c.y, radius, radius, 0.0f, juce::jmin (from, angle), juce::jmax (from, angle), true);
        g.setColour (s.findColour (juce::Slider::rotarySliderFillColourId).withMultipliedAlpha (s.isEnabled() ? 1.0f : 0.4f));
        g.strokePath (value, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    if ((isVector() || isCabaret() || isBoreal()) && radius > 4 && ! s.isMouseButtonDown())
    {
        const auto cap = r.reduced (thickness + 1);
        if (isBoreal())
        {
            g.setGradientFill (juce::ColourGradient (buttonHover, c.x, cap.getY(), well, c.x, cap.getBottom(), false));
            g.fillEllipse (cap);
            g.setColour (text);
            g.fillEllipse (juce::Rectangle<float> (3, 3).withCentre (c.getPointOnCircumference (radius * 0.6f, angle)));
        }
        else if (isCabaret())
        {
            g.setGradientFill (juce::ColourGradient (text, cap.getX(), c.y, accent, cap.getRight(), c.y, false));
            g.fillEllipse (cap);
            g.setColour (bg);
            g.drawLine ({ c, c.getPointOnCircumference (cap.getWidth() * 0.48f, angle) }, 2);
        }
        else
        {
            g.setColour (text);
            g.drawLine ({ c, c.getPointOnCircumference (radius, angle) }, 2);
            g.setColour (accent);
            g.fillRect (cap.withSizeKeepingCentre (4, 4));
        }
        return;
    }
    if (isOrbita() && radius > 4)
    {
        const auto cap = radius - thickness * 0.65f;
        g.setColour (s.isMouseOverOrDragging() ? accent : text);
        g.fillEllipse (r.withSizeKeepingCentre (cap * 2, cap * 2));
        g.setColour (bg);
        g.drawLine ({ c, c.getPointOnCircumference (cap, angle) }, 2.0f);
        if (! s.isMouseButtonDown())
            return;
    }

    // A cap in the middle (on knobs big enough for it), the pointer over it.
    const float capRadius = radius - thickness * 1.15f;

    if (capRadius >= 5.0f)
    {
        const auto cap = juce::Rectangle<float> (capRadius * 2.0f, capRadius * 2.0f).withCentre (c);
        if (currentSkin() != Skin::studio)
        {
            g.setColour (button);
            g.fillEllipse (cap);
        }
        else material (g, cap, 5, 0, [] (juce::Graphics& layer, juce::Rectangle<float> bounds)
        {
            layer.setGradientFill (juce::ColourGradient (studio::strong(), bounds.getWidth() * 0.42f, bounds.getHeight() * 0.22f,
                                                         well, bounds.getCentreX(), bounds.getBottom(), true));
            layer.fillEllipse (bounds);
        });
        g.setColour (s.hasKeyboardFocus (true) ? accent : s.isMouseOverOrDragging() ? muted : buttonHover);
        g.drawEllipse (cap.reduced (0.5f), 1.0f);
    }

    juce::Path pointer;
    pointer.startNewSubPath (c.getPointOnCircumference (radius * 0.2f, angle));
    pointer.lineTo (c.getPointOnCircumference (radius - thickness * 0.6f, angle));
    g.setColour (text);
    g.strokePath (pointer, juce::PathStrokeType (juce::jmax (1.5f, thickness * 0.75f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    if (s.isMouseButtonDown() && s.isEnabled())
    {
        auto tag = r.withSizeKeepingCentre ((float) w, juce::jmin (16.0f, size));
        g.setColour (lcd);
        g.fillRoundedRectangle (tag, studio::small);
        g.setColour (lcdText);
        g.setFont (mono (11));
        g.drawFittedText (s.getTextFromValue (s.getValue()), tag.toNearestInt(), juce::Justification::centred, 1);
    }
}

void Look::drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float minPos, float maxPos,
                             juce::Slider::SliderStyle style, juce::Slider& s)
{
    if (style == juce::Slider::LinearVertical)
    {
        // A mixer fader: a thin groove and a wide cap.
        const float cx = (float) x + (float) w * 0.5f;

        if (isPrisma())
        {
            const auto groove = juce::Rectangle<float> (cx - 1.5f, (float) y, 3.0f, (float) h);
            g.setColour (gridBar);
            g.fillRoundedRectangle (groove, 1.5f);
            g.setColour (dim);
            g.fillRoundedRectangle (groove.withTop (juce::jlimit (groove.getY(), groove.getBottom(), pos)), 1.5f);

            // Narrower than the travel allows for: the ends still line up with the scale.
            const auto key = juce::Rectangle<float> (juce::jmin (26.0f, (float) w - 2.0f), 15.0f).withCentre ({ cx, pos });
            g.setColour (bg.withAlpha (0.55f));
            g.fillRoundedRectangle (key.expanded (1.5f), 5.0f);
            g.setColour (s.isMouseOverOrDragging() ? juce::Colours::white : accent);
            g.fillRoundedRectangle (key, 4.0f);
            g.setColour (accentText);
            g.fillRect (key.withSizeKeepingCentre (key.getWidth() - 8.0f, 1.5f));

            if (s.hasKeyboardFocus (true))
            {
                g.setColour (text);
                g.drawRoundedRectangle (key.expanded (3.0f), 6.0f, 1.0f);
            }

            return;
        }

        g.setColour (studio::strong());
        g.fillRoundedRectangle (cx - 3, (float) y, 6, (float) h, studio::small);
        g.setColour (lcd);
        g.fillRoundedRectangle (cx - 2.0f, (float) y, 4.0f, (float) h, theme::studio::small);

        g.setColour (s.findColour (juce::Slider::trackColourId).withMultipliedAlpha (0.55f));
        g.fillRoundedRectangle (cx - 2.0f, pos, 4.0f, juce::jmax (0.0f, (float) (y + h) - pos), theme::studio::small);

        const auto cap = juce::Rectangle<float> (juce::jmin (26.0f, (float) w - 2.0f), 28.0f).withCentre ({ cx, pos });
        if (isBoreal() || isCabaret() || isVector())
        {
            if (isBoreal())
            {
                g.setColour (well);
                g.fillEllipse (cap);
                g.setColour (accent);
                g.drawEllipse (cap.reduced (1), 2);
                g.fillEllipse (cap.withSizeKeepingCentre (8, 8));
            }
            else if (isCabaret())
            {
                g.setColour (accent);
                g.fillRoundedRectangle (cap, 4);
                g.setColour (bg);
                g.drawRoundedRectangle (cap.reduced (2), 2, 1);
                g.fillRect (cap.withSizeKeepingCentre (cap.getWidth(), 2));
            }
            else
            {
                g.setColour (accent);
                g.fillRect (cap.withSizeKeepingCentre (cap.getWidth(), 14));
                g.setColour (bg);
                g.fillRect (cap.withSizeKeepingCentre (cap.getWidth() - 6, 2));
            }
            return;
        }
        if (isOrbita())
        {
            g.setColour (bg);
            g.fillRoundedRectangle (cap.translated (0, 2), 2);
            g.setColour (s.isMouseOverOrDragging() ? accent : text);
            g.fillRoundedRectangle (cap, 2);
            g.setColour (bg);
            g.fillRect (cap.withSizeKeepingCentre (cap.getWidth(), 3));
            g.setColour (accent);
            g.fillRect (cap.withSizeKeepingCentre (cap.getWidth() - 4, 1));
            return;
        }
        surface (g, cap, s.isMouseOverOrDragging() ? text : muted.interpolatedWith (text, 0.52f),
                 studio::medium, Elevation::raised);
        g.setColour (accentSoft);
        g.fillRect (cap.withSizeKeepingCentre (cap.getWidth() - 6, 2));
        g.setColour (accentText.withAlpha (0.35f));
        for (int dy : { -8, -5, 5, 8 })
            g.fillRect (cap.withSizeKeepingCentre (cap.getWidth() - 10, pixel (g)).translated (0, (float) dy));
        if (s.hasKeyboardFocus (true))
        {
            g.setColour (accent);
            g.drawRoundedRectangle (cap, studio::medium, studio::iconStroke);
        }
        return;
    }

    if (style == juce::Slider::LinearHorizontal)
    {
        const float cy = (float) y + (float) h * 0.5f;

        if (isPrisma())
        {
            g.setColour (gridBar);
            g.fillRoundedRectangle ((float) x, cy - 1.5f, (float) w, 3.0f, 1.5f);
            g.setColour (accent);
            g.fillRoundedRectangle ((float) x, cy - 1.5f, juce::jmax (0.0f, pos - (float) x), 3.0f, 1.5f);
            const float dot = s.isMouseOverOrDragging() || s.hasKeyboardFocus (true) ? 14.0f : 12.0f;
            g.setColour (s.isEnabled() ? accent : dim);
            g.fillEllipse (juce::Rectangle<float> (dot, dot).withCentre ({ pos, cy }));
            return;
        }

        g.setColour (stepOffAlt);
        g.fillRoundedRectangle ((float) x, cy - 2.0f, (float) w, 4.0f, theme::studio::small);
        g.setColour (s.findColour (juce::Slider::trackColourId));
        g.fillRoundedRectangle ((float) x, cy - 2.0f, juce::jmax (0.0f, pos - (float) x), 4.0f, theme::studio::small);
        g.setColour (s.hasKeyboardFocus (true) ? lilac : s.findColour (juce::Slider::trackColourId));
        g.fillEllipse (juce::Rectangle<float> (14.0f, 14.0f).withCentre ({ pos, cy }));
        g.setColour (text);
        g.fillEllipse (juce::Rectangle<float> (8.0f, 8.0f).withCentre ({ pos, cy }));
        return;
    }

    juce::LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, minPos, maxPos, style, s);
}

int Look::getSliderThumbRadius (juce::Slider& s)
{
    if (s.getSliderStyle() == juce::Slider::LinearVertical)
        return 14;   // the fader cap is 28 high: the travel stops where the cap still fits

    return juce::LookAndFeel_V4::getSliderThumbRadius (s);
}

juce::Label* Look::createSliderTextBox (juce::Slider& s)
{
    auto* l = juce::LookAndFeel_V4::createSliderTextBox (s);
    l->setFont (mono (13.0f, true));
    l->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::textColourId, s.findColour (juce::Slider::textBoxTextColourId));
    return l;
}

juce::Button* Look::createSliderButton (juce::Slider&, bool isIncrement)
{
    auto* b = new juce::TextButton (isIncrement ? "+" : juce::String::fromUTF8 ("\xe2\x88\x92"));
    setStyle (*b, "flat");
    return b;
}

//==============================================================================
void Look::drawScrollbar (juce::Graphics& g, juce::ScrollBar&, int x, int y, int w, int h, bool vertical, int thumbStart,
                          int thumbSize, bool over, bool down)
{
    if (thumbSize <= 0)
        return;

    const float inset = over || down ? 1.0f : 2.5f;
    auto thumb = vertical ? juce::Rectangle<float> ((float) x + inset, (float) thumbStart, (float) w - inset * 2, (float) thumbSize)
                          : juce::Rectangle<float> ((float) thumbStart, (float) y + inset, (float) thumbSize, (float) h - inset * 2);
    g.setColour (down ? muted : (over ? gridBar.brighter (0.3f) : gridBar));
    g.fillRoundedRectangle (thumb, juce::jmin (thumb.getWidth(), thumb.getHeight()) * 0.5f);
}

int Look::getTabButtonBestWidth (juce::TabBarButton& b, int depth)
{
    return (int) juce::GlyphArrangement::getStringWidth (ui (12.5f, Weight::semibold), b.getButtonText()) + depth;
}

void Look::drawTabButton (juce::TabBarButton& b, juce::Graphics& g, bool over, bool)
{
    auto r = b.getActiveArea().toFloat();
    const bool front = b.isFrontTab();
    const float glow = motion().hover (b, over && ! front);
    const auto name = b.getButtonText().trim();
    const auto font = ui (12.5f, front ? Weight::bold : Weight::semibold);

    if (front && isVector())
    {
        g.setColour (accent);
        g.fillRect (r.reduced (1, 4));
    }
    else if (front && isOrbita())
    {
        g.setColour (text);
        g.fillRoundedRectangle (r.reduced (1.0f, 4.0f), studio::small);
    }
    else if (front)
    {
        g.setColour (accentSoft);
        g.fillRoundedRectangle (r.reduced (1.0f, 4.0f), theme::studio::large);
    }
    else if (glow > 0.0f)
    {
        g.setColour (raised.withMultipliedAlpha (0.8f * glow));
        g.fillRoundedRectangle (r.reduced (1.0f, 4.0f), theme::studio::large);
    }

    if (b.hasKeyboardFocus (true))
    {
        g.setColour (accent);
        g.drawRoundedRectangle (r.reduced (1.0f, 4.0f), studio::large, pixel (g));
    }

    g.setColour (front ? (isOrbita() || isVector() ? bg : text) : muted.interpolatedWith (text, glow));
    g.setFont (font);
    g.drawText (name, b.getTextArea(), juce::Justification::centred, true);

    if (front && ! isPrisma())
    {
        // The open tab: a short accent line under its name.
        const float width = juce::jmin (r.getWidth() - 8.0f, juce::GlyphArrangement::getStringWidth (font, name) + 6.0f);
        g.setColour (accent);
        g.fillRoundedRectangle (r.withTop (r.getBottom() - 3.0f).withSizeKeepingCentre (width, 2.0f).translated (0.0f, -0.5f), 1.0f);
    }
}

void Look::drawTabbedButtonBarBackground (juce::TabbedButtonBar&, juce::Graphics&) {}

void Look::drawTabAreaBehindFrontButton (juce::TabbedButtonBar& bar, juce::Graphics& g, int w, int h)
{
    juce::ignoreUnused (bar);

    if (isPrisma())
        return;

    g.setColour (line);
    g.fillRect (0, h - 1, w, 1);
}

void Look::drawTreeviewPlusMinusBox (juce::Graphics& g, const juce::Rectangle<float>& area, juce::Colour, bool isOpen, bool over)
{
    drawIcon (g, isOpen ? Icon::chevronDown : Icon::chevronRight, area.withSizeKeepingCentre (10.0f, 10.0f), over ? text : muted, 2.0f);
}

void Look::drawStretchableLayoutResizerBar (juce::Graphics& g, int w, int h, bool vertical, bool over, bool dragging)
{
    if (isPrisma() && ! dragging && ! over)
        return;     // the gap itself is the divider

    const float weight = dragging || over ? 3.0f : pixel (g);
    const auto area = juce::Rectangle<float> ((float) w, (float) h);
    g.setColour (dragging ? accent : over ? mark() : studio::strong());
    g.fillRoundedRectangle (area.withSizeKeepingCentre (vertical ? weight : w * 0.5f,
                                                       vertical ? h * 0.5f : weight), weight * 0.5f);
}

void Look::drawProgressBar (juce::Graphics& g, juce::ProgressBar&, int w, int h, double progress, const juce::String& t)
{
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).withSizeKeepingCentre ((float) w, juce::jmin (10.0f, (float) h));
    g.setColour (stepOff);
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);

    if (progress >= 0.0)
    {
        g.setGradientFill (juce::ColourGradient (accent, r.getX(), 0.0f, isPrisma() ? accent : teal, r.getRight(), 0.0f, false));
        g.fillRoundedRectangle (r.withWidth (r.getWidth() * (float) juce::jlimit (0.0, 1.0, progress)), r.getHeight() * 0.5f);
    }

    if (t.isNotEmpty() && h > 14)
    {
        g.setColour (text);
        g.setFont (ui (12.0f));
        g.drawText (t, 0, 0, w, h, juce::Justification::centred);
    }
}

void Look::drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics& g, const juce::Path& path, juce::Image&)
{
    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (path);
        surface (g, path.getBounds(), panel, studio::large, Elevation::floating);
    }
    g.setColour (studio::strong());
    g.strokePath (path, juce::PathStrokeType (pixel (g)));
}

Look& look()
{
    static Look l;
    return l;
}

} // namespace theme
