/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/NonnullRefPtr.h>
#include <AK/OwnPtr.h>
#include <AK/Time.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibCore/Process.h>
#include <LibMain/Main.h>
#include <LibGfx/DrmRenderNode.h>
#include <LibGfx/GpuDeviceIdentity.h>
#include <LibGfx/Size.h>
#include <LibURL/URL.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Application.h>
#include <LibWebView/Autocomplete.h>
#include <LibWebView/CaptureAuthorizer.h>
#include <LibWebView/DefaultBrowser.h>
#include <LibWebView/ExternalURLHandler.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/Settings.h>
#include <LibWebView/SpellChecker.h>
#include <LibWebView/Translator.h>
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
#    include <LibWebView/UpdateCheck.h>
#endif
#include <LibWebView/ExtensionTabs.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/RemoteViewHost.h>
#include <UI/Qt/SessionStore.h>

namespace Ladybird {

// What the browser application keeps and serves, whichever toolkit the UI is made with: the stores of the profile, the
// platform services that the Hub asks the UI for, and the location bar's suggestions. Each frontend's Application
// derives from it, and makes the windows, menus and dialogs that show these.
class RemoteView;
class WebUIPages;

class ApplicationCore
    : public WebView::AutocompleteHost
    , public RemoteViewHost {
    friend class HubConnection;
    friend class RemoteDownloads;

public:
    using ClipboardType = WebView::Application::ClipboardType;

    static ApplicationCore& the_core() { return *s_the_core; }

    virtual ~ApplicationCore() override;

    static ErrorOr<ByteString> hub_executable_path();

    // What the UI tells the Hub of itself, which the Hub hears again whenever it changes.
    Hub::UIInfo current_ui_info() const;
    void send_ui_info() const;
    // The user may have changed what the system allows the browser in its settings meanwhile.
    void application_did_become_active();

    Optional<u16> devtools_port() const { return m_devtools_port; }

    static WebView::Settings& settings() { return *s_the_core->m_settings; }

    // How the browser was started, which about:version shows.
    String const& command_line() const { return m_command_line; }
    static BookmarkStore& bookmark_store() { return *s_the_core->m_bookmark_store; }

    // The windows and tabs of each kind of window, which this run keeps for the next one unless they are private.
    static SessionStore& session_store(WebView::IsPrivate);
    SessionLaunchPolicy launch_restore_policy() const;

    // Browsing history and the favicons it, the bookmarks and the open tabs show. Private windows keep no history.
    static WebView::HistoryStore& history_store() { return *s_the_core->m_history_store; }
    static WebView::FaviconStore& favicon_store(WebView::IsPrivate);
    void remove_unreferenced_favicons(HashTable<String> referenced_hashes);
    void did_clear_history_since(UnixDateTime);

    virtual bool has_translator() const { return m_translator != nullptr; }
    WebView::Translator* translator() { return m_translator.ptr(); }
    WebView::SpellChecker* spell_checker() { return m_spell_checker.ptr(); }
    WebView::CaptureAuthorizer* capture_authorizer() { return m_capture_authorizer.ptr(); }
    WebView::DefaultBrowser* default_browser() { return m_default_browser.ptr(); }

    // The location bars make their suggestions from the history, and from the search engine through the Hub.
    virtual WebView::AutocompleteService& autocomplete_service() override { return *m_autocomplete_service; }
    virtual WebView::Settings& autocomplete_settings() override { return *m_settings; }
    virtual Function<void()> fetch_remote_suggestions(WebView::SearchEngine const&, String const& query, WebView::IsPrivate, Function<void(RemoteResponse)>) override;

    // The Hub names the platform's handlers of external URLs by an ID that the UI hands out.
    void resolve_external_url_handler_for_hub(u64 request_id, URL::URL const&);
    void launch_external_url(u64 handler_id, u64 request_id, URL::URL const&);
    void release_external_url_handler(u64 handler_id);

    // ^RemoteViewHost
    virtual BookmarkStore& bookmark_store_for_views() override { return bookmark_store(); }
    virtual WebView::HistoryStore& history_store_for_views() override { return history_store(); }
    virtual SessionStore& session_store_for_views(WebView::IsPrivate is_private) override { return session_store(is_private); }
    virtual WebView::FaviconStore& favicon_store_for_views(WebView::IsPrivate is_private) override { return favicon_store(is_private); }
    virtual WebView::Settings& settings_for_views() override { return settings(); }
    virtual void copy_text_to_clipboard_for_view(String text) override { set_clipboard_text(move(text), ClipboardType::Text); }
    virtual void show_error_dialog_for_view(StringView error_message) override { display_error_dialog(error_message); }

    Function<void(Vector<URL::URL> const&)> on_new_tab;
    Function<void(Vector<URL::URL> const&, WebView::IsPrivate)> on_new_window;
    virtual void resolve_external_url_handler_for_view(URL::URL const& url, WebView::ExternalURLHandlerCallback callback) override { resolve_external_url_handler(url, move(callback)); }

protected:
    ApplicationCore();

    // Starts the Hub, and takes the profile's state from it. Each frontend calls it once its event loop exists.
    ErrorOr<void> connect_to_hub(Main::Arguments const&);

    // The platform's translator, spell checker, capture authorizer and default browser, as the frontend makes them.
    virtual void create_platform_services() { }
    // URLs the platform asked the browser to open in some other way than on the command line.
    virtual Vector<ByteString> platform_urls_to_open() { return {}; }
    virtual Vector<ByteString> urls_opened_before_browser_started() const { return {}; }
    // Another browser holds the profile and doesn't answer. The user may end it to start in its place.
    virtual bool user_wants_to_replace_unresponsive_browser() { return false; }
    virtual void did_spawn_hub(Core::Process) { }
    // The Hub has answered with the profile's state, and the stores are open.
    virtual void did_receive_initial_state(Hub::InitialState&) { }
    virtual void did_connect_to_hub() { }

    WebView::BrowserOptions m_browser_options;
    Optional<int> m_exit_status_if_done;

    // The shortcuts of the browser's own commands, which extensions cannot take, in the Hub's notation.
    virtual Vector<String> browser_shortcuts() const { return {}; }

    // What the UI tells the Hub of itself and of the platform, in current_ui_info().
    virtual Optional<String> ui_font_family() const = 0;
    virtual Web::CSS::PreferredColorScheme interface_color_scheme() const = 0;
    virtual Optional<String> system_font_family() const = 0;
    virtual bool supports_picture_in_picture() const = 0;
    virtual bool supports_clipboard_type(ClipboardType) const = 0;
    virtual bool supports_system_menu_bar() const = 0;
    virtual bool supports_vertical_tabs() const = 0;
    virtual bool supports_color_themes() const = 0;
    virtual bool supports_horizontal_tab_min_width() const = 0;
    virtual bool supports_private_browsing_windows() const = 0;
    virtual bool supports_client_side_window_decorations() const = 0;
    virtual bool platform_reports_scroll_momentum() const = 0;
    virtual bool platform_scrolls_elastically() const = 0;
    virtual bool platform_scrollbar_track_press_jumps() const = 0;
    virtual bool platform_scrollbars_always_shown() const = 0;
    virtual bool platform_prefers_reduced_motion() const = 0;
    virtual bool platform_prefers_more_contrast() const = 0;
    virtual Vector<String> platform_preferred_languages() const = 0;
    virtual Optional<Gfx::GpuDeviceIdentity> platform_presentation_gpu_device() const = 0;
    virtual Optional<Gfx::DrmRenderNode> platform_presentation_render_node() const = 0;
    virtual Vector<u64> platform_presentation_drm_format_modifiers() const = 0;

    RefPtr<HubConnection> m_hub_connection;
    Optional<u16> m_devtools_port;
    bool m_gpu_painting_enabled { true };
    bool m_profile_is_temporary { false };

    void create_session_store(ByteString const& data_directory, bool persists_sessions);
    void create_history_store(ByteString const& data_directory, bool uses_sql_database);

    // What the frontend shows of the recently closed tabs and windows follows the session store.
    virtual void on_recently_closed_entries_changed() const { }
    // A run stopped by SIGINT or SIGTERM ends like a quit.
    virtual void quit_for_signal() { }
    // Does a request of extensions for the tabs and windows, and answers it once it did. A frontend that has no windows
    // for extensions to ask about answers that it can't.
    virtual void do_window_request(WebView::WindowRequest const&, Function<void(Optional<String> error, Optional<u64> window_key)> on_done)
    {
        on_done("Windows are not supported"_string, {});
    }

    // What the Hub asks of the UI, which each frontend does with its own windows, tabs and dialogs.
    virtual void open_view_in_new_tab(u64 view_id, Optional<u64> source_view_id, WebView::IsPrivate, Web::HTML::ActivateTab) = 0;
    virtual void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const = 0;
    virtual void open_urls_in_new_tabs(ReadonlySpan<URL::URL>) const = 0;
    virtual void open_url_in_new_window(URL::URL const&, WebView::IsPrivate) = 0;
    virtual void open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab, Optional<u64> source_view_id, WebView::IsPrivate) const = 0;
    virtual void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor, WebView::IsPrivate) = 0;
    virtual void open_file(String const& path) const = 0;

    virtual void set_clipboard_text(String, ClipboardType) = 0;
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) = 0;
    // Some toolkits read the clipboard only asynchronously, so the answer comes in the callback.
    virtual void read_clipboard_text(ClipboardType, Function<void(Utf16String)>) const = 0;
    virtual void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)>) const = 0;

    virtual void update_tabs_display() const = 0;
    // The view's state changed. The frontend's application actions follow the active view.
    virtual void view_state_did_change(RemoteView&) const = 0;

    virtual void did_enable_devtools(u16 port) = 0;
    virtual void did_disable_devtools() = 0;
    virtual void did_change_gpu_painting(bool enabled) = 0;

    virtual void ask_user_for_download_path(u64 request_id, ByteString const& file) const = 0;
    virtual void display_download_confirmation_dialog(StringView download_name, ByteString const& path) const = 0;
    virtual void display_error_dialog(StringView error_message) const = 0;
    virtual void display_openssl_mismatch(String const& curl_openssl_version, String const& linked_openssl_version) = 0;
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    virtual void display_update_check_result(WebView::UpdateCheckResult::Kind, Optional<String> const& version, Optional<URL::URL> const& release_notes, WebView::InstallMethod, WebView::UpdateCheckTrigger) = 0;
#endif

    virtual void open_picture_in_picture_window(u64 view_id, u64 owner_view_id, Gfx::IntSize video_size) = 0;
    virtual void hide_picture_in_picture_window(u64 view_id) = 0;
    virtual void set_picture_in_picture_video_size(u64 view_id, Gfx::IntSize) = 0;
    virtual void close_picture_in_picture_window(u64 view_id) = 0;

    virtual WebView::MediaSessionPlatformBackend* media_session_platform_backend() = 0;
    // The platform's notifications, which tell the Hub what happens to each one.
    WebView::NotificationBackend& notification_backend();
    virtual OwnPtr<WebView::NotificationBackend> create_notification_backend() { return {}; }
    virtual void focus_view_from_notification(u64 view_id) = 0;
    virtual void open_url_in_new_tab_from_notification(URL::URL const&, Optional<u64> view_id, WebView::IsPrivate) = 0;

    virtual WebUIPages& web_ui_pages_for_hub() = 0;

    // The extensions' toolbar actions, popups and prompts.
    virtual void extension_actions_changed(Vector<Hub::ExtensionAction>, bool has_loaded_extensions) = 0;
    // The windows take the shortcuts that extensions were given, from HubConnection::extension_shortcuts().
    virtual void extension_shortcuts_changed() { }
    // Returns false when the popup's owner is no longer the tab its window shows, so the Hub dismisses it.
    virtual bool show_extension_popup(u64 view_id, u64 owner_view_id, String const& extension_id, Gfx::IntSize) = 0;
    virtual void resize_extension_popup(u64 view_id, Gfx::IntSize) = 0;
    virtual void close_extension_popup(u64 view_id) = 0;
    // The popup's page is ready to be seen. A frontend that shows a popup at once has nothing more to do.
    virtual void extension_popup_ready_to_show(u64) { }
    // The extensions' sidebars, in the window that the Hub names by its key. A frontend without them returns false, and
    // the Hub lets go of the sidebar's view.
    virtual bool open_extension_sidebar(u64, u64, String) { return false; }
    virtual void set_extension_sidebar_visible(u64, bool) { }
    virtual void close_extension_sidebar(u64) { }
    // Reopens a tab that was closed alone, for an extension, and gives the view that shows it.
    virtual Optional<u64> reopen_closed_tab_for_extension(SessionWindowId) { return {}; }
    // The page host's remote layer, where the frontend shows the pages of its tabs in a layer of the system's.
    virtual void page_host_set_remote_layer(u64, Compositing::RemoteLayerHostHandle) { }
    virtual void show_extension_install_prompt(Hub::ExtensionInstallPrompt const&) = 0;
    // An extension asks for optional permissions. The frontend answers the Hub, and a prompt that goes unanswered denies.
    virtual void show_extension_permission_prompt(Hub::ExtensionPermissionPrompt const&) = 0;
    virtual void close_extension_permission_prompt(u64 request_id) = 0;
    virtual void show_extension_notice(String const& title, String const& text) = 0;
    virtual void choose_extension_to_install() = 0;

    OwnPtr<WebView::Translator> m_translator;
    OwnPtr<WebView::SpellChecker> m_spell_checker;
    OwnPtr<WebView::CaptureAuthorizer> m_capture_authorizer;
    OwnPtr<WebView::DefaultBrowser> m_default_browser;
    OwnPtr<WebView::Settings> m_settings;
    OwnPtr<SessionStore> m_session_store;
    OwnPtr<SessionStore> m_private_session_store;
    OwnPtr<WebView::FaviconStore> m_favicon_store;
    OwnPtr<WebView::FaviconStore> m_private_favicon_store;
    OwnPtr<BookmarkStore> m_bookmark_store;
    OwnPtr<WebView::HistoryStore> m_history_store;
    OwnPtr<WebView::AutocompleteService> m_autocomplete_service;

protected:
    String m_command_line;
    // The frontends take these back at teardown, as no event loop runs the handlers by then.
    Vector<int> m_session_signal_handlers;

private:
    bool m_should_remove_unreferenced_favicons { false };

private:
    static ApplicationCore* s_the_core;

    OwnPtr<WebView::NotificationBackend> m_notification_backend;
    HashMap<u64, NonnullRefPtr<WebView::ExternalURLHandler>> m_external_url_handlers;
    u64 m_next_external_url_handler_id { 1 };
};

}
