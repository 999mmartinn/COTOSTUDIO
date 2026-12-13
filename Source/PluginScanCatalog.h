#pragma once

#include "PluginScanProcess.h"
#include <map>

namespace pluginscan
{
bool usesWine (const juce::File& module);
/** The Wine prefix a Windows module is installed in (the closest folder above its real
    binary that has dosdevices), or ~/.wine when it is outside any prefix, as yabridge
    decides. Empty for native modules or when no such prefix exists. */
juce::File installedWinePrefix (const juce::File& module);

struct ScanEnvironment
{
    explicit ScanEnvironment (const juce::File& settings);
    juce::String stamp;
};

struct Candidate
{
    juce::File module, binary;
    juce::String format, architecture, key, fingerprint;

    Candidate (const juce::File&, juce::String format, const juce::File& settings);
    Candidate (const juce::File&, juce::String format, const ScanEnvironment&);
};

struct Entry
{
    juce::String fingerprint, binary, architecture, duplicateOf;
    Outcome outcome;
    juce::String playback, editor, state;
    juce::String playbackTestedAt, editorTestedAt, stateTestedAt;
    juce::String testedAt;
};

struct Row
{
    juce::String key, path, format;
    Entry entry;
    juce::StringArray manufacturers;
    juce::String manufacturerSource;
};

struct Assessment
{
    juce::String key, fingerprint;
    juce::String Entry::* field;
    juce::String Entry::* timestamp;
    juce::String value;
};

class Catalog
{
public:
    explicit Catalog (const juce::File& settings);
    const Entry* find (const Candidate&) const;
    juce::Array<juce::PluginDescription> descriptions() const;
    juce::Result store (const Candidate&, Outcome);
    juce::Result assess (const Assessment&);
    /** Keeps an entry's result for a candidate whose plug-in did not change (only the scan
        setup did): takes its new fingerprint, saved with the next store() or saveNow(). */
    void adopt (const Candidate&);
    juce::Result saveNow() const { return save(); }
    /** Whether the plug-in's own files (its real binary, and the bundle's module info) were
        last modified before the entry's scan. A bridge's own files are not looked at: they
        are rewritten whenever the bridges are synced. */
    static bool unchangedSince (const Candidate&, const Entry&);
    const std::map<juce::String, Entry>& all() const { return entries; }
    const juce::Result& health() const { return readStatus; }

private:
    juce::Result save() const;

    juce::File file;
    juce::Result readStatus { juce::Result::ok() };
    std::map<juce::String, Entry> entries;
};

std::vector<Row> inventoryRows (const Catalog&);
juce::Result exportInventory (const std::vector<Row>&, const juce::File& settings, const juce::File& destination);
}
