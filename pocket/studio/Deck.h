#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "Mix.h"
#include "Punch.h"
#include "VocalChain.h"

namespace pocket
{
using namespace juce;

// Pointer changes during playback require the device callback lock.
// The audio thread owns the cursor. No disk I/O, allocation or UI work in process().
struct Deck
{
    enum Mode { idle, playing, recording };
    enum End { none, complete, lostInput, overflow, interrupted };
    Mode mode = idle;
    End end = none;
    const Clip* beat = nullptr;
    const Clip* voice = nullptr;
    // The Studio keeps the selected source and pinned layers alive. Edits are
    // locked for the whole transport run, so no reference counting in process().
    const Arrangement* edit = nullptr;
    struct Layer { const Clip* audio; const Arrangement* layout; };
    std::array<Layer, Arrangement::maxLayers> layers {};
    int layerCount = 0;

    void arrange (const std::map<int, TrackEdit>& tracks, int selected)
    {
        edit = nullptr;
        layerCount = 0;
        for (const auto& [id, track] : tracks)
        {
            if (voice && id == selected) edit = &track.current;
            else if (track.layer && ! track.current.muted && layerCount < Arrangement::maxLayers)
                layers[(size_t) layerCount++] = { track.layer.get(), &track.current };
        }
    }

    float backing (double time) const
    {
        float sum = 0;
        for (int i = 0; i < layerCount; ++i)
        {
            const auto& layer = layers[(size_t) i];
            float gain = 1;
            const auto src = layer.layout->mapTime (time, gain);
            if (src >= 0) sum += gain * layer.audio->sample (0, src);
        }
        return sum;
    }

    double vocalLength() const
    {
        double end = edit ? (edit->muted ? 0 : edit->parts.back().end()) : voice ? voice->length() : 0;
        for (int i = 0; i < layerCount; ++i)
            end = jmax (end, layers[(size_t) i].layout->parts.back().end());
        return end;
    }
    // Same rate and frame count as voice. Owned by Studio until fully faded out.
    const float* tuned = nullptr;
    bool useTune = false;
    double wet = 0;
    AudioFormatWriter::ThreadedWriter* sink = nullptr;
    int64 cursor = 0, frames = 0, length = 0;
    double rate = 0;
    int delay = 0;
    PunchPass* pass = nullptr;
    float peak = 0;
    std::array<float, Clip::bins> trace {};

    bool prime = true;
    VocalChain* inserts = nullptr;
    rvb::Processor* space = nullptr;
    SmoothedValue<float> beatLevel, voiceLevel, roomLevel;

    rvb::Settings pendingRoom;
    bool changingRoom = false;
    float targetMix = 0;
    double tailSeconds = Mix::decay;

    // Changing delay taps abruptly can click. Fade just the wet return down,
    // apply the latest parameters at a block boundary, then bring it back.
    void changeRoom (const rvb::Settings& settings)
    {
        if (! space) return;
        pendingRoom = settings;
        changingRoom = true;
        roomLevel.setTargetValue (0);
    }

    void setMix (Mix mix)
    {
        beatLevel.setTargetValue (mix.base);
        voiceLevel.setTargetValue (mix.vocal);
        targetMix = mix.reverb;
        if (! changingRoom) roomLevel.setTargetValue (targetMix);
    }

    void start (const Clip& base, const Clip* take, double hz,
                AudioFormatWriter::ThreadedWriter* writer = nullptr, int latency = 0,
                rvb::Processor* room = nullptr, Mix mix = {}, double decay = Mix::decay,
                VocalChain* chain = nullptr)
    {
        *this = {};
        mode = writer ? recording : playing;
        beat = &base;
        voice = writer ? nullptr : take;
        inserts = voice ? chain : nullptr;
        space = voice ? room : nullptr;
        tailSeconds = decay;
        setMix (mix);
        for (auto* level : { &beatLevel, &voiceLevel, &roomLevel }) level->reset (hz, 0.015);
        sink = writer;
        rate = hz;
        delay = writer ? jmax (0, latency) : 0;
        length = std::llround (base.length() * hz);
    }

    // Attach only after preparing the monitor path outside the callback lock.
    // The writer still receives the original input, including its usual offset.
    SmoothedValue<float> monitorLevel;
    void monitorInput (VocalChain* chain, rvb::Processor* room)
    {
        if (mode != recording) return;
        inserts = chain;
        space = chain ? room : nullptr;
        changingRoom = false;
        roomLevel.setCurrentAndTargetValue (targetMix);
        monitorLevel.reset (rate, 0.015);
        monitorLevel.setCurrentAndTargetValue (0.f);
        if (chain) monitorLevel.setTargetValue (0.5f);
    }

    void stop (End reason)
    {
        if (mode != idle) end = reason;
        mode = idle;
        inserts = nullptr;
        space = nullptr;
        sink = nullptr;
        pass = nullptr;
        beat = voice = nullptr;
        edit = nullptr;
        layerCount = 0;
        tuned = nullptr;
        useTune = false;
        wet = 0;
    }

    void process (const float* input, float* const* outputs, int channels, int count)
    {
        if (mode == recording)
        {
            if (input == nullptr) stop (lostInput);
            else
            {
                const int skip = (int) jlimit<int64> (0, count, delay + (pass ? pass->origin : 0) - cursor);
                const int n = (int) jmin<int64> (count - skip, length - frames);
                const float* mono = input + skip;
                if (n > 0 && ! (pass ? pass->feed (*sink, mono, n, frames) : sink->write (&mono, n))) stop (overflow);
                else
                {
                    for (int i = 0; i < n; ++i)
                    {
                        const auto bin = (size_t) ((frames + i) * Clip::bins / length);
                        trace[bin] = jmax (trace[bin], std::abs (mono[i]));
                    }
                    frames += n;
                }
                for (int i = 0; i < count; ++i) peak = jmax (peak, std::abs (input[i]));
            }
        }
        for (int c = 0; c < channels; ++c)
            if (outputs[c]) FloatVectorOperations::clear (outputs[c], count);
        if (mode == idle) return;
        const double step = 1.0 / (0.012 * rate);
        constexpr int block = 256;
        float dry[block], dryRight[block], left[block], right[block];
        float* send[] { left, right };
        const bool listening = mode == recording && inserts != nullptr;
        const double echoTail = voice && inserts ? inserts->echoTail() : 0;
        const double tail = echoTail + (space && targetMix > 0 ? tailSeconds : 0);
        const double duration = voice ? vocalLength() : 0;
        const auto vocalEnd = duration > 0 && tail > 0 ? std::llround ((duration + tail) * rate) : 0;
        // Pre-roll only the vocal limiter. The beat and transport stay at frame zero.
        const int ahead = voice && inserts ? inserts->latency() : 0;
        int offset = prime ? -ahead : 0;
        prime = false;
        while (offset < count)
        {
            const int n = jmin (offset < 0 ? -offset : count - offset, block);
            for (int i = 0; i < n; ++i)
            {
                const double time = (cursor + offset + i + ahead) / rate;
                float level = 1;
                const double src = edit ? edit->mapTime (time, level) : time;
                float vocal = listening ? input[offset + i] : voice && src >= 0 ? voice->sample (0, src) : 0;
                if (voice && tuned)
                {
                    wet = jlimit (0.0, 1.0, wet + (useTune ? step : -step));
                    if (wet > 0 && src >= 0) vocal = std::lerp (vocal, voice->sample (0, src, tuned), (float) wet);
                }
                dry[i] = voice ? vocal * level + backing (time) : vocal;
            }
            if (inserts) inserts->limit (dry, left, n);
            if (offset < 0)
            {
                offset += n;
                continue;
            }
            if (inserts) inserts->process (dry, dryRight, send, n);
            else std::copy_n (dry, n, dryRight);
            std::copy_n (dry, n, left);
            std::copy_n (dryRight, n, right);
            if (space && changingRoom && ! roomLevel.isSmoothing())
            {
                space->setSettings (pendingRoom);
                tailSeconds = pendingRoom.decaySeconds;
                changingRoom = false;
                roomLevel.setTargetValue (targetMix);
            }
            if (space) space->process (send, 2, n);
            for (int i = 0; i < n; ++i)
            {
                const double time = (cursor + offset + i) / rate;
                const float baseGain = beatLevel.getNextValue();
                const float bus = voiceLevel.getNextValue();
                const float old = pass && ! pass->active ? pass->previous (time) : 0;
                const float overdub = mode == recording ? (backing (time) + old) * bus : 0;
                const float voiceGain = bus * (listening ? monitorLevel.getNextValue() : 1.f);
                const float amount = space ? roomLevel.getNextValue() : 0;
                for (int c = 0; c < channels; ++c)
                {
                    if (! outputs[c]) continue;
                    const float direct = channels == 1 ? (dry[i] + dryRight[i]) * 0.5f : (c % 2 ? dryRight[i] : dry[i]);
                    const float roomSample = channels == 1 ? (left[i] + right[i]) * 0.5f : send[c % 2][i];
                    const float fade = echoTail > 0 ? jlimit (0.f, 1.f, (float) ((vocalEnd - cursor - offset - i) / (rate * 0.015))) : 1.f;
                    const float v = std::lerp (direct, roomSample, amount) * voiceGain * fade;
                    outputs[c][offset + i] = jlimit (-1.0f, 1.0f, beat->sample (c, time) * baseGain + v + overdub);
                }
            }
            offset += n;
        }
        cursor += count;
        const auto endFrame = voiceLevel.getTargetValue() > 0 ? jmax<int64> (length + delay, vocalEnd) : length + delay;
        if (cursor >= endFrame) stop (complete);
    }
};

struct Capture
{
    File path;
    std::unique_ptr<AudioFormatWriter::ThreadedWriter> writer;

    Result open (const File& folder, double rate, TimeSliceThread& thread, double seconds, int delay)
    {
        if (! thread.isThreadRunning() || folder.createDirectory().failed())
            return Result::fail ("Cannot save to the takes folder");
        const auto available = folder.getBytesFreeOnVolume();
        if (available >= 0 && available < (int64) std::ceil (rate * seconds) * 3 + 1024 * 1024)
            return Result::fail ("Not enough space for a full take");
        path = folder.getChildFile ("Voz-" + Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S")
                                   + "-" + Uuid().toString() + ".partial.wav");
        std::unique_ptr<OutputStream> stream = path.createOutputStream();
        if (! stream) return Result::fail ("Could not create the WAV");
        auto wav = WavAudioFormat().createWriterFor (stream, AudioFormatWriterOptions{}
                                  .withSampleRate (rate).withNumChannels (1).withBitsPerSample (24)
                                  .withMetadata (WavAudioFormat::bwavDescription,
                                                 "Pocket input offset (samples): " + String (delay)));
        if (! wav) return Result::fail ("Could not start the WAV writer");
        writer = std::make_unique<AudioFormatWriter::ThreadedWriter> (wav.release(), thread, 262144);
        writer->setFlushInterval ((int) rate);
        return Result::ok();
    }

    Result finishPass (PunchPass& pass, Clip& clip, double rate, bool completeTake)
    {
        if (! pass.written)
        {
            writer.reset();
            if (! pass.count) path.deleteFile(); // Empty writer created by this pass.
            return Result::fail (completeTake ? "No phrases recorded" : "Punch interrupted");
        }
        const auto raw = path;
        {
            Clip dry;
            auto result = finish (dry, pass.written, rate);
            if (result.failed()) return result;
            if (std::all_of (pass.phrases.begin(), pass.phrases.begin() + pass.count,
                             [] (const auto& phrase) { return phrase.skipped; }))
                return Result::fail ("All phrases undone. Dry WAV retained");
            path = raw.getSiblingFile ("Punch-" + Uuid().toString() + ".partial.wav");
            result = pass.render (path, dry, rate);
            if (result.failed()) return result;
        }
        return finish (clip, pass.limit, rate, completeTake);
    }

    Result finish (Clip& clip, int64 frames, double rate, bool completeTake = false)
    {
        writer.reset(); // Drain the FIFO and finalise the header before reopening.
        if (frames == 0) return Result::fail (String::fromUTF8 ("No audio received"));
        auto result = clip.read (URL (path));
        if (result.failed() || clip.data.getNumSamples() != frames || clip.rate != rate
            || clip.data.getNumChannels() != 1)
            return Result::fail ("Incomplete WAV. Check the takes folder");
        if (completeTake)
        {
            const auto finalPath = path.getSiblingFile (path.getFileName().dropLastCharacters (12) + ".wav");
            if (finalPath.exists() || ! path.moveFileTo (finalPath))
                return Result::fail ("Partial WAV retained");
            path = finalPath;
        }
        return Result::ok();
    }
};
}
