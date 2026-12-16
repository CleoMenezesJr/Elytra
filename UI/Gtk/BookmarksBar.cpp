/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Gtk/BookmarksBar.h>
#include <UI/Qt/ApplicationCore.h>

#include <adwaita.h>

namespace Ladybird {

// NB: A bar that shows while hovered stays a moment after the pointer leaves, so that moving to it does not hide it.
static constexpr unsigned hover_hide_delay_ms = 300;

static ByteString title_of(BookmarkItem const& item)
{
    if (item.is_folder())
        return item.folder().title.has_value() ? item.folder().title->to_byte_string() : ByteString { "Folder" };
    auto const& bookmark = item.bookmark();
    if (bookmark.title.has_value() && !bookmark.title->is_empty())
        return bookmark.title->to_byte_string();
    if (auto host = bookmark.url.serialized_host(); !host.is_empty())
        return host;
    return bookmark.url.to_byte_string();
}

static void append_items(GMenu* menu, Vector<BookmarkItem> const& items)
{
    for (auto const& item : items) {
        auto title = title_of(item);
        if (item.is_folder()) {
            auto* submenu = g_menu_new();
            append_items(submenu, item.folder().children);
            g_menu_append_submenu(menu, title.characters(), G_MENU_MODEL(submenu));
            g_object_unref(submenu);
            continue;
        }
        auto* menu_item = g_menu_item_new(title.characters(), nullptr);
        g_menu_item_set_action_and_target_value(menu_item, "win.open-url", g_variant_new_string(item.bookmark().url.to_byte_string().characters()));
        g_menu_append_item(menu, menu_item);
        g_object_unref(menu_item);
    }
}

BookmarksBar::BookmarksBar()
    : BookmarkStoreObserver(ApplicationCore::bookmark_store())
{
    m_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_margin_start(m_box, 6);
    gtk_widget_set_margin_end(m_box, 6);
    gtk_widget_set_margin_bottom(m_box, 4);
    gtk_widget_set_overflow(m_box, GTK_OVERFLOW_HIDDEN);

    m_menu = g_menu_new();

    m_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(m_revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_child(GTK_REVEALER(m_revealer), m_box);
    g_object_ref_sink(m_revealer);

    auto* motion = gtk_event_controller_motion_new();
    g_signal_connect_swapped(motion, "enter", G_CALLBACK(+[](BookmarksBar* self, double, double) { self->set_is_hovered(true); }), this);
    g_signal_connect_swapped(motion, "leave", G_CALLBACK(+[](BookmarksBar* self) { self->set_is_hovered(false); }), this);
    gtk_widget_add_controller(m_revealer, motion);

    rebuild();
    sync_visibility();
}

BookmarksBar::~BookmarksBar()
{
    if (m_hide_timeout_id)
        g_source_remove(m_hide_timeout_id);
    g_object_unref(m_revealer);
    g_object_unref(m_menu);
}

void BookmarksBar::bookmarks_changed()
{
    rebuild();
    sync_visibility();
}

void BookmarksBar::rebuild()
{
    while (auto* child = gtk_widget_get_first_child(m_box))
        gtk_box_remove(GTK_BOX(m_box), child);

    g_menu_remove_all(m_menu);
    auto* bookmarks_section = g_menu_new();
    append_items(bookmarks_section, ApplicationCore::bookmark_store().root_items());
    g_menu_append_section(m_menu, nullptr, G_MENU_MODEL(bookmarks_section));
    g_object_unref(bookmarks_section);
    auto* manage_section = g_menu_new();
    g_menu_append(manage_section, "_Manage Bookmarks", "win.bookmarks");
    g_menu_append_section(m_menu, nullptr, G_MENU_MODEL(manage_section));
    g_object_unref(manage_section);

    for (auto const& item : ApplicationCore::bookmark_store().root_items()) {
        auto title = title_of(item);
        auto* label = gtk_label_new(title.characters());
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 20);

        GtkWidget* button;
        if (item.is_folder()) {
            auto* menu = g_menu_new();
            append_items(menu, item.folder().children);
            button = gtk_menu_button_new();
            auto* content = adw_button_content_new();
            adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(content), "folder-symbolic");
            adw_button_content_set_label(ADW_BUTTON_CONTENT(content), title.characters());
            gtk_menu_button_set_child(GTK_MENU_BUTTON(button), content);
            gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(button), G_MENU_MODEL(menu));
            g_object_unref(menu);
            g_object_unref(g_object_ref_sink(label));
        } else {
            button = gtk_button_new();
            gtk_button_set_child(GTK_BUTTON(button), label);
            gtk_actionable_set_action_name(GTK_ACTIONABLE(button), "win.open-url");
            gtk_actionable_set_action_target_value(GTK_ACTIONABLE(button), g_variant_new_string(item.bookmark().url.to_byte_string().characters()));
            gtk_widget_set_tooltip_text(button, item.bookmark().url.to_byte_string().characters());
            open_in_new_tab_on_middle_click(button);
        }
        gtk_widget_add_css_class(button, "flat");
        gtk_box_append(GTK_BOX(m_box), button);
    }
}

// NB: A middle click, or a click with Ctrl, opens the bookmark in a new tab of the window whose bar it is, as in other
//     browsers, and Shift leaves the tab behind the current one. The window is the bar's, which a middle click may
//     reach without making it the active window.
void BookmarksBar::open_in_new_tab_on_middle_click(GtkWidget* button)
{
    auto* gesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), 0);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(gesture), GTK_PHASE_CAPTURE);
    g_signal_connect(gesture, "pressed", G_CALLBACK(+[](GtkGestureClick* gesture, int, double, double, gpointer) {
        auto mouse_button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
        auto modifiers = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
        auto with_control = (modifiers & GDK_CONTROL_MASK) != 0;
        if (mouse_button != GDK_BUTTON_MIDDLE && !(mouse_button == GDK_BUTTON_PRIMARY && with_control))
            return;
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        auto* button = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
        auto* target = gtk_actionable_get_action_target_value(GTK_ACTIONABLE(button));
        auto in_background = (modifiers & GDK_SHIFT_MASK) != 0;
        gtk_widget_activate_action_variant(button, in_background ? "win.open-url-in-background-tab" : "win.open-url-in-new-tab", target);
    }),
        nullptr);
    gtk_widget_add_controller(button, GTK_EVENT_CONTROLLER(gesture));
}

void BookmarksBar::set_shows_new_tab_page(bool shows_new_tab_page)
{
    m_shows_new_tab_page = shows_new_tab_page;
    sync_visibility();
}

void BookmarksBar::set_is_hovered(bool is_hovered)
{
    if (m_hide_timeout_id) {
        g_source_remove(m_hide_timeout_id);
        m_hide_timeout_id = 0;
    }
    if (is_hovered || !m_is_hovered) {
        m_is_hovered = is_hovered;
        sync_visibility();
        return;
    }
    m_hide_timeout_id = g_timeout_add_once(hover_hide_delay_ms, [](gpointer data) {
        auto* self = static_cast<BookmarksBar*>(data);
        self->m_hide_timeout_id = 0;
        self->m_is_hovered = false;
        self->sync_visibility();
    },
        this);
}

void BookmarksBar::sync_visibility()
{
    bool shows = false;
    switch (ApplicationCore::settings().appearance().show_bookmarks_bar) {
    case WebView::ShowBookmarksBar::Always:
        shows = true;
        break;
    case WebView::ShowBookmarksBar::Never:
        break;
    case WebView::ShowBookmarksBar::OnHover:
        shows = m_is_hovered;
        break;
    case WebView::ShowBookmarksBar::OnNewTabPage:
        shows = m_shows_new_tab_page;
        break;
    }
    // NB: A bar with nothing on it takes no room.
    shows = shows && gtk_widget_get_first_child(m_box);
    gtk_revealer_set_reveal_child(GTK_REVEALER(m_revealer), shows);
}

}
