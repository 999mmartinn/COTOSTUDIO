#pragma once
#include "Clip.h"

namespace pocket
{
// The audio callback owns this pass. UI gestures hold the audio callback lock.
// Only requested regions (plus handles) reach the dry recovery WAV.
struct PunchPass
{
    struct Phrase { int64 first, last; bool skipped = false; };
    std::array<Phrase, 128> phrases {};
    std::array<float, 9600> history {};
    int count = 0, margin = 0;
    int64 origin = 0, written = 0, limit = 0;
    bool active = false;
    const Clip* prior = nullptr;
    const Arrangement* layout = nullptr;

    void prepare (int64 start, int64 length, double rate, const Clip* audio, const Arrangement* edit)
    {
        origin = start;
        limit = length;
        margin = jlimit (1, (int) history.size(), (int) std::round (rate * 0.1));
        prior = audio;
        layout = edit;
        savedUntil = written = count = 0;
        active = false;
    }

    float previous (double time) const
    {
        if (! prior) return 0;
        float gain = 1;
        const double src = layout->mapTime (time, gain);
        return src < 0 ? 0 : gain * prior->sample (0, src);
    }

    bool toggle (int64 cursor)
    {
        if (active)
        {
            phrases[count - 1].last = jmin (limit, cursor + margin);
            active = false;
            return true;
        }
        if (cursor >= limit) return false;
        auto start = jmax (origin, cursor - margin);
        if (count && phrases[count - 1].skipped)
        {
            // Preserve offsets into the compact recovery file.
            phrases[count - 1].last = jmin (phrases[count - 1].last, cursor);
            start = jmax (start, phrases[count - 1].last);
        }
        if (count && ! phrases[count - 1].skipped && start <= phrases[count - 1].last)
            phrases[count - 1].last = limit;
        else if (count < (int) phrases.size())
            phrases[count++] = { start, limit };
        else return false;
        active = true;
        return true;
    }

    // 'at' is the latency-compensated beat frame. Keep the last 100 ms in RAM
    // while listening. Flush the lead-in once, including across ring wrap.
    int64 savedUntil = 0;
    bool feed (AudioFormatWriter::ThreadedWriter& sink, const float* input, int n, int64 at)
    {
        auto send = [&] (const float* p, int size, int64 pos)
        {
            if (! sink.write (&p, size)) return false;
            written += size;
            savedUntil = pos + size;
            return true;
        };
        for (int i = 0; i < count; ++i)
        {
            const auto first = phrases[i].first, last = phrases[i].last;
            if (first >= at + n) break;
            auto pos = jmax (first, savedUntil);
            const auto end = jmin (last, at + n);
            while (pos < end && pos < at)
            {
                const int index = (int) (pos % margin);
                const int size = (int) jmin<int64> (margin - index, jmin (end, at) - pos);
                if (! send (history.data() + index, size, pos)) return false;
                pos += size;
            }
            if (pos < end && ! send (input + (pos - at), (int) (end - pos), pos)) return false;
        }
        for (int i = jmax (0, n - margin); i < n; ++i)
            history[(at + i) % margin] = input[i];
        return true;
    }

    // Render off the audio thread. No pinned backing, monitoring or insert FX
    // are printed. Keep the old take and its edits intact for comparison.
    Result render (const File& path, const Clip& dry, double rate) const
    {
        auto failed = Result::fail ("Punch failed. Dry WAV retained");
        std::unique_ptr<OutputStream> out = path.createOutputStream();
        if (! out) return failed;
        auto writer = WavAudioFormat().createWriterFor (out, AudioFormatWriterOptions{}
            .withSampleRate (rate).withNumChannels (1).withBitsPerSample (24));
        if (! writer) return failed;
        AudioBuffer<float> block (1, 4096);
        int phrase = 0;
        int64 read = 0;
        const auto fade = rate * 0.005;
        for (int64 at = 0; at < limit;)
        {
            const int n = (int) jmin<int64> (block.getNumSamples(), limit - at);
            for (int i = 0; i < n; ++i)
            {
                const auto t = at + i;
                float sample = previous (t / rate);
                while (phrase < count && t >= phrases[phrase].last) ++phrase;
                if (phrase < count && t >= phrases[phrase].first && read < written)
                {
                    const auto edge = jmin (t - phrases[phrase].first,
                        jmin (phrases[phrase].last - t - 1, written - read - 1));
                    const float captured = dry.data.getSample (0, (int) read++);
                    if (! phrases[phrase].skipped)
                        sample = std::lerp (sample, captured,
                                        (float) jmin (1.0, edge / fade));
                }
                block.setSample (0, i, sample);
            }
            if (! writer->writeFromAudioSampleBuffer (block, 0, n)) return failed;
            at += n;
        }
        return read == written && writer->flush() ? Result::ok() : failed;
    }
};
}
