// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <cstdint>
#include <vector>
struct DBusConnection;
namespace radio {
struct Track { std::string title, artist, status, id, artwork, album, artists; // artists: one per line
    bool control{}, next{}, previous{}, play{}, pause{}; };
// One MPRIS player on the session bus. key is the bus name without the MPRIS prefix and any
// per-instance suffix ("org.mpris.MediaPlayer2.chromium.instance42" -> "chromium"), so a
// choice survives the player restarting. identity is the player's own display name.
struct Player { std::string name, key, identity; };
std::string playerKey(const std::string& busName); // "" for names that are not players we follow

class Mpris {
    DBusConnection *bus_{};
    std::vector<std::pair<std::string,std::string>> identities_; // bus name -> Identity
public:
    Mpris();
    ~Mpris();
    Mpris(const Mpris&) = delete;
    Mpris& operator=(const Mpris&) = delete;
    std::vector<Player> players();
    std::string owner(const std::string& player);
    uint32_t pid(const std::string& owner);
    bool changed(); // Nonblocking signal drain; throws on disconnect.
    Track read(const std::string& player);
    bool command(const std::string& player, const std::string& method);
};
}
