// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' overlay of mod_overlay.h: the table of calls each callback is handed, the top layer's
// list and the GPU drawing of both layers.

#include "mod_overlay.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "button_labels.h"
#include "frontend.h"
#include "mods.h"
#include "openrac/openrac_mod.h"
#include "polaris/features/ui/overlay_draw.h"
#include "polaris/features/ui/overlay_images.h"
#include "polaris/features/ui/overlay_list.h"

namespace openrac::frontend::mod_overlay {

namespace {

// The frame a callback draws on.
struct Frame {
    // The frame's camera, or null when points are not to be projected onto it.
    const renderer::Camera* camera = nullptr;
    // The list the callbacks fill; its owner outlives the callbacks' run.
    renderer::ui::OverlayList* list = nullptr;
    // The mod whose callback last drew, for the blend it set: each callback starts with alpha.
    const openrac_mod* drawer = nullptr;
};

// The list of the frame, for the mod whose callback is running: its blend starts as alpha, not as
// the one the callback before it left (the list's blend is the frame's, the callbacks run in turn).
renderer::ui::OverlayList& list_for_caller(Frame& frame) {
    const openrac_mod* caller = mods::overlay_mod();

    // A new mod's first call resets the blend; later calls of the same mod keep the one it set.
    if (caller != frame.drawer) {
        frame.drawer = caller;
        frame.list->set_blend(OPENRAC_OVERLAY_BLEND_ALPHA);
    }

    return *frame.list;
}

// Writes where `world` is on the frame into `sx`, `sy` (the mods' project call). Returns 1, or 0
// without a camera, with a null argument, or for a point behind the camera or off the picture.
int project(void* context, const float world[3], float* sx, float* sy) {
    const auto* frame = static_cast<const Frame*>(context);
    float x = 0;
    float y = 0;

    // A frame without a matching camera, or an argument a mod left null, has nothing to project.
    if (frame->camera == nullptr || world == nullptr || sx == nullptr || sy == nullptr
        || !renderer::ui::overlay_project(
            frame->camera->view, frame->camera->projection, {world[0], world[1], world[2]}, x, y
        )) {
        return 0;
    }

    *sx = x;
    *sy = y;

    return 1;
}

// Adds a filled rectangle for the calling mod (the mods' rect call).
// NOLINTNEXTLINE(readability-function-size): six parameters, the mod ABI's openrac_overlay rect call
void rect(void* context, float x, float y, float w, float h, std::uint32_t rgba) {
    list_for_caller(*static_cast<Frame*>(context)).rect(x, y, w, h, rgba);
}

// The button tokens (interface 1.31) as the player's device has them: button_labels.h.
// NOLINTNEXTLINE(readability-function-size): six parameters, the mod ABI's openrac_overlay text call
void text(void* context, float x, float y, float height, std::uint32_t rgba, const char* line) {
    // A null line from a mod draws nothing.
    if (line != nullptr) {
        list_for_caller(*static_cast<Frame*>(context))
            .text(x, y, height, rgba, button_labels::overlay_text(line));
    }
}

// How this callback's rectangles and text that follow are laid over the frame.
int set_blend(void* context, std::uint32_t blend) {
    return list_for_caller(*static_cast<Frame*>(context)).set_blend(blend) ? 1 : 0;
}

// Returns the fade for `distance`: 1 up to `near_distance`, falling to 0 at `far_distance`.
float fade(void*, float distance, float near_distance, float far_distance) {
    return renderer::ui::overlay_fade(distance, near_distance, far_distance);
}

// The mod's own pictures (interface 1.41): another's id draws nothing.
// NOLINTNEXTLINE(readability-function-size): eight parameters, the mod ABI's openrac_overlay image call
void image(
    void* context, int id, float x, float y, float w, float h, float angle, std::uint32_t rgba
) {
    // Only the calling mod's own pictures are drawn.
    if (renderer::ui::overlay_images::owns(mods::overlay_mod(), id)) {
        list_for_caller(*static_cast<Frame*>(context)).image(id, x, y, w, h, angle, rgba);
    }
}

// Adds the mod's picture `id` as a quad: `xy` its four corners' x and y, `uv` the matching places
// on the picture (eight floats each). A null array or another mod's id draws nothing.
void image_quad(void* context, int id, const float xy[8], const float uv[8], std::uint32_t rgba) {
    // Mods pass raw arrays: a missing one, or another mod's picture, is dropped.
    if (xy == nullptr || uv == nullptr
        || !renderer::ui::overlay_images::owns(mods::overlay_mod(), id)) {
        return;
    }

    std::array<float, 8> corners{};
    std::array<float, 8> places{};

    std::copy(xy, xy + corners.size(), corners.begin());
    std::copy(uv, uv + places.size(), places.begin());
    list_for_caller(*static_cast<Frame*>(context)).image_quad(id, corners, places, rgba);
}

// Returns the width of `line` at `height` as the overlay's text draws it.
float text_width(void* context, float height, const char* line) {
    // A null line from a mod has no width.
    return line != nullptr ? static_cast<Frame*>(context)
                                 ->list->text_width(height, button_labels::overlay_text(line))
                           : 0.0f;
}

// The table a callback is handed, for `frame` and `layer`.
openrac_overlay table_for(Frame& frame, std::uint32_t phase, std::uint32_t layer, float aspect) {
    openrac_overlay overlay{};

    overlay.size = sizeof overlay;
    overlay.phase = phase;
    overlay.context = &frame;
    overlay.project = project;
    overlay.rect = rect;
    overlay.text = text;
    overlay.fade = fade;
    overlay.text_width = text_width;
    overlay.set_blend = set_blend;
    overlay.image = image;
    overlay.image_quad = image_quad;
    overlay.layer = layer;
    overlay.aspect = aspect;

    return overlay;
}

// The module's state: the top layer's list and the GPU drawers of both layers.
struct State {
    // The top layer's list, filled each frame by the mods' callbacks.
    renderer::ui::OverlayList list;
    // The pictures' textures, for both drawings: a picture drawn in both is uploaded once. Both
    // draw on the thread that holds the graphics (the render thread when there is one: run_graphics
    // hands the top layer to it, and the frame under the HUD is its job), one at a time.
    renderer::ui::OverlayTextures textures;
    renderer::ui::OverlayDraw draw{textures};
    // The drawing under the game's 2D, drawn with the frame: its own program and buffer.
    renderer::ui::OverlayDraw under_hud{textures};
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions carry no state pointer (11.4)

// The one state. draw fills `list` on the window thread; the GPU members are used on the thread
// holding the graphics.
State g_state;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

// NOLINTNEXTLINE(readability-function-size): eight parameters, kept for interpolation.cpp's call
void draw(
    const renderer::Camera& camera,
    bool has_camera,
    bool world_under_menu,
    std::uint32_t phase,
    unsigned framebuffer,
    int width,
    int height,
    float aspect
) {
    // No mod draws on frames of this phase.
    if (!mods::overlay_wanted(phase)) {
        return;
    }

    // A level in play is drawn over only with its world, as on_overlay draws it.
    if (phase == OPENRAC_OVERLAY_PLAYING && !has_camera) {
        return;
    }

    // A menu's frame has a camera that matches its picture only where the world is drawn live under
    // it (the pause menu): the vendor's and the others show a picture the game took, or a camera of
    // the menu's own. Without one `project` says no and the rest draws as it does.
    const bool projects = has_camera && (phase != OPENRAC_OVERLAY_MENU || world_under_menu);

    // A frame given no aspect takes the shape of its pixels.
    g_state.list.begin(
        aspect > 0.0f ? aspect : static_cast<float>(width) / static_cast<float>(height)
    );
    Frame frame{projects ? &camera : nullptr, &g_state.list};

    const openrac_overlay overlay =
        table_for(frame, phase, OPENRAC_OVERLAY_LAYER_TOP, g_state.list.aspect());
    mods::run_overlays(overlay);
    // The lambda runs on the thread holding the graphics (the render thread when there is one).
    run_graphics([&] {
        g_state.draw
            .draw(framebuffer, width, height, g_state.list.vertices(), g_state.list.batches());
    });
}

void record_under_hud(std::uint32_t phase, float aspect, renderer::ui::OverlayList& out) {
    out.begin(aspect);

    // No mod draws under the 2D on this phase: `out` stays empty.
    if (!mods::overlay_wanted_under_hud(phase)) {
        return;
    }

    Frame frame{nullptr, &out};

    const openrac_overlay overlay =
        table_for(frame, phase, OPENRAC_OVERLAY_LAYER_UNDER_HUD, out.aspect());
    mods::run_overlays(overlay);
}

void draw_under_hud(
    const renderer::ui::OverlayList& list, unsigned framebuffer, int width, int height
) {
    // An empty list costs no draw.
    if (!list.vertices().empty()) {
        g_state.under_hud.draw(framebuffer, width, height, list.vertices(), list.batches());
    }
}

void release() {
    g_state.draw.release();
    g_state.under_hud.release();
    g_state.textures.release();
}

}  // namespace openrac::frontend::mod_overlay
