#include "Recovery.h"
#include "AppData.h"
#include "Backups.h"
#include "ProjectFile.h"
#include "FileDialogs.h"

namespace recovery
{
namespace
{
    struct Session
    {
        juce::File marker;
        std::unique_ptr<juce::InterProcessLock> lock;
        juce::DynamicObject::Ptr data { new juce::DynamicObject() };
        juce::ThreadPool copies { 1 };
        bool copying = false;
        bool dialogVisible = false;
        bool reportedWriteError = false;
    };

    std::unique_ptr<Session> session;

    juce::File folder() { return appdata::getRoot().getChildFile ("Recovery"); }

    juce::String lockName (const juce::File& file)
    {
       #if JUCE_LINUX
        // Coordinate across separate /tmp namespaces sharing the same data profile.
        return file.withFileExtension (".lock").getFullPathName();
       #else
        return "COTOSTUDIO-recovery-" + file.getFileNameWithoutExtension();
       #endif
    }

    bool writeMarker (const juce::File& file, const juce::var& data)
    {
        const auto text = juce::JSON::toString (data, true);
        juce::TemporaryFile temp (file.withFileExtension (".tmp"));
        {
            juce::FileOutputStream stream (temp.getFile());
            if (! stream.openedOk() || ! stream.writeText (text, false, false, nullptr))
                return false;
            stream.flush();
            if (stream.getStatus().failed())
                return false;
        }

        return appdata::publishFile (temp.getFile(), file);
    }

    void persist()
    {
        if (! writeMarker (session->marker, juce::var (session->data.get())) && ! session->reportedWriteError)
        {
            session->reportedWriteError = true;
            juce::Logger::writeToLog ("Could not write the COTOSTUDIO recovery marker");
        }
    }

    juce::File asFile (const juce::var& value)
    {
        const auto path = value.toString();
        return juce::File::isAbsolutePath (path) ? juce::File (path) : juce::File();
    }

    struct Pending
    {
        juce::File marker, source;
        juce::File original, backupsFolder, checkpointsFolder;
        juce::var report;
        juce::Time detected;
    };

    bool clearMarker (const juce::File& file)
    {
        if (! file.deleteFile())
            return false;

       #if JUCE_LINUX
        file.withFileExtension (".lock").deleteFile();
       #endif
        return true;
    }

    // Called at startup, before this process can write newer backups into shared folders.
    void preserveCutoff (const juce::File& file, const juce::var& report)
    {
        auto* data = report.getDynamicObject();
        if (data == nullptr || data->hasProperty ("detected"))
            return;

        data->setProperty ("detected", juce::Time::getCurrentTime().toISO8601 (true));
        if (data->hasProperty ("scannerOpened"))
        {
            const auto pedal = appdata::settingsFolder().getChildFile ("PluginScanCrashes.txt");
            const auto opening = juce::Time::fromISO8601 (data->getProperty ("scannerOpened").toString());
            if (pedal.existsAsFile() && pedal.getLastModificationTime() >= opening)
            {
                auto files = juce::StringArray::fromLines (pedal.loadFileAsString());
                files.removeEmptyStrings (true);
                if (! files.isEmpty())
                    data->setProperty ("scanCandidate", files[files.size() - 1]);
            }
        }

        if (! writeMarker (file, report))
            juce::Logger::writeToLog ("Could not preserve the COTOSTUDIO recovery cutoff");
    }

    juce::Array<juce::File> candidates (const Pending& pending)
    {
        auto files = backups::candidates (pending.backupsFolder);
        files.addArray (backups::candidates (pending.checkpointsFolder));
        if (pending.original != juce::File() && pending.original.existsAsFile())
            files.add (pending.original);
        std::sort (files.begin(), files.end(), [] (const auto& a, const auto& b)
        {
            return a.getLastModificationTime() > b.getLastModificationTime();
        });

        for (int i = files.size(); --i >= 0;)
            if (files.getReference (i).getLastModificationTime() > pending.detected)
                files.remove (i);

        return files;
    }

    Pending newestPending()
    {
        const auto files = folder().findChildFiles (juce::File::findFiles, false, "*.json");

        Pending newest;
        for (const auto& file : files)
        {
            if (session != nullptr && file == session->marker)
                continue;

            juce::InterProcessLock lock (lockName (file));
            if (! lock.enter (0) || ! file.existsAsFile())
                continue;

            auto report = juce::JSON::parse (file);
            if (report.getProperty ("version", 0) != juce::var (1) || (bool) report.getProperty ("finished", false))
                continue;

            const auto context = report.getProperty ("project", {});
            const auto backupsFolder = asFile (context.getProperty ("backups", {}));
            const auto checkpointsFolder = asFile (context.getProperty ("checkpoints", {}));
            const auto original = asFile (context.getProperty ("original", {}));
            const auto opening = asFile (report.getProperty ("operation", {}).getProperty ("opening", {}));
            const auto projectFile = opening == juce::File() ? original : opening;
            const auto priorBackups = opening == juce::File() ? backupsFolder
                                                             : appdata::projectFolderOf (projectFile).getChildFile ("Backups");
            const auto priorCheckpoints = opening == juce::File() ? checkpointsFolder : priorBackups.getChildFile ("Recovery");
            preserveCutoff (file, report);
            if (newest.marker == juce::File()
                || report.getProperty ("started", {}).toString() > newest.report.getProperty ("started", {}).toString())
                newest = { file, {}, projectFile, priorBackups, priorCheckpoints, report,
                           juce::Time::fromISO8601 (report.getProperty ("detected", {}).toString()) };
        }

        for (const auto& candidate : candidates (newest))
            if (project::isValidRecoveryArchive (candidate))
            {
                newest.source = candidate;
                break;
            }

        return newest;
    }

    void forget (const juce::File& file)
    {
        juce::InterProcessLock lock (lockName (file));
        if (lock.enter (0) && ! clearMarker (file))
            juce::Logger::writeToLog ("Could not clear the COTOSTUDIO recovery marker");
    }

    void copyPending (Pending pending, juce::Component::SafePointer<juce::Component> owner,
                      std::function<void (const juce::File&)> openSafely)
    {
        // Copy project and referenced media as bytes. No live edit, plugin or AssetStore is used.
        if (session == nullptr || session->copying)
            return;

        session->copying = true;
        const auto destination = appdata::projectsFolder();
        session->copies.addJob ([pending, owner, destination, openSafely = std::move (openSafely)]
        {
            juce::InterProcessLock lock (lockName (pending.marker));
            juce::File copy, source;
            auto error = TRANS ("This recovery is already being handled.");
            if (lock.enter (0) && pending.marker.existsAsFile())
            {
                error = TRANS ("No readable project backup was found.");
                for (const auto& candidate : candidates (pending))
                {
                    if (! project::isValidRecoveryArchive (candidate))
                        continue;

                    source = candidate;
                    error = project::copyForRecovery (candidate, destination, copy);
                    if (error.isEmpty())
                        break;
                }

                if (error.isEmpty() && ! clearMarker (pending.marker))
                    juce::Logger::writeToLog ("Could not clear the COTOSTUDIO recovery marker");
            }

            juce::MessageManager::callAsync ([owner, copy, error, source, openSafely]
            {
                if (session != nullptr)
                    session->copying = false;
                if (owner == nullptr)
                    return;

                auto* parent = filedialogs::owner (owner.getComponent());
                if (error.isNotEmpty())
                {
                    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                        TRANS ("Recovery could not copy the project"), error, {}, parent);
                    return;
                }

                const auto options = juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::InfoIcon)
                    .withTitle (TRANS ("Recovered project copy"))
                    .withMessage (copy.getFullPathName() + "\n\n" + TRANS ("Copied from") + "\n" + source.getFullPathName())
                    .withAssociatedComponent (parent)
                    .withButton (TRANS ("Open in safe mode"), 1)
                    .withButton (TRANS ("Later"), 0);
                juce::AlertWindow::showAsync (options, [copy, openSafely] (int button)
                {
                    if (button == 1 && openSafely)
                        openSafely (copy);
                });
            });
        });
    }
}

void start()
{
    auto file = folder().getChildFile (juce::Uuid().toString() + ".json");
    auto lock = std::make_unique<juce::InterProcessLock> (lockName (file));
    if (! folder().createDirectory() || ! lock->enter (0))
    {
        juce::Logger::writeToLog ("Could not initialise COTOSTUDIO recovery");
        return;
    }

    session = std::make_unique<Session>();
    session->marker = file;
    session->lock = std::move (lock);
    session->data->setProperty ("version", 1);
    session->data->setProperty ("started", juce::Time::getCurrentTime().toISO8601 (true));
    persist();
}

void beginShutdown()
{
    if (session != nullptr)
    {
        session->data->setProperty ("closing", true);
        persist();
    }
}

void finish()
{
    if (session == nullptr)
        return;

    session->copies.removeAllJobs (false, -1);
    session->data->setProperty ("finished", true);
    persist();
    clearMarker (session->marker);
    session.reset();
}

void setProject (const juce::String& title, const juce::File& original, const juce::File& backups,
                 const juce::File& checkpoints, const juce::File& recordings)
{
    if (session == nullptr)
        return;

    auto context = juce::var (new juce::DynamicObject());
    auto& data = *context.getDynamicObject();
    data.setProperty ("title", title);
    data.setProperty ("original", original.getFullPathName());
    data.setProperty ("backups", backups.getFullPathName());
    data.setProperty ("checkpoints", checkpoints.getFullPathName());
    data.setProperty ("recordings", recordings.getFullPathName());
    if (juce::JSON::toString (session->data->getProperty ("project"), true) == juce::JSON::toString (context, true))
        return;

    session->data->setProperty ("project", context);
    persist();
}

Operation::Operation (const char* action, const juce::PluginDescription* plugin, const juce::File& opening)
{
    auto* loop = juce::MessageManager::getInstanceWithoutCreating();
    if (loop == nullptr || ! loop->isThisTheMessageThread() || session == nullptr)
        return;

    active = true;
    previous = session->data->getProperty ("operation");
    entry = juce::var (new juce::DynamicObject());
    auto& data = *entry.getDynamicObject();
    data.setProperty ("action", action);
    data.setProperty ("started", juce::Time::getCurrentTime().toISO8601 (true));
    data.setProperty ("status", "running");
    data.setProperty ("project", session->data->getProperty ("project"));
    data.setProperty ("opening", opening != juce::File() ? opening.getFullPathName()
                                                       : previous.getProperty ("opening", {}).toString());
    if (plugin != nullptr)
    {
        data.setProperty ("name", plugin->name);
        data.setProperty ("format", plugin->pluginFormatName);
        data.setProperty ("identifier", plugin->createIdentifierString());
    }

    session->data->setProperty ("operation", entry);
    persist();
}

Operation::~Operation()
{
    complete (false);
}

void Operation::complete (bool success)
{
    if (! active)
        return;

    active = false;
    if (session == nullptr)
        return;

    entry.getDynamicObject()->setProperty ("status", success ? "completed" : "failed");
    session->data->setProperty ("lastOperation", entry);
    session->data->setProperty ("operation", previous);
    persist();
}

void noteScannerOpened()
{
    if (session == nullptr)
        return;

    session->data->setProperty ("scannerOpened", juce::Time::getCurrentTime().toISO8601 (true));
    persist();
}

bool hasPending()
{
    if (session != nullptr && session->copying)
        return true;

    for (const auto& file : folder().findChildFiles (juce::File::findFiles, false, "*.json"))
    {
        if (session != nullptr && file == session->marker)
            continue;
        juce::InterProcessLock lock (lockName (file));
        if (lock.enter (0) && file.existsAsFile())
        {
            const auto report = juce::JSON::parse (file);
            if (report.getProperty ("version", 0) == juce::var (1) && ! (bool) report.getProperty ("finished", false))
            {
                preserveCutoff (file, report);
                return true;
            }
        }
    }
    return false;
}

void showPending (juce::Component& owner, std::function<void (const juce::File&)> openSafely)
{
    if (session != nullptr && (session->copying || session->dialogVisible))
        return;

    auto pending = newestPending();
    if (pending.marker == juce::File())
        return;

    const auto context = pending.report.getProperty ("project", {});
    const auto operation = pending.report.getProperty ("operation", {});
    const auto opening = asFile (operation.getProperty ("opening", {}));
    auto message = TRANS ("Project") + " · " + (opening == juce::File() ? context.getProperty ("title", TRANS ("Unknown")).toString()
                                                                       : opening.getFullPathName());
    if (operation.isObject())
    {
        const auto action = operation.getProperty ("action", {}).toString();
        const auto plugin = operation.getProperty ("name", {}).toString();
        message += "\n" + TRANS ("Interrupted operation") + " · " + juce::translate (action);
        if (plugin.isNotEmpty())
            message += "\n" + TRANS ("Possibly involved plugin") + " · " + plugin
                       + " (" + operation.getProperty ("format", {}).toString() + ", "
                       + operation.getProperty ("identifier", {}).toString() + ")";
    }

    else if (auto scan = pending.report.getProperty ("scanCandidate", {}).toString(); scan.isNotEmpty())
    {
        // This is a profile-level clue because instances can share the scanner list.
        message += "\n" + TRANS ("Possibly interrupted plugin scan") + " · " + scan;
    }

    const auto recordings = asFile (context.getProperty ("recordings", {}));
    if (recordings.isDirectory())
        message += "\n\n" + TRANS ("Original recordings") + "\n" + recordings.getFullPathName();

    if (pending.source != juce::File())
    {
        message += "\n\n" + TRANS ("Latest saved version available") + " · "
                   + pending.source.getLastModificationTime().formatted ("%d/%m/%Y %H:%M")
                   + "\n" + pending.source.getFullPathName()
                   + "\n" + TRANS ("The copy contains changes and plugin states written before the interruption.");
        if (pending.source.getParentDirectory() == pending.checkpointsFolder)
            message += "\n" + TRANS ("Plugin settings in this checkpoint can be older than the song changes.");
    }
    else
        message += "\n\n" + TRANS ("No readable project backup was found.");

    auto options = juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
                       .withTitle ((bool) pending.report.getProperty ("closing", false)
                                   ? TRANS ("COTOSTUDIO was interrupted while closing")
                                   : TRANS ("COTOSTUDIO closed unexpectedly")).withMessage (message)
                       .withAssociatedComponent (filedialogs::owner (&owner));

    const bool canCopy = pending.source != juce::File();
    if (canCopy)
        options = options.withButton (TRANS ("Recover a copy"), 1);
    options = options.withButton (TRANS ("Discard notice"), 2).withButton (TRANS ("Later"), 0);

    if (session != nullptr)
        session->dialogVisible = true;

    juce::AlertWindow::showAsync (options, [pending, canCopy, safe = juce::Component::SafePointer<juce::Component> (&owner),
                                             openSafely = std::move (openSafely)] (int button)
    {
        if (session == nullptr)
            return;

        session->dialogVisible = false;
        if (canCopy && button == 1)
            copyPending (pending, safe, openSafely);
        else if (button == 2)
            forget (pending.marker);
    });
}
}
