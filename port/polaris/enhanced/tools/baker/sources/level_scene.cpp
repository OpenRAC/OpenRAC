// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe scene preparation: sky, authored sunlight, static transport, liquids and receiver bounds.

#include "polaris/enhanced/tools/baker/sources/level_scene.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <numbers>
#include <stdexcept>

#include "assets/disc/wad.h"
#include "common/json.h"
#include "common/profiler.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/liquids.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"
#include "polaris/enhanced/tools/baker/sources/scene_geometry.h"

namespace openrac::lighting {
namespace {
// The normal extractor retains raw source sections. Keep legacy explicitly
// supplied surfaces authoritative so old exports never emit the lava twice.
// Returns the liquid record's address in the disc's overlay, 0 for none.
std::uint32_t automatic_liquids(const scene::LevelData& level) {
    // Authored liquid is only read for level 9.
    if (level.dir.empty() || level.level != 9) {
        return 0;
    }

    json::Value manifest;
    std::string error;

    // A manifest that does not parse is an error.
    if (!json::parse_file((level.dir / "manifest.json").string(), manifest, error)) {
        throw std::runtime_error(error);
    }

    const auto& source = manifest["bake_inputs"]["liquid"].string();

    // A level without liquid input has none.
    if (source.empty()) {
        return 0;
    }

    const auto& version = manifest["version"].string();

    // Only Ratchet & Clank's NTSC and PAL Gaspar input is supported.
    if (manifest["game"].string() != "rac1" || (version != "ntsc" && version != "pal")
        || source != "rac1-" + version + "-gaspar-v1") {
        throw std::runtime_error("Unsupported authored liquid bake input");
    }

    const std::uint32_t record = version == "pal" ? kGasparLiquidPal : kGasparLiquidNtsc;

    // A level that already has the lava as a surface needs no liquid record.
    for (const auto& instance : level.bake_surfaces) {
        // Each primitive of the surface.
        for (const auto& primitive : level.models.at(instance.model).primitives) {
            // A primitive without a material is skipped.
            if (primitive.material < 0) {
                continue;
            }

            const auto image = level.materials.at(primitive.material).image;

            // The lava texture is already drawn as a surface.
            if (image >= 0
                && std::filesystem::path(level.image_paths.at(static_cast<std::size_t>(image)))
                           .filename()
                       == "probe_gaspar_lava.png") {
                return 0;
            }
        }
    }

    return record;
}

std::vector<std::uint8_t> liquid_input(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);

    // The input must exist.
    if (!input) {
        throw std::runtime_error("Missing authored liquid bake source: " + path.string());
    }

    const auto size = input.tellg();

    // Inputs are capped at 256 MiB.
    if (size <= 0 || size > 256ll * 1024 * 1024) {
        throw std::runtime_error("Unsupported authored liquid source size");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));

    input.seekg(0);

    // A short read is an error.
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size)) {
        throw std::runtime_error("Cannot read authored liquid source");
    }

    return assets::disc::is_wad(bytes) ? assets::disc::wad_decompress(bytes) : bytes;
}

// Averages one sky footprint in linear space, retaining source-pixel accumulation order.
Float3 average_sky_texel(
    const renderer::Rgba8Image& sky,
    const std::array<float, 256>& linear,
    const std::array<unsigned, 4>& bounds
) {
    const auto [x0, x1, y0, y1] = bounds;
    Float3 sum{};

    // Average the sky's texels in the block.
    for (unsigned sy = y0; sy < y1; ++sy) {
        // One column at a time.
        for (unsigned sx = x0; sx < x1; ++sx) {
            const auto at = (std::size_t{sy} * static_cast<unsigned>(sky.width) + sx) * 4;

            // Linear RGB.
            for (unsigned c = 0; c < 3; ++c) {
                sum[c] += linear[sky.pixels[at + c]];
            }
        }
    }

    // Divide by the block's texel count.
    for (float& v : sum) {
        v /= static_cast<float>((x1 - x0) * (y1 - y0));
    }

    return sum;
}

// Converts the composited sky to a bounded linear-radiance panorama.
void export_sky(const scene::LevelData& level, BakeScene& target) {
    // Reuse the editor's composited static sky shells. Its documented axes
    // are +Z at the top and +Y at longitude zero, toward +X. Do not use this
    // distant environment as blocking geometry or include runtime sun sprites.
    const auto& sky = level.sky_panorama;

    // An absent panorama keeps the profile's uniform environment fallback.
    if (sky.width <= 0 || sky.height <= 0) {
        return;
    }

    // The sky must be whole RGBA pixels.
    if (sky.pixels.size()
        != std::size_t{static_cast<unsigned>(sky.width)} * static_cast<unsigned>(sky.height) * 4) {
        throw std::runtime_error("invalid level sky panorama");
    }

    target.sky_width = static_cast<unsigned>(std::min(sky.width, 256));
    target.sky_height = static_cast<unsigned>(std::min(sky.height, 128));
    target.sky_radiance.resize(std::size_t{target.sky_width} * target.sky_height);
    std::array<float, 256> linear{};

    // The sRGB to linear table.
    for (unsigned i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) / 255;

        linear[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }

    // Average the sky down to the bake's size.
    for (unsigned y = 0; y < target.sky_height; ++y) {
        const unsigned y0 = y * static_cast<unsigned>(sky.height) / target.sky_height;
        const unsigned y1 = (y + 1) * static_cast<unsigned>(sky.height) / target.sky_height;

        // One texel at a time.
        for (unsigned x = 0; x < target.sky_width; ++x) {
            const unsigned x0 = x * static_cast<unsigned>(sky.width) / target.sky_width;
            const unsigned x1 = (x + 1) * static_cast<unsigned>(sky.width) / target.sky_width;

            target.sky_radiance[std::size_t{y} * target.sky_width + x] =
                average_sky_texel(sky, linear, {x0, x1, y0, y1});
        }
    }
}

// Converts the selected directional lights to transport irradiance, with per-level bake defaults.
void export_suns(const scene::LevelData& level, unsigned light_set, BakeScene& target) {
    // Each light occupies a colour and a direction in the selected set.
    for (unsigned light = 0; light < level.directional_lights.size(); ++light) {
        if (light == 1 && level.bake_directional_lights && !level.fill_light) {
            continue;
        }

        const auto at = light_set * 16 + light * 8;

        const auto defaults = level.bake_directional_lights ? level.directional_lights[light]
                                                            : scene::DirectionalLightDefaults{};
        BakeSun sun;

        sun.primary = light == 0;
        const Float3 original_colour{
            level.light_sets[at], level.light_sets[at + 1], level.light_sets[at + 2]
        };
        const Float3 original_direction{
            level.light_sets[at + 4], level.light_sets[at + 5], level.light_sets[at + 6]
        };
        const auto colour = defaults.colour.value_or(original_colour);

        sun.direction = defaults.direction.value_or(original_direction);

        // Direction and irradiance, scaled by pi.
        for (unsigned c = 0; c < 3; ++c) {
            const float radiance = colour[c] * defaults.intensity;

            sun.irradiance[c] = radiance * std::numbers::pi_v<float>;

            if (sun.primary) {
                target.primary_directional_colour[c] = radiance;
            }
        }

        // A sun without a direction or light is dropped.
        if (renderer::dot(sun.direction, sun.direction) > 0
            && *std::max_element(sun.irradiance.begin(), sun.irradiance.end()) > 0) {
            target.suns.push_back(sun);
        }
    }
}

// Whether the export carries Going Commando's or Up Your Arsenal's liquid surfaces
// (bake-inputs/liquids.json).
bool rac2_liquids(const scene::LevelData& level) {
    // Without a level folder there are no liquids.
    if (level.dir.empty()) {
        return false;
    }

    json::Value manifest;
    std::string error;

    // A manifest that does not parse is an error.
    if (!json::parse_file((level.dir / "manifest.json").string(), manifest, error)) {
        throw std::runtime_error(error);
    }

    const auto& source = manifest["bake_inputs"]["liquids"].string();

    // A level without liquid surfaces has none.
    if (source.empty()) {
        return false;
    }

    const auto& game = manifest["game"].string();

    // Only Going Commando's surfaces and Up Your Arsenal's strips are supported.
    if (!(game == "rac2" && source == kRac2SurfacesSource)
        && !(game == "rac3" && source == kRac3StripsSource)) {
        throw std::runtime_error("Unsupported liquid surfaces bake input");
    }

    return true;
}

// Adds Going Commando's (and Up Your Arsenal's) emissive liquid surfaces after the exported meshes,
// in their order.
void export_rac2_liquids(const scene::LevelData& level, BakeSceneExport& out) {
    json::Value surfaces;
    std::string error;

    // The surfaces must parse.
    if (!json::parse_file((level.dir / "bake-inputs/liquids.json").string(), surfaces, error)) {
        throw std::runtime_error("liquid surfaces: " + error);
    }

    json::Value manifest;

    // The manifest must parse.
    if (!json::parse_file((level.dir / "manifest.json").string(), manifest, error)) {
        throw std::runtime_error(error);
    }

    const auto triangles = manifest["game"].string() == "rac3" ? rac3_liquid_triangles(surfaces)
                                                               : rac2_liquid_triangles(surfaces);
    out.automatic_liquid_triangles += triangles.size();
    out.surface_instances += triangles.empty() ? 0 : 1;

    // Grow the scene's bounds over the liquid.
    for (const auto& triangle : triangles) {
        // Each corner.
        for (const auto& point : triangle.vertices) {
            // Per axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                out.bounds_min[axis] = std::min(out.bounds_min[axis], point[axis]);
                out.bounds_max[axis] = std::max(out.bounds_max[axis], point[axis]);
            }
        }

        out.scene.triangles.push_back(triangle);
        ++out.emissive_triangles;
    }
}

// Adds bake-only liquid surfaces after exported meshes, retaining their source order.
void export_liquids(const scene::LevelData& level, std::uint32_t record, BakeSceneExport& out) {
    const auto directory = level.dir / "bake-inputs";
    const auto overlay = liquid_input(directory / "overlay.bin");
    const auto index = liquid_input(directory / "core_index.bin");
    const auto core = liquid_input(directory / "core_data.bin");
    const auto triangles = gaspar_liquid_triangles(overlay, index, core, record);

    out.automatic_liquid_triangles = triangles.size();
    out.surface_instances += triangles.empty() ? 0 : 1;

    // Grow the scene's bounds over the liquid.
    for (const auto& triangle : triangles) {
        // Each corner.
        for (const auto& point : triangle.vertices) {
            // Per axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                out.bounds_min[axis] = std::min(out.bounds_min[axis], point[axis]);
                out.bounds_max[axis] = std::max(out.bounds_max[axis], point[axis]);
            }
        }

        out.scene.triangles.push_back(triangle);
        ++out.emissive_triangles;
    }
}

// Includes every initial moby in allocation bounds, even when excluded from transport.
void include_receivers(const scene::LevelData& level, BakeSceneExport& out) {
    // All mobys remain receivers, including those excluded from transport.
    for (const auto& instance : level.instances[static_cast<std::size_t>(scene::Layer::Mobys)]) {
        // Every moby's position is a receiver, so the bounds cover it.
        for (unsigned axis = 0; axis < 3; ++axis) {
            out.bounds_min[axis] = std::min(out.bounds_min[axis], instance.matrix[12 + axis]);
            out.bounds_max[axis] = std::max(out.bounds_max[axis], instance.matrix[12 + axis]);
        }
    }
}

// Adds initial energy-sphere proxies without introducing rotating occluders.
void export_proxy_emitters(const scene::LevelData& level, BakeSceneExport& out) {
    // The holder's update spawns class 1040 at its world position +0.85 Z.
    // Use a warm emission-only proxy for that initial state; no rotating mesh
    // enters visibility or distance moments. Intensity is an artistic bake setting.
    const auto holder = level.moby_classes.find(1038);

    // Each placed moby of class 1038 adds a point emitter above it.
    if (holder != level.moby_classes.end() && !holder->second.second) {
        // Each moby instance.
        for (const auto& instance :
             level.instances[static_cast<std::size_t>(scene::Layer::Mobys)]) {
            // Only real instances of that class.
            if (instance.model == holder->second.first && !instance.stand_in) {
                out.scene.point_emitters.push_back(
                    {{instance.matrix[12], instance.matrix[13], instance.matrix[14] + 0.85f},
                     {2.0f, 1.0f, 0.2f}}
                );
            }
        }
    }
}

}  // namespace

scene::LevelData load_bake_scene_level(
    const std::filesystem::path& directory, const std::filesystem::path& overrides
) {
    scene::LevelData level;
    std::string error;
    scene::LevelLoadOptions options;

    options.exclude_destructible_scenery = true;

    if (!overrides.empty()) {
        options.edited = overrides / "placements.json";
    }

    if (!scene::load_level(directory, level, error, options)) {
        throw std::runtime_error(error);
    }

    return level;
}

BakeSceneExport export_probe_scene(
    const scene::LevelData& level,
    unsigned light_set,
    Float3 environment,
    bool analyze_liquids,
    std::vector<RenderPrimitiveRange>* render_primitives
) {
    const profiling::Zone trace("Export bake scene");

    // The bake needs one of the level's 16 light sets.
    if (light_set >= 16 || level.light_sets.size() != 256) {
        throw std::runtime_error("level has no requested directional light set");
    }

    // The bake needs every texture.
    if (level.missing_images) {
        throw std::runtime_error("bake requires all referenced textures; level has missing images");
    }

    BakeSceneExport out;

    out.gravity_centre = level.gravity_centre;

    out.bounds_min.fill(std::numeric_limits<float>::max());
    out.bounds_max.fill(std::numeric_limits<float>::lowest());
    out.scene.environment = environment;
    export_sky(level, out.scene);
    export_suns(level, light_set, out.scene);
    append_probe_geometry(level, out, nullptr, render_primitives);
    const std::uint32_t liquid_record = automatic_liquids(level);
    const bool surfaces = rac2_liquids(level);
    const bool liquid_source = liquid_record != 0 || surfaces;

    // Runtime activation fingerprints raw liquid inputs without repeating bake-only analysis.
    if (liquid_record != 0 && analyze_liquids) {
        export_liquids(level, liquid_record, out);
    }

    // Liquid surfaces join the scene when the level has them.
    if (surfaces && analyze_liquids) {
        export_rac2_liquids(level, out);
    }

    auto profile = level.dir.empty() ? LevelBakeProfile{}
                                     : load_level_bake_profile(level.dir, level.overrides);

    // A level with no geometry bakes only when it has authored reflections.
    if (out.scene.triangles.empty()) {
        // Nothing to bake.
        if (!profile.environment.enabled || !profile.environment.has_authored_placement()) {
            throw NothingToBake("no static render geometry to bake");
        }

        // A sky capture still needs a GI field to anchor its influence and runtime identity.
        out.bounds_min = level.bounds_min;
        out.bounds_max = level.bounds_max;
    }

    include_receivers(level, out);
    export_proxy_emitters(level, out);
    out.scene.area_emitters = std::move(profile.area_lights);
    out.scene_hash = probe_scene_hash(level, out, light_set, liquid_source);

    return out;
}

std::uint64_t probe_activation_hash(
    const scene::LevelData& level, unsigned light_set, Float3 environment
) {
    const profiling::Zone trace("Probe activation hash");

    // Without a level folder the hash comes from the exported scene.
    if (level.dir.empty()) {
        return export_probe_scene(level, light_set, environment, false).scene_hash;
    }

    // The bake needs one of the level's 16 light sets.
    if (light_set >= 16 || level.light_sets.size() != 256) {
        throw std::runtime_error("level has no requested directional light set");
    }

    // The bake needs every texture.
    if (level.missing_images) {
        throw std::runtime_error("bake requires all referenced textures; level has missing images");
    }

    const auto& sky = level.sky_panorama;

    // The sky must be whole RGBA pixels.
    if (sky.width > 0 && sky.height > 0
        && sky.pixels.size()
               != std::size_t{static_cast<unsigned>(sky.width)} * static_cast<unsigned>(sky.height)
                      * 4) {
        throw std::runtime_error("invalid level sky panorama");
    }

    // A source-file fingerprint reads only the environment and the proxy emitters' count from the
    // export; the meshes, textures, sky and suns it converts are the files' own bytes.
    BakeSceneExport out;

    out.scene.environment = environment;
    export_proxy_emitters(level, out);
    const bool liquid_source = automatic_liquids(level) != 0 || rac2_liquids(level);

    return probe_scene_hash(level, out, light_set, liquid_source);
}

}  // namespace openrac::lighting
