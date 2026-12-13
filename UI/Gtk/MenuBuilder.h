/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/StringView.h>

#include <gio/gio.h>

namespace Ladybird {

// Builds a menu model whose items run callbacks, for a GtkPopoverMenu to show. Its actions go in a group of their own,
// which the widget that shows the menu takes under the builder's prefix.
class MenuBuilder {
public:
    explicit MenuBuilder(StringView prefix);
    ~MenuBuilder();

    void add_item(StringView label, Function<void()>, bool enabled = true);
    // An item that shows a check mark, as a GtkPopoverMenu does for an action with a boolean state.
    void add_check_item(StringView label, bool checked, Function<void()>, bool enabled = true);
    // Items after this go in a new section, which GTK sets apart with a separator, and gives the label if there is one.
    void add_section(StringView label = {});

    bool is_empty() const { return m_item_count == 0; }

    // The menu and the actions, which the caller then owns.
    GMenuModel* take_menu();
    GActionGroup* take_actions();

private:
    GSimpleAction* add_action(Function<void()>, GVariant* state);
    void finish_section();

    ByteString m_prefix;
    GMenu* m_menu { nullptr };
    GMenu* m_section { nullptr };
    ByteString m_section_label;
    GSimpleActionGroup* m_actions { nullptr };
    size_t m_item_count { 0 };
};

}
