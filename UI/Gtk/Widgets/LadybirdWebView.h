/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <gtk/gtk.h>

namespace Ladybird {

class WebContentView;

}

// The widget that shows a page. It draws what its WebContentView holds, and hands that view the user's input.
struct LadybirdWebView;

#define LADYBIRD_TYPE_WEB_VIEW (ladybird_web_view_get_type())
#define LADYBIRD_WEB_VIEW(obj) (reinterpret_cast<LadybirdWebView*>(obj))

GType ladybird_web_view_get_type(void);
LadybirdWebView* ladybird_web_view_new(void);
void ladybird_web_view_set_impl(LadybirdWebView*, Ladybird::WebContentView*);
Ladybird::WebContentView* ladybird_web_view_get_impl(LadybirdWebView*);
