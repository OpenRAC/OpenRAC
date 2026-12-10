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

#include "common/env.h"
#include "debug/overlay.h"
#include "enhanced/fsr3/fsr3.h"
#include "enhanced/renderer/atmosphere.h"
#include "enhanced/renderer/foliage.h"
#include "enhanced/renderer/fur.h"
#include "enhanced/renderer/reflection_material.h"
#include "enhanced/renderer/water.h"
#include "enhanced/renderer/wetness.h"
#include "frontend.h"
#include "options_menu.h"
#include "scene/level.h"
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
template <class Draw>
bool setting_row(const char* label, Draw draw) {
    ImGui::PushID(label);
    bool changed = false;

    // Column 0 holds the label and column 1 the control, the label column 1.15 times as wide.
    if (ImGui::BeginTable("row", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 1.15f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.f);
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
        ImGui::EndTable();
    }

    ImGui::PopID();

    return changed;
}

// Draws a checkbox setting row. True when the user changed it.
bool checkbox(const char* label, bool* value) {
    return setting_row(label, [&] { return ImGui::Checkbox("##value", value); });
}

// Draws a float slider setting row from `lo` to `hi`. True when the user changed it.
bool slider_float(
    const char* label,
    float* value,
    float lo,
    float hi,
    const char* format = "%.3f",
    ImGuiSliderFlags flags = 0
) {
    return setting_row(label, [&] {
        return ImGui::SliderFloat("##value", value, lo, hi, format, flags);
    });
}

// Draws an integer slider setting row from `lo` to `hi`. True when the user changed it.
bool slider_int(
    const char* label,
    int* value,
    int lo,
    int hi,
    const char* format = "%d",
    ImGuiSliderFlags flags = 0
) {
    return setting_row(label, [&] {
        return ImGui::SliderInt("##value", value, lo, hi, format, flags);
    });
}

// Draws a combo setting row; `items` is ImGui's list of zero-terminated names. True on a change.
bool combo(const char* label, int* value, const char* items) {
    return setting_row(label, [&] { return ImGui::Combo("##value", value, items); });
}

// Draws a combo setting row from an array of `count` names. True on a change.
bool combo(const char* label, int* value, const char* const items[], int count) {
    return setting_row(label, [&] { return ImGui::Combo("##value", value, items, count); });
}

// Draws a linear RGB colour setting row. True when the user changed it.
bool colour_edit(const char* label, float* value) {
    return setting_row(label, [&] { return ImGui::ColorEdit3("##value", value); });
}

// Draws a three-float input setting row. True when the user changed it.
bool input_float3(const char* label, float* value) {
    return setting_row(label, [&] { return ImGui::InputFloat3("##value", value); });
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
        "Strength", &graphics.motion_blur_strength, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip("Exposure strength. 0.5 is a 1/120-second exposure; 1 is 1/60 second.");
    changed |= checkbox("Quality##motion_blur", &blur.quality);
    control_tip("Finds trails at full resolution; off (Performance) searches a half-size grid.");

    // The advanced tuning is folded away until opened.
    if (ImGui::TreeNode("Advanced##motion_blur")) {
        changed |= slider_float(
            "Cutscene multiplier",
            &blur.cutscene_multiplier,
            0,
            2,
            "%.2fx",
            ImGuiSliderFlags_AlwaysClamp
        );
        control_tip("Scales strength only in real-time cutscenes. Zero disables cutscene blur.");
        changed |= slider_int(
            "Max trail length", &blur.max_radius, 1, 128, "%d px", ImGuiSliderFlags_AlwaysClamp
        );
        control_tip("Caps trails in display pixels. Longer trails can cost more GPU time.");
        changed |= slider_int("Samples", &blur.samples, 8, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
        control_tip("Higher counts make trails smoother, at a higher GPU cost.");
        changed |= slider_float(
            "Minimum motion", &blur.min_motion, .1f, 4, "%.2f px", ImGuiSliderFlags_AlwaysClamp
        );
        control_tip(
            "Ignores tiny movements after exposure scaling. Raise it to suppress subtle smearing."
        );
        changed |=
            slider_float("Trail spread", &blur.spread, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        control_tip(
            "Higher values include more nearby motion but "
            "may "
            "introduce halos."
        );
        changed |= slider_float(
            "Depth tolerance",
            &blur.depth_tolerance,
            .001f,
            .05f,
            "%.3f",
            ImGuiSliderFlags_AlwaysClamp
        );
        control_tip(
            "Allowed relative depth difference when gathering colour. Lower values protect "
            "occlusion "
            "edges; higher values blend more freely."
        );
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
        "Red absorption", &material.absorption[0], 0, 4, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Green absorption", &material.absorption[1], 0, 4, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Blue absorption", &material.absorption[2], 0, 4, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Roughness", &material.roughness, .04f, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Reflectivity (F0)", &material.reflectivity, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Reflection strength",
        &material.reflection_strength,
        0,
        4,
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

    changed |= slider_float("Coat length (body fraction)", &fur.shell_length, 0, .08f, "%.3f");
    changed |= slider_int("Coat layers", &fur.shell_layers, 4, 16);
    changed |= slider_float("Strand density", &fur.shell_density, 32, 256, "%.0f");
    changed |= slider_float("Coat fade distance", &fur.shell_distance, 4, 64, "%.0f units");

    // Keep the current material settings when the shell controls are only being read.
    if (changed) {
        enhanced::set_fur_material_settings(fur);
    }
}

// Live, session-only water controls; the render worker consumes a locked copy.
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
    changed |= slider_float(
        "Current speed", &options.current_scale, 0, 2.5f, "%.2fx", ImGuiSliderFlags_AlwaysClamp
    );

    // The tooltip warns that this slider restarts the simulation.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Changing current speed resets the water. The pond has no base current.");
    }

    changed |=
        slider_float("Friction", &options.friction, 0, 4, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= slider_float(
        "Outlet damping", &options.outlet_damping, 0, 30, "%.1f", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Ratchet strength",
        &options.interaction_strength,
        0,
        4,
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Ratchet radius",
        &options.interaction_radius,
        .1f,
        2,
        "%.2f units",
        ImGuiSliderFlags_AlwaysClamp
    );
    ImGui::SeparatorText("Projectiles");
    changed |= slider_float(
        "Projectile strength",
        &options.projectile_strength,
        0,
        4,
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
        .1f,
        4,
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
        0,
        4,
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales waves from new explosions. Zero disables their response; "
        "existing waves continue to settle."
    );
    changed |= slider_float(
        "Explosion radius", &options.explosion_radius, .1f, 4, "%.2fx", ImGuiSliderFlags_AlwaysClamp
    );
    control_tip(
        "Scales each explosion's reach across and above the water. 1x keeps its normal size. "
        "The resulting radius is limited to 4 world units."
    );
    ImGui::SeparatorText("Surface");
    changed |= slider_float(
        "Displacement limit",
        &options.displacement_limit,
        0,
        .5f,
        "%.2f units",
        ImGuiSliderFlags_AlwaysClamp
    );

    // An ocean level has its own fine ripple control in the Ocean section.
    if (!enhanced::ocean_replaces_horizon()) {
        changed |= slider_float(
            "Fine ripples",
            &options.fine_normal_strength,
            0,
            2,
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
    ImGui::PopItemWidth();

    // Views 1 to 4 are Height, Velocity, Banks and Flow detail, the order of the list above.
    if (options.view == 1) {
        ImGui::TextDisabled("Red: raised  Blue: lowered  Gray: rest");
    }

    // View 2 is Velocity.
    if (options.view == 2) {
        ImGui::TextDisabled("Red/green encode X/Y velocity.");
    }

    // View 3 is Banks.
    if (options.view == 3) {
        ImGui::TextDisabled("Red: active water  Green: shore influence");
    }

    // View 4 is Flow detail.
    if (options.view == 4) {
        ImGui::TextDisabled("Surface pattern carried by the simulated flow.");
    }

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
void gtao_controls() {
    auto& options = settings::get().gtao_settings;
    bool changed = false;

    // The slider ranges below are tuning ranges: 1 to 12 directions, 4 to 24 steps a side.
    ImGui::PushItemWidth(dp(170.0f));
    changed |= checkbox("Half resolution", &options.half_resolution);
    changed |= checkbox("Hierarchical depth (Hi-Z)", &options.hi_z);
    changed |= slider_int("Directions", &options.slices, 1, 12, "%d", ImGuiSliderFlags_AlwaysClamp);
    changed |=
        slider_int("Steps per side", &options.steps, 4, 24, "%d", ImGuiSliderFlags_AlwaysClamp);
    changed |=
        slider_float("Radius", &options.radius, 0.05f, 8.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= slider_float(
        "Strength multiplier", &options.strength, 0.0f, 3.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp
    );
    ImGui::PopItemWidth();

    // Reset puts back GTAO's default settings.
    if (ImGui::Button("Reset GTAO settings")) {
        options = renderer::GtaoSettings{};
        changed = true;
    }

    // A change is saved at once and marked for the window to apply.
    if (changed) {
        settings::save();
        s.settings_changed = true;
    }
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

// The saved Enhanced choices and this session's tuning back to their defaults; the caller saves.
void reset_enhanced() {
    settings::get().reset_enhanced();
    enhanced::set_wetness_material_settings({});
    frontend::reset_foliage_controls();
    frontend::reset_materials();
    enhanced::set_wetness_debug_view(false);
    enhanced::set_fur_debug_view(enhanced::FurDebug::Off);
    enhanced::set_fur_material_settings({});
    enhanced::set_water_debug_settings({});
    enhanced::reset_atmosphere_settings();
    enhanced::reset_water_simulation();
}

// Draws the Cloud shadows section: the level's cloud shadows or the session's override of them.
void cloud_shadow_controls(settings::Settings& graphics) {
    // The section is folded away until opened.
    if (!ImGui::CollapsingHeader("Cloud shadows")) {
        return;
    }

    auto clouds = graphics.cloud_shadow_override.value_or(frontend::level_cloud_shadows());
    bool edited = checkbox("Cloud shadows enabled", &clouds.enabled);

    ImGui::BeginDisabled(!clouds.enabled);
    constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;

    // Direction is in degrees; the scale slider is logarithmic since useful scales span 30 times.
    edited |= slider_float("Travel speed", &clouds.speed, 0.f, 4.f, "%.3f", clamp);
    edited |= slider_float("Travel direction", &clouds.direction, 0.f, 360.f, "%.0f deg", clamp);
    edited |= slider_float("Undulation speed", &clouds.undulation, 0.f, 1.f, "%.3f", clamp);
    edited |= slider_float(
        "Cloud scale", &clouds.scale, .005f, .15f, "%.3f", clamp | ImGuiSliderFlags_Logarithmic
    );
    edited |= slider_float("Minimum light", &clouds.minimum, 0.f, 1.f, "%.2f", clamp);
    // The maximum light is never below the minimum.
    clouds.maximum = std::max(clouds.minimum, clouds.maximum);

    // Lowering the maximum below the minimum pulls the minimum down with it.
    if (slider_float("Maximum light", &clouds.maximum, 0.f, 1.f, "%.2f", clamp)) {
        clouds.minimum = std::min(clouds.minimum, clouds.maximum);
        edited = true;
    }

    edited |= slider_float("Cloud shadow strength", &clouds.strength, 0.f, 1.f, "%.2f", clamp);
    ImGui::EndDisabled();

    // Any edit makes the session's override, so the level's values stay untouched.
    if (edited) {
        graphics.cloud_shadow_override = clouds;
    }

    // Reset drops the override, so the level's values come back.
    if (ImGui::Button("Reset cloud shadows")) {
        graphics.cloud_shadow_override.reset();
    }

    control_tip("Restore this level's defaults. Cloud tuning applies live for this session.");
}

// Draws one directional light's tree node: its direction, colour, intensity and shadow distance,
// each with an override of the level's value. True when a setting changed.
static bool directional_light_controls(
    const char* name,
    settings::DirectionalLightSettings& light,
    std::optional<renderer::Vec3> default_direction,
    const scene::DirectionalLightDefaults& level_light,
    float default_shadow_distance
) {
    // The light's controls are folded away until opened.
    if (!ImGui::TreeNode(name)) {
        return false;
    }

    auto defaults = settings::DirectionalLightSettings{};

    // A level light with a direction shows it as azimuth and elevation in degrees.
    if (default_direction) {
        // Radians to degrees.
        constexpr float degrees = 180.f / 3.14159265358979323846f;

        const auto [x, y, z] = *default_direction;
        // The light shines along its direction, so the angles are of the reversed vector.
        defaults.azimuth = std::atan2(-y, -x) * degrees;
        defaults.elevation = std::atan2(-z, std::hypot(x, y)) * degrees;
    }

    bool changed = checkbox("Override light direction", &light.direction_override);

    ImGui::BeginDisabled(!light.direction_override);
    // Without the override, the sliders show the level's angles greyed out.
    auto& angles = light.direction_override ? light : defaults;

    changed |= slider_float(
        "Azimuth", &angles.azimuth, -180, 180, "%.1f degrees", ImGuiSliderFlags_AlwaysClamp
    );
    changed |= slider_float(
        "Elevation", &angles.elevation, -90, 90, "%.1f degrees", ImGuiSliderFlags_AlwaysClamp
    );
    ImGui::EndDisabled();

    // Restore drops the override and shows the level's angles again.
    if (ImGui::Button("Restore level light direction")) {
        light.direction_override = false;
        light.azimuth = defaults.azimuth;
        light.elevation = defaults.elevation;
        changed = true;
    }

    changed |= checkbox("Override light colour", &light.colour_override);
    ImGui::BeginDisabled(!light.colour_override);
    // Without the colour override, the editor shows the level's colour greyed out.
    auto default_colour = level_light.colour.value_or(light.colour);

    changed |= colour_edit(
        "Light colour (linear RGB)",
        light.colour_override ? light.colour.data() : default_colour.data()
    );
    ImGui::EndDisabled();
    changed |= slider_float(
        "Intensity",
        &light.intensity,
        0.f,
        settings::DirectionalLightSettings::kMaxIntensity,
        "%.2fx",
        ImGuiSliderFlags_AlwaysClamp
    );
    control_tip("Applies to direct lighting. Bounce light still uses the bake.");

    // A level light with its own intensity shows it, since the slider then scales on top of it.
    if (!light.colour_override && level_light.intensity != 1.f) {
        ImGui::TextDisabled("Level intensity %.2fx", level_light.intensity);
    }

    const float level_distance = level_light.shadow_distance.value_or(default_shadow_distance);
    bool override_distance = light.shadow_distance.has_value();

    // Turning the override on starts it at the level's distance; off goes back to the level's.
    if (checkbox("Override shadow distance", &override_distance)) {
        light.shadow_distance = override_distance ? std::optional{level_distance} : std::nullopt;
        changed = true;
    }

    float distance = light.shadow_distance.value_or(level_distance);

    ImGui::BeginDisabled(!override_distance);

    // The distance is written only when the user moves the slider.
    if (slider_float(
            "Shadow distance",
            &distance,
            renderer::kMinDirectionalShadowDistance,
            renderer::kMaxDirectionalShadowDistance,
            "%.0f units",
            ImGuiSliderFlags_AlwaysClamp
        )) {
        light.shadow_distance = distance;
        changed = true;
    }

    ImGui::EndDisabled();
    ImGui::TreePop();

    return changed;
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

    auto& graphics = settings::get();
    const bool available = enhanced_graphics_available();

    // Without compatible probe data the settings are greyed, and the user is told why.
    if (!available) {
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

    ImGui::BeginDisabled(!available);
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

    // Every section below needs enhanced graphics on.
    ImGui::BeginDisabled(!graphics.enhanced_graphics);
    ImGui::PushItemWidth(dp(190));

    // Image quality: texture upscaling, effects detail, temporal upscaling and sharpening.
    if (ImGui::CollapsingHeader("Image quality", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* texture_filters[] =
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
            graphics.effects_detail =
                static_cast<renderer::render_opt::EffectsDetail>(effects_detail);
            changed = true;
        }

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
            !enhanced::Fsr3::available()
            || graphics.temporal_quality == renderer::TemporalQuality::Off
        );
        changed |= slider_float(
            "Upscaling sharpening",
            &graphics.temporal_sharpness,
            0,
            1,
            "%.2f",
            ImGuiSliderFlags_AlwaysClamp
        );
        ImGui::EndDisabled();

        // Reset puts back the section's four defaults.
        if (ImGui::Button("Reset image quality")) {
            const settings::Settings defaults;

            graphics.texture_filter = defaults.texture_filter;
            graphics.effects_detail = defaults.effects_detail;
            graphics.temporal_quality = defaults.temporal_quality;
            graphics.temporal_sharpness = defaults.temporal_sharpness;
            changed = true;
        }
    }

    // Lighting and shadows: light cache, shadows, occlusion, bounce light and directional lights.
    if (ImGui::CollapsingHeader("Lighting & shadows", ImGuiTreeNodeFlags_DefaultOpen)) {
        int cache_quality = static_cast<int>(graphics.early_lighting_quality);

        // The combo's index is the EarlyLightingQuality value.
        if (combo(
                "Early Lit cache quality",
                &cache_quality,
                renderer::kEarlyLightingQualityNames,
                static_cast<int>(renderer::EarlyLightingQuality::Count)
            )) {
            graphics.early_lighting_quality =
                static_cast<renderer::EarlyLightingQuality>(cache_quality);
            changed = true;
        }

        int shadow_quality = graphics.shadow_quality_choice();

        // The settings map the shadow choice onto their own fields.
        if (combo("Shadow quality", &shadow_quality, "Off\0Low\0Medium\0High\0")) {
            graphics.set_shadow_quality_choice(shadow_quality);
            changed = true;
        }

        int shadow_filter = static_cast<int>(graphics.shadow_filter);

        // The combo's index is the ShadowFilter value.
        if (combo(
                "Shadow filtering",
                &shadow_filter,
                renderer::kShadowFilterNames,
                static_cast<int>(renderer::ShadowFilter::Count)
            )) {
            graphics.shadow_filter = static_cast<renderer::ShadowFilter>(shadow_filter);
            changed = true;
        }

        int quality = graphics.occlusion_quality_choice();

        // The settings map the occlusion choice onto their own fields.
        if (combo("Occlusion quality", &quality, "Off\0Low\0Performance\0Quality\0")) {
            graphics.set_occlusion_quality_choice(quality);
            changed = true;
        }

        // GTAO's tuning is folded away and greyed while GTAO is off.
        if (ImGui::TreeNode("Advanced##occlusion")) {
            ImGui::BeginDisabled(!graphics.gtao);
            gtao_controls();
            ImGui::EndDisabled();
            ImGui::TreePop();
        }

        changed |= slider_float(
            "Bounce light",
            &graphics.probe_gi_multiplier,
            0,
            5,
            "%.2fx",
            ImGuiSliderFlags_AlwaysClamp
        );
        // With no level shown, both lights get empty level defaults.
        const std::array<scene::DirectionalLightDefaults, 2> empty_lights{};

        const auto& level_lights =
            shown.picker_level ? shown.picker_level->directional_lights : empty_lights;
        changed |= directional_light_controls(
            "Main directional light",
            graphics.sun_light,
            shown.default_light_directions[0],
            level_lights[0],
            renderer::kSunShadowDistance
        );
        auto& fill_override = graphics.fill_light_override;
        // The combo lists Level default, On and Off; no override is the level's default.
        int fill_mode = fill_override ? (*fill_override ? 1 : 2) : 0;

        // The fill light override is for this session only, so it is not saved.
        if (combo("Fill light", &fill_mode, "Level default\0On\0Off\0")) {
            fill_override = fill_mode == 0 ? std::nullopt : std::optional{fill_mode == 1};
        }

        control_tip("On and Off apply to all levels for this session.");
        const bool level_fill = shown.picker_level && shown.picker_level->fill_light;
        auto& cascade_override = graphics.shadow_cascade_override;
        bool custom_cascades = cascade_override.has_value();

        // Custom allocation starts from the cascades the current settings give.
        if (checkbox("Custom shadow cascade allocation", &custom_cascades)) {
            cascade_override = custom_cascades ? std::optional{graphics.shadow_cascades(level_fill)}
                                               : std::nullopt;
        }

        // With custom allocation, the main and fill lights share the cascade slots.
        if (cascade_override) {
            auto& cascades = *cascade_override;

            // More main cascades leave fewer for the fill light.
            if (slider_int(
                    "Main light cascades", &cascades.main, 1, renderer::kDirectionalCascadeSlots
                )) {
                cascades.fill =
                    std::min(cascades.fill, renderer::kDirectionalCascadeSlots - cascades.main);
            }

            const int fill_limit = renderer::kDirectionalCascadeSlots - cascades.main;

            ImGui::BeginDisabled(!graphics.fill_light_enabled(level_fill) || fill_limit == 0);
            slider_int("Fill light cascades", &cascades.fill, 0, fill_limit);
            ImGui::EndDisabled();
            control_tip("Zero keeps the fill light on without casting shadows.");
        }

        const auto fill_defaults = shown.picker_level
                                       ? settings::fill_light_defaults(*shown.picker_level)
                                       : level_lights[1];
        changed |= directional_light_controls(
            "Fill directional light",
            graphics.fill_light,
            shown.default_light_directions[1],
            fill_defaults,
            renderer::kFillShadowDistance
        );

        // The JSON of both lights goes to the clipboard, for writing a level's light profile.
        if (shown.picker_level && ImGui::Button("Copy directional lights JSON")) {
            const auto json = graphics.directional_lights_json(*shown.picker_level);

            ImGui::SetClipboardText(json.c_str());
        }

        // The nanotech orb lights are folded away until opened.
        if (ImGui::TreeNode("Nanotech orb lights (Ratchet & Clank 1)")) {
            auto& light = graphics.nanotech_light;

            changed |= checkbox("Nanotech orb lights", &light.enabled);
            ImGui::BeginDisabled(!light.enabled);
            changed |= colour_edit("Colour (linear RGB)", light.colour.data());
            changed |= slider_float(
                "Brightness", &light.brightness, 0.0f, 8.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Range", &light.range, 0.1f, 12.0f, "%.2f units", ImGuiSliderFlags_AlwaysClamp
            );
            ImGui::EndDisabled();
            ImGui::TreePop();
        }

        // Reset puts back the section's defaults and drops the session's overrides.
        if (ImGui::Button("Reset lighting and shadows")) {
            const settings::Settings defaults;

            graphics.early_lighting_quality = defaults.early_lighting_quality;
            graphics.enhanced_shadows = defaults.enhanced_shadows;
            graphics.shadow_quality = defaults.shadow_quality;
            graphics.gtao = defaults.gtao;
            graphics.gtao_settings = defaults.gtao_settings;
            graphics.probe_gi_multiplier = defaults.probe_gi_multiplier;
            graphics.nanotech_light = defaults.nanotech_light;
            graphics.sun_light = defaults.sun_light;
            graphics.fill_light = defaults.fill_light;
            graphics.fill_light_override.reset();
            graphics.shadow_cascade_override.reset();
            changed = true;
        }
    }

    // Post processing: bloom, AgX and motion blur.
    if (ImGui::CollapsingHeader("Post processing")) {
        ImGui::SeparatorText("Bloom");
        auto& bloom = graphics.bloom;

        changed |= checkbox("Bloom", &bloom.enabled);
        ImGui::BeginDisabled(!bloom.enabled);
        changed |= slider_float(
            "Bloom strength", &bloom.strength, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp
        );
        changed |= slider_float(
            "Bloom threshold", &bloom.threshold, 0, 4, "%.2f", ImGuiSliderFlags_AlwaysClamp
        );
        control_tip("Brightness needed for a surface to contribute to the glow.");
        changed |= slider_float(
            "Bloom soft knee", &bloom.knee, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp
        );
        control_tip("Softens the transition around the brightness threshold.");
        changed |= slider_float(
            "Bloom spread", &bloom.scatter, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp
        );
        ImGui::EndDisabled();

        // Reset puts back the bloom defaults.
        if (ImGui::Button("Reset bloom")) {
            bloom = {};
            changed = true;
        }

        ImGui::SeparatorText("AgX");
        changed |= checkbox("AgX", &graphics.agx_preview);
        control_tip(
            "Adjusts scene colour and contrast. "
            "HUD colours are unchanged."
        );
        ImGui::BeginDisabled(!graphics.agx_preview);
        changed |= slider_float(
            "Exposure (EV)", &graphics.agx_exposure, -4, 4, "%.2f", ImGuiSliderFlags_AlwaysClamp
        );
        changed |= slider_float(
            "Brightness", &graphics.agx_brightness, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp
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

        changed |= motion_blur_controls(graphics);
    }

    // Materials and water: fur geometry, the ocean and the water simulation.
    if (ImGui::CollapsingHeader("Materials & water")) {
        // The fur geometry is folded away until opened.
        if (ImGui::TreeNode("Ratchet fur geometry")) {
            fur_shell_controls();
            ImGui::TreePop();
        }

        // Only a level whose ocean replaces the horizon has ocean tuning.
        if (enhanced::ocean_replaces_horizon() && ImGui::TreeNode("Ocean")) {
            auto options = enhanced::water_debug_settings();

            ImGui::TextDisabled("Live session overrides of the level profile.");
            ImGui::PushItemWidth(dp(170.f));
            bool changed = checkbox("Baked coastal response", &options.coastal_correction);

            changed |= slider_float(
                "Chop strength", &options.ocean_chop, 0, 4, "%.2fx", ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Fine ripple strength",
                &options.ocean_ripples,
                0,
                4,
                "%.2fx",
                ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Wind direction offset",
                &options.ocean_wind_offset,
                -180,
                180,
                "%.0f deg",
                ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Near mesh radius",
                &options.ocean_near_scale,
                .5f,
                2,
                "%.2fx",
                ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Horizon radius",
                &options.ocean_horizon_scale,
                .5f,
                2,
                "%.2fx",
                ImGuiSliderFlags_AlwaysClamp
            );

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
            ImGui::TreePop();
        }

        // The water simulation is folded away until opened.
        if (ImGui::TreeNode("Water simulation")) {
            water_controls();
            ImGui::TreePop();
        }
    }

    // Diagnostics: views that show what the renderer works with.
    if (ImGui::CollapsingHeader("Diagnostics")) {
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

        // Without a saved choice, the probe view variable decides the starting value.
        bool coverage =
            graphics.probe_coverage.value_or(env::value(env::Var::ProbeView) == "coverage");

        // A change is kept in the settings.
        if (checkbox("Probe coverage", &coverage)) {
            graphics.probe_coverage = coverage;
        }

        // The coverage view gets a key to its colours.
        if (coverage) {
            ImGui::TextDisabled("Cyan: sparse. Green: dense. Magenta: uncovered.");
        }

        changed |= checkbox("Probe spheres", &graphics.probe_spheres);
        changed |= checkbox("Ceiling area lights", &graphics.ceiling_area_lights);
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

        // The probe biases are folded away until opened.
        if (ImGui::TreeNode("Advanced##probe_bias")) {
            changed |= slider_float(
                "Probe normal bias",
                &graphics.probe_normal_bias,
                0,
                2,
                "%.2f units",
                ImGuiSliderFlags_AlwaysClamp
            );
            changed |= slider_float(
                "Probe view bias",
                &graphics.probe_view_bias,
                0,
                2,
                "%.2f units",
                ImGuiSliderFlags_AlwaysClamp
            );
            ImGui::TreePop();
        }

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
    }

    cloud_shadow_controls(graphics);

    // Experimental: work in progress, off by default.
    if (ImGui::CollapsingHeader("Experimental")) {
        ImGui::TextDisabled("Work in progress. Disabled by default.");
        changed |= checkbox("Transparent back faces first", &graphics.transparent_back_faces_first);
        control_tip(
            "Repairs winding where topology or authored normals establish the face direction, "
            "then draws transparent mesh backs before fronts."
        );

        // Atmosphere and fog are folded away until opened.
        if (ImGui::TreeNode("Atmosphere and fog")) {
            const auto profile = shown.picker_level ? shown.picker_level->atmosphere : nullptr;

            ImGui::TextDisabled(
                "%s",
                profile ? "This level defines the defaults. Edits are session only."
                        : "Quality is saved; other controls are session only."
            );
            auto atmosphere = enhanced::atmosphere_settings(profile);

            int quality =
                static_cast<int>(atmosphere.quality.value_or(graphics.volumetric_quality));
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
            edited |= checkbox("Use skybox colour for fog", &atmosphere.skybox_colour);
            control_tip(
                "Samples a blurred sky panorama in each direction for haze and height fog. "
                "Levels without a panorama use their authored fog colour."
            );
            // The slider ranges below are tuning ranges in world units or plain factors.
            edited |= slider_float("Authored haze", &atmosphere.haze, 0, 4);
            edited |= slider_float("Fog range", &atmosphere.distance, 10, 2000, "%.0f units");
            edited |= slider_float("Depth falloff", &atmosphere.depth_falloff, 0, 8, "%.2f");
            control_tip(
                "Thins distant haze and height fog along the view ray. "
                "0 gives the original buildup. Scattered sunlight has its own strength."
            );
            edited |=
                slider_float("Height fog density", &atmosphere.height_density, 0, .1f, "%.4f");
            edited |=
                slider_float("Fog base height", &atmosphere.base_height, -100, 200, "%.1f units");
            edited |= slider_float("Height falloff", &atmosphere.height_falloff, 0, 1, "%.3f");
            edited |= slider_float("Scattered sunlight", &atmosphere.sun_strength, 0, 1);
            edited |= slider_float("Jitter size", &atmosphere.jitter_size, 0, 1);
            control_tip("0 centres sun-shadow samples. 1 spreads them across the full froxel.");
            edited |= slider_float("Scattering directionality", &atmosphere.anisotropy, -.8f, .8f);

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
                        edited |= slider_float("Radius", &volume.centre_radius[3], .1f, 100);
                        edited |= colour_edit("Fog colour", volume.colour_density.data());
                        edited |=
                            slider_float("Density", &volume.colour_density[3], 0, .1f, "%.4f");
                        ImGui::TreePop();
                    }

                    ImGui::PopID();
                }

                ImGui::TreePop();
            }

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

            ImGui::TreePop();
        }
    }

    // Misc holds the lily pads' momentum.
    if (ImGui::CollapsingHeader("Misc")) {
        changed |= slider_float(
            "Lily momentum", &graphics.lily_momentum, 0, 1, "%.2f s", ImGuiSliderFlags_AlwaysClamp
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
    }

    ImGui::PopItemWidth();
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    // A change is saved at once and marked for the window to apply.
    if (changed) {
        settings::save();
        s.settings_changed = true;
    }

    ImGui::End();
}

}  // namespace openrac::frontend::debug_overlay
