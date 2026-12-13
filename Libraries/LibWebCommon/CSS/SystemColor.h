/*
 * Copyright (c) 2023, Sam Atkins <atkinssj@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibGfx/Color.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/Export.h>

// https://www.w3.org/TR/css-color-4/#css-system-colors
namespace Web::CSS::SystemColor {

WEBCOMMON_API Color accent_color(PreferredColorScheme);
// The accent color of the system, which a frontend may give in place of the built-in one.
WEBCOMMON_API void set_system_accent_color(Optional<Color>);
WEBCOMMON_API Color canvas(PreferredColorScheme);
WEBCOMMON_API Color canvas_text(PreferredColorScheme);
WEBCOMMON_API Color transform_selection_background_color(Color, PreferredColorScheme);
// A muted highlight for selections in windows that do not have focus.
WEBCOMMON_API Color inactive_highlight(PreferredColorScheme);
WEBCOMMON_API Color mark(PreferredColorScheme);
WEBCOMMON_API Color mark_text(PreferredColorScheme);

}
