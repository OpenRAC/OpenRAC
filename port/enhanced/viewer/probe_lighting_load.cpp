// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Resolve, read and verify lighting bakes before handing them to the render thread.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <functional>
#include <stdexcept>
#include <string_view>

#include "common/env.h"
#include "common/json.h"
#include "common/log.h"
#include "enhanced/tools/baker/sources/probe_fingerprint.h"
#include "enhanced/viewer/probe_lighting.h"
#include "renderer/gl/gl.h"

#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::lighting {
namespace {
// Returns the value `var` was set to, or the empty string when it is unset: the probe GI's reads
// take the two alike.
std::string environment(env::Var var) {
    return std::string(env::value(var).value_or(std::string_view{}));
}

unsigned rays_from_environment() {
    const auto value = environment(env::Var::ProbeRays);

    // Without OPENRAC_PROBE_RAYS the bake uses 1024 rays per probe.
    if (value.empty()) {
        return 1024;
    }

    const std::string_view text(value);
    unsigned result = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);

    // The value must be a whole number of at least 16.
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || result < 16) {
        throw std::runtime_error("invalid OPENRAC_PROBE_RAYS");
    }

    return result;
}
}  // namespace

void ProbeLighting::update() {
    // Background reads publish their atlas and hash on the render thread.
    poll_load();
}

namespace {
std::filesystem::path& probe_root_storage() {
    static std::filesystem::path root;

    return root;
}

bool& probe_background_load() {
    static bool background = false;

    return background;
}

// The level's bake under the probe root: <root>/level_NN/sparse.orpg, NN its folder's name.
std::string level_bake(const scene::LevelData& level, const std::filesystem::path& root) {
    // Without a bake folder there is no bake.
    if (root.empty()) {
        return {};
    }

    auto name = level.dir.filename();

    // A level folder that ends in a slash takes its parent's name.
    if (name.empty()) {
        name = level.dir.parent_path().filename();
    }

    // A level with no folder name falls back to its number.
    if (name.empty() && level.level >= 0) {
        name = std::format("level_{:02}", level.level);
    }

    auto cache = root;

    // A level with overrides reads the bake of its variant.
    if (!level.overrides.empty()) {
        // A bad variant key falls back to the base bake.
        try {
            cache /=
                std::filesystem::path("variants") / lighting::probe_variant_key(level.overrides);
        } catch (const std::exception& why) {
            log::warn("cannot identify lighting variant for {}: {}", name.string(), why.what());
            return {};
        }
    }

    const auto sparse = cache / name / "sparse.orpg";
    std::error_code error;

    // Without a bake the level keeps its original lighting.
    if (name.empty() || !std::filesystem::is_regular_file(sparse, error)) {
        log::info("probe GI: no bake for {} yet; original lighting", name.string());
        return {};
    }

    return sparse.string();
}
}  // namespace

void set_probe_root(std::filesystem::path root) {
    probe_root_storage() = std::move(root);
}

const std::filesystem::path& probe_root() {
    return probe_root_storage();
}

void set_probe_background_load(bool background) {
    probe_background_load() = background;
}

namespace {
// The parts of `level` that its probe scene fingerprint reads (export_probe_scene's, through
// probe_activation_hash): its folders, number, light sets, images count, sky, materials and the
// mobys that place proxy emitters. A copy, so that the reading thread never shares the level the
// game keeps using. Resolved material bindings are immutable and shared with the reader.
std::shared_ptr<const scene::LevelData> fingerprint_inputs(const scene::LevelData& level) {
    auto inputs = std::make_shared<scene::LevelData>();

    inputs->dir = level.dir;
    inputs->overrides = level.overrides;
    inputs->game = level.game;
    inputs->level = level.level;
    inputs->light_sets = level.light_sets;
    inputs->missing_images = level.missing_images;
    inputs->sky_panorama = level.sky_panorama;
    inputs->materials = level.materials;
    inputs->material_bindings = level.material_bindings;
    inputs->moby_classes = level.moby_classes;
    const auto mobys = static_cast<std::size_t>(scene::Layer::Mobys);

    inputs->instances[mobys] = level.instances[mobys];

    return inputs;
}

// Applies the OPENRAC_PROBE_RAYS, OPENRAC_PROBE_SKY and OPENRAC_PROBE_SKY_INTENSITY overrides to
// the activation `expected` a bake must match, and to `profile`. Throws on an invalid value.
void apply_probe_overrides(
    lighting::ProbeActivation& expected, lighting::LevelBakeProfile& profile
) {
    // OPENRAC_PROBE_RAYS asks for a fixed ray count, without adaptive rays.
    if (!environment(env::Var::ProbeRays).empty()) {
        expected.bake.rays_per_probe = rays_from_environment();
        expected.bake.adaptive_rays = false;
        profile.explicit_ray_policy = true;
    }

    const auto sky = environment(env::Var::ProbeSky);

    // OPENRAC_PROBE_SKY chooses the level's sky or a uniform one.
    if (!sky.empty()) {
        // Only the two named skies are valid.
        if (sky != "level" && sky != "uniform") {
            throw std::runtime_error("invalid OPENRAC_PROBE_SKY");
        }

        expected.bake.use_level_sky = sky == "level";
    }

    const auto intensity = environment(env::Var::ProbeSkyIntensity);

    // OPENRAC_PROBE_SKY_INTENSITY scales the sky.
    if (!intensity.empty()) {
        std::size_t consumed = 0;

        expected.bake.sky_intensity = std::stof(intensity, &consumed);

        // The value must be a whole, finite, non-negative number.
        if (consumed != intensity.size() || !std::isfinite(expected.bake.sky_intensity)
            || expected.bake.sky_intensity < 0) {
            throw std::runtime_error("invalid OPENRAC_PROBE_SKY_INTENSITY");
        }
    }
}

// Calls `add_region` with each file the region manifest at `manifest_path` lists; a manifest
// that does not parse, and an entry that is not a path, are skipped with a warning.
void visit_manifest(
    const std::string& manifest_path,
    const std::function<void(const std::filesystem::path&)>& add_region
) {
    json::Value manifest;
    std::string why;

    // A manifest that does not parse leaves the regions off.
    if (!json::parse_file(manifest_path, manifest, why) || !manifest["regions"].is_array()) {
        log::warn(
            "probe region manifest inactive: {}", why.empty() ? "regions must be an array" : why
        );
    } else {
        // Load each listed region.
        for (const auto& entry : manifest["regions"].items()) {
            // Each entry must be a path.
            if (!entry.is_string() || entry.string().empty()) {
                log::warn("probe region manifest entry must be an asset path");
                continue;
            }

            add_region(std::filesystem::path(manifest_path).parent_path() / entry.string());
        }
    }
}

// Calls `add_region` with each dense region file: OPENRAC_PROBE_DENSE's first, then each one the
// region manifest lists (OPENRAC_PROBE_REGIONS's, or the sidecar beside the bake at `path`).
void visit_region_files(
    const std::string& path, const std::function<void(const std::filesystem::path&)>& add_region
) {
    const auto dense_path = environment(env::Var::ProbeDense);

    // OPENRAC_PROBE_DENSE adds one dense region; 0 turns it off.
    if (!dense_path.empty() && dense_path != "0") {
        add_region(dense_path);
    }

    auto manifest_path = environment(env::Var::ProbeRegions);

    // Without OPENRAC_PROBE_REGIONS, a sidecar manifest beside the bake is used.
    if (manifest_path.empty()) {
        const auto sidecar = path + ".regions.json";

        // The sidecar is optional.
        if (std::filesystem::is_regular_file(sidecar)) {
            manifest_path = sidecar;
        }
    }

    // A manifest lists dense region files; 0 turns it off.
    if (!manifest_path.empty() && manifest_path != "0") {
        visit_manifest(manifest_path, add_region);
    }
}

// Reads the dense region at `file` into `read` with `loader`, and records its payload in
// `loaded` when there is one; a region that does not load is left out with a warning. Nothing
// once `cancelled` is set.
void add_region_file(
    const std::filesystem::path& file,
    ProbeBakeRead& read,
    lighting::ProbeAssetLoader& loader,
    lighting::EnvironmentGiPayloads* loaded,
    const std::atomic<bool>& cancelled
) {
    // A cancelled read stops adding regions.
    if (cancelled.load(std::memory_order_relaxed)) {
        return;
    }

    // A region that fails to load is skipped with a warning.
    try {
        auto region = loader.load(file);

        lighting::validate_probe_pair(read.volume, region);
        read.regions.push_back(std::move(region));

        // Record the region's payload for the environment hash.
        if (loaded != nullptr) {
            loaded->emplace(
                std::filesystem::absolute(file).lexically_normal(), read.regions.back().gpu_bytes
            );
        }
    } catch (const std::exception& why) {
        log::warn("local probe region {} inactive: {}", file.string(), why.what());
    }
}

// Validate the optional lookup before attaching it to the regular bake.
void read_brick_lookup(
    const std::filesystem::path& directory, const ProbeAssetLoader& loader, ProbeBakeRead& read
) {
    const auto configured = environment(env::Var::ProbeBricks);
    if (configured == "0") {
        return;
    }

    try {
        const bool automatic = configured.empty();
        std::filesystem::path path(configured);
        if (automatic || configured == "1") {
            path = directory / lighting::kStandaloneProbeBricks;
            if (!std::filesystem::is_regular_file(path)) {
                path = directory / lighting::kProbeBrickSidecar;
            }
        }
        if (automatic && !std::filesystem::is_regular_file(path)) {
            return;
        }
        auto [lookup, payload] = read_probe_brick_asset(path);
        std::optional<ProbeVolume> captures;
        if (lookup.free_placement()) {
            auto legacy_path = path;
            legacy_path.replace_extension(".orpg");
            captures = payload.empty() ? loader.load(legacy_path) : loader.load(std::move(payload));
        } else if (!payload.empty()) {
            throw std::runtime_error("unexpected captures in imported brick lookup");
        }

        const bool standalone = prepare_probe_brick_lookup(
            lookup, read.volume, read.regions, captures ? &*captures : nullptr
        );
        if (standalone) {
            read.free_captures = std::move(captures);
        } else if (captures) {
            // A mixed lookup still needs the original regions and the captures together.
            read.regions.push_back(std::move(*captures));
        }
        read.bricks = std::move(lookup);
    } catch (const std::exception& why) {
        log::warn("probe brick lookup inactive: {}", why.what());
    }
}

// Older authoring bakes still work through the brick sampler until they are rebaked.
void import_legacy_lookup(ProbeBakeRead& read) {
    if (!read.bricks.words.empty() || read.regions.empty()
        || environment(env::Var::ProbeBricks) == "0") {
        return;
    }
    try {
        auto lookup = import_legacy_brick_lookup(read.volume, read.regions);
        if (lookup.words.empty()) {
            return;
        }
        prepare_probe_brick_lookup(lookup, read.volume, read.regions, nullptr);
        read.bricks = std::move(lookup);
        log::info("imported existing GI probes into the brick lookup; rebake for free placement");
    } catch (const std::exception& why) {
        log::warn("legacy GI lookup unavailable: {}; rebake the level", why.what());
    }
}

// Reads and verifies the bake at `path` for `level` (the profile, the scene and settings
// fingerprints, the sparse grid and its dense regions): everything of a load but the uploads, which
// need the rendering thread. Throws on a bake that does not match; a region that does not is left
// out with a warning, as before. Stops between regions once `cancelled` is set.
ProbeBakeRead read_bake(
    const scene::LevelData& level, const std::string& path, const std::atomic<bool>& cancelled
) {
    const auto start = std::chrono::steady_clock::now();
    ProbeBakeRead read;

    read.path = path;
    auto& expected = read.expected;
    auto profile = lighting::load_level_bake_profile(level.dir, level.overrides);

    expected = profile.activation;
    read.look_regions = std::move(profile.look_regions);
    read.directional_light_gains = profile.directional_light_gains;
    apply_probe_overrides(expected, profile);
    lighting::ProbeAssetLoader loader(level, expected);

    read.volume = loader.load_with_previous_defaults(path, profile);
    const auto directory = std::filesystem::path(path).parent_path();
    std::error_code environment_error;

    const bool has_environment =
        std::filesystem::is_regular_file(directory / "environment.orpe", environment_error);
    lighting::EnvironmentGiPayloads loaded;

    // The environment hash covers the GPU payloads read here.
    if (has_environment) {
        loaded.emplace(std::filesystem::absolute(path).lexically_normal(), read.volume.gpu_bytes);
    }

    const auto add_region = [&](const std::filesystem::path& file) {
        add_region_file(file, read, loader, has_environment ? &loaded : nullptr, cancelled);
    };
    visit_region_files(path, add_region);
    if (!cancelled.load(std::memory_order_relaxed)) {
        read_brick_lookup(directory, loader, read);
        import_legacy_lookup(read);
    }

    // Reflections are checked against the GI they were lit with.
    if (has_environment && !cancelled.load(std::memory_order_relaxed)) {
        // A failed hash leaves reflections off.
        try {
            read.environment_gi_hash = lighting::environment_gi_hash(directory, loaded);
        } catch (const std::exception& why) {
            log::warn("environment GI hash unavailable: {}", why.what());
        }
    }

    read.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    return read;
}
}  // namespace

void ProbeLighting::load(const scene::LevelData& level) {
    cancel_load();
    m_load_error.clear();

    // Probe lighting needs enhanced rendering.
    if (!gl::enhanced_rendering_available()) {
        return;
    }

    auto path = environment(env::Var::ProbeGi);

    // OPENRAC_PROBE_GI=0 turns probe lighting off.
    if (path == "0") {
        return;
    }

    const bool background = probe_background_load();
    const auto& root = probe_root();

    const bool locate_in_background =
        path.empty() && background && !level.overrides.empty() && !root.empty();

    // Without a background read, the bake is found now.
    if (path.empty() && !locate_in_background) {
        path = level_bake(level, root);

        // Without a bake there is nothing to load.
        if (path.empty()) {
            return;
        }
    }

    m_pending_level = level.level;

    // A foreground read loads the bake before the level starts.
    if (!background) {
        read_now(level, path);
        return;
    }

    read_in_background(level, path, root);
}

void ProbeLighting::read_now(const scene::LevelData& level, const std::string& path) {
    // A bad bake is reported and the level keeps its original lighting.
    try {
        const std::atomic<bool> never{false};

        finish_load(read_bake(level, path, never));
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
    } catch (const std::exception& why) {
        fail_load(why.what());
    }
}

void ProbeLighting::read_in_background(
    const scene::LevelData& level, const std::string& path, const std::filesystem::path& root
) {
    // The bake is read and verified on another thread while the level is drawn with its original
    // lighting: reading it here held the level's first picture back (seconds with large levels).
    // update_lighting, on the rendering thread, uploads it once it is ready.
    m_cancel_read = std::make_shared<std::atomic<bool>>(false);
    m_pending_read = std::async(
        std::launch::async,
        [inputs = fingerprint_inputs(level), path, root, cancelled = m_cancel_read] {
            // The background read reports errors in its result.
            try {
                const auto selected = path.empty() ? level_bake(*inputs, root) : path;
                return selected.empty() ? ProbeBakeRead{}
                                        : read_bake(*inputs, selected, *cancelled);
            } catch (const std::exception& why) {
                ProbeBakeRead failed;
                failed.error = why.what();
                return failed;
            }
        }
    );
    log::info(
        "probe GI: reading level {}'s bake; original lighting until it is ready", level.level
    );
}

void ProbeLighting::poll_load() {
    // Wait until the background read has finished.
    if (!m_pending_read.valid()
        || m_pending_read.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }

    auto read = m_pending_read.get();

    m_cancel_read.reset();

    // A failed read keeps the original lighting.
    if (!read.error.empty()) {
        fail_load(read.error);
        return;
    }

    // No bake was found.
    if (read.path.empty()) {
        return;
    }

    // A failed upload keeps the original lighting.
    try {
        finish_load(std::move(read));
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
    } catch (const std::exception& why) {
        fail_load(why.what());
    }
}

void ProbeLighting::cancel_load() {
    // Ask a running background read to stop.
    if (m_cancel_read) {
        m_cancel_read->store(true, std::memory_order_relaxed);
    }

    // The read owns its inputs, so wait for it to finish before discarding the result.
    if (m_pending_read.valid()) {
        m_pending_read.wait();
        m_pending_read = {};
    }

    m_cancel_read.reset();
}

void ProbeLighting::fail_load(std::string why) {
    release();
    m_load_error = std::move(why);
    log::warn("probe GI inactive for level {}: {}", m_pending_level, m_load_error);
}

void ProbeLighting::finish_load(ProbeBakeRead read) {
    const auto start = std::chrono::steady_clock::now();
    const auto& expected = read.expected;
    const auto& volume = read.volume;
    const auto& path = read.path;

    upload_read(read);
    if (!m_brick_buffer) {
        log::info("probe GI: using level-wide fallback");
    }
    m_sunlight_scale = expected.bake.sunlight_scale;
    m_directional_light_gains = read.directional_light_gains;
    load_overlays(path);
    m_sunlight_direction = expected.bake.sunlight_direction;

    // Report overrides after verification so a stale bake cannot claim the new direction.
    if (m_sunlight_direction) {
        const auto& direction = *m_sunlight_direction;

        log::info(
            "enhanced sunlight travel direction: {} {} {}", direction[0], direction[1], direction[2]
        );
    }

    read_look_regions(read.look_regions);
    m_terrain_vertex_albedo =
        expected.bake.terrain_vertex_albedo ? expected.bake.terrain_vertex_albedo_strength : 0;
    log::info(
        "enhanced sunlight RGB scale: {} {} {}",
        m_sunlight_scale[0],
        m_sunlight_scale[1],
        m_sunlight_scale[2]
    );
    apply_view_settings();

    log::info(
        "probe GI: {} probes for {} level {}, scene/settings verified; view {}",
        volume.probes.size(),
        m_grid.game_version,
        m_grid.level,
        view_mode()
    );
    log::info(
        "probe GI: read in {:.0f} ms, uploaded in {:.0f} ms",
        read.seconds * 1000.0,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()
    );
    log::info(
        "probe GI: original ambient replaced on terrain and lit mobys; GTAO follows the "
        "user setting"
    );
}

void ProbeLighting::load_overlays(const std::string& path) {
    // Optional markers are loaded only after the corresponding probe bake passed validation.
    const auto medial =
        m_medial_axis.load(std::filesystem::path(path).parent_path() / "medial-axis.json");

    // The medial axis overlay is optional.
    if (!medial) {
        log::warn("medial axis overlay unavailable: {}", medial.error().message);
    }

    const auto markers = m_area_lights.load(
        std::filesystem::path(path).parent_path() / "interior-lights-report.json"
    );

    // The area light overlay is optional.
    if (!markers) {
        log::warn("ceiling area light overlay unavailable: {}", markers.error().message);
    } else if (*markers != 0) {
        log::info("ceiling area light overlay: {} baked sources loaded", *markers);
    }
}

void ProbeLighting::read_look_regions(const std::vector<ProbeLookRegion>& regions) {
    m_look_uniforms.clear();
    m_look_uniforms.reserve(regions.size() * 8);

    // Each look region is eight floats in the uniform array.
    for (const auto& region : regions) {
        m_look_uniforms.insert(
            m_look_uniforms.end(),
            {region.minimum[0],
             region.minimum[1],
             region.minimum[2],
             region.feather,
             region.maximum[0],
             region.maximum[1],
             region.maximum[2],
             region.diffuse_gain}
        );
    }
}

}  // namespace openrac::lighting
