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

// The glide's ease, 0 at 0 and 1 at 1: a soft start, most of the way early, then a long, slow
// settle into the end (the cubic Bezier 0.35, 0, 0.25, 1). t is clamped to 0..1.
float glide_ease(float t);

// The rotation of a world-to-view matrix, as a unit quaternion. Its axes are made orthonormal
// first, so a slightly skewed view still gives a clean rotation.
Quat view_rotation(const Mat4& view);

// The world-to-view matrix of an eye at `position` turned by `rotation`.
Mat4 view_from(const Quat& rotation, const Vec3& position);

// Spherical blend from `a` to `b` along the shorter way round.
Quat slerp(Quat a, const Quat& b, float t);

// The point `t` of the way from `from` to `to` on an arc round the vertical through `pivot`: the
// heading turns, the distance out and the height change evenly (two ends straight above or below
// go over the top). With `long_way`, it goes round the other side.
Vec3 arc(const Vec3& from, const Vec3& to, const Vec3& pivot, float t, bool long_way = false);

// What a glide step knows of the frame besides the target camera.
struct GlideScene {
    float elapsed = 0;                   // display seconds since the start
    std::optional<Vec3> pivot;           // the hero's chest: the eye swings round it, looking at it
    const CameraWalls* walls = nullptr;  // the level's walls: the path keeps out of them
};

// One glide: started from a pose, then stepped each display frame toward that frame's target.
// With a pivot it picks, at its first step, the path round the pivot with the fewest walls in the
// way (the plain swing sideways, round the other side, or lifted over); each step keeps the eye on the pivot's side of any
// wall, and it banks a little into its turns. All of that fades out before the end, which is the
// target exactly.
class CameraGlide {
public:
    // Starts from `view` and `position` over `seconds` (a glide under a frame ends at once).
    void start(const Mat4& view, const Vec3& position, float seconds);

    void cancel() { m_active = false; }

    bool active() const { return m_active; }

    // Blends `view` and `position` (the target's, this frame) from the held pose. At the end both
    // are left as the target's, and the glide stops.
    void step(Mat4& view, Vec3& position, const GlideScene& scene);

private:
    // The eye at eased time `e` toward `to`, on the chosen path.
    Vec3 path(const Vec3& to, const std::optional<Vec3>& pivot, float e) const;
    // The heading turn of the swing toward `to` round `pivot`, the same way round as `m_turn`.
    float turn_to(const Vec3& to, const Vec3& pivot) const;
    void plan(const Vec3& to, const GlideScene& scene);

    Quat m_rotation{0, 0, 0, 1};
    Vec3 m_position{};
    float m_seconds = 0;
    bool m_active = false;
    bool m_planned = false;
    float m_lift = 0;         // units the path rises over the pivot at its middle
    float m_turn = 0;         // radians the heading turns round the pivot, signed
    Vec3 m_pivot{};           // the pivot at the start
    bool m_has_pivot = false;
    float m_reach = 1;        // the eye's distance from the pivot allowed by walls, eased (0..1)
    float m_roll = 0;         // radians, eased
    float m_yaw = 0;          // the last step's heading
    float m_last = 0;         // the last step's elapsed seconds
    bool m_has_yaw = false;
};

}  // namespace openrac::scene
