/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <LibWebView/Utilities.h>
#include <UI/Gtk/Pickers.h>
#include <UI/Gtk/WebContentView.h>

#include <adwaita.h>

namespace Ladybird {

static WebContentView* find_view(u64 view_id)
{
    return static_cast<WebContentView*>(RemoteView::find(view_id));
}

static GtkWindow* window_of(WebContentView& view)
{
    return GTK_WINDOW(gtk_widget_get_root(view.widget()));
}

static void answer_file_picker(GAsyncResult* result, GObject* source, gpointer user_data, bool multiple)
{
    Vector<Web::HTML::SelectedFile> selected_files;
    auto add_file = [&](GFile* file) {
        g_autofree char* path = g_file_get_path(file);
        if (!path)
            return;
        if (auto selected_file = WebView::create_selected_file(ByteString { path }); selected_file.is_error())
            warnln("Unable to open file {}: {}", path, selected_file.error());
        else
            selected_files.append(selected_file.release_value());
    };

    if (multiple) {
        if (auto* files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), result, nullptr)) {
            for (guint i = 0; i < g_list_model_get_n_items(files); ++i) {
                auto* file = G_FILE(g_list_model_get_item(files, i));
                add_file(file);
                g_object_unref(file);
            }
            g_object_unref(files);
        }
    } else if (auto* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr)) {
        add_file(file);
        g_object_unref(file);
    }

    if (auto* view = find_view(static_cast<u64>(reinterpret_cast<uintptr_t>(user_data))))
        view->file_picker_closed(move(selected_files));
}

void show_file_picker(WebContentView& view, Web::HTML::FileFilter const& accepted_file_types, Web::HTML::AllowMultipleFiles allow_multiple_files)
{
    auto allow_multiple = allow_multiple_files == Web::HTML::AllowMultipleFiles::Yes;
    auto* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, allow_multiple ? "Select Files" : "Select File");
    gtk_file_dialog_set_modal(dialog, TRUE);

    // The page's accepted types make one filter, which the dialog starts with, and the user can still pick any file.
    if (!accepted_file_types.filters.is_empty()) {
        auto* accepted = gtk_file_filter_new();
        gtk_file_filter_set_name(accepted, "Accepted Files");
        for (auto const& filter : accepted_file_types.filters) {
            filter.visit(
                [&](Web::HTML::FileFilter::FileType type) {
                    switch (type) {
                    case Web::HTML::FileFilter::FileType::Audio:
                        gtk_file_filter_add_mime_type(accepted, "audio/*");
                        break;
                    case Web::HTML::FileFilter::FileType::Image:
                        gtk_file_filter_add_mime_type(accepted, "image/*");
                        break;
                    case Web::HTML::FileFilter::FileType::Video:
                        gtk_file_filter_add_mime_type(accepted, "video/*");
                        break;
                    }
                },
                [&](Web::HTML::FileFilter::MimeType const& mime_type) {
                    auto value = mime_type.value.to_utf8().to_byte_string();
                    gtk_file_filter_add_mime_type(accepted, value.characters());
                },
                [&](Web::HTML::FileFilter::Extension const& extension) {
                    auto value = extension.value.to_utf8().to_byte_string();
                    gtk_file_filter_add_suffix(accepted, value.characters());
                });
        }

        auto* all = gtk_file_filter_new();
        gtk_file_filter_set_name(all, "All Files");
        gtk_file_filter_add_pattern(all, "*");

        auto* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        g_list_store_append(filters, accepted);
        g_list_store_append(filters, all);
        gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
        gtk_file_dialog_set_default_filter(dialog, accepted);
        g_object_unref(filters);
        g_object_unref(all);
        g_object_unref(accepted);
    }

    auto view_id = reinterpret_cast<gpointer>(static_cast<uintptr_t>(view.view_id()));
    if (allow_multiple) {
        gtk_file_dialog_open_multiple(dialog, window_of(view), nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
            answer_file_picker(result, source, user_data, true);
        },
            view_id);
    } else {
        gtk_file_dialog_open(dialog, window_of(view), nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
            answer_file_picker(result, source, user_data, false);
        },
            view_id);
    }
    g_object_unref(dialog);
}

void show_color_picker(WebContentView& view, Color current_color)
{
    auto* dialog = gtk_color_dialog_new();
    gtk_color_dialog_set_title(dialog, "Select Color");
    gtk_color_dialog_set_modal(dialog, TRUE);
    // NB: An input of type color has no alpha.
    gtk_color_dialog_set_with_alpha(dialog, FALSE);

    GdkRGBA initial {
        static_cast<float>(current_color.red()) / 255.0f,
        static_cast<float>(current_color.green()) / 255.0f,
        static_cast<float>(current_color.blue()) / 255.0f,
        1.0f,
    };
    gtk_color_dialog_choose_rgba(dialog, window_of(view), &initial, nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
        Optional<Color> picked_color;
        if (auto* rgba = gtk_color_dialog_choose_rgba_finish(GTK_COLOR_DIALOG(source), result, nullptr)) {
            auto component = [](float value) { return static_cast<u8>(clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
            picked_color = Color(component(rgba->red), component(rgba->green), component(rgba->blue));
            gdk_rgba_free(rgba);
        }
        if (auto* view = find_view(static_cast<u64>(reinterpret_cast<uintptr_t>(user_data))))
            view->color_picker_update(picked_color, Web::HTML::ColorPickerUpdateState::Closed);
    },
        reinterpret_cast<gpointer>(static_cast<uintptr_t>(view.view_id())));
    g_object_unref(dialog);
}

// The parts of a date or time value, of which each input type has some. The page sanitizes what the picker sends back,
// so a value that does not parse just leaves the picker at today, or at midnight.
struct DateTimeValue {
    int year { 0 };
    int month { 1 };
    int day { 1 };
    int week { 0 };
    int hour { 0 };
    int minute { 0 };
    int second { 0 };
    // The fraction of a second, which the picker gives back as it was.
    StringView fraction;
    bool has_date { false };
    bool has_seconds { false };
};

static Optional<int> parse_number(StringView string)
{
    return string.to_number<int>();
}

static void parse_time(StringView time, DateTimeValue& value)
{
    auto parts = time.split_view(':');
    if (parts.size() < 2)
        return;
    value.hour = parse_number(parts[0]).value_or(0);
    value.minute = parse_number(parts[1]).value_or(0);
    if (parts.size() > 2) {
        value.has_seconds = true;
        auto second = parts[2];
        if (auto dot = second.find('.'); dot.has_value()) {
            value.fraction = second.substring_view(*dot);
            second = second.substring_view(0, *dot);
        }
        value.second = parse_number(second).value_or(0);
    }
}

static DateTimeValue parse_value(StringView type, StringView string)
{
    DateTimeValue value;
    if (type == "time"sv) {
        parse_time(string, value);
        return value;
    }
    if (type == "week"sv) {
        auto parts = string.split_view("-W"sv);
        if (parts.size() == 2) {
            if (auto year = parse_number(parts[0]), week = parse_number(parts[1]); year.has_value() && week.has_value()) {
                value.year = *year;
                value.week = *week;
                value.has_date = true;
            }
        }
        return value;
    }

    auto date_and_time = string.split_view('T');
    if (date_and_time.is_empty())
        return value;
    auto date_parts = date_and_time[0].split_view('-');
    if (date_parts.size() >= 2) {
        auto year = parse_number(date_parts[0]);
        auto month = parse_number(date_parts[1]);
        auto day = date_parts.size() > 2 ? parse_number(date_parts[2]) : Optional<int> { 1 };
        if (year.has_value() && month.has_value() && day.has_value()) {
            value.year = *year;
            value.month = *month;
            value.day = *day;
            value.has_date = true;
        }
    }
    if (date_and_time.size() > 1)
        parse_time(date_and_time[1], value);
    return value;
}

static GDateTime* date_time_of(StringView type, DateTimeValue const& value)
{
    if (!value.has_date)
        return g_date_time_new_now_local();
    if (type == "week"sv) {
        // The first week of a year, by ISO 8601, is the one that holds January 4th, and weeks start on Monday.
        auto* january_fourth = g_date_time_new_local(value.year, 1, 4, 0, 0, 0);
        if (!january_fourth)
            return g_date_time_new_now_local();
        auto days = 1 - g_date_time_get_day_of_week(january_fourth) + (value.week - 1) * 7;
        auto* monday = g_date_time_add_days(january_fourth, days);
        g_date_time_unref(january_fourth);
        return monday;
    }
    if (auto* date = g_date_time_new_local(value.year, value.month, value.day, 0, 0, 0))
        return date;
    return g_date_time_new_now_local();
}

// A number that orders the values of an input type as the page does, or nothing for a value that does not parse.
static Optional<i64> order_of(StringView type, StringView string)
{
    if (string.is_empty())
        return {};
    auto value = parse_value(type, string);
    i64 time = static_cast<i64>(value.hour) * 3600 + value.minute * 60 + value.second;
    if (type == "time"sv)
        return time;
    if (!value.has_date)
        return {};
    if (type == "month"sv)
        return static_cast<i64>(value.year) * 100 + value.month;
    if (type == "week"sv)
        return static_cast<i64>(value.year) * 100 + value.week;
    i64 date = static_cast<i64>(value.year) * 10000 + value.month * 100 + value.day;
    if (type == "datetime-local"sv)
        return date * 86400 + time;
    return date;
}

struct DatePickerState {
    u64 view_id { 0 };
    ByteString type;
    AdwAlertDialog* dialog { nullptr };
    Optional<i64> minimum;
    Optional<i64> maximum;
    ByteString range_description;
    GtkCalendar* calendar { nullptr };
    GtkSpinButton* hour { nullptr };
    GtkSpinButton* minute { nullptr };
    GtkSpinButton* second { nullptr };
    ByteString fraction;
};

static GtkSpinButton* time_spin_button(int maximum, int value, char const* label)
{
    auto* spin = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0, maximum, 1));
    gtk_spin_button_set_value(spin, value);
    gtk_spin_button_set_wrap(spin, TRUE);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(spin), GTK_ORIENTATION_VERTICAL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(spin), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    // NB: Times show with two digits, as in "09:05".
    g_signal_connect(spin, "output", G_CALLBACK(+[](GtkSpinButton* spin) -> gboolean {
        auto text = ByteString::formatted("{:02}", gtk_spin_button_get_value_as_int(spin));
        gtk_editable_set_text(GTK_EDITABLE(spin), text.characters());
        return TRUE;
    }),
        nullptr);
    return spin;
}

static ByteString picked_value(DatePickerState const& state)
{
    StringBuilder builder;
    if (state.calendar) {
        auto* date = gtk_calendar_get_date(state.calendar);
        if (state.type == "month"sv)
            builder.appendff("{:04}-{:02}", g_date_time_get_year(date), g_date_time_get_month(date));
        else if (state.type == "week"sv)
            builder.appendff("{:04}-W{:02}", g_date_time_get_week_numbering_year(date), g_date_time_get_week_of_year(date));
        else
            builder.appendff("{:04}-{:02}-{:02}", g_date_time_get_year(date), g_date_time_get_month(date), g_date_time_get_day_of_month(date));
        g_date_time_unref(date);
    }
    if (state.hour) {
        if (state.calendar)
            builder.append('T');
        builder.appendff("{:02}:{:02}", gtk_spin_button_get_value_as_int(state.hour), gtk_spin_button_get_value_as_int(state.minute));
        if (state.second) {
            builder.appendff(":{:02}", gtk_spin_button_get_value_as_int(state.second));
            builder.append(state.fraction);
        }
    }
    return builder.to_byte_string();
}

// The user picks only a value within the page's minimum and maximum: Select waits for one, and the dialog says which.
static void update_date_picker_range(DatePickerState const& state)
{
    if (!state.minimum.has_value() && !state.maximum.has_value())
        return;
    auto picked = order_of(state.type, picked_value(state));
    auto in_range = picked.has_value() && (!state.minimum.has_value() || *picked >= *state.minimum) && (!state.maximum.has_value() || *picked <= *state.maximum);
    adw_alert_dialog_set_response_enabled(state.dialog, "select", in_range);
    adw_alert_dialog_set_body(state.dialog, in_range ? "" : state.range_description.characters());
}

void show_date_picker(WebContentView& view, Utf16String const& input_type, Utf16String const& value, Utf16String const& minimum, Utf16String const& maximum)
{
    auto type = input_type.to_utf8().to_byte_string();
    auto value_string = value.to_utf8().to_byte_string();
    auto parsed = parse_value(type, value_string);
    bool const picks_date = type != "time"sv;
    bool const picks_time = type == "time"sv || type == "datetime-local"sv;

    auto heading = [&] {
        if (type == "time"sv)
            return "Select Time";
        if (type == "datetime-local"sv)
            return "Select Date and Time";
        if (type == "month"sv)
            return "Select Month";
        if (type == "week"sv)
            return "Select Week";
        return "Select Date";
    }();

    auto minimum_string = minimum.to_utf8().to_byte_string();
    auto maximum_string = maximum.to_utf8().to_byte_string();
    auto* state = new DatePickerState {
        .view_id = view.view_id(),
        .type = type,
        .dialog = nullptr,
        .minimum = order_of(type, minimum_string),
        .maximum = order_of(type, maximum_string),
        .range_description = {},
        .calendar = nullptr,
        .hour = nullptr,
        .minute = nullptr,
        .second = nullptr,
        .fraction = parsed.fraction,
    };
    if (state->minimum.has_value() && state->maximum.has_value())
        state->range_description = ByteString::formatted("Pick a value from {} to {}.", minimum_string, maximum_string);
    else if (state->minimum.has_value())
        state->range_description = ByteString::formatted("Pick a value from {} on.", minimum_string);
    else if (state->maximum.has_value())
        state->range_description = ByteString::formatted("Pick a value up to {}.", maximum_string);
    auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);

    if (picks_date) {
        state->calendar = GTK_CALENDAR(gtk_calendar_new());
        gtk_calendar_set_show_week_numbers(state->calendar, type == "week"sv);
        auto* date = date_time_of(type, parsed);
        gtk_calendar_set_date(state->calendar, date);
        g_date_time_unref(date);
        gtk_box_append(GTK_BOX(content), GTK_WIDGET(state->calendar));
    }

    if (picks_time) {
        auto* time_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_halign(time_box, GTK_ALIGN_CENTER);
        state->hour = time_spin_button(23, parsed.hour, "Hour");
        state->minute = time_spin_button(59, parsed.minute, "Minute");
        gtk_box_append(GTK_BOX(time_box), GTK_WIDGET(state->hour));
        gtk_box_append(GTK_BOX(time_box), gtk_label_new(":"));
        gtk_box_append(GTK_BOX(time_box), GTK_WIDGET(state->minute));
        // NB: A value with seconds keeps them, so that confirming the picker does not drop them.
        if (parsed.has_seconds) {
            state->second = time_spin_button(59, parsed.second, "Second");
            gtk_box_append(GTK_BOX(time_box), gtk_label_new(":"));
            gtk_box_append(GTK_BOX(time_box), GTK_WIDGET(state->second));
        }
        gtk_box_append(GTK_BOX(content), time_box);
    }

    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, nullptr));
    state->dialog = dialog;
    adw_alert_dialog_set_extra_child(dialog, content);
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "select", "_Select", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "select", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "select");
    adw_alert_dialog_set_close_response(dialog, "cancel");

    auto on_change = G_CALLBACK(+[](GObject*, GParamSpec*, gpointer user_data) {
        update_date_picker_range(*static_cast<DatePickerState*>(user_data));
    });
    if (state->calendar)
        g_signal_connect(state->calendar, "notify", on_change, state);
    for (auto* spin : { state->hour, state->minute, state->second }) {
        if (spin)
            g_signal_connect(spin, "notify::value", on_change, state);
    }
    update_date_picker_range(*state);

    g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, char const* response, gpointer user_data) {
        auto& state = *static_cast<DatePickerState*>(user_data);
        // NB: The state goes with the dialog, so the controls stop telling it of their changes now.
        for (auto* widget : { GTK_WIDGET(state.calendar), GTK_WIDGET(state.hour), GTK_WIDGET(state.minute), GTK_WIDGET(state.second) }) {
            if (widget)
                g_signal_handlers_disconnect_by_data(widget, &state);
        }
        Optional<Utf16String> picked;
        if (StringView { response, strlen(response) } == "select"sv)
            picked = Utf16String::from_utf8(picked_value(state));
        if (auto* view = find_view(state.view_id))
            view->date_picker_closed(move(picked));
    }),
        state, [](gpointer user_data, GClosure*) { delete static_cast<DatePickerState*>(user_data); }, static_cast<GConnectFlags>(0));

    adw_dialog_present(ADW_DIALOG(dialog), view.widget());
}

}
