#pragma once
#include <iostream>

namespace pocket
{
bool Studio::test (const File& root)
{
    stopTimer(); // The last frame illustrates recording with the synthetic signal.
    auto snapshot = [&] (String name, int w, int h)
    {
       #if POCKET_SIMULATOR_TEST
        ignoreUnused (w, h);
        resized();
        for (auto* button : { &load, &record, &play, &rewind, &previous, &next })
            if (! area.contains (button->getBounds())) return false;
       #else
        setSize (w, h);
       #endif
        auto image = createComponentSnapshot (getLocalBounds(), true, 2.0f);
        auto stream = root.getChildFile (name + ".png").createOutputStream();
        return stream && PNGImageFormat().writeImageToStream (image, *stream);
    };
    if (play.isEnabled() || record.isEnabled() || ! snapshot ("empty", 390, 800)) return false;
    auto source = root.getChildFile ("Luz de noche.wav");
    const int rate = 48000, seconds = 12;
    {
        AudioBuffer<float> audio (2, rate * seconds);
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const double t = (double) i / rate;
            float a = (float) (0.6 * std::sin (t * 440) * (0.15 + 0.85 * std::exp (-8 * std::fmod (t, 0.5)))
                                * (t > 4 && t < 5 ? 0.1 : 1.0));
            audio.setSample (0, i, a);
            audio.setSample (1, i, -a);
        }
        std::unique_ptr<OutputStream> out = source.createOutputStream();
        auto writer = WavAudioFormat().createWriterFor (out, AudioFormatWriterOptions{}
                      .withSampleRate (rate).withNumChannels (2).withBitsPerSample (24));
        if (! writer || ! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples())) return false;
    }
    base = std::make_shared<Clip>();
    if (base->read (URL (source)).failed() || base->length() != seconds || base->name != source.getFileName()) return false;
    Clip bad;
    if (bad.read (URL (root.getChildFile ("unknown.wav"))).wasOk()) return false;
    std::cout << "PASS stereo import and missing file" << std::endl;
    float input[127], l[127], r[127];
    float* out[] = { l, r };
    auto sample = [] (int i)
    {
        double t = i / 48000.0;
        return (float) (0.45 * std::sin (1000 * t) * (0.5 + 0.5 * std::cos (11 * t))
                     * (std::fmod (t, 3.2) < 0.8 ? 0.0 : 1.0));
    };
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const int delay = 311;
        if (capture.open (root, rate, disk, seconds, delay).failed()) return false;
        deck.start (*base, voice.get(), rate, capture.writer.get(), delay);
        while (deck.mode == Deck::recording && deck.cursor < (seconds + 1) * rate)
        {
            int cursor = (int) deck.cursor;
            for (int i = 0; i < 127; ++i) input[i] = sample (cursor + i - delay);
            deck.process (input, out, 2, 127);
            for (int i = 0; i < 127; ++i)
                if (std::abs (l[i] - base->sample (0, (cursor + i) / (double) rate) * 0.65f) > 0.00001f
                    || std::abs (r[i] + l[i]) > 0.00001f) return false;
            if (attempt == 0 && deck.cursor > rate) deck.process (nullptr, out, 2, 127);
            if (cursor % (127 * 100) == 0) Thread::sleep (2);
        }
        if (deck.end != (attempt == 0 ? Deck::lostInput : Deck::complete)) return false;
        if (attempt == 1 && deck.frames != seconds * rate) return false;
        voice = std::make_shared<Clip>();
        if (capture.finish (*voice, deck.frames, rate, deck.end == Deck::complete).failed()) return false;
        for (int i = 0; i < deck.frames; ++i)
            if (std::abs (voice->data.getSample (0, i) - sample (i)) > 0.000001f) return false;
        if (attempt == 1)
        {
            if (deck.trace[0] > 0.00001f || deck.trace[30] < 0.1f) return false;
            trace = deck.trace;
        }
        takes.push_back (capture.path);
    }
    if (! takes[0].getFileName().endsWith (".partial.wav") || takes[1].getFileName().endsWith (".partial.wav")) return false;
    if (takes[0] == takes[1] || ! takes[0].existsAsFile()) return false;
    std::cout << "PASS dry mono, alignment, no feedback, interrupted take, two distinct WAVs" << std::endl;
    deck.start (*base, voice.get(), 44100);
    while (deck.mode == Deck::playing && deck.cursor < 44100 * (seconds + 1))
    {
        auto cursor = deck.cursor;
        deck.process (nullptr, out, 2, 127);
        for (int i = 0; i < 127; ++i)
        {
            double t = (cursor + i) / 44100.0;
            if (std::abs (0.5f * (l[i] + r[i]) - voice->sample (0, t)) > 0.00001f) return false;
        }
    }
    if (deck.end != Deck::complete) return false;
    Clip invalid;
    if (capture.finish (invalid, 42, rate).wasOk() || ! takes[1].existsAsFile()) return false;
    AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<AudioFormatReader> reader (formats.createReaderFor (takes[1]));
    if (! reader || reader->bitsPerSample != 24
        || reader->metadataValues[WavAudioFormat::bwavDescription] != "Pocket input offset (samples): 311")
        return false;
    if (capture.open (source, rate, disk, seconds, 0).wasOk()) return false;
    if (capture.open (root, rate, disk, seconds, 0).failed()) return false;
    AudioBuffer<float> large (1, 262145);
    large.clear();
    deck.start (*base, nullptr, rate, capture.writer.get());
    deck.process (large.getReadPointer (0), nullptr, 0, large.getNumSamples());
    if (deck.end != Deck::overflow || deck.frames != 0 || capture.finish (invalid, 0, rate).wasOk()) return false;
    std::cout << "PASS 24-bit offset metadata, bad length, bad folder, FIFO overflow" << std::endl;
    std::cout << "PASS combined playback at 44.1 kHz" << std::endl;
    selected = 1;
    status = "WAV guardado en CotoStudio Pocket/Tomas";
    update();
    if (! previous.isEnabled() || next.isEnabled() || ! record.isEnabled()) return false;
    if (! snapshot ("ready", 390, 800)) return false;
   #if JUCE_LINUX
    if (! snapshot ("small", 320, 548)) return false;
   #endif
    running = true;
    writing = true;
    level = 0.33f;
    position = 5.32;
    status = "Grabando voz seca";
    update();
    return ! play.isEnabled() && ! load.isEnabled() && snapshot ("recording", 390, 800);
}
}
