#include "SamplePreviewer.h"

SamplePreviewer::SamplePreviewer (te::Engine& e) : engine (e)
{
    formats.registerBasicFormats();
    readAhead.startThread (juce::Thread::Priority::normal);
    player.setSource (&transport);
    player.setGain (gain);
    engine.getDeviceManager().deviceManager.addAudioCallback (&player);
}

SamplePreviewer::~SamplePreviewer()
{
    if (cancelled) *cancelled = true;
    stopTimer();
    engine.getDeviceManager().deviceManager.removeAudioCallback (&player);
    player.setSource (nullptr);
    transport.setSource (nullptr);
    reader.reset();
    readAhead.stopThread (2000);
}

bool SamplePreviewer::playRange (const juce::File& f, double startSeconds, double lengthSeconds)
{
    stop();
    std::unique_ptr<juce::AudioFormatReader> source (formats.createReaderFor (f));
    if (! source || source->sampleRate <= 0.0 || startSeconds < 0.0 || lengthSeconds <= 0.0
        || ! std::isfinite (startSeconds + lengthSeconds))
        return false;
    const auto rate = source->sampleRate;
    const double end = (double) source->lengthInSamples / rate;
    if (startSeconds >= end)
        return false;
    const auto offset = (juce::int64) std::llround (rate * startSeconds);
    const auto length = juce::jmin (source->lengthInSamples - offset, (juce::int64) std::llround (rate * std::min (lengthSeconds, end)));
    if (length <= 0)
        return false;
    auto* range = new juce::AudioSubsectionReader (source.release(), offset, length, true);
    start (f, std::make_unique<juce::AudioFormatReaderSource> (range, true), rate, (double) length / rate);
    return true;
}

bool SamplePreviewer::play (const juce::File& f, double speed)
{
    stop();
    std::unique_ptr<juce::AudioFormatReader> source (formats.createReaderFor (f));
    if (! source || source->sampleRate <= 0.0 || source->lengthInSamples <= 0 || ! std::isfinite (speed)
        || speed < 0.25 || speed > 4.0)
        return false;

    const auto rate = source->sampleRate;
    if (std::abs (speed - 1.0) < 1.0e-6)
    {
        start (f, std::make_unique<juce::AudioFormatReaderSource> (source.release(), true), rate, maxSeconds);
        return true;
    }

    // Only the first five output seconds, with the same pitch-preserving mode as clips.
    // The generation token also guards delivery after a stop, new audition or destruction.
    cancelled = std::make_shared<std::atomic<bool>> (false);
    stretchPool.addJob ([this, token = cancelled, source = std::shared_ptr<juce::AudioFormatReader> (std::move (source)), f, speed, rate]
    {
        if (*token)
            return;
        constexpr int block = 1024;
        const int channels = (int) juce::jmin (2u, source->numChannels);
        const int frames = juce::roundToInt (juce::jmin (maxSeconds * rate, source->lengthInSamples / speed));
        if (frames < 1 || channels == 0)
            return;
        te::TimeStretcher stretch;
        stretch.initialise (rate, block, channels, te::TimeStretcher::signalsmithDefault, {}, false);
        if (! stretch.isInitialised() || ! stretch.setSpeedAndPitch ((float) (1.0 / speed), 0.0f))
            return;

        auto result = std::make_shared<juce::AudioBuffer<float>> (2, frames);
        juce::AudioBuffer<float> input (channels, stretch.getFramesNeeded()), output (channels, block);
        int read = 0, written = 0, skip = stretch.getLatencySamples();
        while (written < frames && ! *token)
        {
            const int count = stretch.getFramesNeeded();
            if (count < 1 || count > input.getNumSamples())
                return;
            input.clear();
            if (read < source->lengthInSamples && ! source->read (&input, 0, count, read, true, true))
                return;
            read += count;
            const int produced = stretch.processData (input.getArrayOfReadPointers(), count, output.getArrayOfWritePointers());
            if (produced <= 0)
                return;
            const auto trim = juce::jmin (skip, produced);
            skip -= trim;
            const int keep = juce::jmin (produced - trim, frames - written);
            for (int c = 0; c < channels && keep > 0; ++c)
                result->copyFrom (c, written, output, c, trim, keep);
            written += keep;
        }
        if (*token)
            return;
        // MemoryAudioSource silences any channels absent from its buffer.
        if (channels == 1)
            result->copyFrom (1, 0, *result, 0, 0, frames);
        juce::MessageManager::callAsync ([this, token, result, f, rate]
        {
            if (! *token)
                start (f, std::make_unique<juce::MemoryAudioSource> (*result, true), rate, maxSeconds);
        });
    });
    return true;
}

void SamplePreviewer::start (const juce::File& f, std::unique_ptr<juce::PositionableAudioSource> fresh,
                             double rate, double seconds)
{
    limit = seconds;
    transport.stop();
    transport.setSource (fresh.get(), 32768, &readAhead, rate, 2);   // mono files play on both sides
    reader = std::move (fresh);
    file = f;
    transport.setPosition (0.0);
    transport.setGain (1.0f);
    fading = false;
    transport.start();
    startTimer (20);
    sendChangeMessage();
}

void SamplePreviewer::stop()
{
    if (cancelled) *cancelled = true;
    stopTimer();
    transport.stop();
    transport.setGain (1.0f);
    fading = false;
    sendChangeMessage();
}

void SamplePreviewer::timerCallback()
{
    if (! transport.isPlaying())
    {
        stopTimer();
        return;
    }

    const double position = transport.getCurrentPosition();

    // Fade out over the last moment before the limit (the transport ramps between values: no click).
    if (position >= limit - fadeSeconds)
    {
        fading = true;
        transport.setGain ((float) juce::jlimit (0.0, 1.0, (limit - position) / fadeSeconds));
    }

    if (position >= limit)
        stop();
}

bool SamplePreviewer::isPlaying() const
{
    return transport.isPlaying();
}

double SamplePreviewer::getLengthSeconds() const
{
    return reader != nullptr ? transport.getLengthInSeconds() : 0.0;
}

double SamplePreviewer::getPositionSeconds() const
{
    return reader != nullptr ? transport.getCurrentPosition() : 0.0;
}

void SamplePreviewer::setGain (float g)
{
    gain = juce::jlimit (0.0f, 1.0f, g);
    player.setGain (gain);
}
