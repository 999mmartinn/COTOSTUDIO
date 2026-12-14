#include "AssetStore.h"

// Use the same bundled libFLAC as JUCE. Its reader can pad a damaged frame with
// silence, so it cannot by itself verify that an encoded take is complete.
#ifndef FLAC__NO_DLL
 #define FLAC__NO_DLL 1
#endif
#include <juce_audio_formats/codecs/flac/stream_decoder.h>

namespace
{
class RecordingInput final : public juce::FileInputStream
{
public:
    using FileInputStream::FileInputStream;

    int read (void* data, int bytes) override
    {
        const auto count = FileInputStream::read (data, bytes);
        shortRead |= count != bytes;
        return count;
    }

    bool shortRead = false;
};

struct EncodingOutput final : juce::FileOutputStream
{
    struct State { bool closed = false, failed = false; };

    EncodingOutput (const juce::File& file, State& status)
        : FileOutputStream (file), state (status) {}

    ~EncodingOutput() override
    {
        flush();
        state.failed = getStatus().failed();
        state.closed = true;
    }

    State& state;
};

struct FlacCheck
{
    juce::FileInputStream& input;
    const std::function<bool()>& cancelled;
    unsigned sampleRate, channels;
    juce::int64 expectedSamples, samples = 0;
    bool valid = true;

    static FLAC__StreamDecoderReadStatus read (const FLAC__StreamDecoder*, FLAC__byte* buffer,
                                              size_t* bytes, void* context)
    {
        auto& self = *static_cast<FlacCheck*> (context);
        if (self.cancelled())
            return FLAC__STREAM_DECODER_READ_STATUS_ABORT;

        const int count = self.input.read (buffer, (int) juce::jmin (*bytes, (size_t) 65536));
        if (count < 0 || self.input.getStatus().failed())
            return FLAC__STREAM_DECODER_READ_STATUS_ABORT;

        *bytes = (size_t) count;
        return count != 0 ? FLAC__STREAM_DECODER_READ_STATUS_CONTINUE
                          : FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
    }

    static FLAC__StreamDecoderWriteStatus frame (const FLAC__StreamDecoder*, const FLAC__Frame* result,
                                                const FLAC__int32* const*, void* context)
    {
        auto& self = *static_cast<FlacCheck*> (context);
        const auto& header = result->header;
        self.samples += header.blocksize;
        return self.samples <= self.expectedSamples && header.sample_rate == self.sampleRate
               && header.channels == self.channels && header.bits_per_sample == 24
            ? FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE
            : FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }

    static void metadata (const FLAC__StreamDecoder*, const FLAC__StreamMetadata* metadata, void* context)
    {
        auto& self = *static_cast<FlacCheck*> (context);
        const auto& info = metadata->data.stream_info;
        self.valid &= info.total_samples == (FLAC__uint64) self.expectedSamples
                      && std::any_of (std::begin (info.md5sum), std::end (info.md5sum), [] (auto byte) { return byte != 0; });
    }

    static void error (const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus, void* context)
    {
        static_cast<FlacCheck*> (context)->valid = false;
    }
};

bool isCompleteFlac (const juce::File& file, juce::int64 samples, unsigned rate, unsigned channels,
                     const std::function<bool()>& cancelled)
{
    juce::FileInputStream stream (file);
    if (! stream.openedOk())
        return false;

    std::unique_ptr<FLAC__StreamDecoder, decltype (&FLAC__stream_decoder_delete)>
        decoder (FLAC__stream_decoder_new(), FLAC__stream_decoder_delete);
    if (decoder == nullptr)
        return false;

    FlacCheck check { stream, cancelled, rate, channels, samples };
    FLAC__stream_decoder_set_md5_checking (decoder.get(), true);
    if (FLAC__stream_decoder_init_stream (decoder.get(), FlacCheck::read, nullptr, nullptr, nullptr, nullptr,
                                          FlacCheck::frame, FlacCheck::metadata, FlacCheck::error, &check)
        != FLAC__STREAM_DECODER_INIT_STATUS_OK)
        return false;

    const bool decoded = FLAC__stream_decoder_process_until_end_of_stream (decoder.get());
    const bool checksumOk = FLAC__stream_decoder_finish (decoder.get());
    return decoded && checksumOk && check.valid && check.samples == samples && ! cancelled();
}
} // namespace

AssetStore::AssetStore (juce::File f)
{
    setFolder (f);
}

void AssetStore::setFolder (juce::File newFolder)
{
    for (auto& [hash, d] : downloads)
        d.out.reset();

    downloads.clear();
    folder = newFolder;
    folder.createDirectory();
    retryPendingDeletes (folder);   // left from last time (files that were still open then)
    markNewSong();
}

//==============================================================================
void AssetStore::noteAdded (const juce::String& hash)
{
    const juce::ScopedLock sl (addedLock);
    addedSinceMark.addIfNotAlreadyThere (hash);
}

void AssetStore::markNewSong()
{
    const juce::ScopedLock sl (addedLock);
    addedSinceMark.clear();
}

juce::StringArray AssetStore::getAddedSinceMark() const
{
    const juce::ScopedLock sl (addedLock);
    return addedSinceMark;
}

static juce::File pendingListIn (const juce::File& storeFolder)   { return storeFolder.getChildFile ("pending-deletes.txt"); }

static bool isAssetHash (const juce::String& h)   { return h.length() == 32 && h.containsOnly ("0123456789abcdef"); }

void AssetStore::deleteFiles (const juce::StringArray& hashes)
{
    juce::StringArray stillThere;

    for (auto& h : hashes)
    {
        if (! isAssetHash (h))
            continue;

        auto f = getFile (h);

        if (f.existsAsFile() && ! f.deleteFile())
            stillThere.add (h);   // open somewhere: try again later

        const juce::ScopedLock sl (addedLock);
        addedSinceMark.removeString (h);
    }

    if (! stillThere.isEmpty())
    {
        auto list = pendingListIn (folder);
        juce::StringArray pending;
        pending.addLines (list.loadFileAsString());
        pending.addArray (stillThere);
        pending.removeEmptyStrings();
        pending.removeDuplicates (false);
        list.replaceWithText (pending.joinIntoString ("\n"));
    }
}

void AssetStore::retryPendingDeletes (const juce::File& storeFolder)
{
    auto list = pendingListIn (storeFolder);

    if (! list.existsAsFile())
        return;

    juce::StringArray pending, left;
    pending.addLines (list.loadFileAsString());

    for (auto& h : pending)
    {
        if (! isAssetHash (h.trim()))
            continue;

        auto f = storeFolder.getChildFile (h.trim() + ".flac");

        if (f.existsAsFile() && ! f.deleteFile())
            left.add (h.trim());
    }

    if (left.isEmpty())
        list.deleteFile();
    else
        list.replaceWithText (left.joinIntoString ("\n"));
}

juce::File AssetStore::getFile (const juce::String& hash) const       { return folder.getChildFile (hash + ".flac"); }
juce::File AssetStore::getPartFile (const juce::String& hash) const   { return folder.getChildFile (hash + ".part"); }

bool AssetStore::has (const juce::String& hash) const
{
    return hash.isNotEmpty() && getFile (hash).existsAsFile();
}

juce::String AssetStore::fingerprint (const juce::File& f)
{
    return juce::SHA256 (f).toHexString().substring (0, 32);
}

AssetStore::ImportResult AssetStore::importAudioFile (const juce::File& source)
{
    return import (source, false, {});
}

AssetStore::ImportResult AssetStore::importRecording (const juce::File& source, std::function<bool()> shouldCancel)
{
    return import (source, true, shouldCancel);
}

AssetStore::ImportResult AssetStore::importBounce (const juce::File& source, double minimumSeconds, std::function<bool()> shouldCancel)
{
    return import (source, true, shouldCancel, juce::jmax (0.0, minimumSeconds));
}

AssetStore::ImportResult AssetStore::import (const juce::File& source, bool strict, const std::function<bool()>& shouldCancel,
                                             double minimumSeconds)
{
    ImportResult result;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    const auto cancelled = [&] { return shouldCancel && shouldCancel(); };
    const auto cancelError = "Conversion cancelled for " + source.getFileName();

    RecordingInput* recordingInput = nullptr;
    std::unique_ptr<juce::AudioFormatReader> reader;
    if (strict)
    {
        auto input = std::make_unique<RecordingInput> (source);
        recordingInput = input.get();
        reader.reset (formats.createReaderFor (std::move (input)));
    }
    else
        reader.reset (formats.createReaderFor (source));

    if (reader == nullptr)
    {
        result.error = "Can't read " + source.getFileName() + " (unsupported or damaged audio file)";
        return result;
    }

    if (reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
    {
        result.error = source.getFileName() + " has no audio";
        return result;
    }

    if (cancelled())
    {
        result.error = cancelError;
        return result;
    }

    auto length = reader->lengthInSamples;
    if (minimumSeconds >= 0.0)
    {
        // Bounce WAVs may have long release tails. Find the last sample above -60 dB
        // backwards, then encode only the retained prefix in the regular FLAC pass.
        constexpr int window = 8192;
        juce::AudioBuffer<float> scan (2, window);
        juce::int64 last = -1;
        for (auto end = length; end > 0 && last < 0;)
        {
            const int n = (int) std::min<juce::int64> (window, end);
            end -= n;
            if (cancelled())
            {
                result.error = cancelError;
                return result;
            }
            recordingInput->shortRead = false;
            if (! reader->read (&scan, 0, n, end, true, true) || recordingInput->shortRead)
            {
                result.error = "Incomplete bounce: " + source.getFileName();
                return result;
            }
            for (int i = n; --i >= 0;)
                if (std::abs (scan.getSample (0, i)) > 0.001f || std::abs (scan.getSample (1, i)) > 0.001f)
                {
                    last = end + i;
                    break;
                }
        }
        if (last < 0)
            return result;

        const auto minimum = (juce::int64) std::ceil (minimumSeconds * reader->sampleRate);
        length = juce::jlimit ((juce::int64) 1, length, juce::jmax (minimum, last + (juce::int64) (0.05 * reader->sampleRate)));
    }

    // Write a FLAC copy into the store under a unique temporary name.
    const juce::TemporaryFile staged (folder.getChildFile ("import.tmp"));
    const auto& temp = staged.getFile();
    const int channels = (int) juce::jlimit (1u, 2u, reader->numChannels);
    juce::int64 importedLength = 0;   // samples really converted (can be less than the header said)

    EncodingOutput::State outputState;
    {
        juce::FlacAudioFormat flac;
        auto output = std::make_unique<EncodingOutput> (temp, outputState);
        if (! output->openedOk())
        {
            result.error = "Can't write to " + folder.getFullPathName();
            return result;
        }

        auto* outputPointer = output.get();
        std::unique_ptr<juce::OutputStream> stream = std::move (output);
        auto writer = flac.createWriterFor (stream, juce::AudioFormatWriterOptions{}
                                                        .withSampleRate (reader->sampleRate)
                                                        .withNumChannels (channels)
                                                        .withBitsPerSample (24));

        if (writer == nullptr)
        {
            // JUCE's bundled FLAC factory can release the stream without deleting
            // it when encoder creation fails. Reclaim it only if it is still alive.
            if (stream == nullptr && ! outputState.closed)
                stream.reset (outputPointer);

            result.error = "Can't convert " + source.getFileName() + " (sample rate " + juce::String (reader->sampleRate) + ")";
            return result;
        }

        // In blocks. Some MP3s have fewer frames than their header says (a download that
        // stopped early, an encoder that wrote a wrong VBR header): the reader then fails on
        // the last block, and the whole import used to fail with it. Now everything up to
        // where the sound really ends is kept.
        constexpr int blockSize = 16384;
        juce::AudioBuffer<float> block (channels, blockSize);
        juce::int64 position = 0;
        bool cutShort = false;

        while (position < length && ! cutShort)
        {
            int count = (int) juce::jmin ((juce::int64) blockSize, length - position);

            if (cancelled())
            {
                result.error = cancelError;
                return result;
            }

            if (recordingInput != nullptr)
                recordingInput->shortRead = false;

            const bool read = reader->read (&block, 0, count, position, true, channels > 1);
            if (strict && (! read || recordingInput->shortRead))
            {
                result.error = "Recording is incomplete: " + source.getFileName();
                return result;
            }

            if (! read)
            {
                // The largest part of this block that reads fine.
                int good = 0, bad = count;

                while (bad - good > 1)
                {
                    const int mid = (good + bad) / 2;

                    if (reader->read (&block, 0, mid, position, true, channels > 1))
                        good = mid;
                    else
                        bad = mid;
                }

                count = good;
                cutShort = true;

                if (count > 0)
                    reader->read (&block, 0, count, position, true, channels > 1);
            }

            if (count > 0 && ! writer->writeFromAudioSampleBuffer (block, 0, count))
            {
                result.error = "Failed while converting " + source.getFileName();
                return result;
            }

            position += count;
        }

        if (position <= 0)
        {
            writer.reset();
            temp.deleteFile();
            result.error = "Can't read the sound in " + source.getFileName() + " (damaged audio file)";
            return result;
        }

        importedLength = position;
    }

    if (outputState.failed)
    {
        result.error = "Failed while writing " + source.getFileName();
        return result;
    }

    if (strict && ! isCompleteFlac (temp, importedLength, (unsigned) reader->sampleRate, (unsigned) channels, cancelled))
    {
        result.error = cancelled() ? cancelError : "Encoded recording is incomplete or unreadable: " + source.getFileName();
        return result;
    }

    // Only publish the finalized, checked file. A corrupt file under the same name
    // must not be used in place of the verified recording.
    const auto hash = fingerprint (temp);
    const auto finalFile = getFile (hash);
    const bool existed = finalFile.existsAsFile();
    if (cancelled())
    {
        result.error = cancelError;
        return result;
    }

    if ((! existed || (strict && fingerprint (finalFile) != hash)) && ! temp.moveFileTo (finalFile))
    {
        result.error = "Can't store " + source.getFileName();
        return result;
    }
    if (! existed)
        noteAdded (hash);

    result.hash = hash;

    result.sampleRate = reader->sampleRate;
    result.numChannels = channels;
    result.lengthSeconds = (double) importedLength / reader->sampleRate;
    result.bytes = finalFile.getSize();
    return result;
}

bool AssetStore::adoptFile (const juce::File& file, const juce::String& hash)
{
    if (hash.length() != 32 || ! hash.containsOnly ("0123456789abcdef") || ! file.existsAsFile())
        return false;

    if (has (hash))
    {
        file.deleteFile();
        return true;   // already here
    }

    if (fingerprint (file) != hash || ! file.moveFileTo (getFile (hash)))
    {
        file.deleteFile();
        return false;
    }

    noteAdded (hash);
    return true;
}

//==============================================================================
AssetStore::ChunkResult AssetStore::receiveChunk (const juce::String& hash, juce::int64 offset, juce::int64 total,
                                                  const juce::MemoryBlock& data, int sourceTag)
{
    if (hash.length() != 32 || ! hash.containsOnly ("0123456789abcdef") || total <= 0)
        return ChunkResult::ignored;

    if (has (hash) || checking.count (hash) > 0)
        return ChunkResult::ignored;   // already here (another PC may have sent it too), or being checked

    auto it = downloads.find (hash);

    if (it == downloads.end())
    {
        if (offset != 0)
            return ChunkResult::ignored;   // joined in the middle of someone else's transfer

        Download d;
        getPartFile (hash).deleteFile();
        d.out = std::make_unique<juce::FileOutputStream> (getPartFile (hash));

        if (d.out->failedToOpen())
            return ChunkResult::failed;

        d.total = total;
        d.source = sourceTag;
        it = downloads.emplace (hash, std::move (d)).first;
    }

    auto& d = it->second;

    if (d.source != sourceTag || offset != d.received || total != d.total)
        return ChunkResult::ignored;   // a second sender, or a repeat: the first one wins

    if (! d.out->write (data.getData(), data.getSize()))
    {
        abandon (hash);
        return ChunkResult::failed;
    }

    d.received += (juce::int64) data.getSize();
    d.lastActivity = juce::Time::getMillisecondCounter();

    if (d.received < d.total)
        return ChunkResult::accepted;

    // Complete: check the fingerprint before using it.
    d.out->flush();
    d.out.reset();
    downloads.erase (it);

    auto part = getPartFile (hash);

    if (total > checkInBackgroundAbove)
    {
        // Still "downloading" for everyone asking (nobody asks for it again meanwhile).
        checking.insert (hash);

        checker.addJob ([weak = juce::WeakReference<AssetStore> (this), hash, part, finalFile = getFile (hash)]
        {
            const bool ok = fingerprint (part) == hash && part.moveFileTo (finalFile);

            if (! ok)
                part.deleteFile();

            juce::MessageManager::callAsync ([weak, hash, ok]
            {
                if (auto* self = weak.get())
                    self->finishChecking (hash, ok);
            });
        });

        return ChunkResult::accepted;
    }

    if (fingerprint (part) != hash)
    {
        part.deleteFile();
        return ChunkResult::failed;
    }

    if (! part.moveFileTo (getFile (hash)))
    {
        part.deleteFile();
        return ChunkResult::failed;
    }

    noteAdded (hash);

    if (onAssetAdded)
        onAssetAdded (hash);

    return ChunkResult::complete;
}

void AssetStore::finishChecking (const juce::String& hash, bool ok)
{
    checking.erase (hash);

    if (ok)
    {
        noteAdded (hash);

        if (onAssetAdded)
            onAssetAdded (hash);
    }
    else if (onAssetFailed)
    {
        onAssetFailed (hash);
    }
}

bool AssetStore::isDownloading (const juce::String& hash) const
{
    return downloads.find (hash) != downloads.end() || checking.count (hash) > 0;
}

double AssetStore::getProgress (const juce::String& hash) const
{
    if (has (hash))
        return 1.0;

    if (checking.count (hash) > 0)
        return 1.0;   // all there, being checked

    auto it = downloads.find (hash);

    if (it == downloads.end())
        return -1.0;

    return (double) it->second.received / (double) juce::jmax ((juce::int64) 1, it->second.total);
}

void AssetStore::abandon (const juce::String& hash)
{
    auto it = downloads.find (hash);

    if (it != downloads.end())
    {
        it->second.out.reset();
        downloads.erase (it);
    }

    getPartFile (hash).deleteFile();
}

void AssetStore::dropStalledDownloads (juce::uint32 maxSilenceMs)
{
    const auto now = juce::Time::getMillisecondCounter();
    juce::StringArray stalled;

    for (auto& [hash, d] : downloads)
        if (now - d.lastActivity > maxSilenceMs)
            stalled.add (hash);

    for (auto& h : stalled)
        abandon (h);
}

void AssetStore::keepDownloadsAlive()
{
    const auto now = juce::Time::getMillisecondCounter();

    for (auto& [hash, d] : downloads)
        d.lastActivity = now;
}

void AssetStore::cancelDownloadsFrom (int sourceTag)
{
    juce::StringArray fromSource;

    for (auto& [hash, d] : downloads)
        if (d.source == sourceTag)
            fromSource.add (hash);

    for (auto& h : fromSource)
        abandon (h);
}
