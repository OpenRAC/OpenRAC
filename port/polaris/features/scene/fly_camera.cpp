// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// FlyCamera movement and view construction shared by the viewer and in-game Freecam.

#include "polaris/features/scene/fly_camera.h"

#include <algorithm>
#include <cmath>

namespace openrac::scene {

namespace {

// The world's up axis: the game is Z up.
constexpr Vec3 kUp{0.0f, 0.0f, 1.0f};
constexpr Vec3 kForward{1, 0, 0};
constexpr float kLookSpeed = 0.003f;  // radians a pixel
constexpr float kMaxPitch = 1.55f;    // just short of straight up or down
// The speed multiplier while the fast modifier is held.
constexpr float kFastFactor = 4.0f;
constexpr float kSlowFactor = 0.25f;  // Precision movement while Ctrl is held.

Vec3 input_axes(const FlyControls& c) {
    return {
        std::clamp(float(c.forward) - float(c.back) + c.ahead, -1.f, 1.f),
        std::clamp(float(c.right) - float(c.left) + c.sideways, -1.f, 1.f),
        std::clamp(float(c.up) - float(c.down) + c.vertical, -1.f, 1.f)
    };
}

float speed_scale(const FlyControls& c) {
    if (c.slow) {
        return kSlowFactor;
    }

    return c.fast ? kFastFactor : 1.f;
}

}  // namespace

Vec3 FlyCamera::heading() const {
    const auto left = renderer::cross(m_up, m_yaw_zero);
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);

    return {
        m_yaw_zero[0] * c + left[0] * s,
        m_yaw_zero[1] * c + left[1] * s,
        m_yaw_zero[2] * c + left[2] * s
    };
}

Vec3 FlyCamera::forward() const {
    const auto horizontal = heading();
    const float c = std::cos(pitch);
    const float s = std::sin(pitch);

    return {
        horizontal[0] * c + m_up[0] * s,
        horizontal[1] * c + m_up[1] * s,
        horizontal[2] * c + m_up[2] * s
    };
}

// Builds the same rigid view for viewer and in-game inspection.
Mat4 FlyCamera::view() const {
    return renderer::look_along(position, forward(), m_up);
}

// Uses the renderer's reversed-depth lens.
Mat4 FlyCamera::projection(float aspect) const {
    return renderer::perspective_reversed(fov_y, aspect, near_z, far_z);
}

void FlyCamera::aim(const Vec3& direction, const Vec3& up) {
    m_up = up;
    const auto reference = std::abs(up[0]) < .9f ? kForward : Vec3{0, 1, 0};
    const auto left = renderer::normalize(renderer::cross(up, reference));

    m_yaw_zero = renderer::cross(left, up);
    yaw = std::atan2(renderer::dot(direction, left), renderer::dot(direction, m_yaw_zero));
    pitch = std::clamp(
        std::asin(std::clamp(renderer::dot(direction, up), -1.f, 1.f)), -kMaxPitch, kMaxPitch
    );
}

void FlyCamera::use_world_up() {
    if (m_up != kUp || m_yaw_zero != kForward) {
        aim(forward(), kUp);
    }
}

void FlyCamera::look(const FlyControls& c) {
    yaw -= c.look_x * kLookSpeed;
    pitch = std::clamp(pitch - c.look_y * kLookSpeed, -kMaxPitch, kMaxPitch);
}

// Advances independently of simulation ticks using the caller's elapsed display time.
void FlyCamera::update(const FlyControls& c, float seconds) {
    look(c);
    const Vec3 f = forward();
    const Vec3 r = renderer::normalize(renderer::cross(f, m_up));
    Vec3 move{};

    const auto [ahead, sideways, vertical] = input_axes(c);

    // Mix the three inputs along the view, its right and world up.
    for (unsigned axis = 0; axis < 3; ++axis) {
        move[axis] = f[axis] * ahead + r[axis] * sideways + m_up[axis] * vertical;
    }

    // The in-game freecam keeps combined movement at the selected speed; a partly pushed stick
    // flies slower, as far as it is pushed.
    if (c.normalise_movement && renderer::dot(move, move) > 0) {
        const float pushed =
            std::min(1.0f, std::sqrt(ahead * ahead + sideways * sideways + vertical * vertical));
        move = renderer::normalize(move);

        // Scale the unit direction back down by how far the inputs are pushed.
        for (unsigned axis = 0; axis < 3; ++axis) {
            move[axis] *= pushed;
        }
    }

    const float step = speed * seconds * speed_scale(c);

    // Move the eye by this frame's step.
    for (int i = 0; i < 3; ++i) {
        position[i] += move[i] * step;
    }
}

void FlyCamera::update_on_sphere(const FlyControls& c, float seconds, const Vec3& centre) {
    constexpr float kMinimumRadius = .8f;
    const Vec3 offset{position[0] - centre[0], position[1] - centre[1], position[2] - centre[2]};
    const float radius = std::sqrt(renderer::dot(offset, offset));

    if (radius > 0) {
        const auto radial_up = renderer::normalize(offset);

        if (renderer::dot(radial_up, m_up) < .999999f) {
            aim(forward(), radial_up);
        }
    }

    look(c);

    const auto [ahead, sideways, vertical] = input_axes(c);
    const float input_length = std::hypot(ahead, sideways, vertical);
    const float step = speed * seconds * speed_scale(c) / std::max(1.f, input_length);
    const float travel = std::hypot(ahead, sideways) * step;

    if (travel > 0) {
        const auto horizontal = heading();
        const auto right = renderer::cross(horizontal, m_up);

        const auto tangent = renderer::normalize(
            Vec3{
                horizontal[0] * ahead + right[0] * sideways,
                horizontal[1] * ahead + right[1] * sideways,
                horizontal[2] * ahead + right[2] * sideways
            }
        );
        const float angle = travel / std::max(kMinimumRadius, radius);
        const float sine = std::sin(angle);
        const float cosine = std::cos(angle);
        const float along = renderer::dot(m_yaw_zero, tangent);
        Vec3 new_up{};
        Vec3 new_reference{};

        // Carry the heading frame along the same great-circle rotation as the eye.
        for (unsigned axis = 0; axis < 3; ++axis) {
            new_up[axis] = m_up[axis] * cosine + tangent[axis] * sine;
            new_reference[axis] =
                m_yaw_zero[axis] + along * (tangent[axis] * (cosine - 1.f) - m_up[axis] * sine);
        }

        m_up = renderer::normalize(new_up);
        m_yaw_zero =
            renderer::cross(renderer::normalize(renderer::cross(m_up, new_reference)), m_up);
    }

    if (travel > 0 || step * vertical != 0 || radius == 0) {
        const float height = std::max(kMinimumRadius, radius + vertical * step);

        for (unsigned axis = 0; axis < 3; ++axis) {
            position[axis] = centre[axis] + m_up[axis] * height;
        }
    }
}

void stick_past_dead_zone(float& x, float& y, float dead_zone) {
    const float length = std::sqrt(x * x + y * y);

    // A stick resting inside the dead zone counts as centred.
    if (length <= dead_zone) {
        x = y = 0.0f;
        return;
    }

    const float scale = std::min(1.0f, (length - dead_zone) / (1.0f - dead_zone)) / length;

    x *= scale;
    y *= scale;
}

// Fits a complete exported level when the standalone viewer starts.
void FlyCamera::frame(const Vec3& low, const Vec3& high) {
    const Vec3 centre{(low[0] + high[0]) / 2, (low[1] + high[1]) / 2, (low[2] + high[2]) / 2};
    const Vec3 size{high[0] - low[0], high[1] - low[1], high[2] - low[2]};
    const float radius = std::max(5.0f, std::sqrt(renderer::dot(size, size)) / 2.0f);

    yaw = 0.785398f;     // looking along +X +Y
    pitch = -0.523599f;  // 30 degrees down
    const Vec3 f = forward();
    const float distance = radius / std::tan(fov_y / 2.0f);

    // Back the eye away from the centre along the view until the box fits the lens.
    for (int i = 0; i < 3; ++i) {
        position[i] = centre[i] - f[i] * distance;
    }

    far_z = std::max(far_z, distance + radius * 2.0f);
    speed = std::max(10.0f, radius / 8.0f);
}

}  // namespace openrac::scene
