// The previous step established a five-millisecond master limiter on all peers.
steps.push_back ({ "Recording profile: latency bypass is local, absent from snapshots, reversible and leaves enable untouched",
    [this]
    {
        auto& rec = peer2.getRecorder();
        auto find = [] (te::Edit& e) -> LimiterPlugin*
        {
            for (auto* p : e.getMasterPluginList())
                if (auto* l = dynamic_cast<LimiterPlugin*> (p))
                    return l;
            return nullptr;
        };
        auto* limiter = find (P2());
        if (! limiter || ! rec.canChangeProfile())
            return;

        const bool enabled = limiter->isEnabled();
        rec.setProfile (Recorder::Profile::software);
        const auto snapshot = peer2.getSync()->createSnapshot().toXmlString();
        const bool ok = limiter->isFrozen() && limiter->isEnabled() == enabled
                     && ! snapshot.contains (" frozen=")
                     && find (H()) && ! find (H())->isFrozen()
                     && find (P1()) && ! find (P1())->isFrozen();
        rec.setProfile (Recorder::Profile::mix);
        checks["masterProfile"] = ok && ! limiter->isFrozen() && limiter->isEnabled() == enabled;
    },
    [this] { return checks["masterProfile"] && hashesEqual(); } });
