/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/BrowserVersion.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Resource.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/ExtensionActions.h>
#include <LibWebView/SessionHistory.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/Events.h>
#include <UI/Gtk/Bookmarks.h>
#include <LibURL/Parser.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/ContextMenu.h>
#include <UI/Gtk/MenuBuilder.h>
#include <UI/Gtk/Shortcuts.h>
#include <UI/Gtk/SiteSecurityDialog.h>
#include <UI/Gtk/DebugMenu.h>
#include <UI/Gtk/Extensions.h>
#include <UI/Gtk/HistoryMenu.h>
#include <UI/Gtk/WebContentView.h>
#include <UI/Gtk/Tab.h>
#include <UI/Qt/RemoteDownloads.h>
#include <ephy-tab-sidebar.h>

namespace Ladybird {

BrowserWindow::BrowserWindow(AdwApplication* application, WebView::IsPrivate is_private, Optional<SessionWindowId> restored_window_id)
    : BookmarkStoreObserver(ApplicationCore::bookmark_store())
    // NB: The settings that the window follows are the copy that this process keeps of the Hub's.
    , SettingsObserver(ApplicationCore::settings())
    , m_is_private(is_private)
    , m_session_window_id(restored_window_id)
{
    if (!m_session_window_id.has_value()) {
        if (auto window_id = session().window_opened(); window_id.is_error())
            dbgln("Unable to register the new window with the session store: {}", window_id.error());
        else
            m_session_window_id = window_id.value();
    }
    // NB: Extensions tell windows apart by a key that no other window of this run has.
    static u64 s_next_hub_window_key = 1;
    m_hub_window_key = s_next_hub_window_key++;

    build_ui(application);
    add_actions();
    set_accelerators(application);
}

BrowserWindow::~BrowserWindow()
{
    // NB: The tabs hold the views, whose widgets the tab view still shows until the window goes.
    g_signal_handlers_disconnect_by_data(m_application, this);
    g_object_unref(m_application);
    g_clear_handle_id(&m_fullscreen_hide_timeout, g_source_remove);
    if (!m_window_is_destroyed && m_popup_size_tick_id != 0)
        gtk_widget_remove_tick_callback(GTK_WIDGET(m_window), m_popup_size_tick_id);
    if (!m_window_is_destroyed) {
        g_signal_handlers_disconnect_by_data(m_window, this);
        g_signal_handlers_disconnect_by_data(m_tab_view, this);
        g_signal_handlers_disconnect_by_data(m_tab_sidebar, this);
        if (m_tab_sidebar_hover_timeout_id)
            g_source_remove(m_tab_sidebar_hover_timeout_id);
        if (m_tab_sidebar_sync_tick_id)
            gtk_widget_remove_tick_callback(GTK_WIDGET(m_tab_split_view), m_tab_sidebar_sync_tick_id);
        if (m_tab_sidebar_width_animation) {
            g_signal_handlers_disconnect_by_data(m_tab_sidebar_width_animation, this);
            g_clear_object(&m_tab_sidebar_width_animation);
        }
        ephy_tab_sidebar_set_view(EPHY_TAB_SIDEBAR(m_tab_sidebar), nullptr);
        gtk_window_destroy(GTK_WINDOW(m_window));
    }
    g_clear_object(&m_debug_section);
    g_clear_object(&m_feedback_section);
    g_clear_object(&m_narrow_bar);
    m_screenshot_session = nullptr;
    // NB: A toast goes when its overlay does, which can be after the window.
    if (m_download_start_toast)
        g_signal_handlers_disconnect_by_data(m_download_start_toast, this);
    dismiss_extension_popup();
    m_tabs.clear();
    g_object_unref(m_actions);
    g_object_unref(m_window);
}

void BrowserWindow::build_ui(AdwApplication* application)
{
    m_window = ADW_APPLICATION_WINDOW(adw_application_window_new(GTK_APPLICATION(application)));
    g_object_ref(m_window);
    // NB: A new window takes the size that the last one closed with, as GNOME Web's does. A Wayland window has no
    //     position that it could take.
    auto const& window_settings = ApplicationCore::settings().window_settings();
    gtk_window_set_default_size(GTK_WINDOW(m_window), max(window_settings.size.width(), 360), max(window_settings.size.height(), 294));
    if (window_settings.maximized)
        gtk_window_maximize(GTK_WINDOW(m_window));
    gtk_window_set_title(GTK_WINDOW(m_window), BROWSER_NAME);
    if (m_is_private == WebView::IsPrivate::Yes) {
        gtk_widget_add_css_class(GTK_WIDGET(m_window), "private");
        // NB: GNOME Web tints the bars of a private window, with its mark in the header bar.
        gtk_widget_add_css_class(GTK_WIDGET(m_window), "incognito-mode");
    }

    // The header bar holds the navigation buttons, then the address in the middle, then the tabs and the main menu, as
    // GNOME Web's does.
    auto* header_bar = adw_header_bar_new();

    // NB: As in GNOME Web, the button that collapses the tab sidebar comes first, and only while the sidebar shows.
    m_collapse_sidebar_button = gtk_button_new_from_icon_name("ephy-sidebar-hide-symbolic");
    gtk_widget_set_tooltip_text(m_collapse_sidebar_button, "Collapse Sidebar");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_collapse_sidebar_button), "win.collapse-tab-sidebar");
    gtk_widget_set_visible(m_collapse_sidebar_button, FALSE);
    // NB: A header bar in a sidebar leaves out the window's buttons on the side of the content, which with everything in
    //     the sidebar is no header bar at all. These stand in for them there, at the very ends of the bar.
    m_sidebar_start_controls = gtk_window_controls_new(GTK_PACK_START);
    m_sidebar_end_controls = gtk_window_controls_new(GTK_PACK_END);
    gtk_widget_set_visible(m_sidebar_start_controls, FALSE);
    gtk_widget_set_visible(m_sidebar_end_controls, FALSE);
    adw_header_bar_pack_start(ADW_HEADER_BAR(header_bar), m_sidebar_start_controls);
    adw_header_bar_pack_end(ADW_HEADER_BAR(header_bar), m_sidebar_end_controls);

    adw_header_bar_pack_start(ADW_HEADER_BAR(header_bar), m_collapse_sidebar_button);

    // NB: The buttons beside the address are in two boxes, which a narrow window leaves out, as GNOME Web's action bars.
    //     What each button shows stays up to the settings.
    m_wide_start_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    m_wide_end_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    adw_header_bar_pack_start(ADW_HEADER_BAR(header_bar), m_wide_start_box);

    auto* back_button = gtk_button_new_from_icon_name("go-previous-symbolic");
    m_back_button = back_button;
    gtk_widget_set_tooltip_text(back_button, "Back");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(back_button), "win.navigation-back");
    attach_history_menu(*this, back_button, -1);
    gtk_box_append(GTK_BOX(m_wide_start_box), back_button);

    auto* forward_button = gtk_button_new_from_icon_name("go-next-symbolic");
    m_forward_button = forward_button;
    gtk_widget_set_tooltip_text(forward_button, "Forward");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(forward_button), "win.navigation-forward");
    attach_history_menu(*this, forward_button, 1);
    gtk_box_append(GTK_BOX(m_wide_start_box), forward_button);

    m_reload_button = GTK_BUTTON(gtk_button_new_from_icon_name("view-refresh-symbolic"));
    gtk_widget_set_tooltip_text(GTK_WIDGET(m_reload_button), "Reload");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_reload_button), "win.reload");
    gtk_box_append(GTK_BOX(m_wide_start_box), GTK_WIDGET(m_reload_button));

    m_home_button = gtk_button_new_from_icon_name("go-home-symbolic");
    gtk_widget_set_tooltip_text(m_home_button, "Go to the New Tab Page");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_home_button), "win.home");
    gtk_box_append(GTK_BOX(m_wide_start_box), m_home_button);

    m_location = make<LocationEntry>(m_is_private);
    m_location_entry = m_location->entry();
    build_site_menu();
    g_signal_connect_swapped(m_location_entry, "icon-press", G_CALLBACK(+[](BrowserWindow* self, GtkEntryIconPosition position) {
        if (position == GTK_ENTRY_ICON_SECONDARY)
            gtk_widget_activate_action(GTK_WIDGET(self->m_window), "win.bookmark-page", nullptr);
        else
            self->show_site_menu();
    }),
        this);
    m_location->on_navigation = [this](String input, Optional<URL::URL> url, WebView::OmniboxDestinationKind destination_kind) {
        navigate_from_location_entry(move(input), move(url), destination_kind);
    };
    // NB: Escape takes back what the user typed, and gives the page the focus again.
    m_location->on_cancel = [this] {
        if (auto* tab = current_tab())
            tab->focus_view();
        update_location_entry();
    };

    auto* clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 860);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 560);
    gtk_widget_set_hexpand(clamp, TRUE);
    adw_clamp_set_child(ADW_CLAMP(clamp), GTK_WIDGET(m_location_entry));
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header_bar), clamp);
    m_header_bar = header_bar;
    m_location_clamp = clamp;

    // NB: The main menu has what GNOME Web's does: what is about the page is in the site menu of the location entry.
    auto* menu = g_menu_new();
    auto* window_section = g_menu_new();
    g_menu_append(window_section, "_New Window", "win.new-window");
    g_menu_append(window_section, "New _Private Window", "win.new-private-window");
    g_menu_append(window_section, "Reopen Closed _Tab", "win.reopen-closed-tab");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(window_section));
    // NB: The tab layouts are named as in about:settings, which keeps the side of the sidebar a setting of its own. They
    //     are a choice, so they are a submenu of their own rather than among the menu's actions, as the GNOME HIG asks.
    auto* view_section = g_menu_new();
    g_menu_append(view_section, "_Fullscreen", "win.fullscreen");
    auto* tab_layout_menu = g_menu_new();
    g_menu_append(tab_layout_menu, "Tabs on _Top", "win.tab-layout::top");
    g_menu_append(tab_layout_menu, "Tabs on the _Side", "win.tab-layout::side");
    g_menu_append(tab_layout_menu, "_Everything in the Sidebar", "win.tab-layout::sidebar");
    g_menu_append_submenu(view_section, "Tab _Layout", G_MENU_MODEL(tab_layout_menu));
    g_object_unref(tab_layout_menu);
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(view_section));
    g_object_unref(view_section);
    auto* pages_section = g_menu_new();
    g_menu_append(pages_section, "_Bookmarks", "win.bookmarks");
    g_menu_append(pages_section, "_History", "win.history");
    g_menu_append(pages_section, "_Downloads", "win.downloads");
    g_menu_append(pages_section, "_Extensions", "win.extensions");
    g_menu_append(pages_section, "_Developer Tools", "win.toggle-devtools");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(pages_section));
    auto* app_section = g_menu_new();
    g_menu_append(app_section, "Pr_eferences", "win.preferences");
    g_menu_append(app_section, "_Keyboard Shortcuts", "win.shortcuts");
    g_menu_append(app_section, "_About " BROWSER_NAME, "win.about");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(app_section));
    // NB: The ways to tell of problems are a section of the menu, which the settings show, rather than a button of
    //     their own in the header bar.
    m_feedback_section = g_menu_new();
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(m_feedback_section));
    m_debug_section = g_menu_new();
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(m_debug_section));
    auto* quit_section = g_menu_new();
    g_menu_append(quit_section, "_Quit", "win.quit");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(quit_section));
    g_object_unref(quit_section);
    g_object_unref(pages_section);

    auto* menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_menu_button_set_primary(GTK_MENU_BUTTON(menu_button), TRUE);
    gtk_widget_set_tooltip_text(menu_button, "Main Menu");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), G_MENU_MODEL(menu));
    adw_header_bar_pack_end(ADW_HEADER_BAR(header_bar), menu_button);
    adw_header_bar_pack_end(ADW_HEADER_BAR(header_bar), m_wide_end_box);
    g_object_unref(app_section);
    g_object_unref(window_section);
    g_object_unref(menu);

    m_tab_view = ADW_TAB_VIEW(adw_tab_view_new());
    gtk_widget_set_vexpand(GTK_WIDGET(m_tab_view), TRUE);

    // NB: The button is GNOME Web's, a grid, while a narrow window has the one that counts the tabs.
    m_tab_overview_button = gtk_button_new_from_icon_name("view-grid-symbolic");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_tab_overview_button), "win.tab-overview");
    gtk_widget_set_tooltip_text(m_tab_overview_button, "View Open Tabs");
    gtk_box_prepend(GTK_BOX(m_wide_end_box), m_tab_overview_button);

    build_extensions_button();


    m_new_tab_button = gtk_button_new_from_icon_name("tab-new-symbolic");
    gtk_widget_set_tooltip_text(m_new_tab_button, "New Tab");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_new_tab_button), "win.new-tab");
    gtk_box_append(GTK_BOX(m_wide_start_box), m_new_tab_button);

    // NB: As in GNOME Web, the downloads come first among the buttons at the end, once there are any.
    m_downloads_button = make<DownloadsButton>(m_is_private);
    // NB: Every window has the button, but only the one in use tells of a finished download.
    m_downloads_button->on_download_finished = [this](RemoteDownloads::Download const& download) {
        if (gtk_window_is_active(GTK_WINDOW(m_window)))
            Application::the().display_download_confirmation_dialog(download.destination.basename(), download.destination.string());
    };
    // NB: The window that the user is in tells that a download started, as GNOME Web does, until it finishes.
    m_downloads_button->on_download_started = [this](RemoteDownloads::Download const&) {
        if (!gtk_window_is_active(GTK_WINDOW(m_window)))
            return;
        dismiss_download_start_toast();
        m_download_start_toast = adw_toast_new("Download started");
        g_signal_connect_swapped(m_download_start_toast, "dismissed", G_CALLBACK(+[](BrowserWindow* self) {
            self->m_download_start_toast = nullptr;
        }),
            this);
        show_toast(m_download_start_toast);
    };
    gtk_box_prepend(GTK_BOX(m_wide_end_box), m_downloads_button->widget());

    m_tab_bar = ADW_TAB_BAR(adw_tab_bar_new());
    adw_tab_bar_set_view(m_tab_bar, m_tab_view);
    adw_tab_bar_set_autohide(m_tab_bar, TRUE);

    m_toast_overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(m_toast_overlay, GTK_WIDGET(m_tab_view));

    auto* toolbar_view = adw_toolbar_view_new();
    adw_toolbar_view_set_top_bar_style(ADW_TOOLBAR_VIEW(toolbar_view), ADW_TOOLBAR_RAISED_BORDER);
    m_toolbar_view = ADW_TOOLBAR_VIEW(toolbar_view);
    auto* fullscreen_motion = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(fullscreen_motion, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(fullscreen_motion, "motion", G_CALLBACK(+[](BrowserWindow* self, double, double y) { self->fullscreen_pointer_moved(y); }), this);
    g_signal_connect_swapped(fullscreen_motion, "enter", G_CALLBACK(+[](BrowserWindow* self, double, double y) { self->fullscreen_pointer_moved(y); }), this);
    gtk_widget_add_controller(toolbar_view, fullscreen_motion);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header_bar);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), GTK_WIDGET(m_tab_bar));
    build_tab_menu();
    m_bookmarks_bar = make<BookmarksBar>();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), m_bookmarks_bar->widget());
    // NB: A bar that shows on hover shows while the pointer is over the header bar too.
    auto* header_motion = gtk_event_controller_motion_new();
    g_signal_connect_swapped(header_motion, "enter", G_CALLBACK(+[](BrowserWindow* self, double, double) { self->m_bookmarks_bar->set_is_hovered(true); }), this);
    g_signal_connect_swapped(header_motion, "leave", G_CALLBACK(+[](BrowserWindow* self) { self->m_bookmarks_bar->set_is_hovered(false); }), this);
    gtk_widget_add_controller(header_bar, header_motion);
    build_find_bar(toolbar_view);
    build_narrow_mode();
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), GTK_WIDGET(m_toast_overlay));

    m_tab_overview = ADW_TAB_OVERVIEW(adw_tab_overview_new());
    adw_tab_overview_set_view(m_tab_overview, m_tab_view);
    adw_tab_overview_set_enable_new_tab(m_tab_overview, TRUE);
    build_tab_sidebar(toolbar_view);
    adw_tab_overview_set_child(m_tab_overview, GTK_WIDGET(m_tab_split_view));
    g_signal_connect_swapped(m_tab_overview, "create-tab", G_CALLBACK(+[](BrowserWindow* self) -> AdwTabPage* {
        return self->open_new_tab(Web::HTML::ActivateTab::Yes).page();
    }),
        this);

    adw_application_window_set_content(m_window, GTK_WIDGET(m_tab_overview));

    g_signal_connect_swapped(m_tab_view, "notify::selected-page", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        self->current_tab_changed();
    }),
        this);
    g_signal_connect_swapped(m_tab_view, "close-page", G_CALLBACK(+[](BrowserWindow* self, AdwTabPage* page) -> gboolean {
        self->page_wants_to_close(page);
        return GDK_EVENT_STOP;
    }),
        this);
    g_signal_connect_swapped(m_tab_view, "page-detached", G_CALLBACK(+[](BrowserWindow* self, AdwTabPage* page, int) {
        self->page_was_detached(page);
    }),
        this);

    g_signal_connect_swapped(m_tab_view, "page-reordered", G_CALLBACK(+[](BrowserWindow* self, AdwTabPage* page, int) {
        self->sync_session_tab_order();
        auto* tab = self->tab_for_page(page);
        auto* view = tab ? tab->loaded_view() : nullptr;
        self->report_window_to_hub(view ? Optional<u64> { view->view_id() } : Optional<u64> {});
    }),
        this);
    // NB: Extensions hear of the tabs that open and close, the tab on display, and the state of the window.
    for (auto const* property : { "notify::n-pages", "notify::selected-page" }) {
        g_signal_connect_swapped(m_tab_view, property, G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
            self->report_window_to_hub();
            self->update_extensions_button();
        }),
            this);
    }
    for (auto const* property : { "notify::is-active", "notify::fullscreened", "notify::maximized", "notify::default-width", "notify::default-height" }) {
        g_signal_connect_swapped(m_window, property, G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
            self->report_window_to_hub();
        }),
            this);
    }

    g_signal_connect_swapped(m_window, "notify::is-active", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        if (!gtk_window_is_active(GTK_WINDOW(self->m_window)))
            return;
        if (self->m_session_window_id.has_value())
            self->session().window_activated(*self->m_session_window_id);
        if (self->on_activate)
            self->on_activate();
    }),
        this);
    for (auto const* property : { "notify::default-width", "notify::default-height", "notify::maximized" }) {
        g_signal_connect_swapped(m_window, property, G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
            self->record_geometry();
        }),
            this);
    }
    // NB: As in GNOME Web, closing the last window quits the browser, which keeps the window for the next launch to
    //     bring back. Any other window that the user closes goes to the windows they can reopen.
    g_signal_connect_swapped(m_window, "close-request", G_CALLBACK(+[](BrowserWindow* self) -> gboolean {
        if (self->m_window_close_approved) {
            self->record_closing();
            return GDK_EVENT_PROPAGATE;
        }
        if (Application::the().window_count() == 1) {
            Application::the().quit();
            return GDK_EVENT_STOP;
        }
        if (self->m_close_preflight_is_running)
            return GDK_EVENT_STOP;
        // NB: The pages may ask the user whether to leave them, and the window closes once every one of them agreed.
        self->m_close_preflight_is_running = true;
        self->request_close_preflight([window = GTK_WINDOW(g_object_ref(self->m_window))](bool approved) {
            if (auto* browser_window = Application::the().window_for(window)) {
                browser_window->m_close_preflight_is_running = false;
                if (approved) {
                    browser_window->m_window_close_approved = true;
                    gtk_window_close(window);
                }
            }
            g_object_unref(window);
        });
        return GDK_EVENT_STOP;
    }),
        this);
    g_signal_connect_swapped(m_window, "notify::fullscreened", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        self->window_fullscreen_state_changed();
    }),
        this);

    // NB: The page has every key first, but Esc always takes the user out of the page's full screen, so the window sees
    //     it before the page does.
    auto* fullscreen_keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(fullscreen_keys, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(fullscreen_keys, "key-pressed", G_CALLBACK(+[](BrowserWindow* self, guint keyval, guint, GdkModifierType) -> gboolean {
        if (keyval != GDK_KEY_Escape || !self->m_fullscreen_tab)
            return GDK_EVENT_PROPAGATE;
        // NB: Esc first takes the pointer back from the page that holds it, which the page does as it gets the key.
        if (auto* tab = self->current_tab(); tab && tab->view().pointer_is_locked())
            return GDK_EVENT_PROPAGATE;
        self->exit_page_fullscreen(FullscreenExitInitiatedBy::User);
        return GDK_EVENT_STOP;
    }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(m_window), fullscreen_keys);

    // NB: GTK emits "destroy" only once the last reference to the window goes, and this holds one, so a closed window
    //     is known by its leaving the application instead.
    m_application = GTK_APPLICATION(g_object_ref(application));
    g_signal_connect_swapped(m_application, "window-removed", G_CALLBACK(+[](BrowserWindow* self, GtkWindow* window) {
        if (window != GTK_WINDOW(self->m_window) || self->m_window_is_destroyed)
            return;
        self->record_closing();
        self->m_window_is_destroyed = true;
        if (self->on_destroy)
            self->on_destroy();
    }),
        this);
}

void BrowserWindow::add_actions()
{
    m_actions = g_simple_action_group_new();

    struct ActionEntry {
        char const* name;
        void (*activate)(BrowserWindow&);
    };
    static constexpr ActionEntry entries[] = {
        { "navigation-back", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().traverse_the_history_by_delta(-1); } },
        { "navigation-forward", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().traverse_the_history_by_delta(1); } },
        { "reload", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().reload(); } },
        { "reload-bypass-cache", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().reload(WebView::BypassCache::Yes); } },
        { "home", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().load(ApplicationCore::settings().new_tab_page_url()); } },
        { "stop", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().stop_loading(); } },
        { "location", [](BrowserWindow& self) { gtk_widget_grab_focus(GTK_WIDGET(self.m_location_entry)); } },
        { "new-tab", [](BrowserWindow& self) {
             self.open_new_tab(Web::HTML::ActivateTab::Yes);
             gtk_widget_grab_focus(GTK_WIDGET(self.m_location_entry)); } },
        { "close-tab", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) adw_tab_view_close_page(self.m_tab_view, tab->page()); } },
        { "tab-overview", [](BrowserWindow& self) { adw_tab_overview_set_open(self.m_tab_overview, TRUE); } },
        { "new-window", [](BrowserWindow&) { Application::the().new_window({}); } },
        { "new-private-window", [](BrowserWindow&) { Application::the().new_window({}, WebView::IsPrivate::Yes); } },
        { "close", [](BrowserWindow& self) { gtk_window_close(GTK_WINDOW(self.m_window)); } },
        { "quit", [](BrowserWindow&) { Application::the().quit(); } },
        { "zoom-in", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().zoom_in(); } },
        { "zoom-out", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().zoom_out(); } },
        { "zoom-reset", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().reset_zoom(); } },
        { "about", [](BrowserWindow& self) { self.show_about_dialog(); } },
        { "history", [](BrowserWindow& self) { self.open_internal_page("about:history"sv); } },
        { "bookmarks", [](BrowserWindow& self) { self.open_internal_page("about:bookmarks"sv); } },
        { "bookmark-page", [](BrowserWindow& self) {
             if (auto* tab = self.current_tab(); tab && gtk_entry_get_icon_name(self.m_location_entry, GTK_ENTRY_ICON_SECONDARY))
                 Bookmarks::bookmark_page(*tab); } },
        { "downloads", [](BrowserWindow& self) { self.open_internal_page("about:downloads"sv); } },
        { "extensions", [](BrowserWindow& self) { self.open_internal_page("about:extensions"sv); } },
        { "crash-reports", [](BrowserWindow& self) { self.open_internal_page("about:crashes"sv); } },
        { "shortcuts", [](BrowserWindow& self) { Shortcuts::present(GTK_WIDGET(self.m_window)); } },
        // NB: Each page has its own developer tools, under it.
        { "toggle-devtools", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->toggle_inspector(); } },
        { "devtools-pick", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->open_inspector().start_picking(); } },
        { "devtools-console", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->open_inspector().show_view(Inspector::View::Console); } },
        { "site-settings", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) SiteSecurityDialog::present(self, *tab); } },
        // NB: A tab that waits to load loads now, which is what reloading it means.
        { "tab-reload", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) { if (tab->is_loaded()) tab->view().reload(); else tab->ensure_loaded(); } } },
        { "tab-reload-all", [](BrowserWindow& self) { for (auto& tab : self.m_tabs) { if (auto* view = tab->loaded_view()) view->reload(); } } },
        { "tab-duplicate", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) self.duplicate_tab(*tab); } },
        { "tab-pin", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) self.set_tab_pinned(*tab, true); } },
        { "tab-unpin", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) self.set_tab_pinned(*tab, false); } },
        { "tab-mute", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu(); tab && tab->is_loaded()) tab->view().toggle_page_mute_state(); } },
        { "tab-unmute", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu(); tab && tab->is_loaded()) tab->view().toggle_page_mute_state(); } },
        { "tab-close-left", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) adw_tab_view_close_pages_before(self.m_tab_view, tab->page()); } },
        { "tab-close-right", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) adw_tab_view_close_pages_after(self.m_tab_view, tab->page()); } },
        { "tab-close-others", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) adw_tab_view_close_other_pages(self.m_tab_view, tab->page()); } },
        { "tab-close", [](BrowserWindow& self) { if (auto* tab = self.tab_for_menu()) adw_tab_view_close_page(self.m_tab_view, tab->page()); } },
        { "report-site-issue", [](BrowserWindow& self) {
             if (auto* tab = self.current_tab(); tab && tab->view().can_report_website_issue())
                 tab->view().report_website_issue(); } },
        { "preferences", [](BrowserWindow& self) { self.open_internal_page("about:settings"sv); } },
        { "fullscreen", [](BrowserWindow& self) {
             // NB: The user's own full screen ends the page's too, and leaves the window as it was before.
             if (self.m_fullscreen_tab) {
                 self.exit_page_fullscreen(FullscreenExitInitiatedBy::User);
                 return;
             }
             if (gtk_window_is_fullscreen(GTK_WINDOW(self.m_window)))
                 gtk_window_unfullscreen(GTK_WINDOW(self.m_window));
             else
                 gtk_window_fullscreen(GTK_WINDOW(self.m_window)); } },
        { "find", [](BrowserWindow& self) { self.show_find_bar(); } },
        // NB: The source opens in a tab of its own, next to the page.
        { "reopen-closed-tab", [](BrowserWindow& self) { Application::the().reopen_recently_closed_tab(self); } },
        { "save-as", [](BrowserWindow& self) { self.save_page_as(); } },
        { "screenshot", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) self.toggle_screenshot(*tab); } },
        { "page-source", [](BrowserWindow& self) { if (auto* tab = self.current_tab()) tab->view().view_source(); } },
        { "find-next", [](BrowserWindow& self) {
             if (!gtk_search_bar_get_search_mode(self.m_find_bar)) {
                 self.show_find_bar();
                 return;
             }
             if (auto* tab = self.current_tab()) tab->view().find_in_page_next_match(); } },
        { "find-previous", [](BrowserWindow& self) {
             if (!gtk_search_bar_get_search_mode(self.m_find_bar)) {
                 self.show_find_bar();
                 return;
             }
             if (auto* tab = self.current_tab()) tab->view().find_in_page_previous_match(); } },
    };

    for (auto const& entry : entries) {
        auto* action = g_simple_action_new(entry.name, nullptr);
        g_object_set_data(G_OBJECT(action), "activate", reinterpret_cast<gpointer>(entry.activate));
        g_signal_connect(action, "activate", G_CALLBACK(+[](GSimpleAction* action, GVariant*, gpointer user_data) {
            auto activate = reinterpret_cast<void (*)(BrowserWindow&)>(g_object_get_data(G_OBJECT(action), "activate"));
            activate(*static_cast<BrowserWindow*>(user_data));
        }),
            this);
        g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(action));
        g_object_unref(action);
    }

    auto* toggle_tab_sidebar_action = g_simple_action_new("toggle-tab-sidebar", nullptr);
    g_signal_connect_swapped(toggle_tab_sidebar_action, "activate", G_CALLBACK(+[](BrowserWindow* self, GVariant*) {
        self->toggle_tab_sidebar();
    }),
        this);
    g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(toggle_tab_sidebar_action));

    // NB: The bookmarks bar opens its bookmarks in the tab on display.
    auto* open_url_action = g_simple_action_new("open-url", G_VARIANT_TYPE_STRING);
    g_signal_connect_swapped(open_url_action, "activate", G_CALLBACK(+[](BrowserWindow* self, GVariant* parameter) {
        auto const* text = g_variant_get_string(parameter, nullptr);
        auto url = URL::Parser::basic_parse(StringView { text, strlen(text) });
        auto* tab = self->current_tab();
        if (!url.has_value())
            return;
        if (tab)
            tab->view().load(*url);
        else
            self->new_tab_from_url(*url, Web::HTML::ActivateTab::Yes);
    }),
        this);
    g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(open_url_action));
    g_object_unref(open_url_action);

    for (auto activate_tab : { Web::HTML::ActivateTab::Yes, Web::HTML::ActivateTab::No }) {
        auto* action = g_simple_action_new(activate_tab == Web::HTML::ActivateTab::Yes ? "open-url-in-new-tab" : "open-url-in-background-tab", G_VARIANT_TYPE_STRING);
        g_signal_connect(action, "activate", G_CALLBACK(+[](GSimpleAction* action, GVariant* parameter, gpointer data) {
            auto* self = static_cast<BrowserWindow*>(data);
            auto const* text = g_variant_get_string(parameter, nullptr);
            auto in_background = !strcmp(g_action_get_name(G_ACTION(action)), "open-url-in-background-tab");
            if (auto url = URL::Parser::basic_parse(StringView { text, strlen(text) }); url.has_value())
                self->new_tab_from_url(*url, in_background ? Web::HTML::ActivateTab::No : Web::HTML::ActivateTab::Yes);
        }),
            this);
        g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(action));
        g_object_unref(action);
    }
    g_object_unref(toggle_tab_sidebar_action);

    // NB: The tab layout, and whether the sidebar is a column of icons, are the browser's settings, which every window
    //     follows.
    m_tab_layout_action = g_simple_action_new_stateful("tab-layout", G_VARIANT_TYPE_STRING, g_variant_new_string("top"));
    g_signal_connect(m_tab_layout_action, "change-state", G_CALLBACK(+[](GSimpleAction*, GVariant* value, gpointer) {
        auto const* layout_name = g_variant_get_string(value, nullptr);
        auto layout = StringView(layout_name, strlen(layout_name));
        auto settings = ApplicationCore::settings().tab_settings();
        settings.vertical_tabs_enabled = layout != "top"sv;
        settings.everything_in_sidebar = layout == "sidebar"sv;
        ApplicationCore::settings().set_tab_settings(settings);
    }),
        nullptr);
    g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(m_tab_layout_action));
    g_object_unref(m_tab_layout_action);

    m_collapse_tab_sidebar_action = g_simple_action_new_stateful("collapse-tab-sidebar", nullptr, g_variant_new_boolean(FALSE));
    g_signal_connect(m_collapse_tab_sidebar_action, "change-state", G_CALLBACK(+[](GSimpleAction*, GVariant* value, gpointer) {
        auto settings = ApplicationCore::settings().tab_settings();
        settings.vertical_tabs_expanded = !g_variant_get_boolean(value);
        ApplicationCore::settings().set_tab_settings(settings);
    }),
        nullptr);
    g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(m_collapse_tab_sidebar_action));
    g_object_unref(m_collapse_tab_sidebar_action);

    gtk_widget_insert_action_group(GTK_WIDGET(m_window), "win", G_ACTION_GROUP(m_actions));
    sync_tab_sidebar();
    sync_appearance();
    sync_debug_menu();
}

// The appearance settings that the GTK frontend has a use for: the buttons of the header bar, and whether the browser
// is light or dark, or follows the system.
void BrowserWindow::sync_appearance()
{
    // NB: The sidebar's own button follows the appearance settings too.
    sync_tab_sidebar();
    auto const& appearance = ApplicationCore::settings().appearance();
    gtk_widget_set_visible(m_home_button, appearance.show_home_button);
    m_bookmarks_bar->sync_visibility();
    sync_feedback_menu();
    gtk_widget_set_visible(m_tab_overview_button, appearance.show_all_tabs_button && !m_tab_sidebar_shown);

    auto color_scheme = ADW_COLOR_SCHEME_DEFAULT;
    if (appearance.interface_theme == WebView::ThemePreference::Light)
        color_scheme = ADW_COLOR_SCHEME_FORCE_LIGHT;
    else if (appearance.interface_theme == WebView::ThemePreference::Dark)
        color_scheme = ADW_COLOR_SCHEME_FORCE_DARK;
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), color_scheme);
}

namespace {

struct Accelerators {
    char const* action;
    char const* accelerators[4];
};

}

// The shortcuts that GNOME Web has, which users of GNOME expect of a browser.
static constexpr Accelerators accelerator_table[] = {
    { "win.navigation-back", { "<Alt>Left", "Back", nullptr } },
    { "win.navigation-forward", { "<Alt>Right", "Forward", nullptr } },
    { "win.reload", { "<Control>r", "F5", "Reload", nullptr } },
    { "win.home", { "<Alt>Home", nullptr } },
    { "win.reload-bypass-cache", { "<Control><Shift>r", "<Shift>F5", nullptr } },
    { "win.location", { "<Control>l", "<Alt>d", "F6", nullptr } },
    { "win.new-tab", { "<Control>t", nullptr } },
    { "win.close-tab", { "<Control>w", "<Control>F4", nullptr } },
    { "win.tab-overview", { "<Control><Shift>o", nullptr } },
    { "win.new-window", { "<Control>n", nullptr } },
    { "win.new-private-window", { "<Control><Shift>p", nullptr } },
    { "win.close", { "<Control><Shift>w", nullptr } },
    { "win.quit", { "<Control>q", nullptr } },
    { "win.zoom-in", { "<Control>plus", "<Control>equal", "<Control>KP_Add", nullptr } },
    { "win.zoom-out", { "<Control>minus", "<Control>KP_Subtract", nullptr } },
    { "win.zoom-reset", { "<Control>0", "<Control>KP_0", nullptr } },
    { "win.find", { "<Control>f", nullptr } },
    { "win.fullscreen", { "F11", nullptr } },
    { "win.toggle-tab-sidebar", { "F9", nullptr } },
    { "win.history", { "<Control>h", nullptr } },
    { "win.bookmarks", { "<Control><Alt>d", nullptr } },
    { "win.bookmark-page", { "<Control>d", nullptr } },
    { "win.downloads", { "<Control><Shift>y", nullptr } },
    { "win.preferences", { "<Control>comma", nullptr } },
    { "win.shortcuts", { "<Control>question", nullptr } },
    // NB: The keys for the developer tools are those of the other browsers.
    { "win.toggle-devtools", { "F12", "<Control><Shift>i", nullptr } },
    { "win.devtools-pick", { "<Control><Shift>c", nullptr } },
    { "win.devtools-console", { "<Control><Shift>k", "<Control><Shift>j", nullptr } },
    { "win.find-next", { "<Control>g", nullptr } },
    { "win.page-source", { "<Control>u", nullptr } },
    { "win.reopen-closed-tab", { "<Control><Shift>t", nullptr } },
    { "win.save-as", { "<Control>s", nullptr } },
    { "win.screenshot", { "<Control><Shift>s", nullptr } },
    { "win.find-previous", { "<Control><Shift>g", nullptr } },
};

// NB: AdwTabView has these of its own, to go between the tabs and move them.
static constexpr char const* tab_view_accelerators[] = {
    "<Control>Tab", "<Control><Shift>Tab", "<Control>Page_Up", "<Control>Page_Down", "<Control>Home", "<Control>End",
    "<Control><Shift>Page_Up", "<Control><Shift>Page_Down", "<Control><Shift>Home", "<Control><Shift>End",
    "<Alt>1", "<Alt>2", "<Alt>3", "<Alt>4", "<Alt>5", "<Alt>6", "<Alt>7", "<Alt>8", "<Alt>9", "<Alt>0"
};

void BrowserWindow::set_accelerators(AdwApplication* application)
{
    static bool accelerators_are_set = false;
    if (accelerators_are_set)
        return;
    accelerators_are_set = true;

    for (auto const& entry : accelerator_table)
        gtk_application_set_accels_for_action(GTK_APPLICATION(application), entry.action, entry.accelerators);
}

Vector<String> BrowserWindow::browser_shortcuts()
{
    Vector<String> shortcuts;
    auto append = [&](char const* accelerator) {
        guint keyval = 0;
        GdkModifierType modifiers {};
        if (!gtk_accelerator_parse(accelerator, &keyval, &modifiers))
            return;
        auto shortcut = WebView::ExtensionActions::command_shortcut({
            .type = Web::KeyEvent::Type::KeyDown,
            .key = gdk_keyval_to_web(keyval),
            .modifiers = gdk_modifier_to_web(modifiers),
        });
        if (!shortcut.is_empty() && !shortcuts.contains_slow(shortcut))
            shortcuts.append(move(shortcut));
    };
    for (auto const& entry : accelerator_table) {
        for (auto const* accelerator : entry.accelerators) {
            if (!accelerator)
                break;
            append(accelerator);
        }
    }
    for (auto const* accelerator : tab_view_accelerators)
        append(accelerator);
    return shortcuts;
}

void BrowserWindow::handle_unhandled_key(guint keyval, GdkModifierType state)
{
    // NB: The page has every key first, so GTK never sees the shortcuts that the window has. Those that the page leaves
    //     alone come back here, and go to the action their accelerator names.
    auto modifiers = static_cast<GdkModifierType>(state & gtk_accelerator_get_default_mod_mask());
    if (!gtk_accelerator_valid(keyval, modifiers))
        return;
    g_autofree char* accelerator = gtk_accelerator_name(keyval, modifiers);
    auto* application = gtk_window_get_application(GTK_WINDOW(m_window));
    if (!application)
        return;
    g_auto(GStrv) actions = gtk_application_get_actions_for_accel(application, accelerator);
    for (auto** action = actions; action && *action; ++action) {
        if (gtk_widget_activate_action_variant(GTK_WIDGET(m_window), *action, nullptr))
            return;
    }
}

void BrowserWindow::set_action_enabled(char const* name, bool enabled)
{
    if (auto* action = g_action_map_lookup_action(G_ACTION_MAP(m_actions), name))
        g_simple_action_set_enabled(G_SIMPLE_ACTION(action), enabled);
}

void BrowserWindow::present()
{
    gtk_window_present(GTK_WINDOW(m_window));
}

Tab& BrowserWindow::add_tab(NonnullOwnPtr<Tab> tab, Web::HTML::ActivateTab activate_tab, URL::URL const& initial_url, Optional<int> position, Optional<SessionStore::ReopenedTab> reopened)
{
    auto& tab_ref = *tab;
    m_tabs.append(move(tab));

    // New tabs open next to the current one, as GNOME Web's do.
    AdwTabPage* page = nullptr;
    if (position.has_value())
        page = adw_tab_view_insert(m_tab_view, tab_ref.widget(), min(*position, adw_tab_view_get_n_pages(m_tab_view)));
    else if (auto* selected = adw_tab_view_get_selected_page(m_tab_view))
        page = adw_tab_view_insert(m_tab_view, tab_ref.widget(), adw_tab_view_get_page_position(m_tab_view, selected) + 1);
    else
        page = adw_tab_view_append(m_tab_view, tab_ref.widget());
    tab_ref.set_page(page);

    if (activate_tab == Web::HTML::ActivateTab::Yes || adw_tab_view_get_n_pages(m_tab_view) == 1)
        adw_tab_view_set_selected_page(m_tab_view, page);

    // NB: A tab that the last run left open has its row in the session store already.
    if (m_session_window_id.has_value() && !tab_ref.session_tab_id().has_value()) {
        SessionStore::TabOpened opened {
            .window_id = m_session_window_id,
            // NB: A tab that hasn't loaded reports no history, so the session store knows its page only from here.
            .initial_url = initial_url,
            .insertion_index = adw_tab_view_get_page_position(m_tab_view, page),
            .is_active = adw_tab_view_get_selected_page(m_tab_view) == page ? SessionStore::IsActive::Yes : SessionStore::IsActive::No,
        };
        // NB: A reopened tab takes over the row it closed with, which keeps its history.
        if (auto tab_id = session().tab_opened(move(opened), move(reopened)); tab_id.is_error())
            dbgln("Unable to register the new tab with the session store: {}", tab_id.error());
        else
            tab_ref.set_session_tab_id(tab_id.value());
    }
    return tab_ref;
}

SessionStore& BrowserWindow::session() const
{
    return ApplicationCore::session_store(m_is_private);
}

void BrowserWindow::sync_session_tab_order()
{
    if (!m_session_window_id.has_value() || m_closing_was_recorded)
        return;
    SessionStore::TabOrderChanged changed { .window_id = *m_session_window_id, .ordered_tabs = {} };
    auto page_count = adw_tab_view_get_n_pages(m_tab_view);
    for (int i = 0; i < page_count; ++i) {
        auto* tab = tab_for_page(adw_tab_view_get_nth_page(m_tab_view, i));
        if (auto tab_id = tab ? tab->session_tab_id() : OptionalNone {}; tab_id.has_value())
            changed.ordered_tabs.append(*tab_id);
    }
    session().tab_order_changed(move(changed));
}

// NB: A Wayland window has no position that it knows, so the next launch places it where the compositor likes.
void BrowserWindow::record_geometry()
{
    if (!m_session_window_id.has_value() || m_closing_was_recorded)
        return;
    int width = 0;
    int height = 0;
    gtk_window_get_default_size(GTK_WINDOW(m_window), &width, &height);
    session().window_geometry_changed(*m_session_window_id, { .x = 0, .y = 0, .width = width, .height = height, .maximized = gtk_window_is_maximized(GTK_WINDOW(m_window)) != FALSE });
}

void BrowserWindow::restore_geometry(SessionWindowGeometry const& geometry)
{
    if (geometry.width > 0 && geometry.height > 0)
        gtk_window_set_default_size(GTK_WINDOW(m_window), geometry.width, geometry.height);
    if (geometry.maximized)
        gtk_window_maximize(GTK_WINDOW(m_window));
}

// The tabs come back in their order, each with the history it had, and the one that was active is active again. They
// all load at once, as in the Qt frontend.
void BrowserWindow::reopen_closed_unit(ClosedSessionUnit unit, bool is_source_window)
{
    // NB: Back in its own window, a tab goes back where it was. Elsewhere, the tabs go after the others.
    auto position = is_source_window && unit.source_tab_index.has_value()
        ? static_cast<int>(clamp<i64>(*unit.source_tab_index, 0, adw_tab_view_get_n_pages(m_tab_view)))
        : adw_tab_view_get_n_pages(m_tab_view);

    Tab* tab_to_activate = nullptr;
    for (size_t i = 0; i < unit.tabs.size(); ++i) {
        auto& closed_tab = unit.tabs[i];
        Optional<SessionStore::ReopenedTab> reopened;
        if (closed_tab.tab_id.has_value())
            reopened = SessionStore::ReopenedTab { .unit_id = unit.id, .tab_id = *closed_tab.tab_id, .active_url = closed_tab.active_url, .current_used_step_index = closed_tab.current_used_step_index };
        auto& tab = add_tab(make<Tab>(*this, Optional<u64> {}, m_is_private), Web::HTML::ActivateTab::No, closed_tab.active_url, position++, move(reopened));
        if (static_cast<i64>(i) == unit.active_tab_index)
            tab_to_activate = &tab;

        // NB: The tab comes back with its back and forward history, as it was.
        if (!closed_tab.history.has_value() || tab.view().restore_session_history_from_snapshot(closed_tab.history.release_value()).is_error())
            tab.view().load(closed_tab.active_url);
        if (closed_tab.pinned)
            adw_tab_view_set_page_pinned(m_tab_view, tab.page(), TRUE);
    }
    if (tab_to_activate)
        activate_tab(*tab_to_activate);
}

void BrowserWindow::update_reopen_closed_tab_action()
{
    set_action_enabled("reopen-closed-tab", session().has_closed_units());
    rebuild_closed_tabs_menu();
}

void BrowserWindow::rebuild_closed_tabs_menu()
{
    if (!m_sidebar_closed_tabs_button)
        return;
    // NB: As many as the Qt frontend lists.
    static constexpr size_t closed_tabs_listed = 5;
    auto units = session().recently_closed_units(closed_tabs_listed);
    gtk_widget_set_sensitive(m_sidebar_closed_tabs_button, !units.is_empty());

    MenuBuilder menu { "closed-tabs"sv };
    for (auto const& unit : units) {
        String label;
        if (unit.was_window) {
            label = unit.tab_count == 1 ? "Window with 1 tab"_string : MUST(String::formatted("Window with {} tabs", unit.tab_count));
        } else {
            Optional<WebView::HistoryEntry> entry;
            if (m_is_private == WebView::IsPrivate::No)
                entry = ApplicationCore::history_store().entry_for_url(unit.active_url);
            label = entry.has_value() && entry->title.has_value() && !entry->title->is_empty() ? *entry->title : unit.active_url.serialize();
        }
        // NB: An underscore in a title is shown, not taken for a mnemonic.
        label = MUST(label.replace("_"sv, "__"sv, ReplaceMode::All));
        menu.add_item(label, [this, id = unit.id] { Application::the().reopen_recently_closed_tab(*this, id); });
    }
    auto* model = menu.take_menu();
    auto* actions = menu.take_actions();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(m_sidebar_closed_tabs_button), model);
    gtk_widget_insert_action_group(m_sidebar_closed_tabs_button, "closed-tabs", actions);
    g_object_unref(model);
    g_object_unref(actions);
}

void BrowserWindow::save_page_as()
{
    auto* tab = current_tab();
    if (!tab)
        return;
    auto url = tab->view().url();
    // NB: Only a page that came from somewhere can be fetched again, to be saved.
    if (!url.scheme().is_one_of("http"sv, "https"sv, "file"sv))
        return;
    tab->view().download_url(url, RemoteView::PromptForPath::Yes);
}

// The browser's own pages are in no history, so a tab of one that waits to load shows the icon that the page names.
static Optional<ByteBuffer> favicon_of_internal_page(URL::URL const& url)
{
    // NB: An about: URL has an opaque path, which is the page's name, such as "history".
    if (url.scheme() != "about"sv || url.serialize_path().is_empty() || url.serialize_path().contains('/'))
        return {};
    auto page = Core::Resource::load_from_uri(ByteString::formatted("resource://ladybird/about-pages/{}.html", url.serialize_path()));
    if (page.is_error())
        return {};
    auto html = StringView { page.value()->data() };
    auto link = html.find("rel=\"icon\""sv);
    if (!link.has_value())
        return {};
    auto tag_start = html.substring_view(0, *link).find_last('<');
    auto tag_end = html.find('>', *link);
    if (!tag_start.has_value() || !tag_end.has_value())
        return {};
    auto tag = html.substring_view(*tag_start, *tag_end - *tag_start);
    auto href = tag.find("href=\""sv);
    if (!href.has_value())
        return {};
    auto value = tag.substring_view(*href + 6);
    auto value_end = value.find('"');
    if (!value_end.has_value())
        return {};
    auto icon = Core::Resource::load_from_uri(value.substring_view(0, *value_end));
    if (icon.is_error())
        return {};
    auto bytes = ByteBuffer::copy(icon.value()->data());
    if (bytes.is_error())
        return {};
    return bytes.release_value();
}

void BrowserWindow::restore_tabs(Vector<RestoredSessionTab> const& tabs, i64 active_tab_index)
{
    if (tabs.is_empty())
        return;
    auto active_index = static_cast<size_t>(clamp<i64>(active_tab_index, 0, static_cast<i64>(tabs.size()) - 1));
    // NB: The tab that was on display comes first, so that it is selected as the others are added around it.
    auto add_restored_tab = [&](size_t i) {
        auto const& restored = tabs[i];
        // Only the tab on display and the pinned ones load now, as in the Qt frontend. The others wait until the user
        // selects them, and show what browsing history knows of their page until then.
        auto deferred_tab = deferred_tab_for_url(restored.url);
        // NB: The tab has its row already, so add_tab() doesn't register a new one.
        deferred_tab.session_tab_id = restored.tab_id;
        // NB: Every tab before this one is in place by now, the one on display included, so this one goes at its own
        //     place. The one on display goes at the end, as there are none yet.
        auto& tab = add_tab(make<Tab>(*this, move(deferred_tab), m_is_private), i == active_index ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No, {}, static_cast<int>(i));
        // NB: A pinned page stays at the start of the tab bar, where the pinned tabs were.
        if (restored.pinned)
            adw_tab_view_set_page_pinned(m_tab_view, tab.page(), TRUE);
        if (i == active_index || restored.pinned)
            tab.ensure_loaded();
    };
    add_restored_tab(active_index);
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (i != active_index)
            add_restored_tab(i);
    }
}

static void ask_views_to_close(GtkWindow* window, Vector<u64> view_ids, size_t index, Function<void(bool)> on_complete)
{
    for (; index < view_ids.size(); ++index) {
        // NB: A tab that closed while an earlier page asked has nothing left to ask.
        auto* view = RemoteView::find(view_ids[index]);
        auto* browser_window = Application::the().window_for(window);
        if (!browser_window)
            break;
        // NB: A page without a beforeunload handler has nothing to ask, and one that is busy would never answer.
        if (!view || !view->needs_beforeunload_check())
            continue;
        // The page asks on its own tab, which comes to the front, so that the user sees what they are asked about.
        if (auto* tab = browser_window->tab_for_view(*view)) {
            browser_window->activate_tab(*tab);
            browser_window->present();
        }
        view->request_close_preflight([window, view_ids = move(view_ids), index, on_complete = move(on_complete)](bool approved) mutable {
            if (!approved) {
                g_object_unref(window);
                on_complete(false);
                return;
            }
            ask_views_to_close(window, move(view_ids), index + 1, move(on_complete));
        });
        return;
    }
    g_object_unref(window);
    on_complete(true);
}

void BrowserWindow::request_close_preflight(Function<void(bool approved)> on_complete)
{
    if (m_window_close_approved) {
        on_complete(true);
        return;
    }
    // NB: A tab that waits to load has no page to ask.
    Vector<u64> view_ids;
    for (auto& tab : m_tabs) {
        if (auto* view = tab->loaded_view())
            view_ids.append(view->view_id());
    }
    ask_views_to_close(GTK_WINDOW(g_object_ref(m_window)), move(view_ids), 0, move(on_complete));
}

void BrowserWindow::record_closing()
{
    if (m_closing_was_recorded)
        return;
    m_closing_was_recorded = true;
    report_window_to_hub();
    // NB: A private window leaves nothing behind, its size included, and a popup has the size its page asked for.
    if (m_is_private == WebView::IsPrivate::No && !m_is_popup) {
        int width = 0;
        int height = 0;
        gtk_window_get_default_size(GTK_WINDOW(m_window), &width, &height);
        if (width > 0 && height > 0) {
            ApplicationCore::settings().set_window_settings({
                .position = {},
                .size = { width, height },
                .maximized = gtk_window_is_maximized(GTK_WINDOW(m_window)) != FALSE,
            });
        }
    }
    if (!m_session_window_id.has_value())
        return;

    i64 active_tab_index = 0;
    if (auto* selected = adw_tab_view_get_selected_page(m_tab_view))
        active_tab_index = adw_tab_view_get_page_position(m_tab_view, selected);
    SessionStore::WindowClosing closing {
        .window_id = *m_session_window_id,
        .active_tab_index = active_tab_index,
        .closed_at = UnixDateTime::now(),
    };
    if (auto result = session().window_closing(move(closing)); result.is_error())
        dbgln("Unable to record the closing window in the session store: {}", result.error());
    if (m_is_private == WebView::IsPrivate::No)
        Application::the().on_recently_closed_entries_changed();
    else
        Application::the().update_reopen_closed_tab_actions();
    // NB: The views may still report their history until they are deleted, which is no longer the window's.
    for (auto& tab : m_tabs)
        tab->clear_session_tab_id();
}

Tab& BrowserWindow::new_tab_from_url(URL::URL const& url, Web::HTML::ActivateTab activate_tab)
{
    auto& tab = add_tab(make<Tab>(*this, Optional<u64> {}, m_is_private), activate_tab, url);
    tab.view().load(url);
    return tab;
}

Tab& BrowserWindow::open_new_tab(Web::HTML::ActivateTab activate_tab)
{
    auto const& configured = ApplicationCore::settings().new_tab_page_url();
    if (configured != WebView::Settings::default_new_tab_page_url())
        return new_tab_from_url(configured, activate_tab);
    auto& tab = add_tab(make<Tab>(*this, Optional<u64> {}, m_is_private), activate_tab, configured);
    tab.view().load_new_tab_page();
    return tab;
}

Tab& BrowserWindow::new_tab_for_hub_view(u64 view_id, Web::HTML::ActivateTab activate_tab)
{
    return add_tab(make<Tab>(*this, view_id, m_is_private), activate_tab);
}

DeferredTab BrowserWindow::deferred_tab_for_url(URL::URL const& url) const
{
    // NB: Until it loads, the tab shows what browsing history knows of its page.
    Optional<WebView::HistoryEntry> entry;
    if (m_is_private == WebView::IsPrivate::No)
        entry = ApplicationCore::history_store().entry_for_url(url);
    auto favicon_image = entry.has_value() ? entry->favicon_png : Optional<ByteBuffer> {};
    if (!favicon_image.has_value() && m_is_private == WebView::IsPrivate::No)
        favicon_image = ApplicationCore::history_store().favicon_for_origin(url);
    if (!favicon_image.has_value())
        favicon_image = favicon_of_internal_page(url);
    return DeferredTab {
        .session_tab_id = {},
        .url = url,
        .title = entry.has_value() && entry->title.has_value() ? Utf16String::from_utf8(*entry->title) : Utf16String {},
        .favicon_image = move(favicon_image),
        .history = {},
        .discarded_tab_state_id = {},
        .navigation = {},
    };
}

int BrowserWindow::tab_position(Tab const& tab) const
{
    return adw_tab_view_get_page_position(m_tab_view, tab.page());
}

Tab& BrowserWindow::new_background_tab(URL::URL const& url, Optional<Web::HTML::PreparedNavigationDescriptor> navigation, Optional<int> position)
{
    auto deferred_tab = deferred_tab_for_url(url);
    deferred_tab.navigation = move(navigation);
    auto& tab = add_tab(make<Tab>(*this, move(deferred_tab), m_is_private), Web::HTML::ActivateTab::No, url, position);
    Application::background_tab_loader().enqueue(tab);
    return tab;
}

void BrowserWindow::make_popup(Web::HTML::WebViewHints const& hints, double opener_scale_factor)
{
    m_is_popup = true;
    gtk_window_unmaximize(GTK_WINDOW(m_window));
    // NB: A page asks for the size of its viewport in device pixels. A size of 0 leaves the size of the window as it is.
    auto scale = opener_scale_factor > 0 ? opener_scale_factor : 1.0;
    auto to_logical = [&](Optional<Web::DevicePixels> pixels) -> Optional<int> {
        if (!pixels.has_value() || pixels->value() <= 0)
            return {};
        return max(1, static_cast<int>(pixels->value() / scale));
    };
    auto width = to_logical(hints.width);
    auto height = to_logical(hints.height);
    if (!width.has_value() && !height.has_value())
        return;
    int default_width = 0;
    int default_height = 0;
    gtk_window_get_default_size(GTK_WINDOW(m_window), &default_width, &default_height);
    m_popup_viewport_size = Gfx::IntSize { width.value_or(-1), height.value_or(-1) };

    // NB: The size of what is around the viewport is known only once the window is laid out, so the window grows by it
    //     then, within the monitor that it is on.
    m_popup_size_tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(m_window), [](GtkWidget* widget, GdkFrameClock*, gpointer data) -> gboolean {
        auto* self = static_cast<BrowserWindow*>(data);
        auto* tab = self->current_tab();
        auto* view = tab && tab->is_loaded() ? tab->view().widget() : nullptr;
        if (!view || gtk_widget_get_width(view) <= 0 || gtk_widget_get_height(view) <= 0)
            return G_SOURCE_CONTINUE;
        auto around_width = gtk_widget_get_width(widget) - gtk_widget_get_width(view);
        auto around_height = gtk_widget_get_height(widget) - gtk_widget_get_height(view);
        auto viewport = *self->m_popup_viewport_size;
        auto width = viewport.width() > 0 ? viewport.width() + around_width : gtk_widget_get_width(widget);
        auto height = viewport.height() > 0 ? viewport.height() + around_height : gtk_widget_get_height(widget);
        if (auto* surface = gtk_native_get_surface(GTK_NATIVE(widget))) {
            if (auto* monitor = gdk_display_get_monitor_at_surface(gdk_surface_get_display(surface), surface)) {
                GdkRectangle geometry;
                gdk_monitor_get_geometry(monitor, &geometry);
                width = min(width, geometry.width);
                height = min(height, geometry.height);
            }
        }
        gtk_window_set_default_size(GTK_WINDOW(widget), width, height);
        self->m_popup_size_tick_id = 0;
        return G_SOURCE_REMOVE;
    },
        this, nullptr);
    // NB: Until then, the window starts at the size of the viewport, which is closer than the size of the last window.
    gtk_window_set_default_size(GTK_WINDOW(m_window), width.value_or(default_width), height.value_or(default_height));
}

Tab& BrowserWindow::new_tab_for_navigation(Web::HTML::PreparedNavigationDescriptor navigation, Web::HTML::ActivateTab activate_tab)
{
    auto& tab = add_tab(make<Tab>(*this, Optional<u64> {}, m_is_private), activate_tab);
    tab.view().load(move(navigation));
    return tab;
}

void BrowserWindow::close_tab(Tab& tab)
{
    // NB: A page that closes the last tab of the last window takes the browser with it, which asks about the downloads
    //     first, as in the Qt frontend. The tab stays if the user keeps them.
    if (adw_tab_view_get_n_pages(m_tab_view) == 1 && Application::the().window_count() == 1 && RemoteDownloads::the().has_active_downloads()) {
        Application::the().confirm_stop_active_downloads([this, tab = tab.make_weak_ptr()](bool may_quit) {
            // NB: The window owns its tabs, so while the tab is there, so is the window.
            if (may_quit && tab)
                close_tab_without_asking(*tab);
        });
        return;
    }
    close_tab_without_asking(tab);
}

void BrowserWindow::close_tab_without_asking(Tab& tab)
{
    // NB: The page let the tab go already, so it is not asked again.
    m_tabs_closing_without_prompt.set(&tab);
    adw_tab_view_close_page(m_tab_view, tab.page());
}

void BrowserWindow::close_tab_without_keeping_it(Tab& tab)
{
    m_tabs_closing_without_keeping.set(&tab);
    close_tab_without_asking(tab);
}

void BrowserWindow::offer_to_restore_tabs(String const& title, Function<void(BrowserWindow&)> on_restore)
{
    m_on_restore_tabs = move(on_restore);
    auto* toast = adw_toast_new_format(BROWSER_NAME " quit unexpectedly. %s", title.to_byte_string().characters());
    adw_toast_set_button_label(toast, "_Restore Tabs");
    adw_toast_set_timeout(toast, 0);
    adw_toast_set_priority(toast, ADW_TOAST_PRIORITY_HIGH);
    g_signal_connect_swapped(toast, "button-clicked", G_CALLBACK(+[](BrowserWindow* self) {
        if (auto on_restore = move(self->m_on_restore_tabs))
            on_restore(*self);
    }),
        this);
    show_toast(toast);
}

void BrowserWindow::page_wants_to_close(AdwTabPage* page)
{
    auto* tab = tab_for_page(page);
    // NB: The last tab of the last window takes the browser with it, which asks every page, and about the downloads.
    if (tab && !m_tabs_closing_without_prompt.contains(tab) && adw_tab_view_get_n_pages(m_tab_view) == 1 && Application::the().window_count() == 1) {
        adw_tab_view_close_page_finish(m_tab_view, page, FALSE);
        Application::the().quit();
        return;
    }
    // NB: A tab that waits to load has no page to ask.
    if (!tab || m_tabs_closing_without_prompt.remove(tab) || !tab->is_loaded()) {
        adw_tab_view_close_page_finish(m_tab_view, page, TRUE);
        return;
    }
    // NB: A page without a beforeunload handler has nothing to ask, and one that is busy, as with a script that does
    //     not end, would never answer. Its tab closes at once, as in Qt.
    if (!tab->view().needs_beforeunload_check()) {
        tab->view().prepare_for_immediate_close();
        adw_tab_view_close_page_finish(m_tab_view, page, TRUE);
        return;
    }

    // NB: A page may ask the user whether to leave it, and the window may be gone by the time the user answers, so the
    //     answer holds on to the tab view and its page.
    auto* tab_view = ADW_TAB_VIEW(g_object_ref(m_tab_view));
    g_object_ref(page);
    tab->view().request_close_preflight([tab_view, page](bool may_close) {
        if (adw_tab_view_get_page_position(tab_view, page) >= 0)
            adw_tab_view_close_page_finish(tab_view, page, may_close);
        g_object_unref(page);
        g_object_unref(tab_view);
    });
}

void BrowserWindow::page_was_detached(AdwTabPage* page)
{
    auto* tab = tab_for_page(page);
    if (!tab)
        return;
    // NB: The page goes once this signal returns, so the tab stops pointing at it while it is still there.
    tab->detach_page();
    m_tabs_closing_without_prompt.remove(tab);
    if (m_find_tab == tab)
        m_find_tab = nullptr;
    if (m_screenshot_session && &m_screenshot_session->tab() == tab)
        end_screenshot_session();
    if (m_fullscreen_tab == tab)
        exit_page_fullscreen(FullscreenExitInitiatedBy::User);
    // The user can reopen a tab that they closed. One that closes with its window goes with the window instead.
    auto keep_for_reopening = m_tabs_closing_without_keeping.remove(tab) ? SessionStore::KeepForReopening::No : SessionStore::KeepForReopening::Yes;
    if (auto tab_id = tab->session_tab_id(); tab_id.has_value()) {
        SessionStore::TabClosed closed {
            .tab_id = *tab_id,
            .closed_at = UnixDateTime::now(),
            .keep_for_reopening = keep_for_reopening,
        };
        if (auto result = session().tab_closed(move(closed)); result.is_error())
            dbgln("Unable to record the closed tab in the session store: {}", result.error());
        tab->clear_session_tab_id();
        // NB: The session store tells of closed tabs only as it writes them out, so the ways to reopen this one are
        //     brought up to date now, as in the Qt frontend. Extensions hear of it outside private windows only.
        if (m_is_private == WebView::IsPrivate::No)
            Application::the().on_recently_closed_entries_changed();
        else
            Application::the().update_reopen_closed_tab_actions();
    }
    // NB: The tab view still runs the signal that removed the tab's widget, so the tab goes once it returns.
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].ptr() == tab) {
            Core::deferred_invoke([tab = m_tabs.take(i)] {});
            break;
        }
    }

    // A window without tabs closes, as GNOME Web's does.
    if (adw_tab_view_get_n_pages(m_tab_view) == 0 && !m_window_is_destroyed)
        gtk_window_destroy(GTK_WINDOW(m_window));
}

Tab* BrowserWindow::current_tab() const
{
    return tab_for_page(adw_tab_view_get_selected_page(m_tab_view));
}

Tab* BrowserWindow::tab_for_page(AdwTabPage* page) const
{
    if (!page)
        return nullptr;
    for (auto& tab : m_tabs) {
        if (tab->page() == page)
            return tab.ptr();
    }
    return nullptr;
}

Tab* BrowserWindow::tab_for_view(RemoteView const& view) const
{
    for (auto& tab : m_tabs) {
        if (tab->loaded_view() == &view)
            return tab.ptr();
    }
    return nullptr;
}

bool BrowserWindow::tab_is_busy(Tab const& tab) const
{
    return m_find_tab == &tab || m_fullscreen_tab == &tab || (m_screenshot_session && &m_screenshot_session->tab() == &tab);
}

void BrowserWindow::activate_tab(Tab& tab)
{
    if (tab.page())
        adw_tab_view_set_selected_page(m_tab_view, tab.page());
}

void BrowserWindow::current_tab_changed()
{
    // A tab that waits to load loads once the user selects it.
    if (auto* tab = current_tab()) {
        tab->ensure_loaded();
        Application::background_tab_loader().did_select_tab(*tab);
    }
    // NB: The find bar searches the tab it was opened in, so another tab starts without it. And the page that filled the
    //     screen leaves it, as its tab is no longer on display.
    hide_find_bar();
    if (m_screenshot_session && &m_screenshot_session->tab() != current_tab())
        end_screenshot_session();
    if (m_fullscreen_tab && m_fullscreen_tab != current_tab())
        exit_page_fullscreen(FullscreenExitInitiatedBy::User);
    for (auto& tab : m_tabs) {
        auto is_current = tab.ptr() == current_tab();
        if (auto* view = tab->loaded_view())
            view->set_current_tab_of_window(is_current);
        tab->did_become_current(is_current);
    }
    if (auto* tab = current_tab(); tab && !m_closing_was_recorded) {
        if (auto tab_id = tab->session_tab_id(); tab_id.has_value())
            session().active_tab_changed(*tab_id);
    }
    update_navigation_controls();
    update_location_entry();
    if (auto* tab = current_tab())
        tab->focus_view();
}

void BrowserWindow::update_tabs_display()
{
    update_navigation_controls();
}

void BrowserWindow::view_state_did_change(Tab& tab)
{
    if (&tab != current_tab())
        return;
    update_navigation_controls();
    update_location_entry();
    update_site_menu_zoom_level();
}

void BrowserWindow::update_navigation_controls()
{
    auto* tab = current_tab();
    set_action_enabled("navigation-back", tab && tab->view().can_navigate_back());
    set_action_enabled("navigation-forward", tab && tab->view().can_navigate_forward());
    set_action_enabled("page-source", tab && tab->view().can_view_source());
    set_action_enabled("save-as", tab && tab->view().url().scheme().is_one_of("http"sv, "https"sv, "file"sv));

    // NB: The one button reloads the page, or stops it loading while it does, as in GNOME Web.
    auto is_loading = tab && tab->view().is_loading();
    m_location->set_loading(is_loading);
    gtk_button_set_icon_name(m_reload_button, is_loading ? "process-stop-symbolic" : "view-refresh-symbolic");
    gtk_widget_set_tooltip_text(GTK_WIDGET(m_reload_button), is_loading ? "Stop" : "Reload");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_reload_button), is_loading ? "win.stop" : "win.reload");

    auto title = tab ? tab->display_title() : ByteString { BROWSER_NAME };
    gtk_window_set_title(GTK_WINDOW(m_window), title.characters());
}

void BrowserWindow::update_bookmark_icon()
{
    auto* tab = current_tab();
    Optional<URL::URL> url;
    if (tab)
        url = tab->view().url();
    // NB: Only a page can be bookmarked, which an empty tab is not.
    if (!url.has_value() || *url == URL::about_blank() || *url == ApplicationCore::settings().new_tab_page_url()) {
        gtk_entry_set_icon_from_icon_name(m_location_entry, GTK_ENTRY_ICON_SECONDARY, nullptr);
        return;
    }
    auto is_bookmarked = ApplicationCore::bookmark_store().is_bookmarked(*url);
    gtk_entry_set_icon_from_icon_name(m_location_entry, GTK_ENTRY_ICON_SECONDARY, is_bookmarked ? "starred-symbolic" : "non-starred-symbolic");
    gtk_entry_set_icon_tooltip_text(m_location_entry, GTK_ENTRY_ICON_SECONDARY, is_bookmarked ? "Edit Bookmark" : "Bookmark This Page");
}

void BrowserWindow::update_location_entry()
{
    update_bookmark_icon();
    if (m_bookmarks_bar) {
        auto* current = current_tab();
        m_bookmarks_bar->set_shows_new_tab_page(current && current->view().url() == ApplicationCore::settings().new_tab_page_url());
    }
    // NB: What the user is typing stays until they are done with it.
    if (m_location->is_editing())
        return;
    auto* tab = current_tab();
    if (!tab) {
        m_location->set_text({});
        return;
    }
    auto const& url = tab->view().displayed_url();
    // The new tab page shows an empty entry, ready for the user to type into.
    auto text = url == ApplicationCore::settings().new_tab_page_url() || url == URL::about_blank() ? ByteString {} : url.to_byte_string();
    m_location->set_text(text);
}

// The browser's own pages open once: the window goes to the tab that shows one already. Otherwise the page takes the
// place of an empty tab, or opens in a tab of its own.
void BrowserWindow::open_internal_page(StringView address)
{
    auto url = URL::Parser::basic_parse(address);
    VERIFY(url.has_value());

    for (auto const& tab : m_tabs) {
        if (tab->url().equals(*url, URL::ExcludeFragment::Yes)) {
            activate_tab(*tab);
            return;
        }
    }

    if (auto* tab = current_tab()) {
        auto const& current_url = tab->view().url();
        if (current_url == ApplicationCore::settings().new_tab_page_url() || current_url == URL::about_blank()) {
            tab->view().load(*url);
            tab->focus_view();
            return;
        }
    }
    new_tab_from_url(*url, Web::HTML::ActivateTab::Yes);
}

void BrowserWindow::navigate_from_location_entry(String input, Optional<URL::URL> url, WebView::OmniboxDestinationKind destination_kind)
{
    if (input.is_empty())
        return;
    auto* tab = current_tab();
    if (!tab)
        tab = &new_tab_from_url(URL::about_blank(), Web::HTML::ActivateTab::Yes);
    auto& view = tab->view();

    view.set_next_history_visit_transition(WebView::HistoryVisitTransition::Omnibox);
    if (destination_kind == WebView::OmniboxDestinationKind::Search) {
        // NB: Without a search engine, a search shows the page that says so.
        if (url.has_value())
            view.load(*url);
        else
            view.load_navigation_error_page(input);
    } else {
        view.load_from_user_input(input, move(url));
    }
    tab->focus_view();
    // NB: An address that another application opens leaves the page where it was, and its address with it.
    update_location_entry();
}

void BrowserWindow::enter_page_fullscreen(Tab& tab)
{
    // NB: Only the tab on display fills the screen. A request from another tab came after the user moved on.
    if (&tab != current_tab()) {
        tab.view().deny_fullscreen_window();
        return;
    }
    // NB: One tab holds the screen at a time.
    if (m_fullscreen_tab && m_fullscreen_tab != &tab)
        exit_page_fullscreen(FullscreenExitInitiatedBy::User);

    auto window_is_fullscreen = gtk_window_is_fullscreen(GTK_WINDOW(m_window));
    if (m_fullscreen_tab != &tab) {
        m_fullscreen_tab = &tab;
        m_window_was_fullscreen_before_page = window_is_fullscreen;
    }

    // The page has the whole screen, without the window's bars.
    hide_find_bar();
    adw_toolbar_view_set_reveal_top_bars(m_toolbar_view, FALSE);
    sync_fullscreen_autohide();
    sync_tab_sidebar();

    // NB: A window that already fills the screen has no change to report, so the page hears at once that it does.
    if (window_is_fullscreen)
        window_fullscreen_state_changed();
    else
        gtk_window_fullscreen(GTK_WINDOW(m_window));
}

void BrowserWindow::exit_page_fullscreen(FullscreenExitInitiatedBy initiated_by, Tab const* requesting_tab)
{
    if (!m_fullscreen_tab || (requesting_tab && requesting_tab != m_fullscreen_tab))
        return;

    // NB: The tab is let go of first, so the window leaving full screen below does not end it a second time.
    auto* tab = exchange(m_fullscreen_tab, nullptr);
    if (initiated_by == FullscreenExitInitiatedBy::User)
        tab->view().exit_fullscreen();
    tab->view().set_is_fullscreen(Web::ViewportIsFullscreen::No);

    if (m_fullscreen_toast)
        adw_toast_dismiss(exchange(m_fullscreen_toast, nullptr));
    adw_toolbar_view_set_reveal_top_bars(m_toolbar_view, TRUE);
    sync_fullscreen_autohide();
    sync_tab_sidebar();
    if (!m_window_was_fullscreen_before_page)
        gtk_window_unfullscreen(GTK_WINDOW(m_window));
}

void BrowserWindow::pointer_lock_changed(Tab& tab)
{
    if (&tab != current_tab())
        return;
    if (m_pointer_lock_toast)
        adw_toast_dismiss(exchange(m_pointer_lock_toast, nullptr));

    auto const& host = tab.view().pointer_lock_host();
    if (!host.has_value())
        return;

    // The user is told which site has control of the pointer, and how to take it back, as the cursor disappears.
    auto title = host->is_empty()
        ? ByteString { "This page has control of your pointer — press Esc to take it back" }
        : ByteString::formatted("{} has control of your pointer — press Esc to take it back", *host);
    m_pointer_lock_toast = adw_toast_new(title.characters());
    adw_toast_set_timeout(m_pointer_lock_toast, 3);
    g_signal_connect_swapped(m_pointer_lock_toast, "dismissed", G_CALLBACK(+[](BrowserWindow* self, AdwToast* toast) {
        if (self->m_pointer_lock_toast == toast)
            self->m_pointer_lock_toast = nullptr;
    }),
        this);
    show_toast(m_pointer_lock_toast);
}

// NB: The sidebar's widths are GNOME Web's: a column of icons, or a list of the tabs.
static constexpr int TAB_SIDEBAR_ICON_WIDTH = 48;
static constexpr int TAB_SIDEBAR_MIN_WIDTH = 180;
static constexpr int TAB_SIDEBAR_MAX_WIDTH = 280;
// In full screen, the overlaid sidebar shows when the pointer comes this close to the start edge.
static constexpr double SHOW_TAB_SIDEBAR_DISTANCE_PX = 5;

void BrowserWindow::build_tab_sidebar(GtkWidget* content)
{
    m_tab_sidebar = GTK_WIDGET(g_object_new(EPHY_TYPE_TAB_SIDEBAR, nullptr));
    g_signal_connect_swapped(m_tab_sidebar, "create-tab", G_CALLBACK(+[](BrowserWindow* self) -> AdwTabPage* {
        auto& tab = self->new_tab_from_url(ApplicationCore::settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes);
        gtk_widget_grab_focus(GTK_WIDGET(self->m_location_entry));
        return tab.page();
    }),
        this);
    g_signal_connect_swapped(m_tab_sidebar, "notify::collapsed", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        self->sync_tab_sidebar_width();
    }),
        this);

    auto* hover_controller = gtk_event_controller_motion_new();
    g_signal_connect_swapped(hover_controller, "enter", G_CALLBACK(+[](BrowserWindow* self, double, double) {
        auto const& settings = ApplicationCore::settings();
        if (!settings.tab_settings().vertical_tabs_expand_on_hover || settings.tab_settings().vertical_tabs_expanded || self->m_tab_sidebar_hover_timeout_id)
            return;
        auto delay = settings.config_variable_as_integer<u32>(WebView::ConfigVariableID::VerticalTabsHoverExpandDelay);
        self->m_tab_sidebar_hover_timeout_id = g_timeout_add_once(delay, +[](gpointer data) {
            auto* self = static_cast<BrowserWindow*>(data);
            self->m_tab_sidebar_hover_timeout_id = 0;
            self->m_tab_sidebar_hover_expanded = true;
            self->sync_tab_sidebar();
        },
            self);
    }),
        this);
    g_signal_connect_swapped(hover_controller, "leave", G_CALLBACK(+[](BrowserWindow* self) {
        if (self->m_tab_sidebar_hover_timeout_id)
            g_source_remove(exchange(self->m_tab_sidebar_hover_timeout_id, 0u));
        if (exchange(self->m_tab_sidebar_hover_expanded, false))
            self->sync_tab_sidebar();
    }),
        this);
    gtk_widget_add_controller(m_tab_sidebar, hover_controller);

    m_tab_split_view = ADW_OVERLAY_SPLIT_VIEW(adw_overlay_split_view_new());
    adw_overlay_split_view_set_show_sidebar(m_tab_split_view, FALSE);
    adw_overlay_split_view_set_enable_show_gesture(m_tab_split_view, FALSE);
    adw_overlay_split_view_set_enable_hide_gesture(m_tab_split_view, FALSE);
    adw_overlay_split_view_set_sidebar_width_fraction(m_tab_split_view, 0.2);
    m_sidebar_location_bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    m_sidebar_location_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(m_sidebar_location_box, 6);
    gtk_widget_set_margin_end(m_sidebar_location_box, 6);
    gtk_widget_set_margin_bottom(m_sidebar_location_box, 6);
    gtk_box_append(GTK_BOX(m_sidebar_location_bar), m_sidebar_location_box);
    // NB: A separator divides the address from the tabs when the whole toolbar is in the sidebar.
    gtk_box_append(GTK_BOX(m_sidebar_location_bar), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_widget_set_visible(m_sidebar_location_bar, FALSE);
    m_sidebar_toolbar_view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    // NB: A sidebar at the end of the window takes the window's buttons there from the page's header bar, as in a split
    //     view of libadwaita, so it has a header bar of its own to show them.
    m_sidebar_header_bar = adw_header_bar_new();
    adw_header_bar_set_show_title(ADW_HEADER_BAR(m_sidebar_header_bar), FALSE);
    gtk_widget_set_visible(m_sidebar_header_bar, FALSE);
    adw_toolbar_view_add_top_bar(m_sidebar_toolbar_view, m_sidebar_header_bar);
    adw_toolbar_view_add_top_bar(m_sidebar_toolbar_view, m_sidebar_location_bar);
    adw_toolbar_view_set_content(m_sidebar_toolbar_view, m_tab_sidebar);
    // NB: The foot of the sidebar holds the tabs closed last and the bookmarks as menus, the bookmarks as the Qt frontend
    //     has them with everything in the sidebar, and at its other end the overview of the open tabs.
    m_sidebar_bottom_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(m_sidebar_bottom_bar, "toolbar");
    m_sidebar_closed_tabs_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(m_sidebar_closed_tabs_button), "document-open-recent-symbolic");
    gtk_widget_set_tooltip_text(m_sidebar_closed_tabs_button, "Recently Closed Tabs");
    gtk_menu_button_set_direction(GTK_MENU_BUTTON(m_sidebar_closed_tabs_button), GTK_ARROW_UP);
    gtk_widget_set_sensitive(m_sidebar_closed_tabs_button, FALSE);
    gtk_box_append(GTK_BOX(m_sidebar_bottom_bar), m_sidebar_closed_tabs_button);
    auto* bookmarks_button = gtk_menu_button_new();
    m_sidebar_bookmarks_button = bookmarks_button;
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(bookmarks_button), "user-bookmarks-symbolic");
    gtk_widget_set_tooltip_text(bookmarks_button, "Bookmarks");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(bookmarks_button), m_bookmarks_bar->menu());
    gtk_menu_button_set_direction(GTK_MENU_BUTTON(bookmarks_button), GTK_ARROW_UP);
    gtk_box_append(GTK_BOX(m_sidebar_bottom_bar), bookmarks_button);
    auto* footer_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(footer_spacer, TRUE);
    gtk_widget_set_vexpand(footer_spacer, TRUE);
    gtk_box_append(GTK_BOX(m_sidebar_bottom_bar), footer_spacer);
    m_sidebar_overview_button = gtk_button_new_from_icon_name("view-grid-symbolic");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(m_sidebar_overview_button), "win.tab-overview");
    gtk_widget_set_tooltip_text(m_sidebar_overview_button, "View Open Tabs");
    gtk_box_append(GTK_BOX(m_sidebar_bottom_bar), m_sidebar_overview_button);
    gtk_widget_set_visible(m_sidebar_bottom_bar, FALSE);
    adw_toolbar_view_add_bottom_bar(m_sidebar_toolbar_view, m_sidebar_bottom_bar);
    adw_overlay_split_view_set_sidebar(m_tab_split_view, GTK_WIDGET(m_sidebar_toolbar_view));
    adw_overlay_split_view_set_content(m_tab_split_view, content);
    sync_tab_sidebar_width();

    // NB: The sidebar shows once there is more than one tab, as the tab bar does.
    for (auto const* property : { "notify::n-pages", "notify::n-pinned-pages", "notify::is-transferring-page" }) {
        g_signal_connect_swapped(m_tab_view, property, G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
            self->sync_tab_sidebar();
        }),
            this);
    }
    // Once a tab is picked, the overlaid sidebar gets out of the way.
    g_signal_connect_swapped(m_tab_view, "notify::selected-page", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        if (self->m_tab_sidebar_overlaid)
            adw_overlay_split_view_set_show_sidebar(self->m_tab_split_view, FALSE);
    }),
        this);
    g_signal_connect_swapped(m_window, "notify::fullscreened", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        self->sync_tab_sidebar();
    }),
        this);

    // NB: In full screen the sidebar overlays the page, and shows when the pointer reaches the start edge, until the
    //     pointer leaves it. Shown otherwise, with F9 or the sidebar button, it stays.
    auto* edge_controller = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(edge_controller, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(edge_controller, "motion", G_CALLBACK(+[](BrowserWindow* self, double x, double) {
        auto* split_view = self->m_tab_split_view;
        if (!adw_overlay_split_view_get_show_sidebar(split_view))
            self->m_tab_sidebar_revealed_at_edge = false;
        if (!gtk_window_is_fullscreen(GTK_WINDOW(self->m_window)) || !self->m_tab_sidebar_shown || !self->m_tab_sidebar_overlaid)
            return;

        // NB: The edge is the one the sidebar is on, which the text direction and the user's choice of side tell.
        auto distance = x;
        auto at_end = adw_overlay_split_view_get_sidebar_position(split_view) == GTK_PACK_END;
        if (at_end != (gtk_widget_get_direction(GTK_WIDGET(self->m_window)) == GTK_TEXT_DIR_RTL))
            distance = gtk_widget_get_width(GTK_WIDGET(split_view)) - x;

        if (distance <= SHOW_TAB_SIDEBAR_DISTANCE_PX && !adw_overlay_split_view_get_show_sidebar(split_view)) {
            adw_overlay_split_view_set_show_sidebar(split_view, TRUE);
            self->m_tab_sidebar_revealed_at_edge = true;
        } else if (self->m_tab_sidebar_revealed_at_edge && distance > gtk_widget_get_width(self->m_tab_sidebar)) {
            adw_overlay_split_view_set_show_sidebar(split_view, FALSE);
            self->m_tab_sidebar_revealed_at_edge = false;
        }
    }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(m_tab_split_view), edge_controller);
}

void BrowserWindow::sync_tab_sidebar()
{
    // Not built yet.
    if (!m_tab_split_view || !m_tab_layout_action)
        return;

    auto const& settings = ApplicationCore::settings().tab_settings();
    bool vertical = settings.vertical_tabs_enabled;
    bool icons_only = !settings.vertical_tabs_expanded;
    if (!icons_only || !settings.vertical_tabs_expand_on_hover)
        m_tab_sidebar_hover_expanded = false;

    auto const* layout = !vertical ? "top" : settings.everything_in_sidebar ? "sidebar"
                                                                            : "side";
    g_simple_action_set_state(m_tab_layout_action, g_variant_new_string(layout));
    g_simple_action_set_state(m_collapse_tab_sidebar_action, g_variant_new_boolean(icons_only));
    auto shows_icons_only = icons_only && !m_tab_sidebar_hover_expanded;
    if (ephy_tab_sidebar_get_collapsed(EPHY_TAB_SIDEBAR(m_tab_sidebar)) != shows_icons_only)
        ephy_tab_sidebar_set_collapsed(EPHY_TAB_SIDEBAR(m_tab_sidebar), shows_icons_only);
    // NB: The sidebar goes on the side that the user chose.
    adw_overlay_split_view_set_sidebar_position(m_tab_split_view,
        settings.vertical_tabs_position == WebView::VerticalTabsPosition::Right ? GTK_PACK_END : GTK_PACK_START);
    gtk_button_set_icon_name(GTK_BUTTON(m_collapse_sidebar_button), icons_only ? "sidebar-show-symbolic" : "ephy-sidebar-hide-symbolic");
    gtk_widget_set_tooltip_text(m_collapse_sidebar_button, icons_only ? "Expand Sidebar" : "Collapse Sidebar");

    // NB: A page that fills the screen has no tabs beside it. The sidebar shows once there is more than one tab, as the
    //     tab bar does.
    bool show_tabs = !m_fullscreen_tab;
    bool needed = settings.everything_in_sidebar
        || adw_tab_view_get_n_pages(m_tab_view) > 1
        || adw_tab_view_get_n_pinned_pages(m_tab_view) > 0
        || adw_tab_view_get_is_transferring_page(m_tab_view);
    bool shown = vertical && show_tabs && needed;
    bool overlaid = gtk_window_is_fullscreen(GTK_WINDOW(m_window));

    gtk_widget_set_visible(GTK_WIDGET(m_tab_bar), !vertical && !m_is_narrow);
    // Only track the pages while vertical tabs are on, and keep them while the sidebar hides.
    ephy_tab_sidebar_set_view(EPHY_TAB_SIDEBAR(m_tab_sidebar), vertical ? m_tab_view : nullptr);

    // NB: An unused sidebar is pinned, so that it stays hidden.
    adw_overlay_split_view_set_pin_sidebar(m_tab_split_view, !shown);
    adw_overlay_split_view_set_collapsed(m_tab_split_view, overlaid);
    adw_overlay_split_view_set_enable_show_gesture(m_tab_split_view, shown && overlaid);
    adw_overlay_split_view_set_enable_hide_gesture(m_tab_split_view, shown && overlaid);

    if (shown != m_tab_sidebar_shown || overlaid != m_tab_sidebar_overlaid) {
        // NB: The split view only shows the sidebar once it has laid it out, so this waits for the frame where it has.
        if (gtk_widget_get_mapped(GTK_WIDGET(m_tab_split_view)) && adw_swipeable_get_distance(ADW_SWIPEABLE(m_tab_split_view)) == 0) {
            if (!m_tab_sidebar_sync_tick_id) {
                m_tab_sidebar_sync_tick_id = gtk_widget_add_tick_callback(
                    GTK_WIDGET(m_tab_split_view), +[](GtkWidget* widget, GdkFrameClock*, gpointer user_data) -> gboolean {
                        if (adw_swipeable_get_distance(ADW_SWIPEABLE(widget)) == 0)
                            return G_SOURCE_CONTINUE;
                        auto* self = static_cast<BrowserWindow*>(user_data);
                        self->m_tab_sidebar_sync_tick_id = 0;
                        self->sync_tab_sidebar();
                        return G_SOURCE_REMOVE;
                    },
                    this, nullptr);
            }
            return;
        }
        adw_overlay_split_view_set_show_sidebar(m_tab_split_view, shown && !overlaid);
    }

    m_tab_sidebar_shown = shown;
    m_tab_sidebar_overlaid = overlaid;
    // NB: The settings may leave out the button that collapses the sidebar, which F9 and the menu still do.
    gtk_widget_set_visible(m_collapse_sidebar_button, shown && ApplicationCore::settings().appearance().show_sidebar_button);
    // NB: A sidebar of icons leaves the header bar across the top of the window, as in the Qt frontend.
    auto toolbar_in_sidebar = shown && !overlaid && settings.everything_in_sidebar && !icons_only;
    set_toolbar_in_sidebar(toolbar_in_sidebar);
    auto sidebar_at_end = adw_overlay_split_view_get_sidebar_position(m_tab_split_view) == GTK_PACK_END;
    gtk_widget_set_visible(m_sidebar_header_bar, shown && !overlaid && !toolbar_in_sidebar && sidebar_at_end);
    // NB: The foot of the sidebar is there whenever the sidebar is, and has the overview of the tabs in place of the
    //     header bar's button. A sidebar of icons stacks its buttons.
    gtk_widget_set_visible(m_sidebar_bottom_bar, shown);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(m_sidebar_bottom_bar), shows_icons_only ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    auto show_all_tabs_button = ApplicationCore::settings().appearance().show_all_tabs_button;
    gtk_widget_set_visible(m_sidebar_overview_button, show_all_tabs_button);
    gtk_widget_set_visible(m_tab_overview_button, show_all_tabs_button && !shown);
    // NB: The sidebar has its own button for a new tab.
    gtk_widget_set_visible(m_new_tab_button, !shown);
}

void BrowserWindow::set_toolbar_in_sidebar(bool in_sidebar)
{
    auto sidebar_at_end = adw_overlay_split_view_get_sidebar_position(m_tab_split_view) == GTK_PACK_END;
    gtk_widget_set_visible(m_sidebar_start_controls, in_sidebar && sidebar_at_end);
    gtk_widget_set_visible(m_sidebar_end_controls, in_sidebar && !sidebar_at_end);
    if (in_sidebar == m_toolbar_is_in_sidebar)
        return;
    // NB: The header bar only goes to the bottom of a narrow window while it is above the page.
    if (in_sidebar)
        move_header_bar_to_bottom(false);
    m_toolbar_is_in_sidebar = in_sidebar;

    gtk_widget_set_visible(m_bookmarks_bar->widget(), !in_sidebar);

    g_object_ref(m_header_bar);
    g_object_ref(m_sidebar_location_bar);
    g_object_ref(m_location_clamp);
    g_object_ref(m_tab_bar);
    g_object_ref(m_find_bar);

    if (in_sidebar) {
        adw_toolbar_view_remove(m_toolbar_view, m_header_bar);
        adw_header_bar_set_title_widget(ADW_HEADER_BAR(m_header_bar), nullptr);
        adw_header_bar_set_show_title(ADW_HEADER_BAR(m_header_bar), FALSE);
        // NB: The sidebar's top bars are the header bar and then the address, in that order.
        adw_toolbar_view_remove(m_sidebar_toolbar_view, m_sidebar_location_bar);
        adw_toolbar_view_add_top_bar(m_sidebar_toolbar_view, m_header_bar);
        adw_toolbar_view_add_top_bar(m_sidebar_toolbar_view, m_sidebar_location_bar);
        gtk_box_append(GTK_BOX(m_sidebar_location_box), m_location_clamp);
        gtk_widget_set_visible(m_sidebar_location_bar, TRUE);
    } else {
        adw_toolbar_view_remove(m_sidebar_toolbar_view, m_header_bar);
        gtk_box_remove(GTK_BOX(m_sidebar_location_box), m_location_clamp);
        gtk_widget_set_visible(m_sidebar_location_bar, FALSE);
        adw_header_bar_set_title_widget(ADW_HEADER_BAR(m_header_bar), m_location_clamp);
        adw_header_bar_set_show_title(ADW_HEADER_BAR(m_header_bar), TRUE);
        // NB: The header bar comes first among the page's top bars, before the tab bar and the find bar.
        adw_toolbar_view_remove(m_toolbar_view, GTK_WIDGET(m_tab_bar));
        adw_toolbar_view_remove(m_toolbar_view, m_bookmarks_bar->widget());
        adw_toolbar_view_remove(m_toolbar_view, GTK_WIDGET(m_find_bar));
        adw_toolbar_view_add_top_bar(m_toolbar_view, m_header_bar);
        adw_toolbar_view_add_top_bar(m_toolbar_view, GTK_WIDGET(m_tab_bar));
        adw_toolbar_view_add_top_bar(m_toolbar_view, m_bookmarks_bar->widget());
        adw_toolbar_view_add_top_bar(m_toolbar_view, GTK_WIDGET(m_find_bar));
    }

    g_object_unref(m_find_bar);
    g_object_unref(m_tab_bar);
    g_object_unref(m_location_clamp);
    g_object_unref(m_sidebar_location_bar);
    g_object_unref(m_header_bar);
    if (!in_sidebar && m_is_narrow)
        move_header_bar_to_bottom(true);

    // NB: The bars fade in where they now are, rather than jump there, as the Qt frontend's toolbar does.
    for (auto* widget : { m_header_bar, m_sidebar_location_bar, m_sidebar_bottom_bar })
        fade_in(widget);
}

void BrowserWindow::fade_in(GtkWidget* widget)
{
    auto* target = adw_property_animation_target_new(G_OBJECT(widget), "opacity");
    auto* animation = adw_timed_animation_new(widget, 0, 1, toolbar_fade_duration_ms, target);
    adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(animation), ADW_EASE_OUT_CUBIC);
    // NB: The animation keeps itself alive while it plays, and stops with the widget.
    g_signal_connect(animation, "done", G_CALLBACK(+[](AdwAnimation* animation) { g_object_unref(animation); }), nullptr);
    adw_animation_play(animation);
}

// NB: A narrow window, such as on a phone, is GNOME Web's: the header bar goes to the bottom, with only the address and
//     the menu, and a bar under it has the buttons to go back and forth and to see the tabs.
void BrowserWindow::build_narrow_mode()
{
    m_narrow_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(m_narrow_bar), TRUE);
    gtk_widget_add_css_class(m_narrow_bar, "toolbar");
    auto add_button = [&](GtkWidget* button, char const* tooltip, char const* action) {
        gtk_widget_set_tooltip_text(button, tooltip);
        gtk_actionable_set_action_name(GTK_ACTIONABLE(button), action);
        gtk_widget_add_css_class(button, "toolbar-button");
        gtk_box_append(GTK_BOX(m_narrow_bar), button);
    };
    auto* narrow_back_button = gtk_button_new_from_icon_name("go-previous-symbolic");
    attach_history_menu(*this, narrow_back_button, -1);
    add_button(narrow_back_button, "Back", "win.navigation-back");
    auto* narrow_forward_button = gtk_button_new_from_icon_name("go-next-symbolic");
    attach_history_menu(*this, narrow_forward_button, 1);
    add_button(narrow_forward_button, "Forward", "win.navigation-forward");
    auto* tab_button = adw_tab_button_new();
    adw_tab_button_set_view(ADW_TAB_BUTTON(tab_button), m_tab_view);
    add_button(tab_button, "View Open Tabs", "win.tab-overview");
    add_button(gtk_button_new_from_icon_name("user-bookmarks-symbolic"), "Bookmarks", "win.bookmarks");
    g_object_ref_sink(m_narrow_bar);
    gtk_widget_set_visible(m_narrow_bar, FALSE);

    auto* breakpoint = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 600sp"));
    g_signal_connect_swapped(breakpoint, "apply", G_CALLBACK(+[](BrowserWindow* self) { self->set_narrow(true); }), this);
    g_signal_connect_swapped(breakpoint, "unapply", G_CALLBACK(+[](BrowserWindow* self) { self->set_narrow(false); }), this);
    adw_application_window_add_breakpoint(m_window, breakpoint);
}

void BrowserWindow::set_narrow(bool narrow)
{
    if (narrow == m_is_narrow)
        return;
    m_is_narrow = narrow;

    gtk_widget_set_visible(m_wide_start_box, !narrow);
    gtk_widget_set_visible(m_wide_end_box, !narrow);
    sync_tab_sidebar();
    adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(m_header_bar), !narrow);
    if (narrow)
        gtk_widget_add_css_class(GTK_WIDGET(m_window), "narrow");
    else
        gtk_widget_remove_css_class(GTK_WIDGET(m_window), "narrow");
    move_header_bar_to_bottom(narrow);
}

void BrowserWindow::move_header_bar_to_bottom(bool bottom)
{
    if (m_toolbar_is_in_sidebar || bottom == m_header_bar_is_at_bottom)
        return;
    m_header_bar_is_at_bottom = bottom;

    g_object_ref(m_header_bar);
    g_object_ref(m_tab_bar);
    g_object_ref(m_find_bar);
    adw_toolbar_view_remove(m_toolbar_view, m_header_bar);
    if (bottom) {
        adw_toolbar_view_add_bottom_bar(m_toolbar_view, m_header_bar);
        adw_toolbar_view_add_bottom_bar(m_toolbar_view, m_narrow_bar);
        gtk_widget_set_visible(m_narrow_bar, TRUE);
    } else {
        adw_toolbar_view_remove(m_toolbar_view, m_narrow_bar);
        gtk_widget_set_visible(m_narrow_bar, FALSE);
        // NB: The header bar comes first among the page's top bars, before the tab bar and the find bar.
        adw_toolbar_view_remove(m_toolbar_view, GTK_WIDGET(m_tab_bar));
        adw_toolbar_view_remove(m_toolbar_view, m_bookmarks_bar->widget());
        adw_toolbar_view_remove(m_toolbar_view, GTK_WIDGET(m_find_bar));
        adw_toolbar_view_add_top_bar(m_toolbar_view, m_header_bar);
        adw_toolbar_view_add_top_bar(m_toolbar_view, GTK_WIDGET(m_tab_bar));
        adw_toolbar_view_add_top_bar(m_toolbar_view, m_bookmarks_bar->widget());
        adw_toolbar_view_add_top_bar(m_toolbar_view, GTK_WIDGET(m_find_bar));
    }
    g_object_unref(m_find_bar);
    g_object_unref(m_tab_bar);
    g_object_unref(m_header_bar);
}

static void set_sidebar_width_range(AdwOverlaySplitView* split_view, double min_width, double max_width)
{
    // NB: The maximum goes first when the sidebar grows, and the minimum first when it shrinks, so neither ever passes
    //     the other.
    if (max_width >= adw_overlay_split_view_get_max_sidebar_width(split_view)) {
        adw_overlay_split_view_set_max_sidebar_width(split_view, max_width);
        adw_overlay_split_view_set_min_sidebar_width(split_view, min_width);
    } else {
        adw_overlay_split_view_set_min_sidebar_width(split_view, min_width);
        adw_overlay_split_view_set_max_sidebar_width(split_view, max_width);
    }
}

void BrowserWindow::sync_tab_sidebar_width()
{
    // NB: The split view keeps the sidebar between these widths.
    auto icons_only = ephy_tab_sidebar_get_collapsed(EPHY_TAB_SIDEBAR(m_tab_sidebar));
    double min_width = icons_only ? TAB_SIDEBAR_ICON_WIDTH : TAB_SIDEBAR_MIN_WIDTH;
    double max_width = icons_only ? TAB_SIDEBAR_ICON_WIDTH : TAB_SIDEBAR_MAX_WIDTH;

    if (m_tab_sidebar_width_animation) {
        adw_animation_skip(m_tab_sidebar_width_animation);
        g_clear_object(&m_tab_sidebar_width_animation);
    }

    // NB: The sidebar grows and shrinks over the time that the settings give, as in the Qt frontend.
    auto duration = ApplicationCore::settings().config_variable_as_integer<u32>(WebView::ConfigVariableID::VerticalTabsHoverExpandAnimationDuration);
    auto current_width = static_cast<double>(gtk_widget_get_width(GTK_WIDGET(m_sidebar_toolbar_view)));
    auto target_width = icons_only ? max_width : min_width;
    if (duration == 0 || current_width <= 0 || current_width == target_width || !m_tab_sidebar_shown) {
        set_sidebar_width_range(m_tab_split_view, min_width, max_width);
        return;
    }

    auto* target = adw_callback_animation_target_new(+[](double width, gpointer data) {
        auto* split_view = static_cast<AdwOverlaySplitView*>(data);
        set_sidebar_width_range(split_view, width, width);
    },
        m_tab_split_view, nullptr);
    m_tab_sidebar_width_animation = adw_timed_animation_new(GTK_WIDGET(m_tab_split_view), current_width, target_width, duration, target);
    adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(m_tab_sidebar_width_animation), ADW_EASE_OUT_CUBIC);
    m_tab_sidebar_final_min_width = min_width;
    m_tab_sidebar_final_max_width = max_width;
    g_signal_connect_swapped(m_tab_sidebar_width_animation, "done", G_CALLBACK(+[](BrowserWindow* self) {
        set_sidebar_width_range(self->m_tab_split_view, self->m_tab_sidebar_final_min_width, self->m_tab_sidebar_final_max_width);
    }),
        this);
    adw_animation_play(m_tab_sidebar_width_animation);
}

// The overlaid sidebar comes and goes with F9, as GNOME Web's does.
void BrowserWindow::toggle_tab_sidebar()
{
    if (!m_tab_sidebar_shown || !m_tab_sidebar_overlaid)
        return;
    adw_overlay_split_view_set_show_sidebar(m_tab_split_view, !adw_overlay_split_view_get_show_sidebar(m_tab_split_view));
    m_tab_sidebar_revealed_at_edge = false;
}

// NB: In a window that fills the screen, the bars hide while the pointer is away from them, and come back when it reaches
//     the top edge, as GNOME Web's EphyFullscreenBox does.
static constexpr unsigned fullscreen_hide_delay_ms = 300;
static constexpr double show_header_bar_distance = 5;

void BrowserWindow::sync_fullscreen_autohide()
{
    g_clear_handle_id(&m_fullscreen_hide_timeout, g_source_remove);
    m_fullscreen_autohide = gtk_window_is_fullscreen(GTK_WINDOW(m_window)) && !m_fullscreen_tab;
    if (!m_fullscreen_autohide) {
        if (!m_fullscreen_tab)
            adw_toolbar_view_set_reveal_top_bars(m_toolbar_view, TRUE);
        return;
    }
    m_fullscreen_hide_timeout = g_timeout_add_once(fullscreen_hide_delay_ms, [](gpointer data) {
        auto* self = static_cast<BrowserWindow*>(data);
        self->m_fullscreen_hide_timeout = 0;
        self->hide_fullscreen_bars();
    },
        this);
}

void BrowserWindow::hide_fullscreen_bars()
{
    g_clear_handle_id(&m_fullscreen_hide_timeout, g_source_remove);
    if (!m_fullscreen_autohide)
        return;
    // NB: The bars stay while the user is in them, for example typing an address.
    auto* focus = gtk_root_get_focus(GTK_ROOT(m_window));
    if (focus && m_header_bar && (focus == m_header_bar || gtk_widget_is_ancestor(focus, m_header_bar)))
        return;
    adw_toolbar_view_set_reveal_top_bars(m_toolbar_view, FALSE);
}

void BrowserWindow::fullscreen_pointer_moved(double y)
{
    if (!m_fullscreen_autohide)
        return;
    auto titlebar_area_height = max(static_cast<double>(adw_toolbar_view_get_top_bar_height(m_toolbar_view)), show_header_bar_distance);
    if (y <= titlebar_area_height) {
        g_clear_handle_id(&m_fullscreen_hide_timeout, g_source_remove);
        adw_toolbar_view_set_reveal_top_bars(m_toolbar_view, TRUE);
        return;
    }
    hide_fullscreen_bars();
}

void BrowserWindow::window_fullscreen_state_changed()
{
    sync_fullscreen_autohide();
    if (!m_fullscreen_tab)
        return;

    if (!gtk_window_is_fullscreen(GTK_WINDOW(m_window))) {
        // The user, or the desktop, took the window out of full screen, which ends the page's.
        m_window_was_fullscreen_before_page = false;
        exit_page_fullscreen(FullscreenExitInitiatedBy::User);
        return;
    }

    m_fullscreen_tab->view().set_is_fullscreen(Web::ViewportIsFullscreen::Yes);

    // The user is told how to leave, and which site took the screen, as GNOME Web does.
    auto url = m_fullscreen_tab->view().url();
    auto host = url.serialized_host();
    auto title = !host.is_empty()
        ? ByteString::formatted("{} is now fullscreen — press Esc to exit", host)
        : ByteString { "Press Esc to exit fullscreen" };
    if (m_fullscreen_toast)
        adw_toast_dismiss(m_fullscreen_toast);
    m_fullscreen_toast = adw_toast_new(title.characters());
    adw_toast_set_timeout(m_fullscreen_toast, 3);
    g_signal_connect_swapped(m_fullscreen_toast, "dismissed", G_CALLBACK(+[](BrowserWindow* self, AdwToast* toast) {
        if (self->m_fullscreen_toast == toast)
            self->m_fullscreen_toast = nullptr;
    }),
        this);
    show_toast(m_fullscreen_toast);
}

void BrowserWindow::build_find_bar(GtkWidget* toolbar_view)
{
    m_find_entry = GTK_SEARCH_ENTRY(gtk_search_entry_new());
    gtk_search_entry_set_placeholder_text(m_find_entry, "Find in Page");
    gtk_widget_set_hexpand(GTK_WIDGET(m_find_entry), TRUE);
    // NB: The page searches as the user types, which it does at once, as GNOME Web's find bar does.
    gtk_search_entry_set_search_delay(m_find_entry, 0);

    m_find_result_label = GTK_LABEL(gtk_label_new(nullptr));
    gtk_widget_add_css_class(GTK_WIDGET(m_find_result_label), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(m_find_result_label), "numeric");

    auto* previous_button = gtk_button_new_from_icon_name("go-up-symbolic");
    gtk_widget_set_tooltip_text(previous_button, "Previous Result");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(previous_button), "win.find-previous");
    auto* next_button = gtk_button_new_from_icon_name("go-down-symbolic");
    gtk_widget_set_tooltip_text(next_button, "Next Result");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(next_button), "win.find-next");

    auto* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(buttons, "linked");
    gtk_box_append(GTK_BOX(buttons), previous_button);
    gtk_box_append(GTK_BOX(buttons), next_button);

    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(row), GTK_WIDGET(m_find_entry));
    gtk_box_append(GTK_BOX(row), GTK_WIDGET(m_find_result_label));
    gtk_box_append(GTK_BOX(row), buttons);

    auto* clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 400);
    adw_clamp_set_child(ADW_CLAMP(clamp), row);

    m_find_bar = GTK_SEARCH_BAR(gtk_search_bar_new());
    gtk_search_bar_set_child(m_find_bar, clamp);
    gtk_search_bar_set_show_close_button(m_find_bar, TRUE);
    gtk_search_bar_connect_entry(m_find_bar, GTK_EDITABLE(m_find_entry));
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), GTK_WIDGET(m_find_bar));

    g_signal_connect_swapped(m_find_entry, "search-changed", G_CALLBACK(+[](BrowserWindow* self) {
        self->find_query_changed();
    }),
        this);
    g_signal_connect_swapped(m_find_entry, "activate", G_CALLBACK(+[](BrowserWindow* self) {
        if (auto* tab = self->current_tab())
            tab->view().find_in_page_next_match();
    }),
        this);
    g_signal_connect_swapped(m_find_entry, "next-match", G_CALLBACK(+[](BrowserWindow* self) {
        if (auto* tab = self->current_tab())
            tab->view().find_in_page_next_match();
    }),
        this);
    g_signal_connect_swapped(m_find_entry, "previous-match", G_CALLBACK(+[](BrowserWindow* self) {
        if (auto* tab = self->current_tab())
            tab->view().find_in_page_previous_match();
    }),
        this);
    // NB: Escape, or the close button, ends the search, which takes the highlights off the page.
    g_signal_connect_swapped(m_find_bar, "notify::search-mode-enabled", G_CALLBACK(+[](BrowserWindow* self, GParamSpec*) {
        if (gtk_search_bar_get_search_mode(self->m_find_bar))
            return;
        if (auto* tab = exchange(self->m_find_tab, nullptr)) {
            tab->view().find_in_page_end();
            tab->clear_find_result();
            if (tab == self->current_tab())
                tab->focus_view();
        }
        self->update_find_result_label();
    }),
        this);
}

void BrowserWindow::show_find_bar()
{
    gtk_search_bar_set_search_mode(m_find_bar, TRUE);
    gtk_widget_grab_focus(GTK_WIDGET(m_find_entry));
    // NB: A search that is still there when the bar comes back is selected, so that typing replaces it.
    gtk_editable_select_region(GTK_EDITABLE(m_find_entry), 0, -1);
}

void BrowserWindow::hide_find_bar()
{
    if (m_find_bar && gtk_search_bar_get_search_mode(m_find_bar))
        gtk_search_bar_set_search_mode(m_find_bar, FALSE);
}

void BrowserWindow::find_query_changed()
{
    auto* tab = current_tab();
    if (!tab)
        return;
    auto const* text = gtk_editable_get_text(GTK_EDITABLE(m_find_entry));
    StringView query { text, strlen(text) };
    if (query.is_empty()) {
        tab->view().find_in_page_end();
        tab->clear_find_result();
        update_find_result_label();
        return;
    }
    m_find_tab = tab;
    tab->view().find_in_page(Utf16String::from_utf8(query));
}

void BrowserWindow::find_in_page_result_changed(Tab& tab)
{
    if (&tab == current_tab())
        update_find_result_label();
}

void BrowserWindow::update_find_result_label()
{
    auto* tab = current_tab();
    auto const& result = tab ? tab->find_result() : Optional<Tab::FindResult> {};
    if (!result.has_value() || !result->total_match_count.has_value()) {
        gtk_label_set_text(m_find_result_label, "");
        gtk_widget_remove_css_class(GTK_WIDGET(m_find_entry), "error");
        return;
    }
    auto total = *result->total_match_count;
    // Without a match, the entry turns red, as GNOME's search entries do.
    if (total == 0) {
        gtk_label_set_text(m_find_result_label, "No Results");
        gtk_widget_add_css_class(GTK_WIDGET(m_find_entry), "error");
        return;
    }
    gtk_widget_remove_css_class(GTK_WIDGET(m_find_entry), "error");
    auto text = ByteString::formatted("{} of {}", result->current_match_index + 1, total);
    gtk_label_set_text(m_find_result_label, text.characters());
}

void BrowserWindow::build_extensions_button()
{
    m_extensions_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(m_extensions_list), GTK_SELECTION_NONE);
    g_signal_connect_swapped(m_extensions_list, "row-activated", G_CALLBACK(+[](BrowserWindow* self, GtkListBoxRow* row) {
        auto const* extension_id = static_cast<char const*>(g_object_get_data(G_OBJECT(row), "extension-id"));
        auto* tab = self->current_tab();
        if (!extension_id || !tab)
            return;
        gtk_menu_button_popdown(GTK_MENU_BUTTON(self->m_extensions_button));
        // NB: The Hub then opens the extension's popup, if it has one, which comes back to show_extension_popup().
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_extension_action_clicked(tab->view().view_id(), MUST(String::from_utf8(StringView { extension_id, strlen(extension_id) })), false);
    }),
        this);

    m_extensions_list_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    auto* list_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(list_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(list_scroller), 360);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(list_scroller), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(list_scroller), m_extensions_list);
    gtk_box_append(GTK_BOX(m_extensions_list_page), list_scroller);

    // NB: The page that manages extensions is one entry below the list, as in GNOME Web's password popover.
    m_extensions_separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_append(GTK_BOX(m_extensions_list_page), m_extensions_separator);
    auto* manage_button = gtk_button_new();
    gtk_widget_add_css_class(manage_button, "flat");
    auto* manage_label = gtk_label_new_with_mnemonic("_Manage Extensions");
    gtk_label_set_xalign(GTK_LABEL(manage_label), 0);
    gtk_button_set_child(GTK_BUTTON(manage_button), manage_label);
    g_signal_connect_swapped(manage_button, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        gtk_menu_button_popdown(GTK_MENU_BUTTON(self->m_extensions_button));
        self->open_internal_page("about:extensions"sv);
    }),
        this);
    gtk_box_append(GTK_BOX(m_extensions_list_page), manage_button);

    // NB: As in GNOME Web, the popup of an extension takes the place of the list, with a way back to it.
    auto* back_button = gtk_button_new_from_icon_name("go-previous-symbolic");
    gtk_widget_set_tooltip_text(back_button, "Back");
    gtk_widget_set_margin_end(back_button, 6);
    gtk_widget_add_css_class(back_button, "flat");
    g_signal_connect_swapped(back_button, "clicked", G_CALLBACK(+[](BrowserWindow* self) {
        self->dismiss_extension_popup();
    }),
        this);
    m_extension_popup_label = gtk_label_new(nullptr);
    gtk_widget_set_hexpand(m_extension_popup_label, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(m_extension_popup_label), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(m_extension_popup_label, "heading");
    auto* popup_header = gtk_center_box_new();
    gtk_center_box_set_start_widget(GTK_CENTER_BOX(popup_header), back_button);
    gtk_center_box_set_center_widget(GTK_CENTER_BOX(popup_header), m_extension_popup_label);
    m_extension_popup_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(m_extension_popup_page), popup_header);
    // NB: The page of a popup may take a few seconds to be ready to be seen, which a spinner shows in its place.
    m_extension_popup_spinner = adw_spinner_new();
    gtk_widget_set_visible(m_extension_popup_spinner, FALSE);
    gtk_box_append(GTK_BOX(m_extension_popup_page), m_extension_popup_spinner);

    m_extensions_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(m_extensions_stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
    gtk_stack_set_interpolate_size(GTK_STACK(m_extensions_stack), TRUE);
    gtk_stack_set_vhomogeneous(GTK_STACK(m_extensions_stack), FALSE);
    gtk_stack_set_hhomogeneous(GTK_STACK(m_extensions_stack), FALSE);
    gtk_stack_add_child(GTK_STACK(m_extensions_stack), m_extensions_list_page);
    gtk_stack_add_child(GTK_STACK(m_extensions_stack), m_extension_popup_page);

    auto* popover = gtk_popover_new();
    gtk_widget_set_size_request(popover, 250, -1);
    gtk_widget_add_css_class(popover, "menu");
    gtk_popover_set_child(GTK_POPOVER(popover), m_extensions_stack);
    g_signal_connect_swapped(popover, "show", G_CALLBACK(+[](BrowserWindow* self) {
        if (gtk_stack_get_visible_child(GTK_STACK(self->m_extensions_stack)) == self->m_extensions_list_page)
            self->rebuild_extensions_list();
    }),
        this);
    g_signal_connect_swapped(popover, "closed", G_CALLBACK(+[](BrowserWindow* self) {
        self->dismiss_extension_popup();
    }),
        this);

    m_extensions_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(m_extensions_button), "application-x-addon-symbolic");
    gtk_widget_set_tooltip_text(m_extensions_button, "Extensions");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(m_extensions_button), popover);
    gtk_box_prepend(GTK_BOX(m_wide_end_box), m_extensions_button);
    update_extensions_button();
}

// NB: The button shows while extensions are loaded, as GNOME Web's does while there are extensions.
void BrowserWindow::update_extensions_button()
{
    if (!m_extensions_button)
        return;
    gtk_widget_set_visible(m_extensions_button, m_is_private == WebView::IsPrivate::No && Extensions::has_loaded_extensions());

    auto* popover = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(m_extensions_button)));
    if (popover && gtk_widget_get_mapped(popover) && gtk_stack_get_visible_child(GTK_STACK(m_extensions_stack)) == m_extensions_list_page)
        rebuild_extensions_list();
}

void BrowserWindow::rebuild_extensions_list()
{
    while (auto* row = gtk_widget_get_first_child(m_extensions_list))
        gtk_list_box_remove(GTK_LIST_BOX(m_extensions_list), row);

    auto* tab = current_tab();
    auto tab_id = tab ? Optional<u64> { tab->view().view_id() } : Optional<u64> {};
    for (auto const& action : Extensions::actions()) {
        auto const& state = Extensions::state_for(action, tab_id);
        // NB: A page action shows only for the tabs that it is for.
        if (action.is_page_action && !state.enabled)
            continue;
        // FIXME: Show the sidebars of extensions, whose actions the Hub lists apart from their toolbar buttons.
        if (action.is_sidebar)
            continue;
        // NB: An extension that does not run in private windows does nothing there.
        if (m_is_private == WebView::IsPrivate::Yes && !action.runs_in_private_windows)
            continue;

        // NB: An extension shows a menu of its own only when it has somewhere to lead: its options page, or the items
        //     it made for the menu of its toolbar button.
        bool has_options_page = action.has_options_page && tab_id.has_value();
        bool has_menu_items = false;
        if (tab_id.has_value()) {
            if (auto* hub = HubConnection::the_if_connected())
                has_menu_items = !hub->extension_button_menu_items(*tab_id, action.extension_id).is_empty();
        }

        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        auto* image = gtk_image_new();
        gtk_image_set_pixel_size(GTK_IMAGE(image), 16);
        if (auto* texture = Extensions::icon_texture(state)) {
            gtk_image_set_from_paintable(GTK_IMAGE(image), GDK_PAINTABLE(texture));
            g_object_unref(texture);
        } else {
            gtk_image_set_from_icon_name(GTK_IMAGE(image), "application-x-addon-symbolic");
        }
        gtk_box_append(GTK_BOX(box), image);

        auto* title = gtk_label_new(action.display_name.to_byte_string().characters());
        gtk_widget_set_hexpand(title, TRUE);
        gtk_label_set_xalign(GTK_LABEL(title), 0);
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(box), title);

        if (!state.badge_text.is_empty()) {
            auto* badge = gtk_label_new(state.badge_text.to_byte_string().characters());
            gtk_widget_add_css_class(badge, "dim-label");
            gtk_widget_add_css_class(badge, "numeric");
            gtk_box_append(GTK_BOX(box), badge);
        }
        if (has_options_page || has_menu_items)
            gtk_box_append(GTK_BOX(box), build_extension_menu_button(action.extension_id));

        auto* row = gtk_list_box_row_new();
        gtk_widget_add_css_class(GTK_WIDGET(row), "extension-row");
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
        // NB: A disabled action still offers its menu, so only the row's activation is off, and its icon and title show
        //     as dimmed.
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), state.enabled);
        if (!state.enabled) {
            gtk_widget_add_css_class(image, "dim-label");
            gtk_widget_add_css_class(title, "dim-label");
        }
        if (!state.title.is_empty())
            gtk_widget_set_tooltip_text(row, state.title.to_byte_string().characters());
        g_object_set_data_full(G_OBJECT(row), "extension-id", g_strdup(action.extension_id.to_byte_string().characters()), g_free);
        gtk_list_box_append(GTK_LIST_BOX(m_extensions_list), row);
    }
    gtk_widget_set_visible(m_extensions_separator, gtk_widget_get_first_child(m_extensions_list) != nullptr);
}

// NB: Each extension that has a menu of its own shows it behind a flat menu button at the end of its row: the options
//     page of the extension, and the items that it made for the menu of its toolbar button, which come last as in
//     other browsers.
GtkWidget* BrowserWindow::build_extension_menu_button(String const& extension_id)
{
    auto* button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(button), "view-more-symbolic");
    gtk_widget_set_tooltip_text(button, "More Options");
    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(button, "flat");
    g_object_set_data_full(G_OBJECT(button), "extension-id", g_strdup(extension_id.to_byte_string().characters()), g_free);
    gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(button), [](GtkMenuButton* button, gpointer data) {
        auto* self = static_cast<BrowserWindow*>(data);
        auto const* id = static_cast<char const*>(g_object_get_data(G_OBJECT(button), "extension-id"));
        auto extension_id = MUST(String::from_utf8(StringView { id, strlen(id) }));
        auto* tab = self->current_tab();
        auto view_id = tab && tab->is_loaded() ? Optional<u64> { tab->view().view_id() } : Optional<u64> {};

        auto close_menus = [self] { gtk_menu_button_popdown(GTK_MENU_BUTTON(self->m_extensions_button)); };
        MenuBuilder menu { "extension"sv };
        auto action = Extensions::action_for(extension_id);
        if (action.has_value() && action->has_options_page && view_id.has_value()) {
            menu.add_item("_Options"sv, [view_id = *view_id, extension_id, close_menus] {
                close_menus();
                if (auto* hub = HubConnection::the_if_connected())
                    hub->async_open_extension_options_page(view_id, extension_id);
            });
        }
        if (view_id.has_value()) {
            if (auto* hub = HubConnection::the_if_connected()) {
                auto extension_menus = hub->extension_button_menu_items(*view_id, extension_id);
                add_extension_menu_items(menu, *view_id, extension_menus);
            }
        }

        auto* model = menu.take_menu();
        auto* actions = menu.take_actions();
        gtk_menu_button_set_menu_model(button, model);
        if (auto* popover = gtk_menu_button_get_popover(button))
            gtk_widget_add_css_class(GTK_WIDGET(popover), "extension-menu");
        gtk_widget_insert_action_group(GTK_WIDGET(button), "extension", actions);
        g_object_unref(model);
        g_object_unref(actions);
    },
        this, nullptr);
    return button;
}

static int popup_dimension(int size, int maximum)
{
    // NB: The popup of an extension is between these sizes, as in other browsers.
    return clamp(size, 25, maximum);
}

void BrowserWindow::show_extension_popup(u64 view_id, String const& extension_id, Gfx::IntSize size)
{
    dismiss_extension_popup();

    // NB: The heading names the extension as the Hub knows it, never as its page calls itself.
    auto name = extension_id;
    if (auto action = Extensions::action_for(extension_id); action.has_value())
        name = action->display_name;
    gtk_label_set_text(GTK_LABEL(m_extension_popup_label), name.to_byte_string().characters());

    m_extension_popup_view = make<WebContentView>(view_id, WebView::IsPrivate::No);
    auto* widget = m_extension_popup_view->widget();
    gtk_widget_set_size_request(widget, popup_dimension(size.width(), 800), popup_dimension(size.height(), 600));
    // NB: As in GNOME Web, the page shows once it is ready to be seen, at the size it asked for, and not while it is
    //     still blank. The heading already names the extension, and a spinner of that size waits in its place.
    gtk_widget_set_visible(widget, FALSE);
    gtk_widget_set_size_request(m_extension_popup_spinner, popup_dimension(size.width(), 800), popup_dimension(size.height(), 600));
    gtk_widget_set_visible(m_extension_popup_spinner, TRUE);
    gtk_box_append(GTK_BOX(m_extension_popup_page), widget);
    gtk_stack_set_visible_child(GTK_STACK(m_extensions_stack), m_extension_popup_page);

    gtk_widget_set_visible(m_extensions_button, TRUE);
    gtk_menu_button_popup(GTK_MENU_BUTTON(m_extensions_button));
}

bool BrowserWindow::extension_popup_ready_to_show(u64 view_id)
{
    if (!m_extension_popup_view || m_extension_popup_view->view_id() != view_id)
        return false;
    auto* widget = m_extension_popup_view->widget();
    if (gtk_widget_get_visible(widget))
        return true;
    gtk_widget_set_visible(m_extension_popup_spinner, FALSE);
    gtk_widget_set_visible(widget, TRUE);
    gtk_widget_grab_focus(widget);
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_extension_popup_did_show(view_id);
    return true;
}

bool BrowserWindow::resize_extension_popup(u64 view_id, Gfx::IntSize size)
{
    if (!m_extension_popup_view || m_extension_popup_view->view_id() != view_id)
        return false;
    gtk_widget_set_size_request(m_extension_popup_view->widget(), popup_dimension(size.width(), 800), popup_dimension(size.height(), 600));
    gtk_widget_set_size_request(m_extension_popup_spinner, popup_dimension(size.width(), 800), popup_dimension(size.height(), 600));
    return true;
}

bool BrowserWindow::close_extension_popup(u64 view_id)
{
    if (!m_extension_popup_view || m_extension_popup_view->view_id() != view_id)
        return false;
    gtk_menu_button_popdown(GTK_MENU_BUTTON(m_extensions_button));
    dismiss_extension_popup();
    return true;
}

void BrowserWindow::dismiss_extension_popup()
{
    if (!m_extension_popup_view)
        return;
    auto view = move(m_extension_popup_view);
    gtk_widget_set_visible(m_extension_popup_spinner, FALSE);
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_extension_popup_dismissed(view->view_id());
    gtk_box_remove(GTK_BOX(m_extension_popup_page), view->widget());
    if (m_extensions_stack)
        gtk_stack_set_visible_child(GTK_STACK(m_extensions_stack), m_extensions_list_page);
}

void BrowserWindow::report_window_to_hub(Optional<u64> moved_view_id)
{
    // NB: Nothing of a private window reaches extensions, and a window that closes says nothing after that.
    if (m_is_private == WebView::IsPrivate::Yes || m_reported_closing_to_hub || !m_tab_view)
        return;
    auto* hub = HubConnection::the_if_connected();
    if (!hub)
        return;

    WebView::WindowReport report;
    report.window_key = m_hub_window_key;
    auto* window = GTK_WINDOW(m_window);
    if (gtk_window_is_fullscreen(window))
        report.state = WebView::WindowState::Fullscreen;
    else if (gtk_window_is_maximized(window))
        report.state = WebView::WindowState::Maximized;
    report.is_focused = gtk_window_is_active(window);
    report.is_closing = m_closing_was_recorded;
    report.is_popup = m_is_popup;
    // NB: The desktop tells a window nothing of where it is, only its size.
    report.bounds = { 0, 0, gtk_widget_get_width(GTK_WIDGET(window)), gtk_widget_get_height(GTK_WIDGET(window)) };

    auto count = min(static_cast<size_t>(adw_tab_view_get_n_pages(m_tab_view)), WebView::WindowReport::max_view_count);
    report.view_ids.ensure_capacity(count);
    for (size_t i = 0; i < count; ++i) {
        auto* tab = tab_for_page(adw_tab_view_get_nth_page(m_tab_view, static_cast<int>(i)));
        auto* view = tab ? tab->loaded_view() : nullptr;
        auto view_id = view ? view->view_id() : 0;
        report.view_ids.unchecked_append(view_id != 0 ? Optional<u64> { view_id } : Optional<u64> {});
    }
    if (auto* selected = adw_tab_view_get_selected_page(m_tab_view)) {
        if (auto index = adw_tab_view_get_page_position(m_tab_view, selected); index >= 0 && static_cast<size_t>(index) < count)
            report.current_index = static_cast<u32>(index);
    }
    report.moved_view_id = moved_view_id;
    m_reported_closing_to_hub = report.is_closing;
    hub->async_window_did_report(report);
}

int BrowserWindow::index_of_tab(Tab const& tab) const
{
    return adw_tab_view_get_page_position(m_tab_view, tab.page());
}

void BrowserWindow::move_tab_to(Tab& tab, int index)
{
    auto count = adw_tab_view_get_n_pages(m_tab_view);
    adw_tab_view_reorder_page(m_tab_view, tab.page(), clamp(index, 0, max(count - 1, 0)));
}

// NB: The menu of a tab has what GNOME Web's does, for the tab it was opened on.
void BrowserWindow::build_tab_menu()
{
    auto* menu = g_menu_new();
    auto* reload_section = g_menu_new();
    g_menu_append(reload_section, "R_eload", "win.tab-reload");
    g_menu_append(reload_section, "Reload _All Tabs", "win.tab-reload-all");
    g_menu_append(reload_section, "_Duplicate", "win.tab-duplicate");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(reload_section));
    g_object_unref(reload_section);

    auto* state_section = g_menu_new();
    auto add_hidden_when_disabled = [&](char const* label, char const* action) {
        auto* item = g_menu_item_new(label, action);
        g_menu_item_set_attribute(item, "hidden-when", "s", "action-disabled");
        g_menu_append_item(state_section, item);
        g_object_unref(item);
    };
    add_hidden_when_disabled("P_in Tab", "win.tab-pin");
    add_hidden_when_disabled("Unp_in Tab", "win.tab-unpin");
    add_hidden_when_disabled("_Mute Tab", "win.tab-mute");
    add_hidden_when_disabled("Un_mute Tab", "win.tab-unmute");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(state_section));
    g_object_unref(state_section);

    auto* close_section = g_menu_new();
    g_menu_append(close_section, "Close Tabs to the _Left", "win.tab-close-left");
    g_menu_append(close_section, "Close Tabs to the _Right", "win.tab-close-right");
    g_menu_append(close_section, "Close _Other Tabs", "win.tab-close-others");
    g_menu_append(close_section, "_Close", "win.tab-close");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(close_section));
    g_object_unref(close_section);

    adw_tab_view_set_menu_model(m_tab_view, G_MENU_MODEL(menu));
    g_object_unref(menu);

    g_signal_connect_swapped(m_tab_view, "indicator-activated", G_CALLBACK(+[](BrowserWindow* self, AdwTabPage* page) {
        if (auto* tab = self->tab_for_page(page); tab && tab->is_loaded())
            tab->view().toggle_page_mute_state();
    }),
        this);
    g_signal_connect_swapped(m_tab_view, "setup-menu", G_CALLBACK(+[](BrowserWindow* self, AdwTabPage* page) {
        self->m_menu_page = page;
        if (page)
            self->update_tab_menu_actions(page);
    }),
        this);
}

void BrowserWindow::update_tab_menu_actions(AdwTabPage* page)
{
    if (!m_actions)
        return;
    auto set_enabled = [&](char const* name, bool enabled) {
        if (auto* action = g_action_map_lookup_action(G_ACTION_MAP(m_actions), name))
            g_simple_action_set_enabled(G_SIMPLE_ACTION(action), enabled);
    };
    auto* tab = tab_for_page(page);
    auto pinned = adw_tab_page_get_pinned(page) != FALSE;
    // NB: A tab that waits to load plays nothing, so there is nothing to mute.
    auto* view = tab ? tab->loaded_view() : nullptr;
    auto muted = view && view->page_mute_state() == Web::HTML::MuteState::Muted;
    auto position = adw_tab_view_get_page_position(m_tab_view, page);
    auto count = adw_tab_view_get_n_pages(m_tab_view);
    set_enabled("tab-pin", !pinned);
    set_enabled("tab-unpin", pinned);
    set_enabled("tab-mute", view && !muted);
    set_enabled("tab-unmute", view && muted);
    set_enabled("tab-close-left", position > adw_tab_view_get_n_pinned_pages(m_tab_view));
    set_enabled("tab-close-right", position < count - 1);
    set_enabled("tab-close-others", count > 1);
}

// NB: The site menu is GNOME Web's: the zoom of the page, then what can be done with it.
void BrowserWindow::build_site_menu()
{
    auto* menu = g_menu_new();
    auto* zoom_section = g_menu_new();
    auto* zoom_item = g_menu_item_new(nullptr, nullptr);
    g_menu_item_set_attribute(zoom_item, "custom", "s", "zoom_level");
    g_menu_append_item(zoom_section, zoom_item);
    g_object_unref(zoom_item);
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(zoom_section));
    g_object_unref(zoom_section);

    auto* items_section = g_menu_new();
    g_menu_append(items_section, "_Find…", "win.find");
    struct HiddenItem {
        char const* label;
        char const* action;
    };
    for (auto const& entry : { HiddenItem { "_Mute Tab", "win.tab-mute" }, HiddenItem { "Un_mute Tab", "win.tab-unmute" } }) {
        auto* item = g_menu_item_new(entry.label, entry.action);
        g_menu_item_set_attribute(item, "hidden-when", "s", "action-disabled");
        g_menu_append_item(items_section, item);
        g_object_unref(item);
    }
    g_menu_append(items_section, "Edit _Bookmark…", "win.bookmark-page");
    g_menu_append(items_section, "_Security & Permissions", "win.site-settings");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(items_section));
    g_object_unref(items_section);

    m_site_menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(menu));
    g_object_unref(menu);
    gtk_popover_set_position(GTK_POPOVER(m_site_menu), GTK_POS_BOTTOM);
    gtk_widget_set_halign(m_site_menu, GTK_ALIGN_START);
    gtk_widget_set_parent(m_site_menu, GTK_WIDGET(m_location_entry));
    // NB: A popover is not a child that the entry lets go of by itself, so it is let go of when the entry goes.
    g_signal_connect(m_location_entry, "destroy", G_CALLBACK(+[](GtkWidget*, GtkWidget* popover) { gtk_widget_unparent(popover); }), m_site_menu);

    auto* zoom_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(zoom_box), TRUE);
    gtk_widget_add_css_class(zoom_box, "linked");
    gtk_widget_add_css_class(zoom_box, "page-menu-zoom-box");
    auto* zoom_out = gtk_button_new_from_icon_name("zoom-out-symbolic");
    gtk_widget_set_tooltip_text(zoom_out, "Zoom Out");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(zoom_out), "win.zoom-out");
    m_site_menu_zoom_level = gtk_label_new(nullptr);
    gtk_label_set_width_chars(GTK_LABEL(m_site_menu_zoom_level), 5);
    auto* zoom_reset = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(zoom_reset), m_site_menu_zoom_level);
    gtk_widget_set_tooltip_text(zoom_reset, "Restore Zoom");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(zoom_reset), "win.zoom-reset");
    auto* zoom_in = gtk_button_new_from_icon_name("zoom-in-symbolic");
    gtk_widget_set_tooltip_text(zoom_in, "Zoom In");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(zoom_in), "win.zoom-in");
    gtk_box_append(GTK_BOX(zoom_box), zoom_out);
    gtk_box_append(GTK_BOX(zoom_box), zoom_reset);
    gtk_box_append(GTK_BOX(zoom_box), zoom_in);
    gtk_popover_menu_add_child(GTK_POPOVER_MENU(m_site_menu), zoom_box, "zoom_level");

    // NB: The icon is GNOME Web's animated one, shown in the state of the plain menu.
    auto* icon = gtk_svg_new_from_resource("/org/ladybird/Ladybird/Epiphany/ephy-site-menu-button-symbolic.gpa");
    gtk_svg_set_state(icon, 0);
    gtk_entry_set_icon_from_paintable(m_location_entry, GTK_ENTRY_ICON_PRIMARY, GDK_PAINTABLE(icon));
    gtk_entry_set_icon_tooltip_text(m_location_entry, GTK_ENTRY_ICON_PRIMARY, "Site Menu");
    g_object_unref(icon);
}

void BrowserWindow::update_site_menu_zoom_level()
{
    if (!m_site_menu_zoom_level)
        return;
    auto* tab = current_tab();
    auto percent = tab ? static_cast<int>(tab->view().zoom_level() * 100 + 0.5) : 100;
    gtk_label_set_text(GTK_LABEL(m_site_menu_zoom_level), ByteString::formatted("{}%", percent).characters());
}

void BrowserWindow::show_site_menu()
{
    if (auto* page = adw_tab_view_get_selected_page(m_tab_view))
        update_tab_menu_actions(page);
    update_site_menu_zoom_level();
    GdkRectangle area;
    gtk_entry_get_icon_area(m_location_entry, GTK_ENTRY_ICON_PRIMARY, &area);
    gtk_popover_set_pointing_to(GTK_POPOVER(m_site_menu), &area);
    gtk_popover_popup(GTK_POPOVER(m_site_menu));
}

Tab* BrowserWindow::tab_for_menu() const
{
    if (m_menu_page)
        return tab_for_page(m_menu_page);
    return current_tab();
}

void BrowserWindow::duplicate_tab(Tab& source, Web::HTML::ActivateTab activate_tab, Optional<i32> history_step)
{
    // NB: A tab that waits to load has its history in the session store, and stays as it is.
    Optional<WebView::SessionHistorySnapshot> history;
    if (auto* view = source.loaded_view())
        history = view->session_history_snapshot();
    else if (auto tab_id = source.session_tab_id(); tab_id.has_value())
        history = session().load_tab_history(*tab_id);
    auto url = source.url();

    // NB: The new tab is at the step, as Qt's is, and loads that step's page if the history cannot come back.
    if (history.has_value() && history_step.has_value()) {
        auto step_index = history->used_steps.find_first_index(*history_step);
        if (!step_index.has_value())
            return;
        history->current_used_step_index = *step_index;
        auto top_level_entry = history->entries.last_matching([&](auto const& entry) { return entry.step <= *history_step; });
        if (top_level_entry.has_value())
            url = WebView::display_url_for_session_history_entry(*top_level_entry);
    }

    auto position = adw_tab_view_get_page_position(m_tab_view, source.page()) + 1;
    auto& duplicate = add_tab(make<Tab>(*this, Optional<u64> {}, m_is_private), activate_tab, url, position);
    if (!history.has_value() || duplicate.view().restore_session_history_from_snapshot(history.release_value()).is_error())
        duplicate.view().load(url);
}

void BrowserWindow::set_tab_pinned(Tab& tab, bool pinned)
{
    adw_tab_view_set_page_pinned(m_tab_view, tab.page(), pinned);
}

void BrowserWindow::toggle_screenshot(Tab& tab)
{
    if (m_screenshot_session) {
        end_screenshot_session();
        return;
    }
    m_screenshot_session = make<ScreenshotSession>(*this, tab);
    m_screenshot_session->on_finished = [this] {
        // NB: The session tells it is over from its own code, so it goes once that has returned.
        if (auto* session = m_screenshot_session.leak_ptr())
            g_idle_add_once(+[](gpointer session) { delete static_cast<ScreenshotSession*>(session); }, session);
    };
    m_screenshot_session->start();
}

void BrowserWindow::select_report_screenshot(Tab& tab, Function<void(bool chosen, GdkTexture*)> on_chosen)
{
    end_screenshot_session();
    m_screenshot_session = make<ScreenshotSession>(*this, tab);
    m_screenshot_session->on_report_screenshot = move(on_chosen);
    m_screenshot_session->on_finished = [this] {
        // NB: The session tells it is over from its own code, so it goes once that has returned.
        if (auto* session = m_screenshot_session.leak_ptr())
            g_idle_add_once(+[](gpointer session) { delete static_cast<ScreenshotSession*>(session); }, session);
    };
    m_screenshot_session->start();
}

void BrowserWindow::end_screenshot_session()
{
    if (auto session = move(m_screenshot_session)) {
        session->on_finished = nullptr;
        session->cancel();
    }
}

void BrowserWindow::config_variable_changed(WebView::ConfigVariableID variable)
{
    if (variable == WebView::ConfigVariableID::ShowAdvancedDebugMenu)
        sync_debug_menu();
    if (variable == WebView::ConfigVariableID::ShowFeedbackButton)
        sync_appearance();
    if (variable == WebView::ConfigVariableID::ShowWebContentProcessIDInTabTitle) {
        for (auto& tab : m_tabs)
            tab->update_page_title();
    }
}

// Builds that are not final releases have a way to tell of problems, as the Qt frontend does. A bug in the browser
// itself is the fork's, so this has no way to report it to Ladybird.
void BrowserWindow::sync_feedback_menu()
{
    if (!m_feedback_section)
        return;
    auto shows = ApplicationCore::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowFeedbackButton);
    auto has = g_menu_model_get_n_items(G_MENU_MODEL(m_feedback_section)) > 0;
    if (shows == has)
        return;
    g_menu_remove_all(m_feedback_section);
    if (shows) {
        g_menu_append(m_feedback_section, "_Report a Problem With This Site…", "win.report-site-issue");
        g_menu_append(m_feedback_section, "_Crash Reports", "win.crash-reports");
    }
}

void BrowserWindow::sync_debug_menu()
{
    if (!m_debug_section)
        return;
    auto shows = Application::the().has_debug_menu() && ApplicationCore::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowAdvancedDebugMenu);
    auto has = g_menu_model_get_n_items(G_MENU_MODEL(m_debug_section)) > 0;
    if (shows == has)
        return;
    g_menu_remove_all(m_debug_section);
    if (shows) {
        auto* debug_menu = DebugMenu::create_menu();
        g_menu_append_submenu(m_debug_section, "De_bug", debug_menu);
        g_object_unref(debug_menu);
    }
}

void BrowserWindow::dismiss_download_start_toast()
{
    if (m_download_start_toast)
        adw_toast_dismiss(m_download_start_toast);
}

void BrowserWindow::show_toast(AdwToast* toast)
{
    adw_toast_overlay_add_toast(m_toast_overlay, toast);
}

void BrowserWindow::show_about_dialog()
{
    auto* dialog = adw_about_dialog_new();
    adw_about_dialog_set_application_name(ADW_ABOUT_DIALOG(dialog), BROWSER_NAME);
    adw_about_dialog_set_application_icon(ADW_ABOUT_DIALOG(dialog), ELYTRA_APPLICATION_ID);
    adw_about_dialog_set_version(ADW_ABOUT_DIALOG(dialog), BROWSER_VERSION);
    adw_about_dialog_set_developer_name(ADW_ABOUT_DIALOG(dialog), "Cleo Menezes Jr.");
    adw_about_dialog_set_comments(ADW_ABOUT_DIALOG(dialog),
        "A personal test of what a libadwaita web browser could look like on top of the Ladybird engine. "
        "It is not made by or affiliated with the Ladybird project.");
    adw_about_dialog_set_website(ADW_ABOUT_DIALOG(dialog), "https://github.com/cleomenezesjr/Elytra");
    adw_about_dialog_set_issue_url(ADW_ABOUT_DIALOG(dialog), "https://github.com/cleomenezesjr/Elytra/issues");
    // NB: The parts copied from GNOME Web are under the GPL, which the build as a whole is then under too.
    adw_about_dialog_set_license_type(ADW_ABOUT_DIALOG(dialog), GTK_LICENSE_GPL_3_0);
    char const* engine_credits[] = { "The Ladybird developers https://ladybird.org", nullptr };
    adw_about_dialog_add_credit_section(ADW_ABOUT_DIALOG(dialog), "Web Engine", engine_credits);
    char const* interface_credits[] = { "The GNOME Web developers https://apps.gnome.org/Epiphany/", nullptr };
    adw_about_dialog_add_credit_section(ADW_ABOUT_DIALOG(dialog), "Parts of the Interface", interface_credits);
    adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(m_window));
}

}
