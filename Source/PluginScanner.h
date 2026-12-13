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
    /** Only plug-ins that are new, or whose own files changed since they were last scanned:
        the others keep their result even when the scan setup (Wine, yabridge, the bridges)
        changed, which made "Scan changes" scan everything again. */
    bool onlyNew = false;
    std::optional<Assessment> assessment;
};

struct ScanCounts
{
    int total = 0, valid = 0, failed = 0, excluded = 0, reused = 0;
};

struct InventoryView
{
    ScanCounts counts;
    std::vector<Row> rows;
};

struct Progress
{
    juce::String current, error;
    ScanCounts scan;
    bool finished = true, hasScan = false;
    std::shared_ptr<const InventoryView> inventory = std::make_shared<InventoryView>();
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
    juce::Result exportTo (const juce::File&) const;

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
