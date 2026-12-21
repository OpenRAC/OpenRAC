// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "spatial.h"

#include <algorithm>
#include <cmath>

namespace openrac::voice {

Spatial::Spatial() {
    const auto listener = ma_spatializer_listener_config_init(2);
    listener_ready_ = ma_spatializer_listener_init(&listener, nullptr, &listener_) == MA_SUCCESS;
    auto config = ma_spatializer_config_init(1, 2);
    config.minDistance = 8;
    config.maxDistance = 80;
    config.minGain = 0.16F;
    config.dopplerFactor = 0;
    config.gainSmoothTimeInFrames = kBlock;
    ready_ = listener_ready_ && ma_spatializer_init(&config, nullptr, &spatializer_) == MA_SUCCESS;
}

Spatial::~Spatial() {
    if (ready_) {
        ma_spatializer_uninit(&spatializer_, nullptr);
    }
    if (listener_ready_) {
        ma_spatializer_listener_uninit(&listener_, nullptr);
    }
}

void Spatial::render(
    const Listener& listener, const Source& source, const Mono& input, Stereo& out
) {
    if (ready_ && listener.spatial && source.located) {
        // Project into listener space. Fold elevation and depth onto the front hemisphere for
        // stereo while preserving the full 3D distance. The game's second camera row points left.
        float right = 0, squared = 0, axis = 0;
        for (std::size_t i = 0; i < 3; ++i) {
            const float distance = source.position[i] - listener.eye[i];
            squared += distance * distance;
            right -= distance * listener.left[i];
            axis += listener.left[i] * listener.left[i];
        }
        if (std::isfinite(squared) && squared > 0.0001F && squared < 1.0e10F && axis > .8F
            && axis < 1.2F) {
            right = listener.mono ? 0 : right / std::sqrt(axis);
            const float depth = std::sqrt(std::max(0.0F, squared - right * right));
            ma_spatializer_set_position(&spatializer_, right, 0, -depth);
            if (ma_spatializer_process_pcm_frames(
                    &spatializer_, &listener_, out.data(), input.data(), kBlock
                )
                == MA_SUCCESS) {
                if (listener.mono) {
                    for (std::size_t i = 0; i < out.size(); i += 2) {
                        out[i] = out[i + 1] = (out[i] + out[i + 1]) * .5F;
                    }
                }
                return;
            }
        }
    }
    // Staging, team radio, missing map and stale camera snapshots are centred.
    for (std::size_t i = 0; i < input.size(); ++i) {
        out[2 * i] = out[2 * i + 1] = input[i];
    }
}
}  // namespace openrac::voice
