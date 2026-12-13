/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Span.h>
#include <UI/Gtk/Shortcuts.h>
#include <adwaita.h>

namespace Ladybird::Shortcuts {

struct Item {
    char const* title;
    char const* action;
};

struct Section {
    char const* title;
    Span<Item const> items;
};

// NB: The sections are GNOME Web's. Each item reads its keys from the action it names, so the dialog shows the keys that
//     the window has.
static constexpr Item general_items[] = {
    { "New Window", "win.new-window" },
    { "New Private Window", "win.new-private-window" },
    { "Save Page", "win.save-as" },
    { "Take Screenshot", "win.screenshot" },
    { "Quit", "win.quit" },
    { "Keyboard Shortcuts", "win.shortcuts" },
    { "Downloads", "win.downloads" },
};

static constexpr Item navigation_items[] = {
    { "Go to Homepage", "win.home" },
    { "Reload Current Page", "win.reload" },
    { "Reload Bypassing Cache", "win.reload-bypass-cache" },
    { "Go Back to the Previous Page", "win.navigation-back" },
    { "Go Forward to the Next Page", "win.navigation-forward" },
};

static constexpr Item tabs_items[] = {
    { "New Tab", "win.new-tab" },
    { "Close Current Tab", "win.close-tab" },
    { "Reopen Closed Tab", "win.reopen-closed-tab" },
    { "Show Open Tabs", "win.tab-overview" },
    { "Show or Hide the Tab Sidebar", "win.toggle-tab-sidebar" },
};

static constexpr Item miscellaneous_items[] = {
    { "History", "win.history" },
    { "Preferences", "win.preferences" },
    { "Bookmark Current Page", "win.bookmark-page" },
    { "Bookmarks", "win.bookmarks" },
};

static constexpr Item view_items[] = {
    { "Zoom In", "win.zoom-in" },
    { "Zoom Out", "win.zoom-out" },
    { "Reset Zoom", "win.zoom-reset" },
    { "Fullscreen", "win.fullscreen" },
    { "View Page Source", "win.page-source" },
};

static constexpr Item editing_items[] = {
    { "Focus Address Bar", "win.location" },
    { "Search", "win.find" },
    { "Next Search Result", "win.find-next" },
    { "Previous Search Result", "win.find-previous" },
};

static constexpr Section sections[] = {
    { "General", general_items },
    { "Navigation", navigation_items },
    { "Tabs", tabs_items },
    { "Miscellaneous", miscellaneous_items },
    { "View", view_items },
    { "Editing", editing_items },
};

void present(GtkWidget* parent)
{
    auto* dialog = adw_shortcuts_dialog_new();
    for (auto const& section : sections) {
        auto* shortcuts_section = adw_shortcuts_section_new(section.title);
        for (auto const& item : section.items)
            adw_shortcuts_section_add(shortcuts_section, adw_shortcuts_item_new_from_action(item.title, item.action));
        adw_shortcuts_dialog_add(ADW_SHORTCUTS_DIALOG(dialog), shortcuts_section);
    }
    adw_dialog_present(dialog, parent);
}

}
