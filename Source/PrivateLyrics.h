#pragma once
#include "AppData.h"
#include "SongModel.h"

// A local notebook, outside Edit, project assets, clipboard operations and network messages.
// A section is just a heading in plain text, so the complete draft can be pasted or copied.
class PrivateLyrics final : public juce::Component, private juce::Timer
{
public:
    PrivateLyrics()
    {
        title.setText (TRANS ("My lyrics") + juce::String::fromUTF8 ("  ·  ") + TRANS ("Local only"), juce::dontSendNotification);
        addAndMakeVisible (title);
        close.setButtonText (juce::String::charToString (0x00d7));
        close.onClick = [this] { if (onClose) onClose(); };
        addAndMakeVisible (close);
        sections.setTextWhenNothingSelected (TRANS ("Jump to section"));
        sections.onChange = [this]
        {
            int i = sections.getSelectedId() - 1;
            if (juce::isPositiveAndBelow (i, positions.size()))
            {
                text.grabKeyboardFocus();
                text.setCaretPosition (positions[i]);
                text.scrollEditorToPositionCaret (0, 12);
            }
            sections.setSelectedId (0, juce::dontSendNotification);
        };
        addAndMakeVisible (sections);
        add.setButtonText (TRANS ("+ Section"));
        add.onClick = [this]
        {
            text.grabKeyboardFocus();
            text.setCaretPosition (text.getTotalNumChars());
            const auto heading = TRANS ("Verse");
            text.insertTextAtCaret ((text.isEmpty() ? juce::String() : juce::String ("\n\n")) + "[" + heading + "]\n");
            auto end = text.getTotalNumChars() - 2;
            text.setHighlightedRegion ({ end - heading.length(), end });
        };
        addAndMakeVisible (add);
        size.setButtonText ("Aa");
        size.onClick = [this] { large = ! large; setFontSize(); };
        addAndMakeVisible (size);
        text.setMultiLine (true, true);
        text.setReturnKeyStartsNewLine (true);
        text.setIndents (10, 10);
        text.setTextToShowWhenEmpty ("[" + TRANS ("Verse") + "]\n" + TRANS (juce::String::fromUTF8 ("Write here…")), juce::Colours::grey);
        text.onTextChange = [this]
        {
            status.setText (TRANS (juce::String::fromUTF8 ("Saving…")), juce::dontSendNotification);
            startTimer (450);
        };
        addAndMakeVisible (text);
        setFontSize();
        addAndMakeVisible (status);
    }
    ~PrivateLyrics() override { flush(); }

    // A template instance has a fresh local key. Remote sessions with no local
    // file can reconnect via their pattern family. Saved projects use their path.
    static juce::File location (te::Edit& edit, const juce::File& songFile, juce::String draft = {})
    {
        auto patterns = song::getPatterns (edit);
        auto key = songFile == juce::File() ? draft : songFile.getFullPathName();
        if (key.isEmpty() && ! patterns.isEmpty()) key = patterns.getFirst()[song::ids::sid].toString();
        if (key.isEmpty()) key = edit.state[te::IDs::projectID].toString();
        if (key.isEmpty()) return {};
        return appdata::settingsFolder().getChildFile ("Lyrics")
               .getChildFile (juce::SHA256 (key.toRawUTF8(), key.getNumBytesAsUTF8()).toHexString() + ".txt");
    }

    static bool saveCopy (const juce::File& next, const juce::String& contents)
    {
        if (next == juce::File()) return false;
        if (next.existsAsFile() && next.loadFileAsString() != contents
            && ! next.copyFileTo (next.getNonexistentSibling())) return false;
        return next.getParentDirectory().createDirectory().wasOk()
               && next.replaceWithText (contents, false, false, "\n");
    }

    bool belongsTo (te::Edit& edit) const { return owner == edit.state; }

    bool open (te::Edit& edit, const juce::File& path, bool saveAs = false, juce::String draft = {})
    {
        auto next = location (edit, path, draft);
        if (next == file && file != juce::File()) { owner = edit.state; return true; }
        if (! flush() || next == juce::File()) return false;
        if (saveAs && ! saveCopy (next, text.getText())) return false;
        owner = edit.state;
        file = next;
        text.setText (file.loadFileAsString(), false);
        savedText = text.getText();
        text.setCaretPosition (0);
        index();
        status.setText (TRANS ("Local only"), juce::dontSendNotification);
        return true;
    }

    bool flush()
    {
        // The text changes synchronously, but onTextChange may still be queued
        // when we switch songs or quit during this message-loop turn.
        const auto current = text.getText();
        const bool ok = current == savedText || (file != juce::File() && file.getParentDirectory().createDirectory().wasOk()
                                                && file.replaceWithText (current, false, false, "\n"));
        if (ok)
            savedText = current;
        status.setText (ok ? TRANS ("Saved on this computer") : TRANS ("Cannot save lyrics. Copy your text."), juce::dontSendNotification);
        return ok;
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (6);
        auto row = r.removeFromTop (30);
        close.setBounds (row.removeFromRight (30));
        size.setBounds (row.removeFromRight (38).reduced (2, 0));
        title.setBounds (row);
        row = r.removeFromTop (42).reduced (0, 5);
        add.setBounds (row.removeFromRight (90));
        sections.setBounds (row.withTrimmedRight (5));
        status.setBounds (r.removeFromBottom (28));
        text.setBounds (r);
    }
    std::function<void()> onClose;
private:
    void timerCallback() override { stopTimer(); index(); flush(); }
    void setFontSize()
    {
        auto font = juce::Font (juce::FontOptions (large ? 24.0f : 17.0f));
        text.setFont (font);
        text.applyFontToAllText (font);
    }
    void index()
    {
        sections.clear (juce::dontSendNotification);
        positions.clear();
        int at = 0;
        for (auto line : juce::StringArray::fromLines (text.getText()))
        {
            auto h = line.trim();
            if (h.startsWithChar ('[') && h.endsWithChar (']') && h.length() > 2)
            {
                positions.add (at);
                sections.addItem (h.substring (1, h.length() - 1), positions.size());
            }
            at += line.length() + 1;
        }
    }

    juce::ValueTree owner;
    juce::File file;
    juce::Array<int> positions;
    juce::Label title, status;
    juce::TextEditor text;
    juce::ComboBox sections;
    juce::TextButton add, close, size;
    juce::String savedText;
    bool large = false;
};
