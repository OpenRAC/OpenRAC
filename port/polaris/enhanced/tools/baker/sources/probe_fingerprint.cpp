// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Canonical probe fingerprints for source snapshots, exported transport and solver settings.

#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

#include <algorithm>
#include <bit>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "assets/world/gameplay.h"
#include "common/json.h"
#include "common/profiler.h"
#include "polaris/enhanced/tools/baker/sources/level_scene.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::lighting {
namespace {

// Stable FNV-1a over canonical scalar bytes; a cache identity, not a security
// digest. Bump the domain when scene or solver interpretation changes.
struct Hash {
    // FNV-1a offset basis for a fresh canonical byte stream.
    std::uint64_t value = 14695981039346656037ull;

    // Adds one byte with the FNV-1a 64-bit prime.
    void byte(std::uint8_t b) { value = (value ^ b) * 1099511628211ull; }

    // Adds a 32-bit word in little-endian order.
    void u32(std::uint32_t n) {
        // Little-endian bytes of the word.
        for (unsigned i = 0; i < 4; ++i) {
            byte(static_cast<std::uint8_t>(n >> (8 * i)));
        }
    }

    // Preserves exact IEEE float bits rather than formatting decimal text.
    void f32(float n) { u32(std::bit_cast<std::uint32_t>(n)); }

    // Adds vector components in their stored order.
    template <std::size_t N>
    void floats(const std::array<float, N>& v) {
        // Each float of the array.
        for (const float n : v) {
            f32(n);
        }
    }
};

// Lists transport inputs in canonical relative-path order.
std::vector<std::filesystem::path> source_paths(
    const std::filesystem::path& root, bool overlay, bool variant
) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;

    // Gather the files that feed the bake.
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        // Only regular source files contribute to transport.
        if (!entry.is_regular_file()) {
            continue;
        }

        // PVS, offline reference selection and runtime material controls do not change transport.
        // Their sidecars must not invalidate otherwise identical probe bakes.
        const auto name = entry.path().lexically_relative(root).generic_string();

        // Files that do not change transport are left out.
        if ((overlay && name.starts_with("bake-inputs/")) || name == "pvs.json"
            || name == "sunlight-calibration.json" || name == "foliage-materials.json"
            || name == "atmosphere.json" || name == "ocean-profile.json"
            || name == "structure-hints.json" || name == "ocean.wave" || name == "ocean-bake.json"
            || entry.path().filename() == "material-overrides.json"
            || name.starts_with(".water-native-")) {
            continue;
        }

        // Keep malformed directional profiles out of the transport identity.
        if (name == "directional-lighting.json"
            && !directional_lighting_affects_bake(entry.path())) {
            continue;
        }

        // A variant's generated interiors report is left out.
        if (variant && name == "probe-interiors.json") {
            json::Value report;
            std::string error;

            // Only a report the interiors tool wrote is left out.
            if (json::parse_file(entry.path().string(), report, error)
                && report["generator"].string() == "openrac-interiors-v1") {
                continue;
            }
        }

        const auto extension = entry.path().extension().string();

        // Raw bake sections and exported meshes, images and sidecars affect transport.
        const bool packed = overlay && (extension == ".wad" || extension == ".bin");

        // Geometry, textures, JSON and bake inputs count; packed archives only in an overlay.
        if (packed || extension == ".glb" || extension == ".png" || extension == ".json"
            || (extension == ".bin"
                && entry.path().lexically_relative(root).generic_string().starts_with(
                    "bake-inputs/"
                ))) {
            files.push_back(entry.path());
        }
    }

    // Canonical path order makes directory iteration order irrelevant.
    std::sort(files.begin(), files.end(), [&](const auto& a, const auto& b) {
        return a.lexically_relative(root).generic_string()
               < b.lexically_relative(root).generic_string();
    });

    return files;
}

// Adds a source file's relative path, size and bytes; throws on incomplete reads.
void source_file(Hash& hash, const std::filesystem::path& root, const std::filesystem::path& file) {
    // A bounded streaming buffer avoids loading large meshes for fingerprinting.
    std::array<char, 65'536> buffer{};
    const auto relative = file.lexically_relative(root).generic_string();

    // Stricter ceiling enclosure changes transport only for levels with generated interior sources.
    if (relative == "probe-interiors.json") {
        hash.u32(0x494E5403);  // Interior targets are reflected radiance, converted to irradiance.
    }

    // The file's path relative to the root.
    for (const char c : relative) {
        hash.byte(static_cast<std::uint8_t>(c));
    }

    hash.byte(0);
    // Encode byte length as two little-endian words before streaming the payload.
    const auto size = std::filesystem::file_size(file);

    hash.u32(static_cast<std::uint32_t>(size));
    hash.u32(static_cast<std::uint32_t>(size >> 32));
    std::ifstream input(file, std::ios::binary);

    // A missing input cannot share an identity with an empty file.
    if (!input) {
        throw std::runtime_error("cannot fingerprint probe scene input");
    }

    // Read through EOF, including a final short block.
    while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))
           || input.gcount() > 0) {
        // Then its bytes.
        for (std::streamsize i = 0; i < input.gcount(); ++i) {
            hash.byte(static_cast<std::uint8_t>(buffer[static_cast<std::size_t>(i)]));
        }
    }

    // An interrupted read must not produce a partial cache identity.
    if (!input.eof()) {
        throw std::runtime_error("cannot read probe scene fingerprint");
    }
}

// Adds one pack mapping `row` when its third column is in the level named by `prefix`.
void mapping_row(Hash& hash, const std::string& row, const std::string& prefix) {
    const auto first = row.find('\t');
    const auto second = first == std::string::npos ? first : row.find('\t', first + 1);

    // Only rows whose third column is in this level.
    if (second == std::string::npos
        || !std::string_view(row).substr(second + 1).starts_with(prefix)) {
        return;
    }

    // Hash the row without carriage returns.
    for (const auto character : row) {
        // Carriage returns are left out so line endings do not matter.
        if (character != '\r') {
            hash.byte(static_cast<std::uint8_t>(character));
        }
    }

    hash.byte(0);
}

// Include the sector bindings for this level without invalidating neighbours in the same stack.
void packed_mappings(Hash& hash, const std::filesystem::path& level) {
    const auto prefix = level.filename().string() + '/';

    // Hash the rows of the pack mapping files that name this level.
    for (const auto* name : {"patches.tsv", "virtual.tsv"}) {
        std::ifstream rows(level.parent_path() / name);
        std::string row;

        // Each row.
        while (std::getline(rows, row)) {
            mapping_row(hash, row, prefix);
        }
    }
}

// Adds a named source tree without hashing derived transforms or unrelated sidecars.
void source_files(
    Hash& hash, const std::filesystem::path& root, const char* label, bool variant = false
) {
    // Separate base and override roots even when their relative paths coincide.
    for (const char* p = label; *p; ++p) {
        hash.byte(static_cast<std::uint8_t>(*p));
    }

    hash.byte(0);
    const auto files = source_paths(root, std::string_view(label) == "override", variant);

    hash.u32(static_cast<std::uint32_t>(files.size()));

    // Hash each file.
    for (const auto& file : files) {
        source_file(hash, root, file);
    }

    // Overrides also hash the pack mappings.
    if (std::string_view(label) == "override") {
        packed_mappings(hash, root);
    }
}

// Adds a fixture triangle's corners, UVs, diffuse colour, authored tint, texture and cutout.
void triangle_surface_hash(Hash& hash, const BakeTriangle& triangle) {
    // Hash the triangle's corners.
    for (auto p : triangle.vertices) {
        hash.floats(p);
    }

    // Its UVs.
    for (auto uv : triangle.uv) {
        hash.floats(uv);
    }

    hash.floats(triangle.diffuse);
    hash.f32(triangle.diffuse_scale);

    // Authored albedo changes transport even when the geometric mesh stays identical.
    if (triangle.terrain_prelighting) {
        hash.u32(0x54494E54);

        // Its authored tints.
        for (auto tint : triangle.authored_colours) {
            hash.floats(tint);
        }
    }

    hash.u32(static_cast<std::uint32_t>(triangle.texture));
    hash.f32(triangle.alpha_cutoff);
}

// Adds a fixture triangle's emission and the flags that change how it emits.
void triangle_emission_hash(Hash& hash, const BakeTriangle& triangle) {
    hash.floats(triangle.emission);

    // Explicit bake radiance disables interior boosts, even when its value matches the default.
    if (triangle.fixed_emission) {
        hash.u32(0x46495845);  // Fixed emission transport.
    }

    hash.u32(static_cast<std::uint32_t>(triangle.emission_texture));

    // Point-sampled emission is marked.
    if (!triangle.average_emission_for_bake) {
        hash.u32(0x454D5054u);  // EMPT retains point-sampled baked emission.
    }

    // Mesh emission is marked.
    if (triangle.mesh_emission) {
        hash.u32(0x4D455348u);
    }

    // Emission that ignores the cutout is marked.
    if (!triangle.emission_uses_cutout) {
        hash.u32(0x454D4E43u);
    }

    // A contrast other than 1 changes transport.
    if (triangle.emission_contrast != 1) {
        hash.u32(0x45434F4E);  // Emission contrast changes transport.
        hash.f32(triangle.emission_contrast);
    }

    // Only enabled vertex emission contributes its colour payload.
    if (triangle.emission_vertex_colour) {
        hash.u32(0x54494E54);

        // Its emission colours.
        for (const auto& c : triangle.emission_colours) {
            hash.floats(c);
        }
    }
}

// Adds one fixture triangle in the stored transport field order.
void triangle_hash(Hash& hash, const BakeTriangle& triangle) {
    triangle_surface_hash(hash, triangle);
    triangle_emission_hash(hash, triangle);

    // Its multipliers.
    for (const auto& multiplier : triangle.multipliers) {
        hash.floats(multiplier);
    }
}

// Adds derived fixture transport only when canonical source files do not exist.
void structural_scene_hash(Hash& hash, const BakeScene& scene) {
    hash.u32(scene.sky_width);
    hash.u32(scene.sky_height);

    // Hash the sky panorama.
    for (const auto& pixel : scene.sky_radiance) {
        hash.floats(pixel);
    }

    hash.floats(scene.primary_directional_colour);

    // Hash each sun.
    for (const auto& sun : scene.suns) {
        hash.floats(sun.direction);
        hash.floats(sun.irradiance);
    }

    hash.u32(static_cast<std::uint32_t>(scene.textures.size()));

    // Hash each texture.
    for (const auto& texture : scene.textures) {
        hash.u32(texture.width);
        hash.u32(texture.height);

        // Its pixels.
        for (auto b : texture.rgba) {
            hash.byte(b);
        }
    }

    // Hash each triangle.
    for (const auto& triangle : scene.triangles) {
        triangle_hash(hash, triangle);
    }
}

// Adds proxy interpretation and, for fixtures, their derived light values.
void point_emitters_hash(Hash& hash, const scene::LevelData& level, const BakeScene& scene) {
    // Only levels with sphere proxies change identity; unaffected bakes stay valid.
    if (!scene.point_emitters.empty()) {
        hash.u32(0x53504801);
        hash.u32(static_cast<std::uint32_t>(scene.point_emitters.size()));
        hash.f32(0.85f);
        hash.floats(Float3{2.0f, 1.0f, 0.2f});

        // Real levels fingerprint source placements below. Do not hash derived
        // additions here: the game runs FE_TOWARDZERO, the offline bake does not.
        if (level.dir.empty()) {
            // Without a level folder, the point emitters are hashed one by one.
            for (const auto& light : scene.point_emitters) {
                hash.floats(light.position);
                hash.floats(light.intensity);
            }
        }
    }
}

// Adds the sky, surface emission gains, sunlight and terrain albedo settings.
void light_settings_hash(Hash& hash, const BakeSettings& settings) {
    hash.u32(settings.use_level_sky ? 1u : 0u);
    hash.f32(settings.sky_intensity);
    hash.f32(settings.sky_weight);
    hash.u32(2);  // Sky intensity scales the entire environment blend.

    // Unit gain retains physical fixture identities; other gains invalidate existing bakes.
    if (settings.surface_emission_scale != 1) {
        hash.u32(0x454D5343u);  // EMSC identifies the bake-only surface emission gain.
        hash.f32(settings.surface_emission_scale);
    }

    // Local source gains are transport inputs even when the global gain remains one.
    if (!settings.surface_emission_regions.empty()) {
        hash.u32(0x454D5247u);  // EMRG identifies ordered room-local surface emission overrides.
        hash.u32(static_cast<std::uint32_t>(settings.surface_emission_regions.size()));

        // Hash each emission region.
        for (const auto& region : settings.surface_emission_regions) {
            hash.floats(region.minimum);
            hash.floats(region.maximum);
            hash.f32(region.scale);
        }
    }

    hash.floats(settings.sunlight_scale);

    // Preserve existing bake identities when no direction override is requested.
    if (settings.sunlight_direction) {
        hash.u32(0x53554E44u);  // SUND marks the optional light travel direction.
        hash.floats(*settings.sunlight_direction);
    }

    hash.u32(settings.terrain_vertex_albedo ? 1u : 0u);

    // Existing bakes keep their identity at full strength.
    if (settings.terrain_vertex_albedo && settings.terrain_vertex_albedo_strength != 1) {
        hash.u32(0x54494E54u);  // TINT marks the optional vertex-colour blend.
        hash.f32(settings.terrain_vertex_albedo_strength);
    }
}

// Adds the grid's placement, frame, spacing, size and maps.
void grid_settings_hash(Hash& hash, const ProbeGrid& grid) {
    hash.floats(grid.origin);
    hash.floats(grid.frame.axis);
    hash.floats(grid.frame.pitch);

    // A non-default roll is hashed; the default keeps old hashes.
    if (grid.frame.roll != Float2{1, 0}) {
        hash.floats(grid.frame.roll);
    }

    hash.floats(grid.spacing);

    // Hash the grid's size.
    for (auto n : grid.dimensions) {
        hash.u32(n);
    }

    hash.u32(grid.map_resolution);
    hash.f32(grid.max_distance);
}

// Adds the ray count and the adaptive and nearby-light sampling choices, older ones from
// `legacy` when given.
void sampling_settings_hash(
    Hash& hash, const BakeSettings& settings, const LegacyProbeSampling* legacy
) {
    hash.u32(settings.rays_per_probe);

    // Adaptive rays add their schedule.
    if (settings.adaptive_rays) {
        hash.u32(0x41445031u);  // ADP1 identifies the adaptive schedule and convergence rule.

        // Visibility-only continuation is marked.
        if (!legacy || legacy->split_visibility) {
            hash.u32(0x56495331u);  // VIS1 separates visibility-only continuation.
        }

        // The Sobol sequence is marked.
        if (!legacy || legacy->sobol) {
            hash.u32(0x534F4231u);  // SOB1 identifies the progressive Sobol sequence.
        }
    }

    // Nearby mesh lights are marked.
    if (legacy ? legacy->nearby_lights : settings.adaptive_rays) {
        hash.u32(0x4E4D4C31u);  // NML1 identifies the probe-local mesh emitter mixture.
    }
}
}  // namespace

bool directional_lighting_affects_bake(const std::filesystem::path& profile) {
    json::Value lighting;
    std::string error;

    return json::parse_file(profile.string(), lighting, error) && lighting["version"].number() == 1
           && lighting["fill_light"].type() == json::Value::Type::Bool;
}

bool directional_lighting_masks_base(
    const std::filesystem::path& level, const std::filesystem::path& overrides
) {
    const auto profile = overrides / "directional-lighting.json";

    return !overrides.empty() && std::filesystem::is_regular_file(profile)
           && directional_lighting_affects_bake(level / "directional-lighting.json")
           && !directional_lighting_affects_bake(profile);
}

std::string probe_variant_key(const std::filesystem::path& overrides) {
    // Without overrides there is no variant.
    if (overrides.empty()) {
        return {};
    }

    Hash hash;
    const auto mount = overrides.parent_path();

    // A destination's name is part of its key.
    if (mount.parent_path().filename() == "destinations") {
        // Hash the name.
        for (const auto character : mount.filename().string()) {
            hash.byte(static_cast<std::uint8_t>(character));
        }

        hash.byte(0);
    }

    source_files(hash, overrides, "override");
    const auto catalog = overrides / "material-overrides.json";

    // The variant's material overrides are part of its key.
    if (std::filesystem::is_regular_file(catalog)) {
        source_file(hash, overrides, catalog);
    }

    return std::to_string(hash.value);
}

std::uint64_t probe_input_hash(
    const std::filesystem::path& directory, const std::filesystem::path& overrides
) {
    const profiling::Zone timing("Fingerprint bake inputs");

    Hash hash;

    source_files(hash, directory, "base", !overrides.empty());

    // Coastlines affect placement, while the transport scene hash deliberately retains otherwise valid GI.
    if (std::filesystem::exists(directory / "water.bin")) {
        source_file(hash, directory, directory / "water.bin");
    }

    // Overrides add their own files.
    if (!overrides.empty()) {
        source_files(hash, overrides, "override");

        if (directional_lighting_masks_base(directory, overrides)) {
            hash.u32(0x444C4D31u);  // DLM1: an invalid mod profile masks the base profile.
        }

        // Packed mods determine the runtime variant. Structure planning also reads the
        // prepared collision, which can change independently of the packed files.
        const auto prepared_collision = overrides / "bake-inputs/collision.glb";

        // Structure hints read the overlay's prepared collision.
        if (std::filesystem::is_regular_file(directory / "structure-hints.json")
            && std::filesystem::is_regular_file(prepared_collision)) {
            source_file(hash, overrides, prepared_collision);
        }
    }

    scene::LevelData source;

    source.dir = directory;
    source.overrides = overrides;
    const auto catalog = scene::load_material_catalog(source);

    // The material catalog must load.
    if (!catalog) {
        throw std::runtime_error(catalog.error().message);
    }

    const auto transport = materials::transport_catalog_stamp(*catalog);

    // And its transport stamp must build.
    if (!transport) {
        throw std::runtime_error(transport.error().message);
    }

    // Preserve old identities for runtime-only material profiles.
    if (!transport->empty()) {
        hash.u32(0x4D415401u);

        // Hash the stamp.
        for (const char byte : *transport) {
            hash.byte(static_cast<std::uint8_t>(byte));
        }
    }

    return hash.value;
}

std::uint64_t probe_scene_hash(
    const scene::LevelData& level,
    const BakeSceneExport& out,
    unsigned light_set,
    bool liquid_source
) {
    const Float3 environment = out.scene.environment;
    Hash hash;

    hash.u32(0x53434e07);

    const auto dobbo_version = assets::dobbo_building_transport_version(level.game, level.level);

    if (dobbo_version != 0) {
        hash.u32(0x444f4242u);
        hash.u32(dobbo_version);
    }

    // Liquid interpretation participates even when runtime activation skips its analysis.
    if (liquid_source) {
        hash.u32(0x4c415601);  // authored liquid interpretation revision
    }

    hash.u32(light_set);
    hash.floats(environment);

    // Whole-texture emission changes transport; older emissive bakes must not remain active.
    if (std::any_of(level.materials.begin(), level.materials.end(), [](const auto& material) {
            return material.bake_intensity.value_or(
                       *std::max_element(material.emission.begin(), material.emission.end())
                   )
                   > 0;
        })) {
        hash.u32(
            0x454D4903
        );  // Authored static emission includes the instance's light-slot colours.
    }

    point_emitters_hash(hash, level, out.scene);

    // The running game uses FE_TOWARDZERO, including while loading assets.
    // Fingerprint canonical source bytes rather than rounded transform
    // products. File identity is stable across baker and game FP modes.
    if (!level.dir.empty()) {
        source_files(hash, level.dir, "base", !level.overrides.empty());

        // Overrides add their own files.
        if (!level.overrides.empty() && level.overrides != level.dir) {
            source_files(hash, level.overrides, "override");

            if (directional_lighting_masks_base(level.dir, level.overrides)) {
                hash.u32(0x444C4D31u);
            }
        }

        // Resolved transport changes participate; catalog formatting and runtime fields do not.
        if (level.material_bindings && !level.material_bindings->transport_stamp.empty()) {
            hash.u32(0x4D415401u);

            // Hash the bindings' transport stamp.
            for (const char byte : level.material_bindings->transport_stamp) {
                hash.byte(static_cast<std::uint8_t>(byte));
            }
        }

        return hash.value;
    }

    // In-memory fixtures have no source directory. Keep a structural hash
    // for those providers, which must share their arithmetic convention.
    structural_scene_hash(hash, out.scene);

    return hash.value;
}

std::uint64_t probe_bake_settings_hash(
    const ProbeGrid& grid, const BakeSettings& settings, const LegacyProbeSampling* legacy
) {
    Hash hash;

    hash.u32(
        0x42414B0C
    );  // Clearance-scored alignment changes initial probe positions before relocation.
    hash.u32(kProbeTexelSamplesPerAxis);
    light_settings_hash(hash, settings);
    grid_settings_hash(hash, grid);
    sampling_settings_hash(hash, settings, legacy);
    hash.u32(settings.bounces);
    hash.u32(settings.seed);
    hash.u32(0x454D4131u);  // EMA1 identifies per-triangle baked emission.
    hash.f32(settings.ray_bias);
    hash.f32(settings.distance_exponent);
    hash.f32(settings.min_inside_fraction);
    hash.u32(settings.relocation_iterations);
    hash.f32(settings.relocation_max_fraction);

    return hash.value;
}
}  // namespace openrac::lighting
