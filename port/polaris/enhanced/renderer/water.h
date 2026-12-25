// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The enhanced water: the ocean's optical settings, the debug settings, and the factory for the
// water material.

#pragma once
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "polaris/enhanced/renderer/water_graph.h"
#include "polaris/features/effects/effects.h"

namespace openrac::scene {
class LevelScene;
}

namespace openrac::enhanced {
// Optical settings for the current level's FFT ocean.
struct OceanMaterial {
    std::array<float, 3> colour{.025f, .19f, .30f};     // Linear RGB body colour.
    std::array<float, 3> absorption{.85f, .24f, .12f};  // RGB attenuation per world unit.
    float roughness = .22f;                             // Base width of specular highlights.
    float reflectivity = .02037f;                       // Fresnel reflectance at normal incidence.
    float reflection_strength = 1;                      // Scale on reflected light.
};

// Read the current level's material, including live edits.
OceanMaterial ocean_material();
// Apply a live edit for the loaded level.
void set_ocean_material(OceanMaterial material);
// Updates authored defaults, retaining live edits to fields whose defaults did not change.
void set_ocean_optics_defaults(std::optional<float> roughness, std::optional<float> reflectivity);
// Restore only the fields explicitly applied in the material inspector.
void reset_ocean_optics(bool roughness, bool reflectivity);
// Restore the loaded level profile with any authored material overrides.
void reset_ocean_material();

// Session-only controls, copied safely between the debug UI and render worker.
struct WaterDebugSettings {
    bool paused = false;                    // True to stop the simulation.
    bool coastal_correction = true;         // Compare the same ocean mode with or without the bake.
    float current_scale = 1;                // Scale on the authored currents.
    float friction = .12f;                  // Damping of the flow.
    float outlet_damping = 12;              // Damping at the outlets.
    float interaction_strength = 1.4f;      // Wake strength of the hero.
    float interaction_radius = .54772256f;  // Wake radius of the hero.
    float projectile_strength = 1;          // Multipliers preserve each weapon's base response.
    float projectile_radius = 1;            // Multiplier on each weapon's wake radius.
    float explosion_strength = 1;           // Multiplier on each explosion's strength.
    float explosion_radius = 1;             // Multiplier on each explosion's radius.
    float displacement_limit = .25f;        // Largest wave height.
    float fine_normal_strength = 1;         // Strength of the fine normals.
    float ocean_chop = 1.80f;               // Ocean horizontal displacement.
    float ocean_ripples = 2.68f;            // Ocean small-wave strength.
    float ocean_wind_offset = 0;            // Turn of the ocean wind, in degrees.
    float ocean_near_scale = 1;             // Scale on the detailed ocean radius.
    float ocean_horizon_scale = 1;          // Scale on the ocean draw distance.
    // Lit (0), simulation (1-4), lighting (5-11), reference reflections (12),
    // foam (13-15), shoreline (16-17).
    int view = 0;
};

// Returns the session's water debug settings.
WaterDebugSettings water_debug_settings();
// Replaces the session's water debug settings.
void set_water_debug_settings(WaterDebugSettings settings);
// Asks every water to restart its simulation.
void reset_water_simulation();

// True only after a valid water material has initialized its GPU resources.
bool water_available();
// Returns true when the ocean is drawn in place of the horizon.
bool ocean_replaces_horizon();

// Render-thread-only binding of GPU water surfaces for wetness contact tests.
bool bind_water_contact(const renderer::Shader& shader, std::vector<WaterBufferUse>& reads);

// Render-thread attachment bindings use reserved texture units 18-20.
void prepare_water_deformation(const renderer::FrameInput& input);
// Binds the water deformation maps to `shader`. False when there is no water.
bool bind_water_deformation(const renderer::Shader& shader);

// Loads the separately baked, local water asset. Missing/invalid bakes retain original rendering.
std::unique_ptr<renderer::EffectMaterial> make_water(
    scene::LevelScene& scene, const std::filesystem::path& directory
);
}  // namespace openrac::enhanced
