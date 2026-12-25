// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Read-only migration adapter for independent emission edits in existing level exports.
// It implements material_overrides.h's legacy_material_edits: the first probe-emission.json
// found becomes catalog rules, one per edited texture, leaving out fields equal to the generated
// defaults.
#include <algorithm>
#include <array>

#include "common/json.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::scene {
namespace {
// Generated settings compare by value rather than JSON formatting.
bool same_value(const json::Value& first, const json::Value& second) {
    // Values of different JSON types never match.
    if (first.type() != second.type()) {
        return false;
    }

    // Numbers match by value, so 1 and 1.0 are the same setting.
    if (first.is_number()) {
        return first.number() == second.number();
    }

    // Strings match by text.
    if (first.is_string()) {
        return first.string() == second.string();
    }

    return first.type() == json::Value::Type::Bool && first.boolean() == second.boolean();
}

// Converts authored fields only; static eligibility and surfaces remain separate bake inputs.
materials::Properties authored_properties(
    const json::Value& current, const json::Value& generated
) {
    materials::Properties result;

    constexpr std::string_view kNumbers[] =
        {"runtime_intensity", "bake_intensity", "contrast", "diffuse_scale"};

    // Each field the file sets for the texture.
    for (const auto& [key, value] : current.members()) {
        // A field left at its generated default was not edited; it adds no rule.
        if (same_value(value, generated[key])) {
            continue;
        }

        const std::string path =
            key == "diffuse_scale" ? "surface.diffuse_scale" : "emission." + key;

        // Numeric fields, then the booleans, then the emission texture; other fields are not
        // carried over.
        if (std::find(std::begin(kNumbers), std::end(kNumbers), key) != std::end(kNumbers)) {
            result[path] = value.number(-1);
        } else if (key == "vertex_colour" || key == "use_base_texture"
                   || key == "average_for_bake") {
            result[path] = value.boolean();
        } else if (key == "texture") {
            result[path] = value.string();
        }
    }

    return result;
}

// Returns the first probe-emission.json among the level's mods, its override folder and its own
// folder, or an empty path when none holds one. Fails on a folder that cannot be read.
Result<std::filesystem::path> find_legacy_file(const LevelData& level) {
    auto roots = level.mod_roots;

    // The level's override folder is searched after the mods, before the level's own folder.
    if (!level.overrides.empty()) {
        roots.push_back(level.overrides);
    }

    roots.push_back(level.dir);

    // The first folder that holds the file wins.
    for (const auto& root : roots) {
        std::error_code error;
        const auto candidate = root / "probe-emission.json";

        // Found: this file is the one read.
        if (std::filesystem::is_regular_file(candidate, error)) {
            return candidate;
        }

        // A missing file moves on to the next folder; any other error stops the load.
        if (error && error != std::errc::no_such_file_or_directory) {
            return unexpected(Error{error.message()});
        }
    }

    return std::filesystem::path{};
}
}  // namespace

Result<materials::Catalog> legacy_material_edits(const LevelData& level) {
    const auto found = find_legacy_file(level);

    // A folder that cannot be read stops the load.
    if (!found) {
        return unexpected(found.error());
    }

    const std::filesystem::path& path = *found;

    // No old emission file anywhere: there are no old edits to carry over.
    if (path.empty()) {
        return materials::Catalog{};
    }

    json::Value document;
    std::string error;

    // A broken file stops the load with the parser's reason.
    if (!json::parse_file(path.string(), document, error)) {
        return unexpected(Error{error});
    }

    materials::Catalog result;

    // Each texture entry becomes one rule matching that texture.
    for (const auto& [texture, current] : document.members()) {
        // Keys that are not texture paths (such as `_catalog_defaults`) and non-objects are
        // skipped.
        if (!texture.starts_with("textures/") || !current.is_object()) {
            continue;
        }

        auto properties = authored_properties(current, document["_catalog_defaults"][texture]);

        // A texture whose fields all match the generated defaults was not edited.
        if (properties.empty()) {
            continue;
        }

        const auto valid = materials::validate(properties);

        // A value the catalog would reject stops the load.
        if (!valid) {
            return unexpected(valid.error());
        }

        materials::Rule rule;

        rule.id = "legacy-emission-" + std::to_string(result.rules.size());
        rule.match.texture_path = texture;
        rule.properties = std::move(properties);
        rule.source = path.string();
        result.rules.emplace(rule.id, std::move(rule));
    }

    return result;
}
}  // namespace openrac::scene
