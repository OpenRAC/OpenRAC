// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Exercises screen_effect.cpp's pass scheduling with fake passes, programs and targets. Expected
// sizes are successive halves; no draw may read the output's texture, even when the branch of the
// shared shader that reads it is unused. No GPU or game data is needed; pixels are untested.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "check.h"
#include "polaris/core/renderer.h"
#include "polaris/features/effects/screen_effect.h"
#include "polaris/gpu/draw.h"
#include "renderer_shaders.h"

namespace {

// What the fakes hand out and are given, on the test thread.
struct Context {
    unsigned next = 1;  // Next synthetic resource name.

    // The source framebuffer and dimensions of each full input copy.
    struct Copy {
        unsigned source = 0;  // Framebuffer that owns the copied view.
        int width = 0;        // Copied columns.
        int height = 0;       // Copied rows.
    };

    std::vector<Copy> sources;      // Input isolation across consecutive view effects.
    std::vector<unsigned> outputs;  // Temporary targets and final view destinations, in pass order.
    std::unordered_map<unsigned, unsigned> colours;  // Framebuffer to colour attachment.
    std::vector<std::array<int, 2>> sizes;           // Sizes allocated for blur targets.
    int passes = 0;                                  // Passes drawn.
    int copies = 0;                                  // Input frame copies made.
    int builds = 0;                                  // Program builds attempted.
    std::vector<std::array<float, 2>> layers;        // Clip depth and share of each tested draw.
    // Where a layer's clip depth and share are in the program's constants.
    std::array<std::size_t, 2> places{};
    bool reject_shader = false;  // Injects shader creation failure.
    int copies_asked = 0;        // Copies of the frame asked for, refused ones too.
    bool reject_copy = false;    // Injects a device without memory for the frame's copy.
    bool reject_levels = false;  // The same for the blur targets.
};

// The fakes borrow the current test's context until that test returns.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the faked calls take none.
Context* g_context = nullptr;

// Applies both effect kinds consecutively, including after resizing and at a one-pixel extent.
void test_consecutive_effects_do_not_sample_the_output() {
    Context context;

    g_context = &context;
    openrac::renderer::ScreenEffects effects;
    openrac::renderer::ScreenEffect effect;

    effect.kind = openrac::renderer::ScreenEffectKind::Glow;
    effect.blur = 1;
    constexpr unsigned kTarget = 10'000;
    constexpr int kWidth = 64;
    constexpr int kHeight = 32;
    const openrac::renderer::RenderTarget target{kTarget, kWidth, kHeight};

    effects.apply(effect, target, kTarget);
    effect.kind = openrac::renderer::ScreenEffectKind::Soften;
    effects.apply(effect, target, kTarget);
    effects.apply(effect, {kTarget, 1, 1}, kTarget);

    CHECK(context.copies == 3);  // One input copy for each effect, not for each blur pass.
    CHECK(context.builds == 1);
    CHECK(context.passes > context.copies);
    CHECK(context.sizes.size() == 12);  // Two buffers per size, three sizes, two extents.
    CHECK((context.sizes.front() == std::array<int, 2>{kWidth / 2, kHeight / 2}));
    CHECK((context.sizes.back() == std::array<int, 2>{1, 1}));
    effects.release();
    CHECK(context.colours.empty());
}

// Does no work for empty targets or no effect, and retries a failed shader only after release.
void test_disabled_and_failed_effects_do_not_draw() {
    Context context;

    g_context = &context;
    openrac::renderer::ScreenEffects effects;
    openrac::renderer::ScreenEffect effect;
    const openrac::renderer::RenderTarget target{10'000, 16, 16};  // Synthetic square target.

    effects.apply(effect, target, target.framebuffer);
    effect.kind = openrac::renderer::ScreenEffectKind::Glow;
    effects.apply(effect, {target.framebuffer, 0, 16}, target.framebuffer);
    CHECK(context.builds == 0);
    context.reject_shader = true;
    effects.apply(effect, target, target.framebuffer);
    context.reject_shader = false;
    effects.apply(effect, target, target.framebuffer);
    CHECK(context.builds == 1);
    CHECK(context.copies == 0 && context.passes == 0);
    effects.release();
    effects.apply(effect, target, target.framebuffer);
    CHECK(context.builds == 2);  // Explicit release clears the failure latch.
    CHECK(context.copies == 1 && context.passes != 0);
    effects.release();
}

// Without memory for its pictures the effect draws nothing, holds none of them, asks again only
// once the delay has passed, and then draws; `reject` is the picture refused.
void check_comes_back(bool Context::* reject) {
    using openrac::renderer::gpu::AllocationRetry;
    Context context;

    g_context = &context;
    openrac::renderer::ScreenEffects effects;
    openrac::renderer::ScreenEffect effect;

    effect.kind = openrac::renderer::ScreenEffectKind::Glow;
    const openrac::renderer::RenderTarget target{10'000, 16, 16};  // Synthetic square target.
    const AllocationRetry::Clock::time_point start{std::chrono::hours{1}};
    constexpr auto kDelay = AllocationRetry::kDelay;

    context.*reject = true;
    effects.apply(effect, target, target.framebuffer, start);
    effects.apply(effect, target, target.framebuffer, start + kDelay / 2);
    CHECK(context.copies_asked == 1);
    effects.apply(effect, target, target.framebuffer, start + kDelay);
    CHECK(context.copies_asked == 2);
    CHECK(context.passes == 0);
    CHECK(context.colours.empty());

    // The delay runs from the last refusal, whenever the memory came back.
    context.*reject = false;
    effects.apply(effect, target, target.framebuffer, start + kDelay);
    CHECK(context.passes == 0);
    effects.apply(effect, target, target.framebuffer, start + 2 * kDelay);
    CHECK(context.copies_asked == 3 && context.passes != 0);
    CHECK(context.builds == 1);
    effects.release();
}

// The effect comes back whichever of its pictures had no memory.
void test_effects_come_back_with_memory() {
    check_comes_back(&Context::reject_copy);
    check_comes_back(&Context::reject_levels);
}

// Two view post passes copy distinct sources and write each view target once, never the composite.
void test_independent_view_targets() {
    Context context;

    g_context = &context;
    openrac::renderer::ScreenEffects effects;
    openrac::renderer::ScreenEffect effect;

    effect.kind = openrac::renderer::ScreenEffectKind::Glow;
    const openrac::renderer::RenderTarget upper{10'000, 64, 32};  // Synthetic half-screen targets.
    const openrac::renderer::RenderTarget lower{20'000, 64, 32};

    effects.apply(effect, upper, upper.framebuffer);
    effect.kind = openrac::renderer::ScreenEffectKind::Soften;
    effects.apply(effect, lower, lower.framebuffer);
    CHECK(context.sources.size() == 2);

    // No resource or source binding from the first view can stand in for the second view's copy.
    if (context.sources.size() == 2) {
        CHECK(context.sources[0].source == upper.framebuffer);
        CHECK(context.sources[1].source == lower.framebuffer);
        CHECK(context.sources[0].width == upper.width && context.sources[0].height == upper.height);
        CHECK(context.sources[1].width == lower.width && context.sources[1].height == lower.height);
    }

    CHECK(std::count(context.outputs.begin(), context.outputs.end(), upper.framebuffer) == 1);
    CHECK(std::count(context.outputs.begin(), context.outputs.end(), lower.framebuffer) == 1);
    effects.release();
}

// Up Your Arsenal's distance blur: sharp up to the game's depth, then more with the distance, up to
// the game's farthest weight (0x7F of 0x80). Its planes are 32 and 1048576 of its units.
void test_distance_layers_follow_the_game() {
    Context context;

    g_context = &context;
    openrac::renderer::ScreenEffects effects;
    openrac::renderer::ScreenEffect effect;

    effect.kind = openrac::renderer::ScreenEffectKind::Soften;
    effect.depth = 0x7D00;
    effect.near_plane = 32.0f / 1024.0f;
    effect.far_plane = 1024.0f;
    openrac::renderer::RenderTarget target{10'000, 64, 32};

    // No world in the target: nothing is behind the depth, so its pixels are left alone.
    effects.apply(effect, target, target.framebuffer);
    CHECK(context.layers.empty());
    CHECK(std::count(context.outputs.begin(), context.outputs.end(), target.framebuffer) == 0);

    constexpr float kNear = 0.05f;
    constexpr float kFar = 2000.0f;

    target.depth_lens = {(kFar + kNear) / (kFar - kNear), 2.0f * kFar * kNear / (kFar - kNear)};
    effects.apply(effect, target, target.framebuffer);
    CHECK(!context.layers.empty());

    // How much of the blurred copy a pixel `distance` units away ends with.
    const auto weight_at = [&](float distance) {
        const float depth = target.depth_lens[1] / distance - target.depth_lens[0];
        float left = 1.0f;

        // The depth is reversed: a layer covers what is at its depth or below it.
        for (const std::array<float, 2>& layer : context.layers) {
            left *= layer[0] >= depth ? 1.0f - layer[1] : 1.0f;
        }

        return 1.0f - left;
    };

    // The game's own weights: 127 less the chip's depth over 256, over 128; within one layer.
    constexpr float kStep = 1.0f / 32.0f;

    CHECK(weight_at(1.0f) == 0.0f);
    CHECK(weight_at(15.0f) == 0.0f);
    CHECK(std::abs(weight_at(21.4f) - 0.26f) < kStep);
    CHECK(std::abs(weight_at(31.8f) - 0.50f) < kStep);
    CHECK(std::abs(weight_at(61.8f) - 0.75f) < kStep);
    CHECK(std::abs(weight_at(1900.0f) - 127.0f / 128.0f) < 0.001f);
    effects.release();
}

}  // namespace

namespace openrac::renderer {

// Fake resources keep the pass scheduler independent of a device and a shader compiler.
FrameBuffer::~FrameBuffer() = default;

// Stands in for a colour target: hands out fake names and records the size it was made at.
bool FrameBuffer::create_colour(int width, int height, std::string& error, bool) {
    release();

    // A refused target holds nothing.
    if (g_context->reject_levels) {
        error = "synthetic allocation failure";
        return false;
    }

    m_colour.make({.width = width, .height = height});
    m_framebuffer.make({.colour_texture = m_colour.id()});
    m_width = width;
    m_height = height;
    g_context->sizes.push_back({width, height});

    return true;
}

// Forgets the fake target's pictures.
void FrameBuffer::release() {
    m_framebuffer.release();
    m_colour.release();
    m_width = 0;
    m_height = 0;
}

Shader::~Shader() = default;

// Counts the build and hands out a fake program name, unless the context asks for a failure.
bool Shader::build(
    std::string_view, std::string_view, std::string_view, std::string& error, gpu::ProgramUse
) {
    ++g_context->builds;

    // A failed compile must latch the effect off until its resources are released.
    if (g_context->reject_shader) {
        error = "synthetic shader failure";
        return false;
    }

    m_program = g_context->next++;

    return true;
}

// Forgets the fake program.
void Shader::release() {
    m_program = 0;
}

namespace gpu {

// Builds the fake shader and notes where the constants of a distance layer are.
bool Program::build(const ProgramDesc& desc, std::string& error) {
    // Every constant of the pass is described; the test reads two.
    for (const Constant& constant : desc.constants) {
        // The layer's clip depth.
        if (constant.name == "layer_depth") {
            g_context->places[0] = constant.offset;
        }

        // Its share of the blurred picture.
        if (constant.name == "strength") {
            g_context->places[1] = constant.offset;
        }
    }

    return m_shader.build(desc.name, desc.vertex, desc.fragment, error);
}

// Forgets the fake shader.
void Program::release() {
    m_shader.release();
}

// Hands out a fake name.
bool Texture::make(const TextureDesc&, std::span<const std::byte>) {
    m_id = g_context->next++;

    return true;
}

// Hands out a fake name and notes which texture is drawn into.
bool Framebuffer::make(const Attachments& pictures) {
    m_id = g_context->next++;
    g_context->colours[m_id] = pictures.colour_texture;

    return true;
}

// Forgets the fake framebuffer.
void Framebuffer::release() {
    g_context->colours.erase(m_id);
    m_id = 0;
}

// Counts copies without pretending to validate pixels.
bool Texture::copy_from(const RenderTarget& target) {
    ++g_context->copies_asked;

    // As the real one: a refused copy leaves no texture.
    if (g_context->reject_copy) {
        release();
        return false;
    }

    // The name stays through every copy.
    if (m_id == 0) {
        m_id = g_context->next++;
    }

    ++g_context->copies;
    g_context->sources.push_back({target.framebuffer, target.width, target.height});

    return true;
}

// Forgets the fake texture.
void Texture::release() {
    m_id = 0;
}

// Checks that no draw reads what it draws into, and records the layers.
void draw_pass(const PassDesc& pass, std::span<const Draw> draws) {
    const auto attachment = g_context->colours.find(pass.target.framebuffer);
    const unsigned output = attachment == g_context->colours.end() ? 0 : attachment->second;

    CHECK(!pass.viewport);

    // As the real one: nothing to draw is no pass.
    if (draws.empty()) {
        return;
    }

    // Whole-frame passes have one draw, the distance blur one for each layer.
    for (const Draw& draw : draws) {
        CHECK(draw.program != nullptr && *draw.program);
        CHECK(draw.textures.size() == 2);

        // Even a texture that the shader's branch does not read may not be the output.
        for (const unsigned texture : draw.textures) {
            CHECK(texture != 0 && texture != output);
        }

        // Only a layer is cut by the depth.
        if (draw.depth == Compare::GreaterEqual) {
            std::array<float, 2>& layer = g_context->layers.emplace_back();

            // Its clip depth, then its share.
            for (std::size_t i = 0; i < layer.size(); ++i) {
                std::memcpy(&layer[i], &draw.constants[g_context->places[i]], sizeof(float));
            }
        }
    }

    g_context->outputs.push_back(pass.target.framebuffer);
    ++g_context->passes;
}

}  // namespace gpu

namespace shaders {

// The fake compiler does not inspect shader text; real shader compilation is a GPU test's job.
const char* const screen_effect_vert = "";
const char* const screen_effect_frag = "";

}  // namespace shaders
}  // namespace openrac::renderer

// Runs pass-scheduling checks only; no window, driver or game is started.
int main() {
    test_consecutive_effects_do_not_sample_the_output();
    test_disabled_and_failed_effects_do_not_draw();
    test_effects_come_back_with_memory();
    test_independent_view_targets();
    test_distance_layers_follow_the_game();

    return openrac::test::result();
}
