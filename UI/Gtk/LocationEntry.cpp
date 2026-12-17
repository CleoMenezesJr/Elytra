/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibWebView/Autocomplete.h>
#include <LibWebView/Settings.h>
#include <LibWebView/URL.h>
#include <UI/Gtk/LocationEntry.h>
#include <UI/Gtk/SuggestionProvider.h>
#include <UI/Qt/ApplicationCore.h>

#include <string.h>

namespace Ladybird {

static constexpr int SUGGESTIONS_MAXIMUM_HEIGHT = 400;

static ByteString escaped_markup(StringView text)
{
    g_autofree char* escaped = g_markup_escape_text(text.characters_without_null_termination(), static_cast<gssize>(text.length()));
    return ByteString { escaped, strlen(escaped) };
}

// The parts of the text that match what the user typed are bold, as they are in the Qt frontend's list.
static ByteString markup_with_matches(StringView text, StringView input)
{
    StringBuilder builder;
    size_t offset = 0;
    for (auto const& range : WebView::autocomplete_match_ranges(input, text)) {
        builder.append(escaped_markup(text.substring_view(offset, range.start - offset)));
        builder.append("<b>"sv);
        builder.append(escaped_markup(text.substring_view(range.start, range.length)));
        builder.append("</b>"sv);
        offset = range.start + range.length;
    }
    builder.append(escaped_markup(text.substring_view(offset)));
    return builder.to_byte_string();
}

static GtkWidget* icon_for_suggestion(WebView::AutocompleteSuggestion const& suggestion)
{
    using enum WebView::AutocompleteSuggestionSource;
    if (suggestion.source == Search || suggestion.source == ChooseSearchEngine)
        return gtk_image_new_from_icon_name("system-search-symbolic");

    if (suggestion.favicon_png.has_value() && !suggestion.favicon_png->is_empty()) {
        auto* bytes = g_bytes_new(suggestion.favicon_png->data(), suggestion.favicon_png->size());
        auto* texture = gdk_texture_new_from_bytes(bytes, nullptr);
        g_bytes_unref(bytes);
        if (texture) {
            auto* image = gtk_image_new_from_paintable(GDK_PAINTABLE(texture));
            g_object_unref(texture);
            return image;
        }
    }
    return gtk_image_new_from_icon_name("web-browser-symbolic");
}

// A row shows what the suggestion is, then a muted detail: where a search goes, or the address of a page. A bookmark
// is marked with a star at its end, as in GNOME Web.
static GtkWidget* row_for_suggestion(WebView::AutocompleteSuggestion const& suggestion)
{
    using enum WebView::AutocompleteSuggestionSource;
    auto url_text = WebView::autocomplete_suggestion_display_text(suggestion);
    auto title_text = suggestion.title.value_or({});
    auto primary_text = title_text.is_empty() ? url_text : title_text;

    String detail_text;
    if (suggestion.source == Search || suggestion.source == ChooseSearchEngine)
        detail_text = suggestion.subtitle.value_or({});
    else if (!title_text.is_empty())
        detail_text = url_text;

    auto highlight = suggestion.source == ChooseSearchEngine ? StringView {} : suggestion.highlight_input.bytes_as_string_view();

    auto* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 3);

    auto* icon = icon_for_suggestion(suggestion);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 16);
    gtk_grid_attach(GTK_GRID(grid), icon, 0, 0, 1, 1);

    auto* title = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(title), markup_with_matches(primary_text, highlight).characters());
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(title), TRUE);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_grid_attach(GTK_GRID(grid), title, 1, 0, 1, 1);

    if (!detail_text.is_empty()) {
        auto* detail = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(detail), markup_with_matches(detail_text, highlight).characters());
        gtk_label_set_ellipsize(GTK_LABEL(detail), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(detail), TRUE);
        gtk_label_set_xalign(GTK_LABEL(detail), 0);
        gtk_widget_add_css_class(detail, "dim-label");
        gtk_widget_add_css_class(detail, "caption");
        gtk_grid_attach(GTK_GRID(grid), detail, 1, 1, 1, 1);
    }

    if (suggestion.source == Bookmark) {
        auto* star = gtk_image_new_from_icon_name("starred-symbolic");
        gtk_image_set_pixel_size(GTK_IMAGE(star), 16);
        gtk_accessible_update_property(GTK_ACCESSIBLE(star), GTK_ACCESSIBLE_PROPERTY_LABEL, "Bookmark", -1);
        gtk_grid_attach(GTK_GRID(grid), star, 2, 0, 1, 1);
    }

    auto* row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), grid);
    gtk_widget_set_focusable(row, FALSE);
    auto accessible_name = detail_text.is_empty() ? primary_text.to_byte_string() : ByteString::formatted("{}, {}", primary_text, detail_text);
    gtk_accessible_update_property(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_PROPERTY_LABEL, accessible_name.characters(), -1);
    return row;
}

LocationEntry::LocationEntry(WebView::IsPrivate is_private)
    : m_omnibox(make<SuggestionProvider>(is_private))
{
    m_entry = GTK_ENTRY(g_object_ref_sink(gtk_entry_new()));
    gtk_entry_set_placeholder_text(m_entry, "Search or enter address");
    gtk_entry_set_input_purpose(m_entry, GTK_INPUT_PURPOSE_URL);
    gtk_entry_set_input_hints(m_entry, static_cast<GtkInputHints>(GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI));
    gtk_widget_set_hexpand(GTK_WIDGET(m_entry), TRUE);

    // NB: As GNOME Web's, the list neither takes the focus, which stays in the entry, nor closes as the user clicks
    //     elsewhere, which ends the editing anyway.
    m_list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(m_list, GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(m_list, TRUE);
    gtk_widget_set_focusable(GTK_WIDGET(m_list), FALSE);
    g_signal_connect_swapped(m_list, "row-activated", G_CALLBACK(+[](LocationEntry* self, GtkListBoxRow* row) {
        self->m_omnibox.suggestion_clicked(static_cast<size_t>(gtk_list_box_row_get_index(row)));
    }),
        this);

    auto* scrolled = gtk_scrolled_window_new();
    m_scrolled_window = GTK_SCROLLED_WINDOW(scrolled);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), SUGGESTIONS_MAXIMUM_HEIGHT);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(m_list));

    m_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(m_popover), scrolled);
    gtk_popover_set_has_arrow(GTK_POPOVER(m_popover), FALSE);
    gtk_popover_set_autohide(GTK_POPOVER(m_popover), FALSE);
    gtk_popover_set_position(GTK_POPOVER(m_popover), GTK_POS_BOTTOM);
    gtk_widget_set_can_focus(m_popover, FALSE);
    gtk_widget_set_margin_top(m_popover, 2);
    gtk_widget_set_margin_bottom(m_popover, 2);
    gtk_widget_add_css_class(m_popover, "menu");
    gtk_widget_add_css_class(m_popover, "suggestions");
    gtk_widget_set_parent(m_popover, GTK_WIDGET(m_entry));

    // NB: The location bar sees the keys before the text field does, which would move the cursor with Up and Down.
    auto* keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(keys, "key-pressed", G_CALLBACK(+[](LocationEntry* self, guint keyval, guint, GdkModifierType state) -> gboolean {
        return self->key_pressed(keyval, state);
    }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(m_entry), keys);

    auto* focus = gtk_event_controller_focus_new();
    g_signal_connect_swapped(focus, "enter", G_CALLBACK(+[](LocationEntry* self) {
        self->m_omnibox.begin_editing(MUST(String::from_utf8(StringView { gtk_editable_get_text(GTK_EDITABLE(self->m_entry)), strlen(gtk_editable_get_text(GTK_EDITABLE(self->m_entry))) })));
    }),
        this);
    g_signal_connect_swapped(focus, "leave", G_CALLBACK(+[](LocationEntry* self) {
        self->m_omnibox.end_editing();
        self->close_popup();
    }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(m_entry), focus);

    g_signal_connect_swapped(m_entry, "changed", G_CALLBACK(+[](LocationEntry* self) { self->text_changed(); }), this);
    // NB: The entry's text lives in a GtkText within it, which tells of the cursor moving.
    auto* text = gtk_editable_get_delegate(GTK_EDITABLE(m_entry));
    g_signal_connect_swapped(text, "notify::cursor-position", G_CALLBACK(+[](LocationEntry* self) { self->cursor_changed(); }), this);
    g_signal_connect_swapped(text, "notify::selection-bound", G_CALLBACK(+[](LocationEntry* self) { self->cursor_changed(); }), this);

    m_omnibox.on_display_change = [this](WebView::Omnibox::Display const& display) {
        set_display(display);
    };
    m_omnibox.on_popup_change = [this] {
        update_popup();
    };
    m_omnibox.on_selection_change = [this] {
        update_popup_selection();
    };
    m_omnibox.on_commit = [this](String const& input) {
        auto destination_kind = m_omnibox.destination_kind_for_last_commit();
        m_is_setting_text = true;
        gtk_editable_set_text(GTK_EDITABLE(m_entry), input.to_byte_string().characters());
        m_is_setting_text = false;
        close_popup();

        auto append_tld = m_control_held_on_return ? WebView::AppendTLD::Yes : WebView::AppendTLD::No;
        auto const& search_engine = ApplicationCore::settings().search_engine_settings().engine;
        auto url = WebView::url_for_omnibox_destination(input, destination_kind, search_engine, append_tld);
        if (on_navigation)
            on_navigation(input, move(url), destination_kind);
    };
}

LocationEntry::~LocationEntry()
{
    g_clear_handle_id(&m_loading_pulse_source_id, g_source_remove);
    g_signal_handlers_disconnect_by_data(gtk_editable_get_delegate(GTK_EDITABLE(m_entry)), this);
    g_signal_handlers_disconnect_by_data(m_entry, this);
    g_signal_handlers_disconnect_by_data(m_list, this);
    gtk_widget_unparent(m_popover);
    g_object_unref(m_entry);
}

void LocationEntry::set_text(StringView text)
{
    m_is_setting_text = true;
    gtk_editable_set_text(GTK_EDITABLE(m_entry), ByteString { text }.characters());
    m_is_setting_text = false;
}

// NB: GtkEntry creates its progress widget only once progress is first used, and leaves it visible even when the
//     fraction is already zero, so the loading indicator's visibility is managed here too.
GtkProgressBar* LocationEntry::progress_bar()
{
    if (m_progress_bar)
        return m_progress_bar;
    gtk_entry_set_progress_pulse_step(m_entry, 0.15);
    for (auto* child = gtk_widget_get_first_child(GTK_WIDGET(m_entry)); child; child = gtk_widget_get_next_sibling(child)) {
        if (GTK_IS_PROGRESS_BAR(child)) {
            m_progress_bar = GTK_PROGRESS_BAR(child);
            break;
        }
    }
    return m_progress_bar;
}

void LocationEntry::set_loading(bool is_loading)
{
    if (m_is_loading == is_loading)
        return;
    m_is_loading = is_loading;

    if (is_loading) {
        // NB: There is no fraction of a page's load to show, so the entry's activity pulses instead of inventing one.
        // FIXME: Use gtk_entry_set_progress_fraction() if the engine ever reports how much of a load is done.
        if (auto* bar = progress_bar())
            gtk_widget_set_visible(GTK_WIDGET(bar), TRUE);
        gtk_entry_progress_pulse(m_entry);
        m_loading_pulse_source_id = g_timeout_add(100, +[](gpointer data) -> gboolean {
            auto* self = static_cast<LocationEntry*>(data);
            gtk_entry_progress_pulse(self->m_entry);
            return G_SOURCE_CONTINUE;
        },
            this);
        return;
    }

    g_clear_handle_id(&m_loading_pulse_source_id, g_source_remove);
    gtk_entry_set_progress_fraction(m_entry, 0);
    if (m_progress_bar)
        gtk_widget_set_visible(GTK_WIDGET(m_progress_bar), FALSE);
}

void LocationEntry::set_display(WebView::Omnibox::Display const& display)
{
    auto text = display.text.to_byte_string();
    m_is_setting_text = true;
    if (strcmp(gtk_editable_get_text(GTK_EDITABLE(m_entry)), text.characters()) != 0)
        gtk_editable_set_text(GTK_EDITABLE(m_entry), text.characters());

    // NB: The model counts in bytes, and GTK in characters.
    auto length = static_cast<int>(g_utf8_strlen(text.characters(), static_cast<gssize>(text.length())));
    if (display.selection_start.has_value()) {
        auto start = static_cast<int>(g_utf8_strlen(text.characters(), static_cast<gssize>(*display.selection_start)));
        // NB: The completion is selected, with the cursor at the end, so the next key typed replaces it.
        gtk_editable_select_region(GTK_EDITABLE(m_entry), length, start);
    } else {
        gtk_editable_set_position(GTK_EDITABLE(m_entry), length);
    }
    m_is_setting_text = false;
}

bool LocationEntry::cursor_is_at_end() const
{
    int start = 0;
    int end = 0;
    auto length = static_cast<int>(g_utf8_strlen(gtk_editable_get_text(GTK_EDITABLE(m_entry)), -1));
    // NB: A selection reaching the end of the text, as of an inline completion, still counts as at the end: replacing
    //     it appends, and completions may be applied over it.
    if (gtk_editable_get_selection_bounds(GTK_EDITABLE(m_entry), &start, &end))
        return max(start, end) == length;
    return gtk_editable_get_position(GTK_EDITABLE(m_entry)) == length;
}

void LocationEntry::text_changed()
{
    if (m_is_setting_text || !m_omnibox.is_editing())
        return;
    int start = 0;
    int end = 0;
    auto has_selection = gtk_editable_get_selection_bounds(GTK_EDITABLE(m_entry), &start, &end);
    auto length = static_cast<int>(g_utf8_strlen(gtk_editable_get_text(GTK_EDITABLE(m_entry)), -1));
    bool cursor_at_end = !has_selection && gtk_editable_get_position(GTK_EDITABLE(m_entry)) == length;
    auto const* text = gtk_editable_get_text(GTK_EDITABLE(m_entry));
    m_omnibox.text_edited(MUST(String::from_utf8(StringView { text, strlen(text) })), cursor_at_end);
}

void LocationEntry::cursor_changed()
{
    if (m_is_setting_text || !m_omnibox.is_editing())
        return;
    m_omnibox.cursor_moved(cursor_is_at_end());
}

gboolean LocationEntry::key_pressed(guint keyval, GdkModifierType state)
{
    switch (keyval) {
    case GDK_KEY_Escape:
        if (m_omnibox.escape_pressed() == WebView::Omnibox::EscapeAction::ClosedPopup)
            return GDK_EVENT_STOP;
        if (on_cancel)
            on_cancel();
        return GDK_EVENT_STOP;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
        return m_omnibox.select_next_suggestion() ? GDK_EVENT_STOP : GDK_EVENT_PROPAGATE;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
        return m_omnibox.select_previous_suggestion() ? GDK_EVENT_STOP : GDK_EVENT_PROPAGATE;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
        if ((state & GDK_SHIFT_MASK) == 0 && m_omnibox.accept_completion())
            return GDK_EVENT_STOP;
        return GDK_EVENT_PROPAGATE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_ISO_Enter:
        m_control_held_on_return = (state & GDK_CONTROL_MASK) != 0;
        m_omnibox.return_pressed();
        m_control_held_on_return = false;
        return GDK_EVENT_STOP;
    case GDK_KEY_BackSpace:
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete:
        // NB: The user takes back the completion, which the next text must not complete again.
        m_omnibox.will_delete_text();
        return GDK_EVENT_PROPAGATE;
    default:
        return GDK_EVENT_PROPAGATE;
    }
}

void LocationEntry::update_popup()
{
    auto const& popup = m_omnibox.popup();
    if (!popup.is_visible || popup.suggestions.is_empty()) {
        close_popup();
        return;
    }

    gtk_list_box_remove_all(m_list);
    for (auto const& suggestion : popup.suggestions)
        gtk_list_box_append(m_list, row_for_suggestion(suggestion));
    update_popup_selection();

    gtk_widget_set_size_request(m_popover, gtk_widget_get_width(GTK_WIDGET(m_entry)), -1);
    gtk_popover_present(GTK_POPOVER(m_popover));
    gtk_popover_popup(GTK_POPOVER(m_popover));
}

void LocationEntry::update_popup_selection()
{
    auto selected = m_omnibox.popup().selected_suggestion;
    auto* row = selected.has_value() ? gtk_list_box_get_row_at_index(m_list, static_cast<int>(*selected)) : nullptr;
    if (!row) {
        gtk_list_box_unselect_all(m_list);
        return;
    }
    gtk_list_box_select_row(m_list, row);
    // NB: The selected row stays in sight as the user goes down a long list.
    graphene_rect_t bounds;
    if (gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(m_list), &bounds)) {
        auto* adjustment = gtk_scrolled_window_get_vadjustment(m_scrolled_window);
        gtk_adjustment_clamp_page(adjustment, bounds.origin.y, bounds.origin.y + bounds.size.height);
    }
}

void LocationEntry::close_popup()
{
    if (gtk_widget_get_visible(m_popover))
        gtk_popover_popdown(GTK_POPOVER(m_popover));
}

}
