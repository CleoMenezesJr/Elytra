/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullOwnPtr.h>
#include <AK/Vector.h>
#include <LibCore/Process.h>
#include <LibMain/Main.h>
#include <LibURL/URL.h>
#include <UI/Gtk/BackgroundTabLoader.h>
#include <UI/Qt/ApplicationCore.h>

#include <adwaita.h>

namespace Ladybird {

class BrowserWindow;
class Tab;

// The GNOME frontend's application: the windows, the dialogs and the platform's preferences. What it keeps and what it
// says to the Hub, ApplicationCore does, as it does for every frontend.
class Application final : public ApplicationCore {
public:
    virtual void display_download_confirmation_dialog(StringView download_name, ByteString const& path) const override;
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<NonnullOwnPtr<Application>> create(Main::Arguments const&);
    static Application& the() { return static_cast<Application&>(ApplicationCore::the_core()); }
    static BackgroundTabLoader& background_tab_loader() { return the().m_background_tab_loader; }

    virtual ~Application() override;

    static WebView::BrowserOptions const& browser_options() { return the().m_browser_options; }

    Optional<int> exit_status_if_done() const { return m_exit_status_if_done; }
    ErrorOr<int> execute();

    AdwApplication* adw_application() const { return m_adw_application; }

    void open_popup_window(Web::HTML::WebViewHints const&, WebView::IsPrivate, u64 hub_view_id, double opener_scale_factor);
    BrowserWindow& new_window(Vector<URL::URL> const& initial_urls, WebView::IsPrivate = WebView::IsPrivate::No, Optional<u64> hub_view_id = {}, Optional<Web::HTML::PreparedNavigationDescriptor> initial_navigation = {});
    BrowserWindow* active_window() const { return m_active_window; }
    // Whether the windows' main menus have the debug menu, which the advanced settings turn on.
    bool has_debug_menu() const { return m_has_debug_actions; }
    // Closes every window, which ends the browser once the last one goes.
    void quit();
    BrowserWindow* non_private_window() const;
    Tab* active_tab() const;
    size_t window_count() const { return m_windows.size(); }
    BrowserWindow* window_for(GtkWindow*) const;
    // Reopens the tab or window that closed last, from the session of the window that asks.
    // Reopens the given closed tab or window, or else the one closed most recently, and gives the tab it activated.
    // A closed window comes back as a window of its own, or else in the given window.
    enum class ReopenClosedWindow {
        InNewWindow,
        InTargetWindow,
    };
    Tab* reopen_recently_closed_tab(BrowserWindow&, Optional<SessionWindowId> = {}, ReopenClosedWindow = ReopenClosedWindow::InNewWindow);
    // After the browser quit unexpectedly, a toast offers to restore the tabs that were open, as in the Qt frontend.
    void offer_to_restore_unexpectedly_closed_tabs();
    // Downloads that cannot be resumed stop with the browser, which asks the user first. The others pause.
    void confirm_stop_active_downloads(Function<void(bool)> on_answer);
    // Brings every window's ways to reopen closed tabs up to date. A window calls it as it records a closed tab, which
    // the session store would only tell of once it has written it out.
    void update_reopen_closed_tab_actions() const;
    virtual void on_recently_closed_entries_changed() const override;

    // Brings back the windows that the last run left open, as the session settings say. Returns the frontmost one.
    BrowserWindow* restore_previous_session();
    // On a private launch, the regular session comes back with the first regular window, as the Qt frontend means to.
    void restore_previous_session_with_first_regular_window() { m_regular_session_waits_for_window = true; }
    // Opens the URLs that the browser was started with in a window that the session brought back.
    void open_startup_tabs(BrowserWindow&, Vector<URL::URL> const&);

    template<typename Callback>
    void for_each_window(Callback callback) const
    {
        for (auto& window : m_windows)
            callback(*window);
    }

private:
    Application();

    BrowserWindow* window_of_view(u64 view_id) const;
    BrowserWindow* window_for_new_tab(Optional<u64> source_view_id, WebView::IsPrivate) const;
    void window_became_active(BrowserWindow&);
    void window_was_destroyed(BrowserWindow&);

    void will_create_event_loop(Main::Arguments&);
    void did_create_event_loop(Core::EventLoop&);

    // ^ApplicationCore
    virtual Optional<String> ui_font_family() const override;
    virtual Web::CSS::PreferredColorScheme interface_color_scheme() const override;
    virtual Optional<String> system_font_family() const override { return ui_font_family(); }
    virtual bool supports_picture_in_picture() const override { return true; }
    virtual bool supports_clipboard_type(ClipboardType) const override { return true; }
    virtual bool supports_system_menu_bar() const override { return false; }
    virtual bool supports_vertical_tabs() const override { return true; }
    // NB: GNOME's accent color colors the interface and the pages, so the browser's own themes have no place.
    virtual bool supports_color_themes() const override { return false; }
    // NB: AdwTabBar sizes its tabs itself, and lets them shrink only so far before it scrolls them.
    virtual bool supports_horizontal_tab_min_width() const override { return false; }
    virtual bool supports_private_browsing_windows() const override { return true; }
    // NB: libadwaita always draws the window's own decorations, so there is nothing for the user to choose.
    virtual bool supports_client_side_window_decorations() const override { return false; }
    virtual bool platform_reports_scroll_momentum() const override { return false; }
    virtual bool platform_scrolls_elastically() const override { return false; }
    virtual bool platform_scrollbar_track_press_jumps() const override;
    virtual bool platform_scrollbars_always_shown() const override;
    virtual bool platform_prefers_reduced_motion() const override;
    virtual bool platform_prefers_more_contrast() const override;
    virtual Vector<String> platform_preferred_languages() const override;
    virtual Optional<Gfx::GpuDeviceIdentity> platform_presentation_gpu_device() const override { return {}; }
    virtual Optional<Gfx::DrmRenderNode> platform_presentation_render_node() const override { return {}; }
    virtual Vector<u64> platform_presentation_drm_format_modifiers() const override { return {}; }

    // ^WebView::AutocompleteHost
    virtual void resolve_external_url_handler(URL::URL const&, WebView::ExternalURLHandlerCallback) const override;

    // ^ApplicationCore
    virtual void create_platform_services() override;
    virtual void quit_for_signal() override;
    virtual bool user_wants_to_replace_unresponsive_browser() override;
    virtual void did_spawn_hub(Core::Process) override;
    virtual void did_connect_to_hub() override;
    virtual void did_receive_initial_state(Hub::InitialState&) override;
    virtual Vector<String> browser_shortcuts() const override;

    virtual void open_view_in_new_tab(u64 view_id, Optional<u64> source_view_id, WebView::IsPrivate, Web::HTML::ActivateTab) override;
    virtual void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const override;
    virtual void open_urls_in_new_tabs(ReadonlySpan<URL::URL>) const override;
    virtual void open_url_in_new_window(URL::URL const&, WebView::IsPrivate) override;
    virtual void open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const override;
    virtual void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor, WebView::IsPrivate) override;
    virtual void open_file(String const& path) const override;

    virtual void set_clipboard_text(String, ClipboardType) override;
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;
    virtual void read_clipboard_text(ClipboardType, Function<void(Utf16String)>) const override;
    virtual void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)>) const override;

    virtual void update_tabs_display() const override;
    virtual void view_state_did_change(RemoteView&) const override;

    virtual void did_enable_devtools(u16 port) override;
    virtual void did_disable_devtools() override;
    virtual void did_change_gpu_painting(bool enabled) override { m_gpu_painting_enabled = enabled; }

    virtual void ask_user_for_download_path(u64 request_id, ByteString const& file) const override;
    virtual void display_error_dialog(StringView error_message) const override;
    virtual void display_openssl_mismatch(String const& curl_openssl_version, String const& linked_openssl_version) override;
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    virtual void display_update_check_result(WebView::UpdateCheckResult::Kind, Optional<String> const&, Optional<URL::URL> const&, WebView::InstallMethod, WebView::UpdateCheckTrigger) override { }
#endif

    virtual void open_picture_in_picture_window(u64 view_id, u64 owner_view_id, Gfx::IntSize video_size) override;
    virtual void hide_picture_in_picture_window(u64 view_id) override;
    virtual void set_picture_in_picture_video_size(u64 view_id, Gfx::IntSize video_size) override;
    virtual void close_picture_in_picture_window(u64 view_id) override;

    // The desktop's media controls reach the page's media session over MPRIS.
    virtual WebView::MediaSessionPlatformBackend* media_session_platform_backend() override;
    virtual OwnPtr<WebView::NotificationBackend> create_notification_backend() override;
    virtual void focus_view_from_notification(u64 view_id) override;
    virtual void open_url_in_new_tab_from_notification(URL::URL const&, Optional<u64> view_id, WebView::IsPrivate) override;

    virtual WebUIPages& web_ui_pages_for_hub() override;

    // The extensions' actions, popups and prompts, which the windows show as GNOME Web does.
    virtual void extension_actions_changed(Vector<Hub::ExtensionAction>, bool has_loaded_extensions) override;
    virtual bool show_extension_popup(u64 view_id, u64 owner_view_id, String const& extension_id, Gfx::IntSize) override;
    virtual void resize_extension_popup(u64 view_id, Gfx::IntSize) override;
    virtual void close_extension_popup(u64 view_id) override;
    virtual void extension_popup_ready_to_show(u64 view_id) override;
    virtual void show_extension_install_prompt(Hub::ExtensionInstallPrompt const&) override;
    virtual void show_extension_permission_prompt(Hub::ExtensionPermissionPrompt const&) override;
    virtual void close_extension_permission_prompt(u64 request_id) override;
    virtual Optional<u64> reopen_closed_tab_for_extension(SessionWindowId) override;
    virtual void do_window_request(WebView::WindowRequest const&, Function<void(Optional<String> error, Optional<u64> window_key)> on_done) override;
    virtual void show_extension_notice(String const& title, String const& text) override;
    virtual void choose_extension_to_install() override;

    GtkWindow* parent_for_dialogs() const;

    Main::Arguments m_arguments;
    Core::EventLoop* m_event_loop { nullptr };
    AdwApplication* m_adw_application { nullptr };
    Optional<Core::Process> m_hub_process;
    OwnPtr<WebUIPages> m_web_ui_pages;

    BrowserWindow& add_window(WebView::IsPrivate, Optional<SessionWindowId> restored_window_id = {});

    // Quitting asks the pages of every window, then about the downloads, before anything closes.
    void ask_windows_to_quit(Vector<GtkWindow*>);
    void finish_quit();
    bool m_quit_is_being_asked { false };
    bool m_quit_is_finishing { false };

    // NB: The tabs tell the loader that they go, so it outlives the windows.
    BackgroundTabLoader m_background_tab_loader;
    Vector<NonnullOwnPtr<BrowserWindow>> m_windows;
    BrowserWindow* m_active_window { nullptr };
    OwnPtr<WebView::MediaSessionPlatformBackend> m_media_session_platform_backend;
    HashMap<u64, NonnullOwnPtr<WebView::PictureInPictureWindow>> m_picture_in_picture_windows;
    bool m_regular_session_waits_for_window { false };
    bool m_media_session_platform_backend_is_unavailable { false };
    bool m_has_debug_actions { false };
};

}
