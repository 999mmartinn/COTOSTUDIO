#pragma once
#include "Deck.h"

namespace pocket
{
class ClipEditor : public Component
{
public:
    TextButton done { "Done" }, undo { "Undo" }, redo { "Redo" }, reset { "Reset" },
        layer { "Layer" }, mute { "Mute" }, down { "-1 dB" }, up { "+1 dB" },
        earlier { "-10 ms" }, later { "+10 ms" }, zoom { "Zoom" },
        prev { "<" }, next { ">" }, cut { "Split" }, erase { "Remove" },
        in { "Trim In" }, out { "Trim Out" }, move { "Move Here" },
        home { "Start" }, play { "Play here" };
    TrackEdit* track = nullptr;
    const Clip* audio = nullptr;
    double duration = 0, cursor = 0, playhead = 0, origin = 0, span = 0;
    int number = 0;
    String hint;
    bool running = false;
    Rectangle<int> wave;

    ClipEditor()
    {
        setOpaque (true);
        for (auto* b : { &done, &undo, &redo, &reset, &layer, &mute, &down, &up, &earlier,
                         &later, &zoom, &prev, &next, &cut, &erase, &in, &out, &move, &home, &play })
        {
            addAndMakeVisible (b);
            b->setColour (TextButton::buttonColourId, Colour (0xff30284b));
            b->setColour (TextButton::buttonOnColourId, Colour (0xffb49aff));
            b->setColour (TextButton::textColourOnId, Colour (0xff171027));
        }
        play.setColour (TextButton::buttonColourId, Colour (0xffa98bff));
        play.setColour (TextButton::textColourOffId, Colour (0xff171027));
        auto action = [this] (TextButton& b, TrackEdit::Action op)
        {
            b.onClick = [this, op]
            {
                if (running || ! track) return;
                const bool ok = track->apply (op, cursor, duration);
                hint = ok ? String() : op == TrackEdit::move ? "Trim first or choose a wider gap"
                     : op == TrackEdit::split && track->current.parts.size() >= 64 ? "64 clips per take"
                     : "Place the cursor inside this clip";
                refresh();
            };
        };
        action (cut, TrackEdit::split);
        action (in, TrackEdit::trimIn);
        action (out, TrackEdit::trimOut);
        action (move, TrackEdit::move);
        action (erase, TrackEdit::remove);
        action (reset, TrackEdit::reset);
        action (mute, TrackEdit::mute);
        action (down, TrackEdit::quieter);
        action (up, TrackEdit::louder);
        undo.onClick = [this] { track->history (false); hint.clear(); refresh(); };
        redo.onClick = [this] { track->history (true); hint.clear(); refresh(); };
        prev.onClick = [this] { selectPart (-1); };
        next.onClick = [this] { selectPart (1); };
        earlier.onClick = [this] { seek (cursor - 0.01); };
        later.onClick = [this] { seek (cursor + 0.01); };
        home.onClick = [this] { seek (0); };
        zoom.onClick = [this]
        {
            span = span == duration ? jmin (duration, 2.0) : duration;
            centreView();
            refresh();
        };
    }

    void open (TrackEdit& edit, const Clip& clip, double seconds, int id)
    {
        track = &edit;
        audio = &clip;
        number = id + 1;
        span = duration = seconds;
        cursor = edit.current.parts[(size_t) edit.current.index].start;
        origin = 0;
        hint.clear();
        setVisible (true);
        toFront (false);
        refresh();
    }

    void centreView() { origin = jlimit (0., duration - span, cursor - span / 2); }

    void seek (double time)
    {
        if (running) return;
        cursor = jlimit (0., duration, time);
        if (cursor < origin || cursor > origin + span) centreView();
        hint.clear();
        refresh();
    }

    void selectPart (int delta)
    {
        auto& e = track->current;
        e.index = jlimit (0, (int) e.parts.size() - 1, e.index + delta);
        seek (e.parts[(size_t) e.index].start);
    }

    void refresh()
    {
        if (! track) return;
        auto& e = track->current;
        for (auto* child : getChildren()) child->setEnabled (! running);
        undo.setEnabled (! running && ! track->undo.empty());
        redo.setEnabled (! running && ! track->redo.empty());
        prev.setEnabled (! running && e.index > 0);
        next.setEnabled (! running && e.index + 1 < (int) e.parts.size());
        erase.setEnabled (! running && e.parts.size() > 1);
        down.setEnabled (! running && e.db > -48);
        up.setEnabled (! running && e.db < 6);
        zoom.setEnabled (! running && duration > 2);
        zoom.setButtonText (span == duration ? "Zoom" : "Full");
        layer.setToggleState (track->layer != nullptr, dontSendNotification);
        mute.setToggleState (e.muted, dontSendNotification);
        play.setEnabled (running || cursor < duration);
        play.setButtonText (running ? "Stop" : "Play here");
        repaint();
    }

    void resized() override
    {
        auto row = [&] (int y, std::initializer_list<TextButton*> buttons)
        {
            const int w = (getWidth() + 5) / (int) buttons.size();
            int x = 0;
            for (auto* b : buttons) { b->setBounds (x, y, w - 5, 44); x += w; }
        };
        row (0, { &undo, &redo, &reset, &done });
        row (76, { &layer, &mute, &down, &up });
        const int y = getHeight() - 194;
        wave = { 0, 130, getWidth(), jmax (30, y - 164) };
        row (y, { &earlier, &later, &zoom });
        row (y + 50, { &prev, &next, &cut, &erase });
        row (y + 100, { &in, &out, &move });
        row (y + 150, { &home, &play });
    }

    void mouseDown (const MouseEvent& e) override
    {
        if (! running && wave.contains (e.getPosition())) mouseDrag (e);
    }

    void mouseDrag (const MouseEvent& e) override
    {
        if (running || ! wave.contains (e.getMouseDownPosition())) return;
        seek (origin + span * jlimit (0., 1., e.position.x / (double) wave.getWidth()));
    }

    void paint (Graphics& g) override
    {
        g.fillAll (Colour (0xff110e20));
        if (! track) return;
        const auto& edit = track->current;
        const auto& part = edit.parts[(size_t) edit.index];
        auto text = [&] (String s, int y, int h, float size)
        {
            g.setColour (Colour (0xffede7ff));
            g.setFont (Font (FontOptions (size, Font::bold)));
            g.drawFittedText (s, 4, y, getWidth() - 8, h, Justification::centred, 1);
        };
        text ("Take " + String (number) + "     Clip " + String (edit.index + 1) + "/" +
              String ((int) edit.parts.size()) + "     " + String (edit.db) + " dB", 44, 32, 15);
        g.setColour (Colour (0xff241e39));
        g.fillRoundedRectangle (wave.toFloat(), 10);
        auto x = [&] (double t) { return roundToInt ((t - origin) / span * wave.getWidth()); };
        const int top = wave.getY() + 28, h = jmax (1, wave.getHeight() - 58);
        for (const auto& region : edit.parts)
        {
            const int a = jmax (0, x (region.start)), b = jmin (wave.getWidth(), x (region.end()));
            if (b <= a) continue;
            const bool active = &part == &region;
            g.setColour (Colour (active ? 0xff543a8c : 0xff373052));
            g.fillRect (a, top, b - a, h);
            g.setColour (Colour (active ? 0xffdfbaff : 0xff9787bb));
            g.drawRect (a, top, b - a, h, 1);
            for (int k = a + 1; k < b - 1; k += 3)
            {
                const double t = origin + k * span / wave.getWidth() - region.start + region.source;
                const int bin = jlimit (0, Clip::bins - 1, (int) (t * Clip::bins / audio->length()));
                float amplitude = audio->peaks[(size_t) bin];
                if (span != duration)
                {
                    const int samples = audio->data.getNumSamples();
                    const int first = jlimit (0, samples - 1, (int) (t * audio->rate));
                    const int count = jmax (1, roundToInt (3.0 * span * audio->rate / wave.getWidth()));
                    amplitude = audio->data.getMagnitude (first, jmin (count, samples - first));
                }
                const int height = jlimit (1, jmax (1, h - 6), roundToInt (std::sqrt (amplitude) * h));
                g.fillRect (k, top + (h - height) / 2, 2, height);
            }
        }
        g.setColour (Colour (0xffff7898));
        const int line = x (running ? playhead : cursor);
        if (line >= 0 && line <= wave.getWidth()) g.fillRect (jmin (line, getWidth() - 2), top - 4, 2, h + 8);
        text (String (running ? playhead : cursor, 3) + " s", wave.getY(), 26, 16);
        text (String (part.start, 3) + "  -  " + String (part.end(), 3) + " s", wave.getBottom() - 28, 26, 14);
        const auto tip = edit.muted ? "Take muted" : "Drag the cursor   /   < > select a clip";
        text (hint.isNotEmpty() ? hint : tip, wave.getBottom(), 34, 13);
    }
};
}
