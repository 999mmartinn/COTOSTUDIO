#pragma once

#include <JuceHeader.h>
#include <atomic>

namespace pluginscan
{
struct Outcome
{
    juce::String status, reason, log;
    int exitCode = -1;
    int elapsedMs = 0;
    juce::Array<juce::PluginDescription> types;
};

bool runWorker (const juce::StringArray& args, int& exitCode);
Outcome scanModule (const juce::File& module, const juce::String& format,
                    const juce::File& settings, bool slow, const std::atomic<bool>& cancel, int scanSeconds = 30);
}
