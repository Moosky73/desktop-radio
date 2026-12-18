// SPDX-License-Identifier: GPL-3.0-or-later
#include "mpris.h"
#include <dbus/dbus.h>
#include <algorithm>
#include <cctype>
#include <memory>
#include <stdexcept>
namespace radio {
namespace {
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
Message request(DBusConnection *bus, const char *destination, const char *path,
                const char *interface, const char *method, const char *arg = nullptr) {
    Message message(dbus_message_new_method_call(destination, path, interface, method), dbus_message_unref);
    if (!message) throw std::runtime_error("D-Bus allocation failed");
    if (arg && !dbus_message_append_args(message.get(), DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID))
        throw std::runtime_error("D-Bus argument allocation failed");
    DBusError error; dbus_error_init(&error);
    auto *reply = dbus_connection_send_with_reply_and_block(bus, message.get(), 500, &error);
    if (dbus_error_is_set(&error)) {
        std::string reason = error.message; dbus_error_free(&error);
        throw std::runtime_error(reason);
    }
    if (!reply) throw std::runtime_error("D-Bus request failed");
    return Message(reply, dbus_message_unref);
}
std::string string(DBusMessageIter i) {
    if (dbus_message_iter_get_arg_type(&i) != DBUS_TYPE_STRING && dbus_message_iter_get_arg_type(&i) != DBUS_TYPE_OBJECT_PATH) return {};
    const char *s = nullptr; dbus_message_iter_get_basic(&i, &s); return s ? s : "";
}
bool boolean(DBusMessageIter i) {
    if (dbus_message_iter_get_arg_type(&i) != DBUS_TYPE_BOOLEAN) return false;
    dbus_bool_t b{}; dbus_message_iter_get_basic(&i, &b); return b;
}
template<class F> void dictionary(DBusMessageIter i, F f) {
    if (dbus_message_iter_get_arg_type(&i) != DBUS_TYPE_ARRAY) return;
    DBusMessageIter entry; dbus_message_iter_recurse(&i, &entry);
    while (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter pair; dbus_message_iter_recurse(&entry, &pair);
        auto key = string(pair);
        if (dbus_message_iter_next(&pair) && dbus_message_iter_get_arg_type(&pair) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value; dbus_message_iter_recurse(&pair, &value); f(key, value);
        }
        dbus_message_iter_next(&entry);
    }
}
}
Mpris::Mpris() {
    if (!dbus_threads_init_default()) throw std::runtime_error("D-Bus threading unavailable");
    DBusError error; dbus_error_init(&error);
    bus_ = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!bus_) {
        std::string reason = error.message ? error.message : "No session bus";
        dbus_error_free(&error); throw std::runtime_error(reason);
    }
    dbus_connection_set_exit_on_disconnect(bus_, false);
    for (const char *rule : {
        "type='signal',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path='/org/mpris/MediaPlayer2'",
        "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged'"}) {
        dbus_bus_add_match(bus_, rule, &error);
        if (dbus_error_is_set(&error)) {
            std::string reason = error.message; dbus_error_free(&error);
            dbus_connection_close(bus_); dbus_connection_unref(bus_); bus_ = nullptr;
            throw std::runtime_error(reason);
        }
    }
}
Mpris::~Mpris() { if (bus_) { dbus_connection_close(bus_); dbus_connection_unref(bus_); } }
std::string playerKey(const std::string& busName) {
    constexpr std::string_view prefix="org.mpris.MediaPlayer2.";
    if (!busName.starts_with(prefix) || busName.size()==prefix.size()) return {};
    std::string key=busName.substr(prefix.size());
    if (const auto at=key.find(".instance"); at!=key.npos) key.resize(at);
    for (auto& c:key) c=char(std::tolower(static_cast<unsigned char>(c)));
    // Proxies that mirror other players: following one would double-route the same audio.
    if (key.empty() || key=="playerctld" || key=="plasma-browser-integration" || key.starts_with("kdeconnect"))
        return {};
    return key;
}
std::vector<Player> Mpris::players() {
    auto reply = request(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "ListNames");
    DBusMessageIter i, item; std::vector<Player> list;
    if (!dbus_message_iter_init(reply.get(), &i) || dbus_message_iter_get_arg_type(&i) != DBUS_TYPE_ARRAY) return list;
    dbus_message_iter_recurse(&i, &item);
    while (dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_STRING) {
        auto name = string(item);
        if (auto key = playerKey(name); !key.empty()) list.push_back({name, std::move(key), {}});
        dbus_message_iter_next(&item);
    }
    std::sort(list.begin(), list.end(), [](const Player& a, const Player& b) { return a.name < b.name; });
    // Identity rarely changes: ask once per bus name, forget names that left the bus.
    std::erase_if(identities_, [&](const auto& known) {
        return std::none_of(list.begin(), list.end(), [&](const Player& p) { return p.name == known.first; });
    });
    for (auto& player : list) {
        auto known = std::find_if(identities_.begin(), identities_.end(), [&](const auto& k) { return k.first == player.name; });
        if (known == identities_.end()) {
            std::string identity;
            try {
                auto props = request(bus_, player.name.c_str(), "/org/mpris/MediaPlayer2", DBUS_INTERFACE_PROPERTIES,
                                     "GetAll", "org.mpris.MediaPlayer2");
                DBusMessageIter root;
                if (dbus_message_iter_init(props.get(), &root))
                    dictionary(root, [&](const auto& key, auto value) { if (key == "Identity") identity = string(value); });
            } catch (const std::exception&) {}
            if (identity.empty() || identity.size() > 64) identity = player.key;
            known = identities_.insert(identities_.end(), {player.name, identity});
        }
        player.identity = known->second;
    }
    return list;
}
std::string Mpris::owner(const std::string& player) {
    auto reply = request(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetNameOwner", player.c_str());
    DBusMessageIter i; return dbus_message_iter_init(reply.get(), &i) ? string(i) : "";
}
uint32_t Mpris::pid(const std::string& owner) {
    auto reply = request(bus_, DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetConnectionUnixProcessID", owner.c_str());
    DBusMessageIter i; uint32_t value{};
    if (dbus_message_iter_init(reply.get(), &i) && dbus_message_iter_get_arg_type(&i) == DBUS_TYPE_UINT32)
        dbus_message_iter_get_basic(&i, &value);
    return value;
}
bool Mpris::changed() {
    if (!dbus_connection_read_write(bus_, 0)) throw std::runtime_error("Session bus disconnected");
    bool result = false;
    // Bound each drain even if a desktop floods unrelated signals.
    for (int n=0; n<128; ++n) {
        Message message(dbus_connection_pop_message(bus_), dbus_message_unref);
        if (!message) break;
        result |= dbus_message_is_signal(message.get(), DBUS_INTERFACE_PROPERTIES, "PropertiesChanged") ||
            dbus_message_is_signal(message.get(), DBUS_INTERFACE_DBUS, "NameOwnerChanged");
    }
    return result;
}
Track Mpris::read(const std::string& player) {
    auto reply = request(bus_, player.c_str(), "/org/mpris/MediaPlayer2", DBUS_INTERFACE_PROPERTIES,
                         "GetAll", "org.mpris.MediaPlayer2.Player");
    Track track; DBusMessageIter i;
    if (!dbus_message_iter_init(reply.get(), &i)) return track;
    dictionary(i, [&](const auto& key, auto value) {
        if (key == "PlaybackStatus") track.status = string(value);
        else if (key == "CanControl") track.control = boolean(value);
        else if (key == "CanGoNext") track.next = boolean(value);
        else if (key == "CanGoPrevious") track.previous = boolean(value);
        else if (key == "CanPlay") track.play = boolean(value);
        else if (key == "CanPause") track.pause = boolean(value);
        else if (key == "Metadata") dictionary(value, [&](const auto& tag, auto data) {
            if (tag == "mpris:trackid") track.id = string(data);
            else if (tag == "mpris:artUrl") track.artwork = string(data);
            else if (tag == "xesam:title") track.title = string(data);
            else if (tag == "xesam:album") track.album = string(data);
            else if (tag == "xesam:artist" && dbus_message_iter_get_arg_type(&data) == DBUS_TYPE_ARRAY) {
                DBusMessageIter artist; dbus_message_iter_recurse(&data, &artist);
                while (dbus_message_iter_get_arg_type(&artist) == DBUS_TYPE_STRING) {
                    if (!track.artist.empty()) track.artist += ", ";
                    const auto name = string(artist);
                    track.artist += name;
                    if (!track.artists.empty()) track.artists += "\n";
                    track.artists += name; dbus_message_iter_next(&artist);
                }
            }
        });
    });
    return track;
}
bool Mpris::command(const std::string& player, const std::string& method) {
    const auto state = read(player);
    if (!state.control) return false;
    if (!((method == "Next" && state.next) || (method == "Previous" && state.previous) ||
          (method == "Play" && state.play) || (method == "Pause" && state.pause))) return false;
    request(bus_, player.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", method.c_str());
    return true;
}
}
