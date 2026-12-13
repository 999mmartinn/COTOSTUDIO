#include "Recovery.h"
#include "EditSync.h"
#include "ProjectFile.h"

namespace collab
{

//==============================================================================
// What is NOT shared between peers.
//
// Node types: anything that describes this machine rather than the song.
static const juce::Identifier localNodeTypes[] =
{
    ids::SYNCLOCAL,                 // our own per-peer bookkeeping (ID range)
    "INPUTDEVICES",                 // which audio/MIDI inputs this PC has
    "VIEWSTATE",
    "TRANSPORT",                    // playhead, loop markers etc. (transport is synced separately)
    "OUTPUTDEVICES",                // a track's output device/route: per PC (applied from routeTo by MixerRouter)
    "AUDIOCLIP",                    // engine audio clips: built on each PC from the playlist (PatternCompiler)
    "CLICKTRACK",                   // the metronome: each person turns their own on/off
};

// Properties that are per-machine wherever they appear.
static const juce::Identifier localProperties[] =
{
    "windowX", "windowY", "windowLocked", "windowState",
    "renderParamPending", "frozen", // Local render playback, never propagate a disabled instrument to a peer.
    "lastSignificantChange", "modifiedBy", "mtime",
    "playSlotClips", "soloIsolate",   // written by the engine itself while it plays; not used by this app
};

// Properties that ARE sent, but are left out of the divergence hash because two
// peers can legitimately hold different bytes for the same sound (a plugin's
// saved chunk can contain UI sizes, timestamps...). Knob values are synced live.
static const juce::Identifier hashExcludedProperties[] =
{
    "state",
};

static const juce::Identifier stateProperty ("state");
static const juce::Identifier generatedProperty ("generated");
struct PluginCaptureVisit
{
    juce::ValueTree node;
    juce::Time at;
};

// Tracktion calls saveCustomPluginProperties before replacing or removing the chunk.
// Retain the identity and time here, and read the actual bytes after the pass returns.
static thread_local std::vector<PluginCaptureVisit>* pluginCapturePass = nullptr;

bool EditSync::isLocalNode (const juce::ValueTree& v)
{
    for (auto& t : localNodeTypes)
        if (v.hasType (t))
            return true;

    // Clips generated on each PC from the patterns (see PatternCompiler).
    return (bool) v[generatedProperty];
}

bool EditSync::isInsideLocal (const juce::ValueTree& v) const
{
    for (auto t = v; t.isValid() && t != root; t = t.getParent())
        if (isLocalNode (t))
            return true;

    return false;
}

bool EditSync::isLocalProperty (const juce::ValueTree&, const juce::Identifier& prop, bool forHash)
{
    if (prop == ids::stub)
        return true;

    for (auto& p : localProperties)
        if (prop == p)
            return true;

    if (forHash)
        for (auto& p : hashExcludedProperties)
            if (prop == p)
                return true;

    return false;
}

juce::ValueTree EditSync::filteredCopy (const juce::ValueTree& v, bool forHash, const juce::StringArray* pluginsWithoutKnobs)
{
    juce::ValueTree copy (v.getType());

    const bool skipKnobs = pluginsWithoutKnobs != nullptr && v.hasType (te::IDs::PLUGIN)
                            && pluginsWithoutKnobs->contains (v[te::IDs::id].toString());

    // For the hash, properties go in name order: the same values set in another order
    // (two people changing one node at the same moment) are the same song.
    juce::Array<juce::Identifier> names;

    for (int i = 0; i < v.getNumProperties(); ++i)
        names.add (v.getPropertyName (i));

    if (forHash)
        std::sort (names.begin(), names.end(), [] (const juce::Identifier& a, const juce::Identifier& b)
                   { return a.toString() < b.toString(); });

    for (auto& name : names)
    {
        if (skipKnobs && name != te::IDs::type && name != te::IDs::id)
            continue;

        if (! isLocalProperty (v, name, forHash))
            copy.setProperty (name, v.getProperty (name), nullptr);
    }

    for (const auto& child : v)
        if (! isLocalNode (child))
            copy.appendChild (filteredCopy (child, forHash, pluginsWithoutKnobs), nullptr);

    // The order of notes inside a pattern (ours: PATTERN, the engine's: SEQUENCE) doesn't change the music, and two
    // people adding notes at the same moment can end up with them in a different
    // order: don't count that as a difference.
    if (forHash && copy.getNumChildren() > 1
         && (v.hasType (te::IDs::SEQUENCE) || v.hasType ("PATTERN") || v.hasType ("PLAYLIST") || v.hasType ("ASSETS")
              || v.hasType ("PCLIP") || v.hasType ("SENDS")))
    {
        // The order is by "type + ID + the child's whole XML". 2.1 built that text inside every
        // comparison: a pattern of 500 notes was turned into XML ~10,000 times, every 1.5 s on
        // the host and every 2 s while editing. Now "type + ID" decides on its own whenever it
        // differs - the XML always starts with '<', which an ID never contains, so appending '<'
        // stands in for it exactly - and the XML is only made for children whose type + ID are
        // the same (those without an ID). Same order, so the hash is exactly 2.1's.
        struct Keyed
        {
            juce::String prefix;
            juce::ValueTree child;
            mutable juce::String xml;
            mutable bool hasXml = false;

            const juce::String& getXml() const
            {
                if (! hasXml)
                {
                    xml = child.toXmlString();
                    hasXml = true;
                }

                return xml;
            }
        };

        std::vector<Keyed> keyed;
        keyed.reserve ((size_t) copy.getNumChildren());

        for (const auto& child : copy)
            keyed.push_back ({ child.getType().toString() + stableKeyOf (child) + "<", child });

        std::stable_sort (keyed.begin(), keyed.end(), [] (const Keyed& a, const Keyed& b)
        {
            const int c = a.prefix.compare (b.prefix);
            return c != 0 ? c < 0 : a.getXml().compare (b.getXml()) < 0;
        });

        copy.removeAllChildren (nullptr);

        for (auto& k : keyed)
            copy.appendChild (k.child, nullptr);
    }

    return copy;
}

juce::String EditSync::describeFirstDifference (const juce::ValueTree& a, const juce::ValueTree& b)
{
    auto la = juce::StringArray::fromLines (filteredCopy (a, true).toXmlString());
    auto lb = juce::StringArray::fromLines (filteredCopy (b, true).toXmlString());

    for (int i = 0; i < juce::jmax (la.size(), lb.size()); ++i)
        if (la[i] != lb[i])
            return "line " + juce::String (i + 1) + "\n  mine:  " + la[i].trim().substring (0, 160)
                                                 + "\n  other: " + lb[i].trim().substring (0, 160);

    return "no difference";
}

//==============================================================================
EditSync::EditSync (te::Edit& e)
    : edit (e), root (e.state)
{
    trace = juce::SystemStats::getEnvironmentVariable ("SYNCTEST_TRACE", {}).isNotEmpty();
    root.addListener (this);
    for (auto plugin : te::getAllPlugins (edit, true))
        rememberPluginState (plugin->state);
    refreshParameterListeners();
    startTimer (30);
}

EditSync::~EditSync()
{
    stopTimer();
    cancelPendingUpdate();
    root.removeListener (this);
    removeAllParameterListeners();
}

void EditSync::log (const juce::String& s)
{
    if (onLog)
        onLog (s);
}

void EditSync::send (const juce::ValueTree& op)
{
    ++stats.sent;

    auto kind = op[ids::kind].toString();
    auto desc = kind == "param" ? kind : kind + " " + resolve (op[ids::path].toString()).getType().toString();
    ++sentKinds[desc];

    if (trace)
        log ("SEND " + desc + " " + op[ids::path].toString()
              + (op.getNumChildren() > 0 ? "  " + op.getChild (0).toXmlString().replace ("\n", " ").substring (0, 300)
                                         : juce::String()));

    if (onLocalOp)
        onLocalOp (op);
}

//==============================================================================
// Addressing: "TRACK:1013/MIDICLIP:1020/SEQUENCE#0/NOTE#3"
// Children with an ID are named by it; others by their position among
// siblings of the same type that also have no ID.

static int actualIndexForSynced (const juce::ValueTree& parent, int syncedIndex)
{
    int n = 0;

    for (int i = 0; i < parent.getNumChildren(); ++i)
    {
        if (EditSync::isLocalNode (parent.getChild (i)))
            continue;

        if (n == syncedIndex)
            return i;

        ++n;
    }

    return parent.getNumChildren();
}

bool EditSync::needsSyncID (const juce::ValueTree& child)
{
    static const juce::Identifier listItems[] = { "NOTE", "CONTROL", "SYSEX", "PATTERN", "PNOTE", "PCLIP", "ASSET" };

    if (child.hasProperty (te::IDs::id) || child.hasProperty (ids::sid))
        return false;

    for (auto& t : listItems)
        if (child.hasType (t))
            return true;

    return false;
}

juce::String EditSync::stableKeyOf (const juce::ValueTree& child)
{
    if (child.hasProperty (te::IDs::id))
        return child.getType().toString() + ":" + child[te::IDs::id].toString();

    if (child.hasProperty (ids::sid))
        return child.getType().toString() + "~" + child[ids::sid].toString();

    return {};
}

juce::String EditSync::keyOf (const juce::ValueTree& parent, const juce::ValueTree& child)
{
    auto stable = stableKeyOf (child);

    if (stable.isNotEmpty())
        return stable;

    int n = 0;

    for (const auto& c : parent)
    {
        if (c == child)
            break;

        if (c.hasType (child.getType()) && stableKeyOf (c).isEmpty() && ! isLocalNode (c))
            ++n;
    }

    return child.getType().toString() + "#" + juce::String (n);
}

juce::String EditSync::pathOf (const juce::ValueTree& node) const
{
    juce::StringArray keys;

    for (auto v = node; v != root; )
    {
        auto parent = v.getParent();

        if (! parent.isValid() || isLocalNode (v))
            return "!";

        keys.insert (0, keyOf (parent, v));
        v = parent;
    }

    return keys.joinIntoString ("/");
}

bool EditSync::isAttachedAndShared (const juce::ValueTree& v) const
{
    return pathOf (v) != "!";
}

int EditSync::depthOf (const juce::String& path)
{
    return path.isEmpty() ? 0 : juce::StringArray::fromTokens (path, "/", {}).size();
}

juce::ValueTree EditSync::resolve (const juce::String& path) const
{
    auto v = root;

    for (auto& key : juce::StringArray::fromTokens (path, "/", {}))
    {
        if (key.isEmpty())
            continue;

        juce::ValueTree next;

        if (key.contains (":") || key.contains ("~"))
        {
            for (const auto& c : v)
                if (! isLocalNode (c) && stableKeyOf (c) == key)
                    { next = c; break; }
        }
        else
        {
            auto type = key.upToFirstOccurrenceOf ("#", false, false);
            int wanted = key.fromFirstOccurrenceOf ("#", false, false).getIntValue();
            int n = 0;

            for (const auto& c : v)
            {
                if (c.getType().toString() == type && stableKeyOf (c).isEmpty() && ! isLocalNode (c))
                {
                    if (n == wanted)
                        { next = c; break; }

                    ++n;
                }
            }
        }

        if (! next.isValid())
            return {};

        v = next;
    }

    return v;
}

//==============================================================================
// Collecting local changes

void EditSync::valueTreePropertyChanged (juce::ValueTree& v, const juce::Identifier& prop)
{
    // Any change the hashes could see (local or remote) makes them be worked out again.
    // "generated" turns a clip into this PC's own: the hashes leave it out from then on.
    if (prop == generatedProperty || ! (isLocalProperty (v, prop, false) || isInsideLocal (v)))
        songTreeChanged();

    // Tracktion can assign a plugin's ID during insertion, after our child-added callback.
    // Remember the state under the assigned ID before anything can replace it.
    if (v.hasType (te::IDs::PLUGIN) && (prop == stateProperty || prop == te::IDs::id))
        rememberPluginState (v);

    if (v.hasType (te::IDs::PLUGIN))
        if (auto record = pluginStateRecords.find (v[te::IDs::id].toString());
            record != pluginStateRecords.end() && record->second.node == v)
        {
            if (prop == stateProperty)
            {
                record->second.capturedChunk = juce::String();
                record->second.capturedAt = {};
            }
            else if (prop == te::IDs::filename || prop == te::IDs::uid
                     || prop == te::IDs::uniqueId || prop == te::IDs::type)
            {
                pluginStateRecords.erase (record);
            }
        }

    if (applyingDepth > 0 || isLocalProperty (v, prop, false) || isInsideLocal (v))
        return;

    if (isAutomationWrite (v, prop))
        return;   // automation playing on this PC, not an edit

    if (prop == stateProperty)
    {
        if (ScopedPluginStateCommit::depth > 0)
        {
            stateDirty.addIfNotAlreadyThere (v);
            triggerAsyncUpdate();
        }

        return;
    }

    auto index = propsDirty.indexOf (v);

    if (index < 0)
    {
        propsDirty.add (v);
        propsDirtyNames.add ({});
        index = propsDirty.size() - 1;
    }

    propsDirtyNames.getReference (index).addIfNotAlreadyThere (prop);
    triggerAsyncUpdate();
}

void EditSync::valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child)
{
    // A plugin can enter the song already carrying a state: undoing a delete, a paste, a duplicate,
    // a remote add. Its state has to be known before anything replaces it, or a later failed
    // capture would find no valid state to keep.
    const auto rememberAdded = [this] (const auto& self, const juce::ValueTree& node) -> void
    {
        if (node.hasType (te::IDs::PLUGIN))
            rememberPluginState (node);

        // Notes are the bulk of a track and cannot hold a plugin.
        if (node.hasType (te::IDs::NOTE))
            return;

        for (const auto& grandchild : node)
            self (self, grandchild);
    };
    rememberAdded (rememberAdded, child);

    if (! isLocalNode (child) && ! isInsideLocal (parent))
        songTreeChanged();

    if (applyingDepth > 0 || isLocalNode (child) || isInsideLocal (parent))
        return;

    if (needsSyncID (child))
        child.setProperty (ids::sid, juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()), nullptr);

    childrenDirty.addIfNotAlreadyThere (parent);
    addedChildren.addIfNotAlreadyThere (child);
    triggerAsyncUpdate();
}

void EditSync::valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int)
{
    if (child.hasType (te::IDs::PLUGIN) || child.getNumChildren() > 0)
        std::erase_if (pluginStateRecords, [this] (const auto& entry)
        {
            return ! entry.second.node.isAChildOf (root);
        });

    if (! isLocalNode (child) && ! isInsideLocal (parent))
        songTreeChanged();

    if (applyingDepth > 0 || isLocalNode (child) || isInsideLocal (parent))
        return;

    addedChildren.removeAllInstancesOf (child);
    auto key = stableKeyOf (child);

    if (key.isNotEmpty())
    {
        auto it = std::find_if (removedKeys.begin(), removedKeys.end(), [&] (auto& p) { return p.first == parent; });

        if (it == removedKeys.end())
            removedKeys.push_back ({ parent, juce::StringArray (key) });
        else
            it->second.addIfNotAlreadyThere (key);
    }

    childrenDirty.addIfNotAlreadyThere (parent);
    triggerAsyncUpdate();
}

void EditSync::valueTreeChildOrderChanged (juce::ValueTree& parent, int, int)
{
    if (! isInsideLocal (parent))
        songTreeChanged();

    if (applyingDepth > 0 || isInsideLocal (parent))
        return;

    childrenDirty.addIfNotAlreadyThere (parent);
    triggerAsyncUpdate();
}

void EditSync::handleAsyncUpdate()
{
    flushNow();
}

juce::ValueTree EditSync::describeChildren (const juce::ValueTree& node) const
{
    juce::ValueTree desc (node.getType());

    for (const auto& child : node)
    {
        if (isLocalNode (child))
            continue;

        if (stableKeyOf (child).isNotEmpty() && ! addedChildren.contains (child))
        {
            // The receiver already has this one: name it, don't resend it.
            juce::ValueTree stub (child.getType());

            if (child.hasProperty (te::IDs::id))
                stub.setProperty (te::IDs::id, child[te::IDs::id], nullptr);
            else
                stub.setProperty (ids::sid, child[ids::sid], nullptr);

            stub.setProperty (ids::stub, true, nullptr);
            desc.appendChild (stub, nullptr);
        }
        else
        {
            desc.appendChild (filteredCopy (child, false), nullptr);
        }
    }

    for (auto& [parent, keys] : removedKeys)
        if (parent == node)
            desc.setProperty (ids::removedKeys, keys.joinIntoString ("|"), nullptr);

    return desc;
}

juce::ValueTree EditSync::describeProps (const juce::ValueTree& node, const juce::Array<juce::Identifier>& changed,
                                         juce::StringArray& removed) const
{
    juce::ValueTree desc (node.getType());

    for (auto& name : changed)
    {
        if (isLocalProperty (node, name, false) || name == stateProperty)
            continue;

        if (node.hasProperty (name))
            desc.setProperty (name, node.getProperty (name), nullptr);
        else
            removed.addIfNotAlreadyThere (name.toString());
    }

    return desc;
}

void EditSync::flushNow()
{
    cancelPendingUpdate();

    if (propsDirty.isEmpty() && childrenDirty.isEmpty() && stateDirty.isEmpty())
        return;

    struct Pending { juce::String path; int depth; juce::ValueTree op; };
    std::vector<Pending> childOps, propOps;

    for (auto& node : childrenDirty)
    {
        auto path = pathOf (node);

        if (path == "!")
            continue;

        juce::ValueTree op (ids::OP);
        op.setProperty (ids::kind, "children", nullptr);
        op.setProperty (ids::path, path, nullptr);
        op.appendChild (describeChildren (node), nullptr);
        childOps.push_back ({ path, depthOf (path), op });
    }

    // A node that travelled in full inside a "children" description doesn't
    // need its own "props" op.
    auto isCovered = [this] (const juce::ValueTree& node)
    {
        for (auto x = node; x.isValid() && x != root; x = x.getParent())
        {
            auto parent = x.getParent();

            if (childrenDirty.contains (parent) && (addedChildren.contains (x) || stableKeyOf (x).isEmpty()))
                return true;
        }

        return false;
    };

    for (int i = 0; i < propsDirty.size(); ++i)
    {
        auto node = propsDirty[i];
        auto path = pathOf (node);

        if (path == "!" || isCovered (node))
            continue;

        juce::StringArray removed;
        auto desc = describeProps (node, propsDirtyNames.getReference (i), removed);

        if (desc.getNumProperties() == 0 && removed.isEmpty())
            continue;

        juce::ValueTree op (ids::OP);
        op.setProperty (ids::kind, "props", nullptr);
        op.setProperty (ids::path, path, nullptr);

        if (! removed.isEmpty())
            op.setProperty (ids::removed, removed.joinIntoString ("|"), nullptr);

        op.appendChild (desc, nullptr);
        propOps.push_back ({ path, depthOf (path), op });
    }

    // Parents before children so every path exists when it is applied.
    auto byDepth = [] (const Pending& a, const Pending& b) { return a.depth < b.depth; };
    std::stable_sort (childOps.begin(), childOps.end(), byDepth);
    std::stable_sort (propOps.begin(), propOps.end(), byDepth);

    std::vector<juce::ValueTree> stateOps;

    for (auto& node : stateDirty)
    {
        auto path = pathOf (node);

        if (path == "!" || ! node.hasProperty (stateProperty))
            continue;

        juce::ValueTree op (ids::OP);
        op.setProperty (ids::kind, "pluginState", nullptr);
        op.setProperty (ids::path, path, nullptr);
        op.setProperty (ids::value, node[stateProperty], nullptr);
        stateOps.push_back (op);
    }

    propsDirty.clear();
    propsDirtyNames.clear();
    childrenDirty.clear();
    addedChildren.clear();
    removedKeys.clear();
    stateDirty.clear();

    for (auto& p : childOps)  send (p.op);
    for (auto& p : propOps)   send (p.op);
    for (auto& op : stateOps) send (op);
}

//==============================================================================
// Applying remote changes

bool EditSync::reconcileProps (juce::ValueTree& local, const juce::ValueTree& incoming, const juce::StringArray* removedOnly)
{
    for (int i = 0; i < incoming.getNumProperties(); ++i)
    {
        auto name = incoming.getPropertyName (i);

        if (isLocalProperty (local, name, false))
            continue;

        auto value = incoming.getProperty (name);

        if (! local.hasProperty (name) || local.getProperty (name) != value)
        {
            local.setProperty (name, value, nullptr);
            restoreExternalPluginStateIfNeeded (local, name);
        }
    }

    for (int i = local.getNumProperties(); --i >= 0;)
    {
        auto name = local.getPropertyName (i);

        if (isLocalProperty (local, name, false) || name == stateProperty || incoming.hasProperty (name))
            continue;

        if (removedOnly == nullptr || removedOnly->contains (name.toString()))
            local.removeProperty (name, nullptr);
    }

    // Built-in plugins: the engine updates the stored value but leaves the live
    // parameter alone ("always go via setParameter"), so push it through here.
    if (local.hasType (te::IDs::PLUGIN))
        if (auto plugin = te::findPluginForID (edit, te::EditItemID::fromVar (local[te::IDs::id])))
            if (dynamic_cast<te::ExternalPlugin*> (plugin.get()) == nullptr)
                for (auto* ap : plugin->getAutomatableParameters())
                    ap->updateFromAttachedValue();

    return true;
}

bool EditSync::reconcileNode (juce::ValueTree& local, const juce::ValueTree& incoming)
{
    bool ok = reconcileProps (local, incoming);
    return reconcileChildren (local, incoming) && ok;
}

bool EditSync::reconcileChildren (juce::ValueTree& local, const juce::ValueTree& incoming)
{
    bool ok = true;

    juce::Array<juce::ValueTree> existing;

    for (const auto& c : local)
        if (! isLocalNode (c))
            existing.add (c);

    const auto removed = juce::StringArray::fromTokens (incoming[ids::removedKeys].toString(), "|", {});
    juce::Array<juce::ValueTree> desired;
    std::map<juce::String, int> occurrence;

    for (const auto& inc : incoming)
    {
        juce::ValueTree match;
        const auto key = stableKeyOf (inc);

        if (key.isNotEmpty())
        {
            for (auto& c : existing)
                if (stableKeyOf (c) == key && ! desired.contains (c))
                    { match = c; break; }
        }
        else
        {
            const auto type = inc.getType();
            const int wanted = occurrence[type.toString()]++;
            int n = 0;

            for (auto& c : existing)
            {
                if (c.hasType (type) && stableKeyOf (c).isEmpty())
                {
                    if (n == wanted)
                        { match = c; break; }

                    ++n;
                }
            }
        }

        if (match.isValid())
        {
            if (! (bool) inc[ids::stub])
                ok = reconcileNode (match, inc) && ok;

            desired.add (match);
        }
        else if ((bool) inc[ids::stub])
        {
            // The sender thinks we have it, but we don't: almost always because we
            // deleted it at the same moment. Keep our deletion. If the copies really
            // differ, the fingerprint check will catch it and fetch a fresh copy.
        }
        else
        {
            desired.add (inc.createCopy());
        }
    }

    // Children the sender didn't mention:
    //  - with a stable key: someone else probably added them at the same time,
    //    so keep them unless the sender explicitly removed them;
    //  - without one: the sender's list is the truth, remove them.
    for (auto& c : existing)
    {
        if (desired.contains (c))
            continue;

        const auto key = stableKeyOf (c);

        if (key.isEmpty() || removed.contains (key))
            local.removeChild (c, nullptr);
        else
            desired.add (c);
    }

    for (int i = 0; i < desired.size(); ++i)
    {
        auto child = desired.getReference (i);
        const int target = actualIndexForSynced (local, i);
        const int current = local.indexOf (child);

        if (current < 0)
            local.addChild (child, target, nullptr);
        else if (current != target && target < local.getNumChildren())
            local.moveChild (current, target, nullptr);
    }

    return ok;
}

bool EditSync::applyRemote (const juce::ValueTree& op)
{
    const auto kind = op[ids::kind].toString();

    if (kind == "param")
    {
        auto pluginID = op[ids::plugin].toString();
        auto paramID = op[ids::param].toString();
        auto value = (float) op[ids::value];

        if (auto plugin = te::findPluginForID (edit, te::EditItemID::fromVar (pluginID)))
        {
            if (auto ap = plugin->getAutomatableParameterByID (paramID))
            {
                lastRemoteParam[pluginID + "|" + paramID] = value;
                ScopedApplying sa (*this);
                ap->setParameter (value, juce::sendNotification);
                ++stats.paramsApplied;
                return true;
            }
        }

        // The plugin may simply not be installed on this PC: not a divergence.
        return true;
    }

    // Anything we had collected but not yet sent describes an older state of
    // the nodes we are about to change; send it first so ordering is kept.
    flushNow();

    ScopedApplying sa (*this);
    auto target = resolve (op[ids::path].toString());

    if (! target.isValid() || (kind != "pluginState" && op.getNumChildren() != 1))
    {
        ++stats.failed;
        log ("Could not find '" + op[ids::path].toString() + "' for a '" + kind + "' change");
        return false;
    }

    bool ok = false;

    if (kind == "pluginState")
    {
        if (target.getProperty (stateProperty) != op[ids::value])
        {
            target.setProperty (stateProperty, op[ids::value], nullptr);
            restoreExternalPluginStateIfNeeded (target, stateProperty);
        }

        ++stats.applied;
        return true;
    }

    if (kind == "props")
    {
        // Only what changed: other properties of this node keep their (maybe newer) values.
        auto removed = juce::StringArray::fromTokens (op[ids::removed].toString(), "|", {});
        removed.removeEmptyStrings();
        ok = reconcileProps (target, op.getChild (0), &removed);
    }
    else if (kind == "children")
        ok = reconcileChildren (target, op.getChild (0));

    if (ok)
        ++stats.applied;
    else
    {
        ++stats.failed;
        log ("Could not fully apply a '" + kind + "' change at '" + op[ids::path].toString() + "'");
    }

    return ok;
}

void EditSync::restoreExternalPluginStateIfNeeded (const juce::ValueTree& node, const juce::Identifier& prop)
{
    // A third-party plugin's full state (preset, internal settings) arrives as the
    // "state" property. Tracktion doesn't reload it by itself, so do it here.
    if (prop != stateProperty || ! node.hasType (te::IDs::PLUGIN))
        return;

    if (auto plugin = te::findPluginForID (edit, te::EditItemID::fromVar (node[te::IDs::id])))
        if (auto ext = dynamic_cast<te::ExternalPlugin*> (plugin.get()))
        {
            recovery::Operation operation ("Restore plugin state", &ext->desc);
            ext->restorePluginStateFromValueTree (node);
            operation.complete();
        }
}

//==============================================================================
// Live knobs of third-party plugins

void EditSync::parameterChanged (te::AutomatableParameter& param, float newValue)
{
    if (trace)
        log ("knob " + param.paramID + " = " + juce::String (newValue) + (applyingDepth > 0 ? " (remote)" : ""));

    auto* plugin = param.getPlugin();

    if (plugin == nullptr)
        return;

    notePluginChange (plugin->state);
    // A knob or program change can precede the next full VST chunk.
    // Invalidate only the affected route, including remote tweaks.
    if (! param.hasAutomationPoints())
        plugin->state.setProperty ("renderParamPending", true, nullptr);

    if (applyingDepth > 0)
        return;

    auto pluginID = plugin->itemID.toString();
    auto key = pluginID + "|" + param.paramID;
    lastTweaked = key;

    // An automated knob belongs to the automation (each PC plays it): moves aren't sent.
    if (param.hasAutomationPoints())
        return;

    // Ignore the plugin echoing back a value we just received.
    if (auto it = lastRemoteParam.find (key); it != lastRemoteParam.end())
    {
        if (std::abs (it->second - newValue) < 1.0e-6f)
            return;

        lastRemoteParam.erase (it);
    }

    pendingParams[key] = { pluginID, param.paramID, newValue };
}

void EditSync::flushPendingParams()
{
    for (auto& [key, p] : pendingParams)
    {
        juce::ValueTree op (ids::OP);
        op.setProperty (ids::kind, "param", nullptr);
        op.setProperty (ids::plugin, p.pluginID, nullptr);
        op.setProperty (ids::param, p.paramID, nullptr);
        op.setProperty (ids::value, p.value, nullptr);
        ++stats.paramsSent;
        send (op);
    }

    pendingParams.clear();
}

void EditSync::refreshParameterListeners()
{
    // Only third-party plugins: built-in plugins store their knobs in the tree,
    // which is already synced, so listening to them too would send twice.
    std::vector<te::AutomatableParameter::Ptr> current;

    for (auto plugin : te::getAllPlugins (edit, false))
        if (dynamic_cast<te::ExternalPlugin*> (plugin) != nullptr)
            for (auto* ap : plugin->getAutomatableParameters())
                current.push_back (ap);

    std::set<te::AutomatableParameter*> currentSet;

    for (auto& p : current)
        currentSet.insert (p.get());

    if (currentSet == listenedSet)
        return;

    for (auto& p : listenedParams)
        if (currentSet.count (p.get()) == 0)
            p->removeListener (this);

    for (auto& p : current)
        if (listenedSet.count (p.get()) == 0)
            p->addListener (this);

    if (trace)
        log ("listening to " + juce::String ((int) current.size()) + " plugin parameters");

    listenedParams = std::move (current);
    listenedSet = std::move (currentSet);
}

void EditSync::removeAllParameterListeners()
{
    for (auto& p : listenedParams)
        p->removeListener (this);

    listenedParams.clear();
    listenedSet.clear();
}

void EditSync::timerCallback()
{
    flushPendingParams();

    // Plugin instances (and so their knobs) appear asynchronously. A cheap check
    // every tick notices new ones within ~30 ms, so an early knob move isn't
    // missed; the full check about once a second catches anything else. (It ran
    // ~7 times a second, listing every knob of every plugin: thousands with big
    // instruments, all on the window's thread.) The cheap check also notices a plugin
    // that rebuilt its knobs (its first and last knob are new objects then).
    juce::int64 signature = 0;

    for (auto plugin : te::getAllPlugins (edit, false))
    {
        if (dynamic_cast<te::ExternalPlugin*> (plugin) == nullptr)
            continue;

        const int numParams = plugin->getNumAutomatableParameters();
        signature = signature * 31 + (juce::int64) (juce::pointer_sized_int) plugin + numParams;

        if (numParams > 0)
            signature = signature * 31 + (juce::int64) (juce::pointer_sized_int) plugin->getAutomatableParameter (0).get()
                                       + (juce::int64) (juce::pointer_sized_int) plugin->getAutomatableParameter (numParams - 1).get();
    }

    if (signature != pluginSignature || ++tick % 33 == 0)
    {
        pluginSignature = signature;
        refreshParameterListeners();
    }
}

//==============================================================================
juce::StringArray EditSync::getTopSentKinds (int maxItems) const
{
    std::vector<std::pair<int, juce::String>> sorted;

    for (auto& [k, n] : sentKinds)
        sorted.push_back ({ n, k });

    std::sort (sorted.begin(), sorted.end(), [] (auto& a, auto& b) { return a.first > b.first; });

    juce::StringArray out;

    for (size_t i = 0; i < sorted.size() && (int) i < maxItems; ++i)
        out.add (juce::String (sorted[i].first) + "x  " + sorted[i].second);

    return out;
}

void EditSync::assignMissingSyncIDs()
{
    std::function<void (juce::ValueTree)> visit = [&] (juce::ValueTree v)
    {
        for (auto c : v)
        {
            if (needsSyncID (c))
                c.setProperty (ids::sid, juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()), nullptr);

            visit (c);
        }
    };

    visit (root);
}

juce::StringArray EditSync::findAutomatedPlugins (const juce::ValueTree& root)
{
    // Automation clips: SONGMODEL/PLAYLIST/PCLIP kind="auto" plugin=... (see SongModel.h).
    juce::StringArray result;
    auto playlist = root.getChildWithName ("SONGMODEL").getChildWithName ("PLAYLIST");

    for (auto c : playlist)
        if (c["kind"].toString() == "auto")
            result.addIfNotAlreadyThere (c["plugin"].toString());

    return result;
}

bool EditSync::isAutomationWrite (const juce::ValueTree& v, const juce::Identifier& prop) const
{
    if (! v.hasType (te::IDs::PLUGIN))
        return false;

    const auto value = v[prop];

    if (! (value.isDouble() || value.isInt() || value.isInt64()))
        return false;

    auto plugin = te::findPluginForID (edit, te::EditItemID::fromVar (v[te::IDs::id]));

    if (plugin == nullptr)
        return false;

    // The engine writes an automated knob's current value into the plugin's state
    // as it plays. Those writes are this PC's playback, not anyone's edit.
    const float f = (float) (double) value;

    for (auto* param : plugin->getAutomatableParameters())
        if (param->hasAutomationPoints() && std::abs (param->getCurrentValue() - f) < 1.0e-6f)
            return true;

    return false;
}

juce::int64 EditSync::computeHash() const
{
    if (! hashValid)
    {
        const auto automated = findAutomatedPlugins (root);
        cachedHash = filteredCopy (root, true, &automated).toXmlString().hashCode64();
        hashValid = true;
    }

    return cachedHash;
}

juce::int64 EditSync::computeContentHash() const
{
    if (! contentHashValid)
    {
        const auto automated = findAutomatedPlugins (root);
        auto copy = filteredCopy (root, true, &automated);
        juce::StringArray parts;

        for (auto child : copy)
            parts.add (child.toXmlString());

        parts.sort (false);
        copy.removeAllChildren (nullptr);
        cachedContentHash = (copy.toXmlString() + parts.joinIntoString ("\n")).hashCode64();
        contentHashValid = true;
    }

    return cachedContentHash;
}

bool EditSync::applySnapshotInPlace (const juce::ValueTree& snapshot)
{
    flushNow();   // (whatever was collected describes the old copy; the caller drops it)

    {
        ScopedApplying sa (*this);
        auto local = root;
        mergeNodeInPlace (local, snapshot);
    }

    const auto automated = findAutomatedPlugins (root);
    return filteredCopy (root, true, &automated).toXmlString() == filteredCopy (snapshot, true, &automated).toXmlString();
}

void EditSync::mergeNodeInPlace (juce::ValueTree& local, const juce::ValueTree& incoming)
{
    // Properties: the host's, except per-PC ones and a plugin's saved chunk (kept as it is here).
    for (int i = 0; i < incoming.getNumProperties(); ++i)
    {
        const auto name = incoming.getPropertyName (i);

        if (isLocalProperty (local, name, false) || name == stateProperty)
            continue;

        if (! local.hasProperty (name) || local.getProperty (name) != incoming.getProperty (name))
            local.setProperty (name, incoming.getProperty (name), nullptr);
    }

    for (int i = local.getNumProperties(); --i >= 0;)
    {
        const auto name = local.getPropertyName (i);

        if (! isLocalProperty (local, name, false) && name != stateProperty && ! incoming.hasProperty (name))
            local.removeProperty (name, nullptr);
    }

    // Children: matched like a "children" change (by ID, or by position among siblings
    // without one); matched ones are merged, missing ones added, the rest removed -
    // the host's copy is the truth here.
    juce::Array<juce::ValueTree> existing, desired;

    for (const auto& c : local)
        if (! isLocalNode (c))
            existing.add (c);

    std::map<juce::String, int> occurrence;

    for (const auto& inc : incoming)
    {
        if (isLocalNode (inc))
            continue;

        juce::ValueTree match;
        const auto key = stableKeyOf (inc);

        if (key.isNotEmpty())
        {
            for (auto& c : existing)
                if (stableKeyOf (c) == key && ! desired.contains (c))
                    { match = c; break; }
        }
        else
        {
            const auto type = inc.getType();
            const int wanted = occurrence[type.toString()]++;
            int n = 0;

            for (auto& c : existing)
            {
                if (c.hasType (type) && stableKeyOf (c).isEmpty())
                {
                    if (n == wanted)
                        { match = c; break; }

                    ++n;
                }
            }
        }

        if (match.isValid())
        {
            mergeNodeInPlace (match, inc);
            desired.add (match);
        }
        else
        {
            desired.add (inc.createCopy());
        }
    }

    for (auto& c : existing)
        if (! desired.contains (c))
            local.removeChild (c, nullptr);

    for (int i = 0; i < desired.size(); ++i)
    {
        auto child = desired.getReference (i);
        const int target = actualIndexForSynced (local, i);
        const int current = local.indexOf (child);

        if (current < 0)
            local.addChild (child, target, nullptr);
        else if (current != target && target < local.getNumChildren())
            local.moveChild (current, target, nullptr);
    }
}

juce::ValueTree EditSync::createSnapshot()
{
    // Write every plugin's current state into the tree. These writes are sent
    // to the other peers too, so everyone keeps the same copy.
    recovery::Operation operation ("Capture project plugin states");
    std::vector<PluginCaptureVisit> visitedPlugins;
    const auto sequenceBeforeCapture = pluginChangeSequence;
    {
        const juce::ScopedValueSetter pass (pluginCapturePass, &visitedPlugins);
        edit.flushState();
    }
    lastFullCapturePass = juce::Time::getCurrentTime();

    for (const auto& [node, at] : visitedPlugins)
    {
        if (! node.isAChildOf (root))
            continue;

        const auto id = node[te::IDs::id].toString();
        const auto chunk = node[stateProperty].toString();
        if (id.isEmpty())
            continue;

        auto captured = node;
        captured.removeProperty ("renderParamPending", nullptr);
        auto& record = pluginStateRecords[id];
        const auto lastChange = record.node == node ? record.changeSequence : 0;
        record = { node, chunk, at, lastChange, sequenceBeforeCapture };
    }

    flushNow();
    operation.complete();

    return filteredCopy (root, false);
}

void EditSync::notePluginCapture (const juce::ValueTree& node)
{
    if (pluginCapturePass != nullptr)
        pluginCapturePass->push_back ({ node, juce::Time::getCurrentTime() });
}

void EditSync::rememberPluginState (const juce::ValueTree& node)
{
    const auto key = project::pluginStateKey (node);
    if (key.isEmpty())
        return;

    const auto chunk = node[stateProperty].toString();
    if (auto previous = observedPluginStates.find (key); previous != observedPluginStates.end())
    {
        if (previous->second == chunk)
            return;

        pendingPreviousBytes += static_cast<size_t> (previous->second.length());
        previousPluginStates.push_back ({ key, std::move (previous->second) });
        observedPluginStates.erase (previous);

        // Hand the pile to the file worker rather than dropping the oldest: the last valid
        // state must not disappear because nobody saved for a while.
        if (pendingPreviousBytes > maxPendingPreviousBytes && previousStatesOverflow)
        {
            pendingPreviousBytes = 0;
            previousStatesOverflow (std::exchange (previousPluginStates, {}));
        }
    }

    if (chunk.isNotEmpty())
        observedPluginStates.emplace (key, chunk);
}

std::vector<project::PluginStateCandidate> EditSync::takePreviousPluginStates()
{
    // Forget plugins that no longer exist, so deleted instances do not hold state forever.
    const auto present = presentPluginKeys();

    for (auto it = observedPluginStates.begin(); it != observedPluginStates.end();)
        it = present.count (it->first) != 0 ? std::next (it) : observedPluginStates.erase (it);

    std::vector<project::PluginStateCandidate> result;
    for (auto& candidate : previousPluginStates)
        if (present.count (candidate.key) != 0)
            result.push_back (std::move (candidate));

    previousPluginStates.clear();
    pendingPreviousBytes = 0;
    return result;
}

std::set<juce::String> EditSync::presentPluginKeys() const
{
    std::set<juce::String> keys;
    const auto visit = [&keys] (const auto& self, const juce::ValueTree& node) -> void
    {
        if (node.hasType (te::IDs::PLUGIN))
            if (const auto key = project::pluginStateKey (node); key.isNotEmpty())
                keys.insert (key);

        if (node.hasType (te::IDs::NOTE))
            return;

        for (const auto& child : node)
            self (self, child);
    };
    visit (visit, root);
    return keys;
}

std::vector<project::PluginStateCandidate> EditSync::takePluginStatesForHandover()
{
    auto result = takePreviousPluginStates();

    // The current state comes after everything the plugin replaced. Without it, a fresh copy of
    // this song that arrives with a failed or empty state would leave an older state as the last valid.
    const auto visit = [&] (const auto& self, const juce::ValueTree& node) -> void
    {
        if (node.hasType (te::IDs::PLUGIN))
            if (const auto key = project::pluginStateKey (node); key.isNotEmpty())
                result.push_back ({ key, node[stateProperty].toString() });

        if (node.hasType (te::IDs::NOTE))
            return;

        for (const auto& child : node)
            self (self, child);
    };
    visit (visit, root);
    return result;
}

void EditSync::notePluginChange (const juce::ValueTree& node)
{
    const auto id = node[te::IDs::id].toString();
    if (id.isEmpty() || ! node.isAChildOf (root))
        return;

    auto& record = pluginStateRecords[id];
    if (record.node != node)
        record = { node, {}, {}, 0, 0 };

    record.changeSequence = ++pluginChangeSequence;
}

bool EditSync::hasPluginChangesSince (uint64_t sequence) const
{
    return std::any_of (pluginStateRecords.begin(), pluginStateRecords.end(), [&] (const auto& entry)
    {
        return entry.second.changeSequence > sequence && entry.second.node.isAChildOf (root);
    });
}

std::vector<project::PluginStateInfo> EditSync::describePluginStates (const juce::ValueTree& snapshot) const
{
    std::vector<project::PluginStateInfo> result;
    std::set<juce::String> loaded;
    for (auto plugin : te::getAllPlugins (edit, false))
        if (auto* ext = dynamic_cast<te::ExternalPlugin*> (plugin); ext != nullptr && ext->getAudioPluginInstance() != nullptr)
            loaded.insert (ext->itemID.toString());

    const auto visit = [&] (const auto& self, const juce::ValueTree& node) -> void
    {
        if (node.hasType (te::IDs::PLUGIN) && node[te::IDs::type].toString() == te::ExternalPlugin::xmlTypeName)
        {
            const auto id = node[te::IDs::id].toString();
            project::PluginStateInfo info { id, node[te::IDs::name].toString(), project::PluginFreshness::unknown, {} };
            if (loaded.count (id) == 0)
                info.freshness = project::PluginFreshness::notLoaded;
            else if (const auto found = pluginStateRecords.find (id);
                     found != pluginStateRecords.end() && found->second.node.isAChildOf (root))
            {
                const auto& record = found->second;
                if (node[stateProperty].toString() == record.capturedChunk)
                    info.capturedAt = record.capturedAt;

                if (record.changeSequence > record.captureSequence)
                    info.freshness = project::PluginFreshness::changeReported;
                else if (info.capturedAt.toMilliseconds() > 0)
                    info.freshness = project::PluginFreshness::captured;
            }

            result.push_back (std::move (info));
        }

        for (const auto& child : node)
            self (self, child);
    };

    visit (visit, snapshot);
    return result;
}

juce::ValueTree EditSync::copyPersistableState() const
{
    // Keep the normal save representation, including automation and cached plugin chunks.
    return filteredCopy (root, false);
}

} // namespace collab
