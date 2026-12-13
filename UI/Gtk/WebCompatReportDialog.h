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

namespace WebCompatReportDialog {

// Asks what is wrong with the site of the tab, and sends that as a report, with a screenshot of the page as the user
// saw it and what they choose to include, as the Qt frontend does.
void present(BrowserWindow&, Tab&);

}

}
