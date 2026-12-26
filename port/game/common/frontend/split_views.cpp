// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Split screen (openrac/frame.h's openrac_frame_view_begin / _end, docs/port/FRAME_RECORDER.md):
// the game draws each local player's view of the world into a part of its screen, with that
// player's camera. Here each view the tick recorded is drawn with the camera the game drew it with
// into a picture of its own (the world alone: no 2D, which the frame draws over all views), and
// every view's last picture goes on the frame at its rectangle, in place of the one world a
// full-screen frame draws. A game that draws one view a tick keeps the others on screen, as the
// console's frame buffer kept them; one that draws all of them in a tick refreshes all.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/frontend/view_mobys.h"
#include "polaris/core/frame/colour_transfer.h"
#include "polaris/core/renderer.h"

namespace openrac::frontend {
namespace {

// The far plane, as the window's (scene_frame.cpp's set_camera).
constexpr float kFar = 2000.0f;

// A view's rectangle in a target's pixels, from the top left. The world fills the target's width,
// as a full-screen frame's does on a target wider than the game's picture.
struct ViewPixels {
    // The left, top, right and bottom edges, in pixels; x1 and y1 one past the last.
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    // Returns the width in pixels.
    [[nodiscard]] int width() const { return x1 - x0; }

    // Returns the height in pixels.
    [[nodiscard]] int height() const { return y1 - y0; }
};

// Converts screen fractions to bounded pixels without rounding an unbounded floating-point value.
ViewPixels view_pixels(const std::array<float, 4>& share, int width, int height) {
    // A fraction outside 0 to 1 is held to the target's edge.
    const auto at = [](float s, int size) {
        return static_cast<int>(std::lround(std::clamp(s, 0.0f, 1.0f) * static_cast<float>(size)));
    };

    return {at(share[0], width), at(share[1], height), at(share[2], width), at(share[3], height)};
}

// The camera of view `v`: the game's for that view (the tick's when the view ended with none),
// its vertical field of view the game's, opened to the view's shape in the target.
renderer::Camera view_camera(const SceneFrame& frame, const renderer::FrameView& v, float aspect) {
    host::GameState state = frame.scene.state;

    // A view the game gave a camera of its own is drawn with that camera.
    if (v.has_camera) {
        state.camera_position = v.camera.position;
        state.forward = v.camera.forward;
        state.left = v.camera.left;
        state.up = v.camera.up;

        // A view with no field of view keeps the tick's.
        if (v.camera.tan_half_fov_y > 0.0f) {
            state.tan_half_fov_x = v.camera.tan_half_fov_x;
            state.tan_half_fov_y = v.camera.tan_half_fov_y;
        }
    }

    renderer::Camera camera;

    camera.view = state.view();
    camera.position = state.camera_position;
    // The near plane: 0.25 with depth clamping, else 0.05, as scene_frame.cpp's set_camera.
    camera.projection = state.projection(aspect, frame.input.depth_clamp ? 0.25f : 0.05f, kFar);

    return camera;
}

// Returns the frame's input for view `v` drawn at `aspect`: the frame's own hand-offs cleared, and
// the view's camera.
renderer::FrameInput view_input(
    const SceneFrame& frame, const renderer::FrameView& v, float aspect
) {
    renderer::FrameInput input = frame.input;

    // The frame's own passes (its read-back copy, the temporal history, the probes' choice by
    // its depth) are the frame's, not a view's; its 2D is drawn over all views on the frame.
    input.passes = {};
    input.keep_colour = false;
    input.over_last_picture = false;
    input.gtao = false;
    input.recording = nullptr;
    input.splices = {};
    input.splices_before_world = 0;
    input.culling_camera.reset();
    // The views take turns: no view's visibility is the last view's.
    input.keep_pvs_history = false;
    input.camera = view_camera(frame, v, aspect);

    return input;
}

// Switches the buckets for view `v`: the 2D off, and the world's only on the layers this player
// recorded. Returns each bucket's switch as it was, to be put back after the view.
std::vector<std::pair<renderer::BucketRenderer*, bool>> switch_view_buckets(
    SceneRenderState& owner, const renderer::FrameView& v
) {
    std::vector<std::pair<renderer::BucketRenderer*, bool>> kept;

    // Each bucket's switch is kept, to be put back after this view.
    for (const auto& bucket : owner.renderer->renderers()) {
        kept.emplace_back(bucket.get(), bucket->enabled);

        // The 2D is drawn once, over all views, so this view's draw leaves it out.
        if (bucket->bucket() == renderer::Bucket::Hud) {
            bucket->enabled = false;
        } else if (bucket->bucket() < renderer::Bucket::Particles) {
            // One player's World calls must not enable another player's undrawn layers.
            bucket->enabled = bucket->enabled
                              && (v.layers & (1u << static_cast<unsigned>(bucket->bucket()))) != 0;
        }
    }

    return kept;
}

// Returns the strips of `strips` that view `v` draws: its own and those of no view.
std::vector<renderer::EffectStrip> strips_of_view(
    std::span<const renderer::EffectStrip> strips, const renderer::FrameView& v
) {
    std::vector<renderer::EffectStrip> own;

    std::ranges::copy_if(strips, std::back_inserter(own), [&v](const renderer::EffectStrip& strip) {
        return strip.view == 0 || strip.view == v.view + 1;
    });

    return own;
}

// Draws the world of view `v` into `picture` (`size` pixels) with its camera.
void render_view(SceneFrame& frame, const renderer::FrameView& v, renderer::FrameBuffer& picture) {
    SceneRenderState& owner = frame.owner;
    const float aspect = static_cast<float>(picture.width()) / static_cast<float>(picture.height());
    const std::vector<renderer::ScreenEffect>& effects = frame.scene.recording.screen_effects;
    renderer::FrameInput input = view_input(frame, v, aspect);
    const std::vector<renderer::EffectStrip> strips = strips_of_view(input.strips, v);

    input.strips = strips;

    // The view's effects run after its render: one weighed by distance reads the world's depth.
    input.keep_depth = std::any_of(
        v.screen_effects.begin(), v.screen_effects.end(), [&effects](std::uint32_t index) {
            return effects.at(index).reads_depth();
        }
    );

    owner.scene.choose_scenery(
        frame.graphics.draw_distance_scale(),
        input.camera.position,
        input.camera.projection,
        input.camera.view
    );
    owner.scene.update_lighting();

    renderer::RenderTarget target{picture.id(), picture.width(), picture.height(), 1.0f};

    target.depth_texture = picture.depth_texture();
    target.depth_lens = {input.camera.projection[10], input.camera.projection[14]};

    // The world alone, with only the layers this player recorded; the 2D bucket is the frame's.
    const std::vector<std::pair<renderer::BucketRenderer*, bool>> kept =
        switch_view_buckets(owner, v);

    // A split screen drawn in one capture: the mobys this view's camera draws (view_mobys.h).
    if (frame.mobys) {
        owner.scene.set_instances(
            scene::Layer::Mobys, drawn_in_view(*frame.mobys, frame.scene.live_views, v.view)
        );
    }

    owner.renderer->render(input, target);

    // The buckets' switches as they were before this view.
    for (const auto& [bucket, enabled] : kept) {
        bucket->enabled = enabled;
    }

    // Each validated post pass copies and writes only this view's target, before any composition.
    for (const std::uint32_t index : v.screen_effects) {
        owner.split_screen_effects.apply(effects.at(index), target, picture.resolved());
    }
}

// Marks every player's picture as no longer held, so none is put on the frame.
void forget(SceneRenderState& owner) {
    // Every player's picture is dropped.
    for (SceneRenderState::SplitView& v : owner.split_views) {
        v.held = false;
    }
}

// Forgets old pictures before drawing any view whose rectangle replaces the retained layout.
void forget_changed_layout(SceneRenderState& owner, std::span<const renderer::FrameView> views) {
    // The game may refresh all players or only one, so missing views alone do not change layout.
    for (const renderer::FrameView& v : views) {
        // The game also selects layouts while preparing a frame, before drawing any world.
        if (!v.has_world) {
            continue;
        }

        const bool changed =
            std::any_of(owner.split_views.begin(), owner.split_views.end(), [&v](const auto& kept) {
                return kept.held && !v.compatible_with(kept.layout);
            });

        // Forget once before drawing any replacement, so later views keep the new pictures.
        if (changed) {
            forget(owner);
            return;
        }
    }
}

// Rejects ordering that cannot yet be represented by an isolated native world post pass.
void require_effect_context(const SceneFrame& frame) {
    const auto& graphics = frame.graphics;

    const bool finishing =
        graphics.enhanced_graphics && frame.owner.enhanced_graphics_available()
        && ((graphics.bloom.enabled && graphics.bloom.strength > 0.0f) || graphics.agx_preview);
    const Result<void> supported =
        frame.scene.recording.validate_view_effect_context({frame.has_camera, finishing});

    // A rejected context is a visible worker failure, never a fallback to whole-composite processing.
    if (!supported) {
        throw std::runtime_error(supported.error().message);
    }
}

// Makes `picture` again for view `v` when its size or format is not the view's (`p`, with a depth
// texture when `sampleable`). False when it cannot be made; the failure is logged a few times.
bool fit_picture(
    const SceneRenderState& owner,
    renderer::FrameBuffer& picture,
    const renderer::FrameView& v,
    const ViewPixels& p,
    bool sampleable
) {
    // A picture of the view's size and format is used as it is.
    if (picture.width() == p.width() && picture.height() == p.height()
        && (picture.depth_texture() != 0) == sampleable
        && picture.float_colour() == owner.frame.float_colour()) {
        return true;
    }

    std::string error;

    // One sample a pixel, with a depth texture when it can be sampled.
    if (!picture.create(p.width(), p.height(), error, 1, sampleable, owner.frame.float_colour())) {
        // At most four warnings for the run.
        static log::Capped told(4);

        // Only the first few failures are logged.
        if (told()) {
            log::warn("split screen: view {}: {}", v.view, error);
        }

        return false;
    }

    return true;
}

}  // namespace

bool split_screen(const Kept& scene) {
    return std::any_of(scene.views.begin(), scene.views.end(), [](const auto& v) {
        return v.has_world;
    });
}

void draw_split_views(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;

    // A frame with no split screen keeps no player's picture for later.
    if (!split_screen(frame.scene)) {
        forget(owner);
        return;
    }

    require_effect_context(frame);

    // No renderer or no camera yet: the pictures held stay as they are.
    if (!owner.renderer || !frame.has_camera) {
        return;
    }

    const int width = frame.output.width;
    const int height = frame.output.height;
    const bool sampleable = owner.enhanced_graphics_available() && frame.graphics.enhanced_graphics;

    forget_changed_layout(owner, frame.scene.views);

    // Only a recorded world refreshes a player's retained picture.
    for (const renderer::FrameView& v : frame.scene.views) {
        // Layout-only calls and malformed coordinates do not describe a drawable view.
        if (!v.valid() || !v.has_world) {
            continue;
        }

        SceneRenderState::SplitView& kept = owner.split_views[v.view];

        kept.layout = v;
        const ViewPixels p = view_pixels(v.relative_rect(), width, height);

        // A view that covers no pixel has no picture to keep.
        if (p.width() < 1 || p.height() < 1) {
            kept.held = false;
            continue;
        }

        // A picture that cannot be made for this view is not kept.
        if (!fit_picture(owner, kept.picture, v, p, sampleable)) {
            kept.held = false;
            continue;
        }

        render_view(frame, v, kept.picture);
        kept.held = true;
    }

    // The frame's own mobys and scenery choice again, for what else reads them this frame.
    if (frame.mobys) {
        owner.scene.set_instances(scene::Layer::Mobys, *frame.mobys);
    }

    owner.scene.choose_scenery(
        frame.graphics.draw_distance_scale(),
        frame.input.camera.position,
        frame.input.camera.projection,
        frame.input.camera.view
    );
}

std::array<unsigned, renderer::kFrameViews> stream_view_pictures(
    SceneRenderState& owner, const Kept& scene, std::uint32_t& in_stream
) {
    std::array<unsigned, renderer::kFrameViews> pictures{};

    in_stream = 0;
    const renderer::FrameRecording& r = scene.recording;

    // Each World the 2D path reaches through a splice.
    for (const renderer::FrameSplice& splice : scene.splices) {
        // A splice that names no recorded command has no World to draw at.
        if (splice.command >= r.commands.size()) {
            continue;
        }

        const renderer::FrameCommand& c = r.commands[splice.command];

        // A World of a view that the 2D path reaches: that view's picture is drawn there.
        if (c.op != renderer::FrameOp::World || c.view >= r.views.size()
            || !r.views[c.view].valid()) {
            continue;
        }

        const renderer::FrameView& v = r.views[c.view];
        const SceneRenderState::SplitView& kept = owner.split_views[v.view];

        // Only a picture of that rectangle: one of another layout is put whole, before the 2D.
        if (!kept.held || kept.layout.relative_rect() != v.relative_rect()) {
            continue;
        }

        static_cast<void>(kept.picture.resolved());
        pictures[v.view] = kept.picture.colour_texture();
        in_stream |= 1u << v.view;
    }

    return pictures;
}

void put_split_views(
    SceneRenderState& owner, unsigned target, int width, int height, std::uint32_t in_stream
) {
    // Each player's held picture not already drawn by the 2D path goes on the frame whole.
    for (std::uint32_t n = 0; n < renderer::kFrameViews; ++n) {
        const SceneRenderState::SplitView& v = owner.split_views[n];

        // The 2D path draws those at their World (stream_view_pictures).
        if (!v.held || ((in_stream >> n) & 1u) != 0) {
            continue;
        }

        const ViewPixels p = view_pixels(v.layout.relative_rect(), width, height);

        // A window resized since the view was drawn: it waits for the next.
        if (p.width() != v.picture.width() || p.height() != v.picture.height()) {
            continue;
        }

        // OpenGL's rows run bottom to top.
        renderer::blit_colour(
            v.picture.resolved(),
            target,
            {{0, 0}, {p.width(), p.height()}, {p.x0, height - p.y1}, {p.x1, height - p.y0}}
        );
    }
}

void release_split_views(SceneRenderState& owner) {
    owner.split_screen_effects.release();

    // Every player's picture is freed.
    for (SceneRenderState::SplitView& v : owner.split_views) {
        v.picture.release();
        v.held = false;
    }
}

}  // namespace openrac::frontend
