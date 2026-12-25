// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Camera-tool lifecycle and finite clip geometry; no SDL window, GPU or retail data is needed.
// The expected values are geometry worked out from the made-up camera poses and lenses below.
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "game/common/debug_camera.h"
#include "polaris/core/debug/debug_lines.h"
#include "polaris/features/scene/camera_glide.h"
#include "polaris/features/scene/sun_shadow.h"
#include "tests/check.h"

namespace {
using namespace openrac;

// A known game pose and off-axis perspective make accidental observer/culling coupling visible.
renderer::Camera camera() {
    renderer::Camera result;

    result.position = {7, 9, 3};
    result.view = renderer::look_along(result.position, {1, 0, 0}, {0, 0, 1});
    result.projection = renderer::perspective_off_centre_reversed(-.5f, .7f, .4f, -.6f, .1f, 500);

    return result;
}

// Free flight preserves the lens, holds visibility independently and resets after travel or exit.
void test_camera_lifecycle() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;
    const auto game = camera();

    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.camera.view == game.view);
    CHECK(!input.culling_camera);
    CHECK(input.keep_pvs_history);
    frame.settings.enabled = true;
    frame.settings.mode = frontend::CameraDebugMode::CullingInspection;
    tools.apply(input, frame, 1);
    CHECK(input.culling_camera.has_value());
    CHECK(input.keep_pvs_history);

    // Without a culling camera the rest of this test has nothing to compare.
    if (!input.culling_camera) {
        return;
    }

    const auto held = *input.culling_camera;

    frame.controls.forward = true;
    frame.seconds = .05f;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.camera.position[0] > game.position[0]);
    CHECK(input.camera.view != held.view);
    CHECK(input.camera.projection == game.projection);
    CHECK(input.culling_camera && input.culling_camera->view == held.view);
    CHECK(input.culling_inspection == 0);
    // A paused game still supplies new displayed-frame controls.
    const auto before = input.camera.position;

    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.camera.position[0] > before[0]);
    frame.seconds = 0;
    input.camera = game;
    tools.apply(input, frame, 2);
    CHECK(input.camera.position == game.position);
    CHECK(input.culling_camera && input.culling_camera->position == game.position);
    frame.settings = {};
    input.camera = game;
    tools.apply(input, frame, 2);
    CHECK(input.camera.view == game.view);
    CHECK(!input.culling_camera);
}

void test_gravity_orbit() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;
    const renderer::Vec3 centre{7, -1, 3};
    const auto game = camera();

    frame.settings.enabled = true;
    frame.seconds = .1f;
    const auto draw = [&] {
        input.camera = game;
        tools.apply(input, frame, 26, centre);
    };
    const auto radial = [&] {
        const auto& eye = input.camera.position;
        return renderer::Vec3{eye[0] - centre[0], eye[1] - centre[1], eye[2] - centre[2]};
    };
    const auto forward = [&] {
        const auto& view = input.camera.view;
        return renderer::Vec3{-view[2], -view[6], -view[10]};
    };
    const auto radius = [&] {
        const auto offset = radial();
        return std::sqrt(renderer::dot(offset, offset));
    };

    draw();
    CHECK(input.camera.position == game.position);
    CHECK(forward()[0] > .999f);
    CHECK(input.camera.view[5] > .999f);

    frame.controls.look_x = 100;
    draw();
    CHECK(input.camera.position == game.position);
    CHECK(forward()[2] > .29f);

    frame.controls = {};
    frame.controls.forward = true;
    draw();
    CHECK(std::abs(radius() - 10) < 1e-4f);
    CHECK(input.camera.position[0] > game.position[0]);
    CHECK(std::abs(renderer::dot(renderer::normalize(radial()), forward())) < 1e-4f);
    const auto& view = input.camera.view;

    CHECK(renderer::dot(renderer::normalize(radial()), {view[1], view[5], view[9]}) > .999f);

    frame.controls = {};
    frame.controls.up = true;
    draw();
    CHECK(std::abs(radius() - 12) < 1e-4f);
    frame.controls = {};
    frame.controls.look_y = -100;
    const auto eye = input.camera.position;

    draw();
    CHECK(input.camera.position == eye);
    CHECK(renderer::dot(renderer::normalize(radial()), forward()) > .29f);

    // Looking upward does not change the radius when walking forward.
    frame.controls = {};
    frame.controls.forward = true;
    draw();
    CHECK(std::abs(radius() - 12) < 1e-4f);
    const auto look = forward();

    frame.controls = {};
    frame.settings.follow_local_gravity = false;
    draw();
    CHECK(renderer::dot(look, forward()) > .999f);

    frame.settings.follow_local_gravity = true;
    frame.placement = frontend::CameraDebugPlacement{26, game.position, {0, 0, 1}, 1};
    frame.placement->follow_local_gravity = true;
    draw();
    CHECK(forward()[2] > .999f);
    CHECK(input.camera.view[5] > .999f);

    // A fixed review uses world up until reset discards it.
    frame.placement = frontend::CameraDebugPlacement{26, game.position, {1, 0, 0}, 2};
    draw();
    CHECK(input.camera.view[9] > .999f);
    frame.placement.reset();
    frame.reset = true;
    draw();
    CHECK(input.camera.position == game.position);
    CHECK(input.camera.view[5] > .999f);
}

// A queued view survives until its level renders, then ordinary flight continues from it.
void test_review_placement() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;

    frame.settings.enabled = true;
    frame.placement = frontend::CameraDebugPlacement{2, {20, 30, 40}, {0, 1, 0}, 1};
    input.camera = camera();
    tools.apply(input, frame, 1);
    CHECK(input.camera.position == camera().position);
    input.camera = camera();
    tools.apply(input, frame, 2);
    CHECK(input.camera.position == frame.placement->position);
    CHECK(std::abs(input.camera.view[6] + 1) < 1e-5f);

    frame.controls.forward = true;
    frame.seconds = .05f;
    input.camera = camera();
    tools.apply(input, frame, 2);
    CHECK(input.camera.position[1] > 30);
    const float moved = input.camera.position[1];

    input.camera = camera();
    tools.apply(input, frame, 2);
    CHECK(input.camera.position[1] > moved);

    frame.controls = {};
    ++frame.placement->serial;
    input.camera = camera();
    tools.apply(input, frame, 2);
    CHECK(input.camera.position == frame.placement->position);
}

// The lighting review a placement asks for applies only while the freecam is on and in that slot.
void test_review_lighting_requires_active_freecam() {
    frontend::CameraDebugFrame frame;

    frame.settings.enabled = true;
    frame.placement = frontend::CameraDebugPlacement{2, {20, 30, 40}, {0, 1, 0}, 1};
    CHECK(!frame.review_lighting_for(2));

    // Two lighting modes, so the review is seen to hand back the mode it was given.
    for (int mode : {0, 4}) {
        frame.placement->lighting = mode;
        CHECK(frame.review_lighting_for(2) == mode);
        CHECK(!frame.review_lighting_for(1));

        auto returning = frame;

        returning.settings.enabled = false;
        returning.since_off = 0.1f;
        CHECK(!returning.review_lighting_for(2));
    }
}

// Inspection tracks a changing game or cutscene pose independently of the freecam.
void test_live_game_culling() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;

    frame.settings.enabled = true;
    input.camera = camera();
    tools.apply(input, frame, 1);
    frame.controls.forward = true;
    frame.seconds = .05f;
    input.camera = camera();
    tools.apply(input, frame, 1);
    frame.settings.mode = frontend::CameraDebugMode::CullingInspection;
    auto game = camera();

    game.position = {30, 40, 50};
    game.view = renderer::look_along(game.position, {0, 1, 0}, {0, 0, 1});
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.culling_camera && input.culling_camera->position == game.position);
    CHECK(input.culling_camera && input.culling_camera->view == game.view);
    CHECK(input.camera.position != game.position);
    game.position[0] += 5;
    game.view = renderer::look_along(game.position, {0, -1, 0}, {0, 0, 1});
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.culling_camera && input.culling_camera->position == game.position);
    CHECK(input.culling_camera && input.culling_camera->view == game.view);
}

// Each inspection target selects only its bounds while retaining the live game culling camera.
void test_culling_targets() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;

    frame.settings.enabled = true;
    frame.settings.mode = frontend::CameraDebugMode::CullingInspection;

    // Every inspection target, from none to the last.
    for (int target = 0; target <= 4; ++target) {
        frame.settings.culling_target = target;
        input.camera = camera();
        tools.apply(input, frame, 1);
        CHECK(input.culling_camera && input.culling_camera->view == camera().view);
        CHECK(input.culling_inspection == static_cast<unsigned>(target));
    }
}

// The default freecam follows its own culling pose and travels along its pitched view.
void test_default_free_look() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;
    const auto game = camera();

    CHECK(frame.settings.mode == frontend::CameraDebugMode::FreeLook);
    frame.settings.enabled = true;
    frame.controls.look_y = -200;
    input.camera = game;
    tools.apply(input, frame, 1);
    frame.controls = {};
    frame.controls.forward = true;
    frame.seconds = .05f;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.camera.position[0] > game.position[0]);
    CHECK(input.camera.position[2] > game.position[2]);
    CHECK(!input.culling_camera);
    CHECK(!input.culling_inspection);
    CHECK(!input.keep_pvs_history);
    frame.controls = {};
    frame.controls.up = true;
    const auto before_up = input.camera.position;

    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.camera.position[2] == before_up[2] + 1);
    CHECK(input.camera.position[0] == before_up[0]);
    CHECK(input.camera.position[1] == before_up[1]);
    frame.settings.mode = frontend::CameraDebugMode::CullingInspection;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(input.culling_camera.has_value());
    CHECK(input.culling_inspection == 0);
    CHECK(input.keep_pvs_history);
    frame.settings.mode = frontend::CameraDebugMode::FreeLook;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(!input.culling_camera);
    CHECK(!input.culling_inspection);
    CHECK(!input.keep_pvs_history);
}

// Diagonal FPS travel retains the same speed, while the viewer's original flight stays available.
void test_normalise_movement() {
    scene::FlyCamera camera;
    scene::FlyControls controls;

    controls.normalise_movement = controls.forward = controls.right = true;
    camera.pitch = .5f;
    camera.update(controls, .05f);
    CHECK(camera.position[2] > 0);
    CHECK(std::abs(renderer::dot(camera.position, camera.position) - 1) < 1e-5f);
    controls.right = false;
    camera.position = {};
    camera.update(controls, .05f);
    const auto ahead = camera.position;

    controls.forward = false;
    controls.back = true;
    camera.update(controls, .05f);
    CHECK(renderer::dot(ahead, ahead) > .99f);
    CHECK(renderer::dot(camera.position, camera.position) < 1e-5f);
    camera.position = {};
    controls.back = false;
    controls.forward = controls.right = true;
    controls.normalise_movement = false;
    camera.update(controls, .05f);
    CHECK(camera.position[2] > 0);
    CHECK(std::abs(renderer::dot(camera.position, camera.position) - 2) < 1e-5f);
}

// Ctrl gives quarter-speed precision movement even when Shift is also held.
void test_slow_movement() {
    scene::FlyCamera camera;
    scene::FlyControls controls;

    controls.forward = controls.slow = true;
    camera.update(controls, .05f);
    CHECK(std::abs(camera.position[0] - .25f) < 1e-5f);
    camera.position = {};
    controls.fast = true;
    camera.update(controls, .05f);
    CHECK(std::abs(camera.position[0] - .25f) < 1e-5f);
}

// A gamepad's analog push flies as far as it is pushed; a full diagonal is no faster than one axis.
void test_analog_movement() {
    scene::FlyCamera camera;
    scene::FlyControls controls;

    controls.normalise_movement = true;
    controls.ahead = .5f;
    camera.update(controls, .05f);
    CHECK(std::abs(camera.position[0] - .5f) < 1e-5f);
    camera.position = {};
    controls.ahead = 1;
    controls.sideways = 1;
    controls.vertical = 1;
    camera.update(controls, .05f);
    CHECK(std::abs(renderer::dot(camera.position, camera.position) - 1) < 1e-5f);
    // A key and a stick in the same direction are not faster than either.
    camera.position = {};
    controls = {};
    controls.normalise_movement = controls.forward = true;
    controls.ahead = 1;
    camera.update(controls, .05f);
    CHECK(std::abs(camera.position[0] - 1) < 1e-5f);
}

// A stick's dead zone is round, and the push rises from it to the rim with its direction kept.
void test_stick_dead_zone() {
    float x = .1f;
    float y = -.1f;

    scene::stick_past_dead_zone(x, y, .2f);
    CHECK(x == 0 && y == 0);
    x = .6f;
    y = 0;
    scene::stick_past_dead_zone(x, y, .2f);
    CHECK(std::abs(x - .5f) < 1e-5f && y == 0);
    x = y = 1;
    scene::stick_past_dead_zone(x, y, .2f);
    CHECK(std::abs(x - y) < 1e-6f && std::abs(x * x + y * y - 1) < 1e-5f);
}

// Checks that `position` projects through `clip` onto a clip-space corner.
void check_on_corner(const renderer::Mat4& clip, const renderer::Vec3& position) {
    const auto point = renderer::transform_point(clip, position);

    const float w =
        clip[3] * position[0] + clip[7] * position[1] + clip[11] * position[2] + clip[15];

    // A corner has every coordinate at plus or minus w.
    for (const float coordinate : point) {
        CHECK(std::abs(std::abs(coordinate / w) - 1) < .002f);
    }
}

// Every finite endpoint projects onto a true clip-space corner, including asymmetric lenses.
void check_clip(const renderer::Mat4& clip) {
    std::vector<renderer::DebugLineVertex> lines;

    CHECK(renderer::append_debug_frustum(lines, clip, {1, 1, 0}));
    CHECK(lines.size() == 24);

    // Each endpoint of the frustum's twelve edges must lie on a clip-space corner.
    for (const auto& vertex : lines) {
        check_on_corner(clip, vertex.position);
    }
}

// Both camera and snapped orthographic shadow boxes use the same edge convention.
void test_clip_geometry() {
    check_clip(renderer::identity());
    const auto view = camera();

    check_clip(renderer::multiply(view.projection, view.view));
    const auto shadows = scene::sun_cascades(view, {1, 2, -3}, {-100, -100, -20}, {100, 100, 100});

    // Each shadow cascade's box follows the same edge convention.
    for (const auto& clip : shadows.matrices) {
        check_clip(clip);
    }

    std::vector<renderer::DebugLineVertex> lines;

    CHECK(!renderer::append_debug_frustum(lines, {}, {1, 1, 0}));
    CHECK(lines.empty());
}

// Returns the distance between two points.
float distance(const renderer::Vec3& a, const renderer::Vec3& b) {
    const float x = a[0] - b[0];
    const float y = a[1] - b[1];
    const float z = a[2] - b[2];

    return std::sqrt(x * x + y * y + z * z);
}

// How far apart two views turn, as the largest difference of their rotation parts.
float turn_apart(const renderer::Mat4& a, const renderer::Mat4& b) {
    float most = 0;

    // The nine cells of the matrix's rotation part, past the translation column.
    for (const int i : {0, 1, 2, 4, 5, 6, 8, 9, 10}) {
        most = std::max(
            most, std::abs(a[static_cast<std::size_t>(i)] - b[static_cast<std::size_t>(i)])
        );
    }

    return most;
}

// The angle between two views' rotations, radians.
float angle_apart(const renderer::Mat4& a, const renderer::Mat4& b) {
    const auto p = scene::view_rotation(a);
    const auto q = scene::view_rotation(b);
    const float d = std::abs(p[0] * q[0] + p[1] * q[1] + p[2] * q[2] + p[3] * q[3]);

    return 2 * std::acos(std::min(d, 1.0f));
}

// Returns whether every cell of `m` is a finite number.
bool finite(const renderer::Mat4& m) {
    // Every cell is looked at until one is not finite.
    for (const float v : m) {
        // One NaN or infinity in the matrix makes it not finite.
        if (!std::isfinite(v)) {
            return false;
        }
    }

    return true;
}

// Flies the freecam away from the game camera and turns it off: the frame that turns it off.
void fly_away(frontend::DebugCamera& tools, frontend::CameraDebugFrame& frame) {
    renderer::FrameInput input;

    frame.settings.enabled = true;
    frame.settings.return_seconds = 2;
    frame.seconds = .1f;
    frame.controls.back = true;
    frame.controls.look_x = 60;  // about 50 degrees in all

    // Five frames of flying back while turning take the freecam away from the game camera.
    for (int i = 0; i < 5; ++i) {
        input.camera = camera();
        tools.apply(input, frame, 1);
    }

    frame.controls = {};
    frame.settings.enabled = false;
    frame.since_off = 0;
}

// The glide starts on the freecam pose, closes in on the game camera with every frame and ends
// exactly on it, with culling following the drawn camera until then.
void test_glide_back() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;

    fly_away(tools, frame);
    renderer::FrameInput input;
    const auto game = camera();

    // The freecam's last pose, from a frame that does not move it.
    frame.settings.enabled = true;
    frame.seconds = 0;
    input.camera = game;
    tools.apply(input, frame, 1);
    const auto freecam = input.camera;

    frame.settings.enabled = false;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(distance(input.camera.position, freecam.position) < 1e-4f);
    CHECK(turn_apart(input.camera.view, freecam.view) < 1e-4f);
    CHECK(!input.keep_pvs_history);
    CHECK(tools.drawn());
    float left = distance(input.camera.position, game.position);
    float turned = angle_apart(input.camera.view, game.view);
    const float start = left;

    CHECK(left > 1);
    CHECK(turned > .5f);

    // Nineteen frames of 0.1 s inside the two-second glide, each closer to the game camera.
    for (int i = 0; i < 19; ++i) {
        frame.since_off += .1f;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(tools.drawn());
        CHECK(!input.keep_pvs_history);
        CHECK(input.pvs_bypass);  // the baked visibility is the game camera's
        const float now = distance(input.camera.position, game.position);
        const float now_turned = angle_apart(input.camera.view, game.view);

        CHECK(now <= left + 1e-5f);
        CHECK(now_turned <= turned + 1e-5f);
        CHECK(input.camera.projection == game.projection);
        left = now;
        turned = now_turned;
    }

    CHECK(left < start * .01f);
    frame.since_off += .1f;
    input.camera = game;
    input.pvs_bypass = false;
    tools.apply(input, frame, 1);
    CHECK(!tools.drawn());
    CHECK(input.keep_pvs_history);
    CHECK(!input.pvs_bypass);
    CHECK(input.camera.view == game.view);
    CHECK(input.camera.position == game.position);
}

// A moving target pulls the glide along, and the glide ends on where it is then.
void test_glide_follows_target() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;

    fly_away(tools, frame);
    frame.settings.return_seconds = 1;
    renderer::FrameInput input;
    auto game = camera();

    // The game camera moves on 0.5 units every 0.05 s frame for longer than the one-second glide.
    for (int i = 0; i < 25; ++i) {
        frame.since_off += .05f;
        game.position[0] += .5f;
        game.view = renderer::look_along(game.position, {1, 0, 0}, {0, 0, 1});
        input.camera = game;
        tools.apply(input, frame, 1);
    }

    CHECK(!tools.drawn());
    CHECK(input.camera.position == game.position);
    CHECK(input.camera.view == game.view);
}

// Jump gives the game's camera back at once; travel, a reset or turning it on again end a glide.
void test_glide_cancelled() {
    const auto game = camera();

    {
        frontend::DebugCamera tools;
        frontend::CameraDebugFrame frame;
        fly_away(tools, frame);
        frame.settings.return_mode = frontend::CameraReturn::Jump;
        renderer::FrameInput input;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(input.camera.view == game.view);
        CHECK(input.keep_pvs_history);
        CHECK(!tools.drawn());
    }
    {
        frontend::DebugCamera tools;
        frontend::CameraDebugFrame frame;
        fly_away(tools, frame);
        renderer::FrameInput input;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(tools.drawn());
        input.camera = game;
        tools.apply(input, frame, 2);
        CHECK(!tools.drawn());
        CHECK(input.camera.view == game.view);
        CHECK(input.camera.position == game.position);
    }
    {
        frontend::DebugCamera tools;
        frontend::CameraDebugFrame frame;
        fly_away(tools, frame);
        renderer::FrameInput input;
        input.camera = game;
        tools.apply(input, frame, 1);
        frame.reset = true;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(!tools.drawn());
        CHECK(input.camera.view == game.view);
    }
    {
        frontend::DebugCamera tools;
        frontend::CameraDebugFrame frame;
        fly_away(tools, frame);
        renderer::FrameInput input;
        input.camera = game;
        tools.apply(input, frame, 1);
        frame.settings.enabled = true;
        input.camera = game;
        tools.apply(input, frame, 1);
        frame.settings.enabled = false;
        frame.settings.return_mode = frontend::CameraReturn::Jump;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(!tools.drawn());
        CHECK(input.camera.view == game.view);
    }
}

// Checks that a one-second glide from `from` to `target` gives finite views and places all the
// way, and is over after 1.2 s.
void check_glide_stays_finite(const renderer::Mat4& from, const renderer::Mat4& target) {
    scene::CameraGlide glide;

    glide.start(from, {0, 0, 0}, 1);

    // Twelve steps of 0.1 s run past the one-second glide.
    for (int i = 0; i < 12; ++i) {
        renderer::Mat4 view = target;
        renderer::Vec3 position{1, 2, 3};

        glide.step(view, position, {.elapsed = .1f * static_cast<float>(i + 1), .pivot = {}});
        CHECK(finite(view));
        CHECK(std::isfinite(position[0]) && std::isfinite(position[1]));
    }

    CHECK(!glide.active());
}

// Opposite views, and views a hair apart, blend with no NaN; the rotation survives a round trip.
void test_glide_rotations() {
    const renderer::Mat4 ahead = renderer::look_along({0, 0, 0}, {1, 0, 0}, {0, 0, 1});
    const renderer::Mat4 behind = renderer::look_along({0, 0, 0}, {-1, 0, 0}, {0, 0, 1});

    CHECK(turn_apart(scene::view_from(scene::view_rotation(ahead), {0, 0, 0}), ahead) < 1e-5f);
    const auto eye = camera();
    const auto round = scene::view_from(scene::view_rotation(eye.view), eye.position);

    CHECK(turn_apart(round, eye.view) < 1e-5f);

    // The view's translation, cells 12 to 14, survives the round trip too.
    for (int i = 12; i < 15; ++i) {
        CHECK(
            std::abs(round[static_cast<std::size_t>(i)] - eye.view[static_cast<std::size_t>(i)])
            < 1e-4f
        );
    }

    // A glide to the opposite view and to the same view.
    for (const auto& target : {behind, ahead}) {
        check_glide_stays_finite(ahead, target);
    }

    CHECK(scene::smootherstep(0) == 0);
    CHECK(scene::smootherstep(1) == 1);
    CHECK(std::abs(scene::smootherstep(.5f) - .5f) < 1e-6f);
}

// Round the hero, the eye keeps away from him and swings sideways, even from straight in front to
// straight behind.
void test_glide_arc() {
    const renderer::Vec3 hero{0, 0, 1};
    const renderer::Vec3 front{5, 0, 1};
    const renderer::Vec3 behind{-3, 0, 2};

    CHECK(distance(scene::arc(front, behind, hero, 0), front) < 1e-5f);
    CHECK(distance(scene::arc(front, behind, hero, 1), behind) < 1e-4f);

    // Twenty-one points along the arc, both ends included.
    for (int i = 0; i <= 20; ++i) {
        const auto at = scene::arc(front, behind, hero, static_cast<float>(i) / 20);

        CHECK(std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]));
        CHECK(distance(at, hero) > 2.9f);
        CHECK(at[2] > 1 - 1e-4f && at[2] < 2 + 1e-4f);  // round the side, never over the top
    }

    // Straight above the pivot to straight below still has a way round.
    const auto mid = scene::arc({0, 0, 5}, {0, 0, -5}, {0, 0, 0}, .5f);

    CHECK(std::abs(distance(mid, {0, 0, 0}) - 5) < 1e-4f);

    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;

    fly_away(tools, frame);
    const auto game = camera();

    frame.pivot = renderer::Vec3{9, 9, 3};
    renderer::FrameInput input;

    // Twenty-one frames of 0.1 s, past the end of the glide back.
    for (int i = 0; i < 21; ++i) {
        frame.since_off += .1f;
        input.camera = game;
        tools.apply(input, frame, 1);
        CHECK(finite(input.camera.view));
    }

    CHECK(!tools.drawn());
    CHECK(input.camera.position == game.position);
    CHECK(input.camera.view == game.view);
}

// A camera's view and the eye's place.
struct Pose {
    renderer::Mat4 view{};      // The view matrix.
    renderer::Vec3 position{};  // The eye's place.
};

// Checks that once `glide` is over, the pose it gave is exactly `target`.
void check_landed_when_over(const scene::CameraGlide& glide, const Pose& got, const Pose& target) {
    // Once the glide is over, the eye is exactly on the target.
    if (!glide.active()) {
        CHECK(got.position == target.position);
        CHECK(got.view == target.view);
    }
}

// A wall between the hero and the plain swing: the glide takes a path that keeps him in sight and
// never puts the eye past the wall, and still ends on the target.
void test_glide_walls() {
    // A wall at x = 2 from y -10 to 10 and z 0 to 3, a hero at the origin.
    const scene::CameraWalls walls({
        {{{2, -10, 0}, {2, 10, 0}, {2, 10, 3}}},
        {{{2, -10, 0}, {2, 10, 3}, {2, -10, 3}}},
    });
    CHECK(walls.clear({0, 0, 1}, {5, 0, 1}) < .5f);
    CHECK(std::abs(walls.clear({0, 0, 1}, {5, 0, 1}) - .4f) < 1e-4f);
    CHECK(walls.clear({0, 0, 1}, {0, 5, 1}) == 1);
    CHECK(walls.clear({0, 0, 1}, {5, 0, 8}) == 1);  // over the wall

    const renderer::Vec3 hero{0, 0, 1};
    const renderer::Vec3 start{0, -5, 1};
    const renderer::Vec3 end{0, 5, 1};
    scene::CameraGlide glide;

    glide.start(renderer::look_along(start, {0, 1, 0}, {0, 0, 1}), start, 2);
    const auto target = renderer::look_along(end, {0, -1, 0}, {0, 0, 1});

    // Steps of 0.1 s up to 2.4 s, past the two-second glide.
    for (int i = 1; i < 25; ++i) {
        renderer::Mat4 view = target;
        renderer::Vec3 position = end;

        glide.step(
            view, position, {.elapsed = .1f * static_cast<float>(i), .pivot = hero, .walls = &walls}
        );
        CHECK(finite(view));
        CHECK(position[0] < 2);  // never past the wall
        CHECK(walls.clear(hero, position) == 1);

        check_landed_when_over(glide, {view, position}, {target, end});
    }

    CHECK(!glide.active());
    CHECK(scene::glide_ease(0) == 0);
    CHECK(std::abs(scene::glide_ease(1) - 1) < 1e-5f);
    float last = 0;

    // The ease never goes back over fifty steps from 0 to 1.
    for (int i = 1; i <= 50; ++i) {
        const float e = scene::glide_ease(static_cast<float>(i) / 50);

        CHECK(e >= last);
        last = e;
    }

    // Most of the way early, a long slow settle at the end.
    CHECK(scene::glide_ease(.6f) > .85f);
    CHECK(1 - scene::glide_ease(.9f) > 0);
}

// The hero runs at the eye and past where it started: the glide never jumps on the way.
void test_glide_hero_runs_past() {
    const renderer::Vec3 start{3, 0, 2};
    scene::CameraGlide glide;

    glide.start(renderer::look_along(start, {-1, 0, 0}, {0, 0, 1}), start, 3);
    renderer::Vec3 last = start;

    // Three seconds at 60 frames a second, while the hero runs toward and past the eye.
    for (int i = 1; i < 180; ++i) {
        const float hero_x = .05f * static_cast<float>(i);  // 3 units a second toward +x
        const renderer::Vec3 pivot{hero_x, 0, 1};
        const renderer::Vec3 end{hero_x - 3, 0, 2};
        renderer::Mat4 view = renderer::look_along(end, {1, 0, 0}, {0, 0, 1});
        renderer::Vec3 position = end;

        glide.step(view, position, {.elapsed = static_cast<float>(i) / 60, .pivot = pivot});
        CHECK(finite(view));
        CHECK(distance(position, last) < .25f);
        last = position;
    }
}

// Face the hero stands in front of him at the given distance and height, looking back at him.
void test_face_hero() {
    renderer::Vec3 position{};
    renderer::Vec3 forward{};

    frontend::face_hero({10, 20, 30}, 0, 2.5f, 1, position, forward);
    CHECK(distance(position, {12.5f, 20, 31}) < 1e-5f);
    CHECK(distance(forward, {-1, 0, 0}) < 1e-5f);
    frontend::face_hero({0, 0, 0}, 1.5707963f, 2, .5f, position, forward);
    CHECK(distance(position, {0, 2, .5f}) < 1e-5f);
    CHECK(distance(forward, {0, -1, 0}) < 1e-5f);
}

// Photo mode's orbit aims at the pivot, turns round it at one distance and keeps the limit; the
// lens zoom and the roll change the picture, not the eye.
void test_photo_orbit() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;
    const auto game = camera();

    frame.settings.enabled = true;
    frame.settings.speed = 10;
    frame.photo = frontend::PhotoView{
        .orbit = true,
        .pivot = {10, 9, 3},
        .limit = 6,
        .go_to = {},
        .shot = {},
        .pose = {},
        .hidden_mobys = {},
        .serial = 1
    };
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(distance(input.camera.position, game.position) < 1e-4f);
    // The view looks at the pivot: +X from the game camera's place.
    CHECK(std::abs(input.camera.view[2] + 1) < 1e-4f);

    // A sideways push turns the eye round the pivot at the same distance.
    frame.controls.right = true;
    frame.seconds = .1f;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(std::abs(distance(input.camera.position, frame.photo->pivot) - 3) < 1e-3f);
    CHECK(input.camera.position[1] != game.position[1]);

    // Pulling back stops at the limit.
    frame.controls = {};
    frame.controls.back = true;

    // Two seconds of pulling back: far past the limit.
    for (int i = 0; i < 20; ++i) {
        input.camera = game;
        tools.apply(input, frame, 1);
    }

    CHECK(std::abs(distance(input.camera.position, frame.photo->pivot) - 6) < 1e-3f);

    // Zoom narrows the lens and roll turns the picture; the eye stays put.
    frame.controls = {};
    input.camera = game;
    tools.apply(input, frame, 1);
    const auto eye = input.camera.position;
    const auto level = input.camera.view;

    frame.photo->zoom = 2;
    frame.photo->roll = .3f;
    input.camera = game;
    tools.apply(input, frame, 1);
    CHECK(distance(input.camera.position, eye) < 1e-4f);
    CHECK(std::abs(input.camera.projection[0] - game.projection[0] * 2) < 1e-4f);
    CHECK(std::abs(input.camera.projection[5] - game.projection[5] * 2) < 1e-4f);

    // Rolled, the view looks the same way (its third row) but its up turns.
    for (int column = 0; column < 3; ++column) {
        CHECK(std::abs(input.camera.view[column * 4 + 2] - level[column * 4 + 2]) < 1e-5f);
    }

    CHECK(input.camera.view != level);
}

// Fine turn slows the look and the orbit's sideways push alike, in orbit and in free flight.
void test_photo_fine_turn() {
    // Returns how far the eye's direction turns in one frame at `turn`'s speed.
    const auto turned = [](bool orbit, float turn, float look, bool push) {
        frontend::DebugCamera tools;
        frontend::CameraDebugFrame frame;
        renderer::FrameInput input;

        frame.settings.enabled = true;
        frame.settings.speed = 10;
        frame.photo = frontend::PhotoView{
            .orbit = orbit,
            .pivot = {10, 9, 3},
            .turn = turn,
            .go_to = {},
            .shot = {},
            .pose = {},
            .hidden_mobys = {},
            .serial = 1
        };
        input.camera = camera();
        tools.apply(input, frame, 1);
        const float before = frontend::DebugCamera::drawn_photo_pose().yaw;

        frame.controls.look_x = look;
        frame.controls.right = push;
        frame.seconds = .1f;
        input.camera = camera();
        tools.apply(input, frame, 1);

        return std::abs(frontend::DebugCamera::drawn_photo_pose().yaw - before);
    };

    // The look, orbiting and flying; then the push that only turns an orbit.
    CHECK(turned(true, 1, 40, false) > .05f);
    CHECK(std::abs(turned(true, .1f, 40, false) - turned(true, 1, 40, false) * .1f) < 1e-4f);
    CHECK(turned(false, 1, 40, false) > .05f);
    CHECK(std::abs(turned(false, .1f, 40, false) - turned(false, 1, 40, false) * .1f) < 1e-4f);
    CHECK(turned(true, 1, 0, true) > .05f);
    CHECK(std::abs(turned(true, .1f, 0, true) - turned(true, 1, 0, true) * .1f) < 1e-4f);
}

// Photo mode's free flight stays inside the limit's sphere round the pivot.
void test_photo_free_flight_limit() {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;

    frame.settings.enabled = true;
    frame.settings.speed = 25;
    frame.photo = frontend::PhotoView{
        .orbit = false,
        .pivot = {10, 9, 3},
        .limit = 6,
        .go_to = {},
        .shot = {},
        .pose = {},
        .hidden_mobys = {},
        .serial = 1
    };
    frame.controls.back = true;
    frame.seconds = .1f;

    // Two seconds of flying back: far past the limit.
    for (int i = 0; i < 20; ++i) {
        input.camera = camera();
        tools.apply(input, frame, 1);
    }

    CHECK(distance(input.camera.position, frame.photo->pivot) <= 6 + 1e-3f);
    CHECK(distance(input.camera.position, frame.photo->pivot) > 5);
}

// Returns how far photo mode's eye moves in one frame with `pan` of two fingers, and with the
// sideways push of a held key `fast` or not when `push`; it orbits or flies.
scene::Vec3 photo_moved(bool orbit, std::array<float, 2> pan, bool push, bool fast) {
    frontend::DebugCamera tools;
    frontend::CameraDebugFrame frame;
    renderer::FrameInput input;

    frame.settings.enabled = true;
    frame.settings.speed = 10;
    frame.photo = frontend::PhotoView{
        .orbit = orbit,
        .pivot = {10, 9, 3},
        .limit = 6,
        .go_to = {},
        .shot = {},
        .pose = {},
        .hidden_mobys = {},
        .serial = 1
    };
    input.camera = camera();
    tools.apply(input, frame, 1);
    const scene::Vec3 before = input.camera.position;

    frame.photo->pan = pan;
    frame.controls.right = push;
    frame.controls.fast = fast;
    frame.seconds = .05f;
    input.camera = camera();
    tools.apply(input, frame, 1);
    const scene::Vec3 after = input.camera.position;

    return {after[0] - before[0], after[1] - before[1], after[2] - before[2]};
}

// Two fingers move the eye to its right and up by what they ask, orbiting and flying; the camera
// looks along +X, so its right is -Y.
void test_photo_pan() {
    // Orbit and flight.
    for (const bool orbit : {true, false}) {
        const scene::Vec3 side = photo_moved(orbit, {.1f, 0}, false, false);
        const scene::Vec3 up = photo_moved(orbit, {0, .1f}, false, false);

        CHECK(std::abs(side[1] + .1f) < 1e-2f);
        CHECK(std::abs(side[2]) < 1e-3f);
        CHECK(std::abs(up[2] - .1f) < 1e-3f);
    }

    // The limit holds: 6 units up from the pivot at most.
    CHECK(photo_moved(true, {0, 50}, false, false)[2] <= 6 + 1e-3f);
}

// Faster held turns the orbit faster than the plain push.
void test_photo_orbit_faster() {
    const float plain = std::abs(photo_moved(true, {}, true, false)[1]);

    CHECK(std::abs(photo_moved(true, {}, true, true)[1]) > plain * 2);
}
}  // namespace

int main() {
    test_camera_lifecycle();
    test_gravity_orbit();
    test_review_placement();
    test_review_lighting_requires_active_freecam();
    test_live_game_culling();
    test_culling_targets();
    test_default_free_look();
    test_normalise_movement();
    test_slow_movement();
    test_analog_movement();
    test_stick_dead_zone();
    test_clip_geometry();
    test_glide_back();
    test_glide_follows_target();
    test_glide_cancelled();
    test_glide_rotations();
    test_glide_arc();
    test_glide_hero_runs_past();
    test_glide_walls();
    test_face_hero();
    test_photo_orbit();
    test_photo_fine_turn();
    test_photo_free_flight_limit();
    test_photo_pan();
    test_photo_orbit_faster();

    return openrac::test::result();
}
