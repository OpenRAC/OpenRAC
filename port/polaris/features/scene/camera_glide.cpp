// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// CameraGlide: the eye swings round the hero to the target; the rotation is slerped.

#include "polaris/features/scene/camera_glide.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace openrac::scene {

namespace {

// Pi, for angles in radians.
constexpr float kPi = 3.14159265f;
constexpr float kWallGap = .4f;       // units kept between the eye and a wall
constexpr float kLookLean = .7f;      // how far it turns toward the pivot half way
constexpr float kBankPerTurn = .08f;  // radians of bank per radian a second of turn
constexpr float kMostBank = .07f;     // about 4 degrees

// Element (row r, column c) of a column-major matrix.
float at(const Mat4& m, int r, int c) {
    return m[(static_cast<std::size_t>(c) * 4) + static_cast<std::size_t>(r)];
}

// Returns `q` at unit length; a zero or not-a-number quaternion becomes the identity.
Quat normalised(const Quat& q) {
    const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);

    // A zero or not-a-number length has no direction to keep: fall back to no rotation.
    if (!(length > 0)) {
        return {0, 0, 0, 1};
    }

    return {q[0] / length, q[1] / length, q[2] / length, q[3] / length};
}

}  // namespace

float glide_ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    // The Bezier's x(u) and y(u), with u found for x = t (Newton steps, bisection when they stall).
    constexpr float kX1 = .35f;
    constexpr float kY1 = 0;
    constexpr float kX2 = .25f;
    constexpr float kY2 = 1;

    const auto bezier = [](float u, float a, float b) {
        const float v = 1 - u;
        return 3 * v * v * u * a + 3 * v * u * u * b + u * u * u;
    };
    float lo = 0;
    float hi = 1;
    float u = t;

    // At most 12 steps of the search for u; it stops early once x(u) is within 1e-6 of t.
    for (int i = 0; i < 12; ++i) {
        const float x = bezier(u, kX1, kX2) - t;

        // Close enough: u gives x = t.
        if (std::abs(x) < 1e-6f) {
            break;
        }

        // Keep the root bracketed: an overshoot lowers the top, an undershoot raises the bottom.
        if (x > 0) {
            hi = u;
        } else {
            lo = u;
        }

        const float v = 1 - u;
        const float slope = 3 * v * v * kX1 + 6 * v * u * (kX2 - kX1) + 3 * u * u * (1 - kX2);
        const float next = std::abs(slope) > 1e-6f ? u - x / slope : -1;

        u = next > lo && next < hi ? next : (lo + hi) / 2;
    }

    return bezier(u, kY1, kY2);
}

float smootherstep(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t * (t * (t * 6 - 15) + 10);
}

Quat view_rotation(const Mat4& view) {
    // The view's rows are the eye's right, up and back axes in the world.
    const Vec3 back = renderer::normalize({at(view, 2, 0), at(view, 2, 1), at(view, 2, 2)});
    const Vec3 up_guess{at(view, 1, 0), at(view, 1, 1), at(view, 1, 2)};
    const Vec3 right = renderer::normalize(renderer::cross(up_guess, back));
    const Vec3 up = renderer::cross(back, right);

    const float m[3][3] = {
        {right[0], right[1], right[2]},
        {up[0], up[1], up[2]},
        {back[0], back[1], back[2]},
    };
    Quat q;
    const float trace = m[0][0] + m[1][1] + m[2][2];

    // Build the quaternion from its largest part (w for a positive trace), to keep roots large.
    if (trace > 0) {
        const float s = std::sqrt(trace + 1) * 2;

        q = {(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4};
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        // The x part is largest.
        const float s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2;

        q = {s / 4, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s};
    } else if (m[1][1] > m[2][2]) {
        // The y part is largest.
        const float s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2;

        q = {(m[0][1] + m[1][0]) / s, s / 4, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s};
    } else {
        // The z part is largest.
        const float s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2;

        q = {(m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, s / 4, (m[1][0] - m[0][1]) / s};
    }

    return normalised(q);
}

Mat4 view_from(const Quat& rotation, const Vec3& position) {
    const float x = rotation[0];
    const float y = rotation[1];
    const float z = rotation[2];
    const float w = rotation[3];

    const float r[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
    };
    Mat4 view = renderer::identity();

    // Each row of the view is a row of the rotation, and its last column moves the eye to 0.
    for (int row = 0; row < 3; ++row) {
        float moved = 0;

        // Copy the row and sum its dot with the position.
        for (int col = 0; col < 3; ++col) {
            view[(static_cast<std::size_t>(col) * 4) + static_cast<std::size_t>(row)] = r[row][col];
            moved += r[row][col] * position[static_cast<std::size_t>(col)];
        }

        view[12 + static_cast<std::size_t>(row)] = -moved;
    }

    return view;
}

Quat slerp(Quat a, const Quat& b, float t) {
    float cosine = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];

    // q and -q are the same rotation: take the one nearer b, so the turn is the short one.
    if (cosine < 0) {
        cosine = -cosine;

        // Negate each part of `a`.
        for (float& v : a) {
            v = -v;
        }
    }

    float from = 1 - t;
    float to = t;

    // Nearly the same rotation: a straight blend is as good and has no division by ~0.
    if (cosine < 0.9995f) {
        const float angle = std::acos(std::min(cosine, 1.0f));
        const float sine = std::sin(angle);

        from = std::sin(from * angle) / sine;
        to = std::sin(to * angle) / sine;
    }

    return normalised(
        {from * a[0] + to * b[0],
         from * a[1] + to * b[1],
         from * a[2] + to * b[2],
         from * a[3] + to * b[3]}
    );
}

namespace {

// The old way round in 3D, for two ends both straight above or below the pivot.
Vec3 arc_over(const Vec3& a, const Vec3& b, const Vec3& pivot, float t, bool long_way) {
    const float near = std::sqrt(renderer::dot(a, a));
    const float far = std::sqrt(renderer::dot(b, b));
    const Vec3 ua{a[0] / near, a[1] / near, a[2] / near};
    const Vec3 ub{b[0] / far, b[1] / far, b[2] / far};
    float angle = std::acos(std::clamp(renderer::dot(ua, ub), -1.0f, 1.0f));
    Vec3 axis = renderer::cross(ua, ub);

    // Ends in the same or opposite direction have no cross product: turn about X instead.
    if (renderer::dot(axis, axis) < 1e-8f) {
        axis = Vec3{1, 0, 0};
    }

    axis = renderer::normalize(axis);

    // The long way turns the rest of the circle, about the opposite axis.
    if (long_way) {
        angle = 2 * kPi - angle;
        axis = {-axis[0], -axis[1], -axis[2]};
    }

    const Vec3 side = renderer::cross(axis, ua);
    const float c = std::cos(angle * t);
    const float s = std::sin(angle * t);
    const float length = near + (far - near) * t;
    Vec3 result{};

    // Each axis: the pivot plus the rotated direction at the eased distance.
    for (std::size_t i = 0; i < 3; ++i) {
        result[i] = pivot[i] + (ua[i] * c + side[i] * s) * length;
    }

    return result;
}

}  // namespace

namespace {

// The heading turn from offset `a` to offset `b`, taking the whole turns nearest `near`.
float heading_turn(const Vec3& a, const Vec3& b, float near) {
    const float turn = std::remainder(std::atan2(b[1], b[0]) - std::atan2(a[1], a[0]), 2 * kPi);

    return turn + 2 * kPi * std::round((near - turn) / (2 * kPi));
}

// The offset `t` of the way from offset `a` to offset `b` round the vertical: the heading turns
// by `turn`, the distance out and the height change evenly. An end on the vertical takes the
// other end's heading.
Vec3 swing(const Vec3& a, const Vec3& b, float t, float turn) {
    constexpr float kTiny = 1e-4f;
    const float near = std::hypot(a[0], a[1]);
    const float far = std::hypot(b[0], b[1]);

    // An end on the vertical has no heading, so there is no turn to make.
    if (near < kTiny || far < kTiny) {
        turn = 0;
    }

    const float heading =
        (near < kTiny ? std::atan2(b[1], b[0]) : std::atan2(a[1], a[0])) + turn * t;
    const float out = near + (far - near) * t;

    return {std::cos(heading) * out, std::sin(heading) * out, a[2] + (b[2] - a[2]) * t};
}

}  // namespace

Vec3 arc(const Vec3& from, const Vec3& to, const Vec3& pivot, float t, bool long_way) {
    const Vec3 a{from[0] - pivot[0], from[1] - pivot[1], from[2] - pivot[2]};
    const Vec3 b{to[0] - pivot[0], to[1] - pivot[1], to[2] - pivot[2]};
    constexpr float kTiny = 1e-4f;

    // Both ends on the vertical through the pivot have no heading to swing by.
    if (std::hypot(a[0], a[1]) < kTiny && std::hypot(b[0], b[1]) < kTiny) {
        // Both ends straight above or below: round over the top, or straight when one is on it.
        if (renderer::dot(a, a) < kTiny * kTiny || renderer::dot(b, b) < kTiny * kTiny) {
            Vec3 result{};

            // A straight line between the two ends.
            for (std::size_t i = 0; i < 3; ++i) {
                result[i] = from[i] + (to[i] - from[i]) * t;
            }

            return result;
        }

        return arc_over(a, b, pivot, t, long_way);
    }

    float turn = heading_turn(a, b, 0);

    // The long way turns the full circle less the short turn, in the other direction.
    if (long_way) {
        turn -= std::copysign(2 * kPi, turn);
    }

    const Vec3 off = swing(a, b, t, turn);

    return {pivot[0] + off[0], pivot[1] + off[1], pivot[2] + off[2]};
}

void CameraGlide::start(const Mat4& view, const Vec3& position, float seconds) {
    m_rotation = view_rotation(view);
    m_position = position;
    m_seconds = seconds;
    m_active = seconds > 0;
    m_planned = false;
    m_lift = 0;
    m_turn = 0;
    m_has_pivot = false;
    m_reach = 1;
    m_roll = 0;
    m_last = 0;
    m_has_yaw = false;
}

float CameraGlide::turn_to(const Vec3& to, const Vec3& pivot) const {
    const Vec3 a{m_position[0] - m_pivot[0], m_position[1] - m_pivot[1], 0};
    const Vec3 b{to[0] - pivot[0], to[1] - pivot[1], 0};

    return heading_turn(a, b, m_turn);
}

// Round a centre that slides from where the pivot was at the start to where it is now, so a
// moving hero never makes the swing jump: the start offset stays put, the end one follows him.
Vec3 CameraGlide::path(const Vec3& to, const std::optional<Vec3>& pivot, float e) const {
    Vec3 at{};

    // With a pivot seen at the start and now, the eye swings round it; else a straight line.
    if (pivot && m_has_pivot) {
        const Vec3& p = *pivot;

        const Vec3 a{
            m_position[0] - m_pivot[0], m_position[1] - m_pivot[1], m_position[2] - m_pivot[2]
        };
        const Vec3 b{to[0] - p[0], to[1] - p[1], to[2] - p[2]};
        const Vec3 off = swing(a, b, e, turn_to(to, p));

        // The sliding centre plus the swing's offset, per axis.
        for (std::size_t i = 0; i < 3; ++i) {
            at[i] = m_pivot[i] + (p[i] - m_pivot[i]) * e + off[i];
        }

        at[2] += m_lift * std::sin(kPi * e);
    } else {
        // No pivot: a straight line from the held position to the target's.
        for (std::size_t i = 0; i < 3; ++i) {
            at[i] = m_position[i] + (to[i] - m_position[i]) * e;
        }
    }

    return at;
}

// Tries the paths and keeps the one along which the pivot is hidden least and the eye crosses
// fewest walls (the plain swing wins a tie).
void CameraGlide::plan(const Vec3& to, const GlideScene& scene) {
    m_planned = true;

    // Without walls or a pivot there is nothing to choose between: keep the plain swing.
    if (scene.walls == nullptr || !scene.pivot) {
        return;
    }

    constexpr std::array<float, 5> kLifts = {0, 1.5f, 3, 5, 8};
    constexpr int kSamples = 16;
    // Round the other side only when the two sides are nearly as far (the ends more than a right
    // angle apart).
    const float short_way = m_turn;
    const bool both_ways = std::abs(short_way) > kPi / 2;
    float best = std::numeric_limits<float>::infinity();
    float best_lift = 0;
    float best_turn = short_way;
    constexpr int kHeights = static_cast<int>(kLifts.size());

    // Each lift, on the short side and, when both sides are near, the long one.
    for (int candidate = 0; candidate < (both_ways ? 2 : 1) * kHeights; ++candidate) {
        const float lift = kLifts[static_cast<std::size_t>(candidate % kHeights)];
        const bool long_way = candidate >= kHeights;

        m_lift = lift;
        m_turn = long_way ? short_way - std::copysign(2 * kPi, short_way) : short_way;
        // When no better: the plain swing, then the other side, then over (sideways is easier on
        // the eyes than up and over).
        float cost = lift * .05f + (long_way ? .02f : 0.0f);
        Vec3 last = m_position;

        // Score the path at evenly spaced points from just after the start to the end.
        for (int i = 1; i <= kSamples; ++i) {
            const Vec3 at = path(to, scene.pivot, static_cast<float>(i) / kSamples);

            cost += 1 - scene.walls->clear(*scene.pivot, at);
            // The eye passing through a wall costs most: that shows.
            cost += 10 * (scene.walls->clear(last, at) < 1 ? 1.0f : 0.0f);
            last = at;
        }

        // Keep the cheapest path; on a tie the earlier, plainer one stays.
        if (cost < best) {
            best = cost;
            best_lift = lift;
            best_turn = m_turn;
        }
    }

    m_lift = best_lift;
    m_turn = best_turn;
}

void CameraGlide::begin_step(const Vec3& position, const GlideScene& scene) {
    // The first frame with a pivot fixes where the swing starts round it.
    if (scene.pivot && !m_has_pivot) {
        m_pivot = *scene.pivot;
        m_has_pivot = true;
        m_turn = turn_to(position, m_pivot);  // the short way
    }

    // The path is chosen once, on the first step.
    if (!m_planned) {
        plan(position, scene);
    }

    // With a pivot, follow how the target moves round it this frame.
    if (scene.pivot) {
        m_turn = turn_to(position, *scene.pivot);  // the same way round as the last step
    }
}

CameraGlide::Frame CameraGlide::frame_at(float elapsed) {
    Frame frame{};

    frame.dt = std::clamp(elapsed - m_last, 0.0f, .1f);
    m_last = elapsed;
    frame.t = std::clamp(elapsed / m_seconds, 0.0f, 1.0f);
    frame.e = glide_ease(frame.t);
    // The extras (walls, look, bank) are whole in the middle and gone at both ends: the start is
    // the pose the freecam was left in, even behind a wall, so nothing jumps there.
    frame.middle = std::sin(kPi * frame.e);
    frame.fade = 1 - smootherstep((frame.t - .8f) / .2f);
    frame.grow = smootherstep(frame.e / .3f);

    return frame;
}

void CameraGlide::keep_off_walls(Vec3& eye, const GlideScene& scene, const Frame& frame) {
    // Walls need a wall set and a pivot to look from.
    if (scene.walls == nullptr || !scene.pivot) {
        return;
    }

    const Vec3& p = *scene.pivot;
    const Vec3 out{eye[0] - p[0], eye[1] - p[1], eye[2] - p[2]};
    const float length = std::sqrt(renderer::dot(out, out));
    float reach = 1;

    // An eye closer to the pivot than the wall gap has no room to pull in.
    if (length > kWallGap) {
        const float clear = scene.walls->clear(p, eye);

        // A wall lies between the pivot and the eye: stop the eye that gap short of it.
        if (clear < 1) {
            reach = std::max(clear * length - kWallGap, 0.0f) / length;
        }
    }

    const float rate = reach < m_reach ? 12.0f : 4.0f;

    m_reach += (reach - m_reach) * (1 - std::exp(-frame.dt * rate));
    const float kept = 1 - (1 - m_reach) * frame.fade * frame.grow;

    // Pull the eye toward the pivot by the eased reach, per axis.
    for (std::size_t i = 0; i < 3; ++i) {
        eye[i] = p[i] + out[i] * kept;
    }
}

Quat CameraGlide::look_turn(
    const Mat4& view, const Vec3& eye, const GlideScene& scene, const Frame& frame
) const {
    Quat turn = slerp(m_rotation, view_rotation(view), frame.e);

    // Half way, it leans toward looking at the pivot, so the hero stays in the picture.
    if (scene.pivot) {
        const Vec3 look{
            (*scene.pivot)[0] - eye[0], (*scene.pivot)[1] - eye[1], (*scene.pivot)[2] - eye[2]
        };
        const float level = std::hypot(look[0], look[1]);

        // A look nearly straight up or down has no steady heading to turn toward.
        if (level > .1f) {
            const Quat at = view_rotation(renderer::look_along(eye, look, {0, 0, 1}));

            turn = slerp(turn, at, kLookLean * frame.middle * frame.fade);
        }
    }

    return turn;
}

Mat4 CameraGlide::bank(Mat4 blended, const Frame& frame) {
    const float dt = frame.dt;
    // A gentle bank into the turn: the heading's rate of turn, eased, faded at both ends.
    const float yaw = std::atan2(-blended[6], -blended[2]);
    float target_roll = 0;

    // The bank needs a heading from the last step and some time since it.
    if (m_has_yaw && dt > 0) {
        float change = yaw - m_yaw;

        change = std::remainder(change, 2 * kPi);
        target_roll = std::clamp(change / dt * kBankPerTurn, -kMostBank, kMostBank);
    }

    m_yaw = yaw;
    m_has_yaw = true;
    m_roll += (target_roll * frame.middle * frame.fade - m_roll) * (1 - std::exp(-dt * 6));

    // No roll: the view needs no extra turn.
    if (m_roll != 0) {
        // Rolling the eye left turns the picture right: a turn about the view's own axis.
        const float c = std::cos(-m_roll);
        const float s = std::sin(-m_roll);
        Mat4 roll = renderer::identity();

        roll[0] = c;
        roll[1] = s;
        roll[4] = -s;
        roll[5] = c;
        blended = renderer::multiply(roll, blended);
    }

    return blended;
}

void CameraGlide::step(Mat4& view, Vec3& position, const GlideScene& scene) {
    // No glide running: the target camera is left as it is.
    if (!m_active) {
        return;
    }

    // Time is up: the glide ends on the target.
    if (scene.elapsed >= m_seconds) {
        m_active = false;  // the target's own pose is left as it is: no step at the end
        return;
    }

    begin_step(position, scene);
    const Frame frame = frame_at(scene.elapsed);
    Vec3 eye = path(position, scene.pivot, frame.e);

    // Walls: the eye comes onto the pivot's side of the first wall on the line to it, a little
    // off the wall: quickly in, gently back out.
    keep_off_walls(eye, scene, frame);
    const Quat turn = look_turn(view, eye, scene, frame);
    const Mat4 blended = bank(view_from(turn, eye), frame);

    view = blended;
    position = eye;
}

}  // namespace openrac::scene
