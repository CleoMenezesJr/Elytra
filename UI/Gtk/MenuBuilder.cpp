/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <UI/Gtk/MenuBuilder.h>

namespace Ladybird {

MenuBuilder::MenuBuilder(StringView prefix)
    : m_prefix(prefix)
    , m_menu(g_menu_new())
    , m_section(g_menu_new())
    , m_actions(g_simple_action_group_new())
{
}

MenuBuilder::~MenuBuilder()
{
    g_clear_object(&m_section);
    g_clear_object(&m_menu);
    g_clear_object(&m_actions);
}

GSimpleAction* MenuBuilder::add_action(Function<void()> callback, GVariant* state)
{
    auto name = ByteString::formatted("item-{}", m_item_count++);
    auto* action = state ? g_simple_action_new_stateful(name.characters(), nullptr, state) : g_simple_action_new(name.characters(), nullptr);

    auto* heap_callback = new Function<void()>(move(callback));
    g_signal_connect_data(action, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant*, gpointer user_data) {
        auto& callback = *static_cast<Function<void()>*>(user_data);
        if (callback)
            callback();
    }),
        heap_callback, [](gpointer user_data, GClosure*) { delete static_cast<Function<void()>*>(user_data); }, static_cast<GConnectFlags>(0));

    g_action_map_add_action(G_ACTION_MAP(m_actions), G_ACTION(action));
    return action;
}

void MenuBuilder::add_item(StringView label, Function<void()> callback, bool enabled)
{
    auto* action = add_action(move(callback), nullptr);
    g_simple_action_set_enabled(action, enabled);
    auto detailed_name = ByteString::formatted("{}.{}", m_prefix, g_action_get_name(G_ACTION(action)));
    auto label_string = ByteString { label };
    g_menu_append(m_section, label_string.characters(), detailed_name.characters());
    g_object_unref(action);
}

void MenuBuilder::add_check_item(StringView label, bool checked, Function<void()> callback, bool enabled)
{
    auto* action = add_action(move(callback), g_variant_new_boolean(checked));
    g_simple_action_set_enabled(action, enabled);
    auto detailed_name = ByteString::formatted("{}.{}", m_prefix, g_action_get_name(G_ACTION(action)));
    auto label_string = ByteString { label };
    g_menu_append(m_section, label_string.characters(), detailed_name.characters());
    g_object_unref(action);
}

void MenuBuilder::finish_section()
{
    if (g_menu_model_get_n_items(G_MENU_MODEL(m_section)) == 0)
        return;
    g_menu_append_section(m_menu, m_section_label.is_empty() ? nullptr : m_section_label.characters(), G_MENU_MODEL(m_section));
    g_object_unref(m_section);
    m_section = g_menu_new();
}

void MenuBuilder::add_section(StringView label)
{
    finish_section();
    m_section_label = label;
}

GMenuModel* MenuBuilder::take_menu()
{
    finish_section();
    return G_MENU_MODEL(exchange(m_menu, nullptr));
}

GActionGroup* MenuBuilder::take_actions()
{
    return G_ACTION_GROUP(exchange(m_actions, nullptr));
}

}
