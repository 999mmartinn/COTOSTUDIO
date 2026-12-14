// Run on a private song. This also covers a multi-channel pattern routed
// through one common bus. Its attenuation must occur once, and only in Wet.
{
    struct BounceTrial
    {
        std::unique_ptr<collab::Session> session;
        std::unique_ptr<Bouncer> renderer;
        Bouncer::Result result;
        juce::String sid, voice, bus;
        float dry = 0;
        bool finished = false, pass = false;
    };
    auto b = std::make_shared<BounceTrial>();
    steps.push_back ({ "Vocal Studio: local lyrics survive reopening without entering a song snapshot",
        [this, b]
        {
            b->session = std::make_unique<collab::Session> (engine);
            auto& local = *b->session;
            local.createLocalEdit();
            auto& e = *local.getEdit();
            auto folder = appdata::settingsFolder().getChildFile ("LyricTest-" + juce::Uuid().toString());
            auto a = folder.getChildFile ("a.coto"), other = folder.getChildFile ("b.coto");
            auto note = PrivateLyrics::location (e, a);
            const auto draft = juce::String::fromUTF8 ("[Verso]\nSólo aquí 9876_lyric_");
            note.getParentDirectory().createDirectory();
            bool written = note.replaceWithText (draft);
            PrivateLyrics lyrics;
            bool ok = written && lyrics.open (e, a) && lyrics.open (e, other) && lyrics.open (e, a)
                      && note.loadFileAsString() == draft && note != PrivateLyrics::location (e, other)
                      && ! local.getSync()->createSnapshot().toXmlString().contains ("9876_lyric_");
            note.deleteFile();
            checks["private-lyrics"] = ok;
        }, [this] { return checks["private-lyrics"]; } });
    for (auto mode : { Bouncer::Mode::dry, Bouncer::Mode::wet, Bouncer::Mode::wetWithSends })
    {
        steps.push_back ({ "Vocal Studio: quick bounce " + juce::String ((int) mode) + " placement, level, clean routing and undo",
            [b, mode, this]
            {
                b->finished = b->pass = false;
                auto& local = *b->session;
                auto& e = *local.getEdit();
                if (mode == Bouncer::Mode::dry)
                {
                    auto* bus = song::addInsert (e, "Quiet bus");
                    b->bus = bus->itemID.toString();
                    for (auto* t : song::getChannels (e)) song::setRoute (e, *t, b->bus);
                    song::getVolumePlugin (*bus)->volParam->setNormalisedParameter (0.25f, juce::sendNotification);
                    b->sid = song::getClips (e).getFirst()[song::ids::sid].toString();
                    b->renderer = std::make_unique<Bouncer> (engine, local.getAssetStore());
                }
                auto error = b->renderer->start (local.getSync()->createSnapshot(), b->sid,
                    [w = std::weak_ptr<BounceTrial> (b)] (const Bouncer::Result& r)
                    {
                        if (auto t = w.lock()) { t->result = r; t->finished = true; }
                    }, mode);
                if (error.isNotEmpty()) std::cout << "    " << error << std::endl;
            },
            [this, b, mode]
            {
                if (! b->finished) return b->pass;
                b->finished = false;
                if (! b->result.ok() || b->result.parts.size() != 1)
                {
                    std::cout << "    " << b->result.error << std::endl;
                    return false;
                }
                auto& local = *b->session;
                auto& e = *local.getEdit();
                auto source = song::getClips (e).getFirst();
                auto hash = b->result.parts.front().audio.hash;
                auto level = peakOf (local.getAssetStore().getFile (hash), 0.0, 0.4);
                if (mode == Bouncer::Mode::dry) b->dry = level;
                std::cout << "    dry=" << b->dry << " rendered=" << level << std::endl;
                auto& undo = e.getUndoManager();
                undo.beginNewTransaction();
                auto clips = Bouncer::apply (e, b->result);
                if (clips.size() != 1) return false;
                auto copy = clips.getFirst();
                auto* t = song::findChannel (e, copy[song::ids::ch].toString());
                bool ok = t && song::getRoute (*t).isEmpty() && (bool) source["bounceMuted"]
                          && (int) copy[song::ids::lane] > (int) source[song::ids::lane]
                          && (double) copy[song::ids::start] == (double) source[song::ids::start]
                          && level > 0 && (mode == Bouncer::Mode::dry || level < b->dry * 0.8f);
                if (mode == Bouncer::Mode::wet)
                {
                    b->sid = copy[song::ids::sid].toString();
                    b->voice = song::getChannelID (*t);
                    song::setRoute (e, *t, b->bus);
                    for (auto* channel : song::getChannels (e))
                        if (channel != t) song::setRoute (e, *channel, {});
                    ok = ok && freeze::blocked (e, *t, true).isEmpty();
                }
                else
                {
                    undo.beginNewTransaction();
                    ok = undo.undo() && ! (bool) source["bounceMuted"] && ok;
                }
                return b->pass = ok;
            }, 20000 });
    }
}
