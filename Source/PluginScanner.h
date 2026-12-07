#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include "PluginScanCatalog.h"
#include <optional>

namespace pluginscan
{
struct Request
{
    juce::FileSearchPath vst2, vst3;
    juce::Array<juce::File> files;
    juce::String format;
    bool discover = false, force = false, slow = false, allow32 = false;
    std::optional<Assessment> assessment;
};

struct Row
{
    juce::String key, path, format;
    Entry entry;
};

struct Progress
{
    juce::String current, error;
    int total = 0, valid = 0, failed = 0, excluded = 0;
    bool finished = true;
    uint64_t inventoryRevision = 0;
    std::vector<Row> rows;
};

class Scanner final : private juce::Thread
{
public:
    using Completion = std::function<void (bool completed)>;

    Scanner (tracktion::PluginManager&, juce::File settings, std::function<bool()> allowed);
    ~Scanner() override;

    bool start (Request, Completion = {});
    void cancel();
    Progress progress() const;

private:
    void run() override;
    void publishOutcome (juce::String key, juce::String status, juce::Array<juce::PluginDescription>);

    tracktion::PluginManager& manager;
    const juce::File settings;
    const std::function<bool()> isAllowed;
    Request request;
    Completion completion;
    mutable std::mutex mutex;
    Progress display;
    std::atomic<bool> cancelled { false };
    std::shared_ptr<int> lifetime = std::make_shared<int> (0);
};

bool runScanTests (const juce::StringArray&, int& exitCode);
std::vector<Candidate> discoverCandidates (const Request&, const juce::File& settings, const std::atomic<bool>& cancel);
void restorePluginCatalog (tracktion::PluginManager&, const juce::File& settings);
juce::DialogWindow* createPanel (Scanner&, juce::PropertiesFile&, juce::Component* owner);
}
