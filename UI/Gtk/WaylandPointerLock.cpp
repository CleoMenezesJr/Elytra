/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Optional.h>
#include <UI/Gtk/WaylandPointerLock.h>

#ifdef LADYBIRD_HAS_WAYLAND_POINTER_LOCK
#    include <gdk/wayland/gdkwayland.h>
#    include <string.h>
// NB: The generated listener functions cast the const away from the listeners they pass to libwayland.
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Wcast-qual"
#    include <pointer-constraints-unstable-v1-client-protocol.h>
#    include <relative-pointer-unstable-v1-client-protocol.h>
#    pragma GCC diagnostic pop
#    include <wayland-client.h>
#endif

namespace Ladybird {

#ifndef LADYBIRD_HAS_WAYLAND_POINTER_LOCK

OwnPtr<WaylandPointerLock> WaylandPointerLock::create(GtkWidget&, Function<void()>, Function<void(double, double)>, Function<void()>)
{
    return nullptr;
}

WaylandPointerLock::~WaylandPointerLock() = default;

#else

struct Globals {
    zwp_pointer_constraints_v1* pointer_constraints { nullptr };
    zwp_relative_pointer_manager_v1* relative_pointer_manager { nullptr };
};

// The compositor's globals for this, bound once for the whole process. They are bound on a queue of their own, so that
// waiting for them dispatches none of GTK's events, then moved to the queue that GTK dispatches.
static Globals const& globals_for(wl_display* display)
{
    static Optional<Globals> globals;
    if (globals.has_value())
        return *globals;
    globals = Globals {};

    auto* queue = wl_display_create_queue(display);
    auto* display_wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(display_wrapper), queue);
    auto* registry = wl_display_get_registry(display_wrapper);

    static wl_registry_listener const listener {
        .global = [](void* data, wl_registry* registry, uint32_t name, char const* interface, uint32_t) {
            auto& globals = *static_cast<Globals*>(data);
            if (strcmp(interface, zwp_pointer_constraints_v1_interface.name) == 0)
                globals.pointer_constraints = static_cast<zwp_pointer_constraints_v1*>(wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1));
            else if (strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0)
                globals.relative_pointer_manager = static_cast<zwp_relative_pointer_manager_v1*>(wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
        },
        .global_remove = [](void*, wl_registry*, uint32_t) {},
    };
    wl_registry_add_listener(registry, &listener, &*globals);
    wl_display_roundtrip_queue(display, queue);

    if (globals->pointer_constraints)
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(globals->pointer_constraints), nullptr);
    if (globals->relative_pointer_manager)
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(globals->relative_pointer_manager), nullptr);

    wl_registry_destroy(registry);
    wl_proxy_wrapper_destroy(display_wrapper);
    wl_event_queue_destroy(queue);
    return *globals;
}

OwnPtr<WaylandPointerLock> WaylandPointerLock::create(GtkWidget& widget, Function<void()> on_locked, Function<void(double dx, double dy)> on_motion, Function<void()> on_unlocked)
{
    auto* display = gtk_widget_get_display(&widget);
    if (!GDK_IS_WAYLAND_DISPLAY(display))
        return nullptr;
    auto* native = gtk_widget_get_native(&widget);
    auto* surface = native ? gtk_native_get_surface(native) : nullptr;
    auto* seat = gdk_display_get_default_seat(display);
    auto* device = seat ? gdk_seat_get_pointer(seat) : nullptr;
    if (!surface || !device)
        return nullptr;

    auto* wl_surface = gdk_wayland_surface_get_wl_surface(surface);
    auto* wl_pointer = gdk_wayland_device_get_wl_pointer(device);
    auto const& globals = globals_for(gdk_wayland_display_get_wl_display(display));
    if (!wl_surface || !wl_pointer || !globals.pointer_constraints || !globals.relative_pointer_manager)
        return nullptr;

    auto lock = adopt_own(*new WaylandPointerLock(move(on_locked), move(on_motion), move(on_unlocked)));
    // NB: The lock ends for good when the compositor ends it, as when the window loses the focus.
    lock->m_locked_pointer = zwp_pointer_constraints_v1_lock_pointer(globals.pointer_constraints, wl_surface, wl_pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT);
    lock->m_relative_pointer = zwp_relative_pointer_manager_v1_get_relative_pointer(globals.relative_pointer_manager, wl_pointer);
    if (!lock->m_locked_pointer || !lock->m_relative_pointer)
        return nullptr;

    static zwp_locked_pointer_v1_listener const locked_pointer_listener {
        .locked = [](void* data, zwp_locked_pointer_v1*) {
            static_cast<WaylandPointerLock*>(data)->m_on_locked();
        },
        .unlocked = [](void* data, zwp_locked_pointer_v1*) {
            auto& lock = *static_cast<WaylandPointerLock*>(data);
            if (lock.m_on_unlocked)
                lock.m_on_unlocked();
        },
    };
    zwp_locked_pointer_v1_add_listener(lock->m_locked_pointer, &locked_pointer_listener, lock.ptr());

    static zwp_relative_pointer_v1_listener const relative_pointer_listener {
        .relative_motion = [](void* data, zwp_relative_pointer_v1*, uint32_t, uint32_t, wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t, wl_fixed_t) {
            static_cast<WaylandPointerLock*>(data)->m_on_motion(wl_fixed_to_double(dx), wl_fixed_to_double(dy));
        },
    };
    zwp_relative_pointer_v1_add_listener(lock->m_relative_pointer, &relative_pointer_listener, lock.ptr());
    return lock;
}

WaylandPointerLock::WaylandPointerLock(Function<void()> on_locked, Function<void(double dx, double dy)> on_motion, Function<void()> on_unlocked)
    : m_on_locked(move(on_locked))
    , m_on_motion(move(on_motion))
    , m_on_unlocked(move(on_unlocked))
{
}

WaylandPointerLock::~WaylandPointerLock()
{
    if (m_relative_pointer)
        zwp_relative_pointer_v1_destroy(m_relative_pointer);
    if (m_locked_pointer)
        zwp_locked_pointer_v1_destroy(m_locked_pointer);
}

#endif

}
