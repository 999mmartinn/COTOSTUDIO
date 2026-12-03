#pragma once

#include <JuceHeader.h>

/**
    File choosers and secondary windows that behave on every desktop.

    Windows: exactly what JUCE does by default (the system's file dialogs, windows
    on their own).

    Linux: JUCE has no file dialog of its own there; it runs zenity or kdialog,
    which hand the request to the desktop's file chooser over D-Bus. Without a
    session bus (a sandbox, a bare X session) zenity has to draw its own window,
    which can fail to show. Then COTOSTUDIO uses JUCE's chooser instead, drawn
    inside the main window, so a tiling window manager has no new window to
    place. COTOSTUDIO_FILE_DIALOGS=system or =builtin forces one or the other.

    Dialogs and alerts opened from a window are linked to it on Linux, so the
    window manager keeps them above it (floating) instead of tiling them beside
    it and shrinking the app below its minimum size.
*/
namespace filedialogs
{
    /** The main window's content, where the built-in chooser is drawn. */
    inline juce::Component::SafePointer<juce::Component>& mainContent()
    {
        static juce::Component::SafePointer<juce::Component> c;
        return c;
    }

    inline void setMainContent (juce::Component* c)    { mainContent() = c; }

   #if JUCE_LINUX
    inline bool sessionBusAvailable()
    {
        if (juce::SystemStats::getEnvironmentVariable ("DBUS_SESSION_BUS_ADDRESS", {}).isNotEmpty())
            return true;

        const auto runtime = juce::SystemStats::getEnvironmentVariable ("XDG_RUNTIME_DIR", {});
        return runtime.isNotEmpty() && juce::File (runtime).getChildFile ("bus").exists();
    }
   #endif

    /** True to use the system's file chooser, false for JUCE's built-in one. */
    inline bool useSystemChooser()
    {
       #if JUCE_LINUX
        const auto forced = juce::SystemStats::getEnvironmentVariable ("COTOSTUDIO_FILE_DIALOGS", {}).trim().toLowerCase();

        if (forced == "builtin")
            return false;

        if (forced == "system")
            return true;

        static const bool usable = juce::FileChooser::isPlatformDialogAvailable() && sessionBusAvailable();
        return usable;
       #else
        return true;
       #endif
    }

    /** Where the built-in chooser is drawn (Linux only; elsewhere its own window):
        inside the window it was opened from when it fits there (JUCE's chooser is
        600 x 500), otherwise inside the main window. */
    inline juce::Component* chooserParent (juce::Component* from)
    {
       #if JUCE_LINUX
        if (from != nullptr)
            if (auto* window = dynamic_cast<juce::ResizableWindow*> (from->getTopLevelComponent()))
                if (auto* content = window->getContentComponent())
                    if (content->getWidth() >= 600 && content->getHeight() >= 500)
                        return content;

        return mainContent().getComponent();
       #else
        juce::ignoreUnused (from);
        return nullptr;
       #endif
    }

    /** A file chooser opened from 'from' (any component of the window it belongs to). */
    inline std::unique_ptr<juce::FileChooser> makeChooser (const juce::String& title,
                                                           const juce::File& initial,
                                                           const juce::String& patterns,
                                                           juce::Component* from)
    {
        const bool system = useSystemChooser();
        return std::make_unique<juce::FileChooser> (title, initial, patterns, system, false,
                                                    system ? nullptr : chooserParent (from));
    }

    /** The window a dialog or alert belongs to: the one it was opened from, or the
        main window (Linux only; elsewhere none, as before). */
    inline juce::Component* owner (juce::Component* from = nullptr)
    {
       #if JUCE_LINUX
        return from != nullptr ? from : mainContent().getComponent();
       #else
        juce::ignoreUnused (from);
        return nullptr;
       #endif
    }

    /** Links one of the app's own windows (a detached panel, a plugin editor) to the
        main window on Linux; elsewhere it stays a window of its own, as before. */
    inline void attach (juce::TopLevelWindow& window)
    {
       #if JUCE_LINUX
        if (auto* main = mainContent().getComponent())
            if (main->getTopLevelComponent() != &window)
                window.setAssociatedComponent (main);
       #else
        juce::ignoreUnused (window);
       #endif
    }
}
