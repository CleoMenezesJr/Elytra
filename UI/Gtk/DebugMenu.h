/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>

#include <gio/gio.h>

namespace Ladybird::DebugMenu {

// The page options that the debug menu starts out with, as the Hub tells them.
struct Options {
    String user_agent;
    Web::NavigatorCompatibilityMode navigator_compatibility_mode { Web::NavigatorCompatibilityMode::Chrome };
    bool scripting_enabled { true };
    bool blocks_pop_ups { true };
};

// Adds the actions of the debug menu to the application, as the Qt frontend's Debug menu has them.
void add_actions(GActionMap*, Options const&);

// The debug menu, for the main menu of a window, which shows it once the advanced settings ask for it.
GMenuModel* create_menu();

}
