// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the Vulkan backend's pipeline pre-warm (R-10, polaris/backends/vulkan/vk_internal.h's
// PipelinePrewarm and PipelineManifest): the pipelines one run makes are made again in the next
// run on the worker, once their program links, so its drawing thread makes none of them; a damaged
// manifest, and one whose program is no longer built, are ignored and the draws make their own;
// with the registry entry pipeline-prewarm off nothing is made ahead; a first run makes ahead the
// keys of the build's seed (pipeline-seed), and the next only those it drew with.
//
// Each run is a context of its own, opened and closed in turn, on one private pipeline cache file
// and its manifest (OPENRAC_VULKAN_PIPELINE_CACHE, set before anything reads the environment). The
// expected counts follow from what each run draws: kStates pipelines of one program. The last
// tests link them from parts (vk-pipeline-library) and compare the pictures with the whole ones'.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "polaris/backends/vulkan/cache/pipeline_cache_file.h"
#include "polaris/backends/vulkan/pipelines/pipeline_seed.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/core/shader.h"
#include "polaris/core/shader_recipe.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/submit.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

namespace {

namespace fs = std::filesystem;
namespace render_opt = openrac::renderer::render_opt;
using namespace openrac::gl;
namespace vk = openrac::vk;

// The states each run draws with, each its own pipeline: blend off, blend on, and a colour mask
// (each baked into the pipeline whether or not the depth and cull state is dynamic, R-11).
constexpr int kStates = 3;
// More frames than an undrawn pipeline of the seed is kept for (release_undrawn_seed).
constexpr int kIdleFrames = 1900;

// The size of the picture drawn into.
constexpr int kSide = 4;

// The fragment colours of the two programs: one the first runs build, one a run builds instead.
constexpr std::string_view kFirstColour = "vec4(0.25, 0.5, 0.75, 1.0)";
constexpr std::string_view kOtherColour = "vec4(0.75, 0.5, 0.25, 1.0)";
// The seed's test program (pipeline-seed).
constexpr std::string_view kSeedColour = "vec4(0.5, 0.75, 0.25, 1.0)";
// The colour of the program whose key has parts of its own.
constexpr std::string_view kPartsColour = "vec4(0.75, 0.5, 0.5, 0.25)";
// The colour of the program the pipeline-library tests build, which no other run builds.
constexpr std::string_view kLinkedColour = "vec4(0.5, 0.25, 0.75, 0.5)";
// The colour of the program the level-load runs and the exact-variant test without libraries build.
constexpr std::string_view kDeferredColour = "vec4(0.25, 0.75, 0.5, 0.5)";

// The programs' vertex shader: one triangle over the whole picture.
constexpr std::string_view kVertex = "#version 410 core\n"
                                     "void main() {\n"
                                     "    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
                                     "    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);\n"
                                     "}\n";

// What one run did: the pipelines the worker had made by the first draw, and those the drawing
// thread made itself while drawing.
struct RunCounts {
    std::uint64_t made_ahead = 0;     // wait_for_pipeline_prewarm's count once its jobs are done.
    std::uint64_t made_by_draws = 0;  // pipelines_created over the draws.
    std::uint64_t linked = 0;         // pipelines_linked over the draws (vk-pipeline-library).
    std::uint64_t made_during_draws = 0;  // The worker's count made while the draws ran.
    std::vector<std::uint8_t> pixels;     // The picture the draws left.
    std::vector<char> empty_cache;        // The device's pipeline cache with no pipeline in it.
    bool ran = false;                     // The context opened on Vulkan.
};

// Sets the environment variable `name` to `value` for this process, before anything reads it:
// common/env.h reads the environment once, at the first question.
void set_variable(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// Draws one triangle into `target` in each of the first `states` states.
void draw_states(const openrac::renderer::FrameBuffer& target, int states) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, kSide, kSide);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // Each state, from the base: blend off, every channel written.
    for (int state = 0; state < states; ++state) {
        glDisable(GL_BLEND);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        // State 1 blends, state 2 leaves alpha alone; state 0 is the base.
        if (state == 1) {
            glEnable(GL_BLEND);
        } else if (state == 2) {
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        }

        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }
}

// Returns the fragment shader of colour `colour`; with `variant`, a mode shader whose `feature`
// uniform picks the colour or black.
std::string fixture_fragment(std::string_view colour, bool variant) {
    std::string fragment = std::string(
                               "#version 410 core\n"
                               "layout(location = 0) out vec4 result;\n"
                               "void main() { result = "
                           )
                           + std::string(colour) + "; }\n";

    // Feature variants must keep observable conditional shader work.
    if (variant) {
        fragment
            .insert(fragment.find('\n') + 1, "// openrac_mode: feature\nuniform int feature;\n");
        fragment.replace(
            fragment.find("result = ") + std::string_view("result = ").size(), 0, "feature != 0 ? "
        );
        fragment.replace(fragment.find("; }"), 0, " : vec4(0.0)");
    }

    return fragment;
}

// Returns the data of an empty pipeline cache of the open device: its header.
std::vector<char> empty_driver_cache() {
    const VkPhysicalDeviceProperties& device = vk::detail::g->properties;
    VkPipelineCacheHeaderVersionOne header{};
    std::vector<char> data(sizeof header);

    header.headerSize = sizeof header;
    header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
    header.vendorID = device.vendorID;
    header.deviceID = device.deviceID;
    std::memcpy(header.pipelineCacheUUID, device.pipelineCacheUUID, VK_UUID_SIZE);
    std::memcpy(data.data(), &header, sizeof header);

    return data;
}

// Runs one context: builds the program of colour `colour`, waits for the pre-warm, ends
// `idle_frames` empty frames, draws the first `states` states and closes. Not `ran` where Vulkan is not here.
RunCounts run(
    std::string_view colour,
    bool finish_level_load = false,
    bool variant = false,
    int states = kStates,
    int idle_frames = 0
) {
    RunCounts counts;
    openrac::test::GlContext context;
    std::string error;

    // No Vulkan here: nothing to pre-warm.
    if (!context.open(error) || !vk::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return counts;
    }

    counts.empty_cache = empty_driver_cache();
    openrac::renderer::Shader shader;

    const std::string fragment = fixture_fragment(colour, variant);

    CHECK(shader.build("pre-warm fixture", kVertex, fragment, error));
    openrac::renderer::FrameBuffer target;

    CHECK(target.create(kSide, kSide, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    shader.use();
    glUniform1i(shader.uniform("feature"), 1);
    counts.made_ahead = vk::wait_for_pipeline_prewarm();

    // A finished level load builds the queued pipelines before the first draw.
    if (finish_level_load) {
        while (vk::finish_pipelines(0.01, false) < 1.0f) {
        }
    }

    // Frames that draw nothing, before the first draw.
    for (int i = 0; i < idle_frames; ++i) {
        vk::present();
    }

    const std::uint64_t before = vk::submission_counters().pipelines_created;
    const std::uint64_t linked_before = vk::submission_counters().pipelines_linked;

    draw_states(target, states);
    counts.made_by_draws = vk::submission_counters().pipelines_created - before;
    counts.linked = vk::submission_counters().pipelines_linked - linked_before;
    counts.pixels = target.read_rgba();
    counts.made_during_draws = vk::wait_for_pipeline_prewarm() - counts.made_ahead;
    CHECK(counts.pixels.size() == static_cast<std::size_t>(kSide * kSide * 4));
    CHECK(vk::submission_counters().validation_errors == 0);
    glDeleteVertexArrays(1, &vao);
    counts.ran = true;

    return counts;
}

// Tests that a second run of the same program makes its pipelines ahead and its draws make none.
// False when Vulkan is not here.
bool test_a_run_s_pipelines_are_made_ahead_in_the_next() {
    const RunCounts first = run(kFirstColour);

    // No Vulkan: the whole test is skipped.
    if (!first.ran) {
        return false;
    }

    const RunCounts second = run(kFirstColour);

    CHECK(first.made_ahead == 0);
    CHECK(first.made_by_draws >= static_cast<std::uint64_t>(kStates));
    CHECK(second.made_ahead >= static_cast<std::uint64_t>(kStates));
    CHECK(second.made_by_draws == 0);

    return true;
}

// Tests that mode shaders prewarm only observed variants, including with pipeline libraries
// enabled.
void test_only_exact_variants_are_prewarmed() {
    using openrac::renderer::render_opt::Opt;
    openrac::renderer::render_opt::set(Opt::PipelinePrewarm, true);

    // Each backend path gets a distinct program identity and an empty manifest for that program.
    for (const bool libraries : {false, true}) {
        openrac::renderer::render_opt::set(Opt::VkPipelineLibrary, libraries);
        const auto colour = libraries ? kLinkedColour : kDeferredColour;
        const RunCounts cold = run(colour, false, true);
        const RunCounts warm = run(colour, false, true);

        // Linking from parts, the program's own parts are made ahead.
        CHECK(libraries || cold.made_ahead == 0);
        CHECK(warm.made_ahead >= static_cast<std::uint64_t>(kStates));
        CHECK(warm.made_by_draws == 0);
        CHECK(warm.pixels == cold.pixels);
        CHECK(!cold.pixels.empty());
    }

    openrac::renderer::render_opt::reset();
}

// Tests that a run that builds another program finds nothing of it in the manifest.
void test_a_manifest_of_a_program_no_longer_built_is_ignored() {
    const RunCounts other = run(kOtherColour);

    CHECK(other.made_ahead == 0);
    CHECK(other.made_by_draws >= static_cast<std::uint64_t>(kStates));
}

// Tests that a program drawn only with Enhanced graphics has nothing made ahead until those are on.
void test_an_enhanced_program_waits_until_it_is_wanted() {
    using openrac::renderer::gpu::ProgramUse;
    using openrac::renderer::render_opt::Opt;
    openrac::renderer::render_opt::set(Opt::VkPipelineLibrary, true);
    openrac::test::GlContext context;
    std::string error;

    CHECK(context.open(error));

    // A driver that links nothing from parts makes none ahead for a program it never saw.
    if (vk::detail::g->libraries.enabled) {
        openrac::renderer::Shader shader;

        CHECK(shader.build(
            "held fixture",
            "#version 410 core\nvoid main() { gl_Position = vec4(0.25, 0.0, 0.0, 1.0); }\n",
            fixture_fragment(kOtherColour, true),
            error,
            ProgramUse::Enhanced
        ));
        CHECK(vk::wait_for_pipeline_prewarm() == 0);

        vk::prewarm_enhanced(true);
        CHECK(vk::wait_for_pipeline_prewarm() > 0);
        shader.release();
    }

    openrac::renderer::render_opt::reset();
}

// Tests that a damaged manifest is dropped: nothing is made ahead and the draws make their own.
void test_a_damaged_manifest_is_ignored(const fs::path& manifest) {
    CHECK(fs::exists(manifest));

    // The manifest's first bytes overwritten: its envelope's hash no longer matches.
    {
        std::fstream file(manifest, std::ios::binary | std::ios::in | std::ios::out);
        constexpr std::array<char, 4> kGarbage = {'X', 'X', 'X', 'X'};
        file.seekp(0);
        file.write(kGarbage.data(), kGarbage.size());
    }

    const RunCounts damaged = run(kFirstColour);

    CHECK(damaged.made_ahead == 0);
    CHECK(damaged.made_by_draws >= static_cast<std::uint64_t>(kStates));
}

// Keeps a driver's cache file at `cache` when the last run saved none: the software rasteriser's
// cache has no data, which a run does not save. The file is that empty cache, of `last`'s device.
void keep_driver_cache(const fs::path& cache, const RunCounts& last) {
    std::string error;

    // The run saved its own.
    if (fs::exists(cache)) {
        return;
    }

    CHECK(vk::write_pipeline_cache(cache, last.empty_cache, error));
}

// Tests that a first run, with no cache and no manifest of its own, makes ahead the keys of the
// seed, a manifest of another run; with pipeline-seed off it makes them as it draws.
void test_a_first_run_makes_the_seed_s_keys_ahead(const fs::path& cache) {
    const fs::path manifest = cache.string() + ".manifest";
    std::error_code ec;

    // A run that leaves its keys in the manifest, which becomes the seed.
    run(kSeedColour);
    std::ifstream file(manifest, std::ios::binary);
    const std::vector<char> seed{std::istreambuf_iterator<char>(file), {}};

    file.close();  // Windows removes or replaces no open file.

    CHECK(!seed.empty());
    vk::set_test_pipeline_seed(seed);

    // With the entry off, a first run draws as with no seed.
    render_opt::set(render_opt::Opt::PipelineSeed, false);
    fs::remove(cache, ec);
    fs::remove(manifest, ec);
    const RunCounts off = run(kSeedColour);

    render_opt::set(render_opt::Opt::PipelineSeed, true);
    fs::remove(cache, ec);
    fs::remove(manifest, ec);
    const RunCounts seeded = run(kSeedColour);

    // Pipelines no draw used for long are let go, and a later draw makes them again.
    fs::remove(cache, ec);
    fs::remove(manifest, ec);
    const RunCounts idle = run(kSeedColour, false, false, kStates, kIdleFrames);

    // The next runs make ahead only the key a run drew with; one without the driver's cache makes
    // the seed's again.
    fs::remove(cache, ec);
    fs::remove(manifest, ec);
    keep_driver_cache(cache, run(kSeedColour, false, false, 1));
    const RunCounts kept = run(kSeedColour, false, false, 1);

    fs::remove(cache, ec);
    const RunCounts lost = run(kSeedColour, false, false, 1);

    keep_driver_cache(cache, lost);
    const RunCounts late = run(kSeedColour);
    const RunCounts drawn = run(kSeedColour);

    render_opt::set(render_opt::Opt::PipelineSeed, false);
    vk::set_test_pipeline_seed({});
    CHECK(idle.made_ahead >= static_cast<std::uint64_t>(kStates));
    CHECK(idle.made_by_draws == static_cast<std::uint64_t>(kStates));
    CHECK(idle.pixels == off.pixels);
    CHECK(kept.made_ahead == 1);
    CHECK(kept.made_by_draws == 0);
    CHECK(lost.made_ahead == static_cast<std::uint64_t>(kStates));
    CHECK(late.made_ahead == 1);
    CHECK(late.made_by_draws == static_cast<std::uint64_t>(kStates - 1));
    CHECK(late.pixels == off.pixels);
    CHECK(drawn.made_ahead == static_cast<std::uint64_t>(kStates));
    CHECK(drawn.made_by_draws == 0);
    CHECK(off.made_ahead == 0);
    CHECK(off.made_by_draws >= static_cast<std::uint64_t>(kStates));
    CHECK(seeded.made_ahead >= static_cast<std::uint64_t>(kStates));
    CHECK(seeded.made_by_draws == 0);
    CHECK(seeded.pixels == off.pixels);
}

// Tests that a first run makes the seed's programs before anything links them, and no other
// program (gpu::Backend::wants_programs); and that the next run has no such work.
void test_a_first_run_makes_the_seed_s_programs_at_once(const fs::path& cache) {
    namespace gpu = openrac::renderer::gpu;

    const fs::path manifest = cache.string() + ".manifest";
    std::error_code ec;

    run(kSeedColour);
    std::ifstream file(manifest, std::ios::binary);
    const std::vector<char> seed{std::istreambuf_iterator<char>(file), {}};

    file.close();  // Windows removes no open file.
    fs::remove(cache, ec);
    fs::remove(manifest, ec);
    vk::set_test_pipeline_seed(seed);
    render_opt::set(render_opt::Opt::PipelineSeed, true);

    // The recipe of the program of colour `colour`.
    const auto recipe = [](std::string_view colour) {
        openrac::renderer::ShaderRecipe out;

        out.name = "made ahead";
        out.vertex = kVertex;
        out.fragment = fixture_fragment(colour, false);
        return out;
    };

    RunCounts first;

    {
        openrac::test::GlContext context;
        std::string error;

        CHECK(context.open(error));
        first.empty_cache = empty_driver_cache();
        vk::keep_programs(true);
        CHECK(gpu::wants_programs());
        CHECK(openrac::renderer::make_program_ahead(recipe(kOtherColour)) == 0);
        const unsigned program = openrac::renderer::make_program_ahead(recipe(kSeedColour));

        CHECK(program != 0);
        // It is there already.
        CHECK(openrac::renderer::make_program_ahead(recipe(kSeedColour)) == 0);
        CHECK(vk::wait_for_pipeline_prewarm() >= static_cast<std::uint64_t>(kStates));
        gpu::backend().free_program(program);
        gpu::programs_made();
        CHECK(!gpu::wants_programs());

        // The program that is linked later takes what was made.
        const std::uint64_t reused = vk::submission_counters().program_reuses;
        openrac::renderer::Shader shader;

        CHECK(shader.build("late", kVertex, fixture_fragment(kSeedColour, false), error));
        CHECK(vk::submission_counters().program_reuses == reused + 1);
        shader.release();
    }

    keep_driver_cache(cache, first);

    {
        openrac::test::GlContext context;
        std::string error;

        CHECK(context.open(error));
        CHECK(!gpu::wants_programs());
    }

    // Drawn with once and then not for as long as a key is kept: still not the seed's to make.
    constexpr std::uint32_t kLastRunKept = 8;
    std::vector<vk::ManifestEntry> drawn =
        vk::read_pipeline_manifest(manifest, sizeof(vk::detail::PipelineKey)).entries;

    CHECK(!drawn.empty());

    // Each key as a run left it that long ago.
    for (vk::ManifestEntry& entry : drawn) {
        entry.age = kLastRunKept;
    }

    std::string failed;

    CHECK(vk::write_pipeline_manifest(manifest, drawn, sizeof(vk::detail::PipelineKey), failed));

    // The start that passes the limit, and the one after it.
    for (int start = 0; start < 2; ++start) {
        keep_driver_cache(cache, first);
        openrac::test::GlContext context;
        std::string error;

        CHECK(context.open(error));
        CHECK(!gpu::wants_programs());
    }

    render_opt::set(render_opt::Opt::PipelineSeed, false);
    vk::set_test_pipeline_seed({});
}

// Tests that with pipeline-prewarm off nothing is made ahead, though the manifest has the keys.
void test_nothing_is_made_ahead_with_the_entry_off() {
    render_opt::set(render_opt::Opt::PipelinePrewarm, false);
    const RunCounts off = run(kFirstColour);

    render_opt::set(render_opt::Opt::PipelinePrewarm, true);
    CHECK(off.made_ahead == 0);
    CHECK(off.made_by_draws >= static_cast<std::uint64_t>(kStates));
}

// Tests that with vk-pipeline-library on, a program's first draws in new states link their
// pipelines instead of making them, and draw what the whole pipelines draw. Where the device
// cannot link pipelines fast nothing is linked, and the draws make their own as before. With
// `variant` the program has a mode: the parts read it from its uniform.
void test_new_pipelines_are_linked_from_parts(bool variant) {
    // Nothing made ahead from the first run's manifest keys, nor in place of a linked one: the
    // second run's draws link their pipelines, or make them where the device links none.
    render_opt::set(render_opt::Opt::PipelinePrewarm, false);
    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    const RunCounts whole = run(kLinkedColour, false, variant);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, true);
    const RunCounts linked = run(kLinkedColour, false, variant);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    render_opt::set(render_opt::Opt::PipelinePrewarm, true);
    CHECK(whole.linked == 0);
    CHECK(linked.pixels == whole.pixels);

    // A device without fast linking: the draws made their pipelines.
    if (linked.linked == 0) {
        std::printf("note: the device links no pipelines from parts\n");
        CHECK(linked.made_by_draws >= static_cast<std::uint64_t>(kStates));
        return;
    }

    CHECK(linked.linked >= static_cast<std::uint64_t>(kStates));
    CHECK(linked.made_by_draws == 0);
}

// Tests that the parts of a key in the manifest are made ahead too, when they are not the ones most
// draws take: a shadow's vertex part with its depth clamped was made in the middle of a frame.
void test_a_key_s_own_parts_are_made_ahead(const fs::path& cache) {
    const fs::path manifest = cache.string() + ".manifest";

    render_opt::set(render_opt::Opt::VkPipelineLibrary, true);
    run(kPartsColour);
    const RunCounts plain = run(kPartsColour);

    std::vector<vk::ManifestEntry> keys =
        vk::read_pipeline_manifest(manifest, sizeof(vk::detail::PipelineKey)).entries;

    // One key of the program just drawn with, as a shadow's.
    const auto drawn = std::ranges::find(keys, 0U, &vk::ManifestEntry::age);

    CHECK(drawn != keys.end());

    // No key to change.
    if (drawn == keys.end()) {
        return;
    }

    vk::detail::PipelineKey key;

    std::memcpy(&key, drawn->key.data(), sizeof key);
    key.depth_mode = vk::detail::kDepthClamp;
    std::memcpy(drawn->key.data(), &key, sizeof key);

    std::string error;

    CHECK(vk::write_pipeline_manifest(manifest, keys, sizeof key, error));
    const RunCounts clamped = run(kPartsColour);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);

    // As many whole pipelines, and one part more where the device links them.
    const bool links = plain.made_ahead > static_cast<std::uint64_t>(kStates);

    CHECK(clamped.made_ahead == plain.made_ahead + (links ? 1 : 0));
}

// The two vertex layouts of the shared-part test: a triangle of two floats a vertex, packed, and
// a triangle that covers the picture, each vertex's two floats followed by two that are not read.
// Read with the packed layout's stride, the second's vertices would be (-1, -1) twice and (3, -1):
// a triangle of no area, which draws nothing.
constexpr std::array<float, 6> kPacked = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f};
constexpr std::array<float, 12> kSpaced =
    {-1.0f, -1.0f, -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, -1.0f, -1.0f, 3.0f, -1.0f, -1.0f};

// Makes the two vertex arrays of the layouts into `vaos`, the packed one first, with their
// vertex buffers in `buffers`; the caller deletes both.
void make_layouts(std::array<unsigned, 2>& vaos, std::array<unsigned, 2>& buffers) {
    glGenVertexArrays(2, vaos.data());
    glGenBuffers(2, buffers.data());
    glBindVertexArray(vaos[0]);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof kPacked, kPacked.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindVertexArray(vaos[1]);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof kSpaced, kSpaced.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
}

// Draws the packed triangle, then the spaced one, each into a cleared picture, with one program;
// returns the two pictures one after the other, and the pipelines the draws linked in `linked`.
// Empty where Vulkan is not here.
std::vector<std::uint8_t> draw_layouts(std::uint64_t& linked) {
    openrac::test::GlContext context;
    std::string error;

    // No Vulkan here: nothing to draw.
    if (!context.open(error) || !vk::active()) {
        return {};
    }

    openrac::renderer::Shader shader;

    CHECK(shader.build(
        "vertex layout fixture",
        "#version 410 core\n"
        "layout(location = 0) in vec2 position;\n"
        "void main() { gl_Position = vec4(position, 0, 1); }\n",
        "#version 410 core\n"
        "layout(location = 0) out vec4 result;\n"
        "void main() { result = vec4(0.25, 0.75, 0.5, 1.0); }\n",
        error
    ));
    openrac::renderer::FrameBuffer target;

    CHECK(target.create(kSide, kSide, error));
    std::array<unsigned, 2> vaos{};
    std::array<unsigned, 2> buffers{};

    make_layouts(vaos, buffers);
    shader.use();
    const std::uint64_t linked_before = vk::submission_counters().pipelines_linked;

    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, kSide, kSide);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    std::vector<std::uint8_t> pixels;

    // Each layout into a cleared picture, which is kept.
    for (const unsigned vao : vaos) {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glBindVertexArray(vao);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const std::vector<std::uint8_t> picture = target.read_rgba();

        pixels.insert(pixels.end(), picture.begin(), picture.end());
    }

    linked = vk::submission_counters().pipelines_linked - linked_before;
    CHECK(vk::submission_counters().validation_errors == 0);
    glDeleteBuffers(2, buffers.data());
    glDeleteVertexArrays(2, vaos.data());

    return pixels;
}

// Tests that pipelines linked from a part they share draw what their whole pipelines draw: two
// draws of one program in one state but two vertex layouts share the output part, which must not
// carry the first draw's vertex input into the second's pipeline (as NVIDIA's driver let it).
void test_a_shared_part_keeps_only_its_own_state() {
    std::uint64_t none = 0;
    std::uint64_t linked = 0;

    // Nothing made whole ahead or in place of a linked one: every pipeline of the second run is
    // linked, as it is until a worker's whole one replaces it.
    render_opt::set(render_opt::Opt::PipelinePrewarm, false);
    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    const std::vector<std::uint8_t> whole = draw_layouts(none);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, true);
    const std::vector<std::uint8_t> parts = draw_layouts(linked);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    render_opt::set(render_opt::Opt::PipelinePrewarm, true);
    CHECK(none == 0);
    CHECK(whole.size() == static_cast<std::size_t>(2 * kSide * kSide * 4));
    CHECK(parts == whole);

    // A device without fast linking links nothing; where it does, both draws were linked.
    if (linked == 0) {
        std::printf("note: the device links no pipelines from parts\n");
        return;
    }

    CHECK(linked == 2);
}

}  // namespace

int main() {
    const fs::path folder =
        fs::temp_directory_path() / ("openrac_vulkan_prewarm_test_" + std::to_string(std::rand()));
    const fs::path cache = folder / "pipelines.bin";
    std::error_code ec;

    fs::remove_all(folder, ec);
    fs::create_directories(folder, ec);
    set_variable("OPENRAC_VULKAN_PIPELINE_CACHE", cache.string());

    // The entry under test is on, whatever OPENRAC_RENDER_OPT_OFF says (ctest runs the Vulkan set
    // with all entries off too); one test switches it off itself.
    render_opt::set(render_opt::Opt::PipelinePrewarm, true);
    // The tests of R-10 count whole pipelines: none is linked from parts until the last test.
    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    // No build seed in these counts; one test sets a seed of its own.
    render_opt::set(render_opt::Opt::PipelineSeed, false);

    // Without Vulkan nothing below can run.
    if (!test_a_run_s_pipelines_are_made_ahead_in_the_next()) {
        fs::remove_all(folder, ec);
        return openrac::test::kSkip;
    }

    test_nothing_is_made_ahead_with_the_entry_off();
    test_a_manifest_of_a_program_no_longer_built_is_ignored();
    test_a_damaged_manifest_is_ignored(fs::path(cache.string() + ".manifest"));
    test_a_first_run_makes_the_seed_s_keys_ahead(cache);
    test_a_first_run_makes_the_seed_s_programs_at_once(cache);
    test_new_pipelines_are_linked_from_parts(false);
    test_new_pipelines_are_linked_from_parts(true);
    test_a_shared_part_keeps_only_its_own_state();
    test_a_key_s_own_parts_are_made_ahead(cache);
    render_opt::set(render_opt::Opt::VkPipelineLibrary, true);
    const RunCounts gameplay = run(kDeferredColour, true);
    const RunCounts next_load = run(kDeferredColour, true);

    CHECK(gameplay.made_during_draws == 0);
    CHECK(next_load.made_ahead >= static_cast<std::uint64_t>(kStates));
    CHECK(next_load.linked == 0);
    CHECK(next_load.made_by_draws == 0);
    CHECK(gameplay.pixels == next_load.pixels);
    test_an_enhanced_program_waits_until_it_is_wanted();
    test_only_exact_variants_are_prewarmed();
    fs::remove_all(folder, ec);

    return openrac::test::result();
}
