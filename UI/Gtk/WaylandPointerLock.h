/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/Function.h>
#include <AK/OwnPtr.h>

#include <gtk/gtk.h>

struct zwp_locked_pointer_v1;
struct zwp_relative_pointer_v1;

namespace Ladybird {

// Holds the pointer in place over a widget's window, and reports how far it moves, through the Wayland compositor. GTK
// has no way to do this of its own. The compositor may end the lock at any time, as when the window loses the focus.
class WaylandPointerLock {
public:
    AK_ALLOC_WITH_KMALLOC;

    // Nothing where the display is not a Wayland one, or its compositor cannot lock the pointer.
    static OwnPtr<WaylandPointerLock> create(GtkWidget&, Function<void()> on_locked, Function<void(double dx, double dy)> on_motion, Function<void()> on_unlocked);
    ~WaylandPointerLock();

private:
    WaylandPointerLock(Function<void()> on_locked, Function<void(double dx, double dy)> on_motion, Function<void()> on_unlocked);

    Function<void()> m_on_locked;
    Function<void(double dx, double dy)> m_on_motion;
    Function<void()> m_on_unlocked;

    zwp_locked_pointer_v1* m_locked_pointer { nullptr };
    zwp_relative_pointer_v1* m_relative_pointer { nullptr };
};

}
