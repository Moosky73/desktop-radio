// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "controller.h"
#include <memory>
#include <atomic>
#include <string>
#include <filesystem>
#include "SpatialParameters.h"
namespace radio {
struct AudioConfig {
    spotify_radio::SpatialParameters spatial;
    std::filesystem::path dataDir;
    // Game-audio mode: leave the player's streams where they are, turn them down to -80 dB
    // (channelmix limits, which the desktop does not remember) and record them directly.
    bool link{};
    // Only the game's slider controls cabin/headphone gain. Keep the relative
    // exterior attenuation, without the former private radio-volume multiplier.
    AudioConfig() {
        spatial.interior=1.f; spatial.exterior=.55f/.65f;
        // Normalize the full-level capture to the native stations' measured
        // programme level before applying the game slider and spatial effects.
        spatial.minNormalizationGain=.1f;
        // About -14 LUFS, level with the native stations (Spotify Radio's .05 sat ~8 dB under
        // them). loudness_db.txt in the data folder moves it; up to +20 dB of makeup gain covers
        // players whose own volume slider scales the samples they play.
        // A player's own volume slider (YouTube, QBZ) scales its samples before we capture them:
        // up to +30 dB of makeup gain, and level tracking down to -60 dBFS, brings that back.
        spatial.targetRms=.126f; spatial.maxNormalizationGain=31.6f; spatial.normalizationFloor=1e-6f;
    }
};
struct AudioStats {
    uint64_t captured{}, rendered{}, underruns{}, overruns{};
    uint32_t routed{};
    std::string status;
};
// All public methods called by the desktop worker only. PipeWire callbacks own
// graph state under its thread-loop lock; realtime processing never takes it.
class PipeWireAudio {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit PipeWireAudio(const AudioConfig&, sr_output, const std::atomic<bool> *emergencyMute = nullptr, const std::atomic<bool> *hostPaused = nullptr);
    ~PipeWireAudio();
    PipeWireAudio(const PipeWireAudio&) = delete;
    void update(MixState);
    AudioStats service(uint32_t playerPid);
};
}
