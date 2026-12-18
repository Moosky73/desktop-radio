#pragma once

#include <algorithm>
#include <cmath>

namespace spotify_radio {
struct Position { float x, y, z; };
struct StereoGain { float left, right; };

inline StereoGain spatialGain(Position vehicle, Position player, Position camera,
                              Position cameraRight, bool inVehicle, bool radioOn, float range = 35.0f) {
    if (!radioOn) return {};
    if (inVehicle) return {1, 1};
    const float dx = vehicle.x - player.x, dy = vehicle.y - player.y, dz = vehicle.z - player.z;
    const float metres = std::sqrt(dx*dx + dy*dy + dz*dz);
    if (!std::isfinite(metres) || metres >= range) return {};
    const float cx = vehicle.x - camera.x, cy = vehicle.y - camera.y;
    const float planar = std::hypot(cx, cy);
    const float horizontalRight = std::hypot(cameraRight.x, cameraRight.y);
    const bool directional = std::isfinite(planar) && planar >= 0.01f &&
                             std::isfinite(horizontalRight) && horizontalRight >= 0.01f;
    const float pan = directional
        ? std::clamp((cx / planar) * (cameraRight.x / horizontalRight) +
                     (cy / planar) * (cameraRight.y / horizontalRight), -1.0f, 1.0f)
        : 0.0f;
    const float normalized = metres / range;
    const float gain = (1 - normalized) * (1 - normalized);
    return {gain * std::sqrt((1-pan)*0.5f), gain * std::sqrt((1+pan)*0.5f)};
}
}
