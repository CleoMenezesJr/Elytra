/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonValue.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <UI/Gtk/DevToolsConnection.h>
#include <UI/Gtk/Inspector.h>
#include <UI/Qt/HubConnection.h>

namespace Ladybird {

static HashMap<u64, Inspector*> s_inspectors;
static u64 s_next_inspector_id = 1;

static gpointer to_pointer(u64 id) { return reinterpret_cast<gpointer>(static_cast<uintptr_t>(id)); }
static u64 from_pointer(gpointer pointer) { return static_cast<u64>(reinterpret_cast<uintptr_t>(pointer)); }

static StringView name_of_dock(Inspector::Dock dock)
{
    switch (dock) {
    case Inspector::Dock::Bottom:
        return "bottom"sv;
    case Inspector::Dock::Left:
        return "left"sv;
    case Inspector::Dock::Right:
        return "right"sv;
    case Inspector::Dock::Window:
        return "window"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<Inspector::Dock> dock_named(StringView name)
{
    for (auto dock : { Inspector::Dock::Bottom, Inspector::Dock::Left, Inspector::Dock::Right, Inspector::Dock::Window }) {
        if (name_of_dock(dock) == name)
            return dock;
    }
    return {};
}

// NB: The choice is the GTK frontend's own, so it is kept in a file of its own rather than in the browser's settings.
static ByteString dock_settings_path()
{
    return ByteString::formatted("{}/elytra/developer-tools.ini", g_get_user_config_dir());
}

static Optional<Inspector::Dock> s_dock;

Inspector::Dock Inspector::dock()
{
    if (!s_dock.has_value()) {
        s_dock = Dock::Bottom;
        auto* key_file = g_key_file_new();
        if (g_key_file_load_from_file(key_file, dock_settings_path().characters(), G_KEY_FILE_NONE, nullptr)) {
            if (auto* name = g_key_file_get_string(key_file, "Developer Tools", "dock", nullptr)) {
                if (auto dock = dock_named(StringView { name, strlen(name) }); dock.has_value())
                    s_dock = *dock;
                g_free(name);
            }
        }
        g_key_file_free(key_file);
    }
    return *s_dock;
}

void Inspector::set_dock(Dock dock)
{
    if (Inspector::dock() == dock)
        return;
    s_dock = dock;

    auto* key_file = g_key_file_new();
    g_key_file_set_string(key_file, "Developer Tools", "dock", ByteString { name_of_dock(dock) }.characters());
    auto path = dock_settings_path();
    auto* directory = g_path_get_dirname(path.characters());
    g_mkdir_with_parents(directory, 0700);
    g_free(directory);
    g_key_file_save_to_file(key_file, path.characters(), nullptr);
    g_key_file_free(key_file);

    Vector<u64> ids;
    for (auto const& it : s_inspectors)
        ids.append(it.key);
    for (auto id : ids) {
        auto* inspector = from_id(id);
        if (!inspector)
            continue;
        inspector->sync_dock_action();
        if (inspector->on_dock_changed)
            inspector->on_dock_changed();
    }
}

// NB: The controls go in a bar across the tools while they are beside the page: the picker at its start, the views in
//     its middle, and the menu and the way out at its end. In a window of their own, they go in its header bar, whose
//     own close button is the way out, as the GNOME HIG has it.
void Inspector::set_dock_layout(Dock dock)
{
    bool in_window = dock == Dock::Window;
    if (m_bar) {
        if (m_bar_is_header_bar) {
            adw_header_bar_remove(ADW_HEADER_BAR(m_bar), m_pick_button);
            adw_header_bar_set_title_widget(ADW_HEADER_BAR(m_bar), nullptr);
            adw_header_bar_remove(ADW_HEADER_BAR(m_bar), m_menu_button);
        } else {
            gtk_center_box_set_start_widget(GTK_CENTER_BOX(m_bar), nullptr);
            gtk_center_box_set_center_widget(GTK_CENTER_BOX(m_bar), nullptr);
            auto* end_box = gtk_center_box_get_end_widget(GTK_CENTER_BOX(m_bar));
            gtk_box_remove(GTK_BOX(end_box), m_menu_button);
            gtk_box_remove(GTK_BOX(end_box), m_close_button);
        }
        adw_toolbar_view_remove(ADW_TOOLBAR_VIEW(m_root), m_bar);
        m_bar = nullptr;
    }

    if (in_window) {
        m_bar = adw_header_bar_new();
        adw_header_bar_pack_start(ADW_HEADER_BAR(m_bar), m_pick_button);
        adw_header_bar_set_title_widget(ADW_HEADER_BAR(m_bar), m_switcher);
        adw_header_bar_pack_end(ADW_HEADER_BAR(m_bar), m_menu_button);
    } else {
        m_bar = gtk_center_box_new();
        gtk_widget_add_css_class(m_bar, "toolbar");
        gtk_center_box_set_start_widget(GTK_CENTER_BOX(m_bar), m_pick_button);
        gtk_center_box_set_center_widget(GTK_CENTER_BOX(m_bar), m_switcher);
        auto* end_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(end_box), m_menu_button);
        gtk_box_append(GTK_BOX(end_box), m_close_button);
        gtk_center_box_set_end_widget(GTK_CENTER_BOX(m_bar), end_box);
    }
    m_bar_is_header_bar = in_window;
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(m_root), m_bar);

    // NB: Beside the page, the tools are tall and narrow, so the styles go under the elements rather than beside them.
    bool beside = dock == Dock::Left || dock == Dock::Right;
    gtk_orientable_set_orientation(GTK_ORIENTABLE(m_elements_paned), beside ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_size_request(m_styles_box, beside ? -1 : 280, beside ? 200 : -1);
    gtk_paned_set_position(GTK_PANED(m_elements_paned), -1);
}

void Inspector::sync_dock_action()
{
    g_simple_action_set_state(m_dock_action, g_variant_new_string(ByteString { name_of_dock(dock()) }.characters()));
}

Inspector* Inspector::from_id(u64 id)
{
    return s_inspectors.get(id).value_or(nullptr);
}

static Optional<String> copied(Optional<String const&> value)
{
    if (!value.has_value())
        return {};
    return *value;
}

static JsonObject message_of_type(StringView type)
{
    JsonObject message;
    message.set("type"sv, type);
    return message;
}

static String escape(StringView text)
{
    auto* escaped = g_markup_escape_text(text.characters_without_null_termination(), static_cast<gssize>(text.length()));
    auto result = MUST(String::from_utf8(StringView { escaped, strlen(escaped) }));
    g_free(escaped);
    return result;
}

static char const* actor_of(GObject* item)
{
    return static_cast<char const*>(g_object_get_data(item, "actor"));
}

// NB: A node shows as its markup would start: the tag and its attributes, a text's words, a comment, or the doctype.
static String markup_for_node(JsonObject const& node)
{
    auto node_type = node.get_integer<int>("nodeType"sv).value_or(0);
    auto name = node.get_string("displayName"sv).value_or("node"_string);
    StringBuilder builder;
    switch (node_type) {
    case 1: {
        builder.appendff("&lt;<b>{}</b>", escape(name));
        if (auto attributes = node.get_array("attrs"sv); attributes.has_value()) {
            attributes->for_each([&](JsonValue const& attribute) {
                if (!attribute.is_object())
                    return;
                auto attribute_name = attribute.as_object().get_string("name"sv).value_or({});
                auto attribute_value = attribute.as_object().get_string("value"sv).value_or({});
                builder.appendff(" {}=<span fgalpha=\"65%\">\"{}\"</span>", escape(attribute_name), escape(attribute_value));
            });
        }
        builder.append("&gt;"sv);
        break;
    }
    case 3: {
        auto text = node.get_string("nodeValue"sv).value_or({});
        builder.appendff("<span fgalpha=\"65%\">\"{}\"</span>", escape(text.bytes_as_string_view().trim_whitespace()));
        break;
    }
    case 8:
        builder.appendff("<i><span fgalpha=\"55%\">&lt;!--{}--&gt;</span></i>", escape(node.get_string("nodeValue"sv).value_or({})));
        break;
    case 10:
        builder.appendff("<span fgalpha=\"55%\">&lt;!DOCTYPE {}&gt;</span>", escape(name));
        break;
    default:
        builder.append(escape(name));
        break;
    }
    return MUST(builder.to_string());
}

// NB: A value from the page is a grip: a plain JSON value for a primitive, or an object that says what it is.
static String format_grip(JsonValue const& grip, bool quote_strings)
{
    if (grip.is_string())
        return quote_strings ? MUST(String::formatted("\"{}\"", grip.as_string())) : grip.as_string();
    if (grip.is_null())
        return "null"_string;
    if (!grip.is_object())
        return grip.serialized();

    auto const& object = grip.as_object();
    auto type = object.get_string("type"sv).value_or({});
    if (type == "undefined"sv || type == "NaN"sv || type == "Infinity"sv || type == "-Infinity"sv || type == "-0"sv || type == "null"sv)
        return type;
    if (type == "longString"sv)
        return object.get_string("initial"sv).value_or({});
    if (type == "symbol"sv)
        return MUST(String::formatted("Symbol({})", object.get_string("name"sv).value_or({})));
    if (type == "BigInt"sv)
        return MUST(String::formatted("{}n", object.get_string("text"sv).value_or({})));

    auto class_name = object.get_string("class"sv).value_or("Object"_string);
    auto preview = object.get_object("preview"sv);
    if (!preview.has_value())
        return class_name;
    auto kind = preview->get_string("kind"sv).value_or({});

    if (kind == "Error"sv) {
        return MUST(String::formatted("{}: {}", preview->get_string("name"sv).value_or(class_name), preview->get_string("message"sv).value_or({})));
    }
    if (kind == "DOMNode"sv) {
        auto node_name = preview->get_string("nodeName"sv).value_or(class_name);
        return MUST(String::formatted("<{}>", node_name.to_ascii_lowercase()));
    }
    if (kind == "ArrayLike"sv) {
        auto length = preview->get_integer<u64>("length"sv).value_or(0);
        if (auto items = preview->get_array("items"sv); items.has_value()) {
            StringBuilder builder;
            builder.appendff("{}({}) [", class_name, length);
            for (size_t i = 0; i < items->size(); ++i)
                builder.appendff("{}{}", i ? ", "sv : ""sv, format_grip(items->at(i), true));
            builder.append(']');
            return MUST(builder.to_string());
        }
        return MUST(String::formatted("{}({})", class_name, length));
    }
    if (class_name == "Function"sv)
        return MUST(String::formatted("function {}()", object.get_string("name"sv).value_or({})));
    if (auto properties = preview->get_object("ownProperties"sv); properties.has_value()) {
        StringBuilder builder;
        builder.append(class_name == "Object"sv ? ""sv : class_name.bytes_as_string_view());
        builder.append(class_name == "Object"sv ? "{ "sv : " { "sv);
        bool first = true;
        properties->for_each_member([&](String const& name, JsonValue const& descriptor) {
            builder.appendff("{}{}: ", first ? ""sv : ", "sv, name);
            first = false;
            if (descriptor.is_object() && descriptor.as_object().has("value"sv))
                builder.append(format_grip(*descriptor.as_object().get("value"sv), true));
            else
                builder.append("…"sv);
        });
        builder.append(" }"sv);
        return MUST(builder.to_string());
    }
    return class_name;
}

Inspector::Inspector(u64 view_id)
    : m_view_id(view_id)
    , m_id(s_next_inspector_id++)
{
    s_inspectors.set(m_id, this);
    build_ui();
    attach();
}

Inspector::~Inspector()
{
    s_inspectors.remove(m_id);
    auto& connection = DevToolsConnection::the();
    if (m_attached) {
        highlight({});
        if (m_walker_actor.has_value() && m_pick_button && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(m_pick_button)))
            connection.request(*m_walker_actor, message_of_type("cancelPick"sv));
    }
    for (auto id : m_listener_ids)
        connection.stop_listening(id);
    for (auto id : m_target_listener_ids)
        connection.stop_listening(id);
    if (m_closing_listener_id)
        connection.stop_listening_for_closing(m_closing_listener_id);
    if (m_opened_connection)
        connection.close();
    g_clear_object(&m_pick_button);
    g_clear_object(&m_switcher);
    g_clear_object(&m_menu_button);
    g_clear_object(&m_close_button);
    g_clear_object(&m_selection);
    g_clear_object(&m_tree_model);
    g_object_unref(m_root);
}

void Inspector::build_ui()
{
    m_root = adw_toolbar_view_new();
    g_object_ref_sink(m_root);
    gtk_widget_add_css_class(m_root, "view");

    m_pick_button = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(m_pick_button), "find-location-symbolic");
    gtk_widget_set_tooltip_text(m_pick_button, "Pick Element");
    g_signal_connect(m_pick_button, "toggled", G_CALLBACK(+[](GtkToggleButton* button, gpointer data) {
        auto* self = Inspector::from_id(from_pointer(data));
        if (!self || self->m_setting_pick_button)
            return;
        self->set_picking(gtk_toggle_button_get_active(button));
    }),
        to_pointer(m_id));
    g_object_ref_sink(m_pick_button);

    m_view_stack = ADW_VIEW_STACK(adw_view_stack_new());
    adw_view_stack_add_titled_with_icon(m_view_stack, build_elements_view(), "elements", "Elements", "view-list-symbolic");
    adw_view_stack_add_titled_with_icon(m_view_stack, build_console_view(), "console", "Console", "utilities-terminal-symbolic");
    m_switcher = adw_inline_view_switcher_new();
    adw_inline_view_switcher_set_stack(ADW_INLINE_VIEW_SWITCHER(m_switcher), m_view_stack);
    g_object_ref_sink(m_switcher);

    // NB: Where the tools go is a choice, so it is a menu of radio items, as the GNOME HIG asks.
    auto* actions = g_simple_action_group_new();
    m_dock_action = g_simple_action_new_stateful("dock", G_VARIANT_TYPE_STRING, g_variant_new_string(ByteString { name_of_dock(dock()) }.characters()));
    g_signal_connect(m_dock_action, "change-state", G_CALLBACK(+[](GSimpleAction*, GVariant* value, gpointer) {
        auto const* name = g_variant_get_string(value, nullptr);
        if (auto dock = dock_named(StringView { name, strlen(name) }); dock.has_value())
            Inspector::set_dock(*dock);
    }),
        nullptr);
    g_action_map_add_action(G_ACTION_MAP(actions), G_ACTION(m_dock_action));
    g_object_unref(m_dock_action);
    gtk_widget_insert_action_group(m_root, "inspector", G_ACTION_GROUP(actions));
    g_object_unref(actions);

    auto* dock_menu = g_menu_new();
    auto* dock_section = g_menu_new();
    g_menu_append(dock_section, "Dock to _Bottom", "inspector.dock::bottom");
    g_menu_append(dock_section, "Dock to _Left", "inspector.dock::left");
    g_menu_append(dock_section, "Dock to _Right", "inspector.dock::right");
    g_menu_append(dock_section, "Separate _Window", "inspector.dock::window");
    g_menu_append_section(dock_menu, nullptr, G_MENU_MODEL(dock_section));
    g_object_unref(dock_section);
    m_menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(m_menu_button), "view-more-symbolic");
    gtk_widget_set_tooltip_text(m_menu_button, "Developer Tools Menu");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(m_menu_button), G_MENU_MODEL(dock_menu));
    g_object_unref(dock_menu);
    g_object_ref_sink(m_menu_button);

    m_close_button = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_set_tooltip_text(m_close_button, "Close Developer Tools");
    g_signal_connect(m_close_button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        if (auto* self = Inspector::from_id(from_pointer(data)); self && self->on_close)
            self->on_close();
    }),
        to_pointer(m_id));
    g_object_ref_sink(m_close_button);

    adw_toolbar_view_set_top_bar_style(ADW_TOOLBAR_VIEW(m_root), ADW_TOOLBAR_RAISED_BORDER);

    m_status_page = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(m_status_page), "applications-engineering-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(m_status_page), "Starting Developer Tools");
    gtk_widget_add_css_class(m_status_page, "compact");

    set_dock_layout(dock());

    m_content_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(m_content_stack), m_status_page, "status");
    gtk_stack_add_named(GTK_STACK(m_content_stack), GTK_WIDGET(m_view_stack), "views");
    gtk_stack_set_visible_child_name(GTK_STACK(m_content_stack), "status");
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(m_root), m_content_stack);
}

GtkWidget* Inspector::build_elements_view()
{
    m_root_store = g_list_store_new(G_TYPE_OBJECT);
    m_tree_model = gtk_tree_list_model_new(G_LIST_MODEL(m_root_store), FALSE, FALSE, [](gpointer item, gpointer data) -> GListModel* {
        auto* self = Inspector::from_id(from_pointer(data));
        if (!self || !GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "has-children")))
            return nullptr;
        auto* store = g_list_store_new(G_TYPE_OBJECT);
        self->load_children(G_OBJECT(item), store);
        return G_LIST_MODEL(store);
    },
        to_pointer(m_id), nullptr);
    m_selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(m_tree_model)));
    gtk_single_selection_set_autoselect(m_selection, FALSE);
    gtk_single_selection_set_can_unselect(m_selection, TRUE);
    g_signal_connect(m_selection, "notify::selected-item", G_CALLBACK(+[](GtkSingleSelection* selection, GParamSpec*, gpointer data) {
        auto* self = Inspector::from_id(from_pointer(data));
        if (!self)
            return;
        auto* row = gtk_single_selection_get_selected_item(selection);
        self->node_selected(row ? G_OBJECT(gtk_tree_list_row_get_item(GTK_TREE_LIST_ROW(row))) : nullptr);
    }),
        to_pointer(m_id));

    auto* factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* list_item, gpointer data) {
        auto* expander = gtk_tree_expander_new();
        gtk_tree_expander_set_indent_for_icon(GTK_TREE_EXPANDER(expander), TRUE);
        auto* label = gtk_label_new(nullptr);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(label, "monospace");
        gtk_tree_expander_set_child(GTK_TREE_EXPANDER(expander), label);
        gtk_list_item_set_child(list_item, expander);

        // NB: The element under the pointer lights up in the page, as in every browser's inspector.
        auto* motion = gtk_event_controller_motion_new();
        g_signal_connect(motion, "enter", G_CALLBACK(+[](GtkEventControllerMotion* motion, double, double, gpointer data) {
            auto* self = Inspector::from_id(from_pointer(data));
            auto const* actor = static_cast<char const*>(g_object_get_data(G_OBJECT(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(motion))), "actor"));
            if (self && actor)
                self->highlight(MUST(String::from_utf8(StringView { actor, strlen(actor) })));
        }),
            data);
        gtk_widget_add_controller(expander, motion);
    }),
        to_pointer(m_id));
    g_signal_connect(factory, "bind", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* list_item, gpointer) {
        auto* row = GTK_TREE_LIST_ROW(gtk_list_item_get_item(list_item));
        auto* expander = gtk_list_item_get_child(list_item);
        gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(expander), row);
        auto* item = G_OBJECT(gtk_tree_list_row_get_item(row));
        gtk_label_set_markup(GTK_LABEL(gtk_tree_expander_get_child(GTK_TREE_EXPANDER(expander))), static_cast<char const*>(g_object_get_data(item, "markup")));
        g_object_set_data_full(G_OBJECT(expander), "actor", g_strdup(actor_of(item)), g_free);
        g_object_unref(item);
    }),
        nullptr);

    m_tree_view = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(m_selection)), factory);
    gtk_widget_add_css_class(m_tree_view, "inspector-tree");
    auto* leave = gtk_event_controller_motion_new();
    g_signal_connect(leave, "leave", G_CALLBACK(+[](GtkEventControllerMotion*, gpointer data) {
        if (auto* self = Inspector::from_id(from_pointer(data)))
            self->highlight({});
    }),
        to_pointer(m_id));
    gtk_widget_add_controller(m_tree_view, leave);

    auto* tree_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tree_scroller), m_tree_view);
    gtk_widget_set_hexpand(tree_scroller, TRUE);

    auto* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    m_elements_paned = paned;
    gtk_paned_set_wide_handle(GTK_PANED(paned), TRUE);
    gtk_paned_set_start_child(GTK_PANED(paned), tree_scroller);
    gtk_paned_set_end_child(GTK_PANED(paned), build_styles_view());
    gtk_paned_set_resize_end_child(GTK_PANED(paned), FALSE);
    gtk_paned_set_shrink_end_child(GTK_PANED(paned), FALSE);
    return paned;
}

GtkWidget* Inspector::build_styles_view()
{
    auto* stack = adw_view_stack_new();
    m_styles_stack = stack;

    m_rules_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(m_rules_box, 12);
    gtk_widget_set_margin_bottom(m_rules_box, 12);
    gtk_widget_set_margin_start(m_rules_box, 12);
    gtk_widget_set_margin_end(m_rules_box, 12);
    show_rules_placeholder("No Element Selected");
    auto* rules_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rules_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(rules_scroller), m_rules_box);
    adw_view_stack_add_titled(ADW_VIEW_STACK(stack), rules_scroller, "rules", "Rules");

    auto* computed_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    m_computed_search = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(m_computed_search), "Filter properties");
    gtk_widget_set_margin_top(m_computed_search, 6);
    gtk_widget_set_margin_start(m_computed_search, 6);
    gtk_widget_set_margin_end(m_computed_search, 6);
    g_signal_connect(m_computed_search, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer data) {
        if (auto* self = Inspector::from_id(from_pointer(data)))
            self->show_computed();
    }),
        to_pointer(m_id));
    gtk_box_append(GTK_BOX(computed_box), m_computed_search);
    m_computed_label = gtk_label_new(nullptr);
    gtk_label_set_xalign(GTK_LABEL(m_computed_label), 0);
    gtk_label_set_yalign(GTK_LABEL(m_computed_label), 0);
    gtk_label_set_selectable(GTK_LABEL(m_computed_label), TRUE);
    gtk_label_set_wrap(GTK_LABEL(m_computed_label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(m_computed_label), PANGO_WRAP_WORD_CHAR);
    gtk_widget_add_css_class(m_computed_label, "monospace");
    gtk_widget_set_margin_start(m_computed_label, 12);
    gtk_widget_set_margin_end(m_computed_label, 12);
    gtk_widget_set_margin_bottom(m_computed_label, 12);
    auto* computed_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(computed_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(computed_scroller), m_computed_label);
    gtk_widget_set_vexpand(computed_scroller, TRUE);
    gtk_box_append(GTK_BOX(computed_box), computed_scroller);
    adw_view_stack_add_titled(ADW_VIEW_STACK(stack), computed_box, "computed", "Computed");

    auto* switcher = adw_inline_view_switcher_new();
    adw_inline_view_switcher_set_stack(ADW_INLINE_VIEW_SWITCHER(switcher), ADW_VIEW_STACK(stack));
    gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(switcher, 6);
    gtk_widget_set_margin_bottom(switcher, 6);

    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    m_styles_box = box;
    gtk_box_append(GTK_BOX(box), switcher);
    gtk_box_append(GTK_BOX(box), stack);
    gtk_widget_set_vexpand(stack, TRUE);
    return box;
}

GtkWidget* Inspector::build_console_view()
{
    m_console_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(m_console_list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(m_console_list, "inspector-console");
    auto* console_placeholder = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(console_placeholder), "utilities-terminal-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(console_placeholder), "No Messages");
    adw_status_page_set_description(ADW_STATUS_PAGE(console_placeholder), "What the page logs shows here, and what you run below");
    gtk_widget_add_css_class(console_placeholder, "compact");
    gtk_list_box_set_placeholder(GTK_LIST_BOX(m_console_list), console_placeholder);
    m_console_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(m_console_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(m_console_scroller), m_console_list);
    gtk_widget_set_vexpand(m_console_scroller, TRUE);

    auto* input_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(input_box, "toolbar");
    auto* prompt = gtk_label_new("›");
    gtk_widget_add_css_class(prompt, "dim-label");
    gtk_widget_add_css_class(prompt, "monospace");
    gtk_box_append(GTK_BOX(input_box), prompt);
    m_console_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(m_console_entry), "Run JavaScript in the page");
    gtk_widget_add_css_class(m_console_entry, "monospace");
    gtk_widget_add_css_class(m_console_entry, "flat");
    gtk_widget_set_hexpand(m_console_entry, TRUE);
    g_signal_connect(m_console_entry, "activate", G_CALLBACK(+[](GtkEntry* entry, gpointer data) {
        auto* self = Inspector::from_id(from_pointer(data));
        auto const* text = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (!self || !text || !*text)
            return;
        self->evaluate(MUST(String::from_utf8(StringView { text, strlen(text) })));
        gtk_editable_set_text(GTK_EDITABLE(entry), "");
    }),
        to_pointer(m_id));
    // NB: Up and down go through what was run before, as in every console.
    auto* keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer data) -> gboolean {
        auto* self = Inspector::from_id(from_pointer(data));
        if (!self || self->m_console_history.is_empty() || (keyval != GDK_KEY_Up && keyval != GDK_KEY_Down))
            return FALSE;
        auto count = self->m_console_history.size();
        if (keyval == GDK_KEY_Up)
            self->m_console_history_index = self->m_console_history_index.has_value() ? (*self->m_console_history_index > 0 ? *self->m_console_history_index - 1 : 0) : count - 1;
        else if (self->m_console_history_index.has_value())
            self->m_console_history_index = *self->m_console_history_index + 1 < count ? Optional<size_t> { *self->m_console_history_index + 1 } : Optional<size_t> {};
        auto text = self->m_console_history_index.has_value() ? self->m_console_history[*self->m_console_history_index].to_byte_string() : ByteString {};
        gtk_editable_set_text(GTK_EDITABLE(self->m_console_entry), text.characters());
        gtk_editable_set_position(GTK_EDITABLE(self->m_console_entry), -1);
        return TRUE;
    }),
        to_pointer(m_id));
    gtk_widget_add_controller(m_console_entry, keys);
    gtk_box_append(GTK_BOX(input_box), m_console_entry);

    auto* clear_button = gtk_button_new_from_icon_name("edit-clear-all-symbolic");
    gtk_widget_set_tooltip_text(clear_button, "Clear Console");
    gtk_widget_add_css_class(clear_button, "flat");
    g_signal_connect(clear_button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        if (auto* self = Inspector::from_id(from_pointer(data)))
            self->clear_console();
    }),
        to_pointer(m_id));
    gtk_box_append(GTK_BOX(input_box), clear_button);

    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), m_console_scroller);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(box), input_box);
    return box;
}

void Inspector::show_view(View view)
{
    adw_view_stack_set_visible_child_name(m_view_stack, view == View::Elements ? "elements" : "console");
    if (view == View::Console)
        gtk_widget_grab_focus(m_console_entry);
}

void Inspector::show_status(char const* title, char const* description)
{
    adw_status_page_set_title(ADW_STATUS_PAGE(m_status_page), title);
    adw_status_page_set_description(ADW_STATUS_PAGE(m_status_page), description);
    gtk_stack_set_visible_child_name(GTK_STACK(m_content_stack), "status");
}

void Inspector::attach()
{
    m_opened_connection = true;
    DevToolsConnection::the().open([id = m_id](bool opened) {
        auto* self = Inspector::from_id(id);
        if (!self) {
            if (opened)
                DevToolsConnection::the().close();
            return;
        }
        if (!opened) {
            self->m_opened_connection = false;
            self->show_status("Developer Tools Could Not Start", "Another debugger, such as Firefox's developer tools, may be connected to the browser");
            return;
        }
        self->did_attach();
    });
}

void Inspector::did_attach()
{
    auto& connection = DevToolsConnection::the();
    m_closing_listener_id = connection.listen_for_closing([id = m_id] {
        auto* self = Inspector::from_id(id);
        if (!self)
            return;
        self->m_closing_listener_id = 0;
        self->m_opened_connection = false;
        self->m_attached = false;
        self->m_listener_ids.clear();
        self->m_target_listener_ids.clear();
        self->show_status("Developer Tools Stopped", "Close them and open them again to start them anew");
    });

    connection.request("root"_string, message_of_type("listTabs"sv), [id = m_id](JsonObject const& answer) {
        auto* self = Inspector::from_id(id);
        if (!self)
            return;
        Optional<String> tab_actor;
        if (auto tabs = answer.get_array("tabs"sv); tabs.has_value()) {
            tabs->for_each([&](JsonValue const& tab) {
                if (tab.is_object() && tab.as_object().get_integer<u64>("browserId"sv) == self->m_view_id)
                    tab_actor = copied(tab.as_object().get_string("actor"sv));
            });
        }
        if (!tab_actor.has_value()) {
            self->show_status("Page Cannot Be Inspected", nullptr);
            return;
        }
        DevToolsConnection::the().request(*tab_actor, message_of_type("getWatcher"sv), [id](JsonObject const& answer) {
            auto* self = Inspector::from_id(id);
            auto watcher = answer.get_string("actor"sv);
            if (!self || !watcher.has_value())
                return;
            self->m_watcher_actor = *watcher;
            self->m_listener_ids.append(DevToolsConnection::the().listen(*watcher, [id](JsonObject const& event) {
                auto* self = Inspector::from_id(id);
                if (!self)
                    return;
                auto type = event.get_string("type"sv).value_or({});
                if (type == "target-available-form"sv) {
                    if (auto target = event.get_object("target"sv); target.has_value())
                        self->attach_to_target(*target);
                } else if (type == "target-destroyed-form"sv) {
                    self->detach_from_target();
                }
            }));
            auto watch = message_of_type("watchTargets"sv);
            watch.set("targetType"sv, "frame"sv);
            DevToolsConnection::the().request(*watcher, move(watch));
        });
    });
}

void Inspector::attach_to_target(JsonObject const& target)
{
    detach_from_target();
    auto& connection = DevToolsConnection::the();
    m_target_actor = copied(target.get_string("actor"sv));
    m_console_actor = copied(target.get_string("consoleActor"sv));
    m_inspector_actor = copied(target.get_string("inspectorActor"sv));
    if (!m_target_actor.has_value() || !m_console_actor.has_value() || !m_inspector_actor.has_value())
        return;
    m_attached = true;
    gtk_stack_set_visible_child_name(GTK_STACK(m_content_stack), "views");

    m_target_listener_ids.append(connection.listen(*m_target_actor, [id = m_id](JsonObject const& event) {
        if (auto* self = Inspector::from_id(id); self && event.get_string("type"sv) == "resources-available-array"sv)
            self->resources_available(event);
    }));
    m_target_listener_ids.append(connection.listen(*m_console_actor, [id = m_id](JsonObject const& event) {
        auto* self = Inspector::from_id(id);
        if (!self)
            return;
        auto type = event.get_string("type"sv).value_or({});
        if (type == "evaluationResult"sv) {
            auto result_id = event.get_string("resultID"sv);
            if (result_id.has_value()) {
                if (auto callback = self->m_quiet_evaluations.take(*result_id); callback.has_value()) {
                    (*callback)(event);
                    return;
                }
            }
            self->evaluation_result(event);
            return;
        }
        // NB: The page's context menu asks to inspect an element through the console, as Firefox expects.
        if (type == "inspectObject"sv && self->m_walker_actor.has_value()) {
            auto grip = event.get_object("objectActor"sv);
            auto reference = grip.has_value() ? grip->get_object("contentDomReference"sv) : Optional<JsonObject const&> {};
            if (!reference.has_value())
                return;
            auto request = message_of_type("getNodeActorFromContentDomReference"sv);
            request.set("contentDomReference"sv, *reference);
            DevToolsConnection::the().request(*self->m_walker_actor, move(request), [id](JsonObject const& answer) {
                auto* self = Inspector::from_id(id);
                auto front = answer.get_object("nodeFront"sv);
                if (!self || !front.has_value())
                    return;
                self->show_view(View::Elements);
                self->reveal_node(*front);
            });
        }
    }));

    auto watch = message_of_type("watchResources"sv);
    JsonArray resource_types;
    resource_types.must_append("console-message"sv);
    resource_types.must_append("error-message"sv);
    watch.set("resourceTypes"sv, move(resource_types));
    if (m_watcher_actor.has_value())
        connection.request(*m_watcher_actor, move(watch));

    auto get_walker = message_of_type("getWalker"sv);
    get_walker.set("options"sv, JsonObject {});
    connection.request(*m_inspector_actor, move(get_walker), [id = m_id](JsonObject const& answer) {
        auto* self = Inspector::from_id(id);
        auto walker = answer.get_object("walker"sv);
        if (!self || !walker.has_value())
            return;
        auto walker_actor = walker->get_string("actor"sv);
        auto root = walker->get_object("root"sv);
        if (!walker_actor.has_value() || !root.has_value())
            return;
        self->m_walker_actor = *walker_actor;
        self->m_target_listener_ids.append(DevToolsConnection::the().listen(*walker_actor, [id](JsonObject const& event) {
            auto* self = Inspector::from_id(id);
            if (!self)
                return;
            auto type = event.get_string("type"sv).value_or({});
            if (type == "pickerNodePicked"sv) {
                self->m_setting_pick_button = true;
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->m_pick_button), FALSE);
                self->m_setting_pick_button = false;
                if (auto node = event.get_object("node"sv); node.has_value())
                    self->reveal_node(*node);
            } else if (type == "pickerNodeCanceled"sv) {
                self->m_setting_pick_button = true;
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->m_pick_button), FALSE);
                self->m_setting_pick_button = false;
            }
        }));

        // NB: The tree starts at the document's children, which the document itself would only indent.
        auto* document = self->item_for_node(*root);
        self->m_document_actor = copied(root->get_string("actor"sv));
        self->load_children(document, self->m_root_store);
        g_object_unref(document);

        if (self->m_pick_when_attached) {
            self->m_pick_when_attached = false;
            self->start_picking();
        }
        if (auto point = self->m_inspect_point_when_attached; point.has_value()) {
            self->m_inspect_point_when_attached.clear();
            self->inspect_element_at(point->x(), point->y());
        }
        if (self->m_inspect_when_attached) {
            self->m_inspect_when_attached = false;
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_view_inspect_context_menu_element(self->m_view_id);
        }
    });

    connection.request(*m_inspector_actor, message_of_type("getPageStyle"sv), [id = m_id](JsonObject const& answer) {
        auto* self = Inspector::from_id(id);
        auto page_style = answer.get_object("pageStyle"sv);
        if (self && page_style.has_value())
            self->m_page_style_actor = copied(page_style->get_string("actor"sv));
    });
    auto get_highlighter = message_of_type("getHighlighterByType"sv);
    get_highlighter.set("typeName"sv, "BoxModelHighlighter"sv);
    connection.request(*m_inspector_actor, move(get_highlighter), [id = m_id](JsonObject const& answer) {
        auto* self = Inspector::from_id(id);
        auto highlighter = answer.get_object("highlighter"sv);
        if (self && highlighter.has_value())
            self->m_highlighter_actor = copied(highlighter->get_string("actor"sv));
    });
}

// NB: A page that goes away takes its elements with it, and the console starts over with the next one.
void Inspector::detach_from_target()
{
    auto& connection = DevToolsConnection::the();
    for (auto id : m_target_listener_ids)
        connection.stop_listening(id);
    m_target_listener_ids.clear();
    m_target_actor.clear();
    m_console_actor.clear();
    m_inspector_actor.clear();
    m_walker_actor.clear();
    m_document_actor.clear();
    m_quiet_evaluations.clear();
    m_page_style_actor.clear();
    m_highlighter_actor.clear();
    m_highlighted_actor.clear();
    m_styled_actor.clear();
    m_children_waiters.clear();
    m_loaded_children.clear();
    m_node_names.clear();
    g_list_store_remove_all(m_root_store);
    show_rules_placeholder("No Element Selected");
    m_computed = {};
    show_computed();
    clear_console();
}

GObject* Inspector::item_for_node(JsonObject const& node)
{
    auto* item = G_OBJECT(g_object_new(G_TYPE_OBJECT, nullptr));
    auto actor = node.get_string("actor"sv).value_or({});
    g_object_set_data_full(item, "actor", g_strdup(actor.to_byte_string().characters()), g_free);
    g_object_set_data_full(item, "markup", g_strdup(markup_for_node(node).to_byte_string().characters()), g_free);
    g_object_set_data(item, "node-type", GINT_TO_POINTER(node.get_integer<int>("nodeType"sv).value_or(0)));
    g_object_set_data(item, "has-children", GINT_TO_POINTER(node.get_integer<u64>("numChildren"sv).value_or(0) > 0));
    m_node_names.set(actor, node.get_string("displayName"sv).value_or({}));
    return item;
}

void Inspector::load_children(GObject* item, GListStore* store)
{
    if (!m_walker_actor.has_value())
        return;
    auto actor = MUST(String::from_utf8(StringView { actor_of(item), strlen(actor_of(item)) }));
    auto request = message_of_type("children"sv);
    request.set("node"sv, actor);
    // NB: The store goes away with its row, if the row folds before the children come.
    auto* weak_store = g_new0(GWeakRef, 1);
    g_weak_ref_init(weak_store, store);
    DevToolsConnection::the().request(*m_walker_actor, move(request), [id = m_id, actor, weak_store](JsonObject const& answer) {
        auto* store = static_cast<GListStore*>(g_weak_ref_get(weak_store));
        g_weak_ref_clear(weak_store);
        g_free(weak_store);
        auto* self = Inspector::from_id(id);
        if (!self || !store) {
            if (store)
                g_object_unref(store);
            return;
        }
        if (auto nodes = answer.get_array("nodes"sv); nodes.has_value()) {
            nodes->for_each([&](JsonValue const& node) {
                if (!node.is_object())
                    return;
                auto* child = self->item_for_node(node.as_object());
                g_list_store_append(store, child);
                g_object_unref(child);
            });
        }
        g_object_unref(store);
        self->m_loaded_children.set(actor);
        if (auto waiters = self->m_children_waiters.take(actor); waiters.has_value()) {
            for (auto& waiter : *waiters)
                waiter();
        }
    });
}

void Inspector::when_children_loaded(String const& actor, Function<void()> callback)
{
    if (m_loaded_children.contains(actor)) {
        callback();
        return;
    }
    m_children_waiters.ensure(actor).append(move(callback));
}

Optional<guint> Inspector::position_of(String const& actor) const
{
    auto count = g_list_model_get_n_items(G_LIST_MODEL(m_tree_model));
    for (guint i = 0; i < count; ++i) {
        auto* row = gtk_tree_list_model_get_row(m_tree_model, i);
        auto* item = G_OBJECT(gtk_tree_list_row_get_item(row));
        bool matches = actor.bytes_as_string_view() == StringView { actor_of(item), strlen(actor_of(item)) };
        g_object_unref(item);
        g_object_unref(row);
        if (matches)
            return i;
    }
    return {};
}

// NB: A node from the page comes with its ancestors, nearest first, so the tree opens down to it.
void Inspector::reveal_node(JsonObject const& node_with_parents)
{
    auto node = node_with_parents.get_object("node"sv);
    auto actor = node.has_value() ? node->get_string("actor"sv) : node_with_parents.get_string("actor"sv);
    if (!actor.has_value())
        return;
    Vector<String> path;
    if (auto parents = node_with_parents.get_array("newParents"sv); parents.has_value()) {
        for (size_t i = parents->size(); i > 0; --i) {
            auto const& parent = parents->at(i - 1);
            if (!parent.is_object())
                continue;
            // NB: The document is not a row of the tree.
            if (parent.as_object().get_integer<int>("nodeType"sv) == 9)
                continue;
            if (auto parent_actor = parent.as_object().get_string("actor"sv); parent_actor.has_value())
                path.append(*parent_actor);
        }
    }
    path.append(*actor);
    // NB: The tree may still be loading its first level, as when the tools open for the node.
    if (!m_document_actor.has_value())
        return;
    when_children_loaded(*m_document_actor, [id = m_id, path = move(path)]() mutable {
        if (auto* self = Inspector::from_id(id); self && !path.is_empty())
            self->reveal_path(move(path), 0);
    });
}

void Inspector::reveal_path(Vector<String> path, size_t index)
{
    auto position = position_of(path[index]);
    if (!position.has_value())
        return;
    if (index + 1 == path.size()) {
        gtk_single_selection_set_selected(m_selection, *position);
        gtk_list_view_scroll_to(GTK_LIST_VIEW(m_tree_view), *position, GTK_LIST_SCROLL_FOCUS, nullptr);
        return;
    }
    auto* row = gtk_tree_list_model_get_row(m_tree_model, *position);
    gtk_tree_list_row_set_expanded(row, TRUE);
    g_object_unref(row);
    auto actor = path[index];
    when_children_loaded(actor, [id = m_id, path = move(path), index]() mutable {
        if (auto* self = Inspector::from_id(id))
            self->reveal_path(move(path), index + 1);
    });
}

void Inspector::node_selected(GObject* item)
{
    m_styled_actor.clear();
    m_computed = {};
    show_computed();
    if (!item) {
        show_rules_placeholder("No Element Selected");
        return;
    }
    auto actor = MUST(String::from_utf8(StringView { actor_of(item), strlen(actor_of(item)) }));
    auto is_element = GPOINTER_TO_INT(g_object_get_data(item, "node-type")) == 1;
    g_object_unref(item);
    if (is_element)
        load_styles(actor);
    else
        show_rules_placeholder("Not an Element");
}

void Inspector::highlight(Optional<String> actor)
{
    if (!m_highlighter_actor.has_value() || actor == m_highlighted_actor)
        return;
    m_highlighted_actor = actor;
    if (!actor.has_value()) {
        DevToolsConnection::the().request(*m_highlighter_actor, message_of_type("hide"sv));
        return;
    }
    auto show = message_of_type("show"sv);
    show.set("node"sv, *actor);
    DevToolsConnection::the().request(*m_highlighter_actor, move(show));
}

void Inspector::set_picking(bool picking)
{
    if (!m_walker_actor.has_value()) {
        m_pick_when_attached = picking;
        return;
    }
    DevToolsConnection::the().request(*m_walker_actor, message_of_type(picking ? "pick"sv : "cancelPick"sv));
}

void Inspector::start_picking()
{
    show_view(View::Elements);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(m_pick_button), TRUE);
}

void Inspector::inspect_context_menu_element()
{
    show_view(View::Elements);
    if (!m_walker_actor.has_value()) {
        m_inspect_when_attached = true;
        return;
    }
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_view_inspect_context_menu_element(m_view_id);
}

void Inspector::inspect_element_at(double x, double y)
{
    show_view(View::Elements);
    if (!m_walker_actor.has_value()) {
        m_inspect_point_when_attached = Gfx::FloatPoint { static_cast<float>(x), static_cast<float>(y) };
        return;
    }
    // NB: A node that the page hands over comes with a reference that the walker turns into the node in its tree.
    evaluate_quietly(MUST(String::formatted("document.elementFromPoint({}, {})", x, y)), [id = m_id](JsonObject const& result) {
        auto* self = Inspector::from_id(id);
        auto grip = result.get_object("result"sv);
        auto reference = grip.has_value() ? grip->get_object("contentDomReference"sv) : Optional<JsonObject const&> {};
        if (!self || !reference.has_value() || !self->m_walker_actor.has_value())
            return;
        auto request = message_of_type("getNodeActorFromContentDomReference"sv);
        request.set("contentDomReference"sv, *reference);
        DevToolsConnection::the().request(*self->m_walker_actor, move(request), [id](JsonObject const& answer) {
            auto* self = Inspector::from_id(id);
            auto front = answer.get_object("nodeFront"sv);
            if (self && front.has_value())
                self->reveal_node(*front);
        });
    });
}

void Inspector::evaluate_quietly(String const& script, Function<void(JsonObject const&)> callback)
{
    if (!m_console_actor.has_value())
        return;
    auto request = message_of_type("evaluateJSAsync"sv);
    request.set("text"sv, script);
    // NB: The result comes as an event after the answer, which names it.
    DevToolsConnection::the().request(*m_console_actor, move(request), [id = m_id, callback = move(callback)](JsonObject const& answer) mutable {
        auto* self = Inspector::from_id(id);
        auto result_id = answer.get_string("resultID"sv);
        if (self && result_id.has_value())
            self->m_quiet_evaluations.set(*result_id, move(callback));
    });
}

void Inspector::load_styles(String const& actor)
{
    if (!m_page_style_actor.has_value())
        return;
    m_styled_actor = actor;

    auto applied = message_of_type("getApplied"sv);
    applied.set("node"sv, actor);
    applied.set("inherited"sv, true);
    applied.set("matchedSelectors"sv, true);
    applied.set("filter"sv, "user"sv);
    DevToolsConnection::the().request(*m_page_style_actor, move(applied), [id = m_id, actor](JsonObject const& answer) {
        if (auto* self = Inspector::from_id(id); self && self->m_styled_actor == actor)
            self->show_rules(answer);
    });

    auto computed = message_of_type("getComputed"sv);
    computed.set("node"sv, actor);
    computed.set("markMatched"sv, true);
    computed.set("onlyMatched"sv, false);
    computed.set("filter"sv, "user"sv);
    DevToolsConnection::the().request(*m_page_style_actor, move(computed), [id = m_id, actor](JsonObject const& answer) {
        auto* self = Inspector::from_id(id);
        if (!self || self->m_styled_actor != actor)
            return;
        if (auto computed = answer.get_object("computed"sv); computed.has_value())
            self->m_computed = *computed;
        self->show_computed();
    });
}

void Inspector::show_rules(JsonObject const& applied)
{
    while (auto* child = gtk_widget_get_first_child(m_rules_box))
        gtk_box_remove(GTK_BOX(m_rules_box), child);

    auto entries = applied.get_array("entries"sv);
    if (!entries.has_value() || entries->size() == 0) {
        show_rules_placeholder("No Style Rules");
        return;
    }

    Optional<String> last_inherited;
    entries->for_each([&](JsonValue const& entry_value) {
        if (!entry_value.is_object())
            return;
        auto const& entry = entry_value.as_object();
        auto rule = entry.get_object("rule"sv);
        if (!rule.has_value())
            return;

        // NB: The rules that an ancestor passes down come under a heading that names it.
        Optional<String> inherited;
        if (auto inherited_actor = entry.get_string("inherited"sv); inherited_actor.has_value())
            inherited = *inherited_actor;
        if (inherited.has_value() && inherited != last_inherited) {
            auto name = m_node_names.get(*inherited).value_or("an ancestor"_string);
            auto* heading = gtk_label_new(MUST(String::formatted("Inherited From {}", name)).to_byte_string().characters());
            gtk_label_set_xalign(GTK_LABEL(heading), 0);
            gtk_widget_add_css_class(heading, "heading");
            gtk_widget_add_css_class(heading, "dim-label");
            gtk_box_append(GTK_BOX(m_rules_box), heading);
        }
        last_inherited = inherited;

        StringBuilder markup;
        StringBuilder selectors;
        if (auto list = rule->get_array("selectors"sv); list.has_value()) {
            for (size_t i = 0; i < list->size(); ++i) {
                if (list->at(i).is_string())
                    selectors.appendff("{}{}", i ? ", "sv : ""sv, list->at(i).as_string());
            }
        }
        auto selector_text = selectors.is_empty() ? "element"_string : MUST(selectors.to_string());
        markup.appendff("<b>{}</b> {{\n", escape(selector_text));
        if (auto declarations = rule->get_array("declarations"sv); declarations.has_value()) {
            declarations->for_each([&](JsonValue const& declaration_value) {
                if (!declaration_value.is_object())
                    return;
                auto const& declaration = declaration_value.as_object();
                auto name = declaration.get_string("name"sv).value_or({});
                auto value = declaration.get_string("value"sv).value_or({});
                auto priority = declaration.get_string("priority"sv).value_or({});
                // NB: Inherited rules matter only for the properties that are inherited.
                bool applies = !inherited.has_value() || declaration.get_bool("inherits"sv).value_or(false);
                markup.appendff("  {}{}<span fgalpha=\"75%\">: {}{}</span>;{}\n", applies ? ""sv : "<span fgalpha=\"45%\">"sv, escape(name), escape(value),
                    priority.is_empty() ? String {} : MUST(String::formatted(" !{}", escape(priority))), applies ? ""sv : "</span>"sv);
            });
        }
        markup.append('}');

        auto* label = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(label), markup.to_byte_string().characters());
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_selectable(GTK_LABEL(label), TRUE);
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
        gtk_widget_add_css_class(label, "monospace");
        gtk_box_append(GTK_BOX(m_rules_box), label);
    });
}

// NB: An empty view says why it is empty, as a symbolic placeholder page, as the GNOME HIG asks.
void Inspector::show_rules_placeholder(char const* title)
{
    while (auto* child = gtk_widget_get_first_child(m_rules_box))
        gtk_box_remove(GTK_BOX(m_rules_box), child);
    auto* placeholder = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(placeholder), "view-list-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(placeholder), title);
    gtk_widget_add_css_class(placeholder, "compact");
    gtk_widget_set_vexpand(placeholder, TRUE);
    gtk_box_append(GTK_BOX(m_rules_box), placeholder);
}

void Inspector::show_computed()
{
    auto const* filter = gtk_editable_get_text(GTK_EDITABLE(m_computed_search));
    auto filter_view = StringView { filter, filter ? strlen(filter) : 0 };
    Vector<String> names;
    m_computed.for_each_member([&](String const& name, JsonValue const&) {
        if (filter_view.is_empty() || name.contains(filter_view, CaseSensitivity::CaseInsensitive))
            names.append(name);
    });
    quick_sort(names, [](auto const& a, auto const& b) { return a < b; });
    StringBuilder markup;
    for (auto const& name : names) {
        auto property = m_computed.get_object(name);
        auto value = property.has_value() ? property->get_string("value"sv).value_or({}) : String {};
        markup.appendff("{}<span fgalpha=\"75%\">: {}</span>\n", escape(name), escape(value));
    }
    gtk_label_set_markup(GTK_LABEL(m_computed_label), markup.to_byte_string().characters());
}

void Inspector::resources_available(JsonObject const& packet)
{
    auto array = packet.get_array("array"sv);
    if (!array.has_value())
        return;
    array->for_each([&](JsonValue const& pair) {
        if (!pair.is_array() || pair.as_array().size() != 2 || !pair.as_array().at(0).is_string() || !pair.as_array().at(1).is_array())
            return;
        auto const& kind = pair.as_array().at(0).as_string();
        pair.as_array().at(1).as_array().for_each([&](JsonValue const& resource_value) {
            if (!resource_value.is_object())
                return;
            auto const& resource = resource_value.as_object();
            if (kind == "console-message"sv) {
                StringBuilder text;
                if (auto arguments = resource.get_array("arguments"sv); arguments.has_value()) {
                    for (size_t i = 0; i < arguments->size(); ++i)
                        text.appendff("{}{}", i ? " "sv : ""sv, format_grip(arguments->at(i), false));
                }
                auto level = resource.get_string("level"sv).value_or({});
                auto is_error = level == "error"sv;
                auto is_warning = level == "warn"sv;
                add_console_line(MUST(text.to_string()), is_error ? "error" : is_warning ? "warning"
                                                                                           : nullptr,
                    is_error ? "dialog-error-symbolic" : is_warning ? "dialog-warning-symbolic"
                                                                    : nullptr);
            } else if (kind == "error-message"sv) {
                auto page_error = resource.get_object("pageError"sv);
                auto exception = page_error.has_value() ? page_error->get_object("exception"sv) : Optional<JsonObject const&> {};
                if (!exception.has_value())
                    return;
                JsonObject grip = *exception;
                add_console_line(format_grip(JsonValue { grip }, false), "error", "dialog-error-symbolic");
            }
        });
    });
}

void Inspector::add_console_line(String const& text, char const* css_class, char const* icon_name)
{
    auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_top(box, 3);
    gtk_widget_set_margin_bottom(box, 3);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    auto* icon = gtk_image_new_from_icon_name(icon_name);
    // NB: The lines without an icon keep the room for one, so that all lines start in a column.
    gtk_widget_set_size_request(icon, 16, -1);
    gtk_widget_set_valign(icon, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), icon);
    auto* label = gtk_label_new(text.to_byte_string().characters());
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_add_css_class(label, "monospace");
    gtk_box_append(GTK_BOX(box), label);
    if (css_class)
        gtk_widget_add_css_class(box, css_class);
    gtk_list_box_append(GTK_LIST_BOX(m_console_list), box);
    scroll_console_to_end();
}

void Inspector::scroll_console_to_end()
{
    // NB: The list only grows once it is laid out again, so this waits for that.
    g_idle_add_once([](gpointer data) {
        auto* self = Inspector::from_id(from_pointer(data));
        if (!self)
            return;
        auto* adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->m_console_scroller));
        gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment));
    },
        to_pointer(m_id));
}

void Inspector::evaluate(String const& input)
{
    if (m_console_history.is_empty() || m_console_history.last() != input)
        m_console_history.append(input);
    m_console_history_index.clear();
    add_console_line(MUST(String::formatted("› {}", input)), "dim-label", nullptr);
    if (!m_console_actor.has_value())
        return;
    auto request = message_of_type("evaluateJSAsync"sv);
    request.set("text"sv, input);
    DevToolsConnection::the().request(*m_console_actor, move(request));
}

void Inspector::evaluation_result(JsonObject const& packet)
{
    if (packet.get_bool("hasException"sv).value_or(false)) {
        auto message = packet.get_string("exceptionMessage"sv);
        if (message.has_value()) {
            add_console_line(*message, "error", "dialog-error-symbolic");
            return;
        }
        if (auto exception = packet.get("exception"sv); exception.has_value()) {
            add_console_line(format_grip(*exception, false), "error", "dialog-error-symbolic");
            return;
        }
    }
    if (auto result = packet.get("result"sv); result.has_value())
        add_console_line(format_grip(*result, true), nullptr, nullptr);
}

void Inspector::clear_console()
{
    gtk_list_box_remove_all(GTK_LIST_BOX(m_console_list));
}

}
