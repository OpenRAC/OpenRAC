// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The material keys each Material Studio preset writes (game/common/debug/material_presets.h,
// preset_properties). Characterisation tests: they pin what the code does today, before the
// conventions pass splits the function, so the split is seen to keep every key and value. The
// expected values come from the preset's own fields and the renderers' default settings.

#include <array>
#include <string>
#include <variant>

#include "check.h"
#include "game/common/debug/material_presets.h"

namespace {

using namespace openrac::frontend::debug_overlay;
using openrac::materials::Properties;
// A colour key's value: red, green and blue.
using Colour = std::array<double, 3>;

// Returns true when `properties` holds `key` with the number `value`.
bool has_number(const Properties& properties, const std::string& key, double value) {
    const auto it = properties.find(key);

    return it != properties.end() && std::holds_alternative<double>(it->second)
           && std::get<double>(it->second) == value;
}

// Returns true when `properties` holds `key` with the text `value`.
bool has_text(const Properties& properties, const std::string& key, const std::string& value) {
    const auto it = properties.find(key);

    return it != properties.end() && std::holds_alternative<std::string>(it->second)
           && std::get<std::string>(it->second) == value;
}

// Returns true when `properties` holds `key` with the colour `value`.
bool has_colour(const Properties& properties, const std::string& key, const Colour& value) {
    const auto it = properties.find(key);

    return it != properties.end() && std::holds_alternative<Colour>(it->second)
           && std::get<Colour>(it->second) == value;
}

// Returns true when `properties` holds `key` with the flag `value`.
bool has_flag(const Properties& properties, const std::string& key, bool value) {
    const auto it = properties.find(key);

    return it != properties.end() && std::holds_alternative<bool>(it->second)
           && std::get<bool>(it->second) == value;
}

// An opaque finish is plain lit, standard shading, with no metal left over.
void test_an_opaque_preset_is_a_lit_dielectric() {
    const MaterialPreset preset{PresetSurface::Opaque, "a", "b", 0.4, 0.045};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 7);
    CHECK(has_text(p, "type", "lit"));
    CHECK(has_text(p, "shading", "standard"));
    CHECK(has_number(p, "surface.roughness", 0.4));
    CHECK(has_number(p, "surface.reflectivity", 0.045));
    CHECK(has_number(p, "surface.metallic", 0.0));
    CHECK(has_number(p, "reflection.strength", 1.0));
    CHECK(has_colour(p, "reflection.tint", Colour{1, 1, 1}));
}

// A metal's brightest channel becomes its reflectivity, and the colour over it the tint.
void test_a_metal_preset_splits_its_colour_into_f0_and_tint() {
    const MaterialPreset preset{PresetSurface::Metal, "a", "b", 0.3, 0, {0.5, 1.0, 0.25}};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 7);
    CHECK(has_text(p, "type", "lit"));
    CHECK(has_text(p, "shading", "standard"));
    CHECK(has_number(p, "surface.metallic", 1.0));
    CHECK(has_number(p, "surface.reflectivity", 1.0));
    CHECK(has_colour(p, "reflection.tint", Colour{0.5 / 1.0, 1.0 / 1.0, 0.25 / 1.0}));

    // A darker metal: the brightest channel is 0.8, so the tint is each channel over 0.8.
    const MaterialPreset dark{PresetSurface::Metal, "a", "b", 0.5, 0, {0.4, 0.8, 0.2}};
    const Properties q = preset_properties(dark);

    CHECK(has_number(q, "surface.reflectivity", 0.8));
    CHECK(has_colour(q, "reflection.tint", Colour{0.4 / 0.8, 0.8 / 0.8, 0.2 / 0.8}));
}

// Glass is its own type, reflects fully and carries its transmission and tint.
void test_a_glass_preset_carries_its_transmission_and_tint() {
    const MaterialPreset preset{PresetSurface::Glass, "a", "b", 0.1, 0.04, {0.2, 0.3, 0.4}, 0.9};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 9);
    CHECK(has_text(p, "type", "glass-lit"));
    CHECK(has_text(p, "shading", "standard"));
    CHECK(has_number(p, "reflection.opacity", 1.0));
    CHECK(has_number(p, "glass.transmission", 0.9));
    CHECK(has_colour(p, "glass.tint", Colour{0.2, 0.3, 0.4}));
    CHECK(has_number(p, "surface.roughness", 0.1));
}

// Water sets only its shading over the plain lit keys.
void test_a_water_preset_sets_only_its_shading() {
    const MaterialPreset preset{PresetSurface::Water, "a", "b", 0.1, 0.02};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 6);
    CHECK(has_text(p, "type", "lit"));
    CHECK(has_text(p, "shading", "water"));
    CHECK(has_number(p, "surface.reflectivity", 0.02));
}

// Foliage is its own type, lets light through, and has the fixed leaf thickness and bend.
void test_a_foliage_preset_has_the_fixed_leaf_values() {
    const MaterialPreset preset{PresetSurface::Foliage, "a", "b", 0.47, 0.04, {1, 1, 1}, 0.45};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 10);
    CHECK(has_text(p, "type", "foliage"));
    CHECK(has_text(p, "shading", "foliage"));
    CHECK(has_number(p, "surface.metallic", 0.0));
    CHECK(has_number(p, "foliage.transmission", 0.45));
    CHECK(has_number(p, "foliage.thickness", 0.7));
    CHECK(has_number(p, "foliage.normal_bend", 0.2));
}

// The ocean writes only its own four keys, not the plain lit ones.
void test_an_ocean_preset_writes_only_the_ocean_keys() {
    const MaterialPreset preset{PresetSurface::Ocean, "a", "b", 0.16, 0.02};
    const Properties p = preset_properties(preset);

    CHECK(p.size() == 4);
    CHECK(has_text(p, "type", "lit"));
    CHECK(has_text(p, "shading", "water"));
    CHECK(has_number(p, "ocean.roughness", 0.16));
    CHECK(has_number(p, "ocean.reflectivity", 0.02));
}

// Dry fur is the fur renderer's default settings, as doubles of its floats.
void test_a_dry_fur_preset_takes_the_fur_defaults() {
    const MaterialPreset preset{PresetSurface::DryFur, "a", "b"};
    const Properties p = preset_properties(preset);
    const openrac::enhanced::FurMaterialSettings fur;

    CHECK(p.size() == 11);
    CHECK(has_text(p, "type", "lit-fur"));
    CHECK(has_flag(p, "fur.enabled", fur.enabled));
    CHECK(has_number(p, "fur.strength", double(fur.strength)));
    CHECK(has_number(p, "fur.contrast", double(fur.contrast)));
    CHECK(has_number(p, "fur.fade_distance", double(fur.fade_distance)));
    CHECK(has_flag(p, "fur.lighting_enabled", fur.lighting_enabled));
    CHECK(has_number(p, "fur.highlight", double(fur.highlight)));
    CHECK(has_number(p, "fur.softness", double(fur.softness)));
    CHECK(has_number(p, "fur.directionality", double(fur.directionality)));
    CHECK(has_number(p, "fur.scattering", double(fur.scattering)));
    CHECK(has_number(p, "fur.environment_strength", double(fur.environment_strength)));
}

// Wet fur is the wetness renderer's default settings, as doubles of its floats.
void test_a_wet_fur_preset_takes_the_wetness_defaults() {
    const MaterialPreset preset{PresetSurface::WetFur, "a", "b"};
    const Properties p = preset_properties(preset);
    const openrac::enhanced::WetnessMaterialSettings wet;

    CHECK(p.size() == 6);
    CHECK(has_text(p, "type", "lit-wet-fur"));
    CHECK(has_number(p, "wetness.diffuse_scale", double(wet.diffuse_scale)));
    CHECK(has_number(p, "wetness.specular_strength", double(wet.specular_strength)));
    CHECK(has_number(p, "wetness.dry_roughness", double(wet.dry_roughness)));
    CHECK(has_number(p, "wetness.wet_roughness", double(wet.wet_roughness)));
    CHECK(has_number(p, "wetness.reflectivity", double(wet.reflectivity)));
}

// Every preset of the library gives a type, so none falls through with an empty set.
void test_every_library_preset_names_a_type() {
    // Each preset of the library is turned into keys on its own.
    for (const MaterialPreset& preset : kMaterialPresets) {
        const Properties p = preset_properties(preset);

        CHECK(p.contains("type"));
    }
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    test_an_opaque_preset_is_a_lit_dielectric();
    test_a_metal_preset_splits_its_colour_into_f0_and_tint();
    test_a_glass_preset_carries_its_transmission_and_tint();
    test_a_water_preset_sets_only_its_shading();
    test_a_foliage_preset_has_the_fixed_leaf_values();
    test_an_ocean_preset_writes_only_the_ocean_keys();
    test_a_dry_fur_preset_takes_the_fur_defaults();
    test_a_wet_fur_preset_takes_the_wetness_defaults();
    test_every_library_preset_names_a_type();

    return openrac::test::result();
}
