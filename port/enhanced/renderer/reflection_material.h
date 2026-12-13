// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection material settings: the kinds of reflective surface, their tuning, and which object
// classes use them.

#pragma once
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

// An object the viewer lists for reflection overrides.
struct ReflectionSubject {
    int class_id = -1;  // Moby class.
    std::string name;   // Name shown in the viewer.
    std::optional<ReflectionSurface> override;
};

// Explicit session overrides apply to an object's chrome/glass packets, never its painted faces.
void set_reflection_subjects(std::vector<ReflectionSubject> subjects);
// Returns the subjects with their current overrides.
std::vector<ReflectionSubject> reflection_subjects();
// Forces the surface kind of class `class_id`, or with no `surface`, removes the override.
void set_reflection_override(int class_id, std::optional<ReflectionSurface> surface);
// Removes every override.
void clear_reflection_overrides();
// Returns the settings for a packet with `authored_name` on class `class_id`, using any override.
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
