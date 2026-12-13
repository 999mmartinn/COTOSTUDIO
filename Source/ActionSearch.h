#pragma once
#include "Theme.h"

// Commands own stable IDs, never pointers to a track or clip.
class ActionSearch final : public juce::Component, private juce::ListBoxModel
{
public:
    using Run = std::function<void()>;
    void add (juce::String label, juce::String keywords, Run run, juce::String hint = {},
              juce::String requirement = {}, juce::Colour colour = {})
    {
        entries.push_back ({ label, keywords, hint, requirement, std::move (run), colour });
    }

    ActionSearch()
    {
        addAndMakeVisible (input);
        addAndMakeVisible (list);
        list.setModel (this);
        list.setRowHeight (40);
        list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
        input.setTextToShowWhenEmpty (TRANS ("Search actions..."), theme::colours::muted);
        input.onTextChange = [this] { filter(); };
        input.onReturnKey = [this] { finish (list.getSelectedRow()); };
        input.onEscapeKey = [this] { finish (-1); };
        input.addKeyListener (&keys);
    }
    ~ActionSearch() override { input.removeKeyListener (&keys); list.setModel (nullptr); }

    void open (juce::Component& parent, juce::Rectangle<int> anchor)
    {
        previous = getCurrentlyFocusedComponent();
        setSize (juce::jmin (490, parent.getWidth() - 48), juce::jmin (362, parent.getHeight() - 90));
        filter();
        auto& box = juce::CallOutBox::launchAsynchronously (std::unique_ptr<ActionSearch> (this), anchor, &parent);
        box.setDismissalMouseClicksAreAlwaysConsumed (true);
        input.grabKeyboardFocus();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        input.setBounds (r.removeFromTop (30));
        list.setBounds (r.withTrimmedTop (6));
    }

private:
    struct Entry { juce::String label, keywords, hint, requirement; Run run; juce::Colour colour; };
    std::vector<Entry> entries;
    juce::Array<int> visibleRows;
    juce::TextEditor input;
    juce::ListBox list;
    juce::Component::SafePointer<juce::Component> previous;
    struct Keys : juce::KeyListener
    {
        ActionSearch& owner;
        explicit Keys (ActionSearch& o) : owner (o) {}
        bool keyPressed (const juce::KeyPress& k, juce::Component*) override
        {
            if (k != juce::KeyPress::downKey && k != juce::KeyPress::upKey)
                return false;
            auto& box = owner.list;
            if (owner.getNumRows() > 0)
                box.selectRow (juce::jlimit (0, owner.getNumRows() - 1, box.getSelectedRow() + (k == juce::KeyPress::upKey ? -1 : 1)));
            return true;
        }
    } keys { *this };

    void filter()
    {
        visibleRows.clear();
        auto words = juce::StringArray::fromTokens (input.getText(), " ", "");
        for (int i = 0; i < (int) entries.size(); ++i)
        {
            auto text = entries[i].label + " " + entries[i].keywords;
            if (std::all_of (words.begin(), words.end(), [&] (const auto& word) { return text.containsIgnoreCase (word); }))
                visibleRows.add (i);
        }
        list.updateContent();
        list.deselectAllRows();
        if (! visibleRows.isEmpty())
            list.selectRow (0);
        list.repaint();
    }
    int getNumRows() override { return visibleRows.size(); }
    void paintListBoxItem (int i, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (! juce::isPositiveAndBelow (i, getNumRows())) return;
        auto& e = entries[visibleRows[i]];
        if (selected) g.fillAll (theme::colours::accent.withAlpha (0.18f));
        g.setColour (e.colour.isTransparent() ? theme::colours::accent : e.colour);
        g.fillRect (2, 5, 3, h - 10);
        g.setColour (e.requirement.isEmpty() ? theme::colours::text : theme::colours::muted);
        g.setFont (theme::ui (14.0f));
        g.drawText (e.label, 14, 1, w - 20, 21, juce::Justification::centredLeft);
        g.setFont (theme::ui (11.5f));
        g.setColour (theme::colours::muted);
        g.drawText (e.requirement.isEmpty() ? e.hint : e.requirement, 14, 21, w - 20, 16, juce::Justification::centredLeft);
    }
    void listBoxItemClicked (int i, const juce::MouseEvent&) override { finish (i); }
    void returnKeyPressed (int i) override { finish (i); }
    void finish (int i)
    {
        Run run;
        if (juce::isPositiveAndBelow (i, getNumRows()))
        {
            auto& e = entries[visibleRows[i]];
            if (e.requirement.isNotEmpty()) return;
            run = e.run;
        }
        else if (i >= 0) return;
        if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
        {
            box->dismiss();
            juce::MessageManager::callAsync ([focus = previous, run]
            {
                if (focus != nullptr && focus->isShowing()) focus->grabKeyboardFocus();
                if (run) run();
            });
        }
    }
};
