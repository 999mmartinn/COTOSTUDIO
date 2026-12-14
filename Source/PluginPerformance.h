#pragma once

#include "Session.h"
#include "SongModel.h"
#include "DelayPlugin.h"
#include "ReverbPlugin.h"

// Tracktion measures elapsed DSP time for each plug-in as a proportion
// of one audio buffer. Parallel tracks mean the percentages need not sum to 100.
class PluginPerformancePanel final : public juce::Component, private juce::Timer
{
public:
    explicit PluginPerformancePanel (collab::Session& owner) : session (&owner)
    {
        setSize (580, 380);
        addAndMakeVisible (suspend);
        suspend.setBounds (10, 4, 380, 28);
        suspend.onClick = [this] { quiet::enabled.store (suspend.getToggleState()); };
        addAndMakeVisible (sort);
        sort.addItem (TRANS ("Highest CPU"), 1);
        sort.addItem (TRANS ("Highest latency"), 2);
        sort.addItem (TRANS ("Track"), 3);
        sort.setSelectedId (1, juce::dontSendNotification);
        sort.setBounds (394, 6, 174, 24);
        sort.onChange = [this] { top = 0; timerCallback(); };
        addAndMakeVisible (previous);
        addAndMakeVisible (next);
        previous.setBounds (440, 346, 35, 25);
        next.setBounds (532, 346, 35, 25);
        previous.onClick = [this] { scroll (-rows); };
        next.onClick = [this] { scroll (rows); };
        timerCallback();
        startTimer (400);
    }

private:
    juce::WeakReference<collab::Session> session;
    juce::ToggleButton suspend { TRANS ("Suspend silent COTO Delay and Reverb") };
    juce::ComboBox sort;
    juce::TextButton previous { "<" }, next { ">" };
    struct Row
    {
        juce::String track, name, status;
        double cpu, latency;
        bool sleeping;
    };
    std::vector<Row> entries;
    static constexpr int rows = 11;
    int top = 0;

    void scroll (int amount)
    {
        top = juce::jlimit (0, std::max (0, ((int) entries.size() - 1) / rows * rows), top + amount);
        previous.setEnabled (top > 0);
        next.setEnabled (top + rows < (int) entries.size());
        repaint();
    }

    void timerCallback() override
    {
        suspend.setToggleState (quiet::enabled.load(), juce::dontSendNotification);
        entries.clear();
        if (auto* edit = session != nullptr ? session->getEdit() : nullptr)
        {
            // Snapshot display values only. Projects and plugins can be replaced
            // between timer ticks by another session participant.
            auto add = [this, edit] (const juce::String& track, te::Plugin* p)
            {
                if (p == nullptr) return;
                const auto* delay = dynamic_cast<DelayPlugin*> (p);
                const auto* reverb = dynamic_cast<ReverbPlugin*> (p);
                const bool idle = (delay && delay->sleeping()) || (reverb && reverb->sleeping());
                auto* ext = dynamic_cast<te::ExternalPlugin*> (p);
                const bool missing = ext && ! ext->getAudioPluginInstance();
                auto status = missing ? (edit->shouldLoadPlugins() ? TRANS ("not installed here") : TRANS ("disabled in safe mode"))
                            : ! p->isEnabled() || ! p->isProcessingEnabled() ? TRANS ("bypassed")
                            : idle ? TRANS ("Suspended") : juce::String();
                entries.push_back ({ track, p->getName(), status,
                    p->shouldMeasureCpuUsage() && ! missing ? 100.0 * p->getCpuUsage() : -1.0,
                    missing ? -1.0 : 1000.0 * p->getLatencySeconds(), idle });
            };
            for (auto* t : song::getChannels (*edit))
            {
                add (t->getName(), song::getInstrument (*t));
                for (auto* p : song::getEffects (*t))
                    add (t->getName(), p);
            }
            int insert = 0;
            for (auto* t : song::getInserts (*edit))
            {
                const auto label = juce::String (++insert) + " " + t->getName();
                for (auto* p : song::getInsertEffects (*t))
                    add (label, p);
            }
            for (auto* p : song::getMasterEffects (*edit))
                add (TRANS ("Master"), p);
        }
        const int order = sort.getSelectedId();
        if (order != 3)
            std::stable_sort (entries.begin(), entries.end(), [order] (const Row& a, const Row& b)
            {
                return order == 2 ? a.latency > b.latency : a.cpu > b.cpu;
            });
        scroll (0);
    }

    void paint (juce::Graphics& g) override
    {
        using namespace theme::colours;
        g.fillAll (panel);
        g.setFont (theme::ui (13.0f));
        auto line = [&g] (int y, const juce::String& track, const juce::String& name, const juce::String& cpu,
                          const juce::String& latency, const juce::String& status, bool sleeping)
        {
            g.setColour (dim);
            g.drawText (track, 12, y, 117, 24, juce::Justification::centredLeft);
            g.setColour (text);
            g.drawText (name, 136, y, 141, 24, juce::Justification::centredLeft);
            g.drawText (cpu, 281, y, 68, 24, juce::Justification::centredRight);
            g.drawText (latency, 355, y, 86, 24, juce::Justification::centredRight);
            g.setColour (sleeping ? mint : dim);
            g.drawFittedText (status, 452, y, 117, 24, juce::Justification::centredLeft, 2);
        };
        line (34, TRANS ("Track"), TRANS ("Plugin"), "CPU", TRANS ("Latency"), TRANS ("State"), false);
        if (entries.empty())
            g.drawText (TRANS ("No plugins"), getLocalBounds(), juce::Justification::centred);
        for (int i = 0; i < rows && i + top < (int) entries.size(); ++i)
        {
            const auto& row = entries[(size_t) (i + top)];
            const int y = 60 + i * 25;
            g.setColour (i % 2 == 0 ? well : wellAlt);
            g.fillRoundedRectangle (8.0f, (float) y, 564.0f, 24.0f, 4.0f);
            g.setColour (row.cpu > 50.0 ? redSoft : mint.withAlpha (0.25f));
            g.fillRect (281, y + 21, juce::roundToInt (0.68 * std::max (0.0, row.cpu)), 2);
            line (y, row.track, row.name, row.cpu < 0 ? "-" : juce::String (row.cpu, 2) + "%",
                  row.latency < 0 ? "-" : juce::String (row.latency, 2) + " ms", row.status, row.sleeping);
        }
        g.setColour (dim);
        g.setFont (theme::ui (12.0f));
        g.drawFittedText (TRANS ("CPU shows time per audio buffer on this computer."), 12, 340, 418, 34,
                          juce::Justification::centredLeft, 2);
        g.drawText (juce::String (1 + top / rows) + "/" + juce::String (std::max (1, ((int) entries.size() + rows - 1) / rows)),
                    476, 346, 55, 25, juce::Justification::centred);
    }
};
