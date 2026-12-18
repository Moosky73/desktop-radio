// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <ctime>
#include <string>
#include <vector>
#include "spotify_radio.h"
#include "mpris.h"
#include "../shared/SpatialMix.h"
namespace radio {
inline uint64_t monotonicNs() noexcept {
    timespec ts{}; clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec)*1000000000ull + uint64_t(ts.tv_nsec);
}
struct MixState {
    uint64_t time{};
    spotify_radio::StereoGain gain{};
    int32_t mode{};
    bool hardMute{true};
    uint64_t lifetime{400000000};
    float volume{1};
};
inline bool fresh(const sr_state& state, uint64_t now) {
    const uint64_t ttl = state.flags & (SR_INTERIOR | SR_HEADPHONES) ? 2500000000ull : 400000000ull;
    return (state.flags & SR_VALID) && state.timestamp_ns <= now && now-state.timestamp_ns <= ttl;
}
inline MixState mixState(const sr_state& s, uint64_t now) {
    MixState m; m.time = s.timestamp_ns; m.volume = s.radio_volume;
    const auto f = s.flags;
    m.lifetime = f & (SR_INTERIOR | SR_HEADPHONES) ? 2500000000ull : 400000000ull;
    m.hardMute = !fresh(s, now) || !(f & SR_POWERED) || (f & SR_PAUSED) || s.radio_volume == 0;
    m.mode = ((f & (SR_INTERIOR | SR_HEADPHONES)) ? 1 : 0) | ((f & SR_DIALOGUE) ? 2 : 0) | ((f & SR_CINEMATIC) ? 4 : 0);
    if (m.hardMute || !(f & SR_SELECTED)) return m;
    const auto pos = [](sr_vec3 p) { return spotify_radio::Position{p.x,p.y,p.z}; };
    m.gain = spotify_radio::spatialGain(pos(s.source), pos(s.listener), pos(s.camera), pos(s.camera_right),
        f & (SR_INTERIOR | SR_HEADPHONES), true, 35.f);
    m.gain.left *= s.receiver_volume; m.gain.right *= s.receiver_volume;
    return m;
}
// Which desktop player the station follows. choice is "" for Automatic, or a player key
// (see playerKey). A player is only taken over once the station is tuned in, so music apps
// play normally beside the game until then; after that the station keeps it until the
// choice changes or the player quits.
struct Candidate { std::string name, key, identity, status; };
class PlayerChoice {
public:
    std::string choice;     // "" = Automatic
    std::string remembered; // last player key followed, preferred by Automatic
    std::string current;    // bus name being followed, "" when none
    // Automatic needs every player's PlaybackStatus only while tuned in to a paused player.
    bool wantsStatus(bool tunedIn, const std::string& currentStatus) const {
        return choice.empty() && tunedIn && currentStatus != "Playing";
    }
    std::string choose(const std::vector<Candidate>& list, bool tunedIn) {
        const auto at = [&](const std::string& name) {
            return std::find_if(list.begin(), list.end(), [&](const Candidate& c) { return c.name == name; });
        };
        const auto playing = [](const Candidate& c) { return c.status == "Playing"; };
        auto followed = at(current);
        const bool keep = followed != list.end() && (choice.empty() || followed->key == choice);
        if (!keep) current.clear();
        if (!tunedIn) return current;
        std::vector<const Candidate*> pool;
        for (const auto& c : list) if (choice.empty() || c.key == choice) pool.push_back(&c);
        if (pool.empty()) return current = {};
        if (keep && (playing(*followed) || !choice.empty())) return current;
        const Candidate *pick = nullptr;
        for (const auto *c : pool) if (playing(*c) && (!pick || c->key == remembered)) pick = c;
        if (!pick && keep) return current;
        if (!pick) for (const auto *c : pool) if (c->key == remembered) { pick = c; break; }
        if (!pick) pick = pool.front();
        current = pick->name;
        remembered = pick->key;
        return current;
    }
    // Hotkey: Automatic -> each open player (by key) -> Automatic. Returns the on-screen notice.
    std::string cycle(const std::vector<Candidate>& list) {
        std::vector<const Candidate*> keys;
        for (const auto& c : list)
            if (std::none_of(keys.begin(), keys.end(), [&](const Candidate *k) { return k->key == c.key; })) keys.push_back(&c);
        std::sort(keys.begin(), keys.end(), [](const Candidate *a, const Candidate *b) { return a->identity < b->identity; });
        auto next = keys.begin();
        if (!choice.empty()) {
            next = std::find_if(keys.begin(), keys.end(), [&](const Candidate *k) { return k->key == choice; });
            next = next == keys.end() ? keys.end() : next + 1;
        }
        choice = next == keys.end() ? std::string{} : (*next)->key;
        current.clear();
        if (keys.empty()) return "No music players found";
        if (choice.empty()) return "Automatic: follows the player that's playing";
        return (*next)->identity;
    }
};
// Decision and acknowledgement are separate: a failed D-Bus request never owns
// a pause. Session-owner changes and explicit user transport invalidate ownership.
class PlaybackPolicy {
    bool owned_{}, autoTried_{};
    std::string owner_, track_, pending_, pendingTrack_;
    uint64_t deadline_{};
public:
    void reset() { owned_ = autoTried_ = false; owner_.clear(); track_.clear(); pending_.clear(); deadline_=0; }
    void userAction() { owned_ = false; pending_.clear(); }
    bool pending() const { return !pending_.empty(); }
    void sent(const std::string& method, uint64_t now, const Track& track) {
        pending_=method; pendingTrack_=track.id; deadline_=now+1000000000ull;
    }
    void observe(const Track& track, uint64_t now) {
        if (pending_.empty()) return;
        if (now>deadline_ || track.id!=pendingTrack_) {
            pending_.clear(); owned_=false; return;
        }
        if ((pending_=="Pause" && track.status=="Paused") || (pending_=="Play" && track.status=="Playing")) {
            acknowledged(pending_,track); pending_.clear();
        }
    }
    bool ownsPause() const { return owned_; }
    void acknowledged(const std::string& method, const Track& track) {
        if (method == "Pause") { owned_ = true; track_ = track.id; }
        else if (method == "Play") owned_ = false;
    }
    std::string update(const sr_state& state, uint64_t now, const std::string& owner,
                       const Track& track, bool autoplay) {
        if (owner != owner_) { reset(); owner_ = owner; }
        if (owned_ && (track.status != "Paused" || track.id != track_)) owned_ = false;
        if (!fresh(state, now) || !pending_.empty()) return {};
        const auto f = state.flags;
        if (!(f & SR_SELECTED)) {
            autoTried_ = false;
            // Spotify belongs to the title while this mod is active, including
            // before the first tuning. Retry until the player acknowledges Pause.
            if (track.status == "Playing") return "Pause";
            return {};
        }
        // Leaving the vehicle keeps the music going, silent, like a live station: only a game
        // pause or switching the radio off inside the vehicle pauses the player.
        const bool blocked = (f & SR_PAUSED) || (!(f & SR_POWERED) && (f & SR_INTERIOR));
        if (blocked && !(f & (SR_PAUSED | SR_INTERIOR))) autoTried_ = false;
        if (blocked && track.status == "Playing") return "Pause";
        if (!blocked) {
            const bool start = autoplay && !autoTried_;
            autoTried_ = true;
            if (track.status == "Paused" && (owned_ || start)) return "Play";
        }
        return {};
    }
};
}
