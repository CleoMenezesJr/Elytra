/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <gtk/gtk.h>

namespace Ladybird {

class BrowserWindow;

// Gives a Back or Forward button the pages it would go to, as GNOME Web's do: a secondary click or a long press shows
// them in a menu, and a middle click opens the next of them in a new tab. The direction is -1 for Back and 1 for
// Forward.
void attach_history_menu(BrowserWindow&, GtkWidget* button, int direction);

}
