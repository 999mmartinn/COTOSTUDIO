#pragma once
#include "VocalEdits.h"
#include "Session.h"
#include "Look.h"

namespace vocal
{
class VocalPanel final : public juce::Component, private juce::Timer
{
public:
    VocalPanel (collab::Session& owner, juce::ValueTree c)
        : session (&owner), clip (c), saved (c.createCopy()), edit (c)
    {
        formats.registerBasicFormats();
        wave.setSource (new juce::FileInputSource (owner.getAssetStore().getFile (clip[song::ids::asset].toString())));
        first = lo = clip[song::ids::offset];
        last = hi = first + (double) clip[song::ids::duration] * song::getClipSpeed (clip);
        addAndMakeVisible (tool);
        tool.setBounds (16, 14, 258, 27);
        tool.addItem (TRANS ("Clip gain envelope"), 1);
        for (int i = 1; i <= 4; ++i)
            tool.addItem (effectName (i), i + 1);
        tool.setSelectedId (1, juce::dontSendNotification);
        tool.onChange = [this] { repaint(); };
        addAndMakeVisible (clear);
        clear.setBounds (282, 14, 170, 27);
        clear.onClick = [this]
        {
            if (tool.getSelectedId() == 1) edit.points.clear();
            else std::erase_if (edit.words, [this] (auto w) { return w.fx == tool.getSelectedId() - 1; });
            commit();
        };
        addAndMakeVisible (fit);
        fit.setBounds (460, 14, 124, 27);
        fit.onClick = [this] { lo = first; hi = last; repaint(); };
        setSize (600, 316);
        startTimer (220);
    }

private:
    juce::WeakReference<collab::Session> session;
    juce::ValueTree clip, saved;
    Edits edit;
    juce::AudioFormatManager formats;
    juce::AudioThumbnailCache cache { 1 };
    juce::AudioThumbnail wave { 128, formats, cache };
    juce::ComboBox tool;
    juce::TextButton clear { TRANS ("Clear this tool") }, fit { TRANS ("Fit clip") };
    const juce::Rectangle<int> plot { 16, 54, 568, 196 };
    double first = 0, last = 0, lo = 0, hi = 0, a = 0, b = 0;
    int point = -1;
    std::vector<Edits::Point> shiftStart;
    bool selecting = false, stale = false, full = false;

    static juce::String effectName (int id)
    {
        if (id == Edits::quarter) return "Delay 1/4";
        if (id == Edits::eighth) return "Delay 1/8";
        if (id == Edits::hall) return TRANS ("Hall reverb");
        return TRANS ("Telephone");
    }
    static juce::Colour colour (int fx)
    {
        using namespace theme::colours;
        return fx == 1 ? sky : fx == 2 ? lilac : fx == 3 ? pink : amber;
    }
    float xAt (double t) const { return (float) juce::jmap (t, lo, hi, (double) plot.getX(), (double) plot.getRight()); }
    float yAt (double db) const { return (float) juce::jmap (db, song::minClipGainDb, song::maxClipGainDb, (double) plot.getBottom(), (double) plot.getY()); }
    double timeAt (int x) const
    {
        return juce::jlimit (lo, hi, lo + (hi - lo) * (x - plot.getX()) / plot.getWidth());
    }
    double dbAt (int y) const
    {
        double d = juce::jmap ((double) y, (double) plot.getBottom(), (double) plot.getY(), song::minClipGainDb, song::maxClipGainDb);
        return juce::jlimit (song::minClipGainDb, song::maxClipGainDb, std::round (d * 10) / 10);
    }

    bool current() const
    {
        auto* e = session != nullptr ? session->getEdit() : nullptr;
        return e && ! session->isRecording() && clip.isAChildOf (e->state)
            && clip.isEquivalentTo (saved) && last > first;
    }

    void timerCallback() override
    {
        if (point == -1 && ! selecting && current())
            stale = false;
        repaint();
    }

    void commit()
    {
        if (! current())
        {
            stale = true;
            edit = Edits (saved);
            repaint();
            return;
        }
        auto& undo = session->getEdit()->getUndoManager();
        const bool gain = tool.getSelectedId() == 1;
        const juce::Identifier key (gain ? "gainPoints" : "wordFx");
        const auto value = edit.encode (gain);
        undo.beginNewTransaction();
        if (value.isEmpty()) clip.removeProperty (key, &undo);
        else clip.setProperty (key, value, &undo);
        saved = clip.createCopy();
        full = false;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        using namespace theme::colours;
        g.fillAll (panel);
        g.setColour (wellAlt);
        g.fillRoundedRectangle (plot.toFloat(), 4);
        g.setFont (theme::ui (12.0f));
        if (last <= first) return;
        {
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (plot.expanded (4));
            g.setColour (text.withAlpha (0.50f));
            if (wave.getNumChannels() > 0) wave.drawChannel (g, plot, lo, hi, 0, 1.0f);
            for (auto w : edit.words)
            {
                if (w.to <= lo || w.from >= hi) continue;
                auto x = xAt (std::max (lo, w.from));
                auto width = xAt (std::min (hi, w.to)) - x;
                g.setColour (colour (w.fx).withAlpha (0.20f));
                g.fillRect (x, (float) plot.getY(), width, (float) plot.getHeight());
                g.setColour (colour (w.fx));
                g.fillRect (x, (float) plot.getY() + 4 * (w.fx - 1), width, 3.0f);
                if (width > 45)
                    g.drawText (effectName (w.fx), (int) x, plot.getY() + 18, (int) width, 16, juce::Justification::centred);
            }
            if (selecting)
            {
                g.setColour (accent.withAlpha (0.42f));
                g.fillRect (xAt (std::min (a, b)), (float) plot.getY(), std::abs (xAt (b) - xAt (a)), (float) plot.getHeight());
            }
            g.setColour (dim);
            g.drawHorizontalLine ((int) yAt (0.0), (float) plot.getX(), (float) plot.getRight());
            g.setColour (mint);
            juce::Path line;
            line.startNewSubPath (xAt (lo), yAt (edit.dbAt (lo)));
            for (auto p : edit.points)
                if (p.time >= lo && p.time <= hi)
                {
                    line.lineTo (xAt (p.time), yAt (p.db));
                    g.fillEllipse (xAt (p.time) - 4, yAt (p.db) - 4, 8, 8);
                }
            line.lineTo (xAt (hi), yAt (edit.dbAt (hi)));
            g.strokePath (line, juce::PathStrokeType (1.7f));
        }
        g.setColour (text);
        auto label = [this] (double t) { return juce::String ((t - first) / song::getClipSpeed (clip), 3) + " s"; };
        g.drawText (label (lo), 16, 254, 120, 20, juce::Justification::centredLeft);
        g.drawText (label (hi), 464, 254, 120, 20, juce::Justification::centredRight);
        g.drawText (point >= 0 ? juce::String (edit.points[(size_t) point].db, 1) + " dB"
                  : selecting ? label (std::min (a, b)) + " - " + label (std::max (a, b)) : TRANS ("Wheel to zoom"),
                    136, 254, 328, 20, juce::Justification::centred);
        const auto hint = stale || ! current() ? TRANS ("Clip changed or recording in progress. Reopen after stopping.")
                        : full ? TRANS ("Limit reached. Remove an edit first.")
                        : tool.getSelectedId() == 1 ? TRANS ("Click to add. Drag to move. Shift-drag the whole line. Right-click to remove.")
                        : TRANS ("Drag across a word. Right-click the range to remove this effect.");
        g.setColour (stale || full ? amber : text);
        g.drawFittedText (hint, 16, 276, 568, 30, juce::Justification::centredLeft, 2);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (selecting || ! shiftStart.empty() || point >= 0 || ! plot.contains (e.x, e.y) || w.deltaY == 0 || hi <= lo) return;
        const double centre = timeAt (e.x);
        const double span = juce::jlimit (std::min (0.020, last - first), last - first, (hi - lo) * (w.deltaY > 0 ? 0.66 : 1.5));
        lo = juce::jlimit (first, std::max (first, last - span), centre - span * ((centre - lo) / (hi - lo)));
        hi = lo + span;
        repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (! plot.expanded (4).contains (e.x, e.y) || ! current()) return;
        const bool remove = e.mods.isPopupMenu();
        a = b = timeAt (e.x);
        const int fx = tool.getSelectedId() - 1;
        if (fx != 0)
        {
            if (remove)
            {
                std::erase_if (edit.words, [=, this] (auto w) { return w.fx == fx && a >= w.from && a <= w.to; });
                commit();
            }
            else if (edit.words.size() < Edits::maxWords) selecting = true;
            else full = true;
            repaint();
            return;
        }
        auto& points = edit.points;
        if (e.mods.isShiftDown() && ! remove)
        {
            if (points.empty()) points = { { first, 0 }, { last, 0 } };
            shiftStart = points;
            return;
        }
        for (size_t i = 0; i < points.size(); ++i)
        {
            auto p = points[i];
            if (std::abs (xAt (p.time) - e.x) <= 7 && std::abs (yAt (p.db) - e.y) <= 8)
            {
                if (remove)
                {
                    points.erase (points.begin() + (int) i);
                    commit();
                }
                else point = (int) i;
                return;
            }
        }
        if (remove) return;
        if (points.size() >= Edits::maxPoints) { full = true; return; }
        if (points.empty())
            points = { { first, 0 }, { last, 0 } };
        auto it = std::lower_bound (points.begin(), points.end(), a, [] (auto p, double t) { return p.time < t; });
        if (it != points.end() && std::abs (it->time - a) < 1.0e-6) it->db = dbAt (e.y);
        else it = points.insert (it, { a, dbAt (e.y) });
        point = (int) (it - points.begin());
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (selecting) b = timeAt (e.x);
        if (! shiftStart.empty())
        {
            const double move = dbAt (e.y) - dbAt (e.getMouseDownY());
            for (size_t i = 0; i < shiftStart.size(); ++i)
                edit.points[i].db = juce::jlimit (song::minClipGainDb, song::maxClipGainDb, shiftStart[i].db + move);
        }
        if (point >= 0)
        {
            auto i = (size_t) point;
            auto& points = edit.points;
            const double lower = i == 0 ? lo : std::max (lo, points[i - 1].time + 1.0e-6);
            const double upper = i + 1 == points.size() ? hi : std::min (hi, points[i + 1].time - 1.0e-6);
            if (upper >= lower) points[i] = { juce::jlimit (lower, upper, timeAt (e.x)), dbAt (e.y) };
        }
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (! shiftStart.empty() || point >= 0)
        {
            shiftStart.clear();
            point = -1;
            commit();
        }
        if (selecting)
        {
            selecting = false;
            b = timeAt (e.x);
            if (std::abs (a - b) >= 0.003)
            {
                edit.words.push_back ({ std::min (a, b), std::max (a, b), tool.getSelectedId() - 1 });
                commit();
            }
            repaint();
        }
    }
};
}
