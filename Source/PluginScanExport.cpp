#include "PluginScanCatalog.h"

#include <filesystem>

namespace pluginscan
{
namespace
{
juce::String stem (const juce::String& path)
{
    return juce::File (path).getFileNameWithoutExtension().toLowerCase();
}

juce::StringArray pathParts (const juce::String& path)
{
    return juce::StringArray::fromTokens (path, "/", "");
}

juce::StringArray findManufacturers (const Entry& entry)
{
    juce::StringArray vendors;
    for (const auto& type : entry.outcome.types)
        if (type.manufacturerName.trim().isNotEmpty())
            vendors.addIfNotAlreadyThere (type.manufacturerName.trim());
    return vendors;
}

struct ModulePaths
{
    juce::String original, originalSource, bridge, scanPrefix, sourcePrefix, linkTarget;
    bool brokenLink = false;
};

ModulePaths pathsFor (const Row& row, const juce::File& settings)
{
    ModulePaths paths;
    const auto& binary = row.entry.binary;
    const bool windows = binary.isNotEmpty() && binary != row.path
        && (binary.endsWithIgnoreCase (".dll") || binary.endsWithIgnoreCase (".vst3"));
    const bool bridge = windows || pathParts (row.path).contains ("yabridge", true);
    if ((! bridge || windows) && binary.isNotEmpty())
    {
        paths.original = binary;
        paths.originalSource = "recorded binary path";
    }
    if (bridge)
        paths.bridge = row.path;
    if (bridge)
        paths.scanPrefix = settings.getChildFile ("PluginScanWine").getFullPathName();

    if (bridge && ! windows)
    {
        const juce::File module (row.path);
        juce::Array<juce::File> links;
        if (row.format == "VST")
            links.add (module.withFileExtension ("dll"));
        else
            for (const auto* platform : { "x86_64-win", "x86-win", "arm64-win" })
                links.add (module.getChildFile (juce::String ("Contents/") + platform + "/" + module.getFileName()));

        for (const auto& link : links)
        {
            std::error_code error;
            const auto target = std::filesystem::read_symlink (link.getFullPathName().toStdString(), error);
            if (error)
                continue;
            const auto resolved = target.is_absolute() ? target
                : std::filesystem::path (link.getParentDirectory().getFullPathName().toStdString()) / target;
            paths.linkTarget = juce::String::fromUTF8 (resolved.lexically_normal().c_str());
            paths.brokenLink = ! std::filesystem::exists (resolved, error) && ! error;
            paths.original = paths.linkTarget;
            paths.originalSource = "current bridge link";
            break;
        }
    }
    if (paths.original.contains ("/drive_c/"))
        paths.sourcePrefix = paths.original.upToFirstOccurrenceOf ("/drive_c/", false, false);
    return paths;
}

juce::var object() { return new juce::DynamicObject(); }

juce::var moduleFor (const Row& row, const juce::File& settings)
{
    const auto& entry = row.entry;
    const auto paths = pathsFor (row, settings);
    auto module = object();
    auto& data = *module.getDynamicObject();
    data.setProperty ("key", row.key);
    data.setProperty ("moduleName", juce::File (row.path).getFileNameWithoutExtension());
    data.setProperty ("manufacturers", row.manufacturers.joinIntoString (" | "));
    data.setProperty ("manufacturerSource", row.manufacturerSource);
    data.setProperty ("format", row.format == "VST" ? "VST2" : row.format);
    data.setProperty ("architecture", entry.architecture);
    data.setProperty ("modulePath", row.path);
    data.setProperty ("originalPath", paths.original);
    data.setProperty ("originalPathSource", paths.originalSource);
    data.setProperty ("recordedBinaryPath", entry.binary);
    data.setProperty ("bridgePath", paths.bridge);
    data.setProperty ("bridgeLinkTargetNow", paths.linkTarget);
    data.setProperty ("bridgeLinkBrokenNow", paths.linkTarget.isEmpty() ? juce::var() : juce::var (paths.brokenLink));
    data.setProperty ("scanWinePrefix", paths.scanPrefix);
    data.setProperty ("sourceWinePrefix", paths.sourcePrefix);
    data.setProperty ("scanStatus", entry.outcome.status);
    data.setProperty ("diagnostic", entry.outcome.reason);
    data.setProperty ("log", entry.outcome.log);
    data.setProperty ("elapsedMs", entry.testedAt.isEmpty() || entry.outcome.status == "excluded"
                                        ? juce::var() : juce::var (entry.outcome.elapsedMs));
    data.setProperty ("exitCode", entry.outcome.exitCode < 0 ? juce::var() : juce::var (entry.outcome.exitCode));
    data.setProperty ("scannedAt", entry.testedAt);
    data.setProperty ("duplicateOf", entry.duplicateOf);
    data.setProperty ("fingerprint", entry.fingerprint);
    data.setProperty ("playback", entry.playback);
    data.setProperty ("playbackAt", entry.playbackTestedAt);
    data.setProperty ("editor", entry.editor);
    data.setProperty ("editorAt", entry.editorTestedAt);
    data.setProperty ("state", entry.state);
    data.setProperty ("stateAt", entry.stateTestedAt);
    return module;
}

juce::var classFor (const juce::PluginDescription& type)
{
    auto result = object();
    auto& data = *result.getDynamicObject();
    data.setProperty ("name", type.name);
    data.setProperty ("manufacturer", type.manufacturerName);
    data.setProperty ("version", type.version);
    data.setProperty ("category", type.category);
    data.setProperty ("id", type.uniqueId);
    data.setProperty ("deprecatedId", type.deprecatedUid);
    data.setProperty ("inputChannels", type.numInputChannels);
    data.setProperty ("outputChannels", type.numOutputChannels);
    data.setProperty ("instrument", type.isInstrument);
    return result;
}

juce::String csvCell (const juce::var& value)
{
    auto text = value.toString();
    const auto trimmed = text.trimStart();
    const auto first = trimmed.isEmpty() ? juce::juce_wchar() : trimmed[0];
    if (value.isString() && (first == '=' || first == '+' || first == '-' || first == '@'
                             || text.startsWithChar ('\t') || text.startsWithChar ('\r') || text.startsWithChar ('\n')))
        text = "'" + text;
    return "\"" + text.replace ("\"", "\"\"") + "\"";
}
}

std::vector<Row> inventoryRows (const Catalog& catalog)
{
    std::vector<Row> rows;
    rows.reserve (catalog.all().size());
    std::map<juce::String, juce::StringArray> nameVendors;
    std::map<juce::String, juce::String> vendorNames;
    for (const auto& [key, entry] : catalog.all())
    {
        auto path = key.fromFirstOccurrenceOf ("|", false, false);
        auto vendors = findManufacturers (entry);
        for (const auto& vendor : vendors)
        {
            vendorNames.emplace (vendor.toLowerCase(), vendor);
            nameVendors[stem (path)].addIfNotAlreadyThere (vendor);
        }

        rows.push_back ({ key, path, key.upToFirstOccurrenceOf ("|", false, false), entry,
                          vendors, vendors.isEmpty() ? "unknown" : "plugin description" });
    }

    for (auto& row : rows)
    {
        if (! row.manufacturers.isEmpty())
            continue;

        const auto match = nameVendors.find (stem (row.path));
        if (match != nameVendors.end() && match->second.size() == 1)
        {
            row.manufacturers = match->second;
            row.manufacturerSource = "matching module name";
            continue;
        }

        const auto parts = pathParts (row.path);
        for (auto i = parts.size() - 2; i >= 0; --i)
            if (const auto vendor = vendorNames.find (parts[i].toLowerCase()); vendor != vendorNames.end())
            {
                row.manufacturers.add (vendor->second);
                row.manufacturerSource = "matching folder name";
                break;
            }

        const auto bridge = parts.indexOf ("yabridge", true);
        if (row.manufacturers.isEmpty() && bridge >= 0 && bridge + 2 == parts.size() - 1
            && ! parts[bridge + 1].equalsIgnoreCase (stem (row.path)))
        {
            row.manufacturers.add (parts[bridge + 1]);
            row.manufacturerSource = "bridge folder";
        }
    }
    return rows;
}

juce::Result exportInventory (const std::vector<Row>& rows, const juce::File& settings, const juce::File& destination)
{
    const auto csv = destination.hasFileExtension ("csv");
    if (! csv && ! destination.hasFileExtension ("json"))
        return juce::Result::fail ("Choose a CSV or JSON filename");

    juce::MemoryOutputStream output;
    if (csv)
    {
        const auto moduleFields = moduleFor ({ "VST|/", "/", "VST", {}, {}, {} }, settings)
                                      .getDynamicObject()->getProperties();
        const auto classFields = classFor (juce::PluginDescription()).getDynamicObject()->getProperties();
        juce::StringArray header;
        for (const auto& field : moduleFields)
            header.add (field.name.toString());
        header.add ("classMetadataSource");
        for (const auto& field : classFields)
            header.add ("class_" + field.name.toString());
        output << header.joinIntoString (",") << "\r\n";
        for (const auto& row : rows)
        {
            const auto module = moduleFor (row, settings);
            const auto& fields = module.getDynamicObject()->getProperties();
            const auto& classes = row.entry.outcome.types;
            for (auto i = 0; i < juce::jmax (1, classes.size()); ++i)
            {
                juce::StringArray values;
                for (const auto& field : fields)
                    values.add (csvCell (field.value));
                values.add (classes.isEmpty() ? "\"\"" : row.entry.outcome.status == "valid" ? "current" : "previous");
                const auto type = classes.isEmpty() ? juce::var() : classFor (classes.getReference (i));
                for (const auto& field : classFields)
                    values.add (csvCell (type.isVoid() ? juce::var() : type.getProperty (field.name, {})));
                output << values.joinIntoString (",") << "\r\n";
            }
        }
    }
    else
    {
        auto root = object();
        root.getDynamicObject()->setProperty ("schemaVersion", 1);
        root.getDynamicObject()->setProperty ("exportedAt", juce::Time::getCurrentTime().toISO8601 (true));
        juce::Array<juce::var> modules;
        for (const auto& row : rows)
        {
            auto module = moduleFor (row, settings);
            juce::Array<juce::var> classes;
            for (const auto& type : row.entry.outcome.types)
                classes.add (classFor (type));
            module.getDynamicObject()->setProperty ("classMetadataSource", classes.isEmpty() ? ""
                : row.entry.outcome.status == "valid" ? "current" : "previous");
            module.getDynamicObject()->setProperty ("classes", classes);
            modules.add (std::move (module));
        }
        root.getDynamicObject()->setProperty ("modules", modules);
        output << juce::JSON::toString (root) << "\n";
    }

    juce::TemporaryFile temporary (destination);
    if (temporary.getFile().replaceWithData (output.getData(), output.getDataSize())
        && temporary.overwriteTargetFileWithTemporary())
        return juce::Result::ok();
    return juce::Result::fail ("Could not export the plugin inventory");
}
}
