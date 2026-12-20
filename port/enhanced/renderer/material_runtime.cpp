// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// material_runtime.h's transactional preview and atomic local-overlay saves.

#include "enhanced/renderer/material_runtime.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "assets/disc/checksum.h"
#include "common/log.h"
#include "enhanced/renderer/water.h"
#include "scene/level.h"

namespace openrac::enhanced {
namespace {
// Targets the exported slot shared by all instances of the selected model.
materials::Rule selection_rule(const scene::MaterialSource& source) {
    materials::Rule rule;

    rule.id = "selection";
    rule.match.layer = source.identity.layer;
    rule.match.pass = source.identity.metal ? "metal" : "colour";

    // The synthetic water binding has no glTF slot.
    if (source.identity.material_slot) {
        rule.match.model = source.identity.model;
        rule.match.material_slot = source.identity.material_slot;
    } else {
        rule.match.material_name = source.identity.material_name;
    }

    return rule;
}

// Hashes the canonical selector, independent of source order, display labels, renderer indices and escaped characters.
std::string rule_id(const scene::MaterialSource& source) {
    materials::Catalog selector;

    selector.rules.emplace("selection", selection_rule(source));
    const auto text = materials::catalog_text(selector);

    // A selector the catalog cannot write is a programming error.
    if (!text) {
        throw std::runtime_error(text.error().message);
    }

    const std::vector<std::uint8_t> bytes(text->begin(), text->end());
    assets::disc::Sha256 digest;

    digest.update(bytes);

    return "object-" + assets::disc::to_hex(digest.finish());
}

// Adds authoring metadata only after deriving the stable match identity.
materials::Rule edit_rule(const scene::MaterialSource& source) {
    auto rule = selection_rule(source);

    rule.id = rule_id(source);
    rule.source = "Unsaved material edit";
    rule.name = source.model_name + " / " + source.identity.material_name;

    return rule;
}

// Validates the exact saved representation and assigns disk provenance before replacing any author file.
Result<materials::Catalog> authored_catalog(
    const materials::Catalog& catalog, const std::filesystem::path& path
) {
    const auto text = materials::catalog_text(catalog);

    // A catalog that cannot be written cannot be checked.
    if (!text) {
        return unexpected(text.error());
    }

    const auto utf8 = path.u8string();

    return materials::parse_catalog(*text, std::string(utf8.begin(), utf8.end()));
}

// Legacy exports acquire inspector identities without changing their original material response.
Result<std::shared_ptr<const scene::MaterialBindings>> initial_bindings(
    const scene::LevelData& level
) {
    // A level whose materials failed to load has no bindings.
    if (!level.material_error.empty()) {
        return unexpected(Error{level.material_error});
    }

    // The level's own bindings are used when it has them.
    if (level.material_bindings) {
        return level.material_bindings;
    }

    const auto assets = scene::identify_materials(level, {});

    // Without them, the materials are identified now.
    if (!assets) {
        return unexpected(assets.error());
    }

    return scene::resolve_materials(*assets, {});
}

// Adds the shared material `material` to `edits` from `definition`, its fields marked unsaved.
// Returns its first values; an error when it does not write as a valid catalog.
Result<materials::Properties> create_preset(
    materials::Catalog& edits, const std::string& material, materials::Properties definition
) {
    materials::Catalog checked;

    checked.presets.emplace(material, definition);
    const auto valid = materials::catalog_text(checked);

    // The new preset must write as a valid catalog.
    if (!valid) {
        return unexpected(valid.error());
    }

    edits.presets[material] = materials::material_definition(std::move(definition));

    // Mark each field as from an unsaved shared material.
    for (const auto& [key, value] : edits.presets[material]) {
        edits.preset_sources[material][key] = "Unsaved shared material";
    }

    return edits.presets[material];
}
}  // namespace

Result<void> MaterialRuntime::load(const scene::LevelData& level) {
    // Any failure is returned as the load's error.
    try {
        clear();
        m_path = scene::material_author_path(level);
        const auto bindings = initial_bindings(level);
        const auto author = materials::read_catalog(m_path);
        const auto inherited = scene::load_material_catalog(level, m_path);

        // Without bindings or the author's file, the editor opens empty and reports why.
        if (!bindings || !author || !inherited) {
            auto editor = std::make_shared<MaterialEditor>();

            editor->path = m_path;

            // The first failure is reported.
            if (!bindings) {
                editor->error = bindings.error().message;
            } else if (!author) {
                editor->error = author.error().message;
            } else {
                editor->error = inherited.error().message;
            }

            m_editor = std::move(editor);
            return unexpected(Error{m_editor->error});
        }

        m_author = *author;
        m_inherited = *inherited;
        m_baseline = *bindings;
        m_transport_baseline = (*bindings)->transport_stamp;
        publish(*bindings);
        return {};
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

void MaterialRuntime::clear() {
    m_baseline.reset();
    m_editor.reset();
    m_responses.clear();
    m_slots.clear();
    set_ocean_optics_defaults({}, {});
    m_author = {};
    m_edits = {};
    m_created_materials.clear();
    m_path.clear();
    m_inherited = {};
    m_deleted.clear();
    m_transport_baseline.clear();
}

const scene::MaterialBinding* MaterialRuntime::find(std::uint32_t model, int material) const {
    // Without bindings no slot has one.
    if (!m_editor || !m_editor->bindings) {
        return nullptr;
    }

    // A slot the index holds is found there; any other in the bindings' map.
    if (const std::optional<std::int32_t> index = indexed_slot(model, material)) {
        return *index < 0 ? nullptr
                          : &m_editor->bindings->bindings[static_cast<std::size_t>(*index)];
    }

    return m_editor->bindings->find(model, material);
}

std::optional<std::int32_t> MaterialRuntime::indexed_slot(std::uint32_t model, int material) const {
    // Only a model and slot within the index are in it.
    if (model >= m_slots.size() || material < 0
        || static_cast<std::size_t>(material) >= m_slots[model].size()) {
        return std::nullopt;
    }

    return m_slots[model][static_cast<std::size_t>(material)];
}

const MaterialResponse* MaterialRuntime::response(std::uint32_t model, int material) const {
    // Without bindings no material has a response.
    if (!m_editor || !m_editor->bindings) {
        return nullptr;
    }

    // A slot the index holds is found there; any other in the bindings' map.
    if (const std::optional<std::int32_t> index = indexed_slot(model, material)) {
        return *index < 0 ? nullptr : &m_responses[static_cast<std::size_t>(*index)];
    }

    const auto found = m_editor->bindings->lookup.find({model, material});

    return found == m_editor->bindings->lookup.end() ? nullptr : &m_responses[found->second];
}

void MaterialRuntime::index_slots(const scene::MaterialBindings& bindings) {
    // A model or slot past what the level holds is left to the bindings' map.
    constexpr std::size_t kMostModels = 1 << 16;
    constexpr int kMostSlots = 1 << 10;

    m_slots.clear();

    // Each slot of a model in range, at its response's index.
    for (const auto& [key, index] : bindings.lookup) {
        const auto [model, slot] = key;

        // Out of range: found through the map.
        if (model >= kMostModels || slot < 0 || slot >= kMostSlots) {
            continue;
        }

        // A new model or slot grows the index, with -1 for the slots between.
        if (model >= m_slots.size()) {
            m_slots.resize(model + 1);
        }

        auto& slots = m_slots[model];

        if (static_cast<std::size_t>(slot) >= slots.size()) {
            slots.resize(static_cast<std::size_t>(slot) + 1, -1);
        }

        slots[static_cast<std::size_t>(slot)] = static_cast<std::int32_t>(index);
    }
}

void MaterialRuntime::publish(std::shared_ptr<const scene::MaterialBindings> bindings) {
    std::vector<MaterialResponse> responses;

    responses.reserve(bindings->bindings.size());

    // One response per binding.
    for (std::size_t n = 0; n < bindings->bindings.size(); ++n) {
        const scene::Material& surface = bindings->bindings[n].surface();

        responses.push_back(
            material_response(bindings->assets->sources[n], bindings->bindings[n].values.properties)
        );
        responses.back().retail_chrome = scene::is_retail_chrome(surface.metal, surface.name);
    }

    auto editor = std::make_shared<MaterialEditor>();

    editor->path = m_path;
    editor->foliage_bindings = static_cast<std::size_t>(
        std::count_if(responses.begin(), responses.end(), [](const MaterialResponse& response) {
            return response.foliage[1] != 0;
        })
    );
    editor->bindings = std::move(bindings);

    add_local_rules(*editor);

    editor->dirty = !m_edits.rules.empty() || !m_edits.presets.empty() || !m_deleted.empty();
    editor->transport_dirty = editor->bindings->transport_stamp != m_transport_baseline;
    apply_water_material(*editor->bindings, responses);
    m_responses = std::move(responses);
    index_slots(*editor->bindings);
    m_editor = std::move(editor);
}

void MaterialRuntime::add_local_rules(MaterialEditor& editor) const {
    // Rules from the save file that are not deleted are local.
    for (const auto& [id, rule] : m_author.rules) {
        // A deleted rule is not shown as local.
        if (!m_deleted.contains(id)) {
            editor.local_rules.insert(id);
        }
    }

    // Unsaved edits are local too.
    for (const auto& [id, rule] : m_edits.rules) {
        editor.local_rules.insert(id);
    }
}

void MaterialRuntime::apply_water_material(
    const scene::MaterialBindings& bindings, const std::vector<MaterialResponse>& responses
) {
    // Existing water rendering consumes one shared appearance; simulation state remains independently owned.
    std::optional<float> ocean_roughness;
    std::optional<float> ocean_reflectivity;

    // The water material's settings drive the ocean.
    for (std::size_t n = 0; n < responses.size(); ++n) {
        // Only the water material sets the ocean.
        if (bindings.assets->sources[n].identity.material_name == "@water") {
            set_reflection_material_settings(ReflectionSurface::Water, responses[n].reflection);
            const auto& properties = bindings.bindings[n].values.properties;

            // Roughness is set only when the material names it.
            if (properties.contains("ocean.roughness")) {
                ocean_roughness = materials::number_value(properties, "ocean.roughness", .22f);
            }

            // Reflectivity is set only when the material names it.
            if (properties.contains("ocean.reflectivity")) {
                ocean_reflectivity =
                    materials::number_value(properties, "ocean.reflectivity", .02037f);
            }
        }
    }

    set_ocean_optics_defaults(ocean_roughness, ocean_reflectivity);
}

Result<void> MaterialRuntime::patch(std::size_t binding, std::string key, materials::Value value) {
    return patch(binding, {{std::move(key), std::move(value)}});
}

Result<void> MaterialRuntime::patch(std::size_t binding, const materials::Properties& properties) {
    return patch(std::span(&binding, 1), properties);
}

Result<void> MaterialRuntime::patch(
    std::span<const std::size_t> bindings, const materials::Properties& properties
) {
    // Any failure is returned as the patch's error.
    try {
        // A patch needs a selection.
        if (!m_editor || !m_editor->bindings || bindings.empty()) {
            return unexpected(Error{"material selection is unavailable"});
        }

        const auto valid = materials::validate(properties);

        // Bad properties are rejected before any change.
        if (!valid) {
            return unexpected(valid.error());
        }

        bool ocean_roughness = false;
        bool ocean_reflectivity = false;
        auto edits = m_edits;

        // Write the properties into each selected slot's rule.
        for (const auto binding : bindings) {
            // A slot outside the bindings means the selection is stale.
            if (binding >= m_editor->bindings->bindings.size()) {
                return unexpected(Error{"material selection is unavailable"});
            }

            const auto& source = m_editor->bindings->assets->sources[binding];

            // Note which ocean values the water material changes.
            if (source.identity.material_name == "@water") {
                ocean_roughness = properties.contains("ocean.roughness");
                ocean_reflectivity = properties.contains("ocean.reflectivity");
            }

            auto rule = edit_rule(source);
            const auto id = rule.id;
            auto& fields = edits.rules.try_emplace(id, std::move(rule)).first->second.properties;

            // Later values replace earlier ones.
            for (const auto& [key, value] : properties) {
                fields.insert_or_assign(key, value);
            }
        }

        auto result = preview(std::move(edits), m_deleted);

        // A water edit resets the ocean values it changed.
        if (result && (ocean_roughness || ocean_reflectivity)) {
            reset_ocean_optics(ocean_roughness, ocean_reflectivity);
        }

        return result;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> MaterialRuntime::assign(
    std::span<const std::size_t> bindings,
    const std::string& material,
    materials::Properties definition
) {
    // Any failure is returned as the assignment's error.
    try {
        // An assignment needs a selection.
        if (!m_editor || !m_editor->bindings || bindings.empty()) {
            return unexpected(Error{"material selection is unavailable"});
        }

        auto edits = m_edits;
        std::optional<materials::Properties> created;

        // A preset made in this session joins the edits.
        if (!m_baseline->source_catalog.presets.contains(material)
            && m_editor->bindings->catalog.presets.contains(material)) {
            edits.presets.try_emplace(material, m_editor->bindings->catalog.presets.at(material));
        }

        // A new shared material needs a definition.
        if (!m_editor->bindings->catalog.presets.contains(material)) {
            // Without a definition there is nothing to make.
            if (definition.empty()) {
                return unexpected(Error{"shared material is unavailable"});
            }

            auto made = create_preset(edits, material, std::move(definition));

            // The new preset must write as a valid catalog.
            if (!made) {
                return unexpected(made.error());
            }

            created = std::move(*made);
        }

        // Point each selected slot at the material.
        for (const auto binding : bindings) {
            // A slot outside the bindings means the selection is stale.
            if (binding >= m_editor->bindings->bindings.size()) {
                return unexpected(Error{"material selection is unavailable"});
            }

            auto rule = edit_rule(m_editor->bindings->assets->sources[binding]);

            rule.material = material;
            edits.rules.insert_or_assign(rule.id, std::move(rule));
        }

        const auto result = preview(std::move(edits), m_deleted);

        // Remember a created material so its fields can be undone to its first values.
        if (result && created) {
            m_created_materials.emplace(material, std::move(*created));
        }

        return result;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<std::string> MaterialRuntime::make_unique(std::span<const std::size_t> bindings) {
    // Any failure is returned as the copy's error.
    try {
        // A copy needs a selection.
        if (!m_editor || !m_editor->bindings || bindings.empty()
            || bindings.front() >= m_editor->bindings->bindings.size()) {
            return unexpected(Error{"material selection is unavailable"});
        }

        const auto& binding = m_editor->bindings->bindings[bindings.front()];
        const auto& source = m_editor->bindings->assets->sources[bindings.front()];
        auto definition = binding.values.properties;
        const auto response = material_response(source, definition);

        definition.try_emplace("surface.roughness", double(response.reflection.roughness));
        definition.try_emplace("surface.reflectivity", double(response.reflection.reflectivity));
        definition.try_emplace("reflection.strength", double(response.reflection.strength));
        const std::string prefix =
            binding.values.material.empty() ? "material" : binding.values.material;
        std::string name;

        // Find the first free name of the form <name>-copy-<n>; the loop ends at a free one.
        for (unsigned suffix = 1;; ++suffix) {
            name = prefix.substr(0, 110) + "-copy-" + std::to_string(suffix);

            // A free name ends the search.
            if (!m_editor->bindings->catalog.presets.contains(name)) {
                break;
            }
        }

        const auto result = assign(bindings, name, std::move(definition));

        // A failed assignment fails the copy.
        if (!result) {
            return unexpected(result.error());
        }

        return name;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> MaterialRuntime::patch_preset(
    const std::string& preset, std::string key, materials::Value value
) {
    // Any failure is returned as the patch's error.
    try {
        // The preset must exist in the session or the saved file.
        if (!m_editor || !m_editor->bindings
            || (!m_editor->bindings->catalog.presets.contains(preset)
                && !m_baseline->source_catalog.presets.contains(preset))) {
            return unexpected(Error{"material preset is unavailable"});
        }

        const auto valid = materials::validate({{key, value}});

        // A bad value is rejected before any change.
        if (!valid) {
            return unexpected(valid.error());
        }

        auto edits = m_edits;

        // A preset not in the saved file joins the edits.
        if (!m_baseline->source_catalog.presets.contains(preset)) {
            edits.presets.try_emplace(preset, m_editor->bindings->catalog.presets.at(preset));
        }

        edits.presets[preset][key] = std::move(value);

        // Foliage needs a rough surface, so a switch to foliage raises the roughness.
        if (key == "type" && materials::text_value(edits.presets[preset], "type") == "foliage") {
            edits.presets[preset]["surface.roughness"] = std::max(
                .35,
                double(materials::number_value(
                    m_editor->bindings->catalog.presets.at(preset), "surface.roughness", .65f
                ))
            );
        }

        edits.preset_sources[preset][key] = "Unsaved material edit";
        return preview(std::move(edits), m_deleted);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> MaterialRuntime::delete_override(const std::string& id) {
    // Any failure is returned as the delete's error.
    try {
        // Only rules from the current save file can be deleted.
        if (!m_editor || !m_editor->local_rules.contains(id)) {
            return unexpected(Error{"Only overrides in the current save file can be deleted."});
        }

        auto edits = m_edits;

        edits.rules.erase(id);
        auto deleted = m_deleted;

        // A rule from the save file is marked deleted so the save drops it.
        if (m_author.rules.contains(id)) {
            deleted.insert(id);
        }

        return preview(std::move(edits), deleted);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> MaterialRuntime::add_slot_rules(
    const scene::MaterialSource& source,
    materials::Catalog& candidate,
    std::set<std::string>& removed
) const {
    const auto own_rule = rule_id(source);

    // Check each local rule against the slot.
    for (const auto& id : m_editor->local_rules) {
        const auto& rule = m_editor->bindings->catalog.rules.at(id);

        // A broad rule may affect unrelated slots; only an exact slot is removed here.
        const bool exact = rule.match.model == source.identity.model && rule.match.material_slot
                           && rule.match.material_slot == source.identity.material_slot;

        // A broad rule may touch other slots; only the slot's own rule or an exact one is
        // removed.
        if (id != own_rule && !exact) {
            continue;
        }

        candidate.rules.clear();
        candidate.rules.emplace(id, rule);
        const auto matched = materials::resolve(candidate, source.identity);

        // A rule that cannot resolve is an error.
        if (!matched) {
            return unexpected(matched.error());
        }

        // A rule is removed when it is the slot's own or it still matches.
        if (id == own_rule || !matched->rules.empty()) {
            removed.insert(id);
        }
    }

    return {};
}

Result<void> MaterialRuntime::clear_slots(std::span<const std::size_t> bindings) {
    // Any failure is returned as the clear's error.
    try {
        // A clear needs a selection.
        if (!m_editor || !m_editor->bindings || bindings.empty()) {
            return unexpected(Error{"material selection is unavailable"});
        }

        const auto& current = *m_editor->bindings;
        auto candidate = current.source_catalog;

        candidate.rules.clear();
        std::set<std::string> removed;

        // Find the local rules that set each selected slot.
        for (const auto binding : bindings) {
            // A slot outside the bindings means the selection is stale.
            if (binding >= current.bindings.size()) {
                return unexpected(Error{"material selection is unavailable"});
            }

            const auto& source = current.assets->sources[binding];
            const auto found = add_slot_rules(source, candidate, removed);

            // A rule that cannot resolve is an error.
            if (!found) {
                return found;
            }
        }

        // Nothing matched, so nothing changes.
        if (removed.empty()) {
            return {};
        }

        auto edits = m_edits;
        auto deleted = m_deleted;

        // Drop the removed rules, marking saved ones deleted.
        for (const auto& id : removed) {
            edits.rules.erase(id);

            // A rule from the save file is marked deleted.
            if (m_author.rules.contains(id)) {
                deleted.insert(id);
            }
        }

        return preview(std::move(edits), deleted);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> MaterialRuntime::undo(std::size_t binding, const std::string& key) {
    return undo(std::span(&binding, 1), key);
}

Result<void> MaterialRuntime::undo(std::span<const std::size_t> bindings, const std::string& key) {
    // Any failure is returned as the undo's error.
    try {
        // An undo needs a selection.
        if (!m_editor || !m_editor->bindings || bindings.empty()) {
            return unexpected(Error{"material selection is unavailable"});
        }

        auto edits = m_edits;
        bool changed = false;

        // Remove the key from each selected slot's own rule.
        for (const auto binding : bindings) {
            // A slot outside the bindings means the selection is stale.
            if (binding >= m_editor->bindings->bindings.size()) {
                return unexpected(Error{"material selection is unavailable"});
            }

            const auto id = rule_id(m_editor->bindings->assets->sources[binding]);
            const auto rule = edits.rules.find(id);

            // A slot without its own rule has nothing to undo.
            if (rule == edits.rules.end()) {
                continue;
            }

            changed |= rule->second.properties.erase(key) != 0;

            // A rule left with no fields is dropped.
            if (rule->second.properties.empty()) {
                edits.rules.erase(rule);
            }
        }

        return changed ? preview(std::move(edits), m_deleted) : Result<void>{};
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<std::shared_ptr<const scene::MaterialBindings>> MaterialRuntime::resolve_author(
    const materials::Catalog& author, const std::set<std::string>& deleted
) const {
    auto catalog = m_baseline->source_catalog;

    // Drop the deleted rules, bringing back what the inherited catalog had under the same id.
    for (const auto& id : deleted) {
        catalog.rules.erase(id);

        // An inherited rule of the same id comes back.
        if (const auto inherited = m_inherited.rules.find(id);
            inherited != m_inherited.rules.end()) {
            catalog.rules.insert(*inherited);
        }
    }

    materials::merge_catalog(catalog, author, std::numeric_limits<int>::max());

    return scene::resolve_materials(m_baseline->assets, catalog);
}

Result<void> MaterialRuntime::preview(
    materials::Catalog edits, const std::set<std::string>& deleted
) {
    // Edits share a file with the existing local rules and must preview at the same priority.
    auto author = m_author;

    // Deleted rules leave the author's catalog.
    for (const auto& id : deleted) {
        author.rules.erase(id);
    }

    materials::merge_catalog(author, edits, 0);
    const auto resolved = resolve_author(author, deleted);

    // A catalog that does not resolve is not previewed.
    if (!resolved) {
        return unexpected(resolved.error());
    }

    m_edits = std::move(edits);
    m_deleted = deleted;
    publish(*resolved);

    return {};
}

Result<void> MaterialRuntime::undo_preset(const std::string& preset, const std::string& key) {
    // Any failure is returned as the undo's error.
    try {
        // Without a baseline there is no editor.
        if (!m_baseline) {
            return unexpected(Error{"material editor unavailable"});
        }

        auto edits = m_edits;
        const auto fields = edits.presets.find(preset);

        // A preset without edits has nothing to undo.
        if (fields == edits.presets.end()) {
            return {};
        }

        const auto created = m_created_materials.find(preset);

        // A created material undoes to its first value; another preset drops the edit.
        if (created != m_created_materials.end() && created->second.contains(key)) {
            fields->second[key] = created->second.at(key);
            edits.preset_sources[preset][key] = "Unsaved shared material";
        } else {
            fields->second.erase(key);
            edits.preset_sources[preset].erase(key);
        }

        // A preset left with no edits is dropped.
        if (fields->second.empty()) {
            edits.presets.erase(fields);
        }

        return preview(std::move(edits), m_deleted);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

void MaterialRuntime::reset() {
    // Without a baseline there is nothing to reset to.
    if (!m_baseline) {
        return;
    }

    m_edits = {};
    m_created_materials.clear();
    m_deleted.clear();
    publish(m_baseline);
}

Result<void> MaterialRuntime::check_disk_unchanged() const {
    const auto current = materials::read_catalog(m_path);

    // The file on disk is read back to see whether it changed.
    if (!current) {
        return unexpected(current.error());
    }

    const auto disk_text = materials::catalog_text(*current);
    const auto loaded_text = materials::catalog_text(m_author);

    // A file changed on disk since the load must not be overwritten.
    if (!disk_text || !loaded_text || *disk_text != *loaded_text) {
        return unexpected(
            Error{"material overrides changed on disk; reload the level before saving"}
        );
    }

    return {};
}

Result<void> MaterialRuntime::save() {
    // Any failure is returned as the save's error.
    try {
        // Without a baseline there is no editor.
        if (!m_baseline || !m_editor) {
            return unexpected(Error{"material editor unavailable"});
        }

        // Nothing changed, so nothing is written.
        if (!m_editor->dirty) {
            return {};
        }

        const auto unchanged = check_disk_unchanged();

        // A file changed on disk since the load must not be overwritten.
        if (!unchanged) {
            return unexpected(unchanged.error());
        }

        auto author = m_author;

        // Deleted rules leave the saved catalog.
        for (const auto& id : m_deleted) {
            author.rules.erase(id);
        }

        materials::merge_catalog(author, m_edits, 0);
        const auto loaded = authored_catalog(author, m_path);

        // The catalog to save must load.
        if (!loaded) {
            return unexpected(loaded.error());
        }

        const auto resolved = resolve_author(*loaded, m_deleted);

        // And it must resolve.
        if (!resolved) {
            return unexpected(resolved.error());
        }

        // Validate the persisted layer composition before the atomic replacement, not after it.
        const auto saved = materials::write_catalog(m_path, author);

        // A failed write is an error.
        if (!saved) {
            return unexpected(saved.error());
        }

        m_author = *loaded;
        m_baseline = *resolved;
        m_edits = {};
        m_created_materials.clear();
        m_deleted.clear();
        publish(m_baseline);
        return {};
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}
}  // namespace openrac::enhanced
