#include "PluginScanner.h"

#include <chrono>
#include <fcntl.h>
#include <iostream>
#include <sys/file.h>
#include <unistd.h>

namespace pluginscan
{
bool runScanTests (const juce::StringArray& args, int& exitCode)
{
    if (! args.isEmpty() && args[0] == "--plugin-scan-export")
    {
        exitCode = 64;
        if (args.size() != 3 || ! juce::File::isAbsolutePath (args[1]) || ! juce::File::isAbsolutePath (args[2]))
            return true;
        const juce::File settings (args[1]);
        if (! settings.getChildFile ("PluginScanInventory.xml").existsAsFile())
            return true;
        const Catalog catalog (settings);
        const auto result = catalog.health().wasOk()
            ? exportInventory (inventoryRows (catalog), settings, juce::File (args[2])) : catalog.health();
        if (result.failed())
            std::cerr << result.getErrorMessage() << std::endl;
        exitCode = result.wasOk() ? 0 : 1;
        return true;
    }

    if (! args.isEmpty() && args[0] == "--plugin-scan-inspect")
    {
        exitCode = 64;
        if (args.size() != 4 || ! juce::File::isAbsolutePath (args[1])
            || ! juce::File::isAbsolutePath (args[3]) || (args[2] != "VST" && args[2] != "VST3"))
            return true;

        const juce::File module (args[3]);
        const juce::File settings (args[1]);
        if (settings.createDirectory().failed())
            return true;
        const Candidate candidate (module, args[2], settings);
        std::atomic<bool> cancel { false };
        const auto result = scanModule (candidate.module, candidate.format, settings, true, cancel);
        std::cout << result.status << " (" << result.exitCode << ", " << result.elapsedMs << " ms)"
                  << " " << result.reason << " " << result.log << std::endl;
        for (const auto& type : result.types)
            std::cout << type.pluginFormatName << " " << type.name << " " << type.version << std::endl;
        exitCode = result.status == "valid" ? 0 : 1;
        return true;
    }

    if (args.isEmpty() || args[0] != "--plugin-scan-selftest")
        return false;

    exitCode = 1;
    if (args.size() != 2 || ! juce::File::isAbsolutePath (args[1]))
        return true;

    const juce::File directory (args[1]);
    const auto settings = directory.getChildFile ("Settings");
    if (settings.createDirectory().failed())
        return true;

    Catalog inventory (settings);
    std::atomic<bool> cancel { false };
    bool passed = true;
    const auto expect = [&] (bool condition, const char* message)
    {
        std::cout << (condition ? "PASS " : "FAIL ") << message << std::endl;
        passed = passed && condition;
    };

    {
        Row row { "VST|/fixture/module.so", "/fixture/module.so", "VST", {}, { "Vendor" }, "plugin description" };
        row.entry.outcome.status = "valid";
        row.entry.outcome.log = "First line, with \"quotes\"\nSecond line";
        row.entry.outcome.exitCode = 0;
        row.entry.playback = "manually validated";
        juce::PluginDescription classA, classB;
        classA.name = "=example";
        classB.name = "Second class";
        row.entry.outcome.types.add (classA);
        row.entry.outcome.types.add (classB);
        const auto csv = directory.getChildFile ("inventory.csv");
        const auto json = directory.getChildFile ("inventory.json");
        expect (exportInventory ({ row }, settings, csv).wasOk()
                    && exportInventory ({ row }, settings, json).wasOk(), "exports a multi-class inventory as CSV and JSON");
        const auto document = juce::JSON::parse (json);
        const auto modules = document.getProperty ("modules", {});
        const auto exported = modules.isArray() && modules.size() == 1 ? (*modules.getArray())[0] : juce::var();
        expect (exported.getProperty ("classes", {}).size() == 2
                    && exported.getProperty ("playback", {}).toString() == row.entry.playback
                    && exported.getProperty ("log", {}).toString() == row.entry.outcome.log,
                "JSON preserves classes, musical assessment and multiline diagnostics");
        const auto contents = csv.loadFileAsString();
        expect (contents.contains ("\"'=example\"") && contents.contains ("First line, with \"\"quotes\"\"\nSecond line"),
                "CSV escapes multiline fields and prefixes spreadsheet formula cells");
    }

    Request sharedDirectory;
    sharedDirectory.discover = true;
    sharedDirectory.vst2.add (directory);
    sharedDirectory.vst3.add (directory);
    const auto candidates = discoverCandidates (sharedDirectory, settings, cancel);
    const auto bundle = directory.getChildFile ("last.vst3");
    const auto countBundle = [&] (const auto& matches)
    {
        return std::count_if (candidates.begin(), candidates.end(), [&] (const auto& candidate)
        {
            return candidate.module == bundle && matches (candidate.format);
        });
    };
    expect (countBundle ([] (const auto&) { return true; }) == 1
            && countBundle ([] (const auto& format) { return format == "VST3"; }) == 1,
            "discovers a VST3 bundle once when VST2 and VST3 share a folder");

    for (const auto& test : { "first.so", "abort.so", "segfault.so", "hang.so", "last.vst3" })
    {
        const auto module = directory.getChildFile (test);
        const auto format = module.hasFileExtension ("vst3") ? "VST3" : "VST";
        Candidate candidate (module, format, settings);
        auto result = scanModule (module, format, settings, false, cancel, 2);
        std::cout << test << ": " << result.status << " (" << result.exitCode << ", " << result.elapsedMs << " ms)"
                  << " " << result.reason << " " << result.log << std::endl;
        if (candidate.module.hasFileExtension ("vst3") || candidate.module.getFileName() == "first.so")
            expect (result.status == "valid" && result.types.size() > 0, "enumerates a valid plug-in");
        else if (candidate.module.getFileName() == "abort.so")
            expect (result.status == "failed" && result.exitCode == 134, "contains SIGABRT");
        else if (candidate.module.getFileName() == "segfault.so")
            expect (result.status == "failed" && result.exitCode == 139, "contains SIGSEGV");
        else
            expect (result.status == "timeout", "ends a blocked scan at its deadline");

        expect (inventory.store (candidate, std::move (result)).wasOk(), "persists the module outcome");
    }

    const auto lockPath = settings.getChildFile ("PluginScanWine/descendant.lock");
    const auto fd = open (lockPath.getFullPathName().toRawUTF8(), O_RDWR | O_CLOEXEC);
    expect (fd >= 0 && flock (fd, LOCK_EX | LOCK_NB) == 0, "reaps a descendant that called setsid");
    if (fd >= 0)
        close (fd);

    const auto hang = directory.getChildFile ("hang.so");
    std::jthread requestStop ([&] { juce::Thread::sleep (350); cancel.store (true); });
    const auto cancelled = scanModule (hang, "VST", settings, false, cancel);
    requestStop.join();
    expect (cancelled.status == "cancelled", "cancels the worker without quarantining it");

    auto badSettings = directory.getChildFile ("blocked-settings");
    badSettings.replaceWithText ("not a directory");
    cancel.store (false);
    const auto cannotStart = scanModule (hang, "VST", badSettings, false, cancel);
    expect (cannotStart.status == "infrastructure", "reports a scanner startup failure");

    Catalog reloaded (settings);
    expect (reloaded.health().wasOk() && reloaded.all().size() == 5 && reloaded.descriptions().size() >= 2,
            "restores outcomes and valid descriptions after reopening the inventory");
    const Candidate same (hang, "VST", settings);
    expect (reloaded.find (same) != nullptr && reloaded.find (same)->outcome.status == "timeout",
            "reuses a failed result as long as its fingerprint is unchanged");
    expect (reloaded.find (same) != nullptr && Catalog::unchangedSince (same, *reloaded.find (same)),
            "only new or changed: a module untouched since its scan is skipped");
    hang.setLastModificationTime (juce::Time::getCurrentTime() + juce::RelativeTime::minutes (1));
    const Candidate touched (hang, "VST", settings);
    expect (reloaded.find (same) != nullptr && ! Catalog::unchangedSince (touched, *reloaded.find (same)),
            "only new or changed: a module modified after its scan is scanned again");

    const auto first = directory.getChildFile ("first.so");
    const Candidate firstCandidate (first, "VST", settings);
    const auto* previous = reloaded.find (firstCandidate);
    if (previous != nullptr && ! previous->outcome.types.isEmpty())
    {
        const auto addCopy = [&] (const char* name, bool changeVersion, bool changeChannels)
        {
            const auto file = directory.getChildFile (name);
            expect (first.copyFileTo (file), "copies a fixture for duplicate detection");
            const Candidate candidate (file, "VST", settings);
            auto result = previous->outcome;
            for (auto& type : result.types)
            {
                type.fileOrIdentifier = file.getFullPathName();
                if (changeVersion)
                    type.version += ".1";
                if (changeChannels)
                    ++type.numInputChannels;
            }
            expect (reloaded.store (candidate, std::move (result)).wasOk(), "stores a fixture for duplicate detection");
            const auto* stored = reloaded.find (candidate);
            return stored != nullptr ? stored->duplicateOf : juce::String();
        };
        expect (addCopy ("identical.so", false, false) == firstCandidate.key, "marks an identical copy as a duplicate");
        expect (addCopy ("version.so", true, false).isEmpty(), "keeps a different version separate");
        expect (addCopy ("channels.so", false, true).isEmpty(), "keeps a different channel variant separate");
    }
    const auto earlyExit = scanModule (directory.getChildFile ("early-exit.so"), "VST", settings, false, cancel);
    expect (earlyExit.status == "failed" && earlyExit.exitCode == 0, "quarantines a plugin that exits without returning a result");
    const auto writeFailure = scanModule (directory.getChildFile ("write-fail.so"), "VST", settings, false, cancel);
    expect (writeFailure.status == "infrastructure" && writeFailure.exitCode == 74, "distinguishes an unwritable result from plugin failure");

    const auto previousTypes = previous != nullptr ? previous->outcome.types.size() : 0;
    expect (reloaded.assess ({ firstCandidate.key, firstCandidate.fingerprint, &Entry::playback,
                               &Entry::playbackTestedAt, "manually validated" }).wasOk(),
            "records a manual playback result separately from scan results");
    const Catalog withAssessment (settings);
    const auto* manual = withAssessment.find (firstCandidate);
    expect (manual != nullptr && manual->playback == "manually validated" && manual->playbackTestedAt.isNotEmpty() && manual->editor == "untested"
            && manual->state == "untested" && manual->outcome.status == "valid", "persists the four independent compatibility results");
    expect (previousTypes > 0 && reloaded.store (firstCandidate, earlyExit).wasOk(), "records a failure after an earlier valid result");
    const Catalog afterFailure (settings);
    const auto* archived = afterFailure.find (firstCandidate);
    const auto available = afterFailure.descriptions();
    expect (archived != nullptr && archived->outcome.types.size() == previousTypes && previousTypes > 0
            && std::none_of (available.begin(), available.end(), [&] (const auto& type) { return type.fileOrIdentifier == first.getFullPathName(); }),
            "keeps the previous description out of the available plugin list when quarantined");

    const auto alias = directory.getChildFile ("alias.so");
    expect (first.createSymbolicLink (alias, false), "creates a test alias");
    expect (Candidate (first, "VST", settings).fingerprint == Candidate (alias, "VST", settings).fingerprint,
            "aliases of the same native binary share the scan fingerprint");

    auto bridge = directory.getChildFile ("bitbridge.so");
    auto pe = bridge.withFileExtension ("dll");
    expect (first.copyFileTo (bridge), "creates a test bridge wrapper");
    juce::MemoryBlock peBytes (256, true);
    auto* peHeader = static_cast<unsigned char*> (peBytes.getData());
    peHeader[0] = 'M';
    peHeader[1] = 'Z';
    peHeader[0x3c] = 0x80;
    peHeader[0x80] = 'P';
    peHeader[0x81] = 'E';
    peHeader[0x84] = 0x4c;
    peHeader[0x85] = 0x01;
    expect (pe.replaceWithData (peBytes.getData(), peBytes.getSize()), "writes a test PE header");
    const Candidate bridged (bridge, "VST", settings);
    expect (bridged.architecture == "x86", "uses the Windows target architecture behind an ELF wrapper");
    expect (pe.appendText ("changed"), "changes the PE without touching its wrapper");
    expect (Candidate (bridge, "VST", settings).fingerprint != bridged.fingerprint,
            "invalidates the scan when only the target changes");

    exitCode = passed ? 0 : 1;
    return true;
}
}
