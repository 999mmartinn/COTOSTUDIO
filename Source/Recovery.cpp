#include "Recovery.h"
#include "Watchdog.h"
#include "AppData.h"
#include "Backups.h"
#include "ProjectFile.h"

#include <system_error>
#include "FileDialogs.h"

namespace recovery
{
namespace
{
    class HeartbeatTimer final : private juce::Timer
    {
    public:
        explicit HeartbeatTimer (Watchdog& watchdogIn) : watchdog (watchdogIn)
        {
            watchdog.pulse();
            startTimer (250);
        }

        ~HeartbeatTimer() override { stopTimer(); }

    private:
        void timerCallback() override { watchdog.pulse(); }
        Watchdog& watchdog;
    };

    struct Session
    {
        juce::File marker;
        std::unique_ptr<juce::InterProcessLock> lock;
        juce::DynamicObject::Ptr data { new juce::DynamicObject() };
        juce::ThreadPool copies { 1 };
        std::unique_ptr<Watchdog> watchdog;
        std::unique_ptr<HeartbeatTimer> heartbeat;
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
        juce::TemporaryFile temp (file.getSiblingFile (file.getFileName() + ".tmp"));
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

    juce::File stallFile (const juce::File& marker)
    {
        return marker.withFileExtension (".stall");
    }

    // Lives on the worker. Reads an atomic on-disk A1 snapshot and writes its
    // own sidecar. It never keeps a pointer into the live recovery session.
    class StallJournal
    {
    public:
        explicit StallJournal (juce::File sessionMarker) : marker (std::move (sessionMarker)) {}

        bool operator() (Watchdog::Report event)
        {
            const auto now = juce::Time::getCurrentTime();
            if (event.first || data == nullptr)
            {
                data = new juce::DynamicObject();
                const auto snapshot = juce::JSON::parse (marker);
                const auto active = snapshot.getProperty ("operation", {});
                const auto activeProject = active.getProperty ("project", {});
                data->setProperty ("operation", active.isObject() ? active : snapshot.getProperty ("lastOperation", {}));
                data->setProperty ("operationRunning", active.isObject());
                data->setProperty ("project", activeProject.isObject() ? activeProject : snapshot.getProperty ("project", {}));
                data->setProperty ("opening", active.getProperty ("opening", {}));
                data->setProperty ("closing", snapshot.getProperty ("closing", false));
                const auto start = now.toMilliseconds() - static_cast<juce::int64> (event.duration.count());
                data->setProperty ("started", juce::Time (start).toISO8601 (true));
                data->setProperty ("detected", now.toISO8601 (true));
            }

            // Safe from this thread: the current logger only changes before start() and after finish(), and
            // finish() joins this worker first. Where no file logger exists the text goes to stderr.
            if (event.first)
                juce::Logger::writeToLog ("Watchdog: no interface heartbeat for " + juce::String (event.duration.count() / 1000)
                                          + " s (suspected stall, operation running: "
                                          + (data->getProperty ("operationRunning") ? "yes" : "no") + ")");
            else if (event.recovered)
                juce::Logger::writeToLog ("Watchdog: the interface responded again after about "
                                          + juce::String (event.duration.count() / 1000) + " s");

            data->setProperty ("durationMs", static_cast<juce::int64> (event.duration.count()));
            data->setProperty ("updated", now.toISO8601 (true));
            data->setProperty ("recovered", event.recovered);
            return writeMarker (stallFile (marker), juce::var (data.get()));
        }

    private:
        juce::File marker;
        juce::DynamicObject::Ptr data;
    };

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
        // The sidecar goes first: if the process dies in between, a marker without a sidecar is harmless,
        // while a sidecar without a marker would stay forever.
        stallFile (file).deleteFile();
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
                      std::function<void (const juce::File&)> openSafely, bool useRetainedStates = false)
    {
        // Recovery works on the archive and referenced media, outside the live edit.
        if (session == nullptr || session->copying)
            return;

        session->copying = true;
        const auto destination = appdata::projectsFolder();
        session->copies.addJob ([pending, owner, destination, openSafely = std::move (openSafely), useRetainedStates]
        {
            juce::InterProcessLock lock (lockName (pending.marker));
            juce::File copy, source;
            auto error = TRANS ("This recovery is already being handled.");
            if (lock.enter (0) && pending.marker.existsAsFile())
            {
                error = TRANS ("No readable project backup was found.");
                for (const auto& candidate : candidates (pending))
                {
                    if (useRetainedStates && candidate != pending.source)
                        continue;

                    if (! project::isValidRecoveryArchive (candidate))
                        continue;

                    source = candidate;
                    error = project::copyForRecovery (candidate, destination, copy, useRetainedStates);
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

void sweepAbandonedFiles (const juce::File& directory, juce::RelativeTime minimumTemporaryAge)
{
    // Precondition: no session of this process exists yet. fcntl locks belong to the process, so the
    // lock probe below would succeed on, and then release, this process' own session lock.
    jassert (session == nullptr);

    // Staged writes leave a *.tmp behind only when the process died between writing and
    // publishing. A live write takes milliseconds, so anything older than the limit is abandoned.
    const auto cutoff = juce::Time::getCurrentTime() - minimumTemporaryAge;
    for (const auto& temporary : directory.findChildFiles (juce::File::findFiles, false, "*.tmp"))
        if (temporary.getLastModificationTime() < cutoff)
            temporary.deleteFile();

    // A stall report whose marker is gone (the process died while clearing it) is never shown again.
    for (const auto& report : directory.findChildFiles (juce::File::findFiles, false, "*.stall"))
        if (! report.withFileExtension (".json").existsAsFile() && report.getLastModificationTime() < cutoff)
            report.deleteFile();

   #if JUCE_LINUX
    // A lock file whose marker is gone can be re-created by a process that raced with clearMarker().
    // Delete it only if nobody holds it, so a live session is never touched.
    for (const auto& lockFile : directory.findChildFiles (juce::File::findFiles, false, "*.lock"))
    {
        // A lock without a marker is only abandoned once it is old: a session that is starting right now
        // has created its lock a few microseconds before its marker.
        if (lockFile.withFileExtension (".json").existsAsFile() || lockFile.getLastModificationTime() >= cutoff)
            continue;

        juce::InterProcessLock lock (lockFile.getFullPathName());
        if (lock.enter (0))
        {
            lockFile.deleteFile();
            lock.exit();
        }
    }
   #endif
}

void start()
{
    sweepAbandonedFiles (folder(), juce::RelativeTime::minutes (10));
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

    // Measure responsiveness once the UI has dispatched its first message.
    juce::MessageManager::callAsync ([file]
    {
        if (session == nullptr || session->marker != file)
            return;

        try
        {
            Watchdog::Options options;
            if (juce::SystemStats::getEnvironmentVariable ("COTO_TRACE_UI_STALLS", {}) == "1")
            {
               #if JUCE_WINDOWS && ! COTOSTUDIO_EXPERIMENTAL
                const auto timeline = appdata::getRoot().getChildFile ("Logs")
                    .getChildFile ("ui-timeline-" + file.getFileNameWithoutExtension() + ".log");
                options.logShortStall = [timeline] (Watchdog::Report event)
               #else
                options.logShortStall = [] (Watchdog::Report event)
               #endif
                {
                    const auto durationMs = static_cast<juce::int64> (event.duration.count());
                    const auto now = juce::Time::getCurrentTime();
                    const auto started = juce::Time (now.toMilliseconds() - durationMs);
                    const auto message = "UI timeline: " + now.toISO8601 (true)
                        + (event.recovered ? " resumed" : " no heartbeat")
                        + " durationMs=" + juce::String (durationMs)
                        + " estimatedStart=" + started.toISO8601 (true);
                   #if JUCE_WINDOWS && ! COTOSTUDIO_EXPERIMENTAL
                    // This callback runs on the watchdog worker, including when the UI is stuck.
                    if (timeline.getParentDirectory().createDirectory() && timeline.appendText (message + "\n"))
                        return;
                   #endif
                    juce::Logger::writeToLog (message);
                };
            }

            session->watchdog = std::make_unique<Watchdog> (StallJournal (file), std::move (options));
            session->heartbeat = std::make_unique<HeartbeatTimer> (*session->watchdog);
        }
        catch (const std::system_error&)
        {
            session->watchdog.reset();
            juce::Logger::writeToLog ("Could not start the COTOSTUDIO watchdog");
        }
    });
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
    session->heartbeat.reset();
    if (session->watchdog != nullptr)
    {
        session->watchdog->stop();
        juce::Logger::writeToLog ("Longest interface silence this session: "
                                  + juce::String (static_cast<double> (session->watchdog->peakSilence().count()) / 1000.0, 1) + " s");
        if (session->watchdog->failedToPersist())
            juce::Logger::writeToLog ("Could not persist a COTOSTUDIO watchdog report");
        session->watchdog.reset();
    }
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

    const auto stall = juce::JSON::parse (stallFile (pending.marker));
    if (stall.isObject())
    {
        const auto started = juce::Time::fromISO8601 (stall.getProperty ("started", {}).toString());
        const auto duration = (juce::int64) stall.getProperty ("durationMs", 0);
        const auto recovered = (bool) stall.getProperty ("recovered", false);
        const auto closing = (bool) stall.getProperty ("closing", false);
        message += "\n\n" + (recovered ? TRANS ("The interface responded again after a possible stall")
                                        : (closing ? TRANS ("The application may have stalled while closing")
                                                   : TRANS ("The interface may have stopped responding")))
                + " · " + started.formatted ("%d/%m/%Y %H:%M:%S") + "\n"
                + (recovered ? TRANS ("Approximate duration") : TRANS ("Recorded duration, at least"))
                + " · " + juce::String (duration / 1000) + " s";

        const auto stallOperation = stall.getProperty ("operation", {});
        const auto stallContext = stall.getProperty ("project", {});
        const auto stallOpening = asFile (stall.getProperty ("opening", {}));
        const auto stallProject = stallOpening == juce::File() ? stallContext.getProperty ("title", {}).toString()
                                                              : stallOpening.getFileName();
        if (stallProject.isNotEmpty())
            message += "\n" + TRANS ("Project during the stall") + " · " + stallProject;

        const auto action = stallOperation.getProperty ("action", {}).toString();
        if (action.isNotEmpty())
        {
            const auto plugin = stallOperation.getProperty ("name", {}).toString();
            const bool running = (bool) stall.getProperty ("operationRunning", false);
            message += "\n" + (running ? TRANS ("Operation in progress at detection") : TRANS ("Last logged operation at detection"))
                     + " · " + juce::translate (action);
            if (plugin.isNotEmpty())
                message += " (" + plugin + ")";

            const auto operationStart = juce::Time::fromISO8601 (stallOperation.getProperty ("started", {}).toString());
            if (operationStart.toMilliseconds() > 0)
                message += juce::String::fromUTF8 (" · ") + operationStart.formatted ("%d/%m/%Y %H:%M:%S");
        }
    }

    const auto recordings = asFile (context.getProperty ("recordings", {}));
    if (recordings.isDirectory())
        message += "\n\n" + TRANS ("Original recordings") + "\n" + recordings.getFullPathName();

    bool offersRetainedStates = false;
    int retainedCount = 0, omittedCount = 0;
    if (pending.source != juce::File())
    {
        message += "\n\n" + TRANS ("Latest saved version available") + " · "
                   + pending.source.getLastModificationTime().formatted ("%d/%m/%Y %H:%M")
                   + "\n" + pending.source.getFullPathName()
                   + "\n" + TRANS ("The copy contains changes and plugin states written before the interruption.");
        const auto pluginCapture = project::readPluginCaptureInfo (pending.source);
        for (const auto& plugin : pluginCapture.plugins)
        {
            retainedCount += plugin.hasRetainedState ? 1 : 0;
            omittedCount += plugin.retentionOmitted ? 1 : 0;
        }
        offersRetainedStates = retainedCount > 0;
        if (pluginCapture.capture == project::PluginCapture::cached)
        {
            message += "\n" + TRANS ("This copy reused the plugin states already available to the project.");
            message += "\n" + TRANS ("Plugin settings in this checkpoint can be older than the song changes.");
        }
        else if (pending.source.getParentDirectory() == pending.checkpointsFolder)
            message += "\n" + TRANS ("Plugin settings in this checkpoint can be older than the song changes.");

        if (pluginCapture.lastFullPass.toMilliseconds() > 0)
            message += "\n" + TRANS ("Last completed plugin capture pass for this project") + juce::String::fromUTF8 (" · ")
                       + pluginCapture.lastFullPass.formatted ("%d/%m/%Y %H:%M:%S");

        if (! pluginCapture.plugins.empty())
        {
            message += "\n\n" + TRANS ("Plugin states at the time of this backup. Changes inside a plugin may go unreported.");
            // The list below is cut after a few plugins, so the totals are stated separately.
            if (retainedCount > 0)
                message += "\n" + TRANS ("{COUNT} plugin instances can use a retained previous state from before this backup.")
                                      .replace ("{COUNT}", juce::String (retainedCount));
            if (omittedCount > 0)
                message += "\n" + TRANS ("{COUNT} previous plugin states did not fit in this backup and are not available in it.")
                                      .replace ("{COUNT}", juce::String (omittedCount));
            constexpr size_t visiblePlugins = 8;
            auto remaining = pluginCapture.plugins.size();
            for (const auto freshness : { project::PluginFreshness::changeReported, project::PluginFreshness::unknown,
                                          project::PluginFreshness::notLoaded, project::PluginFreshness::captured })
                for (const auto& plugin : pluginCapture.plugins)
                {
                    if (plugin.freshness != freshness || pluginCapture.plugins.size() - remaining >= visiblePlugins)
                        continue;

                    juce::String status;
                    switch (freshness)
                    {
                        case project::PluginFreshness::changeReported:
                            status = plugin.capturedAt.toMilliseconds() > 0
                                         ? TRANS ("Change reported after the last known capture")
                                         : TRANS ("Change reported, capture time unknown");
                            break;
                        case project::PluginFreshness::unknown:        status = TRANS ("Freshness unknown"); break;
                        case project::PluginFreshness::notLoaded:      status = TRANS ("Plugin was not loaded"); break;
                        case project::PluginFreshness::captured:       status = TRANS ("No changes reported since capture"); break;
                    }
                    switch (plugin.outcome)
                    {
                        case project::PluginCaptureOutcome::valid:
                            status += " / " + TRANS ("State payload recognised");
                            break;
                        case project::PluginCaptureOutcome::failed:
                            status = TRANS ("Plugin state capture failed");
                            break;
                        case project::PluginCaptureOutcome::empty:
                            status = TRANS ("Plugin returned an empty state");
                            break;
                        case project::PluginCaptureOutcome::reused:
                            status += " / " + TRANS ("State reused");
                            break;
                        case project::PluginCaptureOutcome::unknown:
                            break;
                    }
                    if (plugin.hasRetainedState)
                        status += " / " + TRANS ("Previous plugin state retained in the backup");
                    else if (plugin.retentionOmitted)
                        status += " / " + TRANS ("Previous plugin state did not fit in the backup");
                    message += "\n" + plugin.name.substring (0, 64) + " [" + plugin.id.substring (0, 32) + "] "
                               + juce::String::fromUTF8 (" · ") + status;
                    if (plugin.capturedAt.toMilliseconds() > 0)
                        message += " (" + plugin.capturedAt.formatted ("%d/%m/%Y %H:%M:%S") + ")";
                    --remaining;
                }
            if (remaining > 0)
                message += "\n" + TRANS ("{COUNT} more plugin instances").replace ("{COUNT}", juce::String (remaining));
        }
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

    juce::AlertWindow::showAsync (options, [pending, canCopy, offersRetainedStates, retainedCount,
                                             safe = juce::Component::SafePointer<juce::Component> (&owner),
                                             openSafely = std::move (openSafely)] (int button)
    {
        if (session == nullptr)
            return;

        session->dialogVisible = false;
        if (canCopy && button == 1)
        {
            if (! offersRetainedStates || safe == nullptr)
            {
                copyPending (pending, safe, openSafely);
                return;
            }

            session->dialogVisible = true;
            const auto select = juce::MessageBoxOptions()
                                    .withTitle (TRANS ("Recover plugin states"))
                                    .withMessage (TRANS ("Choose which plugin states to use in the recovered copy.") + "\n\n"
                                                  + TRANS ("{COUNT} plugin instances would use their retained previous state, all together. Every other plugin keeps the state saved in the backup.")
                                                        .replace ("{COUNT}", juce::String (retainedCount)))
                                    .withButton (TRANS ("Use states from the backup"), 1)
                                    .withButton (TRANS ("Use retained previous states"), 2)
                                    .withButton (TRANS ("Cancel"), 0)
                                    .withAssociatedComponent (filedialogs::owner (safe.getComponent()));
            juce::AlertWindow::showAsync (select, [pending, safe, openSafely] (int choice)
            {
                if (session == nullptr)
                    return;
                session->dialogVisible = false;
                if (choice == 1 || choice == 2)
                    copyPending (pending, safe, openSafely, choice == 2);
            });
        }
        else if (button == 2)
            forget (pending.marker);
    });
}
}
