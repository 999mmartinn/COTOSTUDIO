#pragma once
#include "Mix.h"
#include "VocalChain.h"
#include "../../Source/CotoTuneRender.h"

namespace pocket
{
// Shared touch editor. The owner handles audio changes on the message thread.
struct EffectControls : Component
{
    static constexpr int rowHeight = 54;
    struct Row : Component
    {
        Slider slider;
        String unit;
        int decimals;
        double initial;
        Row (String title, double value, double lo, double hi, double step,
             String suffix, int digits, std::function<void()> changed)
            : unit (suffix), decimals (digits), initial (value)
        {
            setName (title);
            addAndMakeVisible (slider);
            slider.setTitle (title);
            slider.setSliderStyle (Slider::LinearHorizontal);
            slider.setTextBoxStyle (Slider::NoTextBox, false, 0, 0);
            slider.setRange (lo, hi, step);
            slider.setValue (value, dontSendNotification);
            slider.setDoubleClickReturnValue (true, value);
            slider.setColour (Slider::thumbColourId, Colour (0xffdd97ff));
            slider.setColour (Slider::trackColourId, Colour (0xffa98bff));
            slider.setColour (Slider::backgroundColourId, Colour (0xff43375d));
            slider.setScrollWheelEnabled (false);
            slider.setViewportIgnoreDragFlag (true);
            slider.onValueChange = [this, changed] { repaint(); changed(); };
        }
        void resized() override { slider.setBounds (getLocalBounds().withTrimmedLeft (101).withTrimmedRight (69)); }
        void paint (Graphics& g) override
        {
            g.setColour (Colour (0xff332e45));
            g.fillRect (0, getHeight() - 1, getWidth(), 1);
            g.setFont (Font (FontOptions (14, Font::bold)));
            g.setColour (Colour (0xfff6f3ff));
            g.drawText (getName(), 0, 0, 100, getHeight(), Justification::centredLeft);
            g.setColour (Colour (0xffcbb6ff));
            const double v = slider.getValue();
            const auto value = unit == " Hz" && v >= 1000 ? String (v / 1000, v < 10000 ? 2 : 1) + " kHz"
                             : (decimals == 0 ? String (roundToInt (v)) : String (v, decimals)) + unit;
            g.drawFittedText (value, getWidth() - 69, 0, 69, getHeight(), Justification::centredRight, 1);
        }
    };
    OwnedArray<Row> rows;
    Row& add (String name, double value, double lo, double hi, double step, String unit, int digits,
              std::function<void()> changed)
    {
        auto* row = rows.add (new Row (name, value, lo, hi, step, unit, digits, changed));
        addAndMakeVisible (row);
        return *row;
    }
    void reset()
    {
        for (auto* row : rows)
        {
            row->slider.setValue (row->initial, dontSendNotification);
            row->repaint();
        }
    }
    void resized() override
    {
        int y = 0;
        for (auto* row : rows)
        {
            row->setBounds (0, y, getWidth(), rowHeight);
            y += rowHeight;
        }
    }
};

struct DelayControls : EffectControls
{
    using S = dly::Settings;
    struct Param { double S::*field; double factor; Row* row; };
    std::vector<Param> params;

    void setup (std::function<void()> changed)
    {
        const auto d = VocalSettings::delayPreset();
        auto param = [&] (String name, double S::*field, double lo = 0, double hi = 100,
                          String unit = "%", double factor = 100, int digits = 1)
        {
            auto& row = add (name, d.*field * factor, lo, hi, 0, unit, digits, changed);
            params.push_back ({ field, factor, &row });
        };
        param ("Wet", &S::wet);
        param ("Feedback", &S::feedback, 0, 90);
        param ("Tempo", &S::bpm, 55, 240, " BPM", 1, 0);
        params.back().row->slider.setRange (55, 240, 1);
        param ("Free Time", &S::timeMs, 1, 1000, " ms", 1);
        param ("Cutoff", &S::cutoffHz, 20, 20000, " Hz", 1, 0);
        params.back().row->slider.setSkewFactorFromMidPoint (3000);
        param ("Resonance", &S::resonance);
        param ("Tone", &S::tone, -100);
        param ("Offset / Pan", &S::offset, -100);
        param ("Spread", &S::spread);
        param ("Mod Rate", &S::modRateHz, 0, 20, " Hz", 1);
        param ("Mod Time", &S::modTime);
        param ("Mod Cutoff", &S::modCutoff);
        param ("Diffusion", &S::diffusion);
        param ("Diff Spread", &S::diffusionSpread);
        param ("Smoothing", &S::smoothing);
        param ("Drive Limit", &S::distLevelDb, -30, 0, " dB", 1);
        param ("Input", &S::inputLevel);
    }

    void sync (bool synced)
    {
        for (auto& p : params)
        {
            const bool active = p.field == &S::bpm ? synced : p.field != &S::timeMs || ! synced;
            p.row->setEnabled (active);
            p.row->setAlpha (active ? 1.f : 0.4f);
        }
    }

    void load (const S& d)
    {
        for (auto& p : params)
        {
            p.row->slider.setValue (d.*p.field * p.factor, dontSendNotification);
            p.row->repaint();
        }
        sync (d.tempoSync);
    }

    void read (S& d) const
    {
        for (auto& p : params) d.*p.field = p.row->slider.getValue() / p.factor;
    }
};

struct LimiterControls : EffectControls
{
    using S = lim::Settings;
    using Field = double S::*;
    std::vector<std::pair<Field, Row*>> params;
    Row *lookahead = nullptr, *curve = nullptr, *compCurve = nullptr;
    void setup (std::function<void()> changed)
    {
        const VocalSettings main;
        auto param = [&] (String name, Field field, double lo, double hi, String unit, int digits = 1)
        {
            auto& row = add (name, main.limiter.*field, lo, hi, 0, unit, digits, changed);
            params.emplace_back (field, &row);
        };
        param ("Gain", &S::limGainDb, -24, 24, " dB", 3);
        param ("Ceiling", &S::ceilingDb, -30, 12, " dB");
        lookahead = &add ("Lookahead", main.lookaheadMs, 0, lim::Processor::maxLookaheadMs, 0.001, " ms", 3, changed);
        param ("Release", &S::limReleaseMs, 1, 2000, " ms");
        param ("Sustain", &S::limSustainMs, 0, 1000, " ms");
        curve = &add ("Curve", main.limiter.limCurve, 1, 8, 1, "", 0, changed);
        param ("Saturation", &S::satDb, 0, 24, " dB");
        param ("Gate Thresh", &S::gateThreshDb, -80, 0, " dB");
        param ("Gate Gain", &S::gateGain, 0, 1, "", 2);
        param ("Gate Release", &S::gateReleaseMs, 1, 2000, " ms");
        param ("Comp Thresh", &S::compThreshDb, -60, 0, " dB", 3);
        param ("Comp Ratio", &S::compRatio, 1, 30, ":1", 2);
        param ("Comp Knee", &S::compKneeDb, 0, 24, " dB");
        param ("Comp Attack", &S::compAttackMs, 0, 300, " ms");
        param ("Comp Release", &S::compReleaseMs, 1, 2000, " ms");
        param ("Comp Hold", &S::compSustainMs, 0, 1000, " ms", 3);
        compCurve = &add ("Comp Curve", main.limiter.compCurve, 1, 8, 1, "", 0, changed);
        param ("Comp Gain", &S::compGainDb, -24, 24, " dB");
    }
    void read (VocalSettings& s) const
    {
        for (auto [field, row] : params) s.limiter.*field = row->slider.getValue();
        s.lookaheadMs = lookahead->slider.getValue();
        s.limiter.limCurve = roundToInt (curve->slider.getValue());
        s.limiter.compCurve = roundToInt (compCurve->slider.getValue());
    }
};

struct RoomControls : EffectControls
{
    using Field = double rvb::Settings::*;
    struct Param { Field field; double factor; Row* row; };
    std::vector<Param> params;
    void setup (std::function<void()> changed)
    {
        using S = rvb::Settings;
        const auto defaults = Mix::room();
        auto param = [&] (String name, Field field, double lo, double hi, double step, String unit,
                          int digits = 0, double factor = 1.0)
        {
            auto& row = add (name, (defaults.*field) * factor, lo, hi, step, unit, digits, changed);
            params.push_back ({ field, factor, &row });
        };
        param ("Decay", &S::decaySeconds, 0.1, 8, 0.1, " s", 1);
        param (String::fromUTF8 ("Size"), &S::size, 0, 100, 1, "%", 0, 100);
        param ("Pre-Delay", &S::predelayMs, 0, 250, 1, " ms");
        param (String::fromUTF8 ("Diffusion"), &S::diffusion, 0, 100, 1, "%", 0, 100);
        param ("Low Cut", &S::lowCutHz, 20, 800, 5, " Hz");
        param ("High Cut", &S::highCutHz, 1000, 20000, 100, " Hz");
        param ("Damping", &S::dampHz, 500, 20000, 100, " Hz");
        param (String::fromUTF8 ("Mod Depth"), &S::modDepth, 0, 100, 1, "%", 0, 100);
        param ("Mod Rate", &S::modSpeedHz, 0.1, 5, 0.1, " Hz", 1);
        param ("Early Refl.", &S::early, 0, 100, 1, "%", 0, 100);
        param (String::fromUTF8 ("Stereo Width"), &S::separation, 0, 100, 1, "%", 0, 100);
    }
    rvb::Settings settings() const
    {
        auto result = Mix::room();
        // Decimal slider steps can round 2.5 s to 2.5000000000000004.
        // Keep the original value at the preset tick, including after reset.
        for (const auto& p : params)
        {
            const auto v = p.row->slider.getValue();
            if (std::abs (v - p.row->initial) > 0.5 * p.row->slider.getInterval())
                result.*(p.field) = v / p.factor;
        }
        return result;
    }
};

struct TuneControls : EffectControls
{
    void setup (std::function<void()> changed)
    {
        add ("Response", 5, 2.5, 10, 0.5, " ms", 1, changed);
        add ("Consonants", 60, 0, 95, 1, "%", 0, changed);
        add ("Overlap", 50, 25, 100, 1, "%", 0, changed);
    }
    cototune::RapSettings settings() const
    {
        return { rows[0]->slider.getValue(), rows[1]->slider.getValue() / 100, rows[2]->slider.getValue() / 100 };
    }
};

struct CompControls : EffectControls
{
    void setup (std::function<void()> changed)
    {
        const VocalSettings d;
        add ("Threshold", d.threshold, -60, 0, 0.1, " dB", 1, changed);
        add ("Ratio", d.ratio, 1, 30, 0.1, ":1", 1, changed).slider.setSkewFactorFromMidPoint (4);
        add ("Gain", d.gain, -30, 30, 0.1, " dB", 1, changed);
        add ("Attack", d.attack, 0, 400, 0.1, " ms", 1, changed).slider.setSkewFactorFromMidPoint (20);
        add ("Release", d.release, 1, 4000, 1, " ms", 0, changed).slider.setSkewFactorFromMidPoint (200);
    }

    void read (VocalSettings& s) const
    {
        s.threshold = (float) rows[0]->slider.getValue();
        s.ratio = (float) rows[1]->slider.getValue();
        s.gain = (float) rows[2]->slider.getValue();
        s.attack = (float) rows[3]->slider.getValue();
        s.release = (float) rows[4]->slider.getValue();
    }
};

struct EqControls : EffectControls
{
    void setup (std::function<void()> changed)
    {
        add ("Frequency", 1000, 10, 22000, 0, " Hz", 0, changed).slider.setSkewFactorFromMidPoint (630);
        add ("Gain", 0, -18, 18, 0, " dB", 2, changed);
        add ("Q", 1, 0.1, 24, 0, "", 3, changed).slider.setSkewFactorFromMidPoint (1);
        add ("Output", 0, -18, 18, 0.1, " dB", 1, changed);
    }

    void loadBand (const VocalSettings& s, int index)
    {
        const auto& b = s.bands[(size_t) index];
        const auto d = VocalSettings{}.bands[(size_t) index];
        const double values[] { b.freq, b.gain, b.q, s.output };
        const double defaults[] { d.freq, d.gain, d.q, 0 };
        for (int i = 0; i < rows.size(); ++i)
        {
            rows[i]->slider.setValue (values[i], dontSendNotification);
            rows[i]->slider.setDoubleClickReturnValue (true, defaults[i]);
            rows[i]->repaint();
        }
    }
};
}
