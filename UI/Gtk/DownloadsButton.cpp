/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/FileDownloader.h>
#include <UI/Gtk/DownloadsButton.h>
#include <UI/Qt/DownloadPresentation.h>

extern "C" {
#include <UI/Gtk/Epiphany/ephy-downloads-paintable.h>
}

#include <adwaita.h>

namespace Ladybird {

using DownloadStatus = WebView::FileDownloader::DownloadStatus;

// NB: As long as GNOME Web lights its downloads button when a download starts.
static constexpr unsigned attention_timeout_ms = 2000;

struct RowWidgets {
    GtkWidget* icon { nullptr };
    GtkWidget* name { nullptr };
    GtkWidget* progress { nullptr };
    GtkWidget* status { nullptr };
    GtkWidget* action { nullptr };
};

static RowWidgets& row_widgets(GtkWidget* row)
{
    return *static_cast<RowWidgets*>(g_object_get_data(G_OBJECT(row), "download-widgets"));
}

static u64 row_download_id(GtkWidget* row)
{
    return static_cast<u64>(reinterpret_cast<uintptr_t>(g_object_get_data(G_OBJECT(row), "download-id")));
}

DownloadsButton::DownloadsButton(WebView::IsPrivate is_private)
    : m_is_private(is_private)
{
    m_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(m_list), GTK_SELECTION_NONE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(m_list), TRUE);
    gtk_widget_add_css_class(m_list, "background");
    // NB: A finished download opens when its row is activated, as in GNOME Web.
    g_signal_connect(m_list, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer) {
        auto id = row_download_id(GTK_WIDGET(row));
        auto download = RemoteDownloads::the().download(id);
        if (download.has_value() && download->status == DownloadStatus::Completed)
            RemoteDownloads::the().open(id);
    }),
        nullptr);

    auto* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled), 330);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), m_list);

    m_clear_button = gtk_button_new_with_mnemonic("_Clear All");
    gtk_widget_set_halign(m_clear_button, GTK_ALIGN_END);
    gtk_widget_set_margin_start(m_clear_button, 6);
    gtk_widget_set_margin_end(m_clear_button, 6);
    gtk_widget_set_margin_top(m_clear_button, 6);
    gtk_widget_set_margin_bottom(m_clear_button, 6);

    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), scrolled);
    gtk_box_append(GTK_BOX(box), m_clear_button);

    auto* popover = gtk_popover_new();
    gtk_widget_add_css_class(popover, "menu");
    gtk_popover_set_child(GTK_POPOVER(popover), box);
    g_signal_connect(m_clear_button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        auto* self = static_cast<DownloadsButton*>(data);
        gtk_popover_popdown(GTK_POPOVER(gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->m_button))));
        RemoteDownloads::the().prune_inactive_downloads(self->m_is_private);
    }),
        this);

    m_icon = gtk_image_new();
    gtk_widget_set_valign(m_icon, GTK_ALIGN_CENTER);
    m_paintable = ephy_downloads_paintable_new(m_icon);
    gtk_image_set_from_paintable(GTK_IMAGE(m_icon), m_paintable);

    m_button = gtk_menu_button_new();
    gtk_menu_button_set_child(GTK_MENU_BUTTON(m_button), m_icon);
    gtk_widget_set_tooltip_text(m_button, "Downloads");
    gtk_widget_add_css_class(m_button, "image-button");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(m_button), popover);

    m_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(m_revealer), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_child(GTK_REVEALER(m_revealer), m_button);
    g_object_ref_sink(m_revealer);

    rebuild_list();
}

DownloadsButton::~DownloadsButton()
{
    if (m_attention_timeout_id)
        g_source_remove(m_attention_timeout_id);
    g_clear_object(&m_paintable);
    g_object_unref(m_revealer);
}

void DownloadsButton::rebuild_list()
{
    while (auto* row = gtk_widget_get_first_child(m_list))
        gtk_list_box_remove(GTK_LIST_BOX(m_list), row);
    m_rows.clear();

    // NB: The newest download comes first.
    m_is_listing_existing_downloads = true;
    for (auto const& download : RemoteDownloads::the().downloads_of_session(m_is_private))
        download_added(download);
    m_is_listing_existing_downloads = false;
    update_button();
}

void DownloadsButton::download_added(RemoteDownloads::Download const& download)
{
    if (download.is_private != m_is_private || m_rows.contains(download.id))
        return;

    auto* grid = gtk_grid_new();
    auto* widgets = new RowWidgets;

    widgets->icon = gtk_image_new();
    gtk_widget_set_margin_end(widgets->icon, 4);
    gboolean uncertain = FALSE;
    auto name = ByteString { download.destination.basename() };
    auto* content_type = g_content_type_guess(name.characters(), nullptr, 0, &uncertain);
    auto* icon = g_content_type_get_symbolic_icon(content_type);
    gtk_image_set_from_gicon(GTK_IMAGE(widgets->icon), icon);
    g_object_unref(icon);
    g_free(content_type);
    gtk_grid_attach(GTK_GRID(grid), widgets->icon, 0, 0, 1, 1);

    widgets->name = gtk_label_new(name.characters());
    gtk_widget_set_hexpand(widgets->name, TRUE);
    gtk_label_set_xalign(GTK_LABEL(widgets->name), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(widgets->name), 30);
    gtk_label_set_ellipsize(GTK_LABEL(widgets->name), PANGO_ELLIPSIZE_END);
    gtk_grid_attach(GTK_GRID(grid), widgets->name, 1, 0, 1, 1);

    widgets->progress = gtk_progress_bar_new();
    gtk_widget_set_margin_top(widgets->progress, 6);
    gtk_widget_set_margin_bottom(widgets->progress, 6);
    gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(widgets->progress), 0.05);
    gtk_grid_attach(GTK_GRID(grid), widgets->progress, 0, 1, 2, 1);

    widgets->status = gtk_label_new(nullptr);
    gtk_label_set_xalign(GTK_LABEL(widgets->status), 0);
    gtk_widget_set_size_request(widgets->status, 260, -1);
    gtk_label_set_max_width_chars(GTK_LABEL(widgets->status), 30);
    gtk_label_set_ellipsize(GTK_LABEL(widgets->status), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(widgets->status, "numeric");
    gtk_grid_attach(GTK_GRID(grid), widgets->status, 0, 2, 2, 1);

    widgets->action = gtk_button_new();
    gtk_widget_set_valign(widgets->action, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(widgets->action, 10);
    gtk_widget_add_css_class(widgets->action, "circular");
    gtk_grid_attach(GTK_GRID(grid), widgets->action, 3, 0, 1, 3);

    auto* row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), grid);
    g_object_set_data_full(G_OBJECT(row), "download-widgets", widgets, [](gpointer data) { delete static_cast<RowWidgets*>(data); });
    g_object_set_data(G_OBJECT(row), "download-id", reinterpret_cast<gpointer>(static_cast<uintptr_t>(download.id)));
    // NB: The one button of the row cancels a download that runs, and shows where a finished one went, as in GNOME Web.
    //     A download that failed or was canceled is tried again where the Hub can, and otherwise leaves the list, as a
    //     failed one does in GNOME Web.
    g_signal_connect(widgets->action, "clicked", G_CALLBACK(+[](GtkButton*, gpointer row) {
        auto id = row_download_id(GTK_WIDGET(row));
        auto download = RemoteDownloads::the().download(id);
        if (!download.has_value())
            return;
        switch (download->status) {
        case DownloadStatus::InProgress:
        case DownloadStatus::Paused:
            RemoteDownloads::the().cancel_download(id);
            break;
        case DownloadStatus::Completed:
            RemoteDownloads::the().show_in_folder(id);
            break;
        case DownloadStatus::Canceled:
        case DownloadStatus::Failed:
            if (download->can_retry)
                RemoteDownloads::the().retry_download(id);
            else
                RemoteDownloads::the().remove_inactive_download(id);
            break;
        }
    }),
        row);

    gtk_list_box_prepend(GTK_LIST_BOX(m_list), row);
    m_rows.set(download.id, row);
    update_row(download);

    if (download.status == DownloadStatus::InProgress && !m_is_listing_existing_downloads) {
        call_for_attention();
        if (on_download_started)
            on_download_started(download);
    }
    update_button();
}

void DownloadsButton::download_updated(RemoteDownloads::Download const& download)
{
    if (download.is_private != m_is_private)
        return;
    auto row = m_rows.get(download.id);
    if (!row.has_value()) {
        download_added(download);
        return;
    }
    auto was_active = gtk_widget_get_sensitive(row_widgets(*row).progress);
    update_row(download);
    if (was_active && download.status == DownloadStatus::Completed) {
        ephy_downloads_paintable_animate_done(EPHY_DOWNLOADS_PAINTABLE(m_paintable));
        if (on_download_finished)
            on_download_finished(download);
    }
    update_button();
}

void DownloadsButton::download_removed(u64 id, WebView::IsPrivate is_private)
{
    if (is_private != m_is_private)
        return;
    if (auto row = m_rows.take(id); row.has_value())
        gtk_list_box_remove(GTK_LIST_BOX(m_list), *row);
    update_button();
}

void DownloadsButton::update_row(RemoteDownloads::Download const& download)
{
    auto row = m_rows.get(download.id);
    if (!row.has_value())
        return;
    auto& widgets = row_widgets(*row);

    auto is_active = WebView::FileDownloader::status_is_active(download.status);
    gtk_widget_set_sensitive(widgets.progress, is_active);
    gtk_widget_set_visible(widgets.progress, is_active);
    if (auto progress = download.progress(); progress.has_value())
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(widgets.progress), *progress);
    else if (is_active)
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(widgets.progress));

    auto status = download.status == DownloadStatus::Completed ? "Finished"_string : download_status_text(download);
    gtk_label_set_text(GTK_LABEL(widgets.status), status.to_byte_string().characters());
    gtk_widget_set_tooltip_text(widgets.status, status.to_byte_string().characters());

    char const* icon_name = "window-close-symbolic";
    char const* tooltip = "Cancel";
    switch (download.status) {
    case DownloadStatus::InProgress:
    case DownloadStatus::Paused:
        break;
    case DownloadStatus::Completed:
        icon_name = "folder-open-symbolic";
        tooltip = "Show in Folder";
        break;
    case DownloadStatus::Canceled:
    case DownloadStatus::Failed:
        icon_name = download.can_retry ? "view-refresh-symbolic" : "list-remove-symbolic";
        tooltip = download.can_retry ? "Retry" : "Remove";
        break;
    }
    gtk_button_set_icon_name(GTK_BUTTON(widgets.action), icon_name);
    gtk_widget_set_tooltip_text(widgets.action, tooltip);
    gtk_widget_set_sensitive(widgets.action, TRUE);
}

void DownloadsButton::update_button()
{
    auto downloads = RemoteDownloads::the().downloads_of_session(m_is_private);
    auto state = downloads_button_state(downloads);
    gtk_revealer_set_reveal_child(GTK_REVEALER(m_revealer), state.has_downloads);
    g_object_set(m_paintable, "progress", state.active_download_progress.value_or(state.active_download_count ? 0.0 : 1.0), nullptr);
    if (!state.tooltip.is_empty())
        gtk_widget_set_tooltip_text(m_button, state.tooltip.to_byte_string().characters());
    gtk_widget_set_sensitive(m_clear_button, state.active_download_count == 0 && state.paused_download_count == 0);
}

void DownloadsButton::show_popover()
{
    gtk_revealer_set_reveal_child(GTK_REVEALER(m_revealer), TRUE);
    gtk_menu_button_popup(GTK_MENU_BUTTON(m_button));
}

void DownloadsButton::call_for_attention()
{
    if (m_attention_timeout_id)
        g_source_remove(m_attention_timeout_id);
    gtk_widget_add_css_class(m_icon, "accent");
    m_attention_timeout_id = g_timeout_add_once(attention_timeout_ms, [](gpointer data) {
        auto* self = static_cast<DownloadsButton*>(data);
        gtk_widget_remove_css_class(self->m_icon, "accent");
        self->m_attention_timeout_id = 0;
    },
        this);
}

}
