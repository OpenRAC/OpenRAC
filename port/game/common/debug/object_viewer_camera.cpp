// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Unity-style scene controls scoped to the preview image, never the gameplay camera.
#include <algorithm>
#include <cmath>

#include "debug/overlay.h"
#include "renderer/gl/gl.h"

namespace openrac::frontend::debug_overlay {
namespace {
// Looks around by the drag and moves the eye with the fly keys (WASD, Q and E); the wheel scales
// the fly speed.
void fly_camera() {
    auto& p = s.object_viewer;
    const auto& io = ImGui::GetIO();

    p.orbit.navigate(io.MouseDelta.x, io.MouseDelta.y, true);
    renderer::Vec3 move{
        float(ImGui::IsKeyDown(ImGuiKey_D)) - float(ImGui::IsKeyDown(ImGuiKey_A)),
        float(ImGui::IsKeyDown(ImGuiKey_E)) - float(ImGui::IsKeyDown(ImGuiKey_Q)),
        float(ImGui::IsKeyDown(ImGuiKey_S)) - float(ImGui::IsKeyDown(ImGuiKey_W))
    };
    // Shift flies four times as fast.
    const float factor = p.orbit.fly_speed * io.DeltaTime * (io.KeyShift ? 4.f : 1.f);

    move = renderer::normalize(move);

    // The unit direction is scaled to this frame's share of the fly speed.
    for (float& c : move) {
        c *= factor;
    }

    p.orbit.travel(move);
    // Each wheel notch scales the fly speed by e to the 0.2, kept between 0.05 and 100.
    p.orbit.fly_speed = std::clamp(p.orbit.fly_speed * std::exp(io.MouseWheel * .2f), .05f, 100.f);
}

#ifdef OPENRAC_LIGHT_AUTHORING
// Picks the light handles' mode with W, E and R. `right` says whether the right button is down.
void pick_gizmo_mode(bool right) {
    auto& p = s.object_viewer;
    const auto& io = ImGui::GetIO();

    // W, E and R pick the light handles' mode, as in Unity, unless flying or typing.
    if (!right && !io.WantTextInput && p.lighting) {
        // W: move.
        if (ImGui::IsKeyPressed(ImGuiKey_W)) {
            p.gizmo_mode = 0;
        }

        // E: rotate.
        if (ImGui::IsKeyPressed(ImGuiKey_E)) {
            p.gizmo_mode = 1;
        }

        // R: range.
        if (ImGui::IsKeyPressed(ImGuiKey_R)) {
            p.gizmo_mode = 2;
        }
    }
}
#endif

// Alt+left orbits, middle pans, Alt+right dollies; right-drag enables free look and fly keys.
void camera_controls() {
    auto& p = s.object_viewer;
    const auto& io = ImGui::GetIO();

    // The controls act only while the pointer is over the picture or a drag begun there goes on.
    if (!ImGui::IsItemHovered() && !ImGui::IsItemActive()) {
        return;
    }

    const bool right = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);

    // Alt with the left button orbits around the object.
    if (io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        p.orbit.navigate(io.MouseDelta.x, io.MouseDelta.y, false);
    } else if (right && io.KeyAlt) {
        // Alt with the right button dollies in and out by the drag.
        p.orbit.move(0, 0, (io.MouseDelta.x - io.MouseDelta.y) * .1f);
    } else if (right) {
        // The right button alone looks around, and the fly keys move the eye.
        fly_camera();
    } else if (middle) {
        // The middle button pans by the drag; 64 pixels is the least height the pan is scaled by.
        const float scale = p.orbit.distance / std::max(p.image_size.y, 64.f);

        p.orbit.travel({-io.MouseDelta.x * scale, io.MouseDelta.y * scale, 0});
    }

    // Without the right button, the wheel zooms.
    if (!right && io.MouseWheel != 0) {
        p.orbit.move(0, 0, io.MouseWheel);
    }

    // F frames the object again, unless a text box has the keyboard.
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F)) {
        p.orbit = {};
    }

#ifdef OPENRAC_LIGHT_AUTHORING
    pick_gizmo_mode(right);
#endif
}
}  // namespace

void object_viewer_picture(const Shown& shown) {
    auto& p = s.object_viewer;
    const auto& io = ImGui::GetIO();

    // The picture is at least 64 by 140 pixels, at most 600 tall, and leaves 55 dp below it.
    p.image_size.x = std::max(64.f, ImGui::GetContentRegionAvail().x);
    p.image_size.y = std::max(140.f, std::min(600.f, ImGui::GetContentRegionAvail().y - dp(55)));
    p.image_low = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(
        "Object scene view",
        p.image_size,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
            | ImGuiButtonFlags_MouseButtonMiddle
    );
    const float aspect = p.image_size.x / p.image_size.y;
#ifdef OPENRAC_LIGHT_AUTHORING
    const bool manipulated = object_light_gizmos(p.orbit.camera(aspect), true);
#else
    const bool manipulated = false;
#endif

    // The camera moves only when the light handles did not take the pointer.
    if (!manipulated) {
        camera_controls();
    }

#ifdef OPENRAC_LIGHT_AUTHORING
    update_object_preview_lights();
#endif
    const auto result = p.renderer.draw(
        int(p.image_size.x * io.DisplayFramebufferScale.x),
        int(p.image_size.y * io.DisplayFramebufferScale.y),
        p.orbit
    );
    p.draw_error = result ? std::string{} : result.error().message;
    const ImVec2 high{p.image_low.x + p.image_size.x, p.image_low.y + p.image_size.y};
    auto* draw = ImGui::GetWindowDrawList();

    // The render target is upside down for ImGui, so its v runs from 1 to 0.
    draw->AddImage(ImTextureID(p.renderer.texture()), p.image_low, high, {0, 1}, {1, 0});
    draw->PushClipRect(p.image_low, high, true);
    object_viewer_bones(p.orbit.camera(aspect));
#ifdef OPENRAC_LIGHT_AUTHORING
    object_light_gizmos(p.orbit.camera(aspect), false);
#endif
    draw->PopClipRect();
    // The private draw left its own target bound; the game's framebuffer and viewport come back.
    gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, 0);
    gl::glViewport(0, 0, shown.window_width, shown.window_height);
    ImGui::TextWrapped(
        "Alt+LMB orbit | MMB pan | RMB look + WASD/QE fly | Shift faster | Wheel zoom | F frame"
    );
}
}  // namespace openrac::frontend::debug_overlay
