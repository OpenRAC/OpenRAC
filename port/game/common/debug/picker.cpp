// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's click picker (debug_overlay.h): a click on the picture casts a ray into the
// level, the thing it hits is outlined and named in a small panel, and moby-picker.json is kept up
// to date with it for tools to read.

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

#include "debug/menu_ui.h"
#include "enhanced/renderer/material_runtime.h"
#include "frontend.h"
#include "renderer/gl/gl.h"
#include "scene/object_picker.h"

namespace openrac::frontend::debug_overlay {
namespace {
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): picker functions take no state
// Whether the picker is on. Atomic: the render worker reads it (picker_enabled), the window
// thread writes it.
std::atomic<bool> g_enabled{false};
// The JSON snapshot is local diagnostics, never game assets or a network service.
std::string g_report_path = "moby-picker.json";

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Writes the selection to g_report_path as JSON, `active` saying whether the picker is on, and sets
// s.picker_error when the file cannot be written.
void write_report(bool active) {
    const auto& hit = s.picker_result.hit;

    // A hit with no moby class (a tie, a shrub, terrain) has no class name.
    auto report = scene::picker_report_json(
        s.picker_result,
        active,
        s.game,
        hit && hit->class_id >= 0 ? class_name(hit->class_id) : std::string{}
    );
    std::ofstream file(g_report_path.c_str(), std::ios::trunc);

    file << report;
    file.flush();
    // A stream in a failed state after the flush means the write did not happen.
    s.picker_error = file ? std::string{} : "Could not write moby-picker.json";
}

// The game's picture in the window: its camera, and its corners in ImGui's coordinates.
struct Picture {
    renderer::Mat4 matrix;  // The camera's projection times its view.
    ImVec2 low, high;       // The top left and bottom right corners.

    // Returns the window point `at` in normalised device coordinates: -1 to 1, y up.
    [[nodiscard]] std::array<float, 2> ndc(ImVec2 at) const {
        return {
            2 * (at.x - low.x) / (high.x - low.x) - 1, 1 - 2 * (at.y - low.y) / (high.y - low.y)
        };
    }

    // Sets `at` to where the world point `p` falls in the window. False for a point behind the
    // camera, or one that lands on no finite place.
    bool project(renderer::Vec3 p, ImVec2& at) const {
        const float x = matrix[0] * p[0] + matrix[4] * p[1] + matrix[8] * p[2] + matrix[12];
        const float y = matrix[1] * p[0] + matrix[5] * p[1] + matrix[9] * p[2] + matrix[13];
        const float w = matrix[3] * p[0] + matrix[7] * p[1] + matrix[11] * p[2] + matrix[15];

        // A point at or behind the camera's plane has no place in the picture (w near 0 or below).
        if (w <= .001f) {
            return false;
        }

        // From -1..1 to the corners, with y turned over: clip space's y goes up, ImGui's down.
        at =
            {low.x + (x / w * .5f + .5f) * (high.x - low.x),
             low.y + (.5f - y / w * .5f) * (high.y - low.y)};

        return std::isfinite(at.x) && std::isfinite(at.y);
    }
};

// Returns the game's picture in the window for `shown`: its camera and its box in ImGui's
// coordinates.
Picture picture_of(const Shown& shown) {
    const auto& io = ImGui::GetIO();
    // The box is in framebuffer pixels; a display that gives no scale counts as 1 to 1.
    const float scale = io.DisplayFramebufferScale.x > 0 ? io.DisplayFramebufferScale.x : 1;

    // The box counts rows from the window's bottom, as OpenGL does; ImGui counts from the top.
    return Picture{
        renderer::multiply(shown.camera->projection, shown.camera->view),
        {float(shown.box_x) / scale,
         float(shown.window_height - shown.box_y - shown.box_height) / scale},
        {float(shown.box_x + shown.box_width) / scale,
         float(shown.window_height - shown.box_y) / scale}
    };
}

// Casts a ray through the mouse's point on `picture` and selects what it hits; a moby hit also
// opens its inspector, unless the object viewer is open.
void pick_at_mouse(const Shown& shown, const Picture& picture) {
    const auto& io = ImGui::GetIO();
    const auto editor = frontend::material_editor();

    s.picker_result =
        {true,
         shown.picker_level_number,
         shown.picker_tick,
         // With no material editor the cast reads no material bindings.
         shown.picker->cast(
             *shown.picker_level,
             shown.picker_live,
             shown.picker_palette,
             *shown.camera,
             shown.picker_layers,
             picture.ndc(io.MousePos),
             s.material_settings,
             editor ? editor->bindings.get() : nullptr
         )};
    s.material_pick_pending = s.material_settings;

    // A moby hit selects that moby and opens its inspector, unless the object viewer is open.
    if (const auto& hit = s.picker_result.hit;
        hit && hit->layer == scene::Layer::Mobys && hit->identity) {
        s.selected = std::uint32_t(hit->identity);
        s.follow_hero = false;
        s.inspector = !s.object_viewer.open;
    } else {
        // Anything else, or nothing, selects no moby.
        s.selected = 0;
        s.inspector = false;
    }
}

// Drops a selection of another level, follows the selected thing as it moves, and casts a ray on a
// click on the picture. Returns true when the selection changed.
bool update_selection(const Shown& shown, const Picture& picture) {
    const auto& io = ImGui::GetIO();
    bool changed = false;

    // A new level drops the selection: it named a thing of the old one.
    if (s.picker_result.level != shown.picker_level_number) {
        s.picker_result = {true, shown.picker_level_number, shown.picker_tick, {}};
        changed = true;
    }

    // The selected thing is followed as it moves; one that is gone ends the selection.
    if (s.picker_result.hit
        && !shown.picker->refresh(
            *shown.picker_level,
            shown.picker_live,
            shown.picker_palette,
            *shown.camera,
            *s.picker_result.hit
        )) {
        s.picker_result.hit.reset();
        s.selected = 0;
        s.inspector = false;
        changed = true;
    }

    // A left click on the picture that no ImGui window took.
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse
                         && io.MousePos.x >= picture.low.x && io.MousePos.x < picture.high.x
                         && io.MousePos.y >= picture.low.y && io.MousePos.y < picture.high.y;

    // The click casts a ray through the point under the mouse.
    if (clicked) {
        pick_at_mouse(shown, picture);
        changed = true;
    }

    return changed;
}

// Draws the 12 edges of `hit`'s box over `picture` into `draw`, in `colour`.
void outline_box(
    ImDrawList* draw, const Picture& picture, const scene::PickHit& hit, ImU32 colour
) {
    // The box's 12 edges: from each of the 8 corners, one edge along each axis its bits lack.
    for (unsigned a = 0; a < 8; ++a) {
        // Bit 0 is x, bit 1 y, bit 2 z.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // Each edge once, from the corner whose bit for this axis is clear.
            if (a & (1u << axis)) {
                continue;
            }

            ImVec2 from;
            ImVec2 to;

            // An edge with an end off the picture is left out.
            if (picture.project(hit.bounds[a], from)
                && picture.project(hit.bounds[a | (1u << axis)], to)) {
                draw->AddLine(from, to, colour, 2);
            }
        }
    }
}

// Outlines the selected thing over the picture: its box, the triangle hit and the point hit.
void outline_selection(const Picture& picture) {
    // The hit is outlined in yellow: its box, the triangle hit and the point hit.
    if (const auto& hit = s.picker_result.hit) {
        auto* draw = ImGui::GetBackgroundDrawList();

        draw->PushClipRect(picture.low, picture.high, true);
        constexpr auto kColour = IM_COL32(255, 220, 50, 255);

        outline_box(draw, picture, *hit, kColour);

        ImVec2 a;
        ImVec2 b;
        ImVec2 c;

        // The triangle hit, see-through yellow with a solid edge, when all three corners show.
        if (picture.project(hit->face[0], a) && picture.project(hit->face[1], b)
            && picture.project(hit->face[2], c)) {
            draw->AddTriangleFilled(a, b, c, IM_COL32(255, 220, 50, 70));
            draw->AddTriangle(a, b, c, kColour, 2);
        }

        ImVec2 mark;

        // A ring of 5 pixels, 16 segments, at the point hit.
        if (picture.project(hit->position, mark)) {
            draw->AddCircle(mark, 5, kColour, 16, 2);
        }

        draw->PopClipRect();
    }
}

// Opens the material settings on the selected surface's material, casting again for a retail
// chrome pass so the surface under it is selected. Returns true when the selection changed.
bool edit_material(const Shown& shown, const Picture& picture, const scene::PickHit& hit) {
    bool changed = false;

    const auto& level = *shown.picker_level;

    // A material index outside the level's list means no material.
    const auto* material = hit.material >= 0 && std::size_t(hit.material) < level.materials.size()
                               ? &level.materials[hit.material]
                               : nullptr;

    // A retail chrome pass is drawn apart from its surface: a cast in the
    // enhanced look finds the surface under it.
    if (material && scene::is_retail_chrome(material->metal, material->name)) {
        const auto editor = frontend::material_editor();
        ImVec2 at;

        // A point off the picture has nothing to cast at.
        auto visible = picture.project(hit.position, at)
                           ? shown.picker->cast(
                                 level,
                                 shown.picker_live,
                                 shown.picker_palette,
                                 *shown.camera,
                                 1u << unsigned(hit.layer),
                                 picture.ndc(at),
                                 true,
                                 editor ? editor->bindings.get() : nullptr
                             )
                           : std::nullopt;

        // The new cast counts only when it hits the same model and instance.
        if (visible && visible->model == hit.model && visible->instance == hit.instance) {
            s.picker_result.hit = std::move(visible);
        } else {
            // It hit something else: the selection ends.
            s.picker_result.hit.reset();
        }

        changed = true;
    }

    return changed;
}

// Draws the selection's details folded away: instance, primitive, triangle, address and the
// point hit.
void selection_tree(const scene::PickHit& hit) {
    // The details fold away: instance, primitive, triangle, address and the point hit.
    if (ImGui::TreeNode("Selection details")) {
        ImGui::TextWrapped("%s", hit.name.c_str());
        text("Instance {} | Primitive {} | Triangle {}", hit.instance, hit.primitive, hit.triangle);

        // Only a moby has an address.
        if (hit.identity) {
            text("Moby address {:08X} | Class {}", hit.identity, hit.class_id);
        }

        text(
            "Hit {:.2f}, {:.2f}, {:.2f} | Distance {:.2f}",
            hit.position[0],
            hit.position[1],
            hit.position[2],
            hit.distance
        );
        ImGui::TreePop();
    }
}

// Draws the developer's buttons: Edit material and Inspect in isolation. Returns true when the
// selection changed.
bool developer_buttons(const Shown& shown, const Picture& picture, const scene::PickHit& hit) {
    bool changed = false;

    // The editing buttons are for developer mode.
    if (s.developer) {
        // Opens the material settings on the selected surface's material.
        if (ImGui::Button("Edit material")) {
            // The material settings may cast again and change the selection.
            if (edit_material(shown, picture, hit)) {
                changed = true;
            }

            s.material_settings = true;
            s.material_pick_pending = true;
        }

        ImGui::SameLine();

        // Opens the object viewer on the selection.
        if (ImGui::Button("Inspect in isolation")) {
            select_object_viewer(shown);
        }
    }

    return changed;
}

// Draws the selection's name, layer, model and material, its details and its buttons. Returns
// true when the selection changed.
bool selection_details(const Shown& shown, const Picture& picture, const scene::PickHit& hit) {
    bool changed = false;

    // A hit with no moby class has no class name.
    const auto name = hit.class_id >= 0 ? class_name(hit.class_id) : std::string{};
    const auto layer = scene::layer_name(hit.layer);

    // The class's name when it has one, else the name the picker gave.
    ImGui::TextWrapped("%s", name.empty() ? hit.name.c_str() : name.c_str());
    ImGui::TextDisabled("%s  /  Model %u  /  Material %d", layer, hit.model, hit.material);

    // Only a hit on a textured surface names its texture.
    if (!hit.texture.empty()) {
        ImGui::TextWrapped("Texture %s", hit.texture.c_str());
    }

    selection_tree(hit);

    ImGui::Spacing();

    // The editing buttons may cast again and change the selection.
    if (developer_buttons(shown, picture, hit)) {
        changed = true;
    }

    // Copies the same JSON the report file holds.
    if (ImGui::Button("Copy details")) {
        const auto report = scene::picker_report_json(s.picker_result, true, s.game, name);

        ImGui::SetClipboardText(report.c_str());
    }

    ImGui::SameLine();

    // Ends the selection and the moby's inspector.
    if (ImGui::Button("Clear selection")) {
        s.picker_result.hit.reset();
        s.selected = 0;
        s.inspector = false;
        changed = true;
    }

    return changed;
}

// Draws the selection panel in the picture's bottom left corner. Returns true when the selection
// changed.
bool selection_panel(const Shown& shown, const Picture& picture) {
    bool changed = false;

    // The panel sits in the picture's bottom left corner, 8 unscaled pixels in, 100 to 430 wide.
    ImGui::SetNextWindowPos(
        {picture.low.x + dp(8), picture.high.y - dp(8)}, ImGuiCond_Always, {0, 1}
    );
    const float width = std::clamp(picture.high.x - picture.low.x - dp(16), dp(100), dp(430));

    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, FLT_MAX});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {dp(16), dp(12)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(14));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui_colors::mix(ui().panel_hi, ui().ink_deep, 0.35f));
    ImGui::PushStyleColor(ImGuiCol_Border, ui().line);
    constexpr auto kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                            | ImGuiWindowFlags_NoSavedSettings
                            | ImGuiWindowFlags_NoFocusOnAppearing;

    // The panel: what is selected and what can be done with it.
    if (ImGui::Begin("Moby picker selection", nullptr, kFlags)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui().gold);
        ImGui::TextUnformatted("MOBY PICKER");
        ImGui::PopStyleColor();
        ImGui::Separator();

        // A selection shows its name, layer, model and material; none shows how to pick.
        if (const auto& hit = s.picker_result.hit) {
            changed = selection_details(shown, picture, *hit);
        } else {
            // Nothing selected yet.
            ImGui::TextWrapped("Click a moby, tie, shrub or terrain surface to select it.");
        }

        ImGui::Separator();

        // Turns the picker off.
        if (ImGui::Button("Stop picking")) {
            set_picker_enabled(false);
        }

        ImGui::TextDisabled("Selection report: %s", g_report_path.c_str());

        // A report that could not be written says so under its path.
        if (!s.picker_error.empty()) {
            ImGui::TextUnformatted(s.picker_error.c_str());
        }
    }

    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    return changed;
}

}  // namespace

bool picker_enabled() {
    return g_enabled.load();
}

void set_picker_enabled(bool value) {
    const bool old = g_enabled.exchange(value);

    // A real change starts a fresh selection and tells the report at once.
    if (old != value) {
        s.picker_result = {};
        s.picker_export_at = -1;
        write_report(value);
    }
}

void picker_overlay(const Shown& shown) {
    // The picker is off: nothing to draw or write.
    if (!picker_enabled()) {
        return;
    }

    const bool ready = shown.camera && shown.picker && shown.picker_level
                       && shown.picker_level_number >= 0 && shown.box_width > 0
                       && shown.box_height > 0;

    // No picture or no level to pick in (a loading screen, the boot program).
    if (!ready) {
        // A selection left from before is cleared once, and the report says so.
        if (s.picker_result.hit) {
            s.picker_result = {};
            write_report(true);
        }

        return;
    }

    const Picture picture = picture_of(shown);
    bool changed = update_selection(shown, picture);

    outline_selection(picture);

    // The panel's buttons can change the selection too.
    if (selection_panel(shown, picture)) {
        changed = true;
    }

    // The report is written on a change, and every half second to keep its tick fresh.
    if (picker_enabled() && (changed || ImGui::GetTime() - s.picker_export_at > .5)) {
        s.picker_result.tick = shown.picker_tick;
        write_report(true);
        s.picker_export_at = ImGui::GetTime();
    }
}

void set_picker_report_folder(const std::string& folder) {
    g_report_path = (std::filesystem::path(folder) / "moby-picker.json").string();
}

}  // namespace openrac::frontend::debug_overlay
