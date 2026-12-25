// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frontend's geometry: where the game's picture sits in the window, at what size it is drawn,
// and the camera and the mobys drawn part way between two ticks. Arithmetic on what it is given
// only: nothing here reads the player's settings or the frontend's state (frontend.cpp passes them
// in), so that tests/frontend_geometry_test.cpp can pin each result.

#pragma once

#include <array>

#include "polaris/core/math.h"

namespace openrac::frontend {

// The shape of the picture the game was made for: a 4:3 TV.
constexpr float kTvAspect = 4.0f / 3.0f;

// A rectangle of the window, in window pixels.
struct Box {
    int x;       // The margin to its left.
    int y;       // The margin above or below it (the window's height left over, halved).
    int width;   // Its width.
    int height;  // Its height.
};

// A camera's place and axes: the part of a tick's view that is drawn part way between ticks.
struct CameraPose {
    renderer::Vec3 position{};  // Where the eye is, in game units.
    renderer::Vec3 forward{};   // The unit axis it looks along.
    renderer::Vec3 left{};      // The unit axis to its left.
    renderer::Vec3 up{};        // The unit axis above it.
};

// The game's frame as the TV showed it: 4:3 (the PS2's 512x448 PAL / 512x416 NTSC buffer), the
// largest such box in the window, centred; the rest of the window is black. As ReRAC's game frame
// (crates/rc-engine/src/display.rs; ISC License, Copyright (c) 2026 ReRAC contributors): the frame
// keeps the game's framing whatever the window's shape. `aspect`: a wider picture (the player's
// setting, settings.h), which shows more of the world to the sides.
Box frame_box(int window_width, int window_height, float aspect = kTvAspect);

// The movies the games draw themselves are 16:9 pictures squeezed into the 4:3 frame (seen in game
// code: BuildAspectBlitStrips).
constexpr float kMovieAspect = 16.0f / 9.0f;

// The shape a movie's frame is shown in for a player's picture of shape `aspect`: 16:9, which
// stretches the squeezed frame back, or 4:3 where the game draws its own letterbox into the frame.
float movie_aspect(float aspect);

// The largest box of shape `aspect` inside the player's picture `picture`, centred in it, in the
// window's pixels.
Box box_inside(const Box& picture, float aspect);

// Ticks the scene crop takes to come in or go out (Going Commando's cutscenes in 16:9).
constexpr int kSceneCropTicks = 15;

// Ticks the scene crop waits for a camera cut before it starts to ease: a cutscene's first shot
// often comes a few ticks after the game asks for its bars.
constexpr int kSceneCropWaitTicks = 20;

// Ticks after a scene in which the crop still goes out at once: the game clears its bar flag and
// its mode word up to a tick apart.
constexpr int kSceneEndTicks = 2;

// The scene crop (Going Commando's cutscenes in 16:9): how far it is in, 0-1, and how many ticks
// it has waited for a cut.
struct SceneCrop {
    float value = 0.0f;  // 0: the wide view; 1: the 4:3 view across the picture.
    int waited = 0;      // Ticks waited for a cut since `value` last met its target.
    int since_scene = kSceneEndTicks + 1;  // Ticks since a scene played; 0 while one does.
    bool jumped = false;                   // This tick took it to its target at once.
};

// The scene crop one tick later. Where it is not at its target (1 when `wanted`, else 0): at a
// camera cut (`cut`) it goes there at once, where nobody sees a jump; else it eases there in
// kSceneCropTicks steps, going in only after kSceneCropWaitTicks ticks without a cut. As a scene
// ends it goes out at once, cut or not, so play never starts zoomed in (`scene`: one plays this
// tick).
SceneCrop scene_crop_step(SceneCrop crop, bool wanted, bool cut, bool scene);

// The part of the 4:3 view's rows a scene crop leaves at least: a 16:9 picture's.
constexpr float kSceneCropRows = 0.75f;

// The world view's zoom for a scene crop of `crop` (0-1) on a picture whose 4:3 part is
// `picture_scale` of its width: 1 (the wide view) at 0, `picture_scale` (the 4:3 view's width
// across the picture, its top and bottom cut) at 1, eased between; past 16:9 it stays at 16:9's
// kSceneCropRows. Both tangents are multiplied by it. A picture no wider than 4:3 (`picture_scale`
// 1 or more) keeps 1.
float scene_crop_zoom(float crop, float picture_scale);

// The size the frame is drawn at for a picture of box_width x box_height window pixels: the
// player's render scale of it, held to what a texture can be on any card the port runs on.
// `render_scale`: the player's render scale in percent (settings.h), held to 25-400. The size goes
// to `width` and `height`, each at least 1.
void frame_size(int box_width, int box_height, int render_scale, int& width, int& height);

// Whether `to` can be the moby `from` was a tick before: it moved at most 4 units (16 is that
// squared) and its X axis turned by less than about 45 degrees (0.7 is that angle's cosine).
// `pace`, when known: the move it made the tick before (from two ticks ago to `from`). A moby that
// moves farther in a tick but keeps its pace (this tick's move within 4 units of that one) is the
// same moby moving fast, not a slot used again or a teleport: a ship flying through a scene.
bool same_moby(
    const renderer::Mat4& from, const renderer::Mat4& to, const renderer::Vec3* pace = nullptr
);

// Whether a move of `step` in a tick is one thing moving, not a jump: at most `limit` (squared) long,
// or within `limit` of `pace`, the move the tick before, when known (kept its pace).
bool kept_pace(const renderer::Vec3& step, float limit_squared, const renderer::Vec3* pace);

// `from` turned part way to `to` with its translation, `t` from 0 (`from`) to 1 (`to`), however far
// it moved; `to` when its X axis turned more than about 45 degrees (a cut). For what turns in place
// and is far by its own units: a sky shell (its translation in the game's sky units).
renderer::Mat4 blend_turning(const renderer::Mat4& from, const renderer::Mat4& to, float t);

// Moves an attached world-space point from its source parent transform to the displayed one.
// Singular source axes fall back to translation, preserving the point's finite position.
void follow_moby(const renderer::Mat4& source, const renderer::Mat4& drawn, float point[3]);

// A moby's matrix part way from the last tick's to this one's, or this one's when it moved too far
// or turned too much in a tick to be the same thing moving (a moby slot used again, a teleport).
// `t`: how far, from 0 (`from`) to 1 (`to`). `pace`: as same_moby's.
renderer::Mat4 blend_matrix(
    const renderer::Mat4& from,
    const renderer::Mat4& to,
    float t,
    const renderer::Vec3* pace = nullptr
);

// Whether a camera moving from `from` to `to` in a tick is a cut (another shot), as blend_pose
// judges it: it moved more than 8 units off `pace`, or turned too far.
bool camera_cut(const CameraPose& from, const CameraPose& to, const renderer::Vec3* pace = nullptr);

// The camera part way from the last tick's to this one's (a cut is not blended): a camera that
// moved more than 8 units (64 is that squared), or turned so far that its forward axes' cosine is
// below 0.7, is `to`. `t`: how far, from 0 (`from`) to 1 (`to`). `pace`, when known: the eye's move
// the tick before; a camera that moved farther but kept that pace (within 8 units of it) is the same
// shot moving fast (a flight's camera chasing the ship), not a cut.
CameraPose blend_pose(
    const CameraPose& from, const CameraPose& to, float t, const renderer::Vec3* pace = nullptr
);

// The farthest an eye may be from the world's origin, along any axis, and still be a camera the
// world is drawn from (game units): far past every level, which span a few thousand units, and well
// short of where a float can no longer tell a unit apart.
constexpr float kFarthestEye = 1.0e6f;

// Whether the world can be drawn from `pose`: every number finite, the eye no farther out than
// kFarthestEye, forward and up near unit length (0.5 to 2: the game keeps them unit) and not
// within about 2.5 degrees of parallel (a cosine of 0.999), so that look_along has a side axis.
// The left axis is not read: the view is built from forward and up only.
bool usable_camera(const CameraPose& pose);

// Whether a view and a projection can draw a frame: every entry finite, the view's rotation a
// rotation (its determinant near 1, not squashed flat or flipped), and the projection's two
// focal entries positive.
bool usable_view(const renderer::Mat4& view, const renderer::Mat4& projection);

// Returns a world sphere (centre, radius) that holds a moby drawn with `drawn`, a matrix part way
// between `from` and `to`, whose joint poses blend between the ones `from_sphere` and `to_sphere`
// bound at those ticks: a conservative bound for linearly blended joint poses and model matrices.
// A missing endpoint bound, or a singular transform, returns an unknown sphere (radius 0).
std::array<float, 4> moby_sphere_envelope(
    const std::array<float, 4>& from_sphere,
    const renderer::Mat4& from,
    const std::array<float, 4>& to_sphere,
    const renderer::Mat4& to,
    const renderer::Mat4& drawn
);

}  // namespace openrac::frontend
