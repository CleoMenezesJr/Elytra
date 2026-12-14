/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/DevToolsConnection.h>
#include <UI/Qt/HubConnection.h>

namespace Ladybird {

DevToolsConnection& DevToolsConnection::the()
{
    // NB: The connection lasts as long as the browser.
    static auto* connection = new DevToolsConnection;
    return *connection;
}

void DevToolsConnection::open(Function<void(bool)> on_open)
{
    ++m_open_count;
    if (m_connection && !m_awaiting_greeting) {
        on_open(true);
        return;
    }
    m_waiting_to_open.append(move(on_open));
    if (m_connection || m_cancellable)
        return;

    if (auto port = Application::the().devtools_port(); port.has_value()) {
        connect(*port);
        return;
    }
    if (m_turning_server_on)
        return;
    auto* hub = HubConnection::the_if_connected();
    if (!hub) {
        finish_opening(false);
        return;
    }
    m_turning_server_on = true;
    hub->async_toggle_devtools_enabled();
}

void DevToolsConnection::close()
{
    if (m_open_count == 0 || --m_open_count > 0)
        return;
    drop_connection();
    if (m_turned_server_on) {
        m_turned_server_on = false;
        if (auto* hub = HubConnection::the_if_connected(); hub && Application::the().devtools_port().has_value())
            hub->async_toggle_devtools_enabled();
    }
}

void DevToolsConnection::server_did_start(u16 port)
{
    if (!m_turning_server_on)
        return;
    m_turning_server_on = false;
    m_turned_server_on = true;
    if (m_open_count > 0)
        connect(port);
}

void DevToolsConnection::server_did_stop()
{
    m_turned_server_on = false;
    if (m_turning_server_on) {
        m_turning_server_on = false;
        finish_opening(false);
        return;
    }
    drop_connection();
}

void DevToolsConnection::connect(u16 port)
{
    m_cancellable = g_cancellable_new();
    auto* client = g_socket_client_new();
    g_socket_client_connect_to_host_async(client, "127.0.0.1", port, m_cancellable, [](GObject* source, GAsyncResult* result, gpointer) {
        GError* error = nullptr;
        auto* connection = g_socket_client_connect_to_host_finish(G_SOCKET_CLIENT(source), result, &error);
        if (error) {
            auto cancelled = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
            g_error_free(error);
            if (cancelled)
                return;
            auto& self = DevToolsConnection::the();
            g_clear_object(&self.m_cancellable);
            self.finish_opening(false);
            return;
        }
        auto& self = DevToolsConnection::the();
        self.m_connection = connection;
        self.m_awaiting_greeting = true;
        self.read_more();
    },
        nullptr);
    g_object_unref(client);
}

void DevToolsConnection::finish_opening(bool opened)
{
    auto waiting = move(m_waiting_to_open);
    if (!opened)
        m_open_count -= min<unsigned>(m_open_count, waiting.size());
    for (auto& on_open : waiting)
        on_open(opened);
}

void DevToolsConnection::read_more()
{
    auto* stream = g_io_stream_get_input_stream(G_IO_STREAM(m_connection));
    g_input_stream_read_bytes_async(stream, 64 * KiB, G_PRIORITY_DEFAULT, m_cancellable, [](GObject* source, GAsyncResult* result, gpointer) {
        GError* error = nullptr;
        auto* bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result, &error);
        if (error) {
            auto cancelled = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
            g_error_free(error);
            if (!cancelled)
                DevToolsConnection::the().drop_connection();
            return;
        }
        auto& self = DevToolsConnection::the();
        gsize size = 0;
        auto const* data = static_cast<u8 const*>(g_bytes_get_data(bytes, &size));
        if (size == 0) {
            g_bytes_unref(bytes);
            self.drop_connection();
            return;
        }
        self.received({ data, size });
        g_bytes_unref(bytes);
        if (self.m_connection)
            self.read_more();
    },
        nullptr);
}

// NB: Each packet is its length in decimal digits, a colon, and then that many bytes of JSON.
void DevToolsConnection::received(ReadonlyBytes bytes)
{
    m_buffer.append(bytes);
    while (m_connection) {
        auto colon = StringView { m_buffer.bytes() }.find(':');
        if (!colon.has_value())
            return;
        auto length = StringView { m_buffer.bytes().slice(0, *colon) }.to_number<size_t>();
        if (!length.has_value()) {
            drop_connection();
            return;
        }
        if (m_buffer.size() < *colon + 1 + *length)
            return;
        auto json = JsonValue::from_string(StringView { m_buffer.bytes().slice(*colon + 1, *length) });
        auto rest = MUST(ByteBuffer::copy(m_buffer.bytes().slice(*colon + 1 + *length)));
        m_buffer = move(rest);
        if (!json.is_error() && json.value().is_object())
            handle_packet(json.value().as_object());
    }
}

void DevToolsConnection::handle_packet(JsonObject const& packet)
{
    auto from = packet.get_string("from"sv);
    if (!from.has_value())
        return;

    if (m_awaiting_greeting) {
        m_awaiting_greeting = false;
        finish_opening(true);
        return;
    }

    if (!packet.has("type"sv)) {
        auto pending = m_pending_answers.find(*from);
        if (pending == m_pending_answers.end() || pending->value.is_empty())
            return;
        auto on_answer = pending->value.take_first();
        if (on_answer)
            on_answer(packet);
        return;
    }

    // NB: A listener may stop listening, or another start, while the event is handed around.
    Vector<u64> ids;
    for (auto const& listener : m_listeners) {
        if (listener.actor == *from)
            ids.append(listener.id);
    }
    for (auto id : ids) {
        auto it = m_listeners.find_if([id](auto const& listener) { return listener.id == id; });
        if (it.is_end())
            continue;
        // NB: The callback may change the listeners, so it is taken out while it runs.
        auto callback = move(it->callback);
        callback(packet);
        auto again = m_listeners.find_if([id](auto const& listener) { return listener.id == id; });
        if (!again.is_end())
            again->callback = move(callback);
    }
}

void DevToolsConnection::request(String const& actor, JsonObject message, Callback on_answer)
{
    if (!m_connection || m_awaiting_greeting)
        return;
    message.set("to"sv, actor);
    auto serialized = message.serialized();
    auto packet = ByteString::formatted("{}:{}", serialized.bytes().size(), serialized);
    m_pending_answers.ensure(actor).append(move(on_answer));
    auto* stream = g_io_stream_get_output_stream(G_IO_STREAM(m_connection));
    // NB: Requests are small, and the server reads them as they come.
    if (!g_output_stream_write_all(stream, packet.characters(), packet.length(), nullptr, nullptr, nullptr))
        drop_connection();
}

u64 DevToolsConnection::listen(String const& actor, Callback callback)
{
    auto id = m_next_listener_id++;
    m_listeners.append({ id, actor, move(callback) });
    return id;
}

void DevToolsConnection::stop_listening(u64 id)
{
    m_listeners.remove_all_matching([id](auto const& listener) { return listener.id == id; });
}

u64 DevToolsConnection::listen_for_closing(Function<void()> callback)
{
    auto id = m_next_listener_id++;
    m_closing_listeners.set(id, move(callback));
    return id;
}

void DevToolsConnection::stop_listening_for_closing(u64 id)
{
    m_closing_listeners.remove(id);
}

void DevToolsConnection::drop_connection()
{
    auto was_open = m_connection && !m_awaiting_greeting;
    if (m_cancellable) {
        g_cancellable_cancel(m_cancellable);
        g_clear_object(&m_cancellable);
    }
    if (m_connection) {
        g_io_stream_close(G_IO_STREAM(m_connection), nullptr, nullptr);
        g_clear_object(&m_connection);
    }
    m_buffer.clear();
    m_pending_answers.clear();
    if (!was_open) {
        if (m_awaiting_greeting) {
            m_awaiting_greeting = false;
            finish_opening(false);
        }
        return;
    }
    m_awaiting_greeting = false;
    m_listeners.clear();
    Vector<u64> ids;
    for (auto const& it : m_closing_listeners)
        ids.append(it.key);
    for (auto id : ids) {
        if (auto callback = m_closing_listeners.take(id); callback.has_value())
            (*callback)();
    }
}

}
