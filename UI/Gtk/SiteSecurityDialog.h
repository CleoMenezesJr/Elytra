/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <gtk/gtk.h>

namespace Ladybird {

class BrowserWindow;
class Tab;

namespace SiteSecurityDialog {

// Shows how the page of the tab was reached, and the settings of its site, as GNOME Web's Security & Permissions
// dialog does.
void present(BrowserWindow&, Tab&);

}

}
