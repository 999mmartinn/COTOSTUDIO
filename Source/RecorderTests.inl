// Included after the fixed-range punch checks. The simulated microphone and
// the three peers are already up, and no existing take needs to be changed.
{
    steps.push_back ({ "Recording profiles: local input overrides, Mix restores previous choice",
        [this]
        {
            auto& rec = peer2.getRecorder();
            const auto prior = rec.isMonitoring();
            rec.setMonitoring (false);
            rec.setProfile (Recorder::Profile::software);
            bool ok = rec.isMonitoring() && rec.getProfile() == Recorder::Profile::software;
            rec.setProfile (Recorder::Profile::direct);
            ok = ok && ! rec.isMonitoring() && rec.getProfile() == Recorder::Profile::direct;
            rec.setProfile (Recorder::Profile::mix);
            checks["profile"] = ok && ! rec.isMonitoring() && host.getRecorder().getProfile() == Recorder::Profile::mix;
            rec.setMonitoring (prior);
        },
        [this] { return checks["profile"] && hashesEqual(); } });

    auto starts = std::make_shared<std::array<double, 2>>();
    steps.push_back ({ "QuickPunch: two R-in/R-out pairs during playback retain timing, signal and routing on all peers",
        [this, starts]
        {
            auto& rec = peer2.getRecorder();
            rec.setPunch ({ true, 4.0, 12.0, 1 });
            rec.setQuickPunchEnabled (true);
            bool ok = ! rec.getPunch().isActive() && ! rec.isLoopEnabled();
            peer2.setPlaying (true, timeOfBeat (P2(), 2.0));
            auto& transport = P2().getTransport();
            for (int i = 0; i < 2; ++i)
            {
                soundCard->feed (0.25, 0.0f);
                auto* ctx = transport.getCurrentPlaybackContext();
                if (ctx == nullptr)
                {
                    ok = false;
                    break;
                }
                const double start = (*starts)[i] = ctx->getPosition().inSeconds();
                // Pass a deliberately different marker to catch accidental seeks.
                const bool started = peer2.startRecording (0.0);
                rec.setProfile (Recorder::Profile::direct);
                ok = ok && started && peer2.isRecording() && start > 0.1
                     && rec.getProfile() == Recorder::Profile::mix;
                soundCard->feed (0.55, i == 0 ? 0.5f : 0.25f);
                const bool stopped = rec.quickPunchOut();
                soundCard->feed (0.10, 0.0f);
                ctx = transport.getCurrentPlaybackContext();
                ok = ok && stopped && ! peer2.isRecording() && transport.isPlaying()
                     && ctx != nullptr && std::abs (ctx->getPosition().inSeconds() - start - 0.65) < 0.05;
            }
            peer2.setPlaying (false, 0.0);
            rec.setQuickPunchEnabled (false);
            rec.setPunch ({});
            checks["quickPunch"] = ok;
        },
        [this, starts]
        {
            soundCard->feed (0.01, 0.0f);
            if (! checks["quickPunch"] || peer2.getRecorder().isBusy() || ! hashesEqual())
                return false;
            for (int i = 0; i < 2; ++i)
            {
                const auto name = "Vocals take " + juce::String (4 + i);
                const auto clip = clipOfChannel (H(), name);
                const auto hash = clip[song::ids::asset].toString();
                if (! clip.isValid() || ! hasVerified (host, hash) || ! hasVerified (peer1, hash)
                    || std::abs (timeOfBeat (H(), (double) clip[song::ids::start]) - (*starts)[i]) > 0.03
                    || std::abs ((double) clip[song::ids::duration] - 0.55) > 0.05
                    || std::abs (peakOf (host.getAssetStore().getFile (hash), 0.1, 0.2) - (i == 0 ? 0.5 : 0.25)) > 0.02
                    || ! everywhere ([&] (te::Edit& e)
                        {
                            auto* take = ch (e, name);
                            return take && song::resolveRoute (e, *take) == insert (e, "Vocals")
                                && clipOfChannel (e, name)[song::ids::asset].toString() == hash;
                        }))
                    return false;
            }
            return true;
        }, 20000 });
}
