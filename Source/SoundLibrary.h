#pragma once

#include <juce_core/juce_core.h>
#include <map>

// Local metadata only. Never put a browser path or a collection in a song.
namespace soundlibrary
{
struct Tags
{
    double bpm = 0.0;
    juce::String key;

    double interpretedBpm (int mode) const { return bpm * (mode == 3 ? 0.5 : mode == 4 ? 2.0 : 1.0); }

    juce::String label() const
    {
        return (bpm > 0.0 ? juce::String (bpm, 1).trimCharactersAtEnd ("0").trimCharactersAtEnd (".") : "?")
               + " BPM  " + (key.isEmpty() ? "?" : key);
    }

    bool matches (double low, double high, const juce::String& filter) const
    {
        if ((low > 0.0 || high > 0.0) && (bpm <= 0.0 || bpm < low || (high > 0.0 && bpm > high)))
            return false;
        return filter.isEmpty() || key.equalsIgnoreCase (filter) || key.startsWithIgnoreCase (filter + " ");
    }
};

struct Entry
{
    Tags correction;
    bool favourite = false;
    juce::StringArray collections;

    Tags apply (Tags t) const
    {
        if (correction.bpm > 0.0) t.bpm = correction.bpm;
        if (correction.key.isNotEmpty()) t.key = correction.key;
        return t;
    }

    bool empty() const
    {
        return ! favourite && collections.isEmpty() && correction.bpm == 0.0 && correction.key.isEmpty();
    }
};

struct Library
{
    std::map<juce::String, Entry> entries;

    Entry lookup (const juce::File& file) const
    {
        auto it = entries.find (file.getFullPathName());
        return it == entries.end() ? Entry() : it->second;
    }

    juce::String save() const
    {
        juce::XmlElement root ("LOCAL_SOUNDS");
        for (auto& [path, entry] : entries)
        {
            if (entry.empty())
                continue;
            auto* item = root.createNewChildElement ("SOUND");
            item->setAttribute ("file", path);
            item->setAttribute ("star", entry.favourite);
            item->setAttribute ("bpm", entry.correction.bpm);
            item->setAttribute ("key", entry.correction.key);
            for (auto& name : entry.collections)
                item->createNewChildElement ("GROUP")->setAttribute ("name", name);
        }
        return root.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    }

    void load (const juce::String& data)
    {
        entries.clear();
        if (auto root = juce::parseXML (data); root && root->hasTagName ("LOCAL_SOUNDS"))
            for (auto* item : root->getChildWithTagNameIterator ("SOUND"))
            {
                auto path = item->getStringAttribute ("file");
                if (! juce::File::isAbsolutePath (path))
                    continue;
                auto& entry = entries[path];
                entry.favourite = item->getBoolAttribute ("star");
                entry.correction = { item->getDoubleAttribute ("bpm"), item->getStringAttribute ("key") };
                for (auto* group : item->getChildWithTagNameIterator ("GROUP"))
                    entry.collections.addIfNotAlreadyThere (group->getStringAttribute ("name"));
            }
    }

    // Only rebase the root explicitly selected by the user. Protect existing corrections.
    bool relocate (const juce::File& from, const juce::File& to, bool folder)
    {
        auto updated = entries;
        for (auto& [path, entry] : entries)
        {
            const juce::File old (path);
            if (entry.empty() || (folder ? ! old.isAChildOf (from) : old != from))
                continue;
            const auto target = (folder ? to.getChildFile (old.getRelativePathFrom (from)) : to).getFullPathName();
            if (entries.count (target) != 0 && ! entries.at (target).empty())
                return false;
            updated.erase (path);
            updated[target] = entry;
        }
        entries.swap (updated);
        return true;
    }
};

class Cache;
}
