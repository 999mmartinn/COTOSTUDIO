#include "CompPanel.h"
#include "VocalPanel.h"
#include "Playlist.h"
#include "Sections.h"
#include "FileDialogs.h"
#include "AudioTools.h"
#include "FileImport.h"
#include "RemoteCursors.h"
#include <optional>

using namespace song;

static juce::Colour patternColour (const juce::ValueTree& pattern)
{
    auto c = pattern[ids::colour].toString();
    return c.isNotEmpty() ? juce::Colour::fromString (c) : theme::colours::mint;
}

/** Colours offered for patterns and playlist tracks (FL-style palette in our look). */
struct NamedColour { juce::Colour colour; const char* name; };

static const NamedColour palette[] =
{
    { theme::colours::red,    NEEDS_TRANS ("Red") },
    { theme::colours::orange, NEEDS_TRANS ("Orange") },
    { theme::colours::amber,  NEEDS_TRANS ("Yellow") },
    { theme::colours::mint,   NEEDS_TRANS ("Green") },
    { theme::colours::teal,   NEEDS_TRANS ("Teal") },
    { theme::colours::sky,    NEEDS_TRANS ("Blue") },
    { theme::colours::violet, NEEDS_TRANS ("Violet") },
    { theme::colours::lilac,  NEEDS_TRANS ("Lilac") },
    { theme::colours::pink,   NEEDS_TRANS ("Pink") },
    { juce::Colour (0xff8a8f98), NEEDS_TRANS ("Grey") },
};

/** A colour submenu: items firstID + index; noneID = "no colour / default". */
static juce::PopupMenu colourMenu (int firstID, int noneID, const juce::String& noneText, juce::Colour current)
{
    juce::PopupMenu m;

    for (int i = 0; i < (int) std::size (palette); ++i)
        m.addColouredItem (firstID + i, juce::String::fromUTF8 ("\xe2\x96\xa0  ") + TRANS (palette[i].name), palette[i].colour,
                           true, current.withAlpha (1.0f) == palette[i].colour.withAlpha (1.0f));

    m.addSeparator();
    m.addItem (noneID, noneText, true, current.isTransparent());
    return m;
}

static void routeTakeAndTell (EditorState&, const juce::ValueTree& clip);

/** "Move to" (2.3.1): the playlist tracks as a menu (item IDs firstID + track), up to a
    little past the last one in use; the clip's own track is ticked. */
static juce::PopupMenu moveToMenu (te::Edit& edit, int currentLane, int firstID)
{
    int last = currentLane;

    for (auto& c : getClips (edit))
        last = juce::jmax (last, (int) c[ids::lane]);

    for (int lane = numLanes - 1; lane > last; --lane)
        if (getLaneName (edit, lane).isNotEmpty())
        {
            last = lane;
            break;
        }

    last = juce::jlimit (0, numLanes - 1, last + 2);
    juce::PopupMenu m;

    for (int lane = 0; lane <= last; ++lane)
    {
        const auto name = getLaneName (edit, lane);
        m.addItem (firstID + lane, juce::String (lane + 1) + "  " + (name.isNotEmpty() ? name : TRANS ("Track") + " " + juce::String (lane + 1)),
                   true, lane == currentLane);
    }

    return m;
}

/** Puts a clip on another playlist track without moving it in time (a take then plays
    through that track's insert, as when dragged there). Part of the caller's undo step. */
static void moveClipToLane (EditorState& state, juce::ValueTree clip, int lane)
{
    auto* edit = state.getEdit();

    if (edit == nullptr || ! clip.isValid() || ! juce::isPositiveAndBelow (lane, numLanes) || (int) clip[ids::lane] == lane)
        return;

    clip.setProperty (ids::lane, lane, &edit->getUndoManager());

    if (isAudioClip (clip))
        routeTakeAndTell (state, clip);
}

/** Strip silence (2.4, as in Pro Tools): the quiet parts of a take are cut out, leaving a
    clip for each part with sound, exactly where it was. One undo step. */
static void stripSilence (EditorState& state, juce::ValueTree clip)
{
    auto* edit = state.getEdit();

    if (edit == nullptr || ! isAudioClip (clip))
        return;

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (state.session.getAssetStore().getFile (clip[ids::asset].toString())));

    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
    {
        state.session.logMessage (TRANS ("Strip silence: this clip's sound isn't on this PC yet"));
        return;
    }

    const double rate = reader->sampleRate, speed = getClipSpeed (clip);
    const double offset = clip[ids::offset], duration = clip[ids::duration];
    const auto first = juce::jlimit ((juce::int64) 0, reader->lengthInSamples, (juce::int64) (offset * rate));
    const auto count = juce::jmin (reader->lengthInSamples - first, (juce::int64) std::ceil (duration * speed * rate));

    // The loudest sample of every hundredth of a second of what the clip plays.
    const int window = juce::jmax (1, juce::roundToInt (rate * 0.01));
    juce::AudioBuffer<float> buffer ((int) juce::jmin ((unsigned int) 2, reader->numChannels), window * 512);
    std::vector<float> peaks;
    float loudest = 0.0f;

    for (juce::int64 pos = 0; pos < count; pos += buffer.getNumSamples())
    {
        const int n = (int) juce::jmin ((juce::int64) buffer.getNumSamples(), count - pos);
        reader->read (&buffer, 0, n, first + pos, true, true);

        for (int from = 0; from < n; from += window)
        {
            float peak = 0.0f;

            for (int c = 0; c < buffer.getNumChannels(); ++c)
                peak = juce::jmax (peak, buffer.getMagnitude (c, from, juce::jmin (window, n - from)));

            peaks.push_back (peak);
            loudest = juce::jmax (loudest, peak);
        }
    }

    const auto regions = audiotools::findSoundRegions (peaks, window / rate, audiotools::silenceThresholdDb (loudest));

    if (loudest < 1.0e-5f || regions.empty())
    {
        state.session.logMessage (TRANS ("Strip silence: this clip is silent"));
        return;
    }

    if (regions.size() == 1 && regions.front().getStart() / speed <= 0.002 && regions.front().getEnd() / speed >= duration - 0.002)
    {
        state.session.logMessage (TRANS ("Strip silence: no quiet part long enough to cut out"));
        return;
    }

    // Cut at every start and end of a part with sound (seconds along the clip), dropping
    // the quiet pieces in between.
    state.beginAction();
    const double startSeconds = beatsToSeconds (*edit, clip[ids::start]);
    auto piece = clip;
    bool quiet = true;   // the piece in hand: before the first part with sound
    int kept = 0;

    for (auto& region : regions)
        for (double cut : { region.getStart() / speed, region.getEnd() / speed })
        {
            if (cut >= duration - 0.002)
                break;   // (sound up to the clip's end: nothing after it)

            if (cut > 0.002)
            {
                auto right = splitClip (*edit, piece, secondsToBeats (*edit, startSeconds + cut));

                if (! right.isValid())
                    continue;

                if (quiet)  removeClip (*edit, piece);
                else        ++kept;

                piece = right;
            }

            quiet = ! quiet;
        }

    if (quiet)  removeClip (*edit, piece);
    else        ++kept;

    state.session.logMessage (TRANS ("Strip silence: {N} part(s) with sound kept (Ctrl+Z undoes it)").replace ("{N}", juce::String (kept)));
}

static void askForText (const juce::String& title, const juce::String& message, const juce::String& initial,
                        std::function<void (juce::String)> onOK)
{
    auto* w = new juce::AlertWindow (title, message, juce::MessageBoxIconType::NoIcon, filedialogs::owner ());
    w->addTextEditor ("text", initial);
    w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([w, onOK] (int result)
    {
        if (result == 1)
            onOK (w->getTextEditorContents ("text").trim());
    }), true);
}

/** A take was put on a playlist track that sends takes to an insert: route it there, and say so. */
static void routeTakeAndTell (EditorState& state, const juce::ValueTree& clip)
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    const auto channelBefore = clip[ids::ch].toString();

    if (! routeTakeToLane (*edit, clip))
        return;

    if (clip[ids::ch].toString() != channelBefore)
        if (auto* channel = findChannel (*edit, clip[ids::ch].toString()))
            state.session.logMessage (TRANS ("{TAKE} is used by other clips too: this one now has its own channel, the others keep their insert")
                                        .replace ("{TAKE}", channel->getName()));

    if (auto* channel = findChannel (*edit, clip[ids::ch].toString()))
    {
        auto* insert = resolveRoute (*edit, *channel);
        state.session.logMessage (TRANS ("{TAKE} now plays through {INSERT} (the track it is on)")
                                    .replace ("{TAKE}", channel->getName())
                                    .replace ("{INSERT}", insert != nullptr ? insert->getName() : TRANS ("Master")));
    }
}

//==============================================================================
class Playlist::ScrollViewport  : public juce::Viewport
{
public:
    std::function<void (bool horizontal, bool vertical)> onScroll;

    void visibleAreaChanged (const juce::Rectangle<int>& area) override
    {
        const auto previous = lastArea;
        lastArea = area;
        if (onScroll)
            onScroll (previous.getX() != area.getX() || previous.getWidth() != area.getWidth(),
                      previous.getY() != area.getY() || previous.getHeight() != area.getHeight());
    }

    /** In smooth mode a mouse wheel's notches glide instead of jumping (trackpads already
        scroll smoothly and are left alone). Same distances and directions as JUCE's own. */
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        const bool canX = canScrollHorizontally(), canY = canScrollVertically();

        if (Playlist::follow != Playlist::Follow::smooth || w.isSmooth || w.isInertial || ! (canX || canY))
        {
            gliding = false;
            juce::Viewport::mouseWheelMove (e, w);
            return;
        }

        auto step = [] (float d)
        {
            if (d == 0.0f)
                return 0.0f;
            d *= 14.0f * 16.0f;
            return d < 0.0f ? juce::jmin (d, -1.0f) : juce::jmax (d, 1.0f);
        };

        const float dx = step (w.deltaX), dy = step (w.deltaY);

        if (! gliding)
            glideTarget = glidePos = getViewPosition().toFloat();

        if (dx != 0.0f && dy != 0.0f && canX && canY)                    glideTarget -= { dx, dy };
        else if (canX && (dx != 0.0f || e.mods.isShiftDown() || ! canY)) glideTarget.x -= dx != 0.0f ? dx : dy;
        else if (canY && dy != 0.0f)                                      glideTarget.y -= dy;
        else return;

        if (auto* content = getViewedComponent())
            glideTarget = { juce::jlimit (0.0f, (float) juce::jmax (0, content->getWidth() - getViewWidth()), glideTarget.x),
                            juce::jlimit (0.0f, (float) juce::jmax (0, content->getHeight() - getViewHeight()), glideTarget.y) };

        gliding = true;
    }

    /** One frame of a wheel glide: a third of the way there each frame (about 0.1 s in all). */
    void stepGlide()
    {
        if (! gliding)
            return;

        if (getViewPosition() != glidePos.roundToInt())   // moved meanwhile (scroll bar, the playhead): let it be
        {
            gliding = false;
            return;
        }

        glidePos += (glideTarget - glidePos) * 0.35f;

        if (glidePos.getDistanceFrom (glideTarget) < 0.5f)
        {
            glidePos = glideTarget;
            gliding = false;
        }

        setViewPosition (glidePos.roundToInt());
    }

private:
    juce::Rectangle<int> lastArea;
    juce::Point<float> glidePos, glideTarget;
    bool gliding = false;
};

/** What Ctrl+C / Ctrl+X in the playlist kept: copies of the clips and where the group started. */
namespace
{
    struct PlaylistClipboard
    {
        std::vector<juce::ValueTree> clips;
        double start = 0.0;
        int lane = 0;
    };

    PlaylistClipboard playlistClipboard;
}

//==============================================================================
class Playlist::Lanes  : public juce::Component,
                        public juce::FileDragAndDropTarget,
                        public juce::DragAndDropTarget,
                        public juce::ChangeListener
{
public:
    Lanes (Playlist& p) : owner (p), state (p.state) { setOpaque (true); }
    ~Lanes() override   { holdCompile (false); }

    // The shortest an audio clip can be trimmed to: 5 ms (zoomed in, small bits can be cut).
    static constexpr double minTrimSeconds = 0.005;

    // While a clip is being dragged here, the song isn't recompiled on every mouse move
    // (that made dragging, and trimming small bits, lag in big songs): once on letting go.
    bool compileHeld = false;

    void holdCompile (bool hold)
    {
        if (hold != compileHeld)
        {
            compileHeld = hold;
            state.session.holdCompile (hold);
        }
    }

    // Things dragged in from inside the app: an audio channel (channel rack),
    // a pattern or an audio file (browser). Each is "kind:id".
    struct Dragged { juce::String kind, id; };

    static Dragged dragged (const SourceDetails& d)
    {
        const auto text = d.description.toString();

        for (auto* kind : { "audioChannel", "pattern", "asset", "file" })
            if (text.startsWith (juce::String (kind) + ":"))
                return { kind, text.fromFirstOccurrenceOf (":", false, false) };

        return {};
    }

    bool isInterestedInDragSource (const SourceDetails& d) override
    {
        const auto what = dragged (d);

        // From the sound browser: sound files become audio clips (MIDI goes on the channel rack).
        if (what.kind == "file")
            return fileimport::isAudioFile (juce::File (what.id));

        return what.kind.isNotEmpty();
    }

    /** Length of a sound file not in the song yet (read once per file while dragging). */
    double secondsOfFile (const juce::String& path)
    {
        if (path != lengthCachePath)
        {
            lengthCachePath = path;
            lengthCacheSeconds = 0.0;

            if (std::unique_ptr<juce::AudioFormatReader> r { owner.formats.createReaderFor (juce::File (path)) })
                if (r->sampleRate > 0.0)
                    lengthCacheSeconds = (double) r->lengthInSamples / r->sampleRate;
        }

        return lengthCacheSeconds;
    }

    juce::String lengthCachePath;
    double lengthCacheSeconds = 0.0;

    void itemDragMove (const SourceDetails& d) override
    {
        const auto what = dragged (d);
        dropPreview = { laneAtY (d.localPosition.y), snap (beatAtX (d.localPosition.x)), what.kind, what.id };
        repaint();
    }

    void itemDragExit (const SourceDetails&) override   { dropPreview = {}; repaint(); }

    /** How long (in beats) the dragged thing would be at this spot, or 0. */
    double previewLength (te::Edit& edit)
    {
        const double beat = dropPreview.beat;

        auto lengthOfFile = [&] (const juce::String& hash)
        {
            const double seconds = juce::jmax (0.05, getAssetSeconds (edit, hash));
            return secondsToBeats (edit, beatsToSeconds (edit, beat) + seconds) - beat;
        };

        if (dropPreview.kind == "audioChannel")
            if (auto* t = findChannel (edit, dropPreview.id))
                return lengthOfFile (getChannelAsset (edit, *t));

        if (dropPreview.kind == "asset")
            return lengthOfFile (dropPreview.id);

        if (dropPreview.kind == "file")
        {
            const double seconds = juce::jmax (0.05, secondsOfFile (dropPreview.id));
            return secondsToBeats (edit, beatsToSeconds (edit, beat) + seconds) - beat;
        }

        if (dropPreview.kind == "pattern")
        {
            auto pattern = findPattern (edit, dropPreview.id);
            return pattern.isValid() ? getLengthBeats (pattern) : 0.0;
        }

        return 0.0;
    }

    void itemDropped (const SourceDetails& d) override
    {
        dropPreview = {};
        auto* edit = state.getEdit();
        const auto what = dragged (d);
        const int lane = laneAtY (d.localPosition.y);
        const double beat = snap (beatAtX (d.localPosition.x));

        if (edit == nullptr)
            return;

        if (what.kind == "file")
        {
            // A sound from your folders: it joins the song (and is sent to the others) now.
            const juce::File file (what.id);
            const auto speed = owner.browserDragSpeed ? owner.browserDragSpeed (file) : 0.0;
            if (speed > 0.0 && std::abs (speed - 1.0) > 1.0e-6)
            {
                auto options = juce::MessageBoxOptions::makeOptionsYesNoCancel (juce::MessageBoxIconType::QuestionIcon,
                    file.getFileName(), TRANS ("Apply the preview tempo and preserve pitch?") + " (" + juce::String (speed * 100.0, 1) + "%)",
                    TRANS ("Use preview"), TRANS ("Original tempo"), TRANS ("Cancel"), filedialogs::owner (&owner));
                juce::AlertWindow::showAsync (options, [safe = juce::Component::SafePointer<Playlist> (&owner),
                                                        model = edit->state, file, lane, beat, speed] (int choice)
                {
                    if (safe != nullptr && safe->state.getEdit() != nullptr && safe->state.getEdit()->state == model
                        && (choice == 1 || choice == 2))
                        safe->importFiles ({ file }, lane, beat, choice == 1 ? speed : 1.0);
                });
            }
            else
                owner.importFiles ({ file }, lane, beat);
            repaint();
            return;
        }

        if (what.kind == "pattern")
        {
            if (findPattern (*edit, what.id).isValid())
            {
                state.beginAction();
                addClip (*edit, what.id, lane, beat);
                state.viewedPattern = what.id;
                state.placeAudioChannel = {};
            }
        }
        else
        {
            state.beginAction();
            te::AudioTrack* channel = what.kind == "asset" ? findOrCreateChannelForAsset (*edit, what.id)
                                                           : findChannel (*edit, what.id);

            if (channel != nullptr)
            {
                routeTakeAndTell (state, placeAudioChannel (*edit, *channel, lane, beat));
                state.selectedChannel = state.placeAudioChannel = getChannelID (*channel);
            }
        }

        if (state.onSelectionChanged)
            state.onSelectionChanged();

        repaint();
    }

    // Audio files dragged in from Explorer
    bool isInterestedInFileDrag (const juce::StringArray& files) override
    {
        for (auto& f : files)
            if (juce::File (f).hasFileExtension ("wav;aif;aiff;flac;mp3;ogg"))
                return true;

        return false;
    }

    void filesDropped (const juce::StringArray& files, int x, int y) override
    {
        juce::Array<juce::File> list;

        for (auto& f : files)
            if (juce::File (f).hasFileExtension ("wav;aif;aiff;flac;mp3;ogg"))
                list.add (juce::File (f));

        owner.importFiles (list, laneAtY ((float) y), snap (beatAtX ((float) x)));
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override   { repaint(); }   // a waveform finished loading

    float xForBeat (double beat) const   { return (float) (beat * owner.pixelsPerBeat); }
    double beatAtX (float x) const       { return juce::jmax (0.0, (double) x / owner.pixelsPerBeat); }
    int laneAtY (float y) const          { return owner.laneAtRowY ((int) y); }

    // The others' pointers (2.1): where yours is goes out as beat + track, so it lands on
    // the same spot on their screens whatever their zoom, scroll or folded groups.
    remotecursors::Layer cursorLayer;

    void sendPointer (juce::Point<float> p)
    {
        const int lane = laneAtY (p.y);
        const int top = owner.laneTop (lane);
        const double within = owner.isLaneHidden (lane) ? 0.5 : juce::jlimit (0.0, 0.999, (double) (p.y - (float) top) / laneHeight);
        state.session.setMyCursor (collab::Session::playlistPlace(), beatAtX (p.x), lane + within);
    }

    /** Where the others' pointers in the playlist are on this screen. */
    std::vector<remotecursors::Shown> othersPointers() const
    {
        std::vector<remotecursors::Shown> list;

        for (auto& c : state.session.getCursorsIn (collab::Session::playlistPlace()))
        {
            const int lane = (int) std::floor (c.y);

            if (! juce::isPositiveAndBelow (lane, numLanes) || owner.rows.empty() || owner.isLaneHidden (lane))
                continue;

            list.push_back ({ { xForBeat (c.x), (float) owner.laneTop (lane) + (float) ((c.y - lane) * laneHeight) },
                              c.name, c.colour });
        }

        return list;
    }

    void paintOverChildren (juce::Graphics& g) override   { cursorLayer.paint (g); }
    /** True over a group's header row (nothing is placed there). */
    bool isGroupRowAt (float y) const    { return ! owner.rows.empty() && owner.rows[(size_t) owner.rowAtY ((int) y)].lane < 0; }
    double snap (double beat) const        { return state.snapPlaylistBeat (beat); }
    double snapNearest (double beat) const { return state.snapPlaylistBeatNearest (beat); }

    struct PreviewNote { double beat, length; int row; };
    struct Preview { int numRows = 0; double end = 0.0; std::vector<PreviewNote> notes; };

    struct SongCache
    {
        juce::uint32 generation = 0;
        bool valid = false;
        std::map<juce::String, juce::ValueTree> patterns;   // by ID: the first one wins, like findPattern
        std::map<juce::String, double> patternLengths;
        std::map<juce::String, int> channelOrder;            // channel ID -> its place in the rack
        std::optional<std::map<juce::String, juce::String>> assetNames;
        std::map<juce::String, Preview> previews;
        struct Placement { juce::ValueTree clip; int lane; double start; };
        std::vector<Placement> placements;
        bool placementsValid = false;
    };
    mutable SongCache songCache;

    juce::Rectangle<float> clipBounds (const juce::ValueTree& clip) const
    {
        auto* edit = state.getEdit();
        return edit != nullptr ? clipBounds (*edit, songData (*edit), clip) : clipBoxAt (clip, 4.0);
    }

    juce::Rectangle<float> clipBounds (te::Edit& edit, const SongCache& cache, const juce::ValueTree& clip) const
    {
        return clipBoxAt (clip, clipLength (edit, cache, clip));
    }

    juce::Rectangle<float> clipBoxAt (const juce::ValueTree& clip, double len) const
    {
        const double start = clip[ids::start];
        const int lane = juce::jlimit (0, numLanes - 1, (int) clip[ids::lane]);
        const float x = xForBeat (start), w = xForBeat (start + len) - xForBeat (start);

        // In a folded group: a thin strip per track inside the group's header row.
        if (owner.isLaneHidden (lane))
        {
            const auto& row = owner.rows[(size_t) owner.rowOfLane[(size_t) lane]];
            const float inner = (float) laneHeight - 8.0f;
            const float h = inner / (float) juce::jmax (1, row.group.count);
            return { x, (float) owner.laneTop (lane) + 6.0f + h * (float) (lane - row.group.first), w, juce::jmax (2.0f, h) };
        }

        return { x, (float) owner.laneTop (lane), w, (float) laneHeight };
    }

    static constexpr float fadeHandleSize = 7.0f;
    static constexpr int fadeHandleReach = (int) fadeHandleSize + 2;  // 1 px inset and 1 px border

    void repaintEditArea (juce::Rectangle<float> area)
    {
        // Include strokes, antialiasing and the small handles at clip edges.
        if (! area.isEmpty())
            repaint (area.getSmallestIntegerContainer().expanded (fadeHandleReach, 3)
                         .getIntersection (owner.viewport->getViewArea()));
    }

    void repaintEditAreas (juce::Rectangle<float> before, juce::Rectangle<float> after)
    {
        if (before.intersects (after))
            repaintEditArea (before.getUnion (after));
        else
        {
            repaintEditArea (before);
            repaintEditArea (after);
        }
    }

    void forgetPaintedClips() { paintedClips.clear(); }

    void repaintChangedClips (te::Edit& edit, const juce::StringArray& changed)
    {
        for (const auto& sid : changed)
            if (const auto previous = paintedClips.find (sid); previous != paintedClips.end())
            {
                repaintEditArea (previous->second);
                paintedClips.erase (previous);
            }

        for (const auto& clip : getClips (edit))
            if (changed.contains (clip[ids::sid].toString()))
                repaintEditArea (clipBounds (clip));
    }

    bool hasDropPreview() const { return dropPreview.lane >= 0; }

    juce::ValueTree clipAt (juce::Point<float> p) const
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return {};

        auto clips = getClips (*edit);

        for (int i = clips.size(); --i >= 0;)
            if (! owner.isLaneHidden (clips[i][ids::lane]) && clipBounds (clips[i]).contains (p))   // (a folded group's clips can't be grabbed)
                return clips[i];

        return {};
    }

    //==============================================================================
    // Audio clip fades: a small square at the top of the clip where each fade ends.
    enum class FadeHandle { none, in, out };

    float fadeInX (te::Edit& edit, const juce::ValueTree& clip) const
    {
        const double startSeconds = beatsToSeconds (edit, clip[ids::start]);
        return xForBeat (secondsToBeats (edit, startSeconds + getClipFadeIn (clip)));
    }

    float fadeOutX (te::Edit& edit, const juce::ValueTree& clip) const
    {
        const double endSeconds = beatsToSeconds (edit, clip[ids::start]) + (double) clip[ids::duration];
        return xForBeat (secondsToBeats (edit, endSeconds - getClipFadeOut (clip)));
    }

    static juce::Rectangle<float> fadeHandleBox (float x, juce::Rectangle<float> clipArea)
    {
        const float left = juce::jlimit (clipArea.getX() + 1.0f,
                                         juce::jmax (clipArea.getX() + 1.0f, clipArea.getRight() - fadeHandleSize - 1.0f),
                                         x - fadeHandleSize * 0.5f);
        return { left, clipArea.getY() + 2.0f, fadeHandleSize, fadeHandleSize };
    }

    FadeHandle fadeHandleAt (const juce::ValueTree& clip, juce::Point<float> p) const
    {
        auto* edit = state.getEdit();

        if (edit == nullptr || ! isAudioClip (clip))
            return FadeHandle::none;

        const auto area = clipBounds (clip);

        if (p.y > area.getY() + 11.0f || area.getWidth() < 18.0f)
            return FadeHandle::none;

        const float dIn = std::abs (p.x - fadeHandleBox (fadeInX (*edit, clip), area).getCentreX());
        const float dOut = std::abs (p.x - fadeHandleBox (fadeOutX (*edit, clip), area).getCentreX());

        if (juce::jmin (dIn, dOut) > 6.0f)
            return FadeHandle::none;

        return dOut < dIn ? FadeHandle::out : FadeHandle::in;
    }

    /** The cut the slice tool would make right now (x, top lane, bottom lane). */
    struct SliceLine { bool active = false; double beat = 0.0; int lane1 = 0, lane2 = 0; } slice;

    double sliceBeatAt (const juce::MouseEvent& e) const
    {
        return e.mods.isAltDown() ? beatAtX (e.position.x) : snapNearest (beatAtX (e.position.x));
    }

    /** Cuts every clip on these tracks that the line crosses. Returns how many were cut. */
    int cutAcross (double beat, int lane1, int lane2)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return 0;

        int cuts = 0;

        for (auto& c : getClips (*edit))
        {
            const int lane = c[ids::lane];

            if (lane >= juce::jmin (lane1, lane2) && lane <= juce::jmax (lane1, lane2)
                 && splitClip (*edit, c, beat).isValid())
                ++cuts;
        }

        return cuts;
    }

    //==============================================================================
    // Drawing a big song fast. Everything here is worked out from the song once, kept until
    // the song changes (Playlist::songChanges), and reused by every frame: a frame used to
    // look up each clip's pattern among all patterns, rebuild every pattern's preview, fill
    // a rounded rectangle and draw each preview note one by one, for every clip on screen.

    /** The cache, worked out again if the song changed (also while a refresh is pending:
        a paint can land between a change and its refresh). */
    SongCache& songData (te::Edit& edit) const
    {
        const auto generation = owner.songChanges.load();

        if (songCache.valid && songCache.generation == generation && ! owner.needsFullRefresh.load())
            return songCache;

        songCache = {};
        songCache.generation = generation;
        songCache.valid = true;

        for (auto& p : getPatterns (edit))
            if (songCache.patterns.try_emplace (p[ids::sid].toString(), p).second)
                songCache.patternLengths.try_emplace (p[ids::sid].toString(), getLengthBeats (p));

        const auto channels = getChannels (edit);

        for (int i = 0; i < channels.size(); ++i)
            songCache.channelOrder.try_emplace (getChannelID (*channels[i]), i);

        previewImages.clear();
        previewPixels = 0;
        return songCache;
    }

    juce::ValueTree patternOf (const SongCache& cache, const juce::ValueTree& clip) const
    {
        const auto it = cache.patterns.find (clip[ids::pattern].toString());
        return it != cache.patterns.end() ? it->second : juce::ValueTree();
    }

    /** song::getClipLength, with the pattern's length from the cache. */
    double clipLength (te::Edit& edit, const SongCache& cache, const juce::ValueTree& clip) const
    {
        if (isAutomationClip (clip) || isAudioClip (clip) || clip.hasProperty (ids::length))
            return getClipLength (edit, clip);

        const auto it = cache.patternLengths.find (clip[ids::pattern].toString());
        return it != cache.patternLengths.end() ? juce::jmax (stepBeats / 4.0, it->second - getPatternOffset (clip)) : 4.0;
    }

    static juce::String assetNameOf (te::Edit& edit, SongCache& cache, const juce::String& hash)
    {
        if (! cache.assetNames)
        {
            cache.assetNames.emplace();
            for (const auto& asset : getAssets (edit))
                cache.assetNames->try_emplace (asset[ids::sid].toString(), asset[ids::name].toString());
        }

        const auto it = cache.assetNames->find (hash);
        return it != cache.assetNames->end() ? it->second : juce::String();
    }

    /** One thin row per channel that has notes in the pattern (in rack order), like FL. */
    static const Preview& previewOf (SongCache& cache, const juce::ValueTree& pattern)
    {
        auto [it, isNew] = cache.previews.try_emplace (pattern[ids::sid].toString());

        if (isNew)
        {
            std::vector<int> rowOf (cache.channelOrder.size(), -1);
            std::vector<PreviewNote> raw;   // row = the channel's place in the rack, for now

            for (const auto& n : pattern)
            {
                if (! n.hasType (ids::PNOTE))
                    continue;

                if (const auto ch = cache.channelOrder.find (n[ids::ch].toString()); ch != cache.channelOrder.end())
                {
                    rowOf[(size_t) ch->second] = 0;
                    raw.push_back ({ (double) n[ids::b], (double) n[ids::l], ch->second });
                }
            }

            for (auto& row : rowOf)
                if (row == 0)
                    row = it->second.numRows++;

            for (auto& n : raw)
            {
                it->second.notes.push_back ({ n.beat, n.length, rowOf[(size_t) n.row] });
                it->second.end = juce::jmax (it->second.end, n.beat + n.length);
            }
        }

        return it->second;
    }

    /** Draws a preview's notes, the clip starting at x (its beat 0 = the pattern's `offset`),
        only those in [fromBeat, toBeat) of the clip. */
    void drawPreviewNotes (juce::Graphics& g, const Preview& preview, float x, float top, float h,
                           double offset, double fromBeat, double toBeat, double clipLen) const
    {
        const float rowH = h / (float) preview.numRows;

        for (auto& n : preview.notes)
        {
            const double b = n.beat - offset;   // within the clip

            if (b < -1.0e-6 || b >= clipLen || b >= toBeat || b + n.length < fromBeat)
                continue;

            const float w = juce::jmax (1.5f, xForBeat (juce::jmin (n.length, clipLen - b)) - 1.0f);
            g.fillRect (x + xForBeat (b), top + (float) n.row * rowH, w, juce::jmax (1.0f, rowH - 1.0f));
        }
    }

    // A pattern's whole preview drawn once at this zoom, size and colour, and copied into
    // each of its clips (patterns are used many times along a song).
    struct PreviewImage { float pixelsPerBeat = 0.0f, height = 0.0f, yFraction = 0.0f, scale = 0.0f; juce::uint32 argb = 0; juce::Image image; };
    mutable std::map<juce::String, PreviewImage> previewImages;
    mutable juce::int64 previewPixels = 0;   // all of them together: about 64 MB at most

    void drawPreview (juce::Graphics& g, const juce::String& sid, const Preview& preview, juce::Rectangle<float> clip,
                      float top, float h, double offset, double clipLen, juce::Colour colour) const
    {
        const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
        const float yFraction = top - std::floor (top);
        auto& entry = previewImages[sid];

        if (entry.pixelsPerBeat != owner.pixelsPerBeat || entry.height != h || entry.yFraction != yFraction
            || entry.scale != scale || entry.argb != colour.getARGB())
        {
            entry = { owner.pixelsPerBeat, h, yFraction, scale, colour.getARGB(), {} };
            const int w = (int) std::ceil ((xForBeat (preview.end) + 2.0f) * scale) + 1;
            const int ih = (int) std::ceil ((h + yFraction + 1.0f) * scale) + 1;

            if (w > 0 && ih > 0 && w <= 8192 && (juce::int64) w * ih <= 2'000'000)
            {
                if (previewPixels + (juce::int64) w * ih > 16'000'000)
                {
                    for (auto& [id, other] : previewImages)
                        if (&other != &entry)
                            other = {};   // drawn again when next needed

                    previewPixels = 0;
                }

                previewPixels += (juce::int64) w * ih;
                entry.image = juce::Image (juce::Image::ARGB, w, ih, true);
                juce::Graphics ig (entry.image);
                ig.addTransform (juce::AffineTransform::scale (scale));
                ig.setColour (colour);
                drawPreviewNotes (ig, preview, 0.0f, yFraction, h, 0.0, 0.0, preview.end + 1.0, preview.end + 1.0);
            }
        }

        // Only the clip's part of the pattern, cut where the clip ends.
        const auto area = juce::Rectangle<float> (clip.getX(), top, xForBeat (clipLen), h).getSmallestIntegerContainer()
                              .getIntersection (g.getClipBounds());

        if (area.isEmpty())
            return;

        g.saveState();
        g.reduceClipRegion (area);
        g.setColour (colour);

        if (entry.image.isValid())
        {
            // Whole device pixels: the copy is then a plain blit.
            const float originX = std::round ((clip.getX() - xForBeat (offset)) * scale);
            const float originY = std::round ((top - yFraction) * scale);
            g.drawImageTransformed (entry.image, juce::AffineTransform::translation (originX, originY).scaled (1.0f / scale));
        }
        else
        {
            // Zoomed far in: just the notes in view.
            drawPreviewNotes (g, preview, clip.getX(), top, h, offset, beatAtX ((float) area.getX() - clip.getX()) - 1.0e-3,
                              beatAtX ((float) area.getRight() - clip.getX()) + 1.0e-3, clipLen);
        }

        g.restoreState();
    }

    // Keep a full label and a few ellipsised variants per name. At whole-song
    // zoom many clips have the same narrow width and repeat across lanes.
    using LabelKey = std::tuple<juce::String, juce::String, float, int, juce::uint32, int, int>;
    struct LabelImages
    {
        int naturalWidth = 0;
        juce::Image full;
        std::map<int, juce::Image> narrow;
    };
    mutable std::map<LabelKey, LabelImages> labels;

    void drawLabel (juce::Graphics& g, const juce::String& text, const juce::Font& font, juce::Colour colour,
                    juce::Rectangle<int> box) const
    {
        if (text.isEmpty() || box.isEmpty() || ! g.clipRegionIntersects (box))
            return;

        const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
        const LabelKey key { text, font.getTypefaceName(), font.getHeight(), font.getStyleFlags(), colour.getARGB(), box.getHeight(),
                             juce::roundToInt (scale * 100.0f) };
        if (labels.size() > 2000)
            labels.clear();

        auto& entry = labels[key];
        if (entry.naturalWidth == 0)
            entry.naturalWidth = (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, text)) + 2;

        const int w = juce::jmin (entry.naturalWidth, box.getWidth());
        const bool truncate = w < entry.naturalWidth;
        if (truncate && entry.narrow.size() >= 4 && entry.narrow.count (w) == 0)
            entry.narrow.clear();

        auto& image = truncate ? entry.narrow[w] : entry.full;
        if (! image.isValid())
        {
            image = juce::Image (juce::Image::ARGB, juce::jmax (1, (int) std::ceil ((float) w * scale)),
                                 juce::jmax (1, (int) std::ceil ((float) box.getHeight() * scale)), true);
            juce::Graphics ig (image);
            ig.addTransform (juce::AffineTransform::scale (scale));
            ig.setFont (font);
            ig.setColour (colour);
            ig.drawText (text, juce::Rectangle<int> (0, 0, w, box.getHeight()), juce::Justification::centredLeft, truncate);
        }

        g.saveState();
        g.addTransform (juce::AffineTransform::scale (1.0f / scale));
        g.setOpacity (1.0f);
        g.drawImageAt (image, juce::roundToInt ((float) box.getX() * scale), juce::roundToInt ((float) box.getY() * scale));
        g.restoreState();
    }

    // Clip boxes (a rounded fill, a name strip, a rounded outline) from pieces drawn once:
    // both ends as small images, the straight middle as bands of one colour each. The same
    // pixels as filling and stroking the rounded rectangle, without building its outline
    // for every clip in every frame.
    struct ClipShape { juce::Image left, right; int edge = 0; std::vector<std::pair<int, juce::Colour>> bands; };
    using ShapeKey = std::tuple<juce::uint32, juce::uint32, juce::uint32, int, int, int, int>;
    mutable std::map<ShapeKey, ClipShape> clipShapes;
    static constexpr float shapeMargin = 1.5f, shapeCap = 8.0f, shapeCorner = theme::studio::medium, stripHeight = 14.0f;

    static void drawClipBox (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill, juce::Colour strip,
                             juce::Colour outline, float thickness)
    {
        g.setColour (fill);
        g.fillRoundedRectangle (r, shapeCorner);

        if (! strip.isTransparent())
        {
            g.setColour (strip);
            g.fillRoundedRectangle (r.withHeight (juce::jmin (r.getHeight(), stripHeight)), shapeCorner);
            g.fillRect (r.withHeight (juce::jmin (r.getHeight(), stripHeight)).withTrimmedTop (7.0f));
        }

        g.setColour (outline);
        g.drawRoundedRectangle (r, shapeCorner, thickness);
    }

    void fastClipBox (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill, juce::Colour strip,
                      juce::Colour outline, float thickness) const
    {
        const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
        const float yFraction = r.getY() - std::floor (r.getY());
        const ShapeKey key { fill.getARGB(), strip.getARGB(), outline.getARGB(), juce::roundToInt (thickness * 100.0f),
                             juce::roundToInt (r.getHeight() * 100.0f), juce::roundToInt (yFraction * 100.0f), juce::roundToInt (scale * 100.0f) };
        auto it = clipShapes.find (key);

        if (it == clipShapes.end())
        {
            if (clipShapes.size() > 600)
                clipShapes.clear();

            // A template clip wide enough for a straight middle, drawn the usual way.
            const float templateWidth = 2.0f * shapeCap + 4.0f;
            const int w = (int) std::ceil ((templateWidth + 2.0f * shapeMargin) * scale);
            const int h = (int) std::ceil ((r.getHeight() + yFraction + 2.0f) * scale);
            juce::Image image (juce::Image::ARGB, w, h, true);

            {
                juce::Graphics ig (image);
                ig.addTransform (juce::AffineTransform::scale (scale));
                drawClipBox (ig, { shapeMargin, 1.0f + yFraction, templateWidth, r.getHeight() }, fill, strip, outline, thickness);
            }

            ClipShape shape;
            shape.edge = (int) std::ceil ((shapeMargin + shapeCap) * scale);
            shape.left = image.getClippedImage ({ 0, 0, shape.edge, h });
            shape.right = image.getClippedImage ({ w - shape.edge, 0, shape.edge, h });

            for (int y = 0; y < h; ++y)
            {
                const auto c = image.getPixelAt (shape.edge, y);

                if (! shape.bands.empty() && shape.bands.back().second == c)
                    ++shape.bands.back().first;
                else
                    shape.bands.push_back ({ 1, c });
            }

            it = clipShapes.emplace (key, std::move (shape)).first;
        }

        const auto& shape = it->second;
        const int left = juce::roundToInt ((r.getX() - shapeMargin) * scale);
        const int right = juce::roundToInt ((r.getRight() + shapeMargin) * scale);
        const int top = juce::roundToInt ((std::floor (r.getY()) - 1.0f) * scale);

        if (right - left < 2 * shape.edge + 1)
        {
            drawClipBox (g, r, fill, strip, outline, thickness);   // too narrow for the pieces
            return;
        }

        g.saveState();
        g.addTransform (juce::AffineTransform::scale (1.0f / scale));
        g.setOpacity (1.0f);
        g.drawImageAt (shape.left, left, top);
        g.drawImageAt (shape.right, right - shape.edge, top);
        int y = top;

        for (const auto& [rows, colour] : shape.bands)
        {
            if (! colour.isTransparent())
            {
                g.setColour (colour);
                g.fillRect (left + shape.edge, y, right - left - 2 * shape.edge, rows);
            }

            y += rows;
        }

        g.restoreState();
    }

    void paint (juce::Graphics& g) override
    {
        auto* edit = state.getEdit();
        g.fillAll (theme::colours::lane2);

        if (edit == nullptr)
            return;

        auto visible = g.getClipBounds();
        const auto audible = getAudibleLanes (*edit);

        // How long drawing most of the view takes (the smooth follow scrolls no more often than that allows).
        struct Timing
        {
            double* average; double start = juce::Time::getMillisecondCounterHiRes();
            ~Timing() { if (average != nullptr) *average += (juce::Time::getMillisecondCounterHiRes() - start - *average) * 0.3; }
        } timing { visible.getWidth() * 2 > owner.viewport->getViewWidth() ? &owner.viewPaintMs : nullptr };

        // Only the rows on screen (there are 200 tracks).
        const int firstRow = juce::jmax (0, visible.getY() / laneHeight);
        const int lastRow = juce::jmin ((int) owner.rows.size() - 1, visible.getBottom() / laneHeight);

        for (int r = firstRow; r <= lastRow; ++r)
        {
            const auto& row = owner.rows[(size_t) r];
            const int y = r * laneHeight;

            if (row.lane < 0)
            {
                // A group's header row: its colour all along (a folded one shows its clips small).
                const auto c = row.group.colour.isTransparent() ? theme::colours::accent : row.group.colour;
                g.setColour (theme::colours::wellAlt);
                g.fillRect (0, y, getWidth(), laneHeight);
                g.setColour (c.withAlpha (row.folded ? 0.16f : 0.10f));
                g.fillRect (0, y, getWidth(), laneHeight);
                g.setColour (c.withAlpha (0.5f));
                g.fillRect (0, y + laneHeight - 1, getWidth(), 1);
                continue;
            }

            if (r % 2 == 0)
            {
                g.setColour (theme::colours::lane1);
                g.fillRect (0, y, getWidth(), laneHeight);
            }

            // A coloured track (e.g. from an FL template) is tinted all along.
            const auto tint = getLaneColour (*edit, row.lane);

            if (! tint.isTransparent())
            {
                g.setColour (tint.withAlpha (0.07f));
                g.fillRect (0, y, getWidth(), laneHeight);
            }
        }

        // Beat and bar lines
        const int firstBeat = juce::jmax (0, (int) beatAtX ((float) visible.getX()) - 1);
        const int lastBeat = (int) beatAtX ((float) visible.getRight()) + 1;

        const int beatsPerBar = juce::roundToInt (getBeatsPerBar (*edit));

        // Zoomed far out: only every bar (or every few bars), so the lines don't turn into a wall.
        const float barPixels = owner.pixelsPerBeat * (float) beatsPerBar;
        const int barLineEvery = barPixels < 4.0f ? 8 : barPixels < 8.0f ? 4 : barPixels < 14.0f ? 2 : 1;
        const bool beatLines = owner.pixelsPerBeat >= 6.0f;

        // Start at the group containing the dirty rectangle, even during narrow playhead repaints.
        if (theme::isOrbita() && barPixels >= 24 && beatsPerBar > 0)
        {
            g.setColour (theme::colours::text.withAlpha (0.035f));
            const int group = 8 * beatsPerBar;
            for (int b = firstBeat - firstBeat % group; b <= lastBeat; b += group)
                g.fillRect (xForBeat (b), 0.0f, barPixels * 4, (float) getHeight());
        }

        for (int b = firstBeat; b <= lastBeat; ++b)
        {
            const bool barLine = b % beatsPerBar == 0;

            if (barLine ? (b / beatsPerBar) % barLineEvery != 0 : ! beatLines)
                continue;

            g.setColour (barLine ? theme::colours::gridBar : theme::colours::grid);
            g.drawVerticalLine ((int) xForBeat (b), 0.0f, (float) getHeight());
        }

        // Zoomed in: fainter lines between the beats (halves, steps... down to 1/256 beat),
        // the ones snap "auto" snaps to.
        if (const double grid = owner.gridBeats(); grid < 1.0)
        {
            g.setColour (theme::colours::grid.withMultipliedAlpha (0.55f));
            const auto first = (juce::int64) std::floor (beatAtX ((float) visible.getX()) / grid);
            const auto last = (juce::int64) std::ceil (beatAtX ((float) visible.getRight()) / grid);
            const auto perBeat = (juce::int64) juce::roundToInt (1.0 / grid);

            for (auto i = first; i <= last; ++i)
                if (i % perBeat != 0)
                    g.drawVerticalLine ((int) xForBeat ((double) i * grid), 0.0f, (float) getHeight());
        }

        // Tempo changes: a faint amber line down the playlist.
        for (auto& t : getTempoChanges (*edit))
        {
            g.setColour (theme::colours::amber.withAlpha (0.35f));
            g.drawVerticalLine ((int) xForBeat (t.beat), 0.0f, (float) getHeight());
        }

        // Start dashes at the viewport edge so exposing only a few rows keeps their phase.
        const auto view = owner.viewport->getViewArea();
        for (auto& m : getMarkers (*edit))
        {
            const float x = xForBeat (getMarkerBeat (m));

            if (x < (float) visible.getX() - 2.0f || x > (float) visible.getRight() + 2.0f)
                continue;

            const auto c = getMarkerColour (m);
            g.setColour ((c.isTransparent() ? theme::mark() : c).withAlpha (0.45f));
            const float dashes[] = { 5.0f, 4.0f };
            g.drawDashedLine ({ x + 0.5f, (float) view.getY(), x + 0.5f, (float) view.getBottom() }, dashes, 2, 1.0f);
        }

        // The layout already measured the song end. Read it again if a paint gets
        // ahead of a pending model refresh.
        const double songEnd = owner.needsFullRefresh.load() || ! owner.changedClips.isEmpty()
                                 ? getSongLengthBeats (*edit) : owner.laidOutSongEnd;
        g.setColour (theme::colours::muted.withAlpha (0.5f));
        g.drawVerticalLine ((int) xForBeat (songEnd), 0.0f, (float) getHeight());

        // Fixed range for punch or loop recording.
        const auto& punch = state.session.getRecorder().getPunch();

        const bool loopRecording = state.session.getRecorder().isLoopEnabled();
        if (punch.isActive() || loopRecording)
        {
            const auto ink = loopRecording ? theme::colours::mint : theme::colours::red;
            const float x1 = xForBeat (punch.inBeat), x2 = xForBeat (punch.outBeat);
            g.setColour (ink.withAlpha (0.07f));
            g.fillRect (x1, 0.0f, x2 - x1, (float) getHeight());
            g.setColour (ink.withAlpha (0.45f));
            g.drawVerticalLine ((int) x1, 0.0f, (float) getHeight());
            g.drawVerticalLine ((int) x2, 0.0f, (float) getHeight());
        }

        // Clips
        const auto viewedSid = state.getPattern()[ids::sid].toString();

        auto& cache = songData (*edit);
        auto assetName = [edit, &cache] (const juce::String& hash) { return assetNameOf (*edit, cache, hash); };

        // Keep paint order, but avoid rebuilding a ValueTree array and reading
        // every lane and start beat for each narrow playhead repaint.
        if (! cache.placementsValid)
        {
            cache.placements.clear();
            for (const auto& clip : getClips (*edit))
                cache.placements.push_back ({ clip, (int) clip[ids::lane], (double) clip[ids::start] });
            cache.placementsValid = true;
        }

        const auto patternFont = theme::ui (10.5f, theme::Weight::bold);
        if (cache.placements.empty() && view.getHeight() >= 96)
        {
            auto hint = view.withSizeKeepingCentre (juce::jmin (360, view.getWidth()), 68);
            theme::drawIcon (g, theme::Icon::playlist, hint.removeFromTop (28).toFloat(), theme::colours::muted);
            g.setFont (theme::type::body());
            g.setColour (theme::colours::muted);
            g.drawFittedText (TRANS ("Add audio files (WAV, MP3, FLAC...) to the song. You can also drag them onto a lane"),
                              hint, juce::Justification::centred, 2);
        }
        juce::Array<juce::Rectangle<float>> selectionOutlines;

        for (const auto& [clip, lane, startBeat] : cache.placements)
        {
            const int y = owner.laneTop (lane);

            // Avoid tempo conversions and pattern lookups for clips that can't reach
            // this damage, even when their full bounds would be expensive to compute.
            if (y >= visible.getBottom() + 2 || y + laneHeight <= visible.getY() - 2
                || xForBeat (startBeat) >= (float) visible.getRight() + 2.0f)
                continue;

            const auto bounds = clipBounds (*edit, cache, clip);
            const auto r = bounds.reduced (0.5f, 1.5f);

            const bool audio = isAudioClip (clip);
            const auto ink = r.getSmallestIntegerContainer().expanded (audio ? fadeHandleReach : 2, 2);
            if (r.isEmpty() || ! g.clipRegionIntersects (ink))
                continue;

            // A paint can land between the model notification and its batched refresh.
            // Keep every rectangle drawn during that interval so it can also be erased.
            const auto sid = clip[ids::sid].toString();
            if (sid.isNotEmpty())
            {
                auto [it, inserted] = paintedClips.try_emplace (sid, bounds);
                if (! inserted)
                    it->second = it->second.getUnion (bounds);
            }

            if (selected.contains (sid))
                selectionOutlines.add (r);

            // In a folded group: just a small bar in the clip's colour.
            if (owner.isLaneHidden (lane))
            {
                const auto p = patternOf (cache, clip);
                const auto c = isAudioClip (clip) ? theme::colours::sky
                             : isAutomationClip (clip) ? theme::colours::teal
                             : (p.isValid() ? patternColour (p) : theme::colours::dim);
                g.setColour (c.withAlpha (0.8f));
                g.fillRoundedRectangle (bounds.reduced (0.5f, 0.0f), 1.5f);
                continue;
            }

            if (audio)
            {
                paintAudioClip (g, *edit, clip, r, cache.channelOrder, assetName);
                continue;
            }

            if (isAutomationClip (clip))
            {
                paintAutomationClip (g, *edit, clip, r);
                continue;
            }

            auto pattern = patternOf (cache, clip);
            const auto patternSid = pattern[ids::sid].toString();

            const auto colour = pattern.isValid() ? patternColour (pattern) : theme::colours::dim;
            const bool viewed = patternSid == viewedSid;
            const bool solid = theme::isPrisma();   // the clip is a block of its colour, printed in dark ink
            const auto print = theme::inkOn (colour);

            if (solid)
                fastClipBox (g, r, colour, {}, viewed ? theme::colours::text : colour, viewed ? theme::studio::iconStroke : 1.0f);
            else
                fastClipBox (g, r, colour.withAlpha (0.18f), colour.withAlpha (1.0f),   // with the name strip
                             viewed ? theme::colours::accent : colour, viewed ? theme::studio::iconStroke : 1.0f);

            if (! pattern.isValid())
                continue;

            // Mini preview, FL-style: one thin row per channel that has notes in this pattern.
            const auto& preview = previewOf (cache, pattern);
            const float h = r.getHeight() - 18.0f;

            if (preview.numRows > 0 && h > 0.0f)
                drawPreview (g, patternSid, preview, r, r.getY() + 16.0f, h, getPatternOffset (clip),
                             clipLength (*edit, cache, clip), solid ? print.withAlpha (0.62f) : colour.interpolatedWith (theme::colours::text, 0.48f));

            drawLabel (g, ((bool) clip["bounceMuted"] ? TRANS ("Muted") + juce::String::fromUTF8 (" · ") : juce::String()) + pattern[ids::name].toString(), patternFont, theme::inkOn (colour),
                       r.reduced (5.0f, 0.0f).withHeight (14.0f).toNearestInt());
        }

        // Muted tracks and groups: everything on them greyed out (their clips don't play).
        for (int r = firstRow; r <= lastRow; ++r)
        {
            const auto& row = owner.rows[(size_t) r];
            const bool muted = row.lane >= 0 ? ! audible[(size_t) row.lane] : row.group.muted;

            if (muted)
            {
                g.setColour (theme::colours::bg.withAlpha (0.55f));
                g.fillRect (0, r * laneHeight, getWidth(), laneHeight);
            }
        }

        // The selection stays above the muted-track tint.
        for (const auto& outline : selectionOutlines)
        {
            g.setColour (theme::studio::glowLilac());
            g.fillRoundedRectangle (outline, theme::studio::medium);
            g.setColour (theme::colours::accent);
            g.drawRoundedRectangle (outline, theme::studio::medium, theme::isPrisma() ? 2.0f : theme::studio::iconStroke);
        }

        if (marquee)
        {
            g.setColour (theme::colours::accent.withAlpha (0.15f));
            g.fillRect (marqueeArea);
            g.setColour (theme::colours::accent);
            g.drawRect (marqueeArea, 1.0f);
        }

        // Where something dragged in (rack or browser) would land
        if (dropPreview.lane >= 0)
        {
            const double length = previewLength (*edit);

            if (length > 0.0)
            {
                const juce::Rectangle<float> r (xForBeat (dropPreview.beat), (float) owner.laneTop (dropPreview.lane) + 1.5f,
                                                xForBeat (dropPreview.beat + length) - xForBeat (dropPreview.beat),
                                                (float) laneHeight - 3.0f);
                g.setColour (theme::colours::accent.withAlpha (0.18f));
                g.fillRoundedRectangle (r, theme::studio::medium);
                g.setColour (theme::colours::accent);
                g.drawRoundedRectangle (r, theme::studio::medium, 1.5f);
            }
        }

        // The cut the slice tool is about to make
        if (slice.active)
        {
            const float x = xForBeat (slice.beat);
            const float y1 = (float) owner.laneTop (juce::jmin (slice.lane1, slice.lane2));
            const float y2 = (float) (owner.laneTop (juce::jmax (slice.lane1, slice.lane2)) + laneHeight);
            g.setColour (theme::colours::amber);
            const float dashes[] = { 4.0f, 3.0f };
            g.drawDashedLine ({ x, y1, x, y2 }, dashes, 2, 1.5f);
        }

        // Start marker and playhead
        g.setColour (theme::colours::green.withAlpha (0.55f));
        g.drawVerticalLine ((int) xForBeat (state.songStartBeat), 0.0f, (float) getHeight());

        const double playBeat = owner.shownPlayBeat;

        if (playBeat >= 0.0)
        {
            const float x = xForBeat (playBeat);
            if (theme::animationsOn())
            {
                // Stay inside the existing seven-pixel damage strip.
                const float pulse = (float) std::cos (juce::MathConstants<double>::twoPi * playBeat);
                g.setColour (theme::studio::glowLilac().withMultipliedAlpha (0.75f + 0.25f * pulse));
                g.fillRect (x - 3.0f, 0.0f, 6.0f, (float) getHeight());
            }
            g.setColour (theme::colours::text);
            g.fillRect (x - 1.0f, 0.0f, 2.0f, (float) getHeight());
        }
    }

    void paintAutomationClip (juce::Graphics& g, te::Edit& edit, const juce::ValueTree& clip, juce::Rectangle<float> r)
    {
        const juce::Colour colour = theme::colours::teal;
        const bool selected = state.selectedAutomation == clip[ids::sid].toString();
        fastClipBox (g, r, colour.withAlpha (0.16f), {}, selected ? theme::colours::accent : theme::isPrisma() ? colour.withAlpha (0.45f) : colour, selected ? theme::studio::iconStroke : 1.0f);

        // The curve across the clip.
        const double len = getClipLength (edit, clip);
        auto body = r.reduced (2.0f, 3.0f).withTrimmedTop (9.0f);
        juce::Path path;
        const auto points = getAutomationPoints (clip);

        // Only the part in view, every 3 pixels from the clip's start (the samples stay put
        // while scrolling). Zoomed in, a long clip is a hundred thousand pixels wide: drawing
        // all of it every frame made the playlist crawl.
        const auto damage = g.getClipBounds().toFloat();
        const float from = juce::jmax (body.getX(), body.getX() + 3.0f * std::floor ((damage.getX() - 6.0f - body.getX()) / 3.0f));
        const float to = juce::jmin (body.getRight(), damage.getRight() + 6.0f);

        if (to > from && body.getWidth() > 0.0f)
        {
            const int steps = juce::jmax (1, (int) std::ceil ((to - from) / 3.0f));

            for (int i = 0; i <= steps; ++i)
            {
                const float x = juce::jmin (to, from + 3.0f * (float) i);
                const double b = len * (double) ((x - body.getX()) / body.getWidth());
                const float y = body.getBottom() - getAutomationValueAt (points, b) * body.getHeight();

                if (i == 0) path.startNewSubPath (x, y);
                else        path.lineTo (x, y);
            }

            g.setColour (colour.brighter (0.3f));
            g.strokePath (path, juce::PathStrokeType (1.5f));

            for (const auto& p : points)
            {
                const float x = body.getX() + body.getWidth() * (float) ((double) p[ids::b] / len);

                if ((double) p[ids::b] <= len && x >= from - 4.0f && x <= to + 4.0f)
                    g.fillEllipse (juce::Rectangle<float> (4.0f, 4.0f).withCentre ({ x, body.getBottom() - (float) p[ids::v] * body.getHeight() }));
            }
        }

        drawLabel (g, describeAutomationTarget (edit, clip), theme::ui (10.0f, theme::Weight::semibold), theme::colours::text,
                   r.reduced (4.0f, 0.0f).withHeight (11.0f).toNearestInt());
    }

    // Zoomed in, audio clips show their samples. They used to be decoded again for every
    // frame (and every clip); now in blocks kept for a while (up to about 32 MB). Takes
    // never change once stored, so a block stays right. The file is opened only to fill
    // a missing block and closed straight away (Windows can't delete a take that is open).
    static constexpr int sampleBlock = 65536, maxSampleBlocks = 128;
    struct SampleBlock { std::vector<float> data; juce::uint32 lastUse = 0; };
    std::map<std::pair<juce::String, juce::int64>, SampleBlock> sampleBlocks;
    std::map<juce::String, std::pair<double, juce::int64>> sampleFiles;   // path -> rate, length
    juce::uint32 sampleUses = 0;

    double sampleRateOf (const juce::File& file)
    {
        const auto path = file.getFullPathName();

        if (const auto it = sampleFiles.find (path); it != sampleFiles.end())
            return it->second.first;

        std::unique_ptr<juce::AudioFormatReader> reader (owner.formats.createReaderFor (file));
        const auto info = reader != nullptr ? std::pair (reader->sampleRate, reader->lengthInSamples) : std::pair (0.0, (juce::int64) 0);

        if (reader != nullptr)
            sampleFiles[path] = info;

        return info.first;
    }

    /** The left channel's samples [first, first + count), zeros outside the file. */
    bool readSamples (const juce::File& file, juce::int64 first, int count, float* dest)
    {
        const auto path = file.getFullPathName();
        const auto info = sampleFiles.find (path);

        if (info == sampleFiles.end())
            return false;

        std::unique_ptr<juce::AudioFormatReader> reader;   // only if a block is missing
        ++sampleUses;

        for (int done = 0; done < count;)
        {
            const juce::int64 at = first + done;
            const juce::int64 index = at >= 0 ? at / sampleBlock : -1;
            const int inBlock = (int) (at - index * sampleBlock);
            const int n = juce::jmin (count - done, sampleBlock - inBlock);

            if (index < 0 || index * sampleBlock >= info->second.second)
            {
                std::fill (dest + done, dest + done + n, 0.0f);
                done += n;
                continue;
            }

            auto it = sampleBlocks.find ({ path, index });

            if (it == sampleBlocks.end())
            {
                if (reader == nullptr)
                    reader.reset (owner.formats.createReaderFor (file));

                if (reader == nullptr)
                    return false;

                if ((int) sampleBlocks.size() >= maxSampleBlocks)
                    sampleBlocks.erase (std::min_element (sampleBlocks.begin(), sampleBlocks.end(),
                                                          [] (const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; }));

                juce::AudioBuffer<float> buffer (1, sampleBlock);
                reader->read (&buffer, 0, sampleBlock, index * sampleBlock, true, false);
                it = sampleBlocks.emplace (std::pair (path, index),
                                           SampleBlock { { buffer.getReadPointer (0), buffer.getReadPointer (0) + sampleBlock }, 0 }).first;
            }

            it->second.lastUse = sampleUses;
            std::copy_n (it->second.data.data() + inBlock, n, dest + done);
            done += n;
        }

        return true;
    }

    /** The file's own samples (left channel) between two times, one min/max line per pixel.
        Only when zoomed in far enough that this is cheap (at most a few samples a pixel);
        returns false otherwise, or if the file can't be read. The file is closed again
        straight away (Windows can't delete a take that is open). */
    bool drawSamples (juce::Graphics& g, const juce::File& file, juce::Rectangle<float> area,
                      double fromSeconds, double toSeconds, float gain)
    {
        const int width = (int) std::ceil (area.getWidth());

        if (width <= 0 || toSeconds <= fromSeconds)
            return false;

        // Keep the sample-to-pixel grid fixed across damage regions. The extra columns
        // let the sub-sample line extend past the edges before Graphics clips it.
        const auto damage = g.getClipBounds();
        const int firstColumn = juce::jlimit (0, width, (int) std::floor ((float) damage.getX() - area.getX()) - 2);
        const int lastColumn = juce::jlimit (0, width, (int) std::ceil ((float) damage.getRight() - area.getX()) + 2);

        if (lastColumn <= firstColumn)
            return true;

        // The overview holds a point every 256 samples: finer than that, it shows steps.
        constexpr double maxSamplesPerPixel = 96.0;
        constexpr double assumedRate = 48000.0;   // (checked against the real rate below)

        if ((toSeconds - fromSeconds) * assumedRate / width > maxSamplesPerPixel * 2.0)
            return false;

        const double rate = sampleRateOf (file);

        if (rate <= 0.0)
            return false;

        const double perPixel = (toSeconds - fromSeconds) * rate / width;

        if (perPixel > maxSamplesPerPixel)
            return false;

        const double firstSampleAtFullWidth = fromSeconds * rate;
        const auto first = (juce::int64) std::floor (firstSampleAtFullWidth + firstColumn * perPixel);
        const int count = (int) juce::jmin ((juce::int64) ((lastColumn - firstColumn) * maxSamplesPerPixel + 4),
            (juce::int64) std::ceil (firstSampleAtFullWidth + lastColumn * perPixel) - first + 2);

        if (count <= 0)
            return false;

        std::vector<float> samples ((size_t) count);
        if (! readSamples (file, first, count, samples.data()))
            return false;

        const float* data = samples.data();

        const float mid = area.getCentreY(), half = area.getHeight() * 0.5f;
        juce::RectangleList<float> bars;
        juce::Path line;

        for (int x = firstColumn; x < lastColumn; ++x)
        {
            const double sample = firstSampleAtFullWidth + x * perPixel;
            const int a = juce::jlimit (0, count - 1, (int) ((juce::int64) std::floor (sample) - first));
            const int b = juce::jlimit (a, count - 1, (int) ((juce::int64) std::ceil (sample + perPixel) - first));
            float lo = data[a], hi = data[a];

            for (int i = a + 1; i <= b; ++i)
            {
                lo = juce::jmin (lo, data[i]);
                hi = juce::jmax (hi, data[i]);
            }

            lo = juce::jlimit (-1.0f, 1.0f, lo * gain);
            hi = juce::jlimit (-1.0f, 1.0f, hi * gain);
            const float px = area.getX() + (float) x;
            bars.addWithoutMerging ({ px, mid - hi * half, 1.0f, juce::jmax (1.0f, (hi - lo) * half) });

            if (perPixel < 1.0)   // under one sample a pixel: join them up as a line
            {
                const float y = mid - (lo + hi) * 0.5f * half;

                if (x == firstColumn) line.startNewSubPath (px, y);
                else        line.lineTo (px, y);
            }
        }

        g.fillRectList (bars);

        if (! line.isEmpty())
            g.strokePath (line, juce::PathStrokeType (1.2f));

        // The zero line, so the silence before a sound is easy to see.
        g.setOpacity (0.35f);
        g.fillRect (area.getX(), mid, area.getWidth(), 1.0f);
        g.setOpacity (1.0f);
        return true;
    }

    void paintAudioClip (juce::Graphics& g, te::Edit& edit, const juce::ValueTree& clip, juce::Rectangle<float> r,
                         const std::map<juce::String, int>& channelOrder, const auto& assetName)
    {
        const auto hash = clip[ids::asset].toString();
        const auto channelID = clip[ids::ch].toString();
        const auto channel = channelOrder.find (channelID);
        const int index = channel != channelOrder.end() ? channel->second : 0;

        // The track's colour if it has one (takes on a "CHORUS" track look like it), else the channel's.
        const auto laneColour = getLaneColour (edit, clip[ids::lane]);
        const auto colour = laneColour.isTransparent() ? EditorState::channelColour (index) : laneColour;
        const bool selected = state.selectedChannel == channelID;

        const bool solid = theme::isPrisma();
        const auto print = theme::inkOn (colour);
        fastClipBox (g, r, solid ? colour : colour.withAlpha (0.16f), {},
                     selected ? theme::colours::accent : colour, selected ? theme::studio::iconStroke : 1.0f);

        // A very narrow clip or an exposed handle can have no waveform pixels to draw.
        const auto body = r.reduced (2.0f, 2.0f);
        const auto shown = body.getIntersection (owner.viewport->getViewArea().toFloat().expanded (2.0f, 0.0f));

        // Keep the viewport's sample scale when painting only part of its damage.
        if (! shown.isEmpty() && g.clipRegionIntersects (shown.getSmallestIntegerContainer().expanded (1)))
        {
            auto& store = state.session.getAssetStore();
            if (store.has (hash))
            {
                const auto file = store.getFile (hash);
                const double offset = clip[ids::offset], duration = clip[ids::duration];
                const float zoom = juce::jlimit (0.05f, 4.0f, juce::Decibels::decibelsToGain ((float) getClipGainDb (clip)));
                g.setColour (solid ? colour.interpolatedWith (print, 0.68f) : colour.interpolatedWith (theme::colours::text, 0.40f));

                const double span = duration * getClipSpeed (clip);   // seconds of the file across the clip
                const double from = offset + span * (double) ((shown.getX() - body.getX()) / body.getWidth());
                const double to = offset + span * (double) ((shown.getRight() - body.getX()) / body.getWidth());

                // Left channel at full clip height. At high zoom, use the actual samples.
                if (! drawSamples (g, file, shown, from, to, zoom))
                    owner.getThumbnail (hash, file).drawChannel (g, shown.toNearestInt(), from, to, 0, zoom);
            }
            else
            {
                const double progress = store.getProgress (hash);
                g.setColour (solid ? print : theme::colours::muted);
                g.setFont (theme::ui (11.0f));
                g.drawText (progress >= 0.0 ? TRANS ("receiving") + " " + juce::String (juce::roundToInt (progress * 100.0)) + "%"
                                            : TRANS ("waiting for the file..."),
                            body.withTrimmedTop (12.0f).toNearestInt(), juce::Justification::centredLeft, true);
            }
        }

        // Fades: the faded part darkened, with the curve on top.
        auto drawFade = [&] (float from, float to, bool fadeIn)
        {
            if (std::abs (to - from) < 1.0f)
                return;

            juce::Path curve, shade;
            const float top = r.getY() + 1.0f, bottom = r.getBottom() - 1.0f;
            const int steps = juce::jlimit (4, 48, (int) std::abs (to - from) / 3);

            for (int i = 0; i <= steps; ++i)
            {
                const float t = (float) i / (float) steps;
                const float level = fadeIn ? t : 1.0f - t;
                const float shaped = level * level * (3.0f - 2.0f * level);   // the S-curve the engine uses
                const auto point = juce::Point<float> (from + (to - from) * t, bottom - (bottom - top) * shaped);

                if (i == 0) curve.startNewSubPath (point);
                else        curve.lineTo (point);
            }

            shade = curve;
            shade.lineTo (to, top);
            shade.lineTo (from, top);
            shade.closeSubPath();
            g.setColour (juce::Colours::black.withAlpha (0.35f));
            g.fillPath (shade);
            g.setColour (theme::colours::text.withAlpha (0.7f));
            g.strokePath (curve, juce::PathStrokeType (1.2f));
        };

        const float inX = juce::jmin (r.getRight(), fadeInX (edit, clip));
        const float outX = juce::jmax (r.getX(), fadeOutX (edit, clip));
        drawFade (r.getX(), inX, true);
        drawFade (outX, r.getRight(), false);

        // The fade handles, while the mouse is over the clip (or a fade is set).
        const bool hovered = hoverClip == clip;

        for (auto [x, set] : { std::pair<float, bool> { inX, getClipFadeIn (clip) > 0.0 },
                               std::pair<float, bool> { outX, getClipFadeOut (clip) > 0.0 } })
        {
            if (! hovered && ! set)
                continue;

            auto box = fadeHandleBox (x, r);
            g.setColour (juce::Colours::black.withAlpha (0.6f));
            g.fillRect (box.expanded (1.0f));
            g.setColour (hovered ? theme::colours::text : theme::colours::muted);
            g.fillRect (box);
        }

        // Name on a dark tab, with clip settings when they differ from defaults.
        const float maxTabWidth = r.getWidth() - 2.0f;
        const juce::Rectangle<float> maxTab (r.getX() + 1.0f, r.getY() + 1.0f, maxTabWidth, 13.0f);
        if (maxTab.isEmpty() || ! g.clipRegionIntersects (maxTab.getSmallestIntegerContainer()))
            return;

        constexpr float textInset = 4.0f;
        const bool roomForText = maxTabWidth > 2.0f * textInset;
        float tabWidth = maxTabWidth;
        juce::String name;

        if (roomForText)
        {
            name = ((bool) clip["bounceMuted"] ? TRANS ("Muted") + juce::String::fromUTF8 (" · ") : juce::String()) + assetName (hash);
            if (clip.hasProperty ("compGroup"))
                name = TRANS ("Take") + " " + juce::String (1 + (int) clip["compPass"]) + juce::String::fromUTF8 ("  ·  ") + name;
            const auto gain = getClipGainDb (clip);
            const auto pitch = getClipPitch (clip);
            const auto speed = getClipSpeed (clip);

            if (std::abs (gain) > 0.05)
                name << "  " << (gain > 0.0 ? "+" : "") << juce::String (gain, 1) << " dB";

            if (std::abs (pitch) > 0.005)
                name << "  " << (pitch > 0.0 ? "+" : "") << juce::String (pitch, std::abs (std::fmod (pitch, 1.0)) < 0.005 ? 0 : 2) << " st";

            if (std::abs (speed - 1.0) > 1.0e-4)
                name << "  " << juce::String (juce::roundToInt (speed * 100.0)) << "%";

            g.setFont (theme::ui (10.5f, theme::Weight::semibold));
            constexpr float namePadding = 12.0f;
            if (maxTabWidth > namePadding)
                tabWidth = juce::jmin (maxTabWidth, juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), name) + namePadding);
        }

        const auto tab = maxTab.withWidth (tabWidth);
        g.setColour (solid ? colour : colour.interpolatedWith (theme::colours::lcd, 0.63f));
        g.fillRoundedRectangle (tab, theme::studio::medium);

        if (roomForText)
        {
            drawLabel (g, name, g.getCurrentFont(), solid ? print : theme::colours::text, tab.reduced (textInset, 0.0f).toNearestInt());
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        lastMouse = e.position;
        sendPointer (e.position);
        auto c = clipAt (e.position);
        setHoverClip (isAudioClip (c) ? c : juce::ValueTree());

        if (owner.sliceTool)
        {
            setMouseCursor (juce::MouseCursor::CrosshairCursor);
            return;
        }

        const bool onEdge = c.isValid() && (fadeHandleAt (c, e.position) != FadeHandle::none
                                             || e.position.x > clipBounds (c).getRight() - 6.0f
                                             || (! isAutomationClip (c) && e.position.x < clipBounds (c).getX() + 6.0f));
        setMouseCursor (onEdge ? juce::MouseCursor::LeftRightResizeCursor
                               : c.isValid() ? juce::MouseCursor::DraggingHandCursor
                                             : juce::MouseCursor::NormalCursor);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        state.session.setMyCursor ({}, 0.0, 0.0);   // (the others stop seeing it)

        setHoverClip ({});
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        const int cmd = juce::ModifierKeys::commandModifier;
        auto is = [&key] (int code, int mods = 0) { return key == juce::KeyPress (code, mods, 0); };

        if (is ('a', cmd))   { selectAll(); return true; }
        if (is ('d', cmd))   { clearSelection(); return true; }
        if (is ('c', cmd))   return copySelection (false);
        if (is ('x', cmd))   return copySelection (true);
        if (is ('v', cmd))   return paste();
        if (is ('b', cmd))   return duplicateSelection();

        if ((is (juce::KeyPress::deleteKey) || is (juce::KeyPress::backspaceKey)) && deleteSelection())
            return true;

        if (is (juce::KeyPress::escapeKey) && ! selected.isEmpty())
        {
            clearSelection();
            return true;
        }

        // FL's tool keys (only without Ctrl/Alt, so the app's shortcuts still work).
        if (key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
            return false;

        if (key.getTextCharacter() == 'p' || key.getTextCharacter() == 'P')   { owner.setSliceTool (false); return true; }
        if (key.getTextCharacter() == 'c' || key.getTextCharacter() == 'C')   { owner.setSliceTool (true); return true; }
        return false;
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        auto hit = clipAt (e.position);

        if (owner.sliceTool || ! hit.isValid())
            return;

        if (isAudioClip (hit))
        {
            owner.showClipProperties (hit[ids::sid].toString(), localAreaToGlobal (clipBounds (hit).toNearestInt()));
        }
        else if (! isAutomationClip (hit))
        {
            // A pattern: its notes full screen, on the instrument you last edited in it.
            state.viewPattern (hit[ids::pattern].toString());

            if (state.onSelectionChanged)
                state.onSelectionChanged();

            if (state.showPianoRollFullScreen)
                state.showPianoRollFullScreen();
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        auto* edit = state.getEdit();
        dragClip = {};
        moved = false;

        if (edit == nullptr)
            return;

        state.beginAction();
        auto hit = clipAt (e.position);
        grabKeyboardFocus();   // P / C pick the tool

        // A group's header row: nothing goes there (its tracks are below it, or folded away).
        if (! hit.isValid() && isGroupRowAt (e.position.y))
            return;

        if (e.mods.isPopupMenu())
        {
            // On a clip's name strip: its menu (rename, colour, insert...). Elsewhere: delete, like FL
            // (a selected clip: the whole selection).
            if (hit.isValid() && ! isAutomationClip (hit) && e.position.y < clipBounds (hit).getY() + 16.0f)
            {
                showClipMenu (hit, sliceBeatAt (e));
                return;
            }

            if (hit.isValid() && selected.contains (hit[ids::sid].toString()))
                deleteSelection();
            else if (hit.isValid())
                removeClip (*edit, hit);

            repaint();
            return;
        }

        group.clear();
        copyOnDrag = copiesMade = false;

        if (! owner.sliceTool)
        {
            // Ctrl + click on a clip: add it to the selection or take it out.
            if (hit.isValid() && e.mods.isCommandDown())
            {
                const auto sid = hit[ids::sid].toString();

                if (selected.contains (sid)) selected.removeString (sid);
                else                         selected.add (sid);

                repaintEditArea (clipBounds (hit));
                return;
            }

            // Ctrl + drag on empty space: a box that selects (Shift: adds to the selection).
            if (! hit.isValid() && e.mods.isCommandDown())
            {
                marquee = true;
                marqueeBase = e.mods.isShiftDown() ? selected : juce::StringArray();
                marqueeArea = { e.position, e.position };
                if (! e.mods.isShiftDown())
                    clearSelection();
                return;
            }

            // A click on empty space with clips selected only lets go of them.
            if (! hit.isValid() && ! selected.isEmpty())
            {
                clearSelection();
                return;
            }

            // A click on a clip that isn't selected: the selection goes, this clip is worked on alone.
            if (hit.isValid() && ! selected.contains (hit[ids::sid].toString()))
                clearSelection();
        }

        if (owner.sliceTool)
        {
            // Slice: a cut line from here; let go to cut every clip it crosses.
            slice = { true, sliceBeatAt (e), laneAtY (e.position.y), laneAtY (e.position.y) };
            repaint();
            return;
        }

        if (hit.isValid())
        {
            dragClip = hit;
            const auto bounds = clipBounds (hit);
            const auto fade = fadeHandleAt (hit, e.position);
            dragMode = fade == FadeHandle::in ? DragMode::fadeIn
                     : fade == FadeHandle::out ? DragMode::fadeOut
                     : e.position.x > bounds.getRight() - 6.0f ? (isAudioClip (hit) && e.mods.isAltDown() ? DragMode::stretch : DragMode::resize)
                     : (! isAutomationClip (hit) && e.position.x < bounds.getX() + 6.0f) ? DragMode::trimStart
                     : DragMode::move;
            grabStart = hit[ids::start];
            grabLane = hit[ids::lane];
            grabBeat = beatAtX (e.position.x);
            grabOffset = isAudioClip (hit) ? (double) hit[ids::offset] : getPatternOffset (hit);
            grabDuration = isAudioClip (hit) ? (double) hit[ids::duration] : getClipLength (*edit, hit);
            grabSpeed = getClipSpeed (hit);
            clickedExisting = true;

            if (dragMode == DragMode::move)
            {
                // Moving: the whole selection if this clip is in it, else just this one.
                if (selected.contains (hit[ids::sid].toString()))
                    for (auto& c : selectedClips())
                        group.push_back ({ c, (double) c[ids::start], (int) c[ids::lane] });
                else
                    group.push_back ({ hit, grabStart, grabLane });

                copyOnDrag = e.mods.isShiftDown();
            }
        }
        else
        {
            // Place what is selected: an audio channel's file, or else the viewed pattern.
            if (auto* audio = state.getPlaceAudioChannel())
            {
                dragClip = placeAudioChannel (*edit, *audio, laneAtY (e.position.y), snap (beatAtX (e.position.x)));

                // (2.3.1) The clip you clicked last, if it is this sound: the copy is cut
                // the same way, with its volume, fades, pitch and speed.
                if (dragClip.isValid())
                    for (auto& source : getClips (*edit))
                        if (source[ids::sid].toString() == state.placeAudioClip && source != dragClip && isAudioClip (source)
                              && source[ids::ch].toString() == dragClip[ids::ch].toString())
                        {
                            for (auto* id : { &ids::offset, &ids::duration, &ids::gain, &ids::pitch, &ids::speed, &ids::smode, &ids::fi, &ids::fo })
                                if (source.hasProperty (*id))
                                    dragClip.setProperty (*id, source[*id], &edit->getUndoManager());

                            break;
                        }
            }
            else
            {
                auto pattern = state.getPattern();

                if (! pattern.isValid())
                    return;

                dragClip = addClip (*edit, pattern[ids::sid].toString(), laneAtY (e.position.y), snap (beatAtX (e.position.x)));
            }

            if (! dragClip.isValid())
                return;

            dragMode = DragMode::move;
            grabStart = dragClip[ids::start];
            grabLane = -1;   // new: its track decides its insert in any case
            grabBeat = beatAtX (e.position.x);
            clickedExisting = false;
            repaint();
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        sendPointer (e.position);

        auto* edit = state.getEdit();
        lastMouse = e.position;

        if (marquee)
        {
            const auto before = marqueeArea;
            marqueeArea = juce::Rectangle<float> (e.mouseDownPosition, e.position);
            const auto previous = std::move (selected);
            selected = marqueeBase;

            if (edit != nullptr)
                for (auto& c : getClips (*edit))
                {
                    const auto bounds = clipBounds (c);
                    const auto sid = c[ids::sid].toString();
                    if (! owner.isLaneHidden (c[ids::lane]) && bounds.intersects (marqueeArea))
                        selected.addIfNotAlreadyThere (sid);

                    if (previous.contains (sid) != selected.contains (sid))
                        repaintEditArea (bounds);
                }

            repaintEditAreas (before, marqueeArea);
            return;
        }

        if (slice.active)
        {
            const int lane = laneAtY (e.position.y);

            if (lane != slice.lane2)
            {
                slice.lane2 = lane;
                repaint();
            }

            return;
        }

        if (edit == nullptr || ! dragClip.isValid() || e.getDistanceFromDragStart() < 3)
            return;

        moved = true;
        holdCompile (true);
        auto* um = &edit->getUndoManager();

        std::optional<int> oldEndX;
        const auto songEndX = [&] { return (int) xForBeat (getSongLengthBeats (*edit)); };
        const juce::ScopeGuard repaintEnd { [&]
        {
            if (! oldEndX.has_value())
                return;

            const int newEndX = songEndX();
            if (newEndX != *oldEndX)
            {
                const auto view = owner.viewport->getViewArea();
                for (int x : { *oldEndX, newEndX })
                    repaint (juce::Rectangle<int> (x - 1, view.getY(), 3, view.getHeight()).getIntersection (view));
            }
        } };
        const auto changeClip = [&] (const juce::ValueTree& clip, auto change)
        {
            if (! oldEndX.has_value())
                oldEndX = songEndX();

            const auto before = clipBounds (clip);
            change();
            repaintEditAreas (before, clipBounds (clip));
        };

        if (dragMode == DragMode::fadeIn || dragMode == DragMode::fadeOut)
        {
            // Fades follow the mouse freely (no grid), in seconds.
            const double startSeconds = beatsToSeconds (*edit, dragClip[ids::start]);
            const double endSeconds = startSeconds + (double) dragClip[ids::duration];
            const double mouseSeconds = beatsToSeconds (*edit, beatAtX (e.position.x));

            if (dragMode == DragMode::fadeIn)
                setClipFades (*edit, dragClip, mouseSeconds - startSeconds, getClipFadeOut (dragClip));
            else
                setClipFades (*edit, dragClip, getClipFadeIn (dragClip), endSeconds - mouseSeconds);

            repaintEditArea (clipBounds (dragClip));
            return;
        }

        if (dragMode == DragMode::stretch)
        {
            // Alt + right edge: the same part of the file over a new length (time-stretch).
            const double startSeconds = beatsToSeconds (*edit, grabStart);
            const double endBeat = e.mods.isShiftDown() ? beatAtX (e.position.x) : snapNearest (beatAtX (e.position.x));
            const double newDuration = juce::jmax (0.05, beatsToSeconds (*edit, endBeat) - startSeconds);
            const double used = grabDuration * grabSpeed;   // seconds of the file
            const double speed = juce::jlimit (minClipSpeed, maxClipSpeed, used / newDuration);

            if (std::abs (speed - getClipSpeed (dragClip)) > 1.0e-6)
                changeClip (dragClip, [&]
                {
                    if (std::abs (speed - 1.0) < 1.0e-6) dragClip.removeProperty (ids::speed, um);
                    else                                 dragClip.setProperty (ids::speed, speed, um);

                    dragClip.setProperty (ids::duration, used / speed, um);
                    setClipFades (*edit, dragClip, getClipFadeIn (dragClip), getClipFadeOut (dragClip));
                });

            return;
        }

        const auto moveClip = [&] (juce::ValueTree& clip, double start, int lane)
        {
            const bool startChanged = std::abs (start - (double) clip[ids::start]) > 1.0e-6;
            const bool laneChanged = lane != (int) clip[ids::lane];
            if (startChanged || laneChanged)
                changeClip (clip, [&]
                {
                    if (startChanged) clip.setProperty (ids::start, start, um);
                    if (laneChanged)  clip.setProperty (ids::lane, lane, um);
                });
        };

        if (dragMode == DragMode::move && ! group.empty())
        {
            // Shift: the clips stay where they were as copies, the dragged ones move on.
            if (copyOnDrag && ! copiesMade)
            {
                copiesMade = true;

                for (auto& g : group)
                    if (auto copy = copyClip (*edit, g.clip, g.lane, g.start); copy.isValid())
                        repaintEditArea (clipBounds (copy));
            }

            // One shift for the whole group: the grabbed clip snaps, the others keep their distance.
            double minStart = 1.0e12;
            int minLane = numLanes, maxLane = 0;

            for (auto& g : group)
            {
                minStart = juce::jmin (minStart, g.start);
                minLane = juce::jmin (minLane, g.lane);
                maxLane = juce::jmax (maxLane, g.lane);
            }

            const double shift = juce::jmax (-minStart, snapNearest (grabStart + beatAtX (e.position.x) - grabBeat) - grabStart);
            const int mouseLane = laneAtY (e.position.y);
            const int laneShift = mouseLane < 0 ? 0 : juce::jlimit (-minLane, numLanes - 1 - maxLane, mouseLane - grabLane);

            for (auto& g : group)
                moveClip (g.clip, g.start + shift, g.lane + laneShift);
        }
        else if (dragMode == DragMode::move)
        {
            const double newStart = juce::jmax (0.0, snapNearest (grabStart + beatAtX (e.position.x) - grabBeat));
            const int newLane = laneAtY (e.position.y);

            moveClip (dragClip, newStart, newLane);
        }
        else if (isAudioClip (dragClip))
        {
            // Audio clips are trimmed in seconds, so tempo changes never stretch them.
            // (With a speed change, a second on the timeline is `speed` seconds of the file.)
            const double fileSeconds = juce::jmax (0.05, getAssetSeconds (*edit, dragClip[ids::asset].toString()));
            const double startSeconds = beatsToSeconds (*edit, grabStart);

            if (dragMode == DragMode::resize)
            {
                const double endBeat = snapNearest (beatAtX (e.position.x));
                const double duration = juce::jlimit (minTrimSeconds, juce::jmax (minTrimSeconds, (fileSeconds - grabOffset) / grabSpeed),
                                                      beatsToSeconds (*edit, endBeat) - startSeconds);

                if (std::abs (duration - (double) dragClip[ids::duration]) > 1.0e-6)
                    changeClip (dragClip, [&] { dragClip.setProperty (ids::duration, duration, um); });
            }
            else   // trimStart: move the left edge, keeping the right edge where it is
            {
                const double endSeconds = startSeconds + grabDuration;
                double newStartSeconds = beatsToSeconds (*edit, snapNearest (beatAtX (e.position.x)));
                newStartSeconds = juce::jlimit (startSeconds - grabOffset / grabSpeed, endSeconds - minTrimSeconds, newStartSeconds);
                newStartSeconds = juce::jmax (0.0, newStartSeconds);

                const double newOffset = grabOffset + (newStartSeconds - startSeconds) * grabSpeed;
                const double newStart = secondsToBeats (*edit, newStartSeconds);

                if (std::abs (newStart - (double) dragClip[ids::start]) > 1.0e-6)
                    changeClip (dragClip, [&]
                    {
                        dragClip.setProperty (ids::start, newStart, um);
                        dragClip.setProperty (ids::offset, juce::jmax (0.0, newOffset), um);
                        dragClip.setProperty (ids::duration, endSeconds - newStartSeconds, um);
                    });
            }
        }
        else if (dragMode == DragMode::trimStart && ! isAutomationClip (dragClip))
        {
            // A pattern clip's left edge: it starts later (or earlier) in its pattern,
            // its right edge stays put. It can't start before the pattern does.
            const double end = grabStart + grabDuration;
            const double newStart = juce::jlimit (juce::jmax (0.0, grabStart - grabOffset), end - stepBeats,
                                                  snapNearest (beatAtX (e.position.x)));

            if (std::abs (newStart - (double) dragClip[ids::start]) > 1.0e-6)
                changeClip (dragClip, [&]
                {
                    const double newOffset = juce::jmax (0.0, grabOffset + (newStart - grabStart));
                    dragClip.setProperty (ids::start, newStart, um);
                    dragClip.setProperty (ids::length, end - newStart, um);

                    if (newOffset < 1.0e-6) dragClip.removeProperty (ids::poff, um);
                    else                    dragClip.setProperty (ids::poff, newOffset, um);
                });
        }
        else
        {
            const double start = dragClip[ids::start];
            const double end = juce::jmax (start + stepBeats, snapNearest (beatAtX (e.position.x)));

            if (std::abs (end - start - getClipLength (*edit, dragClip)) > 1.0e-6)
                changeClip (dragClip, [&] { dragClip.setProperty (ids::length, end - start, um); });
        }
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        // (after the changes below, which may route a moved take: one compile for all of it)
        const juce::ScopeGuard letGo { [this] { holdCompile (false); } };

        if (marquee)
        {
            marquee = false;
            repaintEditArea (marqueeArea);
            return;
        }

        // A moved group: takes that changed track play through that track's insert.
        if (group.size() > 1 || (group.size() == 1 && copiesMade))
        {
            bool routed = false;
            for (auto& g : group)
                if (isAudioClip (g.clip) && (int) g.clip[ids::lane] != g.lane)
                {
                    routeTakeAndTell (state, g.clip);
                    routed = true;
                }

            group.clear();
            dragClip = {};
            if (routed)
                repaint();
            return;
        }

        group.clear();

        if (slice.active)
        {
            slice.active = false;

            if (cutAcross (slice.beat, slice.lane1, slice.lane2) > 0 && state.onSelectionChanged)
                state.onSelectionChanged();

            repaint();
            return;
        }

        // A trimmed audio clip keeps its fades inside it.
        if (auto* edit = state.getEdit(); edit != nullptr && dragClip.isValid() && isAudioClip (dragClip) && moved)
        {
            setClipFades (*edit, dragClip, getClipFadeIn (dragClip), getClipFadeOut (dragClip));
            repaintEditArea (clipBounds (dragClip));
        }

        // A take put on (or moved to) a track that sends takes to an insert plays through it.
        if (dragClip.isValid() && isAudioClip (dragClip) && (int) dragClip[ids::lane] != grabLane)
            routeTakeAndTell (state, dragClip);

        // A click (no drag) on a clip opens its pattern for editing, or selects
        // an audio clip's channel.
        if (dragClip.isValid() && clickedExisting && ! moved)
        {
            if (isAutomationClip (dragClip))
            {
                state.selectedAutomation = dragClip[ids::sid].toString();
                dragClip = {};

                if (state.onAutomationSelected)
                    state.onAutomationSelected();

                return;
            }

            if (isAudioClip (dragClip))
            {
                state.selectedChannel = dragClip[ids::ch].toString();
                state.placeAudioChannel = state.selectedChannel;
                state.placeAudioClip = dragClip[ids::sid].toString();   // a click on empty space places a copy of this clip
            }
            else
            {
                // A pattern opens in the piano roll, on the instrument you last edited in it.
                state.viewPattern (dragClip[ids::pattern].toString());

                if (state.showPianoRoll)
                    state.showPianoRoll();
            }

            if (state.onSelectionChanged)
                state.onSelectionChanged();
        }

        dragClip = {};
    }

    static constexpr int moveToFirstID = 5000;   // "Move to" items: this + the track

    /** Right-click on a clip's name: pattern (rename, colour, make unique, delete) or
        audio take (insert, rename, delete). */
    void showClipMenu (juce::ValueTree clip, double atBeat)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        juce::PopupMenu m;
        const auto clipSid = clip[ids::sid].toString();

        juce::PopupMenu quick;
        quick.addItem (71, TRANS ("Without effects (Dry)"));
        quick.addItem (72, TRANS ("With effects (Wet)"));
        quick.addItem (73, TRANS ("With effects and sends (Wet)"));
        m.addSubMenu (TRANS ("Quickly bounce to audio"), quick, ! state.session.isProjectInSafeMode()
                      && ! state.session.isRecording() && (! owner.bouncer || ! owner.bouncer->isRunning())
                      && ! clip.hasProperty ("compGroup") && ! (bool) clip["bounceMuted"]);
        m.addItem (74, (bool) clip["bounceMuted"] ? TRANS ("Unmute clip") : TRANS ("Mute clip"), ! clip.hasProperty ("compGroup"));

        if (isAudioClip (clip))
        {
            auto* channel = findChannel (*edit, clip[ids::ch].toString());
            const auto hash = clip[ids::asset].toString();
            if (clip.hasProperty ("compGroup"))
                m.addItem (11, TRANS ("Loop takes: listen and comp..."));
            m.addSectionHeader (getAssetName (*edit, hash));

            if (channel != nullptr)
            {
                // The insert this take plays through (its channel's route).
                juce::PopupMenu inserts;
                inserts.addItem (10, TRANS ("Master"), true, resolveRoute (*edit, *channel) == nullptr);
                auto list = getInserts (*edit);

                for (int i = 0; i < list.size(); ++i)
                    inserts.addItem (100 + i, juce::String (i + 1) + "  " + list[i]->getName(),
                                     canRouteTo (*edit, *channel, list[i]->itemID.toString()),
                                     getRoute (*channel) == list[i]->itemID.toString());

                auto* now = resolveRoute (*edit, *channel);
                m.addSubMenu (TRANS ("Insert") + ": " + (now != nullptr ? now->getName() : TRANS ("Master")), inserts);
            }

            m.addSubMenu (TRANS ("Move to"), moveToMenu (*edit, clip[ids::lane], moveToFirstID));
            m.addItem (8, TRANS ("Make unique (its own channel, so it can use another insert)"),
                       channel != nullptr && countClipsOfChannel (*edit, getChannelID (*channel)) > 1);
            m.addItem (5, TRANS ("Properties (volume, fades, pitch, speed)..."));
            m.addItem (18650, TRANS ("Clip gain and word effects..."),
                       ! state.session.isRecording() && state.session.getAssetStore().has (hash));
            m.addItem (6, TRANS ("Cut here"));
            m.addItem (9, TRANS ("Strip silence (cut the quiet parts out)"));
            m.addItem (7, TRANS ("Bounce to audio (apply its fades, volume, pitch and speed)"), ! owner.state.session.isProjectInSafeMode() && (owner.bouncer == nullptr || ! owner.bouncer->isRunning()));
            m.addItem (2, TRANS ("Rename..."));
            m.addSeparator();
            m.addItem (3, TRANS ("Delete this clip"));
        }
        else
        {
            auto pattern = findPattern (*edit, clip[ids::pattern].toString());

            if (! pattern.isValid())
                return;

            m.addSectionHeader (pattern[ids::name].toString());
            m.addItem (1, TRANS ("Rename..."));
            const auto c = pattern[ids::colour].toString();
            m.addSubMenu (TRANS ("Colour"), colourMenu (200, 299, TRANS ("Default colour"),
                                                        c.isNotEmpty() ? juce::Colour::fromString (c) : juce::Colours::transparentBlack));
            m.addSubMenu (TRANS ("Move to"), moveToMenu (*edit, clip[ids::lane], moveToFirstID));
            m.addItem (4, TRANS ("Make unique (a copy of the pattern for this clip only)"));
            m.addItem (6, TRANS ("Cut here"));
            m.addItem (7, TRANS ("Bounce to audio (one audio clip per channel)"), ! owner.state.session.isProjectInSafeMode() && (owner.bouncer == nullptr || ! owner.bouncer->isRunning()));
            m.addSeparator();
            m.addItem (3, TRANS ("Delete this clip"));
        }

        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                         [safe = juce::Component::SafePointer<Lanes> (this), clipSid, atBeat] (int r)
        {
            if (safe == nullptr || r == 0)
                return;

            auto& st = safe->state;
            auto* e = st.getEdit();
            juce::ValueTree target;

            if (e != nullptr)
                for (auto& cl : getClips (*e))
                    if (cl[ids::sid].toString() == clipSid)
                        target = cl;

            if (! target.isValid())
                return;   // deleted meanwhile (by you or someone else)

            auto* um = &e->getUndoManager();
            auto pattern = findPattern (*e, target[ids::pattern].toString());
            auto* channel = findChannel (*e, target[ids::ch].toString());

            if (r == 18650 && isAudioClip (target))
            {
                auto panel = std::make_unique<vocal::VocalPanel> (st.session, target);
                auto* top = safe->getTopLevelComponent();
                auto area = safe->localAreaToGlobal (safe->clipBounds (target).toNearestInt());
                juce::CallOutBox::launchAsynchronously (std::move (panel), top != nullptr ? top->getLocalArea (nullptr, area) : area, top);
                return;
            }
            if (r >= moveToFirstID)
            {
                // Move to: straight up or down to that track, in time where it is (the
                // whole selection, if this clip is part of it).
                st.beginAction();
                const int lane = r - moveToFirstID;

                if (safe->selected.contains (clipSid))
                {
                    for (auto& cl : getClips (*e))
                        if (safe->selected.contains (cl[ids::sid].toString()))
                            moveClipToLane (st, cl, lane);
                }
                else
                {
                    moveClipToLane (st, target, lane);
                }
            }
            else if (r == 3)
            {
                st.beginAction();
                removeClip (*e, target);
            }
            else if (r == 5)
            {
                safe->owner.showClipProperties (clipSid, safe->localAreaToGlobal (safe->clipBounds (target).toNearestInt()));
            }
            else if (r == 6)
            {
                st.beginAction();
                splitClip (*e, target, atBeat);
            }
            else if (r == 74)
            {
                st.beginAction();
                if ((bool) target["bounceMuted"]) target.removeProperty ("bounceMuted", um);
                else target.setProperty ("bounceMuted", true, um);
            }
            else if (r >= 71 && r <= 73)
                safe->owner.bounceClip (clipSid, r == 71 ? Bouncer::Mode::dry : r == 72 ? Bouncer::Mode::wet : Bouncer::Mode::wetWithSends);
            else if (r == 7)
            {
                safe->owner.bounceClip (clipSid);
                return;
            }
            else if (r == 11 && isAudioClip (target) && target.hasProperty ("compGroup"))
            {
                auto panel = std::make_unique<vocal::CompPanel> (st.session, target["compGroup"].toString(), safe->owner.previewTake);
                auto* top = safe->getTopLevelComponent();
                auto area = safe->localAreaToGlobal (safe->clipBounds (target).toNearestInt());
                juce::CallOutBox::launchAsynchronously (std::move (panel), top != nullptr ? top->getLocalArea (nullptr, area) : area, top);
            }
            else if (r == 9 && isAudioClip (target))
            {
                stripSilence (st, target);
            }
            else if (r == 8 && isAudioClip (target))
            {
                st.beginAction();

                if (auto* copy = makeAudioClipUnique (*e, target))
                {
                    st.selectedChannel = getChannelID (*copy);
                    st.session.logMessage (TRANS ("This clip now has its own channel: {NAME}").replace ("{NAME}", copy->getName()));

                    if (st.onSelectionChanged)
                        st.onSelectionChanged();
                }
            }
            else if (r == 1 && pattern.isValid())
            {
                askForText (TRANS ("Rename pattern"), TRANS ("New name:"), pattern[ids::name].toString(), [safe, pattern] (juce::String name) mutable
                {
                    if (safe == nullptr || name.isEmpty() || ! pattern.getParent().isValid())
                        return;

                    if (auto* ed = safe->state.getEdit())
                    {
                        safe->state.beginAction();
                        pattern.setProperty (ids::name, name.substring (0, 40), &ed->getUndoManager());
                    }
                });
            }
            else if (r == 2 && isAudioClip (target))
            {
                const auto hash = target[ids::asset].toString();
                askForText (TRANS ("Rename audio"), TRANS ("New name:"), getAssetName (*e, hash).upToLastOccurrenceOf (".", false, false),
                            [safe, hash] (juce::String name)
                {
                    if (safe == nullptr || name.isEmpty())
                        return;

                    if (auto* ed = safe->state.getEdit())
                    {
                        safe->state.beginAction();
                        renameAsset (*ed, hash, name);
                    }
                });
            }
            else if (r == 4 && pattern.isValid())
            {
                st.beginAction();
                auto copy = clonePattern (*e, pattern);

                if (copy.isValid())
                {
                    target.setProperty (ids::pattern, copy[ids::sid].toString(), um);
                    st.viewedPattern = copy[ids::sid].toString();
                }
            }
            else if (r >= 200 && r <= 299 && pattern.isValid())
            {
                st.beginAction();

                if (r == 299)
                    pattern.removeProperty (ids::colour, um);
                else if (r - 200 < (int) std::size (palette))
                    pattern.setProperty (ids::colour, palette[r - 200].colour.toString(), um);
            }
            else if ((r == 10 || r >= 100) && channel != nullptr)
            {
                st.beginAction();
                auto* insert = r == 10 ? nullptr : getInserts (*e)[r - 100];
                setRoute (*e, *channel, insert != nullptr ? insert->itemID.toString() : juce::String());
            }

            if (st.onSelectionChanged)
                st.onSelectionChanged();

            safe->repaint();
        });
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCommandDown())
            owner.setZoom (owner.pixelsPerBeat * (w.deltaY > 0 ? 1.15f : 1.0f / 1.15f), e.position.x);
        else
            Component::mouseWheelMove (e, w);
    }

private:
    Playlist& owner;
    EditorState& state;
    juce::ValueTree dragClip;
    struct DropPreview { int lane = -1; double beat = 0.0; juce::String kind, id; } dropPreview;
    std::map<juce::String, juce::Rectangle<float>> paintedClips;
    enum class DragMode { move, resize, trimStart, fadeIn, fadeOut, stretch } dragMode = DragMode::move;
    double grabStart = 0.0, grabBeat = 0.0, grabOffset = 0.0, grabDuration = 0.0, grabSpeed = 1.0;
    juce::ValueTree hoverClip;   // the audio clip under the mouse (its fade handles show)
    int grabLane = -1;
    bool moved = false, clickedExisting = false;

    //==============================================================================
    // Selection (this PC only, like FL / Pro Tools): Ctrl + drag on empty space draws a box,
    // Ctrl + click adds or removes one clip, Ctrl+A takes them all. Dragging one of them moves
    // them all; Shift while dragging leaves a copy behind. Ctrl+C / X / V / B, Delete.
public:
    juce::StringArray selected;
private:
    struct Grabbed { juce::ValueTree clip; double start; int lane; };
    std::vector<Grabbed> group;            // the clips a move drags (one, or the selection)
    bool copyOnDrag = false, copiesMade = false;
    bool marquee = false;
    juce::Rectangle<float> marqueeArea;
    juce::StringArray marqueeBase;
    juce::Point<float> lastMouse { -1.0f, -1.0f };

    PlaylistClipboard& clipboard = playlistClipboard;

    void setHoverClip (const juce::ValueTree& clip)
    {
        if (clip == hoverClip)
            return;

        if (hoverClip.getParent().isValid())
            repaintEditArea (clipBounds (hoverClip));

        hoverClip = clip;
        if (hoverClip.isValid())
            repaintEditArea (clipBounds (hoverClip));
    }

    void clearSelection()
    {
        if (selected.isEmpty())
            return;

        for (const auto& clip : selectedClips())
            repaintEditArea (clipBounds (clip));

        selected.clear();
    }

    juce::Array<juce::ValueTree> selectedClips() const
    {
        juce::Array<juce::ValueTree> result;

        if (auto* edit = state.getEdit())
            for (auto& c : getClips (*edit))
                if (selected.contains (c[ids::sid].toString()))
                    result.add (c);

        return result;
    }

    void selectAll()
    {
        selected.clear();

        if (auto* edit = state.getEdit())
            for (auto& c : getClips (*edit))
                if (! owner.isLaneHidden (c[ids::lane]))
                    selected.add (c[ids::sid].toString());

        repaint();
    }

    bool copySelection (bool cut)
    {
        auto* edit = state.getEdit();
        auto clips = selectedClips();

        if (edit == nullptr || clips.isEmpty())
            return true;

        clipboard = PlaylistClipboard();
        clipboard.start = 1.0e12;
        clipboard.lane = numLanes;

        for (auto& c : clips)
        {
            clipboard.clips.push_back (c.createCopy());
            clipboard.start = juce::jmin (clipboard.start, (double) c[ids::start]);
            clipboard.lane = juce::jmin (clipboard.lane, (int) c[ids::lane]);
        }

        if (cut)
        {
            state.beginAction();

            for (auto& c : clips)
                removeClip (*edit, c);

            selected.clear();
        }

        state.session.logMessage (TRANS ("{N} clip(s) copied").replace ("{N}", juce::String ((int) clipboard.clips.size())));
        repaint();
        return true;
    }

    /** Puts copies of clips down, the first one at (beat, lane), the rest where they were
        relative to it. They become the selection. */
    void placeCopies (const std::vector<juce::ValueTree>& clips, double fromStart, int fromLane, double toBeat, int toLane)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr || clips.empty())
            return;

        int lowest = numLanes, highest = 0;

        for (auto& c : clips)
        {
            lowest = juce::jmin (lowest, (int) c[ids::lane]);
            highest = juce::jmax (highest, (int) c[ids::lane]);
        }

        // The whole group stays on the playlist's tracks.
        const int laneShift = juce::jlimit (-lowest, numLanes - 1 - highest, toLane - fromLane);
        state.beginAction();
        selected.clear();

        for (auto& c : clips)
        {
            auto copy = copyClip (*edit, c, (int) c[ids::lane] + laneShift, toBeat + ((double) c[ids::start] - fromStart));
            selected.add (copy[ids::sid].toString());

            if (isAudioClip (copy) && laneShift != 0)
                routeTakeAndTell (state, copy);
        }

        repaint();
    }

    bool paste()
    {
        if (clipboard.clips.empty())
            return true;

        // At the mouse if it's over the playlist (like Pro Tools' cursor), else at the song position.
        const bool atMouse = getLocalBounds().toFloat().contains (lastMouse) && isMouseOver (true);
        const double beat = atMouse ? snap (beatAtX (lastMouse.x)) : state.songStartBeat;
        const int lane = atMouse ? laneAtY (lastMouse.y) : clipboard.lane;
        placeCopies (clipboard.clips, clipboard.start, clipboard.lane, beat, lane < 0 ? clipboard.lane : lane);
        return true;
    }

    /** Ctrl+B: a copy of the selection right after it (FL): its span rounded up to whole bars. */
    bool duplicateSelection()
    {
        auto* edit = state.getEdit();
        auto clips = selectedClips();

        if (edit == nullptr || clips.isEmpty())
            return true;

        double start = 1.0e12, end = 0.0;
        int lane = numLanes;
        std::vector<juce::ValueTree> list;

        for (auto& c : clips)
        {
            start = juce::jmin (start, (double) c[ids::start]);
            end = juce::jmax (end, (double) c[ids::start] + getClipLength (*edit, c));
            lane = juce::jmin (lane, (int) c[ids::lane]);
            list.push_back (c);
        }

        const double bar = getBeatsPerBar (*edit);
        const double span = juce::jmax (1.0, std::ceil ((end - start) / bar - 1.0e-6)) * bar;
        placeCopies (list, start, lane, start + span, lane);
        return true;
    }

    bool deleteSelection()
    {
        auto* edit = state.getEdit();
        auto clips = selectedClips();

        if (edit == nullptr || clips.isEmpty())
            return false;

        state.beginAction();

        for (auto& c : clips)
            removeClip (*edit, c);

        selected.clear();
        repaint();
        return true;
    }
};

//==============================================================================
class Playlist::Ruler  : public juce::Component,
                         public juce::TooltipClient
{
public:
    Ruler (Playlist& p) : owner (p), state (p.state) { setOpaque (true); }

    static constexpr int barsH = Playlist::rulerBarsHeight;   // below it: the markers' strip

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::colours::wellAlt);
        g.setColour (theme::colours::line);
        g.fillRect (0, getHeight() - 1, getWidth(), 1);
        const int scrollX = owner.viewport->getViewPositionX();
        const float ppb = owner.pixelsPerBeat;
        const float barBeats = (float) state.getBeatsPerBar();
        const int firstBar = juce::jmax (0, (int) (scrollX / ppb / barBeats));
        const int lastBar = (int) ((scrollX + getWidth()) / ppb / barBeats) + 1;
        const float barPixels = ppb * barBeats;
        const int labelEvery = barPixels < 5.0f ? 32 : barPixels < 9.0f ? 16 : barPixels < 18.0f ? 8
                             : barPixels < 32.0f ? 4 : barPixels < 56.0f ? 2 : 1;
        const int lineEvery = barPixels < 4.0f ? 8 : barPixels < 8.0f ? 4 : barPixels < 14.0f ? 2 : 1;

        for (int bar = firstBar; bar <= lastBar; ++bar)
        {
            if (bar % lineEvery != 0 && bar % labelEvery != 0)
                continue;

            const float x = bar * barBeats * ppb - (float) scrollX;
            g.setColour (theme::colours::gridBar);
            g.drawVerticalLine ((int) x, 8.0f, (float) getHeight());

            if (bar % labelEvery == 0)
            {
                g.setFont (theme::mono (10.5f));
                g.setColour (theme::colours::muted);
                g.drawText (juce::String (bar + 1), (int) x + 3, 0, 40, barsH, juce::Justification::centredLeft);
            }
        }

        // Zoomed in: ticks for the beats and finer lines, labelled when there's room: "bar.beat",
        // and once a beat is wider than the screen, the time (to find a spot exactly).
        if (auto* edit = state.getEdit(); edit != nullptr && ppb >= 24.0f)
        {
            const double grid = juce::jmin (1.0, owner.gridBeats());
            const auto first = (juce::int64) std::floor (scrollX / ppb / grid);
            const auto last = (juce::int64) std::ceil ((scrollX + getWidth()) / ppb / grid);
            const auto perBeat = (juce::int64) juce::roundToInt (1.0 / grid);
            const double gridPixels = grid * ppb;
            const auto labelEvery = (juce::int64) juce::jmax (1.0, std::ceil (64.0 / gridPixels));

            g.setFont (theme::mono (9.5f));

            for (auto i = first; i <= last; ++i)
            {
                const double beat = (double) i * grid;
                const int bi = (int) std::floor (beat + 1.0e-9);

                if (i % perBeat == 0 && bi % (int) barBeats == 0)
                    continue;   // (the bar's own line and number)

                const float x = (float) (beat * ppb) - (float) scrollX;
                const bool onBeat = i % perBeat == 0;
                g.setColour (theme::colours::gridBar.withMultipliedAlpha (onBeat ? 0.9f : 0.6f));
                g.drawVerticalLine ((int) x, onBeat ? 12.0f : 15.0f, (float) barsH);

                if (i % labelEvery != 0)
                    continue;

                juce::String text;

                if (onBeat && ppb < 400.0f)
                    text << (bi / (int) barBeats + 1) << "." << (bi % (int) barBeats + 1);
                else if (ppb >= 400.0f)
                {
                    const double seconds = beatsToSeconds (*edit, beat);
                    text = juce::String ((int) (seconds / 60.0)) + ":" + juce::String (std::fmod (seconds, 60.0), 3).paddedLeft ('0', 6);
                }

                if (text.isNotEmpty())
                {
                    g.setColour (theme::colours::muted.withMultipliedAlpha (0.8f));
                    g.drawText (text, (int) x + 3, 0, 70, barsH - 6, juce::Justification::centredLeft);
                }
            }
        }

        const float mx = (float) (state.songStartBeat * ppb) - (float) scrollX;
        juce::Path tri;
        tri.addTriangle (mx - 6.0f, 2.0f, mx + 6.0f, 2.0f, mx, (float) barsH - 2.0f);
        g.setColour (theme::colours::green);
        g.fillPath (tri);

        // Red for punch, mint for loop recording, grey when inactive.
        const auto& punch = state.session.getRecorder().getPunch();

        if (punch.hasRange())
        {
            const float x1 = (float) (punch.inBeat * ppb) - (float) scrollX, x2 = (float) (punch.outBeat * ppb) - (float) scrollX;
            const bool loopRecording = state.session.getRecorder().isLoopEnabled();
            const auto colour = loopRecording ? theme::colours::mint : punch.on ? theme::colours::red : theme::colours::dim;
            const auto band = juce::Rectangle<float> (x1, 1.0f, x2 - x1, 7.0f);
            g.setColour (colour);
            g.fillRoundedRectangle (band, 2.5f);

            if (band.getWidth() > 34.0f)
            {
                g.setColour (theme::colours::accentText);
                g.setFont (theme::ui (8.5f, theme::Weight::bold));
                g.drawText (loopRecording ? "LOOP" : "PUNCH", band.toNearestInt(), juce::Justification::centred, false);
            }
        }

        // Tempo changes: an amber tag with the new tempo (a slope in front of it = a ramp).
        if (auto* edit = state.getEdit())
        {
            const auto changes = getTempoChanges (*edit);

            for (int i = 0; i < changes.size(); ++i)
            {
                const auto tag = tempoTagBounds (changes[i]);

                if (tag.getRight() < 0.0f || tag.getX() > (float) getWidth())
                    continue;

                // A thin line exactly where it changes (the tag sits beside a bar number).
                const float at = (float) (changes[i].beat * owner.pixelsPerBeat) - (float) owner.viewport->getViewPositionX();
                g.setColour (theme::colours::amber);
                g.fillRect (at, 8.0f, 1.0f, (float) barsH - 8.0f);
                g.setColour (theme::colours::amber.withAlpha (i == draggingTempo ? 1.0f : 0.85f));
                g.fillRoundedRectangle (tag, theme::studio::small);

                if (changes[i].ramp)
                {
                    juce::Path slope;
                    slope.addTriangle (tag.getX() - 9.0f, tag.getBottom(), tag.getX(), tag.getY(), tag.getX(), tag.getBottom());
                    g.fillPath (slope);
                }

                g.setColour (theme::colours::accentText);
                g.setFont (theme::mono (9.5f, true));
                g.drawText (bpmLabel (changes[i].bpm), tag.toNearestInt(), juce::Justification::centred, false);
            }
        }

        paintMarkers (g);

        const double playBeat = owner.shownPlayBeat;

        if (playBeat >= 0.0)
        {
            g.setColour (theme::colours::text);
            g.fillRect ((float) (playBeat * ppb) - (float) scrollX - 1.0f, 0.0f, 2.0f, (float) getHeight());
        }
    }

    //==============================================================================
    // Markers: flags in the strip under the bar numbers.
    static juce::Colour markerColour (const juce::ValueTree& m)
    {
        const auto c = getMarkerColour (m);
        return c.isTransparent() ? theme::mark() : c;
    }

    static juce::String markerLabel (const juce::ValueTree& m)
    {
        const auto t = m[ids::text].toString();
        return t.isNotEmpty() ? t : TRANS ("Marker");
    }

    juce::Rectangle<float> markerBounds (const juce::ValueTree& m) const
    {
        const float x = (float) (getMarkerBeat (m) * owner.pixelsPerBeat) - (float) owner.viewport->getViewPositionX();
        const float w = juce::jmin (180.0f, juce::GlyphArrangement::getStringWidth (theme::ui (10.0f, theme::Weight::semibold), markerLabel (m)) + 12.0f);
        return { x, (float) barsH + 1.0f, w, (float) (getHeight() - barsH) - 3.0f };
    }

    /** The marker under a point (the last drawn wins), or invalid. */
    juce::ValueTree markerAt (juce::Point<float> p) const
    {
        if (p.y < (float) barsH)
            return {};

        if (auto* edit = state.getEdit())
        {
            const auto markers = getMarkers (*edit);

            for (int i = markers.size(); --i >= 0;)
                if (markerBounds (markers[i]).expanded (2.0f, 0.0f).contains (p))
                    return markers[i];
        }

        return {};
    }

    void paintMarkers (juce::Graphics& g)
    {
        g.setColour (theme::colours::well);
        g.fillRect (0, barsH, getWidth(), getHeight() - barsH - 1);

        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        for (auto& m : getMarkers (*edit))
        {
            const auto r = markerBounds (m);

            if (r.getRight() < 0.0f || r.getX() > (float) getWidth())
                continue;

            const auto c = markerColour (m);
            const bool dragged = m[ids::sid].toString() == draggingMarker;
            g.setColour (c.withAlpha (dragged ? 0.5f : 0.28f));
            g.fillRoundedRectangle (r, theme::studio::small);
            g.setColour (c);
            g.fillRect (r.getX(), r.getY() - 1.0f, 2.0f, r.getHeight() + 2.0f);   // the exact spot
            g.setColour (theme::colours::text);
            g.setFont (theme::ui (10.0f, theme::Weight::semibold));
            g.drawText (markerLabel (m), r.withTrimmedLeft (6.0f).toNearestInt(), juce::Justification::centredLeft, true);
        }
    }

    juce::String getTooltip() override
    {
        const auto p = getMouseXYRelative().toFloat();

        if (auto m = markerAt (p); m.isValid())
        {
            const auto who = m[ids::author].toString();
            return markerLabel (m) + (who.isNotEmpty() ? "  (" + TRANS ("by") + " " + who + ")" : juce::String())
                 + "\n" + TRANS ("Click: play from here. Drag: move. Double-click: edit. Right-click: colour, delete");
        }

        if (p.y >= (float) barsH)
            return TRANS ("Markers: double-click (or right-click) here to add one - everyone sees it");

        return TRANS ("Click: where SONG mode starts. Right-click: tempo change, marker, punch in / out. Ctrl + drag: punch range. Wheel: zoom");
    }

    /** Asks for a marker's text: a new marker at a beat (sid ""), or an existing one. */
    void askMarker (const juce::String& sid, double beat)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        const auto existing = findMarker (*edit, sid);
        auto* w = new juce::AlertWindow (existing.isValid() ? TRANS ("Edit marker") : TRANS ("New marker"),
                                         TRANS ("A note everyone sees on the ruler (\"drop\", \"verse 2\", \"fix the hats here\")")
                                           + (existing.isValid() ? "\n" + TRANS ("Empty = delete the marker") : juce::String()),
                                         juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
        w->addTextEditor ("text", existing[ids::text].toString());
        w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
        w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
        w->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<Ruler> (this), w, sid, beat] (int r)
        {
            if (safe == nullptr || r != 1)
                return;

            auto& st = safe->state;
            auto* ed = st.getEdit();

            if (ed == nullptr)
                return;

            const auto text = w->getTextEditorContents ("text").trim();
            auto m = findMarker (*ed, sid);
            st.beginAction();

            if (m.isValid())
            {
                if (text.isEmpty())
                    removeMarker (*ed, m);
                else
                    setMarkerText (*ed, m, text);
            }
            else if (sid.isEmpty() && text.isNotEmpty())
            {
                addMarker (*ed, beat, text, st.session.getUserName());
            }

            safe->owner.repaint();
            safe->owner.lanes->repaint();
            safe->repaint();
        }), true);
    }

    void showMarkerMenu (const juce::ValueTree& marker)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        const auto sid = marker[ids::sid].toString();
        juce::PopupMenu m;
        m.addSectionHeader (markerLabel (marker));
        m.addItem (1, TRANS ("Play from here"));
        m.addItem (2, TRANS ("Edit text..."));
        m.addSubMenu (TRANS ("Colour"), colourMenu (200, 299, TRANS ("Default colour"), getMarkerColour (marker)));
        m.addSeparator();
        m.addItem (3, TRANS ("Delete marker"));

        if (const auto who = marker[ids::author].toString(); who.isNotEmpty())
            m.addItem (-1, TRANS ("Added by") + " " + who, false);

        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                         [safe = juce::Component::SafePointer<Ruler> (this), sid] (int r)
        {
            if (safe == nullptr || r == 0)
                return;

            auto& st = safe->state;
            auto* e = st.getEdit();
            auto mk = e != nullptr ? findMarker (*e, sid) : juce::ValueTree();

            if (! mk.isValid())
                return;

            if (r == 1) { safe->jumpTo (getMarkerBeat (mk)); return; }
            if (r == 2) { safe->askMarker (sid, 0.0); return; }

            st.beginAction();

            if (r == 3)
                removeMarker (*e, mk);
            else if (r >= 200 && r <= 299)
                setMarkerColour (*e, mk, r == 299 || r - 200 >= (int) std::size (palette) ? juce::Colours::transparentBlack
                                                                                           : palette[r - 200].colour);

            safe->owner.repaint();
            safe->owner.lanes->repaint();
            safe->repaint();
        });
    }

    /** Moves the song start marker there (and the playhead, if the song is playing). */
    void jumpTo (double beat)
    {
        state.songStartBeat = juce::jmax (0.0, beat);

        if (state.session.isSongMode())
            if (auto* edit = state.getEdit())
                if (edit->getTransport().isPlaying())
                    state.session.seek (state.beatsToSeconds (state.songStartBeat));

        owner.repaint();
        owner.lanes->repaint();
        repaint();
    }

    juce::String draggingMarker;
    bool markerMoved = false;

    static juce::String bpmLabel (double bpm)
    {
        return std::abs (bpm - std::round (bpm)) < 0.005 ? juce::String (juce::roundToInt (bpm)) : juce::String (bpm, 1);
    }

    juce::Rectangle<float> tempoTagBounds (const TempoChange& t) const
    {
        float x = (float) (t.beat * owner.pixelsPerBeat) - (float) owner.viewport->getViewPositionX();
        const float w = juce::GlyphArrangement::getStringWidth (theme::mono (9.5f, true), bpmLabel (t.bpm)) + 8.0f;

        // On a bar line: beside the bar's number (which is drawn there).
        const double barBeats = state.getBeatsPerBar();
        const double bar = t.beat / barBeats;

        if (std::abs (bar - std::round (bar)) < 1.0e-6)
            x += juce::GlyphArrangement::getStringWidth (theme::mono (10.5f), juce::String ((int) std::round (bar) + 1)) + 6.0f;

        return { x + 1.0f, 9.0f, w, (float) barsH - 10.0f };
    }

    /** The tempo change whose tag is under this point, or -1. */
    int tempoAt (juce::Point<float> p) const
    {
        if (auto* edit = state.getEdit())
        {
            const auto changes = getTempoChanges (*edit);

            for (int i = changes.size(); --i >= 0;)
                if (tempoTagBounds (changes[i]).expanded (2.0f, 6.0f).contains (p))
                    return i;
        }

        return -1;
    }

    void askTempo (int index, double beat)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        const auto changes = getTempoChanges (*edit);
        const bool isNew = ! juce::isPositiveAndBelow (index, changes.size());
        const double current = isNew ? edit->tempoSequence.getTempoAt (te::BeatPosition::fromBeats (beat)).getBpm()
                                     : changes[index].bpm;
        const bool ramp = isNew ? false : changes[index].ramp;
        const double at = isNew ? beat : changes[index].beat;

        askForText (isNew ? TRANS ("Tempo change") : TRANS ("Change this tempo"),
                    TRANS ("New tempo from bar {BAR} (BPM):").replace ("{BAR}", barText (at, state.getBeatsPerBar())),
                    bpmLabel (current),
                    [safe = juce::Component::SafePointer<Ruler> (this), index, isNew, at, ramp] (juce::String text)
        {
            const double bpm = text.replaceCharacter (',', '.').getDoubleValue();

            if (safe == nullptr || bpm < minTempo || bpm > maxTempo)
                return;

            if (auto* ed = safe->state.getEdit())
            {
                safe->state.beginAction();

                if (isNew) addTempoChange (*ed, at, bpm, false);
                else       setTempoChange (*ed, index, at, bpm, ramp);

                safe->owner.repaint();
            }
        });
    }

    void showTempoMenu (int index)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr)
            return;

        const auto t = getTempoChanges (*edit)[index];
        juce::PopupMenu m;
        m.addSectionHeader (TRANS ("Tempo change: {BPM} BPM at bar {BAR}").replace ("{BPM}", bpmLabel (t.bpm))
                                                                           .replace ("{BAR}", barText (t.beat, state.getBeatsPerBar())));
        m.addItem (1, TRANS ("Change the tempo..."));
        m.addItem (2, TRANS ("Jump to it"), true, ! t.ramp);
        m.addItem (3, TRANS ("Ramp into it (speeds up / slows down gradually from the tempo before)"), true, t.ramp);
        m.addSeparator();
        m.addItem (4, TRANS ("Remove this tempo change"));

        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                         [safe = juce::Component::SafePointer<Ruler> (this), index, t] (int r)
        {
            auto* ed = safe != nullptr ? safe->state.getEdit() : nullptr;

            if (ed == nullptr || r == 0)
                return;

            if (r == 1)
            {
                safe->askTempo (index, t.beat);
                return;
            }

            safe->state.beginAction();

            if (r == 2 || r == 3)  setTempoChange (*ed, index, t.beat, t.bpm, r == 3);
            else if (r == 4)       removeTempoChange (*ed, index);

            safe->owner.repaint();
        });
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (e.position.y >= (float) barsH)
        {
            auto m = markerAt (e.position);
            askMarker (m[ids::sid].toString(), state.snapPlaylistBeat (beatAt (e.position.x)));
            return;
        }

        const int index = tempoAt (e.position);

        if (index >= 0)
            askTempo (index, 0.0);
    }

    double beatAt (float x) const
    {
        return juce::jmax (0.0, (double) (x + (float) owner.viewport->getViewPositionX()) / owner.pixelsPerBeat);
    }

    /** The wheel over the time line zooms in and out around the pointer (no Ctrl needed here). */
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (w.deltaY > 0.0f || w.deltaY < 0.0f)
            owner.setZoom (owner.pixelsPerBeat * (w.deltaY > 0.0f ? 1.15f : 1.0f / 1.15f),
                           e.position.x + (float) owner.viewport->getViewPositionX());
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        // The markers' strip
        if (e.position.y >= (float) barsH)
        {
            auto m = markerAt (e.position);
            draggingMarker = {};
            markerMoved = false;

            if (e.mods.isPopupMenu())
            {
                if (m.isValid())
                    showMarkerMenu (m);
                else
                    askMarker ({}, state.snapPlaylistBeat (beatAt (e.position.x)));

                return;
            }

            if (m.isValid())
            {
                draggingMarker = m[ids::sid].toString();
                state.beginAction();
                repaint();
                return;
            }
        }

        const int tempo = tempoAt (e.position);

        if (e.mods.isPopupMenu())
        {
            if (tempo >= 0) showTempoMenu (tempo);
            else            showPunchMenu (beatAt (e.position.x));

            return;
        }

        // Drag a tempo tag to move the change.
        draggingTempo = tempo;

        if (tempo >= 0)
        {
            state.beginAction();
            return;
        }

        // Ctrl + drag: where punch in / out records (like a time selection in FL).
        if (e.mods.isCommandDown())
        {
            punchAnchor = state.snapPlaylistBeat (beatAt (e.position.x));
            setPunchRange (punchAnchor, punchAnchor, true);
            return;
        }

        punchAnchor = -1.0;
        setStart (e.position.x, true);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
            return;

        if (draggingMarker.isNotEmpty())
        {
            auto* edit = state.getEdit();
            auto m = edit != nullptr ? findMarker (*edit, draggingMarker) : juce::ValueTree();

            if (m.isValid() && (markerMoved || e.getDistanceFromDragStart() >= 3))
            {
                markerMoved = true;
                setMarkerBeat (*edit, m, state.snapPlaylistBeatNearest (beatAt (e.position.x)));
                owner.lanes->repaint();
                repaint();
            }

            return;
        }

        if (draggingTempo >= 0)
        {
            auto* edit = state.getEdit();
            const auto changes = edit != nullptr ? getTempoChanges (*edit) : juce::Array<TempoChange>();

            if (! juce::isPositiveAndBelow (draggingTempo, changes.size()) || e.getDistanceFromDragStart() < 3)
                return;

            auto t = changes[draggingTempo];
            const double beat = juce::jmax (stepBeats, state.snapPlaylistBeatNearest (beatAt (e.position.x)));

            if (std::abs (beat - t.beat) > 1.0e-6)
            {
                setTempoChange (*edit, draggingTempo, beat, t.bpm, t.ramp);

                // It may have moved past another one: find it again.
                const auto now = getTempoChanges (*edit);

                for (int i = 0; i < now.size(); ++i)
                    if (std::abs (now[i].beat - beat) < 1.0e-6)
                        draggingTempo = i;
            }

            owner.repaint();
            return;
        }

        if (punchAnchor >= 0.0)
        {
            const double beat = state.snapPlaylistBeatNearest (beatAt (e.position.x));
            setPunchRange (juce::jmin (punchAnchor, beat), juce::jmax (punchAnchor, beat), true);
            return;
        }

        setStart (e.position.x, false);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (draggingMarker.isNotEmpty())
        {
            // A click (no drag): play from the marker.
            if (! markerMoved)
                if (auto* edit = state.getEdit())
                    if (auto m = findMarker (*edit, draggingMarker); m.isValid())
                        jumpTo (getMarkerBeat (m));

            draggingMarker = {};
            repaint();
            return;
        }

        if (draggingTempo >= 0)
        {
            draggingTempo = -1;
            repaint();
            return;
        }

        if (punchAnchor >= 0.0)
        {
            punchAnchor = -1.0;
            auto& rec = state.session.getRecorder();
            auto p = rec.getPunch();

            if (! p.hasRange())
            {
                p.on = false;   // just a click: nothing to punch
                rec.setPunch (p);
            }
            else
            {
                state.session.logMessage (TRANS ("Punch in / out: bars {FROM} to {TO}. Rec plays from a bar before and keeps only this part")
                                            .replace ("{FROM}", barText (p.inBeat, state.getBeatsPerBar()))
                                            .replace ("{TO}", barText (p.outBeat, state.getBeatsPerBar())));
            }

            owner.repaint();
            owner.lanes->repaint();
            notifyPunchChanged();
        }
    }

    static juce::String barText (double beat, double beatsPerBar)
    {
        const double bar = beat / beatsPerBar + 1.0;
        return std::abs (bar - std::round (bar)) < 0.001 ? juce::String ((int) std::round (bar)) : juce::String (bar, 2);
    }

    void setPunchRange (double in, double out, bool on)
    {
        auto& rec = state.session.getRecorder();
        auto p = rec.getPunch();
        p.inBeat = in;
        p.outBeat = out;
        p.on = on;
        rec.setPunch (p);
        repaint();
        owner.lanes->repaint();
    }

    void notifyPunchChanged()
    {
        if (owner.onPunchChanged)
            owner.onPunchChanged();
    }

    void showPunchMenu (double beat)
    {
        auto& rec = state.session.getRecorder();
        const auto p = rec.getPunch();
        const double barBeats = state.getBeatsPerBar();
        const double barStart = std::floor (beat / barBeats + 1.0e-9) * barBeats;
        const double tempoBeat = juce::jmax (stepBeats, state.snapPlaylistBeat (beat));

        juce::PopupMenu m;
        m.addItem (30, TRANS ("Tempo change here (bar {BAR})...").replace ("{BAR}", barText (tempoBeat, barBeats)));
        m.addItem (31, TRANS ("Add a marker here..."));
        m.addSeparator();
        m.addSectionHeader (TRANS ("Punch in / out (recording keeps only this part)"));

        for (int bars : { 1, 2, 4, 8 })
            m.addItem (bars, TRANS ("From bar {BAR}, {N} bar(s)").replace ("{BAR}", barText (barStart, barBeats)).replace ("{N}", juce::String (bars)));

        m.addSeparator();
        m.addItem (20, TRANS ("Punch in / out on"), p.hasRange(), p.isActive());
        m.addItem (21, TRANS ("Clear the punch range"), p.hasRange());
        m.addSeparator();
        m.addItem (-1, TRANS ("Tip: Ctrl + drag here draws the range"), false);

        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                         [safe = juce::Component::SafePointer<Ruler> (this), barStart, barBeats, tempoBeat] (int r)
        {
            if (safe == nullptr || r == 0)
                return;

            if (r == 30)
            {
                safe->askTempo (-1, tempoBeat);
                return;
            }

            if (r == 31)
            {
                safe->askMarker ({}, tempoBeat);
                return;
            }

            auto& recorder = safe->state.session.getRecorder();
            auto punch = recorder.getPunch();

            if (r >= 1 && r <= 8)
                safe->setPunchRange (barStart, barStart + r * barBeats, true);
            else if (r == 20)
                { punch.on = ! punch.on; recorder.setPunch (punch); }
            else if (r == 21)
                { punch = {}; punch.preRollBars = recorder.getPunch().preRollBars; recorder.setPunch (punch); }

            safe->owner.repaint();
            safe->owner.lanes->repaint();
            safe->notifyPunchChanged();
        });
    }

    double punchAnchor = -1.0;
    int draggingTempo = -1;

    void setStart (float x, bool seekIfPlaying)
    {
        const double beat = juce::jmax (0.0, (double) (x + (float) owner.viewport->getViewPositionX()) / owner.pixelsPerBeat);
        state.songStartBeat = state.snapPlaylistBeat (beat);

        if (seekIfPlaying && state.session.isSongMode())
            if (auto* edit = state.getEdit())
                if (edit->getTransport().isPlaying())
                    state.session.seek (state.beatsToSeconds (state.songStartBeat));

        owner.repaint();
        owner.lanes->repaint();
    }

private:
    Playlist& owner;
    EditorState& state;
};

//==============================================================================
class Playlist::LaneHeader  : public juce::Component,
                              public juce::TooltipClient
{
public:
    LaneHeader (Playlist& p) : owner (p) { setOpaque (true); }

    // A track's buttons, like FL's (1.12): arm and monitor (this PC's recording), and the
    // mute light (shared; right-click it: solo).
    juce::Rectangle<int> armBox (int y, int indent) const      { return { 8 + indent, y + 16, 16, 12 }; }
    juce::Rectangle<int> monitorBox (int y, int indent) const  { return { 8 + indent + 19, y + 16, 16, 12 }; }
    juce::Rectangle<int> ledBox (int y) const                  { return { getWidth() - 15, y + laneHeight - 14, 10, 10 }; }

    /** The insert this track records into ("" = none: takes on it play through the master). */
    juce::String recordInsert (int lane) const
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr)
            return {};

        const auto target = getLaneTarget (*edit, lane);
        return target.routes && findInsert (*edit, target.insertID) != nullptr ? target.insertID : juce::String();
    }

    juce::String getTooltip() override
    {
        const auto pos = getMouseXYRelative();
        const auto* row = rowPtr (pos.y);

        if (row != nullptr && row->lane >= 0)
        {
            const int y = rowAt (pos.y) * laneHeight - owner.viewport->getViewPositionY();
            const int indent = row->group.isValid() ? 6 : 0;

            if (armBox (y, indent).expanded (2).contains (pos))
                return TRANS ("Arm for recording: Rec records your input on this track (through its insert). "
                              "The first time it asks which insert and which input");
            if (monitorBox (y, indent).expanded (2).contains (pos))
                return TRANS ("Monitor: hear your input through this track's insert while you record (off if your interface's direct monitor already lets you hear yourself)");
            if (ledBox (y).expanded (3).contains (pos))
                return TRANS ("Mute: green = plays. Click: mute or unmute. Right-click: solo (only this track plays; again: all back)");
        }

        return TRANS ("Double-click a track to name it. Right-click: name, colour, mute, and the insert that takes dropped on it play through. "
                      "Drag over several tracks, then right-click: group them (everyone sees all of this)");
    }

    int rowAt (int y) const      { return owner.rowAtY (y + owner.viewport->getViewPositionY()); }
    int laneAt (int y) const     { return owner.laneAtRowY (y + owner.viewport->getViewPositionY()); }

    const Row* rowPtr (int y) const
    {
        const int r = rowAt (y);
        return juce::isPositiveAndBelow (r, (int) owner.rows.size()) ? &owner.rows[(size_t) r] : nullptr;
    }

    static juce::Colour groupColour (const song::LaneGroup& g)   { return g.colour.isTransparent() ? theme::colours::accent : g.colour; }

    // The fold arrow and the mute button of a group's header row (x positions).
    static constexpr int arrowRight = 18, muteSize = 16;
    juce::Rectangle<int> muteBox (int y) const   { return { getWidth() - muteSize - 5, y + (laneHeight - muteSize) / 2, muteSize, muteSize }; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::colours::panel);
        const int scrollY = owner.viewport->getViewPositionY();
        auto* edit = owner.state.getEdit();
        const auto audible = edit != nullptr ? getAudibleLanes (*edit) : std::vector<bool> ((size_t) numLanes, true);

        const int firstRow = juce::jmax (0, scrollY / laneHeight);
        const int lastRow = juce::jmin ((int) owner.rows.size() - 1, (scrollY + getHeight()) / laneHeight);

        for (int r = firstRow; r <= lastRow; ++r)
        {
            const auto& row = owner.rows[(size_t) r];
            const int y = r * laneHeight - scrollY;

            if (row.lane < 0)
            {
                paintGroupRow (g, row, y);
                continue;
            }

            const int lane = row.lane;
            const bool grouped = row.group.isValid();
            const int indent = grouped ? 6 : 0;   // a grouped track sits right of its group's bracket

            g.setColour (r % 2 == 0 ? theme::colours::lane1 : theme::colours::lane2);
            g.fillRect (0, y, getWidth() - 1, laneHeight);

            if (selectionContains (lane))
            {
                g.setColour (theme::colours::accentSoft);
                g.fillRect (0, y, getWidth() - 1, laneHeight);
            }

            if (grouped)
            {
                g.setColour (groupColour (row.group).withAlpha (0.8f));
                g.fillRect (0, y, 3, laneHeight - (lane == row.group.last() ? 4 : 0));
            }

            if (edit != nullptr)
            {
                // The track's colour: a strip on the left and a light tint.
                const auto colour = getLaneColour (*edit, lane);

                if (! colour.isTransparent())
                {
                    g.setColour (colour.withAlpha (theme::isPrisma() ? 0.08f : 0.14f));
                    g.fillRect (indent, y, getWidth() - 1 - indent, laneHeight);
                    g.setColour (colour);
                    g.fillRect (indent, y + 1, 4, laneHeight - 2);
                }

                // Where takes dropped here play: the insert's number (M = master).
                const auto target = getLaneTarget (*edit, lane);

                if (target.routes)
                {
                    auto* ins = findInsert (*edit, target.insertID);
                    const auto badge = ins != nullptr ? juce::String (getInsertNumber (*edit, *ins)) : juce::String ("M");
                    auto box = juce::Rectangle<float> ((float) getWidth() - 25.0f, (float) y + 3.0f, 21.0f, 11.0f);
                    g.setColour (theme::colours::accentSoft);
                    g.fillRoundedRectangle (box, theme::studio::small);
                    g.setColour (theme::mark());
                    g.setFont (theme::mono (8.5f, true));
                    g.drawText (juce::String::fromUTF8 ("\xe2\x86\x92") + badge, box.toNearestInt(), juce::Justification::centred, false);
                }

                // The mute light: green = plays (like FL's), dark = muted.
                const auto led = ledBox (y).toFloat();
                const bool muted = isLaneMuted (*edit, lane);
                g.setColour (muted ? theme::colours::well : theme::colours::green);
                g.fillEllipse (led);
                g.setColour (muted ? theme::colours::dim : theme::colours::green.brighter (0.4f));
                g.drawEllipse (led, 1.0f);

                // Arm and monitor (this PC's recording, through the track's insert).
                const auto insertID = recordInsert (lane);
                auto& rec = owner.state.session.getRecorder();
                const bool hasInput = insertID.isNotEmpty() && rec.getInputFor (insertID).isNotEmpty();
                const bool armed = hasInput && rec.isArmed (insertID);
                const bool monitored = ! hasInput || rec.isMonitored (insertID);
                const float dimmed = hasInput ? 1.0f : 0.45f;

                auto arm = armBox (y, indent).toFloat();
                g.setColour (armed ? theme::colours::red.withAlpha (0.25f) : theme::colours::well.withAlpha (0.8f));
                g.fillRoundedRectangle (arm, theme::studio::small);
                g.setColour (armed ? theme::colours::red : theme::colours::muted.withMultipliedAlpha (dimmed));
                const auto dot = arm.withSizeKeepingCentre (7.0f, 7.0f);

                if (armed)
                    g.fillEllipse (dot);
                else
                    g.drawEllipse (dot, 1.2f);

                auto mon = monitorBox (y, indent).toFloat();
                g.setColour (theme::colours::well.withAlpha (0.8f));
                g.fillRoundedRectangle (mon, theme::studio::small);
                const auto c = (hasInput && monitored ? theme::colours::text : theme::colours::muted).withMultipliedAlpha (dimmed);
                g.setColour (c);
                juce::Path speaker;
                const float sx = mon.getX() + 3.5f, sy = mon.getCentreY();
                speaker.startNewSubPath (sx, sy - 2.0f);
                speaker.lineTo (sx + 2.5f, sy - 2.0f);
                speaker.lineTo (sx + 5.5f, sy - 4.5f);
                speaker.lineTo (sx + 5.5f, sy + 4.5f);
                speaker.lineTo (sx + 2.5f, sy + 2.0f);
                speaker.lineTo (sx, sy + 2.0f);
                speaker.closeSubPath();
                g.fillPath (speaker);

                if (hasInput && ! monitored)
                {
                    g.setColour (theme::colours::red);
                    g.drawLine (sx + 7.0f, sy - 2.5f, sx + 11.0f, sy + 2.5f, 1.3f);
                    g.drawLine (sx + 7.0f, sy + 2.5f, sx + 11.0f, sy - 2.5f, 1.3f);
                }
                else
                {
                    juce::Path wave;
                    wave.addCentredArc (sx + 6.0f, sy, 3.5f, 3.5f, 0.0f, 0.6f, 2.5f, true);
                    g.strokePath (wave, juce::PathStrokeType (1.1f));
                }
            }

            const auto name = edit != nullptr ? getLaneName (*edit, lane) : juce::String();
            const float alpha = audible[(size_t) lane] ? 1.0f : 0.45f;
            const int nameRight = getWidth() - 28;   // (the insert badge is top right)

            // The track's number small, then its name, on the top line.
            g.setFont (theme::mono (9.0f));
            g.setColour (theme::colours::dim.withMultipliedAlpha (alpha));
            const auto number = juce::String (lane + 1);
            const int numberWidth = 6 * number.length() + 3;
            g.drawText (number, 8 + indent, y + 2, numberWidth, 13, juce::Justification::centredLeft);
            g.setFont (theme::ui (11.0f, theme::Weight::semibold));
            g.setColour ((name.isEmpty() ? theme::colours::muted : theme::colours::text).withMultipliedAlpha (alpha));
            g.drawFittedText (name.isEmpty() ? TRANS ("Track") + " " + number : name, 8 + indent + numberWidth, y + 2,
                              nameRight - 8 - indent - numberWidth, 13, juce::Justification::centredLeft, 1, 0.7f);
        }

        g.setColour (theme::colours::line);
        g.fillRect (getWidth() - 1, 0, 1, getHeight());
    }

    void paintGroupRow (juce::Graphics& g, const Row& row, int y)
    {
        const auto c = groupColour (row.group);
        g.setColour (theme::colours::wellAlt);
        g.fillRect (0, y, getWidth() - 1, laneHeight);
        g.setColour (c.withAlpha (0.22f));
        g.fillRect (0, y, getWidth() - 1, laneHeight);
        g.setColour (c);
        g.fillRect (0, y + (row.folded ? 0 : 4), 3, laneHeight - (row.folded ? 0 : 4));
        g.fillRect (0, y + laneHeight - 1, getWidth() - 1, 1);

        // Fold arrow
        juce::Path arrow;
        const float cx = 11.0f, cy = (float) y + laneHeight * 0.5f;

        if (row.folded)
            arrow.addTriangle (cx - 3.0f, cy - 5.0f, cx - 3.0f, cy + 5.0f, cx + 4.0f, cy);
        else
            arrow.addTriangle (cx - 5.0f, cy - 3.0f, cx + 5.0f, cy - 3.0f, cx, cy + 4.0f);

        g.setColour (theme::colours::text);
        g.fillPath (arrow);

        // Name and how many tracks
        const auto name = row.group.name.isNotEmpty() ? row.group.name : TRANS ("Group");
        const float alpha = row.group.muted ? 0.5f : 1.0f;
        g.setFont (theme::ui (11.0f, theme::Weight::bold));
        g.setColour (theme::colours::text.withMultipliedAlpha (alpha));
        g.drawFittedText (name, arrowRight, y + 2, getWidth() - arrowRight - muteSize - 8, 15, juce::Justification::centredLeft, 1, 0.7f);
        g.setFont (theme::mono (8.5f));
        g.setColour (theme::colours::muted.withMultipliedAlpha (alpha));
        g.drawText (juce::String (row.group.first + 1) + "-" + juce::String (row.group.last() + 1),
                    arrowRight, y + 16, getWidth() - arrowRight - muteSize - 8, 11, juce::Justification::centredLeft, false);

        // Mute button for the whole group
        const auto box = muteBox (y).toFloat();
        g.setColour (row.group.muted ? theme::colours::red : theme::colours::well);
        g.fillRoundedRectangle (box, theme::studio::small);
        g.setColour (row.group.muted ? theme::colours::accentText : theme::colours::muted);
        g.setFont (theme::mono (9.0f, true));
        g.drawText ("M", box.toNearestInt(), juce::Justification::centred, false);
    }

    //==============================================================================
    // Selecting tracks (drag over their names) to group them; this PC only.
    int selFirst = -1, selLast = -1;

    bool selectionContains (int lane) const
    {
        return selFirst >= 0 && lane >= juce::jmin (selFirst, selLast) && lane <= juce::jmax (selFirst, selLast);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const auto* row = rowPtr (e.y);

        if (row == nullptr)
            return;

        if (row->lane < 0)
        {
            const int y = rowAt (e.y) * laneHeight - owner.viewport->getViewPositionY();

            if (e.mods.isPopupMenu())
                showGroupMenu (row->group.sid);
            else if (muteBox (y).expanded (2).contains (e.getPosition()))
                toggleGroupMute (row->group.sid);
            else
                owner.setGroupFolded (row->group.sid, ! row->folded);

            return;
        }

        {
            const int y = rowAt (e.y) * laneHeight - owner.viewport->getViewPositionY();
            const int indent = row->group.isValid() ? 6 : 0;

            if (ledBox (y).expanded (3).contains (e.getPosition()))
            {
                if (e.mods.isPopupMenu())  soloLane (row->lane);
                else                       toggleLaneMute (row->lane);
                return;
            }

            if (! e.mods.isPopupMenu() && armBox (y, indent).expanded (2).contains (e.getPosition()))
            {
                armLane (row->lane);
                return;
            }

            if (! e.mods.isPopupMenu() && monitorBox (y, indent).expanded (2).contains (e.getPosition()))
            {
                toggleMonitor (row->lane);
                return;
            }
        }

        if (e.mods.isPopupMenu())
        {
            showLaneMenu (row->lane);
            return;
        }

        if (e.mods.isShiftDown() && selFirst >= 0)
            selLast = row->lane;
        else
            selFirst = selLast = row->lane;

        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() || selFirst < 0)
            return;

        if (const auto* row = rowPtr (e.y); row != nullptr && row->lane >= 0 && row->lane != selLast)
        {
            selLast = row->lane;
            repaint();
        }
    }

    void toggleLaneMute (int lane)
    {
        if (auto* e = owner.state.getEdit())
        {
            owner.state.beginAction();
            setLaneMuted (*e, lane, ! isLaneMuted (*e, lane));
            owner.refresh();
        }
    }

    /** FL's solo: only this track plays; on a track already soloed, every track plays again.
        (It mutes the others, so it is shared and undoable like muting.) */
    void soloLane (int lane)
    {
        auto* e = owner.state.getEdit();

        if (e == nullptr)
            return;

        bool alreadySolo = ! isLaneMuted (*e, lane);

        for (int i = 0; i < numLanes && alreadySolo; ++i)
            if (i != lane && ! isLaneMuted (*e, i) && laneHasClips (*e, i))
                alreadySolo = false;

        owner.state.beginAction();

        for (int i = 0; i < numLanes; ++i)
        {
            const bool mute = alreadySolo ? false : i != lane;

            if (isLaneMuted (*e, i) != mute)
                setLaneMuted (*e, i, mute);
        }

        owner.refresh();
    }

    static bool laneHasClips (te::Edit& e, int lane)
    {
        for (auto c : getClips (e))
            if ((int) c[ids::lane] == lane)
                return true;

        return false;
    }

    void armLane (int lane)
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr)
            return;

        auto& rec = owner.state.session.getRecorder();
        const auto insertID = recordInsert (lane);

        if (insertID.isEmpty())
        {
            // Which insert does this track record into? (shared: it's where its takes play)
            juce::PopupMenu m;
            m.addSectionHeader (TRANS ("Record this track through which insert?"));
            const auto inserts = getInserts (*edit);

            for (int i = 0; i < inserts.size(); ++i)
                m.addItem (i + 1, juce::String (getInsertNumber (*edit, *inserts[i])) + ". " + inserts[i]->getName());

            if (inserts.isEmpty())
                m.addItem (-1, TRANS ("No inserts yet: add one in the mixer (+ Insert)"), false);

            m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                             [safe = juce::Component::SafePointer<LaneHeader> (this), lane, inserts] (int r)
            {
                if (safe == nullptr || r <= 0 || r > inserts.size())
                    return;

                if (auto* e = safe->owner.state.getEdit(); e != nullptr && getInserts (*e).contains (inserts[r - 1]))
                {
                    safe->owner.state.beginAction();
                    setLaneInsertSetting (*e, lane, inserts[r - 1]->itemID.toString());
                    safe->owner.refresh();
                    safe->armLane (lane);
                }
            });
            return;
        }

        if (rec.getInputFor (insertID).isEmpty())
        {
            // Which input (mic) feeds it? (this PC only)
            juce::PopupMenu m;
            m.addSectionHeader (TRANS ("Record which input?"));
            const auto inputs = rec.getInputs();

            for (int i = 0; i < inputs.size(); ++i)
                m.addItem (i + 1, inputs[i].name);

            if (inputs.isEmpty())
                m.addItem (-1, TRANS ("No inputs: choose your sound card in Settings > Sound card and MIDI"), false);

            m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                             [safe = juce::Component::SafePointer<LaneHeader> (this), insertID, inputs] (int r)
            {
                if (safe == nullptr || r <= 0 || r > inputs.size())
                    return;

                safe->owner.state.session.getRecorder().setInputFor (insertID, inputs[r - 1].id);   // (arms it)
                safe->repaint();
            });
            return;
        }

        rec.setArmed (insertID, ! rec.isArmed (insertID));
        repaint();
    }

    void toggleMonitor (int lane)
    {
        auto& rec = owner.state.session.getRecorder();
        const auto insertID = recordInsert (lane);

        if (insertID.isEmpty() || rec.getInputFor (insertID).isEmpty())
        {
            armLane (lane);   // (nothing to hear yet: set it up first)
            return;
        }

        rec.setMonitored (insertID, ! rec.isMonitored (insertID));
        repaint();
    }

    void toggleGroupMute (const juce::String& sid)
    {
        if (auto* e = owner.state.getEdit())
        {
            const auto g = getLaneGroup (*e, sid);

            if (g.isValid())
            {
                owner.state.beginAction();
                setLaneGroupMuted (*e, sid, ! g.muted);
                owner.refresh();
            }
        }
    }

    void showGroupMenu (const juce::String& sid)
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr)
            return;

        const auto group = getLaneGroup (*edit, sid);

        if (! group.isValid())
            return;

        const bool folded = owner.state.foldedGroups.count (sid) > 0;
        juce::PopupMenu m;
        m.addSectionHeader (TRANS ("Group") + ": " + (group.name.isNotEmpty() ? group.name : TRANS ("Group"))
                              + " (" + TRANS ("tracks") + " " + juce::String (group.first + 1) + "-" + juce::String (group.last() + 1) + ")");
        m.addItem (1, TRANS ("Rename..."));
        m.addSubMenu (TRANS ("Colour"), colourMenu (200, 299, TRANS ("Default colour"), group.colour));
        m.addItem (2, TRANS ("Mute the whole group"), true, group.muted);
        m.addItem (3, folded ? TRANS ("Unfold (show its tracks)") : TRANS ("Fold (hide its tracks)"));
        m.addSeparator();
        m.addItem (4, TRANS ("Add the track below to the group"), canGroupLanes (*edit, group.first, group.count + 1, sid));
        m.addItem (5, TRANS ("Take the last track out of the group"), group.count > 1);
        m.addSeparator();
        m.addItem (7, TRANS ("Select all clips in this group"));
        m.addItem (6, TRANS ("Ungroup (the tracks and their clips stay)"));

        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                         [safe = juce::Component::SafePointer<LaneHeader> (this), sid, group, folded] (int r)
        {
            if (safe == nullptr || r == 0)
                return;

            auto& st = safe->owner.state;
            auto* e = st.getEdit();

            if (e == nullptr || ! getLaneGroup (*e, sid).isValid())
                return;

            if (r == 1)
            {
                safe->askGroupName (sid, group.first, group.count);
                return;
            }

            if (r == 7)
            {
                auto current = getLaneGroup (*e, sid);
                safe->owner.setGroupFolded (sid, false);
                auto& view = *safe->owner.lanes;
                view.selected.clear();
                for (auto clip : getClips (*e))
                    if ((int) clip[ids::lane] >= current.first && (int) clip[ids::lane] <= current.last())
                        view.selected.add (clip[ids::sid].toString());
                view.grabKeyboardFocus();
                view.repaint();
                return;
            }
            if (r == 3)
            {
                safe->owner.setGroupFolded (sid, ! folded);
                return;
            }

            st.beginAction();

            if (r >= 200 && r <= 299)
                setLaneGroupColour (*e, sid, r == 299 || r - 200 >= (int) std::size (palette) ? juce::Colours::transparentBlack
                                                                                               : palette[r - 200].colour);
            else if (r == 2) setLaneGroupMuted (*e, sid, ! group.muted);
            else if (r == 4) setLaneGroupRange (*e, sid, group.first, group.count + 1);
            else if (r == 5) setLaneGroupRange (*e, sid, group.first, group.count - 1);
            else if (r == 6)
            {
                st.foldedGroups.erase (sid);
                removeLaneGroup (*e, sid);
            }

            safe->owner.refresh();
        });
    }

    /** Names a new group (sid "") made of these tracks, or renames one. */
    void askGroupName (const juce::String& sid, int first, int count)
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr)
            return;

        const auto current = sid.isNotEmpty() ? getLaneGroup (*edit, sid).name : juce::String();
        auto* w = new juce::AlertWindow (sid.isEmpty() ? TRANS ("Group tracks") : TRANS ("Rename the group"),
                                         TRANS ("Tracks {A} to {B}. Name of the group:").replace ("{A}", juce::String (first + 1))
                                                                                         .replace ("{B}", juce::String (first + count)),
                                         juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
        w->addTextEditor ("name", current.isNotEmpty() ? current : (sid.isEmpty() ? TRANS ("Group") : juce::String()));
        w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
        w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
        w->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<LaneHeader> (this), w, sid, first, count] (int r)
        {
            if (safe == nullptr || r != 1)
                return;

            auto& st = safe->owner.state;
            auto* ed = st.getEdit();

            if (ed == nullptr)
                return;

            st.beginAction();
            const auto name = w->getTextEditorContents ("name");

            if (sid.isEmpty())
            {
                // The group takes the first track's colour, if it has one.
                addLaneGroup (*ed, first, count, name, getLaneColour (*ed, first));
                safe->selFirst = safe->selLast = -1;
            }
            else
            {
                setLaneGroupName (*ed, sid, name);
            }

            safe->owner.refresh();
        }), true);
    }

    void showLaneMenu (int lane)
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr || ! juce::isPositiveAndBelow (lane, numLanes))
            return;

        // The tracks to group: the dragged-over ones (if this is one of them), else just this one.
        const bool inSelection = selectionContains (lane);
        const int first = inSelection ? juce::jmin (selFirst, selLast) : lane;
        const int count = inSelection ? std::abs (selLast - selFirst) + 1 : 1;
        const bool canGroup = canGroupLanes (*edit, first, count);

        const auto name = getLaneName (*edit, lane);
        const auto setting = getLaneInsertSetting (*edit, lane);
        juce::PopupMenu m, takes;
        m.addSectionHeader (TRANS ("Track") + " " + juce::String (lane + 1) + (name.isNotEmpty() ? ": " + name : juce::String()));
        m.addItem (1, TRANS ("Rename..."));
        m.addSubMenu (TRANS ("Colour"), colourMenu (200, 299, TRANS ("No colour"), getLaneColour (*edit, lane)));
        m.addItem (2, TRANS ("Mute this track"), true, isLaneMuted (*edit, lane));

        // Where takes (audio clips) dropped on this track play.
        auto* named = findInsertNamed (*edit, name);
        takes.addItem (300, TRANS ("Automatic: the insert with the track's name") + " ("
                              + (named != nullptr ? named->getName() : TRANS ("none")) + ")", true, setting.isEmpty());
        takes.addItem (301, TRANS ("Leave their insert as it is"), true, setting == laneKeepsInsert);
        takes.addSeparator();
        takes.addItem (302, TRANS ("Master"), true, setting == laneToMaster);
        auto inserts = getInserts (*edit);

        for (int i = 0; i < inserts.size(); ++i)
            takes.addItem (400 + i, juce::String (i + 1) + "  " + inserts[i]->getName(), true, setting == inserts[i]->itemID.toString());

        m.addSubMenu (TRANS ("Takes dropped here play through"), takes);
        m.addSeparator();

        if (count > 1)
            m.addItem (3, TRANS ("Group tracks {A} to {B}...").replace ("{A}", juce::String (first + 1)).replace ("{B}", juce::String (first + count)), canGroup);
        else
            m.addItem (3, TRANS ("Make a group of this track..."), canGroup);

        if (! canGroup && getLaneGroupOf (*edit, lane).isValid())
            m.addItem (-1, TRANS ("(already in a group: right-click the group's row)"), false);
        else if (count == 1)
            m.addItem (-1, TRANS ("Tip: drag over several track names first to group them"), false);

        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                         [safe = juce::Component::SafePointer<LaneHeader> (this), lane, first, count] (int r)
        {
            if (safe == nullptr || r == 0)
                return;

            auto& st = safe->owner.state;
            auto* e = st.getEdit();

            if (e == nullptr)
                return;

            if (r == 1)
            {
                safe->askName (lane);
                return;
            }

            if (r == 3)
            {
                safe->askGroupName ({}, first, count);
                return;
            }

            st.beginAction();

            if (r >= 200 && r <= 299)
                setLaneColour (*e, lane, r == 299 || r - 200 >= (int) std::size (palette) ? juce::Colours::transparentBlack
                                                                                          : palette[r - 200].colour);
            else if (r == 2)    setLaneMuted (*e, lane, ! isLaneMuted (*e, lane));
            else if (r == 300)  setLaneInsertSetting (*e, lane, {});
            else if (r == 301)  setLaneInsertSetting (*e, lane, laneKeepsInsert);
            else if (r == 302)  setLaneInsertSetting (*e, lane, laneToMaster);
            else if (auto* ins = getInserts (*e)[r - 400])
                setLaneInsertSetting (*e, lane, ins->itemID.toString());

            safe->owner.repaint();
            safe->owner.lanes->repaint();
            safe->repaint();
        });
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
            return;

        if (const auto* row = rowPtr (e.y); row != nullptr && row->lane < 0)
            return;   // (the clicks fold and unfold it)

        askName (laneAt (e.y));
    }

    void askName (int lane)
    {
        auto* edit = owner.state.getEdit();

        if (edit == nullptr || ! juce::isPositiveAndBelow (lane, numLanes))
            return;

        auto* w = new juce::AlertWindow (TRANS ("Name this track"),
                                         TRANS ("Track {N} (empty = no name):").replace ("{N}", juce::String (lane + 1)),
                                         juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
        w->addTextEditor ("name", getLaneName (*edit, lane));
        w->addButton (TRANS ("OK"), 1, juce::KeyPress (juce::KeyPress::returnKey));
        w->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
        w->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<LaneHeader> (this), w, lane] (int r)
        {
            if (safe == nullptr || r != 1)
                return;

            if (auto* ed = safe->owner.state.getEdit())
                setLaneName (*ed, lane, w->getTextEditorContents ("name"));

            safe->repaint();
        }), true);
    }

private:
    Playlist& owner;
};

//==============================================================================
//==============================================================================
/** The small handle at the top right of the playlist, above the scroll bar (where FL has
    its own): drag it down for taller tracks, up for shorter ones; double-click = normal. */
class Playlist::HeightHandle  : public juce::Component,
                                public juce::SettableTooltipClient
{
public:
    explicit HeightHandle (Playlist& p) : owner (p)
    {
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        setTooltip (TRANS ("Track height: drag down for taller playlist tracks, up for shorter ones (double-click: normal)"));
    }

    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat().reduced (2.0f, 10.0f);
        g.setColour (isMouseOverOrDragging() ? theme::colours::accent : theme::colours::muted);
        g.fillRoundedRectangle (r, theme::studio::small);
    }

    void mouseEnter (const juce::MouseEvent&) override         { repaint(); }
    void mouseExit (const juce::MouseEvent&) override          { repaint(); }
    void mouseDown (const juce::MouseEvent&) override          { startHeight = Playlist::laneHeight; }
    void mouseDrag (const juce::MouseEvent& e) override        { owner.setLaneHeight (startHeight + e.getDistanceFromDragStartY() / 2); }
    void mouseUp (const juce::MouseEvent&) override            { repaint(); }
    void mouseDoubleClick (const juce::MouseEvent&) override   { owner.setLaneHeight (Playlist::normalLaneHeight); }

private:
    Playlist& owner;
    int startHeight = Playlist::normalLaneHeight;
};

//==============================================================================
/** The whole song in a strip: every clip in its colour, the part on screen as a window.
    Drag it (or click anywhere) to go there. Drawn once into an image, again only when the
    song changes; scrolling and playing just copy it. */
class Playlist::Overview  : public juce::Component,
                            public juce::SettableTooltipClient
{
public:
    explicit Overview (Playlist& p) : owner (p)
    {
        setOpaque (true);
        setTooltip (TRANS ("The whole song. Click or drag to go to that part of the playlist"));
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    static constexpr int height = 30;

    void songChanged()      { stale = true; }

    /** From the playlist's timer, so that dragging a clip doesn't redraw the song every frame. */
    void catchUp()
    {
        if (stale && isShowing())
        {
            repaint();
            owner.repaint (0, getY(), getX(), getHeight());     // the song's length, beside it
        }
    }

    double beats() const    { return juce::jmax (32.0, owner.laidOutSongEnd); }
    float xOf (double beat) const   { return (float) (beat / beats() * getWidth()); }

    void movePlayhead()
    {
        const int x = owner.shownPlayBeat >= 0.0 ? juce::roundToInt (xOf (owner.shownPlayBeat)) : -1;

        if (x == shownPlayhead)
            return;

        for (int px : { shownPlayhead, x })
            if (px >= 0)
                repaint (px - 2, 0, 4, getHeight());

        shownPlayhead = x;
    }

    void paint (juce::Graphics& g) override
    {
        if (stale || ! picture.isValid())
            drawSong (g.getInternalContext().getPhysicalPixelScaleFactor());

        g.drawImage (picture, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);

        // What the playlist shows now; the rest a little darker.
        const float left = xOf (owner.viewport->getViewPositionX() / (double) owner.pixelsPerBeat);
        const float right = juce::jmin ((float) getWidth(), xOf ((owner.viewport->getViewPositionX() + owner.viewport->getViewWidth()) / (double) owner.pixelsPerBeat));
        const auto window = juce::Rectangle<float> (left, 0.0f, juce::jmax (6.0f, right - left), (float) getHeight());
        g.setColour (theme::colours::wellAlt.withAlpha (0.62f));
        g.fillRect (0.0f, 0.0f, window.getX(), (float) getHeight());
        g.fillRect (window.getRight(), 0.0f, juce::jmax (0.0f, (float) getWidth() - window.getRight()), (float) getHeight());
        g.setColour (theme::colours::text.withAlpha (0.75f));
        g.drawRoundedRectangle (window.reduced (0.5f), 3.0f, 1.0f);

        if (owner.shownPlayBeat >= 0.0)
        {
            g.setColour (theme::colours::text);
            g.fillRect (xOf (owner.shownPlayBeat) - 0.75f, 0.0f, 1.5f, (float) getHeight());
        }
    }

    void resized() override                                 { stale = true; }
    void lookAndFeelChanged() override                      { stale = true; }
    void mouseDown (const juce::MouseEvent& e) override
    {
        // Inside the window: it moves with the mouse from where it was caught. Outside: it goes there.
        const float left = xOf (owner.viewport->getViewPositionX() / (double) owner.pixelsPerBeat);
        const float width = xOf (owner.viewport->getViewWidth() / (double) owner.pixelsPerBeat);
        grab = e.position.x >= left && e.position.x <= left + width ? e.position.x - left : width * 0.5f;
        mouseDrag (e);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const double beat = (e.position.x - grab) / (double) juce::jmax (1, getWidth()) * beats();
        owner.viewport->setViewPosition (juce::jlimit (0, juce::jmax (0, owner.lanes->getWidth() - owner.viewport->getViewWidth()),
                                                       juce::roundToInt (beat * owner.pixelsPerBeat)),
                                         owner.viewport->getViewPositionY());
    }

private:
    Playlist& owner;
    juce::Image picture;
    bool stale = true;
    int shownPlayhead = -1;
    float grab = 0.0f;

    void drawSong (float scale)
    {
        stale = false;
        const int w = juce::jmax (1, juce::roundToInt (getWidth() * scale)), h = juce::jmax (1, juce::roundToInt (getHeight() * scale));

        if (picture.getWidth() != w || picture.getHeight() != h)
            picture = juce::Image (juce::Image::RGB, w, h, false);

        juce::Graphics g (picture);
        g.fillAll (theme::colours::wellAlt);
        auto* edit = owner.state.getEdit();

        if (edit == nullptr)
            return;

        auto& cache = owner.lanes->songData (*edit);
        struct Bar { double start, length; int row; juce::Colour colour; };
        std::vector<Bar> bars;
        int top = std::numeric_limits<int>::max(), bottom = 0;

        for (const auto& clip : getClips (*edit))
        {
            const int lane = clip[ids::lane];
            juce::Colour colour = theme::colours::teal;

            if (isAudioClip (clip))
            {
                const auto channel = cache.channelOrder.find (clip[ids::ch].toString());
                colour = getLaneColour (*edit, lane);

                if (colour.isTransparent())
                    colour = EditorState::channelColour (channel != cache.channelOrder.end() ? channel->second : 0);
            }
            else if (! isAutomationClip (clip))
            {
                const auto pattern = owner.lanes->patternOf (cache, clip);
                colour = pattern.isValid() ? patternColour (pattern) : theme::colours::dim;
            }

            const int row = owner.rowOfLane[(size_t) juce::jlimit (0, numLanes - 1, lane)];
            top = juce::jmin (top, row);
            bottom = juce::jmax (bottom, row);
            bars.push_back ({ (double) clip[ids::start], owner.lanes->clipLength (*edit, cache, clip), row, colour });
        }

        if (bars.empty())
            return;

        // The rows in use fill the strip (a few tracks don't become giant blocks).
        const float pad = 3.0f * scale, rowHeight = ((float) h - pad * 2.0f) / (float) juce::jmax (6, bottom - top + 1);
        const float perBeat = (float) (w / beats());

        for (const auto& b : bars)
        {
            g.setColour (b.colour);
            g.fillRect ((float) b.start * perBeat, pad + (float) (b.row - top) * rowHeight,
                        juce::jmax (1.0f, (float) b.length * perBeat - 0.5f), juce::jmax (1.0f, rowHeight - (rowHeight > 3.0f ? 1.0f : 0.0f)));
        }
    }
};

void Playlist::setLaneHeight (int pixels)
{
    pixels = juce::jlimit (normalLaneHeight, maxLaneHeight, pixels);

    if (pixels == laneHeight)
        return;

    // (The track at the top of the view stays there.)
    const double topRow = (double) viewport->getViewPositionY() / laneHeight;
    laneHeight = pixels;
    lanes->forgetPaintedClips();
    layoutContent();
    viewport->setViewPosition (viewport->getViewPositionX(), juce::roundToInt (topRow * laneHeight));
    lanes->repaint();
    header->repaint();

    if (onLaneHeightChanged)
        onLaneHeightChanged();
}

Playlist::Playlist (EditorState& s) : state (s)
{
    updateRows();
    lanes = std::make_unique<Lanes> (*this);
    ruler = std::make_unique<Ruler> (*this);
    header = std::make_unique<LaneHeader> (*this);
    viewport = std::make_unique<ScrollViewport>();

    viewport->setViewedComponent (lanes.get(), false);
    viewport->setScrollBarsShown (true, true);
    viewport->onScroll = [this] (bool horizontal, bool vertical)
    {
        if (horizontal)
        {
            ruler->repaint();
            overview->repaint();
        }
        if (vertical)
            header->repaint();
    };

    addAndMakeVisible (*viewport);
    overview = std::make_unique<Overview> (*this);
    addChildComponent (*overview);
    heightHandle = std::make_unique<HeightHandle> (*this);
    addAndMakeVisible (*heightHandle);
    addAndMakeVisible (*ruler);
    addAndMakeVisible (*header);

    title.setColour (juce::Label::textColourId, theme::colours::muted);
    title.setFont (theme::ui (11.0f));
    title.setMinimumHorizontalScale (1.0f);
    addAndMakeVisible (title);

    formats.registerBasicFormats();

    importButton.setTooltip (TRANS ("Add audio files (WAV, MP3, FLAC...) to the song. You can also drag them onto a lane"));
    importButton.onClick = [this] { showImportDialog(); };
    addAndMakeVisible (importButton);
    addAndMakeVisible (sectionsButton);
    sectionsButton.onClick = [this] { if (showSections) showSections(); };

    automateButton.setTooltip (TRANS ("Make an automation clip for any knob: the one you moved last, or pick one (channels, mixer, plugins). Automation plays in SONG mode"));
    automateButton.onClick = [this] { showAutomateMenu(); };
    addAndMakeVisible (automateButton);

    snapBox.addItem (TRANS ("Snap: auto"), 5);
    snapBox.addItem (TRANS ("Snap: bar"), 1);
    snapBox.addItem (TRANS ("Snap: beat"), 2);
    snapBox.addItem (TRANS ("Snap: step"), 3);
    snapBox.addItem (TRANS ("Snap: none"), 4);
    snapBox.setSelectedId (5, juce::dontSendNotification);
    snapBox.setTooltip (TRANS ("Grid that clips snap to (auto: the lines you see, finer as you zoom in). Hold Alt while dragging to move freely"));
    snapBox.onChange = [this]
    {
        const int id = snapBox.getSelectedId();
        state.playlistSnapBeats = id == 5 ? EditorState::snapAuto : id == 1 ? EditorState::snapBar
                                : id == 2 ? 1.0 : id == 3 ? stepBeats : 0.0;
    };
    addAndMakeVisible (snapBox);

    fullScreenButton.getProperties().set ("iconOnly", true);
    fullScreenButton.onClick = [this] { if (onFullScreenToggle) onFullScreenToggle(); };
    addAndMakeVisible (fullScreenButton);
    setFullScreenState (false);

    // Tools, like FL's playlist: Draw (place, move, resize) and Slice (cut clips in two).
    drawToolButton.setTooltip (TRANS ("Draw (P): click to place, drag clips to move them, drag their edges to resize. "
                                      "Audio clips: drag the squares at their top corners to fade, Alt + drag the right edge to stretch"));
    sliceToolButton.setTooltip (TRANS ("Slice (C): click a clip to cut it in two there, or drag down across several tracks "
                                       "to cut them all. Alt: no snap"));
    theme::setIcon (drawToolButton, theme::Icon::pencil);
    theme::setIcon (sliceToolButton, theme::Icon::slice);

    for (auto* b : { &drawToolButton, &sliceToolButton })
    {
        b->getProperties().set ("iconOnly", true);
        theme::setStyle (*b, "toggle");
        b->setClickingTogglesState (false);
        b->setWantsKeyboardFocus (true);
        b->setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (b);
    }

    drawToolButton.onClick = [this] { setSliceTool (false); };
    sliceToolButton.onClick = [this] { setSliceTool (true); };
    lanes->setWantsKeyboardFocus (true);
    setSliceTool (false);

    startTimerHz (30);
    frameSync = std::make_unique<juce::VBlankAttachment> (this, [this] { onFrame(); });
}

void Playlist::setSliceTool (bool shouldSlice)
{
    sliceTool = shouldSlice;
    drawToolButton.setToggleState (! sliceTool, juce::dontSendNotification);
    sliceToolButton.setToggleState (sliceTool, juce::dontSendNotification);
    lanes->setMouseCursor (sliceTool ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor);
}

void Playlist::setFullScreenState (bool isFullScreen)
{
    theme::setIcon (fullScreenButton, isFullScreen ? theme::Icon::exitFullScreen : theme::Icon::fullScreen);
    fullScreenButton.setTooltip (isFullScreen ? TRANS ("Back to the normal layout (Esc)")
                                              : TRANS ("Make the playlist fill the window (Esc goes back)"));
    fullScreenButton.repaint();
}

Playlist::~Playlist()
{
    stopTimer();
    importPool.removeAllJobs (true, 30000);

    for (auto& [hash, thumb] : thumbnails)
        thumb->removeAllChangeListeners();
}

void Playlist::showAutomateMenu()
{
    auto* edit = state.getEdit();

    if (edit == nullptr)
        return;

    // Every knob that can be automated, grouped like the app: channels, then the mixer.
    std::vector<std::pair<juce::String, juce::String>> targets;   // pluginID, paramID
    juce::PopupMenu menu, channels, mixer;

    auto addTarget = [&targets] (juce::PopupMenu& m, const juce::String& text, const juce::String& pluginID, const juce::String& paramID)
    {
        targets.push_back ({ pluginID, paramID });
        m.addItem ((int) targets.size(), text);
    };

    auto addPluginKnobs = [&] (juce::PopupMenu& m, te::Plugin& plugin)
    {
        if (isGeneratedPlugin (&plugin) || dynamic_cast<te::LevelMeterPlugin*> (&plugin) != nullptr)
            return;

        if (auto* vp = dynamic_cast<te::VolumeAndPanPlugin*> (&plugin))
        {
            addTarget (m, "Volume", vp->itemID.toString(), "volume");
            addTarget (m, "Pan", vp->itemID.toString(), "pan");
            return;
        }

        juce::PopupMenu knobs;

        for (auto* param : plugin.getAutomatableParameters())
            addTarget (knobs, param->getParameterName(), plugin.itemID.toString(), param->paramID);

        if (knobs.getNumItems() > 0)
            m.addSubMenu (plugin.getName(), knobs);
    };

    for (auto* t : getChannels (*edit))
    {
        juce::PopupMenu sub;

        for (auto* p : t->pluginList.getPlugins())
            addPluginKnobs (sub, *p);

        channels.addSubMenu (t->getName(), sub);
    }

    {
        juce::PopupMenu master;

        if (auto vp = edit->getMasterVolumePlugin())
            addPluginKnobs (master, *vp);

        for (auto* p : getMasterEffects (*edit))
            addPluginKnobs (master, *p);

        mixer.addSubMenu (TRANS ("Master"), master);
    }

    for (auto* insert : getInserts (*edit))
    {
        juce::PopupMenu sub;

        for (auto* p : insert->pluginList.getPlugins())
            addPluginKnobs (sub, *p);

        mixer.addSubMenu (juce::String (getInsertNumber (*edit, *insert)) + " " + insert->getName(), sub);
    }

    // The knob you moved last (ours, or a plugin's).
    for (auto& last : { state.lastTweaked, state.session.getSync() != nullptr ? state.session.getSync()->getLastTweakedParameter()
                                                                              : juce::String() })
    {
        const auto pluginID = last.upToFirstOccurrenceOf ("|", false, false), paramID = last.fromFirstOccurrenceOf ("|", false, false);

        if (last.isNotEmpty() && findParameter (*edit, pluginID, paramID) != nullptr)
            addTarget (menu, "Last moved: " + describeParameter (*edit, pluginID, paramID), pluginID, paramID);
    }

    if (menu.getNumItems() == 0)
        menu.addItem (-1, TRANS ("(move a knob, then come back here to automate it)"), false);

    menu.addSeparator();
    menu.addSubMenu (TRANS ("Channels"), channels);
    menu.addSubMenu (TRANS ("Mixer"), mixer);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (automateButton), [this, targets] (int r)
    {
        if (r >= 1 && r <= (int) targets.size() && state.createAutomation)
            state.createAutomation (targets[(size_t) r - 1].first, targets[(size_t) r - 1].second);
    });
}

//==============================================================================
/** An audio clip's settings, like FL's audio clip properties and Pro Tools' clip gain:
    volume, fades, pitch, speed (time-stretch), shown in a bubble next to the clip.
    Every change is shared and undoable (one step per drag). */
class ClipPropertiesPanel  : public juce::Component
{
public:
    ClipPropertiesPanel (EditorState& s, const juce::String& sid) : state (s), clipSid (sid)
    {
        auto clip = findClip();
        auto* edit = state.getEdit();

        if (! clip.isValid() || edit == nullptr)
            return;

        title = getAssetName (*edit, clip[ids::asset].toString());

        const double duration = clip[ids::duration];
        setUp (volume, TRANS ("Volume"), minClipGainDb, maxClipGainDb, 0.1, " dB", 0.0);
        setUp (fadeIn, TRANS ("Fade in"), 0.0, juce::jmax (1.0, duration * 1000.0), 1.0, " ms", 0.0);
        setUp (fadeOut, TRANS ("Fade out"), 0.0, juce::jmax (1.0, duration * 1000.0), 1.0, " ms", 0.0);
        setUp (pitch, TRANS ("Pitch"), -maxClipPitch, maxClipPitch, 1.0, " st", 0.0);
        setUp (fine, TRANS ("Fine"), -100.0, 100.0, 1.0, " ct", 0.0);
        setUp (speed, TRANS ("Speed"), minClipSpeed * 100.0, maxClipSpeed * 100.0, 1.0, " %", 100.0);
        speed.slider.setSkewFactorFromMidPoint (100.0);
        fadeIn.slider.setSkewFactorFromMidPoint (juce::jmin (500.0, duration * 250.0 + 1.0));
        fadeOut.slider.setSkewFactorFromMidPoint (juce::jmin (500.0, duration * 250.0 + 1.0));

        keepPitch.setButtonText (TRANS ("Keep the pitch when changing the speed"));
        keepPitch.setTooltip (TRANS ("On: faster or slower without sounding higher or lower (time-stretch). "
                                     "Off: like a record, faster also sounds higher"));
        keepPitch.onClick = [this]
        {
            if (auto c = findClip(); c.isValid())
                if (auto* e = state.getEdit())
                {
                    state.beginAction();

                    if (keepPitch.getToggleState()) c.removeProperty (ids::smode, &e->getUndoManager());
                    else                            c.setProperty (ids::smode, "resample", &e->getUndoManager());
                }
        };
        addAndMakeVisible (keepPitch);

        fitLabel.setText (TRANS ("Its tempo (BPM):"), juce::dontSendNotification);
        fitLabel.setColour (juce::Label::textColourId, theme::colours::muted);
        fitLabel.setFont (theme::ui (11.5f));
        addAndMakeVisible (fitLabel);
        bpmField.setInputRestrictions (6, "0123456789.,");
        bpmField.setTextToShowWhenEmpty ("90", theme::colours::dim);
        bpmField.setJustification (juce::Justification::centred);
        bpmField.onReturnKey = [this] { fitToTempo(); };
        addAndMakeVisible (bpmField);
        fitButton.setButtonText (TRANS ("Fit to the song"));
        fitButton.setTooltip (TRANS ("For a loop or beat made at another tempo: type its tempo, and the clip is "
                                     "sped up or slowed down to play in time with the song"));
        fitButton.onClick = [this] { fitToTempo(); };
        addAndMakeVisible (fitButton);

        resetButton.setButtonText (TRANS ("Reset"));
        resetButton.setTooltip (TRANS ("Volume 0 dB, no fades, original pitch and speed"));
        resetButton.onClick = [this] { resetAll(); };
        addAndMakeVisible (resetButton);

        normalizeButton.setButtonText (TRANS ("Normalize"));
        normalizeButton.setTooltip (TRANS ("Sets the volume so the loudest moment of this clip just reaches 0 dB "
                                           "(as loud as it goes without clipping)"));
        normalizeButton.onClick = [this] { normalize(); };
        addAndMakeVisible (normalizeButton);

        moveButton.setButtonText (TRANS ("Move to..."));
        moveButton.setTooltip (TRANS ("Puts this clip on another playlist track, exactly where it is in time (it can't slip off the beat)"));
        moveButton.onClick = [this] { showMoveMenu(); };
        addAndMakeVisible (moveButton);

        readValues();
        setSize (340, 316);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (theme::colours::text);
        g.setFont (theme::ui (13.0f, theme::Weight::bold));
        g.drawText (title, getLocalBounds().reduced (14, 0).removeFromTop (30), juce::Justification::centredLeft, true);
        g.setColour (theme::colours::line);
        g.fillRect (14, 30, getWidth() - 28, 1);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (14, 0);
        r.removeFromTop (38);

        for (auto* row : { &volume, &fadeIn, &fadeOut, &pitch, &fine, &speed })
        {
            auto line = r.removeFromTop (28);
            row->label.setBounds (line.removeFromLeft (70));
            row->slider.setBounds (line);
            r.removeFromTop (2);
        }

        keepPitch.setBounds (r.removeFromTop (26));
        r.removeFromTop (4);
        auto fit = r.removeFromTop (26);
        fitLabel.setBounds (fit.removeFromLeft (104));
        bpmField.setBounds (fit.removeFromLeft (54));
        fit.removeFromLeft (6);
        fitButton.setBounds (fit);
        r.removeFromTop (8);
        auto last = r.removeFromTop (26);
        resetButton.setBounds (last.removeFromRight (84));
        normalizeButton.setBounds (last.removeFromLeft (100));
        moveButton.setBounds (last.reduced (6, 0));
    }

private:
    struct Row
    {
        juce::Label label;
        juce::Slider slider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    };

    EditorState& state;
    juce::String clipSid, title;
    Row volume, fadeIn, fadeOut, pitch, fine, speed;
    juce::ToggleButton keepPitch;
    juce::Label fitLabel;
    juce::TextEditor bpmField;
    juce::TextButton fitButton, resetButton, normalizeButton, moveButton;
    bool reading = false;

    juce::ValueTree findClip() const
    {
        if (auto* edit = state.getEdit())
            for (auto& c : getClips (*edit))
                if (c[ids::sid].toString() == clipSid)
                    return c;

        return {};
    }

    void setUp (Row& row, const juce::String& name, double min, double max, double step, const juce::String& suffix, double reset)
    {
        row.label.setText (name, juce::dontSendNotification);
        row.label.setColour (juce::Label::textColourId, theme::colours::muted);
        row.label.setFont (theme::ui (12.0f));
        row.slider.setRange (min, max, step);
        row.slider.setTextValueSuffix (suffix);
        row.slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 76, 22);
        row.slider.setDoubleClickReturnValue (true, reset);
        row.slider.onDragStart = [this] { state.beginAction(); };
        row.slider.onValueChange = [this, &row]
        {
            if (! reading)
            {
                if (! row.slider.isMouseButtonDown())
                    state.beginAction();   // typed in, or double-clicked back

                apply (row);
            }
        };
        addAndMakeVisible (row.label);
        addAndMakeVisible (row.slider);
    }

    void readValues()
    {
        auto clip = findClip();

        if (! clip.isValid())
            return;

        const juce::ScopedValueSetter<bool> svs (reading, true);
        volume.slider.setValue (getClipGainDb (clip), juce::dontSendNotification);
        fadeIn.slider.setValue (getClipFadeIn (clip) * 1000.0, juce::dontSendNotification);
        fadeOut.slider.setValue (getClipFadeOut (clip) * 1000.0, juce::dontSendNotification);
        const double p = getClipPitch (clip);
        const double whole = std::round (p);
        pitch.slider.setValue (whole, juce::dontSendNotification);
        fine.slider.setValue (std::round ((p - whole) * 100.0), juce::dontSendNotification);
        speed.slider.setValue (getClipSpeed (clip) * 100.0, juce::dontSendNotification);
        keepPitch.setToggleState (getClipKeepsPitch (clip), juce::dontSendNotification);
    }

    void apply (Row& row)
    {
        auto clip = findClip();
        auto* edit = state.getEdit();

        if (! clip.isValid() || edit == nullptr)
            return;

        auto* um = &edit->getUndoManager();
        auto set = [&] (const juce::Identifier& id, double value, double defaultValue)
        {
            if (std::abs (value - defaultValue) < 1.0e-9) clip.removeProperty (id, um);
            else                                          clip.setProperty (id, value, um);
        };

        if (&row == &volume)
            set (ids::gain, volume.slider.getValue(), 0.0);
        else if (&row == &fadeIn || &row == &fadeOut)
            setClipFades (*edit, clip, fadeIn.slider.getValue() / 1000.0, fadeOut.slider.getValue() / 1000.0);
        else if (&row == &pitch || &row == &fine)
            set (ids::pitch, pitch.slider.getValue() + fine.slider.getValue() / 100.0, 0.0);
        else if (&row == &speed)
            setClipSpeed (*edit, clip, speed.slider.getValue() / 100.0);

        readValues();   // fades may have been shortened to fit
    }

    void fitToTempo()
    {
        auto clip = findClip();
        auto* edit = state.getEdit();
        const double itsBpm = bpmField.getText().replaceCharacter (',', '.').getDoubleValue();

        if (! clip.isValid() || edit == nullptr || itsBpm < 20.0 || itsBpm > 400.0)
            return;

        // The song's tempo where the clip starts.
        const auto& ts = edit->tempoSequence;
        const double songBpm = ts.getTempoAt (ts.toTime (te::BeatPosition::fromBeats ((double) clip[ids::start]))).getBpm();
        state.beginAction();
        setClipSpeed (*edit, clip, songBpm / itsBpm);
        readValues();
    }

    /** Move to (2.3.1): the playlist tracks as a menu; the clip goes straight to the one picked. */
    void showMoveMenu()
    {
        auto clip = findClip();
        auto* edit = state.getEdit();

        if (! clip.isValid() || edit == nullptr)
            return;

        moveToMenu (*edit, clip[ids::lane], 1)
            .showMenuAsync (juce::PopupMenu::Options().withTargetComponent (moveButton),
                            [safe = juce::Component::SafePointer<ClipPropertiesPanel> (this)] (int r)
        {
            if (safe == nullptr || r <= 0)
                return;

            if (auto c = safe->findClip(); c.isValid())
            {
                safe->state.beginAction();
                moveClipToLane (safe->state, c, r - 1);
            }
        });
    }

    /** Normalize (2.3, Pro Tools' clip gain "to peak"): the part of the file this clip
        plays is read once, and the clip's volume set so its loudest sample reaches 0 dB. */
    void normalize()
    {
        auto clip = findClip();
        auto* edit = state.getEdit();

        if (! clip.isValid() || edit == nullptr)
            return;

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const auto file = state.session.getAssetStore().getFile (clip[ids::asset].toString());
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

        if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        {
            state.session.logMessage (TRANS ("Normalize: this clip's sound isn't on this PC yet"));
            return;
        }

        const double offset = clip[ids::offset];
        const double used = (double) clip[ids::duration] * getClipSpeed (clip);   // seconds of the file the clip plays
        const auto first = juce::jlimit ((juce::int64) 0, reader->lengthInSamples, (juce::int64) (offset * reader->sampleRate));
        const auto count = juce::jmin (reader->lengthInSamples - first, (juce::int64) std::ceil (used * reader->sampleRate));

        if (count <= 0)
            return;

        float lowL = 0.0f, highL = 0.0f, lowR = 0.0f, highR = 0.0f;
        reader->readMaxLevels (first, count, lowL, highL, lowR, highR);
        const float peak = juce::jmax (std::abs (lowL), std::abs (highL), std::abs (lowR), std::abs (highR));

        if (peak < 1.0e-5f)
        {
            state.session.logMessage (TRANS ("Normalize: this clip is silent"));
            return;
        }

        const double gainDb = juce::jlimit (minClipGainDb, maxClipGainDb, -(double) juce::Decibels::gainToDecibels (peak));
        state.beginAction();

        if (std::abs (gainDb) < 0.005)  clip.removeProperty (ids::gain, &edit->getUndoManager());
        else                            clip.setProperty (ids::gain, gainDb, &edit->getUndoManager());

        state.session.logMessage (TRANS ("Normalized: the clip's volume is now {DB} dB")
                                    .replace ("{DB}", (gainDb > 0.0 ? "+" : "") + juce::String (gainDb, 1)));
        readValues();
    }

    void resetAll()
    {
        auto clip = findClip();
        auto* edit = state.getEdit();

        if (! clip.isValid() || edit == nullptr)
            return;

        state.beginAction();
        auto* um = &edit->getUndoManager();
        setClipSpeed (*edit, clip, 1.0);

        for (auto* id : { &ids::gain, &ids::pitch, &ids::fi, &ids::fo, &ids::smode })
            clip.removeProperty (*id, um);

        readValues();
    }
};

void Playlist::showClipProperties (const juce::String& clipSid, juce::Rectangle<int> clipArea)
{
    auto panel = std::make_unique<ClipPropertiesPanel> (state, clipSid);

    if (panel->getWidth() == 0)
        return;   // the clip is gone

    // Inside the main window (not a see-through window of its own: those don't draw well everywhere).
    auto* top = getTopLevelComponent();
    juce::CallOutBox::launchAsynchronously (std::move (panel), top != nullptr ? top->getLocalArea (nullptr, clipArea) : clipArea, top);
}

void Playlist::bounceClip (const juce::String& clipSid, Bouncer::Mode mode)
{
    auto* edit = state.getEdit();
    auto* sync = state.session.getSync();

    if (edit == nullptr || sync == nullptr || state.session.isProjectInSafeMode() || state.session.isRecording())
        return;

    if (bouncer == nullptr)
        bouncer = std::make_unique<Bouncer> (edit->engine, state.session.getAssetStore());

    auto snapshot = sync->createSnapshot();
    auto sourceState = [clipSid] (te::Edit& songEdit)
    {
        juce::ValueTree source ("SOURCE");
        for (auto c : song::getClips (songEdit))
            if (c[ids::sid].toString() == clipSid)
            {
                source.appendChild (c.createCopy(), nullptr);
                if (auto pattern = song::findPattern (songEdit, c[ids::pattern].toString()); pattern.isValid())
                    source.appendChild (pattern.createCopy(), nullptr);
                break;
            }
        return source;
    };
    const auto error = bouncer->start (snapshot, clipSid,
                                       [safe = juce::Component::SafePointer<Playlist> (this), root = edit->state,
                                        sourceState, original = sourceState (*edit),
                                        hash = sync->computeContentHash(), sequence = sync->getPluginChangeSequence()] (const Bouncer::Result& r)
    {
        auto* e = safe != nullptr ? safe->state.getEdit() : nullptr;

        if (e == nullptr)
            return;

        if (! r.ok())
        {
            safe->state.session.logMessage (TRANS ("Bounce failed") + ": " + r.error);
            return;
        }

        auto* current = safe->state.session.getSync();
        if (root != e->state || ! current || safe->state.session.isRecording()
            || (r.mode == Bouncer::Mode::replace && ! original.isEquivalentTo (sourceState (*e)))
            || (r.mode != Bouncer::Mode::replace
                && (hash != current->computeContentHash() || current->hasPluginChangesSince (sequence))))
        {
            safe->state.session.logMessage (TRANS ("Song changed during bounce. Please retry."));
            return;
        }
        safe->state.beginAction();
        const auto clips = Bouncer::apply (*e, r);

        if (clips.isEmpty())
        {
            safe->state.session.logMessage (TRANS ("Clip unavailable or no free audible track below"));
            return;
        }

        safe->state.session.logMessage (TRANS ("Bounced into {N} audio clip(s) - they are being sent to the others (Ctrl+Z puts the clip back)")
                                          .replace ("{N}", juce::String (clips.size()))
                                        + (r.silentChannels > 0 ? " - " + TRANS ("{N} silent channel(s) left out").replace ("{N}", juce::String (r.silentChannels))
                                                                : juce::String()));
        safe->state.selectedChannel = safe->state.placeAudioChannel = clips.getFirst()[ids::ch].toString();

        if (safe->state.onSelectionChanged)
            safe->state.onSelectionChanged();

        safe->refresh();
    }, mode);

    state.session.logMessage (error.isNotEmpty() ? TRANS ("Bounce failed") + ": " + error : TRANS ("Bouncing to audio..."));
}

void Playlist::showImportDialog()
{
    chooser = filedialogs::makeChooser (TRANS ("Import audio"), juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg", this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                            | juce::FileBrowserComponent::canSelectMultipleItems,
                          [this] (const juce::FileChooser& fc)
    {
        auto* edit = state.getEdit();

        if (edit == nullptr || fc.getResults().isEmpty())
            return;

        // First lane that is free at the song start marker.
        int lane = 0;
        const auto clips = getClips (*edit);

        for (; lane < numLanes - 1; ++lane)
        {
            bool busy = false;

            for (auto& c : clips)
                if ((int) c[ids::lane] == lane && (double) c[ids::start] <= state.songStartBeat
                     && (double) c[ids::start] + getClipLength (*edit, c) > state.songStartBeat)
                    busy = true;

            if (! busy)
                break;
        }

        importFiles (fc.getResults(), lane, state.songStartBeat);
    });
}

juce::AudioThumbnail& Playlist::getThumbnail (const juce::String& hash, const juce::File& file)
{
    if (const auto it = thumbnails.find (hash); it != thumbnails.end())
        return *it->second;

    auto thumb = std::make_unique<juce::AudioThumbnail> (256, formats, thumbCache);
    thumb->setSource (new juce::FileInputSource (file));
    thumb->addChangeListener (lanes.get());
    return *thumbnails.emplace (hash, std::move (thumb)).first->second;
}

void Playlist::importFiles (const juce::Array<juce::File>& files, int lane, double startBeat, double speed)
{
    if (state.getEdit() == nullptr)
        return;
    const int openedSong = state.session.getOpenedSongs();   // (a fresh copy of the same song in a session is still this song)
    for (int i = 0; i < files.size(); ++i)
    {
        const auto file = files[i];
        const int targetLane = juce::jmin (numLanes - 1, lane + i);
        auto* store = &state.session.getAssetStore();
        state.session.logMessage ("Importing " + file.getFileName() + "...");

        juce::Component::SafePointer<Playlist> safePlaylist (this);   // made here, on the message thread

        importPool.addJob ([safePlaylist, file, targetLane, startBeat, store, speed, openedSong]
        {
            auto result = store->importAudioFile (file);   // converts to FLAC (background thread)

            juce::MessageManager::callAsync ([safe = safePlaylist, result, file, targetLane, startBeat, speed, openedSong]
            {
                if (safe == nullptr)
                    return;

                auto* edit = safe->state.getEdit();

                if (edit == nullptr || safe->state.session.getOpenedSongs() != openedSong)
                {
                    safe->state.session.logMessage (TRANS ("The song changed before this could be added:") + " " + file.getFileName());
                    return;
                }
                if (! result.ok())
                {
                    safe->state.session.logMessage (result.error.isNotEmpty() ? result.error : "Import failed");
                    return;
                }

                safe->state.beginAction();
                auto clip = addImportedAudio (*edit, result, file.getFileName(), targetLane, startBeat);

                if (clip.isValid())
                {
                    if (std::abs (speed - 1.0) > 1.0e-6)
                        setClipSpeed (*edit, clip, speed);
                    routeTakeAndTell (safe->state, clip);
                    safe->state.selectedChannel = clip[ids::ch].toString();
                    safe->state.placeAudioChannel = safe->state.selectedChannel;
                    safe->state.session.logMessage ("Added " + file.getFileName() + " ("
                                                     + juce::String (result.lengthSeconds, 1) + " s) - it is being sent to the others");

                    if (safe->state.onSelectionChanged)
                        safe->state.onSelectionChanged();
                }
            });
        });
    }
}

void Playlist::modelChanged (juce::ValueTree node, const juce::ValueTree& parent)
{
    if (! juce::MessageManager::getInstance()->isThisTheMessageThread())
    {
        ++songChanges;
        needsFullRefresh = true;
        return;
    }

    if (needsFullRefresh.load())
        return;

    // A removal reports the previous parent separately, after the child is detached.
    auto clip = node.hasType (ids::PCLIP) ? node : (parent.isValid() ? parent : node);
    while (clip.isValid() && ! clip.hasType (ids::PCLIP))
        clip = clip.getParent();

    const auto clipParent = clip.getParent();
    const auto list = clipParent.isValid() ? clipParent : parent;
    const auto model = list.getParent();
    const auto* edit = state.getEdit();
    const auto sid = clip[ids::sid].toString();

    if (edit != nullptr && sid.isNotEmpty() && list.hasType (ids::PLAYLIST)
        && model.hasType (ids::SONGMODEL) && model.getParent() == edit->state
        && changedClips.size() < 128)
    {
        // Clip-only changes bypass the full SongCache generation. Invalidate
        // before any paint, including one preceding the batched refresh.
        if (lanes != nullptr)
            lanes->songCache.placementsValid = false;
        changedClips.addIfNotAlreadyThere (sid);
        return;
    }

    ++songChanges;
    needsFullRefresh = true;
}

void Playlist::refresh (bool allowClipChanges)
{
    const bool fullRefresh = needsFullRefresh.exchange (false);
    if (fullRefresh)
        ++songChanges;
    auto changes = std::move (changedClips);
    changedClips.clear();
    overview->songChanged();

    auto* edit = state.getEdit();
    if (allowClipChanges && ! fullRefresh && ! changes.isEmpty() && edit != nullptr
        && ! lanes->hasDropPreview() && getSongLengthBeats (*edit) == laidOutSongEnd)
    {
        lanes->repaintChangedClips (*edit, changes);
        return;
    }

    auto* audio = state.getPlaceAudioChannel();
    const auto placing = audio != nullptr ? audio->getName() : state.getPattern()[ids::name].toString();
    title.setText (juce::String::fromUTF8 ("\xc2\xb7 ") + TRANS ("click to place") + " \"" + placing + "\"", juce::dontSendNotification);
    title.setTooltip (TRANS ("Click to place") + " \"" + placing + "\". " + TRANS ("Drag to move, drag the edges to resize, right-click to delete (right-click a clip's name: rename, colour, insert), Alt: no snap. Drop audio files here"));
    lanes->songCache.placementsValid = false;
    lanes->forgetPaintedClips();
    updateRows();
    layoutContent();
    lanes->repaint();
    ruler->repaint();
    header->repaint();   // track names
}

void Playlist::paint (juce::Graphics& g)
{
    theme::fillPanel (g, getLocalBounds());
    auto top = getLocalBounds().removeFromTop (headerHeight).reduced (12, 0);
    theme::drawPanelTitle (g, top, TRANS ("Playlist"));

    if (overview->isVisible())
    {
        // Beside the strip: how long the song is.
        auto* edit = state.getEdit();
        const double seconds = edit != nullptr ? beatsToSeconds (*edit, laidOutSongEnd) : 0.0;
        const auto length = juce::String ((int) seconds / 60) + ":" + juce::String ((int) seconds % 60).paddedLeft ('0', 2);
        auto cell = overview->getBounds().withX (1).withWidth (laneHeaderWidth - 1).reduced (8, 0);
        g.setColour (theme::colours::text);
        g.setFont (theme::mono (13.0f, true));
        g.drawText (length, cell.removeFromLeft (48), juce::Justification::centredLeft, false);
        g.setColour (theme::colours::dim);
        g.setFont (theme::ui (11.0f));
        g.drawText (TRANS ("{N} bars").replace ("{N}", juce::String ((int) std::ceil (laidOutSongEnd / state.getBeatsPerBar()))),
                    cell, juce::Justification::centredRight, true);
    }

    if (theme::isPrisma())
        return;

    g.setColour (theme::colours::line);
    g.fillRect (1, snapBox.getBottom() + 4, getWidth() - 2, 1);
}

void Playlist::paintOverChildren (juce::Graphics& g)
{
    theme::framePanel (g, getLocalBounds());
}

void Playlist::resized()
{
    auto r = getLocalBounds().reduced (1);
    auto top = r.removeFromTop (headerHeight - 1).reduced (8, 5);
    fullScreenButton.setBounds (top.removeFromRight (30));
    top.removeFromRight (6);
    const int titleWidth = (int) std::ceil (juce::GlyphArrangement::getStringWidth (theme::type::title(), TRANS ("Playlist"))) + 18;
    constexpr int toolsWidth = 30 + 3 + 30 + 8;
    constexpr int actionsWidth = 104 + 6 + 124 + 6 + 112;
    constexpr int sectionsWidth = 84;
    // Keep the edit tools available when lyrics and both browsers share a narrow window.
    const bool wrap = top.getWidth() < titleWidth + sectionsWidth + toolsWidth + 8 + actionsWidth;
    auto actions = wrap ? r.removeFromTop (headerHeight).reduced (8, 5) : top.removeFromRight (actionsWidth);
    const int extra = juce::jmax (0, actions.getWidth() - actionsWidth) / 3;
    snapBox.setBounds (actions.removeFromRight (112 + extra));
    actions.removeFromRight (6);
    importButton.setBounds (actions.removeFromRight (124 + extra));
    actions.removeFromRight (6);
    automateButton.setBounds (actions);
    if (! wrap) top.removeFromRight (8);
    sliceToolButton.setBounds (top.removeFromRight (30));
    top.removeFromRight (3);
    drawToolButton.setBounds (top.removeFromRight (30));
    top.removeFromRight (8);
    top.removeFromLeft (titleWidth);
    sectionsButton.setBounds (top.removeFromLeft (sectionsWidth));
    title.setBounds (top.getWidth() >= 90 ? top.withTrimmedLeft (6) : juce::Rectangle<int>());

    overview->setVisible (theme::isPrisma() && r.getHeight() >= 200);

    if (overview->isVisible())
    {
        overview->setBounds (r.removeFromTop (Overview::height).withTrimmedLeft (laneHeaderWidth).withTrimmedRight (4));
        r.removeFromTop (4);
    }

    auto rulerRow = r.removeFromTop (rulerHeight);
    rulerRow.removeFromLeft (laneHeaderWidth);
    heightHandle->setBounds (rulerRow.removeFromRight (viewport->getScrollBarThickness()));
    ruler->setBounds (rulerRow);

    header->setBounds (r.removeFromLeft (laneHeaderWidth).withTrimmedBottom (viewport->getScrollBarThickness()));
    viewport->setBounds (r);
    layoutContent();
}

void Playlist::updateRows()
{
    rows.clear();
    rowOfLane.assign ((size_t) numLanes, 0);
    auto* edit = state.getEdit();
    const auto groups = edit != nullptr ? getLaneGroups (*edit) : juce::Array<LaneGroup>();
    int next = 0;   // the next group to meet

    for (int lane = 0; lane < numLanes;)
    {
        while (next < groups.size() && groups.getReference (next).last() < lane)
            ++next;

        if (next < groups.size() && groups.getReference (next).first == lane)
        {
            const auto& g = groups.getReference (next);
            const bool folded = state.foldedGroups.count (g.sid) > 0;
            const int headerRow = (int) rows.size();
            rows.push_back ({ -1, g, folded });

            for (int i = g.first; i <= g.last(); ++i)
            {
                if (folded)
                {
                    rowOfLane[(size_t) i] = headerRow;
                }
                else
                {
                    rowOfLane[(size_t) i] = (int) rows.size();
                    rows.push_back ({ i, g, false });
                }
            }

            lane = g.last() + 1;
            continue;
        }

        rowOfLane[(size_t) lane] = (int) rows.size();
        rows.push_back ({ lane, {}, false });
        ++lane;
    }
}

int Playlist::laneAtRowY (int y) const
{
    if (rows.empty())
        return juce::jlimit (0, numLanes - 1, y / laneHeight);

    const auto& r = rows[(size_t) rowAtY (y)];
    return r.lane >= 0 ? r.lane : r.group.first;
}

bool Playlist::isLaneHidden (int lane) const
{
    if (rows.empty() || ! juce::isPositiveAndBelow (lane, numLanes))
        return false;

    return rows[(size_t) rowOfLane[(size_t) lane]].lane != lane;
}

void Playlist::setGroupFolded (const juce::String& groupSid, bool folded)
{
    if (folded)
        state.foldedGroups.insert (groupSid);
    else
        state.foldedGroups.erase (groupSid);

    refresh();
}

double Playlist::shownBeats() const
{
    const double bar = state.getBeatsPerBar();
    const double songBeats = laidOutSongEnd;
    return juce::jmax (64.0 * bar, songBeats + 16.0 * bar);
}

float Playlist::maxPixelsPerBeat() const
{
    // Up to 4000 px a beat (at 150 BPM a pixel is about 4 samples); the lanes' width stays
    // under 8 million pixels, where drawing positions are still exact.
    return (float) juce::jlimit (120.0, 4000.0, 8.0e6 / shownBeats());
}

double Playlist::gridBeats() const
{
    const double bar = state.getBeatsPerBar();

    if (pixelsPerBeat * bar < minGridPixels * 2.0f || pixelsPerBeat < minGridPixels)
        return bar;

    double grid = 1.0;

    while (grid > 1.0 / 256.0 && grid * 0.5 * pixelsPerBeat >= minGridPixels)
        grid *= 0.5;

    return grid;
}

void Playlist::layoutContent()
{
    auto* edit = state.getEdit();
    laidOutSongEnd = edit != nullptr ? getSongLengthBeats (*edit) : 4.0;
    state.playlistAutoGrid = gridBeats();
    lanes->setSize (juce::jmax (viewport->getMaximumVisibleWidth(), (int) std::ceil (shownBeats() * pixelsPerBeat)),
                    totalRowsHeight());
}

void Playlist::setZoom (float newPixelsPerBeat, float anchorX)
{
    newPixelsPerBeat = juce::jlimit (minPixelsPerBeat, maxPixelsPerBeat(), newPixelsPerBeat);   // far out: a whole song on screen
    if (newPixelsPerBeat == pixelsPerBeat)
        return;

    const double anchorBeat = anchorX / pixelsPerBeat;
    const float anchorOnScreen = anchorX - (float) viewport->getViewPositionX();

    pixelsPerBeat = newPixelsPerBeat;
    lanes->forgetPaintedClips();
    layoutContent();
    viewport->setViewPosition (juce::jmax (0, (int) (anchorBeat * pixelsPerBeat - anchorOnScreen)), viewport->getViewPositionY());
    lanes->repaint();
    ruler->repaint();
    overview->repaint();
}

double Playlist::timeDrawingForTest (float newPixelsPerBeat, juce::Point<int> scroll, juce::Rectangle<int> area, int times)
{
    std::vector<double> ms;

    for (int i = 0; i < juce::jmax (1, times); ++i)
    {
        const auto start = juce::Time::getMillisecondCounterHiRes();
        newPixelsPerBeat = juce::jlimit (minPixelsPerBeat, maxPixelsPerBeat(), newPixelsPerBeat);

        if (newPixelsPerBeat != pixelsPerBeat)
        {
            pixelsPerBeat = newPixelsPerBeat;
            lanes->forgetPaintedClips();
            layoutContent();
        }

        viewport->setViewPosition (scroll);
        const auto image = viewport->createComponentSnapshot (area.isEmpty() ? viewport->getLocalBounds() : area, true);
        juce::ignoreUnused (image);
        ms.push_back (juce::Time::getMillisecondCounterHiRes() - start);
    }

    std::sort (ms.begin(), ms.end());
    return ms[ms.size() / 2];
}

void Playlist::timerCallback()
{
    auto* edit = state.getEdit();
    lanes->cursorLayer.update (*lanes, lanes->othersPointers());

    if (++ticksSinceOverview >= 6)
    {
        ticksSinceOverview = 0;
        overview->catchUp();
    }

    // The tracks' arm / monitor buttons follow changes made elsewhere (Rec's menu, the mixer).
    if (++ticksSinceArmCheck >= 10 && edit != nullptr)
    {
        ticksSinceArmCheck = 0;
        auto& rec = state.session.getRecorder();
        juce::String sig;

        for (auto* t : getInserts (*edit))
        {
            const auto id = t->itemID.toString();
            sig << id.getLastCharacters (4) << (rec.getInputFor (id).isNotEmpty() ? "i" : "") << (rec.isArmed (id) ? "a" : "")
                << (rec.isMonitored (id) ? "" : "m") << (rec.isMonitoring() ? "" : "M") << ";";
        }

        if (sig != armSignature)
        {
            armSignature = sig;
            header->repaint();
        }
    }
}

double Playlist::PlayheadClock::step (double reported, double now)
{
    const double predicted = seconds + (now - takenAt);

    // A jump (a click on the ruler, a loop going round, a stall): take the engine's position.
    if (! running || std::abs (reported - predicted) > 0.12)
        seconds = reported;
    else   // else run on, a little towards the engine's position each frame (never backwards)
        seconds = juce::jmax (seconds, predicted + (reported - predicted) * 0.08);

    running = true;
    takenAt = now;
    return seconds;
}

int Playlist::followForTest (double beat)
{
    lastFollowScroll = 0.0;
    followPlayhead (beat);
    return viewport->getViewPositionX();
}

void Playlist::followPlayhead (double beat)
{
    // Not while the user works in the playlist (dragging a clip, the scroll bar, drawing).
    if (follow == Follow::off || isMouseButtonDown (true))
        return;

    // Each move of the view draws all of it again: in a big song that can take longer than a
    // frame. Then the view moves less often (the playhead still moves every frame), so that
    // drawing never takes more than about half of the app's time.
    const double now = juce::Time::getMillisecondCounterHiRes();

    if (follow == Follow::smooth && now - lastFollowScroll < juce::jmin (100.0, viewPaintMs * 2.0))
        return;

    const auto x = (float) (beat * pixelsPerBeat);
    const int viewWidth = viewport->getViewWidth(), scroll = viewport->getViewPositionX();
    const int maxScroll = juce::jmax (0, lanes->getWidth() - viewWidth);
    int target = scroll;

    if (follow == Follow::pages)
    {
        if (x < (float) scroll || x > (float) (scroll + viewWidth - 24))
            target = juce::roundToInt (x) - 24;
    }
    else
    {
        target = juce::roundToInt (x - (float) viewWidth * 0.4f);   // the playhead stays at 40 % of the view
    }

    target = juce::jlimit (0, maxScroll, target);

    if (target != scroll)
    {
        lastFollowScroll = now;
        viewport->setViewPosition (target, viewport->getViewPositionY());
    }
}

void Playlist::onFrame()
{
    viewport->stepGlide();

    auto* edit = state.getEdit();
    const bool playing = edit != nullptr && edit->getTransport().isPlaying() && state.session.isSongMode();

    if (playing != wasPlaying)
    {
        wasPlaying = playing;
        clock.running = false;
        shownPlayBeat = -1.0;
        lanes->repaint (viewport->getViewArea());
        ruler->repaint();
        overview->movePlayhead();
        lastPlayheadX = -1;
    }

    if (! playing)
        return;

    auto& transport = edit->getTransport();
    double reported = transport.getPosition().inSeconds();

    if (auto* context = transport.getCurrentPlaybackContext())
        reported = context->getPosition().inSeconds();   // straight from the engine (between the 50 Hz updates)

    const double seconds = clock.step (reported, juce::Time::getMillisecondCounterHiRes() * 0.001);
    shownPlayBeat = juce::jmax (0.0, edit->tempoSequence.toBeats (te::TimePosition::fromSeconds (seconds)).inBeats());
    followPlayhead (shownPlayBeat);
    overview->movePlayhead();

    // Only the strips where the playhead was and is now: repainting the whole view every
    // frame (all its clips and waveforms) made big songs lag, the more so zoomed in. (When
    // the view itself moves, it is all drawn again anyway.)
    const auto exact = (float) (shownPlayBeat * pixelsPerBeat);
    const int x = juce::roundToInt (exact * 4.0f);   // in quarter pixels: the playhead is drawn between pixels

    if (x != lastPlayheadX)
    {
        const auto view = viewport->getViewArea();
        const int scroll = viewport->getViewPositionX();

        for (int quarter : { lastPlayheadX, x })
            if (quarter >= 0)
            {
                const int px = quarter / 4;
                lanes->repaint (px - 3, view.getY(), 7, view.getHeight());
                ruler->repaint (px - scroll - 6, 0, 13, ruler->getHeight());
            }

        lastPlayheadX = x;
    }

}

Playlist::View Playlist::currentView() const
{
    return { viewport->getViewPosition(), lanes->selected };
}

void Playlist::restoreView (const View& v)
{
    viewport->setViewPosition (v.position);
    lanes->selected.clear();
    if (auto* edit = state.getEdit())
        for (auto c : getClips (*edit))
            if (v.selection.contains (c[ids::sid].toString()))
                lanes->selected.add (c[ids::sid].toString());
    lanes->repaint();
}

juce::ValueTree Playlist::actionClip() const
{
    if (auto* edit = state.getEdit())
    {
        auto sid = lanes->selected.isEmpty() ? state.placeAudioClip : lanes->selected[0];
        if (lanes->selected.size() > 1 || sid.isEmpty()) return {};
        for (auto c : getClips (*edit))
            if (c[ids::sid].toString() == sid && (! lanes->selected.isEmpty()
                || (isAudioClip (c) && c[ids::ch].toString() == state.placeAudioChannel)))
                return c;
    }
    return {};
}

void Playlist::stripSelected (const juce::String& sid)
{
    auto clip = actionClip();
    if (clip.isValid() && clip[ids::sid].toString() == sid && ! clip.hasProperty ("compGroup"))
        stripSilence (state, clip);
}

void Playlist::revealBeat (double beat)
{
    viewport->setViewPosition (juce::jmax (0, juce::roundToInt (beat * pixelsPerBeat) - 24), viewport->getViewPositionY());
    state.songStartBeat = beat;
    repaint();
}

void Playlist::duplicateSection (juce::String sid, double endBeat)
{
    auto* edit = state.getEdit();
    if (edit == nullptr) return;
    auto range = sections::rangeFor (*edit, sid, endBeat);
    if (! range.valid()) return;
    auto bar = state.getBeatsPerBar();
    auto* ask = new juce::AlertWindow (TRANS ("Duplicate section"), TRANS ("Only complete clips on clear tracks."),
                                       juce::MessageBoxIconType::NoIcon, filedialogs::owner (this));
    ask->addTextEditor ("bar", juce::String ((int) std::ceil (range.end / bar) + 1), TRANS ("Destination bar"));
    ask->getTextEditor ("bar")->setInputRestrictions (5, "0123456789");
    ask->addButton (TRANS ("Preview"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    ask->addButton (TRANS ("Cancel"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    auto safe = juce::Component::SafePointer<Playlist> (this);
    auto root = edit->state;
    ask->enterModalState (true, juce::ModalCallbackFunction::create ([safe, ask, sid, root, bar, range] (int r)
    {
        if (! safe || r != 1) return;
        auto* e = safe->state.getEdit();
        const int to = ask->getTextEditorContents ("bar").getIntValue();
        if (! e || e->state != root || to < 1 || bar != safe->state.getBeatsPerBar()) return;
        auto now = sections::rangeFor (*e, sid, range.end);
        if (now.start != range.start || now.end != range.end) return;
        const double destination = bar * (to - 1);
        auto p = sections::inspect (*e, range, destination);
        juce::StringArray lanesUsed;
        for (auto lane : p.lanes) lanesUsed.add (juce::String (lane + 1));
        juce::String info;
        info << TRANS ("Bars") << " " << juce::String (1 + range.start / bar, 2) << " – " << juce::String (1 + range.end / bar, 2)
             << " → " << to << "\n" << TRANS ("Tracks") << "  " << lanesUsed.joinIntoString (", ")
             << "\n" << TRANS ("Clips") << "  " << p.clips.size() << "    " << TRANS ("Collisions") << "  " << p.collisions
             << "\n" << TRANS ("Excluded clips") << "  " << p.excluded << "\n"
             << TRANS ("Edges, comps, automation, tempo and markers stay in place.");
        auto hash = safe->state.session.getSync()->computeContentHash();
        auto options = juce::MessageBoxOptions().withTitle (TRANS ("Duplicate section")).withMessage (info)
                         .withAssociatedComponent (safe.getComponent()).withButton (p.allowed() ? TRANS ("Duplicate") : TRANS ("Close"), 1);
        if (p.allowed()) options = options.withButton (TRANS ("Cancel"), 0);
        juce::AlertWindow::showAsync (options, [safe, root, range, destination, hash, allowed = p.allowed()] (int choice)
        {
            if (! safe || ! allowed || choice != 1) return;
            auto* target = safe->state.getEdit();
            if (! target || target->state != root || hash != safe->state.session.getSync()->computeContentHash()
                || ! sections::duplicate (*target, range, destination))
                safe->state.session.logMessage (TRANS ("Song changed. Preview the section again."));
        });
    }), true);
}
