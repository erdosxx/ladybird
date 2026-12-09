/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Time.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibWebView/DBusEventLoopConnection.h>
#include <LibWebView/MediaSessionPlatformBackendMPRIS.h>
#include <math.h>
#include <unistd.h>

#include <dbus/dbus.h>

namespace WebView {

static constexpr auto object_path = "/org/mpris/MediaPlayer2";
static constexpr auto root_interface = "org.mpris.MediaPlayer2"sv;
static constexpr auto player_interface = "org.mpris.MediaPlayer2.Player"sv;
static constexpr auto properties_interface = "org.freedesktop.DBus.Properties"sv;
static constexpr auto introspectable_interface = "org.freedesktop.DBus.Introspectable"sv;
static constexpr auto no_track_id = "/org/mpris/MediaPlayer2/TrackList/NoTrack";

// A seek is announced when the position differs by more than this from where playback would have taken it.
static constexpr double seek_announcement_threshold_seconds = 1.0;

static constexpr auto introspection_xml = R"(<!DOCTYPE node PUBLIC "-//freedesktop//DTD D-BUS Object Introspection 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd">
<node>
  <interface name="org.freedesktop.DBus.Introspectable">
    <method name="Introspect"><arg name="xml_data" type="s" direction="out"/></method>
  </interface>
  <interface name="org.freedesktop.DBus.Properties">
    <method name="Get">
      <arg name="interface_name" type="s" direction="in"/>
      <arg name="property_name" type="s" direction="in"/>
      <arg name="value" type="v" direction="out"/>
    </method>
    <method name="GetAll">
      <arg name="interface_name" type="s" direction="in"/>
      <arg name="properties" type="a{sv}" direction="out"/>
    </method>
    <method name="Set">
      <arg name="interface_name" type="s" direction="in"/>
      <arg name="property_name" type="s" direction="in"/>
      <arg name="value" type="v" direction="in"/>
    </method>
    <signal name="PropertiesChanged">
      <arg name="interface_name" type="s"/>
      <arg name="changed_properties" type="a{sv}"/>
      <arg name="invalidated_properties" type="as"/>
    </signal>
  </interface>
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
    <method name="Seek"><arg name="Offset" type="x" direction="in"/></method>
    <method name="SetPosition">
      <arg name="TrackId" type="o" direction="in"/>
      <arg name="Position" type="x" direction="in"/>
    </method>
    <method name="OpenUri"><arg name="Uri" type="s" direction="in"/></method>
    <signal name="Seeked"><arg name="Position" type="x"/></signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="readwrite"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="readwrite"/>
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

static constexpr Array root_properties = {
    "CanQuit"sv, "CanRaise"sv, "HasTrackList"sv, "Identity"sv, "DesktopEntry"sv, "SupportedUriSchemes"sv, "SupportedMimeTypes"sv
};
static constexpr Array player_properties = {
    "PlaybackStatus"sv, "Rate"sv, "Metadata"sv, "Volume"sv, "Position"sv, "MinimumRate"sv, "MaximumRate"sv,
    "CanGoNext"sv, "CanGoPrevious"sv, "CanPlay"sv, "CanPause"sv, "CanSeek"sv, "CanControl"sv
};

static void append_string(DBusMessageIter& iterator, StringView string)
{
    // NB: libdbus wants a null-terminated string.
    auto byte_string = ByteString { string };
    auto const* characters = byte_string.characters();
    dbus_message_iter_append_basic(&iterator, DBUS_TYPE_STRING, &characters);
}

static void append_object_path(DBusMessageIter& iterator, ByteString const& path)
{
    auto const* characters = path.characters();
    dbus_message_iter_append_basic(&iterator, DBUS_TYPE_OBJECT_PATH, &characters);
}

static void append_variant_string(DBusMessageIter& iterator, StringView string)
{
    DBusMessageIter variant;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, DBUS_TYPE_STRING_AS_STRING, &variant);
    append_string(variant, string);
    dbus_message_iter_close_container(&iterator, &variant);
}

static void append_variant_bool(DBusMessageIter& iterator, bool value)
{
    DBusMessageIter variant;
    dbus_bool_t dbus_value = value ? TRUE : FALSE;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, DBUS_TYPE_BOOLEAN_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &dbus_value);
    dbus_message_iter_close_container(&iterator, &variant);
}

static void append_variant_double(DBusMessageIter& iterator, double value)
{
    DBusMessageIter variant;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, DBUS_TYPE_DOUBLE_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_DOUBLE, &value);
    dbus_message_iter_close_container(&iterator, &variant);
}

static void append_variant_int64(DBusMessageIter& iterator, i64 value)
{
    DBusMessageIter variant;
    dbus_int64_t dbus_value = value;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, DBUS_TYPE_INT64_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT64, &dbus_value);
    dbus_message_iter_close_container(&iterator, &variant);
}

static void append_variant_object_path(DBusMessageIter& iterator, ByteString const& path)
{
    DBusMessageIter variant;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, DBUS_TYPE_OBJECT_PATH_AS_STRING, &variant);
    append_object_path(variant, path);
    dbus_message_iter_close_container(&iterator, &variant);
}

static void append_variant_string_array(DBusMessageIter& iterator, ReadonlySpan<ByteString> strings)
{
    DBusMessageIter variant;
    DBusMessageIter array;
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, "as", &variant);
    dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &array);
    for (auto const& string : strings)
        append_string(array, string);
    dbus_message_iter_close_container(&variant, &array);
    dbus_message_iter_close_container(&iterator, &variant);
}

// Opens a {sv} entry of a dictionary, whose value the caller appends before closing it.
template<typename AppendValue>
static void append_dictionary_entry(DBusMessageIter& dictionary, StringView key, AppendValue append_value)
{
    DBusMessageIter entry;
    dbus_message_iter_open_container(&dictionary, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    append_string(entry, key);
    append_value(entry);
    dbus_message_iter_close_container(&dictionary, &entry);
}

static i64 seconds_to_microseconds(double seconds)
{
    return static_cast<i64>(llround(seconds * 1'000'000.0));
}

static StringView playback_status_name(NowPlayingPlaybackStatus status)
{
    switch (status) {
    case NowPlayingPlaybackStatus::Playing:
        return "Playing"sv;
    case NowPlayingPlaybackStatus::Paused:
        return "Paused"sv;
    case NowPlayingPlaybackStatus::Stopped:
        return "Stopped"sv;
    }
    VERIFY_NOT_REACHED();
}

static void send_error(DBusConnection* connection, DBusMessage& message, char const* name, char const* text)
{
    auto* reply = dbus_message_new_error(&message, name, text);
    if (!reply)
        return;
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
}

static void send_empty_reply(DBusConnection* connection, DBusMessage& message)
{
    auto* reply = dbus_message_new_method_return(&message);
    if (!reply)
        return;
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
}

MediaSessionPlatformBackendMPRIS::MediaSessionPlatformBackendMPRIS()
    : m_bus_name(ByteString::formatted("org.mpris.MediaPlayer2.ladybird.instance{}", getpid()))
{
    connect();
}

MediaSessionPlatformBackendMPRIS::~MediaSessionPlatformBackendMPRIS()
{
    // NB: Closing the private connection gives up its name, and none of its messages come to this object after now.
    if (m_event_loop_connection) {
        dbus_connection_unregister_object_path(m_connection, object_path);
        m_event_loop_connection->close();
    }
    remove_artwork_file();
}

bool MediaSessionPlatformBackendMPRIS::connect()
{
    DBusError error;
    dbus_error_init(&error);
    m_connection = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!m_connection) {
        dbgln("MPRIS: No session bus to present the media session on: {}", error.message ? error.message : "unknown error");
        dbus_error_free(&error);
        return false;
    }
    m_event_loop_connection = DBusEventLoopConnection::adopt(m_connection);

    static DBusObjectPathVTable const vtable = [] {
        DBusObjectPathVTable vtable {};
        vtable.message_function = [](DBusConnection*, DBusMessage* message, void* data) -> DBusHandlerResult {
            return static_cast<DBusHandlerResult>(static_cast<MediaSessionPlatformBackendMPRIS*>(data)->handle_message(*message));
        };
        return vtable;
    }();
    if (!dbus_connection_try_register_object_path(m_connection, object_path, &vtable, this, &error)) {
        dbgln("MPRIS: Could not register the media player object: {}", error.message ? error.message : "unknown error");
        dbus_error_free(&error);
        m_event_loop_connection->close();
        m_event_loop_connection = nullptr;
        m_connection = nullptr;
        return false;
    }
    return true;
}

// The player is on the bus only while there is a media session, so that desktops list no player for a browser that
// plays nothing.
void MediaSessionPlatformBackendMPRIS::set_owns_name(bool owns_name)
{
    if (!m_event_loop_connection || m_owns_name == owns_name)
        return;
    m_owns_name = owns_name;

    auto* message = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, owns_name ? "RequestName" : "ReleaseName");
    if (!message)
        return;
    auto const* name = m_bus_name.characters();
    if (owns_name) {
        dbus_uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
        dbus_message_append_args(message, DBUS_TYPE_STRING, &name, DBUS_TYPE_UINT32, &flags, DBUS_TYPE_INVALID);
        m_event_loop_connection->send_with_reply(message, [name = m_bus_name](DBusMessage& reply) {
            if (dbus_message_get_type(&reply) == DBUS_MESSAGE_TYPE_ERROR)
                dbgln("MPRIS: Could not take the name {}: {}", name, dbus_message_get_error_name(&reply));
        });
    } else {
        dbus_message_append_args(message, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
        dbus_connection_send(m_connection, message, nullptr);
    }
    dbus_message_unref(message);
}

void MediaSessionPlatformBackendMPRIS::remove_artwork_file()
{
    if (m_artwork_path.is_empty())
        return;
    (void)Core::System::unlink(m_artwork_path);
    m_artwork_path = {};
}

// MPRIS takes the artwork as a URL, so the bitmap is written to a file of our own in the runtime directory.
void MediaSessionPlatformBackendMPRIS::update_artwork(RefPtr<Gfx::Bitmap const> const& artwork)
{
    if (same_artwork(artwork, m_artwork))
        return;
    m_artwork = artwork;
    remove_artwork_file();
    if (!artwork)
        return;

    auto png = Gfx::PNGWriter::encode(*artwork);
    if (png.is_error())
        return;
    auto directory = Core::StandardPaths::runtime_directory();
    auto path = ByteString::formatted("{}/ladybird-mpris-{}-{}.png",
        directory.is_error() ? Core::StandardPaths::tempfile_directory() : directory.value(), getpid(), ++m_artwork_number);
    auto file = Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate, 0600);
    if (file.is_error())
        return;
    if (file.value()->write_until_depleted(png.value().bytes()).is_error()) {
        (void)Core::System::unlink(path);
        return;
    }
    m_artwork_path = move(path);
}

MediaSessionPlatformBackendMPRIS::PlayerProperties MediaSessionPlatformBackendMPRIS::player_properties_for(NowPlayingInfo const& info) const
{
    PlayerProperties properties;
    properties.playback_status = info.playback_status;
    if (m_state.has_value() && m_state->position.has_value() && isfinite(m_state->position->playback_rate) && m_state->position->playback_rate > 0)
        properties.rate = m_state->position->playback_rate;
    properties.track_id = m_state.has_value() ? ByteString::formatted("/org/ladybird/Ladybird/MediaSession/Track{}", m_track_number) : ByteString { no_track_id };
    properties.title = info.title.to_byte_string();
    properties.artist = info.artist.to_byte_string();
    properties.album = info.album.to_byte_string();
    if (info.duration.has_value())
        properties.length = seconds_to_microseconds(*info.duration);
    if (!m_artwork_path.is_empty())
        properties.art_url = ByteString::formatted("file://{}", m_artwork_path);
    properties.can_play = info.commands.play;
    properties.can_pause = info.commands.pause;
    properties.can_go_next = info.commands.next_track;
    properties.can_go_previous = info.commands.previous_track;
    properties.can_seek = info.commands.change_playback_position;
    return properties;
}

Optional<i64> MediaSessionPlatformBackendMPRIS::position_in_microseconds() const
{
    auto info = now_playing_info_for(m_state, MonotonicTime::now());
    if (!info.elapsed_time.has_value())
        return {};
    return seconds_to_microseconds(*info.elapsed_time);
}

void MediaSessionPlatformBackendMPRIS::update(Optional<NowPlayingState> const& state)
{
    auto now = MonotonicTime::now();
    auto expected_position = now_playing_info_for(m_state, now).elapsed_time;

    bool is_new_track = !m_state.has_value() || !state.has_value()
        || m_state->title != state->title || m_state->artist != state->artist || m_state->album != state->album;
    if (is_new_track && state.has_value())
        ++m_track_number;

    m_state = state;
    update_artwork(state.has_value() ? state->artwork : nullptr);

    auto info = now_playing_info_for(m_state, now);
    auto old_properties = m_properties;
    m_properties = player_properties_for(info);

    if (!m_state.has_value()) {
        set_owns_name(false);
        return;
    }
    set_owns_name(true);

    if (m_properties != old_properties)
        emit_properties_changed(old_properties);

    // A jump of the position within a track, such as a seek on the page, is announced, as players poll the position
    // only rarely and otherwise extrapolate it.
    if (!is_new_track && expected_position.has_value() && info.elapsed_time.has_value()
        && fabs(*info.elapsed_time - *expected_position) > seek_announcement_threshold_seconds)
        emit_seeked(seconds_to_microseconds(*info.elapsed_time));
}

void MediaSessionPlatformBackendMPRIS::send_action(Web::Bindings::MediaSessionAction action, Optional<double> seek_offset, Optional<double> seek_time)
{
    if (!m_state.has_value() || !m_state->supported_actions.contains_slow(action) || !on_action)
        return;
    on_action(action, seek_offset, seek_time, {});
}

int MediaSessionPlatformBackendMPRIS::handle_message(DBusMessage& message)
{
    if (dbus_message_get_type(&message) != DBUS_MESSAGE_TYPE_METHOD_CALL)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    auto const* interface_characters = dbus_message_get_interface(&message);
    auto const* member_characters = dbus_message_get_member(&message);
    if (!member_characters)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    StringView interface = interface_characters ? StringView { interface_characters, strlen(interface_characters) } : StringView {};
    StringView member { member_characters, strlen(member_characters) };

    if (interface == introspectable_interface || (interface.is_empty() && member == "Introspect"sv)) {
        auto* reply = dbus_message_new_method_return(&message);
        if (reply) {
            auto const* xml = introspection_xml;
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
            dbus_connection_send(m_connection, reply, nullptr);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (interface == properties_interface) {
        handle_properties_method(message, member);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (interface == root_interface) {
        // NB: CanRaise and CanQuit say that neither does anything.
        if (member == "Raise"sv || member == "Quit"sv)
            send_empty_reply(m_connection, message);
        else
            send_error(m_connection, message, DBUS_ERROR_UNKNOWN_METHOD, "No such method");
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (interface == player_interface || interface.is_empty()) {
        handle_player_method(message, member);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    send_error(m_connection, message, DBUS_ERROR_UNKNOWN_INTERFACE, "No such interface");
    return DBUS_HANDLER_RESULT_HANDLED;
}

void MediaSessionPlatformBackendMPRIS::handle_player_method(DBusMessage& message, StringView member)
{
    using Web::Bindings::MediaSessionAction;
    auto info = now_playing_info_for(m_state, MonotonicTime::now());

    if (member == "Play"sv) {
        send_action(MediaSessionAction::Play);
    } else if (member == "Pause"sv) {
        send_action(MediaSessionAction::Pause);
    } else if (member == "PlayPause"sv) {
        send_action(info.playback_status == NowPlayingPlaybackStatus::Playing ? MediaSessionAction::Pause : MediaSessionAction::Play);
    } else if (member == "Stop"sv) {
        send_action(MediaSessionAction::Stop);
    } else if (member == "Next"sv) {
        send_action(MediaSessionAction::Nexttrack);
    } else if (member == "Previous"sv) {
        send_action(MediaSessionAction::Previoustrack);
    } else if (member == "Seek"sv) {
        dbus_int64_t offset = 0;
        if (!dbus_message_get_args(&message, nullptr, DBUS_TYPE_INT64, &offset, DBUS_TYPE_INVALID)) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "Seek takes an offset in microseconds");
            return;
        }
        auto offset_seconds = static_cast<double>(offset) / 1'000'000.0;
        if (info.commands.change_playback_position && info.elapsed_time.has_value()) {
            // https://specifications.freedesktop.org/mpris-spec/latest/Player_Interface.html#Method:Seek
            // A seek past the end acts like Next, and a seek before the start goes to the start.
            auto target = *info.elapsed_time + offset_seconds;
            if (target >= *info.duration && info.commands.next_track)
                send_action(MediaSessionAction::Nexttrack);
            else
                send_action(MediaSessionAction::Seekto, {}, clamp(target, 0.0, *info.duration));
        } else if (offset > 0) {
            send_action(MediaSessionAction::Seekforward, offset_seconds);
        } else if (offset < 0) {
            send_action(MediaSessionAction::Seekbackward, -offset_seconds);
        }
    } else if (member == "SetPosition"sv) {
        char const* track_id = nullptr;
        dbus_int64_t position = 0;
        if (!dbus_message_get_args(&message, nullptr, DBUS_TYPE_OBJECT_PATH, &track_id, DBUS_TYPE_INT64, &position, DBUS_TYPE_INVALID)) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "SetPosition takes a track and a position in microseconds");
            return;
        }
        // The call is ignored for another track or a position outside of the track.
        if (m_properties.track_id == track_id && info.commands.change_playback_position && position >= 0
            && (!m_properties.length.has_value() || position <= *m_properties.length))
            send_action(MediaSessionAction::Seekto, {}, static_cast<double>(position) / 1'000'000.0);
    } else if (member == "OpenUri"sv) {
        send_error(m_connection, message, DBUS_ERROR_NOT_SUPPORTED, "Ladybird opens no URIs through MPRIS");
        return;
    } else {
        send_error(m_connection, message, DBUS_ERROR_UNKNOWN_METHOD, "No such method");
        return;
    }
    send_empty_reply(m_connection, message);
}

bool MediaSessionPlatformBackendMPRIS::append_property(DBusMessageIter& iterator, StringView interface, StringView property) const
{
    if (interface == root_interface) {
        if (property == "CanQuit"sv || property == "CanRaise"sv || property == "HasTrackList"sv)
            append_variant_bool(iterator, false);
        else if (property == "Identity"sv)
            append_variant_string(iterator, "Ladybird"sv);
        else if (property == "DesktopEntry"sv)
            append_variant_string(iterator, "org.ladybird.Ladybird"sv);
        else if (property == "SupportedUriSchemes"sv || property == "SupportedMimeTypes"sv)
            append_variant_string_array(iterator, {});
        else
            return false;
        return true;
    }
    if (interface != player_interface)
        return false;

    auto const& properties = m_properties;
    if (property == "PlaybackStatus"sv) {
        append_variant_string(iterator, playback_status_name(properties.playback_status));
    } else if (property == "Rate"sv) {
        append_variant_double(iterator, properties.rate);
    } else if (property == "MinimumRate"sv) {
        append_variant_double(iterator, min(1.0, properties.rate));
    } else if (property == "MaximumRate"sv) {
        append_variant_double(iterator, max(1.0, properties.rate));
    } else if (property == "Volume"sv) {
        append_variant_double(iterator, 1.0);
    } else if (property == "Position"sv) {
        append_variant_int64(iterator, position_in_microseconds().value_or(0));
    } else if (property == "CanGoNext"sv) {
        append_variant_bool(iterator, properties.can_go_next);
    } else if (property == "CanGoPrevious"sv) {
        append_variant_bool(iterator, properties.can_go_previous);
    } else if (property == "CanPlay"sv) {
        append_variant_bool(iterator, properties.can_play);
    } else if (property == "CanPause"sv) {
        append_variant_bool(iterator, properties.can_pause);
    } else if (property == "CanSeek"sv) {
        append_variant_bool(iterator, properties.can_seek);
    } else if (property == "CanControl"sv) {
        append_variant_bool(iterator, true);
    } else if (property == "Metadata"sv) {
        DBusMessageIter variant;
        DBusMessageIter dictionary;
        dbus_message_iter_open_container(&iterator, DBUS_TYPE_VARIANT, "a{sv}", &variant);
        dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
        append_dictionary_entry(dictionary, "mpris:trackid"sv, [&](auto& entry) { append_variant_object_path(entry, properties.track_id); });
        if (properties.length.has_value())
            append_dictionary_entry(dictionary, "mpris:length"sv, [&](auto& entry) { append_variant_int64(entry, *properties.length); });
        if (!properties.art_url.is_empty())
            append_dictionary_entry(dictionary, "mpris:artUrl"sv, [&](auto& entry) { append_variant_string(entry, properties.art_url); });
        if (!properties.title.is_empty())
            append_dictionary_entry(dictionary, "xesam:title"sv, [&](auto& entry) { append_variant_string(entry, properties.title); });
        if (!properties.artist.is_empty()) {
            Array artists { properties.artist };
            append_dictionary_entry(dictionary, "xesam:artist"sv, [&](auto& entry) { append_variant_string_array(entry, artists.span()); });
        }
        if (!properties.album.is_empty())
            append_dictionary_entry(dictionary, "xesam:album"sv, [&](auto& entry) { append_variant_string(entry, properties.album); });
        dbus_message_iter_close_container(&variant, &dictionary);
        dbus_message_iter_close_container(&iterator, &variant);
    } else {
        return false;
    }
    return true;
}

void MediaSessionPlatformBackendMPRIS::append_properties(DBusMessageIter& dictionary, StringView interface) const
{
    auto append_all = [&](auto const& names) {
        for (auto name : names)
            append_dictionary_entry(dictionary, name, [&](auto& entry) { append_property(entry, interface, name); });
    };
    if (interface == root_interface)
        append_all(root_properties);
    else if (interface == player_interface)
        append_all(player_properties);
}

void MediaSessionPlatformBackendMPRIS::handle_properties_method(DBusMessage& message, StringView member)
{
    char const* interface_characters = nullptr;
    char const* property_characters = nullptr;

    if (member == "Get"sv) {
        if (!dbus_message_get_args(&message, nullptr, DBUS_TYPE_STRING, &interface_characters, DBUS_TYPE_STRING, &property_characters, DBUS_TYPE_INVALID)) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "Get takes an interface and a property");
            return;
        }
        StringView interface { interface_characters, strlen(interface_characters) };
        StringView property { property_characters, strlen(property_characters) };
        auto* reply = dbus_message_new_method_return(&message);
        if (!reply)
            return;
        DBusMessageIter iterator;
        dbus_message_iter_init_append(reply, &iterator);
        if (!append_property(iterator, interface, property)) {
            dbus_message_unref(reply);
            send_error(m_connection, message, DBUS_ERROR_UNKNOWN_PROPERTY, "No such property");
            return;
        }
        dbus_connection_send(m_connection, reply, nullptr);
        dbus_message_unref(reply);
        return;
    }

    if (member == "GetAll"sv) {
        if (!dbus_message_get_args(&message, nullptr, DBUS_TYPE_STRING, &interface_characters, DBUS_TYPE_INVALID)) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "GetAll takes an interface");
            return;
        }
        StringView interface { interface_characters, strlen(interface_characters) };
        auto* reply = dbus_message_new_method_return(&message);
        if (!reply)
            return;
        DBusMessageIter iterator;
        DBusMessageIter dictionary;
        dbus_message_iter_init_append(reply, &iterator);
        dbus_message_iter_open_container(&iterator, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
        append_properties(dictionary, interface);
        dbus_message_iter_close_container(&iterator, &dictionary);
        dbus_connection_send(m_connection, reply, nullptr);
        dbus_message_unref(reply);
        return;
    }

    if (member == "Set"sv) {
        DBusMessageIter iterator;
        if (!dbus_message_iter_init(&message, &iterator) || dbus_message_iter_get_arg_type(&iterator) != DBUS_TYPE_STRING) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "Set takes an interface, a property and a value");
            return;
        }
        dbus_message_iter_get_basic(&iterator, &interface_characters);
        if (!dbus_message_iter_next(&iterator) || dbus_message_iter_get_arg_type(&iterator) != DBUS_TYPE_STRING) {
            send_error(m_connection, message, DBUS_ERROR_INVALID_ARGS, "Set takes an interface, a property and a value");
            return;
        }
        dbus_message_iter_get_basic(&iterator, &property_characters);
        StringView interface { interface_characters, strlen(interface_characters) };
        StringView property { property_characters, strlen(property_characters) };
        // NB: The playback rate and the volume belong to the page. Changes to them are accepted, as the specification
        //     asks, and have no effect.
        if (interface == player_interface && (property == "Rate"sv || property == "Volume"sv))
            send_empty_reply(m_connection, message);
        else
            send_error(m_connection, message, DBUS_ERROR_PROPERTY_READ_ONLY, "The property cannot be changed");
        return;
    }

    send_error(m_connection, message, DBUS_ERROR_UNKNOWN_METHOD, "No such method");
}

void MediaSessionPlatformBackendMPRIS::emit_properties_changed(PlayerProperties const& old_properties)
{
    if (!m_event_loop_connection)
        return;
    auto* signal = dbus_message_new_signal(object_path, "org.freedesktop.DBus.Properties", "PropertiesChanged");
    if (!signal)
        return;

    auto const& properties = m_properties;
    DBusMessageIter iterator;
    DBusMessageIter dictionary;
    DBusMessageIter invalidated;
    dbus_message_iter_init_append(signal, &iterator);
    append_string(iterator, player_interface);
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
    auto append_if = [&](bool changed, StringView name) {
        if (changed)
            append_dictionary_entry(dictionary, name, [&](auto& entry) { append_property(entry, player_interface, name); });
    };
    append_if(properties.playback_status != old_properties.playback_status, "PlaybackStatus"sv);
    if (properties.rate != old_properties.rate) {
        append_if(true, "Rate"sv);
        append_if(true, "MinimumRate"sv);
        append_if(true, "MaximumRate"sv);
    }
    append_if(properties.track_id != old_properties.track_id || properties.title != old_properties.title
            || properties.artist != old_properties.artist || properties.album != old_properties.album
            || properties.length != old_properties.length || properties.art_url != old_properties.art_url,
        "Metadata"sv);
    append_if(properties.can_play != old_properties.can_play, "CanPlay"sv);
    append_if(properties.can_pause != old_properties.can_pause, "CanPause"sv);
    append_if(properties.can_go_next != old_properties.can_go_next, "CanGoNext"sv);
    append_if(properties.can_go_previous != old_properties.can_go_previous, "CanGoPrevious"sv);
    append_if(properties.can_seek != old_properties.can_seek, "CanSeek"sv);
    dbus_message_iter_close_container(&iterator, &dictionary);
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &invalidated);
    dbus_message_iter_close_container(&iterator, &invalidated);

    dbus_connection_send(m_connection, signal, nullptr);
    dbus_message_unref(signal);
}

void MediaSessionPlatformBackendMPRIS::emit_seeked(i64 position)
{
    if (!m_event_loop_connection)
        return;
    auto* signal = dbus_message_new_signal(object_path, "org.mpris.MediaPlayer2.Player", "Seeked");
    if (!signal)
        return;
    dbus_int64_t dbus_position = position;
    dbus_message_append_args(signal, DBUS_TYPE_INT64, &dbus_position, DBUS_TYPE_INVALID);
    dbus_connection_send(m_connection, signal, nullptr);
    dbus_message_unref(signal);
}

}
