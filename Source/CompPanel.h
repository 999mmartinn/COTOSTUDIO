#pragma once
#include "Comp.h"
#include "Session.h"
#include "Look.h"

namespace vocal
{
class CompPanel final : public juce::Component, private juce::Timer
{
public:
    using Preview = std::function<void (juce::File, double, double)>;
    CompPanel (collab::Session& owner, juce::String key, Preview preview)
        : session (&owner), groupID (std::move (key)), play (std::move (preview))
    {
        formats.registerBasicFormats();
        addAndMakeVisible (fade);
        fade.setSliderStyle (juce::Slider::LinearHorizontal);
        fade.setTextBoxStyle (juce::Slider::TextBoxRight, false, 65, 22);
        fade.setRange (0.0, 40.0, 1.0);
        fade.setTextValueSuffix (" ms");
        fade.setValue (5.0);
        fade.setBounds (105, 34, 215, 24);
        addAndMakeVisible (stop);
        stop.onClick = [this] { if (play) play ({}, 0, 0); };
        stop.setBounds (450, 34, 100, 24);
        setSize (562, 333);
        timerCallback();
        startTimer (350);
    }

private:
    juce::WeakReference<collab::Session> session;
    juce::String groupID;
    Preview play;
    Group group;
    juce::AudioFormatManager formats;
    juce::AudioThumbnailCache cache { 1 };
    std::unique_ptr<juce::AudioThumbnail> waveform;
    juce::File displayed;
    juce::Slider fade;
    juce::TextButton stop { TRANS ("Stop") };
    int top = 0, dragging = -1;
    Sample start = 0, end = 0;
    bool valid = false, ready = false;
    static constexpr int x0 = 156, width = 392, y0 = 66, rowHeight = 30, rows = 8;

    void timerCallback() override
    {
        valid = session != nullptr && session->getEdit() != nullptr && group.load (*session->getEdit(), groupID);
        ready = valid && session->getAssetStore().has (group.hash);
        if (! ready)
            dragging = -1;
        else if (auto file = session->getAssetStore().getFile (group.hash); file != displayed)
        {
            displayed = file;
            waveform = std::make_unique<juce::AudioThumbnail> (256, formats, cache);
            waveform->setSource (new juce::FileInputSource (file));
        }
        repaint();
    }

    int xAt (Sample s) const { return x0 + juce::roundToInt (width * (double) s / group.period); }
    Sample sampleAt (int x) const
    {
        return juce::jlimit ((Sample) 0, group.length (dragging),
                             (Sample) std::llround ((double) (x - x0) * group.period / width));
    }

    void paint (juce::Graphics& g) override
    {
        using namespace theme::colours;
        g.fillAll (panel);
        g.setColour (text);
        g.setFont (theme::ui (13.0f));
        const auto title = ! valid ? TRANS ("The take group has changed. Check its position and cuts.")
                         : ! ready ? TRANS ("Waiting for audio. Missing takes stay silent.")
                         : TRANS ("Click a take to listen. Drag across its row to select a phrase.");
        g.drawFittedText (title, 12, 4, getWidth() - 24, 28, juce::Justification::centredLeft, 2);
        g.drawText (TRANS ("Seam fade"), 12, 34, 92, 24, juce::Justification::centredLeft);
        if (! valid)
            return;
        for (int i = top; i < std::min (group.count(), top + rows); ++i)
        {
            const int y = y0 + (i - top) * rowHeight;
            g.setColour (ready ? text : dim);
            auto label = TRANS ("Take") + " " + juce::String (i + 1);
            if (group.length (i) < group.period)
                label += " " + TRANS ("(partial)");
            g.drawFittedText (label, 12, y, x0 - 20, rowHeight, juce::Justification::centredLeft, 1);
            g.setColour (wellAlt);
            g.fillRoundedRectangle ((float) x0, (float) y + 2, (float) std::max (1, xAt (group.length (i)) - x0), 26, 4);
        }
        g.setColour (ready ? mint.withAlpha (0.55f) : dim);
        for (auto clip : group.clips)
        {
            const int pass = clip["compPass"];
            if (pass < top || pass >= top + rows)
                continue;
            const Sample from = clip["compFrom"];
            const auto to = from + (Sample) std::llround ((double) clip[song::ids::duration] * group.rate);
            g.fillRect (xAt (from), y0 + (pass - top) * rowHeight + 4, std::max (1, xAt (to) - xAt (from)), 22);
        }
        if (ready && waveform != nullptr && waveform->getNumChannels() > 0)
        {
            g.setColour (text.withAlpha (0.85f));
            for (int i = top; i < std::min (group.count(), top + rows); ++i)
            {
                const int y = y0 + (i - top) * rowHeight;
                const double from = (double) group.offset (i) / group.rate;
                waveform->drawChannel (g, { x0, y + 3, std::max (1, xAt (group.length (i)) - x0), 24 },
                                       from, from + (double) group.length (i) / group.rate, 0, 1.0f);
            }
        }
        if (dragging >= 0)
        {
            g.setColour (accent.withAlpha (0.7f));
            g.fillRect (xAt (std::min (start, end)), y0 + (dragging - top) * rowHeight,
                        std::abs (xAt (start) - xAt (end)) + 1, rowHeight);
        }
        if (group.count() > rows)
        {
            g.setColour (muted);
            g.drawText (TRANS ("Wheel to scroll") + "   " + juce::String (top + 1) + " / " + juce::String (group.count()),
                        12, 306, 530, 24, juce::Justification::centredLeft);
        }
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (valid && dragging < 0 && w.deltaY != 0)
            top = juce::jlimit (0, std::max (0, group.count() - rows), top + (w.deltaY < 0 ? 1 : -1));
        repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        timerCallback();
        if (! ready || e.y < y0 || e.y >= y0 + rows * rowHeight || session->isRecording())
            return;
        const int row = top + (e.y - y0) / rowHeight;
        if (row >= group.count())
            return;
        if (e.x < x0)
        {
            if (play)
                play (session->getAssetStore().getFile (group.hash), (double) group.offset (row) / group.rate,
                      (double) group.length (row) / group.rate);
            return;
        }
        dragging = row;
        start = end = sampleAt (e.x);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragging >= 0)
            end = sampleAt (e.x);
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        timerCallback();
        if (dragging < 0)
            return;
        end = sampleAt (e.x);
        if (! session->isRecording() && start != end
            && ! group.choose (*session->getEdit(), dragging, std::min (start, end), std::max (start, end), fade.getValue() / 1000.0))
            session->logMessage (TRANS ("Cannot apply this phrase. Check take boundaries."));
        dragging = -1;
        timerCallback();
    }
};
}
