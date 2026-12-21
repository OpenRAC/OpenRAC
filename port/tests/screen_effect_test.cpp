// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Exercises screen_effect.cpp's pass scheduling with fake GL, shader and framebuffer allocations.
// Expected sizes are successive halves; no bound sampler may name the output attachment, even when
// its branch in the shared shader is unused. No GPU or game data is needed; pixels are untested.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "check.h"
#include "renderer/effects/screen_effect.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer_shaders.h"

namespace {

// Tracks resources and bindings for GL callbacks that have no user pointer, on the test thread.
struct Context {
    unsigned next = 1;              // Next synthetic resource name.
    unsigned unit = 0;              // Active texture unit.
    unsigned framebuffer = 0;       // Current draw framebuffer.
    unsigned read_framebuffer = 0;  // Copy source, distinct from a pass's output binding.
    std::array<int, 4> viewport{};  // Current pass extent in target-local pixels.

    // The source framebuffer and dimensions of each full input copy.
    struct Copy {
        unsigned source = 0;  // Framebuffer that owns the copied view.
        int width = 0;        // Copied columns.
        int height = 0;       // Copied rows.
        unsigned unit = 0;    // Texture unit used for the input copy.
    };

    std::vector<Copy> sources;      // Input isolation across consecutive view effects.
    std::vector<unsigned> outputs;  // Temporary targets and final view destinations, in pass order.
    std::array<unsigned, 2> textures{};              // Textures bound to the shader's two samplers.
    std::unordered_map<unsigned, unsigned> colours;  // Framebuffer to colour attachment.
    std::vector<std::array<int, 2>> sizes;           // Sizes allocated for blur targets.
    int passes = 0;                                  // Raster callbacks invoked.
    int copies = 0;                                  // Input frame copies made.
    int builds = 0;                                  // Shader builds attempted.
    std::vector<std::array<float, 2>> layers;        // Clip depth and share of each tested draw.
    std::array<float, 2> uniforms{};                 // Last layer_depth and strength given.
    bool depth_test = false;                         // Whether draws are cut by the depth.
    bool reject_shader = false;                      // Injects shader creation failure.
};

// The fake GL callbacks borrow the current test's context until that test returns.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): GL callbacks have no context.
Context* g_context = nullptr;

// Allocates distinct names so framebuffer feedback cannot be hidden by accidental aliasing.
void generate(int count, unsigned* names) {
    // GL's output array contains one name per requested resource.
    for (int n = 0; n < count; ++n) {
        names[n] = g_context->next++;
    }
}

// Tracks the two texture units the screen shader declares.
void active_texture(unsigned unit) {
    g_context->unit = unit - openrac::gl::GL_TEXTURE0;
    CHECK(g_context->unit < g_context->textures.size());
}

// Tracks textures independently of the active shader branch, as GL's feedback rule requires.
void bind_texture(unsigned, unsigned texture) {
    g_context->textures.at(g_context->unit) = texture;
}

// Only the draw binding determines the raster output; read bindings are used for frame copies.
void bind_framebuffer(unsigned binding, unsigned framebuffer) {
    // ScreenEffects names its copy source explicitly; it must never inherit the preceding view.
    if (binding == openrac::gl::GL_READ_FRAMEBUFFER) {
        g_context->read_framebuffer = framebuffer;
    }

    // A read-only bind does not change where subsequent draws land.
    if (binding != openrac::gl::GL_READ_FRAMEBUFFER) {
        g_context->framebuffer = framebuffer;
    }
}

// Counts copies without pretending to validate pixels or framebuffer resolve behavior.
// NOLINTNEXTLINE(readability-function-size): glCopyTexSubImage2D's own eight parameters.
void copy_texture(unsigned, int, int, int, int, int, int width, int height) {
    ++g_context->copies;
    g_context->sources.push_back({g_context->read_framebuffer, width, height, g_context->unit});
}

// Tracks the local viewport that each scheduler pass declares to the raster layer.
void viewport(int x, int y, int width, int height) {
    g_context->viewport = {x, y, width, height};
}

// The fake locations of the two uniforms a distance layer is made of.
constexpr int kLayerDepth = 1;
constexpr int kStrength = 2;

// Keeps the layer uniforms' last values.
void uniform_float(int location, float value) {
    // Every other uniform has location 0.
    if (location == kLayerDepth || location == kStrength) {
        g_context->uniforms.at(static_cast<std::size_t>(location - kLayerDepth)) = value;
    }
}

// Tracks the depth test alone: it is what separates a distance layer from a whole-frame pass.
void enable(unsigned capability) {
    g_context->depth_test |= capability == openrac::gl::GL_DEPTH_TEST;
}

// Clears what enable() tracks.
void disable(unsigned capability) {
    g_context->depth_test &= capability != openrac::gl::GL_DEPTH_TEST;
}

// Records each depth-tested draw with the uniforms it is drawn with.
void draw_arrays(unsigned, int, int) {
    // Whole-frame passes have no depth.
    if (g_context->depth_test) {
        g_context->layers.push_back(g_context->uniforms);
    }
}

// Accepts GL calls whose state does not affect texture feedback, on the test thread.
template <typename... Args>
void ignore(Args...) {}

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

// Two view post passes copy distinct sources and write each view target once, never the composite.
void test_independent_view_targets() {
    Context context;

    g_context = &context;
    context.unit = 1;  // A preceding world pass need not leave texture unit zero active.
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
        CHECK(context.sources[0].unit == 0 && context.sources[1].unit == 0);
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
    CHECK(!context.depth_test);  // The caller's 2D does not inherit the test.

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

namespace openrac::gl {

// Only screen_effect.cpp's entry points are supplied; any added GL dependency must be explicit.
// The loader's function pointers are writable by design, so the stand-ins are too.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
PFN_glGenVertexArrays glGenVertexArrays = generate;
PFN_glGenTextures glGenTextures = generate;
PFN_glDeleteVertexArrays glDeleteVertexArrays = ignore<int, const unsigned*>;
PFN_glDeleteTextures glDeleteTextures = ignore<int, const unsigned*>;
PFN_glActiveTexture glActiveTexture = active_texture;
PFN_glBindTexture glBindTexture = bind_texture;
PFN_glBindFramebuffer glBindFramebuffer = bind_framebuffer;
PFN_glCopyTexSubImage2D glCopyTexSubImage2D = copy_texture;
PFN_glTexImage2D glTexImage2D =
    ignore<unsigned, int, int, int, int, int, unsigned, unsigned, const void*>;
PFN_glTexParameteri glTexParameteri = ignore<unsigned, unsigned, int>;
PFN_glViewport glViewport = viewport;
PFN_glUniform1i glUniform1i = ignore<int, int>;
PFN_glUniform1f glUniform1f = uniform_float;
PFN_glUniform2f glUniform2f = ignore<int, float, float>;
PFN_glUniform4f glUniform4f = ignore<int, float, float, float, float>;
PFN_glDrawArrays glDrawArrays = draw_arrays;
PFN_glEnable glEnable = enable;
PFN_glDisable glDisable = disable;
PFN_glDepthFunc glDepthFunc = ignore<unsigned>;
PFN_glBlendEquation glBlendEquation = ignore<unsigned>;
PFN_glBlendFuncSeparate glBlendFuncSeparate = ignore<unsigned, unsigned, unsigned, unsigned>;
PFN_glDepthMask glDepthMask = ignore<unsigned char>;
PFN_glColorMask glColorMask = ignore<unsigned char, unsigned char, unsigned char, unsigned char>;
PFN_glBindSampler glBindSampler = ignore<unsigned, unsigned>;
PFN_glBindVertexArray glBindVertexArray = ignore<unsigned>;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace openrac::gl

namespace openrac::renderer {

// Fake resources keep the pass scheduler independent of a real GL context and shader compiler.
FrameBuffer::~FrameBuffer() = default;

// Stands in for a colour target: hands out fake names and records the size it was made at.
bool FrameBuffer::create_colour(int width, int height, std::string&) {
    release();
    m_framebuffer = g_context->next++;
    m_colour = g_context->next++;
    m_width = width;
    m_height = height;
    g_context->colours[m_framebuffer] = m_colour;
    g_context->sizes.push_back({width, height});

    return true;
}

// Forgets the fake target's attachment and names.
void FrameBuffer::release() {
    g_context->colours.erase(m_framebuffer);
    m_framebuffer = 0;
    m_colour = 0;
    m_width = 0;
    m_height = 0;
}

Shader::~Shader() = default;

// Counts the build and hands out a fake program name, unless the context asks for a failure.
bool Shader::build(std::string_view, std::string_view, std::string_view, std::string& error) {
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

void Shader::use() const {}

// Returns the layer uniforms' fake locations, and 0 for the uniforms the fake GL ignores.
int Shader::uniform(const char* name) const {
    const std::string_view wanted = name;

    return wanted == "layer_depth" ? kLayerDepth : wanted == "strength" ? kStrength : 0;
}

// Checks resource declarations and GL feedback before invoking each real scheduler callback.
void raster_pass(
    std::string_view,
    const RenderTarget& target,
    RasterInputs inputs,
    const std::function<void()>& record
) {
    CHECK(g_context->framebuffer == target.framebuffer);
    CHECK((g_context->viewport == std::array<int, 4>{0, 0, target.width, target.height}));
    g_context->outputs.push_back(target.framebuffer);
    const auto attachment = g_context->colours.find(target.framebuffer);
    const unsigned output = attachment == g_context->colours.end() ? 0 : attachment->second;

    // Even an unused shader sampler bound to the output makes GL rendering undefined.
    for (const unsigned texture : g_context->textures) {
        CHECK(texture == 0 || texture != output);

        // An empty unit samples nothing, so it needs no declaration.
        if (texture == 0) {
            continue;
        }

        // Every bound input is declared to the raster graph, once per unique texture.
        CHECK(std::any_of(inputs.textures.begin(), inputs.textures.end(), [texture](auto read) {
            return read.name == texture;
        }));
    }

    ++g_context->passes;
    record();
}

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
    test_independent_view_targets();
    test_distance_layers_follow_the_game();
    return openrac::test::result();
}
