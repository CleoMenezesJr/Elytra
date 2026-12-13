/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/HashMap.h>
#ifndef LADYBIRD_HUB_IN_OWN_PROCESS
#    include <Hub/Application.h>
#    include <LibWebView/PageTranslation.h>
#endif
#include <LibCore/EventLoop.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibURL/InternalURLs.h>
#include <LibUnicode/DisplayNames.h>
#include <LibWebView/ErrorHTML.h>
#include <LibWebView/ExternalURLHandler.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/PageTranslation.h>
#include <LibWebView/Translator.h>
#include <LibWebView/URL.h>
#include <UI/Qt/RemoteView.h>

namespace Ladybird {

static HashMap<u64, RemoteView*> s_views;

RemoteView::RemoteView(Optional<u64> view_id, Hub::View::InitialState initial_state)
    : BookmarkStoreObserver(RemoteViewHost::the().bookmark_store_for_views())
    , m_is_private(initial_state.is_private)
    , m_device_pixel_ratio(initial_state.device_pixel_ratio)
    , m_display_id(initial_state.display_id)
{
#ifdef LADYBIRD_HUB_IN_OWN_PROCESS
    if (view_id.has_value()) {
        m_view_id = *view_id;
        m_state = HubConnection::the().view_description(*view_id);
    } else if (!open_view(initial_state)) {
        m_initial_state_to_open_view_with = move(initial_state);
    }
#else
    if (view_id.has_value()) {
        auto view = WebView::ViewImplementation::find_view_by_id(*view_id);
        VERIFY(view.has_value());
        m_view = static_cast<Hub::View*>(&view.value());
        m_view_id = m_view->view_id();
        m_state = m_view->current_state();
    } else if (!open_view(initial_state)) {
        m_initial_state_to_open_view_with = move(initial_state);
    }
#endif

    if (m_view_id != 0)
        s_views.set(m_view_id, this);
}

bool RemoteView::open_view(Hub::View::InitialState initial_state)
{
#ifdef LADYBIRD_HUB_IN_OWN_PROCESS
    auto view = HubConnection::the().create_view({
        .is_private = initial_state.is_private,
        .device_pixel_ratio = initial_state.device_pixel_ratio,
        .maximum_frames_per_second = initial_state.maximum_frames_per_second,
        .display_id = initial_state.display_id,
        .high_dynamic_range_headroom = initial_state.high_dynamic_range_headroom,
        .system_theme = move(initial_state.system_theme),
        .screen_rects = move(initial_state.screen_rects),
        .owner_view_id = initial_state.owner_view_id,
        .websites_prefer_dark = initial_state.websites_prefer_dark,
        .is_tab = initial_state.is_tab,
    });
    m_view_id = view.view_id();
    m_state = view.take_state();
#else
    m_view = Hub::Application::the().create_view_for_new_tab(move(initial_state));
    if (m_view) {
        m_view_id = m_view->view_id();
        m_state = m_view->current_state();
    } else {
        m_view_id = 0;
        m_state = {};
        m_state.crash_overlay_active = true;
    }
#endif
    return m_view_id != 0;
}

void RemoteView::retry_opening_view()
{
    VERIFY(m_initial_state_to_open_view_with.has_value());
    if (!open_view(*m_initial_state_to_open_view_with))
        return;
    m_initial_state_to_open_view_with.clear();
    s_views.set(m_view_id, this);
    did_open_view();
    if (m_pinned)
        HubConnection::the().async_view_set_pinned(view_id(), true);
    if (m_session_tab_id.has_value())
        HubConnection::the().async_view_set_reports_session_history(view_id(), true);
    if (auto discarded_tab_state_id = exchange(m_discarded_tab_state_id_once_opened, {}); discarded_tab_state_id.has_value())
        restore_state_of_discarded_tab(*discarded_tab_state_id);
    if (auto snapshot = exchange(m_session_history_snapshot_once_opened, {}); snapshot.has_value()) {
        if (auto result = restore_session_history_from_snapshot(snapshot.release_value()); result.is_error())
            dbgln("Unable to restore the session history of a tab: {}", result.error());
    }
    if (auto navigation = exchange(m_navigation_once_opened, {}); navigation.has_value())
        navigation->visit(
            [this](DeferredLoad& load) { this->load(load.url, load.navigation_history_behavior); },
            [this](Web::HTML::PreparedNavigationDescriptor& navigation) { load(move(navigation)); });
}

// NB: A navigation that never reaches the Hub lets go of the source the Hub holds for it.
void RemoteView::release_navigation_once_opened()
{
    if (!m_navigation_once_opened.has_value())
        return;
    if (auto const* navigation = m_navigation_once_opened->get_pointer<Web::HTML::PreparedNavigationDescriptor>())
        release_held_source_of_navigation(navigation->navigation_id);
    m_navigation_once_opened.clear();
}

void RemoteView::load(URL::URL const& url, Web::Bindings::NavigationHistoryBehavior navigation_history_behavior)
{
    if (m_view_id == 0) {
        release_navigation_once_opened();
        m_navigation_once_opened = DeferredLoad { url, navigation_history_behavior };
        return;
    }
    HubConnection::the().async_view_load(view_id(), url, navigation_history_behavior);
}

void RemoteView::load(Web::HTML::PreparedNavigationDescriptor navigation)
{
    if (m_view_id == 0) {
        release_navigation_once_opened();
        m_navigation_once_opened = move(navigation);
        return;
    }
    HubConnection::the().async_view_load_navigation(view_id(), move(navigation));
}

void RemoteView::reload(WebView::BypassCache bypass_cache)
{
    if (m_view_id == 0) {
        retry_opening_view();
        return;
    }
    HubConnection::the().async_view_reload(view_id(), move(bypass_cache));
}

RemoteView::~RemoteView()
{
    release_navigation_once_opened();
    if (m_view_id != 0) {
        s_views.remove(m_view_id);
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_destroy_view(m_view_id);
    }

    // NB: The Hub answers nothing for a view that is gone, so whoever still waits on this one is answered here, once
    //     this view is fully gone. A gone view stands in the way of no close.
    if (m_pending_close_preflights.is_empty() && m_pending_selected_text.is_empty() && m_pending_page_dumps.is_empty())
        return;
    Core::deferred_invoke([close_preflights = move(m_pending_close_preflights), selected_text = move(m_pending_selected_text), page_dumps = move(m_pending_page_dumps)]() mutable {
        for (auto& it : close_preflights)
            it.value(true);
        for (auto& it : selected_text)
            it.value->reject(Error::from_errno(ECANCELED));
        for (auto& it : page_dumps)
            it.value->reject(Error::from_errno(ECANCELED));
    });
}

void RemoteView::update_screen_rects()
{
    if (auto rects = screen_rects(); rects.has_value())
        HubConnection::the().async_view_set_screen_rects(view_id(), rects.release_value());
}

void RemoteView::set_device_pixel_ratio_and_viewport(double device_pixel_ratio, Web::DevicePixelSize size)
{
    m_device_pixel_ratio = device_pixel_ratio;
    HubConnection::the().async_view_set_viewport(view_id(), size, device_pixel_ratio);
}

void RemoteView::set_compositor_layer_hidden(u64 layer_id, bool hidden)
{
    HubConnection::the().async_view_set_compositor_layer_hidden(view_id(), layer_id, hidden);
}

void RemoteView::set_selected_compositor_layers(Vector<u64> layer_ids)
{
    HubConnection::the().async_view_set_selected_compositor_layers(view_id(), move(layer_ids));
}

void RemoteView::set_hovered_compositor_layer(Optional<u64> layer_id)
{
    HubConnection::the().async_view_set_hovered_compositor_layer(view_id(), layer_id);
}

void RemoteView::show_only_compositor_layers(Vector<u64> layer_ids)
{
    HubConnection::the().async_view_show_only_compositor_layers(view_id(), move(layer_ids));
}

void RemoteView::show_all_compositor_layers()
{
    HubConnection::the().async_view_show_all_compositor_layers(view_id());
}

void RemoteView::reset_compositor_layer_raster_counts()
{
    HubConnection::the().async_view_reset_compositor_layer_raster_counts(view_id());
}

u64 RemoteView::add_navigation_listener(NavigationListener listener)
{
    auto id = m_next_navigation_listener_id++;
    m_navigation_listeners.set(id, move(listener));
    return id;
}

void RemoteView::did_start_navigation_load(URL::URL const& url)
{
    for (auto const& [id, listener] : m_navigation_listeners) {
        if (listener.on_load_start)
            listener.on_load_start(url);
    }
}

void RemoteView::did_finish_navigation_load(URL::URL const& url)
{
    for (auto const& [id, listener] : m_navigation_listeners) {
        if (listener.on_load_finish)
            listener.on_load_finish(url);
    }
}

void RemoteView::did_install_backing_stores(u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    // A publication that can't be imported is refused, so the backing stores, and the page they're from, stay as they
    // were. Its front backing store goes straight back, since nothing here will ever present from it.
    auto front_bitmap_id = bitmap_ids.first();
    if (auto result = m_backing_stores.install(move(bitmap_ids), move(backing_stores)); result.is_error()) {
        warnln("Could not install backing stores for page {}: {}", page_id, result.error());
        release_backing_store(page_id, front_bitmap_id);
        return;
    }
    m_backing_stores_page_id = page_id;
}

void RemoteView::did_present_backing_store(u64 page_id, i32 bitmap_id, Gfx::IntSize size, double device_pixel_ratio)
{
    // NB: The Compositor may paint into the backing store this frame replaced as soon as it gets it back, so that must
    //     wait until nothing here reads from it anymore.
    auto result = m_backing_stores.present(bitmap_id, size, device_pixel_ratio);
    release_backing_store(page_id, result.bitmap_id_to_release);
}

void RemoteView::did_accept_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect)
{
    did_accept_presented_backing_store(bitmap_id, damage_rect);
    if (on_ready_to_paint)
        on_ready_to_paint();
}

void RemoteView::did_present_frame_in_remote_layer(Gfx::IntSize size, double device_pixel_ratio)
{
    // The view shows the remote layer from now on, so the frames it was given before are of no further use.
    m_backing_stores.clear();
    m_backing_stores.clear_backup();
    m_backing_stores.present_frame_shown_in_remote_layer(size, device_pixel_ratio);
    if (on_ready_to_paint)
        on_ready_to_paint();
}

void RemoteView::take_frame_snapshot(Function<void(Optional<Gfx::ShareableBitmap>)> callback)
{
    auto request_id = m_next_request_id++;
    m_pending_frame_snapshots.set(request_id, move(callback));
    HubConnection::the().async_view_take_frame_snapshot(view_id(), request_id);
}

void RemoteView::did_take_frame_snapshot(u64 request_id, Optional<Gfx::ShareableBitmap> snapshot)
{
    if (auto callback = m_pending_frame_snapshots.take(request_id); callback.has_value())
        (*callback)(move(snapshot));
}

void RemoteView::release_backing_store_to_page(u64 page_id, i32 bitmap_id)
{
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_release_backing_store(page_id, bitmap_id);
}

void RemoteView::set_pinned(bool pinned)
{
    m_pinned = pinned;
    if (m_view_id != 0)
        HubConnection::the().async_view_set_pinned(view_id(), pinned);
}

void RemoteView::enqueue_input_event(Web::InputEvent event)
{
    // A tab with no view hands its input straight back, so the browser still handles its shortcuts.
    if (m_view_id == 0) {
        Core::deferred_invoke([weak_this = make_weak_ptr<RemoteView>(), event = move(event)]() mutable {
            auto* view = weak_this.ptr();
            if (!view)
                return;
            event.visit(
                [&](Web::KeyEvent& event) {
                    if (view->on_finish_handling_key_event)
                        view->on_finish_handling_key_event(event);
                },
                [&](Web::MouseEvent& event) {
                    if (view->on_finish_handling_mouse_event)
                        view->on_finish_handling_mouse_event(event, Web::EventResult::Accepted);
                },
                [&](Web::DragEvent& event) {
                    if (view->on_finish_handling_drag_event)
                        view->on_finish_handling_drag_event(event);
                },
                [](Web::PinchEvent&) { });
        });
        return;
    }

    auto input_id = m_next_input_id++;
    event.visit(
        [&](Web::KeyEvent& event) {
            m_input_in_hub.set(input_id, move(event.browser_data));
            HubConnection::the().async_view_enqueue_key_event(view_id(), input_id, event.clone_without_browser_data());
        },
        [&](Web::MouseEvent& event) {
            m_input_in_hub.set(input_id, move(event.browser_data));
            HubConnection::the().async_view_enqueue_mouse_event(view_id(), input_id, event.clone_without_browser_data());
        },
        [&](Web::DragEvent& event) {
            m_input_in_hub.set(input_id, move(event.browser_data));
            auto event_to_send = event.clone_without_browser_data();
            event_to_send.files = move(event.files);
            HubConnection::the().async_view_enqueue_drag_event(view_id(), input_id, move(event_to_send));
        },
        [&](Web::PinchEvent& event) {
            HubConnection::the().async_view_enqueue_pinch_event(view_id(), event);
        });
}

void RemoteView::did_finish_handling_key_event(u64 input_id, Web::KeyEvent event)
{
    if (!on_finish_handling_key_event)
        return;
    if (auto browser_data = m_input_in_hub.take(input_id); browser_data.has_value())
        event.browser_data = browser_data.release_value();
    on_finish_handling_key_event(event);
}

void RemoteView::did_finish_handling_mouse_event(u64 input_id, Web::MouseEvent event, Web::EventResult result)
{
    if (!on_finish_handling_mouse_event)
        return;
    if (auto browser_data = m_input_in_hub.take(input_id); browser_data.has_value())
        event.browser_data = browser_data.release_value();
    on_finish_handling_mouse_event(event, result);
}

void RemoteView::did_finish_handling_drag_event(u64 input_id, Web::DragEvent event)
{
    if (!on_finish_handling_drag_event)
        return;
    if (auto browser_data = m_input_in_hub.take(input_id); browser_data.has_value())
        event.browser_data = browser_data.release_value();
    on_finish_handling_drag_event(event);
}

NonnullRefPtr<Core::Promise<ByteString>> RemoteView::selected_text()
{
    auto promise = Core::Promise<ByteString>::construct();
    if (m_view_id == 0) {
        promise->reject(Error::from_errno(ECANCELED));
        return promise;
    }
    auto request_id = m_next_request_id++;
    m_pending_selected_text.set(request_id, promise);
    HubConnection::the().async_view_request_selected_text(view_id(), request_id);
    return promise;
}

void RemoteView::copy_selection()
{
    selected_text()->when_resolved([](ByteString const& text) {
        if (!text.is_empty())
            RemoteViewHost::the().copy_text_to_clipboard_for_view(MUST(String::from_byte_string(text)));
    });
}

void RemoteView::did_get_selected_text(u64 request_id, Optional<ByteString> text)
{
    auto promise = m_pending_selected_text.take(request_id);
    if (!promise.has_value())
        return;
    if (text.has_value())
        (*promise)->resolve(text.release_value());
    else
        (*promise)->reject(Error::from_errno(ECANCELED));
}

void RemoteView::request_close_preflight(Function<void(bool)> on_complete)
{
    if (m_view_id == 0) {
        on_complete(true);
        return;
    }
    auto request_id = m_next_request_id++;
    m_pending_close_preflights.set(request_id, move(on_complete));
    HubConnection::the().async_view_request_close_preflight(view_id(), request_id);
}

void RemoteView::did_finish_close_preflight(u64 request_id, bool may_close)
{
    if (auto on_complete = m_pending_close_preflights.take(request_id); on_complete.has_value())
        (*on_complete)(may_close);
}

NonnullRefPtr<Core::Promise<String>> RemoteView::request_page_dumps()
{
    auto promise = Core::Promise<String>::construct();
    if (m_view_id == 0) {
        promise->reject(Error::from_errno(ECANCELED));
        return promise;
    }
    auto request_id = m_next_request_id++;
    m_pending_page_dumps.set(request_id, promise);
    HubConnection::the().async_view_request_page_dumps(view_id(), request_id);
    return promise;
}

void RemoteView::did_get_page_dumps(u64 request_id, Optional<String> dumps)
{
    auto promise = m_pending_page_dumps.take(request_id);
    if (!promise.has_value())
        return;
    if (dumps.has_value())
        (*promise)->resolve(dumps.release_value());
    else
        (*promise)->reject(Error::from_errno(ECANCELED));
}

static u64 s_next_close_id { 1 };

static Function<void()> finish_prepared_close(u64 close_id)
{
    return [close_id] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_finish_prepared_close(close_id);
    };
}

Function<void()> RemoteView::prepare_for_close_without_prompting()
{
    auto close_id = s_next_close_id++;
    HubConnection::the().async_view_prepare_for_close_without_prompting(view_id(), close_id);
    return finish_prepared_close(close_id);
}

void RemoteView::prepare_for_immediate_close()
{
    HubConnection::the().async_view_prepare_for_immediate_close(view_id());
}

#ifdef LADYBIRD_HUB_IN_OWN_PROCESS
Optional<i32> RemoteView::history_step_at_delta(int delta) const
{
    return HubConnection::the().view_history_step_at_delta(view_id(), delta);
}

WebView::WebCompatReport::Page RemoteView::describe_page() const
{
    auto page = HubConnection::the().view_page_description(view_id());
    return { .url = page.take_url(), .user_agent = page.take_user_agent(), .viewport_size = page.viewport_size(), .device_pixel_ratio = page.device_pixel_ratio(), .zoom_level = page.zoom_level() };
}

bool RemoteView::look_up_selected_text_at(Gfx::IntPoint widget_position)
{
    return HubConnection::the().view_look_up_selected_text_at(view_id(), widget_position);
}

bool RemoteView::needs_beforeunload_check() const
{
    return HubConnection::the().view_needs_beforeunload_check(view_id());
}

Vector<WebView::ViewImplementation::SessionHistoryTraversalItem> RemoteView::session_history_traversal_items(int direction) const
{
    return HubConnection::the().view_session_history_traversal_items(view_id(), direction);
}

WebView::SessionHistorySnapshot RemoteView::session_history_snapshot() const
{
    if (m_view_id == 0)
        return m_session_history_snapshot_once_opened.value_or({});
    return HubConnection::the().view_session_history_snapshot(view_id()).value_or({});
}

ErrorOr<void> RemoteView::restore_session_history_from_snapshot(WebView::SessionHistorySnapshot snapshot)
{
    // Kept for the view to restore once opened, and reported meanwhile, so saving the session doesn't lose it.
    if (m_view_id == 0) {
        m_session_history_snapshot_once_opened = move(snapshot);
        return {};
    }
    if (!HubConnection::the().view_restore_session_history_from_snapshot(view_id(), move(snapshot)))
        return Error::from_string_literal("Unable to restore the session history");
    return {};
}

Optional<u64> RemoteView::keep_state_for_discarding()
{
    return HubConnection::the().view_keep_state_for_discarding(view_id());
}

Optional<Vector<u64>> RemoteView::other_tabs_to_unload_with()
{
    return HubConnection::the().view_unload_by_user_check(view_id());
}

void RemoteView::restore_state_of_discarded_tab(u64 discarded_tab_state_id)
{
    if (m_view_id == 0) {
        m_discarded_tab_state_id_once_opened = discarded_tab_state_id;
        return;
    }
    HubConnection::the().async_view_restore_state_of_discarded_tab(view_id(), discarded_tab_state_id);
}
#else
Optional<i32> RemoteView::history_step_at_delta(int delta) const
{
    if (!m_view)
        return {};
    auto const& traversable = m_view->traversable();
    auto used_steps = traversable.session_history().used_steps();
    auto step_index = traversable.effective_current_session_history_step_index() + delta;
    if (step_index >= used_steps.size())
        return {};
    return used_steps[step_index];
}

WebView::WebCompatReport::Page RemoteView::describe_page() const
{
    if (!m_view)
        return {};
    return WebView::WebCompatReport::describe_page(*m_view);
}

bool RemoteView::look_up_selected_text_at(Gfx::IntPoint widget_position)
{
    return m_view && m_view->look_up_selected_text_at(widget_position);
}

bool RemoteView::needs_beforeunload_check() const
{
    return m_view && m_view->needs_beforeunload_check();
}

Vector<WebView::ViewImplementation::SessionHistoryTraversalItem> RemoteView::session_history_traversal_items(int direction) const
{
    if (!m_view)
        return {};
    return m_view->session_history_traversal_items(direction);
}

WebView::SessionHistorySnapshot RemoteView::session_history_snapshot() const
{
    if (!m_view)
        return m_session_history_snapshot_once_opened.value_or({});
    return m_view->session_history_snapshot();
}

ErrorOr<void> RemoteView::restore_session_history_from_snapshot(WebView::SessionHistorySnapshot snapshot)
{
    if (!m_view) {
        m_session_history_snapshot_once_opened = move(snapshot);
        return {};
    }
    return m_view->restore_session_history_from_snapshot(move(snapshot));
}

Optional<u64> RemoteView::keep_state_for_discarding()
{
    if (!m_view)
        return {};
    return m_view->keep_state_for_discarding();
}

Optional<Vector<u64>> RemoteView::other_tabs_to_unload_with()
{
    if (!m_view)
        return {};
    return m_view->other_tabs_to_unload_by_user(MonotonicTime::now());
}

// NB: The tab's pages must find their sessionStorage as they load, so this can't wait for the Hub's turn.
void RemoteView::restore_state_of_discarded_tab(u64 discarded_tab_state_id)
{
    if (!m_view) {
        m_discarded_tab_state_id_once_opened = discarded_tab_state_id;
        return;
    }
    m_view->restore_state_of_discarded_tab(discarded_tab_state_id);
    m_view->push_state_to_ui();
}
#endif

RemoteView* RemoteView::find(u64 view_id)
{
    return s_views.get(view_id).value_or(nullptr);
}

void RemoteView::for_each(Function<void(RemoteView&)> const& callback)
{
    for (auto& [view_id, view] : s_views)
        callback(*view);
}

void RemoteView::did_change_session_history(WebView::SessionHistorySnapshot history, URL::URL url)
{
    // NB: A report the Hub sent before we stopped asking for them may still arrive.
    if (!m_session_tab_id.has_value())
        return;
    RemoteViewHost::the().session_store_for_views(m_is_private).update_tab_state({ .tab_id = *m_session_tab_id, .history = move(history), .url = move(url) });
}

Vector<WebView::HistoryEntry> RemoteView::recent_history_entries(size_t limit) const
{
    if (is_private() == WebView::IsPrivate::Yes)
        return {};
    return RemoteViewHost::the().history_store_for_views().list_entries({}, 0, limit);
}

Vector<RemoteView::SessionHistoryTraversalMenuItem> RemoteView::session_history_traversal_menu_items(int direction) const
{
    Vector<SessionHistoryTraversalMenuItem> items;
    for (auto& item : session_history_traversal_items(direction)) {
        Optional<WebView::HistoryEntry> history_entry;
        if (is_private() == WebView::IsPrivate::No)
            history_entry = RemoteViewHost::the().history_store_for_views().entry_for_url(item.url);
        auto url = item.url.serialize();
        auto title = history_entry.has_value() && history_entry->title.has_value() && !history_entry->title->is_empty()
            ? move(*history_entry->title)
            : url;
        items.append({
            .step = item.step,
            .title = move(title),
            .url = move(url),
            .favicon_png = history_entry.has_value() ? move(history_entry->favicon_png) : OptionalNone {},
        });
    }
    return items;
}

void RemoteView::did_change_favicon(Optional<Gfx::Bitmap const&> favicon, Optional<URL::URL const&> icon_url, ReadonlySpan<URL::URL> redirect_sources)
{
    m_favicon_hash.clear();
    m_favicon_is_root = false;
    if (!favicon.has_value())
        return;

    if (auto favicon_png = Gfx::PNGWriter::encode(*favicon); !favicon_png.is_error())
        m_favicon_hash = RemoteViewHost::the().favicon_store_for_views(is_private()).add_favicon(favicon_png.release_value());
    if (!m_favicon_hash.has_value())
        return;

    auto page_url = url();
    m_favicon_is_root = icon_url.has_value() && WebView::is_root_favicon(page_url, *icon_url);
    if (is_private() == WebView::IsPrivate::Yes)
        return;

    RemoteViewHost::the().history_store_for_views().update_favicon(page_url, *m_favicon_hash, m_favicon_is_root);
    RemoteViewHost::the().bookmark_store_for_views().update_favicon(page_url, *m_favicon_hash, icon_url, redirect_sources);
}

void RemoteView::did_visit_page(URL::URL const& url, Optional<String> const& title, WebView::HistoryVisitTransition transition)
{
    if (is_private() == WebView::IsPrivate::No)
        RemoteViewHost::the().history_store_for_views().record_visit(url, title, UnixDateTime::now(), transition);
}

void RemoteView::did_change_visited_page_title(URL::URL const& url, String const& title)
{
    if (is_private() == WebView::IsPrivate::No)
        RemoteViewHost::the().history_store_for_views().update_title(url, title);
}

void RemoteView::did_finish_loading(URL::URL const& url)
{
    if (is_private() == WebView::IsPrivate::No && m_favicon_hash.has_value())
        RemoteViewHost::the().history_store_for_views().update_favicon(url, *m_favicon_hash, m_favicon_is_root);
}

void RemoteView::set_state(Hub::ViewState state)
{
    auto previous_state = exchange(m_state, move(state));
    did_change_state(previous_state);
    if (on_state_change)
        on_state_change(previous_state);
}

void RemoteView::did_make_link_to_highlight(Optional<URL::URL> url)
{
    m_link_to_highlight = move(url);
    link_to_highlight_changed();
}

void RemoteView::load_from_user_input(URL::URL const& url)
{
    if (on_load_from_user_input)
        on_load_from_user_input();

    if (!WebView::is_url_handled_internally(url)) {
        open_external_url_from_user_input(url);
        return;
    }
    load(url);
}

void RemoteView::load_from_user_input(StringView input)
{
    load_from_user_input(input, WebView::sanitize_url(input, RemoteViewHost::the().settings_for_views().search_engine_settings().engine));
}

void RemoteView::load_from_user_input(StringView input, Optional<URL::URL> fallback_url)
{
    if (on_load_from_user_input)
        on_load_from_user_input();

    auto classified_input = WebView::classify_user_input(input);

    if (classified_input.classification != WebView::UserInputClassification::ExternalURL) {
        if (fallback_url.has_value())
            load(*fallback_url);
        else
            load_navigation_error_page(input);
        return;
    }

    VERIFY(classified_input.url.has_value());
    auto external_url = classified_input.url.release_value();

    if (fallback_url.has_value() && *fallback_url == external_url) {
        open_external_url_from_user_input(external_url);
        return;
    }

    open_external_url_from_user_input(external_url, [weak_this = make_weak_ptr<RemoteView>(), input = MUST(String::from_utf8(input)), fallback_url = move(fallback_url)] {
        auto* view = weak_this.ptr();
        if (!view)
            return;
        if (fallback_url.has_value())
            view->load(*fallback_url);
        else
            view->load_navigation_error_page(input);
    });
}

void RemoteView::open_url_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab activate_tab)
{
    if (!WebView::is_url_handled_internally(url)) {
        open_external_url_from_user_input(url);
        return;
    }
    HubConnection::the().async_view_open_url_in_new_tab(view_id(), url, activate_tab);
}

void RemoteView::open_url_in_new_window(URL::URL const& url, WebView::IsPrivate is_private)
{
    if (!WebView::is_url_handled_internally(url)) {
        open_external_url_from_user_input(url);
        return;
    }
    HubConnection::the().async_view_open_url_in_new_window(view_id(), url, is_private);
}

void RemoteView::load_navigation_error_page(StringView input)
{
    auto message = MUST(String::formatted("Failed to load \"{}\"", input));

    StringBuilder builder;
    builder.appendff(WebView::ERROR_HTML_HEADER, ""sv, WebView::ERROR_SVG, message);
    builder.append("<p>If you were trying to enter a search query, please enable search in <a href=\"about:settings#search\">settings</a>.</p>"sv);
    builder.append(WebView::ERROR_HTML_FOOTER);
    load_html(builder.string_view());
}

void RemoteView::open_external_url_from_user_input(URL::URL const& url, Function<void()> on_handler_unavailable)
{
    m_pending_external_urls.enqueue({ url, this->url().origin(), move(on_handler_unavailable) });
    open_next_external_url();
}

void RemoteView::open_next_external_url()
{
    while (!m_external_url_pending && !m_pending_external_urls.is_empty()) {
        auto request = m_pending_external_urls.dequeue();
        if (WebView::ExternalURLRequestPolicy::is_denied_scheme(request.url.scheme()))
            continue;

        m_external_url_pending = true;
        auto url = request.url;
        RemoteViewHost::the().resolve_external_url_handler_for_view(url, [weak_this = make_weak_ptr<RemoteView>(), request = move(request)](RefPtr<WebView::ExternalURLHandler> handler) mutable {
            if (auto* view = weak_this.ptr())
                view->open_external_url_with_handler(move(request), move(handler));
        });
    }
}

void RemoteView::open_external_url_with_handler(PendingExternalURL request, RefPtr<WebView::ExternalURLHandler> handler)
{
    auto launch = [weak_this = make_weak_ptr<RemoteView>()](WebView::ExternalURLHandler const& handler, URL::URL const& url) {
        handler.launch(url, [weak_this](bool success) {
            if (!success && weak_this)
                RemoteViewHost::the().show_error_dialog_for_view("Unable to open external URL"sv);
        });
    };

    if (!handler || handler->is_ladybird()) {
        finish_external_url();
        if (request.on_handler_unavailable)
            request.on_handler_unavailable();
        else if (!handler)
            RemoteViewHost::the().show_error_dialog_for_view(MUST(String::formatted("No application is registered to open {}", request.url)));
        return;
    }

    // Don't prompt when the user asked for a mailto: URL. This matches other browsers.
    if (request.url.scheme() == "mailto"sv) {
        launch(*handler, request.url);
        finish_external_url();
        return;
    }

    if (!on_request_external_url_confirmation) {
        finish_external_url();
        return;
    }

    on_request_external_url_confirmation(request.url, request.initiator_origin, handler->application_name(), [weak_this = make_weak_ptr<RemoteView>(), url = request.url, handler, launch](bool accepted) {
        if (accepted)
            launch(*handler, url);
        if (auto* view = weak_this.ptr())
            view->finish_external_url();
    });
}

void RemoteView::finish_external_url()
{
    VERIFY(m_external_url_pending);
    m_external_url_pending = false;
    if (m_pending_external_urls.is_empty())
        return;
    Core::deferred_invoke([weak_this = make_weak_ptr<RemoteView>()] {
        if (auto* view = weak_this.ptr())
            view->open_next_external_url();
    });
}

}
