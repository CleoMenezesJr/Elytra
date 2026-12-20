/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Parser.h>
#include <LibWebView/URL.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/HistoryMenu.h>
#include <UI/Gtk/MenuBuilder.h>
#include <UI/Gtk/Tab.h>
#include <UI/Gtk/WebContentView.h>

#include <string.h>

namespace Ladybird {

namespace {

struct HistoryButton {
    BrowserWindow* window { nullptr };
    int direction { 0 };
};

enum class OpenEntry {
    InThisTab,
    InNewTab,
    InNewWindow,
};

}

static Tab* loaded_current_tab(BrowserWindow& window)
{
    auto* tab = window.current_tab();
    return tab && tab->is_loaded() ? tab : nullptr;
}

static void open_entry(BrowserWindow& window, i32 step, char const* url, OpenEntry how)
{
    auto* tab = loaded_current_tab(window);
    if (!tab)
        return;
    switch (how) {
    case OpenEntry::InThisTab:
        tab->view().traverse_the_history_to_step(step);
        break;
    case OpenEntry::InNewTab:
        // NB: As a link that opens in a new tab, the page opens behind the current one.
        window.duplicate_tab(*tab, Web::HTML::ActivateTab::No, step);
        break;
    case OpenEntry::InNewWindow:
        if (auto parsed = URL::Parser::basic_parse(StringView { url, strlen(url) }); parsed.has_value())
            Application::the().new_window({ parsed.release_value() }, window.is_private());
        break;
    }
}

static i32 step_of(GtkListBoxRow* row)
{
    return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "history-step"));
}

static char const* url_of(GtkListBoxRow* row)
{
    return static_cast<char const*>(g_object_get_data(G_OBJECT(row), "history-url"));
}

static void unparent_popover(gpointer popover)
{
    gtk_widget_unparent(GTK_WIDGET(popover));
    g_object_unref(popover);
}

// NB: A popover goes once it has closed, after GTK is done with the signal.
static void unparent_when_closed(GtkWidget* popover)
{
    g_signal_connect(popover, "closed", G_CALLBACK(+[](GtkPopover* popover) {
        g_idle_add_once(unparent_popover, g_object_ref(popover));
    }),
        nullptr);
}

static void show_entry_menu(BrowserWindow& window, GtkWidget* history_popover, GtkListBoxRow* row, double x, double y)
{
    auto step = step_of(row);
    auto url = ByteString { url_of(row) };

    MenuBuilder menu { "history-entry"sv };
    menu.add_item("Open in New _Tab"sv, [&window, history_popover, step, url] {
        open_entry(window, step, url.characters(), OpenEntry::InNewTab);
        gtk_popover_popdown(GTK_POPOVER(history_popover));
    });
    menu.add_item("Open in New _Window"sv, [&window, history_popover, step, url] {
        open_entry(window, step, url.characters(), OpenEntry::InNewWindow);
        gtk_popover_popdown(GTK_POPOVER(history_popover));
    });
    menu.add_section();
    menu.add_item("_Copy Link"sv, [history_popover, url] {
        if (auto parsed = URL::Parser::basic_parse(url); parsed.has_value())
            Application::the().copy_text_to_clipboard_for_view(MUST(String::from_byte_string(WebView::url_text_to_copy(*parsed))));
        gtk_popover_popdown(GTK_POPOVER(history_popover));
    });

    auto* model = menu.take_menu();
    auto* actions = menu.take_actions();
    auto* popover = gtk_popover_menu_new_from_model(model);
    gtk_widget_insert_action_group(popover, "history-entry", actions);
    g_object_unref(model);
    g_object_unref(actions);

    gtk_widget_set_parent(popover, GTK_WIDGET(row));
    GdkRectangle pointing_to { static_cast<int>(x), static_cast<int>(y), 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &pointing_to);
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
    gtk_widget_set_halign(popover, GTK_ALIGN_START);
    unparent_when_closed(popover);
    gtk_popover_popup(GTK_POPOVER(popover));
}

static GtkWidget* row_for_item(RemoteView::SessionHistoryTraversalMenuItem const& item)
{
    auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    GtkWidget* icon = nullptr;
    if (item.favicon_png.has_value()) {
        auto* bytes = g_bytes_new(item.favicon_png->data(), item.favicon_png->size());
        if (auto* texture = gdk_texture_new_from_bytes(bytes, nullptr)) {
            icon = gtk_image_new_from_paintable(GDK_PAINTABLE(texture));
            g_object_unref(texture);
        }
        g_bytes_unref(bytes);
    }
    if (!icon)
        icon = gtk_image_new_from_icon_name("web-browser-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 16);
    gtk_box_append(GTK_BOX(box), icon);

    // NB: A page without a title shows its address, as GNOME Web's do.
    auto url = item.url.to_byte_string();
    auto title = item.title.is_empty() ? url : item.title.to_byte_string();
    auto* label = gtk_label_new(title.characters());
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 48);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(box), label);

    auto* row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_widget_set_tooltip_text(row, url.characters());
    g_object_set_data(G_OBJECT(row), "history-step", GINT_TO_POINTER(item.step));
    g_object_set_data_full(G_OBJECT(row), "history-url", g_strdup(url.characters()), g_free);
    return row;
}

static void show_history_menu(GtkWidget* button, HistoryButton& history_button)
{
    auto& window = *history_button.window;
    auto* tab = loaded_current_tab(window);
    if (!tab)
        return;
    auto items = tab->view().session_history_traversal_menu_items(history_button.direction);
    if (items.is_empty())
        return;

    auto* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
    gtk_widget_add_css_class(list, "navigation-sidebar");
    for (auto const& item : items)
        gtk_list_box_append(GTK_LIST_BOX(list), row_for_item(item));

    auto* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    // NB: Without the natural width, the popover is as narrow as an ellipsized title can be.
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 420);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list);

    auto* popover = gtk_popover_new();
    gtk_widget_add_css_class(popover, "menu");
    gtk_popover_set_child(GTK_POPOVER(popover), scrolled);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);

    g_object_set_data(G_OBJECT(list), "history-window", &window);
    g_signal_connect(list, "row-activated", G_CALLBACK(+[](GtkListBox* list, GtkListBoxRow* row, GtkWidget* popover) {
        auto& window = *static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(list), "history-window"));
        open_entry(window, step_of(row), url_of(row), OpenEntry::InThisTab);
        gtk_popover_popdown(GTK_POPOVER(popover));
    }),
        popover);

    // NB: A middle click on a page, or a click with Ctrl held, opens it in a new tab, as for a link. A secondary click
    //     offers the other ways to open it.
    auto* clicks = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(clicks), 0);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(clicks), GTK_PHASE_CAPTURE);
    g_signal_connect(clicks, "pressed", G_CALLBACK(+[](GtkGestureClick* clicks, int, double x, double y, GtkWidget* popover) {
        auto* list = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(clicks));
        auto* row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(list), static_cast<int>(y));
        if (!row)
            return;
        auto& window = *static_cast<BrowserWindow*>(g_object_get_data(G_OBJECT(list), "history-window"));
        auto button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(clicks));
        auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(clicks));
        if (button == GDK_BUTTON_MIDDLE || (button == GDK_BUTTON_PRIMARY && (state & GDK_CONTROL_MASK))) {
            gtk_gesture_set_state(GTK_GESTURE(clicks), GTK_EVENT_SEQUENCE_CLAIMED);
            open_entry(window, step_of(row), url_of(row), OpenEntry::InNewTab);
            gtk_popover_popdown(GTK_POPOVER(popover));
        } else if (button == GDK_BUTTON_SECONDARY) {
            gtk_gesture_set_state(GTK_GESTURE(clicks), GTK_EVENT_SEQUENCE_CLAIMED);
            graphene_point_t in_list = GRAPHENE_POINT_INIT(static_cast<float>(x), static_cast<float>(y));
            graphene_point_t point = GRAPHENE_POINT_INIT(0, 0);
            if (!gtk_widget_compute_point(list, GTK_WIDGET(row), &in_list, &point))
                point = GRAPHENE_POINT_INIT(0, 0);
            show_entry_menu(window, popover, row, point.x, point.y);
        }
    }),
        popover);
    gtk_widget_add_controller(list, GTK_EVENT_CONTROLLER(clicks));

    gtk_widget_set_parent(popover, button);
    unparent_when_closed(popover);
    gtk_popover_popup(GTK_POPOVER(popover));
}

void attach_history_menu(BrowserWindow& window, GtkWidget* button, int direction)
{
    auto* history_button = new HistoryButton { &window, direction };
    g_object_set_data_full(G_OBJECT(button), "history-button", history_button, [](gpointer data) {
        delete static_cast<HistoryButton*>(data);
    });

    // NB: The button takes its secondary clicks, which would otherwise show the window's menu of the header bar.
    auto* secondary = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(secondary), GDK_BUTTON_SECONDARY);
    g_signal_connect(secondary, "pressed", G_CALLBACK(+[](GtkGestureClick* gesture, int, double, double, HistoryButton* history_button) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        show_history_menu(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)), *history_button);
    }),
        history_button);
    gtk_widget_add_controller(button, GTK_EVENT_CONTROLLER(secondary));

    auto* long_press = gtk_gesture_long_press_new();
    g_signal_connect(long_press, "pressed", G_CALLBACK(+[](GtkGestureLongPress* gesture, double, double, HistoryButton* history_button) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        show_history_menu(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)), *history_button);
    }),
        history_button);
    gtk_widget_add_controller(button, GTK_EVENT_CONTROLLER(long_press));

    auto* middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
    g_signal_connect(middle, "pressed", G_CALLBACK(+[](GtkGestureClick* gesture, int, double, double, HistoryButton* history_button) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        auto& window = *history_button->window;
        auto* tab = loaded_current_tab(window);
        if (!tab)
            return;
        if (auto step = tab->view().history_step_at_delta(history_button->direction); step.has_value())
            window.duplicate_tab(*tab, Web::HTML::ActivateTab::No, *step);
    }),
        history_button);
    gtk_widget_add_controller(button, GTK_EVENT_CONTROLLER(middle));
}

}
