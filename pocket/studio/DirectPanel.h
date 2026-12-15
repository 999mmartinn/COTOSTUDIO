#pragma once
#include "Direct.h"

namespace pocket::direct
{
class Panel final : public Component, private Timer
{
public:
    Panel (bool desktop, bool upload, File location, std::shared_ptr<PocketProject> version = {})
        : server (desktop), sending (upload), path (location), source (std::move (version))
    {
        addAndMakeVisible (cancel);
        addAndMakeVisible (action);
        addChildComponent (addressBox);
        action.setColour (TextButton::buttonColourId, Colour (0xffb49aff));
        action.setColour (TextButton::textColourOffId, Colour (0xff150f24));
        cancel.onClick = [this] { close(); };
        action.onClick = [this]
        {
            if (view.done)
            {
               #if JUCE_LINUX
                if (server && view.received.isDirectory()) view.received.revealToUser();
               #endif
                return;
            }
            if (! started) { begin(); return; }
            if (view.code.isNotEmpty())
            {
                job.approved = true;
                action.setVisible (false);
                repaint();
            }
        };
        if (server) begin();
        else
        {
            addressBox.setInputRestrictions (15, "0123456789.");
            addressBox.setTextToShowWhenEmpty ("100.x.x.x", Colour (0xffa69cb9));
            addressBox.setJustification (Justification::centred);
            addressBox.setVisible (true);
            addressBox.onTextChange = [this]
            {
                in_addr parsed {};
                action.setEnabled (address (addressBox.getText(), parsed));
            };
            action.setEnabled (false);
            addressBox.onReturnKey = [this] { if (action.isEnabled()) begin(); };
        }
    }

    ~Panel() override
    {
        stopTimer();
        job.stop = true;
        if (worker.joinable()) worker.join();
    }
    void close()
    {
        if (started && ! job.snapshot().done)
        {
            job.stop = true;
            action.setVisible (false);
            cancel.setEnabled (false);
            cancel.setButtonText ("Cancelling...");
            return;
        }
        if (worker.joinable()) worker.join();
        source.reset();
        setVisible (false);
        if (dismiss) dismiss();
    }
    std::function<void()> dismiss;

    void resized() override
    {
        const int width = jmin (320, getWidth() - 36), x = (getWidth() - width) / 2;
        addressBox.setBounds (x, 104, width, 45);
        const int y = started ? getHeight() - 68 : jmin (165, getHeight() - 60);
        action.setBounds (x, y, width * 3 / 5 - 4, 48);
        cancel.setBounds (x + width * 3 / 5 + 4, y, width * 2 / 5 - 4, 48);
    }

    void paint (Graphics& g) override
    {
        g.fillAll (Colour (0xff15111f));
        auto line = [&] (String s, int y, int h, float size, uint32 colour, int lines)
        {
            g.setColour (Colour (colour));
            g.setFont (Font (FontOptions (size)));
            g.drawFittedText (s, 12, y, getWidth() - 24, h, Justification::centred, lines);
        };
        line (server ? (sending ? "Send to Pocket" : "Receive from Pocket")
                     : (sending ? "Send to CotoStudio" : "Receive from CotoStudio"), 12, 38, 21, 0xfff6f3ff, 1);
        if (! started)
        {
            line ("Enter the PC's Tailscale address", 52, 48, 16, 0xffd7ccef, 2);
            line (sending ? "Saves a new version first." : "Adds a copy to Projects.", 223, 40, 15, 0xffb1a6c8, 2);
            return;
        }
        if (! server && ! view.done && getHeight() > 385)
            line ("Keep Pocket open during transfer.", 53, 38, 14, 0xffb1a6c8, 2);
        const int mid = getHeight() / 2;
        line (view.message, mid - 86, 78, 17, 0xffe6def9, 3);
        if (view.code.isNotEmpty())
        {
            line (view.code, mid - 6, 42, 28, 0xffb49aff, 1);
            line (job.approved ? "Waiting for confirmation..." : "Confirm only if both codes match.",
                  mid + 36, 34, 14, 0xffd7ccef, 2);
        }
        else if (progress >= 0)
        {
            line (String (progress) + "%", mid, 38, 24, 0xffb49aff, 1);
            g.fillRoundedRectangle (24.f, (float) mid + 45, (getWidth() - 48.f) * progress / 100.f, 5.f, 2.f);
        }
        else if (view.received != File())
            line (view.received.getFileName(), mid, 58, 15, 0xffb49aff, 3);
    }

private:
    Job job;
    Job::State view;
    std::thread worker;
    const bool server, sending;
    const File path;
    std::shared_ptr<PocketProject> source;
    bool started = false;
    int progress = -1;
    TextEditor addressBox;
    TextButton action { "Connect" }, cancel { "Cancel" };

    void begin()
    {
        if (started) return;
        started = true;
        const auto host = addressBox.getText();
        addressBox.setVisible (false);
        action.setVisible (false);
        action.setButtonText ("Codes match");
        resized();
        worker = std::thread ([this, host]
        {
            File location = path, received;
            Result result = Result::ok();
            if (source)
            {
                job.show ("Saving a new version...");
                result = source->save (path, location);
                source.reset();
            }
            if (result.wasOk()) result = job.stop ? Result::fail ("Cancelled")
                                                  : job.run (server, sending, location, host, received);
            String message = result.getErrorMessage();
            if (result.wasOk()) message = sending ? "Copy verified on the other device."
                : server ? "Verified. Use Import or Return with this folder." : "Verified. Open from Projects.";
            if (job.stop && result.failed() && received == File()) message = "Cancelled. Check destination before retrying.";
            std::lock_guard guard (job.lock);
            job.state = { message, {}, received, true };
        });
        startTimerHz (8);
    }

    void timerCallback() override
    {
        view = job.snapshot();
        progress = view.done ? -1 : job.percent.load();
        if (view.done)
        {
            stopTimer();
            cancel.setEnabled (true);
            cancel.setButtonText ("Done");
            action.setButtonText ("Show folder");
            action.setVisible (server && view.received != File());
        }
        else action.setVisible (! job.stop && ! job.approved && view.code.isNotEmpty());
        repaint();
    }
};
}
