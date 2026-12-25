// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// General object-viewer state; optional enhanced light authoring is kept in its own section.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <imgui.h>
#include <map>
#include <optional>
#include <string>
#include <vector>

#ifdef OPENRAC_LIGHT_AUTHORING
#include "polaris/enhanced/lighting/object_lights.h"
#include "polaris/enhanced/viewer/object_preview_lighting.h"
#endif
#include "polaris/features/scene/object_preview.h"

namespace openrac::frontend::debug_overlay {
// What the window shows this frame (overlay.h).
struct Shown;

// Window-owned viewer state; only snapshot_needed is read by the render worker.
struct ObjectViewerState {
    scene::ObjectPreview renderer;  // The private renderer that draws the selected object alone.
    scene::PreviewOrbit orbit;      // The studio camera around the object.
    scene::PickResult selection;    // The picker hit the viewer shows.
    const scene::Model* level_models = nullptr;  // Identity only, never dereferenced after capture.
    // The window is open, an object is shown, its pose is not following the game, Show bones is on,
    // and the window is to be sized and placed again on its next draw.
    bool open = false, selected = false, frozen = true, show_bones = false, frame_requested = false;
    // True while the render worker must keep the displayed poses for the viewer. Atomic; written by
    // the window thread, read by the render worker.
    std::atomic<bool> snapshot_needed{false};
    // The picker tick whose pose was copied last; all bits set to copy the next one.
    std::uint64_t pose_tick = ~std::uint64_t{0};
    // The messages shown under the picture: the viewer's error, a failed draw, a light authoring
    // error, and plain news.
    std::string error, draw_error, light_error, status;
    double report_at = -1;  // ImGui time of the last report, in seconds; -1 before the first.
#ifdef OPENRAC_LIGHT_AUTHORING
    std::string game, key;               // The game's id and the selected object type's light key.
    std::filesystem::path profile_path;  // The light profile this object type is saved to.
    enhanced::ObjectPreviewLighting* lighting = nullptr;  // Owned by renderer, never by the UI.
    enhanced::ObjectLightCatalog catalog;         // The saved lights of the level's profiles.
    std::vector<enhanced::AttachedLight> lights;  // The lights of the selected object type.
    // Unsaved edits, by profile and then by object type; they live until saved or reloaded.
    std::map<std::filesystem::path, enhanced::ObjectLightCatalog> drafts;
    // The selected light (-1 none); the handle mode (0 move, 1 rotate, 2 range); and the handle
    // being dragged (0 to 2 an axis, 3 the centre, -1 none).
    int selected_light = -1, gizmo_mode = 0, drag_axis = -1;
    // The enhanced preview is on, the light handles show, and the handles use the parent's axes.
    bool preview_enhanced = false, light_gizmos = true, local_axes = true;
    float rotate_angle = 0;  // The pointer's angle around the light at the last frame, in radians.
#endif
    int pose_mode = 0;  // Frozen, follow gameplay, or original bind pose.
    // The picture's top left corner and size, in screen pixels.
    ImVec2 image_low{}, image_size{};
    // Each visible control's x, y, width and height this frame, by key, for the report.
    std::map<std::string, std::array<float, 4>, std::less<>> controls;
};

// Native diagnostics can target the same visible controls the user operates.
void remember_object_control(std::string_view key);
// Draws an ImGui button and records its rectangle under `key`. True when it was pressed.
bool object_viewer_button(const char* label, const char* key);
// Draws an ImGui combo of the null-separated `options` and records its rectangle under `key`.
// True when `value` changed.
bool object_viewer_combo(const char* label, int* value, const char* options, const char* key);

// Shared studio-to-screen projection for bone overlays and optional light handles.
std::optional<ImVec2> object_viewer_project(const renderer::Camera&, renderer::Vec3);
// Skeleton glyphs remain available with classic graphics and without light authoring.
void object_viewer_bones(const renderer::Camera&);
// General image interaction and overlays, including optional enhanced-light gizmos.
void object_viewer_picture(const Shown&);
#ifdef OPENRAC_LIGHT_AUTHORING
// Optional authoring controls, always nested below Enhanced graphics.
void object_light_controls(const Shown&);
// Mark the current object type's edits without losing them when inspecting another object.
void object_lights_changed();
// Recompute all enabled preview lights through the selected object's current/frozen bone frames.
void update_object_preview_lights();
// Gizmos consume left input before camera navigation.
bool object_light_gizmos(const renderer::Camera&, bool interact);
#endif
// Agent-readable viewer, light, pose and projected-handle state.
void write_object_viewer_report();
}  // namespace openrac::frontend::debug_overlay
