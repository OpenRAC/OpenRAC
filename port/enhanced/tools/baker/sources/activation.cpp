// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads a level's bake profile (activation.h) and its probe activations, regions and settings.

#include "enhanced/tools/baker/sources/activation.h"

#include <algorithm>
#include <bit>
#include <cfenv>
#include <cmath>
#include <fstream>
#include <stdexcept>

#include "assets/world/gameplay.h"
#include "common/json.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/ceiling_light_settings.h"
#include "enhanced/tools/baker/sources/probe_fingerprint.h"

namespace openrac::lighting {
namespace {
std::optional<Float3> read_world_coordinates(const json::Value& value, std::string_view field) {
    // A null value means the field is not set.
    if (value.is_null()) {
        return std::nullopt;
    }

    // A set field must be three coordinates.
    if (!value.is_array() || value.items().size() != 3) {
        throw std::runtime_error(std::string(field) + " requires three finite coordinates or null");
    }

    Float3 coordinates{};

    // Each coordinate must be a finite number within 1000000.
    for (unsigned axis = 0; axis < coordinates.size(); ++axis) {
        const double component = value[axis].number();

        // A bad coordinate is a bad profile.
        if (!value[axis].is_number() || !std::isfinite(component) || std::abs(component) > 1e6) {
            throw std::runtime_error(
                std::string(field) + " requires finite coordinates within 1000000"
            );
        }

        coordinates[axis] = static_cast<float>(component);
    }

    return coordinates;
}

// Normalises the optional world-space travel direction; null restores authored light sets.
std::optional<Float3> read_sunlight_direction(const json::Value& value) {
    auto coordinates = read_world_coordinates(value, "sunlight_direction");

    // Without a direction the default sun is used.
    if (!coordinates) {
        return std::nullopt;
    }

    auto& direction = *coordinates;
    const double length = std::hypot(static_cast<double>(direction[0]), direction[1], direction[2]);

    // A zero vector cannot define a sun or shadow projection.
    if (length <= 0) {
        throw std::runtime_error("sunlight_direction requires a nonzero vector");
    }

    // Normalise the direction.
    for (float& component : direction) {
        component = static_cast<float>(component / length);
    }

    return coordinates;
}

// Reads room-local absolute surface gains without changing shared texture emission definitions.
std::vector<SurfaceEmissionRegion> read_emission_regions(const json::Value& value) {
    // Profiles replace the full override list, including an explicit empty array.
    if (!value.is_array()) {
        throw std::runtime_error("emission regions require an array");
    }

    std::vector<SurfaceEmissionRegion> regions;

    // Each room is a box with a gain.
    for (const auto& entry : value.items()) {
        // Each room supplies lower/upper triples and a finite nonnegative absolute gain.
        if (!entry.is_object() || !entry["minimum"].is_array() || !entry["maximum"].is_array()
            || entry["minimum"].items().size() != 3 || entry["maximum"].items().size() != 3
            || !entry["scale"].is_number() || !std::isfinite(entry["scale"].number())
            || entry["scale"].number() < 0 || entry["scale"].number() > 1e6) {
            throw std::runtime_error("invalid emission region");
        }

        SurfaceEmissionRegion region;

        region.scale = static_cast<float>(entry["scale"].number());

        // Read the box per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const auto& low = entry["minimum"][axis];
            const auto& high = entry["maximum"][axis];

            // Reversed or nonfinite bounds cannot define a room.
            if (!low.is_number() || !high.is_number() || !std::isfinite(low.number())
                || !std::isfinite(high.number()) || std::abs(low.number()) > 1e6
                || std::abs(high.number()) > 1e6 || low.number() > high.number()) {
                throw std::runtime_error("invalid emission region bounds");
            }

            region.minimum[axis] = static_cast<float>(low.number());
            region.maximum[axis] = static_cast<float>(high.number());
        }

        regions.push_back(region);
    }

    return regions;
}

// Per-level planning limits stay separate from the transport solver's light intensities.
BakeTraversalSettings read_traversal_profile(
    const json::Value& value, BakeTraversalSettings result
) {
    // The playable space settings are an object.
    if (!value.is_object()) {
        throw std::runtime_error("playable_space requires an object");
    }

    // Each setting is a number from 0 to 64.
    for (const auto& [key, setting] : value.members()) {
        const double n = setting.number(-1);

        // A value out of range is a bad profile.
        if (!setting.is_number() || !std::isfinite(n) || n < 0 || n > 64) {
            throw std::runtime_error("playable space setting requires a finite value from 0 to 64");
        }

        // Store the setting by its name.
        if (key == "jump_distance") {
            result.jump_distance = float(n);
        } else if (key == "jump_rise") {
            result.jump_rise = float(n);
        } else if (key == "jump_drop") {
            result.jump_drop = float(n);
        } else if (key == "player_radius" && n >= .1 && n <= 2) {
            result.player_radius = float(n);
        } else if (key == "player_height" && n >= .5 && n <= 8) {
            result.player_height = float(n);
        } else if (key == "minimum_swim_depth" && n >= .25 && n <= 8) {
            result.minimum_swim_depth = static_cast<float>(n);
        } else {
            throw std::runtime_error("unknown or invalid playable space setting");
        }
    }

    return result;
}

std::optional<GlobalEnvironmentProbe> read_global_probe(const json::Value& value) {
    // A null value means no global probe.
    if (value.is_null()) {
        return std::nullopt;
    }

    // The global probe is an object with an optional origin.
    if (!value.is_object() || value.members().size() > 1
        || (!value.members().empty() && !value.members().contains("origin"))) {
        throw std::runtime_error(
            "environment global_probe requires an object with optional origin"
        );
    }

    return GlobalEnvironmentProbe{
        read_world_coordinates(value["origin"], "environment global_probe origin")
    };
}

std::vector<AuthoredEnvironmentVolume> read_authored_volumes(const json::Value& value) {
    // The volumes are a bounded array.
    if (!value.is_array() || value.items().size() > kEnvironmentProbeLimit) {
        throw std::runtime_error("environment authored_volumes requires a bounded array");
    }

    std::vector<AuthoredEnvironmentVolume> result;
    bool whole_level = false;

    // Read each volume: a whole-level one, or a box.
    for (const auto& volume : value.items()) {
        // A volume with bounds covers the whole level.
        if (volume.members().contains("bounds")) {
            const auto& members = volume.members();

            // Only one whole-level volume, with at most an origin besides.
            if (whole_level || volume["bounds"].string() != "level"
                || members.size() > 1 + std::size_t(members.contains("origin"))) {
                throw std::runtime_error(
                    "expected at most one reflection volume with level bounds"
                );
            }

            whole_level = true;
            result.push_back(
                {.origin = read_world_coordinates(volume["origin"], "reflection volume origin"),
                 .level_bounds = true}
            );
            continue;
        }

        // A box has only a minimum, a maximum and an origin.
        for (const auto& [key, ignored] : volume.members()) {
            // An unknown field is a bad profile.
            if (key != "minimum" && key != "maximum" && key != "origin") {
                throw std::runtime_error("unknown authored reflection volume field: " + key);
            }
        }

        const auto lo = read_world_coordinates(volume["minimum"], "reflection volume minimum");
        const auto hi = read_world_coordinates(volume["maximum"], "reflection volume maximum");

        // A box needs both corners.
        if (!lo || !hi) {
            throw std::runtime_error("reflection volumes require minimum and maximum coordinates");
        }

        AuthoredEnvironmentVolume box{
            *lo, *hi, read_world_coordinates(volume["origin"], "reflection volume origin")
        };
        box.origin = box.bounded_origin();
        result.push_back(box);
    }

    return result;
}

// Reads the authored reflection volumes `setting`, which replace the global probe.
void read_authored_setting(
    EnvironmentBakeSettings& result, const json::Value& value, const json::Value& setting
) {
    result.authored_volumes = read_authored_volumes(setting);
    result.global_probe.reset();

    // Authored volumes turn the bake on unless enabled says otherwise.
    if (!result.authored_volumes.empty() && !value.members().contains("enabled")) {
        result.enabled = true;
    }
}

// Reads the global probe `setting`, which is ignored when the profile `value` has authored
// volumes.
void read_global_probe_setting(
    EnvironmentBakeSettings& result, const json::Value& value, const json::Value& setting
) {
    // The authored volumes win.
    if (value.members().contains("authored_volumes")) {
        return;
    }

    std::erase_if(result.authored_volumes, [](const auto& volume) { return volume.level_bounds; });
    result.global_probe = read_global_probe(setting);

    // A global probe turns the bake on unless enabled says otherwise.
    if (result.global_probe && !value.members().contains("enabled")) {
        result.enabled = true;
    }
}

// Reads the switch `key`, enabled or merge_enabled; throws when it is not a boolean.
void read_environment_switch(
    EnvironmentBakeSettings& result, const std::string& key, const json::Value& setting
) {
    // A switch that is not a boolean is a bad profile.
    if (setting.type() != json::Value::Type::Bool) {
        throw std::runtime_error("environment enabled requires a boolean");
    }

    (key == "enabled" ? result.enabled : result.merge_enabled) = setting.boolean();

    // An explicit enabled asks for full coverage.
    if (key == "enabled") {
        result.require_full_coverage = true;
    }
}

// Returns the largest value the whole-number setting `key` takes.
unsigned environment_integer_limit(const std::string& key) {
    // The resolution is at most 256.
    if (key == "resolution") {
        return 256u;
    }

    // The probe count has its own limit.
    if (key == "maximum_probes") {
        return kEnvironmentProbeLimit;
    }

    // At most eight misses; the filter samples are at most 4096.
    return key == "merge_max_misses" ? 8u : 4096u;
}

// Reads the whole-number setting `key` of value `n`; throws when it is out of range or not whole.
void read_environment_integer(EnvironmentBakeSettings& result, const std::string& key, double n) {
    const unsigned limit = environment_integer_limit(key);

    // A value out of range or not whole is a bad profile.
    if (n < (key == "merge_max_misses" ? 0 : 1) || n > limit || std::floor(n) != n) {
        throw std::runtime_error("invalid environment integer setting");
    }

    const auto integer = static_cast<unsigned>(n);

    // The resolution must be a power of two from 4 to 256.
    if (key == "resolution") {
        // A bad resolution is a bad profile.
        if (integer < 4 || !std::has_single_bit(integer)) {
            throw std::runtime_error(
                "environment resolution requires a power of two from 4 to 256"
            );
        }

        result.resolution = integer;
    } else if (key == "maximum_probes") {
        result.maximum_probes = integer;
    } else if (key == "merge_max_misses") {
        result.merge_max_misses = integer;
    } else {
        result.filter_samples = integer;
    }
}

// Reads the merge setting `key` of value `n`. False when `key` is not a merge threshold; throws
// when the value is out of range.
bool read_environment_merge(EnvironmentBakeSettings& result, const std::string& key, double n) {
    // The brightness ratio and the colour distance.
    if (key == "merge_brightness_ratio" || key == "merge_colour_distance") {
        const bool brightness = key == "merge_brightness_ratio";

        // The brightness ratio is from 1 to 8; the colour thresholds from 0 to 1.
        if (n < (brightness ? 1 : 0) || n > (brightness ? 8 : 1)) {
            throw std::runtime_error("environment colour threshold outside permitted range");
        }

        (brightness ? result.merge_brightness_ratio : result.merge_colour_distance) =
            static_cast<float>(n);
        return true;
    }

    // The overlap and the loss fraction.
    if (key == "merge_overlap" || key == "merge_loss_fraction") {
        const double low = key == "merge_overlap" ? .8 : 0;
        const double high = key == "merge_overlap" ? 1 : .01;

        // Merge thresholds within their ranges.
        if (n < low || n > high) {
            throw std::runtime_error("environment merge threshold outside permitted range");
        }

        (key == "merge_overlap" ? result.merge_overlap : result.merge_loss_fraction) =
            static_cast<float>(n);
        return true;
    }

    return false;
}

// Reads the distance or bias setting `key` of value `n`; throws when it is out of range or
// unknown.
void read_environment_distance(EnvironmentBakeSettings& result, const std::string& key, double n) {
    // The capture spacing, the space area, the distances and the biases.
    if (key == "minimum_capture_spacing") {
        // Capture spacing is from 0 to 64.
        if (n < 0 || n > 64) {
            throw std::runtime_error("minimum capture spacing must be from zero to 64");
        }

        result.minimum_capture_spacing = static_cast<float>(n);
    } else if (key == "minimum_space_area") {
        // Space area is from 0 to 256.
        if (n < 0 || n > 256) {
            throw std::runtime_error("environment minimum space area must be from zero to 256");
        }

        result.minimum_space_area = static_cast<float>(n);
    } else if (key == "spacing" || key == "box_distance") {
        // Distances are over 1 and at most 1024.
        if (n <= 1 || n > 1024) {
            throw std::runtime_error("environment distances must exceed one and be at most 1024");
        }

        (key == "spacing" ? result.spacing : result.box_distance) = static_cast<float>(n);
    } else if (key == "normal_bias" || key == "view_bias") {
        // GI biases are from 0 to 4.
        if (n < 0 || n > 4) {
            throw std::runtime_error("environment GI bias must be from zero to four");
        }

        (key == "normal_bias" ? result.normal_bias : result.view_bias) = static_cast<float>(n);
    } else {
        throw std::runtime_error("unknown environment setting: " + key);
    }
}

// Reads the numeric setting `key`; throws when it is not a finite number, out of range or
// unknown.
void read_environment_number(
    EnvironmentBakeSettings& result, const std::string& key, const json::Value& setting
) {
    const double n = setting.number(-1);

    // The other settings are finite numbers.
    if (!setting.is_number() || !std::isfinite(n)) {
        throw std::runtime_error("environment setting requires a finite number");
    }

    // The whole-number settings, each with its own limit.
    if (key == "resolution" || key == "maximum_probes" || key == "filter_samples"
        || key == "merge_max_misses") {
        read_environment_integer(result, key, n);
    } else if (!read_environment_merge(result, key, n)) {
        read_environment_distance(result, key, n);
    }
}

// Shared strict reflection schema, including partial overrides in a mod profile.
EnvironmentBakeSettings read_environment_profile(
    const json::Value& value, EnvironmentBakeSettings result
) {
    // The environment settings are an object.
    if (!value.is_object()) {
        throw std::runtime_error("environment_probes requires an object");
    }

    // Read each setting by its name.
    for (const auto& [key, setting] : value.members()) {
        // Authored volumes replace the global probe.
        if (key == "authored_volumes") {
            read_authored_setting(result, value, setting);
            continue;
        }

        // A global probe is ignored when authored volumes are given.
        if (key == "global_probe") {
            read_global_probe_setting(result, value, setting);
            continue;
        }

        // The switches are booleans.
        if (key == "enabled" || key == "merge_enabled") {
            read_environment_switch(result, key, setting);
            continue;
        }

        read_environment_number(result, key, setting);
    }

    return result;
}

// Reads the settings of one level bake profile file into a profile, failing with the file's name.
class ProfileReader {
public:
    // Reads into `profile` from the parsed `root` of the file at `path`; both outlive the reader.
    ProfileReader(
        const std::filesystem::path& path, const json::Value& root, LevelBakeProfile& profile
    )
        : m_path(path),
          m_root(root),
          m_profile(profile) {}

    // Throws `detail` with the file's name.
    [[noreturn]] void fail(const std::string& detail) const {
        throw std::runtime_error(m_path.string() + ": " + detail);
    }

    // Reads the setting `key`. False when no setting has that name.
    bool read(const std::string& key, const json::Value& value) {
        return read_placement(key, value) || read_light(key, value) || read_rays(key, value)
               || read_spaces(key, value) || read_solver(key, value);
    }

private:
    // Returns `value` as a float; fails when it is not a finite number from `minimum` to
    // `maximum`.
    [[nodiscard]] float number(const json::Value& value, double minimum, double maximum) const {
        const auto n = value.number();

        // A number must be finite and in range.
        if (!value.is_number() || !std::isfinite(n) || n < minimum || n > maximum) {
            fail("number outside permitted range");
        }

        return static_cast<float>(n);
    }

    // Returns `value` as a whole number; fails when it is not one from `minimum` to `maximum`.
    [[nodiscard]] unsigned integer(
        const json::Value& value, unsigned minimum, unsigned maximum
    ) const {
        const auto n = value.number();

        // A whole number must be in range.
        if (!value.is_number() || !std::isfinite(n) || std::floor(n) != n || n < minimum
            || n > maximum) {
            fail("expected integer in permitted range");
        }

        return static_cast<unsigned>(n);
    }

    // Returns the three coordinates of `value`, each from `minimum` to 1e6.
    [[nodiscard]] Float3 vector(const json::Value& value, float minimum) const {
        // A vector has three coordinates.
        if (!value.is_array() || value.items().size() != 3) {
            fail("expected three coordinates");
        }

        Float3 result{};

        // Each coordinate in range.
        for (unsigned i = 0; i < 3; ++i) {
            result[i] = number(value[i], minimum, 1e6);
        }

        return result;
    }

    // Reads the strategy, the sky, the surface emission and the authored lights and looks.
    bool read_placement(const std::string& key, const json::Value& value) {
        auto& bake = m_profile.activation.bake;

        // The strategy is gameplay or scene.
        if (key == "strategy") {
            // Strategies select placement, while transport and material settings remain shared.
            if (!value.is_string() || (value.string() != "gameplay" && value.string() != "scene")) {
                fail("strategy must be gameplay or scene");
            }

            // Scene-only exports do not require walkable floors or gameplay markers.
            m_profile.strategy =
                value.string() == "scene" ? BakeStrategy::Scene : BakeStrategy::Gameplay;
        } else if (key == "sky") {
            // The sky is the level's or a uniform one.
            if (value.string() != "level" && value.string() != "uniform") {
                fail("sky must be level or uniform");
            }

            bake.use_level_sky = value.string() == "level";
        } else if (key == "surface_emission_regions") {
            bake.surface_emission_regions = read_emission_regions(value);
        } else if (key == "ceiling_light_regions") {
            m_profile.ceiling_light_regions = read_emission_regions(value);
        } else if (key == "surface_emission_scale") {
            bake.surface_emission_scale = number(value, 0, 1e6);
        } else if (key == "area_lights") {
            read_area_lights(value);
        } else if (key == "directional_light_gains") {
            // The directional gains need a primary and a fill.
            if (!value.is_object() || !value["primary"].is_number() || !value["fill"].is_number()) {
                fail("directional_light_gains requires primary and fill gains");
            }

            m_profile.directional_light_gains =
                std::array{number(value["primary"], 0, 16), number(value["fill"], 0, 16)};
        } else if (key == "look_regions") {
            read_look_regions(value);
        } else {
            return false;
        }

        return true;
    }

    // Reads the authored rectangle lights of `value`.
    void read_area_lights(const json::Value& value) {
        // At most 64 area lights.
        if (!value.is_array() || value.items().size() > kMaximumAuthoredAreaLights) {
            fail("area_lights must be an array of at most 64 rectangles");
        }

        m_profile.area_lights.clear();

        // Each authored rectangle can illuminate both hemispheres with independent radiance.
        std::vector<BakeAreaEmitter> upward;

        for (const auto& light : value.items()) {
            BakeAreaEmitter emitter{
                vector(light["position"], -1e6),
                vector(light["axis_u"], -1e6),
                vector(light["axis_v"], -1e6),
                vector(light["radiance"], 0)
            };

            if (!light["downward_offset"].is_null()) {
                const float offset = number(light["downward_offset"], 0, 1e6f);

                const auto normal =
                    bake_detail::unit(bake_detail::cross(emitter.axis_u, emitter.axis_v));

                emitter.position =
                    bake_detail::add(emitter.position, bake_detail::mul(normal, offset));
            }

            m_profile.area_lights.push_back(emitter);
            const float scale =
                light["upward_scale"].is_null() ? 0.f : number(light["upward_scale"], 0, 1);

            if (scale > 0) {
                for (auto& component : emitter.axis_v) {
                    component = -component;
                }

                for (auto& component : emitter.radiance) {
                    component *= scale;
                }

                upward.push_back(emitter);
            }
        }

        m_profile.area_lights.insert(m_profile.area_lights.end(), upward.begin(), upward.end());
    }

    // Reads the look region boxes of `value`.
    void read_look_regions(const json::Value& value) {
        // At most 12 look regions.
        if (!value.is_array() || value.items().size() > kProbeLookRegions) {
            fail("look_regions must be an array of at most 12 boxes");
        }

        m_profile.look_regions.clear();

        // Read each look region.
        for (const auto& box : value.items()) {
            m_profile.look_regions.push_back(read_look_region(box));
        }
    }

    // Returns the look region `box`; fails when its bounds are not six coordinates with extent.
    [[nodiscard]] ProbeLookRegion read_look_region(const json::Value& box) const {
        const auto& bounds = box["bounds"];

        // A region's bounds are six coordinates.
        if (bounds.items().size() != 6) {
            fail("look region bounds require six coordinates");
        }

        ProbeLookRegion region;

        // Read the box per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            region.minimum[axis] = number(bounds[axis], -1e6, 1e6);
            region.maximum[axis] = number(bounds[axis + 3], -1e6, 1e6);

            // A box must have extent on every axis.
            if (region.maximum[axis] <= region.minimum[axis]) {
                fail("look region bounds must have positive extent");
            }
        }

        region.feather = number(box["feather"], .01, 256);
        region.diffuse_gain = number(box["diffuse_gain"], 0, 2);

        return region;
    }

    // Reads the sky and sunlight gains and the terrain albedo.
    bool read_light(const std::string& key, const json::Value& value) {
        auto& bake = m_profile.activation.bake;

        // The sky, the sun and the terrain colour.
        if (key == "sky_intensity") {
            bake.sky_intensity = number(value, 0, 1e6);
        } else if (key == "sky_weight") {
            bake.sky_weight = number(value, 0, 1);
        } else if (key == "sunlight_scale") {
            bake.sunlight_scale = vector(value, 0);

            // Each sunlight scale is at most 4.
            for (const float v : bake.sunlight_scale) {
                // A scale over 4 is a bad profile.
                if (v > 4) {
                    fail("sunlight_scale must not exceed 4");
                }
            }
        } else if (key == "sunlight_direction") {
            bake.sunlight_direction = read_sunlight_direction(value);
        } else if (key == "terrain_vertex_albedo") {
            // The terrain switch is a boolean.
            if (value.type() != json::Value::Type::Bool) {
                fail("terrain_vertex_albedo requires a boolean");
            }

            bake.terrain_vertex_albedo = value.boolean();
        } else if (key == "terrain_vertex_albedo_strength") {
            bake.terrain_vertex_albedo_strength = number(value, 0, 1);
        } else {
            return false;
        }

        return true;
    }

    // Reads a sampling switch of the retired level profiles.
    void read_legacy_sampling(const std::string& key, const json::Value& value) {
        // The sampling switches are booleans.
        if (value.type() != json::Value::Type::Bool) {
            fail("adaptive sampling options require booleans");
        }

        // Store the switch by its name.
        if (key == "adaptive_split_visibility") {
            m_profile.legacy_sampling.split_visibility = value.boolean();
        } else {
            m_profile.legacy_sampling.sobol = value.boolean();
        }
    }

    // Reads the rays, their sampling, the bounces, the seed and the light set.
    bool read_rays(const std::string& key, const json::Value& value) {
        auto& bake = m_profile.activation.bake;

        // The ray count, the sampling switches and the solver's counts.
        if (key == "rays") {
            bake.rays_per_probe = integer(value, 16, 1048576);
            m_profile.explicit_ray_policy = true;

            // A ray count without an adaptive switch turns adaptive rays off.
            if (m_root["adaptive_rays"].is_null()) {
                bake.adaptive_rays = false;
            }
        } else if (key == "adaptive_rays") {
            // The adaptive switch is a boolean.
            if (value.type() != json::Value::Type::Bool) {
                fail("adaptive_rays requires a boolean");
            }

            bake.adaptive_rays = value.boolean();
            m_profile.explicit_ray_policy = true;
        } else if (key == "adaptive_split_visibility" || key == "adaptive_stratified_directions") {
            read_legacy_sampling(key, value);
        } else if (key == "nearby_mesh_lights") {
            // The mesh light switch is a boolean.
            if (value.type() != json::Value::Type::Bool) {
                fail("nearby_mesh_lights requires a boolean");
            }

            m_profile.legacy_nearby_lights = value.boolean();
        } else if (key == "bounces") {
            bake.bounces = integer(value, 0, 32);
        } else if (key == "seed") {
            bake.seed = integer(value, 0, UINT32_MAX);
        } else if (key == "light_set") {
            m_profile.activation.light_set = integer(value, 0, 255);
        } else {
            return false;
        }

        return true;
    }

    // Reads the playable area boxes of `value`.
    void read_playable_areas(const json::Value& value) {
        // At most 4096 playable areas.
        if (!value.is_array() || value.items().size() > 4096) {
            fail("playable_areas requires an array of at most 4096 boxes");
        }

        m_profile.playable_areas.clear();

        // Read each playable area.
        for (const auto& area : value.items()) {
            const PlayableArea box{vector(area["minimum"], -1e6f), vector(area["maximum"], -1e6f)};

            // Each axis's minimum must not exceed its maximum.
            for (unsigned axis = 0; axis < 3; ++axis) {
                // An inverted box is a bad profile.
                if (box.minimum[axis] > box.maximum[axis]) {
                    fail("playable area minimum exceeds maximum");
                }
            }

            m_profile.playable_areas.push_back(box);
        }
    }

    // Reads the environment, the probe spacings, the reflections and the playable space.
    bool read_spaces(const std::string& key, const json::Value& value) {
        // The spaces and the sections other readers check.
        if (key == "environment") {
            m_profile.activation.environment = vector(value, 0);
        } else if (key == "sparse_spacing") {
            m_profile.sparse_spacing = vector(value, 0.001f);
        } else if (key == "dense_spacing") {
            m_profile.dense_spacing = vector(value, 0.001f);
        } else if (key == "environment_probes") {
            m_profile.environment = read_environment_profile(value, m_profile.environment);
        } else if (key == "playable_space") {
            auto& bake = m_profile.activation.bake;

            bake.traversal = read_traversal_profile(value, bake.traversal);
        } else if (key == "playable_areas") {
            read_playable_areas(value);
        } else if (key == "water_sources") {
            // The offline source decoder owns the detailed table schema.
            if (!value.is_object()) {
                fail("water_sources requires an object");
            }
        } else if (key == "regions") {
            // Offline region planning shares the profile file and validates its own schema.
            if (!value.is_object()) {
                fail("regions requires an object");
            }
        } else {
            return false;
        }

        return true;
    }

    // Reads the map resolution and the probe solver's bias, exponent and relocation.
    bool read_solver(const std::string& key, const json::Value& value) {
        auto& bake = m_profile.activation.bake;

        // The resolution and the solver's settings.
        if (key == "resolution") {
            m_profile.map_resolution = integer(value, 2, 64);
        } else if (key == "ray_bias") {
            bake.ray_bias = number(value, 0.000001, 1e6);
        } else if (key == "distance_exponent") {
            bake.distance_exponent = number(value, 1, 256);
        } else if (key == "min_inside_fraction") {
            bake.min_inside_fraction = number(value, 0.500001, 1);
        } else if (key == "relocation_iterations") {
            bake.relocation_iterations = integer(value, 0, 32);
        } else if (key == "relocation_max_fraction") {
            bake.relocation_max_fraction = number(value, 0, 0.45);
        } else {
            return false;
        }

        return true;
    }

    const std::filesystem::path& m_path;  // The profile file, for errors.
    const json::Value& m_root;            // The whole parsed profile.
    LevelBakeProfile& m_profile;          // The profile read into.
};

void apply_profile(const std::filesystem::path& path, LevelBakeProfile& profile) {
    // A level without a profile keeps the defaults.
    if (!std::filesystem::exists(path)) {
        return;
    }

    json::Value root;
    std::string error;
    ProfileReader reader(path, root, profile);

    // A profile that does not parse is an error.
    if (!json::parse_file(path.string(), root, error)) {
        reader.fail(error);
    }

    // Only version 1 profiles are read.
    if (!root.is_object() || !root["version"].is_number() || root["version"].number() != 1) {
        reader.fail("expected profile object with version 1");
    }

    // Read each setting by its name.
    for (const auto& [key, value] : root.members()) {
        // The version was checked above.
        if (key == "version") {
            continue;
        }

        // A name no reader knows is a bad profile.
        if (!reader.read(key, value)) {
            reader.fail("unknown setting: " + key);
        }
    }
}
}  // namespace

LevelBakeProfile load_level_bake_profile(
    const std::filesystem::path& directory, const std::filesystem::path& overrides
) {
    // The game runs with FE_TOWARDZERO. Canonical profile values must match the
    // offline baker, including the float bits used by the settings fingerprint.
    struct Rounding {
        int previous = std::fegetround();

        Rounding() { std::fesetround(FE_TONEAREST); }

        ~Rounding() { std::fesetround(previous); }

        Rounding(const Rounding&) = delete;
        Rounding& operator=(const Rounding&) = delete;
    };

    const Rounding rounding;

    LevelBakeProfile profile;
    json::Value manifest;
    std::string error;

    const bool has_manifest =
        json::parse_file((directory / "manifest.json").string(), manifest, error);
    const bool has_placement_inputs =
        has_manifest && !manifest["collision"].is_null()
        && std::filesystem::is_regular_file(directory / "bake-inputs/gameplay.bin");

    profile.dobbo_building_transport_version = assets::dobbo_building_transport_version(
        manifest["game"].string(), static_cast<int>(manifest["level"].number(-1))
    );

    // Placement inputs turn reflections on without asking for full coverage.
    if (has_placement_inputs) {
        profile.environment.enabled = true;
        profile.environment.require_full_coverage = false;
    }

    apply_profile(directory / "probe-bake.json", profile);

    // Overrides apply their own profile over the level's.
    if (!overrides.empty()) {
        apply_profile(overrides / "probe-bake.json", profile);
    }

    // Scene GI also serves background exports that have no data for reflection placement.
    if (profile.strategy == BakeStrategy::Scene && !has_placement_inputs
        && !profile.environment.has_authored_placement()) {
        profile.environment.enabled = false;
    }

    return profile;
}

bool bake_identity_supported(std::string_view game, std::string_view version) {
    return (game == "rac1" && (version == "pal" || version == "ntsc"))
           || (game == "rac2" && (version == "ntsc" || version == "pal" || version == "ntsc2"))
           || (game == "rac3" && (version == "pal" || version == "ntsc"));
}

int highest_level(std::string_view game) {
    // Up Your Arsenal's levels go to 53.
    if (game == "rac3") {
        return 53;
    }

    // Going Commando's go to 30, the first game's to 18.
    return game == "rac2" ? 30 : 18;
}

bool bake_identity_supported(std::string_view game_version) {
    const auto dash = game_version.find('-');

    return dash != std::string_view::npos
           && bake_identity_supported(game_version.substr(0, dash), game_version.substr(dash + 1));
}

ProbeAssetLoader::ProbeAssetLoader(const scene::LevelData& level, const ProbeActivation& expected)
    : m_level(level.level),
      m_bake(expected.bake) {
    json::Value manifest;
    std::string error;

    // A manifest that does not parse is an error.
    if (!json::parse_file((level.dir / "manifest.json").string(), manifest, error)) {
        throw std::runtime_error(error);
    }

    m_version = manifest["game"].string() + "-" + manifest["version"].string();

    // The game version must be one the baker supports, with a level number.
    if (!bake_identity_supported(m_version) || m_level < 0) {
        throw std::runtime_error("probe game version or level does not match loaded scene");
    }

    m_scene_hash = probe_activation_hash(level, expected.light_set, expected.environment);
}

ProbeVolume ProbeAssetLoader::read(
    const std::filesystem::path& path, bool expand_linear_maps
) const {
    std::ifstream input(path, std::ios::binary | std::ios::ate);

    // A missing asset is an error.
    if (!input) {
        throw std::runtime_error("cannot open probe asset");
    }

    const auto size = input.tellg();

    // Assets are capped at 512 MiB.
    if (size <= 0 || size > 512ll * 1024 * 1024) {
        throw std::runtime_error("unsupported probe asset size");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));

    input.seekg(0);

    // A short read is an error.
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size)) {
        throw std::runtime_error("cannot read probe asset");
    }

    auto volume = expand_linear_maps ? decode_probes(bytes) : decode_gpu_probes(std::move(bytes));

    validate_scene(volume);

    return volume;
}

void ProbeAssetLoader::validate_scene(const ProbeVolume& volume) const {
    // The asset must be for this game version and level.
    if (volume.grid.game_version != m_version
        || volume.grid.level != static_cast<std::uint32_t>(m_level)) {
        throw std::runtime_error("probe game version or level does not match loaded scene");
    }

    // The asset must be baked from this scene.
    if (volume.grid.scene_hash != m_scene_hash) {
        throw std::runtime_error(
            "stale probe scene or different lighting inputs; rebake this level"
        );
    }
}

void ProbeAssetLoader::validate_settings(const ProbeVolume& volume) const {
    const auto* legacy = m_legacy_sampling ? &*m_legacy_sampling : nullptr;

    // The asset must be baked with these settings.
    if (volume.grid.settings_hash != probe_bake_settings_hash(volume.grid, m_bake, legacy)) {
        throw std::runtime_error(
            "probe bake settings differ; check OPENRAC_PROBE_RAYS and rebake if needed"
        );
    }
}

ProbeVolume ProbeAssetLoader::load(
    const std::filesystem::path& path, bool expand_linear_maps
) const {
    auto volume = read(path, expand_linear_maps);

    validate_settings(volume);
    return volume;
}

ProbeVolume ProbeAssetLoader::load(std::vector<std::uint8_t> bytes) const {
    auto volume = decode_gpu_probes(std::move(bytes));

    validate_scene(volume);
    validate_settings(volume);
    return volume;
}

ProbeVolume ProbeAssetLoader::load_with_previous_defaults(
    const std::filesystem::path& path, const LevelBakeProfile& profile, bool expand_linear_maps
) {
    auto volume = read(path, expand_linear_maps);

    // An asset baked with the current defaults is used as it is.
    if (volume.grid.settings_hash == probe_bake_settings_hash(volume.grid, m_bake)) {
        return volume;
    }

    auto previous = m_bake;
    auto legacy = profile.legacy_sampling;

    const auto accept = [&] {
        // An asset baked with an older default is taken with those settings.
        if (volume.grid.settings_hash == probe_bake_settings_hash(volume.grid, previous, &legacy)) {
            m_bake = previous;
            m_legacy_sampling = legacy;
            return true;
        }

        return false;
    };
    legacy.nearby_lights = profile.legacy_nearby_lights.value_or(previous.adaptive_rays);

    // Try the older defaults with the profile's nearby-light choice.
    if (accept()) {
        return volume;
    }

    // Without a nearby-light choice, try without nearby lights.
    if (!profile.legacy_nearby_lights) {
        legacy.nearby_lights = false;

        // Those settings match.
        if (accept()) {
            return volume;
        }
    }

    // Without an explicit ray policy, try without adaptive rays.
    if (!profile.explicit_ray_policy) {
        previous.adaptive_rays = false;

        // Those settings match.
        if (accept()) {
            return volume;
        }
    }

    validate_settings(volume);

    return volume;
}

ProbeVolume load_level_probes(
    const std::filesystem::path& path,
    const scene::LevelData& level,
    const ProbeActivation& expected,
    bool expand_linear_maps
) {
    return ProbeAssetLoader(level, expected).load(path, expand_linear_maps);
}
}  // namespace openrac::lighting
