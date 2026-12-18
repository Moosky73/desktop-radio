// SPDX-License-Identifier: GPL-3.0-or-later
// On-foot selection, portable power and volume adapted from SardineCat's
// LARP-SpotifyRadio v1.2.0-alpha.18 (c94d4b6fcbe603bfa12edc2f04ced49cbbb7c095).
#pragma once
#include <cstdint>
#include <cstring>
#include "SpatialMix.h"

namespace spotify_radio {
enum class FootMode { Off, Headgear, Portable };
enum class PortableStation { Unknown, Ours, Other };
enum class PowerPrompt { Unknown, TurnOn, TurnOff };
enum class DeviceTransport : uint32_t { Idle, Listening, Stopped };

inline uint32_t deviceTransportWord(uint32_t serial, DeviceTransport mode) {
    return (serial << 2) | static_cast<uint32_t>(mode);
}

inline DeviceTransport deviceTransportMode(uint32_t word) {
    return static_cast<DeviceTransport>(word & 3u);
}

struct PortableHints {
    PortableStation station = PortableStation::Unknown;
    PowerPrompt prompt = PowerPrompt::Unknown;
    unsigned volume = 0;
    bool styleOff = false;
    uint64_t labelAt = 0, promptAt = 0;
};

struct PortablePrompt {
    PowerPrompt power = PowerPrompt::Unknown;
    unsigned volume = 0;
};

inline PortablePrompt portablePrompt(const char* text) {
    char words[128]{};
    size_t length = 0;
    for (; *text && length + 1 < sizeof(words); ++text) {
        char ch = *text;
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch >= 'a' && ch <= 'z') words[length++] = ch;
        else if (length && words[length - 1] != ' ') words[length++] = ' ';
    }
    if (length && words[length - 1] == ' ') words[length - 1] = 0;
    const auto equals = [&](const char* value) { return std::strcmp(words, value) == 0; };
    if (equals("turn on") || equals("encender")) return {PowerPrompt::TurnOn, 0};
    if (equals("turn off") || equals("apagar")) return {PowerPrompt::TurnOff, 0};
    const char* setting = nullptr;
    // Native controller prompts can prefix the label with a glyph or key name.
    for (const char* word = words; *word; ) {
        if (!std::strncmp(word, "volume ", 7)) { setting = word + 7; break; }
        if (!std::strncmp(word, "volumen ", 8)) { setting = word + 8; break; }
        const auto* separator = std::strchr(word, ' ');
        if (!separator) break;
        word = separator + 1;
    }
    if (!setting) return {};
    const auto level = [&](const char* value) { return std::strcmp(setting, value) == 0; };
    if (level("high") || level("loud") || level("alto")) return {PowerPrompt::Unknown, 100};
    if (level("medium") || level("mid") || level("normal") || level("medio")) return {PowerPrompt::Unknown, 60};
    if (level("low") || level("quiet") || level("bajo")) return {PowerPrompt::Unknown, 30};
    return {};
}

class PortableSelector {
public:
    bool update(uint64_t now, bool idle, bool preview, bool cancel, bool resume) {
        const bool rising = preview && !previous;
        previous = preview;
        if (!idle || cancel) {
            idleSince = 0;
            pending = playing = false;
            return false;
        }
        if (!idleSince) idleSince = now;
        if (resume && preview && !playing) {
            pending = false;
            playing = true;
            return true;
        }
        if (!preview) pending = playing = false;
        else if (rising && now - idleSince >= 800) {
            pending = true;
            started = now;
        }
        if (pending && now - started >= 650) {
            pending = false;
            playing = true;
            return true;
        }
        return false;
    }
    bool active() const { return playing; }
private:
    uint64_t idleSince = 0, started = 0;
    bool previous = false, pending = false, playing = false;
};

class PortablePower {
public:
    bool blocked() const { return off; }
    bool update(bool candidate, bool active, PowerPrompt prompt, bool button, uint64_t age) {
        const bool pressed = button && !held;
        held = button;
        if (!candidate) {
            off = false;
            previousPrompt = PowerPrompt::Unknown;
            return false;
        }
        if (prompt == PowerPrompt::TurnOn) off = true;
        else if (prompt == PowerPrompt::TurnOff && previousPrompt == PowerPrompt::TurnOn) off = false;
        else if (active && pressed && age <= 450) off = true;
        previousPrompt = prompt;
        return off;
    }
private:
    bool off = false, held = false;
    PowerPrompt previousPrompt = PowerPrompt::Unknown;
};

class OnFoot {
public:
    FootMode current() const { return mode; }
    bool step(bool selected, bool retuning, bool otherStation, bool receiverOff, FootMode key) {
        if (key != FootMode::Off) {
            const bool stop = key == mode;
            *this = {};
            if (!stop) {
                mode = key;
                linked = selected;
            }
            return stop && key == FootMode::Headgear;
        }
        if (retuning) {
            stable = 0;
            return false;
        }
        if (!selected) {
            if (mode == FootMode::Headgear) {
                if (otherStation) {
                    mode = FootMode::Off;
                    linked = false;
                    headgearDetuned = true;
                } else if (linked && receiverOff) {
                    *this = {};
                    otherFrames = 10;
                    return true;
                }
            } else if (linked) {
                *this = {};
            }
            if (otherFrames < 10) ++otherFrames;
            stable = 0;
            return false;
        }
        if (mode != FootMode::Off) {
            linked = true;
            return false;
        }
        if ((headgearDetuned || otherFrames >= 10) && ++stable >= 3) {
            mode = FootMode::Headgear;
            linked = true;
            headgearDetuned = false;
            stable = otherFrames = 0;
        }
        return false;
    }

    bool headgearMuted(bool selected, bool otherStation) const {
        return !selected && (headgearDetuned || (mode == FootMode::Headgear && (linked || otherStation)));
    }
private:
    unsigned stable = 0, otherFrames = 0;
    FootMode mode = FootMode::Off;
    bool linked = false, headgearDetuned = false;
};

struct PersonalRadioInput {
    uint64_t now = 0;
    bool eligible = false, nativeOnFoot = false, tunerIdle = false, selected = false;
    bool retuning = false, paused = false, powerButton = false;
    bool otherStation = false, headgearReceiverOff = false;
    FootMode shortcut = FootMode::Off;
    PortableHints hints{};
};

class PersonalRadio {
public:
    FootMode current() const { return portable.active() ? FootMode::Portable : foot.current(); }
    bool poweredOff() const { return confirmedOff; }
    bool headgearMuted(const PersonalRadioInput& in) const {
        return current() != FootMode::Portable && foot.headgearMuted(in.selected, in.otherStation);
    }
    bool listenForPower(const PersonalRadioInput& in) const {
        return in.nativeOnFoot && in.tunerIdle && !in.retuning && foot.current() == FootMode::Off &&
            in.hints.station == PortableStation::Ours;
    }

    bool pollPowerButton(const PersonalRadioInput& in) const {
        return portable.active() && listenForPower(in) && in.hints.prompt == PowerPrompt::TurnOff &&
            recent(in.now, in.hints.labelAt) && recent(in.now, in.hints.promptAt);
    }

    // Returns true when a new portable source needs its tune-in position.
    bool step(const PersonalRadioInput& in) {
        if (in.paused) return false;
        if (!in.eligible) {
            *this = {};
            return false;
        }
        const auto previousDevice = current();
        const bool wasPortable = portable.active();
        const bool candidate = listenForPower(in);
        const bool previouslyOff = power.blocked() || wasOff;
        const auto age = in.hints.labelAt && in.now >= in.hints.labelAt ? in.now - in.hints.labelAt : UINT64_MAX;
        const bool blocked = power.update(candidate, wasPortable, in.hints.prompt,
            in.powerButton && pollPowerButton(in), age);
        const bool off = blocked || in.hints.styleOff;
        const bool restore = candidate && previouslyOff && !off && hasAnchor;
        const bool placed = portable.update(in.now, in.nativeOnFoot && in.tunerIdle && !in.retuning &&
            foot.current() == FootMode::Off, candidate && !off, in.shortcut != FootMode::Off, restore);
        const auto command = in.shortcut == FootMode::Portable && wasPortable ? FootMode::Off : in.shortcut;
        const bool headgearOff = foot.step(in.selected, in.retuning || !in.nativeOnFoot, in.otherStation, in.headgearReceiverOff, command);
        const auto device = current();
        if (device != FootMode::Off || in.otherStation) confirmedOff = false;
        else if (headgearOff || (previousDevice == FootMode::Portable && !in.retuning)) confirmedOff = true;
        if ((candidate || device == FootMode::Portable) && in.hints.station == PortableStation::Ours && in.hints.volume)
            volume = in.hints.volume;
        if (!candidate && current() != FootMode::Portable) volume = 100;
        wasOff = candidate && off;
        if (current() != FootMode::Portable && !candidate) hasAnchor = false;
        return (placed && !restore) || (command == FootMode::Portable && foot.current() == FootMode::Portable);
    }

    void place(Position position) {
        hasAnchor = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
        if (hasAnchor) anchor = position;
    }

    StereoGain gain(Position listener, Position camera, Position right, float range) const {
        if (current() == FootMode::Headgear) return {1, 1};
        if (current() != FootMode::Portable || !hasAnchor) return {};
        auto gain = spatialGain(anchor, listener, camera, right, false, true, range);
        const float scale = volume / 100.0f;
        return {gain.left * scale, gain.right * scale};
    }

    unsigned portableVolume() const { return current() == FootMode::Portable ? volume : 100; }
private:
    static bool recent(uint64_t now, uint64_t tick) { return tick && now >= tick && now - tick <= 450; }
    OnFoot foot;
    PortableSelector portable;
    PortablePower power;
    Position anchor{};
    unsigned volume = 100;
    bool hasAnchor = false, wasOff = false, confirmedOff = false;
};

class ReceiverTransport {
public:
    void step(bool listening, bool poweredOff, uint64_t now) {
        if (listening) {
            state = DeviceTransport::Listening;
            pendingStop = 0;
        } else if (!poweredOff) {
            pendingStop = 0;
            if (state == DeviceTransport::Listening) state = DeviceTransport::Idle;
        } else if (state == DeviceTransport::Listening) {
            if (!pendingStop) pendingStop = now;
            if (now - pendingStop >= 250) {
                state = DeviceTransport::Stopped;
                pendingStop = 0;
            }
        }
    }
    DeviceTransport current() const { return state; }
private:
    DeviceTransport state = DeviceTransport::Idle;
    uint64_t pendingStop = 0;
};
}
