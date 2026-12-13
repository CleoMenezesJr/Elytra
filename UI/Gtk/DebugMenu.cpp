/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/UserAgent.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/DebugMenu.h>
#include <UI/Gtk/Tab.h>
#include <UI/Gtk/WebContentView.h>
#include <UI/Qt/HubConnection.h>

namespace Ladybird::DebugMenu {

// NB: What the debug menu asks of a page, it asks of the page of the window that the user is in.
static void send_debug_request(StringView request)
{
    auto* window = Application::the().active_window();
    auto* tab = window ? window->current_tab() : nullptr;
    auto* hub = HubConnection::the_if_connected();
    if (!tab || !hub)
        return;
    hub->async_view_debug_request(tab->view().view_id(), request, {});
}

static constexpr struct {
    char const* label;
    char const* request;
} dump_items[] = {
    { "Session History Tree", "dump-session-history" },
    { "DOM Tree", "dump-dom-tree" },
    { "Layout Tree", "dump-layout-tree" },
    { "Stacking Context Tree", "dump-stacking-context-tree" },
    { "Site Isolation Process Tree", "dump-site-isolation-process-tree" },
    { "Display List", "dump-display-list" },
    { "Style Sheets", "dump-style-sheets" },
    { "All Resolved Styles", "dump-all-resolved-styles" },
    { "CSS Errors", "dump-all-css-errors" },
    { "Local Storage", "dump-local-storage" },
    { "Session Storage", "dump-session-storage" },
};

static constexpr struct {
    char const* label;
    char const* request;
} page_items[] = {
    { "Report Leaked Documents", "report-leaked-documents" },
    { "Collect Garbage", "collect-garbage" },
    { "Crash Current Page", "crash-current-page" },
};

static void add_switch(GActionMap* map, char const* name, bool state, void (*on_change)(bool))
{
    auto* action = g_simple_action_new_stateful(name, nullptr, g_variant_new_boolean(state));
    g_signal_connect(action, "change-state", G_CALLBACK(+[](GSimpleAction* action, GVariant* value, gpointer on_change) {
        g_simple_action_set_state(action, value);
        reinterpret_cast<void (*)(bool)>(on_change)(g_variant_get_boolean(value));
    }),
        reinterpret_cast<gpointer>(on_change));
    g_action_map_add_action(map, G_ACTION(action));
    g_object_unref(action);
}

static void add_choice(GActionMap* map, char const* name, char const* state, void (*on_change)(char const*))
{
    auto* action = g_simple_action_new_stateful(name, G_VARIANT_TYPE_STRING, g_variant_new_string(state));
    g_signal_connect(action, "change-state", G_CALLBACK(+[](GSimpleAction* action, GVariant* value, gpointer on_change) {
        g_simple_action_set_state(action, value);
        reinterpret_cast<void (*)(char const*)>(on_change)(g_variant_get_string(value, nullptr));
    }),
        reinterpret_cast<gpointer>(on_change));
    g_action_map_add_action(map, G_ACTION(action));
    g_object_unref(action);
}

static char const* navigator_mode_name(Web::NavigatorCompatibilityMode mode)
{
    switch (mode) {
    case Web::NavigatorCompatibilityMode::Chrome:
        return "chrome";
    case Web::NavigatorCompatibilityMode::Gecko:
        return "gecko";
    case Web::NavigatorCompatibilityMode::WebKit:
        return "webkit";
    }
    VERIFY_NOT_REACHED();
}

void add_actions(GActionMap* map, Options const& options)
{
    auto* request = g_simple_action_new("debug-request", G_VARIANT_TYPE_STRING);
    g_signal_connect(request, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant* parameter, gpointer) {
        auto const* name = g_variant_get_string(parameter, nullptr);
        send_debug_request(StringView { name, strlen(name) });
    }),
        nullptr);
    g_action_map_add_action(map, G_ACTION(request));
    g_object_unref(request);

    auto add_plain = [&](char const* name, void (*on_activate)()) {
        auto* action = g_simple_action_new(name, nullptr);
        g_signal_connect(action, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant*, gpointer on_activate) {
            reinterpret_cast<void (*)()>(on_activate)();
        }),
            reinterpret_cast<gpointer>(on_activate));
        g_action_map_add_action(map, G_ACTION(action));
        g_object_unref(action);
    };
    add_plain("debug-dump-cookies", [] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_dump_cookies();
    });
    add_plain("debug-crash-compositor", [] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_crash_compositor_process();
    });

    add_switch(map, "debug-line-box-borders", false, [](bool shows) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_set_shows_line_box_borders(shows);
    });
    add_switch(map, "debug-caret-hit-test", false, [](bool shows) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_set_shows_caret_hit_test_debug_overlay(shows);
    });
    add_switch(map, "debug-scripting", options.scripting_enabled, [](bool enabled) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_set_scripting_enabled(enabled);
    });
    add_switch(map, "debug-block-pop-ups", options.blocks_pop_ups, [](bool blocks) {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_set_blocks_pop_ups(blocks);
    });

    // NB: The user agent is chosen by its name, which "Disabled" is for the default one.
    ByteString user_agent_name = "Disabled";
    for (auto const& user_agent : WebView::user_agents) {
        if (user_agent.value == options.user_agent.bytes_as_string_view())
            user_agent_name = user_agent.key;
    }
    add_choice(map, "debug-user-agent", user_agent_name.characters(), [](char const* name) {
        auto* hub = HubConnection::the_if_connected();
        if (!hub)
            return;
        auto key = StringView { name, strlen(name) };
        auto user_agent = WebView::user_agents.get(key).value_or(Web::default_user_agent);
        hub->async_set_user_agent_string(MUST(String::from_utf8(user_agent)));
    });

    add_choice(map, "debug-navigator-mode", navigator_mode_name(options.navigator_compatibility_mode), [](char const* name) {
        auto* hub = HubConnection::the_if_connected();
        if (!hub)
            return;
        auto mode = Web::NavigatorCompatibilityMode::Chrome;
        if (!strcmp(name, "gecko"))
            mode = Web::NavigatorCompatibilityMode::Gecko;
        else if (!strcmp(name, "webkit"))
            mode = Web::NavigatorCompatibilityMode::WebKit;
        hub->async_set_navigator_compatibility_mode(mode);
    });
}

static void append_request(GMenu* menu, char const* label, char const* request)
{
    auto* item = g_menu_item_new(label, nullptr);
    g_menu_item_set_action_and_target_value(item, "app.debug-request", g_variant_new_string(request));
    g_menu_append_item(menu, item);
    g_object_unref(item);
}

static void append_choice(GMenu* menu, char const* label, char const* action, char const* value)
{
    auto* item = g_menu_item_new(label, nullptr);
    g_menu_item_set_action_and_target_value(item, action, g_variant_new_string(value));
    g_menu_append_item(menu, item);
    g_object_unref(item);
}

GMenuModel* create_menu()
{
    auto* menu = g_menu_new();

    auto* dump = g_menu_new();
    for (auto const& item : dump_items)
        append_request(dump, item.label, item.request);
    g_menu_append(dump, "Cookies", "app.debug-dump-cookies");
    g_menu_append_submenu(menu, "_Dump", G_MENU_MODEL(dump));
    g_object_unref(dump);

    auto* overlays = g_menu_new();
    g_menu_append(overlays, "Show _Line Box Borders", "app.debug-line-box-borders");
    g_menu_append(overlays, "Show _Caret Hit Test Debug Overlay", "app.debug-caret-hit-test");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(overlays));
    g_object_unref(overlays);

    auto* page = g_menu_new();
    for (auto const& item : page_items)
        append_request(page, item.label, item.request);
    g_menu_append(page, "Crash Compositor Process", "app.debug-crash-compositor");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(page));
    g_object_unref(page);

    auto* identity = g_menu_new();
    auto* user_agents = g_menu_new();
    append_choice(user_agents, "Disabled", "app.debug-user-agent", "Disabled");
    for (auto const& user_agent : WebView::user_agents)
        append_choice(user_agents, ByteString { user_agent.key }.characters(), "app.debug-user-agent", ByteString { user_agent.key }.characters());
    g_menu_append_submenu(identity, "Spoof _User Agent", G_MENU_MODEL(user_agents));
    g_object_unref(user_agents);
    auto* navigator_modes = g_menu_new();
    append_choice(navigator_modes, "Chrome", "app.debug-navigator-mode", "chrome");
    append_choice(navigator_modes, "Gecko", "app.debug-navigator-mode", "gecko");
    append_choice(navigator_modes, "WebKit", "app.debug-navigator-mode", "webkit");
    g_menu_append_submenu(identity, "_Navigator Compatibility Mode", G_MENU_MODEL(navigator_modes));
    g_object_unref(navigator_modes);
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(identity));
    g_object_unref(identity);

    auto* switches = g_menu_new();
    g_menu_append(switches, "Enable _Scripting", "app.debug-scripting");
    g_menu_append(switches, "Block _Pop-ups", "app.debug-block-pop-ups");
    g_menu_append_section(menu, nullptr, G_MENU_MODEL(switches));
    g_object_unref(switches);

    return G_MENU_MODEL(menu);
}

}
