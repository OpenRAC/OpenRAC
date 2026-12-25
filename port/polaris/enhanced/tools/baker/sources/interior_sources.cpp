// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Interior source sidecar validation, authored mood references and diagnostic serialization.

#include "polaris/enhanced/tools/baker/sources/interior_sources.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <sstream>
#include <stdexcept>

#include "common/json.h"
#include "polaris/enhanced/lighting/interior_lights.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/features/scene/level.h"

namespace openrac::lighting {
namespace {
// RGB dimensions and light-bank layout follow export_probe_scene (seen in game code).
constexpr unsigned kChannels = 3;
constexpr unsigned kLightSetFloats = 16;
constexpr unsigned kLightCount = 2;
constexpr unsigned kLightStride = 8;
constexpr float kAmbientScale = 128;
constexpr float kDirectionalWeight = .5f;

// Reads an explicitly typed finite scalar rather than accepting JSON's wrong-type fallback.
float scalar(const json::Value& value) {
    // A value must be a finite number.
    if (!value.is_number() || !std::isfinite(value.number())) {
        throw std::runtime_error("interior source requires finite numeric values");
    }

    return static_cast<float>(value.number());
}

// Reads bounded integer indices before narrowing an untrusted JSON number.
unsigned index(const json::Value& value, unsigned limit) {
    const float number = scalar(value);

    // A whole number from 0 to the limit.
    if (number < 0 || number > static_cast<float>(limit) || std::floor(number) != number) {
        throw std::runtime_error("invalid interior source index");
    }

    return static_cast<unsigned>(number);
}

// Reads a three-component world position or encoded ambient colour.
Float3 vector(const json::Value& value) {
    // A vector has three components.
    if (!value.is_array() || value.items().size() != kChannels) {
        throw std::runtime_error("interior source requires three components");
    }

    return {scalar(value[0]), scalar(value[1]), scalar(value[2])};
}

// Common authoring controls for both level defaults and individual seed overrides.
bool read_ceiling_setting(
    CeilingLightSettings& settings, const std::string& name, const json::Value& value
) {
    if (name == "colour") {
        if (value.is_null()) {
            settings.colour.reset();
        } else {
            const auto rgb = vector(value);

            if (std::ranges::any_of(rgb, [](float c) { return c < 0 || c > 1; })) {
                throw std::runtime_error("ceiling colour must be linear RGB from 0 to 1");
            }

            settings.colour = rgb;
        }
    } else if (name == "intensity") {
        settings.intensity = scalar(value);
    } else if (name == "upward_scale") {
        settings.upward_scale = scalar(value);
    } else if (name == "downward_scale") {
        settings.downward_scale = scalar(value);
    } else if (name == "downward_offset") {
        settings.downward_offset = scalar(value);
    } else if (name == "min_clearance") {
        settings.min_clearance = scalar(value);
    } else if (name == "ceiling_limit") {
        settings.ceiling_limit = scalar(value);
    } else if (name == "ceiling_strength") {
        settings.ceiling_strength = scalar(value);
    } else if (name == "half_extent") {
        settings.half_extent = scalar(value);
    } else if (name == "separation") {
        settings.separation = scalar(value);
    } else if (name == "max_height") {
        settings.max_height = scalar(value);
    } else {
        return false;
    }

    return true;
}

// Converts an encoded artistic lighting reference to linear RGB; this is not a pixel calibration.
float linear_reference(float encoded) {
    constexpr float kLinearThreshold = .04045f;
    constexpr float kLinearDivisor = 12.92f;
    constexpr float kOffset = .055f;
    constexpr float kScale = 1.055f;
    constexpr float kExponent = 2.4f;

    encoded = std::clamp(encoded, 0.f, 1.f);
    return encoded <= kLinearThreshold ? encoded / kLinearDivisor
                                       : std::pow((encoded + kOffset) / kScale, kExponent);
}

// Combines the authored ambient and directional colours into a loose mood reference.
InteriorLightSeed read_seed(
    const json::Value& row, const scene::LevelData& level, const InteriorLightSettings& defaults
) {
    InteriorLightSeed seed;

    seed.position = vector(row["position"]);

    // The up vector is optional.
    if (!row["up"].is_null()) {
        seed.up = vector(row["up"]);
    }

    if (!row["ceiling"].is_null()) {
        seed.ceiling = read_ceiling_light_settings(row["ceiling"], defaults);
    }

    if (!row["authored_anchor"].is_null()
        && row["authored_anchor"].type() != json::Value::Type::Bool) {
        throw std::runtime_error("authored_anchor must be a boolean");
    }

    seed.authored_anchor = row["authored_anchor"].boolean();

    seed.region = index(row["region"], 100'000);
    const unsigned light_set = index(row["light_set"], kInteriorLightSetCount - 1);
    const auto ambient = vector(row["ambient"]);
    const unsigned bank = light_set * kLightSetFloats;

    // Each reference retains RGB rather than reducing the original lighting to luminance.
    for (unsigned channel = 0; channel < kChannels; ++channel) {
        // Ambient is from 0 to 255.
        if (ambient[channel] < 0 || ambient[channel] > 255) {
            throw std::runtime_error("invalid interior ambient reference");
        }

        float encoded = ambient[channel] / kAmbientScale;

        // Add the weighted light set's colours.
        for (unsigned light = 0; light < kLightCount; ++light) {
            encoded +=
                kDirectionalWeight * level.light_sets.at(bank + light * kLightStride + channel);
        }

        seed.colour[channel] = linear_reference(encoded);
    }

    return seed;
}

}  // namespace

// Resolves only named artistic controls; source limits are validated by the lighting module.
InteriorLightSettings read_interior_light_settings(const json::Value& values) {
    // Settings must be an object.
    if (!values.is_object()) {
        throw std::runtime_error("interior source settings must be an object");
    }

    InteriorLightSettings settings;

    // An explicit table keeps misspelled controls from silently retaining their defaults.
    for (const auto& [name, value] : values.members()) {
        // Store the setting by its name.
        if (name == "emitter_boost") {
            settings.emitter_boost = scalar(value);
        } else if (name == "emission_limit") {
            settings.emission_limit = scalar(value);
        } else if (name == "point_limit") {
            settings.point_limit = scalar(value);
        } else if (name == "max_lights") {
            settings.max_lights = index(value, kMaximumInteriorLightsPerLevel);
        } else if (name == "max_per_region") {
            settings.max_per_region = index(value, kMaximumInteriorLightsPerRegion);
        } else if (!read_ceiling_setting(settings, name, value)) {
            throw std::runtime_error("unknown interior source setting: " + name);
        }
    }

    validate_ceiling_light_settings(settings);

    return settings;
}

CeilingLightSettings read_ceiling_light_settings(
    const json::Value& values, CeilingLightSettings defaults
) {
    if (!values.is_object()) {
        throw std::runtime_error("ceiling settings must be an object");
    }

    for (const auto& [name, value] : values.members()) {
        if (!read_ceiling_setting(defaults, name, value)) {
            throw std::runtime_error("unknown ceiling light setting: " + name);
        }
    }

    validate_ceiling_light_settings(defaults);

    return defaults;
}

namespace {

void write_vector(std::ostream& output, const Float3& vector) {
    output << '[' << vector[0] << ',' << vector[1] << ',' << vector[2] << ']';
}

void write_source(std::ostream& output, const BakeAreaEmitter& light) {
    output << R"({"position":)";
    write_vector(output, light.position);
    output << R"(,"radiance":)";
    write_vector(output, light.radiance);
    output << R"(,"axis_u":)";
    write_vector(output, light.axis_u);
    output << R"(,"axis_v":)";
    write_vector(output, light.axis_v);
}

// Preserves fitted-light metrics and includes the full set of baked emitters when it differs.
std::string describe(const InteriorLightReport& report, std::span<const BakeAreaEmitter> emitters) {
    std::ostringstream output;

    output.precision(9);
    output << "{\"version\":1,\"boosted_surfaces\":" << report.boosted_surfaces
           << ",\"boosted_points\":" << report.boosted_points << ",\"capped\":" << report.capped
           << ",\"rejected\":" << report.rejected << ",\"budget_skipped\":" << report.budget_skipped
           << ",\"lights\":[";

    // Placement order matches these sources to their receivers and irradiance targets.
    for (std::size_t n = 0; n < report.lights.size(); ++n) {
        // Separate the records.
        if (n != 0) {
            output << ',';
        }

        write_source(output, report.lights[n]);
        output << R"(,"receiver":)";
        write_vector(output, report.receivers[n]);
        output << R"(,"target":)";
        write_vector(output, report.targets[n]);
        output << R"(,"existing":)";
        write_vector(output, report.existing[n]);

        if (report.ceiling[n].upward_scale > 0) {
            output << R"(,"upward_scale":)" << report.ceiling[n].upward_scale;
        }

        if (report.ceiling[n].downward_scale != 1) {
            output << R"(,"downward_scale":)" << report.ceiling[n].downward_scale;
        }

        output << '}';
    }

    output << ']';

    if (report.clearance_rejected != 0) {
        output << R"(,"clearance_rejected":)" << report.clearance_rejected;
    }

    if (emitters.size() != report.lights.size()) {
        output << R"(,"emitters":[)";

        for (std::size_t n = 0; n < emitters.size(); ++n) {
            if (n != 0) {
                output << ',';
            }

            write_source(output, emitters[n]);

            if (std::ranges::find(report.authored_clearance_warnings, emitters[n].position)
                != report.authored_clearance_warnings.end()) {
                output << R"(,"clearance_warning":true)";
            }

            output << '}';
        }

        output << ']';
    }

    output << "}\n";

    return output.str();
}

std::string describe_authored(const BakeScene& scene) {
    if (scene.area_emitters.empty()) {
        return {};
    }

    InteriorLightReport report;

    report.authored_clearance_warnings =
        authored_ceiling_clearance_warnings(scene, kDefaultCeilingLightClearance);

    return describe(report, scene.area_emitters);
}
}  // namespace

Result<std::string> apply_interior_sources(
    const scene::LevelData& level,
    BakeScene& scene,
    bake_detail::EmissionAverageCache* emission_cache,
    BakeThreadPool* pool,
    const std::filesystem::path& prepared
) {
    // Optional experiment inputs leave all ordinary levels on the existing bake path.
    try {
        const auto generated = prepared / "probe-interiors.json";
        const bool use_prepared = !prepared.empty() && std::filesystem::is_regular_file(generated);
        const auto path = use_prepared ? generated : level.dir / "probe-interiors.json";

        if (!std::filesystem::exists(path)) {
            return describe_authored(scene);
        }

        json::Value data;
        std::string error;

        // A sidecar that does not parse is an error.
        if (!json::parse_file(path.string(), data, error)) {
            return unexpected(Error{error});
        }

        // A generated sidecar is ignored when a prepared one exists but is not used.
        if (!prepared.empty() && !use_prepared
            && data["generator"].string() == "openrac-interiors-v1") {
            return describe_authored(scene);
        }

        // Version 1, this level, at most 100000 samples, and whole light sets.
        if (data["version"].number() != 1 || data["level"].number(-1) != level.level
            || !data["samples"].is_array() || data["samples"].items().size() > 100'000
            || level.light_sets.size() != std::size_t{kInteriorLightSetCount} * kLightSetFloats) {
            return unexpected(Error{"invalid interior source sidecar"});
        }

        const auto defaults = read_interior_light_settings(data["settings"]);
        const auto first = scene.area_emitters.size();
        std::vector<InteriorLightSeed> seeds;

        // Read each seed.
        for (const auto& sample : data["samples"].items()) {
            seeds.push_back(read_seed(sample, level, defaults));
        }

        auto report = prepare_interior_lighting(scene, seeds, defaults, emission_cache, pool);

        // A failed preparation is an error.
        if (!report) {
            return unexpected(report.error());
        }

        const auto profile = load_level_bake_profile(level.dir, level.overrides);

        // Scale both hemispheres of a generated source identically.
        for (std::size_t i = first; i < scene.area_emitters.size(); ++i) {
            auto& light = scene.area_emitters[i];
            float scale = 1;

            for (const auto& region : profile.ceiling_light_regions) {
                bool inside = true;

                for (unsigned axis = 0; axis < 3; ++axis) {
                    inside = inside && light.position[axis] >= region.minimum[axis]
                             && light.position[axis] <= region.maximum[axis];
                }

                if (inside) {
                    scale = region.scale;
                }
            }

            for (auto& channel : light.radiance) {
                channel *= scale;
            }

            const auto index = i - first;

            if (index < report->lights.size()) {
                report->lights[index].radiance = light.radiance;
            }
        }

        return describe(*report, scene.area_emitters);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}
}  // namespace openrac::lighting
