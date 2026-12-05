#pragma once

#include <JuceHeader.h>

namespace recovery
{
    // Session and operation metadata belong to the message thread.
    void start();
    /** Removes staged *.tmp files older than the limit and, on Linux, lock files without a marker. */
    void sweepAbandonedFiles (const juce::File& directory, juce::RelativeTime minimumTemporaryAge);
    void beginShutdown();
    void finish();
    void setProject (const juce::String& title, const juce::File& original,
                     const juce::File& backups, const juce::File& checkpoints, const juce::File& recordings);
    void noteScannerOpened();
    bool hasPending();
    void showPending (juce::Component& owner, std::function<void (const juce::File&)> openSafely);

    class Operation
    {
    public:
        explicit Operation (const char* action, const juce::PluginDescription* = nullptr,
                            const juce::File& projectBeingOpened = {});
        ~Operation();
        void complete (bool success = true);

    private:
        juce::var previous;
        juce::var entry;
        bool active = false;
        JUCE_DECLARE_NON_COPYABLE (Operation)
    };
}
