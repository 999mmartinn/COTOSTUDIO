#include "Recovery.h"
#include "Session.h"
#include "Backups.h"
#include "SongModel.h"
#include "PatternCompiler.h"
#include "AppData.h"
#include "MixerRouter.h"
#include "ProjectFile.h"

namespace collab
{

//==============================================================================
static juce::MemoryBlock toBlock (const juce::ValueTree& v)
{
    juce::MemoryOutputStream out;
    v.writeToStream (out);
    return out.getMemoryBlock();
}

static std::atomic<int> nextConnectionTag { 1 };

PeerConnection::PeerConnection (Session& s)
    : InterprocessConnection (true, Session::magicNumber),
      juce::Thread ("SyncTest sender"),
      session (s), tag (nextConnectionTag++)
{
    startThread();
}

PeerConnection::~PeerConnection()
{
    dead = true;
    signalThreadShouldExit();
    notify();

    // Close the socket first: a send to someone whose connection is slow or stuck can block
    // for a long time (an audio chunk waiting for room on the line), and closing it is what
    // ends that send. Stopping the thread first waited 4 s per such person (the window
    // frozen when you left a session or quit), then killed the thread mid-send.
    disconnect();
    stopThread (4000);
}

void PeerConnection::sendTree (const juce::ValueTree& msg)
{
    if (dead)
        return;

    {
        const juce::ScopedLock sl (queueLock);
        messages.push_back (toBlock (msg));
    }

    notify();
}

void PeerConnection::queueAssetSend (const juce::String& hash, const juce::File& file)
{
    if (dead || ! file.existsAsFile())
        return;

    {
        const juce::ScopedLock sl (queueLock);

        for (auto& j : assetJobs)
            if (j.hash == hash)
                return;     // already queued

        assetJobs.push_back ({ hash, file, 0, file.getSize() });
    }

    notify();
}

void PeerConnection::run()
{
    while (! threadShouldExit())
    {
        bool didSomething = false;

        // 1. All waiting messages first (song edits, transport, hashes...).
        for (;;)
        {
            juce::MemoryBlock next;

            {
                const juce::ScopedLock sl (queueLock);

                if (messages.empty())
                    break;

                next = std::move (messages.front());
                messages.pop_front();
            }

            if (! dead && isConnected())
            {
                messageBytesRaw += (juce::int64) next.getSize();

                if (peerTakesCompressed && next.getSize() > compressAbove)
                    next = compressMessage (next);   // (here, on this link's thread: never the window's)

                messageBytesSent += (juce::int64) next.getSize();
                sendMessage (next);
            }

            didSomething = true;
        }

        // 2. Then one chunk of a file, and check the message queue again.
        //    With an upload limit, chunks are spaced out; messages never wait for that.
        const int limit = session.getUploadLimit();
        const auto now = juce::Time::getMillisecondCounter();
        const bool chunkAllowed = limit <= 0 || (int) (nextChunkTime - now) <= 0;

        if (chunkAllowed && ! dead && isConnected() && sendNextAssetChunk())
        {
            didSomething = true;

            if (limit > 0)
                nextChunkTime = juce::Time::getMillisecondCounter() + (juce::uint32) ((juce::int64) assetChunkBytes * 1000 / limit);
        }

        if (! didSomething)
            wait (chunkAllowed ? 50 : juce::jlimit (1, 50, (int) (nextChunkTime - now)));
    }
}

bool PeerConnection::sendNextAssetChunk()
{
    AssetJob job;

    {
        const juce::ScopedLock sl (queueLock);

        if (assetJobs.empty())
            return false;

        job = assetJobs.front();
    }

    if (currentAsset == nullptr)
    {
        currentAsset = std::make_unique<juce::FileInputStream> (job.file);

        if (currentAsset->failedToOpen())
        {
            currentAsset.reset();
            const juce::ScopedLock sl (queueLock);
            assetJobs.pop_front();
            return true;
        }
    }

    juce::MemoryBlock data ((size_t) juce::jmin ((juce::int64) assetChunkBytes, job.total - job.sent));
    const auto offset = job.sent;
    const auto read = currentAsset->read (data.getData(), (int) data.getSize());

    if (read <= 0)
    {
        currentAsset.reset();
        const juce::ScopedLock sl (queueLock);
        assetJobs.pop_front();
        return true;
    }

    data.setSize ((size_t) read);

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "asset", nullptr);
    msg.setProperty (ids::hash, job.hash, nullptr);
    msg.setProperty ("offset", offset, nullptr);
    msg.setProperty ("total", job.total, nullptr);
    msg.setProperty ("data", data, nullptr);
    sendMessage (toBlock (msg));

    {
        const juce::ScopedLock sl (queueLock);

        if (! assetJobs.empty())
        {
            assetJobs.front().sent += read;

            if (assetJobs.front().sent >= assetJobs.front().total)
            {
                assetJobs.pop_front();
                currentAsset.reset();
            }
        }
    }

    return true;
}

void PeerConnection::connectionMade()    { session.handleConnectionMade (*this); }
void PeerConnection::connectionLost()    { dead = true; session.handleConnectionLost (*this); }

void PeerConnection::messageReceived (const juce::MemoryBlock& received)
{
    auto data = received;

    if (! decompressMessage (data))
        return;

    auto msg = juce::ValueTree::readFromData (data.getData(), data.getSize());

    if (msg.isValid())
        session.handleMessage (*this, msg);
}

//==============================================================================
// Compressed messages: a marker no ValueTree starts with (its type name comes first, and a
// name never starts with byte 0xff), the original size, then the zlib data.
static const juce::uint8 compressedMarker[] = { 0xff, 'C', 'Z', '1' };
static constexpr juce::uint32 maxDecompressedBytes = 1024u * 1024u * 1024u;   // (a whole song with big presets is far less)

juce::MemoryBlock PeerConnection::compressMessage (const juce::MemoryBlock& raw)
{
    juce::MemoryOutputStream out (raw.getSize() / 3 + 64);
    out.write (compressedMarker, sizeof (compressedMarker));
    out.writeInt ((int) raw.getSize());

    {
        // Level 3: most of the gain of the best levels at several times their speed.
        juce::GZIPCompressorOutputStream zip (out, 3);
        zip.write (raw.getData(), raw.getSize());
        zip.flush();
    }

    // Already-compressed content (rare in a message) isn't worth unpacking at the other end.
    if (out.getDataSize() >= raw.getSize())
        return raw;

    return out.getMemoryBlock();
}

bool PeerConnection::decompressMessage (juce::MemoryBlock& data)
{
    const auto headerSize = sizeof (compressedMarker) + sizeof (juce::uint32);

    if (data.getSize() < headerSize || std::memcmp (data.getData(), compressedMarker, sizeof (compressedMarker)) != 0)
        return true;   // not compressed

    const auto size = (juce::uint32) juce::ByteOrder::littleEndianInt (juce::addBytesToPointer (data.getData(), sizeof (compressedMarker)));

    if (size == 0 || size > maxDecompressedBytes)
        return false;

    juce::GZIPDecompressorInputStream unzip (new juce::MemoryInputStream (juce::addBytesToPointer (data.getData(), headerSize),
                                                                         data.getSize() - headerSize, false),
                                             true);
    juce::MemoryBlock result ((size_t) size);
    size_t done = 0;

    while (done < size)
    {
        const auto n = unzip.read (juce::addBytesToPointer (result.getData(), done), (int) juce::jmin ((size_t) (1 << 20), size - done));

        if (n <= 0)
            return false;   // cut short or damaged

        done += (size_t) n;
    }

    data = std::move (result);
    return true;
}

//==============================================================================
class Session::Server  : public juce::InterprocessConnectionServer
{
public:
    explicit Server (Session& s) : session (s) {}
    ~Server() override { stop(); }

    // Runs on the server thread; ownership goes to the session under its lock.
    juce::InterprocessConnection* createConnectionObject() override
    {
        auto c = new PeerConnection (session);
        session.clients.add (c);
        return c;
    }

    Session& session;
};

//==============================================================================
static juce::File defaultAssetFolder()
{
    return appdata::audioCacheFolder (1);
}

Session::Session (te::Engine& e) : engine (e), assets (defaultAssetFolder())
{
    assets.onAssetAdded = [this] (const juce::String& hash) { handleAssetAdded (hash); };
    assets.onAssetFailed = [this] (const juce::String& hash)   // (a big file, checked in the background)
    {
        log (assetName (hash) + " arrived damaged; asking for it again");
        lastAssetRequest[hash] = 0;
    };

    recorder = std::make_unique<Recorder> (engine, assets);
    recorder->onLog = [this] (const juce::String& s) { log (s); };
    recorder->onTakeAdded = [this] (const juce::ValueTree&)
    {
        if (onRemoteChange)
            onRemoteChange();   // refresh the screens
    };

    cursorTimer.callback = [this] { sendMyCursor(); };
    startTimer (500);
}

Session::~Session()
{
    fileJobs.removeAllJobs (true, 60000);
    stopTimer();
    leave();
    recorder.reset();   // detaches from the Edit while it still exists
    router.reset();
    compiler.reset();
    editSync.reset();
    edit.reset();

    // Closing the app without saving: audio that only this unsaved song used goes.
    if (songClosing)
        forgetAudioNow (nullptr);
}

//==============================================================================
juce::StringArray Session::getUnsavedAudio() const
{
    // Kept: what the saved project has in its folder. An old-format song (audio inside the
    // file) or a song file that can't be read keeps everything, to be safe.
    std::set<juce::String> kept;

    if (songFile.existsAsFile())
    {
        if (! songFile.hasFileExtension (appdata::songExtension))
            return {};

        for (auto& [path, hash] : project::readAudioList (songFile))
            kept.insert (hash);
    }

    juce::StringArray result;

    for (auto& h : assets.getAddedSinceMark())
        if (kept.count (h) == 0)
            result.add (h);

    return result;
}

void Session::forgetUnsavedAudio()
{
    audioToForget = getUnsavedAudio();
    songClosing = true;
}

void Session::forgetAudioNow (te::Edit* nextSong)
{
    songClosing = false;
    auto list = audioToForget;
    audioToForget.clear();

    // Never what the next song uses (e.g. a file both songs have).
    if (nextSong != nullptr)
        for (auto& h : song::getAssetHashes (*nextSong))
            list.removeString (h);

    if (! list.isEmpty())
    {
        engine.getAudioFileManager().releaseAllFiles();   // (Windows can't delete open files)
        assets.deleteFiles (list);
        log ("Removed " + juce::String (list.size()) + " unsaved audio file(s) of the closed song from this PC's cache");
    }

    assets.markNewSong();
}

void Session::log (const juce::String& s)
{
    DBG (s);

    if (onLog)
        onLog (s);
}

void Session::statusChanged()
{
    if (onStatusChanged)
        onStatusChanged();
}

int Session::getNumConnectedPeers() const
{
    if (mode == Mode::joined)
        return 1;

    int n = 0;
    const juce::ScopedLock sl (clients.getLock());

    for (auto* c : clients)
        if (c->welcomed && ! c->dead)
            ++n;

    return n;
}

juce::String Session::getStatusText() const
{
    if (retrying)
        return mode == Mode::connecting ? TRANS ("Synchronising...") : TRANS ("Reconnecting...") + " " + juce::String (attempts) + "/4";
    if (draftNeeded || savingDraft)
        return TRANS ("Saving local draft...");
    switch (mode)
    {
        case Mode::offline:     return TRANS ("Offline");
        case Mode::hosting:
        {
            const auto tailscale = findTailscaleAddress();
            return TRANS ("Hosting - {N} peer(s) connected").replace ("{N}", juce::String (getNumConnectedPeers()))
                     + (tailscale.isNotEmpty() ? " - " + TRANS ("friends join with") + " " + tailscale : juce::String());
        }
        case Mode::connecting:  return TRANS ("Connecting...");
        case Mode::joined:      return TRANS ("Joined as peer") + " " + juce::String (peerIndex)
                                       + " - " + (lastHashMatched ? TRANS ("in sync") : TRANS ("checking sync..."));
    }

    return {};
}

//==============================================================================
static void setUpLocalTransport (te::Edit& edit)
{
    // Pattern mode: the PatternCompiler sets the loop to the playing pattern.
    edit.getTransport().looping = true;
    edit.playInStopEnabled = true;
    edit.getTransport().ensureContextAllocated();
}

void Session::createLocalEdit()
{
    lastReplaceReason = "own";
    auto newEdit = te::createEmptyEdit (engine, juce::File());
    song::createDefaultSong (*newEdit);
    installEdit (std::move (newEdit), true);
}

void Session::installEdit (std::unique_ptr<te::Edit> newEdit, bool assignSyncIDs, bool keepPluginHistory)
{
    if (onEditAboutToBeReplaced)
        onEditAboutToBeReplaced();

    // A fresh copy of the same song carries the same plugin instances. What this PC last knew to be
    // valid for them is worth more than whatever state the copy arrives with.
    const bool keepHistory = keepPluginHistory && pluginStateHistory != nullptr;
    if (keepHistory && editSync != nullptr && edit != nullptr)
    {
        auto pending = editSync->takePluginStatesForHandover();
        if (! pending.empty())
            fileJobs.addJob ([history = pluginStateHistory, pending = std::move (pending)]
                             { project::absorbPluginStates (*history, pending); });
    }

    recorder->attachTo (nullptr);
    router.reset();
    compiler.reset();
    editSync.reset();
    edit.reset();
    edit = std::move (newEdit);
    if (! keepPluginHistory)
        ++openedSongs;      // another song, not a fresh copy of this one
    if (! keepHistory)
        pluginStateHistory = std::make_shared<project::RetainedPluginStates>();
    safeModeSource = juce::File();

    // Fix this Edit's ID counter now, inside our own range, before any remote
    // items arrive (Tracktion picks "highest existing ID + 1" the first time).
    edit->createNewItemID();

    setUpLocalTransport (*edit);
    attachSync();
    compiler = std::make_unique<PatternCompiler> (*edit, assets);
    compiler->setHeld (compileHolds > 0);
    router = std::make_unique<MixerRouter> (*edit);
    recorder->attachTo (edit.get());
    applySolo();
    edit->clickTrackEnabled = metronome;   // personal: not part of the shared song

    // Our own new songs get their sync IDs now, before the window takes the song's
    // fingerprint (otherwise an untouched new song would look changed).
    if (assignSyncIDs)
        editSync->assignMissingSyncIDs();

    // The old song was closed on purpose (not a resync): its unsaved audio goes now.
    if (songClosing)
        forgetAudioNow (edit.get());

    if (onEditReplaced)
        onEditReplaced();
}

void Session::holdCompile (bool hold)
{
    compileHolds = juce::jmax (0, compileHolds + (hold ? 1 : -1));

    if (compiler != nullptr)
        compiler->setHeld (compileHolds > 0);
}

void Session::attachSync()
{
    editSync = std::make_unique<EditSync> (*edit);
    editSync->onLocalOp = [this] (const juce::ValueTree& op) { sendLocalOp (op); };
    editSync->onLog = [this] (const juce::String& s) { log (s); };
    // Replaced plugin states that pile up between backups go to the file worker, which keeps the
    // newest valid one per plugin. The history is only touched on that single worker thread.
    editSync->setPreviousStatesOverflow ([weak = juce::WeakReference<Session> (this)]
                                         (std::vector<project::PluginStateCandidate> states)
    {
        if (weak == nullptr)
            return;

        weak->fileJobs.addJob ([history = weak->pluginStateHistory, states = std::move (states)]
        {
            if (history != nullptr)
                project::absorbPluginStates (*history, states);
        });
    });
}

//==============================================================================
// People and chat
static const juce::Identifier songNumberID ("song");
static const juce::Identifier ROSTER ("ROSTER"), PERSON ("PERSON"), LINE ("LINE"),
                              viewingID ("viewing"), recordingID ("recording"), colourID ("colour"),
                              hostID ("host"), yourID ("yourId"), textID ("text"), systemID ("system"), timeID ("time"),
                              focusID ("focus"), listeningID ("listening"), shareID ("share"), shareNoteID ("shareNote"),
                              sharerID ("sharer"), toID ("to"), bpmID ("bpm"), oldBpmID ("oldBpm"), resultID ("result"),
                              yesID ("yes"), fromID_ ("from"), soloID ("solo"),
                              listeningToID ("listeningTo"), shareTargetID ("shareTarget"), zipID ("zip");

juce::Colour Session::personColour (int index)
{
    static const juce::uint32 palette[] = { 0xfff0a030, 0xff4fb0f0, 0xffe05a8a, 0xff6fd06f,
                                            0xffb48cf0, 0xfff0e060, 0xff50d0c0, 0xfff07050 };
    return juce::Colour (palette[(size_t) juce::jmax (0, index) % std::size (palette)]);
}

static juce::ValueTree chatToTree (const Session::ChatLine& line)
{
    juce::ValueTree v (LINE);
    v.setProperty (ids::name, line.name, nullptr);
    v.setProperty (textID, line.text, nullptr);
    v.setProperty (timeID, line.time, nullptr);
    v.setProperty (colourID, line.colour.toString(), nullptr);
    v.setProperty (systemID, line.system, nullptr);
    return v;
}

static Session::ChatLine treeToChat (const juce::ValueTree& v)
{
    Session::ChatLine line;
    line.name = v[ids::name].toString().substring (0, 40);
    line.text = v[textID].toString().substring (0, 500);
    line.time = v[timeID].toString().substring (0, 8);
    line.colour = juce::Colour::fromString (v[colourID].toString());
    line.system = v[systemID];
    return line;
}

static juce::String timeNow()
{
    return juce::Time::getCurrentTime().formatted ("%H:%M");
}

juce::Array<Session::Person> Session::getPeople() const
{
    juce::Array<Person> list;

    if ((mode != Mode::hosting && mode != Mode::joined) || roster.getNumChildren() == 0)
    {
        Person me;
        me.id = "0";
        me.name = peerName;
        me.viewing = viewingPattern;
        me.colour = personColour (0);
        me.isMe = true;
        me.recording = isRecording();
        me.focus = focus;
        list.add (me);
        return list;
    }

    for (auto p : roster)
    {
        Person x;
        x.id = p[ids::id].toString();
        x.name = p[ids::name].toString();
        x.viewing = p[viewingID].toString();
        x.colour = personColour ((int) p[colourID]);
        x.isHost = p[hostID];
        x.recording = p[recordingID];
        x.listeningTo = p[listeningToID].toString();
        x.listening = x.listeningTo.isNotEmpty();
        x.isMe = x.id == myRosterID;

        for (auto other : roster)
            if (other[listeningToID].toString() == x.id)
                ++x.listeners;

        x.sharing = x.listeners > 0;   // (someone is listening along with them)
        list.add (x);
    }

    return list;
}

juce::Colour Session::myColour() const
{
    for (auto& p : getPeople())
        if (p.isMe)
            return p.colour;

    return personColour (0);
}

void Session::setUserName (const juce::String& newName)
{
    const auto name = newName.trim().substring (0, 30);

    if (name.isEmpty() || name == peerName)
        return;

    peerName = name;
    sendPresence();
}

void Session::setViewingPattern (const juce::String& patternSid)
{
    if (patternSid == viewingPattern)
        return;

    viewingPattern = patternSid;
    sendPresence();
}

void Session::sendPresence (const juce::String& shareNote, const juce::String& noteTarget)
{
    if (mode == Mode::hosting)
    {
        rebuildRoster();

        if (shareNote.isNotEmpty())
            handleShareNote (peerName, shareNote, noteTarget);
    }
    else if (mode == Mode::joined && hostLink != nullptr)
    {
        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "presence", nullptr);
        msg.setProperty (ids::name, peerName, nullptr);
        msg.setProperty (viewingID, viewingPattern, nullptr);
        msg.setProperty (recordingID, isRecording(), nullptr);
        msg.setProperty (listeningToID, following ? shareOwner : juce::String(), nullptr);

        if (shareNote.isNotEmpty())
        {
            msg.setProperty (shareNoteID, shareNote, nullptr);
            msg.setProperty (shareTargetID, noteTarget, nullptr);
        }

        hostLink->sendTree (msg);
    }
    else if (onPeopleChanged)
    {
        onPeopleChanged();
    }
}

void Session::rebuildRoster()
{
    if (mode != Mode::hosting)
        return;

    juce::ValueTree r (ROSTER);

    auto addPerson = [&r] (const juce::String& id, const juce::String& name, const juce::String& viewing,
                           bool recording, int colour, bool host, const juce::String& listeningTo)
    {
        juce::ValueTree p (PERSON);
        p.setProperty (ids::id, id, nullptr);
        p.setProperty (ids::name, name, nullptr);
        p.setProperty (viewingID, viewing, nullptr);
        p.setProperty (recordingID, recording, nullptr);
        p.setProperty (colourID, colour, nullptr);
        p.setProperty (hostID, host, nullptr);
        p.setProperty (listeningToID, listeningTo, nullptr);
        r.appendChild (p, nullptr);
    };

    addPerson ("0", peerName, viewingPattern, isRecording(), 0, true, following ? shareOwner : juce::String());

    {
        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            if (c->welcomed && ! c->dead)
                addPerson (juce::String (c->tag), c->peerName, c->viewing, c->recording, c->colourIndex, false, c->listeningTo);
    }

    if (roster.isEquivalentTo (r))
        return;

    roster = r;
    myRosterID = "0";
    sendShareToNewListeners();   // people who just joined the host's playback get it
    checkFollowedPerson();
    rosterChangedForCursors();

    {
        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
        {
            if (! c->welcomed || c->dead)
                continue;

            juce::ValueTree msg (ids::MSG);
            msg.setProperty (ids::type, "roster", nullptr);
            msg.setProperty (yourID, juce::String (c->tag), nullptr);
            msg.appendChild (r.createCopy(), nullptr);
            c->sendTree (msg);
        }
    }

    if (onPeopleChanged)
        onPeopleChanged();
}

//==============================================================================
// Mouse pointers (2.1)
static const juce::Identifier placeID ("place"), cursorXID ("x"), cursorYID ("y");

void Session::setMyCursor (const juce::String& place, double x, double y)
{
    myCursor = { place, x, y };

    if (place.isNotEmpty() && place != myLastPlace)
    {
        myLastPlace = place;
        ++cursorsVersion;   // (the views show the pointers of where you are now)
    }

    if (mode != Mode::hosting && mode != Mode::joined)
        return;

    if (place == myCursorSent.place && x == myCursorSent.x && y == myCursorSent.y)
        return;

    const double since = juce::Time::getMillisecondCounterHiRes() - myCursorSentMs;

    if (place != myCursorSent.place || since >= 50.0)
    {
        cursorTimer.stopTimer();
        sendMyCursor();
    }
    else if (! cursorTimer.isTimerRunning())
    {
        cursorTimer.startTimer (juce::jmax (1, (int) (50.0 - since)));
    }
}

void Session::sendMyCursor()
{
    if (mode != Mode::hosting && mode != Mode::joined)
        return;

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "cursor", nullptr);
    msg.setProperty (placeID, myCursor.place, nullptr);
    msg.setProperty (cursorXID, myCursor.x, nullptr);
    msg.setProperty (cursorYID, myCursor.y, nullptr);
    myCursorSent = myCursor;
    myCursorSentMs = juce::Time::getMillisecondCounterHiRes();

    if (mode == Mode::hosting)
    {
        msg.setProperty (fromID_, "0", nullptr);
        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)   // (not broadcast(): no need to push song edits out first)
            if (c->welcomed && ! c->dead)
                c->sendTree (msg);
    }
    else if (hostLink != nullptr)
    {
        hostLink->sendTree (msg);
    }
}

void Session::storeCursor (const juce::String& id, const juce::ValueTree& msg)
{
    if (id.isEmpty() || id == myRosterID)
        return;

    const auto place = msg[placeID].toString().substring (0, 200);

    if (place.isEmpty())
        cursors.erase (id);
    else
        cursors[id] = { place, (double) msg[cursorXID], (double) msg[cursorYID] };

    ++cursorsVersion;
}

juce::Array<Session::Cursor> Session::getCursorsIn (const juce::String& place) const
{
    juce::Array<Cursor> list;

    if (place.isEmpty() || place != myLastPlace || cursors.empty())
        return list;

    for (auto& p : getPeople())
    {
        if (p.isMe)
            continue;

        if (auto it = cursors.find (p.id); it != cursors.end() && it->second.place == place)
            list.add ({ p.id, p.name, p.colour, it->second.x, it->second.y });
    }

    return list;
}

void Session::rosterChangedForCursors()
{
    for (auto it = cursors.begin(); it != cursors.end();)
    {
        bool present = false;

        for (auto p : roster)
            present = present || p[ids::id].toString() == it->first;

        if (present)
        {
            ++it;
        }
        else
        {
            it = cursors.erase (it);
            ++cursorsVersion;
        }
    }

    if (myCursor.place.isNotEmpty())
        juce::MessageManager::callAsync ([weak = juce::WeakReference<Session> (this)]
                                        { if (weak != nullptr) weak->sendMyCursor(); });
}

void Session::addChatLine (const ChatLine& line)
{
    chat.add (line);

    while (chat.size() > 300)
        chat.remove (0);

    if (onChatChanged)
        onChatChanged();
}

void Session::broadcastSystemChat (const juce::String& text)
{
    ChatLine line;
    line.text = text;
    line.time = timeNow();
    line.colour = juce::Colours::grey;
    line.system = true;
    addChatLine (line);

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "chat", nullptr);
    msg.appendChild (chatToTree (line), nullptr);
    broadcast (msg, nullptr);
}

void Session::sendChat (const juce::String& textIn)
{
    const auto text = textIn.trim().substring (0, 500);

    if (text.isEmpty())
        return;

    ChatLine line;
    line.name = peerName;
    line.text = text;
    line.time = timeNow();
    line.colour = myColour();
    addChatLine (line);

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "chat", nullptr);
    msg.appendChild (chatToTree (line), nullptr);

    if (mode == Mode::hosting)
        broadcast (msg, nullptr);
    else if (mode == Mode::joined && hostLink != nullptr)
        hostLink->sendTree (msg);
}

//==============================================================================
bool Session::startHosting (int port)
{
    if (isProjectInSafeMode())
    {
        log (TRANS ("Reopen the project normally before starting or joining a session."));
        return false;
    }

    leave();

    if (edit == nullptr)
        createLocalEdit();

    server = std::make_unique<Server> (*this);

    if (! server->beginWaitingForSocket (port))
    {
        server.reset();
        log ("Could not listen on port " + juce::String (port) + " (is it already in use?)");
        return false;
    }

    sessionID = juce::Uuid().toString();
    endpointPort = port;
    mode = Mode::hosting;
    peerIndex = 0;
    log ("Hosting on port " + juce::String (port));

    rebuildRoster();
    statusChanged();
    return true;
}

bool Session::join (const juce::String& hostAddress, int port)
{
    if (draftFailed || isReconnecting() || isRecording() || recorder->isBusy() || isBusyWithManualFile())
        return false;
    if (isProjectInSafeMode())
    {
        log (TRANS ("Reopen the project normally before starting or joining a session."));
        return false;
    }

    leave();

    endpoint = hostAddress;
    endpointPort = port;
    localChanges = false;
    hostLink = std::make_unique<PeerConnection> (*this);
    mode = Mode::connecting;
    statusChanged();

    if (! hostLink->connectToSocket (hostAddress, port, 4000))
    {
        hostLink.reset();
        mode = Mode::offline;
        log (TRANS ("Could not connect to the host"));
        statusChanged();
        return false;
    }

    handshakeDeadline = tick + 30;
    log (TRANS ("Waiting for the song..."));
    return true;
}

void Session::leave()
{
    retrying = resumePlayback = false;
    handshakeDeadline = attempts = 0;
    deferredSnapshot = {};
    sessionID.clear();
    disconnectedPresets.clear();
    previousListener.clear();
    if (server != nullptr)
        server->stop();

    server.reset();

    {
        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            assets.cancelDownloadsFrom (c->tag);
    }

    if (hostLink != nullptr)
        assets.cancelDownloadsFrom (hostLink->tag);

    assetWantedBy.clear();

    {
        const juce::ScopedLock sl (clients.getLock());
        clients.clear();
    }

    hostLink.reset();
    pendingOps.removeAllChildren (nullptr);
    resetSessionOnlyState();
    roster = {};
    myRosterID = "0";
    nextColourIndex = 1;

    if (mode != Mode::offline)
    {
        mode = Mode::offline;
        log ("Left the session");
        statusChanged();

        if (onPeopleChanged)
            onPeopleChanged();
    }
}

//==============================================================================
void Session::handleConnectionMade (PeerConnection& c)
{
    if (&c == hostLink.get())
    {
        juce::ValueTree hello (ids::MSG);
        hello.setProperty (ids::type, "hello", nullptr);
        hello.setProperty (ids::protocol, protocolVersion, nullptr);
        hello.setProperty (ids::peerName, peerName, nullptr);
        hello.setProperty (zipID, true, nullptr);   // (2.2) this PC reads compressed messages
        hello.setProperty ("rttCapable", true, nullptr);
        c.sendTree (hello);
    }
}

// This comparison is strictly local. The wire hash deliberately ignores VST
// chunks, which can differ between hosts even for the same instrument.
static std::map<juce::String, juce::String> presetsIn (te::Edit& edit)
{
    std::map<juce::String, juce::String> chunks;
    for (auto* p : te::getAllPlugins (edit, true))
        if (p->state.hasProperty ("state"))
            chunks[p->itemID.toString()] = p->state["state"].toString();
    return chunks;
}

void Session::handleConnectionLost (PeerConnection& c)
{
    assets.cancelDownloadsFrom (c.tag);

    if (&c == hostLink.get())
    {
        log ("Lost the connection to the host. You keep your copy of the song.");
        if (mode == Mode::joined && sessionID.isNotEmpty())
        {
            retrying = true;
            previousListener = following ? shareOwner : juce::String();
            disconnectedSequence = editSync->getPluginChangeSequence();
            disconnectedPresets = presetsIn (*edit);
            localChanges = localSeq != acknowledged || pendingOps.getNumChildren() != 0
                           || isRecording() || recorder->isBusy();
            attempts = 0;
        }
        else if (! retrying && mode == Mode::connecting)
            log (TRANS ("Handshake failed. Check the connection and that both participants use COTOSTUDIO 2.7 or later."));
        retryAt = tick + 4;
        pendingOps.removeAllChildren (nullptr);
        deferredSnapshot = {};
        resetSessionOnlyState();
        mode = Mode::offline;

        // (Only this link: if you joined again meanwhile, the new one stays.)
        juce::MessageManager::callAsync ([weak = juce::WeakReference<Session> (this), lost = &c]
                                        { if (weak != nullptr && weak->hostLink.get() == lost) weak->hostLink.reset(); });
    }
    else
    {
        log ((c.peerName.isNotEmpty() ? c.peerName : juce::String ("A peer")) + " left");

        if (c.welcomed && mode == Mode::hosting)
        {
            broadcastSystemChat ((c.peerName.isNotEmpty() ? c.peerName : juce::String ("A peer")) + " left");

            rebuildRoster();   // c is marked dead, so it's no longer listed
            checkTempoVote();  // they don't hold up a tempo question any more
        }
    }

    if (onPeopleChanged)
        onPeopleChanged();

    statusChanged();
}

void Session::handleMessage (PeerConnection& from, const juce::ValueTree& msg)
{
    if (from.dead || (mode != Mode::hosting && (&from != hostLink.get() || mode == Mode::offline)))
        return;
    const auto type = msg[ids::type].toString();

    if (mode == Mode::connecting && (type != "snapshot" || msg[ids::reason].toString() != "join"))
        return;

    if (type == "assetGet" || type == "asset" || type == "assetNone")
    {
        handleAssetMessage (from, msg);
        return;
    }

    if (mode == Mode::hosting)
    {
        if (! clients.contains (&from)) return;
        if (type == "hello")
        {
            if ((int) msg[ids::protocol] != protocolVersion)
            {
                log ("Rejected " + msg[ids::peerName].toString() + ": different COTOSTUDIO version (everyone needs the same one)");
                from.disconnect();
                return;
            }

            from.peerName = msg[ids::peerName].toString().substring (0, 30);
            from.peerTakesCompressed = (bool) msg[zipID];   // (before the song goes: it's the biggest message)
            from.rtt.supported = (bool) msg["rttCapable"];
            sendSnapshotTo (from, "join");
            log (from.peerName + " joined as peer " + juce::String (from.peerIndex));

            if (from.colourIndex < 0)
                from.colourIndex = nextColourIndex++;

            // The newcomer sees the recent chat, then everyone sees that they joined.
            juce::ValueTree history (ids::MSG);
            history.setProperty (ids::type, "chatHistory", nullptr);

            for (int i = juce::jmax (0, chat.size() - 50); i < chat.size(); ++i)
                history.appendChild (chatToTree (chat.getReference (i)), nullptr);

            from.sendTree (history);
            broadcastSystemChat (from.peerName + " joined");
            rebuildRoster();
            statusChanged();
        }
        else if (type == "rttReply" && from.welcomed && from.rtt.supported)
        {
            from.rtt.acknowledge ((int) msg["probe"], juce::Time::getMillisecondCounterHiRes());
        }
        else if (type == "ops")
        {
            from.lastSeqApplied = (int) msg[ids::seq];

            // Changes made to the song before this one (sent while the new one was on its
            // way): nothing to apply them to. Dropping them is right, they died with it.
            if ((int) msg[songNumberID] != songNumber)
                return;

            auto applied = applyOps (msg, &from);

            // Relay only what applied here: a change the host couldn't apply would fail on
            // everyone else too, and make each of them fetch a fresh copy.
            if (applied.getNumChildren() > 0)
                broadcast (applied, &from);     // relay to everyone else
        }
        else if (type == "transport")
        {
            // Someone's playback: to the people listening along with them (each PC only
            // applies the playback of the person it listens to).
            auto relay = msg.createCopy();
            relay.setProperty (sharerID, juce::String (from.tag), nullptr);
            const auto to = msg[toID].toString();

            if (to.isEmpty())
            {
                applyTransport (relay);
                flushOutgoing();
                const juce::ScopedLock sl (clients.getLock());

                for (auto* c : clients)
                    if (c != &from && c->welcomed && ! c->dead && c->listeningTo == juce::String (from.tag))
                        c->sendTree (relay);
            }
            else if (to == "0")
            {
                applyTransport (relay);
            }
            else
            {
                flushOutgoing();
                const juce::ScopedLock sl (clients.getLock());

                for (auto* c : clients)
                    if (juce::String (c->tag) == to && c->welcomed && ! c->dead)
                        c->sendTree (relay);
            }
        }
        else if (type == "resync")
        {
            sendSnapshotTo (from, "resync");
        }
        else if (type == "presence")
        {
            const auto name = msg[ids::name].toString().trim().substring (0, 30);

            if (name.isNotEmpty())
                from.peerName = name;

            const bool startedRecording = ! from.recording && (bool) msg[recordingID];
            from.viewing = msg[viewingID].toString();
            from.recording = msg[recordingID];
            from.listeningTo = msg[listeningToID].toString();
            from.listening = from.listeningTo.isNotEmpty();
            rebuildRoster();

            if (startedRecording)
                broadcastSystemChat (from.peerName + " started recording");

            if (msg.hasProperty (shareNoteID))
                handleShareNote (from.peerName, msg[shareNoteID].toString(), msg[shareTargetID].toString());
        }
        else if (type == "cursor")
        {
            // Someone's mouse pointer: kept here, and passed on to everyone else.
            auto relay = msg.createCopy();
            relay.setProperty (fromID_, juce::String (from.tag), nullptr);
            storeCursor (juce::String (from.tag), relay);
            const juce::ScopedLock sl (clients.getLock());

            for (auto* c : clients)
                if (c != &from && c->welcomed && ! c->dead)
                    c->sendTree (relay);
        }
        else if (type == "tempoAsk")
        {
            startTempoVote (juce::String (from.tag), from.peerName, (double) msg[bpmID]);
        }
        else if (type == "tempoAnswer")
        {
            handleTempoAnswer ((int) msg[ids::id], juce::String (from.tag), (bool) msg[yesID]);
        }
        else if (type == "chat" && msg.getNumChildren() == 1)
        {
            // Name and colour come from the connection, not from the message.
            auto line = treeToChat (msg.getChild (0));
            line.name = from.peerName;
            line.colour = personColour (from.colourIndex);
            line.system = false;

            if (line.text.trim().isNotEmpty())
            {
                addChatLine (line);
                juce::ValueTree relay (ids::MSG);
                relay.setProperty (ids::type, "chat", nullptr);
                relay.appendChild (chatToTree (line), nullptr);
                broadcast (relay, &from);
            }
        }

        return;
    }

    // Joining side
    if (type == "roster" && msg.getNumChildren() == 1)
    {
        roster = msg.getChild (0).createCopy();
        myRosterID = msg[yourID].toString();
        sendShareToNewListeners();
        checkFollowedPerson();
        rosterChangedForCursors();

        if (onPeopleChanged)
            onPeopleChanged();

        return;
    }

    if (type == "chat" && msg.getNumChildren() == 1)
    {
        addChatLine (treeToChat (msg.getChild (0)));
        return;
    }

    if (type == "cursor")
    {
        storeCursor (msg[fromID_].toString(), msg);
        return;
    }

    if (type == "chatHistory")
    {
        chat.clear();

        for (auto line : msg)
            chat.add (treeToChat (line));

        if (onChatChanged)
            onChatChanged();

        return;
    }

    if (type == "tempoQuestion")
    {
        showTempoQuestion (msg);
        return;
    }

    if (type == "tempoClosed")
    {
        if (msg[fromID_].toString() == myRosterID && msg[textID].toString().isNotEmpty())
            log (msg[textID].toString());

        closeTempoQuestion ((int) msg[ids::id], msg[fromID_].toString(), (double) msg[bpmID]);
        return;
    }

    if (type == "snapshot")
    {
        from.peerTakesCompressed = (bool) msg[zipID];   // (a 2.1 host never says so: it gets plain messages)
        loadSnapshot (msg);
    }
    else if (type == "ops")
    {
        if ((int) msg[songNumberID] == songNumber)   // (not changes to the song before)
            applyOps (msg, nullptr);
    }
    else if (type == "transport")
        applyTransport (msg);
    else if (type == "hash" && editSync != nullptr && mode == Mode::joined)
    {
        // A legacy host sends neither field. Echo only the probe number,
        // never the song state or a timestamp supplied by the other PC.
        if (&from == hostLink.get() && msg.hasProperty ("rttMs"))
        {
            const int ms = msg["rttMs"];
            from.rtt.milliseconds = ms >= 0 && ms <= 5000 ? ms : -1;
            from.rtt.received = juce::Time::getMillisecondCounterHiRes();
            if (const int probe = msg["probe"]; probe > 0)
            {
                juce::ValueTree reply (ids::MSG);
                reply.setProperty (ids::type, "rttReply", nullptr);
                reply.setProperty ("probe", probe, nullptr);
                from.sendTree (reply);
            }
        }

        flushOutgoing();

        // Only compare once the host has everything we sent, otherwise the
        // difference is just changes still on the wire.
        if ((int) msg[ids::ack] != localSeq)
            return;

        acknowledged = localSeq;
        const bool match = msg[ids::hash].toString() == juce::String (editSync->computeHash());

        if (match != lastHashMatched)
        {
            lastHashMatched = match;
            statusChanged();
        }

        if (match)
        {
            hashMismatchCount = 0;
            return;
        }

        if (++hashMismatchCount >= 2 && ! isRecording()
             && juce::Time::getMillisecondCounter() - lastResyncRequestTime > 3000)
        {
            lastResyncRequestTime = juce::Time::getMillisecondCounter();
            log ("Copies differ, asking the host for a fresh copy");
            juce::ValueTree req (ids::MSG);
            req.setProperty (ids::type, "resync", nullptr);
            from.sendTree (req);
        }
    }
}

//==============================================================================
void Session::sendLocalOp (const juce::ValueTree& op)
{
    if (retrying || mode == Mode::connecting)
        localChanges = true;
    if (mode != Mode::hosting && mode != Mode::joined)
        return;

    const bool wasEmpty = pendingOps.getNumChildren() == 0;
    pendingOps.appendChild (op.createCopy(), nullptr);

    // Batch everything changed in this message-loop turn into one message.
    if (wasEmpty)
        juce::MessageManager::callAsync ([weak = juce::WeakReference<Session> (this)]
                                        { if (weak != nullptr) weak->flushOutgoing(); });
}

void Session::flushOutgoing()
{
    if (editSync != nullptr)
        editSync->flushNow();      // turns collected edits into ops (lands in pendingOps)

    if (pendingOps.getNumChildren() == 0)
        return;

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "ops", nullptr);
    msg.setProperty (ids::seq, ++localSeq, nullptr);
    msg.setProperty (ids::peer, peerIndex, nullptr);
    msg.setProperty (songNumberID, songNumber, nullptr);

    for (int i = 0; i < pendingOps.getNumChildren(); ++i)
        msg.appendChild (pendingOps.getChild (i).createCopy(), nullptr);

    pendingOps.removeAllChildren (nullptr);

    if (mode == Mode::hosting)
        broadcast (msg, nullptr);
    else if (mode == Mode::joined && hostLink != nullptr)
        hostLink->sendTree (msg);
}

void Session::broadcast (const juce::ValueTree& msg, PeerConnection* except)
{
    // Keep ordering: our own queued changes happened first.
    if (msg[ids::type].toString() != "ops" || except != nullptr)
        flushOutgoing();

    const juce::ScopedLock sl (clients.getLock());

    for (auto* c : clients)
        if (c != except && c->welcomed && ! c->dead)
            c->sendTree (msg);
}

juce::ValueTree Session::applyOps (const juce::ValueTree& msg, PeerConnection* from)
{
    auto applied = msg.createCopy();
    applied.removeAllChildren (nullptr);

    if (editSync == nullptr)
        return applied;

    bool allOk = true;

    for (const auto& op : msg)
    {
        if (editSync->applyRemote (op))
            applied.appendChild (op.createCopy(), nullptr);
        else
            allOk = false;
    }

    if (! allOk)
    {
        if (mode == Mode::joined)
            hashMismatchCount = 2;     // ask for a fresh copy at the next hash check
        else if (from != nullptr)
            sendSnapshotTo (*from, "a change could not be applied");
    }

    const auto& refresh = allOk && onRemoteModelChange ? onRemoteModelChange : onRemoteChange;
    if (refresh)
        refresh();

    return applied;
}

void Session::applyTransport (const juce::ValueTree& msg)
{
    // Only playback from the share this PC follows (anything else is someone's own playback).
    if (edit == nullptr || ! following || msg[sharerID].toString() != shareOwner)
        return;

    if (msg.hasProperty (ids::pattern) && compiler != nullptr)
        compiler->setPattern (msg[ids::pattern].toString());

    if (msg.hasProperty (ids::songMode) && compiler != nullptr)
        compiler->setSongMode ((bool) msg[ids::songMode]);

    if (msg.hasProperty (soloID))
    {
        sharedSolo = MixerRouter::Solo::fromString (msg[soloID].toString());
        applySolo();
    }

    auto& transport = edit->getTransport();
    const bool shouldPlay = (bool) msg[ids::playing];
    const bool recordingHere = isRecording();

    if (msg[ids::recordingBy].toString().isNotEmpty())
        log (msg[ids::recordingBy].toString() + " is recording - playing along");

    // While this PC records, nobody else can move its playhead (it would break the take).
    if (! (bool) msg[ids::patternOnly] && ! recordingHere)
        transport.setPosition (te::TimePosition::fromSeconds ((double) msg[ids::position]));

    if (shouldPlay && ! transport.isPlaying())
    {
        if (compiler != nullptr)
            compiler->compileNow();

        transport.play (false);
    }
    else if (! shouldPlay && transport.isPlaying())
    {
        transport.stop (false, false);

        if (recordingHere && compiler != nullptr)
            compiler->compileNow();   // looping back on
    }

    // The person sharing plays a pattern you're not looking at: offer to go there (once per pattern).
    const auto pattern = getPlayingPattern();

    if (! isSongMode() && pattern.isNotEmpty() && pattern != viewingPattern && pattern != lastOfferedPattern)
    {
        lastOfferedPattern = pattern;

        if (onSharedPatternOffered)
            onSharedPatternOffered (pattern, nameOf (shareOwner));
    }

    if (onTransportChanged)
        onTransportChanged();

    if (onRemoteChange)
        onRemoteChange();
}

juce::String Session::getPlayingPattern() const
{
    return compiler != nullptr ? compiler->getPattern() : juce::String();
}

void Session::sendTransport (bool patternOnly, const juce::String& recordingBy, const juce::String& to)
{
    if (edit == nullptr || ! isSharing() || following)
        return;   // (while listening along, what you hear is someone else's playback)

    auto& transport = edit->getTransport();

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "transport", nullptr);
    msg.setProperty (sharerID, myRosterID, nullptr);
    msg.setProperty (ids::playing, transport.isPlaying() || recordingBy.isNotEmpty(), nullptr);

    if (recordingBy.isNotEmpty())
        msg.setProperty (ids::recordingBy, recordingBy, nullptr);

    if (to.isNotEmpty())
        msg.setProperty (toID, to, nullptr);

    msg.setProperty (ids::position, transport.getPosition().inSeconds(), nullptr);
    msg.setProperty (ids::pattern, getPlayingPattern(), nullptr);
    msg.setProperty (ids::songMode, isSongMode(), nullptr);
    msg.setProperty (ids::patternOnly, patternOnly, nullptr);
    msg.setProperty (soloID, mySolo.toString(), nullptr);   // followers hear what you solo

    if (mode == Mode::hosting)
    {
        if (to.isEmpty())
        {
            flushOutgoing();
            const juce::ScopedLock sl (clients.getLock());

            for (auto* c : clients)
                if (c->welcomed && ! c->dead && c->listeningTo == myRosterID)
                    c->sendTree (msg);
        }
        else
        {
            flushOutgoing();
            const juce::ScopedLock sl (clients.getLock());

            for (auto* c : clients)
                if (juce::String (c->tag) == to && c->welcomed && ! c->dead)
                    c->sendTree (msg);
        }
    }
    else if (mode == Mode::joined && hostLink != nullptr)
    {
        flushOutgoing();
        hostLink->sendTree (msg);
    }
}

void Session::clearSection()
{
    if (compiler != nullptr && compiler->sectionEnd > 0)
    {
        compiler->sectionStart = compiler->sectionEnd = 0;
        compiler->compileNow();
    }
}

void Session::playSection (double start, double end)
{
    if (compiler == nullptr || following || isRecording() || recorder->getPunch().isActive() || end <= start)
        return;
    compiler->setSongMode (true);
    compiler->sectionStart = start;
    compiler->sectionEnd = end;
    compiler->compileNow();
    auto& transport = edit->getTransport();
    transport.setPosition (edit->tempoSequence.toTime (te::BeatPosition::fromBeats (start)));
    if (! transport.isPlaying())
        transport.play (false);
    if (onTransportChanged)
        onTransportChanged();
}

void Session::setPlaying (bool shouldPlay, double startSeconds)
{
    if (edit == nullptr || following)
        return;

    clearSection();
    auto& transport = edit->getTransport();

    if (shouldPlay)
    {
        if (compiler != nullptr)
            compiler->compileNow();

        transport.setPosition (te::TimePosition::fromSeconds (startSeconds));
        transport.play (false);
    }
    else
    {
        const bool wasRecording = transport.isRecording();
        if (wasRecording)
            recorder->finishLoop();
        transport.stop (false, false);   // a recording becomes a take (see Recorder)
        transport.setPosition (te::TimePosition::fromSeconds (startSeconds));

        if (wasRecording && compiler != nullptr)
            compiler->compileNow();      // looping back on
    }

    sendTransport (false);

    if (onTransportChanged)
        onTransportChanged();
}

bool Session::startRecording (double startSeconds)
{
    if (edit == nullptr || isRecording() || following)
        return false;

    clearSection();
    if (compiler != nullptr)
    {
        compiler->setSongMode (true);   // takes land in the playlist
        compiler->compileNow();
    }

    if (! recorder->start (startSeconds))
        return false;

    // People following your share play along from the same spot (in SONG mode too;
    // with a count-in, the engine has already put the playhead where the count-in starts).
    sendTransport (false, peerName);

    if (onTransportChanged)
        onTransportChanged();

    return true;
}

void Session::seek (double seconds)
{
    if (edit == nullptr || isRecording() || following)
        return;

    edit->getTransport().setPosition (te::TimePosition::fromSeconds (seconds));

    if (edit->getTransport().isPlaying())
        sendTransport (false);
}

bool Session::isSongMode() const
{
    return compiler != nullptr && compiler->isSongMode();
}

void Session::setSongMode (bool shouldBeSong)
{
    if (compiler == nullptr || following || shouldBeSong == compiler->isSongMode())
        return;

    clearSection();
    compiler->setSongMode (shouldBeSong);
    sendTransport (true);

    if (onTransportChanged)
        onTransportChanged();
}

void Session::setPlayingPattern (const juce::String& patternSid)
{
    if (compiler == nullptr || following || patternSid == compiler->getPattern())
        return;

    compiler->setPattern (patternSid);
    sendTransport (true);

    if (onTransportChanged)
        onTransportChanged();
}

//==============================================================================
// This PC's playback, kept when the song object is replaced and restored after a share
Session::LocalPlayback Session::captureLocalPlayback() const
{
    LocalPlayback p;

    if (edit != nullptr)
    {
        p.playing = edit->getTransport().isPlaying();
        p.position = edit->getTransport().getPosition().inSeconds();
    }

    if (compiler != nullptr)
    {
        p.songMode = compiler->isSongMode();
        p.pattern = compiler->getPattern();
    }

    return p;
}

void Session::restoreLocalPlayback (const LocalPlayback& p, bool resumePlaying)
{
    if (edit == nullptr || compiler == nullptr)
        return;

    auto& transport = edit->getTransport();

    if (transport.isPlaying())
        transport.stop (false, false);

    compiler->setSongMode (p.songMode);

    if (p.pattern.isNotEmpty() && song::findPattern (*edit, p.pattern).isValid())
        compiler->setPattern (p.pattern);

    compiler->compileNow();
    transport.setPosition (te::TimePosition::fromSeconds (p.position));

    if (resumePlaying && p.playing)
        transport.play (false);

    if (onTransportChanged)
        onTransportChanged();
}

//==============================================================================
// Solo, metronome, count-in
void Session::applySolo()
{
    if (router != nullptr)
        router->setSolo (following ? sharedSolo : mySolo);

    if (onRemoteChange)
        onRemoteChange();   // the buttons show it
}

bool Session::toggleSolo (const juce::String& trackID, bool isInsert)
{
    if (following || trackID.isEmpty())
        return false;   // the person sharing decides what everyone hears

    auto& list = isInsert ? mySolo.inserts : mySolo.channels;

    if (list.contains (trackID))
        list.removeString (trackID);
    else
        list.add (trackID);

    applySolo();
    sendTransport (true);   // people following your share hear it too
    return true;
}

bool Session::isSoloed (const juce::String& trackID) const
{
    const auto& s = following ? sharedSolo : mySolo;
    return s.channels.contains (trackID) || s.inserts.contains (trackID);
}

bool Session::isSilencedBySolo (const juce::String& trackID) const
{
    return router != nullptr && router->isSilencedBySolo (trackID);
}

void Session::clearSolo()
{
    if (following || mySolo.isEmpty())
        return;

    mySolo = {};
    applySolo();
    sendTransport (true);
}

void Session::setMetronome (bool on)
{
    metronome = on;

    if (edit != nullptr)
        edit->clickTrackEnabled = on;
}

void Session::setCountInBars (int bars)     { recorder->setCountInBars (bars); }
int Session::getCountInBars() const         { return recorder->getCountInBars(); }

//==============================================================================
// Sharing playback
void Session::resetSessionOnlyState()
{
    cursors.clear();          // (the others' pointers: only while together)
    ++cursorsVersion;
    myCursorSent = {};
    cursorTimer.stopTimer();

    if (following)
    {
        following = false;
        applySolo();
        restoreLocalPlayback (beforeShare, false);
    }

    shareOwner = {};
    shareListenersSeen.clearQuick();
    lastOfferedPattern = {};
    tempoVote = {};
    pendingTempo = 0.0;

    for (auto id : openTempoQuestions)
        if (onTempoQuestionClosed)
            onTempoQuestionClosed (id);

    openTempoQuestions.clearQuick();

    if (onTransportChanged)
        onTransportChanged();
}

juce::String Session::nameOf (const juce::String& rosterID) const
{
    for (auto p : roster)
        if (p[ids::id].toString() == rosterID)
            return p[ids::name].toString();

    return rosterID == myRosterID ? peerName : juce::String ("someone");
}

juce::String Session::getShareOwnerName() const
{
    return shareOwner.isNotEmpty() ? nameOf (shareOwner) : juce::String();
}

juce::Colour Session::getShareOwnerColour() const
{
    for (auto p : roster)
        if (p[ids::id].toString() == shareOwner)
            return personColour ((int) p[colourID]);

    return personColour (0);
}

bool Session::isShareRunning() const noexcept
{
    if (! isSharing())
        return false;

    for (auto p : roster)
        if (p[ids::id].toString() != myRosterID)
            return true;

    return false;
}

juce::String Session::joinShare (const juce::String& rosterID)
{
    if (! isSharing())
        return "Listening along works when you're in a session";

    if (isRecording())
        return "Finish your take first";

    // Someone who listens along with someone else plays that person's playback: go there.
    auto listeningToOf = [this] (const juce::String& id) -> juce::String
    {
        for (auto p : roster)
            if (p[ids::id].toString() == id)
                return p[listeningToID].toString();

        return {};
    };

    auto isHere = [this] (const juce::String& id)
    {
        for (auto p : roster)
            if (p[ids::id].toString() == id)
                return true;

        return false;
    };

    auto target = rosterID;

    for (int i = 0; i < 8 && listeningToOf (target).isNotEmpty(); ++i)
        target = listeningToOf (target);

    if (target.isEmpty() || ! isHere (target))
        return "They're not in the session any more";

    if (target == myRosterID)
        return nameOf (rosterID) + " is listening along with you";

    previousListener.clear();
    lastFollowed = target;

    if (following && shareOwner == target)
        return {};

    if (following)
    {
        // Straight from one person's playback to another's (where you were before stays saved).
        const auto old = shareOwner;
        clearSection();
    shareOwner = target;
        lastOfferedPattern = {};
        log ("Listening along with " + nameOf (shareOwner) + " (they control playback; click the Listen button to leave)");
        sendPresence ("joined", target);
        juce::ignoreUnused (old);

        if (onTransportChanged)
            onTransportChanged();

        return {};
    }

    shareOwner = target;
    followShare (true);
    return {};
}

void Session::leaveShare()      { unfollowShare ("left"); }

void Session::joinShare()
{
    if (lastFollowed.isNotEmpty())
        joinShare (lastFollowed);
}

void Session::checkFollowedPerson()
{
    if (! following)
        return;

    juce::String theirs;
    bool here = false;

    for (auto p : roster)
    {
        if (p[ids::id].toString() == shareOwner)
        {
            here = true;
            theirs = p[listeningToID].toString();
        }
    }

    if (! here)
    {
        const auto name = shareOwner;
        unfollowShare ({});
        log ("The person you were listening along with left - back to your own playback");
        juce::ignoreUnused (name);
        return;
    }

    // They now listen to someone else: you follow along to that person (or, if that's you, stop).
    if (theirs.isNotEmpty())
    {
        if (theirs == myRosterID)
            unfollowShare ("left");
        else
            joinShare (theirs);
    }
}

void Session::handleShareNote (const juce::String& name, const juce::String& note, const juce::String& targetID)
{
    if (mode != Mode::hosting || targetID.isEmpty())
        return;

    const auto owner = nameOf (targetID);

    if (note == "left")         broadcastSystemChat (name + " left " + owner + "'s playback");
    else if (note == "joined")  broadcastSystemChat (name + " is listening along with " + owner);
}

void Session::followShare (bool manual)
{
    if (following || shareOwner.isEmpty() || shareOwner == myRosterID || edit == nullptr)
        return;

    if (isRecording())
    {
        log ("Finish your take first");
        return;
    }

    beforeShare = captureLocalPlayback();
    following = true;
    lastOfferedPattern = {};
    sharedSolo = {};
    applySolo();   // what the person sharing solos (arrives with their playback)

    if (edit->getTransport().isPlaying())
        edit->getTransport().stop (false, false);   // until the shared playback arrives

    log ("Listening along with " + nameOf (shareOwner) + " (they control playback; click the Listen button to leave)");
    sendPresence (manual ? "joined" : "", shareOwner);

    if (onTransportChanged)
        onTransportChanged();
}

void Session::unfollowShare (const juce::String& note)
{
    if (! following)
        return;

    following = false;
    const auto left = shareOwner;
    shareOwner = {};
    applySolo();
    restoreLocalPlayback (beforeShare, false);
    log ("Left " + nameOf (left) + "'s playback - back to your own (where you were before)");
    sendPresence (note, left);

    if (onTransportChanged)
        onTransportChanged();
}

void Session::sendShareToNewListeners()
{
    if (! isSharing())
    {
        shareListenersSeen.clearQuick();
        return;
    }

    juce::StringArray listening;

    for (auto p : roster)
        if (p[listeningToID].toString() == myRosterID && p[ids::id].toString() != myRosterID)
            listening.add (p[ids::id].toString());

    for (auto& id : listening)
        if (! shareListenersSeen.contains (id))
            sendTransport (false, {}, id);   // they just started following: give them the playback

    shareListenersSeen = listening;          // someone who leaves and comes back gets it again
}

//==============================================================================
// Tempo changes need everyone's OK
static juce::String bpmText (double bpm)
{
    return std::abs (bpm - std::round (bpm)) < 0.005 ? juce::String (juce::roundToInt (bpm)) : juce::String (bpm, 2);
}

bool Session::tempoNeedsApproval() const
{
    if (mode == Mode::hosting)
        return getNumConnectedPeers() > 0;

    return mode == Mode::joined;
}

void Session::applyTempo (double bpm)
{
    if (edit == nullptr)
        return;

    // Straight into the song, without the undo history: Ctrl+Z must not skip the approval.
    if (auto* tempo = edit->tempoSequence.getTempo (0))
        tempo->state.setProperty (te::IDs::bpm, juce::jlimit (40.0, 250.0, bpm), nullptr);
}

void Session::requestTempo (double bpmIn)
{
    if (edit == nullptr)
        return;

    auto* tempo = edit->tempoSequence.getTempo (0);

    if (tempo == nullptr)
        return;

    const double bpm = juce::jlimit (40.0, 250.0, std::round (bpmIn * 100.0) / 100.0);

    if (! tempoNeedsApproval())
    {
        pendingTempo = 0.0;
        applyTempo (bpm);
        statusChanged();
        return;
    }

    const bool same = std::abs (tempo->getBpm() - bpm) < 0.001;

    if (same && pendingTempo == 0.0)
        return;

    pendingTempo = same ? 0.0 : bpm;   // back to the current tempo = withdraw the request

    if (mode == Mode::hosting)
    {
        startTempoVote ("0", peerName, bpm);
    }
    else if (hostLink != nullptr)
    {
        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "tempoAsk", nullptr);
        msg.setProperty (bpmID, bpm, nullptr);
        hostLink->sendTree (msg);
    }

    statusChanged();
}

void Session::startTempoVote (const juce::String& fromID, const juce::String& fromName, double bpm)
{
    if (mode != Mode::hosting || edit == nullptr)
        return;

    auto* tempo = edit->tempoSequence.getTempo (0);

    if (tempo == nullptr)
        return;

    bpm = juce::jlimit (40.0, 250.0, bpm);
    const double current = tempo->getBpm();

    auto tellRequester = [this, &fromID, &bpm] (const juce::String& result, const juce::String& text)
    {
        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "tempoClosed", nullptr);
        msg.setProperty (ids::id, 0, nullptr);
        msg.setProperty (fromID_, fromID, nullptr);
        msg.setProperty (bpmID, bpm, nullptr);
        msg.setProperty (resultID, result, nullptr);
        msg.setProperty (textID, text, nullptr);

        if (fromID == "0")
        {
            if (text.isNotEmpty())
                log (text);

            closeTempoQuestion (0, "0", bpm);
            return;
        }

        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            if (juce::String (c->tag) == fromID && ! c->dead)
                c->sendTree (msg);
    };

    if (tempoVote.id != 0)
    {
        if (tempoVote.fromID != fromID)
        {
            tellRequester ("busy", tempoVote.fromName + "'s tempo change (" + bpmText (tempoVote.bpm)
                                     + " BPM) is still waiting for answers. Try again in a moment");
            return;
        }

        // The same person changed their mind: the old question goes away.
        finishTempoVote ("replaced", std::abs (bpm - current) < 0.001 ? fromName + " withdrew the tempo change"
                                                                     : juce::String());
    }

    if (std::abs (bpm - current) < 0.001)
    {
        tellRequester ("same", {});
        return;
    }

    TempoVote v;
    v.id = nextTempoID++;
    v.bpm = bpm;
    v.oldBpm = current;
    v.fromID = fromID;
    v.fromName = fromName;
    v.deadline = juce::Time::getMillisecondCounter() + (juce::uint32) tempoAnswerTimeoutMs;

    if (fromID != "0")
        v.waiting.add ("0");

    {
        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            if (c->welcomed && ! c->dead && juce::String (c->tag) != fromID)
                v.waiting.add (juce::String (c->tag));
    }

    if (v.waiting.isEmpty())
    {
        applyTempo (bpm);
        tellRequester ("approved", {});
        return;
    }

    tempoVote = v;
    broadcastSystemChat (fromName + " asks to change the tempo from " + bpmText (current) + " to " + bpmText (bpm) + " BPM");

    juce::ValueTree q (ids::MSG);
    q.setProperty (ids::type, "tempoQuestion", nullptr);
    q.setProperty (ids::id, v.id, nullptr);
    q.setProperty (bpmID, bpm, nullptr);
    q.setProperty (oldBpmID, current, nullptr);
    q.setProperty (ids::name, fromName, nullptr);
    q.setProperty (fromID_, fromID, nullptr);

    for (auto& id : v.waiting)
    {
        if (id == "0")
        {
            showTempoQuestion (q);
            continue;
        }

        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            if (juce::String (c->tag) == id && ! c->dead)
                c->sendTree (q);
    }
}

void Session::handleTempoAnswer (int id, const juce::String& fromID, bool yes)
{
    if (mode != Mode::hosting || tempoVote.id == 0 || id != tempoVote.id || ! tempoVote.waiting.contains (fromID))
        return;

    if (! yes)
    {
        finishTempoVote ("declined", nameOf (fromID) + " declined the tempo change to " + bpmText (tempoVote.bpm)
                                       + " BPM - it stays at " + bpmText (tempoVote.oldBpm));
        return;
    }

    tempoVote.waiting.removeString (fromID);
    checkTempoVote();
}

void Session::checkTempoVote()
{
    if (mode != Mode::hosting || tempoVote.id == 0)
        return;

    auto connected = [this] (const juce::String& id)
    {
        if (id == "0")
            return true;

        const juce::ScopedLock sl (clients.getLock());

        for (auto* c : clients)
            if (juce::String (c->tag) == id && c->welcomed && ! c->dead)
                return true;

        return false;
    };

    if (! connected (tempoVote.fromID))
    {
        finishTempoVote ("cancelled", tempoVote.fromName + " left, so their tempo change is cancelled");
        return;
    }

    for (int i = tempoVote.waiting.size(); --i >= 0;)
        if (! connected (tempoVote.waiting[i]))
            tempoVote.waiting.remove (i);   // people who left don't hold it up

    if (tempoVote.waiting.isEmpty())
    {
        finishTempoVote ("approved", "Tempo changed to " + bpmText (tempoVote.bpm) + " BPM (everyone agreed)");
        return;
    }

    if ((int) (juce::Time::getMillisecondCounter() - tempoVote.deadline) >= 0)
    {
        juce::StringArray names;

        for (auto& id : tempoVote.waiting)
            names.add (nameOf (id));

        finishTempoVote ("expired", "Tempo change to " + bpmText (tempoVote.bpm) + " BPM cancelled: "
                                      + names.joinIntoString (", ") + " didn't answer in time");
    }
}

void Session::finishTempoVote (const juce::String& result, const juce::String& chatText)
{
    if (tempoVote.id == 0)
        return;

    const auto v = tempoVote;
    tempoVote = {};

    if (result == "approved")
        applyTempo (v.bpm);

    if (chatText.isNotEmpty())
        broadcastSystemChat (chatText);

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "tempoClosed", nullptr);
    msg.setProperty (ids::id, v.id, nullptr);
    msg.setProperty (fromID_, v.fromID, nullptr);
    msg.setProperty (bpmID, v.bpm, nullptr);
    msg.setProperty (resultID, result, nullptr);
    broadcast (msg, nullptr);
    closeTempoQuestion (v.id, v.fromID, v.bpm);
}

void Session::showTempoQuestion (const juce::ValueTree& msg)
{
    TempoQuestion q;
    q.id = (int) msg[ids::id];
    q.bpm = msg[bpmID];
    q.oldBpm = msg[oldBpmID];
    q.fromName = msg[ids::name].toString();
    openTempoQuestions.addIfNotAlreadyThere (q.id);
    log (q.fromName + " asks to change the tempo from " + bpmText (q.oldBpm) + " to " + bpmText (q.bpm) + " BPM");

    if (onTempoQuestion)
        onTempoQuestion (q);
}

void Session::closeTempoQuestion (int id, const juce::String& requesterID, double bpm)
{
    if (openTempoQuestions.contains (id))
    {
        openTempoQuestions.removeFirstMatchingValue (id);

        if (onTempoQuestionClosed)
            onTempoQuestionClosed (id);
    }

    // Only the answer to my current request (an older one I replaced doesn't count).
    if (requesterID == myRosterID && pendingTempo != 0.0 && std::abs (pendingTempo - bpm) < 0.001)
    {
        pendingTempo = 0.0;
        statusChanged();
    }
}

void Session::answerTempo (int id, bool yes)
{
    openTempoQuestions.removeFirstMatchingValue (id);

    if (mode == Mode::hosting)
    {
        handleTempoAnswer (id, "0", yes);
    }
    else if (mode == Mode::joined && hostLink != nullptr)
    {
        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "tempoAnswer", nullptr);
        msg.setProperty (ids::id, id, nullptr);
        msg.setProperty (yesID, yes, nullptr);
        hostLink->sendTree (msg);
    }
}

//==============================================================================
void Session::sendSnapshotTo (PeerConnection& c, const juce::String& reason, const juce::ValueTree& premade)
{
    if (editSync == nullptr)
        return;

    flushOutgoing();

    // A fresh peer number on every snapshot keeps that peer's new IDs above
    // every ID already in the song (see installEdit) - also above IDs made by
    // people in earlier sessions, when the song was opened from a file.
    uint64_t highestID = 0;

    for (auto& id : te::EditItemID::findAllIDs (edit->state))
        highestID = juce::jmax (highestID, id.getRawID());

    nextPeerIndex = juce::jmax (nextPeerIndex, (int) (highestID / (uint64_t) idRangePerPeer) + 1);
    c.peerIndex = nextPeerIndex++;
    c.welcomed = true;

    juce::ValueTree msg (ids::MSG);
    msg.setProperty (ids::type, "snapshot", nullptr);
    msg.setProperty ("sessionID", sessionID, nullptr);
    msg.setProperty (ids::protocol, protocolVersion, nullptr);
    msg.setProperty (ids::peer, c.peerIndex, nullptr);
    msg.setProperty (ids::reason, reason, nullptr);
    msg.setProperty (songNumberID, songNumber, nullptr);
    msg.setProperty (ids::pattern, getPlayingPattern(), nullptr);   // a starting pattern for newcomers
    msg.setProperty (zipID, true, nullptr);                          // (2.2) the host reads compressed messages

    if (premade.isValid())
    {
        msg.appendChild (premade.createCopy(), nullptr);
        c.sendTree (msg);
        return;
    }

    msg.appendChild (editSync->createSnapshot(), nullptr);
    c.sendTree (msg);
    flushOutgoing();   // plugin states written by the snapshot go to everyone else
}

int Session::getRoundTripMs() const
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (mode == Mode::joined && hostLink != nullptr && ! hostLink->dead)
        return hostLink->rtt.read (now);

    int worst = -1;
    if (mode == Mode::hosting)
    {
        const juce::ScopedLock sl (clients.getLock());
        for (auto* c : clients)
            if (c->welcomed && ! c->dead)
                worst = juce::jmax (worst, c->rtt.read (now));
    }
    return worst;
}

Session::Traffic Session::getMessageTraffic() const
{
    Traffic t;
    auto add = [&t] (const PeerConnection& c) { t.raw += c.messageBytesRaw; t.sent += c.messageBytesSent; };

    if (hostLink != nullptr)
        add (*hostLink);

    const juce::ScopedLock sl (clients.getLock());

    for (auto* c : clients)
        add (*c);

    return t;
}

//==============================================================================
// Song files
juce::String Session::getSongTitle() const
{
    return edit != nullptr ? song::getTitle (*edit) : juce::String();
}

juce::String Session::findTailscaleAddress()
{
    for (auto& a : juce::IPAddress::getAllAddresses (false))
        if (a.address[0] == 100 && a.address[1] >= 64 && a.address[1] <= 127)
            return a.toString();

    return {};
}

juce::String Session::replaceSong (std::unique_ptr<te::Edit> newEdit, const juce::String& announcement)
{
    if (newEdit == nullptr)
        return "Could not open the song";

    if (retrying)
        leave();
    deferredSnapshot = {};
    lastReplaceReason = "own";

    const bool wasSongMode = isSongMode();   // PAT / SONG is yours: it stays as it was

    if (edit != nullptr && edit->getTransport().isPlaying())
        edit->getTransport().stop (false, false);

    installEdit (std::move (newEdit), true);
    compiler->setSongMode (wasSongMode);
    compiler->compileNow();
    ++songNumber;   // changes still on their way for the old song won't touch this one

    if (mode == Mode::hosting)
    {
        // One snapshot of the new song for everyone. Nothing about the new song may be
        // sent before it (the others would apply it to the old song), so the changes
        // collected while building it are dropped: they're all in the snapshot.
        auto snapshot = editSync->createSnapshot();
        pendingOps.removeAllChildren (nullptr);

        juce::Array<PeerConnection*> targets;

        {
            const juce::ScopedLock sl (clients.getLock());

            for (auto* c : clients)
                if (c->welcomed && ! c->dead)
                    targets.add (c);
        }

        for (auto* c : targets)
            sendSnapshotTo (*c, "newSong", snapshot);

        rebuildRoster();
        broadcastSystemChat (peerName + " " + announcement);
    }

    statusChanged();
    return {};
}

juce::String Session::newProject()
{
    if (! canReplaceSong())
        return "Only the host can start a new song while you're connected";

    if (isRecording())
        return "Stop recording first";

    auto newEdit = te::createEmptyEdit (engine, juce::File());
    song::createDefaultSong (*newEdit);
    song::setTitle (*newEdit, "Untitled");
    return replaceSong (std::move (newEdit), "started a new song");
}

juce::String Session::newProject (std::function<void (te::Edit&)> fill, const juce::String& title)
{
    if (! canReplaceSong())
        return "Only the host can start a new song while you're connected";

    if (isRecording())
        return "Stop recording first";

    auto newEdit = te::createEmptyEdit (engine, juce::File());

    // Tracktion starts an Edit with one plain audio track; songs only use channels and inserts.
    for (auto* t : te::getAudioTracks (*newEdit))
        newEdit->deleteTrack (t);

    if (fill)
        fill (*newEdit);

    song::setTitle (*newEdit, title);
    newEdit->getUndoManager().clearUndoHistory();
    return replaceSong (std::move (newEdit), "started a new song");
}

void Session::openProject (const juce::File& file, std::function<void (juce::String)> onDone,
                           const juce::String& titleOverride, ProjectOpenMode openMode)
{
    const bool safeMode = openMode == ProjectOpenMode::safe;
    if (safeMode && mode != Mode::offline)
    {
        onDone (TRANS ("Leave the collaboration session before opening a project in safe mode."));
        return;
    }

   #if TRACKTION_ENABLE_ARA
    // ARA has a separate factory outside the external-plugin edit role.
    if (safeMode)
    {
        onDone (TRANS ("Safe mode requires a build with ARA disabled."));
        return;
    }
   #endif

    if (! canReplaceSong())
    {
        onDone ("Only the host can open a song while you're connected (you can still save your copy)");
        return;
    }

    if (isRecording())
    {
        onDone ("Stop recording first");
        return;
    }

    ++fileJobsRunning;
    juce::WeakReference<Session> weak (this);

    fileJobs.addJob ([this, weak, file, onDone, titleOverride, safeMode]
    {
        auto result = project::load (file, assets);   // reads the file, restores its audio (background)

        juce::MessageManager::callAsync ([weak, result = std::move (result), file, onDone, titleOverride, safeMode]() mutable
        {
            if (weak == nullptr)
                return;

            auto& self = *weak;
            --self.fileJobsRunning;

            if (! result.ok())
            {
                onDone (result.error);
                return;
            }

            if (! self.canReplaceSong() || self.isRecording() || (safeMode && self.mode != Mode::offline))
            {
                onDone ("Couldn't open it now (you joined a session or started recording meanwhile)");
                return;
            }

            // The file name is the song's name (set before loading, so it's simply part of the song).
            auto state = result.song.createCopy();
            // (A song started from a template gets its own name instead.)
            const auto title = titleOverride.isNotEmpty() ? titleOverride : file.getFileNameWithoutExtension();

            for (auto child : state)
                if (child.hasType (song::ids::SONGMODEL))
                    child.setProperty (song::ids::title, title, nullptr);

            recovery::Operation opening ("Load project", nullptr, file);
            const auto role = safeMode ? te::Edit::pluginsDisabled : te::Edit::forEditing;
            const auto error = self.replaceSong (te::loadEditFromState (self.engine, state, role),
                                                 "opened \"" + title + "\"");
            opening.complete (error.isEmpty());

            if (error.isEmpty())
            {
                self.pluginStateHistory = std::make_shared<project::RetainedPluginStates> (std::move (result.retainedPluginStates));
                if (safeMode)
                    self.safeModeSource = file;

                self.log ("Opened \"" + title + "\"" + (result.audioRestored > 0 ? " (" + juce::String (result.audioRestored)
                                                                                     + " audio files restored)" : juce::String()));

                if (result.audioDamaged > 0)
                    self.log (juce::String (result.audioDamaged) + " audio file(s) in it were damaged and were left out; "
                              "they'll be fetched from the others if someone has them");
            }

            onDone (error);
        });
    });
}

void Session::saveProject (const juce::File& file, bool includeAudio, std::function<void (project::SaveResult)> onDone,
                           bool asBackup, bool checkpoint, bool preserveBackups)
{
    if (edit == nullptr || editSync == nullptr)
    {
        project::SaveResult r;
        r.error = "There is no song to save";
        onDone (r);
        return;
    }

    if (isProjectInSafeMode() && (file == safeModeSource || file.getLinkedTarget() == safeModeSource))
    {
        project::SaveResult r;
        r.error = TRANS ("Save the safe-mode project as a separate copy.");
        onDone (r);
        return;
    }

    const bool usesCachedState = checkpoint || isProjectInSafeMode();
    auto song = usesCachedState ? editSync->copyPersistableState() : editSync->createSnapshot();
    const project::PluginCaptureInfo pluginCapture {
        usesCachedState ? project::PluginCapture::cached : project::PluginCapture::fullPass,
        editSync->getLastFullCapturePass(),
        asBackup ? editSync->describePluginStates (song) : std::vector<project::PluginStateInfo> {}
    };
    // Retention belongs to recovery backups. Project files and templates do not carry it.
    auto previous = asBackup ? editSync->takePreviousPluginStates() : std::vector<project::PluginStateCandidate> {};
    const auto songHash = editSync->computeContentHash();   // what "unsaved changes" compares with
    // Every audio file with the name the song gives it (for readable file names in the project folder).
    std::vector<project::AudioFile> audio;

    for (auto& hash : song::getAssetHashes (*edit))
        audio.push_back ({ hash, song::getAssetName (*edit, hash), song::isTakeAsset (*edit, hash) });

    ++fileJobsRunning;
    if (asBackup)
        ++backupJobsRunning;
    juce::WeakReference<Session> weak (this);

    fileJobs.addJob ([this, weak, file, song, audio, includeAudio, by = peerName, onDone, songHash,
                      asBackup, checkpoint, preserveBackups, pluginCapture, history = pluginStateHistory,
                      previous = std::move (previous)]
    {
        const auto folder = file.getParentDirectory();
        auto result = asBackup ? project::save (file, song, assets, audio, true, by,
                                                backups::knownAudio (folder), false, pluginCapture, history.get(), previous)
                               : project::save (file, song, assets, audio, includeAudio, by, {}, true, pluginCapture);
        result.songHash = songHash;

        if (asBackup && ! preserveBackups && result.ok())
            backups::prune (folder, checkpoint ? 4 : backups::keepPerSong);

        juce::MessageManager::callAsync ([weak, result, onDone, asBackup, includeAudio]
        {
            if (weak != nullptr)
            {
                --weak->fileJobsRunning;
                if (! asBackup && includeAudio && result.ok() && weak->draftFailed
                    && weak->editSync && weak->editSync->computeContentHash() == result.songHash)
                    weak->draftFailed = false;
                if (asBackup)
                    --weak->backupJobsRunning;
            }

            onDone (result);
        });
    });
}

void Session::loadSnapshot (const juce::ValueTree& msg)
{
    if (msg.getNumChildren() != 1)
        return;

    const auto reason = msg[ids::reason].toString();
    if (reason == "join")
    {
        if (mode != Mode::connecting)
            return;
        if (editSync != nullptr)
            editSync->flushNow();
        if (retrying && edit && editSync && ! isRecording() && ! recorder->isBusy())
        {
            // Capture before the destructive step, even if the VST never
            // reported a parameter movement. SaveProject captures again if needed.
            if (disconnectedPresets != presetsIn (*edit)) localChanges = true;
            for (auto* p : te::getAllPlugins (*edit, true))
                if (dynamic_cast<te::ExternalPlugin*> (p) != nullptr)
                {
                    editSync->createSnapshot();
                    break;
                }
            if (editSync->hasPluginChangesSince (disconnectedSequence)
                || disconnectedPresets != presetsIn (*edit))
                localChanges = true;
        }
        const auto incoming = msg["sessionID"].toString();
        if ((int) msg[ids::protocol] != protocolVersion || incoming.isEmpty()
            || isRecording() || recorder->isBusy() || localChanges
            || (retrying && (incoming != sessionID || (int) msg[songNumberID] != songNumber)))
        {
            keepDraft();
            return;
        }
        disconnectedPresets.clear();
        sessionID = incoming;
        localSeq = acknowledged = 0;
        resumePlayback = retrying;
        retrying = false;
        handshakeDeadline = 0;
    }
    auto state = msg.getChild (0).createCopy();

    // Replacing the song object would end a recording: wait until the take is saved.
    if (reason != "join" && (isRecording() || recorder->isBusy()))
    {
        if (! deferredSnapshot.isValid())
            log ("A fresh copy of the song arrived; it will be applied once your take is saved");

        deferredSnapshot = msg.createCopy();
        return;
    }

    if (reason == "newSong")
    {
        log ("The host switched to another song");
    }
    else if (reason != "join" && edit != nullptr)
    {
        ++resyncCount;
        log ("Fresh copy received (" + reason + "). First difference was at "
              + EditSync::describeFirstDifference (edit->state, state));
    }

    songNumber = (int) msg[songNumberID];

    // A fresh copy of the song we already have: merge it in place. Only what differs
    // changes, so the plugins stay loaded (reloading the whole song reloads every
    // plugin - seconds of freeze with big instruments). If the copies still differ
    // afterwards, reload it as before.
    if (reason != "join" && reason != "newSong" && edit != nullptr && editSync != nullptr)
    {
        pendingOps.removeAllChildren (nullptr);

        if (editSync->applySnapshotInPlace (state))
        {
            pendingOps.removeAllChildren (nullptr);
            ++inPlaceResyncs;
            hashMismatchCount = 0;
            lastHashMatched = true;
            lastReplaceReason = reason;
            compiler->compileNow();
            log ("Fresh copy merged into your song (no reload)");
            statusChanged();
            return;
        }

        log ("Merging the fresh copy left a difference at " + EditSync::describeFirstDifference (edit->state, state) + "; reloading the song");
    }

    peerIndex = (int) msg[ids::peer];

    juce::ValueTree local (ids::SYNCLOCAL);
    local.setProperty (te::IDs::id, juce::String (idRangePerPeer * peerIndex), nullptr);
    state.appendChild (local, nullptr);

    auto newEdit = te::loadEditFromState (engine, state);

    if (newEdit == nullptr)
    {
        keepDraft();
        log ("Could not open the song sent by the host");
        return;
    }

    pendingOps.removeAllChildren (nullptr);
    hashMismatchCount = 0;
    lastHashMatched = true;
    mode = Mode::joined;
    lastReplaceReason = resumePlayback ? "reconnect" : reason;

    // Playback is this PC's own: a fresh copy of the same song keeps it going where it was;
    // a different song (joining, or the host switched songs) starts stopped at the beginning.
    const bool sameSong = edit != nullptr && (resumePlayback || (reason != "join" && reason != "newSong"));
    resumePlayback = false;
    const auto playback = captureLocalPlayback();

    if (edit != nullptr && edit->getTransport().isPlaying())
        edit->getTransport().stop (false, false);

    installEdit (std::move (newEdit), false, sameSong);

    if (sameSong)
    {
        restoreLocalPlayback (playback, true);
    }
    else
    {
        compiler->setSongMode (playback.songMode);

        if (msg.hasProperty (ids::pattern))
            compiler->setPattern (msg[ids::pattern].toString());

        compiler->compileNow();
    }

    if (reason == "join")
    {
        log ("Got the song. You are peer " + juce::String (peerIndex));
        sendPresence();   // which pattern I'm looking at
    }

    statusChanged();
}

//==============================================================================
// Do not dispose of a PeerConnection from inside its own message callback.
void Session::keepDraft()
{
    retrying = false;
    draftNeeded = true;
    mode = Mode::offline;
    deferredSnapshot = {};
    pendingOps.removeAllChildren (nullptr);
    statusChanged();
}

void Session::retryConnection()
{
    if (draftNeeded)
    {
        if (hostLink != nullptr)
            leave();
        if (isRecording() || recorder->isBusy())
            return;

        draftNeeded = false;
        savingDraft = true;
        const auto file = appdata::projectsFolder().getChildFile ("Drafts")
                            .getChildFile (juce::Uuid().toString()).getChildFile ("Draft.cotosong");
        saveProject (file, true, [weak = juce::WeakReference<Session> (this), file] (project::SaveResult r)
        {
            if (weak == nullptr)
                return;
            weak->savingDraft = false;
            weak->draftFailed = ! r.ok();
            if (r.ok()) weak->recentDraft = file;
            weak->log (r.ok() ? TRANS ("Local draft saved. Use Join to return to the shared song.") + " " + file.getFullPathName()
                              : TRANS ("Draft failed. Save your copy before joining.") + " " + r.error);
            if (r.audioMissing > 0)
                weak->log (TRANS ("Some audio is still missing from the draft."));
            weak->statusChanged();
        });
        return;
    }

    if (mode == Mode::connecting && handshakeDeadline > 0 && tick >= handshakeDeadline)
    {
        if (isRecording() || recorder->isBusy() || localChanges)
            keepDraft();
        else
            leave();
        return;
    }

    if (! retrying || mode != Mode::offline || tick < retryAt || hostLink != nullptr)
        return;
    if (editSync != nullptr)
        editSync->flushNow();
    if (localChanges || isRecording() || recorder->isBusy())
    {
        keepDraft();
        return;
    }
    if (attempts >= 4)
    {
        leave();
        log (TRANS ("Reconnect stopped. Your local copy is still open."));
        statusChanged();
        return;
    }

    ++attempts;
    mode = Mode::connecting;
    handshakeDeadline = tick + 30;
    // A disconnected laptop can take seconds to resolve. Keep Cancel and
    // the local editor responsive. A cancelled link cannot send a hello.
    hostLink = std::make_shared<PeerConnection> (*this);
    fileJobs.addJob ([link = hostLink, address = endpoint, port = endpointPort, weak = juce::WeakReference<Session> (this)]
    {
        if (! link->connectToSocket (address, port, 1500))
            juce::MessageManager::callAsync ([weak, tag = link->tag]
            {
                if (weak == nullptr || ! weak->retrying || ! weak->hostLink || weak->hostLink->tag != tag)
                    return;
                weak->hostLink.reset();
                weak->mode = Mode::offline;
                weak->retryAt = weak->tick + (2 << weak->attempts);
                weak->statusChanged();
            });
    });
    statusChanged();
}

void Session::timerCallback()
{
    ++tick;
    retryConnection();

    // Dropouts of the sound card (the audio could not be made in time): logged with the
    // time, to tell them from other silences.
    if (auto* device = engine.getDeviceManager().deviceManager.getCurrentAudioDevice())
    {
        const int xruns = device->getXRunCount();

        if (xruns > lastXRuns && lastXRuns >= 0)
            log (juce::Time::getCurrentTime().toString (false, true, true, true) + " - "
                  + TRANS ("audio dropout ({N} since the sound card started)").replace ("{N}", juce::String (xruns)));

        lastXRuns = xruns;
    }

    // Drop connections that went away.
    {
        const juce::ScopedLock sl (clients.getLock());

        for (int i = clients.size(); --i >= 0;)
        {
            if (clients[i]->dead)
            {
                for (auto& [hash, tags] : assetWantedBy)
                    tags.removeAllInstancesOf (clients[i]->tag);

                clients.remove (i);
            }
        }
    }

    if (tick % 2 == 0)
        checkAssets();

    if (isRecording() != presenceRecording)
    {
        presenceRecording = isRecording();
        sendPresence();   // the others see a recording dot next to your name

        if (presenceRecording && mode == Mode::hosting)
            broadcastSystemChat (peerName + " started recording");
    }

    checkTempoVote();

    if (deferredSnapshot.isValid() && ! isRecording() && ! recorder->isBusy())
    {
        auto msg = deferredSnapshot;
        deferredSnapshot = {};
        loadSnapshot (msg);
    }

    if (tick % 3 != 0 || mode != Mode::hosting || editSync == nullptr)
        return;

    flushOutgoing();
    const auto hash = juce::String (editSync->computeHash());

    const juce::ScopedLock sl (clients.getLock());

    for (auto* c : clients)
    {
        if (! c->welcomed || c->dead)
            continue;

        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "hash", nullptr);
        msg.setProperty (ids::hash, hash, nullptr);
        msg.setProperty (ids::ack, c->lastSeqApplied, nullptr);
        if (c->rtt.supported)
        {
            const auto now = juce::Time::getMillisecondCounterHiRes();
            msg.setProperty ("rttMs", c->rtt.read (now), nullptr);
            if (const int probe = c->rtt.start (now); probe > 0)
                msg.setProperty ("probe", probe, nullptr);
        }
        c->sendTree (msg);
    }
}

//==============================================================================
// Audio files: anyone missing a file asks (joiners ask the host, the host asks
// the joiners one by one); whoever has it sends it in chunks.

PeerConnection* Session::findLink (int tag) const
{
    if (hostLink != nullptr && hostLink->tag == tag)
        return hostLink.get();

    const juce::ScopedLock sl (clients.getLock());

    for (auto* c : clients)
        if (c->tag == tag && ! c->dead)
            return c;

    return nullptr;
}

juce::String Session::assetName (const juce::String& hash) const
{
    if (edit != nullptr)
    {
        auto name = song::getAssetName (*edit, hash);

        if (name.isNotEmpty())
            return name;
    }

    return "an audio file";
}

void Session::checkAssets()
{
    if (edit == nullptr || (mode != Mode::hosting && mode != Mode::joined))
        return;

    const auto now = juce::Time::getMillisecondCounter();

    // Chunks are handled on the message thread. While it was busy (loading the song's
    // plug-ins can take a while) they waited in its queue, and this check may run before
    // them: a download that only looks silent must not be thrown away and started over.
    if (lastAssetCheck != 0 && now - lastAssetCheck > 3000)
        assets.keepDownloadsAlive();

    lastAssetCheck = now;
    assets.dropStalledDownloads (15000);

    for (auto& hash : song::getAssetHashes (*edit))
    {
        if (assets.has (hash) || assets.isDownloading (hash))
            continue;

        auto& last = lastAssetRequest[hash];

        if (last != 0 && now - last < 3000)
            continue;

        last = now;

        juce::ValueTree msg (ids::MSG);
        msg.setProperty (ids::type, "assetGet", nullptr);
        msg.setProperty (ids::hash, hash, nullptr);

        if (mode == Mode::joined && hostLink != nullptr)
        {
            hostLink->sendTree (msg);
        }
        else if (mode == Mode::hosting)
        {
            juce::Array<PeerConnection*> candidates;

            {
                const juce::ScopedLock sl (clients.getLock());

                for (auto* c : clients)
                    if (c->welcomed && ! c->dead)
                        candidates.add (c);
            }

            // Each file has its own turn: with one shared turn, two missing files and two
            // people, a file could be asked of the same person (who didn't have it) every time.
            if (! candidates.isEmpty())
                candidates[assetAskRound[hash]++ % candidates.size()]->sendTree (msg);
        }
    }
}

void Session::handleAssetMessage (PeerConnection& from, const juce::ValueTree& msg)
{
    const auto hash = msg[ids::hash].toString();

    if (msg[ids::type].toString() == "assetGet")
    {
        if (assets.has (hash))
        {
            from.queueAssetSend (hash, assets.getFile (hash));
        }
        else if (mode == Mode::hosting)
        {
            assetWantedBy[hash].addIfNotAlreadyThere (from.tag);   // served once it arrives here
        }
        else
        {
            // The host asked us for a file we don't have either: say so, so it asks
            // someone else straight away instead of waiting for a reply that won't come.
            juce::ValueTree none (ids::MSG);
            none.setProperty (ids::type, "assetNone", nullptr);
            none.setProperty (ids::hash, hash, nullptr);
            from.sendTree (none);
        }

        return;
    }

    if (msg[ids::type].toString() == "assetNone")
    {
        if (mode == Mode::hosting && ! assets.has (hash) && ! assets.isDownloading (hash))
            lastAssetRequest[hash] = 0;   // the next check (within a second) asks the next person

        return;
    }

    const juce::int64 offset = msg["offset"], total = msg["total"];
    const auto* data = msg["data"].getBinaryData();

    if (data == nullptr)
        return;

    if (offset == 0 && ! assets.has (hash) && ! assets.isDownloading (hash))
        log ("Receiving " + assetName (hash) + " (" + juce::File::descriptionOfSizeInBytes (total) + ")");

    auto result = assets.receiveChunk (hash, offset, total, *data, from.tag);

    if (result == AssetStore::ChunkResult::failed)
    {
        log (assetName (hash) + " arrived damaged; asking for it again");
        lastAssetRequest[hash] = 0;
    }
    else if (result == AssetStore::ChunkResult::accepted && onRemoteChange
              && (offset / PeerConnection::assetChunkBytes) % 16 == 0)
    {
        onRemoteChange();   // let the UI show progress now and then
    }
}

void Session::handleAssetAdded (const juce::String& hash)
{
    log ("Received " + assetName (hash));

    // Serve anyone who asked the host before it had the file.
    auto it = assetWantedBy.find (hash);

    if (it != assetWantedBy.end())
    {
        for (auto tag : it->second)
            if (auto* link = findLink (tag))
                link->queueAssetSend (hash, assets.getFile (hash));

        assetWantedBy.erase (it);
    }

    // Each compile can make the engine rebuild its playback, slow in big songs: when many
    // files arrive one after another (joining a big song), compile at most once a second.
    if (compiler != nullptr)
        compiler->compileSoon (1000);

    if (onRemoteChange)
        onRemoteChange();
}

} // namespace collab
