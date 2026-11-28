// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Render-owned free flight and live game-camera culling, applied after the captured camera guard.
#include "game/common/debug_camera.h"

#include <algorithm>
#include <cmath>

namespace openrac::frontend {
void face_hero(
    const scene::Vec3& hero,
    float yaw,
    float distance,
    float height,
    scene::Vec3& position,
    scene::Vec3& forward
) {
    const float x = std::cos(yaw);
    const float y = std::sin(yaw);
    position = {hero[0] + x * distance, hero[1] + y * distance, hero[2] + height};
    forward = {-x, -y, 0};
}

// Changes only the submitted camera snapshot, keeping game memory and the UI thread untouched.
void DebugCamera::apply(renderer::FrameInput& input, const CameraDebugFrame& frame, int level) {
    // Level travel and explicit resets reseed free flight from the current game camera.
    if (level != m_level || frame.reset) {
        m_active = false;
        m_level = level;
        m_glide.cancel();
    }
    const auto& settings = frame.settings;
    const float seconds = std::clamp(frame.seconds, 0.0f, .1f);
    if (settings.enabled) {
        m_glide.cancel();
    } else if (m_active && settings.return_mode == CameraReturn::Glide) {
        m_glide.start(m_fly.view(), m_fly.position, settings.return_seconds);
    }
    const bool inspection = settings.enabled && settings.mode == CameraDebugMode::CullingInspection;
    input.keep_pvs_history = !settings.enabled || inspection;
    input.culling_camera.reset();
    // Preserve the live gameplay or cutscene camera before replacing the displayed view.
    if (inspection) {
        input.culling_camera = input.camera;
    }
    if (settings.enabled) {
        if (!m_active) {
            m_fly.position = input.camera.position;
            const auto& view = input.camera.view;
            m_fly.yaw = std::atan2(-view[6], -view[2]);
            m_fly.pitch = std::asin(std::clamp(-view[10], -1.0f, 1.0f));
        }
        if (frame.placement && frame.placement->level == level
            && frame.placement->serial != m_placement_serial) {
            const auto& pose = *frame.placement;
            m_fly.position = pose.position;
            m_fly.yaw = std::atan2(pose.forward[1], pose.forward[0]);
            m_fly.pitch = std::atan2(pose.forward[2], std::hypot(pose.forward[0], pose.forward[1]));
            m_placement_serial = pose.serial;
        }
        m_fly.speed = settings.speed;
        // A suspended window must not jump the free camera on resuming.
        auto controls = frame.controls;
        controls.normalise_movement = true;
        m_fly.update(controls, seconds);
        input.camera.view = m_fly.view();
        input.camera.position = m_fly.position;
        input.camera.target.reset();
        input.camera.target_id = 0;
    }
    m_active = settings.enabled;
    // Culling and PVS follow the drawn camera until it is the game's again, so nothing pops in.
    m_glide.step(
        input.camera.view,
        input.camera.position,
        {.elapsed = frame.since_off, .pivot = frame.pivot, .walls = frame.walls.get()}
    );
    if (m_glide.active()) {
        input.keep_pvs_history = false;
    }
    // The baked visibility is the game camera's: a freecam or its glide back sees everything, so
    // nothing pops as it crosses the grid's cells (inspection shows the game camera's mask).
    if (drawn() && !inspection) {
        input.pvs_bypass = true;
    }
    input.culling_inspection.reset();
    // The UI has five choices: the main view followed by four shadow cascades.
    if (inspection) {
        input.culling_inspection = static_cast<unsigned>(std::clamp(settings.culling_target, 0, 4));
    }
}
}  // namespace openrac::frontend
