/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16String.h>
#include <LibGfx/Color.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectedFile.h>

#include <gtk/gtk.h>

namespace Ladybird {

class WebContentView;

// The pickers that a page's inputs open. Each answers the view it was opened for, if that view is still there once the
// user is done, and answers it once whatever the user does.
void show_file_picker(WebContentView&, Web::HTML::FileFilter const&, Web::HTML::AllowMultipleFiles);
void show_color_picker(WebContentView&, Color current_color);
void show_date_picker(WebContentView&, Utf16String const& input_type, Utf16String const& value, Utf16String const& minimum, Utf16String const& maximum);

}
