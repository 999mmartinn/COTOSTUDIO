#pragma once
#include "ReferenceDefaults.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <cerrno>
#include <chrono>
#include <mutex>
#include <thread>
#include <atomic>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>

namespace pocket::direct
{
using Clock = std::chrono::steady_clock;
constexpr int port = 47826;

inline bool address (const String& ip, in_addr& out)
{
    return inet_pton (AF_INET, ip.toRawUTF8(), &out) == 1
        && (ntohl (out.s_addr) >> 22) == 401; // 100.64.0.0/10
}

inline String numeric (in_addr a)
{
    char bytes[INET_ADDRSTRLEN] {};
    return inet_ntop (AF_INET, &a, bytes, sizeof bytes) ? String (bytes) : String();
}

inline String tunnel (String match = {})
{
    ifaddrs* list = nullptr;
    if (getifaddrs (&list) != 0) return {};
    String found;
    for (auto* i = list; i; i = i->ifa_next)
    {
        if (! i->ifa_addr || i->ifa_addr->sa_family != AF_INET || ! (i->ifa_flags & IFF_UP)) continue;
       #if JUCE_LINUX
        if (String (i->ifa_name) != "tailscale0") continue;
       #else
        if (! String (i->ifa_name).startsWith ("utun")) continue;
       #endif
        const auto ip = numeric (((sockaddr_in*) i->ifa_addr)->sin_addr);
        in_addr a {};
        if ((match.isEmpty() || match == ip) && address (ip, a)) { found = ip; break; }
    }
    freeifaddrs (list);
    return found;
}

struct Socket
{
    explicit Socket (int s) : fd (s) {}
    Socket (const Socket&) = delete;
    ~Socket() { if (fd >= 0) ::close (fd); }
    bool prepare()
    {
        if (fd < 0 || fcntl (fd, F_SETFL, O_NONBLOCK) < 0 || fcntl (fd, F_SETFD, FD_CLOEXEC) < 0) return false;
       #if JUCE_IOS
        int one = 1;
        if (setsockopt (fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one)) return false;
       #endif
        return true;
    }
    const int fd;
};

// One worker, one connection, one version. Only the message thread grants consent.
struct Job
{
    struct State { String message, code; File received; bool done = false; };
    std::mutex lock;
    State state;
    std::atomic<bool> stop { false }, approved { false };
    std::atomic<int> percent { -1 };
    Clock::time_point deadline;

    State snapshot() { std::lock_guard guard (lock); return state; }
    void show (String text, String code = {})
    {
        std::lock_guard guard (lock);
        state.message = text;
        state.code = code;
    }

    bool ready (int fd, short event, Clock::time_point until) const
    {
        while (! stop && Clock::now() < until)
        {
            pollfd p { fd, event, 0 };
            const int n = ::poll (&p, 1, 100);
            if (n > 0) return (p.revents & event) != 0;
            if (n < 0 && errno != EINTR) break;
        }
        return false;
    }

    bool io (int fd, bool writing, void* data, size_t size, int seconds = 30)
    {
        auto* p = static_cast<char*> (data);
        auto until = std::min (deadline, Clock::now() + std::chrono::seconds (seconds));
        while (size)
        {
            if (! ready (fd, writing ? POLLOUT : POLLIN, until)) return false;
           #if JUCE_LINUX
            constexpr int flags = MSG_NOSIGNAL;
           #else
            constexpr int flags = 0;
           #endif
            auto n = writing ? ::send (fd, p, size, flags) : ::recv (fd, p, size, 0);
            if (n < 0 && (errno == EAGAIN || errno == EINTR || errno == EWOULDBLOCK)) continue;
            if (n <= 0) return false;
            p += n;
            size -= (size_t) n;
        }
        return true;
    }

    bool number (int fd, bool writing, uint32_t& v)
    {
        auto word = htonl (v);
        if (! io (fd, writing, &word, sizeof word)) return false;
        v = ntohl (word);
        return true;
    }

    Result pair (int fd, bool sending, String peer)
    {
        auto fail = Result::fail ("Pairing failed. Check direction and retry.");
        // Bind the comparison to both tunnel endpoints and the transfer direction.
        sockaddr_in local {};
        socklen_t len = sizeof local;
        if (getsockname (fd, (sockaddr*) &local, &len) != 0) return fail;
        const auto here = numeric (local.sin_addr);
        in_addr a {};
        if (tunnel (here).isEmpty() || ! address (peer, a)) return fail;
        const auto sender = sending ? here : peer, receiver = sending ? peer : here;
        uint32_t mode = sending ? 0x43500101 : 0x43500102, remote = 0;
        if (! number (fd, true, mode) || ! number (fd, false, remote)
            || remote != (mode ^ 3u)) return fail;
        // Commit before revealing either nonce. Never send the comparison code.
        unsigned char nonce[32], other[32], hash[32];
        Socket random (::open ("/dev/urandom", O_RDONLY | O_CLOEXEC));
        if (random.fd < 0 || ::read (random.fd, nonce, sizeof nonce) != sizeof nonce) return fail;
        auto commitment = SHA256 (nonce, sizeof nonce).getRawData();
        if (! io (fd, true, commitment.getData(), 32) || ! io (fd, false, hash, 32)
            || ! io (fd, true, nonce, 32) || ! io (fd, false, other, 32)
            || SHA256 (other, 32).getRawData() != MemoryBlock (hash, 32)) return fail;
        auto proof = sender + ">" + receiver + ":" + String::toHexString (sending ? nonce : other, 32, 0)
                   + ":" + String::toHexString (sending ? other : nonce, 32, 0);
        const auto code = SHA256 (proof.toRawUTF8(), proof.getNumBytesAsUTF8()).toHexString().substring (0, 8).toUpperCase();
        approved = false;
        show ((sending ? "Send to " : "Receive from ") + peer + "\nCheck both screens", code.substring (0, 4) + " " + code.substring (4));
        deadline = Clock::now() + std::chrono::seconds (90);
        while (! approved && ! stop && Clock::now() < deadline)
        {
            pollfd p { fd, 0, 0 };
            if (::poll (&p, 1, 100) > 0) return fail;
        }
        char yes = 'Y';
        if (! approved || ! io (fd, true, &yes, 1) || ! io (fd, false, &yes, 1, 90) || yes != 'Y')
            return Result::fail ("Pairing cancelled or timed out.");
        deadline = Clock::time_point::max(); // Per-operation idle limits during streaming.
        return Result::ok();
    }

    Result exchange (int fd, bool sending, const File& path, File& received)
    {
        using P = PocketProject;
        const auto fail = Result::fail ("Transfer incomplete. Check destination before retrying.");
        const auto bad = Result::fail ("Invalid project or file size.");
        const auto id = Uuid().toString();
        const auto folder = sending ? path : path.getChildFile (".pending-" + id);
        struct Pending
        {
            File dir;
            bool owned = false;
            ~Pending() { if (owned) dir.deleteRecursively(); }
        } pending { folder };
        std::vector<File> files;
        String seal;
        uint32_t count = 0, total = 0;
        show (sending ? "Checking source..." : "Waiting for project...");
        if (sending)
        {
            if (! path.hasFileExtension ("pocket")) return bad;
            P check;
            check.controls = referenceDefaults();
            if (auto r = check.read (folder); r.failed()) return r;
            files = { folder.getChildFile ("Project.txt"), folder.getChildFile ("SHA256"), folder.getChildFile ("Beat.wav") };
            seal = files[1].loadFileAsString();
            files.insert (files.end(), check.takes.begin(), check.takes.end());
            count = (uint32_t) files.size();
            int64 sum = 0;
            for (auto& f : files) sum += f.getSize();
            if (sum <= 0 || sum > P::maxProject + P::maxManifest + 64 || ! P::validHash (seal.toStdString())) return bad;
            total = (uint32_t) sum;
        }
        // Allow a slow source to validate large projects before the first header.
        uint32_t first = htonl (count);
        if (! io (fd, sending, &first, sizeof first, 600) || ! number (fd, sending, total)) return fail;
        count = ntohl (first);
        if (count < 3 || count > P::maxTakes + 3 || total == 0 || total > P::maxProject + P::maxManifest + 64) return bad;
        if (! sending)
        {
            for (auto parent = path; parent != parent.getParentDirectory(); parent = parent.getParentDirectory())
                if (parent.hasFileExtension ("pocket")) return Result::fail ("Choose a folder outside a project.");
            if (path.isSymbolicLink() || path.createDirectory().failed()
                || path.getBytesFreeOnVolume() < (int64) total + 1048576
                || ::mkdir (folder.getFullPathName().toRawUTF8(), 0700) != 0)
                return Result::fail ("Choose a writable parent with more space.");
            pending.owned = true;
        }
        show (sending ? "Sending..." : "Receiving...");
        uint32_t done = 0;
        HeapBlock<char> buffer (65536);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto limit = i == 0 ? P::maxManifest : i == 1 ? 64 : P::maxAudio;
            uint32_t size = 0;
            if (sending)
            {
                if (! P::regular (files[i], limit)) return bad;
                size = (uint32_t) files[i].getSize();
                if (i >= 3 && files[i].getFileName().endsWith (".partial.wav")) size |= 0x80000000u;
            }
            if (! number (fd, sending, size)) return fail;
            const bool partial = (size >> 31) != 0;
            size &= 0x7fffffffu;
            if ((partial && i < 3) || ! size || size > limit || (i == 1 && size != 64) || size > total - done) return bad;
            if (! sending)
                files.push_back (i >= 3 ? P::takeFile (folder, (int) i - 3, partial)
                    : folder.getChildFile (i == 0 ? "Project.txt" : i == 1 ? "SHA256" : "Beat.wav"));
            auto& file = files[i];
            Socket stream (::open (file.getFullPathName().toRawUTF8(), O_CLOEXEC | O_NOFOLLOW |
                                   (sending ? O_RDONLY | O_NONBLOCK : O_WRONLY | O_CREAT | O_EXCL), 0600));
            struct stat st {};
            if (stream.fd < 0 || fstat (stream.fd, &st) || ! S_ISREG (st.st_mode)
                || (sending && st.st_size != size)) return fail;
            while (size)
            {
                auto n = std::min (size, 65536u);
                if ((sending && ::read (stream.fd, buffer.get(), n) != n)
                    || ! io (fd, sending, buffer.get(), n)
                    || (! sending && ::write (stream.fd, buffer.get(), n) != n)) return fail;
                size -= n;
                done += n;
                percent = (int) ((uint64_t) done * 100 / total);
            }
            if (! sending && ::fsync (stream.fd) != 0) return fail;
        }
        if (done != total || stop) return fail;
        percent = -1;
        show ("Verifying copy...");
        if (! sending)
        {
            P check;
            check.controls = referenceDefaults();
            if (auto r = check.read (folder); r.failed()) return r;
            if (check.takes.size() + 3 != count || ! P::syncPath (folder)) return fail;
            seal = files[1].loadFileAsString();
            const auto dest = path.getChildFile (Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S")
                           + " " + File::createLegalFileName (check.base->name).substring (0, 36)
                           + " " + id.substring (0, 8) + ".pocket");
            if (stop || ! P::validHash (seal.toStdString())) return fail;
           #if JUCE_LINUX
            if (::renameat2 (AT_FDCWD, folder.getFullPathName().toRawUTF8(), AT_FDCWD,
                             dest.getFullPathName().toRawUTF8(), RENAME_NOREPLACE) != 0) return fail;
           #else
            if (::renamex_np (folder.getFullPathName().toRawUTF8(), dest.getFullPathName().toRawUTF8(), RENAME_EXCL) != 0) return fail;
           #endif
            pending.owned = false;
            received = dest;
            if (! P::syncPath (path)) return Result::fail ("Copy created. Disk sync unconfirmed.");
        }
        char receipt[64] {};
        if (! sending) std::memcpy (receipt, seal.toRawUTF8(), 64);
        if (! io (fd, ! sending, receipt, 64, 120 + (int) (total / (4 * 1024 * 1024))) || (sending && std::memcmp (receipt, seal.toRawUTF8(), 64)))
            return Result::fail (sending ? "Receipt missing. Check the other device." : "Copy verified. Receipt not sent.");
        return Result::ok();
    }

    Result run (bool server, bool sending, File path, String host, File& received)
    {
        const auto error = Result::fail ("Check Tailscale, PC address and retry.");
        Socket s (::socket (AF_INET, SOCK_STREAM, 0));
        sockaddr_in endpoint {};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons (port);
        if (! s.prepare()) return error;
        if (server) host = tunnel();
        if (! address (host, endpoint.sin_addr)) return error;
        auto transfer = [&] (int fd, String peer)
        {
            deadline = Clock::now() + std::chrono::seconds (15);
            if (auto r = pair (fd, sending, peer); r.failed()) return r;
            return exchange (fd, sending, path, received);
        };
       #if JUCE_LINUX
        if (server)
        {
            int one = 1;
            if (setsockopt (s.fd, SOL_SOCKET, SO_BINDTODEVICE, "tailscale0", sizeof ("tailscale0"))
                || setsockopt (s.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one)
                || ::bind (s.fd, (sockaddr*) &endpoint, sizeof endpoint) || ::listen (s.fd, 1)) return error;
            show ("PC address\n" + host + "\nConnect from Pocket within 3 minutes.");
            if (! ready (s.fd, POLLIN, Clock::now() + std::chrono::minutes (3)))
                return Result::fail ("No connection. Start again.");
            sockaddr_in remote {};
            socklen_t len = sizeof remote;
            Socket client (::accept (s.fd, (sockaddr*) &remote, &len));
            if (! client.prepare()) return error;
            return transfer (client.fd, numeric (remote.sin_addr));
        }
       #endif
        show ("Connecting...");
        if (tunnel().isEmpty()) return error;
       #if JUCE_IOS
        endpoint.sin_len = sizeof endpoint;
       #endif
        if (::connect (s.fd, (sockaddr*) &endpoint, sizeof endpoint) != 0 && errno != EINPROGRESS) return error;
        int status = 0;
        socklen_t length = sizeof status;
        if (! ready (s.fd, POLLOUT, Clock::now() + std::chrono::seconds (12))
            || getsockopt (s.fd, SOL_SOCKET, SO_ERROR, &status, &length) || status) return error;
        return transfer (s.fd, host);
    }
};
}
