/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonObject.h>
#include <AK/Noncopyable.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>

#include <gio/gio.h>

namespace Ladybird {

// The developer tools of each page talk to the engine's DevTools server, which speaks Firefox's remote debugging
// protocol: the same server that Firefox's developer tools would connect to. The server takes one client at a time, so
// every page's inspector shares this one connection, which is open while any of them is.
class DevToolsConnection {
    AK_MAKE_NONCOPYABLE(DevToolsConnection);
    AK_MAKE_NONMOVABLE(DevToolsConnection);
    AK_ALLOC_WITH_KMALLOC;

public:
    using Callback = Function<void(JsonObject const&)>;

    static DevToolsConnection& the();

    // Turns the server on if it is off, then connects to it. The callback hears whether that worked.
    void open(Function<void(bool)>);
    // Each inspector that opens the connection closes it once. The last one to close it turns the server off, if the
    // connection turned it on.
    void close();
    bool is_open() const { return m_connection; }

    // A request's answer comes from the actor it went to, after the answers to the requests sent there before it.
    void request(String const& actor, JsonObject message, Callback on_answer = {});
    // Events are packets that an actor sends of itself, which say what they are with a type.
    u64 listen(String const& actor, Callback);
    void stop_listening(u64);
    u64 listen_for_closing(Function<void()>);
    void stop_listening_for_closing(u64);

    // From the application, which hears from the Hub when the server goes on or off.
    void server_did_start(u16 port);
    void server_did_stop();
    bool is_turning_server_on() const { return m_turning_server_on; }

private:
    DevToolsConnection() = default;

    void connect(u16 port);
    void finish_opening(bool);
    void read_more();
    void received(ReadonlyBytes);
    void handle_packet(JsonObject const&);
    void drop_connection();

    GSocketConnection* m_connection { nullptr };
    GCancellable* m_cancellable { nullptr };
    ByteBuffer m_buffer;
    unsigned m_open_count { 0 };
    bool m_turning_server_on { false };
    bool m_turned_server_on { false };
    // NB: The server greets each client first, from the root actor, before it answers anything.
    bool m_awaiting_greeting { false };
    Vector<Function<void(bool)>> m_waiting_to_open;
    HashMap<String, Vector<Callback>> m_pending_answers;
    struct Listener {
        u64 id { 0 };
        String actor;
        Callback callback;
    };
    Vector<Listener> m_listeners;
    HashMap<u64, Function<void()>> m_closing_listeners;
    u64 m_next_listener_id { 1 };
};

}
