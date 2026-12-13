/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashTable.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/OwnPtr.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Forward.h>
#include <UI/Gtk/LocationEntry.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/SessionStore.h>

#include <adwaita.h>

namespace Ladybird {

class RemoteView;
class Tab;

// A browser window, made as GNOME Web makes its own: an AdwApplicationWindow with a header bar, whose tabs an
// AdwTabView holds and an AdwTabBar shows, and an AdwToastOverlay for what the window tells the user in passing.
class BrowserWindow final : public BookmarkStoreObserver {
public:
    AK_ALLOC_WITH_KMALLOC;

    // A window that the last run left open comes back with its id in the session store, and its tabs.
    BrowserWindow(AdwApplication*, WebView::IsPrivate, Optional<SessionWindowId> restored_window_id = {});

    void restore_tabs(Vector<RestoredSessionTab> const&, i64 active_tab_index);
    void restore_geometry(SessionWindowGeometry const&);
    // Brings back the tabs of a closed tab or window. Back in the window they came from, they go back to their place.
    void reopen_closed_unit(ClosedSessionUnit, bool is_source_window);
    Optional<SessionWindowId> session_window_id() const { return m_session_window_id; }
    // The store of the window's session, the private one for a private window.
    SessionStore& session() const;
    void update_reopen_closed_tab_action();
    // The window closes, which the session store keeps for reopening, or as an open one while the browser quits. The
    // tabs that close with it are not closed one by one.
    void record_closing();

    // Asks each page of the window whether it may unload, one at a time, on the tab that asks. Any page can keep the
    // window open.
    void request_close_preflight(Function<void(bool approved)> on_complete);
    virtual ~BrowserWindow() override;

    GtkWindow* gtk_window() const { return GTK_WINDOW(m_window); }
    WebView::IsPrivate is_private() const { return m_is_private; }
    void present();

    Tab& new_tab_from_url(URL::URL const&, Web::HTML::ActivateTab);
    // A tab for a view that the Hub has made already, as for a page that opens another.
    Tab& new_tab_for_hub_view(u64 view_id, Web::HTML::ActivateTab);
    Tab& new_tab_for_navigation(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab);
    // Closes the tab, once its page lets it go.
    void close_tab(Tab&);

    Tab* current_tab() const;
    Tab* tab_for_view(RemoteView const&) const;
    void activate_tab(Tab&);
    size_t tab_count() const { return m_tabs.size(); }

    void update_tabs_display();
    // The view's state changed: the header bar's buttons and the location entry follow the current tab.
    void view_state_did_change(Tab&);

    void show_toast(AdwToast*);

    // The tab's search found these matches, which the find bar shows while the tab is the current one.
    void find_in_page_result_changed(Tab&);
    bool is_current_tab(Tab const& tab) const { return current_tab() == &tab; }

    // A page asks to fill the screen, or to stop. Only the tab on display may.
    void enter_page_fullscreen(Tab&);
    enum class FullscreenExitInitiatedBy : u8 {
        Page,
        User,
    };
    void exit_page_fullscreen(FullscreenExitInitiatedBy, Tab const* requesting_tab = nullptr);

    // A site took the pointer, or gave it back, which the user is told of while its tab is the current one.
    void pointer_lock_changed(Tab&);

    // A key that the page did not take goes to the shortcut it is the accelerator of, if any.
    void handle_unhandled_key(guint keyval, GdkModifierType);

    Function<void()> on_activate;
    Function<void()> on_destroy;

private:
    void build_ui(AdwApplication*);
    void add_actions();
    static void set_accelerators(AdwApplication*);
    void set_action_enabled(char const* name, bool enabled);

    Tab& add_tab(NonnullOwnPtr<Tab>, Web::HTML::ActivateTab, URL::URL const& initial_url = {}, Optional<int> position = {}, Optional<SessionStore::ReopenedTab> reopened = {});
    // Saves the page as it came from the server, wherever the user chooses.
    void save_page_as();

    void sync_session_tab_order();
    void record_geometry();
    Tab* tab_for_page(AdwTabPage*) const;
    void current_tab_changed();
    void update_navigation_controls();
    void update_location_entry();
    void open_internal_page(StringView address);
    virtual void bookmarks_changed() override { update_bookmark_icon(); }
    // The star in the location bar is full while the page on display is bookmarked, as in GNOME Web.
    void update_bookmark_icon();
    void navigate_from_location_entry(String input, Optional<URL::URL>, WebView::OmniboxDestinationKind);

    void page_wants_to_close(AdwTabPage*);
    void page_was_detached(AdwTabPage*);

    void show_about_dialog();

    void window_fullscreen_state_changed();

    void build_find_bar(GtkWidget* toolbar_view);
    void show_find_bar();
    void hide_find_bar();
    void find_query_changed();
    void update_find_result_label();

    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };

    AdwApplicationWindow* m_window { nullptr };
    AdwToastOverlay* m_toast_overlay { nullptr };
    AdwTabView* m_tab_view { nullptr };
    AdwTabBar* m_tab_bar { nullptr };
    AdwTabOverview* m_tab_overview { nullptr };
    OwnPtr<LocationEntry> m_location;
    GtkEntry* m_location_entry { nullptr };
    GtkButton* m_reload_button { nullptr };
    GSimpleActionGroup* m_actions { nullptr };

    AdwToolbarView* m_toolbar_view { nullptr };

    // The tab whose page fills the screen, and whether the user had made the window fill it before the page did.
    Tab* m_fullscreen_tab { nullptr };
    bool m_window_was_fullscreen_before_page { false };
    AdwToast* m_fullscreen_toast { nullptr };
    AdwToast* m_pointer_lock_toast { nullptr };

    GtkSearchBar* m_find_bar { nullptr };
    GtkSearchEntry* m_find_entry { nullptr };
    GtkLabel* m_find_result_label { nullptr };
    // The tab the find bar searches, which keeps its highlights until the search ends.
    Tab* m_find_tab { nullptr };
    GtkApplication* m_application { nullptr };
    bool m_window_is_destroyed { false };

    Optional<SessionWindowId> m_session_window_id;
    bool m_closing_was_recorded { false };
    // The pages agreed to the window closing, which it then does without asking them again.
    bool m_window_close_approved { false };
    bool m_close_preflight_is_running { false };

    Vector<NonnullOwnPtr<Tab>> m_tabs;
    // The tabs whose page already let them go, which the window closes without asking it again.
    HashTable<Tab*> m_tabs_closing_without_prompt;
};

}
