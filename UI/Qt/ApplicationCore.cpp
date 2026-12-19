/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/Hex.h>
#include <AK/LexicalPath.h>
#include <LibCore/EventLoop.h>
#include <LibCore/GeolocationProvider.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibDatabase/Database.h>
#include <LibHTTP/HeaderList.h>
#include <LibIPC/Encoder.h>
#include <LibIPC/Message.h>
#include <LibIPC/Transport.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/AutocompleteService.h>
#include <LibWebView/BrowserProcess.h>
#include <LibWebView/CrashReport.h>
#include <LibWebView/CrashReportStore.h>
#include <LibWebView/ExtensionPlaces.h>
#include <LibWebView/NoOpNotificationBackend.h>
#include <LibWebView/NotificationBackend.h>
#include <LibWebView/ReportSubmission.h>
#include <LibWebView/Utilities.h>
#include <UI/Qt/ApplicationCore.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/RemoteDownloads.h>

#if defined(AK_OS_MACOS)
#    include <LibCore/MachPort.h>
#    include <LibIPC/MachBootstrapListener.h>
#    include <LibIPC/TransportBootstrapMach.h>
#endif

#if defined(AK_OS_WINDOWS)
#    include <LibFileSystem/FileSystem.h>
#    include <LibIPC/HandleBroker.h>
#else
#    include <signal.h>
#endif

namespace Ladybird {

ApplicationCore* ApplicationCore::s_the_core = nullptr;

ApplicationCore::ApplicationCore()
{
    VERIFY(!s_the_core);
    s_the_core = this;
}

ApplicationCore::~ApplicationCore()
{
    s_the_core = nullptr;
}

Hub::UIInfo ApplicationCore::current_ui_info() const
{
    Hub::UIInfo info;
    info.browser_shortcuts = browser_shortcuts();
    info.ui_font_family = ui_font_family();
    info.system_font_family = system_font_family();
    info.interface_color_scheme = interface_color_scheme();
    info.supports_picture_in_picture = supports_picture_in_picture();
    info.has_location_source = Core::GeolocationProvider::is_available();
    // NB: The Hub reads this before it first asks for a position, which is long before the UI's provider could tell it.
    if (info.has_location_source) {
        if (auto provider = Core::GeolocationProvider::create(); !provider.is_error())
            info.location_authorization = provider.value()->authorization();
    }
    info.has_translator = has_translator();
    info.has_spell_checker = m_spell_checker != nullptr;
    info.spell_checker_learns_for_every_tag = m_spell_checker && m_spell_checker->learns_for_every_tag();
    info.spell_checker_can_suggest = m_spell_checker && m_spell_checker->can_suggest();
    if (m_capture_authorizer) {
        info.microphone_authorization = m_capture_authorizer->authorization(WebView::CaptureDevice::Microphone);
        info.camera_authorization = m_capture_authorizer->authorization(WebView::CaptureDevice::Camera);
    }
    info.supports_selection_clipboard = supports_clipboard_type(ClipboardType::Selection);
    info.supports_system_menu_bar = supports_system_menu_bar();
    info.supports_vertical_tabs = supports_vertical_tabs();
    info.supports_color_themes = supports_color_themes();
    info.supports_horizontal_tab_min_width = supports_horizontal_tab_min_width();
    info.supports_private_browsing_windows = supports_private_browsing_windows();
    info.supports_client_side_window_decorations = supports_client_side_window_decorations();
    info.reports_scroll_momentum = platform_reports_scroll_momentum();
    info.scrolls_elastically = platform_scrolls_elastically();
    info.scrollbar_track_press_jumps = platform_scrollbar_track_press_jumps();
    info.scrollbars_always_shown = platform_scrollbars_always_shown();
    info.prefers_reduced_motion = platform_prefers_reduced_motion();
    info.prefers_more_contrast = platform_prefers_more_contrast();
    info.preferred_languages = platform_preferred_languages();
    info.presentation_gpu_device = platform_presentation_gpu_device();
    info.presentation_render_node = platform_presentation_render_node();
    info.presentation_drm_format_modifiers = platform_presentation_drm_format_modifiers();
    return info;
}

WebView::NotificationBackend& ApplicationCore::notification_backend()
{
    if (m_notification_backend)
        return *m_notification_backend;

    m_notification_backend = create_notification_backend();
    if (!m_notification_backend)
        m_notification_backend = make<WebView::NoOpNotificationBackend>();
    m_notification_backend->on_shown = [](u64 id) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_notification_shown(id);
    };
    m_notification_backend->on_failed = [](u64 id) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_notification_failed(id);
    };
    m_notification_backend->on_clicked = [](u64 id) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_notification_clicked(id);
    };
    m_notification_backend->on_closed = [](u64 id, WebView::NotificationBackend::ByUser by_user) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_notification_closed(id, by_user == WebView::NotificationBackend::ByUser::Yes);
    };
    return *m_notification_backend;
}

void ApplicationCore::send_ui_info() const
{
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_ui_info_changed(current_ui_info());
}

void ApplicationCore::application_did_become_active()
{
    auto* hub = HubConnection::the_if_connected();
    if (m_capture_authorizer && hub) {
        for (auto device : { WebView::CaptureDevice::Microphone, WebView::CaptureDevice::Camera })
            hub->async_capture_authorization_changed(device, m_capture_authorizer->authorization(device));
    }
    if (m_default_browser)
        m_default_browser->refresh();
}

#if defined(AK_OS_MACOS)
// What the Hub gets its end of the connection from. The thread that answers the Hub can outlive connecting.
struct HubBootstrap : public AtomicRefCounted<HubBootstrap> {
    IPC::TransportBootstrapMachServer server;
};
#endif

ErrorOr<ByteString> ApplicationCore::hub_executable_path()
{
    for (auto const& path : TRY(WebView::get_paths_for_helper_process("ladybird-hub"sv))) {
#if defined(AK_OS_WINDOWS)
        if (FileSystem::exists(path))
            return path;
#else
        if (!Core::System::access(path, X_OK).is_error())
            return path;
#endif
    }
    return Error::from_string_literal("Unable to find the Hub");
}

ErrorOr<void> ApplicationCore::connect_to_hub(Main::Arguments const& arguments)
{
    auto hub_path = TRY(hub_executable_path());
#if defined(AK_OS_LINUX)
    auto hub_executable = WebView::open_helper_executable(hub_path);
#endif

    create_platform_services();

    IPC::MessageBuffer ui_info_buffer;
    IPC::Encoder encoder { ui_info_buffer };
    TRY(encoder.encode(current_ui_info()));

    Vector<ByteString> hub_arguments;
    for (auto argument : arguments.strings.slice(1))
        hub_arguments.append(argument);
    hub_arguments.extend(platform_urls_to_open());
    // FIXME: Pass the Hub's options before any "--" in the browser arguments so the Hub doesn't treat them as URLs.
    hub_arguments.append(ByteString::formatted("--ui-info={}", encode_hex(ui_info_buffer.data().span())));
    hub_arguments.append(ByteString::formatted("--ui-pid={}", Core::System::getpid()));

#if defined(AK_OS_MACOS)
    // NB: This must answer while the main thread waits for the Hub to initialize, so it answers on its own thread.
    //     Every round uses the same server, as its name cannot be registered again right after it was let go of.
    auto hub_bootstrap = adopt_ref(*new HubBootstrap);
    IPC::MachBootstrapListener bootstrap_listener { WebView::mach_server_name_for_process("Ladybird-UI"sv, Core::System::getpid()) };
    if (!bootstrap_listener.is_initialized())
        return Error::from_string_literal("Unable to start the Mach server for the Hub");
    bootstrap_listener.on_bootstrap_request = [hub_bootstrap](IPC::MachBootstrapListener::BootstrapRequest request) {
        if (auto result = hub_bootstrap->server.handle_bootstrap_request(request.pid, move(request.reply_port)); result.is_error())
            dbgln("Unable to bootstrap the Hub: {}", result.error());
    };
    hub_arguments.append(ByteString::formatted("--ui-mach-server={}", bootstrap_listener.server_port_name()));
#endif

    // NB: A browser that is already running for the profile takes what we were asked to open. One that does not answer
    //     can be ended to start in its place, which is for the user to decide.
    Optional<Hub::InitialState> initial_state;
    // NB: The user agrees to end the browser that they were asked about. One that started after that, as when another
    //     launch replaced the first one meanwhile, is not ended without asking again.
    Optional<UnixDateTime> replace_browser_from_before;
    while (!initial_state.has_value()) {
        auto round_arguments = hub_arguments;
        if (replace_browser_from_before.has_value())
            round_arguments.append(ByteString::formatted("--replace-unresponsive-browser-from-before={}", replace_browser_from_before->milliseconds_since_epoch()));
        round_arguments.extend(urls_opened_before_browser_started());
        // NB: A browser that this round finds unresponsive was there before the round began.
        [[maybe_unused]] auto time_before_round = UnixDateTime::now();

        Core::ProcessSpawnOptions spawn_options {
            .name = "ladybird-hub"sv,
            .executable = hub_path,
            .arguments = round_arguments,
        };
#if defined(AK_OS_LINUX)
        if (hub_executable.is_valid())
            spawn_options.executable_fd = hub_executable.fd();
#endif

#if defined(AK_OS_MACOS)
        auto port_a_recv = TRY(Core::MachPort::create_with_right(Core::MachPort::PortRight::Receive));
        auto port_a_send = TRY(port_a_recv.insert_right(Core::MachPort::MessageRight::MakeSend));
        auto port_b_recv = TRY(Core::MachPort::create_with_right(Core::MachPort::PortRight::Receive));
        auto port_b_send = TRY(port_b_recv.insert_right(Core::MachPort::MessageRight::MakeSend));

        // The Hub may receive startup messages before it has constructed its transport.
        IPC::Transport::raise_receive_queue_limit(port_b_recv);

        auto transport = TRY(IPC::Transport::create(move(port_a_recv), move(port_b_send)));

        Optional<Core::Process> spawned_process;
        {
            MutexLocker child_registration_locker(hub_bootstrap->server.child_registration_lock());
            spawned_process = TRY(Core::Process::spawn(spawn_options));
            hub_bootstrap->server.register_child_transport(spawned_process->pid(), IPC::TransportBootstrapMachPorts { move(port_b_recv), move(port_a_send) });
        }
        auto process = spawned_process.release_value();
#elif defined(AK_OS_WINDOWS)
        auto channel = TRY(Core::System::duplex_pipe());
        auto broker_channel = TRY(Core::System::duplex_pipe());

        spawn_options.inherited_handles.append({ "ipc"sv, channel[1] });
        spawn_options.inherited_handles.append({ "ui-handle-broker"sv, broker_channel[0] });
        spawn_options.new_process_group = true;
        spawn_options.without_console = GetConsoleWindow() == nullptr;
        auto process = TRY(Core::Process::spawn(spawn_options));
        channel[1].close();
        broker_channel[0].close();

        IPC::HandleBroker::install(TRY(IPC::HandleBrokerClient::create(move(broker_channel[1]))));
        auto transport_or_error = IPC::Transport::adopt_pipe(move(channel[0]));
        if (transport_or_error.is_error()) {
            m_exit_status_if_done = TRY(process.wait_for_termination());
            return {};
        }
        auto transport = transport_or_error.release_value();
#else
        auto sockets = TRY(Core::System::socketpair(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC, 0));

        spawn_options.inherited_handles.append({ "ipc"sv, sockets[1] });
        auto process = TRY(Core::Process::spawn(spawn_options));
        sockets[1].close();

        auto transport = TRY(IPC::Transport::adopt_socket(move(sockets[0])));
#endif
        m_hub_connection = adopt_ref(*new HubConnection(move(transport)));

        // The Hub can find that there is nothing for us to do, as when another process has this profile and takes our
        // URLs, or when asked for its usage. It ends right away then, and how it ended is how we end.
        auto state_or_error = m_hub_connection->try_initialize();
        if (!state_or_error.is_error()) {
            initial_state = state_or_error.release_value();
            did_spawn_hub(move(process));
            break;
        }

        m_hub_connection = nullptr;
        auto exit_status = TRY(process.wait_for_termination());
#if !defined(AK_OS_WINDOWS)
        // FIXME: Ask on Windows as well, once the Hub can end an unresponsive browser there.
        if (exit_status == WebView::BrowserProcess::unresponsive_browser_exit_status) {
            if (user_wants_to_replace_unresponsive_browser()) {
                replace_browser_from_before = time_before_round;
                continue;
            }
        }
#endif
        m_exit_status_if_done = exit_status;
        return {};
    }
    auto state = initial_state.release_value();
    m_hub_connection->did_initialize();

    m_settings = make<WebView::Settings>(WebView::Settings::create_from_json(TRY(JsonValue::from_string(state.settings_json))));
    create_session_store(state.data_directory, state.persists_sessions);
    create_history_store(state.data_directory, state.uses_sql_database);
    m_bookmark_store = make<BookmarkStore>(BookmarkStore::create(LexicalPath::join(state.config_directory, "Bookmarks.json"sv).string(), *m_favicon_store));

    m_browser_options.disable_sandbox = state.sandbox_is_disabled ? WebView::DisableSandbox::Yes : WebView::DisableSandbox::No;
    WebView::CrashReport::set_sandbox_is_disabled(m_browser_options.disable_sandbox);

    // NB: Reports stay in files, which both of us read. This process keeps its own for when it crashes, and the next
    //     launch recovers that the same as one of the Hub's.
    auto& crash_report_store = WebView::CrashReportStore::the();
    crash_report_store.set_directory(move(state.crash_report_directory));
    if (auto result = crash_report_store.initialize_browser_crash_handler(); result.is_error())
        warnln("Could not prepare UI crash reporting: {}", result.error());

    m_browser_options.urls = move(state.urls);
    m_browser_options.raw_urls = move(state.raw_urls);
    m_browser_options.new_window = state.new_window;
    m_browser_options.devtools_port = state.devtools_port;
    if (state.devtools_enabled)
        m_devtools_port = state.devtools_port;
    m_gpu_painting_enabled = state.gpu_painting_enabled;
    m_profile_is_temporary = state.profile_is_temporary;

    RemoteDownloads::the().set_downloads(state.downloads);

    did_receive_initial_state(state);

    WebView::ReportSubmission::set_post_function([](auto const& url, auto headers, auto body, auto on_response) -> Function<void()> {
        auto request_id = HubConnection::the().post_report(url, move(headers), move(body), [on_response = move(on_response)](auto response) {
            on_response({ .had_network_error = response.had_network_error, .response_code = response.response_code, .headers = move(response.headers), .body = move(response.body) });
        });
        return [request_id] {
            if (auto* hub = HubConnection::the_if_connected())
                hub->stop_request(request_id);
        };
    });

#if defined(AK_OS_MACOS)
    // NB: The system tells of this through the run loop, and only this process has one.
    if (!Core::Environment::has("TZ"sv)) {
        m_time_zone_watcher = TRY(Core::TimeZoneWatcher::create());
        m_time_zone_watcher->on_time_zone_changed = [] {
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_system_time_zone_changed();
        };
    }
#endif

    // The user can choose another default browser in the system settings at any time, and comes back to the browser
    // after doing it. The frontend calls application_did_become_active() then.
    if (m_default_browser) {
        m_default_browser->on_status_change = [this] {
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_default_browser_status_changed(m_default_browser->status());
        };
        m_default_browser->refresh();
    }

    did_connect_to_hub();
    // The Hub may have started with what we told it before a change that came in the meantime.
    send_ui_info();
    return {};
}

void ApplicationCore::create_session_store(ByteString const& data_directory, bool persists_sessions)
{
    auto session_store = [&]() -> ErrorOr<NonnullOwnPtr<SessionStore>> {
        if (!persists_sessions)
            return SessionStore::create();

        // Fall back without modifying the existing Sessions database.
        auto session_database = TRY(Database::Database::create(data_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        if (TRY(SessionStore::migrate_schema(session_database)) != Database::MigrationOutcome::Success)
            return Error::from_string_literal("Sessions database was created by a newer Ladybird version");
        return SessionStore::create(session_database, launch_restore_policy());
    }();
    if (session_store.is_error()) {
        dbgln("Sessions will not be persisted this session: {}", session_store.error());
        m_session_store = SessionStore::create();
    } else {
        m_session_store = session_store.release_value();
    }

    m_session_store->on_closed_units_changed = [this] {
        on_recently_closed_entries_changed();
    };

#if !defined(AK_OS_WINDOWS)
    // A run stopped by SIGINT or SIGTERM ends like a quit, rather than like a crash: It saves the session, leaves its
    // windows for the next launch to recover, and records a clean exit. The Hub hears of a signal sent to it alone, and
    // passes it on.
    if (m_session_store->is_persistent()) {
        for (auto signal_number : { SIGINT, SIGTERM }) {
            m_session_signal_handlers.append(Core::EventLoop::register_signal(signal_number, [this](int) {
                quit_for_signal();
            }));
        }
    }
#endif
}

void ApplicationCore::create_history_store(ByteString const& data_directory, bool uses_sql_database)
{
    auto create_autocomplete_service = [&](Optional<ByteString> history_database_directory) {
        m_autocomplete_service = make<WebView::AutocompleteService>(Core::EventLoop::current(), move(history_database_directory));
    };

    if (!uses_sql_database) {
        m_favicon_store = WebView::FaviconStore::create();
        m_history_store = WebView::HistoryStore::create_disabled();
        create_autocomplete_service({});
        return;
    }

    auto created = [&]() -> ErrorOr<bool> {
        // The History database is shared by the favicon and history stores. Preflight both before applying either
        // migration so a database that is too new remains untouched.
        auto database = TRY(Database::Database::create(data_directory, "History"sv));
        auto favicons_outcome = TRY(WebView::FaviconStore::migrate_schema(database, Database::MigrationMode::CheckOnly));
        auto history_outcome = TRY(WebView::HistoryStore::migrate_schema(database, Database::MigrationMode::CheckOnly));
        if (favicons_outcome != Database::MigrationOutcome::Success || history_outcome != Database::MigrationOutcome::Success)
            return false;
        if (TRY(WebView::FaviconStore::migrate_schema(database)) != Database::MigrationOutcome::Success)
            return false;
        if (TRY(WebView::HistoryStore::migrate_schema(database)) != Database::MigrationOutcome::Success)
            return false;
        m_favicon_store = TRY(WebView::FaviconStore::create(database));
        m_history_store = TRY(WebView::HistoryStore::create(database));
        return true;
    }();
    if (!created.is_error() && created.value()) {
        m_should_remove_unreferenced_favicons = true;
        // NB: The omnibox reads the history on a thread of its own, with a connection of its own.
        create_autocomplete_service(data_directory);
        return;
    }

    if (created.is_error())
        dbgln("Unable to open the History database: {}", created.error());
    else
        dbgln("History database was created by a newer Ladybird version; favicons and history will not be persisted this session");
    m_favicon_store = WebView::FaviconStore::create();
    m_history_store = WebView::HistoryStore::create(*m_favicon_store);
    create_autocomplete_service({});
}

Function<void()> ApplicationCore::fetch_remote_suggestions(WebView::SearchEngine const& engine, String const& query, WebView::IsPrivate is_private, Function<void(RemoteResponse)> on_response)
{
    auto request_id = HubConnection::the().fetch_search_suggestions(engine.name, query, is_private,
        [on_response = move(on_response)](HubConnection::RequestResponse response) {
            auto content_type = HTTP::HeaderList::create(move(response.headers))->get("Content-Type"sv);
            on_response({
                .had_network_error = response.had_network_error,
                .response_code = response.response_code,
                .content_type = move(content_type),
                .body = MUST(ByteBuffer::copy(response.body.bytes())),
            });
        });
    return [request_id] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->stop_request(request_id);
    };
}

WebView::FaviconStore& ApplicationCore::favicon_store(WebView::IsPrivate is_private)
{
    if (is_private == WebView::IsPrivate::No)
        return *s_the_core->m_favicon_store;
    if (!s_the_core->m_private_favicon_store)
        s_the_core->m_private_favicon_store = WebView::FaviconStore::create();
    return *s_the_core->m_private_favicon_store;
}

// NB: The favicons of history and of bookmarks share a store, so it is only once the bookmarks are read that the
//     ones nothing uses any more are known.
void ApplicationCore::remove_unreferenced_favicons(HashTable<String> referenced_hashes)
{
    if (!m_should_remove_unreferenced_favicons)
        return;
    m_should_remove_unreferenced_favicons = false;

    for (auto& hash : m_history_store->referenced_favicon_hashes())
        referenced_hashes.set(move(hash));
    m_favicon_store->remove_unreferenced_favicons(referenced_hashes);
}

SessionStore& ApplicationCore::session_store(WebView::IsPrivate is_private)
{
    if (is_private == WebView::IsPrivate::No)
        return *s_the_core->m_session_store;

    // NB: Private windows keep nothing for the next run, and the next private session starts with nothing.
    if (!s_the_core->m_private_session_store)
        s_the_core->m_private_session_store = SessionStore::create();
    return *s_the_core->m_private_session_store;
}

void ApplicationCore::did_clear_history_since(UnixDateTime since)
{
    // NB: Extensions hear which pages went, or for too many, that all did.
    auto removed = m_history_store->list_entries({}, 0, WebView::ExtensionPlaces::max_removed_history_urls + 1, { .visited_since = since, .with_favicons = false });
    m_history_store->remove_entries_accessed_since(since);
    if (removed.size() > WebView::ExtensionPlaces::max_removed_history_urls) {
        HubConnection::the().async_history_pages_removed(true, {});
    } else if (!removed.is_empty()) {
        Vector<String> removed_urls;
        removed_urls.ensure_capacity(removed.size());
        for (auto& entry : removed)
            removed_urls.unchecked_append(move(entry.url));
        HubConnection::the().async_history_pages_removed(false, removed_urls);
    }
    for (auto* store : { m_session_store.ptr(), m_private_session_store.ptr() }) {
        if (!store)
            continue;
        if (auto result = store->remove_entries_accessed_since(since); result.is_error())
            dbgln("Unable to remove closed session entries: {}", result.error());
    }
    on_recently_closed_entries_changed();
}

SessionLaunchPolicy ApplicationCore::launch_restore_policy() const
{
    // Without the setting, only pinned tabs come back; with it, every window and tab does.
    if (settings().restore_previous_session())
        return SessionLaunchPolicy::Everything;
    return SessionLaunchPolicy::PinnedOnly;
}

void ApplicationCore::resolve_external_url_handler_for_hub(u64 request_id, URL::URL const& url)
{
    resolve_external_url_handler(url, [this, request_id](RefPtr<WebView::ExternalURLHandler> handler) {
        auto* hub = HubConnection::the_if_connected();
        if (!hub)
            return;
        if (!handler) {
            hub->async_external_url_handler_resolved(request_id, Optional<u64> {}, String {}, false);
            return;
        }
        auto handler_id = m_next_external_url_handler_id++;
        auto application_name = handler->application_name();
        auto is_ladybird = handler->is_ladybird();
        m_external_url_handlers.set(handler_id, handler.release_nonnull());
        hub->async_external_url_handler_resolved(request_id, handler_id, move(application_name), is_ladybird);
    });
}

void ApplicationCore::launch_external_url(u64 handler_id, u64 request_id, URL::URL const& url)
{
    auto handler = m_external_url_handlers.get(handler_id);
    if (!handler.has_value()) {
        HubConnection::the().async_external_url_launched(request_id, false);
        return;
    }
    (*handler)->launch(url, [request_id](bool launched) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_external_url_launched(request_id, launched);
    });
}

void ApplicationCore::release_external_url_handler(u64 handler_id)
{
    m_external_url_handlers.remove(handler_id);
}

}
