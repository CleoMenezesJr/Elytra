/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <gtk/gtk.h>

namespace Ladybird::Shortcuts {

// Shows the keyboard shortcuts of the browser, as GNOME Web's dialog does.
void present(GtkWidget* parent);

}
