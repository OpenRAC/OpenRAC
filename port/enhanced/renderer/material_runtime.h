// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Cached GPU material responses and sparse authoring edits for one enhanced scene.

#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "enhanced/renderer/foliage.h"
#include "enhanced/renderer/fur.h"
#include "enhanced/renderer/reflection_material.h"
#include "enhanced/renderer/wetness.h"
#include "scene/material_overrides.h"

namespace openrac::enhanced {
// Straight-through transmission for a thin pane, with a linear RGB colour veil.
struct ThinGlassSettings {
    std::array<float, 3> tint{.05f, .15f, .22f};  // Linear colour of the veil.
    float transmission = .9f;                     // Fraction of clear background before Fresnel.
    float texture_colour = 0.f;                   // Amount of base texture colour in the veil.
    bool texture_alpha = false;                   // Apply the texture's alpha to non-cutout glass.
};

// Typed responses compiled at load/edit, never interpreted from JSON during drawing.
struct MaterialResponse {
    bool original = false;                   // True to keep the original response.
    bool glass_surface = false;              // True for lit glass.
    bool wet_fur = false;                    // True for wet fur.
    bool typed = false;                      // True when the material names a type.
    bool retail_chrome = false;              // True for a slot drawn as retail chrome.
    std::array<float, 3> sky_tint{1, 1, 1};  // RGB multiplier for the separate sky pass.
    ReflectionMaterialSettings reflection;   // Original reflection family with supplied overrides.
    ThinGlassSettings glass;                 // Thin panes consume these transmission controls.
    FurMaterialSettings fur;                 // Applied only to verified coverage by HeroFur.
    WetnessMaterialSettings wetness;         // Applied only to HeroWetness's verified vertices.
    int fallback_channels = 0;               // Bit 0 diffuse scale, bit 1 authored emission.
    bool fur_override = false;               // Explicit fur fields select cached authored response.
    bool wetness_override = false;     // Explicit wetness fields select cached authored response.
    bool reflection_override = false;  // Authored optical fields can use the retail fallback.
    bool family_override = false;      // Explicit catalog family, including standard opt-outs.
    float metallic = -1.f;  // Negative means the material still uses its original response.
    bool dielectric_specular = false;        // True for non-metal specular from optical overrides.
    std::array<std::uint32_t, 2> foliage{};  // Existing packed optical controls.
};

// Immutable inspector snapshot, shared between frontend and scene while the render worker is idle.
struct MaterialEditor {
    std::shared_ptr<const scene::MaterialBindings> bindings;  // Current resolved preview.
    std::filesystem::path path;                               // Exact atomic-save target.
    std::string error;                                        // Load error, if any.
    std::size_t foliage_bindings = 0;   // Explicit thin-leaf bindings in this level.
    std::set<std::string> local_rules;  // Overrides owned by the current save file.
    bool dirty = false;                 // Session edits await explicit Save.
    bool transport_dirty = false;       // Effective static lighting changed.
};

// Scene-owned cache; callers edit only after render completion, matching LevelScene's ownership handoff.
class MaterialRuntime {
public:
    // Loads prepared bindings and the separate editable overlay; no GPU operations.
    [[nodiscard]] Result<void> load(const scene::LevelData& level);
    // Clears level ownership and all unsaved edits.
    void clear();

    // Returns the immutable current inspector state.
    [[nodiscard]] std::shared_ptr<const MaterialEditor> editor() const { return m_editor; }

    // Returns cached surface/response/variant or the caller's legacy fallback.
    [[nodiscard]] const scene::MaterialBinding* find(std::uint32_t model, int material) const;
    // Returns the compiled response of a model's material slot; null when it has none.
    [[nodiscard]] const MaterialResponse* response(std::uint32_t model, int material) const;
    // Applies one sparse object-type/slot property, rejecting the whole edit on validation errors.
    [[nodiscard]] Result<void> patch(std::size_t binding, std::string key, materials::Value value);
    // Applies several properties to one binding, as the single-property `patch` does.
    [[nodiscard]] Result<void> patch(std::size_t binding, const materials::Properties& properties);
    // Links slots to one named material; supplied properties create it only when absent.
    [[nodiscard]] Result<void> assign(
        std::span<const std::size_t> bindings,
        const std::string& material,
        materials::Properties definition = {}
    );
    // Copies the shared material of `bindings` to a new name and links them to it. Returns the new
    // name.
    [[nodiscard]] Result<std::string> make_unique(std::span<const std::size_t> bindings);
    // Applies one shared preset field to every matching binding, using the same validation as object edits.
    [[nodiscard]] Result<void> patch_preset(
        const std::string& preset, std::string key, materials::Value value
    );
    // Applies `properties` to every binding in `bindings`.
    [[nodiscard]] Result<void> patch(
        std::span<const std::size_t> bindings, const materials::Properties& properties
    );
    // Deletes rule `id` from the current save file.
    [[nodiscard]] Result<void> delete_override(const std::string& id);
    // Removes saved and unsaved exact-slot edits/assignments, retaining shared definitions and defaults.
    [[nodiscard]] Result<void> clear_slots(std::span<const std::size_t> bindings);
    // Removes one unsaved field, inheriting its last loaded/saved source again.
    [[nodiscard]] Result<void> undo(std::size_t binding, const std::string& key);
    // Removes one unsaved field from every binding in `bindings`.
    [[nodiscard]] Result<void> undo(std::span<const std::size_t> bindings, const std::string& key);
    // Removes one unsaved shared-preset field without affecting other edited fields.
    [[nodiscard]] Result<void> undo_preset(const std::string& preset, const std::string& key);
    // Restores loaded values and discards unsaved edits without changing any JSON files.
    void reset();
    // Atomically writes only the local authored overlay, retaining the previous file on failure.
    [[nodiscard]] Result<void> save();

private:
    // Resolves an edited catalog transactionally before publishing any typed state.
    [[nodiscard]] Result<void> preview(
        materials::Catalog edits, const std::set<std::string>& deleted
    );
    // Resolves the complete editable file at its shared preview and save priority.
    [[nodiscard]] Result<std::shared_ptr<const scene::MaterialBindings>> resolve_author(
        const materials::Catalog& author, const std::set<std::string>& deleted
    ) const;
    // Compiles typed responses and publishes an immutable inspector snapshot after successful resolution.
    void publish(std::shared_ptr<const scene::MaterialBindings> bindings);
    // Fills m_slots from the bindings' map.
    void index_slots(const scene::MaterialBindings& bindings);
    // The index of slot `material` of `model` in the bindings (-1 for none), when m_slots holds
    // the slot; none when only the bindings' map can tell.
    [[nodiscard]] std::optional<std::int32_t> indexed_slot(std::uint32_t model, int material) const;
    // Marks as local the save file's rules that are not deleted, and the unsaved edits.
    void add_local_rules(MaterialEditor& editor) const;
    // Returns an error when the save file on disk changed since it was loaded.
    [[nodiscard]] Result<void> check_disk_unchanged() const;
    // Adds to `removed` the local rules that set the slot `source`: its own rule, and exact rules
    // that still match it when resolved alone in `candidate`.
    [[nodiscard]] Result<void> add_slot_rules(
        const scene::MaterialSource& source,
        materials::Catalog& candidate,
        std::set<std::string>& removed
    ) const;
    // Sets the water's reflection and the ocean's optics from the `@water` material's response.
    static void apply_water_material(
        const scene::MaterialBindings& bindings, const std::vector<MaterialResponse>& responses
    );
    std::shared_ptr<const scene::MaterialBindings> m_baseline;  // Last loaded/saved preview.
    std::shared_ptr<const MaterialEditor> m_editor;             // Current immutable UI snapshot.
    materials::Catalog m_author;                                // Existing local file plus edits.
    materials::Catalog m_edits;                                 // Sparse unsaved session rules.
    std::map<std::string, materials::Properties>
        m_created_materials;          // Initial values for field Revert.
    materials::Catalog m_inherited;   // Layers below the current save file.
    std::set<std::string> m_deleted;  // Rules deleted since the last save.
    std::string
        m_transport_baseline;  // Loaded transport identity, unchanged by saving appearance edits.
    std::filesystem::path m_path;               // Authoring target from source precedence.
    std::vector<MaterialResponse> m_responses;  // Parallel to resolved scene bindings.
    // Each model's slots to their index in m_responses, -1 for none: the draws ask every frame,
    // and the bindings' map is too slow for that.
    std::vector<std::vector<std::int32_t>> m_slots;
};

// Compiles one resolved property map, preserving the existing defaults for missing fields.
[[nodiscard]] MaterialResponse material_response(
    const scene::MaterialSource& source, const materials::Properties& properties
);
}  // namespace openrac::enhanced
