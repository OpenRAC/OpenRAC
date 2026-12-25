// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frontend's geometry (game/common/frontend/geometry.h): the frame box for windows of each
// shape, the size the frame is drawn at, the blends of a moby and the camera between ticks, and the
// bound of a moby drawn between them.
// Characterisation tests: they pin what the functions return, so a change to them cannot move a
// value unseen. Each expected value is written as the arithmetic that gives it.

#include <array>
#include <cmath>
#include <limits>

#include "check.h"
#include "game/common/frontend/geometry.h"
#include "polaris/core/math.h"

namespace {

using openrac::frontend::blend_matrix;
using openrac::frontend::blend_pose;
using openrac::frontend::blend_turning;
using openrac::frontend::Box;
using openrac::frontend::box_inside;
using openrac::frontend::CameraPose;
using openrac::frontend::frame_box;
using openrac::frontend::frame_size;
using openrac::frontend::kSceneCropTicks;
using openrac::frontend::kSceneCropWaitTicks;
using openrac::frontend::kTvAspect;
using openrac::frontend::moby_sphere_envelope;
using openrac::frontend::movie_aspect;
using openrac::frontend::same_moby;
using openrac::frontend::scene_crop_step;
using openrac::frontend::scene_crop_zoom;
using openrac::frontend::SceneCrop;
using openrac::frontend::usable_camera;
using openrac::frontend::usable_view;
using openrac::renderer::Mat4;
using openrac::renderer::Vec3;

// A 16:9 picture, the wider shape the player's setting offers.
constexpr float kWideAspect = 16.0f / 9.0f;

// The render scale that draws the frame at the box's own size (percent).
constexpr int kFullScale = 100;

// How far apart two floats may be and still count as the same result of float arithmetic.
constexpr float kTolerance = 1e-5f;

// True when `box` is at (`x`, `y`) and `width` x `height`.
bool box_is(const Box& box, int x, int y, int width, int height) {
    return box.x == x && box.y == y && box.width == width && box.height == height;
}

// True when `a` and `b` differ by at most kTolerance.
bool near(float a, float b) {
    return std::fabs(a - b) <= kTolerance;
}

// True when frame_size draws a box of `box_width` x `box_height` at `scale` percent as a frame of
// `width` x `height`.
bool size_is(int box_width, int box_height, int scale, int width, int height) {
    int drawn_width = 0;
    int drawn_height = 0;

    frame_size(box_width, box_height, scale, drawn_width, drawn_height);
    return drawn_width == width && drawn_height == height;
}

// A moby's matrix: no turn, at `x`, `y`, `z`.
Mat4 moby_at(float x, float y, float z) {
    return openrac::renderer::translation({x, y, z});
}

// A camera at `position` looking along `forward` (unit), with Z up.
CameraPose camera(Vec3 position, Vec3 forward) {
    CameraPose pose;

    pose.position = position;
    pose.forward = forward;
    pose.up = {0.0f, 0.0f, 1.0f};
    pose.left = openrac::renderer::cross(pose.up, forward);

    return pose;
}

// The scene crop waits for a cut, then eases in over kSceneCropTicks ticks and out as fast.
void test_the_scene_crop_waits_then_eases() {
    SceneCrop crop;

    // Through the wait the crop does not move yet.
    for (int i = 0; i < kSceneCropWaitTicks; ++i) {
        crop = scene_crop_step(crop, true, false, false);
    }

    CHECK(near(crop.value, 0.0f));

    // Then it eases all the way in.
    for (int i = 0; i < kSceneCropTicks; ++i) {
        crop = scene_crop_step(crop, true, false, false);
    }

    CHECK(near(crop.value, 1.0f));
    CHECK(near(scene_crop_step(crop, true, false, false).value, 1.0f));

    // Off again it eases out with no wait.
    for (int i = 0; i < kSceneCropTicks; ++i) {
        crop = scene_crop_step(crop, false, false, false);
    }

    CHECK(near(crop.value, 0.0f));
}

// A camera cut takes the scene crop to its target at once, also part way through an ease.
void test_the_scene_crop_jumps_at_a_cut() {
    CHECK(near(scene_crop_step({}, true, true, false).value, 1.0f));
    CHECK(near(scene_crop_step({0.5f, kSceneCropWaitTicks}, false, true, false).value, 0.0f));
    // A cut with nothing to change moves nothing.
    CHECK(near(scene_crop_step({}, false, true, false).value, 0.0f));
}

// A scene's end takes the crop out at once with no cut, also when its bar flag clears a tick after
// its mode; a play camera's bars still ease.
void test_the_scene_crop_goes_out_as_a_scene_ends() {
    const SceneCrop scene = scene_crop_step({}, true, true, true);
    const SceneCrop out = scene_crop_step(scene, false, false, false);

    CHECK(near(out.value, 0.0f) && out.jumped);

    // The flag still on for a tick of play.
    const SceneCrop late = scene_crop_step(scene, true, false, false);

    CHECK(near(late.value, 1.0f) && !late.jumped);
    CHECK(near(scene_crop_step(late, false, false, false).value, 0.0f));

    // Bars a play camera wanted, long after a scene.
    SceneCrop play = scene;

    // More ticks than a scene's end counts for.
    for (int i = 0; i < 10; ++i) {
        play = scene_crop_step(play, true, false, false);
    }

    const float eased = scene_crop_step(play, false, false, false).value;

    CHECK(eased > 0.0f && eased < 1.0f);
}

// The crop's zoom: the wide view at 0, the 4:3 view's width at 1, half way at a half, none on 4:3.
void test_the_scene_crop_zooms_to_the_four_by_three_width() {
    // A 16:9 picture: its 4:3 part is 0.75 of its width.
    CHECK(near(scene_crop_zoom(0.0f, 0.75f), 1.0f));
    CHECK(near(scene_crop_zoom(1.0f, 0.75f), 0.75f));
    CHECK(near(scene_crop_zoom(0.5f, 0.75f), 0.875f));
    CHECK(near(scene_crop_zoom(1.0f, 1.0f), 1.0f));
    // A 21:9 picture cuts no more rows than a 16:9 one.
    CHECK(near(scene_crop_zoom(1.0f, 0.5625f), 0.75f));
}

// A window the TV's shape is filled by its 4:3 box.
void test_a_four_by_three_window_is_filled() {
    CHECK(box_is(frame_box(640, 480), 0, 0, 640, 480));
    CHECK(box_is(frame_box(640, 480, kTvAspect), 0, 0, 640, 480));
}

// A window wider than 4:3 puts the box in the middle of its width, as tall as the window.
void test_a_wide_window_centres_a_full_height_box() {
    // 720 * 4 / 3 = 960 wide, (1280 - 960) / 2 to each side.
    CHECK(box_is(frame_box(1280, 720), 160, 0, 960, 720));
    // 1080 * 4 / 3 = 1440 wide, (1920 - 1440) / 2 to each side.
    CHECK(box_is(frame_box(1920, 1080), 240, 0, 1440, 1080));
    // An ultrawide window: (2560 - 1440) / 2 to each side.
    CHECK(box_is(frame_box(2560, 1080), 560, 0, 1440, 1080));
}

// A portrait window puts the box in the middle of its height, as wide as the window.
void test_a_portrait_window_centres_a_full_width_box() {
    // 1080 * 3 / 4 = 810 tall, (1920 - 810) / 2 above and below.
    CHECK(box_is(frame_box(1080, 1920), 0, 555, 1080, 810));
}

// Odd and tiny windows round the box down, in integers, as the 4:3 path divides.
void test_odd_windows_round_the_box_down() {
    // 641 * 3 / 4 = 480 (480.75 truncated), (481 - 480) / 2 = 0 above.
    CHECK(box_is(frame_box(641, 481), 0, 0, 641, 480));
    // 333 * 4 / 3 = 444 wide, (1001 - 444) / 2 = 278 (278.5 truncated) to the left.
    CHECK(box_is(frame_box(1001, 333), 278, 0, 444, 333));
    // 1 * 3 / 4 = 0: a one-pixel window has a box no rows tall.
    CHECK(box_is(frame_box(1, 1), 0, 0, 1, 0));
    CHECK(box_is(frame_box(0, 0), 0, 0, 0, 0));
}

// A 16:9 picture fills a 16:9 window and is centred, rounded to the nearest pixel, in others.
void test_a_sixteen_by_nine_picture_rounds_to_the_nearest_pixel() {
    CHECK(box_is(frame_box(1920, 1080, kWideAspect), 0, 0, 1920, 1080));
    CHECK(box_is(frame_box(1280, 720, kWideAspect), 0, 0, 1280, 720));
    // 640 / (16 / 9) = 360 tall, (480 - 360) / 2 above.
    CHECK(box_is(frame_box(640, 480, kWideAspect), 0, 60, 640, 360));
    // 1080 * 16 / 9 = 1920 wide, (2560 - 1920) / 2 to each side.
    CHECK(box_is(frame_box(2560, 1080, kWideAspect), 320, 0, 1920, 1080));
    // 1080 / (16 / 9) = 607.5, which std::lround takes away from zero to 608.
    CHECK(box_is(frame_box(1080, 1920, kWideAspect), 0, 656, 1080, 608));
    // 1 / (16 / 9) = 0.5625, rounded to 1 row.
    CHECK(box_is(frame_box(1, 1, kWideAspect), 0, 0, 1, 1));
}

// A movie is 16:9 in a wide picture, and the game's own 4:3 frame in a 4:3 one.
void test_a_movie_is_sixteen_by_nine_in_a_wide_picture() {
    CHECK(near(movie_aspect(16.0f / 10.0f), kWideAspect));
    CHECK(near(movie_aspect(21.0f / 9.0f), kWideAspect));
    CHECK(near(movie_aspect(kTvAspect), kTvAspect));
}

// A box inside the player's picture stays in it, centred, wherever the picture is in the window.
void test_a_box_inside_the_picture_stays_in_it() {
    // A 16:10 window's picture: 1920 / (16 / 9) = 1080 tall, (1200 - 1080) / 2 above.
    CHECK(box_is(box_inside({0, 0, 1920, 1200}, kWideAspect), 0, 60, 1920, 1080));
    // A 16:10 picture on a 16:9 screen: 1728 / (16 / 9) = 972 tall, (1080 - 972) / 2 above.
    CHECK(box_is(box_inside({96, 0, 1728, 1080}, kWideAspect), 96, 54, 1728, 972));
    // A 21:9 picture on a 16:9 screen: 823 * 16 / 9 = 1463 wide, (1920 - 1463) / 2 to its left.
    CHECK(box_is(box_inside({0, 128, 1920, 823}, kWideAspect), 228, 128, 1463, 823));
    // A 4:3 picture holds a 4:3 box as it is.
    CHECK(box_is(box_inside({240, 0, 1440, 1080}, kTvAspect), 240, 0, 1440, 1080));
}

// The frame is the box at the render scale, the scale held to 25-400 percent.
void test_the_frame_is_the_box_at_the_render_scale() {
    CHECK(size_is(960, 720, kFullScale, 960, 720));
    CHECK(size_is(960, 720, 50, 960 / 2, 720 / 2));
    CHECK(size_is(1440, 1080, 200, 1440 * 2, 1080 * 2));
    // 10 percent is held to 25: a quarter of each side.
    CHECK(size_is(960, 720, 10, 960 / 4, 720 / 4));
    // 1000 percent is held to 400: 1440 * 4 = 5760 is still within the 8192 a texture may be.
    CHECK(size_is(1440, 1080, 1000, 1440 * 4, 1080 * 4));
    // 641 * 0.75 = 480.75 and 481 * 0.75 = 360.75, rounded to the nearest pixel.
    CHECK(size_is(641, 481, 75, 481, 361));
}

// A frame that would be wider or taller than a texture may be is scaled down to fit, both sides
// alike; an empty box still gives a frame of one pixel.
void test_the_frame_fits_a_texture_and_is_never_empty() {
    // 2560 * 4 = 10240 > 8192: both sides by 8192 / 10240 = 0.8.
    CHECK(size_is(2560, 1440, 400, 8192, 1440 * 4 * 4 / 5));
    CHECK(size_is(0, 0, kFullScale, 1, 1));
    // 1 * 0.25 rounds to 0, held to 1.
    CHECK(size_is(1, 1, 25, 1, 1));
}

// A moby that moved at most 4 units and turned less than the cosine 0.7 is the same moby.
void test_same_moby_takes_small_moves_and_turns() {
    CHECK(same_moby(moby_at(0, 0, 0), moby_at(4, 0, 0)));
    CHECK(!same_moby(moby_at(0, 0, 0), moby_at(4.01f, 0, 0)));
    // Turned 45 degrees about Z: X axis (0.7071, 0.7071, 0), its cosine 0.7071 >= 0.7.
    Mat4 turned = moby_at(0, 0, 0);

    turned[0] = std::sqrt(0.5f);
    turned[1] = std::sqrt(0.5f);
    CHECK(same_moby(moby_at(0, 0, 0), turned));
    // Turned 90 degrees: cosine 0.
    Mat4 quarter = moby_at(0, 0, 0);

    quarter[0] = 0.0f;
    quarter[1] = 1.0f;
    CHECK(!same_moby(moby_at(0, 0, 0), quarter));
    // A matrix with no X axis (a moby not set up yet) is never the same.
    const Mat4 empty{};

    CHECK(!same_moby(empty, empty));
}

// A moby's matrix is blended at `t`, its turn too when it is the same moby.
void test_blend_matrix_moves_part_way() {
    const Mat4 half = blend_matrix(moby_at(0, 0, 0), moby_at(2, 2, -2), 0.5f);

    CHECK(near(half[12], 1.0f) && near(half[13], 1.0f) && near(half[14], -1.0f));
    CHECK(blend_matrix(moby_at(0, 0, 0), moby_at(2, 2, -2), 0.0f)[12] == 0.0f);
    CHECK(blend_matrix(moby_at(0, 0, 0), moby_at(2, 2, -2), 1.0f) == moby_at(2, 2, -2));
    // A scale from 1 to 3 blends to 2 halfway: the axes blend for the same moby.
    Mat4 grown = moby_at(0, 0, 0);

    grown[0] = 3.0f;
    CHECK(near(blend_matrix(moby_at(0, 0, 0), grown, 0.5f)[0], 2.0f));
}

// A moby that moved more than 4 units is drawn where it is now; one that turned too far blends only
// its place.
void test_blend_matrix_takes_a_jump_or_a_turn_whole() {
    const Mat4 far = moby_at(10, 0, 0);

    CHECK(blend_matrix(moby_at(0, 0, 0), far, 0.5f) == far);
    Mat4 quarter = moby_at(2, 0, 0);

    quarter[0] = 0.0f;
    quarter[1] = 1.0f;
    const Mat4 half = blend_matrix(moby_at(0, 0, 0), quarter, 0.5f);

    CHECK(half[0] == 0.0f && half[1] == 1.0f);
    CHECK(near(half[12], 1.0f));
}

// The camera's place and axes are blended at `t`, the axes kept square to each other.
void test_blend_pose_moves_and_turns_part_way() {
    const CameraPose from = camera({0, 0, 0}, {1, 0, 0});
    const CameraPose to = camera({4, 2, 0}, {std::sqrt(0.5f), std::sqrt(0.5f), 0});
    const CameraPose half = blend_pose(from, to, 0.5f);

    CHECK(near(half.position[0], 2.0f) && near(half.position[1], 1.0f));
    // Halfway between 0 and 45 degrees is 22.5: forward (cos 22.5, sin 22.5, 0).
    const float angle = std::atan2(1.0f, 1.0f) / 2.0f;

    CHECK(near(half.forward[0], std::cos(angle)) && near(half.forward[1], std::sin(angle)));
    CHECK(near(half.forward[2], 0.0f));
    // Up stays Z; left is up x forward.
    CHECK(near(half.up[2], 1.0f));
    CHECK(near(half.left[0], -std::sin(angle)) && near(half.left[1], std::cos(angle)));
}

// The Mirrored Levels cheat reverses the game's left row; the blended pose keeps it reversed.
void test_blend_pose_keeps_a_mirrored_left() {
    CameraPose from = camera({0, 0, 0}, {1, 0, 0});
    CameraPose to = camera({4, 2, 0}, {std::sqrt(0.5f), std::sqrt(0.5f), 0});

    // Mirror both poses as the cheat does.
    for (auto* pose : {&from, &to}) {
        pose->left = {-pose->left[0], -pose->left[1], -pose->left[2]};
    }

    const CameraPose half = blend_pose(from, to, 0.5f);
    const float angle = std::atan2(1.0f, 1.0f) / 2.0f;

    CHECK(near(half.left[0], std::sin(angle)) && near(half.left[1], -std::cos(angle)));
    CHECK(near(half.up[2], 1.0f));
}

// A camera that moved more than 8 units, or turned so its forwards' cosine is below 0.7, is a cut.
void test_blend_pose_takes_a_cut_whole() {
    const CameraPose from = camera({0, 0, 0}, {1, 0, 0});
    const CameraPose moved = camera({8.01f, 0, 0}, {1, 0, 0});

    CHECK(blend_pose(from, moved, 0.5f).position == moved.position);
    const CameraPose turned = camera({0, 0, 0}, {0, 1, 0});

    CHECK(blend_pose(from, turned, 0.5f).forward == turned.forward);
    CHECK(blend_pose(from, turned, 0.5f).left == turned.left);
    // Exactly 8 units is still blended.
    const CameraPose edge = camera({8, 0, 0}, {1, 0, 0});

    CHECK(near(blend_pose(from, edge, 0.5f).position[0], 4.0f));
}

// A moby or camera moving farther than a step in a tick, but at the pace it kept the tick before, is
// the same thing at speed (a ship flying through a loading flight); a jump off that pace is not.
void test_a_kept_pace_is_blended() {
    const Vec3 pace{10, 0, 0};

    CHECK(same_moby(moby_at(0, 0, 0), moby_at(12, 1, 0), &pace));
    CHECK(!same_moby(moby_at(0, 0, 0), moby_at(12, 1, 0)));
    CHECK(!same_moby(moby_at(0, 0, 0), moby_at(-10, 0, 0), &pace));
    CHECK(near(blend_matrix(moby_at(0, 0, 0), moby_at(12, 0, 0), 0.5f, &pace)[12], 6.0f));
    CHECK(blend_matrix(moby_at(0, 0, 0), moby_at(40, 0, 0), 0.5f, &pace) == moby_at(40, 0, 0));
    const Vec3 eye_pace{20, 0, 0};
    const CameraPose from = camera({0, 0, 0}, {1, 0, 0});
    const CameraPose moved = camera({22, 0, 0}, {1, 0, 0});

    CHECK(near(blend_pose(from, moved, 0.5f, &eye_pace).position[0], 11.0f));
    CHECK(blend_pose(from, moved, 0.5f).position == moved.position);
}

// A sky shell turns part way between ticks however far its translation (in the game's sky units)
// moved; one that turned too far in a tick is a cut, taken whole.
void test_a_shell_turns_part_way() {
    const Mat4 from = moby_at(0, 0, 0);
    Mat4 to = moby_at(4096, 0, 0);

    // The X axis turned 10 degrees about Z.
    to[0] = std::cos(0.1745f);
    to[1] = std::sin(0.1745f);
    to[4] = -to[1];
    to[5] = to[0];
    const Mat4 half = blend_turning(from, to, 0.5f);

    CHECK(near(half[12], 2048.0f));
    CHECK(near(half[1], to[1] * 0.5f));
    CHECK(half[15] == 1.0f);
    Mat4 flipped = moby_at(0, 0, 0);

    flipped[0] = -1;
    CHECK(blend_turning(from, flipped, 0.5f) == flipped);
}

// The moby the envelope tests blend: its model transforms and joint-pose bounds at the two ticks.
constexpr Mat4 kEnvelopeFrom{2, .2f, 0, 0, .4f, 1, 0, 0, 0, 0, .5f, 0, 10, 20, 30, 1};
constexpr Mat4 kEnvelopeTo{0, 1, 0, 0, -2, .3f, 0, 0, 0, 0, 2, 0, 12, 21, 31, 1};
constexpr std::array<float, 4> kSphere0{11, 20, 30, 8};
constexpr std::array<float, 4> kSphere1{12, 22, 31, 8};

// Checks that `corner` of a unit cube, posed part way between two joint poses by `alpha` and drawn
// with `drawn`, is inside `bound`.
void check_corner_is_inside(
    const Mat4& drawn, const std::array<float, 4>& bound, unsigned corner, float alpha
) {
    Vec3 p0{corner & 1 ? 1.f : -1.f, corner & 2 ? 1.f : -1.f, corner & 4 ? 1.f : -1.f};

    Vec3 p1{-p0[1], p0[2], -p0[0]};
    Vec3 point;

    // The corner blended between its two poses.
    for (unsigned k = 0; k < 3; ++k) {
        point[k] = p0[k] + (p1[k] - p0[k]) * alpha;
    }

    const auto world = openrac::renderer::transform_point(drawn, point);
    float distance2 = 0;

    // The squared distance from the bound's centre.
    for (unsigned k = 0; k < 3; ++k) {
        distance2 += (world[k] - bound[k]) * (world[k] - bound[k]);
    }

    CHECK(distance2 <= bound[3] * bound[3]);
}

// Checks that the envelope of the moby blended by `alpha` holds every corner of its posed cube.
void check_the_envelope_at(float alpha) {
    auto drawn = kEnvelopeFrom;

    // The model transform drawn at this blend.
    for (unsigned i = 0; i < drawn.size(); ++i) {
        drawn[i] += (kEnvelopeTo[i] - kEnvelopeFrom[i]) * alpha;
    }

    const auto bound = moby_sphere_envelope(kSphere0, kEnvelopeFrom, kSphere1, kEnvelopeTo, drawn);

    CHECK(bound[3] > 0);

    // Each corner of a unit cube, posed part way between two joint poses, must be inside.
    for (unsigned corner = 0; corner < 8; ++corner) {
        check_corner_is_inside(drawn, bound, corner, alpha);
    }
}

// Joint poses and model transforms both interpolate. Endpoint world bounds alone need not contain
// the intermediate product (rotation plus changing pose); the envelope holds every point of it.
void test_the_moby_envelope_holds_the_blended_moby() {
    // Eleven blends from the start to the end, the ends included.
    for (unsigned step = 0; step <= 10; ++step) {
        check_the_envelope_at(static_cast<float>(step) / 10.f);
    }
}

// Checks that a moby with no bound, a flat transform or a NaN in its transform has no envelope.
void test_the_moby_envelope_is_empty_for_a_broken_moby() {
    const Mat4& from = kEnvelopeFrom;
    const Mat4& to = kEnvelopeTo;

    CHECK(moby_sphere_envelope({}, from, kSphere1, to, to)[3] == 0);
    CHECK(moby_sphere_envelope(kSphere0, openrac::renderer::scale(0), kSphere1, to, to)[3] == 0);
    auto invalid = from;

    invalid[0] = NAN;
    CHECK(moby_sphere_envelope(kSphere0, invalid, kSphere1, to, to)[3] == 0);
}

// The renderer's guard (scene_frame.cpp's set_camera): a camera with a NaN or an infinity, an eye
// out past every level, axes of no length or along one line, is refused; the game's are taken.
void test_usable_camera_refuses_what_cannot_be_drawn() {
    CHECK(usable_camera(camera({216.2f, 158.7f, 57.3f}, {0.7577f, 0.6295f, 0.1719f})));
    // The pause menu's camera (256, 256, 64) looking along +X.
    CHECK(usable_camera(camera({256, 256, 64}, {1, 0, 0})));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    CHECK(!usable_camera(camera({nan, 0, 0}, {1, 0, 0})));
    CHECK(!usable_camera(camera({0, inf, 0}, {1, 0, 0})));
    CHECK(!usable_camera(camera({0, 0, 0}, {nan, 0, 0})));
    CHECK(!usable_camera(camera({1.5e6f, 0, 0}, {1, 0, 0})));
    CHECK(usable_camera(camera({-0.9e6f, 0, 0}, {1, 0, 0})));
    // Zero rows (a camera not set yet) and rows of garbage length.
    CHECK(!usable_camera(camera({0, 0, 0}, {0, 0, 0})));
    CHECK(!usable_camera(camera({0, 0, 0}, {3, 0, 0})));
    CameraPose flat = camera({0, 0, 0}, {1, 0, 0});

    flat.up = {0, 0, 0};
    CHECK(!usable_camera(flat));
    // Looking straight along up: no side axis.
    CHECK(!usable_camera(camera({0, 0, 0}, {0, 0, 1})));
    CHECK(!usable_camera(camera({0, 0, 0}, {0.01f, 0, -1})));
    CHECK(usable_camera(camera({0, 0, 0}, {0.1f, 0, -1})));
    // Left is not what the view is built from: garbage there is no reason to refuse.
    CameraPose left = camera({0, 0, 0}, {1, 0, 0});

    left.left = {nan, nan, nan};
    CHECK(usable_camera(left));
}

// The matrices themselves: finite, a rotation that keeps volumes, a projection that looks ahead.
void test_usable_view_refuses_broken_matrices() {
    const Mat4 view = openrac::renderer::look_along({10, 20, 30}, {0, 1, 0}, {0, 0, 1});

    const Mat4 projection =
        openrac::renderer::perspective_reversed(1.0f, 16.0f / 9.0f, 0.05f, 2000.0f);
    CHECK(usable_view(view, projection));
    Mat4 broken = view;

    broken[13] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!usable_view(broken, projection));
    Mat4 inf = projection;

    inf[10] = std::numeric_limits<float>::infinity();
    CHECK(!usable_view(view, inf));
    // look_along with forward along up: a side axis of zero, the world squashed onto a line.
    CHECK(!usable_view(openrac::renderer::look_along({0, 0, 0}, {0, 0, 1}, {0, 0, 1}), projection));
    // A mirrored view is the Mirrored Levels cheat's: drawn. A projection that looks backwards is not.
    Mat4 mirrored = view;

    mirrored[0] = -mirrored[0];
    mirrored[4] = -mirrored[4];
    mirrored[8] = -mirrored[8];
    CHECK(usable_view(mirrored, projection));
    Mat4 backwards = projection;

    backwards[5] = -backwards[5];
    CHECK(!usable_view(view, backwards));
}

// Checks an attached point against the arithmetic result within float rounding tolerance.
void check_attached_point(const float point[3], const Vec3& expected) {
    // Each world coordinate must preserve the parent's local offset.
    for (int axis = 0; axis < 3; ++axis) {
        CHECK(std::fabs(point[axis] - expected[axis]) < 0.0001f);
    }
}

// Aligns current quads and delayed mesh vertices with the same displayed parent at every alpha.
void test_attached_effects_agree_across_source_ticks() {
    const Mat4 previous = openrac::renderer::translation({100, 200, 300});
    Mat4 current = previous;

    current[12] += 2;
    current[13] += 1;
    const openrac::renderer::Vec3 local{0.25f, -0.5f, 0.75f};

    // Endpoints and intermediate frames must all keep the same offset from the moving parent.
    for (const float alpha : {0.0f, 0.25f, 0.5f, 1.0f}) {
        const Mat4 drawn = blend_matrix(previous, current, alpha);
        const auto old_point = openrac::renderer::transform_point(previous, local);
        const auto new_point = openrac::renderer::transform_point(current, local);
        float mesh[3] = {old_point[0], old_point[1], old_point[2]};
        float quad[3] = {new_point[0], new_point[1], new_point[2]};

        openrac::frontend::follow_moby(previous, drawn, mesh);
        openrac::frontend::follow_moby(current, drawn, quad);
        const auto expected = openrac::renderer::transform_point(drawn, local);

        check_attached_point(mesh, expected);
        check_attached_point(quad, expected);
    }
}

// Preserves local offsets through nonuniform scale and a rotating parent's interpolated axes.
void test_attached_effects_follow_rotating_parents() {
    Mat4 source = openrac::renderer::identity();

    source[0] = 2;
    source[5] = 3;
    source[10] = 4;
    Mat4 drawn = source;

    // A quarter-turn around Z maps local +X to world +Y.
    drawn[0] = 0;
    drawn[1] = 2;
    drawn[4] = -3;
    drawn[5] = 0;
    drawn[12] = 10;
    float point[3] = {2, 6, 12};

    openrac::frontend::follow_moby(source, drawn, point);
    CHECK(std::fabs(point[0] - (10 - 6)) < 0.0001f);
    CHECK(std::fabs(point[1] - 2) < 0.0001f);
    CHECK(std::fabs(point[2] - 12) < 0.0001f);
}

// Falls back to translation for singular parent axes instead of dividing by zero.
void test_attached_effects_allow_singular_parents() {
    const Mat4 source = openrac::renderer::scale(0);
    Mat4 drawn = source;

    drawn[12] = 3;
    float point[3] = {1, 2, 3};

    openrac::frontend::follow_moby(source, drawn, point);
    CHECK(point[0] == 4);
    CHECK(point[1] == 2);
    CHECK(point[2] == 3);
}

}  // namespace

int main() {
    test_attached_effects_agree_across_source_ticks();
    test_attached_effects_follow_rotating_parents();
    test_attached_effects_allow_singular_parents();
    test_the_scene_crop_waits_then_eases();
    test_the_scene_crop_jumps_at_a_cut();
    test_the_scene_crop_goes_out_as_a_scene_ends();
    test_the_scene_crop_zooms_to_the_four_by_three_width();
    test_a_four_by_three_window_is_filled();
    test_a_wide_window_centres_a_full_height_box();
    test_a_portrait_window_centres_a_full_width_box();
    test_odd_windows_round_the_box_down();
    test_a_sixteen_by_nine_picture_rounds_to_the_nearest_pixel();
    test_a_movie_is_sixteen_by_nine_in_a_wide_picture();
    test_a_box_inside_the_picture_stays_in_it();
    test_the_frame_is_the_box_at_the_render_scale();
    test_the_frame_fits_a_texture_and_is_never_empty();
    test_same_moby_takes_small_moves_and_turns();
    test_blend_matrix_moves_part_way();
    test_blend_matrix_takes_a_jump_or_a_turn_whole();
    test_blend_pose_moves_and_turns_part_way();
    test_blend_pose_keeps_a_mirrored_left();
    test_blend_pose_takes_a_cut_whole();
    test_a_kept_pace_is_blended();
    test_a_shell_turns_part_way();
    test_the_moby_envelope_holds_the_blended_moby();
    test_the_moby_envelope_is_empty_for_a_broken_moby();
    test_usable_camera_refuses_what_cannot_be_drawn();
    test_usable_view_refuses_broken_matrices();

    return openrac::test::result();
}
