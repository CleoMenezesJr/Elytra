/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/OwnPtr.h>
#include <AK/Utf16String.h>
#include <AK/Weakable.h>
#include <UI/Gtk/Inspector.h>
#include <UI/Gtk/PasskeyPrompt.h>
#include <UI/Gtk/WebContentView.h>

#include <adwaita.h>

namespace Ladybird {

class BrowserWindow;

// A tab that waits to load: one that the last run left open, or one that the Hub discarded to free memory. It has no
// view, and so no WebContent process, until the user selects it, as in the Qt frontend.
struct DeferredTab {
    Optional<SessionTabId> session_tab_id;
    URL::URL url;
    Utf16String title;
    // The page's favicon, as an image file such as a PNG or SVG, which the tab shows until it loads.
    Optional<ByteBuffer> favicon_image;
    // The history of a discarded tab, which it restores once it is selected, and the state the Hub keeps for it.
    Optional<WebView::SessionHistorySnapshot> history;
    Optional<u64> discarded_tab_state_id;
    // The navigation that a link opened the tab for in the background, which it loads in place of the URL.
    Optional<Web::HTML::PreparedNavigationDescriptor> navigation;
};

// A tab of a window: the page of the window's AdwTabView that shows one view, with the bar that tells where a hovered
// link goes, and the dialogs the page asks the user about.
class Tab : public Weakable<Tab> {
public:
    AK_ALLOC_WITH_KMALLOC;

    Tab(BrowserWindow&, Optional<u64> hub_view_id, WebView::IsPrivate);
    Tab(BrowserWindow&, DeferredTab, WebView::IsPrivate);
    ~Tab();

    // The tab's view, which a tab that waits to load gets now. Code that goes over every tab asks for the view only of
    // a tab that has loaded, as it would otherwise load them all.
    WebContentView& view()
    {
        ensure_loaded();
        return *m_view;
    }
    WebContentView const& view() const { return const_cast<Tab&>(*this).view(); }
    WebContentView* loaded_view() const { return m_view.ptr(); }
    bool is_loaded() const { return m_view != nullptr; }
    bool is_loading() const { return m_view && m_view->is_loading(); }
    void ensure_loaded();

    // The Hub asks to discard a tab that the user hasn't looked at in a while, or when memory runs low. The tab then
    // lets its view go, and waits to load again. It stays if the user would lose something, which is up to the Hub too.
    void discard();

    URL::URL url() const;
    Optional<SessionTabId> session_tab_id() const;
    void set_session_tab_id(SessionTabId);
    void clear_session_tab_id();

    // The tab's content, which the window puts in a page of its AdwTabView: the page, and its developer tools under it
    // while they are open.
    GtkWidget* widget() const { return m_content; }
    // The page, with what shows over it.
    GtkWidget* overlay() const { return m_overlay; }

    bool inspector_is_open() const { return m_inspector != nullptr; }
    Inspector& open_inspector();
    void close_inspector();
    void toggle_inspector();
    void inspect_context_menu_element();
    // The element at a point of the view, in device pixels, as the context menu has it.
    void inspect_element_at(Gfx::IntPoint device_position);
    BrowserWindow& window() const { return m_window; }
    AdwTabPage* page() const { return m_page; }
    void set_page(AdwTabPage*);
    // The page is about to go, so the tab lets it go while it is still there.
    void detach_page();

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
    void create_view(Optional<u64> hub_view_id);
    void set_up_view_callbacks();
    void apply_favicon_image(ByteBuffer const&);
    // Lets go of what the view holds on the tab's side, the prompts and popovers that the view's widget parents, as the
    // view goes, for good or because the tab is discarded.
    void release_view_ui();
    void set_hovered_link(Optional<URL::URL const&>);

    void present_dialog(AdwAlertDialog*);
    void show_alert(Utf16String const& message);
    void show_confirm(Utf16String const& message);
    void show_prompt(Utf16String const& message, Utf16String const& default_value);
    void show_before_unload(Function<void(bool)> on_complete);

    // A site's request for credentials, which waits for a dialog of the page to close before the tab asks for them.
    struct AuthenticationRequest {
        u64 id { 0 };
        URL::URL url;
        bool navigates_top_level_traversable { false };
    };
    void show_the_waiting_authentication_request();
    void update_page_cover();
    void answer_the_shown_authentication_request(Optional<Utf16String> username, Utf16String password);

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
    WebView::IsPrivate m_is_private;
    OwnPtr<WebContentView> m_view;
    // NB: The content is the page alone, or a pane with the page and its developer tools, which is new for each place
    //     the tools go, so that it has nothing left over from the last one.
    GtkWidget* m_content { nullptr };
    GtkWidget* m_paned { nullptr };
    OwnPtr<Inspector> m_inspector;
    GtkWidget* m_inspector_window { nullptr };
    void place_inspector();
    void take_out_inspector();
    Optional<DeferredTab> m_deferred_tab;

    GtkWidget* m_overlay { nullptr };
    GtkWidget* m_link_label { nullptr };
    // An arrow at the side of the page that two fingers swiping sideways go back or forward to.
    GtkWidget* m_swipe_back_indicator { nullptr };
    GtkWidget* m_swipe_forward_indicator { nullptr };
    void update_swipe_indicator(double progress);
    void update_swipe_indicator_colors();
    AdwTabPage* m_page { nullptr };

    // The page's dialog on display, which the page may also close itself.
    AdwAlertDialog* m_dialog { nullptr };
    GtkEntry* m_prompt_entry { nullptr };

    Optional<AuthenticationRequest> m_waiting_authentication_request;
    Optional<u64> m_shown_authentication_request;
    // While a navigation asks for credentials, the page it leaves hides under a cover, so that the user does not take
    // that page for the site that asks.
    bool m_navigation_covers_page { false };
    GtkWidget* m_page_cover { nullptr };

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
    GtkWidget* m_crash_overlay_reload_button { nullptr };
    GtkWidget* m_crash_overlay_review_button { nullptr };

    GtkWidget* m_paste_popover { nullptr };
    Function<void(bool)> m_paste_answer;
};

}
