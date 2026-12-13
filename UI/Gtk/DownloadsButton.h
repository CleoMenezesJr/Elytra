/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Noncopyable.h>
#include <AK/kmalloc.h>
#include <LibWebView/Forward.h>
#include <UI/Qt/RemoteDownloads.h>

#include <gtk/gtk.h>

namespace Ladybird {

// The downloads of a window's session, in the header bar, as GNOME Web shows them: a button that appears with the
// first download and fills as the downloads arrive, and a popover with each download and its progress.
class DownloadsButton final : public RemoteDownloadsObserver {
    AK_MAKE_NONCOPYABLE(DownloadsButton);
    AK_MAKE_NONMOVABLE(DownloadsButton);
    AK_ALLOC_WITH_KMALLOC;

public:
    // Called when a download of the button's session finishes.
    Function<void(RemoteDownloads::Download const&)> on_download_finished;

    explicit DownloadsButton(WebView::IsPrivate);
    virtual ~DownloadsButton() override;

    GtkWidget* widget() const { return m_revealer; }
    void show_popover();

    // A download of the session that starts while the window is open, for the window to tell of.
    Function<void(RemoteDownloads::Download const&)> on_download_started;

private:
    virtual void download_added(RemoteDownloads::Download const&) override;
    virtual void download_updated(RemoteDownloads::Download const&) override;
    virtual void download_removed(u64, WebView::IsPrivate) override;

    void rebuild_list();
    void update_row(RemoteDownloads::Download const&);
    void update_button();
    void call_for_attention();

    WebView::IsPrivate m_is_private;
    GtkWidget* m_revealer { nullptr };
    GtkWidget* m_button { nullptr };
    GtkWidget* m_icon { nullptr };
    GdkPaintable* m_paintable { nullptr };
    GtkWidget* m_list { nullptr };
    GtkWidget* m_clear_button { nullptr };
    guint m_attention_timeout_id { 0 };
    bool m_is_listing_existing_downloads { false };
    HashMap<u64, GtkWidget*> m_rows;
};

}
