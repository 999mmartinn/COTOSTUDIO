#include "PluginScanCatalog.h"

#include <filesystem>
#include <sys/stat.h>

namespace pluginscan
{
namespace
{
juce::File canonical (const juce::File& file)
{
    std::error_code error;
    const auto resolved = std::filesystem::canonical (file.getFullPathName().toStdString(), error);
    return error ? file : juce::File (resolved.string());
}

juce::String metadata (const juce::File& file)
{
    struct stat s {};
    if (stat (file.getFullPathName().toRawUTF8(), &s) != 0)
        return "missing";
    juce::String stamp;
    stamp << static_cast<juce::int64> (s.st_dev) << ":" << static_cast<juce::int64> (s.st_ino)
          << ":" << static_cast<juce::int64> (s.st_size) << ":"
          << static_cast<juce::int64> (s.st_mtim.tv_sec) << ":" << static_cast<juce::int64> (s.st_mtim.tv_nsec)
          << ":" << static_cast<juce::int64> (s.st_ctim.tv_sec) << ":" << static_cast<juce::int64> (s.st_ctim.tv_nsec);
    return stamp;
}

juce::String architectureOf (const juce::File& binary)
{
    juce::FileInputStream in (binary);
    if (! in.openedOk())
        return "unknown";

    const auto magic = static_cast<unsigned int> (in.readInt());
    if ((magic & 0xffffu) == 0x5a4du && in.setPosition (0x3c))
    {
        const auto header = in.readInt();
        if (header >= 64 && header < in.getTotalLength() - 6 && in.setPosition (header) && in.readInt() == 0x4550)
            switch (in.readShort())
            {
                case 0x14c: return "x86";
                case static_cast<short> (0x8664): return "x86-64";
                case static_cast<short> (0xaa64): return "arm64";
                default: break;
            }
    }
    else if (magic == 0x464c457fu && in.setPosition (18))
    {
        switch (in.readShort())
        {
            case 3: return "x86";
            case 62: return "x86-64";
            case 183: return "arm64";
            default: break;
        }
    }

    return "unknown";
}

juce::File binaryFor (const juce::File& module)
{
    if (! module.isDirectory())
    {
        const auto dll = module.withFileExtension ("dll");
        return canonical (dll.existsAsFile() ? dll : module);
    }

    const auto contents = module.getChildFile ("Contents");
    const auto name = module.getFileNameWithoutExtension();
    for (const auto* platform : { "x86_64-win", "x86-win", "arm64-win" })
    {
        const auto pe = contents.getChildFile (platform).getChildFile (name + ".vst3");
        if (pe.existsAsFile())
            return canonical (pe);
    }

    for (const auto* platform : { "x86_64-linux", "i386-linux", "aarch64-linux" })
    {
        const auto elf = contents.getChildFile (platform).getChildFile (name + ".so");
        if (elf.existsAsFile())
            return canonical (elf);
    }

    return module;
}

bool sameClasses (const juce::Array<juce::PluginDescription>& left,
                  const juce::Array<juce::PluginDescription>& right)
{
    if (left.isEmpty() || left.size() != right.size())
        return false;

    for (const auto& a : left)
    {
        const auto matches = [&] (const juce::PluginDescription& b)
        {
            return a.pluginFormatName == b.pluginFormatName && a.uniqueId == b.uniqueId
                && a.deprecatedUid == b.deprecatedUid && a.name == b.name && a.version == b.version
                && a.manufacturerName == b.manufacturerName && a.numInputChannels == b.numInputChannels
                && a.numOutputChannels == b.numOutputChannels;
        };
        if (std::none_of (right.begin(), right.end(), matches))
            return false;
    }
    return true;
}
}

Candidate::Candidate (const juce::File& path, juce::String kind, const juce::File& settings)
    : module (path), binary (binaryFor (path)), format (std::move (kind)), architecture (architectureOf (binary)),
      key (format + "|" + path.getFullPathName())
{
    juce::String stamp;
    stamp << "v1|" << canonical (path).getFullPathName() << "|" << metadata (path)
          << "|" << binary.getFullPathName() << "|" << metadata (binary);
    if (path.isDirectory())
    {
        const auto contents = path.getChildFile ("Contents");
        stamp << "|" << metadata (contents.getChildFile ("Resources/moduleinfo.json"));
        for (const auto* platform : { "x86_64-linux", "i386-linux", "aarch64-linux" })
            stamp << "|" << metadata (contents.getChildFile (juce::String (platform) + "/"
                                                               + path.getFileNameWithoutExtension() + ".so"));
    }

    const auto wine = juce::SystemStats::getEnvironmentVariable ("WINELOADER", "/usr/bin/wine");
    if (juce::File::isAbsolutePath (wine))
        stamp << "|" << wine << "|" << metadata (juce::File (wine));
    const auto bridge = juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                                   .getChildFile (".local/share/yabridge");
    stamp << "|" << metadata (bridge.getChildFile ("yabridge-host.exe.so"))
          << "|" << metadata (bridge.getChildFile ("yabridge-host-32.exe.so"))
          << "|" << settings.getChildFile ("PluginScanWine").getFullPathName()
          << "|" << metadata (settings.getChildFile ("PluginScanEnvironment"));
    fingerprint = juce::SHA256 (stamp.toRawUTF8(), stamp.getNumBytesAsUTF8()).toHexString();
}

Catalog::Catalog (const juce::File& settings) : file (settings.getChildFile ("PluginScanInventory.xml"))
{
    if (! file.exists())
    {
        const auto addLegacy = [this, &settings] (const juce::String& path)
        {
            if (! juce::File::isAbsolutePath (path))
                return;
            const juce::File module (path);
            const auto format = module.hasFileExtension ("vst3") ? "VST3" : "VST";
            const Candidate candidate (module, format, settings);
            Entry entry;
            entry.binary = candidate.binary.getFullPathName();
            entry.architecture = candidate.architecture;
            entry.outcome.status = "previous failure";
            entry.outcome.reason = "Previous scan marker. Cause not recorded.";
            entries.emplace (candidate.key, std::move (entry));
        };

        for (const auto& path : juce::StringArray::fromLines (settings.getChildFile ("PluginScanCrashes.txt").loadFileAsString()))
            addLegacy (path.trim());
        if (auto old = juce::parseXML (settings.getChildFile ("Settings.xml")))
            for (const auto* setting : old->getChildWithTagNameIterator ("VALUE"))
                if (setting->getStringAttribute ("name") == "knownPluginList64")
                    if (const auto* known = setting->getChildByName ("KNOWNPLUGINS"))
                        for (const auto* blacklisted : known->getChildWithTagNameIterator ("BLACKLISTED"))
                            addLegacy (blacklisted->getStringAttribute ("id"));

        return;
    }

    if (auto xml = juce::parseXML (file); xml != nullptr && xml->hasTagName ("PLUGIN_SCAN_INVENTORY")
        && xml->getIntAttribute ("version") == 1)
    {
        for (const auto* node : xml->getChildWithTagNameIterator ("MODULE"))
        {
            Entry entry;
            entry.fingerprint = node->getStringAttribute ("fingerprint");
            entry.binary = node->getStringAttribute ("binary");
            entry.architecture = node->getStringAttribute ("architecture");
            entry.duplicateOf = node->getStringAttribute ("duplicateOf");
            entry.testedAt = node->getStringAttribute ("testedAt");
            entry.playback = node->getStringAttribute ("playback", "untested");
            entry.editor = node->getStringAttribute ("editor", "untested");
            entry.state = node->getStringAttribute ("state", "untested");
            entry.outcome.status = node->getStringAttribute ("status");
            entry.outcome.reason = node->getStringAttribute ("reason");
            entry.outcome.exitCode = node->getIntAttribute ("exitCode", -1);
            entry.outcome.elapsedMs = node->getIntAttribute ("elapsedMs");
            if (const auto* log = node->getChildByName ("LOG"))
                entry.outcome.log = log->getAllSubText();

            for (const auto* desc : node->getChildWithTagNameIterator ("PLUGIN"))
            {
                juce::PluginDescription type;
                if (type.loadFromXml (*desc))
                    entry.outcome.types.add (std::move (type));
            }
            entries.emplace (node->getStringAttribute ("key"), std::move (entry));
        }
    }
    else
        readStatus = juce::Result::fail ("The scan inventory has an unreadable or unsupported format");
}

const Entry* Catalog::find (const Candidate& candidate) const
{
    const auto it = entries.find (candidate.key);
    return it != entries.end() && it->second.fingerprint == candidate.fingerprint ? &it->second : nullptr;
}

juce::Array<juce::PluginDescription> Catalog::descriptions() const
{
    juce::Array<juce::PluginDescription> result;
    for (const auto& [key, entry] : entries)
        for (const auto& type : entry.outcome.types)
            result.add (type);
    return result;
}

juce::Result Catalog::store (const Candidate& candidate, Outcome outcome)
{
    if (readStatus.failed())
        return readStatus;

    auto it = entries.find (candidate.key);
    auto previous = it != entries.end() ? std::optional<Entry> (it->second) : std::nullopt;
    Entry entry;
    entry.fingerprint = candidate.fingerprint;
    entry.binary = candidate.binary.getFullPathName();
    entry.architecture = candidate.architecture;
    entry.playback = entry.editor = entry.state = "untested";
    entry.testedAt = juce::Time::getCurrentTime().toISO8601 (true);

    if (previous && outcome.types.isEmpty())
        outcome.types = previous->outcome.types;

    if (outcome.status == "valid")
        for (const auto& [key, other] : entries)
            if (key != candidate.key && other.outcome.status == "valid" && other.architecture == entry.architecture
                && sameClasses (outcome.types, other.outcome.types))
            {
                const juce::File otherBinary (other.binary);
                if (candidate.binary == otherBinary
                    || (candidate.binary.existsAsFile() && otherBinary.existsAsFile()
                        && candidate.binary.getSize() == otherBinary.getSize()
                        && juce::SHA256 (candidate.binary) == juce::SHA256 (otherBinary)))
                {
                    entry.duplicateOf = key;
                    break;
                }
            }

    entry.outcome = std::move (outcome);
    entries[candidate.key] = std::move (entry);
    const auto result = save();
    if (result.failed())
    {
        if (previous)
            entries[candidate.key] = std::move (*previous);
        else
            entries.erase (candidate.key);
    }
    return result;
}

juce::Result Catalog::save() const
{
    juce::XmlElement xml ("PLUGIN_SCAN_INVENTORY");
    xml.setAttribute ("version", 1);
    for (const auto& [key, entry] : entries)
    {
        auto* node = xml.createNewChildElement ("MODULE");
        node->setAttribute ("key", key);
        node->setAttribute ("fingerprint", entry.fingerprint);
        node->setAttribute ("binary", entry.binary);
        node->setAttribute ("architecture", entry.architecture);
        node->setAttribute ("duplicateOf", entry.duplicateOf);
        node->setAttribute ("testedAt", entry.testedAt);
        node->setAttribute ("playback", entry.playback);
        node->setAttribute ("editor", entry.editor);
        node->setAttribute ("state", entry.state);
        node->setAttribute ("status", entry.outcome.status);
        node->setAttribute ("reason", entry.outcome.reason);
        node->setAttribute ("exitCode", entry.outcome.exitCode);
        node->setAttribute ("elapsedMs", entry.outcome.elapsedMs);
        if (entry.outcome.log.isNotEmpty())
            node->createNewChildElement ("LOG")->addTextElement (entry.outcome.log);
        for (const auto& type : entry.outcome.types)
            node->addChildElement (type.createXml().release());
    }
    juce::TemporaryFile temp (file);
    if (xml.writeTo (temp.getFile()) && temp.overwriteTargetFileWithTemporary())
        return juce::Result::ok();
    return juce::Result::fail ("Could not save the plugin scan inventory");
}
}
