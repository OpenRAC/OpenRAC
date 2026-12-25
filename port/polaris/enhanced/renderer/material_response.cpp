// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// material_runtime.h's typed conversion, shared by runtime and material fixtures.

#include "polaris/enhanced/renderer/material_runtime.h"

namespace openrac::enhanced {
namespace {
// Uses the schema's canonical FP32 conversion rather than inheriting game rounding modes.
float number(const materials::Properties& properties, std::string_view key, float fallback) {
    return materials::number_value(properties, key, fallback);
}

// Compiles verified fur appearance; the coverage asset and original alpha remain separate.
FurMaterialSettings fur_response(const materials::Properties& properties) {
    FurMaterialSettings result;

    result.enabled = materials::bool_value(properties, "fur.enabled", result.enabled);
    result.lighting_enabled =
        materials::bool_value(properties, "fur.lighting_enabled", result.lighting_enabled);
    result.strength = number(properties, "fur.strength", result.strength);
    result.contrast = number(properties, "fur.contrast", result.contrast);
    result.fade_distance = number(properties, "fur.fade_distance", result.fade_distance);
    result.highlight = number(properties, "fur.highlight", result.highlight);
    result.softness = number(properties, "fur.softness", result.softness);
    result.directionality = number(properties, "fur.directionality", result.directionality);
    result.scattering = number(properties, "fur.scattering", result.scattering);
    result.environment_strength =
        number(properties, "fur.environment_strength", result.environment_strength);

    return result;
}

// Selects the established family defaults before applying sparse optical properties.
ReflectionMaterialSettings reflection_response(
    const scene::MaterialSource& source, const materials::Properties& properties
) {
    ReflectionMaterialSettings result;

    // Legacy assets retain their established family until their authored catalog is exported.
    result = reflection_material_for(source.identity.material_name, source.identity.class_id);
    const auto family = materials::text_value(properties, "shading");

    // Water and glass take their own reflection defaults.
    if (family == "water" || source.identity.material_name == "@water") {
        result = default_reflection_material(ReflectionSurface::Water);
    } else if (family == "glass" || materials::text_value(properties, "type") == "glass-lit") {
        result = default_reflection_material(ReflectionSurface::Glass);
    } else if (family == "stylised") {
        result = default_reflection_material(ReflectionSurface::Stylised);
    } else if (family == "chrome") {
        result = default_reflection_material(ReflectionSurface::Chrome);
    } else if (family == "foliage") {
        result.roughness = .65f;
        result.reflectivity = .04f;
    } else if (!source.identity.metal) {
        result.roughness = .5f;
        result.reflectivity = .04f;
    }

    auto& reflection = result;

    reflection.roughness = number(properties, "surface.roughness", reflection.roughness);
    reflection.reflectivity = number(properties, "surface.reflectivity", reflection.reflectivity);
    reflection.strength = number(properties, "reflection.strength", reflection.strength);
    reflection.opacity = number(properties, "reflection.opacity", reflection.opacity);
    reflection.tint = materials::colour_value(properties, "reflection.tint", reflection.tint);

    return result;
}

// Reads the thin glass fields of `properties` into `glass`, keeping those it leaves out.
void read_glass(const materials::Properties& properties, ThinGlassSettings& glass) {
    glass.transmission = number(properties, "glass.transmission", glass.transmission);
    glass.tint = materials::colour_value(properties, "glass.tint", glass.tint);
    glass.texture_colour = number(properties, "glass.texture_colour", glass.texture_colour);
    glass.texture_alpha =
        materials::bool_value(properties, "glass.texture_alpha", glass.texture_alpha);
}

// Reads the wetness fields of `properties` into `wetness`, keeping those it leaves out.
void read_wetness(const materials::Properties& properties, WetnessMaterialSettings& wetness) {
    wetness.diffuse_scale = number(properties, "wetness.diffuse_scale", wetness.diffuse_scale);
    wetness.specular_strength =
        number(properties, "wetness.specular_strength", wetness.specular_strength);
    wetness.dry_roughness = number(properties, "wetness.dry_roughness", wetness.dry_roughness);
    wetness.wet_roughness = number(properties, "wetness.wet_roughness", wetness.wet_roughness);
    wetness.reflectivity = number(properties, "wetness.reflectivity", wetness.reflectivity);
}

// Returns the packed foliage response of `properties`.
std::array<std::uint32_t, 2> foliage_response(const materials::Properties& properties) {
    FoliageMaterial foliage;

    foliage.transmission = number(properties, "foliage.transmission", foliage.transmission);
    foliage.thickness = number(properties, "foliage.thickness", foliage.thickness);
    foliage.normal_bend = number(properties, "foliage.normal_bend", foliage.normal_bend);
    foliage.roughness = number(properties, "surface.roughness", foliage.roughness);

    return pack_foliage_material(foliage);
}

// Returns the fallback channels `properties` overrides: 1 for diffuse, 2 for emission.
int overridden_channels(const materials::Properties& properties) {
    int channels = 0;
    constexpr int kDiffuse = 1;
    constexpr int kEmission = 2;

    // A diffuse scale marks the diffuse channel as overridden.
    if (properties.contains("surface.diffuse_scale")) {
        channels |= kDiffuse;
    }

    // Any emission field marks the emission channel as overridden.
    if (properties.contains("emission.runtime_intensity") || properties.contains("emission.texture")
        || properties.contains("emission.contrast") || properties.contains("emission.vertex_colour")
        || properties.contains("emission.use_base_texture")) {
        channels |= kEmission;
    }

    return channels;
}

// Returns true when `properties` has a field starting with `prefix`.
bool has_prefix(const materials::Properties& properties, std::string_view prefix) {
    const auto field = properties.lower_bound(prefix);

    return field != properties.end() && field->first.starts_with(prefix);
}
}  // namespace

MaterialResponse material_response(
    const scene::MaterialSource& source, const materials::Properties& properties
) {
    MaterialResponse result;
    const auto type = materials::text_value(properties, "type");

    result.original = type == "original";
    result.glass_surface = type == "glass-lit";
    result.wet_fur = type == "lit-wet-fur";
    result.typed = !type.empty();

    // An original material keeps the retail look in every channel.
    if (result.original) {
        result.fallback_channels = 4;
        result.family_override = true;
        result.fur_override = true;
        result.fur.enabled = false;
        result.fur.lighting_enabled = false;
        return result;
    }

    result.family_override = properties.contains("shading");
    result.fallback_channels |= overridden_channels(properties);

    result.sky_tint = materials::colour_value(properties, "surface.tint", result.sky_tint);
    result.reflection = reflection_response(source, properties);
    read_glass(properties, result.glass);
    result.metallic = number(properties, "surface.metallic", -1.f);
    const bool optical_override = result.metallic >= 0.f || properties.contains("surface.roughness")
                                  || properties.contains("surface.reflectivity")
                                  || has_prefix(properties, "reflection.");
    result.reflection_override = result.family_override || optical_override;
    const auto family = materials::text_value(properties, "shading");

    result.dielectric_specular = !source.identity.metal && optical_override
                                 && (family.empty() || family == "standard" || family == "foliage");
    result.fur = fur_response(properties);
    result.fur_override = has_prefix(properties, "fur.");

    // A typed material decides the fur itself; only fur types keep it on.
    if (!type.empty()) {
        result.fur_override = true;
        result.fur.enabled &= type == "lit-fur" || type == "lit-wet-fur";
        result.fur.lighting_enabled &= result.fur.enabled;
    }

    result.wetness_override = has_prefix(properties, "wetness.");
    read_wetness(properties, result.wetness);

    // Explicit family selection never changes original coverage or reflective packet eligibility.
    if (materials::text_value(properties, "shading") == "foliage" && !source.identity.metal) {
        result.reflection.reflectivity = number(properties, "surface.reflectivity", .04f);
        result.foliage = foliage_response(properties);
    }

    return result;
}
}  // namespace openrac::enhanced
