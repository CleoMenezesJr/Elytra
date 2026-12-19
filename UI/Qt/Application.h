/*
 * Copyright (c) 2024, Andrew Kaster <akaster@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Platform.h>
#include <AK/String.h>
#include <LibCore/Forward.h>
#include <LibCore/Platform/ProcessStatistics.h>
#include <LibCore/Process.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Application.h>
#include <LibWebView/Autocomplete.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CrashReportOutbox.h>
#include <LibWebView/ProcessSnapshot.h>
#include <LibWebView/UpdateCheck.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/ApplicationCore.h>

#include <QApplication>
#include <QPointer>
#include <QSet>
#include <QString>

class QAction;
class QActionGroup;
class QKeySequence;
class QMenu;
class QMenuBar;
class QMimeData;
class QWidget;

namespace Ladybird {

class WebUIPages;

class BackgroundTabLoader;
class Bookmarks;
class CompositorLayersWindow;
class ExtensionWindow;
class ProcessManagerWindow;
class SoftwareUpdater;
class WebContentView;

struct WindowConfiguration {
    Optional<Web::DevicePixels> x {};
    Optional<Web::DevicePixels> y {};
    Optional<Web::DevicePixels> width {};
    Optional<Web::DevicePixels> height {};
    Optional<bool> maximized {};
};

enum class ShowWindow {
    No,
    Yes,
};

class Application final
    : public ApplicationCore
    , public WebView::CrashReportOutboxObserver {
    friend class Bookmarks;
    friend class BookmarksPage;
    friend class RemoteDownloads;
    friend class QtRemoteView;
    friend class RemoteView;
    friend class HubConnection;

public:
    AK_ALLOC_WITH_KMALLOC;

    struct BookmarkDialogResult {
        Variant<BookmarkItem::Bookmark, BookmarkItem::Folder> data;
        Optional<String> target_folder_id;
    };
    using BookmarkPromise = Core::Promise<BookmarkDialogResult>;
    using ClipboardType = WebView::Application::ClipboardType;

    static ErrorOr<NonnullOwnPtr<Application>> create(Main::Arguments const&, Optional<ByteString> ladybird_binary_path = {});
    static Application& the() { return *s_the; }
    static WebView::BrowserOptions const& browser_options() { return s_the->m_browser_options; }

    URL::URL new_bug_report_url() const;
    bool shows_cpu_painting_bar() const { return !m_gpu_painting_enabled && !m_cpu_painting_bar_dismissed; }
    void dismiss_cpu_painting_bar();
    // The status to exit with right away, if the browser has nothing for this process to do.
    Optional<int> exit_status_if_done() const;
    ErrorOr<int> execute();

    // Windows can be shown before the settings are known, as the one that asks about an unresponsive browser.
    static bool has_settings() { return s_the && s_the->m_settings; }
    static Bookmarks& bookmarks() { return *s_the->m_bookmarks; }
    static BackgroundTabLoader& background_tab_loader();

    static WebUIPages& web_ui_pages() { return *s_the->m_web_ui_pages; }

    virtual ~Application() override;

    Function<void(URL::URL)> on_open_file;

    // A page's initial navigation, when there is one, starts in place of the first initial URL.
    BrowserWindow& new_window(Vector<URL::URL> const& initial_urls, WindowConfiguration const& = {}, BrowserWindow::IsPopupWindow is_popup_window = BrowserWindow::IsPopupWindow::No, WebView::IsPrivate = WebView::IsPrivate::No, Optional<u64> hub_view_id = {}, ShowWindow = ShowWindow::Yes, Optional<Web::HTML::PreparedNavigationDescriptor> initial_navigation = {}, Function<void(BrowserWindow&)> const& arrange = {});
    WindowConfiguration configuration_for_new_window() const;
    virtual void open_view_in_new_tab(u64 view_id, Optional<u64> source_view_id, WebView::IsPrivate, Web::HTML::ActivateTab) override;
    static HubWindow* window_with_hub_key(u64 key);
    // Does a request of extensions for the tabs and windows, and answers it once it did, after the windows that changed
    // reported to the Hub.
    virtual void do_window_request(WebView::WindowRequest const&, Function<void(Optional<String> error, Optional<u64> window_key)> on_done) override;

    // Opens the windows startup recovery kept open, and returns the frontmost one, if any.
    BrowserWindow* restore_previous_session(WindowConfiguration const& frontmost_window_configuration);
    // After the last run ended unexpectedly, offers to restore the tabs it left open that didn't come back by themselves.
    void offer_to_restore_unexpectedly_closed_tabs();
    void open_startup_tabs(BrowserWindow&, Vector<URL::URL> const&);

    void open_new_tab();
    BrowserWindow& open_new_window(WebView::IsPrivate);
    enum class ReopenClosedWindow {
        InNewWindow,
        InTargetWindow,
    };
    // Reopens the given closed tab or window, or else the one closed most recently, and gives the tab that it activated.
    Tab* reopen_recently_closed_tab(BrowserWindow* target_window, Optional<SessionWindowId> = {}, ReopenClosedWindow = ReopenClosedWindow::InNewWindow);
    void open_file();

    void restart_private_browsing_session();
    void focus_location_editor();
    void show_process_manager();
    void set_shows_compositor_layers(bool);
    // Asks every window's pages if they may unload, one window at a time. Once all of them agree, it confirms stopping
    // the downloads and quits; if a page refuses or the downloads are kept, the quit is canceled and no window closes.
    void quit();
    bool is_quit_in_progress() const { return m_quit_in_progress; }
    struct RestartCommand {
        ByteString executable;
        Vector<ByteString> arguments;
        Optional<Core::Process> hub;
        bool relaunched_by_updater { false };

        ErrorOr<void> run();
    };
    Function<bool()> is_active = [] { return QGuiApplication::applicationState() == Qt::ApplicationActive; };
    Function<void(QWidget&)> alert = [](QWidget& window) { QApplication::alert(&window); };
    void offer_restart_after_update(WebView::UpdateCheckTrigger);
    Optional<QString> update_button_label() const;
    void show_update_popover(BrowserWindow&);
    void restart();
    Optional<RestartCommand> take_restart_command();
    bool is_finishing_quit() const { return m_quit_is_finishing; }
    bool confirm_stop_active_downloads(QWidget* parent = nullptr);

    void update_feedback_buttons();
    void report_active_view() const;

    BrowserWindow& active_window() const { return *m_active_window; }
    void set_active_window(BrowserWindow&);
    BrowserWindow* active_window_if_any() const { return m_active_window; }
    BrowserWindow* non_private_window_if_any() const;

#if defined(LADYBIRD_HAS_SPARKLE)
    SoftwareUpdater* software_updater() { return m_software_updater.ptr(); }
#endif

    // The page that the user looks at, in the current tab of the active window, or in a window of an extension.
    WebContentView* active_view() const;
    Tab* active_tab() const { return m_active_window ? m_active_window->current_tab() : nullptr; }
    void update_reopen_recently_closed_actions() const;
    void update_actions_for_active_view() const;
    void update_vertical_tabs_action() const;

    enum class ForBrowserWindow : u8 {
        No,
        Yes,
    };
    QMenuBar* create_application_menu_bar(ForBrowserWindow);
    void add_global_application_actions(QWidget& parent);
    QSet<QKeySequence> shortcuts_for_window(QWidget const& window) const;
    void add_extension_window_actions(QWidget& parent);

    QMenu* bookmarks_menu() const { return m_bookmarks_menu; }
    QMenu* history_menu() const { return m_history_menu; }
    QMenu* inspect_menu() const { return m_inspect_menu; }
    QMenu* debug_menu() const { return m_debug_menu; }
    QMenu* help_menu() const { return m_help_menu; }

    QAction* new_tab_action() const { return m_new_tab_action; }
    QAction* new_window_action() const { return m_new_window_action; }
    QAction* new_private_window_action() const { return m_new_private_window_action; }
    QAction* reopen_recently_closed_tab_action() const { return m_reopen_recently_closed_tab_action; }
    QAction* search_tabs_action() const { return m_search_tabs_action; }

    QAction* open_settings_action() const { return m_open_settings_action; }
    QAction* open_downloads_action() const { return m_open_downloads_action; }
    QAction* open_extensions_action() const { return m_open_extensions_action; }
    QAction* view_source_action() const { return m_view_source_action; }

    QAction* navigate_back_action() const { return m_navigate_back_action; }
    QAction* navigate_forward_action() const { return m_navigate_forward_action; }
    QAction* navigate_home_action() const { return m_navigate_home_action; }
    QAction* reload_action() const { return m_reload_action; }
    QAction* reload_bypassing_cache_action() const { return m_reload_bypassing_cache_action; }

    QAction* find_in_page_action() const { return m_find_in_page_action; }

    QAction* zoom_in_action() const { return m_zoom_in_action; }
    QAction* zoom_out_action() const { return m_zoom_out_action; }
    QAction* reset_zoom_action() const { return m_reset_zoom_action; }

    QAction* cut_selection_action() const { return m_cut_selection_action; }
    QAction* copy_selection_action() const { return m_copy_selection_action; }
    QAction* paste_action() const { return m_paste_action; }
    QAction* paste_and_match_style_action() const { return m_paste_and_match_style_action; }
    QAction* select_all_action() const { return m_select_all_action; }

    QAction* report_website_issue_action() const { return m_report_website_issue_action; }
    QAction* quit_action() const { return m_quit_action; }

    virtual void set_clipboard_text(String, ClipboardType = ClipboardType::Text) override;
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;
    virtual bool supports_private_browsing_windows() const override { return true; }

private:
    class ActionSettingsObserver;

    explicit Application();

    void present_window(BrowserWindow&, WindowConfiguration const&, ShowWindow);
    ExtensionWindow& open_extension_window(URL::URL const&, String const& extension_name, WindowConfiguration const&);

    // The page settings the Hub had in effect when this process started.
    struct PageOptions {
        String user_agent;
        Web::NavigatorCompatibilityMode navigator_compatibility_mode;
        bool scripting_enabled { false };
        bool blocks_pop_ups { false };
        bool devtools_enabled { false };
    };
    void initialize_platform_actions(PageOptions const&);
    void for_each_application_shortcut(Function<void(QAction*, QList<QKeySequence> const&)> const&) const;
    virtual Vector<String> browser_shortcuts() const override;
    void create_application_actions(PageOptions const&);
    void create_view_actions();
    void create_history_actions();
    void create_debug_actions(PageOptions const&);
    void create_help_actions();

    void update_review_crash_reports_action();
    void update_devtools_action(bool enabled);
    void update_website_color_scheme_actions();

    void ask_next_window_to_close_for_private_session_restart();
    void finish_private_session_restart();
    void cancel_private_session_restart();

    void ask_next_window_to_close_for_quit();
    bool ask_windows_yet_to_agree_to_quit();
    void finish_quit();
    void cancel_quit();

    void will_create_event_loop(Main::Arguments&);
    void did_create_event_loop(Core::EventLoop&);

    virtual Optional<String> ui_font_family() const override;
    virtual Web::CSS::PreferredColorScheme interface_color_scheme() const override;
    void show_bookmark_popover();
    virtual Optional<String> system_font_family() const override;

    virtual OwnPtr<WebView::NotificationBackend> create_notification_backend() override;
    OwnPtr<WebView::MediaSessionPlatformBackend> create_media_session_platform_backend();
    virtual WebView::MediaSessionPlatformBackend* media_session_platform_backend() override;
    virtual void focus_view_from_notification(u64 view_id) override;
    virtual void open_url_in_new_tab_from_notification(URL::URL const&, Optional<u64> view_id, WebView::IsPrivate) override;

    virtual bool supports_picture_in_picture() const override { return true; }
    virtual void open_picture_in_picture_window(u64 view_id, u64 owner_view_id, Gfx::IntSize video_size) override;
    virtual void hide_picture_in_picture_window(u64 view_id) override;
    virtual void set_picture_in_picture_video_size(u64 view_id, Gfx::IntSize) override;
    virtual void close_picture_in_picture_window(u64 view_id) override;

    Vector<BookmarkItem::Bookmark> bookmarks_for_all_tabs_in_active_window() const;
    Tab* activate_tab_with_url(URL::URL const&, URL::ExcludeFragment) const;
    void activate_or_open_tab_with_url(URL::URL const&);

    BrowserWindow* window_of_view(u64 view_id) const;
    BrowserWindow* window_for_new_tab(Optional<u64> source_view_id, WebView::IsPrivate) const;
    virtual void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const override;
    virtual void open_urls_in_new_tabs(ReadonlySpan<URL::URL>) const override;
    virtual void open_url_in_new_window(URL::URL const&, WebView::IsPrivate) override;
    virtual void open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const override;
    virtual void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor, WebView::IsPrivate) override;

    virtual void resolve_external_url_handler(URL::URL const&, WebView::ExternalURLHandlerCallback) const override;

    virtual void ask_user_for_download_path(u64 request_id, ByteString const& file) const override;
    virtual void display_download_confirmation_dialog(StringView download_name, ByteString const& path) const override;
    virtual void display_error_dialog(StringView error_message) const override;

    // ^ApplicationCore
    virtual void view_state_did_change(RemoteView&) const override;
    virtual WebUIPages& web_ui_pages_for_hub() override { return web_ui_pages(); }
    virtual void extension_actions_changed(Vector<Hub::ExtensionAction>, bool has_loaded_extensions) override;
    virtual void extension_shortcuts_changed() override;
    virtual bool show_extension_popup(u64 view_id, u64 owner_view_id, String const& extension_id, Gfx::IntSize) override;
    virtual void resize_extension_popup(u64 view_id, Gfx::IntSize) override;
    virtual void close_extension_popup(u64 view_id) override;
    virtual void extension_popup_ready_to_show(u64 view_id) override;
    virtual bool open_extension_sidebar(u64 view_id, u64 window_key, String extension_id) override;
    virtual void set_extension_sidebar_visible(u64 view_id, bool visible) override;
    virtual void close_extension_sidebar(u64 view_id) override;
    virtual Optional<u64> reopen_closed_tab_for_extension(SessionWindowId) override;
    virtual void page_host_set_remote_layer(u64 page_host_id, Compositing::RemoteLayerHostHandle) override;
    virtual void show_extension_install_prompt(Hub::ExtensionInstallPrompt const&) override;
    virtual void show_extension_permission_prompt(Hub::ExtensionPermissionPrompt const&) override;
    virtual void close_extension_permission_prompt(u64 request_id) override;
    virtual void show_extension_notice(String const& title, String const& text) override;
    virtual void choose_extension_to_install() override;
    virtual void display_openssl_mismatch(String const& curl_openssl_version, String const& linked_openssl_version) override;
    void show_openssl_mismatch_card(BrowserWindow&);
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    virtual void display_update_check_result(WebView::UpdateCheckResult::Kind, Optional<String> const& version, Optional<URL::URL> const& release_notes, WebView::InstallMethod, WebView::UpdateCheckTrigger) override;
#endif
    virtual void open_file(String const& path) const override;

    virtual void crash_reports_changed() override;

    virtual bool supports_clipboard_type(ClipboardType) const override;
    Utf16String clipboard_text(ClipboardType) const;
    virtual void read_clipboard_text(ClipboardType type, Function<void(Utf16String)> callback) const override { callback(clipboard_text(type)); }

    Web::Clipboard::SystemClipboardItem clipboard_item() const;
    virtual void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)> callback) const override { callback(clipboard_item()); }

    virtual bool supports_system_menu_bar() const override;
    virtual bool supports_vertical_tabs() const override { return true; }
    virtual bool supports_color_themes() const override { return true; }
    virtual bool supports_horizontal_tab_min_width() const override { return true; }
    virtual bool supports_client_side_window_decorations() const override
    {
#if defined(AK_OS_MACOS)
        return false;
#else
        return true;
#endif
    }

    virtual bool platform_reports_scroll_momentum() const override;
    virtual bool platform_scrolls_elastically() const override;
    virtual bool platform_scrollbar_track_press_jumps() const override;
    virtual bool platform_scrollbars_always_shown() const override;
    virtual bool platform_prefers_reduced_motion() const override;
    virtual bool platform_prefers_more_contrast() const override;
    virtual Vector<String> platform_preferred_languages() const override;
    virtual Optional<Gfx::GpuDeviceIdentity> platform_presentation_gpu_device() const override;
    virtual Optional<Gfx::DrmRenderNode> platform_presentation_render_node() const override;
    virtual Vector<u64> platform_presentation_drm_format_modifiers() const override;

    virtual void update_tabs_display() const override;

    void rebuild_bookmarks_menu() const;
    void show_bookmark_context_menu(Gfx::IntPoint, Optional<BookmarkItem const&>, Optional<String const&> target_folder_id, Optional<String const&> parent_folder_id);
    NonnullRefPtr<BookmarkPromise> display_add_bookmark_dialog(Optional<String const&> target_folder_id = {}) const;
    NonnullRefPtr<BookmarkPromise> display_edit_bookmark_dialog(BookmarkItem const& current_bookmark, Optional<String const&> parent_folder_id) const;
    NonnullRefPtr<BookmarkPromise> display_add_bookmark_folder_dialog(Optional<String const&> default_title = {}, Optional<String const&> target_folder_id = {}) const;
    NonnullRefPtr<BookmarkPromise> display_edit_bookmark_folder_dialog(BookmarkItem const& current_folder, Optional<String const&> parent_folder_id) const;

    virtual void did_enable_devtools(u16 port) override;
    virtual void did_disable_devtools() override;
    virtual void did_change_gpu_painting(bool enabled) override;
    void update_cpu_painting_bars() const;
    virtual void on_recently_closed_entries_changed() const override;
    virtual void quit_for_signal() override;

    static Application* s_the;

    bool m_cpu_painting_bar_dismissed { false };

    // ^ApplicationCore
    virtual void create_platform_services() override;
    virtual Vector<ByteString> platform_urls_to_open() override;
    virtual Vector<ByteString> urls_opened_before_browser_started() const override;
    virtual bool user_wants_to_replace_unresponsive_browser() override;
    virtual void did_spawn_hub(Core::Process) override;
    virtual void did_receive_initial_state(Hub::InitialState&) override;
    virtual void did_connect_to_hub() override;
    Vector<WebView::ProcessSnapshot> process_snapshots();

    // NB: QApplication holds on to these by reference, so they must live as long as it does.
    Main::Arguments m_arguments_for_qt;

    Core::EventLoop* m_event_loop { nullptr };
    Core::Platform::ProcessStatistics m_ui_process_statistics;
#if defined(AK_OS_MACOS)
    OwnPtr<Core::TimeZoneWatcher> m_time_zone_watcher;
#endif
#if defined(LADYBIRD_HAS_SPARKLE)
    OwnPtr<SoftwareUpdater> m_software_updater;
#endif
    OwnPtr<Bookmarks> m_bookmarks;
    OwnPtr<BackgroundTabLoader> m_background_tab_loader;
    // NB: Declared after the stores and the bookmarks, so the pages that show them are gone first.
    OwnPtr<WebUIPages> m_web_ui_pages;
    OwnPtr<QApplication> m_application;

    // A widget owns the application menus and actions, including while no browser window is open.
    OwnPtr<QWidget> m_application_menu_owner;
    OwnPtr<ActionSettingsObserver> m_action_settings_observer;

    QMenu* m_bookmarks_menu { nullptr };
    QMenu* m_history_menu { nullptr };
    QMenu* m_inspect_menu { nullptr };
    QMenu* m_debug_menu { nullptr };
    QMenu* m_help_menu { nullptr };

    QAction* m_new_tab_action { nullptr };
    QAction* m_new_window_action { nullptr };
    QAction* m_new_private_window_action { nullptr };
    QAction* m_reopen_recently_closed_tab_action { nullptr };
    QAction* m_close_current_tab_action { nullptr };
    QAction* m_close_current_window_action { nullptr };

    QAction* m_open_next_tab_action { nullptr };
    QAction* m_open_previous_tab_action { nullptr };
    QAction* m_search_tabs_action { nullptr };

    QAction* m_open_file_action { nullptr };
    QAction* m_open_settings_action { nullptr };
    QAction* m_open_downloads_action { nullptr };
    QAction* m_open_extensions_action { nullptr };
    QAction* m_history_action { nullptr };
    QAction* m_clear_data_action { nullptr };

    QAction* m_navigate_back_action { nullptr };
    QAction* m_navigate_forward_action { nullptr };
    QAction* m_navigate_home_action { nullptr };
    QAction* m_reload_action { nullptr };
    QAction* m_reload_bypassing_cache_action { nullptr };
    QAction* m_stop_action { nullptr };

    QAction* m_focus_location_action { nullptr };
    QAction* m_move_focus_action { nullptr };

    QAction* m_toggle_sidebar_action { nullptr };
    QAction* m_toggle_menu_bar_action { nullptr };

    QAction* m_find_in_page_action { nullptr };
    QAction* m_find_next_action { nullptr };
    QAction* m_find_previous_action { nullptr };

    QAction* m_zoom_in_action { nullptr };
    QAction* m_zoom_out_action { nullptr };
    QAction* m_reset_zoom_action { nullptr };

    QAction* m_undo_action { nullptr };
    QAction* m_redo_action { nullptr };
    QAction* m_cut_selection_action { nullptr };
    QAction* m_copy_selection_action { nullptr };
    QAction* m_paste_action { nullptr };
    QAction* m_paste_and_match_style_action { nullptr };
    QAction* m_select_all_action { nullptr };

    QAction* m_view_source_action { nullptr };
    QAction* m_toggle_devtools_action { nullptr };
    QAction* m_open_task_manager_action { nullptr };

    QAction* m_show_compositor_layers_action { nullptr };
    QAction* m_show_tab_performance_monitor_action { nullptr };

    QAction* m_report_website_issue_action { nullptr };
    QAction* m_review_crash_reports_action { nullptr };

    QAction* m_quit_action { nullptr };

    QActionGroup* m_color_scheme_actions { nullptr };
    QActionGroup* m_contrast_actions { nullptr };
    QActionGroup* m_motion_actions { nullptr };

    HashMap<u64, NonnullOwnPtr<WebView::PictureInPictureWindow>> m_picture_in_picture_windows;
    OwnPtr<WebView::MediaSessionPlatformBackend> m_media_session_platform_backend;
    bool m_media_session_platform_backend_is_unavailable { false };
    BrowserWindow* m_active_window { nullptr };
    OwnPtr<ProcessManagerWindow> m_process_manager_window;
    OwnPtr<CompositorLayersWindow> m_compositor_layers_window;
    QPointer<WebContentView> m_view_picking_compositor_layer;

    bool m_private_session_restart_in_progress { false };
    bool m_quit_in_progress { false };
    bool m_quit_is_finishing { false };
    Vector<QPointer<QWidget>> m_windows_awaiting_quit_preflight;

#if defined(AK_OS_LINUX)
    void watch_for_replaced_installation();
    RefPtr<Core::FileWatcher> m_installation_watcher;
#endif
    enum class Restart : u8 {
        None,
        ByLadybird,
        ByUpdater,
    };
    Restart m_restart { Restart::None };
    bool m_installation_replaced { false };

    struct UpdateOffer {
        enum class Kind : u8 {
            UpdateAvailable,
            RestartAfterUpdate,
        };
        Kind kind { Kind::UpdateAvailable };
        String version;
        Optional<URL::URL> release_notes;
        WebView::InstallMethod install_method { WebView::InstallMethod::Source };
        bool is_debug { false };
    };
    void set_update_offer(Optional<UpdateOffer>);
    void show_automatic_update_offer();
    Optional<UpdateOffer> m_update_offer;
    RestartCommand m_restart_command;

    struct OpenSSLMismatch {
        String curl_openssl_version;
        String linked_openssl_version;
    };
    // Kept until a window shows it: on macOS, the last window can close while the system probe is still running.
    Optional<OpenSSLMismatch> m_openssl_mismatch_awaiting_window;
};

Web::Clipboard::SystemClipboardItem clipboard_item_from_mime_data(QMimeData const&);

}
