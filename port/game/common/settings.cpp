// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The player's settings of settings.h: the file's reader and writer, the presets, the first start's
// choices, and the volume the sound's thread reads.

#include "settings.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>

#include "common/log.h"
#include "fixes.h"
#include "polaris/features/scene/level.h"

namespace openrac::settings {

void Settings::reset_enhanced() {
    const Settings defaults;

    enhanced_graphics = defaults.enhanced_graphics;
    enhanced_shadows = defaults.enhanced_shadows;
    bounced_light = defaults.bounced_light;
    reflection_probes = defaults.reflection_probes;
    modern_water = defaults.modern_water;
    shadow_quality = defaults.shadow_quality;
    shadow_filter = defaults.shadow_filter;
    early_lighting_quality = defaults.early_lighting_quality;
    cloud_shadow_override.reset();
    volumetric_quality = defaults.volumetric_quality;
    nanotech_light = defaults.nanotech_light;
    probe_spheres = defaults.probe_spheres;
    invalid_probe_slots = defaults.invalid_probe_slots;
    probe_coverage.reset();
    ceiling_area_lights = defaults.ceiling_area_lights;
    probe_gi_multiplier = defaults.probe_gi_multiplier;
    probe_normal_bias = defaults.probe_normal_bias;
    probe_view_bias = defaults.probe_view_bias;
    sun_light = defaults.sun_light;
    fill_light = defaults.fill_light;
    fill_light_override.reset();
    shadow_cascade_override.reset();
    gtao = defaults.gtao;
    gtao_settings = defaults.gtao_settings;
    temporal_quality = defaults.temporal_quality;
    bloom = defaults.bloom;
    agx_preview = defaults.agx_preview;
    agx_exposure = defaults.agx_exposure;
    agx_brightness = defaults.agx_brightness;
    motion_blur = defaults.motion_blur;
    motion_blur_settings = defaults.motion_blur_settings;
    motion_blur_strength = defaults.motion_blur_strength;
    lily_momentum = defaults.lily_momentum;
    temporal_sharpness = defaults.temporal_sharpness;
    texture_filter = defaults.texture_filter;
    effects_detail = defaults.effects_detail;
    transparent_back_faces_first = defaults.transparent_back_faces_first;
}

namespace {
// What a preset sets. The rest of Enhanced graphics costs little or is a matter of taste.
struct PresetValues {
    // Each is the Settings member of its name or the one it stands for (render_scale,
    // temporal_quality, shadow_quality, shadow_filter, gtao_settings.quality, motion_blur,
    // texture_filter, effects_detail, bounced_light, agx_preview, gtao, modern_water,
    // reflection_probes).
    int render_scale;
    renderer::TemporalQuality temporal;
    renderer::ShadowQuality shadows;
    renderer::ShadowFilter shadow_filter;
    renderer::GtaoQuality occlusion;
    bool motion_blur;
    renderer::TextureFilter textures;
    renderer::render_opt::EffectsDetail detail;
    bool bounced_light;
    bool colour_correction;
    bool ambient_occlusion;
    bool water;
    bool reflections;
};

// Classic, Balanced and Cinematic, in EnhancedPreset's order; render scales in percent. Classic
// draws every pixel with no upscaler and keeps the game's own light and colours, with sun shadows
// and ambient occlusion drawn over the world: without the probes, the world needs no depth
// prepass, and it needs no lighting bake.
constexpr PresetValues kPresets[] = {
    {100,
     renderer::TemporalQuality::Off,
     renderer::ShadowQuality::Medium,
     renderer::ShadowFilter::Soft,
     renderer::GtaoQuality::Low,
     false,
     renderer::TextureFilter::Normal,
     renderer::render_opt::EffectsDetail::Low,
     false,
     false,
     true,
     false,
     false},
    {100,
     renderer::TemporalQuality::Balanced,
     renderer::ShadowQuality::Medium,
     renderer::ShadowFilter::Soft,
     renderer::GtaoQuality::Performance,
     true,
     renderer::TextureFilter::EdgeAware,
     renderer::render_opt::EffectsDetail::Medium,
     true,
     true,
     true,
     true,
     false},
    {100,
     renderer::TemporalQuality::Quality,
     renderer::ShadowQuality::High,
     renderer::ShadowFilter::Soft,
     renderer::GtaoQuality::Performance,
     true,
     renderer::TextureFilter::EdgeAware,
     renderer::render_opt::EffectsDetail::High,
     true,
     true,
     true,
     true,
     true},
};

// Returns whether `settings` has the preset's options other than the render scale and detail.
bool matches_preset_quality(const Settings& settings, const PresetValues& values) {
    return settings.temporal_quality == values.temporal && settings.shadow_quality == values.shadows
           && settings.shadow_filter == values.shadow_filter
           && settings.gtao_settings.quality == values.occlusion
           && settings.motion_blur == values.motion_blur
           && settings.texture_filter == values.textures
           && settings.bounced_light == values.bounced_light
           && settings.agx_preview == values.colour_correction
           && settings.gtao == values.ambient_occlusion && settings.modern_water == values.water
           && settings.reflection_probes == values.reflections;
}

// The options of the presets a file from before effects_detail could hold (Low, Medium and High,
// before Classic, Balanced and Cinematic), with the detail each stood for.
struct OlderPreset {
    renderer::TemporalQuality temporal;
    renderer::ShadowQuality shadows;
    renderer::ShadowFilter shadow_filter;
    renderer::GtaoQuality occlusion;
    bool motion_blur;
    renderer::TextureFilter textures;
    renderer::render_opt::EffectsDetail detail;
};

constexpr OlderPreset kOlderPresets[] = {
    {renderer::TemporalQuality::Performance,
     renderer::ShadowQuality::Low,
     renderer::ShadowFilter::Fast,
     renderer::GtaoQuality::Low,
     false,
     renderer::TextureFilter::Normal,
     renderer::render_opt::EffectsDetail::Low},
    {renderer::TemporalQuality::Balanced,
     renderer::ShadowQuality::Medium,
     renderer::ShadowFilter::Soft,
     renderer::GtaoQuality::Performance,
     true,
     renderer::TextureFilter::EdgeAware,
     renderer::render_opt::EffectsDetail::Medium},
    {renderer::TemporalQuality::Quality,
     renderer::ShadowQuality::High,
     renderer::ShadowFilter::Soft,
     renderer::GtaoQuality::Performance,
     true,
     renderer::TextureFilter::EdgeAware,
     renderer::render_opt::EffectsDetail::High},
};

// Returns whether `settings` has the older preset's options.
bool matches_older_preset(const Settings& settings, const OlderPreset& values) {
    return settings.temporal_quality == values.temporal && settings.shadow_quality == values.shadows
           && settings.shadow_filter == values.shadow_filter
           && settings.gtao_settings.quality == values.occlusion
           && settings.motion_blur == values.motion_blur
           && settings.texture_filter == values.textures;
}
}  // namespace

void Settings::apply_enhanced_preset(EnhancedPreset preset) {
    // Custom is a mix the player made, with no values of its own to apply.
    if (preset == EnhancedPreset::Custom) {
        return;
    }

    const PresetValues& values = kPresets[static_cast<int>(preset)];

    render_scale = values.render_scale;
    temporal_quality = values.temporal;
    shadow_quality = values.shadows;
    shadow_filter = values.shadow_filter;
    gtao_settings.quality = values.occlusion;
    motion_blur = values.motion_blur;
    texture_filter = values.textures;
    effects_detail = values.detail;
    bounced_light = values.bounced_light;
    agx_preview = values.colour_correction;
    gtao = values.ambient_occlusion;
    modern_water = values.water;
    reflection_probes = values.reflections;

    if (preset == EnhancedPreset::Classic) {
        draw_distance = 100;
    }

    early_lighting_quality = renderer::EarlyLightingQuality::Normal;
}

EnhancedPreset Settings::enhanced_preset() const {
    // Every preset sets early lighting to Normal, so any other quality is a mix of the player's.
    if (early_lighting_quality != renderer::EarlyLightingQuality::Normal) {
        return EnhancedPreset::Custom;
    }

    // The first preset whose options all match names the mix.
    for (int n = 0; n < static_cast<int>(EnhancedPreset::Custom); ++n) {
        const PresetValues& values = kPresets[n];

        // A preset matches only when every option it sets is as it sets it.
        const bool distance_matches =
            n != static_cast<int>(EnhancedPreset::Classic) || original_draw_distance();

        if (render_scale == values.render_scale && effects_detail == values.detail
            && distance_matches && matches_preset_quality(*this, values)) {
            return static_cast<EnhancedPreset>(n);
        }
    }

    return EnhancedPreset::Custom;
}

std::optional<std::array<float, 3>> DirectionalLightSettings::travel_direction() const {
    // Without an override the level's direction stands.
    if (!direction_override) {
        return std::nullopt;
    }

    constexpr float kRadiansPerDegree = 3.14159265358979323846f / 180.f;
    const float az = azimuth * kRadiansPerDegree;
    const float el = elevation * kRadiansPerDegree;

    // The shader and shadow renderer use ray travel, opposite the source direction.
    return std::array<float, 3>{
        -std::cos(el) * std::cos(az), -std::cos(el) * std::sin(az), -std::sin(el)
    };
}

scene::DirectionalLightDefaults DirectionalLightSettings::resolve(
    const scene::DirectionalLightDefaults& defaults
) const {
    auto result = defaults;

    // Each part the player set replaces the level's; the rest stays the level's.
    if (auto direction = travel_direction()) {
        result.direction = direction;
    }

    // A shadow reach of the player's replaces the level's.
    if (shadow_distance) {
        result.shadow_distance = shadow_distance;
    }

    // The player's own colour takes the intensity as given; otherwise it scales the level's.
    if (colour_override) {
        result.colour = colour;
        result.intensity = intensity;
    } else {
        result.intensity = std::min(
            intensity * defaults.intensity, scene::DirectionalLightDefaults::kMaxIntensity
        );
    }

    return result;
}

scene::DirectionalLightDefaults fill_light_defaults(const scene::LevelData& level) {
    auto defaults = level.directional_lights[1];

    // A level without a fill light gets a default direction and colour for a fill the player adds.
    if (!level.fill_light) {
        // A manual fill starts with a visible, soft light even without a secondary light set.
        defaults.direction =
            defaults.direction.value_or(renderer::Vec3{-0.70710678f, 0, -0.70710678f});
        defaults.colour = defaults.colour.value_or(renderer::Vec3{0.25f, 0.25f, 0.25f});
    }

    return defaults;
}

renderer::DirectionalShadowCascades Settings::shadow_cascades(const scene::LevelData* level) const {
    const bool level_fill = level && level->fill_light;
    const bool fill_enabled = fill_light_enabled(level_fill);

    auto defaults = level_fill || fill_enabled ? renderer::DirectionalShadowCascades{2, 1}
                                               : renderer::DirectionalShadowCascades{};

    if (level && level->directional_shadow_cascades) {
        defaults = *level->directional_shadow_cascades;
    }

    auto cascades = shadow_cascade_override.value_or(defaults).bounded();

    // A fill light that is off casts no shadows, whatever the override says.
    if (!fill_enabled) {
        cascades.fill = 0;
    }

    return cascades;
}

std::string Settings::directional_lights_json(const scene::LevelData& level) const {
    const bool enabled = fill_light_enabled(level.fill_light);
    auto result = std::format("{{\n  \"version\": 1,\n  \"fill_light\": {},", enabled);

    if (level.ship_shadows != enabled) {
        result += std::format("\n  \"ship_shadows\": {},", level.ship_shadows);
    }

    if (shadow_cascade_override || level.directional_shadow_cascades) {
        const auto cascades = shadow_cascades(&level);

        result += std::format(
            "\n  \"shadow_cascades\": {{\"main\": {}, \"fill\": {}}},", cascades.main, cascades.fill
        );
    }

    // Adds one light's object to the JSON; called right below, once per light.
    const auto append = [&](std::string_view name, const scene::DirectionalLightDefaults& light) {
        result += std::format("\n  \"{}\": {{\n    \"intensity\": {}", name, light.intensity);
        // Adds a colour or direction member; called right below, once per member.
        const auto append_vector = [&](std::string_view key, const auto& vector) {
            // A part the light does not set is left out.
            if (vector) {
                const auto& [x, y, z] = *vector;
                result += std::format(",\n    \"{}\": [{}, {}, {}]", key, x, y, z);
            }
        };
        append_vector("colour", light.colour);
        append_vector("direction", light.direction);

        // An unset reach is left out, so the level's stands.
        if (light.shadow_distance) {
            result += std::format(",\n    \"shadow_distance\": {}", *light.shadow_distance);
        }

        result += "\n  }";
    };
    append("main", sun_light.resolve(level.directional_lights[0]));
    result += ',';
    append("fill", fill_light.resolve(fill_light_defaults(level)));

    return result + "\n}\n";
}

namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the settings' free functions carry no state pointer (11.4)

// The settings in use (get()). Not guarded: the sound's thread reads only the atomics below.
Settings g_settings;
std::atomic<float> g_gain{1.0f};  // g_settings.volume, read by the sound's thread
std::atomic<bool> g_muted{false};
std::atomic<bool> g_quiet{false};  // set_quiet: photo mode's ticks
// The file load() read and save() writes; empty when there is none.
std::filesystem::path g_file;
// The file's time when the port last read or wrote it (reread_keyboard_mouse).
std::optional<std::filesystem::file_time_type> g_file_seen;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the settings file's last write time; none when it cannot be read.
std::optional<std::filesystem::file_time_type> file_time() {
    std::error_code e;
    const auto t = std::filesystem::last_write_time(g_file, e);

    // A file that cannot be read has no time to compare.
    return e ? std::nullopt : std::optional(t);
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the settings' free functions carry no state pointer (11.4)

bool g_display_mode_in_file = false;   // the file load() read said display_mode or fullscreen
bool g_msaa_in_file = false;           // the file load() read said msaa
bool g_draw_distance_in_file = false;  // the file load() read said draw_distance

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Individual fields edited by the Enhanced developer window, including the preset reset.
// Keep nested settings separate so a player's ordinary quality change can still be saved while
// temporary developer tuning of another field in the same group is active.
auto developer_fields(Settings& s) {
    return std::tie(
        s.render_scale,
        s.draw_distance,
        s.enhanced_graphics,
        s.bounced_light,
        s.reflection_probes,
        s.modern_water,
        s.cloud_shadow_override,
        s.enhanced_shadows,
        s.shadow_quality,
        s.shadow_filter,
        s.early_lighting_quality,
        s.volumetric_quality,
        s.nanotech_light.enabled,
        s.nanotech_light.colour,
        s.nanotech_light.brightness,
        s.nanotech_light.range,
        s.probe_spheres,
        s.invalid_probe_slots,
        s.probe_coverage,
        s.medial_axis_debug,
        s.ceiling_area_lights,
        s.environment_probe_debug,
        s.probe_gi_multiplier,
        s.transparent_back_faces_first,
        s.probe_normal_bias,
        s.probe_view_bias,
        s.sun_light.direction_override,
        s.sun_light.azimuth,
        s.sun_light.elevation,
        s.sun_light.colour_override,
        s.sun_light.colour,
        s.sun_light.intensity,
        s.sun_light.shadow_distance,
        s.fill_light.direction_override,
        s.fill_light.azimuth,
        s.fill_light.elevation,
        s.fill_light.colour_override,
        s.fill_light.colour,
        s.fill_light.intensity,
        s.fill_light.shadow_distance,
        s.fill_light_override,
        s.shadow_cascade_override,
        s.gtao,
        s.gtao_settings.quality,
        s.gtao_settings.slices,
        s.gtao_settings.steps,
        s.gtao_settings.half_resolution,
        s.gtao_settings.hi_z,
        s.gtao_settings.radius,
        s.gtao_settings.strength,
        s.temporal_quality,
        s.bloom.enabled,
        s.bloom.strength,
        s.bloom.threshold,
        s.bloom.knee,
        s.bloom.scatter,
        s.agx_preview,
        s.agx_exposure,
        s.agx_brightness,
        s.motion_blur,
        s.motion_blur_settings.max_radius,
        s.motion_blur_settings.samples,
        s.motion_blur_settings.min_motion,
        s.motion_blur_settings.spread,
        s.motion_blur_settings.depth_tolerance,
        s.motion_blur_settings.cutscene_multiplier,
        s.motion_blur_settings.quality,
        s.motion_blur_strength,
        s.lily_momentum,
        s.temporal_sharpness,
        s.texture_filter,
        s.effects_detail
    );
}

auto developer_values(Settings& s) {
    return std::apply(
        [](const auto&... fields) { return std::make_tuple(fields...); }, developer_fields(s)
    );
}

using DeveloperValues = decltype(developer_values(std::declval<Settings&>()));
constexpr auto kDeveloperFieldCount = std::tuple_size_v<DeveloperValues>;

struct DeveloperEdits {
    DeveloperValues before, original, applied;
    std::array<bool, kDeveloperFieldCount> overridden{};
};

// On the window/game thread, all developer overrides are scoped to the currently loaded level.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
DeveloperEdits g_developer_edits;

template <typename Function, std::size_t... I>
void developer_each(Function function, std::index_sequence<I...>) {
    (function(std::integral_constant<std::size_t, I>{}), ...);
}

// Restore only still-active edits. Another settings control can change the same field normally;
// that new choice is then persistent and supersedes the developer override.
bool restore_developer_fields(Settings& settings, bool update_tracking = true) {
    auto refs = developer_fields(settings);
    bool changed = false;

    developer_each(
        [&](auto index) {
            constexpr std::size_t i = decltype(index)::value;

            if (!g_developer_edits.overridden[i]) {
                return;
            }
            auto& field = std::get<i>(refs);

            if (field == std::get<i>(g_developer_edits.applied)) {
                field = std::get<i>(g_developer_edits.original);
                changed = true;
            } else if (update_tracking) {
                g_developer_edits.overridden[i] = false;
            }
        },
        std::make_index_sequence<kDeveloperFieldCount>{}
    );

    return changed;
}

// How far from 0 a game's option in the file may be (game_option): no option a game keeps comes
// near it (rac1's volumes go to 0x400), and a hand-edited number past it is reported.
constexpr int kGameOptionLimit = 1'000'000;

// The names in the file, by value.
constexpr const char* kDisplayMode[] = {"windowed", "borderless"};
constexpr const char* kAspect[] = {"4:3", "16:10", "16:9", "21:9", "32:9", "window", "custom"};
constexpr const char* kHud[] = {"centre", "edges"};
constexpr const char* kPictureBars[] = {"black", "blurred"};
constexpr const char* kGtaoQuality[] = {"low", "performance", "quality"};
constexpr const char* kBlurQuality[] = {"performance", "quality"};
constexpr const char* kTextureFilter[] = {"normal", "edge-aware"};
constexpr const char* kEffectsDetail[] = {"low", "medium", "high"};
constexpr const char* kVSync[] = {"off", "on", "adaptive"};
constexpr const char* kFpsPlaces[] = {"top_left", "top_right", "bottom_left", "bottom_right"};

// Returns `s` without the white space at its ends.
std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");

    // A line of white space alone is empty.
    if (first == std::string::npos) {
        return {};
    }

    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// Reads `value` as one of `names` into the enum `out`, whose values follow the names' order. False,
// with `out` unchanged, for a word not in the list.
template <typename E, std::size_t N>
bool parse(const std::string& value, const char* const (&names)[N], E& out) {
    // The name's place in the list is the enum's value.
    for (std::size_t i = 0; i < N; ++i) {
        // Names match exactly, case included.
        if (value == names[i]) {
            out = static_cast<E>(i);
            return true;
        }
    }

    return false;
}

// Reads a yes or no word into `out`. False, with `out` unchanged, for another word.
bool parse_bool(const std::string& value, bool& out) {
    // The file writes 1 and 0; the words are for a hand-edited file.
    if (value == "1" || value == "true" || value == "on" || value == "yes") {
        out = true;
        return true;
    }

    // The same words for no.
    if (value == "0" || value == "false" || value == "off" || value == "no") {
        out = false;
        return true;
    }

    return false;
}

// A whole number within [low, high], with nothing after it.
bool parse_int(const std::string& value, int low, int high, int& out) {
    int number = 0;
    char after = 0;

    // A second field read means text after the number, which makes the value wrong.
    if (std::sscanf(value.c_str(), "%d%c", &number, &after) != 1 || number < low || number > high) {
        return false;
    }

    out = number;

    return true;
}

// Reads a finite number within [low, high], with nothing after it, into `out`.
bool parse_float(const std::string& value, float low, float high, float& out) {
    float number = 0.0f;
    char after = 0;

    // Text after the number, a NaN or infinity, or a number out of range makes the value wrong.
    if (std::sscanf(value.c_str(), "%f%c", &number, &after) != 1 || !std::isfinite(number)
        || number < low || number > high) {
        return false;
    }

    out = number;

    return true;
}

// Reads a directional light's shadow_distance, a distance or "level" for the level's own, into
// `light`. False for a value out of the renderer's range.
bool parse_shadow_distance(const std::string& value, DirectionalLightSettings& light) {
    // "level" clears the player's reach.
    if (value == "level") {
        light.shadow_distance.reset();
        return true;
    }

    float distance = 0.0f;

    // A reach outside the renderer's range is wrong.
    if (!parse_float(
            value,
            renderer::kMinDirectionalShadowDistance,
            renderer::kMaxDirectionalShadowDistance,
            distance
        )) {
        return false;
    }

    light.shadow_distance = distance;

    return true;
}

// Reads one key of a directional light (`key` without its sun_ or fill_ prefix) into `light`.
// False for a key it does not know or a value out of range.
bool parse_directional_light(
    std::string_view key, const std::string& value, DirectionalLightSettings& light
) {
    // Each key below is one member; the ranges are the menu's.
    if (key == "direction_override") {
        return parse_bool(value, light.direction_override);
    }

    // Azimuth is in degrees around the up axis.
    if (key == "azimuth") {
        return parse_float(value, -180.f, 180.f, light.azimuth);
    }

    // Elevation is in degrees above the horizon.
    if (key == "elevation") {
        return parse_float(value, -90.f, 90.f, light.elevation);
    }

    // Whether the colour replaces the level's.
    if (key == "colour_override") {
        return parse_bool(value, light.colour_override);
    }

    // Intensity is a factor up to the most a light may be.
    if (key == "intensity") {
        return parse_float(value, 0.f, DirectionalLightSettings::kMaxIntensity, light.intensity);
    }

    // The shadow reach is a distance, or "level" for the level's own.
    if (key == "shadow_distance") {
        return parse_shadow_distance(value, light);
    }

    constexpr std::array kChannels{"colour_r", "colour_g", "colour_b"};

    // The colour's three channels, each 0 to 1.
    for (std::size_t i = 0; i < kChannels.size(); ++i) {
        // The channel's place in the list is its index in the colour.
        if (key == kChannels[i]) {
            return parse_float(value, 0.f, 1.f, light.colour[i]);
        }
    }

    return false;
}

// Writes a directional light's keys, each behind `prefix` and an underscore.
void write_directional_light(
    std::ostream& out, std::string_view prefix, const DirectionalLightSettings& light
) {
    out << prefix << "_direction_override = " << (light.direction_override ? 1 : 0) << "\n"
        << prefix << "_azimuth = " << light.azimuth << "\n"
        << prefix << "_elevation = " << light.elevation << "\n"
        << prefix << "_colour_override = " << (light.colour_override ? 1 : 0) << "\n"
        << prefix << "_colour_r = " << light.colour[0] << "\n"
        << prefix << "_colour_g = " << light.colour[1] << "\n"
        << prefix << "_colour_b = " << light.colour[2] << "\n"
        << prefix << "_intensity = " << light.intensity << "\n";
    out << prefix << "_shadow_distance = ";

    // An unset reach is written as "level", the word that reads back as unset.
    if (light.shadow_distance) {
        out << *light.shadow_distance;
    } else {
        out << "level";
    }

    out << '\n';
}

// Two whole numbers with `between` between them ("1920x1080", "64:27"), each at least 1.
bool parse_pair(const std::string& value, char between, int& a, int& b) {
    int first = 0;
    int second = 0;
    char sep = 0;
    char after = 0;

    // Exactly two numbers and the separator; 100000 is far past any window or shape a file holds.
    if (std::sscanf(value.c_str(), "%d%c%d%c", &first, &sep, &second, &after) != 3 || sep != between
        || first < 1 || second < 1 || first > 100000 || second > 100000) {
        return false;
    }

    a = first;
    b = second;

    return true;
}

// One of a list's numbers ("off" is 1: a sample a pixel, no anisotropy).
template <std::size_t N>
bool parse_listed(const std::string& value, const int (&list)[N], int& out) {
    int number = 0;

    // "off" is the list's 1; any other value must be a number, 1000 past every list's largest.
    if (value == "off") {
        number = 1;
    } else if (!parse_int(value, 0, 1000, number)) {
        return false;
    }

    // 0 is "off" too, unless the list has it (Draw distance's Unlimited)
    if (number == 0 && std::find(std::begin(list), std::end(list), 0) == std::end(list)) {
        number = 1;
    }

    // Only the list's own numbers are valid.
    if (std::find(std::begin(list), std::end(list), number) == std::end(list)) {
        return false;
    }

    out = number;

    return true;
}

// A whole number from a list's first to its last (any between, not only the list's own).
bool parse_within(const std::string& value, std::span<const int> list, int& out) {
    return parse_int(value, list.front(), list.back(), out);
}

// frame_rate: a name, or a number of frames a second (any within the limits, not only the ones the
// options page offers: a display's own rate, say).
bool parse_frame_rate(const std::string& value, Settings& s) {
    // The three named rates first; any other value must be a cap in frames a second.
    if (value == "original") {
        s.frame_rate = FrameRate::Original;
    } else if (value == "display") {
        s.frame_rate = FrameRate::Display;
    } else if (value == "unlimited") {
        s.frame_rate = FrameRate::Unlimited;
    } else if (parse_int(value, kFrameCapMin, kFrameCapMax, s.frame_cap)) {
        s.frame_rate = FrameRate::Capped;
    } else {
        return false;
    }

    return true;
}

// Returns the frame rate as the file writes it, the words parse_frame_rate reads.
std::string frame_rate_value(const Settings& s) {
    // Each rate's word; a capped rate is its number.
    switch (s.frame_rate) {
        case FrameRate::Original:
            return "original";
        case FrameRate::Capped:
            return std::to_string(s.frame_cap);
        case FrameRate::Unlimited:
            return "unlimited";
        // Display is the default, written below.
        case FrameRate::Display:
        case FrameRate::Count:
            break;
    }

    return "display";
}

// The game fixes switched off, for the summary: ", as the console: fix_a, fix_b", or nothing.
std::string fixes_off() {
    std::string off;

    // Only fixes the player switched off are named.
    for (int i = 0; i < fixes::count(); ++i) {
        // The first one off brings the lead-in, the rest a comma.
        if (!fixes::on(i)) {
            off += (off.empty() ? ", as the console: " : ", ") + std::string(fixes::fix(i).key);
        }
    }

    return off;
}

// Returns the gain the sound's thread is to use: 0 while muted or quiet, else the volume over 100.
float gain_now() {
    // Muting and quiet both hold the gain at 0, whatever the volume.
    return g_muted || g_quiet ? 0.0f : static_cast<float>(g_settings.volume) / 100.0f;
}

// What load() saw of the keys an older file lacks or has, for the steps after the last line.
struct FileKeys {
    // A file from before `vsync` was a key of its own: a frame waited for the display only at the
    // "display" frame rate, and so it does until the player says otherwise.
    bool has_vsync = false;
    bool has_menu_button = false;  // menu_button read: an older menu_bar_button does not count
    bool has_frame_rate = false;
    bool has_effects_detail = false;     // a file from before it follows the preset it matches
    bool has_reflection_probes = false;  // a file from before it had them with bounced light
    // A file from before the strafe was a mod: its `strafe` or `lock_strafe` is left out, and said
    // once.
    bool old_strafe = false;
    // Going Commando's older `cutscene_widescreen`: 0 kept the wide view, as expanded_cutscenes does.
    bool old_cutscene_widescreen = true;
    bool has_expanded_cutscenes = false;
};

// Reads one line's `key` and `value` into `s`, and notes in `seen` the keys an older file lacks or
// has. Returns false when the value is not one the port can read; an unknown key is skipped.
// NOLINTNEXTLINE(readability-function-size): a flat table of the file's keys, one branch each
bool read_key(const std::string& key, const std::string& value, Settings& s, FileKeys& seen) {
    bool known = true;

    // Each key sets its member; a range is what a file may hold, and a value outside it is
    // reported below.
    if (key == "display_mode") {
        known = parse(value, kDisplayMode, s.display_mode);

        // The exclusive full screen the port had once: borderless now.
        if (value == "fullscreen") {
            s.display_mode = DisplayMode::Borderless;
            known = true;
        }
    } else if (key == "fullscreen") {
        // The key display_mode replaced: a window covering the desktop, or not. A file that
        // has both is the newer one's.
        bool on = false;

        known = parse_bool(value, on);

        // Only a window turns borderless; a mode display_mode already set stays.
        if (known && on && s.display_mode == DisplayMode::Windowed) {
            s.display_mode = DisplayMode::Borderless;
        }
    } else if (key == "monitor") {
        known = parse_int(value, 0, 64, s.monitor);
        // NOLINTNEXTLINE(bugprone-branch-clone): each key read and dropped keeps its own empty branch and the comment that says why
    } else if (key == "resolution") {
        // Exclusive full screen's display mode, which the port no longer has: read, unused.
    } else if (key == "movie_standard_aspect") {
        // Movies in 4:3, which the port no longer has (movies fill the picture): read, unused.
    } else if (key == "window_size") {
        known = parse_pair(value, 'x', s.window_width, s.window_height);
    } else if (key == "aspect") {
        known = parse(value, kAspect, s.aspect);
    } else if (key == "aspect_custom") {
        known = parse_pair(value, ':', s.aspect_custom_x, s.aspect_custom_y);
    } else if (key == "hud_place") {
        known = parse(value, kHud, s.hud);
    } else if (key == "hud") {
        // Until the edges became the default, every save wrote this key, so its "centre" says
        // nothing about what the player wants: read, unused.
    } else if (key == "picture_bars") {
        known = parse(value, kPictureBars, s.picture_bars);
    } else if (key == "gameplay_fov") {
        known = parse_int(value, kMinGameplayFov, kMaxGameplayFov, s.gameplay_fov);
        // Snap preferences saved before the slider used five-point steps.
        s.gameplay_fov =
            (s.gameplay_fov + kGameplayFovStep / 2) / kGameplayFovStep * kGameplayFovStep;
    } else if (key == "render_scale") {
        known = parse_int(value, 25, 400, s.render_scale);
    } else if (key == "msaa") {
        g_msaa_in_file = true;
        known = parse_listed(value, kSampleCounts, s.msaa);
    } else if (key == "enhanced_rendering") {
        known = parse_bool(value, s.enhanced_rendering);
    } else if (key == "live_map_backdrop") {
        known = parse_bool(value, s.live_map_backdrop);
    } else if (key == "enhanced_graphics") {
        known = parse_bool(value, s.enhanced_graphics);
    } else if (key == "volumetric_quality") {
        known = parse(
            value == "low" ? "medium" : value,
            renderer::kVolumetricQualityKeys,
            s.volumetric_quality
        );
    } else if (key == "shadow_quality") {
        known = parse(value, renderer::kShadowQualityKeys, s.shadow_quality);
    } else if (key == "shadow_filter") {
        known = parse(value, renderer::kShadowFilterKeys, s.shadow_filter);
    } else if (key == "enhanced_shadows") {
        known = parse_bool(value, s.enhanced_shadows);
    } else if (key == "bounced_light") {
        known = parse_bool(value, s.bounced_light);
    } else if (key == "reflection_probes") {
        known = parse_bool(value, s.reflection_probes);
        seen.has_reflection_probes = true;
    } else if (key == "modern_water") {
        known = parse_bool(value, s.modern_water);
    } else if (key == "texture_pack") {
        known = parse_bool(value, s.texture_pack);
    } else if (key == "own_texture_pack") {
        known = parse_bool(value, s.own_texture_pack);
    } else if (key == "pcsx2_pack_background") {
        known = parse_bool(value, s.pcsx2_pack_background);
    } else if (key == "pcsx2_pack_precache") {
        known = parse_bool(value, s.pcsx2_pack_precache);
    } else if (key == "rim_light" || key == "rim_shadow_lift" || key == "rim_lift_exponent"
               || key == "rim_lift_max_gain" || key == "rim_light_strength"
               || key == "rim_light_falloff") {
        // Read and ignored: enhanced mode uses the built-in rim lighting.
        known = true;
    } else if (key == "probe_lighting") {
        // Read and ignored: probe lighting follows enhanced graphics.
        bool ignored = true;

        known = parse_bool(value, ignored);
    } else if (key == "probe_spheres") {
        known = parse_bool(value, s.probe_spheres);
    } else if (key == "medial_axis_debug") {
        known = parse_bool(value, s.medial_axis_debug);
    } else if (key == "ceiling_area_lights") {
        known = parse_bool(value, s.ceiling_area_lights);
    } else if (key == "environment_probe_debug") {
        known = parse_bool(value, s.environment_probe_debug);
    } else if (key == "probe_normal_bias") {
        known = parse_float(value, 0.0f, 2.0f, s.probe_normal_bias);
    } else if (key == "probe_view_bias") {
        known = parse_float(value, 0.0f, 2.0f, s.probe_view_bias);
    } else if (key == "nanotech_light") {
        known = parse_bool(value, s.nanotech_light.enabled);
    } else if (key == "nanotech_light_red") {
        known = parse_float(value, 0.0f, 1.0f, s.nanotech_light.colour[0]);
    } else if (key == "nanotech_light_green") {
        known = parse_float(value, 0.0f, 1.0f, s.nanotech_light.colour[1]);
    } else if (key == "nanotech_light_blue") {
        known = parse_float(value, 0.0f, 1.0f, s.nanotech_light.colour[2]);
    } else if (key == "nanotech_light_brightness") {
        known = parse_float(value, 0.0f, 8.0f, s.nanotech_light.brightness);
    } else if (key == "nanotech_light_range") {
        known = parse_float(value, 0.1f, 12.0f, s.nanotech_light.range);
    } else if (key == "probe_gi_multiplier") {
        known = parse_float(value, 0.0f, 5.0f, s.probe_gi_multiplier);
    } else if (key.starts_with("sun_") || key.starts_with("fill_")) {
        const bool sun = key.starts_with("sun_");

        // 4 and 5 are the lengths of "sun_" and "fill_", left off the light's key.
        known = parse_directional_light(
            std::string_view(key).substr(sun ? 4 : 5), value, sun ? s.sun_light : s.fill_light
        );
    } else if (key == "gtao") {
        known = parse_bool(value, s.gtao);
    } else if (key == "gtao_quality") {
        known = parse(value, kGtaoQuality, s.gtao_settings.quality);
    } else if (key == "gtao_slices") {
        known = parse_int(value, 1, 12, s.gtao_settings.slices);
    } else if (key == "gtao_steps") {
        known = parse_int(value, 4, 24, s.gtao_settings.steps);
    } else if (key == "gtao_half_resolution") {
        known = parse_bool(value, s.gtao_settings.half_resolution);
    } else if (key == "gtao_hi_z") {
        known = parse_bool(value, s.gtao_settings.hi_z);
    } else if (key == "gtao_radius") {
        known = parse_float(value, 0.05f, 8.0f, s.gtao_settings.radius);
    } else if (key == "gtao_strength") {
        known = parse_float(value, 0.0f, 3.0f, s.gtao_settings.strength);
    } else if (key == "temporal_quality") {
        known = parse(value, renderer::kTemporalKeys, s.temporal_quality);
    } else if (key == "bloom_enabled") {
        known = parse_bool(value, s.bloom.enabled);
    } else if (key == "bloom_strength") {
        known = parse_float(value, 0.0f, 1.0f, s.bloom.strength);
    } else if (key == "bloom_threshold") {
        known = parse_float(value, 0.0f, 4.0f, s.bloom.threshold);
    } else if (key == "bloom_knee") {
        known = parse_float(value, 0.0f, 1.0f, s.bloom.knee);
    } else if (key == "bloom_scatter") {
        known = parse_float(value, 0.0f, 1.0f, s.bloom.scatter);
    } else if (key == "agx_preview") {
        known = parse_bool(value, s.agx_preview);
    } else if (key == "agx_exposure") {
        known = parse_float(value, -4.0f, 4.0f, s.agx_exposure);
    } else if (key == "agx_brightness") {
        known = parse_float(value, 0.0f, 1.0f, s.agx_brightness);
    } else if (key == "motion_blur") {
        known = parse_bool(value, s.motion_blur);
    } else if (key == "lily_momentum") {
        known = parse_float(value, 0.0f, 1.0f, s.lily_momentum);
    } else if (key == "motion_blur_strength") {
        known = parse_float(value, 0.0f, 1.0f, s.motion_blur_strength);
    } else if (key == "motion_blur_quality") {
        known = parse(value, kBlurQuality, s.motion_blur_settings.quality);
    } else if (key == "motion_blur_radius") {
        known = parse_int(value, 1, 128, s.motion_blur_settings.max_radius);
    } else if (key == "motion_blur_samples") {
        known = parse_int(value, 8, 64, s.motion_blur_settings.samples);
    } else if (key == "motion_blur_min_motion") {
        known = parse_float(value, 0.1f, 4.0f, s.motion_blur_settings.min_motion);
    } else if (key == "motion_blur_spread") {
        known = parse_float(value, 0.0f, 1.0f, s.motion_blur_settings.spread);
    } else if (key == "motion_blur_depth_tolerance") {
        known = parse_float(value, 0.001f, 0.05f, s.motion_blur_settings.depth_tolerance);
    } else if (key == "motion_blur_cutscene_multiplier") {
        known = parse_float(value, 0.0f, 2.0f, s.motion_blur_settings.cutscene_multiplier);
    } else if (key == "temporal_sharpness") {
        known = parse_float(value, 0.0f, 1.0f, s.temporal_sharpness);
    } else if (key == "texture_filter") {
        known = parse(value, kTextureFilter, s.texture_filter);
    } else if (key == "effects_detail") {
        seen.has_effects_detail = true;
        known = parse(value, kEffectsDetail, s.effects_detail);
    } else if (key == "transparent_back_faces_first") {
        known = parse_bool(value, s.transparent_back_faces_first);
    } else if (key == "early_lighting_quality") {
        known = parse(value, renderer::kEarlyLightingQualityKeys, s.early_lighting_quality);
    } else if (key == "anisotropy") {
        // "auto" is 0, the mode's own default.
        if (value == "auto") {
            s.anisotropy = 0;
        } else {
            known = parse_listed(value, kAnisotropies, s.anisotropy);
        }
    } else if (key == "hdr") {
        known = parse(value, hdr::kModeKeys, s.hdr);
    } else if (key == "hdr_paper_white") {
        known = parse_int(value, 0, hdr::kPaperWhiteMax, s.hdr_paper_white);
    } else if (key == "hdr_peak") {
        known = parse_int(value, 0, hdr::kPeakMax, s.hdr_peak);
    } else if (key == "hdr_highlights") {
        known = parse_int(value, 0, 100, s.hdr_highlights);
    } else if (key == "hdr_sdr_hue") {
        known = parse_int(value, 0, 100, s.hdr_sdr_hue);
    } else if (key == "hdr_sdr_chroma") {
        known = parse_int(value, 0, 100, s.hdr_sdr_chroma);
    } else if (key == "hdr_blowout") {
        known = parse_int(value, 0, 100, s.hdr_blowout);
    } else if (key == "menu_size") {
        known = parse_int(value, kMenuSizeMin, kMenuSizeMax, s.menu_size);
    } else if (key == "vsync") {
        known = parse(value, kVSync, s.vsync);
        seen.has_vsync = seen.has_vsync || known;
    } else if (key == "frame_rate") {
        known = parse_frame_rate(value, s);
        seen.has_frame_rate = seen.has_frame_rate || known;
    } else if (key == "gpu_breadcrumbs") {
        known = parse_bool(value, s.gpu_breadcrumbs);
    } else if (key == "show_fps") {
        bool enabled = false;

        // Existing files also accept boolean words for the original counter.
        if (value == "2") {
            s.show_fps = FrameCounter::Timings;
        } else if (parse_bool(value, enabled)) {
            s.show_fps = enabled ? FrameCounter::Basic : FrameCounter::Off;
        } else {
            known = false;
        }
    } else if (key == "fps_place") {
        known = parse(value, kFpsPlaces, s.fps_place);
    } else if (key == "menu_bar") {
        // An older port's switch for the menu bar, which is always there now: read and dropped.
    } else if (key == "menu_bar_key") {
        // Any key name SDL knows; the overlay uses the default for one it does not.
        known = !value.empty();

        // An empty name keeps the default.
        if (known) {
            s.menu_bar_key = value;
        }
    } else if (key == "texture_pack_key") {
        known = !value.empty();

        // An empty name keeps the default.
        if (known) {
            s.texture_pack_key = value;
        }
    } else if (key == "menu_button") {
        // Any button name SDL knows, or "none"; the overlay uses the default for another.
        known = !value.empty();

        // An empty name keeps the default, and lets an older menu_bar_button count.
        if (known) {
            s.menu_bar_button = value;
            seen.has_menu_button = true;
        }
    } else if (key == "menu_bar_button") {
        // An older port's key, whose default was L3 (the game's own button): a player's other
        // pick carries over, L3 becomes Start+Select. menu_button wins over it.
        if (!seen.has_menu_button && !value.empty() && value != "leftstick") {
            s.menu_bar_button = value;
        }
    } else if (key == "mute_unfocused") {
        known = parse_bool(value, s.mute_unfocused);
    } else if (key == "photo_metadata") {
        known = parse_bool(value, s.photo_metadata);
    } else if (key == "photo_size") {
        s.photo_size = value;
    } else if (key == "photo_shape") {
        s.photo_shape = value;
    } else if (key == "photo_file") {
        s.photo_file = value;
    } else if (key == "original_lod") {
        // Old "Scenery detail", merged into draw_distance: dropped.
    } else if (key == "draw_distance") {
        g_draw_distance_in_file = true;
        known = parse_listed(value, kDrawDistances, s.draw_distance);
    } else if (key == "active_distance") {
        known = value == "match" || value == "original";

        // A word other than the two keeps the default.
        if (known) {
            s.original_active_distance = value == "original";
        }
    } else if (key == "responsive_controls") {
        known = parse_bool(value, s.responsive_controls);
    } else if (key == "low_latency_frames") {
        known = parse_bool(value, s.low_latency_frames);
    } else if (key == "fresh_input" || key == "camera_latch") {
        // Old switches merged into responsive_controls: dropped, so it starts off.
    } else if (key == "skip_cutscenes") {
        known = parse_bool(value, s.skip_cutscenes);
    } else if (key == "expanded_cutscenes") {
        known = parse_bool(value, s.expanded_cutscenes);
        seen.has_expanded_cutscenes = true;
    } else if (key == "cutscene_widescreen") {
        known = parse_bool(value, seen.old_cutscene_widescreen);
    } else if (key == "strafe" || key == "lock_strafe") {
        seen.old_strafe = true;
    } else if (key == "volume") {
        known = parse_int(value, 0, 100, s.volume);
    } else if (key == "touch_scale") {
        known = parse_within(value, kTouchScales, s.touch_scale);
    } else if (key == "touch_camera") {
        known = parse_within(value, kTouchCameraSpeeds, s.touch_camera);
    } else if (key == "touch_style") {
        known = parse_int(value, 0, 1, s.touch_style);
    } else if (key == "touch_layout") {
        s.touch_layout = value;  // TouchPad::set_layout leaves out what it does not know
    } else if (key == "verbose_log") {
        known = parse_bool(value, s.verbose_log);
    } else if (key.starts_with(kBindPrefix)) {
        // What the player bound a pad button to. The names are read where the pad is
        // (platform/bindings.h), not here: this file knows nothing of SDL. An empty value is
        // kept as it is, and means the port's default.
        s.bindings[key] = value;
    } else if (key.starts_with(kKeyboardMousePrefix)) {
        // The built-in keyboard and mouse's setting: checked by the mod loader against the
        // mod's manifest, which this file does not read.
        s.keyboard_mouse[key.substr(kKeyboardMousePrefix.size())] = value;
    } else if (key.starts_with("game_phrase_")) {
        known = key.size() == 13 && key.back() >= '0' && key.back() <= '7' && value.size() <= 128
                && std::none_of(value.begin(), value.end(), [](unsigned char c) {
                       return c < 32 || c == 127;
                   });

        if (known) {
            s.quick_phrases[static_cast<std::size_t>(key.back() - '0')] = value;
        }
    } else if (key.starts_with(kGameOptionPrefix)) {
        // An option the game keeps itself (game_option): any whole number in the file's range.
        int number = 0;

        known = parse_int(value, -kGameOptionLimit, kGameOptionLimit, number);

        // A number out of range is reported and not remembered.
        if (known) {
            s.game_options[key] = number;
        }
    } else if (const int fix = fixes::find(key.c_str()); fix >= 0) {
        // A game fix (fixes.h): on is the port's, off the console's behaviour.
        bool on = true;

        known = parse_bool(value, on);

        // A word that is not yes or no leaves the fix at its default.
        if (known) {
            fixes::set(fix, on);
        }
    }

    return known;
}

// Fills in for an older file, after its last line: the effects detail of the preset it matches,
// the vsync its frame rate meant, and a note when it had the strafe. `file` names it in the log.
void settle_older_file(Settings& s, const FileKeys& seen, const std::filesystem::path& file) {
    // A file from before effects_detail takes the detail of the preset its other options match.
    if (!seen.has_effects_detail) {
        // The first matching preset wins.
        for (const auto& preset : kOlderPresets) {
            // Only a full match of the preset's options says which preset the file meant.
            if (matches_older_preset(s, preset)) {
                s.effects_detail = preset.detail;
                break;
            }
        }
    }

    // A file from before reflection_probes keeps Cinematic as Cinematic; the rest draw without.
    if (!seen.has_reflection_probes) {
        s.reflection_probes = true;
        s.reflection_probes = s.enhanced_preset() == EnhancedPreset::Cinematic;
    }

    // An older file waited for the display only at the display frame rate.
    if (seen.has_frame_rate && !seen.has_vsync) {
        s.vsync = s.frame_rate == FrameRate::Display ? VSync::On : VSync::Off;
    }

    // Going Commando's players keep the view they had. The other games wrote the key and never
    // read it, so there it says nothing.
    if (!seen.has_expanded_cutscenes && file.filename().string().starts_with("rac2")) {
        s.expanded_cutscenes = !seen.old_cutscene_widescreen;
    }

    // Tells the player where the strafe went, once per load.
    if (seen.old_strafe) {
        log::info(
            "{}: the strafe is a mod now, lock-strafe (OpenRAC/openrac-mods): add it in the "
            "launcher's "
            "Mods tab. This file's strafe setting is left out.",
            file.string()
        );
    }
}

// Returns the model number after a family's name in `renderer`, "Adreno (TM) 610" or
// "Mali-G52 MC2"; 0 when none.
int model_number(std::string_view renderer, std::string_view family) {
    const std::size_t at = renderer.find(family);

    // A renderer of another family has no such number.
    if (at == std::string_view::npos) {
        return 0;
    }

    int number = 0;

    // Reads the digits after the family's name, up to the first other character after them.
    for (std::size_t i = at + family.size(); i < renderer.size(); ++i) {
        const char c = renderer[i];

        // The digits end the number; text before them ("(TM) ") is skipped.
        if (c >= '0' && c <= '9') {
            number = number * 10 + (c - '0');
        } else if (number != 0) {
            break;
        }
    }

    return number;
}

}  // namespace

Settings& get() {
    return g_settings;
}

Settings enhanced_developer_defaults() {
    Settings defaults;
    auto refs = developer_fields(defaults);
    const auto current = developer_values(g_settings);

    developer_each(
        [&](auto index) {
            constexpr std::size_t i = decltype(index)::value;
            std::get<i>(refs) = std::get<i>(current);
        },
        std::make_index_sequence<kDeveloperFieldCount>{}
    );
    restore_developer_fields(defaults, false);

    return defaults;
}

void begin_enhanced_developer_edit() {
    g_developer_edits.before = developer_values(g_settings);
}

bool end_enhanced_developer_edit() {
    const auto current = developer_values(g_settings);
    bool changed = false;

    developer_each(
        [&](auto index) {
            constexpr std::size_t i = decltype(index)::value;
            const auto& before = std::get<i>(g_developer_edits.before);
            const auto& after = std::get<i>(current);

            // A field the developer did not change remains the player's own setting.
            if (before == after) {
                return;
            }

            // A normal edit made since the previous developer edit becomes the new baseline.
            if (!g_developer_edits.overridden[i]
                || before != std::get<i>(g_developer_edits.applied)) {
                std::get<i>(g_developer_edits.original) = before;
            }

            std::get<i>(g_developer_edits.applied) = after;
            g_developer_edits.overridden[i] = after != std::get<i>(g_developer_edits.original);
            changed = true;
        },
        std::make_index_sequence<kDeveloperFieldCount>{}
    );

    return changed;
}

bool reset_enhanced_developer_edits() {
    const bool changed = restore_developer_fields(g_settings);

    g_developer_edits.overridden.fill(false);
    return changed;
}

void load(const std::filesystem::path& file) {
    g_file = file;
    g_file_seen = file_time();
    g_display_mode_in_file = false;
    g_msaa_in_file = false;
    g_draw_distance_in_file = false;
    g_developer_edits.overridden.fill(false);
    g_settings = Settings{};
    fixes::reset();
    Settings& s = g_settings;
    std::ifstream in(file);
    FileKeys seen;
    std::string line;

    // Reads the file a line at a time; a missing file has none, so the defaults stand.
    while (in && std::getline(in, line)) {
        const auto eq = line.find('=');

        // A line without a key and value, or a comment line, holds no setting.
        if (eq == std::string::npos || trimmed(line).starts_with('#')) {
            continue;
        }

        const std::string key = trimmed(line.substr(0, eq));
        const std::string value = trimmed(line.substr(eq + 1));

        // Either key means the file chose a window mode, which first_start_display then keeps.
        if (key == "display_mode" || key == "fullscreen") {
            // Even a value the port does not know: the player chose something.
            g_display_mode_in_file = true;
        }

        // False once the value turns out unreadable, for the warning below.
        const bool known = read_key(key, value, s, seen);

        // A value the port cannot read is logged, so a hand-edited mistake is found.
        if (!known) {
            log::warn(
                "{}: {} = {} is not a value the port knows; the default is used",
                file.string(),
                key,
                value
            );
        }
    }

    settle_older_file(s, seen, file);

    g_gain = gain_now();
    log::info("settings from {}: {}", file.string(), summary());
}

bool first_start_display(bool scripted) {
    // A player's own choice, and checks and tools, keep the window as it is.
    if (g_display_mode_in_file || scripted) {
        return false;
    }

    g_settings.display_mode = DisplayMode::Borderless;

    return true;
}

bool low_end_gpu(std::string_view renderer) {
    // The model number after a family's name; 0 when none.
    const auto model = [&](std::string_view family) {
        return model_number(renderer, family);
    };

    // Whether the renderer string holds `text`; called right here, on this thread.
    const auto has = [&](std::string_view text) {
        return renderer.find(text) != std::string_view::npos;
    };

    // Adreno below 640 (Snapdragon 685's 610), Mali-G below G71 (G31, G51, G52, G57, G68), every
    // Mali-T and Mali-400, every PowerVR.
    constexpr int kAdrenoMidRange = 640;
    constexpr int kMaliMidRange = 70;
    const int adreno = model("Adreno");
    const int mali_g = model("Mali-G");

    const bool weak_phone = (adreno > 0 && adreno < kAdrenoMidRange)
                            || (mali_g > 0 && mali_g < kMaliMidRange) || has("Mali-T")
                            || has("Mali-4") || has("PowerVR");

    // Intel's integrated HD, UHD and Iris graphics share the processor's memory bandwidth; its Arc
    // graphics are left out.
    const bool intel_integrated =
        has("Intel") && (has("HD Graphics") || has("Iris")) && !has("Arc");

    // AMD's older integrated graphics: Vega 3 to 11 and the R2 to R7 of earlier APUs. A plain
    // "Radeon(TM) Graphics" (or Mesa's "Radeon Graphics") is a Vega APU of 2020 to 2022; the newer
    // 680M and 780M carry their number.
    constexpr int kVegaMostUnits = 11;
    constexpr int kRadeonRMost = 7;
    const int vega = model("Vega");
    const int radeon_r = model("Radeon R");

    const bool amd_integrated = (vega > 0 && vega <= kVegaMostUnits)
                                || (radeon_r > 0 && radeon_r <= kRadeonRMost && has(" Graphics"))
                                || has("Radeon(TM) Graphics") || has("Radeon Graphics");

    // NVIDIA's entry cards: GeForce MX (laptops) and GT (GT 710, 730, 1030).
    const bool nvidia_entry = has("GeForce MX") || has("GeForce GT ");

    return weak_phone || intel_integrated || amd_integrated || nvidia_entry;
}

bool first_start_graphics(std::string_view renderer, bool scripted) {
    // Checks and tools, and a GPU strong enough, keep the port's defaults.
    if (scripted || !low_end_gpu(renderer)) {
        return false;
    }

    bool changed = false;

    // No multisampling, as the console drew, unless the file chose a count.
    if (!g_msaa_in_file && g_settings.msaa != 1) {
        g_settings.msaa = 1;
        changed = true;
    }

    // The game's own draw distance (Original), unless the file chose one.
    if (!g_draw_distance_in_file && !g_settings.original_draw_distance()) {
        g_settings.draw_distance = 100;
        changed = true;
    }

    return changed;
}

namespace {

// Writes the picture's first lines, from the aspect to the probe lighting, for write_picture.
void write_picture_lighting(std::ostream& out, const Settings& s) {
    out << "aspect = " << kAspect[static_cast<int>(s.aspect)] << "\n"
        << "aspect_custom = " << s.aspect_custom_x << ":" << s.aspect_custom_y << "\n"
        << "hud_place = " << kHud[static_cast<int>(s.hud)] << "\n"
        << "picture_bars = " << kPictureBars[static_cast<int>(s.picture_bars)] << "\n"
        << "gameplay_fov = " << s.gameplay_fov << "\n"
        << "render_scale = " << s.render_scale << "\n"
        << "msaa = " << s.msaa << "\n"
        << "enhanced_rendering = " << (s.enhanced_rendering ? 1 : 0) << "\n"
        << "live_map_backdrop = " << (s.live_map_backdrop ? 1 : 0) << "\n"
        << "enhanced_graphics = " << (s.enhanced_graphics ? 1 : 0) << "\n"
        << "volumetric_quality = "
        << renderer::kVolumetricQualityKeys[static_cast<int>(s.volumetric_quality)] << "\n"
        << "shadow_quality = " << renderer::kShadowQualityKeys[static_cast<int>(s.shadow_quality)]
        << "\n"
        << "shadow_filter = " << renderer::kShadowFilterKeys[static_cast<int>(s.shadow_filter)]
        << "\n"
        << "enhanced_shadows = " << (s.enhanced_shadows ? 1 : 0) << "\n"
        << "bounced_light = " << (s.bounced_light ? 1 : 0) << "\n"
        << "reflection_probes = " << (s.reflection_probes ? 1 : 0) << "\n"
        << "modern_water = " << (s.modern_water ? 1 : 0) << "\n"
        << "texture_pack = " << (s.texture_pack ? 1 : 0) << "\n"
        << "own_texture_pack = " << (s.own_texture_pack ? 1 : 0) << "\n"
        << "pcsx2_pack_background = " << (s.pcsx2_pack_background ? 1 : 0) << "\n"
        << "pcsx2_pack_precache = " << (s.pcsx2_pack_precache ? 1 : 0) << "\n"
        << "probe_spheres = " << (s.probe_spheres ? 1 : 0) << "\n"
        << "medial_axis_debug = " << (s.medial_axis_debug ? 1 : 0) << "\n"
        << "ceiling_area_lights = " << (s.ceiling_area_lights ? 1 : 0) << "\n"
        << "environment_probe_debug = " << (s.environment_probe_debug ? 1 : 0) << "\n"
        << "probe_gi_multiplier = " << s.probe_gi_multiplier << "\n"
        << "nanotech_light = " << (s.nanotech_light.enabled ? 1 : 0) << "\n"
        << "nanotech_light_red = " << s.nanotech_light.colour[0] << "\n"
        << "nanotech_light_green = " << s.nanotech_light.colour[1] << "\n"
        << "nanotech_light_blue = " << s.nanotech_light.colour[2] << "\n"
        << "nanotech_light_brightness = " << s.nanotech_light.brightness << "\n"
        << "nanotech_light_range = " << s.nanotech_light.range << "\n"
        << "probe_normal_bias = " << s.probe_normal_bias << "\n"
        << "probe_view_bias = " << s.probe_view_bias << "\n";
}

// Writes the picture's lines after the directional lights, from the ambient occlusion to HDR, for
// write_picture.
void write_picture_effects(std::ostream& out, const Settings& s) {
    out << "gtao = " << (s.gtao ? 1 : 0) << "\n"
        << "gtao_quality = " << kGtaoQuality[static_cast<int>(s.gtao_settings.quality)] << "\n"
        << "gtao_slices = " << s.gtao_settings.slices << "\n"
        << "gtao_steps = " << s.gtao_settings.steps << "\n"
        << "gtao_half_resolution = " << (s.gtao_settings.half_resolution ? 1 : 0) << "\n"
        << "gtao_hi_z = " << (s.gtao_settings.hi_z ? 1 : 0) << "\n"
        << "gtao_radius = " << s.gtao_settings.radius << "\n"
        << "gtao_strength = " << s.gtao_settings.strength << "\n"
        << "texture_filter = " << kTextureFilter[static_cast<int>(s.texture_filter)] << "\n"
        << "effects_detail = " << kEffectsDetail[static_cast<int>(s.effects_detail)] << "\n"
        << "transparent_back_faces_first = " << (s.transparent_back_faces_first ? 1 : 0) << "\n"
        << "early_lighting_quality = "
        << renderer::kEarlyLightingQualityKeys[static_cast<int>(s.early_lighting_quality)] << "\n"
        << "temporal_quality = " << renderer::kTemporalKeys[static_cast<int>(s.temporal_quality)]
        << "\n"
        << "bloom_enabled = " << (s.bloom.enabled ? 1 : 0) << "\n"
        << "bloom_strength = " << s.bloom.strength << "\n"
        << "bloom_threshold = " << s.bloom.threshold << "\n"
        << "bloom_knee = " << s.bloom.knee << "\n"
        << "bloom_scatter = " << s.bloom.scatter << "\n"
        << "agx_preview = " << (s.agx_preview ? 1 : 0) << "\n"
        << "agx_exposure = " << s.agx_exposure << "\n"
        << "agx_brightness = " << s.agx_brightness << "\n"
        << "motion_blur = " << (s.motion_blur ? 1 : 0) << "\n"
        << "lily_momentum = " << s.lily_momentum << "\n"
        << "motion_blur_strength = " << s.motion_blur_strength << "\n"
        << "motion_blur_quality = " << kBlurQuality[s.motion_blur_settings.quality ? 1 : 0] << "\n"
        << "motion_blur_radius = " << s.motion_blur_settings.max_radius << "\n"
        << "motion_blur_samples = " << s.motion_blur_settings.samples << "\n"
        << "motion_blur_min_motion = " << s.motion_blur_settings.min_motion << "\n"
        << "motion_blur_spread = " << s.motion_blur_settings.spread << "\n"
        << "motion_blur_depth_tolerance = " << s.motion_blur_settings.depth_tolerance << "\n"
        << "motion_blur_cutscene_multiplier = " << s.motion_blur_settings.cutscene_multiplier
        << "\n"
        << "temporal_sharpness = " << s.temporal_sharpness << "\n"
        << "anisotropy = " << (s.anisotropy ? std::to_string(s.anisotropy) : "auto") << "\n"
        << "hdr = " << hdr::kModeKeys[static_cast<int>(s.hdr)] << "\n"
        << "hdr_paper_white = " << s.hdr_paper_white << "\n"
        << "hdr_peak = " << s.hdr_peak << "\n"
        << "hdr_highlights = " << s.hdr_highlights << "\n"
        << "hdr_sdr_hue = " << s.hdr_sdr_hue << "\n"
        << "hdr_sdr_chroma = " << s.hdr_sdr_chroma << "\n"
        << "hdr_blowout = " << s.hdr_blowout << "\n";
}

}  // namespace

// Writes the lines of the settings that change the picture, in the settings file's own form:
// save() writes them in its run, and picture_lines() gives them to photo mode's notes.
void write_picture(std::ostream& out, const Settings& s) {
    write_picture_lighting(out, s);
    write_directional_light(out, "sun", s.sun_light);
    write_directional_light(out, "fill", s.fill_light);
    write_picture_effects(out, s);
}

std::string summary() {
    const Settings& s = g_settings;

    // A 0 x 0 window is the port's default size.
    const std::string window = s.window_width > 0 && s.window_height > 0
                                   ? std::format("{}x{}", s.window_width, s.window_height)
                                   : std::string("default size");
    return std::format(
        "{} ({}, display {}), picture {}, {}% scale, {} sample(s), anisotropy {}, frames {}, vsync "
        "{}, "
        "volume {}{}{}",
        kDisplayMode[static_cast<int>(s.display_mode)],
        window,
        s.monitor,
        kAspect[static_cast<int>(s.aspect)],
        s.render_scale,
        s.msaa,
        s.anisotropy ? std::to_string(s.anisotropy) : "auto",
        frame_rate_value(s),
        kVSync[static_cast<int>(s.vsync)],
        s.volume,
        s.verbose_log ? ", detailed log" : "",
        fixes_off()
    );
}

std::string picture_lines() {
    std::ostringstream out;

    write_picture(out, g_settings);
    out << "draw_distance = " << g_settings.draw_distance << "\n"
        << "active_distance = " << (g_settings.original_active_distance ? "original" : "match")
        << "\n";

    return out.str();
}

namespace {

// Writes the settings file's heading and the port's own settings, the picture's among them, for
// save().
void write_settings(std::ostream& out, const Settings& s) {
    out << "# OpenRAC: the port's settings (the Video options page of the game's menu changes "
           "them;\n"
        << "# docs/port/SETTINGS.md says what each is)\n"
        << "display_mode = " << kDisplayMode[static_cast<int>(s.display_mode)] << "\n"
        << "monitor = " << s.monitor << "\n";

    // A 0 x 0 window is the port's default size, which the file leaves out.
    if (s.window_width > 0 && s.window_height > 0) {
        out << "window_size = " << s.window_width << "x" << s.window_height << "\n";
    }

    write_picture(out, s);
    out << "menu_size = " << s.menu_size << "\n"
        << "vsync = " << kVSync[static_cast<int>(s.vsync)] << "\n"
        << "frame_rate = " << frame_rate_value(s) << "\n"
        << "show_fps = " << static_cast<int>(s.show_fps) << "\n"
        << "fps_place = " << kFpsPlaces[static_cast<int>(s.fps_place)] << "\n"
        << "gpu_breadcrumbs = " << (s.gpu_breadcrumbs ? 1 : 0) << "\n"
        << "menu_bar_key = " << s.menu_bar_key << "\n"
        << "texture_pack_key = " << s.texture_pack_key << "\n"
        << "menu_button = " << s.menu_bar_button << "\n"
        << "mute_unfocused = " << (s.mute_unfocused ? 1 : 0) << "\n"
        << "photo_metadata = " << (s.photo_metadata ? 1 : 0) << "\n"
        << "photo_size = " << s.photo_size << "\n"
        << "photo_shape = " << s.photo_shape << "\n"
        << "photo_file = " << s.photo_file << "\n"
        << "draw_distance = " << s.draw_distance << "\n"
        << "active_distance = " << (s.original_active_distance ? "original" : "match") << "\n"
        << "responsive_controls = " << (s.responsive_controls ? 1 : 0) << "\n"
        << "low_latency_frames = " << (s.low_latency_frames ? 1 : 0) << "\n"
        << "skip_cutscenes = " << (s.skip_cutscenes ? 1 : 0) << "\n"
        << "expanded_cutscenes = " << (s.expanded_cutscenes ? 1 : 0) << "\n"
        << "volume = " << s.volume << "\n"
        << "touch_scale = " << s.touch_scale << "\n"
        << "touch_camera = " << s.touch_camera << "\n"
        << "touch_style = " << s.touch_style << "\n";
}

// Writes the settings file's last lines for save(): the ones written only when set, the game's
// options, and the bindings, keyboard and mouse and fixes kept as they were read.
void write_kept_lines(std::ostream& out, const Settings& s) {
    // A pad the player never moved has no layout to write.
    if (!s.touch_layout.empty()) {
        out << "touch_layout = " << s.touch_layout << "\n";
    }

    // The detailed log is written only when on, so a file keeps it off by default.
    if (s.verbose_log) {
        out << "verbose_log = 1\n";
    }

    for (std::size_t i = 0; i < s.quick_phrases.size(); ++i) {
        const auto& phrase = s.quick_phrases[i];

        if (!phrase.empty() && phrase.size() <= 128
            && phrase.find_first_of("\r\n") == std::string::npos) {
            out << "game_phrase_" << i << " = " << phrase << "\n";
        }
    }

    // The game's own options, as it last set them (set_game_option).
    for (const auto& [key, value] : s.game_options) {
        out << key << " = " << value << "\n";
    }

    // The player's bindings, written back as they were read: this file is rewritten whole, so a
    // key left out here would be lost the next time any setting changed.
    if (!s.bindings.empty()) {
        out << "# What the player bound each pad button to (the launcher's Controls)\n";

        // Each binding as the file had it.
        for (const auto& [key, value] : s.bindings) {
            out << key << " = " << value << "\n";
        }
    }

    // The keyboard and mouse's, likewise (the launcher's Mods tab, Keyboard and mouse).
    if (!s.keyboard_mouse.empty()) {
        out << "# Keyboard and mouse (the launcher's Mods tab)\n";

        // Each setting with the prefix load() took off.
        for (const auto& [key, value] : s.keyboard_mouse) {
            out << kKeyboardMousePrefix << key << " = " << value << "\n";
        }
    }

    // A game without fixes writes no heading for them.
    if (fixes::count() > 0) {
        out << "# Game fixes: 1 the port's, 0 the console's behaviour (set in the launcher)\n";

        // Every fix is written, on or off, so the launcher sees each one.
        for (int i = 0; i < fixes::count(); ++i) {
            out << fixes::fix(i).key << " = " << (fixes::on(i) ? 1 : 0) << "\n";
        }
    }
}

}  // namespace

void save() {
    // A program run without a settings file keeps its settings in memory only.
    if (g_file.empty()) {
        return;
    }

    std::error_code made;

    std::filesystem::create_directories(g_file.parent_path(), made);
    // Through a file beside it, then over the old one: a stop mid-write (Android ends a game in
    // the background) leaves the settings as they were, not an empty file.
    std::filesystem::path written = g_file;

    written += ".new";
    std::ofstream out(written, std::ios::trunc);

    // A folder that cannot be written leaves the old file as it was.
    if (!out) {
        log::warn("the settings could not be written to {}", g_file.string());
        return;
    }

    // The rendered picture keeps its live developer edits; the file keeps the player's choices.
    Settings persistent = g_settings;

    restore_developer_fields(persistent);
    write_settings(out, persistent);
    write_kept_lines(out, persistent);

    out.close();
    std::error_code moved;

    // Only a complete file replaces the old one.
    if (!out.fail()) {
        std::filesystem::rename(written, g_file, moved);
    }

    // A failed write or move drops the partial file and keeps the old one.
    if (out.fail() || moved) {
        log::warn("the settings could not be written to {}", g_file.string());
        std::filesystem::remove(written, moved);
    }

    g_file_seen = file_time();
}

bool reread_keyboard_mouse() {
    const auto now = file_time();

    // No file, an unreadable one, or one unchanged since the port last saw it has nothing new.
    if (g_file.empty() || !now || now == g_file_seen) {
        return false;
    }

    g_file_seen = now;
    std::map<std::string, std::string> read;
    std::ifstream in(g_file);
    std::string line;

    // Reads only the kbm_ lines; the rest of the file is the port's own.
    while (in && std::getline(in, line)) {
        const auto eq = line.find('=');
        const std::string key = eq == std::string::npos ? "" : trimmed(line.substr(0, eq));

        // A commented-out kbm_ line is not a setting.
        if (key.starts_with(kKeyboardMousePrefix) && !trimmed(line).starts_with('#')) {
            read[key.substr(kKeyboardMousePrefix.size())] = trimmed(line.substr(eq + 1));
        }
    }

    // Lines that match what the port holds are no change.
    if (read == g_settings.keyboard_mouse) {
        return false;
    }

    g_settings.keyboard_mouse = std::move(read);

    return true;
}

bool set_hdr_mode(std::string_view name) {
    // The name's place in the list is the mode's value.
    for (std::size_t i = 0; i < std::size(hdr::kModeKeys); ++i) {
        // Names match exactly; another word changes nothing.
        if (name == hdr::kModeKeys[i]) {
            g_settings.hdr = static_cast<hdr::Mode>(i);
            return true;
        }
    }

    return false;
}

void set_volume(int volume) {
    // The volume is a percentage.
    g_settings.volume = std::clamp(volume, 0, 100);
    g_gain = gain_now();
}

void set_muted(bool muted) {
    g_muted = muted;
    g_gain = gain_now();
}

void set_quiet(bool quiet) {
    g_quiet = quiet;
    g_gain = gain_now();
}

float output_gain() {
    return g_gain;
}

float aspect_ratio(const Settings& settings, int window_width, int window_height) {
    // Each fixed shape is its own ratio; the game's 4:3 is the default below.
    switch (settings.aspect) {
        case Aspect::Wide16x10:
            return 16.0f / 10.0f;
        case Aspect::Wide16x9:
            return 16.0f / 9.0f;
        case Aspect::Wide21x9:
            return 21.0f / 9.0f;
        case Aspect::Wide32x9:
            return 32.0f / 9.0f;
        case Aspect::Custom:
            // Never narrower than the game's own picture, as the window's shape is not.
            return std::max(
                4.0f / 3.0f,
                static_cast<float>(settings.aspect_custom_x)
                    / static_cast<float>(std::max(1, settings.aspect_custom_y))
            );
        case Aspect::Window:
            // The game's picture is never narrower than its own: a tall window gets bars.
            return window_width > 0 && window_height > 0
                       ? std::max(
                             4.0f / 3.0f,
                             static_cast<float>(window_width) / static_cast<float>(window_height)
                         )
                       : 4.0f / 3.0f;
        // The game's own 4:3, returned below.
        case Aspect::Standard:
        case Aspect::Count:
            break;
    }

    return 4.0f / 3.0f;
}

int step_listed(std::span<const int> list, int now, int by) {
    // Up steps to the next larger value, down to the next smaller one.
    if (by > 0) {
        const auto next = std::upper_bound(list.begin(), list.end(), now);

        // The list's last value goes no further.
        return next != list.end() ? *next : list.back();
    }

    const auto at = std::lower_bound(list.begin(), list.end(), now);

    // The list's first value goes no further.
    return at != list.begin() ? *(at - 1) : list.front();
}

void step_frame_counter(int by) {
    constexpr int kModes = static_cast<int>(FrameCounter::Count);
    // Adding kModes before the last modulo keeps a step back from going negative.
    const int next = (static_cast<int>(g_settings.show_fps) + by % kModes + kModes) % kModes;

    g_settings.show_fps = static_cast<FrameCounter>(next);
}

const char* name(FrameCounter mode) {
    constexpr const char* kNames[] = {"Off", "On", "CPU / GPU"};

    return kNames[std::clamp(static_cast<int>(mode), 0, static_cast<int>(FrameCounter::Count) - 1)];
}

const char* name(FrameCounterPlace place) {
    constexpr const char* kNames[] = {"Top left", "Top right", "Bottom left", "Bottom right"};

    return kNames
        [std::clamp(static_cast<int>(place), 0, static_cast<int>(FrameCounterPlace::Count) - 1)];
}

const char* name(DisplayMode mode) {
    constexpr const char* kNames[] = {"Window", "Borderless"};

    // 1 is the last name; a value past it reads as that.
    return kNames[std::min<int>(static_cast<int>(mode), 1)];
}

const char* name(Aspect aspect) {
    constexpr const char* kNames[] = {"4:3", "16:10", "16:9", "21:9", "32:9", "Window", "Custom"};

    // 6 is the last name; a value past it reads as that.
    return kNames[std::min<int>(static_cast<int>(aspect), 6)];
}

const char* name(Hud hud) {
    constexpr const char* kNames[] = {"Centre", "Edges"};

    // 1 is the last name; a value past it reads as that.
    return kNames[std::min<int>(static_cast<int>(hud), 1)];
}

const char* name(VSync vsync) {
    constexpr const char* kNames[] = {"Off", "On", "Adaptive"};

    // 2 is the last name; a value past it reads as that.
    return kNames[std::min<int>(static_cast<int>(vsync), 2)];
}

const char* name(renderer::TextureFilter filter) {
    constexpr const char* kNames[] = {"Normal", "Edge-aware (2x)"};

    return kNames[std::clamp(static_cast<int>(filter), 0, static_cast<int>(std::size(kNames)) - 1)];
}

std::string frame_rate_name(const Settings& settings) {
    // Each rate's label; a capped rate is its number.
    switch (settings.frame_rate) {
        case FrameRate::Original:
            return "Original";
        case FrameRate::Capped:
            return std::to_string(settings.frame_cap);
        case FrameRate::Unlimited:
            return "Unlimited";
        // Display is the default, returned below.
        case FrameRate::Display:
        case FrameRate::Count:
            break;
    }

    return "Display";
}

int game_option(std::string_view key, int fallback) {
    const auto it = g_settings.game_options.find(key);

    // An option the game never set reads as the game's own value.
    return it != g_settings.game_options.end() ? it->second : fallback;
}

void set_game_option(std::string_view key, int value) {
    const auto it = g_settings.game_options.find(key);

    // The game sets its options every frame (rac1/host/options.c): the file is written only when
    // one changes, which the game does seldom (its menus, a loaded save).
    if (it != g_settings.game_options.end() && it->second == value) {
        return;
    }

    g_settings.game_options.insert_or_assign(std::string(key), value);
    save();
}

}  // namespace openrac::settings
