#pragma once

#include <JuceHeader.h>

/**
    Where popup menus and combo-box drop-downs are drawn.

    By default JUCE shows a menu in its own temporary window. On Linux that is a separate X11
    override_redirect window that asks for no keyboard focus, and under a compositor that moves
    focus with the pointer (Hyprland with follow_mouse, running the app through XWayland) the
    window behind it can lose focus the moment the pointer moves. JUCE's MenuWindow then sees
    no focused JUCE peer and dismisses the menu, leaving only keyboard navigation usable.

    On Linux, menus are drawn inside the window that opened them so no override_redirect X11
    window is created. Setting COTO_MENUS=native (or COTO_MENUS=window) restores JUCE's own
    popup windows at runtime without rebuilding; COTO_MENUS=embedded forces embedded mode.
    Windows and macOS always keep the native behaviour.
*/
namespace menus
{
    inline bool embedded()
    {
       #if JUCE_LINUX
        static const bool value = []
        {
            const auto mode = juce::SystemStats::getEnvironmentVariable ("COTO_MENUS", {}).trim().toLowerCase();

            if (mode == "native" || mode == "window")
                return false;

            if (mode == "embedded")
                return true;

            return true;
        }();
        return value;
       #else
        return false;
       #endif
    }

    /** The top-level window that should host an embedded popup menu, or nullptr for native windows. */
    inline juce::Component* parentWindow (const juce::PopupMenu::Options& options)
    {
        if (auto* explicitParent = options.getParentComponent())
            return explicitParent;

        if (! embedded())
            return nullptr;

        auto topLevelOf = [] (juce::Component* c) -> juce::Component*
        {
            if (c == nullptr)
                return nullptr;

            auto* top = c->getTopLevelComponent();
            return (top != nullptr && top->isShowing()) ? top : nullptr;
        };

        if (auto* parent = topLevelOf (options.getTargetComponent()))
            return parent;

        if (auto* parent = topLevelOf (options.getTopLevelTargetComponent()))
            return parent;

        if (auto* under = juce::Desktop::getInstance().getMainMouseSource().getComponentUnderMouse())
            if (auto* parent = topLevelOf (under))
                return parent;

        const auto targetArea = options.getTargetScreenArea();

        if (! targetArea.isEmpty())
        {
            const auto point = targetArea.getCentre();

            if (auto* active = juce::TopLevelWindow::getActiveTopLevelWindow())
                if (active->isShowing() && active->getScreenBounds().contains (point))
                    return active;

            for (int i = juce::TopLevelWindow::getNumTopLevelWindows(); --i >= 0;)
                if (auto* w = juce::TopLevelWindow::getTopLevelWindow (i))
                    if (w->isShowing() && w->getScreenBounds().contains (point))
                        return w;
        }

        if (auto* active = juce::TopLevelWindow::getActiveTopLevelWindow())
            if (active->isShowing())
                return active;

        return nullptr;
    }
}
