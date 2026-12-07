#include "PluginScanner.h"
#include "Theme.h"

namespace pluginscan
{
namespace
{
juce::File moduleRoot (juce::File file)
{
    for (auto parent = file; parent != parent.getParentDirectory(); parent = parent.getParentDirectory())
        if (parent.hasFileExtension ("vst3"))
            return parent;
    return file;
}

juce::String formatOf (const juce::File& file)
{
    return file.hasFileExtension ("vst3") ? "VST3" : file.hasFileExtension ("so") ? "VST" : juce::String();
}

std::vector<Row> rowsFor (const Catalog& catalog)
{
    std::vector<Row> rows;
    for (const auto& [key, entry] : catalog.all())
        rows.push_back ({ key, key.fromFirstOccurrenceOf ("|", false, false), key.upToFirstOccurrenceOf ("|", false, false), entry });
    return rows;
}

bool failed (const juce::String& status)
{
    return status == "failed" || status == "timeout";
}

void setAvailability (juce::KnownPluginList& list, const juce::String& key, const juce::String& status,
                      const juce::Array<juce::PluginDescription>& types)
{
    const auto path = key.fromFirstOccurrenceOf ("|", false, false);
    const auto format = key.upToFirstOccurrenceOf ("|", false, false);
    const bool valid = status == "valid";
    for (const auto& known : list.getTypes())
        if (known.pluginFormatName == format && known.fileOrIdentifier == path
            && (! valid || std::none_of (types.begin(), types.end(), [&] (const auto& type) { return known.isDuplicateOf (type); })))
            list.removeType (known);

    if (valid)
    {
        list.removeFromBlacklist (path);
        for (const auto& type : types)
            list.addType (type);
    }
    else if (failed (status))
        list.addToBlacklist (path);
}

void addResult (Progress& progress, const juce::String& status)
{
    if (status == "valid")
        ++progress.valid;
    else if (status == "excluded")
        ++progress.excluded;
    else
        ++progress.failed;
}

}

std::vector<Candidate> discoverCandidates (const Request& request, const juce::File& settings, const std::atomic<bool>& cancel)
{
    std::vector<Candidate> candidates;
    std::set<juce::String> seen;
    const auto add = [&] (const juce::File& input, const juce::String& explicitFormat)
    {
        const auto module = moduleRoot (input);
        const auto format = formatOf (module);
        // Recursive VST2 search can encounter the ELF inside a VST3 bundle.
        if (format.isNotEmpty() && (explicitFormat.isEmpty() || explicitFormat == format)
            && seen.insert (format + "|" + module.getFullPathName()).second)
            candidates.emplace_back (module, format, settings);
    };

    for (const auto& file : request.files)
        add (file, request.format);

    if (request.discover && ! cancel.load())
    {
        juce::AudioPluginFormatManager formats;
        juce::addDefaultFormatsToManager (formats);
        for (auto* format : formats.getFormats())
        {
            const auto name = format->getName();
            if ((name != "VST" && name != "VST3") || cancel.load())
                continue;
            const auto& paths = name == "VST3" ? request.vst3 : request.vst2;
            for (const auto& module : format->searchPathsForPlugins (paths, true, true))
                if (juce::File::isAbsolutePath (module))
                    add (juce::File (module), name);
        }
    }
    return candidates;
}

namespace
{
juce::String statusText (const juce::String& status)
{
    if (status == "valid") return TRANS ("Valid");
    if (status == "excluded") return TRANS ("Excluded");
    if (status == "timeout") return TRANS ("Timed out");
    if (status == "failed") return TRANS ("Quarantined");
    if (status == "infrastructure") return TRANS ("Scanner error");
    return status;
}

juce::FileSearchPath searchPaths (juce::PropertiesFile& properties, const juce::String& kind)
{
    const auto key = "lastPluginScanPath_" + kind;
    if (properties.containsKey (key))
        return juce::FileSearchPath (properties.getValue (key));

    juce::AudioPluginFormatManager formats;
    juce::addDefaultFormatsToManager (formats);
    for (auto* format : formats.getFormats())
        if (format->getName() == kind)
            return format->getDefaultLocationsToSearch();
    return {};
}

constexpr std::array assessmentFields {
    std::pair { &Entry::playback, &Entry::playbackTestedAt },
    std::pair { &Entry::editor, &Entry::editorTestedAt },
    std::pair { &Entry::state, &Entry::stateTestedAt }
};
constexpr std::array assessmentValues { "untested", "manually validated", "manual test failed" };
const auto fieldSeparator = juce::String::fromUTF8 ("  ·  ");

class Panel final : public juce::Component, private juce::ListBoxModel, private juce::Timer,
                    public juce::FileDragAndDropTarget
{
public:
    Panel (Scanner& scanner, juce::PropertiesFile& config)
        : service (scanner), properties (config)
    {
        addAndMakeVisible (paths2Label);
        addAndMakeVisible (paths3Label);
        addAndMakeVisible (paths2);
        addAndMakeVisible (paths3);
        paths2.setText (searchPaths (properties, "VST").toString());
        paths3.setText (searchPaths (properties, "VST3").toString());
        paths2.setTitle (TRANS ("VST2 folders"));
        paths3.setTitle (TRANS ("VST3 folders"));
        paths2.setTooltip (TRANS ("Separate folders with semicolons"));
        paths3.setTooltip (paths2.getTooltip());
        addAndMakeVisible (allow32);
        allow32.setToggleState (properties.getBoolValue ("linuxPluginScanAllow32", false), juce::dontSendNotification);
        allow32.onClick = [this] { properties.setValue ("linuxPluginScanAllow32", allow32.getToggleState()); };
        addAndMakeVisible (filter);
        filter.setTitle (TRANS ("Filter scanned plugins"));
        filter.setTextToShowWhenEmpty (TRANS ("Filter by name, format or result"), theme::colours::text);
        filter.onTextChange = [this] { refreshRows(); };
        addAndMakeVisible (list);
        list.setModel (this);
        list.setRowHeight (28);
        addAndMakeVisible (detail);
        detail.setReadOnly (true);
        detail.setMultiLine (true);
        detail.setScrollbarsShown (true);
        const std::array assessmentNames { TRANS ("Playback"), TRANS ("Editor"), TRANS ("State restoration") };
        for (size_t i = 0; i < assessments.size(); ++i)
        {
            auto& box = assessments[i];
            addAndMakeVisible (assessmentLabels[i]);
            assessmentLabels[i].setText (assessmentNames[i], juce::dontSendNotification);
            addAndMakeVisible (box);
            box.setTitle (assessmentNames[i]);
            box.setEnabled (false);
            for (size_t value = 0; value < assessmentValues.size(); ++value)
                box.addItem (TRANS (assessmentValues[value]), static_cast<int> (value + 1));
            box.onChange = [this, i] { recordAssessment (i); };
        }
        addAndMakeVisible (progressLabel);
        addAndMakeVisible (currentLabel);
        addAndMakeVisible (progressBar);
        progressBar.setPercentageDisplay (false);

        for (auto* button : { &scan, &rescan, &retry, &cancelButton })
            addAndMakeVisible (*button);
        scan.onClick = [this] { startScan (false); };
        rescan.onClick = [this] { startScan (true); };
        retry.onClick = [this] { retrySelected(); };
        cancelButton.onClick = [this] { service.cancel(); };
        timerCallback();
        startTimerHz (5);
    }

    ~Panel() override
    {
        service.cancel();
        list.setModel (nullptr);
    }

    void resized() override
    {
        auto body = getLocalBounds().reduced (12);
        auto folders = body.removeFromTop (30);
        paths2Label.setBounds (folders.removeFromLeft (48));
        paths2.setBounds (folders.reduced (0, 3));
        folders = body.removeFromTop (30);
        paths3Label.setBounds (folders.removeFromLeft (48));
        paths3.setBounds (folders.reduced (0, 3));
        auto toolbar = body.removeFromTop (36);
        for (auto* button : { &scan, &rescan, &retry, &cancelButton })
            button->setBounds (toolbar.removeFromLeft (132).reduced (2, 4));
        allow32.setBounds (toolbar);
        progressLabel.setBounds (body.removeFromTop (24));
        currentLabel.setBounds (body.removeFromTop (24));
        progressBar.setBounds (body.removeFromTop (8));
        filter.setBounds (body.removeFromTop (30).reduced (0, 3));
        auto assessmentRow = body.removeFromBottom (50);
        const auto columnWidth = assessmentRow.getWidth() / static_cast<int> (assessments.size());
        for (size_t i = 0; i < assessments.size(); ++i)
        {
            auto column = assessmentRow.removeFromLeft (columnWidth).reduced (4, 2);
            assessmentLabels[i].setBounds (column.removeFromTop (20));
            assessments[i].setBounds (column);
        }
        detail.setBounds (body.removeFromBottom (125).withTrimmedTop (5));
        list.setBounds (body);
    }

    int getNumRows() override { return static_cast<int> (visible.size()); }

    void paintListBoxItem (int index, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (index < 0 || index >= getNumRows())
            return;
        const auto& row = snapshot.rows[visible[static_cast<size_t> (index)]];
        if (selected)
            g.fillAll (theme::colours::text.withAlpha (0.13f));

        const auto name = juce::File (row.path).getFileName();
        g.setColour (theme::colours::text);
        g.drawFittedText (name + fieldSeparator + row.format + fieldSeparator + row.entry.architecture,
                          8, 0, width - 190, height, juce::Justification::centredLeft, 1);
        g.drawFittedText (statusText (row.entry.outcome.status), width - 176, 0, 168, height,
                          juce::Justification::centredRight, 1);
    }

    void selectedRowsChanged (int index) override
    {
        if (index < 0 || index >= getNumRows())
        {
            selectedKey.clear();
            selectedIsValid = false;
            for (auto& box : assessments)
            {
                box.setSelectedId (0, juce::dontSendNotification);
                box.setTooltip ({});
            }
            detail.clear();
            return;
        }
        const auto& row = snapshot.rows[visible[static_cast<size_t> (index)]];
        selectedKey = row.key;
        const auto& entry = row.entry;
        selectedIsValid = entry.outcome.status == "valid";
        for (size_t i = 0; i < assessments.size(); ++i)
        {
            const auto value = std::find_if (assessmentValues.begin(), assessmentValues.end(), [&] (const auto* option)
            {
                return entry.*assessmentFields[i].first == juce::String (option);
            });
            const auto id = value != assessmentValues.end() ? static_cast<int> (value - assessmentValues.begin() + 1) : 1;
            assessments[i].setSelectedId (id, juce::dontSendNotification);
            assessments[i].setTooltip (entry.*assessmentFields[i].second);
        }
        auto text = row.path + "\n" + entry.binary + "\n" + statusText (entry.outcome.status)
                    + fieldSeparator + juce::String (entry.outcome.elapsedMs) + " ms";
        if (entry.outcome.exitCode >= 0)
            text += fieldSeparator + TRANS ("Exit code") + " " + juce::String (entry.outcome.exitCode);
        if (entry.outcome.reason.isNotEmpty())
            text += "\n" + TRANS (entry.outcome.reason);
        if (entry.outcome.log.isNotEmpty())
            text += "\n" + entry.outcome.log;
        if (entry.duplicateOf.isNotEmpty())
            text += "\n" + TRANS ("Duplicate of") + " " + entry.duplicateOf.fromFirstOccurrenceOf ("|", false, false);
        detail.setText (text, false);
    }

    bool isInterestedInFileDrag (const juce::StringArray& files) override
    {
        return snapshot.finished && std::any_of (files.begin(), files.end(), [] (const juce::String& name)
        {
            return juce::File::isAbsolutePath (name) && formatOf (moduleRoot (juce::File (name))).isNotEmpty();
        });
    }

    void filesDropped (const juce::StringArray& files, int, int) override
    {
        Request request;
        request.allow32 = allow32.getToggleState();
        for (const auto& path : files)
            if (juce::File::isAbsolutePath (path))
                request.files.add (juce::File (path));
        service.start (std::move (request));
    }

private:
    void recordAssessment (size_t axis)
    {
        const auto index = list.getSelectedRow();
        const auto value = assessments[axis].getSelectedId();
        if (index < 0 || index >= getNumRows() || value <= 0 || ! selectedIsValid)
            return;

        const auto& row = snapshot.rows[visible[static_cast<size_t> (index)]];
        const auto [field, timestamp] = assessmentFields[axis];
        Request request;
        request.assessment = Assessment { row.key, row.entry.fingerprint, field, timestamp, assessmentValues[static_cast<size_t> (value - 1)] };
        if (! service.start (std::move (request)))
            selectedRowsChanged (index);
    }

    void startScan (bool force)
    {
        properties.setValue ("lastPluginScanPath_VST", paths2.getText());
        properties.setValue ("lastPluginScanPath_VST3", paths3.getText());
        Request request;
        request.vst2 = juce::FileSearchPath (paths2.getText());
        request.vst3 = juce::FileSearchPath (paths3.getText());
        request.discover = true;
        request.force = force;
        request.allow32 = allow32.getToggleState();
        service.start (std::move (request));
    }

    void retrySelected()
    {
        const auto index = list.getSelectedRow();
        if (index < 0 || index >= getNumRows())
            return;

        const auto& row = snapshot.rows[visible[static_cast<size_t> (index)]];
        Request request;
        request.files.add (juce::File (row.path));
        request.format = row.format;
        request.force = request.slow = true;
        request.allow32 = allow32.getToggleState();
        service.start (std::move (request));
    }

    void refreshRows()
    {
        const auto previous = selectedKey;
        const auto query = filter.getText().trim();
        visible.clear();

        int target = -1;
        for (size_t i = 0; i < snapshot.rows.size(); ++i)
        {
            const auto& row = snapshot.rows[i];
            if (query.isNotEmpty() && ! (row.path + " " + row.format + " " + row.entry.architecture + " "
                + statusText (row.entry.outcome.status)).containsIgnoreCase (query))
                continue;
            if (row.key == previous)
                target = static_cast<int> (visible.size());
            visible.push_back (i);
        }
        list.updateContent();
        if (target >= 0)
            list.selectRow (target, true);
        else
            list.deselectAllRows();
        list.repaint();
        selectedRowsChanged (target);
    }

    void timerCallback() override
    {
        if (! isShowing())
            return;
        auto next = service.progress();
        const bool changed = next.inventoryRevision != snapshot.inventoryRevision;
        snapshot = std::move (next);
        scan.setEnabled (snapshot.finished);
        rescan.setEnabled (snapshot.finished);
        retry.setEnabled (snapshot.finished && ! selectedKey.isEmpty());
        cancelButton.setEnabled (! snapshot.finished);
        fraction = snapshot.total > 0 ? static_cast<double> (snapshot.valid + snapshot.failed + snapshot.excluded) / snapshot.total
                                      : snapshot.finished ? 0.0 : -1.0;
        progressLabel.setText (TRANS ("Detected") + " " + juce::String (snapshot.total)
                               + "    " + TRANS ("Valid") + " " + juce::String (snapshot.valid)
                               + "    " + TRANS ("Failed") + " " + juce::String (snapshot.failed)
                               + "    " + TRANS ("Excluded") + " " + juce::String (snapshot.excluded),
                               juce::dontSendNotification);
        currentLabel.setText (snapshot.error.isNotEmpty() ? TRANS (snapshot.error) : snapshot.current,
                              juce::dontSendNotification);
        if (changed || visible.empty())
            refreshRows();
        for (auto& box : assessments)
            box.setEnabled (snapshot.finished && selectedIsValid);
    }

    Scanner& service;
    juce::PropertiesFile& properties;
    juce::TextEditor paths2, paths3, filter, detail;
    juce::Label paths2Label { {}, "VST2" }, paths3Label { {}, "VST3" }, progressLabel, currentLabel;
    juce::ToggleButton allow32 { TRANS ("Allow 32-bit") };
    juce::TextButton scan { TRANS ("Scan changes") }, rescan { TRANS ("Rescan all") },
                     retry { TRANS ("Retry selected") }, cancelButton { TRANS ("Cancel") };
    juce::ListBox list;
    std::array<juce::Label, 3> assessmentLabels;
    std::array<juce::ComboBox, 3> assessments;
    double fraction = 0.0;
    juce::ProgressBar progressBar { fraction };
    Progress snapshot;
    juce::String selectedKey;
    bool selectedIsValid = false;
    std::vector<size_t> visible;
};
}

void restorePluginCatalog (tracktion::PluginManager& manager, const juce::File& settings)
{
    const Catalog catalog (settings);
    for (const auto& [key, entry] : catalog.all())
        if (entry.outcome.status != "previous failure")
            setAvailability (manager.knownPluginList, key, entry.outcome.status, entry.outcome.types);
}

Scanner::Scanner (tracktion::PluginManager& pm, juce::File folder, std::function<bool()> allowed)
    : juce::Thread ("Isolated plugin scan"), manager (pm), settings (std::move (folder)), isAllowed (std::move (allowed))
{
    Catalog catalog (settings);
    display.rows = rowsFor (catalog);
    display.total = static_cast<int> (catalog.all().size());
    for (const auto& [key, entry] : catalog.all())
        addResult (display, entry.outcome.status);
    ++display.inventoryRevision;
    display.error = catalog.health().getErrorMessage();
}

Scanner::~Scanner()
{
    cancel();
    waitForThreadToExit (-1);
    lifetime.reset();
}

bool Scanner::start (Request next, Completion onComplete)
{
    if (isThreadRunning())
        return false;
    if (! isAllowed())
    {
        const std::lock_guard lock (mutex);
        display.error = "Reopen the project normally to scan or render with external plugins.";
        return false;
    }
    request = std::move (next);
    completion = std::move (onComplete);
    cancelled.store (false);
    {
        const std::lock_guard lock (mutex);
        display.finished = false;
        display.current = request.assessment ? TRANS (juce::String::fromUTF8 ("Saving compatibility result…"))
                                             : TRANS (juce::String::fromUTF8 ("Finding plugin modules…"));
        display.error.clear();
        if (! request.assessment)
            display.total = display.valid = display.failed = display.excluded = 0;
    }
    if (startThread())
        return true;

    const std::lock_guard lock (mutex);
    display.finished = true;
    display.error = "Could not start the plugin scan supervisor";
    return false;
}

void Scanner::cancel() { cancelled.store (true); }

Progress Scanner::progress() const
{
    const std::lock_guard lock (mutex);
    return display;
}

void Scanner::publishOutcome (juce::String key, juce::String status, juce::Array<juce::PluginDescription> types)
{
    const std::weak_ptr<int> active (lifetime);
    juce::MessageManager::callAsync ([active, list = &manager.knownPluginList, key = std::move (key),
                                    status = std::move (status), types = std::move (types)]
    {
        if (! active.expired())
            setAvailability (*list, key, status, types);
    });
}

void Scanner::run()
{
    const auto active = std::weak_ptr<int> (lifetime);
    auto onComplete = std::move (completion);
    juce::InterProcessLock exclusive ("cotostudio-plugin-scan-" + juce::String (settings.getFullPathName().hashCode64()));
    juce::Result error = juce::Result::ok();
    bool acquired = exclusive.enter (0);
    if (! acquired)
        error = juce::Result::fail ("Another scanner is already using this profile");

    if (acquired && request.assessment)
    {
        Catalog catalog (settings);
        error = catalog.health().wasOk() ? catalog.assess (*request.assessment) : catalog.health();
        const std::lock_guard lock (mutex);
        display.rows = rowsFor (catalog);
        ++display.inventoryRevision;
    }
    else if (acquired)
    {
        Catalog catalog (settings);
        error = catalog.health();

        auto candidates = error.wasOk() ? discoverCandidates (request, settings, cancelled) : std::vector<Candidate>();
        {
            const std::lock_guard lock (mutex);
            display.total = static_cast<int> (candidates.size());
        }

        for (const auto& candidate : candidates)
        {
            if (cancelled.load() || error.failed())
                break;
            {
                const std::lock_guard lock (mutex);
                display.current = candidate.module.getFullPathName();
            }

            const auto* cached = catalog.find (candidate);
            const bool exclude = candidate.architecture == "x86" && ! request.allow32;
            if (! request.force && cached != nullptr
                && ((exclude && cached->outcome.status == "excluded")
                    || (! exclude && (cached->outcome.status == "valid" || failed (cached->outcome.status)))))
            {
                const std::lock_guard lock (mutex);
                addResult (display, cached->outcome.status);
                continue;
            }

            Outcome outcome;
            if (exclude)
            {
                outcome.status = "excluded";
                outcome.reason = "32-bit modules are excluded in this scan profile";
            }
            else
            {
                if (! request.force)
                    for (const auto& [key, existing] : catalog.all())
                        if (key != candidate.key && existing.fingerprint == candidate.fingerprint
                            && key.startsWith (candidate.format + "|") && existing.outcome.status == "valid")
                        {
                            outcome = existing.outcome;
                            outcome.elapsedMs = 0;
                            for (auto& type : outcome.types)
                                type.fileOrIdentifier = candidate.module.getFullPathName();
                            break;
                        }
                if (outcome.status.isEmpty())
                    outcome = scanModule (candidate.module, candidate.format, settings, request.slow, cancelled);
            }

            if (outcome.status == "cancelled")
                break;

            auto types = outcome.types;
            const auto status = outcome.status;
            error = catalog.store (candidate, std::move (outcome));
            if (error.wasOk())
                publishOutcome (candidate.key, status, std::move (types));
            {
                const std::lock_guard lock (mutex);
                addResult (display, status);
                display.rows = rowsFor (catalog);
                ++display.inventoryRevision;
            }
        }
    }
    if (acquired)
        exclusive.exit();

    const bool completed = ! cancelled.load() && error.wasOk();
    {
        const std::lock_guard lock (mutex);
        display.error = error.getErrorMessage();
        display.current = request.assessment ? TRANS ("Compatibility result saved")
                                             : cancelled.load() ? TRANS ("Scan cancelled") : TRANS ("Scan finished");
        display.finished = true;
    }
    if (onComplete)
        juce::MessageManager::callAsync ([active, callback = std::move (onComplete), completed]
        {
            if (! active.expired())
                callback (completed);
        });
}

juce::DialogWindow* createPanel (Scanner& scanner, juce::PropertiesFile& settings, juce::Component* owner)
{
    auto* panel = new Panel (scanner, settings);
    panel->setSize (850, 530);
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.associatedComponent = owner;
    options.dialogTitle = TRANS ("Plugin scanner");
    options.dialogBackgroundColour = theme::colours::panel;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = owner;
    auto* window = options.create();
    window->setResizeLimits (720, 425, 1600, 1000);
    return window;
}
}
