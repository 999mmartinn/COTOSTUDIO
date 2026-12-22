#pragma once

#include "EditorState.h"
#include "ChannelRack.h"
#include "PianoRoll.h"
#include "Playlist.h"
#include "Mixer.h"
#include "AutomationEditor.h"
#include "Browser.h"
#include "SoundBrowser.h"
#include "Exporter.h"
#include "Look.h"
#include "Theme.h"
#include "Chrome.h"

//==============================================================================
#if JUCE_LINUX
namespace pluginscan { class Scanner; }
#endif

class MainComponent  : public juce::Component,
                       public juce::DragAndDropContainer,
                       private juce::Timer,
                       private juce::ValueTree::Listener,
                       private juce::AsyncUpdater
{
public:
    explicit MainComponent (te::Engine&);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    /** The window's close button: asks to save changes first. */
    void requestQuit();
    void showRecovery();

    /** Your settings (in the data folder). */
    juce::PropertiesFile& getSettings()        { return *userSettings; }

private:
    te::Engine& engine;
    struct SimulatedMic;                          // developer option --simulate-mic
    std::unique_ptr<SimulatedMic> simulatedMic;   // declared first: outlives the session
    collab::Session session { engine };
    EditorState state { session };
    std::unique_ptr<juce::InterProcessLock> assetFolderLock;   // which copy on this PC we are
    std::unique_ptr<juce::PropertiesFile> userSettings;   // in the data folder's Settings
    juce::PropertiesFile* settings() const     { return userSettings.get(); }
    juce::TooltipWindow tooltipWindow { this, 700 };   // shows the help text on buttons and knobs
    juce::ValueTree watchedState;

    // Song files (File menu)
    MenuButton fileButton { "File" };
    juce::File currentFile;                    // where Save writes ("" = never saved)
    juce::int64 savedHash = 0, lastAutosaveHash = 0;
    bool songChanged = false, dirty = false, expectingOwnSong = false;
    int ticksSinceHashCheck = 0, ticksSinceAutosave = 0;
    juce::RecentlyOpenedFilesList recentFiles;
    std::unique_ptr<juce::FileChooser> fileChooser;

    void showFileMenu();
    void chooseDataFolder();
    void newSong();
    void newEmptySong();
    void newSongFromTemplate (const juce::File&);
    void saveAsTemplate();
    void importFlTemplate();
    juce::File defaultTemplate() const;
    void openSong (bool safeMode = false);
    void openSongFile (const juce::File&, bool safeMode = false);
    void saveSong (bool saveAs, std::function<void (bool saved)> then = {});
    void writeSong (const juce::File&, std::function<void (bool saved)> then);
    void askToSaveChanges (std::function<void()> proceed);
    /** An automatic backup (see Backups.h) if the song changed since the last one (or was saved).
        byHand: "Back up now" (tells you either way). */
    void autosave (bool byHand = false);
    /** File > "Backups...": every backup, to open one. */
    void showBackups();
    int backupMinutes = 2;                     // 0 = off (Settings > Automatic backups)
    void updateRecoveryProject();
    void checkpoint();
    juce::File checkpointFolder() const;
    juce::int64 lastCheckpointHash = 0;
    uint64_t lastCheckpointPluginSequence = 0, lastAutosavePluginSequence = 0;
    double lastCheckpointAttempt = 0;
    unsigned int recoveryGeneration = 0;
    int ticksSinceCheckpoint = 0;
    juce::Time songStartedAt;
    /** Browser > Audio > "Delete unused takes...": takes with no clip, out of the song and off this PC (asks first). */
    void deleteUnusedTakes();
    void updateTitle();
    juce::int64 currentHash() const;
    static juce::File songsFolder();
    juce::File autosaveFolder() const;

    // Top bar: logo, session badge (Host / Join), counter, settings
    class Logo;
    std::unique_ptr<Logo> logo;
    SessionPill sessionPill { session };
    std::unique_ptr<juce::FocusChangeListener> focusTracker { theme::watchFocus (*this) };
    void showSessionPanel();
    LcdDisplay lcd { state };
    juce::TextButton settingsButton;
    void showSettingsMenu();
    void showAbout();

    static constexpr int topBarHeight = 58;
    juce::Array<int> topBarSeparators;   // x of the thin lines between groups (set in resized)

    // Status bar and all messages
    StatusBar statusBar { engine, session };
    juce::String templateLyricsKey;
    std::unique_ptr<class PrivateLyrics> lyrics;
    void toggleLyrics();
    void showPluginPerformance();
    std::unique_ptr<juce::DocumentWindow> logWindow;
    std::unique_ptr<juce::DialogWindow> audioSettingsDialog;
    void showLog();

    // Transport / pattern bar
    juce::TextButton patModeButton { "PAT" }, songModeButton { "SONG" };

    // Sharing playback ("listen together") and Focus
    juce::TextButton shareButton { "Share" }, focusButton { "Focus" };
    juce::Component::SafePointer<juce::AlertWindow> patternOffer;    // "go to the shared pattern?"
    void showPatternOffer (const juce::String& patternSid, const juce::String& ownerName);

    // Tempo changes asked of everyone
    std::map<int, juce::Component::SafePointer<juce::AlertWindow>> tempoQuestions;
    int tempoAskCountdown = 0;    // timer ticks until a changed BPM is sent as a request
    void showTempoQuestion (const collab::Session::TempoQuestion&);
    void closeTempoQuestion (int id);
    void refreshTempo();
    MenuButton recordButton;
    MenuButton clickButton { "Click" };    // metronome (right-click: count-in)
    bool lastRecording = false;
    void showRecordSetupMenu();
    void showRecordOptionsMenu (juce::Component* target);
    void setPunchFromStartMarker (int bars);
    void savePunchSettings();
    juce::String lastRecordChoices;   // which input feeds which insert, as last saved

    // Export (File > Export audio..., Ctrl+R)
    Exporter exporter { engine, session.getAssetStore() };
    juce::Component::SafePointer<juce::AlertWindow> exportWindow;
    double exportProgress = 0.0;
    void showExportDialog();
    void startExport (const Exporter::Options&);
    void exportFinished (const Exporter::Result&);
    juce::File exportsFolder() const;
    void timerCallback() override;
    juce::TextButton playButton, newPatternButton, patternMenuButton, undoButton, redoButton;
    juce::Slider tempoSlider { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    // In the counter, next to the tempo: the time signature (menu) and tap tempo.
    juce::TextButton timeSigButton, tapButton { "TAP" };
    juce::Array<double> tapTimes;   // ms of the recent taps
    void showTimeSignatureMenu();
    void tapTempo();
    juce::ComboBox patternBox, lengthBox;

    // Your own folders of sounds (far left; local only) and what plays them while you browse.
    SamplePreviewer previewer { engine };
    SoundBrowser sounds { previewer };
    juce::TextButton soundsButton { "Sounds" };
    // FL-style window buttons (top bar): playlist, channel rack, piano roll, mixer.
    juce::TextButton playlistWindowButton, rackWindowButton, pianoWindowButton, mixerWindowButton;
    bool rackOverPianoRoll = false;   // the rack shown above the full-screen piano roll (this PC)
    void toggleRack();
    void updateWindowButtons();
    bool soundsVisible = true;
    void setSoundsVisible (bool);

    Browser browser { state };
    // Prisma's rail: the side panels on top, the editors and settings at the bottom.
    juce::TextButton patternsRailButton, audioRailButton, sessionRailButton;
    static constexpr int railWidth = 64;
    void openSidePanel (int browserTab);     // -1 = the sounds; again = closes it
    void layoutRail (juce::Rectangle<int>);
    void updateRail();
    /** One side panel at a time in Prisma (both can be open in the other themes). */
    bool browserShown() const   { return browserVisible && ! (theme::isPrisma() && soundsVisible); }
    juce::TextButton showBrowserButton { ">" };
    bool browserVisible = true;
    void setBrowserVisible (bool);
    Playlist playlist { state };
    ChannelRack rack { engine, state };
    PianoRoll pianoRoll { state };
    Mixer mixer { engine, state };

    // The mixer, piano roll and channel rack each go in one of three places: in the main
    // window (docked), floating over it (like FL: moved and sized freely, always above the
    // playlist), or in a window of their own (e.g. a second monitor). Out of the main
    // window, their place there shows a note.
    enum class Panel { mixer = 0, pianoRoll, rack };
    enum class Placement { docked = 0, floating, window };
    static constexpr int numPanels = 3;
    class PanelWindow;
    class PanelPlaceholder;
    class FloatingPanel;
    std::unique_ptr<PanelWindow> panelWindows[numPanels];
    std::unique_ptr<FloatingPanel> floaters[numPanels];
    std::unique_ptr<PanelPlaceholder> placeholders[numPanels];
    juce::Rectangle<int> floatArea;              // where floating panels can go (below the top bar)
    juce::Component& panelComponent (Panel);
    juce::String panelName (Panel) const;
    static juce::String panelKey (Panel);
    Placement getPlacement (Panel p) const;
    bool isDetached (Panel p) const              { return panelWindows[(int) p] != nullptr; }
    bool isFloating (Panel p) const              { return floaters[(int) p] != nullptr; }
    bool isFloatShown (Panel p) const;
    bool isDocked (Panel p) const                { return ! isDetached (p) && ! isFloating (p); }
    void setPanelPlacement (Panel, Placement);
    void setPanelDetached (Panel p, bool detached)   { setPanelPlacement (p, detached ? Placement::window : Placement::docked); }
    void showPlacementMenu (Panel);
    void setFloatShown (Panel, bool);
    void toggleFloat (Panel);
    void toggleInstrumentWindow();
    void showPanel (Panel);
    void togglePanelFullScreen (Panel);
    /** The piano roll full screen, wherever it lives (docked, floating or its own window). */
    void showPianoRollFullScreen();
    void showActions (bool sectionsOnly = false);
    void rememberView();
    void goBack();
    void showMixer()                             { showPanel (Panel::mixer); }

    // Full screen inside the main window: the playlist or the piano roll fills the body.
    enum class Maximised { none, playlist, pianoRoll };
    Maximised maximised = Maximised::none;
    void setMaximised (Maximised);
    void updateFullScreenButtons();
    struct Navigation
    {
        juce::String pattern, channel, insert, audioChannel, audioClip;
        Playlist::View view;
        int tab;
        Maximised size;
        double beat;
        juce::Component::SafePointer<juce::Component> focus;
    };
    std::vector<Navigation> history;
    std::map<juce::String, double> sectionEnds;

    juce::String lastSoundsState;
    int ticksSinceSoundsSave = 0;
    void saveSoundsState();
    AutomationEditor automationEditor { state };
    void createAutomation (const juce::String& pluginID, const juce::String& paramID);
    juce::TabbedComponent bottomTabs { juce::TabbedButtonBar::TabsAtTop };   // Piano roll (F7) / Mixer (F9)
    struct TabWatcher  : juce::ChangeListener
    {
        std::function<void()> onChange;
        void changeListenerCallback (juce::ChangeBroadcaster*) override   { if (onChange) onChange(); }
    } tabWatcher;   // (lights the window buttons when the tab changes)
    class Dock;
    std::unique_ptr<Dock> dock;   // the panel around the tabs
    juce::TextEditor logView;     // every message (shown in its own window from the status bar)

    // Playlist / rack / piano roll, with draggable dividers between them.
    juce::StretchableLayoutManager panelLayout;
    juce::StretchableLayoutResizerBar divider1 { &panelLayout, 1, false }, divider2 { &panelLayout, 3, false };
    // The same without the rack (it has its own window): playlist, divider, the rack's note, dock.
    juce::StretchableLayoutManager panelLayoutNoRack;
    juce::StretchableLayoutResizerBar dividerNoRack { &panelLayoutNoRack, 1, false };
    // And with the rack floating: playlist, divider, dock.
    juce::StretchableLayoutManager panelLayoutRackFloating;
    juce::StretchableLayoutResizerBar dividerRackFloating { &panelLayoutRackFloating, 1, false };

    void appendLog (const juce::String&);
    void watchEdit();
    void unwatchEdit();
    void refresh (bool allowClipChanges = false);
    void refreshPatternControls();
    void selectPattern (const juce::String& sid);
    void showPatternMenu();
    void showPluginScanner();
   #if JUCE_LINUX
    pluginscan::Scanner& getPluginScanner();
    std::unique_ptr<pluginscan::Scanner> pluginScanner;
    std::unique_ptr<juce::DialogWindow> pluginScannerDialog;
   #endif
    void showAudioSettings();
    void undo (bool redo);

    // Redraws every panel - at most about 60 times a second. A burst of changes (dragging, a
    // friend dragging, a song arriving) used to redo every panel for each change.
    void handleAsyncUpdate() override;
    double lastRefreshMs = -1.0e9;
    static constexpr double minRefreshGapMs = 16.0;

    struct RefreshLater  : juce::Timer
    {
        std::function<void()> callback;
        void timerCallback() override   { stopTimer(); if (callback) callback(); }
    } refreshLater;   // (last: stops before anything it refreshes goes)

    // The song changed: redraw (once per message-loop turn). Changes that are only this PC's
    // playback - the playhead, the clips built for playing, automation moving knobs - don't
    // count: the engine writes them many times a second while a song plays, and redrawing
    // every panel for each froze big songs (the sound kept going, the window didn't).
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override;
    void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child) override         { songNodeChanged (parent, child); }
    void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int) override  { songNodeChanged (parent, child); }
    void valueTreeChildOrderChanged (juce::ValueTree& parent, int, int) override;
    void songNodeChanged (juce::ValueTree& parent, juce::ValueTree& child);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
