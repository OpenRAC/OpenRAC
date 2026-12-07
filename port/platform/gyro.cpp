// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "platform/gyro.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace openrac::platform {
namespace {

Vec3f sub(Vec3f a, Vec3f b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3f min3(Vec3f a, Vec3f b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

Vec3f max3(Vec3f a, Vec3f b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

float largest(Vec3f a) {
    return std::max({std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)});
}

bool finite(Vec3f a) {
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}

float length(Vec3f a) {
    return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
}

// How much of the motion at `speed` goes straight through, the rest smoothed (GyroWiki's soft
// tiered smoothing): none at half the threshold and under, all at the threshold and over.
float direct_share(float speed, float threshold) {
    // With no threshold set, all motion goes straight through.
    if (threshold <= 0.0f) {
        return 1.0f;
    }

    const float low = threshold * 0.5f;

    return std::clamp((speed - low) / (threshold - low), 0.0f, 1.0f);
}

// Applies the dead zone `dead_zone` (a speed) to the turn `yaw`, `pitch`: under it no turn at
// all, over it the turn scaled down so that it starts smoothly. Returns the turn's speed after.
float apply_dead_zone(float& yaw, float& pitch, float dead_zone) {
    float speed = std::sqrt(yaw * yaw + pitch * pitch);

    // A dead zone of 0 leaves the speed as it is.
    if (dead_zone > 0.0f) {
        // Under the dead zone there is no turn at all.
        if (speed <= dead_zone) {
            yaw = pitch = 0.0f;
        } else {
            const float k = (speed - dead_zone) / speed;

            yaw *= k;
            pitch *= k;
        }

        speed = std::sqrt(yaw * yaw + pitch * pitch);
    }

    return speed;
}

}  // namespace

GyroSpace gyro_space_from(const char* text) {
    // No setting given: the default.
    if (text == nullptr) {
        return GyroSpace::Player;
    }

    // "yaw": the turn about the controller's own up axis.
    if (std::strcmp(text, "yaw") == 0) {
        return GyroSpace::Yaw;
    }

    // "roll": the turn about the axis pointing out of the controller.
    if (std::strcmp(text, "roll") == 0) {
        return GyroSpace::Roll;
    }

    // "local": both together.
    if (std::strcmp(text, "local") == 0) {
        return GyroSpace::Local;
    }

    return GyroSpace::Player;
}

GyroButtonAction gyro_button_action_from(const char* text) {
    // "pause": aiming is on until the button is held.
    if (text != nullptr && std::strcmp(text, "pause") == 0) {
        return GyroButtonAction::Pause;
    }

    // "toggle": each press turns aiming on or off.
    if (text != nullptr && std::strcmp(text, "toggle") == 0) {
        return GyroButtonAction::Toggle;
    }

    return GyroButtonAction::Enable;
}

void GyroAim::reset() {
    const GyroOptions options = m_options;

    *this = GyroAim{};
    m_options = options;
}

void GyroAim::button(bool held) {
    // No button chosen: aiming is always on.
    if (m_options.button < 0) {
        m_button_on = true;
        m_button_was = held;
        return;
    }

    const bool was_on = m_button_on;

    // Turn the button's state into aiming on or off, as the player chose.
    switch (m_options.button_action) {
        case GyroButtonAction::Enable:
            m_button_on = held;
            break;
        case GyroButtonAction::Pause:
            m_button_on = !held;
            break;
        case GyroButtonAction::Toggle:
            // Only the moment of the press flips it, not the hold.
            if (held && !m_button_was) {
                m_toggled = !m_toggled;
            }

            m_button_on = m_toggled;
            break;
    }

    m_button_was = held;

    // Turned on or off: the smoothing starts afresh, no motion from before carries on.
    if (was_on != m_button_on) {
        m_smooth_yaw = m_smooth_pitch = 0.0f;
    }
}

void GyroAim::accel(Vec3f a) {
    // A broken sample (a driver's NaN) would stay in the gravity estimate for good.
    if (!finite(a)) {
        return;
    }

    m_last_accel = a;

    // The first sample is the gravity estimate until there are more to average.
    if (!m_has_gravity) {
        m_gravity = a;
        m_has_gravity = true;
        return;
    }

    // A plain low pass: the way up changes slowly, a shake of the hand quickly.
    constexpr float kStep = 1.0f / 250.0f;  // about a sample of a pad's 250 a second
    const float k = 1.0f - std::exp(-kStep / kGravitySeconds);

    m_gravity.x += (a.x - m_gravity.x) * k;
    m_gravity.y += (a.y - m_gravity.y) * k;
    m_gravity.z += (a.z - m_gravity.z) * k;
}

void GyroAim::learn_offset(Vec3f rate, Vec3f accel, float dt) {
    // A new window starts: its sums begin from this sample.
    if (m_count == 0) {
        m_sum = {};
        m_min = m_max = rate;
        m_accel_min = m_accel_max = accel;
        m_still = 0.0f;
    }

    m_sum.x += rate.x;
    m_sum.y += rate.y;
    m_sum.z += rate.z;
    m_min = min3(m_min, rate);
    m_max = max3(m_max, rate);
    m_accel_min = min3(m_accel_min, accel);
    m_accel_max = max3(m_accel_max, accel);
    ++m_count;
    m_still += dt;

    const bool moved =
        largest(sub(m_max, m_min)) > kStillSpread
        || (m_has_gravity && largest(sub(m_accel_max, m_accel_min)) > kStillAccelSpread);

    // The controller moved during the window: start a new one.
    if (moved) {
        m_count = 0;
        return;
    }

    // Not still for long enough yet: keep gathering.
    if (m_still < kStillSeconds) {
        return;
    }

    const float n = static_cast<float>(m_count);
    const Vec3f mean{m_sum.x / n, m_sum.y / n, m_sum.z / n};

    m_count = 0;

    // A mean this far from zero is a slow turn, not the sensor's offset.
    if (largest(mean) > kMaxOffset) {
        return;
    }

    // The first time, the mean; then halfway there, so one odd window does not throw it.
    if (!m_has_offset) {
        m_offset = mean;
        m_has_offset = true;
    } else {
        m_offset.x += (mean.x - m_offset.x) * 0.5f;
        m_offset.y += (mean.y - m_offset.y) * 0.5f;
        m_offset.z += (mean.z - m_offset.z) * 0.5f;
    }
}

float GyroAim::turn_left(Vec3f v) const {
    float yaw = v.y;

    // Pick the axis the player turns about, as the options choose.
    switch (m_options.space) {
        case GyroSpace::Yaw:
            yaw = v.y;
            break;
        case GyroSpace::Roll:
            yaw = v.z;
            break;
        case GyroSpace::Local:
            yaw = v.y + v.z;
            break;
        case GyroSpace::Player: {
            const float g = length(m_gravity);

            // No reliable way up is known yet.
            if (!m_has_gravity || g < 1.0f) {
                yaw = v.y;  // no accelerometer: as Yaw
                break;
            }

            // The turn about the way up, in the controller's y-z plane, a little relaxed so that a
            // controller held tilted still turns fully (GyroWiki's player space).
            const float world = (v.y * m_gravity.y + v.z * m_gravity.z) / g;
            const float most = std::sqrt(v.y * v.y + v.z * v.z);
            yaw = std::copysign(std::min(std::fabs(world) * kRelax, most), world);
            break;
        }
    }

    return yaw;
}

void GyroAim::smooth(float& yaw, float& pitch, float speed, float dt) {
    const float direct = direct_share(speed, m_options.smoothing);

    // Part of the motion goes through the short average; all of it at full speed clears it.
    if (direct < 1.0f) {
        const float k = 1.0f - std::exp(-dt / kSmoothingSeconds);

        m_smooth_yaw += (yaw * (1.0f - direct) - m_smooth_yaw) * k;
        m_smooth_pitch += (pitch * (1.0f - direct) - m_smooth_pitch) * k;
        yaw = yaw * direct + m_smooth_yaw;
        pitch = pitch * direct + m_smooth_pitch;
    } else {
        m_smooth_yaw = m_smooth_pitch = 0.0f;
    }
}

void GyroAim::gyro(Vec3f rate, std::uint64_t ns) {
    // A broken sample (a driver's NaN) would stay in the offset and the smoothing for good.
    if (!finite(rate)) {
        return;
    }

    float dt = 0.0f;

    // The time since the last sample; none for the first, or a clock that went back.
    if (m_has_last && ns > m_last_ns) {
        dt = static_cast<float>(static_cast<double>(ns - m_last_ns) * 1e-9);
    }

    m_last_ns = ns;
    m_has_last = true;

    // A first sample, or a gap too long to be one step (a pause, a reconnect): no motion counted.
    if (dt <= 0.0f || dt > kMaxStep) {
        return;
    }

    // Learn the sensor's offset while the controller lies still.
    if (m_options.auto_calibrate) {
        learn_offset(rate, m_last_accel, dt);
    }

    const Vec3f v = sub(rate, m_offset);

    // The turn left (about the way up) and up.
    float yaw = turn_left(v);
    float pitch = v.x;

    // Aiming is off: the motion is dropped and the smoothing starts over.
    if (!aiming()) {
        m_smooth_yaw = m_smooth_pitch = 0.0f;
        return;
    }

    // The dead zone, by speed: what is over it is scaled down so the turn starts smoothly.
    const float speed = apply_dead_zone(yaw, pitch, m_options.dead_zone);

    // The smallest motion through a short average (hand shake), the rest straight through.
    smooth(yaw, pitch, speed, dt);

    const float sx = std::max(m_options.sensitivity_x, 0.0f) * (m_options.invert_x ? -1.0f : 1.0f);
    const float sy = std::max(m_options.sensitivity_y, 0.0f) * (m_options.invert_y ? -1.0f : 1.0f);

    m_yaw += yaw * sx * dt;
    m_pitch += pitch * sy * dt;
}

}  // namespace openrac::platform
