// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The reflection materials (reflection_material.h): defaults per surface kind, the session
// settings, and per-class overrides.

#include "enhanced/renderer/reflection_material.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>

namespace openrac::enhanced {
namespace {
// The reflection settings, subjects and overrides behind reflection_material.h's free functions,
// which the viewer and the renderer call; set by those functions.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): state of reflection_material.h's free functions
std::mutex g_material_mutex;
std::array<ReflectionMaterialSettings, static_cast<unsigned>(ReflectionSurface::Count)> g_materials{
    default_reflection_material(ReflectionSurface::Water),
    default_reflection_material(ReflectionSurface::Clank),
    default_reflection_material(ReflectionSurface::Wrench),
    default_reflection_material(ReflectionSurface::Chrome),
    default_reflection_material(ReflectionSurface::Glass),
    default_reflection_material(ReflectionSurface::Stylised)
};
std::vector<ReflectionSubject> g_subjects;
std::map<int, ReflectionSurface> g_overrides;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Authored glass wins over object defaults; unusual chrome effects require an explicit override.
ReflectionSurface automatic_surface(std::string_view name, int class_id) {
    // Glass materials and the ship's visor are glass.
    if (name == "metal_glass" || name == kShipVisorMaterial) {
        return ReflectionSurface::Glass;
    }

    // Stylised metal, in both spellings.
    if (name == "metal_stylised" || name == "metal_stylized") {
        return ReflectionSurface::Stylised;
    }

    // Clank is class 87.
    if (class_id == 87) {
        return ReflectionSurface::Clank;
    }

    // The wrench is class 71.
    if (class_id == 71) {
        return ReflectionSurface::Wrench;
    }

    return ReflectionSurface::Chrome;
}
}  // namespace

ReflectionMaterialSettings default_reflection_material(ReflectionSurface surface) {
    // The defaults per surface: roughness, strength and opacity.
    switch (surface) {
        case ReflectionSurface::Clank:
            return {.26f, .65f, 1};
        case ReflectionSurface::Wrench:
            return {.18f, .75f, 1};
        case ReflectionSurface::Chrome:
            return {.25f, .65f, 1};
        case ReflectionSurface::Glass:
            return {.08f, .04f, 1};
        case ReflectionSurface::Stylised:
            return {.35f, .12f, .65f};
        // Water, and any value past the list, take the plain defaults.
        case ReflectionSurface::Water:
        case ReflectionSurface::Count:
            break;
    }

    return {};
}

ReflectionMaterialSettings reflection_material_settings(ReflectionSurface surface) {
    const std::lock_guard lock(g_material_mutex);

    return g_materials.at(static_cast<unsigned>(surface));
}

void set_reflection_material_settings(
    ReflectionSurface surface, ReflectionMaterialSettings settings
) {
    const auto defaults = default_reflection_material(surface);

    const auto bounded = [](float value, float lo, float hi, float fallback) {
        return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
    };
    settings.roughness = bounded(settings.roughness, .04f, 1, defaults.roughness);
    settings.reflectivity = bounded(settings.reflectivity, 0, 1, defaults.reflectivity);
    settings.strength = bounded(settings.strength, 0, 4, defaults.strength);
    settings.opacity = bounded(settings.opacity, 0, 1, defaults.opacity);

    // Clamp each tint channel.
    for (unsigned channel = 0; channel < 3; ++channel) {
        settings.tint[channel] = bounded(settings.tint[channel], 0, 1, defaults.tint[channel]);
    }

    const std::lock_guard lock(g_material_mutex);

    g_materials.at(static_cast<unsigned>(surface)) = settings;
}

void set_reflection_subjects(std::vector<ReflectionSubject> available) {
    std::sort(available.begin(), available.end(), [](const auto& a, const auto& b) {
        return a.class_id < b.class_id;
    });
    const std::lock_guard lock(g_material_mutex);

    g_subjects = std::move(available);
}

std::vector<ReflectionSubject> reflection_subjects() {
    const std::lock_guard lock(g_material_mutex);
    auto result = g_subjects;

    // Apply each subject's override.
    for (auto& subject : result) {
        // A class with an override takes it.
        if (auto found = g_overrides.find(subject.class_id); found != g_overrides.end()) {
            subject.override = found->second;
        }
    }

    return result;
}

void set_reflection_override(int class_id, std::optional<ReflectionSurface> surface) {
    // Water is not an override, nor any value past the last surface.
    if (class_id < 0
        || (surface
            && (*surface == ReflectionSurface::Water || *surface >= ReflectionSurface::Count))) {
        return;
    }

    const std::lock_guard lock(g_material_mutex);

    // A surface sets the override; none removes it.
    if (surface) {
        g_overrides[class_id] = *surface;
    } else {
        g_overrides.erase(class_id);
    }
}

void clear_reflection_overrides() {
    const std::lock_guard lock(g_material_mutex);

    g_overrides.clear();
}

ReflectionMaterialSettings reflection_material_for(std::string_view name, int class_id) {
    const std::lock_guard lock(g_material_mutex);
    const auto found = g_overrides.find(class_id);

    const auto surface =
        found != g_overrides.end() ? found->second : automatic_surface(name, class_id);

    return g_materials.at(static_cast<unsigned>(surface));
}

}  // namespace openrac::enhanced
