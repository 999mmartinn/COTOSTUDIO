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
            bool written = note.replaceWithText (draft, false, false, "\n");
            PrivateLyrics lyrics;
            bool ok = written && lyrics.open (e, a) && lyrics.open (e, other) && lyrics.open (e, a)
                      && note.loadFileAsString() == draft && note != PrivateLyrics::location (e, other)
                      && ! local.getSync()->createSnapshot().toXmlString().contains ("9876_lyric_");
            auto saved = folder.getChildFile ("saved.coto");
            lyrics.setVisible (false);
            auto copy = PrivateLyrics::location (e, saved);
            ok = ok && lyrics.open (e, saved, true) && copy.loadFileAsString() == draft
                 && PrivateLyrics::location (e, {}, "template-1") != PrivateLyrics::location (e, {}, "template-2");
            // Switch songs in the same event, before TextEditor posts its callback.
            bool edited = false;
            for (auto* child : lyrics.getChildren())
                if (auto* editor = dynamic_cast<juce::TextEditor*> (child))
                {
                    editor->setCaretPosition (editor->getTotalNumChars());
                    editor->insertTextAtCaret ("!");
                    edited = true;
                }
            ok = ok && edited && lyrics.open (e, other) && copy.loadFileAsString() == draft + "!"
                 && ! PrivateLyrics::location (e, other).exists();
            copy.deleteFile();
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
                juce::ValueTree source;
                for (auto c : song::getClips (e))
                    if (c[song::ids::sid].toString() == b->sid) source = c;
                if (! source.isValid()) return false;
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
                if (! t) return false;
                bool ok = song::getRoute (*t).isEmpty() && (bool) source["bounceMuted"]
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
                    if (! ok) std::cout << "    Invalid bounce placement or routing" << std::endl;
                    auto reason = freeze::blocked (e, *t, true);
                    if (reason.isNotEmpty()) std::cout << "    " << reason << std::endl;
                    ok = ok && reason.isEmpty();
                }
                else
                {
                    undo.beginNewTransaction();
                    ok = undo.undo() && ! (bool) source["bounceMuted"] && ok;
                }
                return b->pass = ok;
            }, 20000 });
    }
    for (int through : { -1, 1 })
    {
        steps.push_back ({ through < 0 ? "Vocal Studio: new take invalidates vocal freeze"
                                       : "Vocal Studio: changed insert invalidates partial freeze",
            [b, through]
            {
                b->finished = b->pass = false;
                auto& local = *b->session;
                auto& e = *local.getEdit();
                if (through >= 0)
                    song::putEffect (e, song::findInsert (e, b->bus),
                                     e.getPluginCache().createNewPlugin (DelayPlugin::xmlTypeName, {}), -1);
                auto error = b->renderer->freeze (local.getSync()->createSnapshot(), b->voice,
                    [w = std::weak_ptr<BounceTrial> (b)] (const Bouncer::Result& r)
                    {
                        if (auto t = w.lock()) { t->result = r; t->finished = true; }
                    }, through);
                if (error.isNotEmpty()) std::cout << "    " << error << std::endl;
            },
            [b, through]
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
                auto* t = song::findChannel (e, b->voice);
                if (! t) return false;
                auto& compiler = *local.getCompiler();
                auto& playback = compiler.frozen;
                auto file = b->result.parts.front().audio;
                freeze::Render print { file.hash, freeze::revision (e, *t), b->bus, file.lengthSeconds, through };
                if (! playback.choose (*t, print, local.getAssetStore())) return false;
                compiler.setSongMode (true);
                compiler.compileNow();
                if (! playback.audible (b->voice)) return false;
                if (through < 0)
                {
                    auto extra = song::addRecordedTake (e, file, b->bus, 3.0, 0.0, 0.2);
                    compiler.compileNow();
                    if (! extra.isValid() || playback.audible (extra[song::ids::ch].toString())) return false;
                    song::removeClip (e, extra);
                }
                else
                {
                    auto fx = e.getPluginCache().createNewPlugin (ReverbPlugin::xmlTypeName, {});
                    song::putEffect (e, song::findInsert (e, b->bus), fx, 0);
                    compiler.compileNow();
                    if (fx->isFrozen()) return false;
                }
                return b->pass = ! playback.audible (b->voice) && playback.forExport().empty();
            }, 20000 });
    }
}
