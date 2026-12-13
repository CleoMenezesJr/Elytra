/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Utf16String.h>
#include <UI/Gtk/PasskeyPrompt.h>
#include <UI/Gtk/WebContentView.h>

#include <adwaita.h>

namespace Ladybird {

class BrowserWindow;

// A tab of a window: the page of the window's AdwTabView that shows one view, with the bar that tells where a hovered
// link goes, and the dialogs the page asks the user about.
class Tab {
public:
    AK_ALLOC_WITH_KMALLOC;

    Tab(BrowserWindow&, Optional<u64> hub_view_id, WebView::IsPrivate);
    ~Tab();

    WebContentView& view() { return *m_view; }
    WebContentView const& view() const { return *m_view; }

    // The tab's content, which the window puts in a page of its AdwTabView.
    GtkWidget* widget() const { return m_overlay; }
    BrowserWindow& window() const { return m_window; }
    AdwTabPage* page() const { return m_page; }
    void set_page(AdwTabPage*);

    Utf16String const& title() const { return m_title; }
    // The title to show: the page's own, or else where it is.
    ByteString display_title() const;

    void focus_view();
    void update_page_title();
    void update_audio_indicator();

    // The window shows the tab, or another one instead. The tab's prompts show only while the tab does.
    void did_become_current(bool is_current);

    // The last result of the tab's search, which is none until the page has counted its matches.
    struct FindResult {
        size_t current_match_index { 0 };
        Optional<size_t> total_match_count;
    };
    Optional<FindResult> const& find_result() const { return m_find_result; }
    void clear_find_result() { m_find_result = {}; }

private:
    void set_up_view_callbacks();
    void set_hovered_link(Optional<URL::URL const&>);

    void present_dialog(AdwAlertDialog*);
    void show_alert(Utf16String const& message);
    void show_confirm(Utf16String const& message);
    void show_prompt(Utf16String const& message, Utf16String const& default_value);
    void show_before_unload(Function<void(bool)> on_complete);

    // A site's permission requests, which the tab asks the user about one at a time, in the order they came.
    struct PendingPermissionPrompt {
        WebView::PermissionPromptRequest request;
        WebView::PermissionPromptCallback on_outcome;
    };
    void enqueue_permission_prompt(WebView::PermissionPromptRequest, WebView::PermissionPromptCallback);
    void cancel_permission_prompt(WebView::PermissionPromptRequest const&);
    void ignore_permission_prompts();
    void show_next_permission_prompt();
    void present_permission_prompt();
    void hide_permission_prompt();
    void finish_permission_prompt(Web::Permissions::PromptOutcome);

    // The page's process crashed, or ran out of memory, so the tab shows what happened instead of the page.
    void update_crash_overlay();

    void show_paste_confirmation(Function<void(bool)> on_answer);
    void close_paste_confirmation(bool answer);

    BrowserWindow& m_window;
    NonnullOwnPtr<WebContentView> m_view;

    GtkWidget* m_overlay { nullptr };
    GtkWidget* m_link_label { nullptr };
    // An arrow at the side of the page that two fingers swiping sideways go back or forward to.
    GtkWidget* m_swipe_back_indicator { nullptr };
    GtkWidget* m_swipe_forward_indicator { nullptr };
    void update_swipe_indicator(double progress);
    AdwTabPage* m_page { nullptr };

    // The page's dialog on display, which the page may also close itself.
    AdwAlertDialog* m_dialog { nullptr };
    GtkEntry* m_prompt_entry { nullptr };

    Utf16String m_title;
    Optional<FindResult> m_find_result;

    Vector<PendingPermissionPrompt> m_pending_permission_prompts;
    Optional<PendingPermissionPrompt> m_current_permission_prompt;
    GtkWidget* m_permission_popover { nullptr };
    GtkDropDown* m_permission_device_picker { nullptr };
    bool m_is_current { false };

    PasskeyPrompt& passkey_prompt();
    OwnPtr<PasskeyPrompt> m_passkey_prompt;

    AdwStatusPage* m_crash_overlay { nullptr };
    GtkLabel* m_crash_overlay_url { nullptr };

    GtkWidget* m_paste_popover { nullptr };
    Function<void(bool)> m_paste_answer;
};

}
