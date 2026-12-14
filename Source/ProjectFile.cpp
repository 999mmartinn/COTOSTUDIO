#include "ProjectFile.h"
#include "AppData.h"
#include <string_view>
namespace te = tracktion;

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

static constexpr auto retainedEntry = "retained-plugin-states.xml";

juce::String pluginStateKey (const juce::ValueTree& plugin)
{
    if (! plugin.hasType (te::IDs::PLUGIN) || plugin[te::IDs::type].toString() != te::ExternalPlugin::xmlTypeName
        || plugin[te::IDs::id].toString().isEmpty())
        return {};

    // Only fields Tracktion writes once. It rewrites uid, filename, name and manufacturer on every
    // state flush, so they change when a project moves between systems or a plugin is rescanned.
    juce::String identity;
    for (const auto& property : { te::IDs::id, te::IDs::uniqueId })
    {
        const auto value = plugin[property].toString();
        identity << value.length() << "." << value;
    }
    return checksum (identity);
}

static bool decodeState (const juce::String& encoded, juce::MemoryBlock& bytes)
{
    const auto size = encoded.upToFirstOccurrenceOf (".", false, false);
    if (size.isEmpty() || size.length() > 9 || ! size.containsOnly ("0123456789"))
        return false;

    const auto length = size.getLargeIntValue();
    if (length > 128 * 1024 * 1024 || encoded.length() - size.length() - 1 != (length * 8 + 5) / 6)
        return false;

    constexpr auto alphabet = ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
    if (! encoded.substring (size.length() + 1).containsOnly (alphabet))
        return false;

    return bytes.fromBase64Encoding (encoded);
}

static PluginCaptureOutcome payloadOutcome (const juce::String& encoded)
{
    using Outcome = PluginCaptureOutcome;

    juce::MemoryBlock bytes;
    if (! decodeState (encoded, bytes))
        return Outcome::unknown;

    const auto size = bytes.getSize();
    const auto* data = static_cast<const char*> (bytes.getData());
    // JUCE's VST2 wrapper writes an FXB header even if the VST returns no chunk.
    if (size >= 12 && std::memcmp (data, "CcnK", 4) == 0)
    {
        const size_t offset = std::memcmp (data + 8, "FBCh", 4) == 0 ? 156
                            : std::memcmp (data + 8, "FPCh", 4) == 0 ? 56 : 0;
        if (offset > 0 && size >= offset + 4)
        {
            const auto payload = juce::ByteOrder::bigEndianInt (data + offset);
            if (payload > 0 && payload == size - offset - 4)
                return Outcome::valid;
        }
        // The VST2 API cannot tell us why it returned no data.
        return Outcome::unknown;
    }

    if (size < 9 || std::memcmp (data, "VC2!", 4) != 0
        || juce::ByteOrder::littleEndianInt (data + 4) != size - 9 || data[size - 1] != '\0')
        return Outcome::unknown;

    auto xml = juce::AudioProcessor::getXmlFromBinary (data, static_cast<int> (size));
    if (xml == nullptr || ! xml->hasTagName ("VST3PluginState"))
        return Outcome::unknown;

    const auto* component = xml->getChildByName ("IComponent");
    if (component == nullptr)
        return Outcome::failed;

    juce::MemoryBlock payload;
    if (! decodeState (component->getAllSubText(), payload))
        return Outcome::unknown;

    // JUCE's plugin client can return only its private bypass settings. Strip
    // that trailer when checking whether any processor-provided bytes exist.
    constexpr std::string_view trailer = "JUCEPrivateData";
    auto length = payload.getSize();
    if (length >= 16 + trailer.size())
    {
        const auto* raw = static_cast<const char*> (payload.getData());
        if (std::memcmp (raw + length - trailer.size(), trailer.data(), trailer.size()) == 0)
        {
            uint64_t privateLength = 0;
            std::memcpy (&privateLength, raw + length - trailer.size() - 8, 8);
            privateLength = juce::ByteOrder::swapIfBigEndian (privateLength);
            if (privateLength > length - 16 - trailer.size())
                return Outcome::unknown;
            length -= static_cast<size_t> (privateLength) + 16 + trailer.size();
        }
    }

    return length > 0 ? Outcome::valid : Outcome::empty;
}

static const char* outcomeName (PluginCaptureOutcome outcome)
{
    switch (outcome)
    {
        case PluginCaptureOutcome::valid:  return "valid";
        case PluginCaptureOutcome::failed: return "failed";
        case PluginCaptureOutcome::empty:  return "empty";
        case PluginCaptureOutcome::reused: return "reused";
        case PluginCaptureOutcome::unknown: break;
    }
    return "unknown";
}

static void visitExternalPlugins (const juce::ValueTree& node, const std::function<void (const juce::ValueTree&)>& visit)
{
    if (node.hasType (te::IDs::PLUGIN) && node[te::IDs::type].toString() == te::ExternalPlugin::xmlTypeName)
        visit (node);
    for (const auto& child : node)
        visitExternalPlugins (child, visit);
}

static RetainedPluginStates readRetainedStates (juce::ZipFile& zip, const juce::XmlElement& info,
                                               const juce::String& songXml, const juce::ValueTree& song)
{
    RetainedPluginStates result;
    const auto expected = info.getStringAttribute ("retainedPluginStatesChecksum");
    if (expected.isEmpty() || info.getStringAttribute ("songChecksum") != checksum (songXml))
        return result;

    // A damaged or hostile archive must not make the loader inflate an unbounded entry. The header
    // size is checked first. JUCE also caps the read at the size the header declares, so an entry
    // that lies about it comes back truncated and fails the checksum below.
    constexpr juce::int64 maxRetainedBytes = 256 * 1024 * 1024;
    juce::String statesXml;
    {
        const auto* entry = zip.getEntry (retainedEntry);
        if (entry == nullptr || entry->uncompressedSize > maxRetainedBytes)
            return result;

        std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (*entry) };
        juce::MemoryBlock block;
        if (in == nullptr || static_cast<juce::int64> (in->readIntoMemoryBlock (block, maxRetainedBytes + 1)) > maxRetainedBytes)
            return result;

        statesXml = juce::String::createStringFromData (block.getData(), static_cast<int> (block.getSize()));
    }

    if (checksum (statesXml) != expected)
        return result;

    const auto xml = juce::parseXML (statesXml);
    if (xml == nullptr || ! xml->hasTagName ("RETAINEDPLUGINSTATES"))
        return result;

    std::map<juce::String, juce::String> replaced;
    visitExternalPlugins (song, [&] (const auto& node)
    {
        const auto key = pluginStateKey (node);
        if (key.isNotEmpty())
            replaced[key] = checksum (node[te::IDs::state].toString());
    });
    for (const auto* item : xml->getChildWithTagNameIterator ("PLUGIN"))
    {
        const auto key = item->getStringAttribute ("key");
        if (const auto current = replaced.find (key);
            current != replaced.end() && current->second == item->getStringAttribute ("replaces"))
        {
            const auto chunk = item->getAllSubText();
            if (payloadOutcome (chunk) == PluginCaptureOutcome::valid)
                result.try_emplace (key, chunk);
        }
    }
    return result;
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

std::atomic<juce::int64>& retainedArchiveLimit() noexcept
{
    // Below the 256 MB the loader accepts, so a backup is never written that cannot be read back.
    static std::atomic<juce::int64> limit { 192 * 1024 * 1024 };
    return limit;
}

void absorbPluginStates (RetainedPluginStates& history, const std::vector<PluginStateCandidate>& candidates)
{
    for (const auto& candidate : candidates)
        if (candidate.key.isNotEmpty() && payloadOutcome (candidate.chunk) == PluginCaptureOutcome::valid)
            history[candidate.key] = candidate.chunk;
}

SaveResult save (const juce::File& target, const juce::ValueTree& song, const AssetStore& assets,
                 const std::vector<AudioFile>& audio, bool includeAudio, const juce::String& savedBy,
                 const std::map<juce::String, juce::String>& alreadyThere, bool tidy, PluginCaptureInfo pluginCapture,
                 RetainedPluginStates* history, const std::vector<PluginStateCandidate>& previous)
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
    // Keep ordinary songs readable on older clients. They cannot safely
    // edit references to alternative passes or published instrument renders.
    const auto requiredFormat = [] (const auto& self, const juce::ValueTree& v) -> int
    {
        if (v.hasProperty ("bounceMuted") || v.hasProperty ("wordFx") || v.hasProperty ("gainPoints")) return 4;
        int version = v.hasProperty ("compGroup") || v.hasProperty ("renderHash") ? 3 : 2;
        for (auto child : v)
            version = std::max (version, self (self, child));
        return version;
    };
    info.setAttribute ("format", requiredFormat (requiredFormat, song));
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

    if (history != nullptr)
    {
        absorbPluginStates (*history, previous);

        juce::int64 retainedBytes = 0;
        int omitted = 0;
        std::map<juce::String, PluginStateInfo*> metadata;
        for (auto& plugin : pluginCapture.plugins)
            metadata[plugin.id] = &plugin;

        RetainedPluginStates present;
        juce::XmlElement retained ("RETAINEDPLUGINSTATES");
        visitExternalPlugins (song, [&] (const auto& node)
        {
            const auto key = pluginStateKey (node);
            if (key.isEmpty())
                return;

            const auto chunk = node[te::IDs::state].toString();
            const auto infoIt = metadata.find (node[te::IDs::id].toString());
            auto* plugin = infoIt != metadata.end() ? infoIt->second : nullptr;
            const auto old = history->find (key);
            const auto outcome = old != history->end() && old->second == chunk
                ? PluginCaptureOutcome::valid : payloadOutcome (chunk);
            if (plugin != nullptr)
                plugin->outcome = pluginCapture.capture == PluginCapture::fullPass
                                      && plugin->capturedAt.toMilliseconds() > 0
                                  ? outcome : (chunk.isNotEmpty() ? PluginCaptureOutcome::reused
                                                                  : PluginCaptureOutcome::unknown);

            if (outcome == PluginCaptureOutcome::valid)
            {
                present[key] = chunk;
                return;
            }

            if (old == history->end())
                return;

            present[key] = old->second;
            // The state stays in memory for later backups. Only this archive leaves it out, and says so.
            const auto size = static_cast<juce::int64> (old->second.getNumBytesAsUTF8());
            if (retainedBytes + size > retainedArchiveLimit())
            {
                ++omitted;
                if (plugin != nullptr)
                    plugin->retentionOmitted = true;
                return;
            }

            retainedBytes += size;
            auto* item = retained.createNewChildElement ("PLUGIN");
            item->setAttribute ("key", key);
            item->setAttribute ("replaces", checksum (chunk));
            item->addTextElement (old->second);
            if (plugin != nullptr)
                plugin->hasRetainedState = true;
        });
        *history = std::move (present);
        if (omitted > 0)
            info.setAttribute ("retainedPluginStatesOmitted", omitted);

        if (retained.getNumChildElements() > 0)
        {
            const auto xml = retained.toString();
            info.setAttribute ("retainedPluginStatesChecksum", checksum (xml));
            zip.addEntry (streamOf (xml), 9, retainedEntry, now);
        }
    }

    if (! pluginCapture.plugins.empty())
    {
        auto* states = info.createNewChildElement ("PLUGINSTATES");
        for (const auto& plugin : pluginCapture.plugins)
        {
            auto* entry = states->createNewChildElement ("PLUGIN");
            entry->setAttribute ("id", plugin.id);
            entry->setAttribute ("name", plugin.name);
            entry->setAttribute ("outcome", outcomeName (plugin.outcome));
            if (plugin.hasRetainedState)
                entry->setAttribute ("retained", true);
            if (plugin.retentionOmitted)
                entry->setAttribute ("retentionOmitted", true);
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

                    const auto outcome = entry->getStringAttribute ("outcome");
                    for (auto value : { PluginCaptureOutcome::valid, PluginCaptureOutcome::failed,
                                        PluginCaptureOutcome::empty, PluginCaptureOutcome::reused })
                        if (outcome == outcomeName (value))
                            plugin.outcome = value;
                    plugin.hasRetainedState = entry->getBoolAttribute ("retained");
                    plugin.retentionOmitted = entry->getBoolAttribute ("retentionOmitted");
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

static bool copyApplyingRetainedStates (const juce::File& source, const juce::File& output)
{
    juce::ZipFile zip (source);
    const auto songXml = readEntry (zip, "song.xml");
    const auto song = juce::ValueTree::fromXml (songXml);
    const auto info = juce::parseXML (readEntry (zip, "info.xml"));
    if (! song.isValid() || info == nullptr)
        return false;

    const auto retained = readRetainedStates (zip, *info, songXml, song);
    if (retained.empty())
        return false;

    std::vector<std::pair<juce::String, juce::String>> restored;   // id, name
    visitExternalPlugins (song, [&] (juce::ValueTree node)
    {
        if (const auto it = retained.find (pluginStateKey (node)); it != retained.end())
        {
            node.setProperty (te::IDs::state, it->second, nullptr);
            restored.emplace_back (node[te::IDs::id].toString(), node[te::IDs::name].toString());
        }
    });

    juce::ZipFile::Builder copy;
    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto* entry = zip.getEntry (i);
        if (entry->filename == "song.xml" || entry->filename == "info.xml" || entry->filename == retainedEntry)
            continue;

        auto stream = std::unique_ptr<juce::InputStream> (zip.createStreamForEntry (*entry));
        if (stream == nullptr)
            return false;
        // Audio is already compressed, and recompressing it can take minutes on a long project.
        copy.addEntry (stream.release(), entry->filename.endsWithIgnoreCase (".xml") ? 9 : 0, entry->filename, entry->fileTime);
    }

    const auto updated = song.toXmlString();
    info->setAttribute ("songChecksum", checksum (updated));
    info->removeAttribute ("retainedPluginStatesChecksum");
    info->removeAttribute ("pluginCapture");
    info->removeAttribute ("lastFullPluginCapture");
    if (auto* states = info->getChildByName ("PLUGINSTATES"))
        info->removeChildElement (states, true);

    // The copy says which plugins now carry a retained previous state instead of the backup's own.
    auto* applied = info->createNewChildElement ("RESTOREDPLUGINS");
    for (const auto& [id, name] : restored)
    {
        auto* entry = applied->createNewChildElement ("PLUGIN");
        entry->setAttribute ("id", id);
        entry->setAttribute ("name", name);
    }

    const auto now = juce::Time::getCurrentTime();
    copy.addEntry (streamOf (updated), 9, "song.xml", now);
    copy.addEntry (streamOf (info->toString()), 9, "info.xml", now);
    juce::FileOutputStream stream (output);
    return stream.openedOk() && copy.writeToStream (stream, nullptr) && stream.getStatus().wasOk();
}

juce::String copyForRecovery (const juce::File& source, const juce::File& destination, juce::File& copy,
                              bool applyRetainedStates)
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
    const bool copied = applyRetainedStates ? copyApplyingRetainedStates (source, archive)
                                            : source.copyFileTo (archive);
    if (applyRetainedStates && ! copied)
        return TRANS ("Could not verify or restore the retained plugin states.");

    if (! copied || ! isValidRecoveryArchive (archive) || target.exists()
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

    const auto info = juce::parseXML (readEntry (zip, "info.xml"));
    if (info != nullptr)
    {
        if (info->getIntAttribute ("format", 1) > formatVersion)
        {
            result.error = source.getFileName() + " was saved by a newer version (" + info->getStringAttribute ("app")
                            + "). Update this app to open it.";
            return result;
        }
    }

    const auto songXml = readEntry (zip, "song.xml");
    result.song = juce::ValueTree::fromXml (songXml);

    if (! result.song.isValid() || ! result.song.hasType ("EDIT"))
    {
        result.song = {};
        result.error = source.getFileName() + " has no readable song in it";
        return result;
    }

    if (info == nullptr || ! info->hasAttribute ("songChecksum")
        || info->getStringAttribute ("songChecksum") == checksum (songXml))
    {
        if (info != nullptr)
            result.retainedPluginStates = readRetainedStates (zip, *info, songXml, result.song);

        visitExternalPlugins (result.song, [&] (const auto& node)
        {
            const auto key = pluginStateKey (node);
            const auto chunk = node[te::IDs::state].toString();
            if (key.isNotEmpty() && result.retainedPluginStates.count (key) == 0
                && payloadOutcome (chunk) == PluginCaptureOutcome::valid)
                result.retainedPluginStates.emplace (key, chunk);
        });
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
