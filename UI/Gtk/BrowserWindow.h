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
#include <LibWebView/Settings.h>
#include <UI/Gtk/LocationEntry.h>
#include <UI/Gtk/BookmarksBar.h>
#include <UI/Gtk/DownloadsButton.h>
#include <UI/Gtk/Screenshot.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/SessionStore.h>

#include <adwaita.h>

namespace Ladybird {

class RemoteView;
class Tab;
struct DeferredTab;
class WebContentView;

// A browser window, made as GNOME Web makes its own: an AdwApplicationWindow with a header bar, whose tabs an
// AdwTabView holds and an AdwTabBar shows, and an AdwToastOverlay for what the window tells the user in passing.
class BrowserWindow final
    : public BookmarkStoreObserver
    , public WebView::SettingsObserver {
public:
    void sync_feedback_menu();
    void sync_debug_menu();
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
    // The menu of the sidebar's footer lists the tabs and windows closed last, which a click opens again.
    void rebuild_closed_tabs_menu();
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
    // Goes to the tab that shows the browser's page at the address, or opens it.
    void open_internal_page(StringView address);
    // A window that a page opened as a popup, which takes the size of the viewport that the page asked for. A Wayland
    // window has no position that it could take. As in the Qt frontend, a popup does not set the size of new windows.
    void make_popup(Web::HTML::WebViewHints const&, double opener_scale_factor);

    Tab& new_tab_from_url(URL::URL const&, Web::HTML::ActivateTab);
    // Opens the new tab page: the page the user chose, else the Hub's, which an extension can supply.
    Tab& open_new_tab(Web::HTML::ActivateTab);
    // A tab for a view that the Hub has made already, as for a page that opens another.
    Tab& new_tab_for_hub_view(u64 view_id, Web::HTML::ActivateTab);
    Tab& new_tab_for_navigation(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab);
    // A tab that opens in the background waits its turn to load, which the background tab loader gives it. It goes at
    // the given place, or next to the current tab.
    Tab& new_background_tab(URL::URL const&, Optional<Web::HTML::PreparedNavigationDescriptor> = {}, Optional<int> position = {});
    // A tab for the URL that waits to load, which shows the title and icon that browsing history knows of the page.
    DeferredTab deferred_tab_for_url(URL::URL const&) const;
    int tab_position(Tab const&) const;
    // Closes the tab, once its page lets it go.
    void close_tab(Tab&);
    void close_tab_without_asking(Tab&);
    // Closes a tab that isn't worth reopening, such as an empty tab that restored tabs took the place of.
    void close_tab_without_keeping_it(Tab&);
    // A toast that stays until the user restores the tabs or dismisses it.
    void offer_to_restore_tabs(String const& title, Function<void(BrowserWindow&)> on_restore);

    Tab* current_tab() const;
    Tab* tab_for_view(RemoteView const&) const;
    void activate_tab(Tab&);
    size_t tab_count() const { return m_tabs.size(); }

    void update_tabs_display();
    // The view's state changed: the header bar's buttons and the location entry follow the current tab.
    void view_state_did_change(Tab&);

    void show_toast(AdwToast*);
    void dismiss_download_start_toast();

    // The extensions menu of the header bar, as in GNOME Web: the actions of the extensions, and the popup of one.
    void update_extensions_button();
    void show_extension_popup(u64 view_id, String const& extension_id, Gfx::IntSize);
    // The popup's page is ready to be seen, which it was kept from until now.
    bool extension_popup_ready_to_show(u64 view_id);
    bool resize_extension_popup(u64 view_id, Gfx::IntSize);
    bool close_extension_popup(u64 view_id);

    // Extensions see the windows and their tabs as the window reports them to the Hub, at each change.
    u64 hub_window_key() const { return m_hub_window_key; }
    void report_window_to_hub(Optional<u64> moved_view_id = {});
    int index_of_tab(Tab const&) const;
    void move_tab_to(Tab&, int index);
    void set_tab_pinned(Tab&, bool pinned);
    // Opens the tab's page again in a new tab, with its history. A step of that history opens the new tab there.
    void duplicate_tab(Tab&, Web::HTML::ActivateTab = Web::HTML::ActivateTab::Yes, Optional<i32> history_step = {});
    void build_tab_menu();
    // The tab whose menu is open, or else the current one.
    Tab* tab_for_menu() const;
    void update_tab_menu_actions(AdwTabPage*);
    void build_site_menu();
    void show_site_menu();
    void update_site_menu_zoom_level();
    void sync_fullscreen_autohide();
    void hide_fullscreen_bars();
    void fullscreen_pointer_moved(double y);
    void build_narrow_mode();
    void set_narrow(bool);
    void move_header_bar_to_bottom(bool);

    // Starts taking a screenshot of the tab's page, or stops the one being taken, as GNOME Web's shortcut does.
    void toggle_screenshot(Tab&);
    // Has the user pick a website issue report's screenshot on the page. See ScreenshotSession::on_report_screenshot.
    void select_report_screenshot(Tab&, Function<void(bool chosen, GdkTexture*)>);

    // The tab's search found these matches, which the find bar shows while the tab is the current one.
    void find_in_page_result_changed(Tab&);
    bool is_current_tab(Tab const& tab) const { return current_tab() == &tab; }
    // Whether the window does something with the tab, such as searching it or showing it full screen, which the tab
    // would stop doing if it were discarded.
    bool tab_is_busy(Tab const&) const;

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
public:
    // The shortcuts of the browser's own commands, which extensions cannot take, in the Hub's notation.
    static Vector<String> browser_shortcuts();

private:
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
    virtual void bookmarks_changed() override { update_bookmark_icon(); }
    // The star in the location bar is full while the page on display is bookmarked, as in GNOME Web.
    void update_bookmark_icon();
    void navigate_from_location_entry(String input, Optional<URL::URL>, WebView::OmniboxDestinationKind);

    void page_wants_to_close(AdwTabPage*);
    void page_was_detached(AdwTabPage*);

    void show_about_dialog();

    void window_fullscreen_state_changed();

    // The tabs go in a sidebar instead of the tab bar while the user wants vertical tabs, as in GNOME Web.
    virtual void tab_settings_changed() override { sync_tab_sidebar(); }
    virtual void appearance_changed() override { sync_appearance(); }
    virtual void config_variable_changed(WebView::ConfigVariableID) override;

    // The main menu has the debug menu while the advanced settings ask for it.
    void sync_appearance();
    void build_tab_sidebar(GtkWidget* content);
    void sync_tab_sidebar();
    void sync_tab_sidebar_width();
    void toggle_tab_sidebar();

    // With everything in the sidebar, the header bar goes to the top of the sidebar, and the address under it.
    void set_toolbar_in_sidebar(bool);
    static void fade_in(GtkWidget*);
    static constexpr guint toolbar_fade_duration_ms = 200;

    void build_extensions_button();
    void rebuild_extensions_list();
    GtkWidget* build_extension_menu_button(String const& extension_id);
    void dismiss_extension_popup();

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

    GtkWidget* m_header_bar { nullptr };
    GMenu* m_feedback_section { nullptr };
    GMenu* m_debug_section { nullptr };
    AdwTabPage* m_menu_page { nullptr };
    GtkWidget* m_site_menu { nullptr };
    guint m_fullscreen_hide_timeout { 0 };
    bool m_fullscreen_autohide { false };
    GtkWidget* m_back_button { nullptr };
    GtkWidget* m_forward_button { nullptr };
    GtkWidget* m_narrow_bar { nullptr };
    GtkWidget* m_wide_start_box { nullptr };
    GtkWidget* m_wide_end_box { nullptr };
    bool m_is_narrow { false };
    bool m_header_bar_is_at_bottom { false };
    GtkWidget* m_site_menu_zoom_level { nullptr };
    GtkWidget* m_sidebar_start_controls { nullptr };
    GtkWidget* m_sidebar_end_controls { nullptr };
    GtkWidget* m_location_clamp { nullptr };
    AdwToolbarView* m_sidebar_toolbar_view { nullptr };
    GtkWidget* m_sidebar_location_bar { nullptr };
    GtkWidget* m_sidebar_location_box { nullptr };
    GtkWidget* m_sidebar_bottom_bar { nullptr };
    GtkWidget* m_sidebar_closed_tabs_button { nullptr };
    GtkWidget* m_sidebar_overview_button { nullptr };
    GtkWidget* m_sidebar_bookmarks_button { nullptr };
    GtkWidget* m_sidebar_header_bar { nullptr };
    bool m_toolbar_is_in_sidebar { false };
    AdwAnimation* m_tab_sidebar_width_animation { nullptr };
    // The widths that the sidebar keeps between once it has grown or shrunk.
    double m_tab_sidebar_final_min_width { 0 };
    double m_tab_sidebar_final_max_width { 0 };

    AdwOverlaySplitView* m_tab_split_view { nullptr };
    GtkWidget* m_tab_sidebar { nullptr };
    GtkWidget* m_collapse_sidebar_button { nullptr };
    GtkWidget* m_new_tab_button { nullptr };
    GtkWidget* m_home_button { nullptr };

    GtkWidget* m_extensions_button { nullptr };
    GtkWidget* m_extensions_stack { nullptr };
    GtkWidget* m_extensions_list_page { nullptr };
    GtkWidget* m_extensions_list { nullptr };
    GtkWidget* m_extensions_separator { nullptr };
    GtkWidget* m_extension_popup_page { nullptr };
    GtkWidget* m_extension_popup_label { nullptr };
    GtkWidget* m_extension_popup_spinner { nullptr };
    OwnPtr<WebContentView> m_extension_popup_view;

    u64 m_hub_window_key { 0 };
    bool m_reported_closing_to_hub { false };
    bool m_is_popup { false };
    Optional<Gfx::IntSize> m_popup_viewport_size;
    guint m_popup_size_tick_id { 0 };
    GtkWidget* m_tab_overview_button { nullptr };
    GSimpleAction* m_tab_layout_action { nullptr };
    GSimpleAction* m_collapse_tab_sidebar_action { nullptr };
    bool m_tab_sidebar_shown { false };
    bool m_tab_sidebar_overlaid { false };
    bool m_tab_sidebar_revealed_at_edge { false };
    // The column of icons shows the whole sidebar while the pointer is on it, if the user wants it to.
    bool m_tab_sidebar_hover_expanded { false };
    guint m_tab_sidebar_hover_timeout_id { 0 };
    guint m_tab_sidebar_sync_tick_id { 0 };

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
    OwnPtr<ScreenshotSession> m_screenshot_session;
    OwnPtr<DownloadsButton> m_downloads_button;
    OwnPtr<BookmarksBar> m_bookmarks_bar;
    AdwToast* m_download_start_toast { nullptr };
    void end_screenshot_session();
    // The tabs whose page already let them go, which the window closes without asking it again.
    HashTable<Tab*> m_tabs_closing_without_prompt;
    HashTable<Tab*> m_tabs_closing_without_keeping;
    Function<void(BrowserWindow&)> m_on_restore_tabs;
};

}
