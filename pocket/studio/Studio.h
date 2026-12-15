#pragma once
#include "Deck.h"

namespace pocket
{
class Studio : public Component, private AudioIODeviceCallback, private Timer
{
public:
    Studio()
    {
        disk.startThread();
        devices.addAudioCallback (this);
        for (auto* b : { &load, &record, &play, &rewind, &previous, &next })
        {
            addAndMakeVisible (b);
            b->setTitle (b->getName());
        }
        load.onClick = [this] { choose(); };
        record.onClick = [this] { if (running) finish(); else arm(); };
        play.onClick = [this] { if (running) finish(); else start (false); };
        rewind.onClick = [this] { if (running) finish(); position = 0; repaint(); };
        previous.onClick = [this] { select (selected - 1); };
        next.onClick = [this] { select (selected + 1); };
        update();
        startTimerHz (30);
    }

    ~Studio() override
    {
        stopTimer();
        devices.removeAudioCallback (this);
        devices.closeAudioDevice();
        pool.removeAllJobs (true, -1);
        capture.writer.reset();
        disk.stopThread (-1);
    }

    void suspend()
    {
        ++request;
        if (running)
        {
            {
                const ScopedLock lock (devices.getAudioCallbackLock());
                deck.stop (Deck::interrupted);
            }
            // iOS may suspend worker threads as soon as this callback returns.
            // Drain the writer now, outside the audio lock. Verification can wait.
            capture.writer.reset();
            finish();
        }
        if (waiting) { waiting = false; update(); }
    }

    void paint (Graphics&) override;
    void resized() override;
    static String clockText (double seconds)
    {
        const int n = (int) (seconds * 100);
        return String::formatted ("%02d:%02d.%02d", n / 6000, n / 100 % 60, n % 100);
    }

   #if JUCE_LINUX || POCKET_SIMULATOR_TEST
    bool test (const File&);
   #endif
private:
    enum Icon { folder, mic, triangle, back, left, right, square };
    struct Key : Button
    {
        Key (const String& label, Icon shape) : Button (label), icon (shape) {}
        Icon icon;
        void paintButton (Graphics&, bool, bool) override;
    };
    Key load { "Abrir instrumental", folder }, record { "Grabar", mic },
        play { "Reproducir", triangle }, rewind { "Volver al inicio", back },
        previous { "Toma anterior", left }, next { "Toma siguiente", right };
    AudioDeviceManager devices;
    TimeSliceThread disk { "Pocket WAV" };
    ThreadPool pool { 1 };
    Deck deck;
    Capture capture;
    std::shared_ptr<Clip> base, voice;
    std::vector<File> takes;
    std::unique_ptr<FileChooser> chooser;
    bool running = false, writing = false, busy = false, waiting = false;
    int selected = -1, request = 0;
    double position = 0, hz = 0;
    float level = 0;
    std::array<float, Clip::bins> trace {};
    String status = "Abre una instrumental para empezar";
    Rectangle<int> area, lanes;

    void update()
    {
        const bool available = ! busy && ! waiting;
        const bool ready = available && ! running;
        load.setEnabled (ready);
        play.setEnabled (available && base && ! writing);
        record.setEnabled (available && base && (! running || writing));
        rewind.setEnabled (available && base && ! writing);
        previous.setEnabled (ready && selected > 0);
        next.setEnabled (ready && selected + 1 < (int) takes.size());
        play.icon = running && ! writing ? square : triangle;
        record.icon = writing ? square : mic;
        record.setTitle (writing ? "Detener" : "Grabar");
        play.setTitle (running && ! writing ? "Detener" : "Reproducir");
        repaint();
    }

    void choose()
    {
        chooser = std::make_unique<FileChooser> ("Abrir instrumental", File(), "*.wav;*.flac;*.mp3;*.aif;*.aiff");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
            [safe = SafePointer<Studio> (this)] (const FileChooser& fc)
            {
                auto url = fc.getURLResult();
                if (safe && ! safe->running && ! safe->busy && ! safe->waiting && ! url.isEmpty())
                    safe->readClip (url, -1);
            });
    }

    void select (int index)
    {
        if (isPositiveAndBelow (index, (int) takes.size())) readClip (URL (takes[(size_t) index]), index);
    }

    void readClip (URL url, int index)
    {
        busy = true;
        status = String::fromUTF8 ("Leyendo audio…");
        update();
        pool.addJob ([safe = SafePointer<Studio> (this), url, index]
        {
            auto clip = std::make_shared<Clip>();
            auto result = clip->read (url);
            MessageManager::callAsync ([safe, clip, result, index]
            {
                if (! safe) return;
                safe->busy = false;
                if (result.failed()) safe->status = result.getErrorMessage();
                else
                {
                    if (index < 0)
                    {
                        safe->base = clip;
                        safe->voice.reset();
                        safe->takes.clear();
                    }
                    else safe->voice = clip;
                    safe->selected = index;
                    safe->position = 0;
                    safe->status = "Usa auriculares con cable al grabar";
                }
                safe->update();
            });
        });
    }

    void arm()
    {
        if (RuntimePermissions::isGranted (RuntimePermissions::recordAudio)) return start (true);
        waiting = true;
        status = String::fromUTF8 ("Permite el acceso al micrófono");
        update();
        RuntimePermissions::request (RuntimePermissions::recordAudio,
            [safe = SafePointer<Studio> (this), ticket = ++request] (bool granted)
            {
                if (! safe || ticket != safe->request) return;
                safe->waiting = false;
                if (granted) safe->start (true);
                else { safe->status = String::fromUTF8 ("Activa el micrófono en Ajustes"); safe->update(); }
            });
    }

    void start (bool write)
    {
        if (! base || running || busy) return;
        auto error = devices.initialise (write ? 1 : 0, 2, nullptr, true);
        auto* device = devices.getCurrentAudioDevice();
        auto fail = [&] (String reason)
        {
            devices.closeAudioDevice();
            status = reason;
            update();
        };
        if (error.isNotEmpty() || ! device || ! device->isPlaying()
            || device->getActiveOutputChannels().isZero())
            return fail ("No hay salida de audio disponible");
        if (write && device->getActiveInputChannels().isZero()) return fail (String::fromUTF8 ("No hay entrada de micrófono"));
       #if JUCE_IOS
        if (write) device->setAudioPreprocessingEnabled (false);
       #endif
        hz = device->getCurrentSampleRate();
        if (! (hz >= 8000 && hz <= 96000)) return fail ("Frecuencia de audio no compatible");
        const int delay = jmax (0, device->getInputLatencyInSamples()) + jmax (0, device->getOutputLatencyInSamples());
        if (write)
        {
            const auto folder = File::getSpecialLocation (File::userDocumentsDirectory)
                                .getChildFile ("CotoStudio Pocket/Tomas");
            auto result = capture.open (folder, hz, disk, base->length(), delay);
            if (result.failed()) return fail (result.getErrorMessage());
        }
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            deck.start (*base, voice.get(), hz, write ? capture.writer.get() : nullptr, delay);
        }
        trace.fill (0);
        running = true;
        writing = write;
        position = 0;
        level = 0;
        status = write ? "Grabando voz seca" : "Reproduciendo";
        update();
    }

    void finish()
    {
        if (! running) return;
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            deck.stop (Deck::complete);
        }
        devices.closeAudioDevice();
        running = false;
        level = 0;
        if (writing)
        {
            writing = false;
            busy = true;
            status = String::fromUTF8 ("Guardando WAV…");
            const auto reason = deck.end;
            const auto frames = deck.frames;
            pool.addJob ([this, safe = SafePointer<Studio> (this), frames, reason, rate = hz]
            {
                auto clip = std::make_shared<Clip>();
                auto result = capture.finish (*clip, frames, rate, reason == Deck::complete);
                MessageManager::callAsync ([safe, clip, result, reason]
                {
                    if (! safe) return;
                    safe->busy = false;
                    if (result.failed()) safe->status = result.getErrorMessage();
                    else
                    {
                        safe->takes.push_back (safe->capture.path);
                        if (reason == Deck::complete || ! safe->voice)
                        {
                            safe->voice = clip;
                            safe->selected = (int) safe->takes.size() - 1;
                        }
                        safe->status = reason == Deck::complete ? "WAV guardado en CotoStudio Pocket/Tomas"
                                                               : String::fromUTF8 ("Grabación interrumpida · WAV parcial");
                    }
                    safe->position = 0;
                    safe->update();
                });
            });
        }
        else
        {
            position = 0;
            status = deck.end == Deck::complete ? "Listo para reproducir" : String::fromUTF8 ("Reproducción interrumpida");
        }
        update();
    }

    void timerCallback() override
    {
        if (! running) return;
        bool finished;
        {
            const ScopedLock lock (devices.getAudioCallbackLock());
            finished = deck.mode == Deck::idle;
            position = jmin (base->length(), deck.cursor / hz);
            level = jmax (level * 0.85f, deck.peak);
            deck.peak = 0;
            if (writing) trace = deck.trace;
        }
        if (finished) finish();
        else repaint();
    }

    void audioDeviceIOCallbackWithContext (const float* const* in, int ni, float* const* out,
                                           int no, int n, const AudioIODeviceCallbackContext&) override
    {
        deck.process (ni > 0 ? in[0] : nullptr, out, no, n);
    }
    void audioDeviceAboutToStart (AudioIODevice*) override { deck.stop (Deck::interrupted); }
    void audioDeviceError (const String&) override { deck.stop (Deck::interrupted); }
    void audioDeviceStopped() override { deck.stop (Deck::interrupted); }
};
}
