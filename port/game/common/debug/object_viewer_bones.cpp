// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// General skeleton overlay and studio projection, independent of enhanced light authoring.
#include <cmath>

#include "debug/overlay.h"

namespace openrac::frontend::debug_overlay {
// Project normalized studio coordinates into this image; objects behind the eye have no handle.
std::optional<ImVec2> object_viewer_project(const renderer::Camera& camera, renderer::Vec3 p) {
    const auto& view = s.object_viewer;
    const auto clip = renderer::multiply(camera.projection, camera.view);
    const float w = clip[3] * p[0] + clip[7] * p[1] + clip[11] * p[2] + clip[15];

    // A point at or behind the eye (w at most 0.001) has no place on the picture.
    if (w <= .001f) {
        return std::nullopt;
    }

    const auto h = renderer::transform_point(clip, p);

    // Clip space runs from -1 to 1; the picture's y runs down, so y is flipped.
    return ImVec2{
        view.image_low.x + (h[0] / w * .5f + .5f) * view.image_size.x,
        view.image_low.y + (.5f - h[1] / w * .5f) * view.image_size.y
    };
}

// Skeleton glyphs are a general inspection aid, independent of enhanced graphics.
void object_viewer_bones(const renderer::Camera& camera) {
    const auto& p = s.object_viewer;

    // Bones are drawn only when Show bones is on.
    if (!p.show_bones) {
        return;
    }

    const auto& mesh = p.renderer.mesh();
    auto* draw = ImGui::GetWindowDrawList();

    // Each bone gets a dot, a line to its parent, and its name under the pointer.
    for (std::size_t j = 0; j < mesh.bones.size(); ++j) {
        const auto frame = scene::preview_attachment(mesh, int(j));

        // A bone with no frame in the pose shown is skipped.
        if (!frame) {
            continue;
        }

        const auto point =
            object_viewer_project(camera, renderer::transform_point(*frame, {0, 0, 0}));

        // A bone behind the eye is skipped.
        if (!point) {
            continue;
        }

        // The bone dot: 3 pixels, pale yellow.
        draw->AddCircleFilled(*point, 3, IM_COL32(230, 230, 160, 230));
        const int parent = mesh.bones[j].parent;

        // A root bone (-1) has no parent to join.
        if (parent >= 0) {
            const auto bone = scene::preview_attachment(mesh, parent);

            // A parent with no frame or behind the eye gets no line.
            const auto at =
                bone ? object_viewer_project(camera, renderer::transform_point(*bone, {0, 0, 0}))
                     : std::nullopt;

            // The line to the parent is drawn only when the parent is on the picture.
            if (at) {
                draw->AddLine(*point, *at, IM_COL32(220, 220, 150, 160));
            }
        }

        const auto mouse = ImGui::GetIO().MousePos;
        const float dx = mouse.x - point->x;
        const float dy = mouse.y - point->y;

        // The bone's name shows when the pointer is within 6 pixels of its dot.
        if (std::sqrt(dx * dx + dy * dy) < 6) {
            ImGui::SetTooltip("%s", mesh.bones[j].name.c_str());
        }
    }
}
}  // namespace openrac::frontend::debug_overlay
