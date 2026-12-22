#pragma once

#include "EditSync.h"
#include "AssetStore.h"
#include "Recorder.h"
#include "ProjectFile.h"
#include "MixerRouter.h"
#include <deque>

class PatternCompiler;

namespace collab
{

class Session;

//==============================================================================
/**
    One TCP link to another peer (length-prefixed binary ValueTree messages).

    Everything is sent from a background thread with two queues: song edits
    and other small messages always go first, audio-file chunks (64 KB) fill
    the gaps. So a big upload never delays edits or blocks the window.
*/
class PeerConnection  : public juce::InterprocessConnection,
                        private juce::Thread
{
public:
    explicit PeerConnection (Session& s);
    ~PeerConnection() override;

    /** Queues a message (any thread). */
    void sendTree (const juce::ValueTree& msg);

    /** Queues an audio file to be sent in chunks (once per hash). */
    void queueAssetSend (const juce::String& hash, const juce::File& file);

    /** The other PC can read compressed messages (2.2 and later say so when they connect;
        older ones never get any). Big messages - a whole song, a pasted pattern, a plugin
        preset - then travel zlib-compressed: a fraction of the bytes on a slow connection. */
    std::atomic<bool> peerTakesCompressed { false };

    /** Bytes of messages queued here (before compression) and bytes actually sent for them
        (audio-file chunks not counted). */
    std::atomic<juce::int64> messageBytesRaw { 0 }, messageBytesSent { 0 };

    /** Compressed messages start with this (a ValueTree never does). */
    static juce::MemoryBlock compressMessage (const juce::MemoryBlock&);
    /** Undoes compressMessage; returns false if the data isn't valid. Uncompressed data is left as it is. */
    static bool decompressMessage (juce::MemoryBlock&);
    static constexpr size_t compressAbove = 1024;   // smaller messages aren't worth it

    Session& session;
    int peerIndex = -1;          // assigned by the host
    juce::String peerName;
    int lastSeqApplied = 0;      // host side: last op batch received from this peer
    // Optional session round trip, owned by the message thread. No clock
    // synchronisation required. A reconnect starts with a fresh link.
    struct RoundTrip
    {
        bool supported = false;
        int sequence = 0, pending = 0, milliseconds = -1;
        double sent = 0, received = 0;

        int start (double now)
        {
            if (pending != 0 && now - sent < 5000)
                return 0;
            sent = now;
            sequence = sequence >= 1000000000 ? 1 : sequence + 1;
            return pending = sequence;
        }

        void acknowledge (int id, double now)
        {
            if (id == 0 || pending != id || now < sent || now - sent >= 5000)
                return;
            pending = 0;
            received = now;
            milliseconds = juce::roundToInt (now - sent);
        }

        int read (double now) const { return now - received < 6000 ? milliseconds : -1; }
    };
    RoundTrip rtt;
    bool welcomed = false;
    juce::String viewing;        // host side: presence of this peer (pattern sid)
    bool recording = false, focus = false, listening = false;
    juce::String listeningTo;    // host side: whose playback this peer listens to ("" = their own)
    int colourIndex = -1;        // host side: this person's colour, kept for the whole connection
    std::atomic<bool> dead { false };
    const int tag;               // identifies this link for transfers

    static constexpr int assetChunkBytes = 64 * 1024;

private:
    struct AssetJob { juce::String hash; juce::File file; juce::int64 sent = 0, total = 0; };

    juce::CriticalSection queueLock;
    std::deque<juce::MemoryBlock> messages;
    std::deque<AssetJob> assetJobs;
    std::unique_ptr<juce::FileInputStream> currentAsset;
    juce::uint32 nextChunkTime = 0;   // for the upload speed limit

    void run() override;
    bool sendNextAssetChunk();

    void connectionMade() override;
    void connectionLost() override;
    void messageReceived (const juce::MemoryBlock&) override;
};

//==============================================================================
/**
    Owns the Edit being worked on and keeps it in sync with other peers.

    Star topology: one peer hosts, the others join. The host relays every
    change to everyone else, sends a hash of the shared state every 1.5 s, and
    sends a full snapshot to a peer whose hash keeps disagreeing.
*/
class Session  : private juce::Timer
{
public:
    explicit Session (te::Engine&);
    ~Session() override;

    enum class Mode { offline, hosting, connecting, joined };

    /** Starts with a local Edit (offline). */
    void createLocalEdit();

    bool startHosting (int port);
    bool join (const juce::String& hostAddress, int port);
    void leave();

    te::Edit* getEdit() const noexcept           { return edit.get(); }
    /** Counts the songs opened, made or received here. The Edit object also changes when a
        session sends a fresh copy of the same song; this doesn't: work that ends later (a
        sound being converted) compares it to know whether its song is still the open one. */
    int getOpenedSongs() const noexcept          { return openedSongs; }
    EditSync* getSync() const noexcept           { return editSync.get(); }
    Mode getMode() const noexcept                { return mode; }
    int getPeerIndex() const noexcept            { return peerIndex; }
    int getNumConnectedPeers() const;
    juce::String getStatusText() const;
    int getResyncCount() const noexcept          { return resyncCount; }
    /** Of those, how many were merged into the song in place (no reload of every plugin). */
    int getInPlaceResyncCount() const noexcept   { return inPlaceResyncs; }
    bool isInSync() const noexcept               { return lastHashMatched; }

    /** Playback (PAT/SONG, play/stop, position, which pattern plays) belongs to each PC:
        everyone listens to their own part. While you share your playback, everyone
        following your share hears exactly what you hear. While you follow someone
        else's share, these do nothing (only the person sharing controls playback). */
    void playSection (double start, double end);
    void clearSection();
    void setPlaying (bool shouldPlay, double startSeconds = 0.0);

    /** Moves the playhead. */
    void seek (double seconds);

    /** Pattern mode: which pattern plays. */
    void setPlayingPattern (const juce::String& patternSid);
    juce::String getPlayingPattern() const;

    /** Records every armed insert from this position (switches to SONG mode).
        False if nothing is armed, or while you follow someone's share. */
    bool startRecording (double startSeconds);

    //==============================================================================
    // Solo: what you listen to. Personal like playback; people following your share
    // hear your solo too. Ignored while you follow someone's share.
    /** Solo on/off for a channel or a mixer insert (track ID). False if ignored. */
    bool toggleSolo (const juce::String& trackID, bool isInsert);
    bool isSoloed (const juce::String& trackID) const;
    /** True if this track can't be heard on this PC right now because of a solo. */
    bool isSilencedBySolo (const juce::String& trackID) const;
    void clearSolo();

    // Metronome (personal) and count-in before recording
    void setMetronome (bool);
    bool isMetronomeOn() const noexcept            { return metronome; }
    void setCountInBars (int bars);
    int getCountInBars() const;

    //==============================================================================
    // Listening along (2.0): in a session everyone's playback is shared all the time, and
    // nobody is pulled into anyone else's. Joining someone is your choice: you then hear what
    // they play, in sync, and only they control it, until you leave.
    /** (Everyone shares in a session: nothing to start. Kept for older callers.) */
    juce::String startSharing()                    { return {}; }
    void stopSharing()                             {}
    /** Stops listening along (only for you; you're back to where you were). */
    void leaveShare();
    /** Listens along with this person (roster id). If they listen to someone else, you go
        straight to that person. Returns an error text, or "" if it worked. */
    juce::String joinShare (const juce::String& rosterID);
    /** Listens along with the last person you listened to again (if they're still here). */
    void joinShare();
    /** (Nobody is pulled in any more, so Focus has nothing left to do. Kept for older callers.) */
    void setFocus (bool)                           {}
    bool isFocus() const noexcept                  { return false; }

    /** True when there's someone to listen along with (in a session with others). */
    bool isShareRunning() const noexcept;
    /** In a session your playback is always shared: anyone may listen along. */
    bool isSharing() const noexcept                { return mode == Mode::hosting || mode == Mode::joined; }
    bool isFollowingShare() const noexcept         { return following; }
    bool canControlPlayback() const noexcept       { return ! following; }
    /** Who is sharing ("" if nobody), and their colour. */
    juce::String getShareOwnerName() const;
    juce::Colour getShareOwnerColour() const;

    /** While following a share in PAT mode: the person sharing plays a pattern that isn't
        the one you're looking at. The window asks whether to go there. */
    std::function<void (const juce::String& patternSid, const juce::String& ownerName)> onSharedPatternOffered;

    //==============================================================================
    // Tempo: part of the song, so in a session everyone else has to agree to a change.
    struct TempoQuestion
    {
        int id = 0;
        double bpm = 120.0, oldBpm = 120.0;
        juce::String fromName;
    };

    /** True when a tempo change needs the others' approval (someone else is connected). */
    bool tempoNeedsApproval() const;
    /** Changes the tempo (alone: right away; in a session: asks everyone else first).
        Tempo changes are not part of Ctrl+Z (undoing would skip the approval). */
    void requestTempo (double bpm);
    /** Your own request still waiting for answers (0 if none). */
    double getPendingTempo() const noexcept        { return pendingTempo; }
    /** Someone asks to change the tempo: answer with answerTempo (id, yes). */
    std::function<void (const TempoQuestion&)> onTempoQuestion;
    /** The question is over (decided, cancelled or expired): close it if it's still shown. */
    std::function<void (int id)> onTempoQuestionClosed;
    void answerTempo (int id, bool yes);
    /** How long the others have to answer (the self-test shortens it). */
    void setTempoAnswerTimeout (int ms)            { tempoAnswerTimeoutMs = juce::jmax (500, ms); }
    bool isRecording() const                     { return recorder != nullptr && recorder->isRecording(); }
    Recorder& getRecorder() noexcept             { return *recorder; }

    //==============================================================================
    // Song files (see ProjectFile.h)
    /** Saves this PC's copy of the song (in the background). includeAudio: put every
        audio file in it too, so it opens anywhere. asBackup: an automatic backup (with its
        audio, sharing it with the other backups in that folder, which is then tidied up:
        see Backups.h). */
    void saveProject (const juce::File&, bool includeAudio, std::function<void (project::SaveResult)> onDone,
                      bool asBackup = false, bool checkpoint = false, bool preserveBackups = false);
    /** Opens a song file (in the background). Only when you're alone or hosting:
        it replaces the song for everyone. onDone gets an error text, or "" if it worked. */
    enum class ProjectOpenMode { normal, safe };
    void openProject (const juce::File&, std::function<void (juce::String error)> onDone,
                      const juce::String& titleOverride = {}, ProjectOpenMode = ProjectOpenMode::normal);
    bool isProjectInSafeMode() const noexcept { return edit != nullptr && ! edit->shouldLoadPlugins(); }
    const juce::File& getSafeModeSource() const noexcept { return safeModeSource; }
    /** Starts a new song (the default one). Same rule as openProject. Returns an error or "". */
    juce::String newProject();
    /** Starts a new, empty song (no channels, no patterns) that `fill` builds before it
        replaces the current one (e.g. an imported FL Studio template). */
    juce::String newProject (std::function<void (te::Edit&)> fill, const juce::String& title = "Untitled");
    bool canReplaceSong() const noexcept           { return ! draftNeeded && ! savingDraft && (mode == Mode::offline || mode == Mode::hosting); }
    bool isBusyWithFile() const noexcept           { return fileJobsRunning > 0; }
    bool isBusyWithManualFile() const noexcept     { return fileJobsRunning > backupJobsRunning; }
    /** Why the song was last replaced: "own" (new/open here), "join", "newSong" (the host
        switched songs) or a resync reason. */
    juce::String getLastReplaceReason() const      { return lastReplaceReason; }
    juce::String getSongTitle() const;
    /** This PC's Tailscale address (100.64.x.x - 100.127.x.x), or "" if Tailscale isn't running. */
    static juce::String findTailscaleAddress();

    //==============================================================================
    // People and chat
    struct Person
    {
        juce::String id, name, viewing;     // viewing = sid of the pattern they're looking at
        juce::Colour colour;
        bool isHost = false, isMe = false, recording = false;
        bool focus = false, listening = false, sharing = false;   // (focus: always false since 2.0)
        juce::String listeningTo;            // whose playback they listen to ("" = their own)
        int listeners = 0;                   // how many listen to theirs
    };

    struct ChatLine
    {
        juce::String name, text, time;      // time like "12:31"
        juce::Colour colour;
        bool system = false;                // "Ana joined" etc.
    };

    /** Your name as the others see it. */
    void setUserName (const juce::String&);
    juce::String getUserName() const              { return peerName; }
    /** Tells the others which pattern you're looking at. */
    void setViewingPattern (const juce::String& patternSid);
    /** Everyone in the session (just you when offline), host first. */
    juce::Array<Person> getPeople() const;
    void sendChat (const juce::String& text);
    const juce::Array<ChatLine>& getChat() const noexcept   { return chat; }
    static juce::Colour personColour (int index);

    std::function<void()> onPeopleChanged;
    std::function<void()> onChatChanged;

    //==============================================================================
    // Other people's mouse pointers (2.1). Each PC says where its pointer is: a place
    // ("playlist", or "piano:<pattern sid>:<channel ID>" for one instrument in one pattern)
    // and a spot in song terms (beat + track, or beat + note), so it lands right whatever the
    // zoom and scroll. You only see the pointers of the people in the same place as you.
    struct Cursor
    {
        juce::String id, name;     // roster ID, their name
        juce::Colour colour;
        double x = 0.0, y = 0.0;   // playlist: beat, track (+ fraction); piano roll: beat, note (+ fraction)
    };

    /** Where your pointer is now; an empty place = not over anything shared (hidden).
        Sent at most 20 times a second, a change of place straight away. */
    void setMyCursor (const juce::String& place, double x, double y);
    /** The others' pointers in a place (yours isn't in it). Empty unless that's also where
        your own pointer was last (in the playlist you see the playlist's pointers, not the
        piano roll's, even with both on screen). */
    juce::Array<Cursor> getCursorsIn (const juce::String& place) const;
    /** Goes up by one whenever anyone's pointer moves (the views check it ~30 times a second). */
    int getCursorsVersion() const noexcept           { return cursorsVersion; }

    static juce::String playlistPlace()              { return "playlist"; }
    static juce::String pianoPlace (const juce::String& patternSid, const juce::String& channelID)
                                                     { return "piano:" + patternSid + ":" + channelID; }

    /** PAT / SONG mode (yours, like play/stop). */
    void setSongMode (bool shouldBeSong);
    bool isSongMode() const;
    PatternCompiler* getCompiler() const noexcept  { return compiler.get(); }
    /** Holds back recompiling while a clip is dragged on this PC (see PatternCompiler::setHeld).
        Counted: every hold(true) needs its hold(false). Survives a song switch. */
    void holdCompile (bool);

    /** This PC's shared audio files. Missing ones are fetched automatically. */
    AssetStore& getAssetStore() noexcept           { return assets; }
    void setAssetFolder (const juce::File& folder) { assets.setFolder (folder); }

    /** The file the song was last saved to or opened from (none = never saved). The audio
        it keeps in its project folder is never cleaned up. Set by the main window. */
    void setSongFile (const juce::File& f)         { songFile = f; }
    /** The song is about to be closed (new / open / template / join / quit): the audio files
        that came into this PC's cache while it was open and that its saved project doesn't
        keep (recorded, imported, received - never saved) are deleted once it is gone,
        unless the next song uses them. */
    void forgetUnsavedAudio();
    /** What forgetUnsavedAudio() would delete right now (for tests and the log). */
    juce::StringArray getUnsavedAudio() const;

    /** Caps how fast each link uploads audio files (bytes per second, 0 = no limit).
        The self-test uses it to imitate a home internet upload. */
    void setUploadLimit (int bytesPerSecond)       { uploadLimit = juce::jmax (0, bytesPerSecond); }
    int getUploadLimit() const noexcept            { return uploadLimit; }

    /** Messages sent by this PC so far (all links): bytes before compression and bytes sent. */
    struct Traffic { juce::int64 raw = 0, sent = 0; };
    Traffic getMessageTraffic() const;
    /** Last session RTT in ms, slowest measured link on the host. -1 if unavailable. */
    int getRoundTripMs() const;
    void logMessage (const juce::String& s)        { log (s); }
    MixerRouter* getRouter() const noexcept        { return router.get(); }

    /** Disconnects every callback (the window calls it before it goes away). */
    void clearCallbacks()
    {
        onEditAboutToBeReplaced = onEditReplaced = onRemoteChange = onTransportChanged = onStatusChanged = nullptr;
        onPeopleChanged = onChatChanged = onRemoteModelChange = nullptr;
        onLog = nullptr;
        onSharedPatternOffered = nullptr;
        onTempoQuestion = nullptr;
        onTempoQuestionClosed = nullptr;
    }

    std::function<void()> onEditAboutToBeReplaced;
    std::function<void()> onEditReplaced;
    std::function<void()> onRemoteChange, onRemoteModelChange;
    std::function<void()> onTransportChanged;
    std::function<void()> onStatusChanged;
    std::function<void (const juce::String&)> onLog;

    juce::String peerName = juce::SystemStats::getComputerName();

    static constexpr int protocolVersion = 15;  // 9 (1.2): 200 playlist tracks instead of 16
                                                // 10 (1.12.2): changes carry the song's number; fresh copies merge in place
                                                // 11 (2.0): everyone's playback is shared; listening along is each person's choice
                                                // 12 (2.3): five new built-in effects an older version can't load
                                                // 13 (2.4): the Track delay effect and the Sampler's glide
                                                // 14 (2.7): session identity, comps and shared renders
                                                // 15: clip mute, gain points and word FX
    int hostPort() const noexcept { return endpointPort; }
    // Close the other end. A local disconnect suppresses JUCE's queued
    // connectionLost callback and does not simulate a network failure.
    void interruptPeerForTest (const Session& guest)
    {
        const juce::ScopedLock lock (clients.getLock());
        for (auto* c : clients)
            if (! c->dead && c->peerIndex == guest.getPeerIndex())
            {
                c->dead = true;
                c->disconnect();
                handleConnectionLost (*c);
                return;
            }
    }
    bool isReconnecting() const noexcept { return retrying || draftNeeded || savingDraft; }
    bool needsDraftSave() const { return draftFailed; }
    juce::File lastDraft() const { return recentDraft; }
    bool canResumeListen (const juce::String& id) const { return previousListener.isNotEmpty() && previousListener == id; }
    // What an interrupted link would have to keep as a local draft, in the same
    // terms handleConnectionLost uses. Empty when nothing is pending, which is
    // when the session rejoins by itself.
    juce::String describePendingLocalChanges() const
    {
        if (localSeq != acknowledged) return "changes not acknowledged yet";
        if (pendingOps.getNumChildren() != 0) return "changes still queued";
        if (isRecording()) return "a take being recorded";
        if (recorder != nullptr && recorder->isBusy()) return "the recorder finishing a take";
        return {};
    }

    static constexpr juce::uint32 magicNumber = 0x53594e43; // "SYNC"
    static constexpr juce::int64 idRangePerPeer = 1000000000; // keeps new IDs from clashing

    //==============================================================================
    // Called by PeerConnection (message thread)
    void handleConnectionMade (PeerConnection&);
    void handleConnectionLost (PeerConnection&);
    void handleMessage (PeerConnection&, const juce::ValueTree&);

private:
    class Server;

    te::Engine& engine;
    AssetStore assets;
    juce::File songFile;
    juce::StringArray audioToForget;   // set when the song is being closed
    bool songClosing = false;
    int openedSongs = 0;
    void forgetAudioNow (te::Edit* nextSong);
    std::unique_ptr<Recorder> recorder;
    juce::ValueTree deferredSnapshot;   // a fresh copy that arrived while recording
    std::atomic<int> uploadLimit { 0 };
    std::unique_ptr<te::Edit> edit;
    std::unique_ptr<EditSync> editSync;
    std::unique_ptr<PatternCompiler> compiler;

    struct RemoteCursor { juce::String place; double x = 0.0, y = 0.0; };
    std::map<juce::String, RemoteCursor> cursors;   // roster ID -> where their pointer is
    int cursorsVersion = 0;
    RemoteCursor myCursor, myCursorSent;
    juce::String myLastPlace;   // the last shared place your pointer was in: you see the others there
    double myCursorSentMs = 0.0;
    struct CursorTimer : juce::Timer
    {
        std::function<void()> callback;
        void timerCallback() override   { stopTimer(); callback(); }
    } cursorTimer;
    void sendMyCursor();
    void storeCursor (const juce::String& id, const juce::ValueTree& msg);
    /** Forgets the pointers of people who left; tells newcomers where yours is. */
    void rosterChangedForCursors();
    int compileHolds = 0;
    std::unique_ptr<MixerRouter> router;
    std::unique_ptr<Server> server;
    juce::OwnedArray<PeerConnection, juce::CriticalSection> clients;   // host side (added from the server thread)
    std::shared_ptr<PeerConnection> hostLink;     // joining side
    Mode mode = Mode::offline;
    int peerIndex = 0;
    int nextPeerIndex = 1;
    juce::String sessionID, endpoint;
    int endpointPort = 0, retryAt = 0, attempts = 0, handshakeDeadline = 0;
    bool retrying = false, draftNeeded = false, localChanges = false, resumePlayback = false;
    int acknowledged = 0;
    uint64_t disconnectedSequence = 0;
    std::map<juce::String, juce::String> disconnectedPresets;
    juce::String previousListener;
    bool savingDraft = false, draftFailed = false;
    juce::File recentDraft;
    void retryConnection();
    void keepDraft();
    int localSeq = 0;
    int hashMismatchCount = 0;
    int resyncCount = 0;
    int songNumber = 0;          // which song changes belong to (the host counts up on every new song)
    int inPlaceResyncs = 0;      // fresh copies merged without reloading the song
    bool lastHashMatched = true;
    juce::uint32 lastResyncRequestTime = 0;
    juce::ValueTree pendingOps { ids::MSG };
    int tick = 0;
    int lastXRuns = -1;   // the sound card's dropouts so far (each new one is logged, 2.6)
    std::map<juce::String, int> assetAskRound;   // host: whose turn it is to be asked for each missing file
    std::map<juce::String, juce::uint32> lastAssetRequest;
    juce::uint32 lastAssetCheck = 0;   // when checkAssets last ran (to notice a busy window)
    std::map<juce::String, juce::Array<int>> assetWantedBy;   // host: links waiting for a file it doesn't have yet

    // People and chat
    juce::ValueTree roster;              // PERSON children: built by the host, sent to everyone
    juce::String myRosterID { "0" };
    juce::String viewingPattern;
    bool presenceRecording = false;
    int nextColourIndex = 1;             // 0 is the host's
    juce::Array<ChatLine> chat;

    void sendPresence (const juce::String& shareNote = {}, const juce::String& noteTarget = {});
    void rebuildRoster();                // host

    // Playback of this PC (kept while the song object is replaced, restored after a share)
    struct LocalPlayback
    {
        bool songMode = false, playing = false;
        juce::String pattern;
        double position = 0.0;
    };

    LocalPlayback captureLocalPlayback() const;
    void restoreLocalPlayback (const LocalPlayback&, bool resumePlaying);

    // Solo and metronome (this PC's)
    MixerRouter::Solo mySolo, sharedSolo;   // sharedSolo: the solo of the share you follow
    bool metronome = false;
    void applySolo();

    // Sharing (see startSharing). The host decides who shares; everyone learns it from the roster.
    juce::String shareOwner;             // roster id of the person this PC listens along with ("" = nobody)
    juce::String lastFollowed;           // the last one (for joinShare())
    bool following = false, focus = false;
    LocalPlayback beforeShare;           // what this PC was doing before it followed the share
    juce::StringArray shareListenersSeen;   // owner: who already got the current playback
    juce::String lastOfferedPattern;
    void resetSessionOnlyState();        // leaving a session: own playback back, no questions open
    void followShare (bool manual);
    void unfollowShare (const juce::String& note);
    void sendShareToNewListeners();
    void handleShareNote (const juce::String& name, const juce::String& note, const juce::String& targetID);   // host
    /** The roster changed: the person this PC listens to may have left, or now listens to someone else. */
    void checkFollowedPerson();
    juce::String nameOf (const juce::String& rosterID) const;

    // Tempo approval (the host runs the vote)
    struct TempoVote
    {
        int id = 0;
        double bpm = 120.0, oldBpm = 120.0;
        juce::String fromID, fromName;
        juce::StringArray waiting;      // roster ids that haven't answered yet
        juce::uint32 deadline = 0;
    };

    TempoVote tempoVote;                 // host: the running vote (id 0 = none)
    int nextTempoID = 1;
    int tempoAnswerTimeoutMs = 30000;
    double pendingTempo = 0.0;           // my own request, waiting
    juce::Array<int> openTempoQuestions; // questions shown on this PC
    void applyTempo (double bpm);
    void startTempoVote (const juce::String& fromID, const juce::String& fromName, double bpm);   // host
    void handleTempoAnswer (int id, const juce::String& fromID, bool yes);                         // host
    void finishTempoVote (const juce::String& result, const juce::String& chatText);               // host
    void showTempoQuestion (const juce::ValueTree& msg);
    void closeTempoQuestion (int id, const juce::String& requesterID, double bpm);
    void checkTempoVote();               // host: answers / timeout / people who left
    void addChatLine (const ChatLine&);
    void broadcastSystemChat (const juce::String& text);   // host
    juce::Colour myColour() const;

    void installEdit (std::unique_ptr<te::Edit>, bool assignSyncIDs = false, bool keepPluginHistory = false);
    void attachSync();
    void sendLocalOp (const juce::ValueTree& op);
    void flushOutgoing();
    void broadcast (const juce::ValueTree& msg, PeerConnection* except);
    /** Applies the changes in an "ops" message; returns the ones that applied (to relay). */
    juce::ValueTree applyOps (const juce::ValueTree& msg, PeerConnection* from);
    void applyTransport (const juce::ValueTree& msg);
    /** Sends this PC's playback to the people following its share (only while sharing).
        to: one person's roster id, or "" for everyone. */
    void sendTransport (bool patternOnly, const juce::String& recordingBy = {}, const juce::String& to = {});
    void sendSnapshotTo (PeerConnection&, const juce::String& reason, const juce::ValueTree& premade = {});
    juce::String replaceSong (std::unique_ptr<te::Edit>, const juce::String& announcement);
    juce::File safeModeSource;
    // Owned by one edit generation, accessed only by the single file worker after handoff.
    std::shared_ptr<project::RetainedPluginStates> pluginStateHistory;
    juce::ThreadPool fileJobs { 1 };
    std::atomic<int> fileJobsRunning { 0 };
    int backupJobsRunning = 0;  // queued and completed on the message thread
    juce::String lastReplaceReason { "own" };
    void loadSnapshot (const juce::ValueTree& msg);
    void log (const juce::String&);
    void statusChanged();
    void checkAssets();
    void handleAssetAdded (const juce::String& hash);
    void handleAssetMessage (PeerConnection&, const juce::ValueTree&);
    PeerConnection* findLink (int tag) const;
    juce::String assetName (const juce::String& hash) const;
    void timerCallback() override;

    JUCE_DECLARE_WEAK_REFERENCEABLE (Session)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Session)
};

} // namespace collab
