// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection material settings: the kinds of reflective surface, their tuning, and which object
// classes use them.

#pragma once
#include <array>
#include <string_view>

namespace openrac::enhanced {
// Material identity shared by the generated pane and the unified material catalog.
inline constexpr std::string_view kShipVisorMaterial = "metal_glass_ship_visor";

// The kinds of reflective surface, each with its own settings.
enum class ReflectionSurface {
    Water,
    Clank,
    Wrench,
    Chrome,
    Glass,
    Stylised,
    Count
};

// Session-only controls, copied safely between the debug UI and render worker.
struct ReflectionMaterialSettings {
    float roughness = .22f;              // Roughness of the reflection.
    float reflectivity = .02037f;        // Normal-incidence Fresnel reflectance (F0).
    float strength = 1;                  // Scale on the reflected light.
    std::array<float, 3> tint{1, 1, 1};  // Linear reflected-light tint; white is neutral.
    float opacity = 1;                   // Multiplies authored packet alpha, never replaces it.
};

// Returns the settings for a packet with `authored_name` on class `class_id`.
ReflectionMaterialSettings reflection_material_for(std::string_view authored_name, int class_id);

// Returns the built-in settings of `surface`.
ReflectionMaterialSettings default_reflection_material(ReflectionSurface surface);
// Returns the session's settings of `surface`.
ReflectionMaterialSettings reflection_material_settings(ReflectionSurface surface);
// Replaces the session's settings of `surface`.
void set_reflection_material_settings(
    ReflectionSurface surface, ReflectionMaterialSettings settings
);
}  // namespace openrac::enhanced
