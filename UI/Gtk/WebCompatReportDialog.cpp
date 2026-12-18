/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Math.h>
#include <AK/Weakable.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/Promise.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ShareableBitmap.h>
#include <LibWebView/URL.h>
#include <LibWebView/WebCompatReport.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/Tab.h>
#include <UI/Gtk/WebCompatReportDialog.h>
#include <UI/Qt/HubConnection.h>

#include <adwaita.h>
#include <cairo.h>

namespace Ladybird::WebCompatReportDialog {

static constexpr int THUMBNAIL_HEIGHT = 160;
// NB: An encoding that is still too large is scaled down to fit, with this much room to spare, at most this many times.
static constexpr double SCREENSHOT_SIZE_MARGIN = 0.9;
static constexpr int MAXIMUM_SCREENSHOT_ENCODINGS = 4;

// One report, from the moment the user asks for it until its dialog closes.
struct Context : public Weakable<Context> {
    AK_ALLOC_WITH_KMALLOC;

    explicit Context(WebView::WebCompatReport::Page page)
        : report(move(page))
    {
    }

    ~Context()
    {
        if (report.is_sending())
            report.cancel_sending();
        g_clear_object(&screenshot);
    }

    WebView::WebCompatReport report;
    WeakPtr<RemoteView> view;
    WeakPtr<Tab> tab;
    // Set while the dialog is closed for the user to pick a screenshot on the page, after which it shows again.
    bool is_selecting_screenshot { false };
    GdkTexture* screenshot { nullptr };

    AdwDialog* dialog { nullptr };
    AdwNavigationView* navigation { nullptr };
    AdwNavigationPage* status_page { nullptr };
    AdwNavigationPage* report_text_page { nullptr };
    AdwToastOverlay* toasts { nullptr };
    GtkTextView* description { nullptr };
    GtkWidget* description_card { nullptr };
    GtkWidget* description_placeholder { nullptr };
    GtkWidget* send_button { nullptr };
    GtkPicture* thumbnail { nullptr };
    GtkWidget* thumbnail_card { nullptr };
    GtkWidget* take_screenshot_row { nullptr };
    AdwSwitchRow* include_page_dumps { nullptr };
    AdwSwitchRow* include_platform_features { nullptr };
    GtkTextView* report_text { nullptr };

    AdwStatusPage* status { nullptr };
    GtkProgressBar* progress { nullptr };
    GtkWidget* cancel_button { nullptr };
    GtkWidget* retry_button { nullptr };
    GtkWidget* close_button { nullptr };
};

static cairo_status_t append_png_data(void* closure, unsigned char const* data, unsigned int length)
{
    auto& buffer = *static_cast<ByteBuffer*>(closure);
    if (buffer.try_append(data, length).is_error())
        return CAIRO_STATUS_NO_MEMORY;
    return CAIRO_STATUS_SUCCESS;
}

// The screenshot as a PNG within the limits of a report, scaled down as far as it needs to be.
static Optional<ByteBuffer> encode_screenshot(GdkTexture* texture)
{
    auto width = gdk_texture_get_width(texture);
    auto height = gdk_texture_get_height(texture);
    auto* source = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_surface_flush(source);
    auto* downloader = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(downloader, GDK_MEMORY_DEFAULT);
    gdk_texture_downloader_download_into(downloader, cairo_image_surface_get_data(source), cairo_image_surface_get_stride(source));
    gdk_texture_downloader_free(downloader);
    cairo_surface_mark_dirty(source);

    auto scale = 1.0;
    auto pixels = static_cast<double>(width) * height;
    if (pixels > WebView::WebCompatReport::maximum_screenshot_pixels)
        scale = AK::sqrt(WebView::WebCompatReport::maximum_screenshot_pixels / pixels);

    Optional<ByteBuffer> result;
    for (int encoding = 0; encoding < MAXIMUM_SCREENSHOT_ENCODINGS; ++encoding) {
        auto scaled_width = max(static_cast<int>(width * scale), 1);
        auto scaled_height = max(static_cast<int>(height * scale), 1);
        auto* scaled = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, scaled_width, scaled_height);
        auto* cr = cairo_create(scaled);
        cairo_scale(cr, static_cast<double>(scaled_width) / width, static_cast<double>(scaled_height) / height);
        cairo_set_source_surface(cr, source, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_destroy(cr);

        ByteBuffer png;
        auto status = cairo_surface_write_to_png_stream(scaled, append_png_data, &png);
        cairo_surface_destroy(scaled);
        if (status != CAIRO_STATUS_SUCCESS)
            break;
        if (png.size() <= WebView::WebCompatReport::maximum_screenshot_bytes) {
            result = move(png);
            break;
        }
        // NB: A PNG grows about as much as its pixels do, so the next one is scaled to fit.
        scale *= AK::sqrt(static_cast<double>(WebView::WebCompatReport::maximum_screenshot_bytes) / png.size()) * SCREENSHOT_SIZE_MARGIN;
    }
    cairo_surface_destroy(source);
    return result;
}

static void update_screenshot(Context& context)
{
    auto has_screenshot = context.screenshot != nullptr;
    gtk_picture_set_paintable(context.thumbnail, has_screenshot ? GDK_PAINTABLE(context.screenshot) : nullptr);
    gtk_widget_set_visible(context.thumbnail_card, has_screenshot);
    gtk_widget_set_visible(context.take_screenshot_row, !has_screenshot);
}

static void discard(Context* context)
{
    g_object_unref(context->report_text_page);
    g_object_unref(context->status_page);
    g_object_unref(context->dialog);
    delete context;
}

// The user selects what shows the problem on the page itself, as in the Qt frontend: when the report starts, and when
// they take another screenshot, for which the dialog steps aside. Cancelling the first selection cancels the report, and
// cancelling another keeps the screenshot the report had.
static void select_screenshot(Context& context)
{
    auto* tab = context.tab.ptr();
    if (!tab)
        return;
    auto is_first = !gtk_widget_get_parent(GTK_WIDGET(context.dialog)) && !context.is_selecting_screenshot;
    if (!is_first) {
        context.is_selecting_screenshot = true;
        adw_dialog_close(context.dialog);
    }
    tab->window().select_report_screenshot(*tab, [context = &context, is_first](bool chosen, GdkTexture* texture) {
        if (chosen) {
            g_clear_object(&context->screenshot);
            if (texture)
                context->screenshot = GDK_TEXTURE(g_object_ref(texture));
            update_screenshot(*context);
        }
        // NB: The session ends from its own code, and with its window too, so the dialog comes back once that is done.
        struct Pending {
            AK_ALLOC_WITH_KMALLOC;

            Context* context;
            bool show;
        };
        auto* pending = new Pending { context, chosen || !is_first };
        g_idle_add_once(+[](gpointer data) {
            auto pending = adopt_own(*static_cast<Pending*>(data));
            auto* context = pending->context;
            context->is_selecting_screenshot = false;
            auto* tab = context->tab.ptr();
            if (!pending->show || !tab) {
                discard(context);
                return;
            }
            adw_dialog_present(context->dialog, GTK_WIDGET(tab->window().gtk_window()));
        },
            pending);
    });
}

static WebView::WebCompatReport::IncludePageDumps include_page_dumps(Context& context)
{
    return gtk_widget_get_sensitive(GTK_WIDGET(context.include_page_dumps)) && adw_switch_row_get_active(context.include_page_dumps)
        ? WebView::WebCompatReport::IncludePageDumps::Yes
        : WebView::WebCompatReport::IncludePageDumps::No;
}

static WebView::WebCompatReport::IncludePlatformFeatures include_platform_features(Context& context)
{
    return gtk_widget_get_sensitive(GTK_WIDGET(context.include_platform_features)) && adw_switch_row_get_active(context.include_platform_features)
        ? WebView::WebCompatReport::IncludePlatformFeatures::Yes
        : WebView::WebCompatReport::IncludePlatformFeatures::No;
}

static void show_validation(Context& context, StringView message)
{
    adw_toast_overlay_add_toast(context.toasts, adw_toast_new(ByteString(message).characters()));
}

static void show_status(Context& context, char const* title, char const* message, char const* icon_name)
{
    adw_status_page_set_title(context.status, title);
    adw_status_page_set_description(context.status, message);
    if (icon_name) {
        adw_status_page_set_icon_name(context.status, icon_name);
    } else {
        auto* spinner = adw_spinner_paintable_new(GTK_WIDGET(context.status));
        adw_status_page_set_paintable(context.status, GDK_PAINTABLE(spinner));
        g_object_unref(spinner);
    }
    if (adw_navigation_view_get_visible_page(context.navigation) != context.status_page)
        adw_navigation_view_push(context.navigation, context.status_page);
}

static void show_actions(Context& context, bool cancel, bool retry, bool close)
{
    gtk_widget_set_visible(context.cancel_button, cancel);
    gtk_widget_set_visible(context.retry_button, retry);
    gtk_widget_set_visible(context.close_button, close);
}

// How far along a report is at each stage of sending it, as in the Qt frontend.
static double progress_fraction(WebView::ReportSubmission::Stage stage)
{
    switch (stage) {
    case WebView::ReportSubmission::Stage::Preparing:
        return 0.15;
    case WebView::ReportSubmission::Stage::RequestingChallenge:
        return 0.40;
    case WebView::ReportSubmission::Stage::SolvingProof:
        return 0.65;
    case WebView::ReportSubmission::Stage::Sending:
        return 0.85;
    }
    VERIFY_NOT_REACHED();
}

static void send(Context& context)
{
    auto* buffer = gtk_text_view_get_buffer(context.description);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char* text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    auto description = String::from_utf8_with_replacement_character({ text, strlen(text) });
    if (auto error = WebView::WebCompatReport::validate(description); error.has_value()) {
        gtk_widget_add_css_class(context.description_card, "error");
        show_validation(context, *error);
        gtk_widget_grab_focus(GTK_WIDGET(context.description));
        return;
    }

    Optional<ByteBuffer> screenshot;
    if (context.screenshot) {
        screenshot = encode_screenshot(context.screenshot);
        if (!screenshot.has_value()) {
            show_validation(context, "This screenshot could not be included. Remove it or retake it."sv);
            return;
        }
    }

    if (auto error = context.report.send(description, move(screenshot), include_page_dumps(context), include_platform_features(context)); error.has_value())
        show_validation(context, *error);
}

static GtkWidget* create_overlay_button(char const* icon_name, char const* tooltip)
{
    auto* button = gtk_button_new_from_icon_name(icon_name);
    gtk_widget_add_css_class(button, "osd");
    gtk_widget_add_css_class(button, "circular");
    gtk_widget_set_tooltip_text(button, tooltip);
    return button;
}

// The review follows the GNOME HIG for dialogs that act: Cancel at the start of the header bar, the action at its end,
// and no close button.
static AdwNavigationPage* build_review_page(Context& context, WebView::WebCompatReport::Page const& page)
{
    auto* toolbar_view = adw_toolbar_view_new();
    auto* header = adw_header_bar_new();
    adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
    adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);

    auto* cancel_button = gtk_button_new_with_mnemonic("_Cancel");
    g_signal_connect_swapped(cancel_button, "clicked", G_CALLBACK(+[](Context* context) { adw_dialog_close(context->dialog); }), &context);
    adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel_button);

    context.send_button = gtk_button_new_with_mnemonic("_Send");
    gtk_widget_add_css_class(context.send_button, "suggested-action");
    g_signal_connect_swapped(context.send_button, "clicked", G_CALLBACK(+[](Context* context) { send(*context); }), &context);
    adw_header_bar_pack_end(ADW_HEADER_BAR(header), context.send_button);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    auto* preferences = adw_preferences_page_new();

    // The site the report is about.
    auto* site_group = adw_preferences_group_new();
    auto* site_row = adw_action_row_new();
    gtk_widget_add_css_class(site_row, "property");
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(site_row), "Website");
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(site_row), FALSE);
    auto site = WebView::url_for_display(page.url).to_byte_string();
    adw_action_row_set_subtitle(ADW_ACTION_ROW(site_row), site.characters());
    adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(site_row), TRUE);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(site_group), site_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(preferences), ADW_PREFERENCES_GROUP(site_group));

    // What went wrong, with a hint in the field until the user writes.
    auto* description_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(description_group), "What’s Wrong With This Site?");

    context.description = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_wrap_mode(context.description, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(context.description, FALSE);
    gtk_text_view_set_top_margin(context.description, 12);
    gtk_text_view_set_bottom_margin(context.description, 12);
    gtk_text_view_set_left_margin(context.description, 12);
    gtk_text_view_set_right_margin(context.description, 12);
    gtk_widget_add_css_class(GTK_WIDGET(context.description), "inline");
    gtk_accessible_update_property(GTK_ACCESSIBLE(context.description),
        GTK_ACCESSIBLE_PROPERTY_LABEL, "What’s wrong with this site?",
        GTK_ACCESSIBLE_PROPERTY_PLACEHOLDER, "What did you expect to see or do, and what happened instead?", -1);
    auto* description_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(description_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(description_scroller), 120);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(description_scroller), GTK_WIDGET(context.description));

    context.description_placeholder = gtk_label_new("What did you expect to see or do, and what happened instead?");
    gtk_label_set_wrap(GTK_LABEL(context.description_placeholder), TRUE);
    gtk_label_set_xalign(GTK_LABEL(context.description_placeholder), 0);
    gtk_widget_set_valign(context.description_placeholder, GTK_ALIGN_START);
    gtk_widget_set_margin_top(context.description_placeholder, 12);
    gtk_widget_set_margin_start(context.description_placeholder, 12);
    gtk_widget_set_margin_end(context.description_placeholder, 12);
    gtk_widget_set_can_target(context.description_placeholder, FALSE);
    gtk_widget_add_css_class(context.description_placeholder, "dim-label");
    gtk_accessible_update_state(GTK_ACCESSIBLE(context.description_placeholder), GTK_ACCESSIBLE_STATE_HIDDEN, TRUE, -1);

    auto* description_overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(description_overlay), description_scroller);
    gtk_overlay_add_overlay(GTK_OVERLAY(description_overlay), context.description_placeholder);
    context.description_card = adw_bin_new();
    adw_bin_set_child(ADW_BIN(context.description_card), description_overlay);
    gtk_widget_add_css_class(context.description_card, "card");
    gtk_widget_set_overflow(context.description_card, GTK_OVERFLOW_HIDDEN);
    g_signal_connect_swapped(gtk_text_view_get_buffer(context.description), "changed", G_CALLBACK(+[](Context* context) {
        auto empty = gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(context->description)) == 0;
        gtk_widget_set_visible(context->description_placeholder, empty);
        gtk_widget_remove_css_class(context->description_card, "error");
    }),
        &context);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(description_group), context.description_card);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(preferences), ADW_PREFERENCES_GROUP(description_group));

    // The screenshot, of the page as the user saw it, with buttons over it to retake or remove it.
    auto* screenshot_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(screenshot_group), "Screenshot");

    context.thumbnail = GTK_PICTURE(gtk_picture_new());
    gtk_picture_set_content_fit(context.thumbnail, GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(context.thumbnail, TRUE);
    gtk_widget_set_size_request(GTK_WIDGET(context.thumbnail), -1, THUMBNAIL_HEIGHT);
    gtk_accessible_update_property(GTK_ACCESSIBLE(context.thumbnail), GTK_ACCESSIBLE_PROPERTY_LABEL, "Screenshot", -1);

    auto* screenshot_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(screenshot_buttons, GTK_ALIGN_END);
    gtk_widget_set_valign(screenshot_buttons, GTK_ALIGN_START);
    gtk_widget_set_margin_top(screenshot_buttons, 6);
    gtk_widget_set_margin_end(screenshot_buttons, 6);
    auto* retake_button = create_overlay_button("view-refresh-symbolic", "Retake Screenshot");
    g_signal_connect_swapped(retake_button, "clicked", G_CALLBACK(+[](Context* context) { select_screenshot(*context); }), &context);
    auto* remove_button = create_overlay_button("user-trash-symbolic", "Remove Screenshot");
    g_signal_connect_swapped(remove_button, "clicked", G_CALLBACK(+[](Context* context) {
        g_clear_object(&context->screenshot);
        update_screenshot(*context);
    }),
        &context);
    gtk_box_append(GTK_BOX(screenshot_buttons), retake_button);
    gtk_box_append(GTK_BOX(screenshot_buttons), remove_button);

    auto* thumbnail_overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(thumbnail_overlay), GTK_WIDGET(context.thumbnail));
    gtk_overlay_add_overlay(GTK_OVERLAY(thumbnail_overlay), screenshot_buttons);
    context.thumbnail_card = adw_bin_new();
    adw_bin_set_child(ADW_BIN(context.thumbnail_card), thumbnail_overlay);
    gtk_widget_add_css_class(context.thumbnail_card, "card");
    gtk_widget_set_overflow(context.thumbnail_card, GTK_OVERFLOW_HIDDEN);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(screenshot_group), context.thumbnail_card);

    context.take_screenshot_row = adw_button_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(context.take_screenshot_row), "_Take Screenshot");
    adw_preferences_row_set_use_underline(ADW_PREFERENCES_ROW(context.take_screenshot_row), TRUE);
    adw_button_row_set_start_icon_name(ADW_BUTTON_ROW(context.take_screenshot_row), "camera-photo-symbolic");
    g_signal_connect_swapped(context.take_screenshot_row, "activated", G_CALLBACK(+[](Context* context) { select_screenshot(*context); }), &context);
    auto* take_screenshot_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(take_screenshot_list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(take_screenshot_list, "boxed-list");
    gtk_list_box_append(GTK_LIST_BOX(take_screenshot_list), context.take_screenshot_row);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(screenshot_group), take_screenshot_list);
    // NB: The row is shown and hidden with its list, which has nothing else.
    context.take_screenshot_row = take_screenshot_list;
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(preferences), ADW_PREFERENCES_GROUP(screenshot_group));

    // What else the report may include, once the browser has it at hand.
    auto* include_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(include_group), "Include");
    adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(include_group), "The report also sends the address and your browser setup.");
    context.include_page_dumps = ADW_SWITCH_ROW(adw_switch_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(context.include_page_dumps), "Layout and Painting Information");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(context.include_page_dumps), "Helps fix rendering bugs. It can contain text from the page.");
    gtk_widget_set_sensitive(GTK_WIDGET(context.include_page_dumps), FALSE);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(include_group), GTK_WIDGET(context.include_page_dumps));
    context.include_platform_features = ADW_SWITCH_ROW(adw_switch_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(context.include_platform_features), "Graphics and Video Information");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(context.include_platform_features), "Helps fix graphics and video bugs. It names your graphics card, its driver and your media libraries.");
    gtk_widget_set_sensitive(GTK_WIDGET(context.include_platform_features), FALSE);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(include_group), GTK_WIDGET(context.include_platform_features));

    auto* full_report_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(full_report_row), "_Full Report");
    adw_preferences_row_set_use_underline(ADW_PREFERENCES_ROW(full_report_row), TRUE);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(full_report_row), "Everything the report will send");
    adw_action_row_add_suffix(ADW_ACTION_ROW(full_report_row), gtk_image_new_from_icon_name("go-next-symbolic"));
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(full_report_row), TRUE);
    g_signal_connect_swapped(full_report_row, "activated", G_CALLBACK(+[](Context* context) {
        auto text = context->report.diagnostics(include_page_dumps(*context), include_platform_features(*context));
        auto* buffer = gtk_text_view_get_buffer(context->report_text);
        gtk_text_buffer_set_text(buffer, text.characters(), static_cast<int>(text.length()));
        adw_navigation_view_push(context->navigation, context->report_text_page);
    }),
        &context);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(include_group), full_report_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(preferences), ADW_PREFERENCES_GROUP(include_group));

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), preferences);
    return adw_navigation_page_new(toolbar_view, "Report a Website Issue");
}

// The report as it will be sent, with the choices made so far.
static AdwNavigationPage* build_report_text_page(Context& context)
{
    auto* toolbar_view = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), adw_header_bar_new());

    context.report_text = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_editable(context.report_text, FALSE);
    gtk_text_view_set_monospace(context.report_text, TRUE);
    gtk_text_view_set_wrap_mode(context.report_text, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(context.report_text, 12);
    gtk_text_view_set_bottom_margin(context.report_text, 12);
    gtk_text_view_set_left_margin(context.report_text, 12);
    gtk_text_view_set_right_margin(context.report_text, 12);
    auto* scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(context.report_text));
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), scroller);
    return adw_navigation_page_new(toolbar_view, "Full Report");
}

// Sending, then sent or not: the user can stop sending and return to the review until the report is sent.
static AdwNavigationPage* build_status_page(Context& context)
{
    auto* toolbar_view = adw_toolbar_view_new();
    auto* header = adw_header_bar_new();
    adw_header_bar_set_show_title(ADW_HEADER_BAR(header), FALSE);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    context.status = ADW_STATUS_PAGE(adw_status_page_new());
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);

    context.progress = GTK_PROGRESS_BAR(gtk_progress_bar_new());
    gtk_widget_set_size_request(GTK_WIDGET(context.progress), 240, -1);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(context.progress));

    auto* buttons = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
    context.retry_button = gtk_button_new_with_mnemonic("_Try Sending Again");
    gtk_widget_add_css_class(context.retry_button, "pill");
    gtk_widget_add_css_class(context.retry_button, "suggested-action");
    g_signal_connect_swapped(context.retry_button, "clicked", G_CALLBACK(+[](Context* context) {
        gtk_widget_set_visible(GTK_WIDGET(context->progress), TRUE);
        context->report.retry();
    }),
        &context);
    context.cancel_button = gtk_button_new_with_mnemonic("_Cancel");
    gtk_widget_add_css_class(context.cancel_button, "pill");
    g_signal_connect_swapped(context.cancel_button, "clicked", G_CALLBACK(+[](Context* context) {
        if (context->report.is_sending())
            context->report.cancel_sending();
        adw_navigation_view_pop(context->navigation);
    }),
        &context);
    context.close_button = gtk_button_new_with_mnemonic("_Close");
    gtk_widget_add_css_class(context.close_button, "pill");
    gtk_widget_add_css_class(context.close_button, "suggested-action");
    g_signal_connect_swapped(context.close_button, "clicked", G_CALLBACK(+[](Context* context) {
        adw_dialog_close(context->dialog);
    }),
        &context);
    gtk_box_append(GTK_BOX(buttons), context.retry_button);
    gtk_box_append(GTK_BOX(buttons), context.close_button);
    gtk_box_append(GTK_BOX(buttons), context.cancel_button);
    gtk_box_append(GTK_BOX(box), buttons);

    adw_status_page_set_child(context.status, box);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), GTK_WIDGET(context.status));
    auto* page = adw_navigation_page_new(toolbar_view, "Report a Website Issue");
    // NB: Going back while sending is what the Cancel button is for.
    adw_navigation_page_set_can_pop(page, FALSE);
    return page;
}

static void connect_report(Context& context)
{
    context.report.on_progress = [&context](WebView::ReportSubmission::Stage stage) {
        auto is_sending = stage == WebView::ReportSubmission::Stage::Sending;
        show_status(context, "Sending Report", is_sending ? "Sending report…" : "Preparing report…", nullptr);
        gtk_progress_bar_set_fraction(context.progress, progress_fraction(stage));
        gtk_widget_set_visible(GTK_WIDGET(context.progress), TRUE);
        show_actions(context, true, false, false);
    };
    context.report.on_retry = [&context](String const& reason, u32 retry_number, u32 maximum_retries, u32 delay_seconds) {
        auto message = ByteString::formatted("{} Trying again in {} seconds ({} of {})…", reason, delay_seconds, retry_number, maximum_retries);
        adw_status_page_set_description(context.status, message.characters());
    };
    context.report.on_sent = [&context] {
        gtk_widget_set_visible(GTK_WIDGET(context.progress), FALSE);
        show_status(context, "Report Sent", "Thanks for helping make the web work in " BROWSER_NAME ".", "emblem-ok-symbolic");
        show_actions(context, false, false, true);
        gtk_widget_set_visible(context.send_button, FALSE);
    };
    context.report.on_failed = [&context](WebView::ReportSubmission::Failure, String const& reason) {
        gtk_widget_set_visible(GTK_WIDGET(context.progress), FALSE);
        show_status(context, "Couldn’t Send Report", reason.to_byte_string().characters(), "dialog-error-symbolic");
        show_actions(context, true, true, false);
    };
}

void present(BrowserWindow& window, Tab& tab)
{
    auto& view = tab.view();
    auto page = view.describe_page();
    auto* context = new Context(page);
    context->view = view.make_weak_ptr<RemoteView>();
    context->tab = tab.make_weak_ptr();

    // NB: The page is described and dumped right away, so the report tells of the page as it was when the user asked.
    view.request_page_dumps()
        ->when_resolved([weak_context = context->make_weak_ptr()](String& page_dumps) {
            if (auto* context = weak_context.ptr()) {
                context->report.set_page_dumps(move(page_dumps));
                gtk_widget_set_sensitive(GTK_WIDGET(context->include_page_dumps), TRUE);
            }
        })
        .when_rejected([](Error const& error) {
            warnln("Could not dump the page for a web compatibility report: {}", error);
        });
    HubConnection::the().fetch_platform_features_description([weak_context = context->make_weak_ptr()](ByteString description) {
        if (auto* context = weak_context.ptr()) {
            context->report.set_platform_features(String::from_utf8_with_replacement_character(description));
            gtk_widget_set_sensitive(GTK_WIDGET(context->include_platform_features), TRUE);
        }
    });

    // NB: The report keeps its dialog, which closes while the user picks another screenshot.
    context->dialog = ADW_DIALOG(g_object_ref_sink(adw_dialog_new()));
    adw_dialog_set_content_width(context->dialog, 480);
    adw_dialog_set_content_height(context->dialog, 640);
    adw_dialog_set_title(context->dialog, "Report a Website Issue");

    context->navigation = ADW_NAVIGATION_VIEW(adw_navigation_view_new());
    adw_navigation_view_add(context->navigation, build_review_page(*context, page));
    context->report_text_page = build_report_text_page(*context);
    context->status_page = build_status_page(*context);
    // NB: The pages that the review pushes are kept, as the navigation view lets go of a page once it is popped.
    g_object_ref_sink(context->report_text_page);
    g_object_ref_sink(context->status_page);
    context->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(context->toasts, GTK_WIDGET(context->navigation));
    adw_dialog_set_child(context->dialog, GTK_WIDGET(context->toasts));
    adw_dialog_set_focus(context->dialog, GTK_WIDGET(context->description));

    connect_report(*context);
    update_screenshot(*context);

    g_signal_connect_swapped(context->dialog, "closed", G_CALLBACK(+[](Context* context) {
        if (context->is_selecting_screenshot)
            return;
        // NB: The dialog is still emitting its signal, so the report goes once that is done.
        g_idle_add_once(+[](gpointer context) { discard(static_cast<Context*>(context)); }, context);
    }),
        context);
    // NB: The dialog shows over the tab's window once the screenshot is picked, which is this window unless the tab
    //     moved meanwhile.
    (void)window;
    select_screenshot(*context);
}

}
