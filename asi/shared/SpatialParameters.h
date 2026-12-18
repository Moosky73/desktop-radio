#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
namespace spotify_radio {
struct SpatialParameters {
    float interior = 0.65f, exterior = 0.55f, range = 35.0f, cutoff = 2300.0f;
    float radioVolume = 1.0f, dialogue = 0.48f, cinematic = 0.35f;
    float targetRms = 0.126f, fadeMs = 170.0f;
    float minNormalizationGain = 0.55f, maxNormalizationGain = 1.45f;
    // Blocks quieter than this (mean square) don't move the loudness estimate.
    float normalizationFloor = 0.0001f;

};
}
