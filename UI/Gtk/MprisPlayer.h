/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/OwnPtr.h>
#include <LibWebView/MediaSessionCoordinator.h>
#include <LibWebView/NowPlayingInfo.h>

#include <gio/gio.h>

namespace Ladybird {

// The media session that the browser shows the system, as a player of the MPRIS specification, which the desktop's
// media controls show and control, as GNOME Web's are. The player is on the session bus only while a page plays or
// paused something, so that the desktop shows no player otherwise.
// https://specifications.freedesktop.org/mpris-spec/latest/
class MprisPlayer final : public WebView::MediaSessionPlatformBackend {
public:
    static OwnPtr<MprisPlayer> create();
    virtual ~MprisPlayer() override;

    virtual void update(Optional<WebView::NowPlayingState> const&) override;

    MprisPlayer(GDBusConnection*);

private:
    static void handle_method_call(GDBusConnection*, char const* sender, char const* object_path, char const* interface_name, char const* method_name, GVariant* parameters, GDBusMethodInvocation*, gpointer);
    static GVariant* handle_get_property(GDBusConnection*, char const* sender, char const* object_path, char const* interface_name, char const* property_name, GError**, gpointer);

    void publish();
    void unpublish();
    void emit_player_properties_changed();
    void update_artwork(RefPtr<Gfx::Bitmap const> const&);

    WebView::NowPlayingInfo info() const;
    GVariant* player_property(StringView name) const;
    GVariant* metadata() const;
    void perform(Web::Bindings::MediaSessionAction, Optional<double> seek_time = {});

    GDBusConnection* m_bus { nullptr };
    guint m_root_registration { 0 };
    guint m_player_registration { 0 };
    guint m_name_owner { 0 };

    Optional<WebView::NowPlayingState> m_state;
    // Each title is a track of its own to the desktop, which names it with this.
    u64 m_track_number { 0 };
    String m_track_title;
    RefPtr<Gfx::Bitmap const> m_artwork;
    u64 m_artwork_number { 0 };
    ByteString m_artwork_path;
};

}
