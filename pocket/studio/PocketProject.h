#pragma once
#include "Clip.h"
#include <juce_cryptography/juce_cryptography.h>
#include <sstream>
#include <iomanip>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

namespace pocket
{
// Disk work only. Never share mutable editor state with the worker.
struct PocketProject
{
    std::shared_ptr<Clip> base, voice;
    String beatHash;
    std::vector<File> takes;
    std::vector<String> hashes;
    std::map<int, TrackEdit> tracks;
    int selected = -1;

    struct Control
    {
        std::string key;
        double value, lo, hi, step;
        bool valid (double v) const
        {
            if (! std::isfinite (v) || v < lo - 1.e-8 || v > hi + 1.e-8) return false;
            if (step <= 0) return true;
            const auto ticks = (v - lo) / step;
            return std::abs (ticks - std::round (ticks)) < 1.e-6;
        }
    };
    std::vector<Control> controls;
    static constexpr int maxTakes = 128;
    static constexpr int64 maxAudio = 128 * 1024 * 1024;
    static constexpr int64 maxProject = 2LL * 1024 * 1024 * 1024;
    static constexpr int maxManifest = 1024 * 1024;

    static bool regular (const File& f, int64 limit)
    {
        struct stat st {};
        return ::lstat (f.getFullPathName().toRawUTF8(), &st) == 0 && S_ISREG (st.st_mode)
            && st.st_size > 0 && st.st_size <= limit;
    }

    static bool syncPath (const File& f)
    {
        const int fd = ::open (f.getFullPathName().toRawUTF8(), O_RDONLY | O_NOFOLLOW);
        if (fd < 0) return false;
        const bool ok = ::fsync (fd) == 0;
        return ::close (fd) == 0 && ok;
    }

    static bool validHash (const std::string& hash)
    {
        return hash.size() == 64 && hash.find_first_not_of ("0123456789abcdef") == std::string::npos;
    }

    static String digest (const File& f)
    {
        if (! regular (f, maxAudio)) return {};
        FileInputStream in (f);
        const auto size = in.getTotalLength();
        if (! in.openedOk() || size <= 0 || size > maxAudio) return {};
        SHA256 hash (in, size);
        return in.getPosition() == size && in.getStatus().wasOk() ? hash.toHexString() : String();
    }

    static File takeFile (const File& dir, int i, bool partial)
    {
        return dir.getChildFile ("Take-" + String (i + 1) + (partial ? ".partial.wav" : ".wav"));
    }

    static bool validAudio (const Clip& clip)
    {
        for (int c = 0; c < clip.data.getNumChannels(); ++c)
        {
            const auto* p = clip.data.getReadPointer (c);
            for (int i = 0; i < clip.data.getNumSamples(); ++i)
                if (! std::isfinite (p[i])) return false;
        }
        return true;
    }

    static bool readAudio (const File& f, const String& hash, Clip& clip)
    {
        return hash.length() == 64 && digest (f) == hash && clip.read (URL (f)).wasOk()
            && validAudio (clip) && digest (f) == hash;
    }

    // Only fixed child names are read. The displayed beat name is never used as a path.
    enum class ReadMode { studio, dryTransfer };
    Result read (const File& dir, ReadMode mode = ReadMode::studio)
    {
        const auto invalid = Result::fail ("Damaged or unsupported project");
        const auto manifest = dir.getChildFile ("Project.txt");
        const auto seal = dir.getChildFile ("SHA256");
        if (! dir.isDirectory() || dir.isSymbolicLink() || ! regular (manifest, maxManifest)
            || ! regular (seal, 64) || seal.getSize() != 64) return invalid;
        MemoryBlock bytes;
        if (! manifest.loadFileAsData (bytes) || bytes.getSize() > maxManifest
            || SHA256 (bytes).toHexString() != seal.loadFileAsString()) return invalid;
        std::istringstream input (std::string ((const char*) bytes.getData(), bytes.getSize()));
        input.imbue (std::locale::classic());
        std::string magic, name, hash;
        int count = 0;
        if (! (input >> magic >> count >> selected >> std::quoted (name) >> hash)
            || magic != "Pocket-1" || count < 0 || count > maxTakes || selected < -1 || selected >= count
            || (count > 0 && selected < 0) || name.empty() || name.size() > 1024 || name.find (char (0)) != std::string::npos
            || ! CharPointer_UTF8::isValidString (name.c_str(), (int) name.size())
            || ! validHash (hash)) return invalid;
        // The Linux bridge consumes only the two mix faders. The remaining
        // Pocket-1 DSP settings are never applied to a desktop session.
        if (mode == ReadMode::dryTransfer)
            controls = { { "beat", 0, -60, 6, 0 }, { "vocal", 0, -60, 6, 0 } };
        for (auto& control : controls)
        {
            std::string key;
            double v = 0;
            if (! (input >> std::quoted (key) >> v) || key != control.key || ! control.valid (v)) return invalid;
            control.value = v;
        }
        if (mode == ReadMode::dryTransfer)
        {
            for (int i = 2; i < 108; ++i)
            {
                std::string key;
                double v;
                if (! (input >> std::quoted (key) >> v) || key.empty() || ! std::isfinite (v)) return invalid;
            }
        }
        base = std::make_shared<Clip>();
        const auto beat = dir.getChildFile ("Beat.wav");
        if (! readAudio (beat, String (hash), *base)) return Result::fail ("Missing or damaged beat");
        beatHash = String (hash);
        base->name = String::fromUTF8 (name.c_str());
        int layers = 0;
        int64 pinned = 0, total = beat.getSize();
        for (int i = 0; i < count; ++i)
        {
            int index, db, n;
            bool partial, layer, muted;
            if (! (input >> partial >> hash >> layer >> muted >> db >> n >> index)
                || ! validHash (hash) || db < -48 || db > 6 || n < 1 || n > 64 || index < 0 || index >= n)
                return invalid;
            const auto f = takeFile (dir, i, partial);
            if (! regular (f, maxAudio) || (total += f.getSize()) > maxProject) return invalid;
            auto audio = std::make_shared<Clip>();
            if (! readAudio (f, String (hash), *audio) || audio->data.getNumChannels() != 1)
                return Result::fail ("Missing or damaged take " + String (i + 1));
            const double length = jmin (base->length(), audio->length());
            auto& track = tracks.try_emplace (i, length).first->second;
            auto& edit = track.current;
            edit.index = index;
            edit.muted = muted;
            edit.db = db;
            edit.gain = std::pow (10.f, db / 20.f);
            edit.parts.resize ((size_t) n);
            double last = 0;
            for (auto& p : edit.parts)
            {
                if (! (input >> p.start >> p.source >> p.duration)
                    || ! std::isfinite (p.start + p.source + p.duration)
                    || p.start < 0 || p.start < last - 1.e-9 || p.source < 0 || p.duration <= 0
                    || p.source + p.duration > length + 1.e-9 || p.end() > base->length() + 1.e-9)
                    return invalid;
                last = p.end();
            }
            if (layer)
            {
                pinned += audio->data.getNumSamples();
                if (++layers > Arrangement::maxLayers || pinned > 28800000) return invalid;
                track.layer = audio;
            }
            if (i == selected) voice = audio;
            takes.push_back (f);
            hashes.emplace_back (hash);
        }
        if (! (input >> magic) || magic != "END" || ! (input >> std::ws).eof()) return invalid;
        return Result::ok();
    }

    Result save (const File& folder, File& saved) const
    {
        if (! base || takes.size() != hashes.size() || takes.size() > maxTakes)
            return Result::fail ("Check the beat and take count");
        if (folder.isSymbolicLink() || folder.createDirectory().failed())
            return Result::fail ("Cannot open Projects folder");
        int64 needed = 1024 * 1024 + (int64) base->data.getNumSamples() * base->data.getNumChannels() * 4;
        for (size_t i = 0; i < takes.size(); ++i)
        {
            if (! regular (takes[i], maxAudio) || hashes[i].length() != 64)
                return Result::fail ("Missing or unreadable take " + String ((int) i + 1));
            needed += takes[i].getSize();
        }
        if (needed > maxProject) return Result::fail ("Project exceeds 2 GB");
        const auto available = folder.getBytesFreeOnVolume();
        if (available >= 0 && available < needed) return Result::fail ("Not enough space for a new version");

        const String id = Uuid().toString();
        const auto staging = folder.getChildFile (".pending-" + id);
        const auto finalDir = folder.getChildFile (Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S")
            + " " + File::createLegalFileName (base->name).substring (0, 36) + " " + id.substring (0, 8) + ".pocket");
        const auto failed = Result::fail ("Version not saved. Check storage");
        if (::mkdir (staging.getFullPathName().toRawUTF8(), 0700) != 0) return failed;
        // Only clean the private staging directory created by this invocation.
        // Never sweep older pending saves or a published version.
        struct Pending
        {
            File dir;
            bool published = false;
            ~Pending() { if (! published) dir.deleteRecursively (false); }
        } pending { staging };
        const auto beat = staging.getChildFile ("Beat.wav");
        {
            std::unique_ptr<OutputStream> out = beat.createOutputStream();
            auto writer = WavAudioFormat().createWriterFor (out, AudioFormatWriterOptions{}
                .withSampleRate (base->rate).withNumChannels (base->data.getNumChannels()).withBitsPerSample (32));
            if (! writer || ! writer->writeFromAudioSampleBuffer (base->data, 0, base->data.getNumSamples())
                || ! writer->flush()) return failed;
        }
        std::ostringstream data;
        data.imbue (std::locale::classic());
        data << std::setprecision (17) << "Pocket-1 " << takes.size() << " " << selected << " "
             << std::quoted (base->name.toStdString()) << " " << digest (beat) << "\n";
        for (const auto& c : controls)
            data << std::quoted (c.key) << " " << c.value << "\n";
        for (size_t i = 0; i < takes.size(); ++i)
        {
            const bool partial = takes[i].getFileName().endsWith (".partial.wav");
            const auto file = takeFile (staging, (int) i, partial);
            if (hashes[i].length() != 64 || ! takes[i].copyFileTo (file) || digest (file) != hashes[i])
                return Result::fail ("Cannot verify take " + String ((int) i + 1));
            data << partial << " " << hashes[i] << " ";
            if (const auto it = tracks.find ((int) i); it != tracks.end())
            {
                const auto& edit = it->second.current;
                data << (it->second.layer != nullptr) << " " << edit.muted << " " << edit.db
                     << " " << edit.parts.size() << " " << edit.index << "\n";
                for (auto p : edit.parts)
                    data << p.start << " " << p.source << " " << p.duration << "\n";
            }
            else
            {
                // A retained interrupted recording may never have been selected.
                Clip clip;
                if (clip.read (URL (file)).failed()) return failed;
                data << "0 0 0 1 0\n0 0 " << jmin (base->length(), clip.length()) << "\n";
            }
        }
        data << "END\n";
        const auto text = data.str();
        const auto manifest = staging.getChildFile ("Project.txt");
        const auto hash = SHA256 (text.data(), text.size()).toHexString();
        if (text.size() > maxManifest || ! manifest.replaceWithData (text.data(), text.size())
            || ! staging.getChildFile ("SHA256").replaceWithData (hash.toRawUTF8(), 64)) return failed;
        PocketProject check;
        check.controls = controls;
        if (auto result = check.read (staging); result.failed()) return result;
        if (check.base->rate != base->rate || check.base->data.getNumSamples() != base->data.getNumSamples()
            || check.base->data.getNumChannels() != base->data.getNumChannels()) return failed;
        for (int ch = 0; ch < base->data.getNumChannels(); ++ch)
            if (std::memcmp (base->data.getReadPointer (ch), check.base->data.getReadPointer (ch),
                             (size_t) base->data.getNumSamples() * sizeof (float)) != 0) return failed;
        // Flush each newly written file before publishing the directory. A platform
        // that cannot sync directory entries must not report confirmed durability.
        if (! syncPath (beat) || ! syncPath (manifest) || ! syncPath (staging.getChildFile ("SHA256")))
            return failed;
        for (const auto& file : check.takes)
            if (! syncPath (file)) return failed;
        const bool staged = syncPath (staging);
        if (finalDir.exists() || ::rename (staging.getFullPathName().toRawUTF8(), finalDir.getFullPathName().toRawUTF8()) != 0)
            return failed;
        pending.published = true;
        saved = finalDir;
        if (! syncPath (folder) || ! staged)
            return Result::fail ("Version created. Disk sync unconfirmed");
        return Result::ok();
    }
};
}
