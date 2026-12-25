// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A free fly camera with yaw around its up axis and pitch from the local horizon.
// By default, up is +Z and zero yaw looks along +X.

#pragma once

#include "polaris/core/math.h"

namespace openrac::scene {

using renderer::Mat4;
using renderer::Vec3;

// Display-frame movement and look input; up/down are world vertical, forward/back follow the view.
struct FlyControls {
    bool forward = false;  // Move along the view.
    bool back = false;     // Move against the view.
    bool left = false;     // Strafe left.
    bool right = false;    // Strafe right.
    bool up = false;       // Rise straight up.
    bool down = false;     // Sink straight down.
    bool fast = false;     // Fly at kFastFactor times the speed.
    bool slow = false;     // Precision movement takes precedence over the fast modifier.
    bool normalise_movement =
        false;  // Diagonals no faster than one axis; forward follows pitch, up stays vertical.
    // A gamepad's analog movement, -1..1, added to the keys above: forward, right and up positive.
    float ahead = 0.0f;
    float sideways = 0.0f;
    float vertical = 0.0f;
    float look_x = 0.0f;  // mouse movement, pixels (the right stick too, as pixels)
    float look_y = 0.0f;
};

// A gamepad stick's two axes (-1..1) past a round dead zone: 0 inside it, then rising from 0 at its
// edge to 1 at the rim, the direction kept.
void stick_past_dead_zone(float& x, float& y, float dead_zone);

// Fly pose and lens, owned and advanced by the thread drawing the scene.
struct FlyCamera {
    Vec3 position{};        // The eye, in game units.
    float yaw = 0.0f;       // radians
    float pitch = 0.0f;     // radians
    float speed = 20.0f;    // game units a second
    float fov_y = 1.0472f;  // 60 degrees
    float near_z = 0.1f;    // Near clip distance, game units.
    float far_z = 4000.0f;  // Far clip distance, game units.

    // Returns the unit direction defined by yaw and pitch.
    [[nodiscard]] Vec3 forward() const;
    // Returns the world-to-view transform in game axes.
    [[nodiscard]] Mat4 view() const;
    // Returns a reversed-depth lens for the drawable aspect ratio.
    [[nodiscard]] Mat4 projection(float aspect) const;  // reversed depth

    // Applies display-frame input over `seconds`, independently of game simulation ticks.
    void update(const FlyControls& controls, float seconds);
    // Independent look, surface-parallel movement and radial rise/sink.
    void update_on_sphere(const FlyControls& controls, float seconds, const Vec3& centre);

    void use_world_up();

    // Stands back from a box so all of it is in view, looking down at it.
    void frame(const Vec3& low, const Vec3& high);

private:
    [[nodiscard]] Vec3 heading() const;
    void aim(const Vec3& direction, const Vec3& up);
    void look(const FlyControls& controls);

    Vec3 m_up{0, 0, 1};
    Vec3 m_yaw_zero{1, 0, 0};
};

}  // namespace openrac::scene
