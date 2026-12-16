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

// Adds the items that extensions made for a menu, each extension's in a section of its own, as the page's context menu
// and the menu of an extension in the extensions menu show them.
void add_extension_menu_items(MenuBuilder&, u64 view_id, Vector<WebView::ExtensionMenu> const&);

}
