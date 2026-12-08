// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A camera that glides from a held pose into a moving target camera and ends exactly on it.

#pragma once

#include <array>
#include <optional>

#include "renderer/math.h"
#include "scene/camera_walls.h"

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
    bool active() const { return m_active; }

    // Blends `view` and `position` (the target's, this frame) from the held pose. At the end both
    // are left as the target's, and the glide stops.
    void step(Mat4& view, Vec3& position, const GlideScene& scene);

private:
    // The eye at eased time `e` toward `to`, on the chosen path.
    Vec3 path(const Vec3& to, const std::optional<Vec3>& pivot, float e) const;
    // The heading turn of the swing toward `to` round `pivot`, the same way round as `m_turn`.
    float turn_to(const Vec3& to, const Vec3& pivot) const;
    // Chooses the lift and the side of the swing toward `to` that the walls block least.
    void plan(const Vec3& to, const GlideScene& scene);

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
