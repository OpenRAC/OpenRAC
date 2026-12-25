// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's settings controls (debug/overlay.h), which the drawer and the menu bar share:
// a setting moved on, and the enhanced graphics' switches and sliders with GTAO's.

#include <algorithm>
#include <array>
#include <cmath>
#include <imgui.h>
#include <string_view>
#include <type_traits>

#include "common/env.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "options_menu.h"
#include "polaris/enhanced/fsr3/fsr3.h"
#include "polaris/enhanced/renderer/atmosphere.h"
#include "polaris/enhanced/renderer/foliage.h"
#include "polaris/enhanced/renderer/fur.h"
#include "polaris/enhanced/renderer/reflection_material.h"
#include "polaris/enhanced/renderer/water.h"
#include "polaris/enhanced/renderer/wetness.h"
#include "polaris/features/scene/level.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Shows `text` as the tooltip of the last widget, also while it is greyed out.
void control_tip(const char* text) {
    // Disabled widgets still explain themselves, so the tooltip also shows on them.
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", text);
    }
}

// Each row owns its table so feature trees and reset buttons can remain full width.
template <class Draw, class Reset = std::nullptr_t>
bool setting_row(const char* label, Draw draw, Reset reset = nullptr) {
    constexpr bool resettable = !std::is_same_v<Reset, std::nullptr_t>;

    ImGui::PushID(label);
    bool changed = false;

    // Column 0 holds the label and column 1 the control, the label column 1.15 times as wide.
    if (ImGui::BeginTable("row", resettable ? 3 : 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 1.15f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.f);

        if constexpr (resettable) {
            ImGui::TableSetupColumn("Reset", ImGuiTableColumnFlags_WidthFixed, dp(48.f));
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        // The text after ## is the ImGui id, so the label shows only what comes before it.
        const std::string_view visible(label);
        const auto count = visible.find("##");

        ImGui::TextUnformatted(
            label, label + (count == std::string_view::npos ? visible.size() : count)
        );
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-1);
        changed = draw();

        if constexpr (resettable) {
            ImGui::TableSetColumnIndex(2);

            if (ImGui::SmallButton("Reset")) {
                reset();
                changed = true;
            }

            control_tip("Restore the default for this level");
        }

        ImGui::EndTable();
    }

    ImGui::PopID();

    return changed;
}

// Draws a checkbox setting row. True when the user changed it.
template <class T, class Draw>
bool value_row(const char* label, T* value, std::optional<T> defaults, Draw draw) {
    if (defaults) {
        return setting_row(label, draw, [&] { *value = *defaults; });
    }

    return setting_row(label, draw);
}

bool checkbox(const char* label, bool* value, std::optional<bool> defaults = {}) {
    return value_row(label, value, defaults, [&] { return ImGui::Checkbox("##value", value); });
}

// A slider's lowest and highest values, in the slider's own type.
template <class T>
struct SliderRange {
    T lo;  // The lowest value.
    T hi;  // The highest value.
};

// Draws a float slider setting row over `range`. True when the user changed it.
bool slider_float(
    const char* label,
    float* value,
    SliderRange<float> range,
    const char* format = "%.3f",
    ImGuiSliderFlags flags = 0,
    std::optional<float> defaults = {}
) {
    return value_row(label, value, defaults, [&] {
        return ImGui::SliderFloat("##value", value, range.lo, range.hi, format, flags);
    });
}

// Draws an integer slider setting row over `range`. True when the user changed it.
bool slider_int(
    const char* label,
    int* value,
    SliderRange<int> range,
    const char* format = "%d",
    ImGuiSliderFlags flags = 0,
    std::optional<int> defaults = {}
) {
    return value_row(label, value, defaults, [&] {
        return ImGui::SliderInt("##value", value, range.lo, range.hi, format, flags);
    });
}

// Draws a combo setting row; `items` is ImGui's list of zero-terminated names. True on a change.
bool combo(const char* label, int* value, const char* items, std::optional<int> defaults = {}) {
    return value_row(label, value, defaults, [&] { return ImGui::Combo("##value", value, items); });
}

// Draws a combo setting row from an array of `count` names. True on a change.
bool combo(
    const char* label,
    int* value,
    const char* const items[],
    int count,
    std::optional<int> defaults = {}
) {
    return value_row(label, value, defaults, [&] {
        return ImGui::Combo("##value", value, items, count);
    });
}

// Draws a linear RGB colour setting row. True when the user changed it.
bool colour_edit(const char* label, float* value) {
    return setting_row(label, [&] { return ImGui::ColorEdit3("##value", value); });
}

// Draws a three-float input setting row. True when the user changed it.
bool input_float3(const char* label, float* value) {
    return setting_row(label, [&] { return ImGui::InputFloat3("##value", value); });
}

// Draws motion blur's folded tuning: the cutscene multiplier, trail length, samples, least
// motion, spread and depth tolerance. True when one changed.
bool motion_blur_tuning(renderer::MotionBlurSettings& blur) {
    bool changed = slider_float(
        "Cutscene multiplier",
        &blur.cutscene_multiplier,
        {0, 2},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );

    control_tip("Scales strength only in real-time cutscenes. Zero disables cutscene blur.");
    changed |= slider_int(
        "Max trail length", &blur.max_radius, {1, 128}, "%d px", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip("Caps trails in display pixels. Longer trails can cost more GPU time.");
    changed |= slider_int("Samples", &blur.samples, {8, 64}, "%d", ImGuiSliderFlags_AlwaysClamp);
    control_tip("Higher counts make trails smoother, at a higher GPU cost.");
    changed |= slider_float(
        "Minimum motion", &blur.min_motion, {.1f, 4}, "%.2f px", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Ignores tiny movements after exposure scaling. Raise it to suppress subtle smearing."
    );
    changed |=
        slider_float("Trail spread", &blur.spread, {0, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    control_tip(
        "Higher values include more nearby motion but "
        "may "
        "introduce halos."
    );
    changed |= slider_float(
        "Depth tolerance",
        &blur.depth_tolerance,
        {.001f, .05f},
        "%.3f",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Allowed relative depth difference when gathering colour. Lower values protect "
        "occlusion "
        "edges; higher values blend more freely."
    );

    return changed;
}

// Persistent blur tuning lives in its own section, separate from lighting diagnostics.
// Blur needs the FSR3 library's motion vectors, so the section is greyed without it.
bool motion_blur_controls(settings::Settings& graphics) {
    ImGui::SeparatorText("Motion blur");
    ImGui::BeginDisabled(!enhanced::Fsr3::available());
    bool changed = checkbox("Enabled##motion_blur", &graphics.motion_blur);

    control_tip("Camera-target-relative during play; normal camera blur in cutscenes.");
    ImGui::BeginDisabled(!graphics.motion_blur);
    ImGui::PushItemWidth(dp(190.f));
    auto& blur = graphics.motion_blur_settings;

    // The slider ranges below are tuning ranges: trails of 1 to 128 pixels from 8 to 64 samples.
    changed |= slider_float(
        "Strength", &graphics.motion_blur_strength, {0, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip("Exposure strength. 0.5 is a 1/120-second exposure; 1 is 1/60 second.");
    changed |= checkbox("Quality##motion_blur", &blur.quality);
    control_tip("Finds trails at full resolution; off (Performance) searches a half-size grid.");

    // The advanced tuning is folded away until opened.
    if (ImGui::TreeNode("Advanced##motion_blur")) {
        changed |= motion_blur_tuning(blur);
        ImGui::TreePop();
    }

    ImGui::PopItemWidth();
    ImGui::EndDisabled();

    // Reset puts back the default strength of 0.5 and the default tuning.
    if (ImGui::Button("Reset blur tuning")) {
        graphics.motion_blur_strength = .5f;
        blur = renderer::MotionBlurSettings{};
        changed = true;
    }

    control_tip("Restores tuning defaults and keeps the Enabled switch unchanged.");
    ImGui::EndDisabled();

    return changed;
}

// Preview this level's ocean optics and restore its authored values.
void ocean_material_controls() {
    auto material = enhanced::ocean_material();
    bool changed = colour_edit("Body colour (linear RGB)", material.colour.data());

    changed |= slider_float(
        "Red absorption", &material.absorption[0], {0, 4}, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Green absorption", &material.absorption[1], {0, 4}, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Blue absorption", &material.absorption[2], {0, 4}, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Roughness", &material.roughness, {.04f, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Reflectivity (F0)", &material.reflectivity, {0, 1}, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Reflection strength",
        &material.reflection_strength,
        {0, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );

    // Reset takes precedence if the user edited another control on the same frame.
    if (ImGui::Button("Reset ocean material to authored defaults")) {
        enhanced::reset_ocean_material();
        return;
    }

    // Avoid writing the live settings when the panel is only being read.
    if (changed) {
        enhanced::set_ocean_material(material);
    }
}

// Shell geometry is a session option independent of authored fur shading.
void fur_shell_controls() {
    auto fur = enhanced::fur_material_settings();
    bool changed = checkbox("Fluffy shell coat", &fur.shells_enabled);

    changed |= slider_float("Coat length (body fraction)", &fur.shell_length, {0, .08f}, "%.3f");
    changed |= slider_int("Coat layers", &fur.shell_layers, {4, 16});
    changed |= slider_float("Strand density", &fur.shell_density, {32, 256}, "%.0f");
    changed |= slider_float("Coat fade distance", &fur.shell_distance, {4, 64}, "%.0f units");

    // Keep the current material settings when the shell controls are only being read.
    if (changed) {
        enhanced::set_fur_material_settings(fur);
    }
}

// Live, session-only water controls; the render worker consumes a locked copy.
// Draws the water's current, friction, outlet and Ratchet sliders. True when one changed.
bool water_flow_sliders(enhanced::WaterDebugSettings& options) {
    bool changed = slider_float(
        "Current speed", &options.current_scale, {0, 2.5f}, "%.2fx", ImGuiSliderFlags_AlwaysClamp
    );

    // The tooltip warns that this slider restarts the simulation.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Changing current speed resets the water. The pond has no base current.");
    }

    changed |=
        slider_float("Friction", &options.friction, {0, 4}, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= slider_float(
        "Outlet damping", &options.outlet_damping, {0, 30}, "%.1f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Ratchet strength",
        &options.interaction_strength,
        {0, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Ratchet radius",
        &options.interaction_radius,
        {.1f, 2},
        "%.2f units",
        ImGuiSliderFlags_AlwaysClamp
    );

    return changed;
}

// Draws the projectiles' and the explosions' ripple sliders. True when one changed.
bool water_impact_sliders(enhanced::WaterDebugSettings& options) {
    bool changed = false;

    ImGui::SeparatorText("Projectiles");
    changed |= slider_float(
        "Projectile strength",
        &options.projectile_strength,
        {0, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales ripples from new shots and thrown bombs. Zero disables their response; "
        "existing waves continue to settle."
    );
    changed |= slider_float(
        "Projectile radius",
        &options.projectile_radius,
        {.1f, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales each projectile's water-contact radius. 1x keeps its normal size. "
        "The resulting radius is limited to 4 world units."
    );
    ImGui::SeparatorText("Explosions");
    changed |= slider_float(
        "Explosion strength",
        &options.explosion_strength,
        {0, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales waves from new explosions. Zero disables their response; "
        "existing waves continue to settle."
    );
    changed |= slider_float(
        "Explosion radius",
        &options.explosion_radius,
        {.1f, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales each explosion's reach across and above the water. 1x keeps its normal size. "
        "The resulting radius is limited to 4 world units."
    );

    return changed;
}

// Draws the water surface's displacement and ripple sliders and its view. True when one changed.
bool water_surface_controls(enhanced::WaterDebugSettings& options) {
    bool changed = false;

    ImGui::SeparatorText("Surface");
    changed |= slider_float(
        "Displacement limit",
        &options.displacement_limit,
        {0, .5f},
        "%.2f units",
        ImGuiSliderFlags_AlwaysClamp
    );

    // An ocean level has its own fine ripple control in the Ocean section.
    if (!enhanced::ocean_replaces_horizon()) {
        changed |= slider_float(
            "Fine ripples",
            &options.fine_normal_strength,
            {0, 2},
            "%.2fx",
            ImGuiSliderFlags_AlwaysClamp
        );
    }

    changed |= combo(
        "Water view",
        &options.view,
        "Lit\0Height\0Velocity\0Banks\0Flow detail\0Direct highlights\0Environment "
        "reflections\0Illumination\0Surface mask\0Captured reflections\0GI fallback\0Cached "
        "GI\0Reference reflection selection\0Foam off\0Foam mask\0Reference foam\0Shoreline blend "
        "mask\0Reference shoreline blend\0"
    );

    return changed;
}

// Draws the key to the colours of the water view `view`; the lit view has none.
void water_view_key(int view) {
    // Views 1 to 4 are Height, Velocity, Banks and Flow detail, the order of the list above.
    if (view == 1) {
        ImGui::TextDisabled("Red: raised  Blue: lowered  Gray: rest");
    }

    // View 2 is Velocity.
    if (view == 2) {
        ImGui::TextDisabled("Red/green encode X/Y velocity.");
    }

    // View 3 is Banks.
    if (view == 3) {
        ImGui::TextDisabled("Red: active water  Green: shore influence");
    }

    // View 4 is Flow detail.
    if (view == 4) {
        ImGui::TextDisabled("Surface pattern carried by the simulated flow.");
    }
}

void water_controls() {
    auto options = enhanced::water_debug_settings();

    ImGui::TextDisabled("Session only; changes are not saved.");
    ImGui::BeginDisabled(!enhanced::water_available());
    bool changed = checkbox("Pause simulation", &options.paused);

    // An ocean level has its own coastal response control in the Ocean section.
    if (!enhanced::ocean_replaces_horizon()) {
        changed |= checkbox("Pokitaru coastal correction", &options.coastal_correction);
    }

    // The slider ranges below are tuning ranges in multiples of the default, or in world units.
    ImGui::PushItemWidth(dp(170.f));
    changed |= water_flow_sliders(options);
    changed |= water_impact_sliders(options);
    changed |= water_surface_controls(options);
    ImGui::PopItemWidth();

    water_view_key(options.view);

    // Reset restarts the simulation and keeps the settings.
    if (ImGui::Button("Reset simulation")) {
        enhanced::reset_water_simulation();
    }

    ImGui::SameLine();

    // Restore puts back the default settings and restarts the simulation.
    if (ImGui::Button("Restore water defaults")) {
        options = enhanced::WaterDebugSettings{};
        changed = true;
        enhanced::reset_water_simulation();
    }

    // Only a change is sent to the render worker.
    if (changed) {
        enhanced::set_water_debug_settings(options);
    }

    ImGui::EndDisabled();

    // Without a water bake the section is greyed, so the user is told why.
    if (!enhanced::water_available()) {
        ImGui::TextDisabled("A valid water bake is required.");
    }
}

// Draws GTAO's controls: its quality, its resolution, its directions and steps, its radius and
// strength, and a button that resets them. A change is saved and marked for the window to apply.
bool gtao_controls(settings::Settings& graphics, const settings::Settings& defaults) {
    auto& options = graphics.gtao_settings;
    const auto& base = defaults.gtao_settings;
    constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;
    bool changed = checkbox("Half resolution", &options.half_resolution, base.half_resolution);

    changed |= checkbox("Hierarchical depth (Hi-Z)", &options.hi_z, base.hi_z);
    changed |= slider_int("Directions", &options.slices, {1, 12}, "%d", clamp, base.slices);
    changed |= slider_int("Steps per side", &options.steps, {4, 24}, "%d", clamp, base.steps);
    changed |= slider_float("Radius", &options.radius, {0.05f, 8.f}, "%.2f", clamp, base.radius);
    changed |= slider_float(
        "Strength multiplier", &options.strength, {0.f, 3.f}, "%.2fx", clamp, base.strength
    );

    return changed;
}

bool cloud_shadow_controls(settings::Settings& graphics) {
    const auto defaults = frontend::level_cloud_shadows();
    auto clouds = graphics.cloud_shadow_override.value_or(defaults);
    constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;
    bool edited = checkbox("Enabled", &clouds.enabled, defaults.enabled);

    edited |=
        slider_float("Travel speed", &clouds.speed, {0.f, 4.f}, "%.3f", clamp, defaults.speed);
    edited |= slider_float(
        "Travel direction", &clouds.direction, {0.f, 360.f}, "%.0f deg", clamp, defaults.direction
    );
    edited |= slider_float(
        "Undulation speed", &clouds.undulation, {0.f, 1.f}, "%.3f", clamp, defaults.undulation
    );
    edited |= slider_float(
        "Cloud scale",
        &clouds.scale,
        {.005f, .15f},
        "%.3f",
        clamp | ImGuiSliderFlags_Logarithmic,
        defaults.scale
    );
    edited |=
        slider_float("Minimum light", &clouds.minimum, {0.f, 1.f}, "%.2f", clamp, defaults.minimum);
    clouds.maximum = std::max(clouds.minimum, clouds.maximum);

    if (slider_float(
            "Maximum light", &clouds.maximum, {0.f, 1.f}, "%.2f", clamp, defaults.maximum
        )) {
        clouds.minimum = std::min(clouds.minimum, clouds.maximum);
        edited = true;
    }

    edited |= slider_float(
        "Shadow strength", &clouds.strength, {0.f, 1.f}, "%.2f", clamp, defaults.strength
    );

    if (edited) {
        graphics.cloud_shadow_override = clouds == defaults ? std::nullopt : std::optional{clouds};
    }

    return edited;
}

// Returns the level light's direction as the azimuth and elevation of default settings; the
// defaults' own angles when the level light has no direction.
settings::DirectionalLightSettings light_angle_defaults(
    std::optional<renderer::Vec3> default_direction
) {
    auto defaults = settings::DirectionalLightSettings{};

    // A level light with a direction shows it as azimuth and elevation in degrees.
    if (default_direction) {
        // Radians to degrees.
        constexpr float kDegrees = 180.f / 3.14159265358979323846f;

        const auto [x, y, z] = *default_direction;
        // The light shines along its direction, so the angles are of the reversed vector.
        defaults.azimuth = std::atan2(-y, -x) * kDegrees;
        defaults.elevation = std::atan2(-z, std::hypot(x, y)) * kDegrees;
    }

    return defaults;
}

// Editing a direction starts from the effective level angles. Resetting both angles drops
// the override completely, including any more precise authored vector.
bool light_direction_controls(
    settings::DirectionalLightSettings& light, const settings::DirectionalLightSettings& defaults
) {
    auto angles = light.direction_override ? light : defaults;
    constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;

    bool changed = slider_float(
        "Azimuth", &angles.azimuth, {-180, 180}, "%.1f degrees", clamp, defaults.azimuth
    );
    changed |= slider_float(
        "Elevation", &angles.elevation, {-90, 90}, "%.1f degrees", clamp, defaults.elevation
    );

    if (changed) {
        light.azimuth = angles.azimuth;
        light.elevation = angles.elevation;
        light.direction_override =
            angles.azimuth != defaults.azimuth || angles.elevation != defaults.elevation;
    }

    return changed;
}

bool light_colour_controls(
    settings::DirectionalLightSettings& light,
    const scene::DirectionalLightDefaults& level_light,
    const renderer::Vec3& default_colour
) {
    auto colour = light.colour_override ? light.colour : default_colour;
    float intensity = light.resolve(level_light).intensity;
    bool reset_colour = false;

    bool changed = setting_row(
        "Colour (linear RGB)",
        [&] { return ImGui::ColorEdit3("##value", colour.data()); },
        [&] { reset_colour = true; }
    );

    if (changed) {
        light.colour_override = !reset_colour;
        light.colour = reset_colour ? default_colour : colour;
        light.intensity =
            reset_colour ? (level_light.intensity > 0.f ? intensity / level_light.intensity : 1.f)
                         : intensity;
    }

    intensity = light.resolve(level_light).intensity;
    const float maximum = std::max(
        {settings::DirectionalLightSettings::kMaxIntensity,
         std::min(
             level_light.intensity * settings::DirectionalLightSettings::kMaxIntensity,
             scene::DirectionalLightDefaults::kMaxIntensity
         ),
         intensity}
    );

    if (slider_float(
            "Intensity",
            &intensity,
            {0.f, maximum},
            "%.2fx",
            ImGuiSliderFlags_AlwaysClamp,
            level_light.intensity
        )) {
        if (light.colour_override) {
            light.intensity = intensity;
        } else if (level_light.intensity > 0.f) {
            light.intensity = intensity / level_light.intensity;
        } else if (intensity > 0.f) {
            light.colour_override = true;
            light.colour = default_colour;
            light.intensity = intensity;
        } else {
            light.intensity = 1.f;
        }

        changed = true;
    }

    return changed;
}

bool directional_light_controls(
    const char* name,
    settings::DirectionalLightSettings& light,
    std::optional<renderer::Vec3> default_direction,
    const scene::DirectionalLightDefaults& level_light,
    const renderer::Vec3& default_colour,
    float default_shadow_distance,
    ImGuiTreeNodeFlags flags = 0
) {
    if (!ImGui::TreeNodeEx(name, flags)) {
        return false;
    }

    bool changed = light_direction_controls(light, light_angle_defaults(default_direction));

    changed |= light_colour_controls(light, level_light, default_colour);

    const float level_distance = level_light.shadow_distance.value_or(default_shadow_distance);
    float distance = light.shadow_distance.value_or(level_distance);

    if (slider_float(
            "Shadow distance",
            &distance,
            {renderer::kMinDirectionalShadowDistance, renderer::kMaxDirectionalShadowDistance},
            "%.0f units",
            ImGuiSliderFlags_AlwaysClamp,
            level_distance
        )) {
        light.shadow_distance = distance == level_distance ? std::nullopt : std::optional{distance};
        changed = true;
    }

    ImGui::TreePop();

    return changed;
}

// Tells the user why the Enhanced settings are greyed: the level has no compatible probe data,
// or its probe data could not be read.
void probe_data_message() {
    const auto error = enhanced_graphics_error();

    // The probe data exists but could not be read.
    if (!error.empty()) {
        ImGui::TextColored(ImVec4(1.f, .4f, .3f, 1.f), "Probe data could not be loaded");
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::TextWrapped(
            "If the probe data is out of date, rebake this level with the current version of "
            "the game, then reload the level."
        );
    } else {
        // No probe data at all: say where to prepare it.
        ImGui::TextWrapped(
            "Compatible probe data is required for this level. Prepare its lighting in the "
            "launcher's Enhanced graphics page."
        );
    }
}

// Draws the Enhanced graphics switch and the button that resets every Enhanced default. True
// when a saved setting changed.
bool enhanced_switch_controls(settings::Settings& graphics) {
    bool changed = checkbox("Enhanced graphics (F4)", &graphics.enhanced_graphics);

    // Reset puts back every Enhanced default; the render scale is not one of them.
    if (ImGui::Button("Reset to Defaults##enhanced")) {
        reset_enhanced();
        changed = true;
    }

    // The tooltip says what the reset keeps.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Restore enhanced graphics, post processing and session tuning defaults. "
            "Your render scale is kept."
        );
    }

    return changed;
}

// Draws the texture upscaling and effects detail choices. True when one changed.
bool texture_and_effects_controls(settings::Settings& graphics) {
    bool changed = false;

    const char* const texture_filters[] =
        {settings::name(renderer::TextureFilter::Normal),
         settings::name(renderer::TextureFilter::EdgeAware)};
    int texture_filter = static_cast<int>(graphics.texture_filter);

    // The combo's index is the TextureFilter value.
    if (combo(
            "Texture upscaling",
            &texture_filter,
            texture_filters,
            static_cast<int>(renderer::TextureFilter::Count)
        )) {
        graphics.texture_filter = static_cast<renderer::TextureFilter>(texture_filter);
        changed = true;
    }

    int effects_detail = static_cast<int>(graphics.effects_detail);

    // The combo's index is the EffectsDetail value.
    if (combo("Effects detail", &effects_detail, "Low\0Medium\0High\0")) {
        graphics.effects_detail = static_cast<renderer::render_opt::EffectsDetail>(effects_detail);
        changed = true;
    }

    return changed;
}

// Draws the temporal upscaling choice and its sharpening. True when one changed.
bool temporal_controls(settings::Settings& graphics) {
    bool changed = false;

    // Temporal upscaling needs the FSR3 library.
    ImGui::BeginDisabled(!enhanced::Fsr3::available());
    int temporal_quality = static_cast<int>(graphics.temporal_quality);

    // The combo's index is the TemporalQuality value.
    if (combo(
            "Temporal upscaling",
            &temporal_quality,
            renderer::kTemporalNames,
            static_cast<int>(renderer::TemporalQuality::Count)
        )) {
        graphics.temporal_quality = static_cast<renderer::TemporalQuality>(temporal_quality);
        changed = true;
    }

    ImGui::EndDisabled();

    // Sharpening applies only while temporal upscaling runs.
    ImGui::BeginDisabled(
        !enhanced::Fsr3::available() || graphics.temporal_quality == renderer::TemporalQuality::Off
    );
    changed |= slider_float(
        "Upscaling sharpening",
        &graphics.temporal_sharpness,
        {0, 1},
        "%.2f",
        ImGuiSliderFlags_AlwaysClamp
    );
    ImGui::EndDisabled();

    return changed;
}

// Draws the Image quality section and its reset. True when a setting changed.
bool image_quality_controls(settings::Settings& graphics) {
    bool changed = texture_and_effects_controls(graphics);

    changed |= temporal_controls(graphics);

    // Reset puts back the section's four defaults.
    if (ImGui::Button("Reset image quality")) {
        const settings::Settings defaults;

        graphics.texture_filter = defaults.texture_filter;
        graphics.effects_detail = defaults.effects_detail;
        graphics.temporal_quality = defaults.temporal_quality;
        graphics.temporal_sharpness = defaults.temporal_sharpness;
        changed = true;
    }

    return changed;
}

// Draws the light cache, shadow quality and shadow filtering choices. True when one changed.
bool indirect_lighting_controls(settings::Settings& graphics, const settings::Settings& defaults) {
    int cache_quality = static_cast<int>(graphics.early_lighting_quality);

    bool changed = combo(
        "Early Lit cache quality",
        &cache_quality,
        renderer::kEarlyLightingQualityNames,
        static_cast<int>(renderer::EarlyLightingQuality::Count),
        static_cast<int>(defaults.early_lighting_quality)
    );

    if (changed) {
        graphics.early_lighting_quality =
            static_cast<renderer::EarlyLightingQuality>(cache_quality);
    }

    changed |= slider_float(
        "Bounce light",
        &graphics.probe_gi_multiplier,
        {0, 5},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp,
        defaults.probe_gi_multiplier
    );

    return changed;
}

bool occlusion_controls(settings::Settings& graphics, const settings::Settings& defaults) {
    int quality = graphics.occlusion_quality_choice();

    bool changed = combo(
        "Quality", &quality, "Off\0Low\0Performance\0Quality\0", defaults.occlusion_quality_choice()
    );

    if (changed) {
        graphics.set_occlusion_quality_choice(quality);
    }

    if (ImGui::TreeNode("Advanced##occlusion")) {
        changed |= gtao_controls(graphics, defaults);
        ImGui::TreePop();
    }

    return changed;
}

bool fill_light_choice(settings::Settings& graphics, const Shown& shown) {
    auto& fill_override = graphics.fill_light_override;
    int mode = fill_override ? (*fill_override ? 1 : 2) : 0;

    const bool level_fill = shown.picker_level && shown.picker_level->fill_light;

    const char* choices[] =
        {level_fill ? "Level default (On)" : "Level default (Off)", "On", "Off"};

    if (combo("Fill light", &mode, choices, 3, 0)) {
        fill_override = mode == 0 ? std::nullopt : std::optional{mode == 1};
        return true;
    }

    return false;
}

bool cascade_controls(settings::Settings& graphics, const Shown& shown) {
    settings::Settings baseline;

    baseline.fill_light_override = graphics.fill_light_override;
    const auto defaults = baseline.shadow_cascades(shown.picker_level);
    auto cascades = graphics.shadow_cascade_override.value_or(defaults).bounded();
    constexpr int slots = renderer::kDirectionalCascadeSlots;

    bool changed = slider_int(
        "Main light cascades",
        &cascades.main,
        {1, slots},
        "%d",
        ImGuiSliderFlags_AlwaysClamp,
        defaults.main
    );
    cascades.fill = std::min(cascades.fill, slots - cascades.main);

    if (slider_int(
            "Fill light cascades",
            &cascades.fill,
            {0, slots - 1},
            "%d",
            ImGuiSliderFlags_AlwaysClamp,
            defaults.fill
        )) {
        cascades.main = std::min(cascades.main, slots - cascades.fill);
        changed = true;
    }

    if (changed) {
        graphics.shadow_cascade_override =
            cascades == defaults ? std::nullopt : std::optional{cascades};
    }

    return changed;
}

bool shadow_controls(
    settings::Settings& graphics, const settings::Settings& defaults, const Shown& shown
) {
    int quality = graphics.shadow_quality_choice();

    bool changed =
        combo("Quality", &quality, "Off\0Low\0Medium\0High\0", defaults.shadow_quality_choice());

    if (changed) {
        graphics.set_shadow_quality_choice(quality);
    }

    int filter = static_cast<int>(graphics.shadow_filter);

    if (combo(
            "Filtering",
            &filter,
            renderer::kShadowFilterNames,
            static_cast<int>(renderer::ShadowFilter::Count),
            static_cast<int>(defaults.shadow_filter)
        )) {
        graphics.shadow_filter = static_cast<renderer::ShadowFilter>(filter);
        changed = true;
    }

    changed |= cascade_controls(graphics, shown);

    return changed;
}

bool directional_lights_controls(settings::Settings& graphics, const Shown& shown) {
    const std::array<scene::DirectionalLightDefaults, 2> empty_lights{};

    const auto& level_lights =
        shown.picker_level ? shown.picker_level->directional_lights : empty_lights;
    bool changed = directional_light_controls(
        "Main light",
        graphics.sun_light,
        shown.default_light_directions[0],
        level_lights[0],
        shown.default_light_colours[0],
        renderer::kSunShadowDistance,
        ImGuiTreeNodeFlags_DefaultOpen
    );
    changed |= fill_light_choice(graphics, shown);
    const auto fill_defaults =
        shown.picker_level ? settings::fill_light_defaults(*shown.picker_level) : level_lights[1];
    changed |= directional_light_controls(
        "Fill light settings",
        graphics.fill_light,
        shown.default_light_directions[1],
        fill_defaults,
        shown.default_light_colours[1],
        renderer::kFillShadowDistance
    );

    if (shown.picker_level && ImGui::Button("Copy directional lights JSON")) {
        const auto json = graphics.directional_lights_json(*shown.picker_level);

        ImGui::SetClipboardText(json.c_str());
    }

    return changed;
}

bool nanotech_controls(settings::Settings& graphics, const settings::Settings& defaults) {
    auto& light = graphics.nanotech_light;
    const auto& base = defaults.nanotech_light;
    bool changed = checkbox("Enabled", &light.enabled, base.enabled);

    changed |= setting_row(
        "Colour (linear RGB)",
        [&] { return ImGui::ColorEdit3("##value", light.colour.data()); },
        [&] { light.colour = base.colour; }
    );
    changed |= slider_float(
        "Brightness",
        &light.brightness,
        {0.f, 8.f},
        "%.2f",
        ImGuiSliderFlags_AlwaysClamp,
        base.brightness
    );
    changed |= slider_float(
        "Range", &light.range, {0.1f, 12.f}, "%.2f units", ImGuiSliderFlags_AlwaysClamp, base.range
    );

    return changed;
}

bool lighting_controls(settings::Settings& graphics, const Shown& shown) {
    const auto defaults = settings::enhanced_developer_defaults();
    bool changed = false;

    if (ImGui::TreeNodeEx("Directional lights", ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= directional_lights_controls(graphics, shown);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Indirect lighting")) {
        changed |= indirect_lighting_controls(graphics, defaults);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Shadows")) {
        changed |= shadow_controls(graphics, defaults, shown);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Ambient occlusion")) {
        changed |= occlusion_controls(graphics, defaults);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Cloud shadows")) {
        changed |= cloud_shadow_controls(graphics);
        ImGui::TreePop();
    }

    if (std::string_view(openrac_game.id).starts_with("rac1-")
        && ImGui::TreeNode("Nanotech orb lights")) {
        changed |= nanotech_controls(graphics, defaults);
        ImGui::TreePop();
    }

    if (ImGui::Button("Reset all lighting & shadows")) {
        graphics.early_lighting_quality = defaults.early_lighting_quality;
        graphics.enhanced_shadows = defaults.enhanced_shadows;
        graphics.shadow_quality = defaults.shadow_quality;
        graphics.shadow_filter = defaults.shadow_filter;
        graphics.gtao = defaults.gtao;
        graphics.gtao_settings = defaults.gtao_settings;
        graphics.probe_gi_multiplier = defaults.probe_gi_multiplier;
        graphics.nanotech_light = defaults.nanotech_light;
        graphics.sun_light = {};
        graphics.fill_light = {};
        graphics.fill_light_override.reset();
        graphics.shadow_cascade_override.reset();
        graphics.cloud_shadow_override.reset();
        changed = true;
    }

    return changed;
}

// Draws the bloom controls and their reset. True when one changed.
bool bloom_controls(settings::Settings& graphics) {
    bool changed = false;

    ImGui::SeparatorText("Bloom");
    auto& bloom = graphics.bloom;

    changed |= checkbox("Bloom", &bloom.enabled);
    ImGui::BeginDisabled(!bloom.enabled);
    changed |= slider_float(
        "Bloom strength", &bloom.strength, {0, 1}, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Bloom threshold", &bloom.threshold, {0, 4}, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip("Brightness needed for a surface to contribute to the glow.");
    changed |=
        slider_float("Bloom soft knee", &bloom.knee, {0, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    control_tip("Softens the transition around the brightness threshold.");
    changed |=
        slider_float("Bloom spread", &bloom.scatter, {0, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();

    // Reset puts back the bloom defaults.
    if (ImGui::Button("Reset bloom")) {
        bloom = {};
        changed = true;
    }

    return changed;
}

// Draws AgX's colour treatment controls and their reset. True when one changed.
bool colour_treatment_controls(settings::Settings& graphics) {
    bool changed = false;

    ImGui::SeparatorText("AgX");
    changed |= checkbox("AgX", &graphics.agx_preview);
    control_tip(
        "Adjusts scene colour and contrast. "
        "HUD colours are unchanged."
    );
    ImGui::BeginDisabled(!graphics.agx_preview);
    changed |= slider_float(
        "Exposure (EV)", &graphics.agx_exposure, {-4, 4}, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Brightness", &graphics.agx_brightness, {0, 1}, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    ImGui::EndDisabled();

    // Reset puts back the colour treatment's defaults.
    if (ImGui::Button("Reset colour treatment")) {
        const settings::Settings defaults;

        graphics.agx_preview = defaults.agx_preview;
        graphics.agx_exposure = defaults.agx_exposure;
        graphics.agx_brightness = defaults.agx_brightness;
        changed = true;
    }

    return changed;
}

// Draws the Post processing section: bloom, AgX and motion blur. True when a setting changed.
bool post_processing_controls(settings::Settings& graphics) {
    bool changed = bloom_controls(graphics);

    changed |= colour_treatment_controls(graphics);
    changed |= motion_blur_controls(graphics);

    return changed;
}

// Draws the ocean's chop, ripple, wind and radius sliders. True when one changed.
bool ocean_wave_sliders(enhanced::WaterDebugSettings& options) {
    bool changed = false;

    changed |= slider_float(
        "Chop strength", &options.ocean_chop, {0, 4}, "%.2fx", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Fine ripple strength",
        &options.ocean_ripples,
        {0, 4},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Wind direction offset",
        &options.ocean_wind_offset,
        {-180, 180},
        "%.0f deg",
        ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Near mesh radius",
        &options.ocean_near_scale,
        {.5f, 2},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Horizon radius",
        &options.ocean_horizon_scale,
        {.5f, 2},
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );

    return changed;
}

// Draws the ocean's session tuning and its material; a change goes to the render worker.
void ocean_tuning_controls() {
    auto options = enhanced::water_debug_settings();

    ImGui::TextDisabled("Live session overrides of the level profile.");
    ImGui::PushItemWidth(dp(170.f));
    bool changed = checkbox("Baked coastal response", &options.coastal_correction);

    changed |= ocean_wave_sliders(options);

    // Reset puts back the ocean tuning's defaults; other water settings are kept.
    if (ImGui::Button("Reset ocean tuning")) {
        const enhanced::WaterDebugSettings defaults;

        options.coastal_correction = defaults.coastal_correction;
        options.ocean_chop = defaults.ocean_chop;
        options.ocean_ripples = defaults.ocean_ripples;
        options.ocean_wind_offset = defaults.ocean_wind_offset;
        options.ocean_near_scale = defaults.ocean_near_scale;
        options.ocean_horizon_scale = defaults.ocean_horizon_scale;
        changed = true;
    }

    // Only a change is sent to the render worker.
    if (changed) {
        enhanced::set_water_debug_settings(options);
    }

    ImGui::SeparatorText("Ocean material");
    ocean_material_controls();
    ImGui::PopItemWidth();
}

// Draws the Materials & water section: fur geometry, the ocean and the water simulation.
void materials_and_water_controls() {
    // The fur geometry is folded away until opened.
    if (ImGui::TreeNode("Ratchet fur geometry")) {
        fur_shell_controls();
        ImGui::TreePop();
    }

    // Only a level whose ocean replaces the horizon has ocean tuning.
    if (enhanced::ocean_replaces_horizon() && ImGui::TreeNode("Ocean")) {
        ocean_tuning_controls();
        ImGui::TreePop();
    }

    // The water simulation is folded away until opened.
    if (ImGui::TreeNode("Water simulation")) {
        water_controls();
        ImGui::TreePop();
    }
}

// Draws the renderer's session views of Ratchet's fur and wetness, with their colour keys.
void fur_and_wetness_views() {
    // The combo's index is the FurDebug value.
    int fur_view = int(enhanced::fur_debug_view());

    // The fur view is a session setting of the renderer, not saved.
    if (combo("Ratchet fur view", &fur_view, "Off\0Mask\0Direction\0Detail normals\0")) {
        enhanced::set_fur_debug_view(static_cast<enhanced::FurDebug>(fur_view));
    }

    // Any fur view but Off gets a key to its colours.
    if (fur_view != 0) {
        ImGui::TextDisabled(
            "Green: fur. Direction: UV growth arrows. Normals: strand surface detail."
        );
        ImGui::TextDisabled("Original Ratchet atlas only. Material controls apply live.");
    }

    bool wetness_view = enhanced::wetness_debug_view();

    // The wetness view is a session setting of the renderer, not saved.
    if (checkbox("Ratchet wetness view (GPU)", &wetness_view)) {
        enhanced::set_wetness_debug_view(wetness_view);
    }

    // The wetness view gets a key to its colours.
    if (wetness_view) {
        ImGui::TextDisabled("Blue: wet. Grey: dry. Session only; dries in 20 seconds.");
    }
}

// Draws the probe coverage view, kept in the settings, with its colour key.
void probe_coverage_control(settings::Settings& graphics) {
    // Without a saved choice, the probe view variable decides the starting value.
    bool coverage = graphics.probe_coverage.value_or(env::value(env::Var::ProbeView) == "coverage");

    // A change is kept in the settings.
    if (checkbox("Probe coverage", &coverage)) {
        graphics.probe_coverage = coverage;
    }

    // The coverage view gets a key to its colours.
    if (coverage) {
        ImGui::TextDisabled("Cyan: sparse. Green: dense. Magenta: uncovered.");
    }
}

// Draws the probe, area light, medial axis and environment probe views with their keys. True
// when a saved setting changed.
bool probe_view_controls(settings::Settings& graphics) {
    bool changed = false;

    changed |= checkbox("Probe spheres", &graphics.probe_spheres);
    changed |= checkbox("Area light gizmos##diagnostics", &graphics.ceiling_area_lights);
    changed |= checkbox("Medial axis", &graphics.medial_axis_debug);

    // The medial axis view gets a key to its colours.
    if (graphics.medial_axis_debug) {
        control_tip("Green: centre paths. Pink: junctions. White: component centres.");
    }

    changed |= checkbox("Environment probes", &graphics.environment_probe_debug);

    // The environment probe view gets a key to what it draws.
    if (graphics.environment_probe_debug) {
        ImGui::TextDisabled("Mirror spheres: captured reflections. Cyan boxes: bounds.");
        ImGui::TextDisabled("All loaded probes; hidden edges remain faintly visible.");
    }

    // The area light view gets a key to what it draws.
    if (graphics.ceiling_area_lights) {
        ImGui::TextDisabled("Source-coloured frames; cyan arrows point outward.");
        ImGui::TextDisabled("Orange frames mark authored lights too close to geometry.");
        ImGui::TextDisabled("Hidden edges are faintly visible through geometry.");
    }

    // The probe sphere view can also show invalid slots, and gets a key.
    if (graphics.probe_spheres) {
        checkbox("Show invalid probe slots", &graphics.invalid_probe_slots);
        ImGui::TextDisabled("Cyan: sparse   Green: dense");
        ImGui::TextDisabled("Gold: relocated");

        // Invalid slots have their own colour.
        if (graphics.invalid_probe_slots) {
            ImGui::TextDisabled("Magenta: unused or rejected slots");
        }

        ImGui::TextDisabled("Boxes at player: yellow dense, cyan sparse");
    }

    return changed;
}

// Draws the probes' folded normal and view biases. True when one changed.
bool probe_bias_controls(settings::Settings& graphics) {
    bool changed = false;

    // The probe biases are folded away until opened.
    if (ImGui::TreeNode("Advanced##probe_bias")) {
        changed |= slider_float(
            "Probe normal bias",
            &graphics.probe_normal_bias,
            {0, 2},
            "%.2f units",
            ImGuiSliderFlags_AlwaysClamp
        );
        changed |= slider_float(
            "Probe view bias",
            &graphics.probe_view_bias,
            {0, 2},
            "%.2f units",
            ImGuiSliderFlags_AlwaysClamp
        );
        ImGui::TreePop();
    }

    return changed;
}

// Draws the Diagnostics section and its reset. True when a saved setting changed.
bool diagnostics_controls(settings::Settings& graphics) {
    fur_and_wetness_views();
    probe_coverage_control(graphics);

    bool changed = probe_view_controls(graphics);

    changed |= probe_bias_controls(graphics);

    // Reset puts back the diagnostics' defaults and turns the session views off.
    if (ImGui::Button("Reset diagnostics")) {
        const settings::Settings defaults;

        graphics.probe_coverage = false;
        graphics.probe_spheres = defaults.probe_spheres;
        graphics.invalid_probe_slots = defaults.invalid_probe_slots;
        graphics.ceiling_area_lights = defaults.ceiling_area_lights;
        graphics.medial_axis_debug = defaults.medial_axis_debug;
        graphics.environment_probe_debug = defaults.environment_probe_debug;
        graphics.probe_normal_bias = defaults.probe_normal_bias;
        graphics.probe_view_bias = defaults.probe_view_bias;
        enhanced::set_wetness_debug_view(false);
        enhanced::set_fur_debug_view(enhanced::FurDebug::Off);
        changed = true;
    }

    return changed;
}

// Draws the atmosphere's haze, fog and scattering sliders. True when one changed.
bool atmosphere_sliders(enhanced::AtmosphereSettings& atmosphere) {
    bool edited = false;

    edited |= checkbox("Use skybox colour for fog", &atmosphere.skybox_colour);
    control_tip(
        "Samples a blurred sky panorama in each direction for haze and height fog. "
        "Levels without a panorama use their authored fog colour."
    );
    // The slider ranges below are tuning ranges in world units or plain factors.
    edited |= slider_float("Authored haze", &atmosphere.haze, {0, 4});
    edited |= slider_float("Fog range", &atmosphere.distance, {10, 2000}, "%.0f units");
    edited |= slider_float("Depth falloff", &atmosphere.depth_falloff, {0, 8}, "%.2f");
    control_tip(
        "Thins distant haze and height fog along the view ray. "
        "0 gives the original buildup. Scattered sunlight has its own strength."
    );
    edited |= slider_float("Height fog density", &atmosphere.height_density, {0, .1f}, "%.4f");
    edited |= slider_float("Fog base height", &atmosphere.base_height, {-100, 200}, "%.1f units");
    edited |= slider_float("Height falloff", &atmosphere.height_falloff, {0, 1}, "%.3f");
    edited |= slider_float("Scattered sunlight", &atmosphere.sun_strength, {0, 1});
    edited |= slider_float("Jitter size", &atmosphere.jitter_size, {0, 1});
    control_tip("0 centres sun-shadow samples. 1 spreads them across the full froxel.");
    edited |= slider_float("Scattering directionality", &atmosphere.anisotropy, {-.8f, .8f});

    return edited;
}

// Draws the folded list of the level's local fog volumes. True when one changed.
bool fog_volume_controls(enhanced::AtmosphereSettings& atmosphere) {
    bool edited = false;

    // The local fog volumes are folded away until opened.
    if (ImGui::TreeNode("Local fog volumes")) {
        // One tree node per volume of the level's atmosphere.
        for (std::size_t i = 0; i < atmosphere.volumes.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));

            // Volumes are numbered from 1 for the user.
            if (ImGui::TreeNode("volume", "Volume %d", static_cast<int>(i + 1))) {
                auto& volume = atmosphere.volumes[i];

                edited |= input_float3("Centre", volume.centre_radius.data());
                // Element 3 of each four-float holds the radius or the density.
                edited |= slider_float("Radius", &volume.centre_radius[3], {.1f, 100});
                edited |= colour_edit("Fog colour", volume.colour_density.data());
                edited |= slider_float("Density", &volume.colour_density[3], {0, .1f}, "%.4f");
                ImGui::TreePop();
            }

            ImGui::PopID();
        }

        ImGui::TreePop();
    }

    return edited;
}

// Draws the atmosphere and fog tuning: volumetric quality, saved without a level profile, and
// the session's haze, fog and volumes. True when a saved setting changed.
bool atmosphere_controls(settings::Settings& graphics, const Shown& shown) {
    bool changed = false;

    const auto profile = shown.picker_level ? shown.picker_level->atmosphere : nullptr;

    ImGui::TextDisabled(
        "%s",
        profile ? "This level defines the defaults. Edits are temporary."
                : "Edits apply only to this level session."
    );
    auto atmosphere = enhanced::atmosphere_settings(profile);

    int quality = static_cast<int>(atmosphere.quality.value_or(graphics.volumetric_quality));
    bool edited = false;

    // The combo's index is the VolumetricQuality value.
    if (combo("Volumetrics", &quality, "Off\0Medium\0High\0")) {
        const auto selected = static_cast<renderer::VolumetricQuality>(quality);

        // A level with an atmosphere profile keeps the quality for the session only.
        if (profile) {
            atmosphere.quality = selected;
            edited = true;
        } else {
            // No profile: the quality is the saved setting.
            graphics.volumetric_quality = selected;
            changed = true;
        }
    }

    control_tip(
        "Higher quality uses a denser volume grid. Fog thickness stays the same. "
        "Shared haze and fog affect surfaces, water and particles; authored skies stay "
        "intact."
    );
    ImGui::BeginDisabled(quality == static_cast<int>(renderer::VolumetricQuality::Off));
    edited |= atmosphere_sliders(atmosphere);
    edited |= fog_volume_controls(atmosphere);

    ImGui::EndDisabled();

    // Reset goes back to the level's profile, or to the defaults and saved quality.
    if (ImGui::Button("Reset atmosphere")) {
        atmosphere = profile ? *profile : enhanced::AtmosphereSettings{};

        // Without a profile, the saved quality is reset too.
        if (!profile) {
            graphics.volumetric_quality = settings::Settings{}.volumetric_quality;
            changed = true;
        }

        edited = true;
    }

    // Only a change is sent to the renderer.
    if (edited) {
        enhanced::set_atmosphere_settings(atmosphere, profile);
    }

    return changed;
}

// Draws the Experimental section: transparent back faces, and the atmosphere and fog. True when
// a saved setting changed.
bool experimental_controls(settings::Settings& graphics, const Shown& shown) {
    bool changed = false;

    ImGui::TextDisabled("Work in progress. Disabled by default.");
    changed |= checkbox("Transparent back faces first", &graphics.transparent_back_faces_first);
    control_tip(
        "Repairs winding where topology or authored normals establish the face direction, "
        "then draws transparent mesh backs before fronts."
    );

    // Atmosphere and fog are folded away until opened.
    if (ImGui::TreeNode("Atmosphere and fog")) {
        changed |= atmosphere_controls(graphics, shown);
        ImGui::TreePop();
    }

    return changed;
}

// Draws the Misc section: the lily pads' momentum and its reset. True when it changed.
bool misc_controls(settings::Settings& graphics) {
    bool changed = false;

    changed |= slider_float(
        "Lily momentum", &graphics.lily_momentum, {0, 1}, "%.2f s", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Higher values make lilies ease more slowly toward the waves. Zero follows waves "
        "immediately. Requires enhanced water."
    );

    // Reset puts back the default momentum.
    if (ImGui::Button("Reset lily momentum")) {
        graphics.lily_momentum = settings::Settings{}.lily_momentum;
        changed = true;
    }

    return changed;
}

// Draws the Enhanced settings' sections, each folded under its header. True when a saved setting
// changed.
bool enhanced_sections(settings::Settings& graphics, const Shown& shown) {
    bool changed = false;

    // Image quality: texture upscaling, effects detail, temporal upscaling and sharpening.
    if (ImGui::CollapsingHeader("Image quality", ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= image_quality_controls(graphics);
    }

    // Lighting and shadows: light cache, shadows, occlusion, bounce light and directional lights.
    if (ImGui::CollapsingHeader("Lighting & shadows", ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= lighting_controls(graphics, shown);
    }

    // Post processing: bloom, AgX and motion blur.
    if (ImGui::CollapsingHeader("Post processing")) {
        changed |= post_processing_controls(graphics);
    }

    // Materials and water: fur geometry, the ocean and the water simulation.
    if (ImGui::CollapsingHeader("Materials & water")) {
        materials_and_water_controls();
    }

    // Diagnostics: views that show what the renderer works with.
    if (ImGui::CollapsingHeader("Diagnostics")) {
        changed |= diagnostics_controls(graphics);
    }

    // Experimental: work in progress, off by default.
    if (ImGui::CollapsingHeader("Experimental")) {
        changed |= experimental_controls(graphics, shown);
    }

    // Misc holds the lily pads' momentum.
    if (ImGui::CollapsingHeader("Misc")) {
        changed |= misc_controls(graphics);
    }

    return changed;
}

}  // namespace

// A setting moved in the drawer or the menus: saved, and applied by the window
// (take_settings_changed). A picture shape of the player's own is the settings file's.
void change_setting(int row, int by) {
    options_menu::step(row, by);

    // The aspect row skips Custom: the player's own picture shape lives only in the settings file.
    if (row == options_menu::kAspect && settings::get().aspect == settings::Aspect::Custom) {
        options_menu::step(row, by);
    }

    settings::save();
    s.settings_changed = true;
}

// Clears the renderer-owned tuning which does not live in the player's Settings.
static void reset_enhanced_runtime_tuning() {
    enhanced::set_wetness_material_settings({});
    frontend::reset_foliage_controls();
    frontend::reset_materials();
    enhanced::set_wetness_debug_view(false);
    enhanced::set_fur_debug_view(enhanced::FurDebug::Off);
    enhanced::set_fur_material_settings({});
    enhanced::reset_ocean_material();
    enhanced::set_water_debug_settings({});
    enhanced::reset_atmosphere_settings();
    enhanced::reset_water_simulation();
}

// The Enhanced choices and this session's tuning back to their defaults.
void reset_enhanced() {
    settings::get().reset_enhanced();

    // The defaults need the level's lighting; without it the reset lands on Classic.
    if (!bounced_light_available()) {
        settings::get().apply_enhanced_preset(settings::EnhancedPreset::Classic);
    }

    reset_enhanced_runtime_tuning();
}

void reset_enhanced_level_session() {
    s.settings_changed |= settings::reset_enhanced_developer_edits();

    // Renderer-owned overrides are reset only when the developer window was used in this level.
    if (s.enhanced_developer_session) {
        reset_enhanced_runtime_tuning();
        s.enhanced_developer_session = false;
    }
}

void enhanced_settings_window(const Shown& shown) {
    // The window is closed; nothing is drawn.
    if (!s.enhanced_settings) {
        return;
    }

    // The window opens at 490 by 660 dp the first time.
    ImGui::SetNextWindowSize(ImVec2(dp(490), dp(660)), ImGuiCond_FirstUseEver);

    // A collapsed window draws only its title bar.
    if (!ImGui::Begin("Enhanced Developer Settings###Enhanced Settings", &s.enhanced_settings)) {
        ImGui::End();
        return;
    }

    s.enhanced_developer_session = true;
    settings::begin_enhanced_developer_edit();
    ImGui::TextDisabled("Changes apply only until this level is left.");

    auto& graphics = settings::get();
    const bool available = enhanced_graphics_available();

    // Without compatible probe data the user is told why bounced light is off.
    if (available && !bounced_light_available()) {
        probe_data_message();
    }

    ImGui::BeginDisabled(!available);
    bool changed = enhanced_switch_controls(graphics);

    // Every section below needs enhanced graphics on.
    ImGui::BeginDisabled(!graphics.enhanced_graphics);
    ImGui::PushItemWidth(dp(190));
    changed |= checkbox("Area light gizmos", &graphics.ceiling_area_lights);
    control_tip("Show baked area lights as coloured outlines with cyan direction arrows.");
    changed |= enhanced_sections(graphics, shown);

    ImGui::PopItemWidth();
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    // The live changes remain temporary even if ordinary settings are saved elsewhere.
    changed |= settings::end_enhanced_developer_edit();

    if (changed) {
        s.settings_changed = true;
    }

    ImGui::End();
}

}  // namespace openrac::frontend::debug_overlay
