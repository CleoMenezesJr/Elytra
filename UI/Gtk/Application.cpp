/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/BrowserVersion.h>
#include <AK/LexicalPath.h>
#include <LibCore/EventLoop.h>
#include <LibWebCommon/MimeSniff/MimeType.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/NotificationBackendFreedesktop.h>
#include <LibWebView/SystemDescription.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BookmarksPage.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/DebugMenu.h>
#include <UI/Gtk/EventLoopImplementationGtk.h>
#include <UI/Gtk/Extensions.h>
#include <UI/Gtk/MprisPlayer.h>
#include <UI/Gtk/PictureInPictureWindow.h>
#include <UI/Gtk/Tab.h>
#include <UI/Qt/DefaultBrowserLinux.h>
#include <UI/Qt/DownloadsPage.h>
#include <UI/Qt/HistoryPage.h>
#include <UI/Qt/VersionPage.h>
#include <UI/Qt/ExternalURLHandler.h>
#include <UI/Qt/RemoteDownloads.h>
#include <UI/Gtk/DevToolsConnection.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/WebUIPage.h>

extern "C" void ladybird_epiphany_register_resource(void);
extern "C" void ladybird_elytra_register_resource(void);

namespace Ladybird {

// The ID that the desktop knows the browser by, as its desktop file names it.
static constexpr auto APPLICATION_ID = ELYTRA_APPLICATION_ID ""sv;

ErrorOr<NonnullOwnPtr<Application>> Application::create(Main::Arguments const& arguments)
{
    auto application = adopt_own(*new Application);
    application->m_arguments = arguments;
    application->m_command_line = MUST(String::join(' ', arguments.strings));

    WebView::platform_init();
    application->will_create_event_loop(application->m_arguments);
    application->m_event_loop = &Core::EventLoop::initialize_for_current_thread();
    application->did_create_event_loop(*application->m_event_loop);
    TRY(application->connect_to_hub(arguments));
    return application;
}

Application::Application() = default;

Application::~Application()
{
    // NB: The windows hold the views, which tell the Hub that they are gone, so they go before the connection does.
    m_windows.clear();
    m_picture_in_picture_windows.clear();

    // No event loop runs the handlers during teardown, so a signal from here on takes its default action again.
    for (auto handler : m_session_signal_handlers)
        Core::EventLoop::unregister_signal(handler);

    // Only a normal exit gets this far. A crash, or the Hub going away, ends this process at once, so it never records
    // a clean exit.
    if (m_session_store) {
        m_session_store->flush_dirty_state();
        m_session_store->mark_clean_exit(settings().restore_previous_session() ? SessionStore::AfterExit::KeepEverything : SessionStore::AfterExit::KeepPinnedTabs);
    }

    if (m_hub_connection)
        m_hub_connection->transport().close();
    m_hub_connection = nullptr;

    g_clear_object(&m_adw_application);
}

ErrorOr<int> Application::execute()
{
    return m_event_loop->exec();
}

void Application::will_create_event_loop(Main::Arguments&)
{
    Core::EventLoopManager::install(*new EventLoopManagerGtk);
    // NB: X11 knows a window's application by its class, which GTK takes from the program name, and the desktop
    //     matches that to the desktop file. Wayland uses the GApplication's ID instead.
    g_set_prgname(ByteString { APPLICATION_ID }.characters());
    adw_init();
    g_set_application_name(BROWSER_NAME);
    gtk_window_set_default_icon_name(ByteString { APPLICATION_ID }.characters());

    // NB: The Hub sees to there being one browser per profile, and hands it what another launch was asked to open. So
    //     the GApplication must not make this process a remote of another one.
    m_adw_application = adw_application_new(ByteString { APPLICATION_ID }.characters(), G_APPLICATION_NON_UNIQUE);
    GError* error = nullptr;
    if (!g_application_register(G_APPLICATION(m_adw_application), nullptr, &error)) {
        warnln("Unable to register the GApplication: {}", error ? error->message : "unknown error");
        g_clear_error(&error);
    }

    auto toolkit = MUST(String::formatted("GTK {}.{}.{}", gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version()));
    auto* display = gdk_display_get_default();
    auto platform = display ? MUST(String::from_utf8(StringView { G_OBJECT_TYPE_NAME(display), strlen(G_OBJECT_TYPE_NAME(display)) })) : String {};
    WebView::set_ui_toolkit_for_reports(move(toolkit), move(platform));
}

void Application::did_create_event_loop(Core::EventLoop& event_loop)
{
    initialize_external_url_handler(event_loop);
    static_cast<EventLoopImplementationGtk&>(event_loop.impl()).set_main_loop();
}

void Application::create_platform_services()
{
    m_default_browser = make<DefaultBrowserLinux>(ByteString::formatted("{}.desktop", APPLICATION_ID));
}

bool Application::user_wants_to_replace_unresponsive_browser()
{
    // NB: Nothing else of this launch is on the screen yet, so the question is a window of its own.
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(BROWSER_NAME " Is Not Responding", nullptr));
    adw_alert_dialog_format_body(dialog, "%s", BROWSER_NAME " is already running with this profile, but it is not responding. To open it, the running " BROWSER_NAME " must be closed first. What its pages have not saved will be lost.");
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "close", "_Close " BROWSER_NAME, nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "close", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(dialog, "cancel");
    adw_alert_dialog_set_close_response(dialog, "cancel");

    struct Result {
        bool done { false };
        bool close { false };
    } result;
    adw_alert_dialog_choose(dialog, nullptr, nullptr, [](GObject* source, GAsyncResult* async_result, gpointer user_data) {
        auto* result = static_cast<Result*>(user_data);
        auto const* response = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), async_result);
        result->close = response && StringView { response, strlen(response) } == "close"sv;
        result->done = true; }, &result);

    // NB: The browser cannot go on before the user answers, and the Hub has not started yet, so nothing else runs.
    while (!result.done)
        g_main_context_iteration(nullptr, TRUE);
    return result.close;
}

void Application::did_spawn_hub(Core::Process process)
{
    m_hub_process = move(process);
}

static void load_elytra_resources()
{
    static bool loaded = false;
    if (exchange(loaded, true))
        return;

    ladybird_elytra_register_resource();
    auto* display = gdk_display_get_default();
    auto* provider = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(provider, "/org/ladybird/Ladybird/elytra.css");
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

// NB: GNOME Web's widgets that the browser uses bring their own style and icons.
static void load_epiphany_resources()
{
    static bool loaded = false;
    if (exchange(loaded, true))
        return;

    ladybird_epiphany_register_resource();
    auto* display = gdk_display_get_default();
    gtk_icon_theme_add_resource_path(gtk_icon_theme_get_for_display(display), "/org/ladybird/Ladybird/Epiphany/icons");
    // NB: The style sheets' dark colors follow the browser's own theme, which can differ from the desktop's that GTK
    //     would otherwise go by, as libadwaita's own style sheets do.
    auto* style_manager = adw_style_manager_get_default();
    for (auto const* style_sheet : { "tab-sidebar.css", "screenshot.css", "incognito.css" }) {
        auto* provider = gtk_css_provider_new();
        auto path = ByteString::formatted("/org/ladybird/Ladybird/Epiphany/{}", style_sheet);
        gtk_css_provider_load_from_resource(provider, path.characters());
        auto follow_style_manager = +[](AdwStyleManager* style_manager, GParamSpec*, GtkCssProvider* provider) {
            auto color_scheme = adw_style_manager_get_dark(style_manager) ? GTK_INTERFACE_COLOR_SCHEME_DARK : GTK_INTERFACE_COLOR_SCHEME_LIGHT;
            g_object_set(provider, "prefers-color-scheme", color_scheme, nullptr);
        };
        follow_style_manager(style_manager, nullptr, provider);
        g_signal_connect_object(style_manager, "notify::dark", G_CALLBACK(follow_style_manager), provider, G_CONNECT_DEFAULT);
        gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(provider);
    }
}

// NB: The debug menu starts out with the page options of the Hub, as the Qt frontend's does.
Vector<String> Application::browser_shortcuts() const
{
    return BrowserWindow::browser_shortcuts();
}

void Application::did_receive_initial_state(Hub::InitialState& state)
{
    if (m_has_debug_actions)
        return;
    DebugMenu::add_actions(G_ACTION_MAP(m_adw_application), {
        .user_agent = state.user_agent,
        .navigator_compatibility_mode = state.navigator_compatibility_mode,
        .scripting_enabled = state.scripting_enabled,
        .blocks_pop_ups = state.blocks_pop_ups,
    });
    m_has_debug_actions = true;
    for (auto& window : m_windows)
        window->sync_debug_menu();
}

void Application::did_connect_to_hub()
{
    // The browser's own pages that this process answers, which the Hub learns of as they are registered.
    auto& pages = web_ui_pages_for_hub();
    pages.register_page("history"_string, "History"_string, [](u64 web_ui_id, WebView::IsPrivate is_private) -> NonnullOwnPtr<WebUIPage> {
        return make<HistoryPage>(web_ui_id, is_private);
    });
    pages.register_page("downloads"_string, "Downloads"_string, [](u64 web_ui_id, WebView::IsPrivate is_private) -> NonnullOwnPtr<WebUIPage> {
        return make<DownloadsPage>(web_ui_id, is_private);
    });
    pages.register_page("version"_string, "Version"_string, [](u64 web_ui_id, WebView::IsPrivate) -> NonnullOwnPtr<WebUIPage> {
        return make<VersionPage>(web_ui_id);
    });
    pages.register_page("bookmarks"_string, "Bookmarks"_string, [](u64 web_ui_id, WebView::IsPrivate) -> NonnullOwnPtr<WebUIPage> {
        return make<BookmarksPage>(web_ui_id);
    });

    // NB: The UI info holds the color scheme, the contrast, the font and whether animations are on, which the user
    //     can change at any time.
    auto send_ui_info = +[](GObject*, GParamSpec*, gpointer) {
        Application::the().send_ui_info();
    };
    load_epiphany_resources();
    load_elytra_resources();

    // NB: The settings that this process changes, such as the vertical tabs, go to the Hub, which keeps them, as in the
    //     Qt frontend.
    if (auto* hub = HubConnection::the_if_connected())
        hub->set_settings_from_hub(settings().serialize_json());
    settings().on_persist = [](JsonValue const& settings) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->send_settings_changes(settings);
    };

    auto* style_manager = adw_style_manager_get_default();
    g_signal_connect(style_manager, "notify::dark", G_CALLBACK(send_ui_info), nullptr);
    g_signal_connect(style_manager, "notify::high-contrast", G_CALLBACK(send_ui_info), nullptr);
    auto* settings = gtk_settings_get_default();
    g_signal_connect(settings, "notify::gtk-font-name", G_CALLBACK(send_ui_info), nullptr);
    g_signal_connect(settings, "notify::gtk-enable-animations", G_CALLBACK(send_ui_info), nullptr);
    g_signal_connect(settings, "notify::gtk-overlay-scrolling", G_CALLBACK(send_ui_info), nullptr);
    g_signal_connect(settings, "notify::gtk-primary-button-warps-slider", G_CALLBACK(send_ui_info), nullptr);
}

BrowserWindow& Application::new_window(Vector<URL::URL> const& initial_urls, WebView::IsPrivate is_private, Optional<u64> hub_view_id, Optional<Web::HTML::PreparedNavigationDescriptor> initial_navigation)
{
    if (is_private == WebView::IsPrivate::No && m_regular_session_waits_for_window) {
        m_regular_session_waits_for_window = false;
        // NB: The restored windows take the place of a window with only the new tab page. A window asked for with pages
        //     opens next to them.
        auto* restored_window = restore_previous_session();
        if (restored_window && !hub_view_id.has_value() && !initial_navigation.has_value() && initial_urls.is_empty())
            return *restored_window;
    }

    auto& window_ref = add_window(is_private);

    if (hub_view_id.has_value()) {
        window_ref.new_tab_for_hub_view(*hub_view_id, Web::HTML::ActivateTab::Yes);
    } else if (initial_navigation.has_value()) {
        window_ref.new_tab_for_navigation(initial_navigation.release_value(), Web::HTML::ActivateTab::Yes);
        for (size_t i = 1; i < initial_urls.size(); ++i)
            window_ref.new_tab_from_url(initial_urls[i], Web::HTML::ActivateTab::No);
    } else if (initial_urls.is_empty()) {
        window_ref.new_tab_from_url(settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes);
    } else {
        for (size_t i = 0; i < initial_urls.size(); ++i)
            window_ref.new_tab_from_url(initial_urls[i], i == 0 ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No);
    }

    m_active_window = &window_ref;
    window_ref.present();
    return window_ref;
}

void Application::open_popup_window(Web::HTML::WebViewHints const& hints, WebView::IsPrivate is_private, u64 hub_view_id, double opener_scale_factor)
{
    auto& window = add_window(is_private);
    window.make_popup(hints, opener_scale_factor);
    window.new_tab_for_hub_view(hub_view_id, Web::HTML::ActivateTab::Yes);
    m_active_window = &window;
    window.present();
}

BrowserWindow& Application::add_window(WebView::IsPrivate is_private, Optional<SessionWindowId> restored_window_id)
{
    auto window = make<BrowserWindow>(m_adw_application, is_private, restored_window_id);
    auto& window_ref = *window;
    m_windows.append(move(window));
    window_ref.on_activate = [this, &window_ref] { window_became_active(window_ref); };
    window_ref.on_destroy = [this, &window_ref] { window_was_destroyed(window_ref); };
    window_ref.update_reopen_closed_tab_action();
    return window_ref;
}

void Application::update_reopen_closed_tab_actions() const
{
    for (auto& window : m_windows)
        window->update_reopen_closed_tab_action();
}

void Application::on_recently_closed_entries_changed() const
{
    update_reopen_closed_tab_actions();
    // NB: Extensions hear of the closed tabs outside private windows. The Hub may be gone as windows close at shutdown.
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_closed_tabs_changed();
}

Tab* Application::reopen_recently_closed_tab(BrowserWindow& target_window, Optional<SessionWindowId> unit_id, ReopenClosedWindow reopen_closed_window)
{
    auto is_private = target_window.is_private();
    auto closed_unit = unit_id.has_value() ? target_window.session().take_closed_unit(*unit_id) : target_window.session().take_most_recently_closed();
    if (closed_unit.is_error()) {
        dbgln("Unable to reopen the closed session unit: {}", closed_unit.error());
        return nullptr;
    }
    if (!closed_unit.value().has_value())
        return nullptr;
    auto unit = closed_unit.value().release_value();

    // A tab goes back to the window it came from, if that is still open, and a window comes back as a window.
    BrowserWindow* window = &target_window;
    auto is_source_window = false;
    if (!unit.was_window && unit.source_window_id.has_value()) {
        for (auto& candidate : m_windows) {
            if (candidate->is_private() == is_private && candidate->session_window_id() == unit.source_window_id) {
                window = candidate.ptr();
                is_source_window = true;
                break;
            }
        }
    }
    if (unit.was_window && reopen_closed_window == ReopenClosedWindow::InNewWindow) {
        window = &add_window(is_private);
        if (unit.geometry.has_value())
            window->restore_geometry(*unit.geometry);
    }

    window->reopen_closed_unit(move(unit), is_source_window);
    if (window->tab_count() == 0)
        window->new_tab_from_url(settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes);
    m_active_window = window;
    window->present();
    on_recently_closed_entries_changed();
    return window->current_tab();
}

void Application::offer_to_restore_unexpectedly_closed_tabs()
{
    auto& store = session_store(WebView::IsPrivate::No);
    if (store.consecutive_unclean_exits() == 0)
        return;

    Vector<SessionWindowId> unit_ids;
    size_t tab_count = 0;
    for (auto const& unit : store.recently_closed_units(NumericLimits<size_t>::max())) {
        if (!unit.from_startup_recovery)
            continue;
        unit_ids.append(unit.id);
        tab_count += unit.tab_count;
    }
    if (unit_ids.is_empty())
        return;

    // NB: The tabs belong to the regular session, so a launch with only a private window gets a regular one to offer
    //     them in.
    BrowserWindow* window = nullptr;
    if (m_active_window && m_active_window->is_private() == WebView::IsPrivate::No)
        window = m_active_window;
    for (size_t i = 0; !window && i < m_windows.size(); ++i) {
        if (m_windows[i]->is_private() == WebView::IsPrivate::No)
            window = m_windows[i].ptr();
    }
    if (!window)
        window = &new_window({});

    auto title = tab_count == 1 ? "Restore the tab you had open?"_string : MUST(String::formatted("Restore the {} tabs you had open?", tab_count));
    window->offer_to_restore_tabs(title, [this, unit_ids = move(unit_ids)](BrowserWindow& window) {
        // A window that still shows only the new tab page it opened with is taken over by the tabs restored first.
        Tab* new_tab_page = nullptr;
        if (window.tab_count() == 1) {
            auto* tab = window.current_tab();
            if (tab && tab->url() == settings().new_tab_page_url() && !(tab->is_loaded() && tab->view().can_navigate_back()))
                new_tab_page = tab;
        }
        // NB: The units are listed most recently closed first, and reopening them oldest first keeps their order.
        for (size_t i = unit_ids.size(); i > 0; --i) {
            auto reopen_closed_window = new_tab_page && i == unit_ids.size() ? ReopenClosedWindow::InTargetWindow : ReopenClosedWindow::InNewWindow;
            reopen_recently_closed_tab(window, unit_ids[i - 1], reopen_closed_window);
        }
        if (new_tab_page && window.tab_count() > 1)
            window.close_tab_without_keeping_it(*new_tab_page);
    });
}

// NB: As in other browsers, the tab opens in the window it was closed from, or else in the active window.
Optional<u64> Application::reopen_closed_tab_for_extension(SessionWindowId closed_tab_id)
{
    BrowserWindow* target = m_active_window && m_active_window->is_private() == WebView::IsPrivate::No ? m_active_window : nullptr;
    for (auto& window : m_windows) {
        if (!target && window->is_private() == WebView::IsPrivate::No)
            target = window.ptr();
    }
    if (!target)
        target = &add_window(WebView::IsPrivate::No);
    auto* tab = reopen_recently_closed_tab(*target, closed_tab_id);
    if (!tab)
        return {};
    return tab->view().view_id();
}

BrowserWindow* Application::restore_previous_session()
{
    auto plan = session_store(WebView::IsPrivate::No).take_launch_plan();
    BrowserWindow* frontmost_window = nullptr;
    // NB: The plan lists the frontmost window last, and opening the windows in that order leaves it on top.
    for (auto const& restored : plan) {
        auto& window_ref = add_window(WebView::IsPrivate::No, restored.window_id);

        if (restored.geometry.has_value())
            window_ref.restore_geometry(*restored.geometry);
        window_ref.restore_tabs(restored.tabs, restored.active_tab_index);
        // NB: A window whose tabs could not come back has nothing to show, so it shows a new tab.
        if (window_ref.tab_count() == 0)
            window_ref.new_tab_from_url(settings().new_tab_page_url(), Web::HTML::ActivateTab::Yes);
        m_active_window = &window_ref;
        window_ref.present();
        frontmost_window = &window_ref;
    }
    return frontmost_window;
}

void Application::open_startup_tabs(BrowserWindow& window, Vector<URL::URL> const& urls)
{
    for (size_t i = 0; i < urls.size(); ++i)
        window.new_tab_from_url(urls[i], i == 0 ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No);
    window.present();
}

BrowserWindow* Application::non_private_window() const
{
    if (m_active_window && m_active_window->is_private() == WebView::IsPrivate::No)
        return m_active_window;
    for (auto& window : m_windows) {
        if (window->is_private() == WebView::IsPrivate::No)
            return window.ptr();
    }
    return nullptr;
}

Tab* Application::active_tab() const
{
    return m_active_window ? m_active_window->current_tab() : nullptr;
}

BrowserWindow* Application::window_of_view(u64 view_id) const
{
    auto* view = RemoteView::find(view_id);
    if (!view)
        return nullptr;
    for (auto& window : m_windows) {
        if (window->tab_for_view(*view))
            return window.ptr();
    }
    return nullptr;
}

BrowserWindow* Application::window_for_new_tab(Optional<u64> source_view_id, WebView::IsPrivate is_private) const
{
    if (source_view_id.has_value()) {
        if (auto* window = window_of_view(*source_view_id); window && window->is_private() == is_private)
            return window;
    }
    if (m_active_window && m_active_window->is_private() == is_private)
        return m_active_window;
    for (auto& window : m_windows) {
        if (window->is_private() == is_private)
            return window.ptr();
    }
    return nullptr;
}

void Application::window_became_active(BrowserWindow& window)
{
    m_active_window = &window;
    // NB: The user may have changed what the system allows the browser while another application was in front.
    application_did_become_active();
}

void Application::window_was_destroyed(BrowserWindow& window)
{
    if (m_active_window == &window)
        m_active_window = nullptr;

    // NB: The window goes once its signal handler returns, which still runs within it.
    Core::deferred_invoke([this, &window] {
        m_windows.remove_first_matching([&](auto& candidate) { return candidate.ptr() == &window; });
        if (!m_active_window && !m_windows.is_empty())
            m_active_window = m_windows.last().ptr();
        // NB: The user's own ways to close the last window ask the pages and about the downloads first. A page that
        //     closes the last tab asked about the downloads as it did, and not itself, as it wanted to go.
        if (m_windows.is_empty())
            m_event_loop->quit(0);
    });
}

BrowserWindow* Application::window_for(GtkWindow* window) const
{
    for (auto& browser_window : m_windows) {
        if (browser_window->gtk_window() == window)
            return browser_window.ptr();
    }
    return nullptr;
}

void Application::quit()
{
    if (m_quit_is_being_asked)
        return;
    m_quit_is_being_asked = true;
    // NB: The active window asks first, as the user is looking at it.
    Vector<GtkWindow*> windows;
    if (m_active_window)
        windows.append(GTK_WINDOW(g_object_ref(m_active_window->gtk_window())));
    for (auto& window : m_windows) {
        if (window.ptr() != m_active_window)
            windows.append(GTK_WINDOW(g_object_ref(window->gtk_window())));
    }
    ask_windows_to_quit(move(windows));
}

void Application::ask_windows_to_quit(Vector<GtkWindow*> windows)
{
    while (!windows.is_empty()) {
        auto* window = windows.take_first();
        auto* browser_window = window_for(window);
        if (!browser_window) {
            g_object_unref(window);
            continue;
        }
        browser_window->request_close_preflight([this, window, windows = move(windows)](bool approved) mutable {
            g_object_unref(window);
            if (!approved) {
                // NB: A page kept its window open, so the browser stays, with every window as it was.
                for (auto* other : windows)
                    g_object_unref(other);
                m_quit_is_being_asked = false;
                return;
            }
            ask_windows_to_quit(move(windows));
        });
        return;
    }

    // Downloads are stopped only once every page has agreed, so a page that keeps the windows open leaves them running.
    confirm_stop_active_downloads([this](bool may_quit) {
        m_quit_is_being_asked = false;
        if (may_quit)
            finish_quit();
    });
}

void Application::confirm_stop_active_downloads(Function<void(bool)> on_answer)
{
    auto& downloads = RemoteDownloads::the();
    if (!downloads.has_unresumable_downloads()) {
        downloads.pause_active_downloads();
        on_answer(true);
        return;
    }

    auto* dialog = adw_alert_dialog_new("Downloads Are Still in Progress", "Quitting will cancel downloads that cannot be resumed.");
    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "_Cancel", "quit", "_Quit and Cancel Downloads", nullptr);
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "quit", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
    auto* callback = new Function<void(bool)>(move(on_answer));
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), parent_for_dialogs() ? GTK_WIDGET(parent_for_dialogs()) : nullptr, nullptr, [](GObject* source, GAsyncResult* result, gpointer data) {
        OwnPtr<Function<void(bool)>> on_answer = adopt_own(*static_cast<Function<void(bool)>*>(data));
        auto const* response = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), result);
        auto may_quit = response && strcmp(response, "quit") == 0;
        if (may_quit) {
            RemoteDownloads::the().cancel_unresumable_downloads();
            RemoteDownloads::the().pause_active_downloads();
        }
        (*on_answer)(may_quit);
    },
        callback);
}

void Application::quit_for_signal()
{
    // NB: A signal does not wait for the pages, which could refuse to go, so the windows close at once.
    finish_quit();
}

void Application::finish_quit()
{
    if (m_quit_is_finishing)
        return;
    m_quit_is_finishing = true;
    // The windows stay open in the session store, for the next launch to bring back.
    session_store(WebView::IsPrivate::No).application_quitting();
    Vector<GtkWindow*> windows;
    for (auto& window : m_windows) {
        window->record_closing();
        windows.append(window->gtk_window());
    }
    for (auto* window : windows)
        gtk_window_destroy(window);
}

GtkWindow* Application::parent_for_dialogs() const
{
    return m_active_window ? m_active_window->gtk_window() : nullptr;
}

Optional<String> Application::ui_font_family() const
{
    // GTK names the font as Pango does, as in "Adwaita Sans 11", and the family is what comes before the size.
    g_autofree char* font_name = nullptr;
    g_object_get(gtk_settings_get_default(), "gtk-font-name", &font_name, nullptr);
    if (!font_name)
        return {};
    auto* description = pango_font_description_from_string(font_name);
    auto const* family = pango_font_description_get_family(description);
    Optional<String> result;
    if (family)
        result = MUST(String::from_utf8(StringView { family, strlen(family) }));
    pango_font_description_free(description);
    return result;
}

Web::CSS::PreferredColorScheme Application::interface_color_scheme() const
{
    return adw_style_manager_get_dark(adw_style_manager_get_default()) ? Web::CSS::PreferredColorScheme::Dark : Web::CSS::PreferredColorScheme::Light;
}

bool Application::platform_scrollbar_track_press_jumps() const
{
    gboolean warps = FALSE;
    g_object_get(gtk_settings_get_default(), "gtk-primary-button-warps-slider", &warps, nullptr);
    return warps;
}

bool Application::platform_scrollbars_always_shown() const
{
    // GNOME shows overlay scrollbars only while the user scrolls, unless they turned that off.
    gboolean overlay_scrolling = TRUE;
    g_object_get(gtk_settings_get_default(), "gtk-overlay-scrolling", &overlay_scrolling, nullptr);
    return !overlay_scrolling;
}

bool Application::platform_prefers_reduced_motion() const
{
    gboolean animations_enabled = TRUE;
    g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &animations_enabled, nullptr);
    return !animations_enabled;
}

bool Application::platform_prefers_more_contrast() const
{
    return adw_style_manager_get_high_contrast(adw_style_manager_get_default());
}

Vector<String> Application::platform_preferred_languages() const
{
    // GLib lists the locale names from the environment, most preferred first, as in "pt_BR.UTF-8", "pt_BR", "pt" and
    // "C". BCP 47 tags drop the encoding and the modifier, and take a hyphen.
    Vector<String> languages;
    for (auto const* const* name = g_get_language_names(); *name; ++name) {
        StringView locale { *name, strlen(*name) };
        if (locale == "C"sv || locale == "POSIX"sv || locale.contains('.') || locale.contains('@'))
            continue;
        auto tag = MUST(MUST(String::from_utf8(locale)).replace("_"sv, "-"sv, ReplaceMode::All));
        if (!languages.contains_slow(tag))
            languages.append(move(tag));
    }
    return languages;
}

void Application::resolve_external_url_handler(URL::URL const& url, WebView::ExternalURLHandlerCallback callback) const
{
    Ladybird::resolve_external_url_handler(url, MUST(String::from_utf8(APPLICATION_ID)), move(callback));
}

void Application::open_view_in_new_tab(u64 view_id, Optional<u64> source_view_id, WebView::IsPrivate is_private, Web::HTML::ActivateTab activate_tab)
{
    if (auto* window = window_for_new_tab(source_view_id, is_private))
        window->new_tab_for_hub_view(view_id, activate_tab);
    else
        new_window({}, is_private, view_id);
}

void Application::open_url_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab activate_tab, Optional<u64> source_view_id, WebView::IsPrivate is_private) const
{
    if (auto* window = window_for_new_tab(source_view_id, is_private))
        window->new_tab_from_url(url, activate_tab);
    else
        const_cast<Application&>(*this).new_window({ url }, is_private);
}

void Application::open_urls_in_new_tabs(ReadonlySpan<URL::URL> urls) const
{
    if (urls.is_empty())
        return;
    auto* window = m_active_window;
    if (!window) {
        const_cast<Application&>(*this).new_window(Vector<URL::URL> { urls });
        return;
    }
    // NB: The tabs wait their turn to load, and keep their order next to the current tab.
    Optional<int> position;
    for (auto const& url : urls) {
        auto& tab = window->new_background_tab(url, {}, position);
        position = window->tab_position(tab) + 1;
    }
}

void Application::open_url_in_new_window(URL::URL const& url, WebView::IsPrivate is_private)
{
    new_window({ url }, is_private);
}

void Application::open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor navigation, Web::HTML::ActivateTab activate_tab, Optional<u64> source_view_id, WebView::IsPrivate is_private) const
{
    if (auto* window = window_for_new_tab(source_view_id, is_private)) {
        // NB: Only a plain HTTP(S) GET waits to load in the background, as other navigations may need their source
        //     document, as in the Qt frontend.
        auto can_wait_to_load = navigation.url.scheme().is_one_of("http"sv, "https"sv) && navigation.document_resource.has<Empty>();
        if (activate_tab == Web::HTML::ActivateTab::No && can_wait_to_load) {
            auto url = navigation.url;
            window->new_background_tab(url, move(navigation));
            return;
        }
        window->new_tab_for_navigation(move(navigation), activate_tab);
        return;
    }
    auto url = navigation.url;
    const_cast<Application&>(*this).new_window({ move(url) }, is_private, {}, move(navigation));
}

void Application::open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor navigation, WebView::IsPrivate is_private)
{
    auto url = navigation.url;
    new_window({ move(url) }, is_private, {}, move(navigation));
}

void Application::open_file(String const& path) const
{
    auto* file = g_file_new_for_path(path.to_byte_string().characters());
    auto* launcher = gtk_file_launcher_new(file);
    gtk_file_launcher_launch(launcher, parent_for_dialogs(), nullptr, nullptr, nullptr);
    g_object_unref(launcher);
    g_object_unref(file);
}

static GdkClipboard* clipboard_for(Application::ClipboardType type)
{
    auto* display = gdk_display_get_default();
    switch (type) {
    case Application::ClipboardType::Text:
        return gdk_display_get_clipboard(display);
    case Application::ClipboardType::Selection:
        return gdk_display_get_primary_clipboard(display);
    }
    VERIFY_NOT_REACHED();
}

void Application::set_clipboard_text(String text, ClipboardType type)
{
    gdk_clipboard_set_text(clipboard_for(type), text.to_byte_string().characters());
}

void Application::insert_clipboard_item(Web::Clipboard::SystemClipboardItem item)
{
    Vector<GdkContentProvider*> providers;
    for (auto const& representation : item.system_clipboard_representations) {
        auto const* data = representation.data.get_pointer<ByteString>();
        if (!data)
            continue;
        auto* bytes = g_bytes_new(data->characters(), data->length());
        providers.append(gdk_content_provider_new_for_bytes(representation.name.to_byte_string().characters(), bytes));
        g_bytes_unref(bytes);
    }
    if (providers.is_empty())
        return;
    auto* provider = gdk_content_provider_new_union(providers.data(), providers.size());
    gdk_clipboard_set_content(gdk_display_get_clipboard(gdk_display_get_default()), provider);
    g_object_unref(provider);
}

void Application::read_clipboard_text(ClipboardType type, Function<void(Utf16String)> callback) const
{
    auto* heap_callback = new Function<void(Utf16String)>(move(callback));
    gdk_clipboard_read_text_async(clipboard_for(type), nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
        auto callback = adopt_own(*static_cast<Function<void(Utf16String)>*>(user_data));
        g_autofree char* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, nullptr);
        (*callback)(text ? Utf16String::from_utf8(StringView { text, strlen(text) }) : Utf16String {}); }, heap_callback);
}

// A read of the clipboard for the page, which goes through the clipboard's formats one at a time, as GTK reads each
// one asynchronously. As in the Qt frontend, copied files go over as files, and otherwise every type the clipboard
// offers goes over, with its plain text as one text/plain representation.
struct ClipboardItemRead {
    AK_ALLOC_WITH_KMALLOC;

    GdkClipboard* clipboard { nullptr };
    Vector<ByteString> mime_types;
    size_t next { 0 };
    Vector<Web::Clipboard::SystemClipboardRepresentation> representations;
    Function<void(Web::Clipboard::SystemClipboardItem)> callback;
};

static void read_next_clipboard_format(OwnPtr<ClipboardItemRead>);

static void finish_clipboard_format(OwnPtr<ClipboardItemRead> read)
{
    read->next++;
    read_next_clipboard_format(move(read));
}

static void read_next_clipboard_format(OwnPtr<ClipboardItemRead> read)
{
    if (read->next == read->mime_types.size()) {
        auto callback = move(read->callback);
        callback({ move(read->representations) });
        return;
    }

    auto const& mime_type = read->mime_types[read->next];
    auto* clipboard = read->clipboard;
    if (mime_type == "text/plain"sv) {
        // NB: GTK reads the text in whichever of its types the app answers, and gives it as UTF-8.
        gdk_clipboard_read_text_async(clipboard, nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
            auto read = adopt_own(*static_cast<ClipboardItemRead*>(user_data));
            g_autofree char* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, nullptr);
            read->representations.append({ "text/plain"_string, ByteString { text ? StringView { text, strlen(text) } : StringView {} } });
            finish_clipboard_format(move(read)); }, read.leak_ptr());
        return;
    }

    char const* mime_types[] = { mime_type.characters(), nullptr };
    gdk_clipboard_read_async(clipboard, mime_types, G_PRIORITY_DEFAULT, nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
        auto* stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(source), result, nullptr, nullptr);
        if (!stream) {
            finish_clipboard_format(adopt_own(*static_cast<ClipboardItemRead*>(user_data)));
            return;
        }
        auto* memory = g_memory_output_stream_new_resizable();
        g_output_stream_splice_async(memory, stream, static_cast<GOutputStreamSpliceFlags>(G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET), G_PRIORITY_DEFAULT, nullptr, [](GObject* target, GAsyncResult* result, gpointer user_data) {
            auto read = adopt_own(*static_cast<ClipboardItemRead*>(user_data));
            if (g_output_stream_splice_finish(G_OUTPUT_STREAM(target), result, nullptr) >= 0) {
                auto* memory = G_MEMORY_OUTPUT_STREAM(target);
                auto const* data = static_cast<char const*>(g_memory_output_stream_get_data(memory));
                auto size = g_memory_output_stream_get_data_size(memory);
                auto name = String::from_byte_string(read->mime_types[read->next]);
                if (!name.is_error())
                    read->representations.append({ name.release_value(), ByteString { data ? StringView { data, size } : StringView {} } });
            }
            g_object_unref(target);
            finish_clipboard_format(move(read)); }, user_data);
        g_object_unref(stream); }, read.leak_ptr());
}

void Application::read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)> callback) const
{
    auto read = make<ClipboardItemRead>();
    read->clipboard = clipboard_for(ClipboardType::Text);
    read->callback = move(callback);
    auto* formats = gdk_clipboard_get_formats(read->clipboard);

    gsize count = 0;
    auto const* mime_types = gdk_content_formats_get_mime_types(formats, &count);
    bool has_plain_text = false;
    for (gsize i = 0; i < count; ++i) {
        auto mime_type = StringView { mime_types[i], strlen(mime_types[i]) };
        if (mime_type == "text/uri-list"sv)
            continue;
        // NB: Not every target is a type, as with the X11 selection targets such as SAVE_TARGETS, which are not data.
        auto parsed = Web::MimeSniff::MimeType::parse(mime_type);
        if (!parsed.has_value())
            continue;
        if (parsed->essence() == "text/plain"sv) {
            if (!exchange(has_plain_text, true))
                read->mime_types.append("text/plain"sv);
            continue;
        }
        read->mime_types.append(mime_type);
    }

    // Copied files go over as the files themselves, as a file manager's copy is pasted into a page's file input or
    // drop zone.
    if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST)) {
        gdk_clipboard_read_value_async(read->clipboard, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
            auto read = adopt_own(*static_cast<ClipboardItemRead*>(user_data));
            if (auto const* value = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(source), result, nullptr)) {
                for (auto* files = static_cast<GSList*>(g_value_get_boxed(value)); files; files = files->next) {
                    g_autofree char* path = g_file_get_path(G_FILE(files->data));
                    if (!path)
                        continue;
                    auto file = WebView::create_selected_file(ByteString { path, strlen(path) });
                    if (file.is_error()) {
                        warnln("Unable to open clipboard file {}: {}", path, file.error());
                        continue;
                    }
                    g_autofree char* content_type = g_content_type_guess(path, nullptr, 0, nullptr);
                    g_autofree char* mime_type = content_type ? g_content_type_get_mime_type(content_type) : nullptr;
                    auto name = String::from_utf8(mime_type ? StringView { mime_type, strlen(mime_type) } : "application/octet-stream"sv);
                    if (!name.is_error())
                        read->representations.append({ name.release_value(), file.release_value() });
                }
            }
            if (!read->representations.is_empty()) {
                auto callback = move(read->callback);
                callback({ move(read->representations) });
                return;
            }
            // NB: The other types go over when none of the files could be read.
            read_next_clipboard_format(move(read)); }, read.leak_ptr());
        return;
    }

    read_next_clipboard_format(move(read));
}

void Application::update_tabs_display() const
{
    for (auto& window : m_windows)
        window->update_tabs_display();
}

void Application::view_state_did_change(RemoteView& view) const
{
    for (auto& window : m_windows) {
        if (auto* tab = window->tab_for_view(view)) {
            window->view_state_did_change(*tab);
            return;
        }
    }
}

void Application::did_enable_devtools(u16 port)
{
    m_devtools_port = port;
    // NB: The pages' own developer tools turn the server on for themselves, and need no word of it.
    if (DevToolsConnection::the().is_turning_server_on()) {
        DevToolsConnection::the().server_did_start(port);
        return;
    }
    auto* toast = adw_toast_new_format("Developer tools are listening on port %u", port);
    if (m_active_window)
        m_active_window->show_toast(toast);
}

void Application::did_disable_devtools()
{
    m_devtools_port = {};
    DevToolsConnection::the().server_did_stop();
}

void Application::ask_user_for_download_path(u64 request_id, ByteString const& file) const
{
    // NB: The suggestion is either an absolute path in the downloads directory or a bare file name.
    auto suggested_path = LexicalPath { file };
    auto* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Save File");
    gtk_file_dialog_set_initial_name(dialog, ByteString { suggested_path.basename() }.characters());
    if (auto const* downloads = suggested_path.is_absolute() ? nullptr : g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD); downloads || suggested_path.is_absolute()) {
        auto directory = suggested_path.is_absolute() ? ByteString { suggested_path.dirname() } : ByteString { downloads };
        auto* folder = g_file_new_for_path(directory.characters());
        gtk_file_dialog_set_initial_folder(dialog, folder);
        g_object_unref(folder);
    }

    gtk_file_dialog_save(dialog, parent_for_dialogs(), nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
        auto request_id = static_cast<u64>(reinterpret_cast<uintptr_t>(user_data));
        Optional<ByteString> path;
        if (auto* file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, nullptr)) {
            if (g_autofree char* file_path = g_file_get_path(file))
                path = ByteString { file_path };
            g_object_unref(file);
        }
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_answer_download_path(request_id, move(path)); }, reinterpret_cast<gpointer>(static_cast<uintptr_t>(request_id)));
    g_object_unref(dialog);
}

void Application::display_download_confirmation_dialog(StringView download_name, ByteString const& path) const
{
    if (!m_active_window)
        return;

    // NB: As GNOME Web does, the finished download takes the place of the toast that told of its start, and offers to
    //     show where it went.
    (void)download_name;
    m_active_window->dismiss_download_start_toast();
    auto* toast = adw_toast_new("Download finished");
    adw_toast_set_button_label(toast, "_Open Folder");
    auto* heap_path = new ByteString(path);
    g_signal_connect_data(toast, "button-clicked", G_CALLBACK(+[](AdwToast*, gpointer user_data) {
        auto const& path = *static_cast<ByteString*>(user_data);
        auto* file = g_file_new_for_path(path.characters());
        auto* launcher = gtk_file_launcher_new(file);
        gtk_file_launcher_open_containing_folder(launcher, Application::the().parent_for_dialogs(), nullptr, nullptr, nullptr);
        g_object_unref(launcher);
        g_object_unref(file); }),
        heap_path, [](gpointer user_data, GClosure*) { delete static_cast<ByteString*>(user_data); }, static_cast<GConnectFlags>(0));
    m_active_window->show_toast(toast);
}

void Application::display_error_dialog(StringView error_message) const
{
    auto message = ByteString { error_message };
    auto* dialog = adw_alert_dialog_new("Something Went Wrong", message.characters());
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "_Close");
    adw_dialog_present(ADW_DIALOG(dialog), m_active_window ? GTK_WIDGET(m_active_window->gtk_window()) : nullptr);
}

void Application::display_openssl_mismatch(String const& curl_openssl_version, String const& linked_openssl_version)
{
    display_error_dialog(MUST(String::formatted(BROWSER_NAME " was built with OpenSSL {}, but its network library uses OpenSSL {}. Secure connections may fail.", linked_openssl_version, curl_openssl_version)));
}

// A page's video in Picture-in-Picture plays in a window of its own, as in the Qt frontend.
void Application::open_picture_in_picture_window(u64 view_id, u64 owner_view_id, Gfx::IntSize video_size)
{
    auto* owner_view = RemoteView::find(owner_view_id);
    if (!owner_view) {
        // NB: The owner went away before this arrived. The Hub must still hear that the window closed, or it would keep
        //     the window and its view.
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_pip_did_close(view_id, false);
        return;
    }
    auto window = create_picture_in_picture_window(*owner_view, view_id, video_size);
    window->on_resize = [view_id](Gfx::IntSize size) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_pip_did_resize(view_id, size);
    };
    window->on_close = [view_id](auto video_keeps_playing) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_pip_did_close(view_id, video_keeps_playing == WebView::PictureInPictureWindow::VideoKeepsPlaying::Yes);
    };
    m_picture_in_picture_windows.set(view_id, move(window));
}

void Application::hide_picture_in_picture_window(u64 view_id)
{
    if (auto window = m_picture_in_picture_windows.get(view_id); window.has_value())
        (*window)->hide();
}

void Application::set_picture_in_picture_video_size(u64 view_id, Gfx::IntSize video_size)
{
    if (auto window = m_picture_in_picture_windows.get(view_id); window.has_value())
        (*window)->set_video_size(video_size);
}

void Application::close_picture_in_picture_window(u64 view_id)
{
    // NB: A window holds the view, which lets the Hub's view go as it goes. With no window, nothing here ever held it.
    if (m_picture_in_picture_windows.remove(view_id))
        return;
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_destroy_view(view_id);
}

WebView::MediaSessionPlatformBackend* Application::media_session_platform_backend()
{
    if (browser_options().headless_mode.has_value())
        return nullptr;
    if (!m_media_session_platform_backend && !m_media_session_platform_backend_is_unavailable) {
        m_media_session_platform_backend = MprisPlayer::create();
        m_media_session_platform_backend_is_unavailable = !m_media_session_platform_backend;
        if (m_media_session_platform_backend) {
            m_media_session_platform_backend->on_action = [](Web::Bindings::MediaSessionAction action, Optional<double> seek_offset, Optional<double> seek_time, Optional<bool> fast_seek) {
                if (auto* hub = HubConnection::the_if_connected())
                    hub->async_media_session_action(action, seek_offset, seek_time, fast_seek);
            };
        }
    }
    return m_media_session_platform_backend.ptr();
}

OwnPtr<WebView::NotificationBackend> Application::create_notification_backend()
{
    return make<WebView::NotificationBackendFreedesktop>();
}

void Application::focus_view_from_notification(u64 view_id)
{
    auto* view = RemoteView::find(view_id);
    if (!view)
        return;
    for (auto& window : m_windows) {
        if (auto* tab = window->tab_for_view(*view)) {
            window->activate_tab(*tab);
            window->present();
            return;
        }
    }
}

void Application::open_url_in_new_tab_from_notification(URL::URL const& url, Optional<u64> view_id, WebView::IsPrivate is_private)
{
    // The site opens in the notification's own session: a private window's notification never lands in a normal
    // window, nor a normal one in a private window.
    auto* window = view_id.has_value() ? window_of_view(*view_id) : nullptr;
    if (window && window->is_private() != is_private)
        window = nullptr;
    if (!window)
        window = window_for_new_tab({}, is_private);
    if (!window) {
        new_window({ url }, is_private);
        return;
    }
    window->new_tab_from_url(url, Web::HTML::ActivateTab::Yes);
    window->present();
}

WebUIPages& Application::web_ui_pages_for_hub()
{
    if (!m_web_ui_pages)
        m_web_ui_pages = make<WebUIPages>();
    return *m_web_ui_pages;
}

void Application::extension_actions_changed(Vector<Hub::ExtensionAction> actions, bool has_loaded_extensions)
{
    Extensions::set_actions(move(actions), has_loaded_extensions);
    for (auto& window : m_windows)
        window->update_extensions_button();
}

bool Application::show_extension_popup(u64 view_id, u64 owner_view_id, String const& extension_id, Gfx::IntSize size)
{
    // NB: The popup opens for the tab on display, in its window, and for no other.
    auto* window = window_of_view(owner_view_id);
    auto* tab = window ? window->current_tab() : nullptr;
    if (!tab || tab->view().view_id() != owner_view_id)
        return false;
    window->show_extension_popup(view_id, extension_id, size);
    return true;
}

void Application::resize_extension_popup(u64 view_id, Gfx::IntSize size)
{
    for (auto& window : m_windows) {
        if (window->resize_extension_popup(view_id, size))
            return;
    }
}

void Application::extension_popup_ready_to_show(u64 view_id)
{
    for (auto& window : m_windows) {
        if (window->extension_popup_ready_to_show(view_id))
            return;
    }
}

void Application::close_extension_popup(u64 view_id)
{
    for (auto& window : m_windows) {
        if (window->close_extension_popup(view_id))
            return;
    }
}

void Application::show_extension_install_prompt(Hub::ExtensionInstallPrompt const& prompt)
{
    auto* parent = parent_for_dialogs();
    if (!parent) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_answer_extension_install(prompt.request_id, false);
        return;
    }
    Extensions::show_install_prompt(prompt, GTK_WIDGET(parent));
}

void Application::show_extension_permission_prompt(Hub::ExtensionPermissionPrompt const& prompt)
{
    auto* parent = parent_for_dialogs();
    if (!parent) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_answer_extension_permission_prompt(prompt.request_id, false);
        return;
    }
    Extensions::show_permission_prompt(prompt, GTK_WIDGET(parent));
}

void Application::close_extension_permission_prompt(u64 request_id)
{
    Extensions::close_permission_prompt(request_id);
}

void Application::choose_extension_to_install()
{
    Extensions::choose_file_to_install(parent_for_dialogs());
}

// NB: What extensions ask of the tabs and windows, as far as this frontend can do it: a window cannot be told where to
//     go on the desktop, and a tab cannot move from one window to another.
void Application::do_window_request(WebView::WindowRequest const& request, Function<void(Optional<String> error, Optional<u64> window_key)> on_done)
{
    using Kind = WebView::WindowRequest::Kind;

    auto find_tab = [&](u64 view_id, BrowserWindow*& window) -> Tab* {
        window = window_of_view(view_id);
        auto* view = RemoteView::find(view_id);
        return window && view ? window->tab_for_view(*view) : nullptr;
    };
    auto find_window = [&](u64 window_key) -> BrowserWindow* {
        for (auto& window : m_windows) {
            if (window->hub_window_key() == window_key)
                return window.ptr();
        }
        return nullptr;
    };

    BrowserWindow* window = nullptr;
    Tab* tab = request.view_id.has_value() ? find_tab(*request.view_id, window) : nullptr;
    if (request.view_id.has_value() && !tab) {
        on_done("The tab is gone"_string, {});
        return;
    }

    switch (request.kind) {
    case Kind::MoveTabs:
        for (auto const& move : request.moves) {
            BrowserWindow* source = nullptr;
            auto* moved_tab = find_tab(move.view_id, source);
            if (!moved_tab) {
                on_done("The tab is gone"_string, {});
                return;
            }
            if (source->hub_window_key() != move.window_key) {
                on_done("Tabs cannot move to another window"_string, {});
                return;
            }
            source->move_tab_to(*moved_tab, static_cast<int>(move.index));
        }
        on_done({}, {});
        return;
    case Kind::ActivateTab:
        window->activate_tab(*tab);
        on_done({}, {});
        return;
    case Kind::SetTabPinned:
        window->set_tab_pinned(*tab, request.pinned);
        on_done({}, {});
        return;
    case Kind::OpenWindow: {
        if (tab) {
            on_done("Tabs cannot move to another window"_string, {});
            return;
        }
        auto& new_window = this->new_window(request.urls, request.is_private ? WebView::IsPrivate::Yes : WebView::IsPrivate::No);
        if (request.state == WebView::WindowState::Maximized)
            gtk_window_maximize(new_window.gtk_window());
        else if (request.state == WebView::WindowState::Fullscreen)
            gtk_window_fullscreen(new_window.gtk_window());
        else if (request.state == WebView::WindowState::Minimized)
            gtk_window_minimize(new_window.gtk_window());
        new_window.report_window_to_hub();
        on_done({}, new_window.hub_window_key());
        return;
    }
    case Kind::ChangeWindow: {
        auto* target = find_window(request.window_key);
        if (!target) {
            on_done("The window is gone"_string, {});
            return;
        }
        auto* gtk_window = target->gtk_window();
        if (request.state.has_value()) {
            switch (*request.state) {
            case WebView::WindowState::Normal:
                gtk_window_unfullscreen(gtk_window);
                gtk_window_unmaximize(gtk_window);
                break;
            case WebView::WindowState::Maximized:
                gtk_window_maximize(gtk_window);
                break;
            case WebView::WindowState::Fullscreen:
                gtk_window_fullscreen(gtk_window);
                break;
            case WebView::WindowState::Minimized:
                gtk_window_minimize(gtk_window);
                break;
            }
        }
        if (request.width.has_value() || request.height.has_value()) {
            int width = 0;
            int height = 0;
            gtk_window_get_default_size(gtk_window, &width, &height);
            gtk_window_set_default_size(gtk_window, max(request.width.value_or(width), 1), max(request.height.value_or(height), 1));
        }
        if (request.focused == true || request.draw_attention)
            target->present();
        target->report_window_to_hub();
        on_done({}, {});
        return;
    }
    case Kind::RemoveWindow: {
        auto* target = find_window(request.window_key);
        if (!target) {
            on_done("The window is gone"_string, {});
            return;
        }
        // NB: The window closes as when the user closes it, once its pages may close.
        gtk_window_close(target->gtk_window());
        on_done({}, {});
        return;
    }
    }
    VERIFY_NOT_REACHED();
}

void Application::show_extension_notice(String const& title, String const& text)
{
    auto* dialog = adw_alert_dialog_new(title.to_byte_string().characters(), text.to_byte_string().characters());
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "_Close");
    adw_dialog_present(ADW_DIALOG(dialog), m_active_window ? GTK_WIDGET(m_active_window->gtk_window()) : nullptr);
}

}
