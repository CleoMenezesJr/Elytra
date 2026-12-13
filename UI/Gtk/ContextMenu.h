/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/ContextMenuRequest.h>

namespace Ladybird {

class MenuBuilder;
class WebContentView;

// Fills the menu that the page's context menu shows, with what the request is about: the page, a link, an image or
// some media.
void build_context_menu(MenuBuilder&, WebContentView&, WebView::ContextMenuRequest const&);

}
