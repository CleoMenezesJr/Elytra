/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Math.h>
#include <LibCore/File.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/MprisPlayer.h>

#include <unistd.h>

namespace Ladybird {

static constexpr auto OBJECT_PATH = "/org/mpris/MediaPlayer2";
static constexpr auto ROOT_INTERFACE = "org.mpris.MediaPlayer2"sv;
static constexpr i64 MICROSECONDS_PER_SECOND = 1'000'000;

static constexpr auto INTROSPECTION = R"(
<node>
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="HasTrackList" type="b" access="read"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Play"/>
    <method name="Seek"><arg direction="in" name="Offset" type="x"/></method>
    <method name="SetPosition"><arg direction="in" name="TrackId" type="o"/><arg direction="in" name="Position" type="x"/></method>
    <method name="OpenUri"><arg direction="in" name="Uri" type="s"/></method>
    <signal name="Seeked"><arg name="Position" type="x"/></signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="read"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="read"/>
    <property name="Position" type="x" access="read"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
</node>
)";

static constexpr Array PLAYER_PROPERTIES = {
    "PlaybackStatus"sv, "Rate"sv, "Metadata"sv, "CanGoNext"sv, "CanGoPrevious"sv, "CanPlay"sv, "CanPause"sv, "CanSeek"sv
};

OwnPtr<MprisPlayer> MprisPlayer::create()
{
    GError* error = nullptr;
    auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        warnln("Unable to show media sessions in the desktop's media controls: {}", error ? error->message : "no session bus");
        g_clear_error(&error);
        return {};
    }
    return make<MprisPlayer>(bus);
}

MprisPlayer::MprisPlayer(GDBusConnection* bus)
    : m_bus(bus)
{
}

MprisPlayer::~MprisPlayer()
{
    unpublish();
    if (!m_artwork_path.is_empty())
        unlink(m_artwork_path.characters());
    g_object_unref(m_bus);
}

void MprisPlayer::update(Optional<WebView::NowPlayingState> const& state)
{
    m_state = state;
    if (!state.has_value()) {
        unpublish();
        return;
    }
    if (state->title != m_track_title) {
        m_track_title = state->title;
        ++m_track_number;
    }
    update_artwork(state->artwork);
    publish();
    emit_player_properties_changed();
}

// The desktop reads the artwork from a file, which goes once another artwork replaces it.
void MprisPlayer::update_artwork(RefPtr<Gfx::Bitmap const> const& artwork)
{
    if (WebView::same_artwork(artwork, m_artwork))
        return;
    m_artwork = artwork;
    if (!m_artwork_path.is_empty()) {
        unlink(m_artwork_path.characters());
        m_artwork_path = {};
    }
    if (!artwork)
        return;
    auto png = Gfx::PNGWriter::encode(*artwork);
    if (png.is_error())
        return;
    auto unique_name = ByteString { g_dbus_connection_get_unique_name(m_bus) }.replace(":"sv, ""sv, ReplaceMode::All);
    auto path = ByteString::formatted("{}/mpris-artwork-{}-{}.png", g_get_user_cache_dir(), unique_name, ++m_artwork_number);
    if (!g_file_set_contents(path.characters(), reinterpret_cast<char const*>(png.value().data()), png.value().size(), nullptr))
        return;
    m_artwork_path = move(path);
}

void MprisPlayer::publish()
{
    if (m_name_owner)
        return;

    static GDBusNodeInfo* node_info = g_dbus_node_info_new_for_xml(INTROSPECTION, nullptr);
    static GDBusInterfaceVTable const vtable {
        .method_call = handle_method_call,
        .get_property = handle_get_property,
        .set_property = nullptr,
        .padding = {},
    };
    m_root_registration = g_dbus_connection_register_object(m_bus, OBJECT_PATH, g_dbus_node_info_lookup_interface(node_info, "org.mpris.MediaPlayer2"), &vtable, this, nullptr, nullptr);
    m_player_registration = g_dbus_connection_register_object(m_bus, OBJECT_PATH, g_dbus_node_info_lookup_interface(node_info, "org.mpris.MediaPlayer2.Player"), &vtable, this, nullptr, nullptr);

    // NB: Each instance of the browser is a player of its own, as the specification names them. Its process id does not
    //     tell instances apart inside the sandbox, where each one has its own, so the instance goes by its connection's
    //     unique name on the bus, as in ":1.42", which becomes "instance1_42".
    auto unique_name = StringView { g_dbus_connection_get_unique_name(m_bus), strlen(g_dbus_connection_get_unique_name(m_bus)) };
    auto instance = unique_name.substring_view(unique_name.starts_with(':') ? 1 : 0).replace("."sv, "_"sv, ReplaceMode::All);
    auto name = ByteString::formatted("org.mpris.MediaPlayer2.Elytra.instance{}", instance);
    m_name_owner = g_bus_own_name_on_connection(m_bus, name.characters(), G_BUS_NAME_OWNER_FLAGS_NONE, nullptr, nullptr, nullptr, nullptr);
}

void MprisPlayer::unpublish()
{
    if (m_name_owner) {
        g_bus_unown_name(m_name_owner);
        m_name_owner = 0;
    }
    if (m_player_registration) {
        g_dbus_connection_unregister_object(m_bus, m_player_registration);
        m_player_registration = 0;
    }
    if (m_root_registration) {
        g_dbus_connection_unregister_object(m_bus, m_root_registration);
        m_root_registration = 0;
    }
}

void MprisPlayer::emit_player_properties_changed()
{
    if (!m_name_owner)
        return;
    GVariantBuilder changed;
    g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
    for (auto name : PLAYER_PROPERTIES) {
        auto name_string = ByteString { name };
        g_variant_builder_add(&changed, "{sv}", name_string.characters(), player_property(name));
    }
    g_dbus_connection_emit_signal(m_bus, nullptr, OBJECT_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
        g_variant_new("(sa{sv}as)", "org.mpris.MediaPlayer2.Player", &changed, nullptr), nullptr);
}

WebView::NowPlayingInfo MprisPlayer::info() const
{
    return WebView::now_playing_info_for(m_state, MonotonicTime::now());
}

static i64 to_microseconds(double seconds)
{
    if (!isfinite(seconds) || seconds <= 0)
        return 0;
    return static_cast<i64>(seconds * MICROSECONDS_PER_SECOND);
}

GVariant* MprisPlayer::metadata() const
{
    auto info = this->info();
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    auto track_id = ByteString::formatted("/io/github/cleomenezesjr/Elytra/Track/{}", m_track_number);
    g_variant_builder_add(&builder, "{sv}", "mpris:trackid", g_variant_new_object_path(track_id.characters()));
    if (info.duration.has_value() && isfinite(*info.duration))
        g_variant_builder_add(&builder, "{sv}", "mpris:length", g_variant_new_int64(to_microseconds(*info.duration)));
    auto title = info.title.to_byte_string();
    g_variant_builder_add(&builder, "{sv}", "xesam:title", g_variant_new_string(title.characters()));
    if (!info.artist.is_empty()) {
        auto artist = info.artist.to_byte_string();
        char const* artists[] = { artist.characters(), nullptr };
        g_variant_builder_add(&builder, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
    }
    if (!info.album.is_empty()) {
        auto album = info.album.to_byte_string();
        g_variant_builder_add(&builder, "{sv}", "xesam:album", g_variant_new_string(album.characters()));
    }
    if (!m_artwork_path.is_empty()) {
        g_autofree char* uri = g_filename_to_uri(m_artwork_path.characters(), nullptr, nullptr);
        if (uri)
            g_variant_builder_add(&builder, "{sv}", "mpris:artUrl", g_variant_new_string(uri));
    }
    return g_variant_builder_end(&builder);
}

GVariant* MprisPlayer::player_property(StringView name) const
{
    auto info = this->info();
    if (name == "PlaybackStatus"sv) {
        switch (info.playback_status) {
        case WebView::NowPlayingPlaybackStatus::Playing:
            return g_variant_new_string("Playing");
        case WebView::NowPlayingPlaybackStatus::Paused:
            return g_variant_new_string("Paused");
        case WebView::NowPlayingPlaybackStatus::Stopped:
            return g_variant_new_string("Stopped");
        }
        VERIFY_NOT_REACHED();
    }
    if (name == "Rate"sv)
        return g_variant_new_double(info.playback_rate.has_value() && *info.playback_rate > 0 ? *info.playback_rate : 1.0);
    if (name == "Metadata"sv)
        return metadata();
    if (name == "Volume"sv)
        return g_variant_new_double(1.0);
    if (name == "Position"sv)
        return g_variant_new_int64(to_microseconds(info.elapsed_time.value_or(0)));
    if (name == "MinimumRate"sv || name == "MaximumRate"sv)
        return g_variant_new_double(1.0);
    if (name == "CanGoNext"sv)
        return g_variant_new_boolean(info.commands.next_track);
    if (name == "CanGoPrevious"sv)
        return g_variant_new_boolean(info.commands.previous_track);
    if (name == "CanPlay"sv)
        return g_variant_new_boolean(info.commands.play || info.commands.toggle_play_pause);
    if (name == "CanPause"sv)
        return g_variant_new_boolean(info.commands.pause || info.commands.toggle_play_pause);
    if (name == "CanSeek"sv)
        return g_variant_new_boolean(info.commands.change_playback_position);
    if (name == "CanControl"sv)
        return g_variant_new_boolean(TRUE);
    return nullptr;
}

GVariant* MprisPlayer::handle_get_property(GDBusConnection*, char const*, char const*, char const* interface_name, char const* property_name, GError** error, gpointer user_data)
{
    auto& player = *static_cast<MprisPlayer*>(user_data);
    auto interface = StringView { interface_name, strlen(interface_name) };
    auto name = StringView { property_name, strlen(property_name) };
    if (interface == ROOT_INTERFACE) {
        if (name == "CanQuit"sv || name == "HasTrackList"sv)
            return g_variant_new_boolean(FALSE);
        if (name == "CanRaise"sv)
            return g_variant_new_boolean(TRUE);
        if (name == "Identity"sv)
            return g_variant_new_string("Elytra");
        if (name == "DesktopEntry"sv)
            return g_variant_new_string(ELYTRA_APPLICATION_ID);
        if (name == "SupportedUriSchemes"sv || name == "SupportedMimeTypes"sv)
            return g_variant_new_strv(nullptr, 0);
    } else if (auto* value = player.player_property(name)) {
        return value;
    }
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "No property %s", property_name);
    return nullptr;
}

void MprisPlayer::perform(Web::Bindings::MediaSessionAction action, Optional<double> seek_time)
{
    if (!m_state.has_value() || !on_action)
        return;
    if (seek_time.has_value() && !isfinite(*seek_time))
        return;
    on_action(action, {}, seek_time, {});
}

void MprisPlayer::handle_method_call(GDBusConnection*, char const*, char const*, char const* interface_name, char const* method_name, GVariant* parameters, GDBusMethodInvocation* invocation, gpointer user_data)
{
    using Web::Bindings::MediaSessionAction;
    auto& player = *static_cast<MprisPlayer*>(user_data);
    auto interface = StringView { interface_name, strlen(interface_name) };
    auto method = StringView { method_name, strlen(method_name) };
    auto info = player.info();

    if (interface == ROOT_INTERFACE) {
        // NB: The desktop raises the player to show what plays, which the browser does by showing its window.
        if (method == "Raise"sv) {
            if (auto* window = Application::the().active_window())
                gtk_window_present(window->gtk_window());
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
    }

    auto playing = info.playback_status == WebView::NowPlayingPlaybackStatus::Playing;
    if (method == "Play"sv) {
        player.perform(MediaSessionAction::Play);
    } else if (method == "Pause"sv) {
        player.perform(MediaSessionAction::Pause);
    } else if (method == "PlayPause"sv) {
        player.perform(playing ? MediaSessionAction::Pause : MediaSessionAction::Play);
    } else if (method == "Stop"sv) {
        player.perform(info.commands.stop ? MediaSessionAction::Stop : MediaSessionAction::Pause);
    } else if (method == "Next"sv) {
        if (info.commands.next_track)
            player.perform(MediaSessionAction::Nexttrack);
    } else if (method == "Previous"sv) {
        if (info.commands.previous_track)
            player.perform(MediaSessionAction::Previoustrack);
    } else if (method == "Seek"sv) {
        gint64 offset = 0;
        g_variant_get(parameters, "(x)", &offset);
        if (info.commands.change_playback_position) {
            auto position = info.elapsed_time.value_or(0) + static_cast<double>(offset) / MICROSECONDS_PER_SECOND;
            if (info.duration.has_value() && isfinite(*info.duration))
                position = min(position, *info.duration);
            player.perform(MediaSessionAction::Seekto, max(position, 0.0));
        }
    } else if (method == "SetPosition"sv) {
        char const* track_id = nullptr;
        gint64 position = 0;
        g_variant_get(parameters, "(&ox)", &track_id, &position);
        // NB: A position for another track than the current one is ignored, as the specification asks.
        auto current = ByteString::formatted("/io/github/cleomenezesjr/Elytra/Track/{}", player.m_track_number);
        if (info.commands.change_playback_position && current == track_id && position >= 0)
            player.perform(MediaSessionAction::Seekto, static_cast<double>(position) / MICROSECONDS_PER_SECOND);
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

}
