/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/StringBuilder.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ShareableBitmap.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/Screenshot.h>
#include <UI/Gtk/Tab.h>
#include <math.h>

namespace Ladybird {

// NB: The toolbar and the overlay fade together, as in GNOME Web.
static constexpr guint FADE_DURATION = 250;
static constexpr int PREVIEW_WIDTH = 360;
static constexpr int PREVIEW_MIN_HEIGHT = 120;
static constexpr int PREVIEW_MAX_HEIGHT = 280;
// A press that moves less than this is a click, which selects nothing.
static constexpr double MINIMUM_SELECTION_SIZE = 4;

static GdkTexture* texture_from_bitmap(Gfx::Bitmap const& bitmap)
{
    auto format = bitmap.format() == Gfx::BitmapFormat::BGRA8888 ? GDK_MEMORY_B8G8R8A8_PREMULTIPLIED : GDK_MEMORY_B8G8R8X8;
    auto* bytes = g_bytes_new(bitmap.scanline_u8(0), bitmap.pitch() * bitmap.height());
    auto* texture = gdk_memory_texture_new(bitmap.width(), bitmap.height(), format, bytes, bitmap.pitch());
    g_bytes_unref(bytes);
    return texture;
}

// The part of the texture under the selection, which is in the coordinates of a widget of the given width.
static GdkTexture* crop_texture(GdkTexture* texture, graphene_rect_t const& selection, double widget_width)
{
    static constexpr auto format = GDK_MEMORY_R8G8B8A8_PREMULTIPLIED;
    static constexpr int bytes_per_pixel = 4;

    auto texture_width = gdk_texture_get_width(texture);
    auto texture_height = gdk_texture_get_height(texture);
    auto scale = widget_width > 0 ? texture_width / widget_width : 1.0;

    auto x = clamp(static_cast<int>(floor(selection.origin.x * scale)), 0, texture_width - 1);
    auto y = clamp(static_cast<int>(floor(selection.origin.y * scale)), 0, texture_height - 1);
    auto width = clamp(static_cast<int>(ceil(selection.size.width * scale)), 1, texture_width - x);
    auto height = clamp(static_cast<int>(ceil(selection.size.height * scale)), 1, texture_height - y);

    if (x == 0 && y == 0 && width == texture_width && height == texture_height)
        return GDK_TEXTURE(g_object_ref(texture));

    auto* downloader = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(downloader, format);
    gsize stride = 0;
    auto* bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
    gdk_texture_downloader_free(downloader);

    auto const* data = static_cast<u8 const*>(g_bytes_get_data(bytes, nullptr));
    auto cropped_stride = static_cast<gsize>(width) * bytes_per_pixel;
    auto* cropped = static_cast<u8*>(g_malloc(cropped_stride * height));
    for (int row = 0; row < height; ++row)
        memcpy(cropped + row * cropped_stride, data + static_cast<gsize>(y + row) * stride + static_cast<gsize>(x) * bytes_per_pixel, cropped_stride);
    g_bytes_unref(bytes);

    auto* cropped_bytes = g_bytes_new_take(cropped, cropped_stride * height);
    auto* result = gdk_memory_texture_new(width, height, format, cropped_bytes, cropped_stride);
    g_bytes_unref(cropped_bytes);
    return result;
}

// As in GNOME Web: "Screenshot 2026-02-12 at 15-34-56 Title.png", which is a valid file name.
static ByteString suggested_filename_for(Tab& tab)
{
    auto* now = g_date_time_new_now_local();
    auto* timestamp = g_date_time_format(now, "Screenshot %Y-%m-%d at %H-%M-%S");
    g_date_time_unref(now);

    StringBuilder builder;
    builder.append(StringView { timestamp, strlen(timestamp) });
    g_free(timestamp);

    auto title = tab.display_title();
    if (!title.is_empty()) {
        builder.append(' ');
        for (auto character : title) {
            // NB: These cannot be in a file name on some of the file systems the user may save to.
            if (character == '/' || character == '\\' || character == ':' || character == '*' || character == '?' || character == '"' || character == '<' || character == '>' || character == '|')
                builder.append('_');
            else
                builder.append(character);
        }
    }
    builder.append(".png"sv);
    return builder.to_byte_string();
}

ScreenshotSession::ScreenshotSession(BrowserWindow& window, Tab& tab)
    : m_window(window)
    , m_tab(tab)
{
}

ScreenshotSession::~ScreenshotSession()
{
    // NB: A report still waiting for its screenshot learns that none was chosen, as when the window goes.
    report_screenshot(false, nullptr);
    teardown_page();
    g_clear_object(&m_frame);
}

void ScreenshotSession::start()
{
    // NB: The page holds still while the user selects, so the capture is the frame they saw.
    m_tab.view().take_frame_snapshot([weak_this = make_weak_ptr()](Optional<Gfx::ShareableBitmap> snapshot) {
        if (!weak_this || weak_this->m_finished)
            return;
        auto const* bitmap = snapshot.has_value() ? snapshot->bitmap() : nullptr;
        if (!bitmap) {
            // NB: Without a frame to select from, a report goes without a screenshot.
            if (weak_this->on_report_screenshot) {
                weak_this->report_screenshot(true, nullptr);
                weak_this->finish();
                return;
            }
            weak_this->fail("This page cannot be captured");
            return;
        }
        auto* texture = texture_from_bitmap(*bitmap);
        weak_this->frame_snapshot_ready(texture);
        g_object_unref(texture);
    });
}

void ScreenshotSession::frame_snapshot_ready(GdkTexture* texture)
{
    m_frame = GDK_TEXTURE(g_object_ref(texture));

    add_overlay();
    add_toolbar();

    // NB: In the capture phase, Esc is seen before the page gets it.
    m_key_controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(m_key_controller, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(m_key_controller, "key-pressed", G_CALLBACK(+[](ScreenshotSession* self, guint keyval, guint, GdkModifierType) -> gboolean {
        if (keyval != GDK_KEY_Escape)
            return GDK_EVENT_PROPAGATE;
        self->leave_page([self] { self->finish(); });
        return GDK_EVENT_STOP;
    }),
        this);
    gtk_widget_add_controller(GTK_WIDGET(m_window.gtk_window()), m_key_controller);

    gtk_revealer_set_reveal_child(GTK_REVEALER(m_overlay), TRUE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(m_toolbar), TRUE);
    gtk_widget_grab_focus(m_selection_area);

    m_hint_toast = adw_toast_new(on_report_screenshot
            ? "Drag over the part of the page that shows the problem, or press Esc to cancel"
            : "Drag over an area to capture it, or press Esc to cancel");
    g_object_ref(m_hint_toast);
    m_window.show_toast(m_hint_toast);
}

void ScreenshotSession::add_overlay()
{
    auto animate = adw_get_enable_animations(GTK_WIDGET(m_window.gtk_window()));

    auto* picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(m_frame));
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_FILL);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);

    m_selection_area = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(m_selection_area), draw_selection, this, nullptr);
    gtk_widget_set_cursor_from_name(m_selection_area, "crosshair");
    gtk_widget_set_focusable(m_selection_area, TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(m_selection_area), GTK_ACCESSIBLE_PROPERTY_LABEL, "Take Screenshot", -1);

    auto* drag = gtk_gesture_drag_new();
    g_signal_connect_swapped(drag, "drag-begin", G_CALLBACK(+[](ScreenshotSession* self, double x, double y) {
        if (self->m_leaving)
            return;
        self->m_dragging = true;
        self->m_drag_start_x = self->m_drag_x = x;
        self->m_drag_start_y = self->m_drag_y = y;
        gtk_widget_queue_draw(self->m_selection_area);
    }),
        this);
    g_signal_connect_swapped(drag, "drag-update", G_CALLBACK(+[](ScreenshotSession* self, double offset_x, double offset_y) {
        if (!self->m_dragging)
            return;
        self->m_drag_x = self->m_drag_start_x + offset_x;
        self->m_drag_y = self->m_drag_start_y + offset_y;
        gtk_widget_queue_draw(self->m_selection_area);
    }),
        this);
    g_signal_connect_swapped(drag, "drag-end", G_CALLBACK(+[](ScreenshotSession* self, double offset_x, double offset_y) {
        if (!self->m_dragging)
            return;
        self->m_dragging = false;
        self->m_drag_x = self->m_drag_start_x + offset_x;
        self->m_drag_y = self->m_drag_start_y + offset_y;
        auto selection = self->selection_rect();
        if (selection.size.width < MINIMUM_SELECTION_SIZE || selection.size.height < MINIMUM_SELECTION_SIZE) {
            gtk_widget_queue_draw(self->m_selection_area);
            return;
        }
        self->capture(Kind::SelectedArea, selection);
    }),
        this);
    gtk_widget_add_controller(m_selection_area, GTK_EVENT_CONTROLLER(drag));

    auto* overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), picture);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), m_selection_area);

    m_overlay = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(m_overlay), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_transition_duration(GTK_REVEALER(m_overlay), animate ? FADE_DURATION : 0);
    gtk_revealer_set_child(GTK_REVEALER(m_overlay), overlay);
    gtk_overlay_add_overlay(GTK_OVERLAY(m_tab.overlay()), m_overlay);
}

void ScreenshotSession::add_toolbar()
{
    auto animate = adw_get_enable_animations(GTK_WIDGET(m_window.gtk_window()));

    auto* toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(toolbar, "screenshot-toolbar");

    auto* visible_area = gtk_button_new_with_mnemonic("_Visible Area");
    gtk_widget_add_css_class(visible_area, "pill");
    g_signal_connect_swapped(visible_area, "clicked", G_CALLBACK(+[](ScreenshotSession* self) {
        self->capture(Kind::VisibleArea);
    }),
        this);
    gtk_box_append(GTK_BOX(toolbar), visible_area);

    // NB: A report can go without a screenshot, and a saved screenshot can show all of the page rather than what is
    //     visible, which only the engine can capture.
    if (on_report_screenshot) {
        gtk_widget_add_css_class(visible_area, "suggested-action");
        auto* without = gtk_button_new_with_mnemonic("Continue _Without Screenshot");
        gtk_widget_add_css_class(without, "pill");
        g_signal_connect_swapped(without, "clicked", G_CALLBACK(+[](ScreenshotSession* self) {
            self->continue_without_screenshot();
        }),
            this);
        gtk_box_append(GTK_BOX(toolbar), without);
    } else {
        auto* full_page = gtk_button_new_with_mnemonic("_Full Page");
        gtk_widget_add_css_class(full_page, "pill");
        gtk_widget_add_css_class(full_page, "suggested-action");
        g_signal_connect_swapped(full_page, "clicked", G_CALLBACK(+[](ScreenshotSession* self) {
            self->capture_full_page();
        }),
            this);
        gtk_box_append(GTK_BOX(toolbar), full_page);
    }

    m_toolbar = gtk_revealer_new();
    gtk_widget_set_halign(m_toolbar, GTK_ALIGN_END);
    gtk_widget_set_valign(m_toolbar, GTK_ALIGN_START);
    gtk_widget_set_margin_top(m_toolbar, 12);
    gtk_widget_set_margin_end(m_toolbar, 12);
    gtk_revealer_set_transition_type(GTK_REVEALER(m_toolbar), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_transition_duration(GTK_REVEALER(m_toolbar), animate ? FADE_DURATION : 0);
    gtk_revealer_set_child(GTK_REVEALER(m_toolbar), toolbar);
    gtk_overlay_add_overlay(GTK_OVERLAY(m_tab.overlay()), m_toolbar);
}

graphene_rect_t ScreenshotSession::selection_rect() const
{
    auto width = gtk_widget_get_width(m_selection_area);
    auto height = gtk_widget_get_height(m_selection_area);
    auto left = clamp(min(m_drag_start_x, m_drag_x), 0.0, static_cast<double>(width));
    auto top = clamp(min(m_drag_start_y, m_drag_y), 0.0, static_cast<double>(height));
    auto right = clamp(max(m_drag_start_x, m_drag_x), 0.0, static_cast<double>(width));
    auto bottom = clamp(max(m_drag_start_y, m_drag_y), 0.0, static_cast<double>(height));
    return GRAPHENE_RECT_INIT(static_cast<float>(left), static_cast<float>(top), static_cast<float>(right - left), static_cast<float>(bottom - top));
}

// NB: The page is dimmed, and the selection is a dashed rectangle in the accent color, as GNOME Web draws it.
void ScreenshotSession::draw_selection(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data)
{
    auto* self = static_cast<ScreenshotSession*>(user_data);

    cairo_set_source_rgba(cr, 0, 0, 0, 0.4);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    if (!self->m_dragging)
        return;
    auto selection = self->selection_rect();
    if (selection.size.width <= 0 || selection.size.height <= 0)
        return;

    auto* accent = adw_style_manager_get_accent_color_rgba(adw_style_manager_get_default());
    cairo_set_source_rgba(cr, accent->red, accent->green, accent->blue, 0.2);
    cairo_rectangle(cr, selection.origin.x, selection.origin.y, selection.size.width, selection.size.height);
    cairo_fill(cr);

    static constexpr double dash[] = { 6, 4 };
    cairo_set_dash(cr, dash, 2, 0);
    cairo_set_line_width(cr, 2);
    cairo_set_source_rgba(cr, accent->red, accent->green, accent->blue, 1);
    cairo_rectangle(cr, selection.origin.x + 1, selection.origin.y + 1, max(selection.size.width - 2, 0.f), max(selection.size.height - 2, 0.f));
    cairo_stroke(cr);
    gdk_rgba_free(accent);
}

void ScreenshotSession::capture(Kind kind, graphene_rect_t const& selection)
{
    if (m_leaving)
        return;

    GdkTexture* texture = kind == Kind::SelectedArea
        ? crop_texture(m_frame, selection, gtk_widget_get_width(m_selection_area))
        : GDK_TEXTURE(g_object_ref(m_frame));
    auto const* heading = kind == Kind::SelectedArea ? "Selected Area Screenshot" : "Visible Area Screenshot";
    auto filename = suggested_filename_for(m_tab);

    leave_page([this, texture, heading, filename = move(filename)] {
        if (on_report_screenshot)
            report_screenshot(true, texture);
        else
            show_screenshot_preview(m_window, texture, heading, filename);
        g_object_unref(texture);
        finish();
    });
}

void ScreenshotSession::continue_without_screenshot()
{
    if (m_leaving)
        return;
    leave_page([this] {
        report_screenshot(true, nullptr);
        finish();
    });
}

void ScreenshotSession::report_screenshot(bool chosen, GdkTexture* texture)
{
    if (auto handler = move(on_report_screenshot))
        handler(chosen, texture);
}

// NB: The whole page is more than its frame, which only the engine has, so it saves the capture itself in the downloads
//     folder and tells the user where it went.
void ScreenshotSession::capture_full_page()
{
    if (m_leaving)
        return;
    leave_page([this] {
        m_tab.view().take_and_save_screenshot(WebView::ViewImplementation::ScreenshotType::Full);
        finish();
    });
}

void ScreenshotSession::leave_page(Function<void()> after)
{
    if (m_leaving || m_finished)
        return;
    m_leaving = true;

    if (m_hint_toast)
        adw_toast_dismiss(m_hint_toast);
    if (m_overlay) {
        gtk_widget_set_can_target(m_overlay, FALSE);
        gtk_revealer_set_reveal_child(GTK_REVEALER(m_overlay), FALSE);
    }
    if (m_toolbar) {
        gtk_widget_set_can_target(m_toolbar, FALSE);
        gtk_revealer_set_reveal_child(GTK_REVEALER(m_toolbar), FALSE);
    }

    // NB: What comes next waits for the overlay to fade out, so that it is not in the way.
    auto duration = m_overlay ? gtk_revealer_get_transition_duration(GTK_REVEALER(m_overlay)) : 0;
    struct Pending {
        WeakPtr<ScreenshotSession> session;
        Function<void()> after;
    };
    auto* pending = new Pending { make_weak_ptr(), move(after) };
    g_timeout_add_once(duration, +[](gpointer data) {
        auto* pending = static_cast<Pending*>(data);
        if (pending->session) {
            pending->session->teardown_page();
            pending->after();
        }
        delete pending;
    },
        pending);
}

void ScreenshotSession::teardown_page()
{
    if (m_key_controller) {
        gtk_widget_remove_controller(GTK_WIDGET(m_window.gtk_window()), m_key_controller);
        m_key_controller = nullptr;
    }
    if (m_hint_toast) {
        adw_toast_dismiss(m_hint_toast);
        g_clear_object(&m_hint_toast);
    }
    if (m_overlay) {
        gtk_overlay_remove_overlay(GTK_OVERLAY(m_tab.overlay()), m_overlay);
        m_overlay = nullptr;
        m_selection_area = nullptr;
    }
    if (m_toolbar) {
        gtk_overlay_remove_overlay(GTK_OVERLAY(m_tab.overlay()), m_toolbar);
        m_toolbar = nullptr;
    }
}

void ScreenshotSession::cancel()
{
    teardown_page();
    finish();
}

void ScreenshotSession::fail(char const* message)
{
    m_window.show_toast(adw_toast_new(message));
    finish();
}

void ScreenshotSession::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    teardown_page();
    report_screenshot(false, nullptr);
    if (on_finished)
        on_finished();
}

struct PreviewData {
    GtkWindow* window { nullptr };
    GdkTexture* texture { nullptr };
    ByteString suggested_filename;
};

static void preview_toast(GtkWindow* window, char const* title)
{
    if (auto* browser_window = Application::the().window_for(window))
        browser_window->show_toast(adw_toast_new(title));
}

static void save_preview(PreviewData* data)
{
    auto* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Save Screenshot");
    gtk_file_dialog_set_initial_name(dialog, data->suggested_filename.characters());
    if (auto const* downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD)) {
        auto* folder = g_file_new_for_path(downloads);
        gtk_file_dialog_set_initial_folder(dialog, folder);
        g_object_unref(folder);
    }

    auto* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "PNG");
    gtk_file_filter_add_pattern(filter, "*.png");
    auto* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    g_object_unref(filters);
    g_object_unref(filter);

    struct Save {
        GtkWindow* window;
        GdkTexture* texture;
    };
    auto* save = new Save { GTK_WINDOW(g_object_ref(data->window)), GDK_TEXTURE(g_object_ref(data->texture)) };
    gtk_file_dialog_save(dialog, data->window, nullptr, +[](GObject* source, GAsyncResult* result, gpointer user_data) {
        auto* save = static_cast<Save*>(user_data);
        GError* error = nullptr;
        auto* file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
        if (!file) {
            if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED))
                preview_toast(save->window, error->message);
            g_clear_error(&error);
        } else {
            auto* bytes = gdk_texture_save_to_png_bytes(save->texture);
            g_file_replace_contents_bytes_async(file, bytes, nullptr, FALSE, G_FILE_CREATE_NONE, nullptr, +[](GObject* source, GAsyncResult* result, gpointer user_data) {
                auto* window = static_cast<GtkWindow*>(user_data);
                GError* error = nullptr;
                if (!g_file_replace_contents_finish(G_FILE(source), result, nullptr, &error)) {
                    preview_toast(window, error->message);
                    g_clear_error(&error);
                } else {
                    preview_toast(window, "Screenshot finished");
                }
                g_object_unref(window);
            },
                g_object_ref(save->window));
            g_bytes_unref(bytes);
            g_object_unref(file);
        }
        g_object_unref(save->texture);
        g_object_unref(save->window);
        delete save;
    },
        save);
    g_object_unref(dialog);
}

void show_screenshot_preview(BrowserWindow& window, GdkTexture* texture, char const* heading, ByteString const& suggested_filename)
{
    auto width = gdk_texture_get_width(texture);
    auto height = gdk_texture_get_height(texture);

    auto* dialog = adw_alert_dialog_new(heading, nullptr);
    adw_alert_dialog_format_body(ADW_ALERT_DIALOG(dialog), "%d × %d pixels", width, height);
    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog),
        "cancel", "_Cancel",
        "retry", "_Retry",
        "copy", "_Copy",
        "save", "_Save…",
        nullptr);
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "save", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "save");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    auto* picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(texture));
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_size_request(picture, PREVIEW_WIDTH, clamp(PREVIEW_WIDTH * height / max(width, 1), PREVIEW_MIN_HEIGHT, PREVIEW_MAX_HEIGHT));
    gtk_widget_set_overflow(picture, GTK_OVERFLOW_HIDDEN);
    gtk_widget_add_css_class(picture, "card");
    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), picture);

    // NB: The dialog can outlive the window while the file is saved, so it keeps its own references.
    auto* data = new PreviewData { GTK_WINDOW(g_object_ref(window.gtk_window())), GDK_TEXTURE(g_object_ref(texture)), suggested_filename };
    g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog* dialog, char const* response, PreviewData* data) {
        if (!strcmp(response, "retry"))
            gtk_widget_activate_action(GTK_WIDGET(data->window), "win.screenshot", nullptr);
        else if (!strcmp(response, "copy")) {
            gdk_clipboard_set_texture(gtk_widget_get_clipboard(GTK_WIDGET(dialog)), data->texture);
            preview_toast(data->window, "Screenshot copied");
        } else if (!strcmp(response, "save"))
            save_preview(data);
    }),
        data, +[](gpointer data, GClosure*) {
            auto* preview = static_cast<PreviewData*>(data);
            g_object_unref(preview->window);
            g_object_unref(preview->texture);
            delete preview;
        },
        G_CONNECT_DEFAULT);

    adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(window.gtk_window()));
}

}
