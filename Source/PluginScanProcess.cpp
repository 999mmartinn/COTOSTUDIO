#include "PluginScanProcess.h"
#include "PluginScanCatalog.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <thread>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>

extern char** environ;

namespace pluginscan
{
namespace
{
using Clock = std::chrono::steady_clock;
constexpr int protocolVersion = 1;
constexpr int maxResultBytes = 2 * 1024 * 1024;
constexpr size_t maxLogBytes = 32 * 1024;
constexpr int resultWriteError = 74;

struct JobDirectory
{
    JobDirectory()
    {
        char name[] = "/tmp/cotoscan.XXXXXXXX";
        if (auto* path = mkdtemp (name))
            file = juce::File (path);
    }

    ~JobDirectory()
    {
        if (file != juce::File())
            file.deleteRecursively();
    }

    juce::File file;
};

void addBind (juce::StringArray& args, const juce::String& mode, const juce::File& file)
{
    args.addArray ({ mode, file.getFullPathName(), file.getFullPathName() });
}

struct Process
{
    ~Process()
    {
        if (pid > 0)
            stop();
        if (pipe >= 0)
            close (pipe);
    }

    int start (const juce::StringArray& args)
    {
        int fds[2];
        if (pipe2 (fds, O_CLOEXEC) != 0)
            return errno;
        const auto flags = fcntl (fds[0], F_GETFL);
        if (flags == -1 || fcntl (fds[0], F_SETFL, flags | O_NONBLOCK) == -1)
        {
            const auto error = errno;
            close (fds[0]);
            close (fds[1]);
            return error;
        }

        std::vector<std::string> strings;
        for (const auto& arg : args)
            strings.push_back (arg.toStdString());

        std::vector<char*> argv;
        for (auto& arg : strings)
            argv.push_back (arg.data());
        argv.push_back (nullptr);

        posix_spawn_file_actions_t actions;
        auto error = posix_spawn_file_actions_init (&actions);
        if (error == 0)
        {
            error = posix_spawn_file_actions_addopen (&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
            if (error == 0)
                error = posix_spawn_file_actions_adddup2 (&actions, fds[1], STDERR_FILENO);
            if (error == 0)
                error = posix_spawn_file_actions_adddup2 (&actions, fds[1], STDOUT_FILENO);
            if (error == 0)
                error = posix_spawn_file_actions_addclosefrom_np (&actions, 3);
            if (error == 0)
                error = posix_spawnp (&pid, argv.front(), &actions, nullptr, argv.data(), environ);
            posix_spawn_file_actions_destroy (&actions);
        }

        close (fds[1]);
        if (error != 0)
        {
            close (fds[0]);
            pid = -1;
            return error;
        }

        pipe = fds[0];
        return 0;
    }

    void collect()
    {
        if (pipe < 0)
            return;

        char chunk[4096];
        // Bound each drain so continuous output cannot starve the deadline check.
        for (int i = 0; i < 16; ++i)
        {
            const auto count = read (pipe, chunk, sizeof chunk);
            if (count <= 0)
                break;
            output.append (chunk, static_cast<size_t> (count));
            if (output.size() > maxLogBytes)
                output.erase (0, output.size() - maxLogBytes);
        }
    }

    int poll()
    {
        const auto result = waitpid (pid, &status, WNOHANG);
        if (result > 0)
        {
            hasStatus = true;
            pid = -1;
            return 1;
        }
        if (result < 0 && errno != EINTR)
        {
            pid = -1;
            return -1;
        }
        return 0;
    }

    bool stop()
    {
        if (pid <= 0)
            return true;
        // Bubblewrap owns a private PID namespace. Killing its supervising process
        // removes the namespace, including children that detached from the worker.
        kill (pid, SIGTERM);
        const auto until = Clock::now() + std::chrono::seconds (2);
        while (Clock::now() < until)
        {
            collect();
            if (poll() != 0)
                return true;
            juce::Thread::sleep (10);
        }

        kill (pid, SIGKILL);
        const auto killDeadline = Clock::now() + std::chrono::seconds (2);
        while (Clock::now() < killDeadline)
        {
            if (poll() != 0)
                return true;
            juce::Thread::sleep (10);
        }

        const auto orphan = std::exchange (pid, -1);
        std::thread ([orphan]
        {
            int ignored = 0;
            while (waitpid (orphan, &ignored, 0) < 0 && errno == EINTR) {}
        }).detach();
        return false;
    }

    pid_t pid = -1;
    int pipe = -1, status = 0;
    bool hasStatus = false;
    std::string output;
};

Outcome failure (juce::String status, juce::String reason)
{
    Outcome result;
    result.status = std::move (status);
    result.reason = std::move (reason);
    return result;
}
}

bool runWorker (const juce::StringArray& args, int& exitCode)
{
    if (args.isEmpty() || args[0] != "--plugin-scan-worker")
        return false;

    exitCode = 64;
    if (args.size() != 5 || args[1] != juce::String (protocolVersion)
        || (args[2] != "VST" && args[2] != "VST3")
        || ! juce::File::isAbsolutePath (args[3]) || ! juce::File::isAbsolutePath (args[4]))
        return true;

    const juce::File directory (args[4]);
    if (juce::SystemStats::getEnvironmentVariable ("COTO_SCAN_JOB", {}) != directory.getFileName()
        || ! directory.getChildFile ("ready").create().wasOk())
        return true;

    struct rlimit coreLimit { 0, 0 };
    setrlimit (RLIMIT_CORE, &coreLimit);

    juce::AudioPluginFormatManager formats;
    juce::addDefaultFormatsToManager (formats);
    juce::OwnedArray<juce::PluginDescription> found;
    for (auto* format : formats.getFormats())
        if (format->getName() == args[2])
        {
            format->findAllTypesForFile (found, args[3]);
            juce::XmlElement reply ("COTO_PLUGIN_SCAN");
            reply.setAttribute ("version", protocolVersion);
            reply.setAttribute ("job", directory.getFileName());
            reply.setAttribute ("format", args[2]);
            reply.setAttribute ("path", args[3]);
            for (auto* description : found)
                reply.addChildElement (description->createXml().release());

            exitCode = reply.writeTo (directory.getChildFile ("result.xml")) ? 0 : resultWriteError;
            return true;
        }

    return true;
}

Outcome scanModule (const juce::File& module, const juce::String& format,
                    const juce::File& settings, bool slow, const std::atomic<bool>& cancel, int scanSeconds)
{
    if (cancel.load())
        return failure ("cancelled", "Scan cancelled");

    JobDirectory job;
    if (job.file == juce::File())
        return failure ("infrastructure", "Could not create a private scan directory");

    const auto runtime = job.file.getChildFile ("run");
    if (runtime.createDirectory().failed())
        return failure ("infrastructure", "Could not create a private scan runtime");

    const auto prefix = (settings != juce::File() ? settings : job.file).getChildFile ("PluginScanWine");
    if (prefix.isSymbolicLink() || prefix.createDirectory().failed())
        return failure ("infrastructure", "The private Wine scan prefix is unavailable");
    const auto wineModule = usesWine (module);
    const auto preparingPrefix = wineModule && ! prefix.getChildFile (".cotostudio-wine-initialised").existsAsFile();

    juce::StringArray args { "bwrap", "--unshare-pid", "--unshare-ipc", "--unshare-net",
                             "--die-with-parent", "--ro-bind", "/", "/", "--proc", "/proc",
                             "--dev", "/dev", "--tmpfs", "/dev/shm", "--tmpfs", "/tmp" };
    const juce::File desktopRuntime ("/run/user/" + juce::String (static_cast<int64_t> (getuid())));
    if (desktopRuntime.isDirectory())
        args.addArray ({ "--tmpfs", desktopRuntime.getFullPathName() });
    const auto executable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    const juce::File privateTmp ("/tmp");
    // The sandbox replaces /tmp. Explicitly mount inputs found there read-only.
    if (executable.isAChildOf (privateTmp))
        addBind (args, "--ro-bind", executable);
    if (module.isAChildOf (privateTmp))
    {
        addBind (args, "--ro-bind-try", module);
        if (format == "VST")
            addBind (args, "--ro-bind-try", module.withFileExtension ("dll"));
    }
    addBind (args, "--bind", job.file);
    addBind (args, "--bind", prefix);
    args.addArray ({ "--setenv", "XDG_RUNTIME_DIR", runtime.getFullPathName(),
                     "--setenv", "WINEPREFIX", prefix.getFullPathName(),
                     "--setenv", "COTO_SCAN_WINE", wineModule ? "1" : "0",
                     "--setenv", "TMPDIR", job.file.getFullPathName(),
                     "--setenv", "COTO_SCAN_JOB", job.file.getFileName(),
                     "--unsetenv", "WAYLAND_DISPLAY", "--unsetenv", "DBUS_SESSION_BUS_ADDRESS",
                     "--unsetenv", "YABRIDGE_DEBUG_FILE", "--unsetenv", "XAUTHORITY",
                     "--setenv", "DISPLAY", ":77", "--setenv", "LIBGL_ALWAYS_SOFTWARE", "1" });
    if (juce::File ("/usr/share/glvnd/egl_vendor.d/50_mesa.json").existsAsFile())
        args.addArray ({ "--setenv", "__EGL_VENDOR_LIBRARY_FILENAMES",
                         "/usr/share/glvnd/egl_vendor.d/50_mesa.json" });

    // A loader may initialise a GUI or show a dialog. Its X socket lives in the same private
    // namespace as Wine and is removed when the worker exits. File paths are positional arguments.
    args.addArray ({ "--", "/bin/sh", "-c", R"sh(
ulimit -c 0
mkdir -m 1777 -p /tmp/.X11-unix || exit 70
Xvfb :77 -displayfd 3 -screen 0 1280x800x24 -nolisten tcp -noreset -ac 3>"$TMPDIR/display-ready" &
display_pid=$!
while [ ! -s "$TMPDIR/display-ready" ]; do
    kill -0 "$display_pid" 2>/dev/null || exit 70
    sleep 0.05
done
if [ "$COTO_SCAN_WINE" != 1 ]; then
    exec "$@"
fi
wine=${WINELOADER:-wine}
server=${WINESERVER:-wineserver}
case "$wine" in
    /*) if [ -z "$WINESERVER" ] && [ -x "${wine%/*}/wineserver" ]; then server="${wine%/*}/wineserver"; fi ;;
esac
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-mscoree,mshtml=}"
if [ ! -f "$WINEPREFIX/.cotostudio-wine-initialised" ]; then
    "$wine" wineboot.exe --init || exit 71
    "$server" -k
    "$server" -w || exit 71
    touch "$WINEPREFIX/.cotostudio-wine-initialised" || exit 71
fi
"$@"
status=$?
touch "$TMPDIR/worker-exited"
timeout --kill-after=1s 2s "$server" -k
timeout --kill-after=1s 2s "$server" -w
exit "$status"
)sh", "coto-plugin-scan", executable.getFullPathName(),
                     "--plugin-scan-worker", juce::String (protocolVersion), format,
                     module.getFullPathName(), job.file.getFullPathName() });

    const auto started = Clock::now();
    Process process;
    if (const auto error = process.start (args); error != 0)
        return failure ("infrastructure", "Could not start the isolated scanner (" + juce::String (error) + ")");

    Outcome result;
    bool ready = false;
    auto deadline = started + std::chrono::seconds (preparingPrefix ? 45 : 10);
    bool windingDown = false;
    for (;;)
    {
        process.collect();
        if (cancel.load())
        {
            result = failure ("cancelled", "Scan cancelled");
            if (! process.stop())
                result = failure ("infrastructure", "Could not confirm termination of the isolated scanner");
            break;
        }

        if (! ready && job.file.getChildFile ("ready").existsAsFile())
        {
            ready = true;
            deadline = Clock::now() + std::chrono::seconds (slow ? 90 : scanSeconds);
        }
        if (ready && ! windingDown && job.file.getChildFile ("worker-exited").existsAsFile())
        {
            windingDown = true;
            deadline = Clock::now() + std::chrono::seconds (7);
        }

        const auto polled = process.poll();
        if (polled != 0)
        {
            if (polled < 0 || ! ready)
                result = failure ("infrastructure", preparingPrefix ? "Could not prepare the isolated Wine prefix"
                                                                    : "The isolated scanner did not start");
            else if (WIFEXITED (process.status) && WEXITSTATUS (process.status) == resultWriteError)
                result = failure ("infrastructure", "Could not write the isolated scan result");
            else if (! WIFEXITED (process.status) || WEXITSTATUS (process.status) != 0)
                result = failure ("failed", "The scanner exited during plugin initialisation");
            break;
        }

        if (Clock::now() >= deadline)
        {
            if (windingDown)
                result = failure ("infrastructure", "The isolated Wine server did not stop");
            else if (ready)
                result = failure ("timeout", "Plugin initialisation timed out");
            else
                result = failure ("infrastructure", preparingPrefix ? "The isolated Wine prefix preparation timed out"
                                                                    : "Scanner startup timed out");
            if (! process.stop())
                result = failure ("infrastructure", "Could not confirm termination of the isolated scanner");
            break;
        }
        juce::Thread::sleep (10);
    }
    process.collect();
    const auto output = juce::String::fromUTF8 (process.output.data(), static_cast<int> (process.output.size()));
    // Keep diagnostic categories. Vendor stdout may include personal or activation data.
    if (output.containsIgnoreCase ("c000007b"))
        result.log = "Wine rejected the host executable (c000007b)";
    else if (output.containsIgnoreCase ("LoadLibrary") || output.containsIgnoreCase ("LoadLibray"))
        result.log = "Wine reported a module loading error (LoadLibrary)";
    else if (output.containsIgnoreCase ("Wine host process has exited unexpectedly"))
        result.log = "The Wine host exited before connecting to yabridge";
    else if (output.containsIgnoreCase ("bwrap:"))
        result.log = "Bubblewrap could not start the scan sandbox";

    result.elapsedMs = static_cast<int> (std::chrono::duration_cast<std::chrono::milliseconds> (Clock::now() - started).count());
    if (process.hasStatus && WIFEXITED (process.status))
        result.exitCode = WEXITSTATUS (process.status);
    else if (process.hasStatus && WIFSIGNALED (process.status))
        result.exitCode = 128 + WTERMSIG (process.status);

    for (const auto& line : juce::StringArray::fromLines (output))
    {
        if (line.contains ("import_dll Library ") && line.containsIgnoreCase ("not found"))
        {
            const auto library = line.fromFirstOccurrenceOf ("import_dll Library ", false, false)
                                     .upToFirstOccurrenceOf (" ", false, false);
            if (library.length() <= 100 && library.containsOnly ("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"))
                result.log << "\nMissing Wine import: " << library;
        }
    }

    if (output.containsIgnoreCase ("Unhandled exception"))
        result.log << "\nWine reported an unhandled exception";

    if (result.status.isNotEmpty())
    {
        if (result.status == "failed" && result.exitCode == 134)
            result.reason = "Plugin scanner aborted (SIGABRT)";
        if (result.status == "failed" && result.exitCode == 139)
            result.reason = "Plugin scanner fault (SIGSEGV)";
        return result;
    }

    const auto replyFile = job.file.getChildFile ("result.xml");
    if (! replyFile.exists())
    {
        result.status = "failed";
        result.reason = "The plugin ended the isolated scanner before it returned a result";
        return result;
    }
    if (replyFile.getSize() > 0 && replyFile.getSize() <= maxResultBytes)
        if (auto xml = juce::parseXML (replyFile); xml != nullptr && xml->hasTagName ("COTO_PLUGIN_SCAN")
            && xml->getIntAttribute ("version") == protocolVersion
            && xml->getStringAttribute ("job") == job.file.getFileName()
            && xml->getStringAttribute ("format") == format
            && xml->getStringAttribute ("path") == module.getFullPathName())
        {
            for (const auto* child : xml->getChildIterator())
            {
                juce::PluginDescription type;
                if (type.loadFromXml (*child) && type.pluginFormatName == format
                    && type.fileOrIdentifier == module.getFullPathName())
                    result.types.add (std::move (type));
                else
                {
                    result.types.clear();
                    break;
                }
            }

            if (result.types.size() == xml->getNumChildElements())
            {
                result.status = result.types.isEmpty() ? "failed" : "valid";
                if (result.types.isEmpty())
                    result.reason = "No plugin classes could be loaded";
                return result;
            }
        }

    result.status = "infrastructure";
    result.reason = "The isolated scanner returned an invalid response";
    return result;
}
}
