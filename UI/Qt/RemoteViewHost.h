/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/URL.h>
#include <LibWebView/ExternalURLHandler.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Settings.h>

namespace Ladybird {

class BookmarkStore;
class SessionStore;

// What a RemoteView needs of the application, whichever toolkit the UI is made with. It names no toolkit, so that
// every frontend can share the view's logic.
class RemoteViewHost {
public:
    static RemoteViewHost& the();

    virtual ~RemoteViewHost();

    virtual BookmarkStore& bookmark_store_for_views() = 0;
    virtual WebView::HistoryStore& history_store_for_views() = 0;
    virtual SessionStore& session_store_for_views(WebView::IsPrivate) = 0;
    virtual WebView::FaviconStore& favicon_store_for_views(WebView::IsPrivate) = 0;
    virtual WebView::Settings& settings_for_views() = 0;

    virtual void copy_text_to_clipboard_for_view(String) = 0;
    virtual void show_error_dialog_for_view(StringView error_message) = 0;
    virtual void resolve_external_url_handler_for_view(URL::URL const&, WebView::ExternalURLHandlerCallback) = 0;

protected:
    RemoteViewHost();
};

}
