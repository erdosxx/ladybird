/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/RefPtr.h>
#include <LibWebView/MediaSessionCoordinator.h>
#include <LibWebView/NowPlayingInfo.h>

struct DBusConnection;
struct DBusMessage;
struct DBusMessageIter;

namespace WebView {

class DBusEventLoopConnection;

// Presents the media session that plays to the desktop as an MPRIS media player on the session bus
// (https://specifications.freedesktop.org/mpris-spec/latest/), so that media keys, desktop widgets and tools such as
// playerctl control it while the browser is not focused.
class WEBVIEW_API MediaSessionPlatformBackendMPRIS final : public MediaSessionPlatformBackend {
public:
    MediaSessionPlatformBackendMPRIS();
    virtual ~MediaSessionPlatformBackendMPRIS() override;

    virtual void update(Optional<NowPlayingState> const&) override;

private:
    // The values of the player's properties that PropertiesChanged announces. The position is not one of them; a jump
    // of it is announced with Seeked.
    struct PlayerProperties {
        NowPlayingPlaybackStatus playback_status { NowPlayingPlaybackStatus::Stopped };
        double rate { 1.0 };
        ByteString track_id;
        ByteString title;
        ByteString artist;
        ByteString album;
        Optional<i64> length;
        ByteString art_url;
        bool can_play { false };
        bool can_pause { false };
        bool can_go_next { false };
        bool can_go_previous { false };
        bool can_seek { false };

        bool operator==(PlayerProperties const&) const = default;
    };

    bool connect();
    void set_owns_name(bool);
    void update_artwork(RefPtr<Gfx::Bitmap const> const&);
    void remove_artwork_file();
    PlayerProperties player_properties_for(NowPlayingInfo const&) const;
    Optional<i64> position_in_microseconds() const;

    int handle_message(DBusMessage&);
    void handle_player_method(DBusMessage&, StringView member);
    void handle_properties_method(DBusMessage&, StringView member);
    bool append_property(DBusMessageIter&, StringView interface, StringView property) const;
    void append_properties(DBusMessageIter& dictionary, StringView interface) const;
    void emit_properties_changed(PlayerProperties const& old_properties);
    void emit_seeked(i64 position);
    void send_action(Web::Bindings::MediaSessionAction, Optional<double> seek_offset = {}, Optional<double> seek_time = {});

    DBusConnection* m_connection { nullptr };
    RefPtr<DBusEventLoopConnection> m_event_loop_connection;
    ByteString m_bus_name;
    bool m_owns_name { false };

    Optional<NowPlayingState> m_state;
    PlayerProperties m_properties;
    u64 m_track_number { 0 };

    RefPtr<Gfx::Bitmap const> m_artwork;
    ByteString m_artwork_path;
    u64 m_artwork_number { 0 };
};

}
