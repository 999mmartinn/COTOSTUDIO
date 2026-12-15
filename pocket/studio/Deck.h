#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

namespace pocket
{
using namespace juce;

struct Clip
{
    AudioBuffer<float> data;
    double rate = 0;
    String name;
    static constexpr int bins = 320;
    std::array<float, bins> peaks {};

    double length() const { return rate > 0 ? data.getNumSamples() / rate : 0; }

    Result read (const URL& url)
    {
        if (! url.isLocalFile()) return Result::fail ("Elige un archivo de audio local");
        AudioFormatManager formats;
        formats.registerBasicFormats();
        auto stream = url.createInputStream (URL::InputStreamOptions (URL::ParameterHandling::inAddress));
        if (! stream) return Result::fail ("No se pudo abrir el archivo");
        std::unique_ptr<AudioFormatReader> reader (formats.createReaderFor (std::move (stream)));
        if (! reader || reader->lengthInSamples <= 0 || reader->numChannels < 1
            || reader->numChannels > 2 || ! (reader->sampleRate >= 8000 && reader->sampleRate <= 96000))
            return Result::fail (String::fromUTF8 ("Usa audio mono o estéreo de 8 a 96 kHz"));
        if (reader->lengthInSamples > jmin (reader->sampleRate * 300, 28800000.0 / reader->numChannels))
            return Result::fail (String::fromUTF8 ("Audio demasiado largo para este prototipo"));
        const auto n = (int) reader->lengthInSamples;
        data.setSize ((int) reader->numChannels, n);
        if (! reader->read (&data, 0, n, 0, true, true))
            return Result::fail ("No se pudo leer el audio completo");
        rate = reader->sampleRate;
        name = url.getLocalFile().getFileName();
        for (int i = 0; i < bins; ++i)
        {
            const int a = (int) ((int64) i * n / bins);
            const int b = (int) ((int64) (i + 1) * n / bins);
            peaks[(size_t) i] = data.getMagnitude (a, jmax (1, b - a));
        }
        return Result::ok();
    }

    float sample (int channel, double seconds) const
    {
        const double pos = seconds * rate;
        const int i = (int) pos;
        if (i >= data.getNumSamples()) return 0;
        const float* p = data.getReadPointer (jmin (channel, data.getNumChannels() - 1));
        return p[i] + (float) (pos - i) * (p[jmin (i + 1, data.getNumSamples() - 1)] - p[i]);
    }
};

// The UI changes these pointers only while stopped, under the device callback lock.
// The audio thread owns the cursor. No disk I/O, allocation or UI work in process().
struct Deck
{
    enum Mode { idle, playing, recording };
    enum End { none, complete, lostInput, overflow, interrupted };
    Mode mode = idle;
    End end = none;
    const Clip* beat = nullptr;
    const Clip* voice = nullptr;
    AudioFormatWriter::ThreadedWriter* sink = nullptr;
    int64 cursor = 0, frames = 0, length = 0;
    double rate = 0;
    int delay = 0;
    float peak = 0;
    std::array<float, Clip::bins> trace {};

    void start (const Clip& base, const Clip* take, double hz,
                AudioFormatWriter::ThreadedWriter* writer = nullptr, int latency = 0)
    {
        *this = {};
        mode = writer ? recording : playing;
        beat = &base;
        voice = writer ? nullptr : take;
        sink = writer;
        rate = hz;
        delay = writer ? jmax (0, latency) : 0;
        length = std::llround (base.length() * hz);
    }

    void stop (End reason)
    {
        if (mode != idle) end = reason;
        mode = idle;
        sink = nullptr;
        beat = voice = nullptr;
    }

    void process (const float* input, float* const* outputs, int channels, int count)
    {
        if (mode == recording)
        {
            if (input == nullptr) stop (lostInput);
            else
            {
                const int skip = (int) jlimit<int64> (0, count, delay - cursor);
                const int n = (int) jmin<int64> (count - skip, length - frames);
                const float* mono = input + skip;
                if (n > 0 && ! sink->write (&mono, n)) stop (overflow);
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
        {
            if (outputs[c] == nullptr) continue;
            FloatVectorOperations::clear (outputs[c], count);
            if (mode == idle) continue;
            for (int i = 0; i < count && cursor + i < length; ++i)
            {
                const double time = (cursor + i) / rate;
                const float mix = beat->sample (c, time) * 0.65f + (voice ? voice->sample (0, time) : 0);
                outputs[c][i] = jlimit (-1.0f, 1.0f, mix);
            }
        }
        if (mode != idle)
        {
            cursor += count;
            if (cursor >= length + delay) stop (complete);
        }
    }
};

struct Capture
{
    File path;
    std::unique_ptr<AudioFormatWriter::ThreadedWriter> writer;

    Result open (const File& folder, double rate, TimeSliceThread& thread, double seconds, int delay)
    {
        if (! thread.isThreadRunning() || folder.createDirectory().failed())
            return Result::fail ("No se puede guardar en la carpeta de tomas");
        const auto available = folder.getBytesFreeOnVolume();
        if (available >= 0 && available < (int64) std::ceil (rate * seconds) * 3 + 1024 * 1024)
            return Result::fail ("No hay espacio para una toma completa");
        path = folder.getChildFile ("Voz-" + Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S")
                                   + "-" + Uuid().toString() + ".partial.wav");
        std::unique_ptr<OutputStream> stream = path.createOutputStream();
        if (! stream) return Result::fail ("No se pudo crear el WAV");
        auto wav = WavAudioFormat().createWriterFor (stream, AudioFormatWriterOptions{}
                                  .withSampleRate (rate).withNumChannels (1).withBitsPerSample (24)
                                  .withMetadata (WavAudioFormat::bwavDescription,
                                                 "Pocket input offset (samples): " + String (delay)));
        if (! wav) return Result::fail ("No se pudo iniciar el WAV");
        writer = std::make_unique<AudioFormatWriter::ThreadedWriter> (wav.release(), thread, 262144);
        writer->setFlushInterval ((int) rate);
        return Result::ok();
    }

    Result finish (Clip& clip, int64 frames, double rate, bool completeTake = false)
    {
        writer.reset(); // Drain the FIFO and finalise the header before reopening.
        if (frames == 0) return Result::fail (String::fromUTF8 ("No se recibió audio"));
        auto result = clip.read (URL (path));
        if (result.failed() || clip.data.getNumSamples() != frames || clip.rate != rate
            || clip.data.getNumChannels() != 1)
            return Result::fail ("WAV incompleto. Revisa la carpeta de tomas");
        if (completeTake)
        {
            const auto finalPath = path.getSiblingFile (path.getFileName().dropLastCharacters (12) + ".wav");
            if (finalPath.exists() || ! path.moveFileTo (finalPath))
                return Result::fail ("WAV conservado como parcial");
            path = finalPath;
        }
        return Result::ok();
    }
};
}
