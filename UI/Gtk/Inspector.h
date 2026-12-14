/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibGfx/Point.h>

#include <adwaita.h>

namespace Ladybird {

// The developer tools of one page, in a pane under it: the page's elements, with the style rules of the selected one,
// and its console. They are a client of the engine's DevTools server, as Firefox's developer tools would be, but in
// the window rather than in another browser.
// FIXME: Ladybird removed its own inspector in 2025 (commit 810d04b3f4b), which leaves only the server for Firefox's
//        developer tools. Should the engine get developer tools of its own again, use those here instead.
class Inspector {
    AK_MAKE_NONCOPYABLE(Inspector);
    AK_MAKE_NONMOVABLE(Inspector);
    AK_ALLOC_WITH_KMALLOC;

public:
    enum class View {
        Elements,
        Console,
    };

    // Where the tools go: beside the page, on one of three sides, or in a window of their own. Every page's tools
    // follow the choice, which the browser keeps.
    enum class Dock {
        Bottom,
        Left,
        Right,
        Window,
    };
    static Dock dock();
    static void set_dock(Dock);

    explicit Inspector(u64 view_id);
    ~Inspector();

    GtkWidget* widget() const { return m_root; }

    void show_view(View);
    // Lets the user pick an element in the page, which the inspector then selects.
    void start_picking();
    // Selects the element that the page's context menu was opened on, once the inspector can.
    void inspect_context_menu_element();
    // Selects the element at a point of the page's viewport, in CSS pixels.
    void inspect_element_at(double x, double y);

    Function<void()> on_close;
    Function<void()> on_dock_changed;

private:
    static Inspector* from_id(u64);

    void build_ui();
    void sync_dock_action();
public:
    // Lays the tools out for where they go.
    void set_dock_layout(Dock);

private:
    GtkWidget* build_elements_view();
    GtkWidget* build_styles_view();
    GtkWidget* build_console_view();

    void attach();
    void did_attach();
    void attach_to_target(JsonObject const& target);
    void detach_from_target();
    void show_status(char const* title, char const* description);

    // The DOM tree.
    GObject* item_for_node(JsonObject const& node);
    void load_children(GObject* item, GListStore* store);
    void when_children_loaded(String const& actor, Function<void()>);
    void reveal_node(JsonObject const& node_with_parents);
    void reveal_path(Vector<String> path, size_t index);
    Optional<guint> position_of(String const& actor) const;
    void node_selected(GObject* item);
    void highlight(Optional<String> actor);
    void set_picking(bool);

    // The selected element's styles.
    void load_styles(String const& actor);
    void show_rules(JsonObject const& applied);
    void show_rules_placeholder(char const* title);
    void show_computed();

    // The console.
    void resources_available(JsonObject const& packet);
    void add_console_line(String const& text, char const* css_class, char const* icon_name);
    void evaluate(String const& input);
    // Runs a script for the inspector itself, whose result goes to the callback rather than to the console.
    void evaluate_quietly(String const& script, Function<void(JsonObject const&)>);
    void evaluation_result(JsonObject const& packet);
    void clear_console();
    void scroll_console_to_end();

    u64 m_view_id { 0 };
    u64 m_id { 0 };

    GtkWidget* m_root { nullptr };
    GtkWidget* m_content_stack { nullptr };
    GtkWidget* m_status_page { nullptr };
    AdwViewStack* m_view_stack { nullptr };
    GtkWidget* m_pick_button { nullptr };
    GSimpleAction* m_dock_action { nullptr };
    GtkWidget* m_switcher { nullptr };
    GtkWidget* m_menu_button { nullptr };
    GtkWidget* m_close_button { nullptr };
    GtkWidget* m_bar { nullptr };
    bool m_bar_is_header_bar { false };
    GtkWidget* m_elements_paned { nullptr };
    GtkWidget* m_styles_box { nullptr };
    bool m_setting_pick_button { false };

    GListStore* m_root_store { nullptr };
    GtkTreeListModel* m_tree_model { nullptr };
    GtkSingleSelection* m_selection { nullptr };
    GtkWidget* m_tree_view { nullptr };
    HashMap<String, Vector<Function<void()>>> m_children_waiters;
    HashTable<String> m_loaded_children;
    HashMap<String, String> m_node_names;

    GtkWidget* m_rules_box { nullptr };
    GtkWidget* m_computed_label { nullptr };
    GtkWidget* m_computed_search { nullptr };
    GtkWidget* m_styles_stack { nullptr };
    JsonObject m_computed;
    Optional<String> m_styled_actor;

    GtkWidget* m_console_list { nullptr };
    GtkWidget* m_console_scroller { nullptr };
    GtkWidget* m_console_entry { nullptr };
    Vector<String> m_console_history;
    HashMap<String, Function<void(JsonObject const&)>> m_quiet_evaluations;
    Optional<Gfx::FloatPoint> m_inspect_point_when_attached;
    Optional<size_t> m_console_history_index;

    bool m_attached { false };
    bool m_inspect_when_attached { false };
    bool m_pick_when_attached { false };
    Optional<String> m_watcher_actor;
    Optional<String> m_target_actor;
    Optional<String> m_console_actor;
    Optional<String> m_inspector_actor;
    Optional<String> m_walker_actor;
    Optional<String> m_document_actor;
    Optional<String> m_page_style_actor;
    Optional<String> m_highlighter_actor;
    Optional<String> m_highlighted_actor;
    Vector<u64> m_listener_ids;
    Vector<u64> m_target_listener_ids;
    u64 m_closing_listener_id { 0 };
    bool m_opened_connection { false };
};

}
