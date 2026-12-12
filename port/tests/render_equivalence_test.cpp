// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// --opt registry-name limits the registry comparisons to one optimisation.
// --shard index count balances registry entries by measured cost; all scenarios stay in each shard.
//
// Compares scene-owned render optimisations against verified defaults in seven scenarios,
// enhanced on/off. A CTest fixture checks fresh-scene determinism, synchronous/batched captures
// and poisoned discards once, then shares checked ephemeral snapshots with both registry shards.
// Scrolling shadows share only compatibility snapshots and keep independent enhanced oracles.
// Feature-owned optimisations are checked by required output/counter fixtures named in
// render_equivalence_policy.h. No retail data or persistent reference images are used.
// Comparisons are exact unless an optimisation's registry entry explicitly permits a tolerance.

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/vkgl.h"
#include "tests/check.h"
#include "tests/render_baseline_file.h"
#include "tests/render_equivalence_costs.h"
#include "tests/render_equivalence_inputs.h"
#include "tests/render_equivalence_policy.h"
#include "tests/render_fixture.h"
#include "tests/render_frame_batch.h"
#include "tests/render_test_shards.h"
#include "tests/render_test_timing.h"
#include "tests/renderer_gl_context.h"

namespace {

namespace render = openrac::test::render;
namespace render_opt = openrac::renderer::render_opt;

// The picture's size and the frames each scenario draws.
constexpr int kWidth = 80;
constexpr int kHeight = 45;
constexpr std::uint64_t kFrames = 8;

// The frames of one run, each the picture's RGBA bytes.
using Frames = std::vector<std::vector<std::uint8_t>>;

using openrac::test::FixtureInputs;

// Owns no resources; an optional renderer is borrowed for one fixed shader configuration.
struct RunSetup {
    const openrac::scene::LevelData& level;     // Fixture data owned by the test driver.
    const render::SceneSize& size;              // Parameters for deterministic moby movement.
    bool enhanced;                              // Mode used to build shaders and draw frames.
    render::SceneRenderer* reusable = nullptr;  // Borrowed only within one fixed option state.
    bool batched = false;  // Snapshot ordinary frames without a host wait per frame.
    openrac::test::RenderFrameBatch* snapshots = nullptr;  // Storage reused after readback.
    const FixtureInputs* inputs = nullptr;  // Immutable CPU inputs owned by the selection.
};

// Keep multiple textured, cutout and blended meshes and skinned classes in the pixel matrix.
// The benchmark smoke test covers the larger instance and upload workload.
render::SceneSize test_size() {
    render::SceneSize size;

    size.static_instances = 120;
    size.triangles = 30'000;
    size.materials = 30;
    size.textures = 60;
    size.mobys = 18;

    return size;
}

// Returns the scene a run draws with: the one `setup` lends, or `fresh` opened for it. Null when a
// fresh scene cannot open; `error` says why.
render::SceneRenderer* scene_for(
    const RunSetup& setup, std::optional<render::SceneRenderer>& fresh, std::string& error
) {
    // Registry runs can share setup across their scenarios.
    if (setup.reusable) {
        return setup.reusable;
    }

    // Baselines use fresh scenes.
    render::SceneRenderer& scene = fresh.emplace();

    // A scene that cannot open leaves its reason in `error` and gives no frames.
    if (!scene.open(setup.level, {kWidth, kHeight, 1, setup.enhanced}, error)) {
        return nullptr;
    }

    return &scene;
}

// Returns picture `index` of `scenario` along `walk`: its camera and mobys, made from the scene's
// size.
openrac::test::FixtureFrame made_frame(
    const RunSetup& setup,
    const render::Scenario& scenario,
    const render::Walk& walk,
    std::uint64_t index
) {
    const auto aspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);
    const double ticks = static_cast<double>(kFrames) / static_cast<double>(scenario.between + 1);
    const render::Picture shown = render::picture(index, scenario.between);
    const double tick = static_cast<double>(shown.tick - 1) + shown.alpha;
    openrac::test::FixtureFrame frame;

    frame.mobys = render::mobys_at(setup.level, setup.size, shown);

    // A churn scenario: mobys enter and leave at each tick (render_fixture.h, churned).
    if (scenario.churn) {
        frame.mobys = render::churned(std::move(frame.mobys), shown.tick);
    }

    frame.camera = render::camera_at(walk, scenario.camera, tick, ticks, aspect);

    return frame;
}

// Draws picture `index` of a run into `scene`, first from another view at frame 4, with the
// shadows at `quality`; an `enhanced` run reads the depth back after frame 3's depth pass.
void draw_picture(
    render::SceneRenderer& scene,
    const openrac::test::FixtureFrame& frame,
    std::uint64_t index,
    openrac::renderer::ShadowQuality quality,
    bool enhanced
) {
    // Another view in the same recording must not lend its visibility to this camera.
    if (index == 4) {
        auto other = frame.camera;

        other.position[0] += 4000.0f;  // Outside the fixture's populated area.
        other.view = openrac::renderer::look_along(other.position, {0, 0, -1}, {0, 1, 0});
        scene.draw(other, frame.mobys, index, quality);
    }

    scene.draw(frame.camera, frame.mobys, index, quality, enhanced && index == 3);
}

// Returns the value of the first gauge called `name` in `measured`; none when it has no such gauge.
std::optional<double> gauge_of(const openrac::stats::Frame& measured, std::string_view name) {
    const auto found =
        std::find_if(measured.gauges.begin(), measured.gauges.end(), [name](const auto& gauge) {
            return gauge.first == name;
        });

    return found != measured.gauges.end() ? std::optional<double>(found->second) : std::nullopt;
}

// Checks one gauge of a frame: a shadow size gauge is its full size divided by `quality`'s
// divisor; any other gauge passes.
void check_shadow_size(
    std::string_view name, double value, openrac::renderer::ShadowQuality quality
) {
    const int divisor = openrac::renderer::shadow_resolution_divisor(quality);
    const int atlas_size = 3072 / divisor;  // The atlas's full size, 3072.
    const int near_size = 2048 / divisor;   // The near sun cascade's full size, 2048.

    // The atlas, the near sun cascade and the hero's shadow each have a full size.
    if (name == "shadow atlas size") {
        CHECK(value == atlas_size);
    } else if (name == "sun shadow near size") {
        CHECK(value == near_size);
    } else if (name == "hero shadow size") {
        CHECK(value == openrac::renderer::hero_shadow_resolution(quality));
    }
}

// Checks that each shadow size gauge of `measured` is the full size divided by `quality`'s
// divisor.
void check_shadow_sizes(
    const openrac::stats::Frame& measured, openrac::renderer::ShadowQuality quality
) {
    // Each gauge of the frame, in the order given.
    for (const auto& gauge : measured.gauges) {
        check_shadow_size(gauge.first, gauge.second, quality);
    }
}

// Closes frame `index`'s stats record and checks its shadow gauges: the sizes for `quality`, and
// the scroll active wherever the shared atlas is.
void check_shadow_gauges(openrac::renderer::ShadowQuality quality, std::uint64_t index) {
    openrac::stats::begin_frame(openrac::stats::FrameKind::Tick, index);
    const auto* measured = openrac::stats::history(0);

    CHECK(measured != nullptr);

    // The gauges are read only when the frame has a stats record.
    if (!measured) {
        return;
    }

    const auto active = gauge_of(*measured, "shadow scroll active");
    const auto atlas = gauge_of(*measured, "shadow atlas");

    CHECK(atlas.has_value());
    check_shadow_sizes(*measured, quality);

    // The separate-target/CPU fallback deliberately bypasses the experiment.
    if (atlas && *atlas == 1) {
        CHECK(active && *active == 1);
        const auto cascades = gauge_of(*measured, "shadow scroll active cascades");

        CHECK(cascades && *cascades == 4);
    } else {
        CHECK(!active || *active == 0);
    }
}

// Whether a run of `setup` checks the scrolling shadows: enhanced, with them switched on.
bool checks_scroll(const RunSetup& setup) {
    return setup.enhanced && openrac::env::flag(openrac::env::Var::ScrollingShadows);
}

// Returns the shadow quality picture `index` is drawn at. The scrolling fixture checks full-size
// maps and both resize directions.
openrac::renderer::ShadowQuality shadow_quality_of(bool check_scroll, std::uint64_t index) {
    using openrac::renderer::ShadowQuality;

    return check_scroll && (index == 0 || index == kFrames - 1) ? ShadowQuality::High
                                                                : ShadowQuality::Medium;
}

// Returns picture `index` of `scenario`: the prepared one, or one made into `generated`.
const openrac::test::FixtureFrame& frame_at(
    const RunSetup& setup,
    const render::Scenario& scenario,
    const render::Walk& walk,
    std::uint64_t index,
    openrac::test::FixtureFrame& generated
) {
    // Prepared inputs hold every picture of every scenario.
    if (setup.inputs) {
        const auto scenario_index = static_cast<std::size_t>(
            render::find_scenario(scenario.name) - render::kScenarios.data()
        );

        return (*setup.inputs)[scenario_index][index];
    }

    // Without prepared inputs the camera and mobys are made from the scene's size.
    generated = made_frame(setup, scenario, walk, index);

    return generated;
}

// Keeps picture `index` of a run: captured into `batch` on the GPU for a batched run, read back
// into `frames` at once for a plain one. Then shows it.
void keep_picture(
    const RunSetup& setup,
    render::SceneRenderer& scene,
    openrac::test::RenderFrameBatch& batch,
    Frames& frames,
    std::uint64_t index
) {
    // A batched run captures on the GPU; a plain run reads each frame back at once.
    if (setup.batched) {
        CHECK(batch.capture(scene.framebuffer(), static_cast<int>(index)));
    } else {
        frames.push_back(scene.read_rgba());
    }

    openrac::vkgl::present();
}

// Draws a scenario and returns synchronous or batched frames; empty if scene setup fails.
Frames draw_run(const RunSetup& setup, const render::Scenario& scenario, std::string& error) {
    std::optional<render::SceneRenderer> fresh;

    render::SceneRenderer* const scene = scene_for(setup, fresh, error);
    openrac::test::RenderFrameBatch local_batch;
    auto& batch = setup.snapshots ? *setup.snapshots : local_batch;

    // A scene that did not open gives no frames, and a batched run needs room for every frame
    // before the first is drawn.
    if (!scene
        || (setup.batched && !batch.create(kWidth, kHeight, static_cast<int>(kFrames), error))) {
        return {};
    }

    const render::Walk walk = render::walk_over(setup.level);
    const bool check_scroll = checks_scroll(setup);
    Frames frames;

    // The scrolling-shadow check reads the frame's gauges, so stats are kept for the run.
    if (check_scroll) {
        openrac::stats::set_enabled(openrac::stats::Client::Dump, true);
    }

    // Each picture of the run, drawn, shown and read back.
    for (std::uint64_t index = 0; index < kFrames; ++index) {
        // Halfway, a level change.
        if (scenario.reupload && index == kFrames / 2 && !scene->reupload(setup.level, error)) {
            return {};
        }

        openrac::test::FixtureFrame generated;
        const auto& frame = frame_at(setup, scenario, walk, index, generated);
        const auto shadow_quality = shadow_quality_of(check_scroll, index);

        // Each frame starts its own stats record for the gauges read after it.
        if (check_scroll) {
            openrac::stats::begin_frame(openrac::stats::FrameKind::Tick, index);
        }

        draw_picture(*scene, frame, index, shadow_quality, setup.enhanced);
        keep_picture(setup, *scene, batch, frames, index);

        // The shadow gauges of the frame shown must match the quality asked for.
        if (check_scroll) {
            check_shadow_gauges(shadow_quality, index);
        }
    }

    // The stats are turned off again once the run is over.
    if (check_scroll) {
        openrac::stats::set_enabled(openrac::stats::Client::Dump, false);
    }

    return setup.batched ? batch.read() : frames;
}

// What two runs' frames differ by: the share of differing pixels in the worst frame, and the
// largest difference of one channel anywhere.
struct Difference {
    double worst_fraction = 0.0;  // Of one frame's pixels, the most that differ.
    int worst_channel = 0;        // The largest difference of a channel, 0 to 255.
    bool same_shape = true;       // False when the runs drew different counts or sizes of frames.
};

// Returns how `a` and `b` differ.
Difference compare(const Frames& a, const Frames& b) {
    Difference difference;

    difference.same_shape = a.size() == b.size();

    // Frame by frame, as far as both go.
    for (std::size_t frame = 0; frame < std::min(a.size(), b.size()); ++frame) {
        const auto& left = a[frame];
        const auto& right = b[frame];

        // A frame of another size cannot be compared pixel by pixel.
        if (left.size() != right.size()) {
            difference.same_shape = false;
            continue;
        }

        // Most frames are identical. Vector equality uses the library's bulk
        // byte comparison; only mismatches need per-pixel tolerance diagnostics.
        if (left == right) {
            continue;
        }

        std::size_t differing = 0;

        // Pixel by pixel, four channels each.
        for (std::size_t at = 0; at + 4 <= left.size(); at += 4) {
            int worst = 0;

            // The channels of the pixel.
            for (std::size_t c = 0; c < 4; ++c) {
                worst = std::max(worst, std::abs(int{left[at + c]} - int{right[at + c]}));
            }

            differing += worst != 0 ? 1 : 0;
            difference.worst_channel = std::max(difference.worst_channel, worst);
        }

        const double pixels = static_cast<double>(std::max<std::size_t>(left.size() / 4, 1));

        difference.worst_fraction =
            std::max(difference.worst_fraction, static_cast<double>(differing) / pixels);
    }

    return difference;
}

// Returns whether `difference` is within `tolerance`.
bool within(const Difference& difference, const render_opt::Tolerance& tolerance) {
    return difference.same_shape && difference.worst_fraction <= tolerance.max_differing_fraction
           && difference.worst_channel <= tolerance.max_channel_delta;
}

// Returns the share of `frame`'s pixels whose colour is not the clear colour's (render_fixture.h's
// SceneRenderer::draw clears to 0.3, 0.4, 0.6), by more than a step of rounding.
double drawn_share(const std::vector<std::uint8_t>& frame) {
    constexpr std::array<int, 3> kClear = {77, 102, 153};  // 0.3, 0.4 and 0.6 of 255, rounded
    constexpr int kRounding = 2;
    std::size_t drawn = 0;

    // Pixel by pixel.
    for (std::size_t at = 0; at + 4 <= frame.size(); at += 4) {
        bool cleared = true;

        // Its three colour channels against the clear colour's.
        for (std::size_t c = 0; c < 3; ++c) {
            cleared = cleared && std::abs(int{frame[at + c]} - kClear[c]) <= kRounding;
        }

        drawn += cleared ? 0 : 1;
    }

    return static_cast<double>(drawn)
           / static_cast<double>(std::max<std::size_t>(frame.size() / 4, 1));
}

// Tests that the walk's first frame shows the scene: a frame of nothing but the clear colour would
// be the same with any entry on or off, and prove nothing.
void test_the_scene_is_drawn(
    const openrac::scene::LevelData& level, const render::SceneSize& size
) {
    constexpr double kLeast = 0.05;  // of the pixels: the ground alone covers more
    std::string error;
    const auto before = openrac::vkgl::submission_counters();
    const Frames frames = draw_run({level, size, false}, render::kScenarios[0], error);
    const auto after = openrac::vkgl::submission_counters();

    CHECK(!frames.empty());
    const double share = frames.empty() ? 0.0 : drawn_share(frames.front());

    std::printf("walk: %.3f of the first frame's pixels drawn over the clear colour\n", share);
    CHECK(share > kLeast);
    CHECK(after.texture_upload_bytes > before.texture_upload_bytes);

    // The GPU-driven path must have sent its payload too, where it is on.
    if (openrac::vkgl::gpu_driven_active()) {
        CHECK(after.gpu_payload_bytes > before.gpu_payload_bytes);
    }
}

// Tests that `scenario` draws the same frames twice; reports the noise floor when it does not.
// Returns false when it does not, since no comparison can rest on it then.
bool test_the_driver_draws_alike_twice(
    const RunSetup& setup, const render::Scenario& scenario, Frames& baseline, bool fresh_programs
) {
    std::string error;

    // The first scenario in each mode creates fresh native objects. Later scenarios
    // keep independent scenes while borrowing only matching immutable programs.
    openrac::vkgl::test_reuse_programs(true, !fresh_programs);
    const auto before = openrac::vkgl::submission_counters().test_program_reuses;
    Frames first = draw_run(setup, scenario, error);

    // A run asked to make its programs fresh borrows none.
    if (fresh_programs) {
        CHECK(openrac::vkgl::submission_counters().test_program_reuses == before);
    }

    openrac::vkgl::test_reuse_programs(true);
    auto batched = setup;

    batched.batched = true;
    const Frames second = draw_run(batched, scenario, error);

    CHECK(!first.empty());
    const Difference noise = compare(first, second);
    const bool alike = !first.empty() && within(noise, render_opt::Tolerance{});

    std::printf(
        "%s%s: drawn twice, %s (worst frame %.6f of its pixels, channel by %d)%s%s\n",
        std::string(scenario.name).c_str(),
        setup.enhanced ? " (enhanced)" : "",
        alike ? "identical" : "NOT identical",
        noise.worst_fraction,
        noise.worst_channel,
        error.empty() ? "" : ": ",
        error.c_str()
    );
    CHECK(alike);
    baseline = std::move(first);

    return alike;
}

// Checks that every shader since `before` came from the package: hits, and no miss or compile.
void check_packaged_shaders_only(const openrac::vkgl::SubmissionCounters& before) {
    const auto after = openrac::vkgl::submission_counters();

    CHECK(after.shader_package_hits > before.shader_package_hits);
    CHECK(after.shader_package_misses == before.shader_package_misses);
    CHECK(after.shader_compiles == before.shader_compiles);
}

// Reuses identical initialisation across scenarios, comparing each against fresh-scene defaults.
void test_an_entry_changes_no_frame(
    const RunSetup& setup,
    const std::array<Frames, render::kScenarios.size()>& baselines,
    const render_opt::Entry& entry
) {
    openrac::test::RenderTestTiming timing(entry.name);
    std::string error;
    const bool baseline_on = render_opt::enabled(entry.opt);

    render_opt::set(entry.opt, !baseline_on);
    const auto before = openrac::vkgl::submission_counters();
    render::SceneRenderer scene;
    const bool opened = scene.open(setup.level, {kWidth, kHeight, 1, setup.enhanced}, error);

    CHECK(opened);

    // A scene that does not open has nothing to compare; the entry is put back.
    if (!opened) {
        std::fprintf(stderr, "%s\n", error.c_str());
        render_opt::reset();
        return;
    }

    openrac::test::RenderFrameBatch snapshots;

    const RunSetup reused{
        setup.level, setup.size, setup.enhanced, &scene, true, &snapshots, setup.inputs
    };
    timing.lap(setup.enhanced ? "enhanced setup" : "compatibility setup");

    // Each scenario drawn with the entry switched, against the default's frames.
    for (std::size_t index = 0; index < render::kScenarios.size(); ++index) {
        const auto& scenario = render::kScenarios[index];
        const auto& baseline = baselines[index];
        const Frames changed = draw_run(reused, scenario, error);
        // Every comparison keeps both paths; unchanged default frames were already checked twice.
        const Frames& on = baseline_on ? baseline : changed;
        const Frames& off = baseline_on ? changed : baseline;
        const Difference difference = compare(on, off);
        const bool equivalent = !on.empty() && within(difference, entry.tolerance);

        std::printf(
            "%s%s: %s on against off, %s (worst frame %.6f of its pixels, channel by %d)\n",
            std::string(scenario.name).c_str(),
            setup.enhanced ? " (enhanced)" : "",
            std::string(entry.name).c_str(),
            equivalent ? "within its tolerance" : "DIFFERENT",
            difference.worst_fraction,
            difference.worst_channel
        );
        CHECK(equivalent);
    }

    timing.lap(setup.enhanced ? "enhanced draw/readback" : "compatibility draw/readback");

    // Packaged variants bypass the writable SPIR-V cache in either option state.
    if (entry.opt == render_opt::Opt::SpirvDiskCache && baseline_on) {
        check_packaged_shaders_only(before);
    }

    scene.release();
    render_opt::reset();
}

// Draws every scenario with one fixed configuration, preserving the explicit reupload case.
std::vector<Frames> draw_scenarios(const RunSetup& setup, std::string& error) {
    render::SceneRenderer scene;

    // A scene that cannot open gives no frames; `error` says why.
    if (!scene.open(setup.level, {kWidth, kHeight, 1, setup.enhanced}, error)) {
        return {};
    }

    openrac::test::RenderFrameBatch snapshots;

    const RunSetup reused{
        setup.level, setup.size, setup.enhanced, &scene, true, &snapshots, setup.inputs
    };
    std::vector<Frames> frames;

    frames.reserve(render::kScenarios.size());

    // Every scenario in order, on the one scene.
    for (const auto& scenario : render::kScenarios) {
        frames.push_back(draw_run(reused, scenario, error));
    }

    return frames;
}

// Compares poisoned discards with verified default pixels in every scenario and mode.
void test_no_pass_reads_what_it_discards(
    const RunSetup& setup, const std::array<Frames, render::kScenarios.size()>& baselines
) {
    openrac::test::RenderTestTiming timing("discard comparisons");
    std::string error;

    CHECK(openrac::vkgl::test_poison_discards(true));
    openrac::vkgl::test_reuse_programs(true, false);
    const auto poisoned_frames = draw_scenarios(setup, error);

    openrac::vkgl::test_poison_discards(false);
    timing.lap(setup.enhanced ? "enhanced draw/readback" : "compatibility draw/readback");
    render_opt::reset();
    openrac::vkgl::test_reuse_programs(false);
    CHECK(poisoned_frames.size() == render::kScenarios.size());

    // A run that stopped early has no frames to compare; its reason goes to stderr.
    if (poisoned_frames.size() != render::kScenarios.size()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return;
    }

    // Each scenario's poisoned frames against its verified default ones.
    for (std::size_t index = 0; index < render::kScenarios.size(); ++index) {
        const auto& scenario = render::kScenarios[index];
        const auto& poisoned = poisoned_frames[index];
        const auto& kept = baselines[index];
        const Difference difference = compare(poisoned, kept);
        const bool equivalent = !poisoned.empty() && within(difference, render_opt::Tolerance{});

        std::printf(
            "%s%s: discarded attachments poisoned against verified defaults, %s (worst frame %.6f "
            "of its "
            "pixels, "
            "channel by %d)\n",
            std::string(scenario.name).c_str(),
            setup.enhanced ? " (enhanced)" : "",
            equivalent ? "identical" : "DIFFERENT",
            difference.worst_fraction,
            difference.worst_channel
        );
        CHECK(equivalent);
    }
}

// Selects the mode before each baseline or fixed-configuration renderer builds its shaders.
void use_enhanced(bool on) {
    openrac::gl::set_enhanced_rendering(on);
}

// What the command line chose: the entry, the shard, the baselines' file and the fixture's role.
struct Selection {
    const render_opt::Entry* entry = nullptr;  // The one entry to compare; null for every entry.
    std::size_t shard = 0, shards = 1;         // This shard's index and the shard count.
    std::filesystem::path baselines;       // Ephemeral fixture output consumed only by this build.
    bool compatibility_baselines = false;  // Only compatibility pixels ignore scrolling shadows.
    bool prepare = false;  // Verifies defaults and discarded attachments once for all shards.
};

// Both modes keep all scenario snapshots; an unavailable enhanced mode remains empty.
using Baselines = std::array<std::array<Frames, render::kScenarios.size()>, 2>;

// Binds ephemeral pixels to this executable, driver, fixture and initial optimisation settings.
std::string baseline_identity(std::uint64_t executable, bool compatibility_only = false) {
    std::string identity = std::format(
        "equivalence-v2/{}/{}/{}/{}/{}/{}/{}/{}",
        executable,
        openrac::vkgl::device_name(),
        openrac::vkgl::driver_version(),
        openrac::vkgl::api_version(),
        kWidth,
        kHeight,
        kFrames,
        !compatibility_only && openrac::env::flag(openrac::env::Var::ScrollingShadows)
    );

    // This separate file contains no enhanced snapshots or scrolling-shadow reference pixels.
    if (compatibility_only) {
        identity += "/compatibility-only";
    }

    identity += openrac::vkgl::tile_based() ? "/tiled" : "/immediate";

    // Each entry's state at the start is part of what the pixels depend on.
    for (const auto& entry : render_opt::entries()) {
        identity += std::format("/{}/{}", entry.name, render_opt::enabled(entry.opt));
    }

    // Every OPENRAC_ variable that is set changes the identity by its value's checksum.
    for (const auto& variable : openrac::env::all()) {
        // Each process deliberately owns a different pipeline cache; rendering overrides must match.
        if (variable.var == openrac::env::Var::VulkanPipelineCache) {
            continue;
        }

        // Compatibility rendering cannot use enhanced scrolling shadows.
        if (compatibility_only && variable.var == openrac::env::Var::ScrollingShadows) {
            continue;
        }

        const auto value = openrac::env::value(variable.var);
        const auto text = value.value_or("");

        const auto bytes =
            std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
        identity += std::format(
            "/{}/{}/{}", variable.name, bool(value), openrac::test::baseline_checksum(bytes)
        );
    }

    return identity;
}

// Flattens only available modes in the deterministic mode/scenario/frame order.
std::vector<std::uint8_t> flatten(const Baselines& baselines, const std::vector<bool>& modes) {
    std::vector<std::uint8_t> bytes;

    // The frames in mode, scenario and frame order.
    for (const bool enhanced : modes) {
        // Each scenario of the mode.
        for (const auto& frames : baselines[enhanced ? 1 : 0]) {
            // Each frame of the scenario.
            for (const auto& frame : frames) {
                bytes.insert(bytes.end(), frame.begin(), frame.end());
            }
        }
    }

    return bytes;
}

// Loads exactly the expected shape, rejecting another build/device/configuration before rendering.
bool load_baselines(
    const std::filesystem::path& path,
    const std::vector<bool>& modes,
    Baselines& out,
    std::uint64_t executable,
    bool compatibility_only = false
) {
    constexpr std::size_t kFrameBytes =
        static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(kHeight) * 4;
    const auto expected = modes.size() * render::kScenarios.size() * kFrames * kFrameBytes;

    const auto bytes = openrac::test::read_render_baseline(
        path, baseline_identity(executable, compatibility_only), expected
    );

    // A file of another identity or shape reads as empty, so the baselines are made again.
    if (bytes.size() != expected) {
        return false;
    }

    auto at = bytes.begin();

    // The bytes back into frames, in the order flatten wrote them.
    for (const bool enhanced : modes) {
        // Each scenario of the mode.
        for (auto& frames : out[enhanced ? 1 : 0]) {
            // Each frame of the scenario, kFrameBytes long.
            for (std::uint64_t frame = 0; frame < kFrames; ++frame) {
                frames.emplace_back(at, at + kFrameBytes);
                at += kFrameBytes;
            }
        }
    }

    return true;
}

// Verifies defaults with fresh renderers, synchronous/batched capture and poisoned attachments.
void prepare_baselines(
    const RunSetup& setup, const std::vector<bool>& modes, Baselines& baselines, bool witness = true
) {
    openrac::test::RenderTestTiming timing("equivalence baselines");

    // The fixture already checked the scene witness when lending compatibility snapshots.
    if (witness) {
        use_enhanced(false);
        test_the_scene_is_drawn(setup.level, setup.size);
        timing.lap("scene witness");
    }

    // Each mode's scenarios drawn twice, then against poisoned discards.
    for (const bool enhanced : modes) {
        use_enhanced(enhanced);

        // The first scenario of a mode makes its programs fresh; the rest borrow them.
        for (std::size_t index = 0; index < render::kScenarios.size(); ++index) {
            test_the_driver_draws_alike_twice(
                {setup.level, setup.size, enhanced, nullptr, false, nullptr, setup.inputs},
                render::kScenarios[index],
                baselines[enhanced ? 1 : 0][index],
                index == 0
            );
        }

        timing.lap(enhanced ? "enhanced determinism" : "compatibility determinism");
        test_no_pass_reads_what_it_discards(
            {setup.level, setup.size, enhanced, nullptr, false, nullptr, setup.inputs},
            baselines[enhanced ? 1 : 0]
        );
    }

    openrac::vkgl::test_reuse_programs(false);
    CHECK(openrac::vkgl::submission_counters().validation_errors == 0);
}

// Balances only scene-owned work; focused comparisons already ran as required fixtures.
auto world_shard_assignments(std::size_t count) {
    auto costs = openrac::test::equivalence_entry_costs();

    // Every entry's cost, less the ones a focused fixture owns.
    for (const auto& entry : render_opt::entries()) {
        // Focused owners do not contribute world rendering cost to either shard.
        if (!openrac::test::focused_equivalence_test(entry.opt).empty()) {
            costs[static_cast<std::size_t>(entry.opt)] = 0;
        }
    }

    return openrac::test::balanced_test_shards(costs, count);
}

// Runs every scene-owned entry in its assigned shard while preserving feature-owner reporting.
void compare_registry(
    const Selection& chosen,
    const RunSetup& setup,
    const std::vector<bool>& modes,
    const Baselines& baselines
) {
    const auto entries = render_opt::entries();
    const auto assignments = world_shard_assignments(chosen.shards);

    // Each entry, the self-test included, on against off in every scenario.
    for (const bool enhanced : modes) {
        use_enhanced(enhanced);

        // Each entry keeps its own initialisation and shader configuration.
        for (std::size_t entry_index = 0; entry_index < entries.size(); ++entry_index) {
            const auto& entry = entries[entry_index];

            // An entry not asked for, or another shard's, is left to its own run.
            if ((chosen.entry && entry.opt != chosen.entry->opt)
                || assignments[entry_index] != chosen.shard) {
                continue;
            }

            const auto owner = openrac::test::focused_equivalence_test(entry.opt);

            // Feature-specific fixtures compare actual outputs and assert their path was exercised.
            if (!owner.empty()
                && !(chosen.entry && entry.opt == render_opt::Opt::ShadowScrollReuse)) {
                std::printf(
                    "%s: feature fixture %.*s (outside the generic scene)\n",
                    std::string(entry.name).c_str(),
                    static_cast<int>(owner.size()),
                    owner.data()
                );
                continue;
            }

            // Cache and lifecycle switches retain their original fresh-program behaviour.
            openrac::vkgl::test_reuse_programs(openrac::test::may_reuse_test_programs(entry.opt));
            test_an_entry_changes_no_frame(
                {setup.level, setup.size, enhanced, nullptr, false, nullptr, setup.inputs},
                baselines[enhanced ? 1 : 0],
                entry
            );
        }
    }
}

// Returns the requested registry subset, or nothing for invalid arguments.
std::optional<Selection> selection(int argc, char** argv) {
    Selection chosen;

    // No arguments: every entry, with baselines made here.
    if (argc == 1) {
        return chosen;
    }

    // The setup fixture: make and check the baselines, then write them to the file named.
    if (argc == 3 && std::string_view(argv[1]) == "--prepare") {
        chosen.prepare = true;
        chosen.baselines = argv[2];
        return chosen;
    }

    // Baselines from the setup fixture's file, before the entry or shard arguments.
    if (argc == 6 && std::string_view(argv[1]) == "--baseline") {
        chosen.baselines = argv[2];
        argv += 2;
        argc -= 2;
    }

    // Scrolling shadows retain their own enhanced oracles; only compatibility setup is shared.
    if (argc == 5 && std::string_view(argv[1]) == "--compatibility-baseline") {
        chosen.baselines = argv[2];
        chosen.compatibility_baselines = true;
        argv += 2;
        argc -= 2;
    }

    // One entry by name; an unknown name is a bad argument.
    if (argc == 3 && std::string_view(argv[1]) == "--opt") {
        chosen.entry = render_opt::find(argv[2]);

        // The name was found in the registry.
        if (chosen.entry) {
            return chosen;
        }
    } else if (argc == 4 && std::string_view(argv[1]) == "--shard") {
        const auto integer = [](std::string_view text, std::size_t& value) {
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            return result.ec == std::errc{} && result.ptr == text.data() + text.size();
        };

        // Whole numbers, 1 to the entry count of shards, and an index below the count.
        if (integer(argv[2], chosen.shard) && integer(argv[3], chosen.shards) && chosen.shards > 0
            && chosen.shards <= render_opt::entries().size() && chosen.shard < chosen.shards) {
            return chosen;
        }
    }

    return std::nullopt;
}

// Obtains verified snapshots locally or from the setup fixture; no failed producer is reusable.
bool acquire_baselines(
    const Selection& chosen,
    const RunSetup& setup,
    const std::vector<bool>& modes,
    std::uint64_t executable,
    Baselines& baselines
) {
    // Compatibility pixels come from the fixture; enhanced ones are made here.
    if (chosen.compatibility_baselines) {
        // Reject stale, corrupt or incompatible fixture output before any comparison.
        if (!load_baselines(chosen.baselines, {false}, baselines, executable, true)) {
            return false;
        }

        // Every enhanced determinism, batched capture and discard check still runs with scrolling.
        if (std::find(modes.begin(), modes.end(), true) != modes.end()) {
            prepare_baselines(setup, {true}, baselines, false);
        }

        return openrac::test::failures() == 0;
    }

    // The setup fixture, or a run with no file, makes its own baselines.
    if (chosen.prepare || chosen.baselines.empty()) {
        prepare_baselines(setup, modes, baselines);

        // A failed comparison must not publish a new shared reference.
        if (openrac::test::failures() != 0) {
            return false;
        }

        // The setup fixture writes the full file and the compatibility-only one beside it.
        if (chosen.prepare) {
            const bool full = openrac::test::write_render_baseline(
                chosen.baselines, baseline_identity(executable), flatten(baselines, modes)
            );
            return full
                   && openrac::test::write_render_baseline(
                       chosen.baselines.string() + ".compatibility",
                       baseline_identity(executable, true),
                       flatten(baselines, {false})
                   );
        }

        return true;
    }

    // A run that shares the fixture's file needs it whole and of this build.
    if (!load_baselines(chosen.baselines, modes, baselines, executable)) {
        std::fprintf(
            stderr, "missing, stale or corrupt equivalence baselines; run the CTest setup fixture\n"
        );
        return false;
    }

    return true;
}

// Executes one request with a single current Vulkan context and checks validation before closing it.
int run_selection(const Selection& chosen, const char* executable_path) {
    openrac::test::GlContext context;
    std::string error;

    // The registry's optimisations are the Vulkan renderer's; nothing to compare without it.
    if (!context.open(error, kWidth, kHeight) || !openrac::vkgl::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return openrac::test::kSkip;
    }

    const render::SceneSize size = test_size();
    const openrac::scene::LevelData level = render::make_level(size);

    const auto fixture_inputs =
        openrac::test::prepare_inputs(level, size, kWidth, kHeight, kFrames);
    const RunSetup setup{level, size, false, nullptr, false, nullptr, &fixture_inputs};
    std::vector<bool> modes{false};

    openrac::gl::set_enhanced_rendering(true);

    // Enhanced as well where this build and its renderer have it.
    if (openrac::gl::enhanced_rendering_available()) {
        modes.push_back(true);
    }

    const auto executable = chosen.baselines.empty()
                                ? std::optional<std::uint64_t>(0)
                                : openrac::test::baseline_executable_checksum(executable_path);

    // Shared baselines are tied to this executable's checksum, so it must be readable.
    if (!executable) {
        std::fprintf(stderr, "cannot identify the equivalence executable for shared baselines\n");
        return 1;
    }

    Baselines baselines;

    // No comparison runs without verified baselines.
    if (!acquire_baselines(chosen, setup, modes, *executable, baselines)) {
        std::fprintf(stderr, "cannot obtain verified equivalence baselines\n");
        return 1;
    }

    // The setup fixture's work ends once the baselines are written.
    if (chosen.prepare) {
        return openrac::test::result();
    }

    compare_registry(chosen, setup, modes, baselines);

    // The validation layer, where it ran, saw nothing wrong.
    if (openrac::env::value(openrac::env::Var::VulkanValidation)) {
        CHECK(openrac::vkgl::submission_counters().validation_errors == 0);
    }

    return openrac::test::result();
}

// The most pixels of a frame that differ from OpenGL's by more than `channel`.
std::size_t worst_pixels_beyond(const Frames& a, const Frames& b, int channel) {
    std::size_t worst = 0;

    // Frame by frame, as far as both go.
    for (std::size_t frame = 0; frame < std::min(a.size(), b.size()); ++frame) {
        std::size_t beyond = 0;

        // Pixel by pixel, as far as both frames go.
        for (std::size_t at = 0; at + 4 <= std::min(a[frame].size(), b[frame].size()); at += 4) {
            bool over = false;

            // A pixel is over when any of its four channels is.
            for (std::size_t c = 0; c < 4; ++c) {
                over |= std::abs(int{a[frame][at + c]} - int{b[frame][at + c]}) > channel;
            }

            beyond += over ? 1 : 0;
        }

        worst = std::max(worst, beyond);
    }

    return worst;
}

// Draws every compatibility scenario on a fresh scene; returns the frames in the compatibility
// slot of the result.
Baselines draw_compatibility(std::string& error) {
    const render::SceneSize size = test_size();
    const openrac::scene::LevelData level = render::make_level(size);

    use_enhanced(false);

    Baselines drawn;

    // Each compatibility scenario on a fresh scene.
    for (std::size_t index = 0; index < render::kScenarios.size(); ++index) {
        drawn[0][index] = draw_run({level, size, false}, render::kScenarios[index], error);
        CHECK(drawn[0][index].size() == kFrames);
    }

    // A frame of the clear colour alone would match any API's.
    CHECK(!drawn[0][0].empty() && drawn_share(drawn[0][0].front()) > 0.05);

    return drawn;
}

// Checks this renderer's `drawn` frames against `opengl`'s, the OpenGL run's file in scenario and
// frame order: exact on Apple GPUs, close elsewhere.
void compare_with_opengl(const Baselines& drawn, const std::vector<std::uint8_t>& opengl) {
    constexpr std::size_t kFrameBytes = std::size_t{kWidth} * kHeight * 4;

    // Compare exactly on Apple GPUs. The AMD R9 M370X OpenGL reference differed by up to
    // 5 channel values near filtering boundaries, and by more at up to 2 pixels per frame.
    const std::string_view renderer =
        reinterpret_cast<const char*>(openrac::gl::glGetString(openrac::gl::GL_RENDERER));
    const bool apple = renderer.starts_with("Apple");

    // Each scenario's frames against OpenGL's, which the file holds in scenario and frame order.
    for (std::size_t index = 0; index < render::kScenarios.size(); ++index) {
        Frames theirs;

        // Each frame's bytes out of the file.
        for (std::size_t frame = 0; frame < kFrames; ++frame) {
            const auto at = opengl.begin()
                            + static_cast<std::ptrdiff_t>((index * kFrames + frame) * kFrameBytes);
            theirs.emplace_back(at, at + static_cast<std::ptrdiff_t>(kFrameBytes));
        }

        const Difference difference = compare(drawn[0][index], theirs);

        std::printf(
            "%s: %.4f of a frame's pixels differ from OpenGL's, by up to %d\n",
            std::string(render::kScenarios[index].name).c_str(),
            difference.worst_fraction,
            difference.worst_channel
        );
        CHECK(difference.same_shape);
        CHECK(
            apple ? difference.worst_channel == 0
                  : worst_pixels_beyond(drawn[0][index], theirs, 5) <= 2
        );
    }
}

// --opengl-frames FILE writes the compatibility scenarios' frames as OpenGL draws them;
// --against-opengl FILE compares them with frames drawn by this process's renderer. Each
// process opens one API.
int run_against_opengl(const std::filesystem::path& path, bool save, const char* executable_path) {
    openrac::test::GlContext context;
    std::string error;

    // A machine with no window for this API skips the test.
    if (!context.open(error, kWidth, kHeight)) {
        std::printf("SKIP: no window: %s\n", error.c_str());
        return openrac::test::kSkip;
    }

    const auto executable = openrac::test::baseline_executable_checksum(executable_path);

    // The frames file is tied to this executable's checksum, so it must be readable.
    if (!executable) {
        std::fprintf(stderr, "cannot identify the equivalence executable\n");
        return 1;
    }

    const std::string identity =
        std::format("opengl-frames/{}/{}/{}/{}", *executable, kWidth, kHeight, kFrames);
    const Baselines drawn = draw_compatibility(error);

    // The OpenGL run writes its frames for the other API's run and stops.
    if (save) {
        CHECK(openrac::test::write_render_baseline(path, identity, flatten(drawn, {false})));
        return openrac::test::result();
    }

    // Where OpenGL drew nothing (no window for it), there is nothing to compare with.
    if (!std::filesystem::exists(path)) {
        std::printf("SKIP: no OpenGL frames\n");
        return openrac::test::kSkip;
    }

    const auto expected = flatten(drawn, {false});
    const auto opengl = openrac::test::read_render_baseline(path, identity, expected.size());

    // A missing or stale file means the OpenGL run did not run first with this build.
    if (opengl.empty()) {
        std::fprintf(stderr, "missing or stale OpenGL frames; run render_equivalence_opengl\n");
        return 1;
    }

    compare_with_opengl(drawn, opengl);

    return openrac::test::result();
}

}  // namespace

// Runs the OpenGL comparison or the registry comparison the arguments ask for; 1 on bad arguments.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main(int argc, char** argv) {
    // The OpenGL comparison has its own two flags and runs on its own.
    if (argc == 3
        && (std::string_view(argv[1]) == "--opengl-frames"
            || std::string_view(argv[1]) == "--against-opengl")) {
        return run_against_opengl(argv[2], std::string_view(argv[1]) == "--opengl-frames", argv[0]);
    }

    const auto chosen = selection(argc, argv);

    // Bad arguments print the usage.
    if (!chosen) {
        std::fprintf(
            stderr,
            "usage: render_equivalence_test [--prepare file | [--baseline file] --shard index "
            "count | [--compatibility-baseline file] --opt registry-name]\n"
        );
        return 1;
    }

    // One entry asked for by name must be one this test can compare.
    if (chosen->entry) {
        const auto owner = openrac::test::focused_equivalence_test(chosen->entry->opt);

        // The scroll entry has nothing to compare unless the scrolling shadows are on.
        if (chosen->entry->opt == render_opt::Opt::ShadowScrollReuse
            && !openrac::env::flag(openrac::env::Var::ScrollingShadows)) {
            std::fprintf(stderr, "shadow-scroll-reuse requires OPENRAC_SCROLLING_SHADOWS=1\n");
            return 1;
        }

        // An entry a feature fixture owns is compared there, not here.
        if (!owner.empty() && chosen->entry->opt != render_opt::Opt::ShadowScrollReuse) {
            std::fprintf(
                stderr,
                "%s requires its feature fixture: ctest -R '^%.*s$'\n",
                std::string(chosen->entry->name).c_str(),
                static_cast<int>(owner.size()),
                owner.data()
            );
            return 1;
        }
    }

    // The setup fixture starts from no file, so a failed run leaves none behind.
    if (chosen->prepare) {
        std::error_code error;

        std::filesystem::remove(chosen->baselines, error);
        std::filesystem::remove(chosen->baselines.string() + ".compatibility", error);
    }

    return run_selection(*chosen, argv[0]);
}
