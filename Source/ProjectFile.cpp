#include "ProjectFile.h"
#include "AppData.h"

namespace project
{

static juce::InputStream* streamOf (const juce::String& text)
{
    juce::MemoryBlock data (text.toRawUTF8(), text.getNumBytesAsUTF8());
    return new juce::MemoryInputStream (std::move (data), true);
}

static juce::String readEntry (juce::ZipFile& zip, const juce::String& name);

static juce::String checksum (const juce::String& text)
{
    return juce::SHA256 (text.toRawUTF8(), text.getNumBytesAsUTF8()).toHexString();
}

std::map<juce::String, juce::String> readAudioList (const juce::File& songFile)
{
    std::map<juce::String, juce::String> list;

    if (! songFile.existsAsFile())
        return list;

    juce::ZipFile zip (songFile);

    if (auto xml = juce::parseXML (readEntry (zip, "audio.xml")))
        for (auto* e : xml->getChildWithTagNameIterator ("FILE"))
            list[e->getStringAttribute ("path")] = e->getStringAttribute ("hash");

    return list;
}

/** Puts the song's audio into Audio\ and Takes\ next to the song file; returns the list for audio.xml. */
static std::unique_ptr<juce::XmlElement> writeAudioFolder (const juce::File& target, const AssetStore& assets,
                                                            const std::vector<AudioFile>& audio, SaveResult& result,
                                                            const std::map<juce::String, juce::String>& lastSave,
                                                            const std::map<juce::String, juce::String>& alreadyThere)
{
    auto list = std::make_unique<juce::XmlElement> ("AUDIO");
    const auto folder = target.getParentDirectory();
    auto before = lastSave;
    before.insert (alreadyThere.begin(), alreadyThere.end());
    std::set<juce::String> used;

    for (auto& a : audio)
    {
        if (a.hash.isEmpty())
            continue;

        // Readable name: "Kick Hard.wav" -> Audio\Kick Hard.flac, takes -> Takes\Vocals take 1.flac
        const auto base = a.name.upToLastOccurrenceOf (".", false, false);
        auto stem = juce::File::createLegalFileName (base.isNotEmpty() ? base : a.name).trim();

        if (stem.isEmpty())
            stem = "Sound";

        const juce::String sub (a.isTake ? "Takes" : "Audio");
        juce::String path;

        for (int n = 1;; ++n)
        {
            path = sub + "/" + stem + (n > 1 ? " (" + juce::String (n) + ")" : juce::String()) + ".flac";

            if (used.count (path) > 0)
                continue;   // another sound of this song has that name

            const auto file = folder.getChildFile (path);

            if (! file.existsAsFile())
                break;

            // Already there: this sound (from the last save, or checked), or something else (try another name).
            auto it = before.find (path);

            if ((it != before.end() && it->second == a.hash) || AssetStore::fingerprint (file) == a.hash)
                break;
        }

        const auto file = folder.getChildFile (path);
        const bool present = file.existsAsFile();

        if (! present)
        {
            if (! assets.has (a.hash))
            {
                ++result.audioMissing;   // still arriving on this PC
                continue;
            }

            if (! appdata::linkOrCopy (assets.getFile (a.hash), file))
            {
                result.error = "Can't write " + file.getFullPathName() + " (is the disk full?)";
                return list;
            }

            ++result.audioWritten;
        }

        used.insert (path);
        ++result.audioIncluded;
        auto* e = list->createNewChildElement ("FILE");
        e->setAttribute ("hash", a.hash);
        e->setAttribute ("path", path);
        e->setAttribute ("name", a.name);
    }

    return list;
}

SaveResult save (const juce::File& target, const juce::ValueTree& song, const AssetStore& assets,
                 const std::vector<AudioFile>& audio, bool includeAudio, const juce::String& savedBy,
                 const std::map<juce::String, juce::String>& alreadyThere, bool tidy, PluginCaptureInfo pluginCapture)
{
    SaveResult result;

    if (! song.isValid())
    {
        result.error = "There is no song to save";
        return result;
    }

    juce::ZipFile::Builder zip;
    const auto now = juce::Time::getCurrentTime();

    juce::XmlElement info ("COTOSONG");
    info.setAttribute ("format", formatVersion);
    info.setAttribute ("app", juce::JUCEApplicationBase::getInstance() != nullptr
                                ? juce::JUCEApplicationBase::getInstance()->getApplicationVersion() : juce::String());
    info.setAttribute ("savedBy", savedBy);
    info.setAttribute ("savedAt", now.toISO8601 (true));
    info.setAttribute ("withAudio", includeAudio);
    if (pluginCapture.capture != PluginCapture::unknown)
    {
        info.setAttribute ("pluginCapture", pluginCapture.capture == PluginCapture::cached ? "cached" : "fullPass");
        if (pluginCapture.lastFullPass.toMilliseconds() > 0)
            info.setAttribute ("lastFullPluginCapture", pluginCapture.lastFullPass.toISO8601 (true));
    }

    if (! pluginCapture.plugins.empty())
    {
        auto* states = info.createNewChildElement ("PLUGINSTATES");
        for (const auto& plugin : pluginCapture.plugins)
        {
            auto* entry = states->createNewChildElement ("PLUGIN");
            entry->setAttribute ("id", plugin.id);
            entry->setAttribute ("name", plugin.name);
            switch (plugin.freshness)
            {
                case PluginFreshness::captured:       entry->setAttribute ("status", "captured"); break;
                case PluginFreshness::changeReported: entry->setAttribute ("status", "changeReported"); break;
                case PluginFreshness::notLoaded:      entry->setAttribute ("status", "notLoaded"); break;
                case PluginFreshness::unknown:        break;
            }
            if (plugin.capturedAt.toMilliseconds() > 0)
                entry->setAttribute ("capturedAt", plugin.capturedAt.toISO8601 (true));
        }
    }

    const auto songXml = song.toXmlString();
    info.setAttribute ("songChecksum", checksum (songXml));
    zip.addEntry (streamOf (songXml), 9, "song.xml", now);

    const auto lastSave = includeAudio ? readAudioList (target) : std::map<juce::String, juce::String>();
    if (includeAudio)
    {
        target.getParentDirectory().createDirectory();
        auto list = writeAudioFolder (target, assets, audio, result, lastSave, alreadyThere);

        if (! result.ok())
            return result;

        const auto audioXml = list->toString();
        info.setAttribute ("audioChecksum", checksum (audioXml));
        info.setAttribute ("audioMissing", result.audioMissing);
        zip.addEntry (streamOf (audioXml), 9, "audio.xml", now);
    }

    zip.addEntry (streamOf (info.toString()), 9, "info.xml", now);

    // Write next to the target, then swap: a failed save never damages the old file.
    target.getParentDirectory().createDirectory();
    juce::TemporaryFile temporary (target.withFileExtension (".tmp"));
    const auto& temp = temporary.getFile();

    {
        juce::FileOutputStream out (temp);

        if (out.failedToOpen())
        {
            result.error = "Can't write to " + target.getParentDirectory().getFullPathName();
            return result;
        }

        if (! zip.writeToStream (out, nullptr))
        {
            result.error = "Writing the song file failed (is the disk full?)";
            return result;
        }

        out.flush();

        if (out.getStatus().failed())
        {
            result.error = "Writing the song file failed: " + out.getStatus().getErrorMessage();
            return result;
        }
    }

    if (! isValidRecoveryArchive (temp))
    {
        result.error = "The new song file did not pass validation";
        return result;
    }

    if (! appdata::publishFile (temp, target))
    {
        result.error = "Can't replace " + target.getFullPathName() + " (is it open somewhere else?)";
        return result;
    }

    // Previous media becomes eligible for cleanup only after the new archive is published.
    if (includeAudio && tidy && ! lastSave.empty())
    {
        const auto kept = readAudioList (target);
        for (auto& [path, hash] : lastSave)
            if (kept.count (path) == 0)
                target.getParentDirectory().getChildFile (path).moveToTrash();
    }
    result.bytes = target.getSize();
    return result;
}

//==============================================================================
static juce::String readEntry (juce::ZipFile& zip, const juce::String& name)
{
    if (auto* entry = zip.getEntry (name))
        if (std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (*entry) })
            return in->readEntireStreamAsString();

    return {};
}

PluginCaptureInfo readPluginCaptureInfo (const juce::File& file)
{
    juce::ZipFile zip (file);
    if (const auto info = juce::parseXML (readEntry (zip, "info.xml")))
    {
        const auto capture = info->getStringAttribute ("pluginCapture");
        if (capture != "cached" && capture != "fullPass")
            return {};

        PluginCaptureInfo result { capture == "cached" ? PluginCapture::cached : PluginCapture::fullPass,
                                   juce::Time::fromISO8601 (info->getStringAttribute ("lastFullPluginCapture")), {} };
        if (const auto* states = info->getChildByName ("PLUGINSTATES"))
        {
            // The description only applies to the song.xml saved alongside it.
            const auto songChecksum = info->getStringAttribute ("songChecksum");
            if (songChecksum.isNotEmpty() && checksum (readEntry (zip, "song.xml")) == songChecksum)
                for (auto* entry : states->getChildWithTagNameIterator ("PLUGIN"))
                {
                    const auto status = entry->getStringAttribute ("status");
                    PluginStateInfo plugin { entry->getStringAttribute ("id"), entry->getStringAttribute ("name"),
                                             PluginFreshness::unknown,
                                             juce::Time::fromISO8601 (entry->getStringAttribute ("capturedAt")) };
                    if (status == "captured" && plugin.capturedAt.toMilliseconds() > 0)
                        plugin.freshness = PluginFreshness::captured;
                    else if (status == "changeReported")
                        plugin.freshness = PluginFreshness::changeReported;
                    else if (status == "notLoaded")
                        plugin.freshness = PluginFreshness::notLoaded;
                    else
                        plugin.capturedAt = {};

                    result.plugins.push_back (std::move (plugin));
                }
        }
        return result;
    }

    return {};
}

bool isValidRecoveryArchive (const juce::File& file, bool requireCompleteAudio)
{
    if (! file.existsAsFile())
        return false;

    juce::ZipFile zip (file);
    const auto songXml = readEntry (zip, "song.xml");
    const auto song = juce::parseXML (songXml);
    if (song == nullptr || ! song->hasTagName ("EDIT"))
        return false;

    const auto info = juce::parseXML (readEntry (zip, "info.xml"));
    if (zip.getEntry ("info.xml") != nullptr && info == nullptr)
        return false;
    if (info != nullptr)
    {
        if (info->getIntAttribute ("format", 1) > formatVersion
            || (requireCompleteAudio && info->getIntAttribute ("audioMissing") > 0))
            return false;
        if (info->hasAttribute ("songChecksum") && info->getStringAttribute ("songChecksum") != checksum (songXml))
            return false;
    }

    const auto audioXml = readEntry (zip, "audio.xml");
    if (zip.getEntry ("audio.xml") != nullptr || (info != nullptr && info->hasAttribute ("audioChecksum")))
    {
        const auto audio = juce::parseXML (audioXml);
        if (audio == nullptr || ! audio->hasTagName ("AUDIO"))
            return false;
        if (info != nullptr && info->hasAttribute ("audioChecksum") && info->getStringAttribute ("audioChecksum") != checksum (audioXml))
            return false;
    }

    return true;
}

juce::String copyForRecovery (const juce::File& source, const juce::File& destination, juce::File& copy)
{
    if (! isValidRecoveryArchive (source) || ! destination.createDirectory())
        return TRANS ("The backup is unreadable or the project folder is unavailable.");

    const auto name = source.getFileNameWithoutExtension().upToFirstOccurrenceOf (" (backup ", false, false);
    const auto target = destination.getChildFile (name + " (recovered "
                                                  + juce::Uuid().toString().substring (0, 8) + ")");
    juce::TemporaryFile staging (target);
    const auto root = staging.getFile();
    if (! root.createDirectory())
        return TRANS ("Could not create the recovery copy.");

    const auto originalFolder = source.getParentDirectory();

    for (const auto& [relative, hash] : readAudioList (source))
    {
        // The manifest may come from an older or damaged file. Accept only the
        // direct Audio/Takes children produced by the project writer.
        const auto group = relative.upToFirstOccurrenceOf ("/", false, false);
        const auto leaf = relative.fromFirstOccurrenceOf ("/", false, false);
        if ((group != "Audio" && group != "Takes") || leaf.isEmpty()
            || leaf.containsAnyOf ("/\\:") || leaf == "." || leaf == "..")
            return TRANS ("The backup has an invalid audio path.");

        const auto output = root.getChildFile (relative);
        if (! output.getParentDirectory().createDirectory()
            || ! originalFolder.getChildFile (relative).copyFileTo (output)
            || AssetStore::fingerprint (output) != hash)
            return TRANS ("Could not verify backup audio") + " · " + relative;
    }

    const auto filename = name + source.getFileExtension();
    const auto archive = root.getChildFile (filename);
    if (! source.copyFileTo (archive) || ! isValidRecoveryArchive (archive) || target.exists()
        || ! root.moveFileTo (target))
        return TRANS ("Could not publish the recovery copy.");

    copy = target.getChildFile (filename);
    return {};
}

LoadResult load (const juce::File& source, AssetStore& assets)
{
    LoadResult result;
    juce::ZipFile zip (source);

    if (! source.existsAsFile() || zip.getNumEntries() == 0)
    {
        result.error = source.getFileName() + " is not a song file, or it is damaged";
        return result;
    }

    if (auto info = juce::parseXML (readEntry (zip, "info.xml")))
    {
        if (info->getIntAttribute ("format", 1) > formatVersion)
        {
            result.error = source.getFileName() + " was saved by a newer version (" + info->getStringAttribute ("app")
                            + "). Update this app to open it.";
            return result;
        }
    }

    result.song = juce::ValueTree::fromXml (readEntry (zip, "song.xml"));

    if (! result.song.isValid() || ! result.song.hasType ("EDIT"))
    {
        result.song = {};
        result.error = source.getFileName() + " has no readable song in it";
        return result;
    }

    // Audio next to the song (Audio\, Takes\): into this PC's asset store, each checked.
    if (auto list = juce::parseXML (readEntry (zip, "audio.xml")))
    {
        for (auto* e : list->getChildWithTagNameIterator ("FILE"))
        {
            const auto hash = e->getStringAttribute ("hash");
            const auto file = source.getParentDirectory().getChildFile (e->getStringAttribute ("path"));

            if (assets.has (hash))
            {
                ++result.audioAlreadyHere;
                continue;
            }

            if (! file.existsAsFile())
            {
                ++result.audioMissing;
                continue;
            }

            auto temp = assets.getFolder().getNonexistentChildFile ("restore", ".tmp", false);

            if (appdata::linkOrCopy (file, temp) && assets.adoptFile (temp, hash))
                ++result.audioRestored;
            else
            {
                temp.deleteFile();
                ++result.audioDamaged;   // changed since it was saved: the song keeps asking for the original
            }
        }
    }

    // Older song files: the audio is inside the file.
    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto* entry = zip.getEntry (i);
        const auto name = entry->filename;

        if (! name.startsWith ("audio/") || ! name.endsWith (".flac"))
            continue;

        const auto hash = name.fromFirstOccurrenceOf ("audio/", false, false).upToLastOccurrenceOf (".flac", false, false);

        if (assets.has (hash))
        {
            ++result.audioAlreadyHere;
            continue;
        }

        auto temp = assets.getFolder().getNonexistentChildFile ("restore", ".tmp", false);
        bool written = false;

        if (std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (i) })
        {
            juce::FileOutputStream out (temp);

            if (! out.failedToOpen())
            {
                out.writeFromInputStream (*in, -1);
                out.flush();
                written = ! out.getStatus().failed();
            }
        }

        if (written && assets.adoptFile (temp, hash))
            ++result.audioRestored;
        else
        {
            temp.deleteFile();
            ++result.audioDamaged;
        }
    }

    return result;
}

} // namespace project
