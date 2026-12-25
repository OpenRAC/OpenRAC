// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The material and foliage editors' calls into the scene.

#include <memory>
#include <span>
#include <string>
#include <utility>

#include "frontend.h"
#include "game/common/frontend/state.h"
#include "polaris/enhanced/viewer/scene_lighting.h"

namespace openrac::frontend {

namespace {

// Borrows authoring state only while the window thread has exclusive scene ownership.
// Returns the scene's materials, or null with `error` saying why.
enhanced::MaterialRuntime* editable_materials(std::string& error) {
    // A render job in flight still owns the scene.
    if (!g || render_pending()) {
        error = "render worker is busy; retry after it completes";
        return nullptr;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // A scene without the enhanced lighting has no materials to edit.
    if (!lighting) {
        error = "enhanced material renderer unavailable";
        return nullptr;
    }

    error.clear();

    return &lighting->materials();
}

// Translates the material module's error contract for the existing frontend UI interface.
bool material_edit_result(const Result<void>& result, std::string& error) {
    // A failed edit gives its message.
    if (!result) {
        error = result.error().message;
        return false;
    }

    error.clear();

    return true;
}

}  // namespace

std::shared_ptr<const enhanced::MaterialEditor> material_editor() {
    // The immutable snapshot is acquired only after the scene ownership handoff.
    if (!g || render_pending()) {
        return {};
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // No enhanced lighting, no editor.
    return lighting ? lighting->materials().editor() : nullptr;
}

bool assign_material(
    std::span<const std::size_t> bindings,
    const std::string& material,
    materials::Properties definition,
    std::string& error
) {
    auto* editor = editable_materials(error);

    return editor
           && material_edit_result(
               editor->assign(bindings, material, std::move(definition)), error
           );
}

bool make_material_unique(std::span<const std::size_t> bindings, std::string& error) {
    auto* editor = editable_materials(error);

    // The materials cannot be edited now; `error` says why.
    if (!editor) {
        return false;
    }

    const auto result = editor->make_unique(bindings);

    // A failed edit gives its message.
    if (!result) {
        error = result.error().message;
        return false;
    }

    error.clear();

    return true;
}

bool clear_material_slots(std::span<const std::size_t> bindings, std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->clear_slots(bindings), error);
}

bool patch_material_preset(
    const std::string& preset, std::string key, materials::Value value, std::string& error
) {
    auto* editor = editable_materials(error);

    return editor
           && material_edit_result(
               editor->patch_preset(preset, std::move(key), std::move(value)), error
           );
}

bool undo_material_preset(const std::string& preset, const std::string& key, std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->undo_preset(preset, key), error);
}

bool save_materials(std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->save(), error);
}

void reset_materials() {
    // A render job in flight still owns the scene.
    if (!g || render_pending()) {
        return;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // No enhanced lighting, no materials to reset.
    if (lighting) {
        lighting->materials().reset();
    }
}

enhanced::FoliageControls foliage_controls() {
    // No UI may access a scene still owned by the render worker.
    if (!g || render_pending()) {
        return {};
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // No enhanced lighting: the default controls.
    return lighting ? lighting->foliage_materials().controls() : enhanced::FoliageControls{};
}

bool set_foliage_controls(const enhanced::FoliageControls& controls, std::string& error) {
    // The window thread edits material caches only with exclusive scene ownership.
    if (!g || render_pending()) {
        error = "foliage renderer unavailable";
        return false;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // A scene without the enhanced lighting has no foliage to control.
    if (!lighting) {
        error = "enhanced foliage renderer unavailable";
        return false;
    }

    const auto result = lighting->foliage_materials().set_controls(controls);

    // Controls the renderer refuses give its message.
    if (!result) {
        error = result.error().message;
        return false;
    }

    return true;
}

void reset_foliage_controls() {
    // Reset uses the same render-worker handoff as an ordinary edit.
    if (!g || render_pending()) {
        return;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // No enhanced lighting, no controls to reset.
    if (lighting) {
        lighting->foliage_materials().reset_controls();
    }
}

}  // namespace openrac::frontend
