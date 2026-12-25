// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A camera that glides from a held pose into a moving target camera and ends exactly on it.

#pragma once

#include <array>
#include <optional>

#include "polaris/core/math.h"
#include "polaris/features/scene/camera_walls.h"

namespace openrac::scene {

using renderer::Mat4;
using renderer::Vec3;

// A unit quaternion (x, y, z, w).
using Quat = std::array<float, 4>;

// 0 at 0, 1 at 1, with flat ends (6t^5 - 15t^4 + 10t^3); t is clamped to 0..1.
float smootherstep(float t);

// The glide's ease (cubic Bezier 0.35, 0, 0.25, 1): soft start, slow end. t is clamped to 0..1.
float glide_ease(float t);

// The rotation of a world-to-view matrix, as a unit quaternion (axes made orthonormal first).
Quat view_rotation(const Mat4& view);

// The world-to-view matrix of an eye at `position` turned by `rotation`.
Mat4 view_from(const Quat& rotation, const Vec3& position);

// Spherical blend from `a` to `b` along the shorter way round.
Quat slerp(Quat a, const Quat& b, float t);

// The point `t` of the way from `from` to `to`, turning sideways round `pivot`. With `long_way`,
// it goes round the other side.
Vec3 arc(const Vec3& from, const Vec3& to, const Vec3& pivot, float t, bool long_way = false);

// What a glide step knows of the frame besides the target camera.
struct GlideScene {
    float elapsed = 0;                   // display seconds since the start
    std::optional<Vec3> pivot;           // the hero's chest: the eye swings round it, looking at it
    const CameraWalls* walls = nullptr;  // the level's walls: the path keeps out of them
};

// A glide from a held pose into a moving target camera. With a pivot it swings round it, picks the
// path with the fewest walls and banks a little in turns. It ends exactly on the target.
class CameraGlide {
public:
    // Starts from `view` and `position` over `seconds` (a glide under a frame ends at once).
    void start(const Mat4& view, const Vec3& position, float seconds);

    // Stops the glide where it is.
    void cancel() { m_active = false; }

    // True while a glide is running.
    [[nodiscard]] bool active() const { return m_active; }

    // Blends `view` and `position` (the target's, this frame) from the held pose. At the end both
    // are left as the target's, and the glide stops.
    void step(Mat4& view, Vec3& position, const GlideScene& scene);

private:
    // The eye at eased time `e` toward `to`, on the chosen path.
    [[nodiscard]] Vec3 path(const Vec3& to, const std::optional<Vec3>& pivot, float e) const;
    // The heading turn of the swing toward `to` round `pivot`, the same way round as `m_turn`.
    [[nodiscard]] float turn_to(const Vec3& to, const Vec3& pivot) const;
    // Chooses the lift and the side of the swing toward `to` that the walls block least.
    void plan(const Vec3& to, const GlideScene& scene);

    // One step's timing: the eased progress and the weights of the extras.
    struct Frame {
        float dt = 0;      // display seconds since the last step, clamped to 0..0.1
        float t = 0;       // the glide's linear progress, 0..1
        float e = 0;       // `t` eased by glide_ease
        float middle = 0;  // sin(pi * e): whole in the middle, gone at both ends
        float fade = 0;    // 1, fading to 0 over the last fifth
        float grow = 0;    // 0, growing to 1 over the first eased third
    };

    // Fixes the pivot at its first sight, plans the path once and follows the target's turn.
    void begin_step(const Vec3& position, const GlideScene& scene);
    // Returns the timing of the step at `elapsed` display seconds, and records it as the last.
    Frame frame_at(float elapsed);
    // Pulls `eye` in toward the pivot past the first wall between them, eased in `m_reach`.
    void keep_off_walls(Vec3& eye, const GlideScene& scene, const Frame& frame);
    // Returns the rotation slerped from the held pose to `view`'s, leaning to look at the pivot.
    [[nodiscard]] Quat look_turn(
        const Mat4& view, const Vec3& eye, const GlideScene& scene, const Frame& frame
    ) const;
    // Returns `blended` rolled a little into the heading's turn, eased in `m_roll`.
    Mat4 bank(Mat4 blended, const Frame& frame);

    Quat m_rotation{0, 0, 0, 1};  // The held pose's rotation.
    Vec3 m_position{};            // The held pose's eye position.
    float m_seconds = 0;          // The glide's length in display seconds.
    bool m_active = false;        // True while the glide runs.
    bool m_planned = false;       // True once plan has chosen the path.
    float m_lift = 0;             // units the path rises over the pivot at its middle
    float m_turn = 0;             // radians the heading turns round the pivot, signed
    Vec3 m_pivot{};               // the pivot at the start
    bool m_has_pivot = false;     // True once m_pivot is set.
    float m_reach = 1;       // the eye's distance from the pivot allowed by walls, eased (0..1)
    float m_roll = 0;        // radians, eased
    float m_yaw = 0;         // the last step's heading
    float m_last = 0;        // the last step's elapsed seconds
    bool m_has_yaw = false;  // True once m_yaw is set.
};

}  // namespace openrac::scene
