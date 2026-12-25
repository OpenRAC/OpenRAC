// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Convert texture emission into per-material mesh radiance.

#include "polaris/enhanced/tools/baker/sources/emission_migration.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>
#include <vector>

#include "common/log.h"
#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/tools/baker/sources/level_scene.h"
#include "polaris/enhanced/tools/baker/sources/scene_geometry.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::lighting {
namespace {
struct MeshEnergy {
    std::array<double, 3> energy{};
    double full_area = 0;
    double covered_area = 0;
};

bool fully_opaque(const BakeTexture& texture) {
    // Every alpha byte must be 255.
    for (std::size_t alpha = 3; alpha < texture.rgba.size(); alpha += 4) {
        // One translucent texel is enough.
        if (texture.rgba[alpha] != 255) {
            return false;
        }
    }

    return true;
}

using MeshEnergies = std::map<TriangleMaterial, MeshEnergy>;

// Resolve an empty catalog too so each static material has a stable identity.
void prepare_bindings(scene::LevelData& level) {
    // Bindings already made are kept.
    if (level.material_bindings) {
        return;
    }

    const materials::Catalog empty;
    const auto assets = scene::identify_materials(level, empty);

    // The materials must identify.
    if (!assets) {
        throw std::runtime_error(assets.error().message);
    }

    const auto bindings = scene::resolve_materials(*assets, empty);

    // And resolve.
    if (!bindings) {
        throw std::runtime_error(bindings.error().message);
    }

    level.material_bindings = *bindings;
}

scene::LevelData load_emission_level(const std::filesystem::path& level_dir) {
    scene::LevelData level;
    std::string error;

    // The level must load.
    if (!scene::load_level(level_dir, level, error)) {
        throw std::runtime_error(error);
    }

    // Its materials must load.
    if (!level.material_error.empty()) {
        throw std::runtime_error(level.material_error);
    }

    prepare_bindings(level);

    return level;
}

void remove_mesh_emission(materials::Properties& properties) {
    // Mesh bake mode is removed.
    if (materials::text_value(properties, "emission.bake_mode") == "mesh") {
        properties.erase("emission.bake_mode");
    }

    properties.erase("emission.bake_mesh_rgb");
}

// Resolve the source emission again without using the previously calculated values.
void restore_source_emission(scene::LevelData& level) {
    auto catalog = level.material_bindings->source_catalog;

    // Remove mesh mode from every preset.
    for (auto& [id, properties] : catalog.presets) {
        remove_mesh_emission(properties);
    }

    // And from every rule.
    for (auto& [id, rule] : catalog.rules) {
        remove_mesh_emission(rule.properties);
    }

    const auto bindings = scene::resolve_materials(level.material_bindings->assets, catalog);

    // The catalog must resolve.
    if (!bindings) {
        throw std::runtime_error(bindings.error().message);
    }

    level.material_bindings = *bindings;
}

// Returns, for each texture of `scene`, whether every texel is fully opaque.
std::vector<bool> opaque_textures(const BakeScene& scene) {
    std::vector<bool> opaque;

    opaque.reserve(scene.textures.size());

    // Record which textures are fully opaque.
    for (const auto& texture : scene.textures) {
        opaque.push_back(fully_opaque(texture));
    }

    return opaque;
}

// True when `binding` exists and names a bake or runtime intensity.
bool names_intensity(const scene::MaterialBinding* binding) {
    return binding
           && (binding->values.properties.contains("emission.bake_intensity")
               || binding->values.properties.contains("emission.runtime_intensity"));
}

// True when `triangle` is known to cover its whole area: an opaque texture, by the `opaque`
// flags, with no cut-out and no translucent tint.
bool known_opaque(const BakeTriangle& triangle, const std::vector<bool>& opaque) {
    return triangle.texture >= 0 && triangle.alpha_cutoff <= .5f
           && opaque.at(static_cast<std::size_t>(triangle.texture))
           && std::all_of(
               triangle.multipliers.begin(), triangle.multipliers.end(), [](const auto& tint) {
                   return tint[3] == 1;
               }
           );
}

// Returns the emitting triangles of `scene` to integrate, and adds to `sums` an empty entry for
// each material without emission whose binding names an intensity. `identities` holds each
// triangle's material and `opaque` each texture's opacity.
std::vector<bake_detail::EmissionIntegralRequest> emission_requests(
    const scene::MaterialBindings& bindings,
    const BakeScene& scene,
    const std::vector<TriangleMaterial>& identities,
    const std::vector<bool>& opaque,
    MeshEnergies& sums
) {
    std::vector<bake_detail::EmissionIntegralRequest> requests;

    // Find each emitting triangle's material.
    for (std::size_t i = 0; i < identities.size(); ++i) {
        const auto& triangle = scene.triangles[i];

        // Triangles already on mesh emission are skipped.
        if (triangle.mesh_emission) {
            continue;
        }

        // A triangle without emission is measured when its binding names an intensity.
        if (triangle.emission == Float3{}) {
            const auto& [model, material] = identities[i];

            // Only bindings with an intensity.
            if (names_intensity(bindings.find(model, material))) {
                sums.try_emplace(identities[i]);
            }

            continue;
        }

        requests.push_back({i, known_opaque(triangle, opaque)});
    }

    return requests;
}

// Returns the area of `triangle`.
double triangle_area(const BakeTriangle& triangle) {
    const auto& [a, b, c] = triangle.vertices;
    const auto normal = bake_detail::cross(
        bake_detail::add(b, bake_detail::mul(a, -1)), bake_detail::add(c, bake_detail::mul(a, -1))
    );

    return .5 * std::sqrt(bake_detail::dot(normal, normal));
}

// Adds each requested triangle's `integrals` to the sum of its material in `sums`; `identities`
// holds each triangle of `scene`'s material.
void add_integrals(
    const BakeScene& scene,
    const std::vector<TriangleMaterial>& identities,
    std::span<const bake_detail::EmissionIntegralRequest> requests,
    const std::vector<bake_detail::EmissionIntegral>& integrals,
    MeshEnergies& sums
) {
    // Add each triangle's integrated emission to its material's sum.
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto index = requests[i].triangle;

        const double area = triangle_area(scene.triangles[index]);
        const auto& integrated = integrals[i];
        auto& sum = sums[identities[index]];
        const auto covered = area * integrated.coverage;

        sum.full_area += area;
        sum.covered_area += covered;

        // Add the covered energy per channel.
        for (std::size_t channel = 0; channel < sum.energy.size(); ++channel) {
            sum.energy[channel] += covered * integrated.average[channel];
        }
    }
}

// Measure original light over the full and visible areas of each material.
MeshEnergies measure_emission(const scene::LevelData& level) {
    const auto& bindings = *level.material_bindings;
    BakeSceneExport geometry;
    std::vector<TriangleMaterial> identities;

    append_probe_geometry(level, geometry, &identities);
    const auto opaque = opaque_textures(geometry.scene);
    MeshEnergies sums;
    const auto requests = emission_requests(bindings, geometry.scene, identities, opaque, sums);
    const auto integrals = bake_detail::integrate_mesh_emission(geometry.scene, requests);

    add_integrals(geometry.scene, identities, requests, integrals, sums);

    return sums;
}

// Returns the average colour of `sum` over `area`; black when the area is empty.
std::array<double, 3> average_rgb(const MeshEnergy& sum, double area) {
    std::array<double, 3> rgb{};

    // The average colour over the covered area.
    if (area > 0) {
        // Per channel.
        for (std::size_t channel = 0; channel < rgb.size(); ++channel) {
            rgb[channel] = sum.energy[channel] / area;
        }
    }

    return rgb;
}

// Returns the mesh emission rule of `source` with colour `rgb`, keeping the cut-out when
// `use_cutout`.
materials::Rule mesh_rule(
    const scene::MaterialSource& source, const std::array<double, 3>& rgb, bool use_cutout
) {
    materials::Rule rule;
    const auto& identity = source.identity;

    // A measured material always has its slot.
    if (!identity.material_slot) {
        throw std::runtime_error("emitting material has no slot: " + identity.model);
    }

    rule.id = "mesh-emission-" + identity.model + "-" + std::to_string(*identity.material_slot);
    rule.match.model = identity.model;
    rule.match.material_slot = identity.material_slot;
    rule.match.texture_path = identity.texture_path;
    rule.match.pass = "colour";
    rule.properties.emplace("emission.bake_mode", std::string("mesh"));
    rule.properties.emplace("emission.bake_mesh_rgb", rgb);

    // Emission cut by the texture's alpha keeps the cutout.
    if (use_cutout) {
        rule.properties.emplace("emission.bake_use_cutout", true);
    }

    return rule;
}

// Record the measured radiance against the same model and material slot.
std::pair<std::size_t, std::size_t> add_mesh_rules(
    const scene::MaterialBindings& bindings, const MeshEnergies& sums, materials::Catalog& catalog
) {
    std::size_t migrated = 0;
    std::size_t with_holes = 0;

    // Add a mesh rule for each measured material.
    for (const auto& source : bindings.assets->sources) {
        const auto found = sums.find({source.model, source.material});

        // Materials not measured are skipped.
        if (found == sums.end()) {
            continue;
        }

        const auto& sum = found->second;
        const auto* binding = bindings.find(source.model, source.material);

        const bool use_cutout =
            materials::bool_value(binding->values.properties, "emission.bake_use_cutout", false);
        const double area = use_cutout ? sum.covered_area : sum.full_area;
        auto rule = mesh_rule(source, average_rgb(sum, area), use_cutout);
        const auto id = rule.id;

        // A rule already there is never replaced.
        if (!catalog.rules.emplace(id, std::move(rule)).second) {
            throw std::runtime_error("migration would replace existing rule " + id);
        }

        ++migrated;
        with_holes += sum.covered_area < sum.full_area ? 1 : 0;
    }

    // Every emitting binding must be found.
    if (migrated != sums.size()) {
        throw std::runtime_error("cannot identify every emitting mesh/material binding");
    }

    return {migrated, with_holes};
}
}  // namespace

std::string calculate_mesh_emission(const std::filesystem::path& level_dir) {
    auto level = load_emission_level(level_dir);

    restore_source_emission(level);
    materials::Catalog output;

    add_mesh_rules(*level.material_bindings, measure_emission(level), output);
    auto text = materials::catalog_text(output);

    // A catalog that cannot be written is an error.
    if (!text) {
        throw std::runtime_error(text.error().message);
    }

    return std::move(*text);
}

void migrate_mesh_emission(
    const std::filesystem::path& level_dir, const std::filesystem::path& catalog_path
) {
    const auto level = load_emission_level(level_dir);
    const auto sums = measure_emission(level);
    auto output = materials::read_catalog(catalog_path);

    // The catalog must read.
    if (!output) {
        throw std::runtime_error(output.error().message);
    }

    const auto [migrated, with_holes] = add_mesh_rules(*level.material_bindings, sums, *output);

    // The catalog is written only when a rule was added.
    if (migrated != 0) {
        const auto written = materials::write_catalog(catalog_path, *output);

        // A failed write is an error.
        if (!written) {
            throw std::runtime_error(written.error().message);
        }
    }

    log::info(
        "Migrated {} mesh/material bindings ({} with partial coverage)", migrated, with_holes
    );
}
}  // namespace openrac::lighting
