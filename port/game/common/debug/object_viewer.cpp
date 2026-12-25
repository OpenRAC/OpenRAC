// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Isolated object inspection, pose controls and optional enhanced graphics authoring.
#include <algorithm>
#include <cmath>

#include "debug/overlay.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/gpu/target.h"

namespace openrac::frontend::debug_overlay {
namespace {
// Follow the exact displayed pose; no writes to the selected moby's animation fields.
void follow_pose(const Shown& shown) {
    auto& p = s.object_viewer;

    // Only Follow game copies poses, once a picker tick, while the object and its level are known.
    if (p.pose_mode != 1 || p.pose_tick == shown.picker_tick || !p.selection.hit
        || !shown.picker_level) {
        return;
    }

    const auto* instance =
        scene::preview_instance(*shown.picker_level, *p.selection.hit, shown.picker_live);

    // The object left the level: the viewer keeps the pose it last showed and stops following.
    if (!instance) {
        p.pose_mode = 0;
        p.status = "Object disappeared; its last pose is retained.";
        return;
    }

    const auto result = p.renderer.pose(*instance, shown.picker_palette);

    // The pose could not be copied; the viewer goes back to Frozen with the error shown.
    if (!result) {
        p.error = result.error().message;
        p.pose_mode = 0;
        return;
    }

    p.pose_tick = shown.picker_tick;
}

// Standard pose controls never change the selected actor in the running game.
void pose_controls(const Shown& shown) {
    auto& p = s.object_viewer;

    // Pose modes in order: 0 Frozen, 1 Follow game, 2 Default or bind pose.
    if (object_viewer_combo(
            "Pose", &p.pose_mode, "Frozen pose\0Follow game\0Default / bind pose\0", "pose"
        )) {
        // Re-entering Follow game must refresh even if the displayed game tick did not advance.
        p.pose_tick = ~std::uint64_t{0};

        // The bind pose is set once, when it is chosen, and stays until another mode is picked.
        if (p.pose_mode == 2) {
            const auto result = p.renderer.bind_pose();

            // A failed bind pose shows the error and falls back to Frozen.
            if (!result) {
                p.error = result.error().message;
                p.pose_mode = 0;
            }
        }
    }

    ImGui::Checkbox("Show bones", &p.show_bones);
    remember_object_control("show_bones");
    ImGui::SameLine();

    // A cleared orbit frames the whole object again.
    if (ImGui::Button("Frame object (F)")) {
        p.orbit = {};
    }

    follow_pose(shown);
    // Only Follow game lets the picture move with the game.
    p.frozen = p.pose_mode != 1;
}

// A scrolling property pane never pushes the independently navigable image out of view.
void viewer_panels(const Shown& shown) {
    auto& p = s.object_viewer;
    // The picture is at least 230 dp tall and leaves 45 dp below it for the status lines.
    const float height = std::max(dp(230), ImGui::GetContentRegionAvail().y - dp(45));

    // The picture takes 65 percent of the width on the left, the properties 35 on the right.
    if (ImGui::BeginTable(
            "Object inspector", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV
        )) {
        ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, .65f);
        ImGui::TableSetupColumn("Properties", ImGuiTableColumnFlags_WidthStretch, .35f);
        ImGui::TableNextColumn();
        ImGui::BeginChild(
            "Object picture",
            {0, height},
            false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        );
        object_viewer_picture(shown);
        ImGui::EndChild();
        ImGui::TableNextColumn();
        ImGui::BeginChild("Object properties", {0, height});
        const auto& mesh = p.renderer.mesh();

        ImGui::Text("%zu vertices | %zu materials", mesh.vertices.size(), mesh.parts.size());
        ImGui::Text("%zu bones | radius %.3f", mesh.bones.size(), mesh.radius);
#ifdef OPENRAC_LIGHT_AUTHORING
        object_light_controls(shown);
#endif
        ImGui::EndChild();
        ImGui::EndTable();
    }
}

// General controls and optional properties share only the viewer's owned selection.
void viewer_contents(const Shown& shown) {
    auto& p = s.object_viewer;

    p.controls.clear();
    ImGui::BeginDisabled(!s.picker_result.hit);

    // Inspecting needs a picker hit; the button is greyed out without one.
    if (object_viewer_button("Inspect selected object", "inspect")) {
        select_object_viewer(shown);
    }

    ImGui::EndDisabled();
    ImGui::SameLine();

    // The picker is turned on to choose an object in the game.
    if (ImGui::Button(p.selected ? "Pick another object" : "Enable click picker")) {
        set_picker_enabled(true);

        // With an object shown, the viewer folds away so it does not cover the game while picking.
        if (p.selected) {
            ImGui::SetWindowCollapsed("Object Viewer", true);
        }
    }

    // The picture and controls need an object that the picker still has.
    if (p.selected && p.selection.hit) {
        ImGui::TextUnformatted(p.selection.hit->name.c_str());
        pose_controls(shown);
        viewer_panels(shown);
    } else {
        // Nothing is selected yet, so the viewer says how to start.
        ImGui::TextWrapped("Pick an object in the game, then inspect it here.");
    }

    // Each kind of message gets its own line, so one does not hide another.
    if (!p.error.empty()) {
        ImGui::TextWrapped("%s", p.error.c_str());
    }

    // Light authoring reports its own errors.
    if (!p.light_error.empty()) {
        ImGui::TextWrapped("%s", p.light_error.c_str());
    }

    // A failed draw of the picture.
    if (!p.draw_error.empty()) {
        ImGui::TextWrapped("%s", p.draw_error.c_str());
    }

    // Plain news, such as an object that left the level.
    if (!p.status.empty()) {
        ImGui::TextWrapped("%s", p.status.c_str());
    }
}
}  // namespace

bool picker_snapshot_needed() {
    return picker_enabled() || s.object_viewer.snapshot_needed.load();
}

namespace {
// Geometry, materials and the displayed pose are copied into a private renderer.
bool upload_selection(
    const Shown& shown, const scene::LevelData& level, const scene::PickHit& hit
) {
    auto& p = s.object_viewer;
    const auto* instance = scene::preview_instance(level, hit, shown.picker_live);

    // The picked object left the level between the click and the upload.
    if (!instance) {
        p.error = "The selected object disappeared. Pick another object.";
        return false;
    }

    auto mesh = scene::preview_mesh(level, hit, *instance, shown.picker_palette);

    // The model could not be turned into a preview mesh.
    if (!mesh) {
        p.error = mesh.error().message;
        return false;
    }

#ifdef OPENRAC_LIGHT_AUTHORING
    std::unique_ptr<enhanced::ObjectPreviewLighting> lighting;

    // Enhanced lights need the enhanced renderer; without it the preview is classic only.
    if (renderer::enhanced_rendering_available()) {
        lighting = std::make_unique<enhanced::ObjectPreviewLighting>();
    }

    p.lighting = lighting.get();
    auto result = p.renderer.select(std::move(mesh.value()), std::move(lighting));
#else
    auto result = p.renderer.select(std::move(mesh.value()));
#endif

    // The private renderer refused the mesh; the viewer shows the error and holds nothing.
    if (!result) {
        p.error = result.error().message;
#ifdef OPENRAC_LIGHT_AUTHORING
        p.lighting = nullptr;
#endif
        p.selected = false;
        p.snapshot_needed = false;
        return false;
    }

    return true;
}

#ifdef OPENRAC_LIGHT_AUTHORING
// Read enhancements only for an enhanced viewer; classic inspection has no profile dependency.
void load_selection_lights(const scene::LevelData& level, const scene::PickHit& hit) {
    auto& p = s.object_viewer;

    // Without the enhanced preview there are no lights to edit.
    if (!p.lighting) {
        p.lights.clear();
        return;
    }

    p.game = level.game;
    p.key = enhanced::object_light_key(level, hit.layer, hit.model);
    p.profile_path = enhanced::object_light_author_path(level);
    auto catalog = enhanced::load_object_lights(level);

    // A profile that cannot be read shows its error, and editing starts from an empty catalog.
    if (!catalog) {
        p.error = catalog.error().message;
        p.catalog = {};
    } else {
        p.catalog = std::move(catalog.value());
    }

    p.lights = p.catalog.objects[p.key];

    // Unsaved edits of this object type, kept in drafts, win over the profile on disk.
    if (const auto drafts = p.drafts.find(p.profile_path); drafts != p.drafts.end()) {
        // The draft list of this profile may hold no edits of this object type.
        if (const auto draft = drafts->second.objects.find(p.key);
            draft != drafts->second.objects.end()) {
            p.lights = draft->second;
        }
    }

    // The first light is selected; -1 means none, and the enhanced preview is on when lights exist.
    p.selected_light = p.lights.empty() ? -1 : 0;
    p.preview_enhanced = !p.lights.empty();
    p.drag_axis = -1;
}
#endif
// Drops the selection when the level changed or was loaded again: its models are gone.
void drop_stale_selection(const Shown& shown) {
    auto& p = s.object_viewer;

    // A new level, or a reload of this one, makes the selection stale.
    if (p.selected
        && (!shown.picker_level || shown.picker_level_number != p.selection.level
            || shown.picker_level->models.data() != p.level_models)) {
        p.snapshot_needed = false;
#ifdef OPENRAC_LIGHT_AUTHORING
        p.lighting = nullptr;
#endif
        p.renderer.release();
        p.selected = false;
        p.error = "Level changed. Pick an object from the new level.";
    }
}

// Sets the window's size limits, its size and its place for this frame: a new selection resizes
// and centres it.
void place_window() {
    const auto& p = s.object_viewer;
    const auto available = ImGui::GetMainViewport()->WorkSize;

    // The window is at least 400 by 100 dp and at most the screen less a margin.
    ImGui::SetNextWindowSizeConstraints(
        {dp(400), dp(100)},
        {std::max(dp(400), available.x - dp(20)), std::max(dp(100), available.y - dp(30))}
    );
    // A new selection resizes the window to 1000 by 830 dp; otherwise only its first use does.
    ImGui::SetNextWindowSize(
        {dp(1000), dp(830)}, p.frame_requested ? ImGuiCond_Always : ImGuiCond_FirstUseEver
    );

    // A new selection centres the window below the menu bar and opens it.
    if (p.frame_requested) {
        ImGui::SetNextWindowPos(
            {std::max(dp(10), (available.x - dp(1000)) * .5f), dp(35)}, ImGuiCond_Always
        );
        ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
    } else {
        // Otherwise the window starts at the left once and then stays where the user puts it.
        ImGui::SetNextWindowPos({dp(540), dp(35)}, ImGuiCond_FirstUseEver);
    }
}

}  // namespace

// Select the picked object without changing gameplay or retaining borrowed render data.
void select_object_viewer(const Shown& shown) {
    auto& p = s.object_viewer;

    // The viewer is a developer tool and needs a picked object in a known level.
    if (!s.developer || !shown.picker_level || !s.picker_result.hit) {
        return;
    }

    const auto& level = *shown.picker_level;
    const auto& hit = *s.picker_result.hit;

    // upload_selection has set the error.
    if (!upload_selection(shown, level, hit)) {
        return;
    }

    p.open = true;
    p.selected = true;
    p.frame_requested = true;
    p.pose_mode = 0;
    p.frozen = true;
    p.error.clear();
    p.draw_error.clear();
    p.status.clear();
    p.orbit = {};
    p.snapshot_needed = true;
    p.selection = s.picker_result;
    p.pose_tick = shown.picker_tick;
    p.level_models = level.models.data();
#ifdef OPENRAC_LIGHT_AUTHORING
    load_selection_lights(level, hit);
#endif
    s.inspector = false;
    ImGui::SetWindowFocus("Object Viewer");
#ifdef OPENRAC_LIGHT_AUTHORING
    update_object_preview_lights();
#endif
    // The first frame is drawn at 512 by 360 pixels at once, so the report has a picture.
    const auto result = p.renderer.draw(512, 360, p.orbit);

    // A draw error is shown in the window; the selection stays.
    if (!result) {
        p.draw_error = result.error().message;
    }

    // The private draw left its own target bound; the game's framebuffer and viewport come back.
    renderer::gpu::set_target(0, {.width = shown.window_width, .height = shown.window_height});
    write_object_viewer_report();
}

void release_object_viewer() {
    auto& p = s.object_viewer;

    p.snapshot_needed = false;
#ifdef OPENRAC_LIGHT_AUTHORING
    p.lighting = nullptr;
#endif
    p.renderer.release();
    p.selected = false;
    p.open = false;
    p.level_models = nullptr;

    // A last report is written only when one was written before and ImGui still exists.
    if (p.report_at >= 0 && ImGui::GetCurrentContext()) {
        write_object_viewer_report();
    }

    p.report_at = -1;
}

void object_viewer_window(const Shown& shown) {
    auto& p = s.object_viewer;

    // A closed window, or a player who left developer mode, frees the private renderer.
    if (!p.open || !s.developer) {
        // The renderer is freed only once.
        if (p.selected) {
            release_object_viewer();
        }

        return;
    }

    drop_stale_selection(shown);
    place_window();

    p.frame_requested = false;

    // Without an object the window fits its few lines; with one the user sizes it.
    if (ImGui::Begin(
            "Object Viewer",
            &p.open,
            p.selected ? ImGuiWindowFlags_None : ImGuiWindowFlags_AlwaysAutoResize
        )
        && p.open) {
        viewer_contents(shown);
    }

    ImGui::End();

    // Closing the window frees the private renderer.
    if (!p.open) {
        release_object_viewer();
    } else if (ImGui::GetTime() - p.report_at > .5) {
        // While open, the report is refreshed every half second.
        write_object_viewer_report();
    }
}
}  // namespace openrac::frontend::debug_overlay
