// SPDX-License-Identifier: GPL-3.0-or-later
#include "mpris.h"
#include <exception>
#include <cstdio>
int main() {
    try {
        radio::Mpris client;
        // This test runs inside an isolated dbus-run-session. It must not
        // discover or control the user's real desktop Spotify instance.
        if (!client.players().empty()) return 1;
        if (radio::playerKey("org.mpris.MediaPlayer2.chromium.instance42")!="chromium") return 4;
        if (radio::playerKey("org.mpris.MediaPlayer2.Spotify")!="spotify") return 5;
        if (!radio::playerKey("org.mpris.MediaPlayer2.playerctld").empty()) return 6;
        if (!radio::playerKey("org.mpris.MediaPlayer2.kdeconnect.mpris_abc").empty()) return 7;
        if (!radio::playerKey("org.freedesktop.Notifications").empty()) return 8;
        try { client.read("org.mpris.MediaPlayer2.mockplayer"); }
        catch (const std::exception&) { return 0; }
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what()); return 3;
    }
}
