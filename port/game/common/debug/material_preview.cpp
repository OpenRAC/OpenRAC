// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Material Studio's isolated preview, texture cache and shape selection.
#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "debug/material_widgets.h"
#include "debug/menu_ui.h"
#include "enhanced/renderer/material_runtime.h"
#include "renderer/gl/gl.h"

namespace openrac::frontend::debug_overlay {
namespace {
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions
// carry no state pointer; only the window thread touches these (11.4).
// The window thread owns this renderer and cache while the game's render worker is idle.
scene::ObjectPreview g_studio_preview;                        // The preview's renderer and target.
std::weak_ptr<const scene::MaterialAssets> g_preview_assets;  // The assets the mesh was built from.
std::optional<std::size_t>
    g_preview_selection;                 // The slot the mesh was built for; none to rebuild.
bool g_preview_sphere = false;           // True when the user switched to the UV sphere.
bool g_uploaded_sphere = false;          // True when the uploaded mesh is the UV sphere.
std::vector<bool> g_preview_visibility;  // The object's primitives the mesh was built with.

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Refreshes optical controls while retaining preview textures and geometry.
bool update_preview_materials(const scene::MaterialBindings& bindings, std::uint32_t model) {
    const auto& parts = g_studio_preview.mesh().parts;

    // Each mesh part takes the optics of the slot bound to its source material.
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const auto found = bindings.lookup.find({model, parts[index].source_material});

        // A part with no bound slot keeps the optics it has.
        if (found == bindings.lookup.end()) {
            continue;
        }

        const auto& binding = bindings.bindings[found->second];
        const auto& source = bindings.assets->sources[found->second];

        // Retail chrome keeps the original look, so it gets no enhanced optics.
        if (scene::is_retail_chrome(source.identity.metal, source.identity.material_name)) {
            continue;
        }

        const auto response = enhanced::material_response(source, binding.values.properties);
        const auto& optics = response.reflection;
        scene::PreviewOptics preview;

        preview.tint = optics.tint;
        preview.roughness = optics.roughness;
        preview.reflectivity = optics.reflectivity;
        preview.strength = optics.strength;
        preview.metallic = std::max(response.metallic, 0.f);

        // Glass also needs its transmission, opacity and texture use.
        if (response.glass_surface) {
            const auto& glass = response.glass;

            preview.glass = scene::PreviewGlass{
                glass.tint,
                glass.transmission,
                optics.opacity,
                glass.texture_colour,
                glass.texture_alpha
            };
        }

        // A part the preview cannot update means the mesh must be built again.
        if (!g_studio_preview.update_material(index, binding.surface(), preview)) {
            return false;
        }
    }

    return true;
}

// Rebuilds only when the selected geometry, coverage or texture identity changes.
Result<void> prepare_preview(
    const scene::MaterialBindings& bindings,
    const scene::LevelData& level,
    std::size_t selection,
    bool sphere
) {
    const auto& source = bindings.assets->sources[selection];
    std::vector<bool> visibility;

    // An object shows only the primitives the material pass draws; the sphere has none.
    if (!sphere) {
        // One entry per primitive of the slot's model.
        for (const auto& primitive : level.models[source.model].primitives) {
            visibility.push_back(
                scene::material_pass_visible(
                    primitive,
                    level.materials[primitive.material],
                    true,
                    bindings.original(source.model, primitive.appearance_slot())
                )
            );
        }
    }

    // The mesh is built again when the assets, slot, coverage or shape changed, or updates failed.
    if (g_preview_assets.lock() != bindings.assets || g_preview_selection != selection
        || g_preview_visibility != visibility || g_uploaded_sphere != sphere
        || !update_preview_materials(bindings, source.model)) {
        g_preview_selection.reset();
        scene::Instance instance;

        instance.model = source.model;
        scene::PickHit hit{};

        hit.model = source.model;
        hit.layer = scene::Layer::Mobys;
        // The sphere wears the slot's surface; the object is the slot's moby model.
        auto mesh = sphere ? Result<scene::PreviewMesh>(scene::preview_uv_sphere(
                                 level, source.material, bindings.bindings[selection].surface()
                             ))
                           : scene::preview_mesh(level, hit, instance, {}, &bindings);

        // A mesh that cannot be built leaves no preview, so the old one is released too.
        if (!mesh) {
            g_studio_preview.release();
            return unexpected(mesh.error());
        }

        const auto loaded = g_studio_preview.select(std::move(*mesh));

        // The preview could not take the mesh; the error is shown in its place.
        if (!loaded) {
            return unexpected(loaded.error());
        }

        update_preview_materials(bindings, source.model);
        g_preview_assets = bindings.assets;
        g_preview_visibility = std::move(visibility);
        g_preview_selection = selection;
        g_uploaded_sphere = sphere;
    }

    return {};
}

// Fills the preview square from `top` to `high` and puts `error` in its tooltip.
void show_preview_error(ImVec2 top, ImVec2 high, const Error& error) {
    ImGui::GetWindowDrawList()->AddRectFilled(top, high, ui().ink_deep);

    // The error is read by hovering the square.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", error.message.c_str());
    }
}

}  // namespace

// Draws the selected surface as an object or sphere using the current immutable bindings.
void material_preview(const scene::MaterialBindings& bindings, const Shown& shown) {
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): object_information passes a selection
    const auto selection = *s.material_selection;
    const auto& source = bindings.assets->sources[selection];
    const bool has_mesh = source.identity.layer == "moby";
    // The preview is a square of 132 dp.
    const float size = dp(132.f);
    const auto top = ImGui::GetCursorScreenPos();

    // A right-click switches a moby between its object and the sphere; others show only the sphere.
    if (ImGui::InvisibleButton("Material preview", {size, size}, ImGuiButtonFlags_MouseButtonRight)
        && has_mesh) {
        g_preview_sphere = !g_preview_sphere;
    }

    // The tooltip tells how to switch shapes, where there is a choice.
    if (has_mesh && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Right-click to switch between the object and UV sphere.");
    }

    const bool sphere = !has_mesh || g_preview_sphere;
    const auto high = ImVec2(top.x + size, top.y + size);
    const auto* level = shown.picker_level;

    // A scrolled-away preview or a missing level draws nothing.
    if (!ImGui::IsItemVisible() || !level) {
        return;
    }

    const auto prepared = prepare_preview(bindings, *level, selection, sphere);

    // A preview that could not be built shows its error.
    if (!prepared) {
        show_preview_error(top, high, prepared.error());
        return;
    }

    scene::PreviewOrbit orbit;

    // The camera stands a little further from the sphere than from an object, in preview units.
    orbit.distance = sphere ? 2.5f : 2.25f;
    const auto result = g_studio_preview.draw(
        int(size * ImGui::GetIO().DisplayFramebufferScale.x),
        int(size * ImGui::GetIO().DisplayFramebufferScale.y),
        orbit
    );
    // The preview drew into its own target, so the window's framebuffer and viewport come back.
    gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, 0);
    gl::glViewport(0, 0, shown.window_width, shown.window_height);

    // A failed draw shows its error instead of the image.
    if (!result) {
        show_preview_error(top, high, result.error());
        return;
    }

    // The texture is upside down for ImGui, so v runs from 1 to 0.
    ImGui::GetWindowDrawList()
        ->AddImage(ImTextureID(g_studio_preview.texture()), top, high, {0, 1}, {1, 0});
}

void release_material_preview() {
    g_studio_preview.release();
    g_preview_assets.reset();
    g_preview_selection.reset();
}

}  // namespace openrac::frontend::debug_overlay
