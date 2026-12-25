// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The settings file (game/common/settings.h): each key loads, survives a save and a load, and keeps
// its default when its value is unreadable or out of range. The expected values are the defaults
// and ranges settings.h gives, or the values the test writes.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "common/json.h"
#include "game/common/fixes.h"
#include "game/common/settings.h"
#include "polaris/features/scene/level.h"
#include "tests/check.h"

namespace {
// Temporary developer changes survive ordinary saves only in memory, and reset on level travel.
void test_enhanced_developer_edits(const std::filesystem::path& file) {
    using namespace openrac;
    std::ofstream(
        file
    ) << "sun_intensity = 1\ngtao_radius = 1.25\ngtao_strength = 1\nvolume = 20\n";
    settings::load(file);
    auto& graphics = settings::get();

    settings::begin_enhanced_developer_edit();
    graphics.sun_light.intensity = 2;
    graphics.gtao_settings.radius = 4;
    graphics.cloud_shadow_override = renderer::CloudShadowSettings{};
    graphics.fill_light_override = true;
    CHECK(settings::end_enhanced_developer_edit());

    // A later developer edit retains the original baseline. An ordinary change in the same group
    // saves that field without persisting the other developer overrides.
    settings::begin_enhanced_developer_edit();
    graphics.sun_light.intensity = 3;
    CHECK(settings::end_enhanced_developer_edit());
    graphics.gtao_settings.strength = .5f;
    settings::set_volume(40);
    settings::save();
    CHECK(graphics.sun_light.intensity == 3);
    CHECK(graphics.gtao_settings.radius == 4);
    CHECK(graphics.volume == 40);

    const auto defaults = settings::enhanced_developer_defaults();

    CHECK(defaults.sun_light.intensity == 1);
    CHECK(defaults.gtao_settings.radius == 1.25f);
    CHECK(defaults.gtao_settings.strength == .5f);
    CHECK(!defaults.fill_light_override);

    CHECK(settings::reset_enhanced_developer_edits());
    CHECK(graphics.sun_light.intensity == 1);
    CHECK(graphics.gtao_settings.radius == 1.25f);
    CHECK(graphics.gtao_settings.strength == .5f);
    CHECK(!graphics.cloud_shadow_override);
    CHECK(!graphics.fill_light_override);
    CHECK(!settings::reset_enhanced_developer_edits());

    settings::load(file);
    CHECK(graphics.sun_light.intensity == 1);
    CHECK(graphics.gtao_settings.radius == 1.25f);
    CHECK(graphics.gtao_settings.strength == .5f);
    CHECK(graphics.volume == 40);
}

// Temporal presets round-trip by stable file keys, and malformed values retain the enhanced
// default.
void test_temporal_settings(const std::filesystem::path& file) {
    using namespace openrac;

    // These are the five published player choices, including an explicit opt-out.
    for (std::size_t n = 0; n < std::size(renderer::kTemporalKeys); ++n) {
        std::ofstream(file) << "temporal_quality = " << renderer::kTemporalKeys[n]
                            << "\ntemporal_sharpness = 0.75\n"
                            << "motion_blur = 1\nmotion_blur_strength = 0.8\n";
        settings::load(file);
        CHECK(settings::get().temporal_quality == static_cast<renderer::TemporalQuality>(n));
        CHECK(settings::get().temporal_sharpness == .75f);
        CHECK(settings::get().motion_blur);
        CHECK(settings::get().motion_blur_strength == .8f);
        settings::save();
        settings::load(file);
        CHECK(settings::get().temporal_quality == static_cast<renderer::TemporalQuality>(n));
        CHECK(settings::get().motion_blur);
        CHECK(settings::get().motion_blur_strength == .8f);
    }

    std::ofstream(file) << "temporal_quality = unsupported\ntemporal_sharpness = nan\nmotion_blur "
                           "= invalid\nmotion_blur_strength = nan\n";
    settings::load(file);
    CHECK(settings::get().temporal_quality == settings::Settings{}.temporal_quality);
    CHECK(settings::get().temporal_sharpness == .2f);
    CHECK(settings::get().motion_blur);
    CHECK(settings::get().motion_blur_strength == .5f);
    CHECK(!settings::get().motion_blur_settings.quality);

    // Each blur quality survives a save and a load.
    for (const bool quality : {true, false}) {
        std::ofstream(file) << "motion_blur_quality = " << (quality ? "quality" : "performance")
                            << "\n";
        settings::load(file);
        CHECK(settings::get().motion_blur_settings.quality == quality);
        settings::save();
        settings::load(file);
        CHECK(settings::get().motion_blur_settings.quality == quality);
    }
}

// Every Draw distance step survives a save and a load, Unlimited (0) too.
void test_draw_distance(const std::filesystem::path& file) {
    using namespace openrac;

    // Each step of the list survives a save and a load.
    for (const int value : settings::kDrawDistances) {
        std::ofstream(file) << "draw_distance = " << value << "\n";
        settings::load(file);
        CHECK(settings::get().draw_distance == value);
        settings::save();
        settings::load(file);
        CHECK(settings::get().draw_distance == value);
    }
}

// Checks that lily_momentum round-trips from 0 to 1 and a bad value keeps the default.
void test_lily_momentum(const std::filesystem::path& file) {
    using namespace openrac;

    // Each value from 0 to 1 survives a save and a load.
    for (const float value : {0.f, .25f, .65f, 1.f}) {
        std::ofstream(file) << "lily_momentum = " << value << "\n";
        settings::load(file);
        CHECK(settings::get().lily_momentum == value);
        settings::save();
        settings::load(file);
        CHECK(settings::get().lily_momentum == value);
    }

    // Each unreadable or out-of-range value keeps the default.
    for (const char* invalid : {"nan", "inf", "-0.1", "1.1", "bad"}) {
        std::ofstream(file) << "lily_momentum = " << invalid << "\n";
        settings::load(file);
        CHECK(settings::get().lily_momentum == .25f);
    }
}

// HDR output: off with no key (the picture as always), its two modes and levels round-trip, and
// values out of range keep the defaults.
void test_hdr_settings(const std::filesystem::path& file) {
    using namespace openrac;
    std::ofstream(file) << "vsync = on\n";
    settings::load(file);
    CHECK(settings::get().hdr == hdr::Mode::Off);
    CHECK(settings::get().hdr_paper_white == 0 && settings::get().hdr_peak == 0);

    // Each HDR mode survives a save and a load.
    for (std::size_t n = 0; n < std::size(hdr::kModeKeys); ++n) {
        std::ofstream(file) << "hdr = " << hdr::kModeKeys[n]
                            << "\nhdr_paper_white = 250\nhdr_peak = 1400\n";
        settings::load(file);
        CHECK(settings::get().hdr == static_cast<hdr::Mode>(n));
        settings::save();
        settings::load(file);
        CHECK(settings::get().hdr == static_cast<hdr::Mode>(n));
        CHECK(settings::get().hdr_paper_white == 250 && settings::get().hdr_peak == 1400);
    }

    // OPENRAC_HDR's word over the file's, and another word changes nothing.
    CHECK(settings::set_hdr_mode("off") && settings::get().hdr == hdr::Mode::Off);
    CHECK(settings::set_hdr_mode("on") && settings::get().hdr == hdr::Mode::On);
    CHECK(!settings::set_hdr_mode("bright") && settings::get().hdr == hdr::Mode::On);
    // The ranges' tops: the brightest screens on sale.
    std::ofstream(file) << "hdr_paper_white = 1000\nhdr_peak = 10000\n";
    settings::load(file);
    CHECK(settings::get().hdr_paper_white == 1000 && settings::get().hdr_peak == 10000);
    std::ofstream(file) << "hdr = bright\nhdr_paper_white = 5000\nhdr_peak = -1\n";
    settings::load(file);
    CHECK(settings::get().hdr == hdr::Mode::Off);
    CHECK(settings::get().hdr_paper_white == 0 && settings::get().hdr_peak == 0);
    // The look's sliders: the plain HDR look by default, kept through a save, the default when
    // out of range.
    std::ofstream(file) << "vsync = on\n";
    settings::load(file);
    CHECK(settings::get().hdr_highlights == 100 && settings::get().hdr_sdr_hue == 0);
    CHECK(settings::get().hdr_sdr_chroma == 0 && settings::get().hdr_blowout == 0);
    std::ofstream(file) << "hdr_highlights = 40\nhdr_sdr_hue = 70\nhdr_sdr_chroma = 30\n"
                        << "hdr_blowout = 100\n";
    settings::load(file);
    settings::save();
    settings::load(file);
    CHECK(settings::get().hdr_highlights == 40 && settings::get().hdr_sdr_hue == 70);
    CHECK(settings::get().hdr_sdr_chroma == 30 && settings::get().hdr_blowout == 100);
    std::ofstream(file) << "hdr_highlights = 120\nhdr_sdr_hue = -1\nhdr_blowout = soft\n";
    settings::load(file);
    CHECK(settings::get().hdr_highlights == 100 && settings::get().hdr_sdr_hue == 0);
    CHECK(settings::get().hdr_blowout == 0);
    // The menu's size: kept through a save, Auto (100) when out of range.
    std::ofstream(file) << "menu_size = 125\n";
    settings::load(file);
    settings::save();
    settings::load(file);
    CHECK(settings::get().menu_size == 125);
    std::ofstream(file) << "menu_size = 900\n";
    settings::load(file);
    CHECK(settings::get().menu_size == 100);
}

// Checks that resetting the enhanced options puts them back and keeps volume, scale and frame cap.
void test_reset_enhanced() {
    using namespace openrac;
    settings::Settings s;

    s.enhanced_rendering = true;
    s.enhanced_graphics = false;
    s.volume = 37;
    s.render_scale = 75;
    s.frame_cap = 144;
    s.texture_filter = renderer::TextureFilter::Normal;
    s.shadow_quality = renderer::ShadowQuality::Low;
    s.volumetric_quality = renderer::VolumetricQuality::High;
    s.agx_preview = false;
    s.agx_exposure = 2;
    s.agx_brightness = 1;
    s.sun_light.direction_override = true;
    s.sun_light.colour_override = true;
    s.sun_light.colour = {.25f, .5f, .75f};
    s.sun_light.intensity = 2.f;
    s.fill_light.direction_override = true;
    s.fill_light.colour_override = true;
    s.fill_light.intensity = 3.f;
    s.probe_spheres = true;
    s.transparent_back_faces_first = true;
    s.motion_blur = false;
    s.motion_blur_settings.samples = 64;
    s.lily_momentum = .8f;
    s.reset_enhanced();
    CHECK(s.enhanced_rendering && s.enhanced_graphics);
    CHECK(s.volume == 37 && s.render_scale == 75 && s.frame_cap == 144);
    CHECK(s.texture_filter == renderer::TextureFilter::EdgeAware);
    CHECK(s.shadow_quality == settings::Settings{}.shadow_quality);
    CHECK(s.volumetric_quality == renderer::VolumetricQuality::Off);
    CHECK(s.agx_preview && s.agx_exposure == .25f && s.agx_brightness == .5f);
    CHECK(!s.sun_light.direction_override && !s.probe_spheres);
    CHECK(!s.transparent_back_faces_first);
    CHECK(!s.sun_light.direct_colour());
    CHECK(s.sun_light.colour == settings::Settings{}.sun_light.colour);
    CHECK(s.sun_light.intensity == 1.f);
    CHECK(!s.fill_light.travel_direction() && !s.fill_light.direct_colour());
    CHECK(s.fill_light.intensity == 1.f);
    CHECK(s.motion_blur && s.motion_blur_settings.samples == 16);
    CHECK(s.lily_momentum == .25f);
}

// The presets set the costly options together and leave the other settings alone.
void test_enhanced_presets() {
    using namespace openrac;
    settings::Settings s;

    s.render_scale = 50;
    s.gtao_settings.half_resolution = false;
    s.volumetric_quality = renderer::VolumetricQuality::High;

    // A new file starts at a preset: Balanced on a low-power GPU, Cinematic elsewhere.
    CHECK(
        settings::Settings{}.enhanced_preset()
        == (settings::kHandheldDefaults ? settings::EnhancedPreset::Balanced
                                        : settings::EnhancedPreset::Cinematic)
    );

    // Each preset sets its options and is then the one the settings match.
    for (const auto preset :
         {settings::EnhancedPreset::Classic,
          settings::EnhancedPreset::Balanced,
          settings::EnhancedPreset::Cinematic}) {
        s.early_lighting_quality = renderer::EarlyLightingQuality::High;
        s.apply_enhanced_preset(preset);
        CHECK(s.enhanced_preset() == preset);
        CHECK(s.render_scale == 100);
        CHECK(s.bounced_light == (preset != settings::EnhancedPreset::Classic));
        CHECK(s.gtao);
        CHECK(s.modern_water == (preset != settings::EnhancedPreset::Classic));
        CHECK(s.reflection_probes == (preset == settings::EnhancedPreset::Cinematic));

        if (preset == settings::EnhancedPreset::Classic) {
            CHECK(s.draw_distance == 100);
        }

        CHECK(s.early_lighting_quality == renderer::EarlyLightingQuality::Normal);
    }

    s.apply_enhanced_preset(settings::EnhancedPreset::Classic);
    CHECK(s.temporal_quality == renderer::TemporalQuality::Off);
    CHECK(s.shadow_quality == renderer::ShadowQuality::Medium);
    CHECK(s.shadow_filter == renderer::ShadowFilter::Soft);
    CHECK(s.gtao_settings.quality == renderer::GtaoQuality::Low);
    CHECK(!s.motion_blur);
    CHECK(s.effects_detail == renderer::render_opt::EffectsDetail::Low);
    CHECK(!s.agx_preview);

    s.draw_distance = 400;
    CHECK(s.enhanced_preset() == settings::EnhancedPreset::Custom);
    s.apply_enhanced_preset(settings::EnhancedPreset::Classic);

    // What a preset does not cover stays as the player set it.
    CHECK(s.enhanced_shadows);
    CHECK(!s.gtao_settings.half_resolution);
    CHECK(s.volumetric_quality == renderer::VolumetricQuality::High);

    // Any other mix is Custom, and applying Custom changes nothing.
    s.render_scale = 50;
    CHECK(s.enhanced_preset() == settings::EnhancedPreset::Custom);
    s.apply_enhanced_preset(settings::EnhancedPreset::Custom);
    CHECK(s.render_scale == 50);
    CHECK(s.shadow_quality == renderer::ShadowQuality::Medium);
}

// A file from before effects detail takes the detail of the preset its other values match.
void test_effects_detail_default(const std::filesystem::path& file) {
    using namespace openrac;
    std::ofstream(
        file
    ) << "render_scale = 50\ntemporal_quality = performance\nshadow_quality = low\n"
      << "shadow_filter = fast\ngtao_quality = low\nmotion_blur = 0\n"
      << "texture_filter = normal\n";
    settings::load(file);
    CHECK(settings::get().effects_detail == renderer::render_opt::EffectsDetail::Low);
    CHECK(settings::get().render_scale == 50);
    CHECK(settings::get().enhanced_preset() == settings::EnhancedPreset::Custom);
    settings::get().apply_enhanced_preset(settings::EnhancedPreset::Classic);
    settings::save();
    settings::load(file);
    CHECK(settings::get().render_scale == 100);
    CHECK(!settings::get().bounced_light);
    CHECK(settings::get().enhanced_preset() == settings::EnhancedPreset::Classic);
    CHECK(settings::get().draw_distance == 100);
    CHECK(settings::get().early_lighting_quality == renderer::EarlyLightingQuality::Normal);
    settings::get().early_lighting_quality = renderer::EarlyLightingQuality::High;
    CHECK(settings::get().enhanced_preset() == settings::EnhancedPreset::Custom);
    settings::save();
    settings::load(file);
    CHECK(settings::get().early_lighting_quality == renderer::EarlyLightingQuality::High);
}

// A file from before reflection_probes keeps them only when its other values are Cinematic's.
void test_reflection_probes_default(const std::filesystem::path& file) {
    using namespace openrac;
    std::ofstream(
        file
    ) << "temporal_quality = quality\nshadow_quality = high\neffects_detail = high\n";
    settings::load(file);
    CHECK(settings::get().enhanced_preset() == settings::EnhancedPreset::Cinematic);
    CHECK(settings::get().reflection_probes);
    std::ofstream(
        file
    ) << "temporal_quality = balanced\nshadow_quality = medium\neffects_detail = medium\n";
    settings::load(file);
    CHECK(settings::get().enhanced_preset() == settings::EnhancedPreset::Balanced);
    CHECK(!settings::get().reflection_probes);
    std::ofstream(file) << "reflection_probes = 1\nshadow_quality = medium\n";
    settings::load(file);
    CHECK(settings::get().reflection_probes);
}

// Checks that the loaded AgX exposure of 1.5 and `brightness` survive two saves and loads of
// `file` in a row.
void check_agx_round_trips(const std::filesystem::path& file, float brightness) {
    using namespace openrac;

    // Two saves in a row keep the value.
    for (int n = 0; n < 2; ++n) {
        const auto& s = settings::get();

        CHECK(s.agx_exposure == 1.5f);
        CHECK(s.agx_brightness == brightness);
        CHECK(std::abs(s.adjusted_agx_exposure() - (1.5f + brightness * 1.6f - .8f)) < 1e-6f);
        settings::save();
        settings::load(file);
    }
}

// Checks that the AgX preview's keys round-trip and a bad value keeps its default.
void test_agx_preview(const std::filesystem::path& file) {
    using namespace openrac;
    CHECK(settings::Settings{}.agx_preview);
    CHECK(settings::Settings{}.agx_exposure == .25f);
    CHECK(settings::Settings{}.agx_brightness == .5f);

    // The brightness's ends and middle survive a save and a load.
    for (const float brightness : {0.f, .5f, 1.f}) {
        std::ofstream(file) << "agx_preview = 1\nagx_exposure = 1.5\nagx_brightness = "
                            << brightness << "\n";
        settings::load(file);

        check_agx_round_trips(file, brightness);
    }

    // Each value outside 0 to 1 keeps the default.
    for (const char* invalid : {"nan", "-0.01", "1.01"}) {
        std::ofstream(file) << "agx_exposure = 0.25\nagx_brightness = " << invalid << "\n";
        settings::load(file);
        CHECK(settings::get().agx_brightness == .5f);
        CHECK(settings::get().adjusted_agx_exposure() == .25f);
    }

    std::ofstream(file) << "agx_preview = invalid\nagx_exposure = nan\n";
    settings::load(file);
    CHECK(settings::get().agx_preview);
    CHECK(settings::get().agx_exposure == .25f);
    CHECK(settings::get().agx_brightness == .5f);
    std::ofstream(file) << "agx_preview = 0\nagx_exposure = 0\nagx_brightness = 0\n";
    settings::load(file);
    settings::save();
    settings::load(file);
    CHECK(!settings::get().agx_preview);
    CHECK(settings::get().agx_exposure == 0.f);
    CHECK(settings::get().agx_brightness == 0.f);
}

// Checks that the motion blur tuning round-trips and values out of range fall back to defaults.
void test_motion_blur_tuning(const std::filesystem::path& file) {
    using namespace openrac;
    std::ofstream(
        file
    ) << "motion_blur_radius = 96\nmotion_blur_samples = 48\n"
      << "motion_blur_min_motion = 1.25\nmotion_blur_spread = 0.75\n"
      << "motion_blur_depth_tolerance = 0.025\nmotion_blur_cutscene_multiplier = 1.5\n";
    settings::load(file);

    // Two round trips in a row keep the values.
    for (int roundtrip = 0; roundtrip < 2; ++roundtrip) {
        const auto& blur = settings::get().motion_blur_settings;

        CHECK(blur.max_radius == 96 && blur.samples == 48);
        CHECK(blur.min_motion == 1.25f && blur.spread == .75f);
        CHECK(blur.depth_tolerance == .025f && blur.cutscene_multiplier == 1.5f);
        settings::save();
        settings::load(file);
    }

    std::ofstream(
        file
    ) << "motion_blur_radius = 129\nmotion_blur_samples = 7\n"
      << "motion_blur_min_motion = nan\nmotion_blur_spread = 2\n"
      << "motion_blur_depth_tolerance = -1\nmotion_blur_cutscene_multiplier = inf\n";
    settings::load(file);
    const auto& blur = settings::get().motion_blur_settings;

    CHECK(blur.max_radius == 64 && blur.samples == 16);
    CHECK(blur.min_motion == 1.f && blur.spread == .5f);
    CHECK(blur.depth_tolerance == .009f && blur.cutscene_multiplier == 1.f);
}

// Missing/invalid keys leave experimental volumetrics off; every tier survives save/load.
void test_volumetric_quality(const std::filesystem::path& file) {
    using namespace openrac;

    // Each volumetric tier survives a save and a load.
    for (std::size_t n = 0; n < std::size(renderer::kVolumetricQualityKeys); ++n) {
        std::ofstream(file) << "volumetric_quality = " << renderer::kVolumetricQualityKeys[n]
                            << "\n";
        settings::load(file);
        CHECK(settings::get().volumetric_quality == static_cast<renderer::VolumetricQuality>(n));
        settings::save();
        settings::load(file);
        CHECK(settings::get().volumetric_quality == static_cast<renderer::VolumetricQuality>(n));
    }

    std::ofstream(file) << "volumetric_quality = low\n";
    settings::load(file);
    CHECK(settings::get().volumetric_quality == renderer::VolumetricQuality::Medium);
    settings::save();
    {
        std::ifstream saved(file);
        const std::string text{std::istreambuf_iterator<char>(saved), {}};
        CHECK(text.find("volumetric_quality = medium\n") != std::string::npos);
    }
    std::ofstream(file) << "volumetric_quality = invalid\n";
    settings::load(file);
    CHECK(settings::get().volumetric_quality == renderer::VolumetricQuality::Off);
    std::ofstream(file) << "";
    settings::load(file);
    CHECK(settings::get().volumetric_quality == renderer::VolumetricQuality::Off);
}

// Checks that every shadow filter and quality round-trips and a bad quality keeps the default.
void test_shadow_quality(const std::filesystem::path& file) {
    using namespace openrac;
    // Low-power GPUs (Android, Apple Silicon) start at Medium.
    CHECK(
        settings::Settings{}.shadow_quality
        == (settings::kHandheldDefaults ? renderer::ShadowQuality::Medium
                                        : renderer::ShadowQuality::High)
    );

    // Each shadow filter survives a save and a load.
    for (const auto filter : {renderer::ShadowFilter::Fast, renderer::ShadowFilter::Soft}) {
        std::ofstream(file) << "shadow_filter = "
                            << renderer::kShadowFilterKeys[static_cast<int>(filter)] << "\n";
        settings::load(file);
        CHECK(settings::get().shadow_filter == filter);
        settings::save();
        settings::load(file);
        CHECK(settings::get().shadow_filter == filter);
    }

    settings::get().shadow_filter = renderer::ShadowFilter::Soft;

    // Each shadow quality survives a save and a load.
    for (std::size_t n = 0; n < std::size(renderer::kShadowQualityKeys); ++n) {
        std::ofstream(file) << "shadow_quality = " << renderer::kShadowQualityKeys[n] << "\n";
        settings::load(file);
        CHECK(settings::get().shadow_quality == static_cast<renderer::ShadowQuality>(n));
        settings::save();
        settings::load(file);
        CHECK(settings::get().shadow_quality == static_cast<renderer::ShadowQuality>(n));
    }

    std::ofstream(file) << "shadow_quality = invalid\n";
    settings::load(file);
    CHECK(settings::get().shadow_quality == settings::Settings{}.shadow_quality);
}

// What the direction checks read when a light has no direction: NaNs, which fail every one.
constexpr std::array<float, 3> kNoDirection = {
    std::numeric_limits<float>::quiet_NaN(),
    std::numeric_limits<float>::quiet_NaN(),
    std::numeric_limits<float>::quiet_NaN(),
};

// Checks that the sun and fill light keys round-trip and bad values fall back to defaults.
void test_sunlight_settings(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    CHECK(!settings::Settings{}.sun_light.travel_direction());
    CHECK(!settings::Settings{}.sun_light.direct_colour());
    std::ofstream(file) << "sun_direction_override = 1\nsun_azimuth = 90\nsun_elevation = 0\n"
                           "sun_colour_override = 1\nsun_colour_r = 0\nsun_colour_g = 0.5\n"
                           "sun_colour_b = 0.75\nsun_intensity = 2.25\nsun_shadow_distance = 420\n"
                           "fill_direction_override = 1\nfill_azimuth = 0\nfill_elevation = -90\n"
                           "fill_colour_override = 1\nfill_colour_r = 0.125\nfill_colour_g = 0.25\n"
                           "fill_colour_b = 1\nfill_intensity = 0.5\nfill_shadow_distance = 320\n";
    settings::load(file);
    auto direction = settings::get().sun_light.travel_direction();

    CHECK(direction.has_value());
    // An empty direction has failed above; NaNs then fail the checks of its parts too.
    const std::array<float, 3> sun = direction.value_or(kNoDirection);

    CHECK(std::abs(sun[0]) < 1e-6f);
    CHECK(std::abs(sun[1] + 1.f) < 1e-6f);
    CHECK(std::abs(sun[2]) < 1e-6f);
    settings::get().sun_light.elevation = 90;
    settings::save();
    settings::load(file);
    CHECK(settings::get().sun_light.direction_override);
    CHECK(settings::get().sun_light.azimuth == 90);
    CHECK((settings::get().sun_light.direct_colour() == std::array{0.f, .5f, .75f}));
    CHECK(settings::get().sun_light.intensity == 2.25f);
    CHECK(settings::get().sun_light.shadow_distance == 420.f);
    const auto& fill = settings::get().fill_light;

    CHECK(fill.intensity == .5f);
    CHECK(fill.shadow_distance == 320.f);
    CHECK((fill.direct_colour() == std::array{.125f, .25f, 1.f}));
    const auto fill_direction = fill.travel_direction();

    CHECK(fill_direction.has_value());
    CHECK(std::abs(fill_direction.value_or(kNoDirection)[2] - 1.f) < 1e-6f);
    direction = settings::get().sun_light.travel_direction();
    CHECK(std::abs(direction.value_or(kNoDirection)[2] + 1.f) < 1e-6f);
    settings::get().sun_light.direction_override = false;
    CHECK(!settings::get().sun_light.travel_direction());
    std::ofstream(file) << "sun_direction_override = bad\nsun_azimuth = nan\nsun_elevation = 91\n"
                           "sun_colour_override = 1\nsun_colour_r = nan\nsun_colour_g = -1\n"
                           "sun_colour_b = 2\nsun_intensity = nan\nfill_intensity = 9\n"
                           "sun_shadow_distance = -1\nfill_shadow_distance = level\n";
    settings::load(file);
    CHECK(!settings::get().sun_light.direction_override);
    CHECK(settings::get().sun_light.azimuth == 0);
    CHECK(settings::get().sun_light.elevation == 45);
    CHECK((settings::get().sun_light.direct_colour() == std::array{1.f, 1.f, 1.f}));
    CHECK(settings::get().sun_light.intensity == 1.f);
    CHECK(settings::get().fill_light.intensity == 1.f);
    CHECK(!settings::get().sun_light.shadow_distance);
    CHECK(!settings::get().fill_light.shadow_distance);
}

// Checks that the light profile carries the level's lights and the player's fill light overrides.
void test_directional_light_profile_copy() {
    using namespace openrac;
    scene::LevelData level;

    level.fill_light = true;
    level.directional_lights[0].colour = renderer::Vec3{.5f, 0.f, 1.f};
    level.directional_lights[0].intensity = 8.f;
    level.directional_lights[0].shadow_distance = 384.f;
    level.directional_lights[1].shadow_distance = 256.f;
    settings::Settings settings;
    auto& fill = settings.fill_light;

    fill.intensity = 4.5f;
    fill.colour_override = true;
    fill.colour = {.25f, 0.f, 1.f};
    fill.direction_override = true;
    fill.elevation = 90;
    fill.shadow_distance = 320.f;
    json::Value profile;
    std::string error;

    CHECK(json::parse(settings.directional_lights_json(level), profile, error));
    CHECK(profile["fill_light"].boolean());
    CHECK(profile["main"]["intensity"].number() == 8);
    CHECK(profile["main"]["colour"][0].number() == .5);
    CHECK(profile["main"]["direction"].is_null());
    CHECK(profile["main"]["shadow_distance"].number() == 384);
    CHECK(profile["fill"]["intensity"].number() == 4.5);
    CHECK(profile["fill"]["colour"][0].number() == .25);
    CHECK(profile["fill"]["direction"][2].number() == -1);
    CHECK(profile["fill"]["shadow_distance"].number() == 320);

    settings.fill_light_override = false;
    CHECK(json::parse(settings.directional_lights_json(level), profile, error));
    CHECK(!profile["fill_light"].boolean());
    CHECK(profile["fill"]["intensity"].number() == 4.5);
    CHECK(profile["fill"]["shadow_distance"].number() == 320);

    settings.reset_enhanced();
    CHECK(settings.fill_light_enabled(true));
    CHECK(!settings.fill_light_enabled(false));
    CHECK((settings.shadow_cascades(nullptr) == renderer::DirectionalShadowCascades{4, 0}));
    CHECK((settings.shadow_cascades(&level) == renderer::DirectionalShadowCascades{2, 1}));

    level.directional_shadow_cascades = renderer::DirectionalShadowCascades{4, 0};
    CHECK((settings.shadow_cascades(&level) == renderer::DirectionalShadowCascades{4, 0}));
    CHECK(json::parse(settings.directional_lights_json(level), profile, error));
    CHECK(profile["shadow_cascades"]["main"].number() == 4);
    CHECK(profile["shadow_cascades"]["fill"].number() == 0);

    level.fill_light = false;
    level.directional_lights[1] = {};
    settings.fill_light_override = true;
    settings.shadow_cascade_override = renderer::DirectionalShadowCascades{1, 3};
    CHECK((settings.shadow_cascades(&level) == renderer::DirectionalShadowCascades{1, 3}));
    settings.shadow_cascade_override = renderer::DirectionalShadowCascades{4, 3};
    CHECK((settings.shadow_cascades(&level) == renderer::DirectionalShadowCascades{4, 0}));
    CHECK(json::parse(settings.directional_lights_json(level), profile, error));
    CHECK(profile["fill_light"].boolean());
    CHECK(profile["fill"]["colour"][0].number() == .25);
    CHECK(profile["fill"]["direction"][2].number() < 0);
}

// Persists all counter modes, wraps both directions and accepts existing boolean settings.
void test_frame_counter_modes(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    using settings::FrameCounter;
    settings::get().show_fps = FrameCounter::Off;

    // Each step forward wraps through the three modes.
    for (const auto expected : {FrameCounter::Basic, FrameCounter::Timings, FrameCounter::Off}) {
        settings::step_frame_counter(1);
        CHECK(settings::get().show_fps == expected);
        settings::save();
        settings::load(file);
        CHECK(settings::get().show_fps == expected);
    }

    settings::step_frame_counter(-1);
    CHECK(settings::get().show_fps == FrameCounter::Timings);
    CHECK(std::string(settings::name(FrameCounter::Timings)) == "CPU / GPU");

    // Each word for yes is the basic counter.
    for (const char* value : {"1", "on", "true", "yes"}) {
        std::ofstream(file) << "show_fps = " << value << "\n";
        settings::load(file);
        CHECK(settings::get().show_fps == FrameCounter::Basic);
    }

    // Each word for no, and each unknown value, is no counter.
    for (const char* value : {"0", "off", "3", "-1", "invalid"}) {
        std::ofstream(file) << "show_fps = " << value << "\n";
        settings::load(file);
        CHECK(settings::get().show_fps == FrameCounter::Off);
    }
}

// Checks that GPU breadcrumbs are on by default and their off value round-trips.
void test_gpu_breadcrumbs_setting(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    std::ofstream(file) << "show_fps = 0\n";
    settings::load(file);
    CHECK(settings::get().gpu_breadcrumbs);
    settings::get().gpu_breadcrumbs = false;
    settings::save();
    settings::load(file);
    CHECK(!settings::get().gpu_breadcrumbs);
}

// Returns the whole of `file` as text.
std::string read_file(const std::filesystem::path& file) {
    std::ifstream in(file);

    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A game's own options (keys game_*) load from the file and come back as written; a number past
// the file's range, or not a number, is no option and the caller's fallback answers.
void test_game_options_load_from_the_file(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    std::ofstream(file) << "game_language = 3\ngame_music_volume = 1024\n"
                           "game_sound_volume = 2000000\ngame_playback = loud\n";
    settings::load(file);
    CHECK(settings::game_option("game_language", 1) == 3);
    CHECK(settings::game_option("game_music_volume", -1) == 0x400);
    CHECK(settings::game_option("game_sound_volume", -1) == -1);
    CHECK(settings::game_option("game_playback", -1) == -1);
    CHECK(settings::game_option("game_missing", 7) == 7);
    settings::get().quick_phrases[0] = "Cześć! A = B";
    settings::get().quick_phrases[7] = "one\ngame_voice = 1";
    settings::save();
    settings::load(file);
    CHECK(settings::get().quick_phrases[0] == "Cześć! A = B");
    CHECK(settings::get().quick_phrases[7].empty());
    CHECK(!settings::game_option("game_voice", 0));
    std::ofstream(file) << "game_phrase_8 = wrong\ngame_phrase_7 = " << std::string(129, 'x')
                        << "\ngame_phrase_1 = " << std::string(128, 'z') << "\n";
    settings::load(file);
    CHECK(settings::get().quick_phrases[1].size() == 128);
    CHECK(settings::get().quick_phrases[7].empty());
}

// Both menus persist the same device key, match preferences and wheel text.
void test_online_preferences(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    std::ofstream(file) << "";
    settings::load(file);
    settings::set_game_option("game_voice_input", 9701);
    settings::set_game_option("game_chat_events", 0);
    settings::set_game_option("game_ping_markers", 0);
    settings::set_game_option("game_score_badges", 0);
    settings::set_game_option("game_voice_overlay", 0);
    settings::get().quick_phrases[4] = "Meet at the base!";
    settings::set_game_option("game_quick_n", 4);
    settings::load(file);
    CHECK(settings::game_option("game_voice_input", 0) == 9701);
    CHECK(!settings::game_option("game_chat_events", 1));
    CHECK(!settings::game_option("game_ping_markers", 1));
    CHECK(!settings::game_option("game_score_badges", 1));
    CHECK(!settings::game_option("game_voice_overlay", 1));
    CHECK(settings::game_option("game_quick_n", 0) == 4);
    CHECK(settings::get().quick_phrases[4] == "Meet at the base!");
}

// An option the game sets is saved and read back at the next load; setting the value it already
// has leaves the file as it is (the game sets its options every frame).
void test_game_options_are_saved_when_they_change(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    std::ofstream(file) << "";
    settings::load(file);
    settings::set_game_option("game_language", 2);
    settings::load(file);
    CHECK(settings::game_option("game_language", 1) == 2);
    CHECK(read_file(file).find("game_language = 2\n") != std::string::npos);
    // A file changed behind the settings' back is not written again for an unchanged value.
    std::ofstream(file) << "# untouched\n";
    settings::set_game_option("game_language", 2);
    CHECK(read_file(file) == "# untouched\n");
    settings::set_game_option("game_language", 4);
    CHECK(read_file(file).find("game_language = 4\n") != std::string::npos);
}

// The player's bindings load as the file wrote them, and survive a save the game makes for another
// setting: save() rewrites the whole file, so a key it did not write back would be lost.
void test_bindings_survive_a_save(const std::filesystem::path& file) {
    namespace settings = openrac::settings;

    std::ofstream(file) << "bind_cross = KeyF,PadWest\nbind_l2 = Digit1,PadLeftTrigger\n"
                           "bind_square =\ngame_language = 1\n";
    settings::load(file);
    const auto& binds = settings::get().bindings;

    CHECK(binds.size() == 3);
    CHECK(binds.at("bind_cross") == "KeyF,PadWest");
    CHECK(binds.at("bind_l2") == "Digit1,PadLeftTrigger");
    // An empty value is kept as it is: it means the port's default (platform/bindings.h).
    CHECK(binds.at("bind_square").empty());

    // The game sets one of its own options, which rewrites the file.
    settings::set_game_option("game_language", 4);
    const std::string written = read_file(file);

    CHECK(written.find("bind_cross = KeyF,PadWest\n") != std::string::npos);
    CHECK(written.find("bind_l2 = Digit1,PadLeftTrigger\n") != std::string::npos);
    settings::load(file);
    CHECK(settings::get().bindings.at("bind_cross") == "KeyF,PadWest");
}

// A first start covers the screen; a file that already says how the window is keeps it.
void test_first_start_display(const std::filesystem::path& file) {
    using namespace openrac;
    using settings::DisplayMode;
    const auto mode_after = [&](const char* text, bool scripted) {
        std::filesystem::remove(file);

        // No text means no file at all.
        if (text != nullptr) {
            std::ofstream(file) << text;
        }

        settings::load(file);
        settings::first_start_display(scripted);
        return settings::get().display_mode;
    };
    // No file at all, or one without the key (the launcher writes some keys before a first game).
    CHECK(mode_after(nullptr, false) == DisplayMode::Borderless);
    CHECK(mode_after("enhanced_rendering = 1\n", false) == DisplayMode::Borderless);
    // A player's own choice stays, whatever it is.
    CHECK(mode_after("display_mode = windowed\n", false) == DisplayMode::Windowed);
    // The old exclusive full screen is borderless now.
    CHECK(mode_after("display_mode = fullscreen\n", false) == DisplayMode::Borderless);
    CHECK(mode_after("display_mode = something\n", false) == DisplayMode::Windowed);
    // The older key: false is a choice of the window too.
    CHECK(mode_after("fullscreen = false\n", false) == DisplayMode::Windowed);
    CHECK(mode_after("fullscreen = true\n", false) == DisplayMode::Borderless);
    // Checks and tools keep the window.
    CHECK(mode_after(nullptr, true) == DisplayMode::Windowed);
    // Once saved, the file has the key, and a later start reads it as it is.
    mode_after(nullptr, false);
    settings::get().display_mode = DisplayMode::Windowed;  // the player pressed F11
    settings::save();
    settings::load(file);
    CHECK(!settings::first_start_display(false));
    CHECK(settings::get().display_mode == DisplayMode::Windowed);
    std::filesystem::remove(file);
}

// Weak phone and desktop GPUs by their renderer names; mid-range and big ones are not.
void test_low_end_gpu() {
    using openrac::settings::low_end_gpu;
    CHECK(low_end_gpu("Adreno (TM) 610"));
    CHECK(low_end_gpu("Adreno (TM) 618 (Vulkan)"));
    CHECK(low_end_gpu("Mali-G52 MC2"));
    CHECK(low_end_gpu("Mali-T830"));
    CHECK(low_end_gpu("PowerVR Rogue GE8320"));
    CHECK(low_end_gpu("Intel(R) UHD Graphics 620"));
    CHECK(low_end_gpu("Mesa Intel(R) HD Graphics 4600 (HSW GT2)"));
    CHECK(low_end_gpu("Intel(R) Iris(R) Xe Graphics"));
    CHECK(low_end_gpu("AMD Radeon(TM) Vega 8 Graphics"));
    CHECK(low_end_gpu("AMD Radeon R7 Graphics"));
    CHECK(low_end_gpu("AMD Radeon(TM) Graphics"));
    CHECK(low_end_gpu("NVIDIA GeForce MX250"));
    CHECK(low_end_gpu("NVIDIA GeForce GT 1030"));
    CHECK(!low_end_gpu("Adreno (TM) 830 (Vulkan)"));
    CHECK(!low_end_gpu("Intel(R) Arc(TM) A770 Graphics"));
    CHECK(!low_end_gpu("AMD Radeon 780M Graphics"));
    CHECK(!low_end_gpu("AMD Radeon RX 580 Series"));
    CHECK(!low_end_gpu("Radeon RX Vega 64"));
    CHECK(!low_end_gpu("NVIDIA GeForce GTX 1060 6GB"));
    CHECK(!low_end_gpu("Adreno (TM) 740"));
    CHECK(!low_end_gpu("Mali-G710 MC10"));
    CHECK(!low_end_gpu("NVIDIA GeForce RTX 3060"));
    CHECK(!low_end_gpu("llvmpipe (LLVM 20.1.2, 256 bits)"));
}

// A start on a weak GPU turns multisampling off and takes the game's draw distance, but only for
// keys the file does not name, and never in a scripted run.
void test_first_start_graphics(const std::filesystem::path& file) {
    using namespace openrac;
    const auto after = [&](const char* text, const char* gpu, bool scripted) {
        std::filesystem::remove(file);

        // No text means no file at all.
        if (text != nullptr) {
            std::ofstream(file) << text;
        }

        settings::load(file);
        settings::first_start_graphics(gpu, scripted);
        return std::pair{settings::get().msaa, settings::get().draw_distance};
    };
    const int msaa = settings::Settings{}.msaa;
    const int distance = settings::Settings{}.draw_distance;

    CHECK((after(nullptr, "Adreno (TM) 610", false) == std::pair{1, 100}));
    CHECK((after(nullptr, "Adreno (TM) 830", false) == std::pair{msaa, distance}));
    CHECK((after(nullptr, "Adreno (TM) 610", true) == std::pair{msaa, distance}));
    CHECK((after("msaa = 2\n", "Adreno (TM) 610", false) == std::pair{2, 100}));
    CHECK((after("draw_distance = 0\n", "Adreno (TM) 610", false) == std::pair{1, 0}));
    std::filesystem::remove(file);
}

// The menu bar's key: the one under Escape unless the file names another, which a save keeps.
void test_menu_bar_key(const std::filesystem::path& file) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    CHECK(settings::get().menu_bar_key == "`");
    settings::get().menu_bar_key = "F4";
    settings::save();
    settings::load(file);
    CHECK(settings::get().menu_bar_key == "F4");
    std::ofstream(file) << "menu_bar_key = Alt\n";
    settings::load(file);
    CHECK(settings::get().menu_bar_key == "Alt");
    std::ofstream(file) << "menu_bar_key = \n";
    settings::load(file);
    CHECK(settings::get().menu_bar_key == "`");
    // The texture pack's key: Ctrl+F2 unless the file names another, which a save keeps.
    CHECK(settings::get().texture_pack_key == "Ctrl+F2");
    settings::get().texture_pack_key = "F7";
    settings::save();
    settings::load(file);
    CHECK(settings::get().texture_pack_key == "F7");
    // The controller button: Start+Select by default, any name kept, "none" too.
    CHECK(settings::get().menu_bar_button == "start+back");
    settings::get().menu_bar_button = "none";
    settings::save();
    settings::load(file);
    CHECK(settings::get().menu_bar_button == "none");
    std::ofstream(file) << "menu_button = misc1\n";
    settings::load(file);
    CHECK(settings::get().menu_bar_button == "misc1");
    // An older file's menu_bar_button: its old default, L3, becomes Start+Select; another pick
    // carries over; menu_button wins over it, before or after it.
    std::ofstream(file) << "menu_bar_button = leftstick\n";
    settings::load(file);
    CHECK(settings::get().menu_bar_button == "start+back");
    std::ofstream(file) << "menu_bar_button = paddle1\n";
    settings::load(file);
    CHECK(settings::get().menu_bar_button == "paddle1");
    std::ofstream(file) << "menu_button = leftstick\nmenu_bar_button = paddle1\n";
    settings::load(file);
    CHECK(settings::get().menu_bar_button == "leftstick");
    std::filesystem::remove(file);
}

// Returns the keys of `text`'s setting lines in their order, comment lines left out.
std::vector<std::string> keys_of(const std::string& text) {
    std::vector<std::string> keys;
    std::istringstream lines(text);
    std::string line;

    // Each line with a key and a value gives its key; comment lines give none.
    while (std::getline(lines, line)) {
        const auto eq = line.find(" = ");

        // A heading comment holds no setting.
        if (!line.starts_with('#') && eq != std::string::npos) {
            keys.push_back(line.substr(0, eq));
        }
    }

    return keys;
}

// Appends the keys write_directional_light writes for the sun, then for the fill, to `keys`.
void add_light_keys(std::vector<std::string>& keys) {
    // The sun's nine keys, then the fill's.
    for (const char* light : {"sun", "fill"}) {
        // Each key of write_directional_light, behind the light's name.
        for (const char* part :
             {"direction_override",
              "azimuth",
              "elevation",
              "colour_override",
              "colour_r",
              "colour_g",
              "colour_b",
              "intensity",
              "shadow_distance"}) {
            keys.push_back(std::string(light) + "_" + part);
        }
    }
}

// Appends the keys write_picture writes after the lights' to `keys`.
void add_effect_keys(std::vector<std::string>& keys) {
    keys.insert(
        keys.end(),
        {"gtao",
         "gtao_quality",
         "gtao_slices",
         "gtao_steps",
         "gtao_half_resolution",
         "gtao_hi_z",
         "gtao_radius",
         "gtao_strength",
         "texture_filter",
         "effects_detail",
         "transparent_back_faces_first",
         "early_lighting_quality",
         "temporal_quality",
         "bloom_enabled",
         "bloom_strength",
         "bloom_threshold",
         "bloom_knee",
         "bloom_scatter",
         "agx_preview",
         "agx_exposure",
         "agx_brightness",
         "motion_blur",
         "lily_momentum",
         "motion_blur_strength",
         "motion_blur_quality",
         "motion_blur_radius",
         "motion_blur_samples",
         "motion_blur_min_motion",
         "motion_blur_spread",
         "motion_blur_depth_tolerance",
         "motion_blur_cutscene_multiplier",
         "temporal_sharpness",
         "anisotropy",
         "hdr",
         "hdr_paper_white",
         "hdr_peak",
         "hdr_highlights",
         "hdr_sdr_hue",
         "hdr_sdr_chroma",
         "hdr_blowout"}
    );
}

// The keys write_picture writes, in its order (settings.cpp, write_picture and
// write_directional_light).
std::vector<std::string> picture_keys() {
    std::vector<std::string> keys = {
        "aspect",
        "aspect_custom",
        "hud_place",
        "picture_bars",
        "gameplay_fov",
        "render_scale",
        "msaa",
        "enhanced_rendering",
        "live_map_backdrop",
        "enhanced_graphics",
        "volumetric_quality",
        "shadow_quality",
        "shadow_filter",
        "enhanced_shadows",
        "bounced_light",
        "reflection_probes",
        "modern_water",
        "texture_pack",
        "own_texture_pack",
        "pcsx2_pack_background",
        "pcsx2_pack_precache",
        "probe_spheres",
        "medial_axis_debug",
        "ceiling_area_lights",
        "environment_probe_debug",
        "probe_gi_multiplier",
        "nanotech_light",
        "nanotech_light_red",
        "nanotech_light_green",
        "nanotech_light_blue",
        "nanotech_light_brightness",
        "nanotech_light_range",
        "probe_normal_bias",
        "probe_view_bias",
    };

    add_light_keys(keys);
    add_effect_keys(keys);

    return keys;
}

// A default save writes its keys in a fixed order: the window's, the picture's, the rest, then
// every game fix (pinned as found before the save() split; the order is save()'s).
void test_a_default_save_writes_its_keys_in_order(const std::filesystem::path& file) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    settings::save();
    std::vector<std::string> want = {"display_mode", "monitor"};
    const std::vector<std::string> picture = picture_keys();

    want.insert(want.end(), picture.begin(), picture.end());
    want.insert(
        want.end(),
        {"menu_size",
         "vsync",
         "frame_rate",
         "show_fps",
         "fps_place",
         "gpu_breadcrumbs",
         "menu_bar_key",
         "texture_pack_key",
         "menu_button",
         "mute_unfocused",
         "photo_metadata",
         "photo_size",
         "photo_shape",
         "photo_file",
         "draw_distance",
         "active_distance",
         "responsive_controls",
         "low_latency_frames",
         "skip_cutscenes",
         "expanded_cutscenes",
         "volume",
         "touch_scale",
         "touch_camera",
         "touch_style"}
    );

    // Every fix of the table, in the table's order, after the settings.
    for (int i = 0; i < fixes::count(); ++i) {
        want.emplace_back(fixes::fix(i).key);
    }

    CHECK(keys_of(read_file(file)) == want);
    std::filesystem::remove(file);
}

// A default save writes the words that read back as the defaults: "auto", "level", "display",
// "match" and the enums' first names (pinned as found).
void test_a_default_save_writes_the_default_words(const std::filesystem::path& file) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    settings::save();
    const std::string text = read_file(file);

    // Each line as save() writes the default (settings.cpp's name tables, first entries).
    for (const char* line :
         {"\ndisplay_mode = windowed\n",
          "\naspect = 4:3\n",
          "\naspect_custom = 16:9\n",
          "\nhud_place = edges\n",
          "\nanisotropy = auto\n",
          "\nsun_shadow_distance = level\n",
          "\nfill_shadow_distance = level\n",
          "\nframe_rate = display\n",
          "\nshow_fps = 0\n",
          "\nfps_place = top_left\n",
          "\nactive_distance = match\n",
          "\nmotion_blur_quality = performance\n",
          "\ngtao_quality = performance\n",
          "\nmenu_button = start+back\n",
          "\nvsync = on\n",
          "\nhdr = off\n"}) {
        CHECK(text.find(line) != std::string::npos);
    }

    // A 0 x 0 window, an empty pad layout and the detailed log off are left out.
    for (const char* key : {"window_size", "touch_layout", "verbose_log", "kbm_"}) {
        CHECK(text.find(key) == std::string::npos);
    }

    std::filesystem::remove(file);
}

// picture_lines is write_picture's lines and then the draw and active distance's, in that order.
void test_picture_lines_are_the_picture_keys_and_the_distances(const std::filesystem::path& file) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    std::vector<std::string> want = picture_keys();

    want.emplace_back("draw_distance");
    want.emplace_back("active_distance");
    CHECK(keys_of(settings::picture_lines()) == want);
    settings::get().original_active_distance = true;
    CHECK(settings::picture_lines().ends_with("draw_distance = 400\nactive_distance = original\n"));
}

// The summary line of the defaults, from summary()'s format and the Settings defaults.
void test_the_summary_of_the_defaults(const std::filesystem::path& file) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    CHECK(
        settings::summary()
        == "windowed (default size, display 0), picture 4:3, 100% scale, 4 sample(s), anisotropy "
           "auto, frames display, vsync on, volume 100"
    );
    // A window size, a cap, a count of anisotropy and the detailed log each show.
    auto& s = settings::get();

    s.window_width = 1280;
    s.window_height = 720;
    s.frame_rate = settings::FrameRate::Capped;
    s.frame_cap = 144;
    s.anisotropy = 8;
    s.verbose_log = true;
    CHECK(
        settings::summary()
        == "windowed (1280x720, display 0), picture 4:3, 100% scale, 4 sample(s), anisotropy 8, "
           "frames 144, vsync on, volume 100, detailed log"
    );
}

// Saves `want` as the settings, reads the file back and returns what load() made of it.
openrac::settings::Settings saved_and_loaded(
    const std::filesystem::path& file, const openrac::settings::Settings& want
) {
    using namespace openrac;
    std::filesystem::remove(file);
    settings::load(file);
    settings::get() = want;
    settings::save();
    settings::load(file);

    return settings::get();
}

// The window's and picture's keys each come back from a save as they were set.
void test_window_and_picture_keys_round_trip(const std::filesystem::path& file) {
    using namespace openrac;
    settings::Settings want;

    want.display_mode = settings::DisplayMode::Borderless;
    want.monitor = 3;
    want.window_width = 1280;
    want.window_height = 720;
    want.aspect = settings::Aspect::Custom;
    want.aspect_custom_x = 21;
    want.aspect_custom_y = 9;
    want.hud = settings::Hud::Centre;
    want.gameplay_fov = 115;  // a five-point step between 80 and 120
    want.render_scale = 75;
    want.msaa = 8;
    want.enhanced_rendering = true;
#if !defined(__ANDROID__)
    CHECK(want.show_map_backdrop());
    want.effects_detail = renderer::render_opt::EffectsDetail::Low;
    CHECK(!want.show_map_backdrop() && want.live_map_backdrop);
#endif
    want.live_map_backdrop = false;
    want.enhanced_graphics = false;
    want.volumetric_quality = renderer::VolumetricQuality::High;
    want.shadow_quality = renderer::ShadowQuality::Low;
    want.shadow_filter = renderer::ShadowFilter::Fast;
    want.enhanced_shadows = false;
    want.texture_pack = false;
    want.own_texture_pack = false;
    want.pcsx2_pack_background = false;
    want.pcsx2_pack_precache = true;
    want.transparent_back_faces_first = true;
    want.early_lighting_quality = renderer::EarlyLightingQuality::High;
    want.temporal_quality = renderer::TemporalQuality::NativeAA;
    want.texture_filter = renderer::TextureFilter::Normal;
    want.effects_detail = renderer::render_opt::EffectsDetail::Low;
    want.anisotropy = 16;
    const settings::Settings got = saved_and_loaded(file, want);

    CHECK(got.display_mode == want.display_mode && got.monitor == want.monitor);
    CHECK(got.window_width == want.window_width && got.window_height == want.window_height);
    CHECK(got.aspect == want.aspect && got.hud == want.hud);
    CHECK(got.aspect_custom_x == want.aspect_custom_x);
    CHECK(got.aspect_custom_y == want.aspect_custom_y);
    CHECK(got.gameplay_fov == want.gameplay_fov && got.render_scale == want.render_scale);
    CHECK(got.msaa == want.msaa && got.anisotropy == want.anisotropy);
    CHECK(!got.live_map_backdrop);
    CHECK(got.enhanced_rendering && !got.enhanced_graphics && !got.enhanced_shadows);
    CHECK(got.volumetric_quality == want.volumetric_quality);
    CHECK(got.shadow_quality == want.shadow_quality && got.shadow_filter == want.shadow_filter);
    CHECK(!got.texture_pack && !got.own_texture_pack);
    CHECK(!got.pcsx2_pack_background && got.pcsx2_pack_precache);
    CHECK(got.transparent_back_faces_first);
    CHECK(got.early_lighting_quality == want.early_lighting_quality);
    CHECK(got.temporal_quality == want.temporal_quality);
    CHECK(got.texture_filter == want.texture_filter);
    CHECK(got.effects_detail == want.effects_detail);
}

// The effects' tuning (nanotech light, occlusion, bloom, AgX, motion blur) comes back from a save
// as it was set; the numbers are halves, quarters and eighths, which print and read exactly.
void test_effects_tuning_round_trips(const std::filesystem::path& file) {
    using namespace openrac;
    settings::Settings want;

    want.nanotech_light = {false, {0.25f, 0.5f, 0.75f}, 4.5f, 6.25f};
    want.gtao = false;
    want.gtao_settings = {renderer::GtaoQuality::Low, 8, 12, false, true, 2.5f, 1.5f};
    want.bloom = {true, 0.5f, 2.5f, 0.25f, 0.75f};
    want.agx_preview = false;
    want.agx_exposure = -1.5f;
    want.agx_brightness = 0.75f;
    want.motion_blur = false;
    want.lily_momentum = 0.5f;
    want.motion_blur_strength = 0.75f;
    want.motion_blur_settings = {32, 24, 2.5f, 0.25f, 0.03125f, 1.5f, true};
    want.temporal_sharpness = 0.75f;
    const settings::Settings got = saved_and_loaded(file, want);

    CHECK(!got.nanotech_light.enabled && got.nanotech_light.colour == want.nanotech_light.colour);
    CHECK(got.nanotech_light.brightness == 4.5f && got.nanotech_light.range == 6.25f);
    CHECK(!got.gtao && got.gtao_settings.quality == renderer::GtaoQuality::Low);
    CHECK(got.gtao_settings.slices == 8 && got.gtao_settings.steps == 12);
    CHECK(!got.gtao_settings.half_resolution && got.gtao_settings.hi_z);
    CHECK(got.gtao_settings.radius == 2.5f && got.gtao_settings.strength == 1.5f);
    CHECK(got.bloom.enabled && got.bloom.strength == 0.5f && got.bloom.threshold == 2.5f);
    CHECK(got.bloom.knee == 0.25f && got.bloom.scatter == 0.75f);
    CHECK(!got.agx_preview && got.agx_exposure == -1.5f && got.agx_brightness == 0.75f);
    CHECK(!got.motion_blur && got.lily_momentum == 0.5f && got.motion_blur_strength == 0.75f);
    const auto& blur = got.motion_blur_settings;

    CHECK(blur.max_radius == 32 && blur.samples == 24 && blur.quality);
    CHECK(blur.min_motion == 2.5f && blur.spread == 0.25f);
    CHECK(blur.depth_tolerance == 0.03125f && blur.cutscene_multiplier == 1.5f);
    CHECK(got.temporal_sharpness == 0.75f);
}

// The HDR levels, the frames, the counter, the photo, the distances, the controls' switches, the
// volume, the pad style, the detailed log and the keyboard and mouse's keys come back from a save.
void test_the_other_keys_round_trip(const std::filesystem::path& file) {
    using namespace openrac;
    settings::Settings want;

    want.hdr = hdr::Mode::On;
    want.hdr_paper_white = 300;
    want.hdr_peak = 1000;
    want.hdr_highlights = 50;
    want.hdr_sdr_hue = 25;
    want.hdr_sdr_chroma = 75;
    want.hdr_blowout = 10;
    want.menu_size = 125;
    want.vsync = settings::VSync::Adaptive;
    want.frame_rate = settings::FrameRate::Capped;
    want.frame_cap = 144;
    want.fps_place = settings::FrameCounterPlace::BottomRight;
    want.gpu_breadcrumbs = false;
    want.mute_unfocused = true;
    want.photo_metadata = false;
    want.photo_size = "4K";
    want.photo_shape = "16:9";
    want.photo_file = "JPEG";
    want.draw_distance = 150;
    want.original_active_distance = true;
    want.responsive_controls = true;
    want.low_latency_frames = true;
    want.skip_cutscenes = false;
    want.expanded_cutscenes = true;
    want.volume = 40;
    want.touch_style = 1;
    want.verbose_log = true;
    want.keyboard_mouse = {{"look_speed", "3"}, {"invert", "1"}};
    const settings::Settings got = saved_and_loaded(file, want);

    CHECK(got.hdr == want.hdr && got.hdr_paper_white == 300 && got.hdr_peak == 1000);
    CHECK(got.hdr_highlights == 50 && got.hdr_sdr_hue == 25);
    CHECK(got.hdr_sdr_chroma == 75 && got.hdr_blowout == 10);
    CHECK(got.menu_size == 125 && got.vsync == want.vsync);
    CHECK(got.frame_rate == want.frame_rate && got.frame_cap == 144);
    CHECK(got.fps_place == want.fps_place && !got.gpu_breadcrumbs && got.mute_unfocused);
    CHECK(!got.photo_metadata && got.photo_size == "4K");
    CHECK(got.photo_shape == "16:9" && got.photo_file == "JPEG");
    CHECK(got.draw_distance == 150 && got.original_active_distance);
    CHECK(got.responsive_controls && got.low_latency_frames);
    CHECK(!got.skip_cutscenes && got.expanded_cutscenes);
    CHECK(got.volume == 40 && got.touch_style == 1 && got.verbose_log);
    CHECK(got.keyboard_mouse == want.keyboard_mouse);
    CHECK(read_file(file).find("kbm_look_speed = 3\n") != std::string::npos);
}

// Each named frame rate, and a cap at either end of the file's range, comes back from a save.
void test_frame_rates_round_trip(const std::filesystem::path& file) {
    using namespace openrac;
    using settings::FrameRate;

    // The three named rates, by their word.
    for (const FrameRate rate : {FrameRate::Original, FrameRate::Display, FrameRate::Unlimited}) {
        settings::Settings want;

        want.frame_rate = rate;
        CHECK(saved_and_loaded(file, want).frame_rate == rate);
    }

    // A cap at the file's least and most (kFrameCapMin, kFrameCapMax).
    for (const int cap : {settings::kFrameCapMin, settings::kFrameCapMax}) {
        settings::Settings want;

        want.frame_rate = FrameRate::Capped;
        want.frame_cap = cap;
        const settings::Settings got = saved_and_loaded(file, want);

        CHECK(got.frame_rate == FrameRate::Capped && got.frame_cap == cap);
    }
}

// Writes `text` as the file and loads it.
openrac::settings::Settings& loaded(const std::filesystem::path& file, const char* text) {
    std::ofstream(file, std::ios::trunc) << text;
    openrac::settings::load(file);
    return openrac::settings::get();
}

// White space around a key and a value (a carriage return too) is trimmed, a comment line and a
// line without "=" hold no setting, and the last line of a key wins.
void test_lines_are_trimmed_and_comments_skipped(const std::filesystem::path& file) {
    CHECK(loaded(file, "  monitor =  2  \r\n").monitor == 2);
    CHECK(loaded(file, "# monitor = 5\n").monitor == 0);
    CHECK(loaded(file, "   # monitor = 5\n").monitor == 0);
    CHECK(loaded(file, "monitor 5\n").monitor == 0);
    CHECK(loaded(file, "monitor = 2\nmonitor = 3\n").monitor == 3);
    // A value the port cannot read keeps the line before it.
    CHECK(loaded(file, "monitor = 2\nmonitor = 3x\n").monitor == 2);
}

// A number outside the range a key holds, or with text after it, keeps the default (the ranges
// are load()'s parse_int calls and the header's limits).
void test_numbers_out_of_range_keep_the_default(const std::filesystem::path& file) {
    const openrac::settings::Settings defaults;

    CHECK(loaded(file, "monitor = 65\n").monitor == 0);  // 64 the most
    CHECK(loaded(file, "render_scale = 24\nrender_scale = 401\n").render_scale == 100);
    CHECK(loaded(file, "render_scale = 25\n").render_scale == 25);    // the least
    CHECK(loaded(file, "render_scale = 400\n").render_scale == 400);  // the most
    CHECK(loaded(file, "volume = 101\n").volume == 100);
    CHECK(loaded(file, "volume = -1\n").volume == 100);
    CHECK(loaded(file, "menu_size = 251\nmenu_size = 49\n").menu_size == 100);
    CHECK(loaded(file, "touch_style = 2\n").touch_style == 0);
    CHECK(loaded(file, "hdr_highlights = 101\n").hdr_highlights == 100);
    CHECK(loaded(file, "gtao_slices = 13\n").gtao_settings.slices == defaults.gtao_settings.slices);
    CHECK(loaded(file, "gtao_steps = 3\n").gtao_settings.steps == defaults.gtao_settings.steps);
    const auto& blur = defaults.motion_blur_settings;

    CHECK(
        loaded(file, "motion_blur_radius = 0\n").motion_blur_settings.max_radius == blur.max_radius
    );
    CHECK(loaded(file, "motion_blur_samples = 65\n").motion_blur_settings.samples == blur.samples);
    CHECK(
        loaded(file, "motion_blur_depth_tolerance = 0.06\n").motion_blur_settings.depth_tolerance
        == blur.depth_tolerance
    );
    CHECK(
        loaded(file, "nanotech_light_range = 0.05\n").nanotech_light.range
        == defaults.nanotech_light.range
    );
    CHECK(loaded(file, "agx_exposure = 4.5\n").agx_exposure == defaults.agx_exposure);
}

// A window size and a custom shape need two numbers from 1 to 100000 with their own separator.
void test_pairs_need_their_separator_and_range(const std::filesystem::path& file) {
    // Each bad size keeps the default 0 x 0.
    for (const char* text :
         {"window_size = 0x720\n",
          "window_size = 1920*1080\n",
          "window_size = 1920x1080x\n",
          "window_size = 100001x720\n",
          "window_size = 1920\n"}) {
        const auto& s = loaded(file, text);

        CHECK(s.window_width == 0 && s.window_height == 0);
    }

    const auto& s = loaded(file, "aspect_custom = 21:9\naspect_custom = 64x27\n");

    CHECK(s.aspect_custom_x == 21 && s.aspect_custom_y == 9);
}

// A sample count is one of the list's: "off" and 0 read as 1, another number keeps the default.
void test_listed_counts(const std::filesystem::path& file) {
    CHECK(loaded(file, "msaa = off\n").msaa == 1);
    CHECK(loaded(file, "msaa = 0\n").msaa == 1);
    CHECK(loaded(file, "msaa = 3\n").msaa == 4);
    CHECK(loaded(file, "msaa = 16\n").msaa == 16);
    // Pinned as found: "anisotropy = 0" is the list's "off" (1), not "auto" (0), though the file
    // writes the default as "auto" and the header calls 0 the mode's default.
    CHECK(loaded(file, "anisotropy = 0\n").anisotropy == 1);
    CHECK(loaded(file, "anisotropy = off\n").anisotropy == 1);
    // Draw distance's list has 0 (Unlimited), so "off" is 1, which its list does not have.
    CHECK(loaded(file, "draw_distance = 0\n").draw_distance == 0);
    CHECK(loaded(file, "draw_distance = off\n").draw_distance == 400);
    CHECK(loaded(file, "draw_distance = 300\n").draw_distance == 400);
}

// A frame rate word or a cap within 20 to 1000; another keeps Display.
void test_frame_rate_words_and_caps(const std::filesystem::path& file) {
    using openrac::settings::FrameRate;
    CHECK(loaded(file, "frame_rate = 19\n").frame_rate == FrameRate::Display);
    CHECK(loaded(file, "frame_rate = 1001\n").frame_rate == FrameRate::Display);
    CHECK(loaded(file, "frame_rate = fast\n").frame_rate == FrameRate::Display);
    const auto& s = loaded(file, "frame_rate = 75\n");

    CHECK(s.frame_rate == FrameRate::Capped && s.frame_cap == 75);
    CHECK(loaded(file, "frame_rate = original\n").frame_rate == FrameRate::Original);
    CHECK(loaded(file, "frame_rate = unlimited\n").frame_rate == FrameRate::Unlimited);
}

// A file from before vsync waits for the display only at the Display rate; a vsync line, before or
// after, wins; a frame_rate line the port cannot read is no frame rate.
void test_an_old_file_takes_vsync_from_its_frame_rate(const std::filesystem::path& file) {
    using openrac::settings::VSync;
    CHECK(loaded(file, "frame_rate = display\n").vsync == VSync::On);
    CHECK(loaded(file, "frame_rate = 144\n").vsync == VSync::Off);
    CHECK(loaded(file, "frame_rate = unlimited\n").vsync == VSync::Off);
    CHECK(loaded(file, "frame_rate = 144\nvsync = adaptive\n").vsync == VSync::Adaptive);
    CHECK(loaded(file, "vsync = off\nframe_rate = display\n").vsync == VSync::Off);
    CHECK(loaded(file, "frame_rate = fast\n").vsync == VSync::On);
    // Pinned as found: an unreadable vsync line does not count as one, so the rate decides.
    CHECK(loaded(file, "vsync = sometimes\nframe_rate = 144\n").vsync == VSync::Off);
}

// An old file's keys: "low" volumetrics read as medium, a field of view snaps to the nearest
// five-point step (a half step rounds up), and the fullscreen switch turns a window borderless.
void test_old_values_are_migrated(const std::filesystem::path& file) {
    using namespace openrac;
    CHECK(
        loaded(file, "volumetric_quality = low\n").volumetric_quality
        == renderer::VolumetricQuality::Medium
    );
    // (87 + 2) / 5 * 5 is 85 and (88 + 2) / 5 * 5 is 90, in whole numbers.
    CHECK(loaded(file, "gameplay_fov = 87\n").gameplay_fov == 85);
    CHECK(loaded(file, "gameplay_fov = 88\n").gameplay_fov == 90);
    CHECK(loaded(file, "gameplay_fov = 121\n").gameplay_fov == settings::kDefaultGameplayFov);
    using settings::DisplayMode;
    CHECK(loaded(file, "fullscreen = yes\n").display_mode == DisplayMode::Borderless);
    CHECK(loaded(file, "fullscreen = maybe\n").display_mode == DisplayMode::Windowed);
    CHECK(
        loaded(file, "display_mode = borderless\nfullscreen = 0\n").display_mode
        == DisplayMode::Borderless
    );
    // Pinned as found: the fullscreen line after display_mode = windowed still turns the window
    // borderless, though load()'s comment says a file with both keys is display_mode's.
    CHECK(
        loaded(file, "display_mode = windowed\nfullscreen = 1\n").display_mode
        == DisplayMode::Borderless
    );
    CHECK(
        loaded(file, "fullscreen = 1\ndisplay_mode = windowed\n").display_mode
        == DisplayMode::Windowed
    );
}

// Going Commando's older cutscene_widescreen becomes expanded_cutscenes, its opposite; the other
// games never read it, and a newer file's own key wins.
void test_the_older_cutscene_key(const std::filesystem::path& dir) {
    using namespace openrac;

    // The settings a file of that name and text gives.
    const auto expanded = [&dir](const char* name, const char* text) {
        const std::filesystem::path file = dir / name;

        std::ofstream(file) << text;
        settings::load(file);
        std::filesystem::remove(file);

        return settings::get().expanded_cutscenes;
    };

    CHECK(expanded("rac2-ntsc.ini", "cutscene_widescreen = 0\n"));
    CHECK(!expanded("rac2-pal.ini", "cutscene_widescreen = 1\n"));
    CHECK(!expanded("rac2-pal.ini", "volume = 50\n"));
    CHECK(!expanded("rac2-pal.ini", "cutscene_widescreen = 0\nexpanded_cutscenes = 0\n"));
    CHECK(!expanded("rac1-ntsc.ini", "cutscene_widescreen = 0\n"));
}

// The keys the port no longer has (the strafe, the merged switches, the rim light's, the old
// resolution) are read without changing a setting, and a save leaves them out.
void test_dropped_keys_are_left_out_of_a_save(const std::filesystem::path& file) {
    using namespace openrac;
    const settings::Settings defaults;

    const auto& s = loaded(
        file,
        "strafe = 1\nlock_strafe = 1\nfresh_input = 1\ncamera_latch = 1\nresolution = 640x480\n"
        "movie_standard_aspect = 1\noriginal_lod = 1\nmenu_bar = 0\nrim_light = 1\n"
        "rim_light_strength = 9\nprobe_lighting = 0\n"
    );
    CHECK(!s.responsive_controls);
    CHECK(s.draw_distance == defaults.draw_distance && s.aspect == defaults.aspect);
    CHECK(s.enhanced_graphics == defaults.enhanced_graphics);
    settings::save();
    const std::vector<std::string> keys = keys_of(read_file(file));

    // None of the dropped keys is written back.
    for (const char* dropped :
         {"strafe",
          "lock_strafe",
          "fresh_input",
          "camera_latch",
          "resolution",
          "movie_standard_aspect",
          "original_lod",
          "menu_bar",
          "rim_light",
          "rim_light_strength",
          "probe_lighting"}) {
        CHECK(std::find(keys.begin(), keys.end(), dropped) == keys.end());
    }
}

// Words with a fixed list: an active distance other than its two words, an empty key name, and a
// photo's names kept as written.
void test_words_and_names(const std::filesystem::path& file) {
    CHECK(!loaded(file, "active_distance = far\n").original_active_distance);
    CHECK(loaded(file, "active_distance = original\n").original_active_distance);
    CHECK(loaded(file, "texture_pack_key = \n").texture_pack_key == "Ctrl+F2");
    CHECK(loaded(file, "menu_button = \n").menu_bar_button == "start+back");
    CHECK(loaded(file, "photo_size = \n").photo_size.empty());  // kept as written, empty too
    CHECK(loaded(file, "kbm_look = 2 3\n").keyboard_mouse.at("look") == "2 3");
    // A game option's value past the file's range (1000000) is not remembered.
    CHECK(loaded(file, "game_x = 1000001\n").game_options.empty());
    CHECK(loaded(file, "game_x = -1000000\n").game_options.at("game_x") == -1000000);
}

// A directional light key the light does not have changes nothing; the angles, intensity and
// shadow reach take their ends (settings.cpp parse_directional_light, shadow_settings.h).
void test_directional_light_keys_and_ends(const std::filesystem::path& file) {
    using namespace openrac;
    const settings::DirectionalLightSettings defaults;
    const auto& bad = loaded(file, "sun_bogus = 1\nfill_colour_a = 0\nsun_colour_r = 0.5x\n");

    CHECK(bad.sun_light.colour == defaults.colour && bad.fill_light.colour == defaults.colour);
    const auto& s = loaded(
        file,
        "sun_azimuth = -180\nsun_elevation = -90\nsun_intensity = 8\nsun_shadow_distance = 16\n"
        "fill_azimuth = 180\nfill_elevation = 90\nfill_intensity = 0\n"
        "fill_shadow_distance = 1024\n"
    );
    CHECK(s.sun_light.azimuth == -180.f && s.sun_light.elevation == -90.f);
    CHECK(s.sun_light.intensity == settings::DirectionalLightSettings::kMaxIntensity);
    CHECK(s.sun_light.shadow_distance == renderer::kMinDirectionalShadowDistance);
    CHECK(s.fill_light.azimuth == 180.f && s.fill_light.elevation == 90.f);
    CHECK(s.fill_light.intensity == 0.f);
    CHECK(s.fill_light.shadow_distance == renderer::kMaxDirectionalShadowDistance);
    const auto& past =
        loaded(file, "sun_azimuth = 181\nsun_shadow_distance = 15\nfill_shadow_distance = 1025\n");
    CHECK(past.sun_light.azimuth == defaults.azimuth);
    CHECK(!past.sun_light.shadow_distance && !past.fill_light.shadow_distance);
    // "level" after a reach clears it.
    CHECK(!loaded(file, "sun_shadow_distance = 64\nsun_shadow_distance = level\n")
               .sun_light.shadow_distance);
}

// The output gain is the volume over 100, held to 0 to 100, and 0 while muted or quiet; load()
// takes the file's volume.
void test_the_output_gain(const std::filesystem::path& file) {
    using namespace openrac;
    CHECK(loaded(file, "volume = 40\n").volume == 40);
    CHECK(settings::output_gain() == 40.0f / 100.0f);
    settings::set_volume(25);
    CHECK(settings::output_gain() == 0.25f);
    settings::set_volume(150);
    CHECK(settings::get().volume == 100 && settings::output_gain() == 1.0f);
    settings::set_volume(-5);
    CHECK(settings::get().volume == 0 && settings::output_gain() == 0.0f);
    settings::set_volume(50);
    settings::set_muted(true);
    CHECK(settings::output_gain() == 0.0f);
    settings::set_muted(false);
    CHECK(settings::output_gain() == 0.5f);
    settings::set_quiet(true);
    CHECK(settings::output_gain() == 0.0f);
    settings::set_quiet(false);
    CHECK(settings::output_gain() == 0.5f);
}

// The menu's choices put Off before the quality levels; the draw distance's factor is the percent
// over 100; the fill light follows the session's override over the level's.
void test_the_header_helpers() {
    using namespace openrac;
    settings::Settings s;

    s.enhanced_shadows = false;
    CHECK(s.shadow_quality_choice() == 0);
    s.set_shadow_quality_choice(1);
    CHECK(s.enhanced_shadows && s.shadow_quality == renderer::ShadowQuality::Low);
    CHECK(s.shadow_quality_choice() == 1);
    s.gtao = false;
    CHECK(s.occlusion_quality_choice() == 0);
    s.set_occlusion_quality_choice(3);  // Quality, the third level, plus one
    CHECK(s.gtao && s.gtao_settings.quality == renderer::GtaoQuality::Quality);
    CHECK(s.occlusion_quality_choice() == 3);
    s.draw_distance = 150;
    CHECK(s.draw_distance_scale() == 1.5f && !s.original_draw_distance());
    s.draw_distance = 100;
    CHECK(s.draw_distance_scale() == 1.0f && s.original_draw_distance());
    s.draw_distance = 0;
    CHECK(s.draw_distance_scale() == 0.0f);
    CHECK(s.fill_light_enabled(true) && !s.fill_light_enabled(false));
    s.fill_light_override = false;
    CHECK(!s.fill_light_enabled(true));
    // 0.25 + (0.75 - 0.5) * 1.6 is 0.65, within a float's rounding.
    s.agx_brightness = 0.75f;
    CHECK(std::abs(s.adjusted_agx_exposure() - 0.65f) < 1e-6f);
}

// The model numbers' ends: Adreno below 640, Mali-G below 70, Vega up to 11, Radeon R up to 7 with
// " Graphics" after it (settings.cpp low_end_gpu's limits).
void test_low_end_gpu_ends() {
    using openrac::settings::low_end_gpu;
    CHECK(low_end_gpu("Adreno (TM) 630"));
    CHECK(!low_end_gpu("Adreno (TM) 640"));
    CHECK(low_end_gpu("Mali-G68 MC4"));
    CHECK(!low_end_gpu("Mali-G71 MP2"));
    CHECK(low_end_gpu("Mali-400 MP"));
    CHECK(low_end_gpu("AMD Radeon(TM) Vega 11 Graphics"));
    CHECK(!low_end_gpu("AMD Radeon(TM) Vega 12 Graphics"));
    CHECK(!low_end_gpu("AMD Radeon R9 200 Series"));
    CHECK(!low_end_gpu("AMD Radeon R7 M260"));  // no " Graphics": a laptop's own card
    CHECK(!low_end_gpu("NVIDIA GeForce GTX 750"));
    CHECK(!low_end_gpu(""));
    // Pinned as found: the Mali-G310 (a 2022 entry GPU) reads as model 310, past 70, so not weak.
    CHECK(!low_end_gpu("Mali-G310"));
}

// Checks the occlusion and lighting debug defaults, and that the two debug switches round-trip.
void test_the_lighting_debug_defaults(const std::filesystem::path& file) {
    using namespace openrac;

    settings::load(file);
    CHECK(settings::get().gtao);
    CHECK(!settings::get().ceiling_area_lights);
    CHECK(!settings::get().medial_axis_debug);
    CHECK(!settings::get().environment_probe_debug);
    settings::get().medial_axis_debug = true;
    settings::get().ceiling_area_lights = true;
    settings::save();
    settings::load(file);
    CHECK(settings::get().ceiling_area_lights);
    CHECK(settings::get().medial_axis_debug);
    CHECK(settings::get().temporal_quality == settings::Settings{}.temporal_quality);
}

// Checks, from a file without keys, the texture filter and anisotropy defaults, their round trips
// and the filter words that are no longer offered.
void test_texture_filter_and_anisotropy(const std::filesystem::path& file) {
    using namespace openrac;

    // The tests above leave their own values; the checks below start from a file without keys.
    std::filesystem::remove(file);
    settings::load(file);
    CHECK(settings::get().texture_filter == renderer::TextureFilter::EdgeAware);
    CHECK(settings::get().anisotropy == 0);
    CHECK(settings::get().anisotropy_samples(true) == 4);
    CHECK(settings::get().anisotropy_samples(false) == 1);
    // Saving another setting keeps the backend-dependent default automatic.
    settings::save();
    settings::load(file);
    CHECK(settings::get().anisotropy == 0);

    // Each anisotropy count reads, applies to both modes and survives a save.
    for (const int samples : settings::kAnisotropies) {
        std::ofstream(file) << "anisotropy = " << samples << "\n";
        settings::load(file);
        CHECK(settings::get().anisotropy_samples(true) == samples);
        CHECK(settings::get().anisotropy_samples(false) == samples);
        settings::save();
        settings::load(file);
        CHECK(settings::get().anisotropy == samples);
    }

    // "auto" and an unknown word keep the mode's default.
    for (const char* value : {"auto", "invalid"}) {
        std::ofstream(file) << "anisotropy = " << value << "\n";
        settings::load(file);
        CHECK(settings::get().anisotropy_samples(true) == 4);
        CHECK(settings::get().anisotropy_samples(false) == 1);
    }

    // Each filter survives a save and a load.
    for (auto filter : {renderer::TextureFilter::Normal, renderer::TextureFilter::EdgeAware}) {
        settings::get().texture_filter = filter;
        settings::save();
        settings::get().texture_filter = renderer::TextureFilter::Normal;
        settings::load(file);
        CHECK(settings::get().texture_filter == filter);
    }

    CHECK(std::string(settings::name(renderer::TextureFilter::EdgeAware)) == "Edge-aware (2x)");
    CHECK(std::string(settings::name(renderer::TextureFilter::Count)) == "Edge-aware (2x)");
    std::ofstream(file) << "texture_filter = bspline\n";
    settings::load(file);
    CHECK(settings::get().texture_filter == renderer::TextureFilter::EdgeAware);
    std::ofstream(file) << "texture_filter = catmull-rom\n";
    settings::load(file);
    CHECK(settings::get().texture_filter == renderer::TextureFilter::EdgeAware);
    std::ofstream(file) << "texture_filter = unknown\n";
    settings::load(file);
    CHECK(settings::get().texture_filter == renderer::TextureFilter::EdgeAware);
}

// Checks the enhanced rendering defaults, an old file's missing keys, and that a legacy probe
// preference is dropped from the save.
void test_enhanced_defaults_and_old_files(const std::filesystem::path& file) {
    using namespace openrac;

    // Enhanced rendering is off until the player turns it on (the launcher's Mods entry).
    CHECK(!settings::get().enhanced_rendering);
    CHECK(settings::get().enhanced_graphics);
    CHECK(settings::get().enhanced_shadows);
    CHECK(!settings::get().probe_spheres);
    CHECK(settings::get().probe_gi_multiplier == 1.0f);
    CHECK(settings::get().probe_normal_bias == 0.5f);
    CHECK(settings::get().probe_view_bias == 0.5f);
    CHECK(settings::get().gtao_settings.strength == 1.0f);
    CHECK(settings::get().gtao_settings.quality == renderer::GtaoQuality::Performance);
    // An old file keeps the defaults for keys it does not contain.
    std::ofstream(file) << "gtao = 1\ngtao_strength = 0.7\n";
    settings::load(file);
    CHECK(settings::get().texture_filter == renderer::TextureFilter::EdgeAware);
    auto& options = settings::get();

    CHECK(options.enhanced_graphics && options.gtao);
    CHECK(!options.enhanced_rendering);
    CHECK(options.gtao_settings.quality == renderer::GtaoQuality::Performance);
    CHECK(options.enhanced_shadows);
    // A legacy disabled probe preference cannot disable required enhanced lighting.
    std::ofstream(file) << "enhanced_graphics = 1\nprobe_lighting = 0\n";
    settings::load(file);
    CHECK(options.enhanced_graphics);
    settings::save();
    const std::string migrated{std::istreambuf_iterator<char>(std::ifstream(file).rdbuf()), {}};

    CHECK(migrated.find("probe_lighting =") == std::string::npos);
}

// Checks that the enhanced and probe settings round-trip, and their bad values keep the defaults.
void test_probe_settings_round_trip(const std::filesystem::path& file) {
    using namespace openrac;
    auto& options = settings::get();

    options.gtao_settings.strength = .7f;
    options.enhanced_rendering = true;
    options.enhanced_graphics = false;
    options.enhanced_shadows = false;
    options.probe_spheres = true;
    options.environment_probe_debug = true;
    CHECK(options.probe_normal_bias == 0.5f && options.probe_view_bias == 0.5f);
    options.probe_gi_multiplier = 2.5f;
    options.probe_normal_bias = 0.25f;
    options.probe_view_bias = 1.25f;
    settings::save();
    options = settings::Settings{};
    settings::load(file);
    CHECK(options.enhanced_rendering);
    CHECK(!options.enhanced_graphics);
    CHECK(options.probe_spheres);
    CHECK(options.environment_probe_debug);
    CHECK(!options.enhanced_shadows);
    CHECK(options.probe_gi_multiplier == 2.5f);
    CHECK(options.probe_normal_bias == 0.25f);
    CHECK(options.probe_view_bias == 1.25f);
    CHECK(options.gtao && std::abs(options.gtao_settings.strength - 0.7f) < 0.0001f);
    options.enhanced_graphics = true;
    settings::save();
    settings::load(file);
    CHECK(options.enhanced_graphics && options.gtao);
    CHECK(!options.enhanced_shadows);
    CHECK(options.probe_gi_multiplier == 2.5f);
    options.enhanced_shadows = true;
    settings::save();
    settings::load(file);
    CHECK(options.enhanced_shadows);
}

// Checks that bad probe multipliers and biases keep their defaults, and their ends round-trip.
void test_probe_values_and_their_ends(const std::filesystem::path& file) {
    using namespace openrac;
    auto& options = settings::get();

    std::ofstream(file) << "probe_gi_multiplier = nan\nprobe_gi_multiplier = 6\n"
                           "probe_gi_multiplier = -1\n";
    settings::load(file);
    CHECK(options.probe_gi_multiplier == 1.0f);

    // The multiplier's ends survive a save and a load.
    for (const float multiplier : {0.0f, 5.0f}) {
        options.probe_gi_multiplier = multiplier;
        settings::save();
        settings::load(file);
        CHECK(options.probe_gi_multiplier == multiplier);
    }

    std::ofstream(file) << "probe_normal_bias = nan\nprobe_normal_bias = 3\n"
                           "probe_normal_bias = -1\nprobe_view_bias = inf\n"
                           "probe_view_bias = 3\nprobe_view_bias = -1\n";
    settings::load(file);
    CHECK(options.probe_normal_bias == 0.5f && options.probe_view_bias == 0.5f);

    // The biases' ends survive a save and a load.
    for (const float bias : {0.0f, 2.0f}) {
        options.probe_normal_bias = bias;
        options.probe_view_bias = 2.0f - bias;
        settings::save();
        settings::load(file);
        CHECK(options.probe_normal_bias == bias);
        CHECK(options.probe_view_bias == 2.0f - bias);
    }
}

// Checks that each occlusion quality and the depth hierarchy switch round-trip, and the quality
// words read.
void test_occlusion_quality_round_trips(const std::filesystem::path& file) {
    using namespace openrac;
    auto& options = settings::get();

    // Each occlusion quality survives a save and a load.
    for (auto quality :
         {renderer::GtaoQuality::Quality,
          renderer::GtaoQuality::Low,
          renderer::GtaoQuality::Performance}) {
        options.gtao_settings.quality = quality;
        settings::save();
        settings::load(file);
        CHECK(options.gtao_settings.quality == quality);
    }

    // The depth hierarchy remains independently switchable and survives a save/load cycle.
    for (const bool enabled : {false, true}) {
        options.gtao_settings.hi_z = enabled;
        settings::save();
        settings::load(file);
        CHECK(options.gtao_settings.hi_z == enabled);
    }

    std::ofstream(file) << "gtao_quality = quality\n";
    settings::load(file);
    CHECK(options.gtao_settings.quality == renderer::GtaoQuality::Quality);
    std::ofstream(file) << "gtao_quality = unknown\n";
    settings::load(file);
    CHECK(options.gtao_settings.quality == renderer::GtaoQuality::Performance);
}

// Checks the on-screen pad's size, camera speed and layout keys, and the drawer's steps.
void test_touch_pad_settings(const std::filesystem::path& file) {
    using namespace openrac;
    auto& options = settings::get();

    // The on-screen pad: its size and camera speed within the drawer's lists' ends, and where
    // the player moved its controls, kept as written (touch_pad.cpp reads it).
    CHECK(options.touch_scale == 75 && options.touch_camera == 100 && options.touch_layout.empty());
    std::ofstream(file) << "touch_scale = 49\ntouch_camera = 301\n";
    settings::load(file);
    CHECK(options.touch_scale == 75 && options.touch_camera == 100);
    options.touch_scale = 65;  // between two of the list's: a file may hold it
    options.touch_camera = 300;
    options.touch_layout = "dpad 0.0200 -0.0500, face 0.1000 0.0000";
    settings::save();
    options = settings::Settings{};
    settings::load(file);
    CHECK(options.touch_scale == 65 && options.touch_camera == 300);
    CHECK(options.touch_layout == "dpad 0.0200 -0.0500, face 0.1000 0.0000");
    // The drawer's ← and →: to the next of the list, to the nearer one that way from between
    // two, and no further than the ends.
    CHECK(settings::step_listed(settings::kTouchScales, 75, 1) == 80);
    CHECK(settings::step_listed(settings::kTouchScales, 75, -1) == 70);
    CHECK(settings::step_listed(settings::kTouchScales, 65, 1) == 70);
    CHECK(settings::step_listed(settings::kTouchScales, 65, -1) == 60);
    CHECK(settings::step_listed(settings::kTouchScales, 150, 1) == 150);
    CHECK(settings::step_listed(settings::kTouchScales, 50, -1) == 50);
    CHECK(settings::step_listed(settings::kTouchCameraSpeeds, 300, 1) == 300);
}

// Runs the tests of each setting's keys, in order, on `file`.
void test_each_setting(const std::filesystem::path& file) {
    test_temporal_settings(file);
    test_lily_momentum(file);
    test_hdr_settings(file);
    test_reset_enhanced();
    test_enhanced_presets();
    test_effects_detail_default(file);
    test_reflection_probes_default(file);
    test_agx_preview(file);
    test_motion_blur_tuning(file);
    test_shadow_quality(file);
    test_volumetric_quality(file);
    test_sunlight_settings(file);
    test_enhanced_developer_edits(file);
    test_directional_light_profile_copy();
    test_frame_counter_modes(file);
    test_gpu_breadcrumbs_setting(file);
}

// Runs the tests of the file's own rules and the game's options, in order, on `file`.
void test_the_file_and_its_rules(const std::filesystem::path& file) {
    test_game_options_load_from_the_file(file);
    test_online_preferences(file);
    test_game_options_are_saved_when_they_change(file);
    test_bindings_survive_a_save(file);
    test_first_start_display(file);
    test_low_end_gpu();
    test_first_start_graphics(file);
    test_menu_bar_key(file);
    test_draw_distance(file);
    test_a_default_save_writes_its_keys_in_order(file);
    test_a_default_save_writes_the_default_words(file);
    test_picture_lines_are_the_picture_keys_and_the_distances(file);
    test_the_summary_of_the_defaults(file);
    test_window_and_picture_keys_round_trip(file);
    test_effects_tuning_round_trips(file);
    test_the_other_keys_round_trip(file);
    test_frame_rates_round_trip(file);
    test_lines_are_trimmed_and_comments_skipped(file);
    test_numbers_out_of_range_keep_the_default(file);
    test_pairs_need_their_separator_and_range(file);
    test_listed_counts(file);
    test_frame_rate_words_and_caps(file);
    test_an_old_file_takes_vsync_from_its_frame_rate(file);
    test_old_values_are_migrated(file);
    test_dropped_keys_are_left_out_of_a_save(file);
    test_words_and_names(file);
    test_directional_light_keys_and_ends(file);
    test_the_output_gain(file);
    test_the_header_helpers();
    test_low_end_gpu_ends();
}

}  // namespace

int main() {
    using namespace openrac;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();

    const auto folder =
        std::filesystem::temp_directory_path() / ("openrac-settings-" + std::to_string(stamp));

    // A folder that cannot be made leaves nothing to test in.
    if (!std::filesystem::create_directory(folder)) {
        return 1;
    }

    const auto file = folder / "settings.ini";

    test_the_lighting_debug_defaults(file);
    test_each_setting(file);
    test_the_file_and_its_rules(file);
    test_texture_filter_and_anisotropy(file);
    test_enhanced_defaults_and_old_files(file);
    test_probe_settings_round_trip(file);
    test_probe_values_and_their_ends(file);
    test_occlusion_quality_round_trips(file);
    test_touch_pad_settings(file);
    test_the_older_cutscene_key(folder);
    // Only this test's file and newly created empty folder are removed.
    std::filesystem::remove(file);
    std::filesystem::remove(folder);

    return test::result();
}
