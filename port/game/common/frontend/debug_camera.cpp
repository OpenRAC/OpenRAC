// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Render-owned free flight and live game-camera culling, applied after the captured camera guard.
#include "game/common/debug_camera.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace openrac::frontend {
namespace {
// The fly camera's look speed, so photo mode's orbit turns as its free flight does
// (scene/fly_camera.cpp).
constexpr float kLookRadiansPerPixel = 0.003f;
constexpr float kMaxPitch = 1.55f;      // radians: just short of straight up or down
constexpr float kOrbitTurnRate = 1.6f;  // radians a second for a full sideways push
constexpr float kNearestOrbit = 0.8f;   // game units: the closest the eye comes to the pivot
constexpr float kWallMargin = 0.3f;     // game units kept between the eye and a wall
constexpr float kFastFactor = 4.0f;     // Shift or R1, as in free flight
constexpr float kSlowFactor = 0.25f;    // Ctrl or L1, as in free flight
constexpr float kGoSeconds = 0.9f;      // the glide to a saved view

// Photo mode's camera as last drawn (DebugCamera::drawn_photo_pose).
std::mutex g_pose_mutex;
PhotoPose g_pose;
std::optional<scene::Vec3> g_game_eye;  // The game's own camera, last drawn (g_pose_mutex).

// The turn from `a` to `b` the short way round, in radians.
float turn_between(float a, float b) {
    // A full turn, 2 pi radians.
    return std::remainder(b - a, 6.2831853f);
}

// Soft at both ends (smootherstep).
float smoother(float t) {
    // Ken Perlin's smootherstep, 6t^5 - 15t^4 + 10t^3, in Horner form.
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

// Returns `a` less `b`, axis by axis.
scene::Vec3 minus(const scene::Vec3& a, const scene::Vec3& b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

// Returns the length of `v`.
float length(const scene::Vec3& v) {
    return std::sqrt(renderer::dot(v, v));
}

// The point `t` of the way from `a` to `b`.
scene::Vec3 along(const scene::Vec3& a, const scene::Vec3& b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

// Where the eye gets going from `from` to `to`: short of the first wall by kWallMargin.
scene::Vec3 stop_at_wall(
    const scene::CameraWalls* walls, const scene::Vec3& from, const scene::Vec3& to
) {
    const float distance = length(minus(to, from));

    // No walls, or no move: nothing can be in the way.
    if (walls == nullptr || distance <= 0) {
        return to;
    }

    const float clear = walls->clear(from, to);

    // The whole way is clear.
    if (clear >= 1) {
        return to;
    }

    return along(from, to, std::max(0.0f, clear - kWallMargin / distance));
}

// The orbit's eye: `distance` back from `centre` along `forward`, short of the first wall.
scene::Vec3 orbit_eye(
    const scene::CameraWalls* walls,
    const scene::Vec3& centre,
    const scene::Vec3& forward,
    float distance
) {
    const scene::Vec3 eye{
        centre[0] - forward[0] * distance,
        centre[1] - forward[1] * distance,
        centre[2] - forward[2] * distance,
    };

    return stop_at_wall(walls, centre, eye);
}

// `view` turned about its own forward axis: the picture turns clockwise by `roll` radians.
renderer::Mat4 rolled(const renderer::Mat4& view, float roll) {
    const float c = std::cos(roll);
    const float s = std::sin(roll);
    // Column-major (math.h): a turn of view space's x and y, the axis left alone.
    const renderer::Mat4 turn{c, -s, 0, 0, s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    return renderer::multiply(turn, view);
}

// A control's push from its keys and its stick together, -1 to 1.
float push(bool more, bool less, float stick) {
    return std::clamp(static_cast<float>(more) - static_cast<float>(less) + stick, -1.0f, 1.0f);
}
}  // namespace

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
    // A frame's time is held to a tenth of a second, so a stall does not throw the camera far.
    const float seconds = std::clamp(frame.seconds, 0.0f, .1f);

    // Turning the freecam on stops a glide back; turning it off with Glide chosen starts one.
    if (settings.enabled) {
        m_glide.cancel();
    } else if (m_active && settings.return_mode == CameraReturn::Glide) {
        m_glide.start(m_fly.view(), m_fly.position, settings.return_seconds);
    }

    const bool inspection = settings.enabled && settings.mode == CameraDebugMode::CullingInspection;

    input.keep_pvs_history = !settings.enabled || inspection;
    input.culling_camera.reset();

    // The game's own camera drawn: noted for photo mode's start.
    if (!settings.enabled) {
        const std::scoped_lock lock(g_pose_mutex);

        g_game_eye = input.camera.position;
    }

    // Preserve the live gameplay or cutscene camera before replacing the displayed view.
    if (inspection) {
        input.culling_camera = input.camera;
    }

    // The freecam or photo mode replaces the drawn camera.
    if (settings.enabled) {
        // The first frame of free flight starts where the game's camera is, looking where it looks.
        if (!m_active) {
            m_fly.position = input.camera.position;
            const auto& view = input.camera.view;

            // Elements 2, 6 and 10 (column-major) are the view's third row: the camera's back axis.
            m_fly.yaw = std::atan2(-view[6], -view[2]);
            m_fly.pitch = std::asin(std::clamp(-view[10], -1.0f, 1.0f));
        }

        // A placement for this level, not yet applied, moves the camera there once.
        if (frame.placement && frame.placement->level == level
            && frame.placement->serial != m_placement_serial) {
            const auto& pose = *frame.placement;

            m_fly.position = pose.position;
            m_fly.yaw = std::atan2(pose.forward[1], pose.forward[0]);
            m_fly.pitch = std::atan2(pose.forward[2], std::hypot(pose.forward[0], pose.forward[1]));
            m_placement_serial = pose.serial;
        }

        m_fly.speed = settings.speed;

        // Photo mode moves the pose its own way and changes the lens; the freecam only flies.
        if (frame.photo) {
            apply_photo(input, frame, seconds);
        } else {
            // A suspended window must not jump the free camera on resuming.
            auto controls = frame.controls;

            controls.normalise_movement = true;
            m_fly.update(controls, seconds);
            input.camera.view = m_fly.view();
            input.camera.position = m_fly.position;
        }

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

    // While the camera glides back, the PVS history of the game's camera is not kept.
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

// Orbit turns the eye round the hero's chest and pulls it nearer or further; free flight flies as
// the freecam does. The pivot's limit and the walls hold the eye back after either.
void DebugCamera::apply_photo(
    renderer::FrameInput& input, const CameraDebugFrame& frame, float seconds
) {
    const PhotoView& photo = *frame.photo;
    const scene::FlyControls& c = frame.controls;
    const scene::CameraWalls* walls = photo.walls ? frame.walls.get() : nullptr;

    // A new start begins at the hero's chest; a switch to orbit keeps the centre where it was.
    if (photo.serial != m_photo_serial) {
        m_orbit_height = 0;
        m_go_t = 1;
    }

    scene::Vec3 centre{photo.pivot[0], photo.pivot[1], photo.pivot[2] + m_orbit_height};

    // A saved view asked for: the glide there begins where the camera is, and a switch to orbit
    // that comes with it does not re-aim.
    if (photo.go_to && photo.go_serial != m_go_serial) {
        m_go_serial = photo.go_serial;
        m_go_from = {
            m_fly.position, m_fly.yaw, m_fly.pitch, m_orbit_distance, m_orbit_height, m_photo_orbit
        };
        m_go_to = *photo.go_to;
        m_go_t = 0;

        // Held to this start's limit, so the glide does not end in a jump.
        if (photo.limit > 0) {
            m_go_to.orbit_distance = std::clamp(m_go_to.orbit_distance, kNearestOrbit, photo.limit);
            m_go_to.orbit_height = std::clamp(m_go_to.orbit_height, -photo.limit, photo.limit);
            const scene::Vec3 out = minus(m_go_to.position, photo.pivot);
            const float reach = length(out);

            // Past the limit's sphere: on it.
            if (reach > photo.limit) {
                m_go_to.position = along(photo.pivot, m_go_to.position, photo.limit / reach);
            }
        }

        m_photo_orbit = photo.orbit;
    }

    // A new start, or a switch to orbit, aims an orbit at the centre from where it is. Free flight
    // keeps the view it starts from: a cutscene's own framing, wherever the hero is.
    if (photo.serial != m_photo_serial || (photo.orbit && !m_photo_orbit)) {
        const scene::Vec3 to = minus(centre, m_fly.position);

        m_orbit_distance = std::max(kNearestOrbit, length(to));

        // Only an orbit turns to its centre.
        if (photo.orbit) {
            m_fly.yaw = std::atan2(to[1], to[0]);
            m_fly.pitch = std::asin(std::clamp(to[2] / m_orbit_distance, -1.0f, 1.0f));
        }

        m_photo_serial = photo.serial;
    }

    m_photo_orbit = photo.orbit;
    bool limited = false;

    // Gliding to a saved view: the controls wait. Orbiting, the eye swings round the centre;
    // flying, it goes straight.
    if (m_go_t < 1) {
        m_go_t = std::min(1.0f, m_go_t + seconds / kGoSeconds);
        const float t = smoother(m_go_t);

        m_fly.yaw = m_go_from.yaw + turn_between(m_go_from.yaw, m_go_to.yaw) * t;
        m_fly.pitch = m_go_from.pitch + (m_go_to.pitch - m_go_from.pitch) * t;
        m_orbit_distance =
            m_go_from.orbit_distance + (m_go_to.orbit_distance - m_go_from.orbit_distance) * t;
        m_orbit_height =
            m_go_from.orbit_height + (m_go_to.orbit_height - m_go_from.orbit_height) * t;

        // Orbit: the eye from the swing's angles; flight: on the line between the places.
        if (photo.orbit) {
            centre = {photo.pivot[0], photo.pivot[1], photo.pivot[2] + m_orbit_height};
            m_fly.position = orbit_eye(walls, centre, m_fly.forward(), m_orbit_distance);
        } else {
            m_fly.position = along(m_go_from.position, m_go_to.position, t);
        }
    } else if (photo.orbit) {
        // Orbit: the look and a sideways push turn the eye round the centre, ahead brings it
        // nearer, up and down raise the centre.
        float factor = c.fast ? kFastFactor : 1.0f;

        // Precision wins when both speed modifiers are held, as in free flight.
        if (c.slow) {
            factor = kSlowFactor;
        }

        const float step = m_fly.speed * factor * seconds;

        m_fly.yaw += push(c.right, c.left, c.sideways) * kOrbitTurnRate * seconds;
        m_fly.yaw -= c.look_x * kLookRadiansPerPixel;
        m_fly.pitch =
            std::clamp(m_fly.pitch - c.look_y * kLookRadiansPerPixel, -kMaxPitch, kMaxPitch);
        m_orbit_distance = std::max(
            kNearestOrbit, m_orbit_distance - push(c.forward, c.back, c.ahead) * step - photo.nearer
        );
        m_orbit_height += push(c.up, c.down, c.vertical) * step;

        // The limit holds both the distance and the centre's rise.
        if (photo.limit > 0) {
            limited = m_orbit_distance > photo.limit || std::abs(m_orbit_height) > photo.limit;
            m_orbit_distance = std::min(m_orbit_distance, photo.limit);
            m_orbit_height = std::clamp(m_orbit_height, -photo.limit, photo.limit);
        }

        centre = {photo.pivot[0], photo.pivot[1], photo.pivot[2] + m_orbit_height};
        m_fly.position = orbit_eye(walls, centre, m_fly.forward(), m_orbit_distance);
    } else {
        const scene::Vec3 before = m_fly.position;
        auto controls = c;

        controls.normalise_movement = true;
        m_fly.update(controls, seconds);
        const scene::Vec3 ahead = m_fly.forward();

        // A pinch moves the eye along its view.
        for (int i = 0; i < 3; ++i) {
            m_fly.position[i] += ahead[i] * photo.nearer;
        }

        const scene::Vec3 out = minus(m_fly.position, photo.pivot);
        const float reach = length(out);

        // The limit is a sphere round the pivot: a step past it ends on its surface.
        if (photo.limit > 0 && reach > photo.limit) {
            m_fly.position = along(photo.pivot, m_fly.position, photo.limit / reach);
            limited = true;
        }

        m_fly.position = stop_at_wall(walls, before, m_fly.position);
    }

    input.camera.view = rolled(m_fly.view(), photo.roll);
    input.camera.position = m_fly.position;
    {
        const std::scoped_lock lock(g_pose_mutex);
        g_pose = {
            m_fly.position,
            m_fly.yaw,
            m_fly.pitch,
            m_orbit_distance,
            m_orbit_height,
            photo.orbit,
            photo.serial,
            limited,
        };
    }
    // The lens is the game's, its focal length scaled (math.h: a diagonal projection).
    input.camera.projection[0] *= photo.zoom;
    input.camera.projection[5] *= photo.zoom;
}

PhotoPose DebugCamera::drawn_photo_pose() {
    const std::scoped_lock lock(g_pose_mutex);

    return g_pose;
}

std::optional<scene::Vec3> DebugCamera::drawn_game_eye() {
    const std::scoped_lock lock(g_pose_mutex);

    return g_game_eye;
}
}  // namespace openrac::frontend
