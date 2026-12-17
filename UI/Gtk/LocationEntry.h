/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/URL.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Omnibox.h>

#include <gtk/gtk.h>

namespace Ladybird {

// The location bar: a GtkEntry that suggests pages and searches below it as the user types, and completes the text to
// the best of them. What it suggests, and where Return goes, WebView::Omnibox decides; this only shows it.
class LocationEntry {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit LocationEntry(WebView::IsPrivate);
    ~LocationEntry();

    GtkEntry* entry() const { return m_entry; }
    bool is_editing() const { return m_omnibox.is_editing(); }

    // Shows the text of the page, which the user is not typing over.
    void set_text(StringView);

    // Shows the entry's indeterminate progress while the page loads, as GNOME Web's location bar does.
    void set_loading(bool);

    // The user chose where to go: the text they chose, and the page that it goes to, if it is not a search.
    Function<void(String input, Optional<URL::URL>, WebView::OmniboxDestinationKind)> on_navigation;
    // The user is done with the location bar without going anywhere, as by Escape.
    Function<void()> on_cancel;

private:
    void set_display(WebView::Omnibox::Display const&);
    void update_popup();
    void update_popup_selection();
    void close_popup();
    gboolean key_pressed(guint keyval, GdkModifierType);
    void text_changed();
    void cursor_changed();
    bool cursor_is_at_end() const;
    GtkProgressBar* progress_bar();

    GtkEntry* m_entry { nullptr };
    GtkWidget* m_popover { nullptr };
    GtkScrolledWindow* m_scrolled_window { nullptr };
    GtkListBox* m_list { nullptr };

    WebView::Omnibox m_omnibox;
    // The entry's text changes as the model asks, which is not the user typing.
    bool m_is_setting_text { false };
    // Ctrl+Return adds .com to the text, as in other browsers.
    bool m_control_held_on_return { false };

    bool m_is_loading { false };
    guint m_loading_pulse_source_id { 0 };
    GtkProgressBar* m_progress_bar { nullptr };
};

}
