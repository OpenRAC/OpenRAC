// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owned camera-tool inputs cross the render handoff; controller state belongs to its render owner.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "renderer/renderer.h"
#include "scene/camera_glide.h"
#include "scene/fly_camera.h"

namespace openrac::frontend {
// Ordinary freecam follows its own visibility; inspection follows the live game camera.
enum class CameraDebugMode : std::uint8_t {
    FreeLook,
    CullingInspection
};

// How the view goes back to the game's camera when the freecam turns off.
enum class CameraReturn : std::uint8_t {
    Glide,  // Blends into the game's camera over `return_seconds`.
    Jump    // Switches at once.
};

// Developer-only switches, kept out of saved player graphics settings.
struct CameraDebugSettings {
    bool enabled = false;                              // Fly independently of the game camera.
    CameraDebugMode mode = CameraDebugMode::FreeLook;  // Inspection is explicitly selected.
    int culling_target = 0;  // Main camera (0), or shadow cascade 1-4, nearest to farthest.
    float speed = 20;        // World units per second; Shift multiplies this by four.
    CameraReturn return_mode = CameraReturn::Glide;
    float return_seconds = 3;    // 0.5 to 5.
    float face_distance = 2.5f;  // Face the hero: units in front of him.
    float face_height = 1.0f;    // Face the hero: units above his feet, the eye and the aim.
};

// Face the hero: an eye `distance` in front of a hero at `hero` facing `yaw` (radians about Z, 0
// along +X), `height` above his feet, looking back at him at that height.
void face_hero(
    const scene::Vec3& hero,
    float yaw,
    float distance,
    float height,
    scene::Vec3& position,
    scene::Vec3& forward
);

// A requested view stays in snapshots until superseded, so dropped frames cannot lose it.
struct CameraDebugPlacement {
    int level;
    scene::Vec3 position;
    scene::Vec3 forward;
    std::uint64_t serial;
    std::optional<int> lighting = std::nullopt;  // Probe view override for this review session.
};

// Window-thread input copied into each bounded scene snapshot, including paused frames.
struct CameraDebugFrame {
    CameraDebugSettings settings;
    scene::FlyControls controls;
    float seconds = 0;   // Display-frame elapsed time, not simulation ticks.
    bool reset = false;  // Reseed from the game's current camera on this frame.
    std::optional<CameraDebugPlacement> placement;
    // Display seconds since the freecam last turned off (large when it never did): the glide's
    // clock, so a slow or dropped frame cannot stall it.
    float since_off = 1e9f;
    std::optional<scene::Vec3> pivot;  // The hero's chest: a glide back swings round it.
    std::shared_ptr<const scene::CameraWalls> walls;  // The level's walls: a glide keeps out.

    std::optional<int> review_lighting_for(int level) const {
        return settings.enabled && placement && placement->level == level ? placement->lighting
                                                                          : std::nullopt;
    }
};

// No SDL, ImGui or game RAM access; only the render owner updates these persistent poses.
class DebugCamera {
public:
    // Updates the displayed view and optional game culling camera; level travel resets free flight.
    // Turned off with Return: Glide, the view blends from the last freecam pose into each frame's
    // game camera; travel, a reset or turning it on again ends the glide.
    void apply(renderer::FrameInput& input, const CameraDebugFrame& frame, int level);

    // The last applied view was the freecam's or part of a glide, not the game's own.
    bool drawn() const { return m_active || m_glide.active(); }

private:
    scene::FlyCamera m_fly;      // Shared free-flight movement used by the level viewer.
    scene::CameraGlide m_glide;  // The way back to the game's camera.
    bool m_active = false;       // Whether the fly pose was initialised for this activation.
    int m_level = -1;        // Prevents stale poses from surviving level travel.
    std::uint64_t m_placement_serial = 0;
};
}  // namespace openrac::frontend
