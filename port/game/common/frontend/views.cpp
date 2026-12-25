// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A mod's views of the game (interface 1.4, openrac_mod.h's openrac_view_source, sdk/docs/views.md):
// the eyes of a headset, a panel for the 2D. The mod describes its views on the game thread, and
// each is drawn from the same scene as the window and copied to the mod's texture or VkImage.
// Once the frame is submitted, the mod is told.

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "common/log.h"
#include "frontend.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "mods.h"
#include "platform/window.h"
#include "polaris/core/math.h"

namespace openrac::frontend {
namespace {

static_assert(OPENRAC_VIEW_MAX == std::tuple_size_v<decltype(SceneRenderState::views)>);

// The view frustum's planes, as the window's (scene_frame.cpp's set_camera).
constexpr float kNear = 0.05f;
constexpr float kFar = 2000.0f;
// The largest width or height of a view, in pixels, that the port draws.
constexpr int kLargest = 8192;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the views' free functions carry no state pointer (11.4)

// The mod's view source and this frame's views. Only the game thread touches them.
std::optional<openrac_view_source> g_source;  // set_view_source's
// The views the source's begin described this frame.
std::array<openrac_view, OPENRAC_VIEW_MAX> g_views{};
// How many of g_views are in use.
int g_count = 0;
bool g_pending = false;  // begin was called and end not yet
bool g_warned = false;   // a view refused once, said once

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The world position of the eye of a view matrix (a rotation and a translation, column-major).
renderer::Vec3 eye_position(const renderer::Mat4& m) {
    return {
        -(m[0] * m[12] + m[1] * m[13] + m[2] * m[14]),
        -(m[4] * m[12] + m[5] * m[13] + m[6] * m[14]),
        -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]),
    };
}

// The camera of view `v`: the game's, moved and turned to the eye and given its frustum.
renderer::Camera view_camera(const renderer::Camera& game, const openrac_view& v) {
    std::array<float, 4> turn =
        {v.orientation[0], v.orientation[1], v.orientation[2], v.orientation[3]};

    // An orientation left all zero is the camera's own.
    if (turn == std::array<float, 4>{}) {
        turn[3] = 1.0f;
    }

    renderer::Camera camera = game;

    camera.view =
        renderer::eye_view(game.view, {v.position[0], v.position[1], v.position[2]}, turn);
    camera.position = eye_position(camera.view);
    const float aspect = static_cast<float>(v.width) / static_cast<float>(v.height);
    // Match the window camera's near plane when Normal depth moves it out.
    // For perspective_reversed it is [14] / ([10] + 1).
    const float p10 = game.projection[10];
    const float p14 = game.projection[14];
    // A near plane is read from the game's projection only when it is a perspective one.
    const float game_near = p14 > 0.0f && p10 > 1.0f ? p14 / (p10 + 1.0f) : kNear;
    // A plane more than 1% past kNear is the window's moved out; else kNear stands.
    const float near_z = game_near > kNear * 1.01f ? game_near : kNear;

    // No field of view given: the game's vertical one, opened to the view's shape.
    if (v.angle_left == 0.0f && v.angle_right == 0.0f && v.angle_up == 0.0f
        && v.angle_down == 0.0f) {
        // A projection with no focal length falls back to 1, a 90 degree field of view.
        const float focal = game.projection[5] > 0.0f ? game.projection[5] : 1.0f;

        // The field of view is twice the angle whose tangent is 1 over the focal length.
        camera.projection =
            renderer::perspective_reversed(2.0f * std::atan(1.0f / focal), aspect, near_z, kFar);
    } else {
        camera.projection = renderer::perspective_off_centre_reversed(
            v.angle_left, v.angle_right, v.angle_up, v.angle_down, near_z, kFar
        );
    }

    return camera;
}

// Draws view `v` of the frame's scene into `picture`.
void render_view(SceneFrame& frame, const openrac_view& v, renderer::FrameBuffer& picture) {
    SceneRenderState& owner = frame.owner;
    renderer::FrameInput input = frame.input;

    // The window's own passes (its read-back copy, the temporal history, the probes' choice by
    // its depth) are the window's picture's, not a view's.
    input.passes = {};
    input.keep_colour = false;
    input.over_last_picture = false;
    // Ambient occlusion keeps targets of the window's size: a view of another would make them anew.
    input.gtao = false;

    // A 2D panel draws only the 2D that follows the world, on a clear see-through background.
    if (v.kind == OPENRAC_VIEW_2D) {
        input.splices = input.splices.subspan(input.splices_before_world);
        input.splices_before_world = 0;
        input.clear_colour = {0.0f, 0.0f, 0.0f, 0.0f};
    } else {
        // A view of the world: the game's camera moved to the view's eye.
        input.camera = view_camera(frame.input.camera, v);
    }

    const float aspect = static_cast<float>(v.width) / static_cast<float>(v.height);

    renderer::RenderTarget target{
        picture.id(), v.width, v.height, std::min(1.0f, kTvAspect / aspect)
    };
    target.depth_texture = picture.depth_texture();

    // The buckets the kind leaves out, given back as the frame had them.
    std::vector<std::pair<renderer::BucketRenderer*, bool>> kept;

    // A world view leaves out the 2D, a 2D panel the world; the rest are drawn.
    for (const auto& bucket : owner.renderer->renderers()) {
        const bool hud = bucket->bucket() == renderer::Bucket::Hud;

        const bool drop =
            (v.kind == OPENRAC_VIEW_WORLD && hud) || (v.kind == OPENRAC_VIEW_2D && !hud);

        // A bucket left out is switched off for this view and noted, to be put back.
        if (drop) {
            kept.emplace_back(bucket.get(), bucket->enabled);
            bucket->enabled = false;
        }
    }

    owner.renderer->render(input, target);

    // The buckets' switches as the frame had them.
    for (const auto& [bucket, enabled] : kept) {
        bucket->enabled = enabled;
    }
}

// Copies the view's picture where the mod said. False when it could not be.
bool copy_out(const openrac_view& v, const renderer::FrameBuffer& picture) {
    // A VkImage needs the mod to have asked for the queue, or it cannot be used safely.
    if (v.image != nullptr && !mods::view_source_can_use_vulkan()) {
        // Warned once a run.
        if (!g_warned) {
            log::warn("mod views: a native Vulkan image requires \"vulkan_queue\": true");
            g_warned = true;
        }

        return false;
    }

    // A view with no image is left for the mod to read as `picture`.
    return v.image == nullptr
           || platform::copy_to_vulkan_image(
               picture.colour_texture(), v.image, v.image_layout, v.width, v.height
           );
}

// Makes `picture` again for view `index` (`v`) when its size or format is not the view's, with a
// depth texture when `sampleable`. False, with a warning, when it cannot be made.
bool fit_picture(
    renderer::FrameBuffer& picture, const openrac_view& v, int index, bool sampleable
) {
    // A picture of the view's size and format is used as it is.
    if (picture.width() == v.width && picture.height() == v.height
        && (picture.depth_texture() != 0) == sampleable) {
        return true;
    }

    std::string error;

    // One sample a pixel, with a depth texture when it can be sampled.
    if (!picture.create(v.width, v.height, error, 1, sampleable)) {
        log::warn("mod views: view {}: {}", index, error);
        return false;
    }

    return true;
}

// Draws view `index` (anew when `world`) and gives it to the mod.
void draw_view(SceneFrame& frame, int index, bool world) {
    SceneRenderState& owner = frame.owner;
    openrac_view& v = g_views[index];

    v.drawn = 0;
    v.picture = 0;

    // Sizes and kinds the port does not draw: the view is left out, said once.
    if (v.width < 1 || v.height < 1 || v.width > kLargest || v.height > kLargest
        || v.kind > OPENRAC_VIEW_2D) {
        // Warned once a run.
        if (!g_warned) {
            log::warn(
                "mod views: view {} is {} by {} of kind {}, which is not drawn",
                index,
                v.width,
                v.height,
                v.kind
            );
            g_warned = true;
        }

        return;
    }

    renderer::FrameBuffer& picture = owner.views[index];
    const bool sampleable = enhanced_graphics_available() && frame.graphics.enhanced_graphics;

    // A view is drawn anew only on a frame that draws the world, and once the renderer exists.
    if (world && owner.renderer) {
        // A picture that cannot be made for this view leaves it undrawn.
        if (!fit_picture(picture, v, index, sampleable)) {
            return;
        }

        render_view(frame, v, picture);
        v.drawn = 1;
    }

    // Nothing drawn at this size yet: nothing to give.
    if (picture.width() != v.width || picture.height() != v.height) {
        return;
    }

    v.picture = picture.colour_texture();

    // A failed copy is warned of once a run.
    if (!copy_out(v, picture) && !g_warned) {
        log::warn(
            "mod views: view {} cannot be copied where the mod said (openrac_view's texture or "
            "image)",
            index
        );
        g_warned = true;
    }
}

}  // namespace

const openrac_graphics* mod_graphics() {
    // The description handed out; it lives for the program, and is filled anew on each call.
    static openrac_graphics graphics{};

    graphics = openrac_graphics{};
    graphics.size = sizeof graphics;

    // No window: nothing to draw with yet.
    if (!g || !g->window) {
        return &graphics;
    }

    const platform::VulkanNative native = platform::vulkan_native();

    // OpenGL hands nothing out: mods draw their own only with Vulkan.
    if (native.device == nullptr) {
        return &graphics;
    }

    graphics.backend = OPENRAC_GRAPHICS_VULKAN;
    graphics.vk_instance = native.instance;
    graphics.vk_physical_device = native.physical_device;
    graphics.vk_device = native.device;
    graphics.vk_queue = native.queue;
    graphics.vk_queue_family = native.queue_family;
    graphics.vk_queue_index = native.queue_index;
    graphics.vk_get_instance_proc_addr = native.get_instance_proc_addr;

    return &graphics;
}

void set_view_source(const openrac_view_source* source) {
    // A source given is kept by value; none stops the views.
    if (source != nullptr) {
        g_source = *source;
    } else {
        // No source: no views from now on.
        g_source.reset();
    }

    g_pending = false;
    g_count = 0;
}

bool views_wanted() {
    return g_source.has_value();
}

void begin_views() {
    // A frame drawn twice before its swap (none should be) ends the first one's views first.
    finish_views();
    g_views = {};
    // The source says how many views it wants; held to 0 to OPENRAC_VIEW_MAX.
    // NOLINTBEGIN(bugprone-unchecked-optional-access): its callers check views_wanted() first
    g_count = std::clamp(
        g_source->begin(g_source->user, g_views.data(), OPENRAC_VIEW_MAX), 0, OPENRAC_VIEW_MAX
    );
    // NOLINTEND(bugprone-unchecked-optional-access)
    g_pending = true;
}

void draw_views(SceneFrame& frame, bool world) {
    // Each view the source described, in its order.
    for (int i = 0; i < g_count; ++i) {
        draw_view(frame, i, world);
    }
}

void finish_views() {
    // The mod is told once per begin, and only while it still has a source.
    if (g_pending && g_source) {
        g_pending = false;
        g_source->end(g_source->user, g_views.data(), g_count);
    }
}

void release_views(SceneRenderState& owner) {
    finish_views();

    // Told once: the views end with the context.
    if (g_source && g_source->closing != nullptr) {
        g_source->closing(g_source->user);
    }

    g_source.reset();

    // The views' pictures are freed.
    for (renderer::FrameBuffer& picture : owner.views) {
        picture.release();
    }
}

}  // namespace openrac::frontend
