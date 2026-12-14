#include "ProjectTransfer.h"
#include "ProjectFile.h"
#include <filesystem>
#include <set>

namespace transfer
{
namespace
{
using namespace juce;
using Files = std::vector<std::pair<String, String>>;
constexpr int64 maxSong = 128 * 1024 * 1024;
constexpr int64 maxPackage = 8LL * 1024 * 1024 * 1024;
constexpr char magic[] = "COTOPACK1";
constexpr int digestLength = 64;
const String noBase = String::repeatedString ("0", digestLength);

bool digest (const String& s, int length = digestLength)
{
    return s.length() == length && s.containsOnly ("0123456789abcdef");
}

File baseFile (const File& song)
{
    return song.getSiblingFile (song.getFileName() + ".base");
}

bool reservedName (const String& name)
{
    auto stem = name.upToFirstOccurrenceOf (".", false, false).trimEnd().toUpperCase();
    return stem == "CON" || stem == "NUL" || stem == "PRN" || stem == "AUX"
        || (stem.length() == 4 && (stem.startsWith ("COM") || stem.startsWith ("LPT"))
            && (String ("0123456789").containsChar (stem[3])
                || stem[3] == 0xb9 || stem[3] == 0xb2 || stem[3] == 0xb3));
}

// Validate the full manifest before using any path supplied by a project.
bool manifest (const File& song, Files& files, String& error)
{
    if (! song.existsAsFile() || song.isSymbolicLink() || song.getSize() > maxSong)
        return false;

    ZipFile zip (song);
    std::map<String, String> xml;
    int64 remaining = maxSong;
    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto& entry = *zip.getEntry (i);
        const auto& name = entry.filename;
        if ((name != "song.xml" && name != "info.xml" && name != "audio.xml"
             && name != "retained-plugin-states.xml") || xml.count (name)
            || entry.isSymbolicLink || entry.uncompressedSize <= 0 || entry.uncompressedSize > remaining)
            return false;
        remaining -= entry.uncompressedSize;
        std::unique_ptr<InputStream> input (zip.createStreamForEntry (i));
        MemoryOutputStream data;
        if (! input || data.writeFromInputStream (*input, entry.uncompressedSize + 1) != entry.uncompressedSize)
            return false;
        auto text = data.toUTF8();
        if (text.getNumBytesAsUTF8() != (size_t) entry.uncompressedSize || text.containsIgnoreCase ("<!DOCTYPE"))
            return false;
        xml.emplace (name, text);
    }

    auto info = parseXML (xml["info.xml"]);
    auto audio = parseXML (xml["audio.xml"]);
    auto edit = parseXML (xml["song.xml"]);
    auto matches = [&] (const String& name, const String& attribute)
    {
        const auto& text = xml.at (name);
        return info->getStringAttribute (attribute) == SHA256 (text.toRawUTF8(), text.getNumBytesAsUTF8()).toHexString();
    };
    if (! info || ! info->hasTagName ("COTOSONG") || ! audio || ! audio->hasTagName ("AUDIO")
        || ! edit || ! edit->hasTagName ("EDIT") || ! info->getBoolAttribute ("withAudio")
        || info->getIntAttribute ("format") > project::formatVersion
        || info->getIntAttribute ("format") < 2 || info->getIntAttribute ("audioMissing", -1) != 0
        || ! matches ("song.xml", "songChecksum") || ! matches ("audio.xml", "audioChecksum")
        || info->hasAttribute ("retainedPluginStatesChecksum") != xml.contains ("retained-plugin-states.xml")
        || (xml.contains ("retained-plugin-states.xml")
            && ! matches ("retained-plugin-states.xml", "retainedPluginStatesChecksum")))
        return false;

    std::set<String> paths, hashes;
    for (auto* item : audio->getChildIterator())
    {
        auto path = item->getStringAttribute ("path");
        auto name = path.fromFirstOccurrenceOf ("/", false, false);
        auto hash = item->getStringAttribute ("hash");
        if (! item->hasTagName ("FILE") || ! digest (hash, 32)
            || ! (path.startsWith ("Audio/") || path.startsWith ("Takes/"))
            || ! name.endsWith (".flac") || name.length() <= 5 || name.containsAnyOf ("\\/:*?\"<>|\r\n\t")
            || reservedName (name) || ! paths.insert (path.toLowerCase()).second)
        {
            error = "Invalid or duplicate audio path (names must be distinct ignoring case): " + path;
            return false;
        }
        files.emplace_back (path, hash);
        hashes.insert (hash);
    }
    const auto covered = [&] (const auto& self, const XmlElement& node) -> bool
    {
        for (auto key : { "asset", "renderHash" })
            if (auto h = node.getStringAttribute (key); h.isNotEmpty() && ! hashes.count (h))
                return false;
        if (node.hasTagName ("ASSET") && ! hashes.count (node.getStringAttribute ("sid")))
            return false;
        for (auto* child : node.getChildIterator())
            if (! self (self, *child))
                return false;
        return true;
    };
    return covered (covered, *edit);
}

// Reserve the directory exclusively, including on case-insensitive filesystems.
bool reserve (const File& folder)
{
    std::error_code ec;
    auto path = reinterpret_cast<const char8_t*> (folder.getFullPathName().toRawUTF8());
    return std::filesystem::create_directory (std::filesystem::path (path), ec);
}

bool append (FileOutputStream& out, const File& file)
{
    FileInputStream in (file);
    auto n = in.getTotalLength();
    return in.openedOk() && n > 0 && n <= maxPackage - out.getPosition() - 8 - digestLength
        && out.writeInt64 (n) && out.writeFromInputStream (in, n) == n && out.getStatus().wasOk();
}

bool restore (FileInputStream& in, const File& file, int64 limit)
{
    auto n = in.readInt64();
    if (n <= 0 || n > limit || n > in.getNumBytesRemaining() - digestLength
        || file.exists() || file.isSymbolicLink())
        return false;
    FileOutputStream out (file);
    if (! out.openedOk() || out.writeFromInputStream (in, n) != n)
        return false;
    out.flush();
    return out.getStatus().wasOk();
}

bool appendDigest (const File& file, const String& hash)
{
    FileOutputStream out (file);
    if (! out.openedOk() || ! out.write (hash.toRawUTF8(), digestLength))
        return false;
    out.flush();
    return out.getStatus().wasOk();
}

// Only expose a recognised file extension after the entire transfer succeeds.
bool publish (const File& partial, const File& finalFile)
{
    return ! finalFile.exists() && ! finalFile.isSymbolicLink() && partial.moveFileTo (finalFile);
}

String readDigest (FileInputStream& in)
{
    char bytes[digestLength];
    return in.read (bytes, digestLength) == digestLength ? String::fromUTF8 (bytes, digestLength) : String();
}
}

bool isPortableCopy (const File& song)
{
    const auto base = baseFile (song);
    return base.existsAsFile() && ! base.isSymbolicLink() && base.getSize() == digestLength
        && digest (base.loadFileAsString());
}

juce::Result pack (const File& song, const File& folder)
{
    if (! song.existsAsFile() || song.isSymbolicLink() || song.getSize() > maxSong)
        return Result::fail ("Missing or invalid project file");
    auto revision = SHA256 (song).toHexString();
    Files files;
    String error = "Expected a complete saved project with valid audio references";
    if (! manifest (song, files, error))
        return Result::fail (error);
    auto base = baseFile (song);
    auto parent = noBase;
    if (base.exists() || base.isSymbolicLink())
    {
        if (base.isSymbolicLink() || base.getSize() != digestLength || ! digest (parent = base.loadFileAsString()))
            return Result::fail ("Invalid base revision");
    }
    if (! reserve (folder))
        return Result::fail ("Choose a new output directory");
    bool done = false;
    ScopeGuard cleanup { [&] { if (! done) folder.deleteRecursively(); } };
    auto target = folder.getChildFile ("Project.cotopack.partial");
    {
        FileOutputStream out (target);
        if (! out.openedOk() || ! out.write (magic, sizeof (magic) - 1)
            || ! out.write (parent.toRawUTF8(), digestLength) || ! append (out, song))
            return Result::fail ("Could not write project");
        for (auto& [path, hash] : files)
        {
            auto f = song.getSiblingFile (path);
            if (f.getParentDirectory().isSymbolicLink() || f.isSymbolicLink() || ! f.existsAsFile()
                || AssetStore::fingerprint (f) != hash || ! append (out, f))
                return Result::fail ("Missing, changed or unreadable audio: " + path);
        }
        out.flush();
        if (out.getStatus().failed() || revision != SHA256 (song).toHexString())
            return Result::fail ("Project changed or write failed");
    }
    String checksum;
    {
        FileInputStream written (target);
        if (! written.openedOk())
            return Result::fail ("Cannot verify package");
        BufferedInputStream buffered (written, 65536);
        checksum = SHA256 (buffered).toHexString();
        if (buffered.getPosition() != written.getTotalLength() || written.getStatus().failed())
            return Result::fail ("Cannot read complete package");
    }
    done = appendDigest (target, checksum) && publish (target, folder.getChildFile ("Project.cotopack"));
    return done ? Result::ok() : Result::fail ("Could not finish package");
}

juce::Result unpack (const File& package, const File& folder, const File& local, bool& conflict)
{
    conflict = false;
    FileInputStream in (package);
    auto n = in.getTotalLength();
    char header[sizeof (magic) - 1];
    if (! in.openedOk() || n < 2 * digestLength + (int64) sizeof (header) || n > maxPackage
        || in.read (header, sizeof (header)) != sizeof (header) || memcmp (header, magic, sizeof (header)))
        return Result::fail ("Invalid package header");
    auto parent = readDigest (in);
    if (! digest (parent) || ! in.setPosition (0))
        return Result::fail ("Invalid revision");
    BufferedInputStream buffered (in, 65536);
    auto checksum = SHA256 (buffered, n - digestLength).toHexString();
    if (! in.setPosition (n - digestLength) || checksum != readDigest (in) || ! in.setPosition (sizeof (header) + digestLength))
        return Result::fail ("Damaged package");
    if (local != File())
        conflict = parent == noBase || ! local.existsAsFile() || SHA256 (local).toHexString() != parent;

    if (! reserve (folder))
        return Result::fail ("Choose a new output directory");
    bool done = false;
    ScopeGuard cleanup { [&] { if (! done) folder.deleteRecursively(); } };
    auto finalSong = folder.getChildFile ("Project.cotosong");
    auto song = folder.getChildFile ("Project.cotosong.partial");
    Files files;
    String error = "Invalid project or missing audio references";
    if (! restore (in, song, maxSong) || ! manifest (song, files, error))
        return Result::fail (error);
    for (auto& [path, hash] : files)
    {
        auto f = folder.getChildFile (path);
        auto dir = f.getParentDirectory();
        if (dir.isSymbolicLink() || dir.createDirectory().failed() || ! restore (in, f, maxPackage)
            || AssetStore::fingerprint (f) != hash)
            return Result::fail ("Could not restore audio: " + path);
    }
    if (in.getPosition() != n - digestLength
        || ! appendDigest (baseFile (finalSong), SHA256 (song).toHexString())
        || ! publish (song, finalSong))
        return Result::fail ("Incomplete project or unexpected data");
    done = true;
    return Result::ok();
}
}
