// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Checks Vulkan uniform snapshots, typed buffer fallbacks and pipeline state through GPU pixels.
// The expected pixels follow from the colours and constants each draw sets, within a step of 8-bit
// rounding. Skipped (77) where Vulkan cannot open.
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/core/shader.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

using namespace openrac;
using namespace openrac::gl;

namespace {

// Checks a rendered RGBA8 pixel's red channel within one quantisation step.
void check_red_pixel(const renderer::FrameBuffer& target, int expected) {
    const auto pixels = target.read_rgba();

    CHECK(pixels.size() == 4);

    // A missing RGBA pixel has already failed the size check.
    if (pixels.size() != 4) {
        return;
    }

    CHECK(std::abs(static_cast<int>(pixels[0]) - expected) <= 1);
}

// Builds a mesh-material shader whose cached colour and original alpha have independent sources.
bool build_upscaled_material_shader(renderer::Shader& shader) {
    std::string error;

    return shader.build(
        "bindless upscaled colour snapshots",
        R"(#version 410 core
in mat4 model;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1) + vec4(model[0].xyz, 0);
}
)",
        R"(#version 410 core
uniform sampler2D tex_T0;
uniform sampler2D upscaled_texture_colours;
uniform int upscaled_texture_colours_ready;
uniform vec4 material_colour;
layout(location = 0) out vec4 result;
void main() {
    result = texture(tex_T0, vec2(0.5));
    if (upscaled_texture_colours_ready != 0) {
        result.rgb = texture(upscaled_texture_colours, vec2(0.5)).rgb;
    }
    result *= material_colour;
}
)",
        error
    );
}

// Returns two 1 x 1 textures bound to units 0 and 1: a red one and a green one, with different
// alpha.
std::array<unsigned, 2> make_role_textures() {
    std::array<unsigned, 2> textures{};

    glGenTextures(static_cast<int>(textures.size()), textures.data());
    // Different alpha values reveal accidental replacement of original texture coverage.
    const std::array<std::array<unsigned char, 4>, 2> colours = {
        {{255, 0, 0, 64}, {0, 255, 0, 192}}
    };

    // Each role uses a distinct image, with nearest sampling to keep expectations exact.
    for (std::size_t n = 0; n < textures.size(); ++n) {
        glActiveTexture(GL_TEXTURE0 + static_cast<unsigned>(n));
        glBindTexture(GL_TEXTURE_2D, textures[n]);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, colours[n].data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }

    return textures;
}

// Checks deferred material snapshots when both texture selection and cached-colour readiness
// change.
void test_bindless_upscaled_colours(unsigned vertex_array, bool reference) {
    // Drivers without descriptor indexing keep the ordinary sampler path.
    if (!vk::gpu_materials_active()) {
        return;
    }

    renderer::Shader shader;

    CHECK(build_upscaled_material_shader(shader));
    renderer::FrameBuffer target;
    std::string error;

    // Four pixels retain four draws until the single readback completes the recording.
    CHECK(target.create(4, 1, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vertex_array);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    const std::array<unsigned, 2> textures = make_role_textures();

    shader.use();
    glUniform1i(shader.uniform("tex_T0"), 0);
    glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
    const auto before = vk::submission_counters();

    // Readiness changes must preserve each draw even when all ordinary descriptors remain shared.
    for (int n = 0; n < 4; ++n) {
        glViewport(n, 0, 1, 1);
        glUniform1i(shader.uniform("upscaled_texture_colours"), n % 2);
        glUniform1i(shader.uniform("upscaled_texture_colours_ready"), n / 2);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    const auto after = vk::submission_counters();

    // Dynamic uniform offsets retain one set; the reference allocates a new uniform snapshot for
    // every draw.
    CHECK(after.descriptor_sets - before.descriptor_sets == (reference ? 4u : 1u));
    const auto pixels = target.read_rgba();

    // Only the last draw reads green cached colour; every draw keeps the red source's alpha.
    const std::vector<unsigned char> expected =
        {255, 0, 0, 64, 255, 0, 0, 64, 255, 0, 0, 64, 0, 255, 0, 64};
    CHECK(pixels == expected);
    glDeleteTextures(static_cast<int>(textures.size()), textures.data());
}

// Builds into `shader` a program that draws four quads, each coloured by its material's optical
// values; returns whether it built.
bool build_optical_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "material optical records",
        R"(#version 410 core
in mat4 model;
void main() {
    const vec2 corners[6]=vec2[6](vec2(-1,-1),vec2(1,-1),vec2(1,1),
                                vec2(-1,-1),vec2(1,1),vec2(-1,1));
    vec2 p=corners[gl_VertexID%6];
    p.x=p.x*.25-.75+float(gl_VertexID/6)*.5;
    gl_Position=vec4(p,0,1)+vec4(model[0].xyz,0);
})",
        R"(#version 410 core
uniform vec4 material_colour;
uniform vec3 material_dielectric;
uniform vec3 material_dielectric_tint;
uniform float material_metallic;
uniform float foliage_reflectivity;
uniform int material_fallback;
layout(location=0) out vec4 result;
void main() {
    result=material_colour*vec4((material_dielectric.x+material_dielectric.y+foliage_reflectivity)*.25,
        material_dielectric_tint.y,material_metallic*.25+material_dielectric.z*.1,
        float(material_fallback)*.25);
})",
        error
    );
}

// Checks that the pixel of draw `draw` in `pixels` is the material colour scaled by its value.
void check_optical_pixel(const std::vector<std::uint8_t>& pixels, unsigned draw) {
    const float value = float(draw % 3 + 1) / 4;
    const std::array expected{.75f * value, value, .35f * value, value};

    // Each channel within a little more than one 8-bit step.
    for (unsigned channel = 0; channel < 4; ++channel) {
        CHECK(std::abs(float(pixels[draw * 4 + channel]) / 255 - expected[channel]) < .006f);
    }
}

// Optical settings belong to immutable material records, rather than draw-wide uniform snapshots.
void test_material_optical_records(unsigned vertex_array, bool reference) {
    // Material records exist only on the GPU material path; elsewhere there is nothing to check.
    if (!vk::gpu_materials_active()) {
        return;
    }

    renderer::Shader shader;
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(4, 1, error));
    CHECK(build_optical_shader(shader, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vertex_array);
    glViewport(0, 0, 4, 1);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    shader.use();
    glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
    const auto before = vk::submission_counters();
    const auto records_before = vk::gpu_material_counters().records;

    // Four draws, each with its own dielectric value; the fourth repeats the first.
    for (int draw = 0; draw < 4; ++draw) {
        const float value = float(draw % 3 + 1) / 4;

        glUniform3f(shader.uniform("material_dielectric"), value, value, value);
        glUniform3f(shader.uniform("material_dielectric_tint"), 1, value, 1);
        glUniform1f(shader.uniform("material_metallic"), value);
        glUniform1f(shader.uniform("foliage_reflectivity"), value);
        glUniform1i(shader.uniform("material_fallback"), draw % 3 + 1);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, draw * 6, 6);
    }

    const auto after = vk::submission_counters();

    // Off the reference path, the draws share one uniform upload at most.
    if (!reference) {
        CHECK(after.uniform_uploads - before.uniform_uploads <= 1);
    }

    CHECK(vk::gpu_material_counters().records - records_before == 3);
    const auto pixels = target.read_rgba();

    CHECK(pixels.size() == 16);

    // Each draw's pixel is the material colour scaled by its value.
    for (unsigned draw = 0; draw < 4 && pixels.size() == 16; ++draw) {
        check_optical_pixel(pixels, draw);
    }
}

// Checks that changing the depth comparison cannot reuse the preceding draw's pipeline.
// The caller owns the bound full-screen shader, vertex array and target for this test.
void test_pipeline_depth_state(const renderer::FrameBuffer& target) {
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glClearDepth(0);

    // The triangle's midpoint depth passes GREATER and fails LESS against a zero clear depth.
    for (const GLenum comparison : {GL_LESS, GL_GREATER, GL_LESS, GL_GREATER}) {
        glDepthFunc(comparison);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        // A failed depth comparison must leave the black clear colour untouched.
        const int expected = comparison == GL_GREATER ? 255 : 0;

        check_red_pixel(target, expected);
    }

    glDisable(GL_DEPTH_TEST);
}

// Checks that alternating blend state selects the correct pipeline for the same shader and inputs.
void test_pipeline_blend_state(const renderer::FrameBuffer& target) {
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // Half-alpha red over black must alternate between half and full red without changing programs.
    for (const bool blend : {true, false, true, false}) {
        // Exercise both cache hits and state changes on the program's last pipeline.
        if (blend) {
            glEnable(GL_BLEND);
        } else {
            glDisable(GL_BLEND);
        }

        glClear(GL_COLOR_BUFFER_BIT);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        // RGBA8 rounds half intensity to its nearest integer.
        const int expected = blend ? 128 : 255;

        check_red_pixel(target, expected);
    }

    glDisable(GL_BLEND);
}

// Draws an authored half-alpha triangle to verify pipeline state changes through actual GPU pixels.
// Borrows `vertex_array`, owned by main until both state checks complete.
void test_pipeline_state_changes(unsigned vertex_array) {
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build(
        "pipeline state changes",
        R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
layout(location = 0) out vec4 result;
void main() { result = vec4(1, 0, 0, 0.5); }
)",
        error
    ));
    renderer::FrameBuffer target;

    CHECK(target.create(1, 1, error));
    glBindVertexArray(vertex_array);
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, 1, 1);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    shader.use();
    test_pipeline_depth_state(target);
    test_pipeline_blend_state(target);
    CHECK(glGetError() == GL_NO_ERROR);
}

// Binds to units 0 to 2 the texel buffers of round `mode`: unbound, a texture with no storage, an
// empty buffer, or an undersized one.
void bind_texel_buffers(
    const renderer::Shader& shader,
    const std::array<unsigned, 3>& textures,
    unsigned buffer,
    unsigned mode
) {
    const char* const names[] = {"floats", "integers", "unsigned_integers"};
    const GLenum formats[] = {GL_RGBA32F, 0x8D82 /* GL_RGBA32I */, GL_RGBA32UI};

    // Each of the float, signed and unsigned buffers.
    for (unsigned unit = 0; unit < textures.size(); ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glUniform1i(shader.uniform(names[unit]), static_cast<int>(unit));
        // Unbound, texture with no storage, empty buffer, undersized buffer.
        glBindTexture(GL_TEXTURE_BUFFER, mode == 0 ? 0 : textures[unit]);

        // The last two kinds give the texture a buffer, empty or of one byte.
        if (mode >= 2) {
            glBindBuffer(GL_TEXTURE_BUFFER, buffer);
            const unsigned zero = 0;

            glBufferData(GL_TEXTURE_BUFFER, mode == 2 ? 0 : 1, &zero, GL_STATIC_DRAW);
            glTexBuffer(GL_TEXTURE_BUFFER, formats[unit], buffer);
        }
    }
}

// Builds into `shader` a program that sums a float, a signed and an unsigned texel buffer; returns
// whether it built.
bool build_texel_buffer_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "typed incomplete texel buffers",
        R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
uniform samplerBuffer floats;
uniform isamplerBuffer integers;
uniform usamplerBuffer unsigned_integers;
layout(location = 0) out vec4 result;
void main() {
    result = vec4(texelFetch(floats, 0).xyz + vec3(texelFetch(integers, 0).xyz)
                  + vec3(texelFetch(unsigned_integers, 0).xyz), 1);
}
)",
        error
    );
}

// Checks that typed texel buffers unbound, without storage, empty or too small read as zero.
void test_texel_buffer_fallbacks() {
    renderer::Shader shader;
    std::string error;

    CHECK(build_texel_buffer_shader(shader, error));
    renderer::FrameBuffer target;

    CHECK(target.create(1, 1, error));
    unsigned vao = 0;
    unsigned buffer = 0;
    std::array<unsigned, 3> textures{};

    glGenVertexArrays(1, &vao);
    glGenTextures(3, textures.data());
    glGenBuffers(1, &buffer);

    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vao);
    glViewport(0, 0, 1, 1);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    shader.use();

    // The four kinds of missing data, one round each.
    for (unsigned mode = 0; mode < 4; ++mode) {
        bind_texel_buffers(shader, textures, buffer, mode);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = target.read_rgba();

        CHECK((pixels == std::vector<std::uint8_t>{0, 0, 0, 255}));
    }

    // Unbind the buffers, so later tests start from none.
    for (unsigned unit = 0; unit < textures.size(); ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_BUFFER, 0);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
    glDeleteTextures(3, textures.data());
    glDeleteVertexArrays(1, &vao);
    CHECK(glGetError() == GL_NO_ERROR);
}

// ---- Pipelines and descriptor sets by state (R-04, vk-draw-cache) ----

// The states the state-bounce test draws with: each changes one input of a draw's pipeline or of
// its descriptor set from the base state.
enum class Bounce {
    BlendFactor,      // the blend's destination factor
    DepthFunc,        // the depth test's function
    AttributeFormat,  // the format of the tint attribute
    BoundTexture,     // the texture on unit 0
};

// What the state-bounce test draws with: a program that shows its texture times its tint, two
// textures and two tint buffers of different formats, and a 3 by 1 target with depth.
struct BounceFixture {
    // The program that shows its texture times its tint.
    renderer::Shader shader;
    // The 3 by 1 target with depth.
    renderer::FrameBuffer target;
    // The vertex array the draws use.
    unsigned vao = 0;
    std::array<unsigned, 2> textures{};  // White, then blue.
    unsigned byte_tints = 0;             // White as normalised bytes, three vertices.
    unsigned float_tints = 0;            // Green as floats, three vertices.
};

// Sets the base state, then `which`'s state A (`second` false) or B (`second` true).
void set_bounce_state(const BounceFixture& fixture, Bounce which, bool second) {
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    glDepthFunc(GL_ALWAYS);
    glBindBuffer(GL_ARRAY_BUFFER, fixture.byte_tints);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, nullptr);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, fixture.textures[0]);

    // State B of each kind; A is the base.
    if (!second) {
        return;
    }

    // State B changes only its own kind's input.
    switch (which) {
        // Keeps the clear colour instead of writing the draw's.
        case Bounce::BlendFactor:
            glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ZERO, GL_ONE);
            break;
        // Fails every fragment, so the clear colour stays.
        case Bounce::DepthFunc:
            glDepthFunc(GL_NEVER);
            break;
        // Green floats instead of white bytes: another vertex format, so another pipeline.
        case Bounce::AttributeFormat:
            glBindBuffer(GL_ARRAY_BUFFER, fixture.float_tints);
            glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
            break;
        // The blue texture: another descriptor set.
        case Bounce::BoundTexture:
            glBindTexture(GL_TEXTURE_2D, fixture.textures[1]);
            break;
    }
}

// Makes `textures` one texel each, white then blue, sampled without filtering.
void make_bounce_textures(std::array<unsigned, 2>& textures) {
    // One texel each: white, then blue.
    constexpr std::array<std::array<unsigned char, 4>, 2> kTexels = {{
        {255, 255, 255, 255},
        {0, 0, 255, 255},
    }};
    glGenTextures(2, textures.data());

    // Each texture, sampled without filtering.
    for (std::size_t n = 0; n < kTexels.size(); ++n) {
        glBindTexture(GL_TEXTURE_2D, textures[n]);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kTexels[n].data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
}

// Makes the state-bounce fixture's program, textures, buffers and target. False when one fails.
bool make_bounce_fixture(BounceFixture& fixture, std::string& error) {
    const bool built = fixture.shader.build(
        "pipeline and descriptor cache fixture",
        R"(#version 410 core
layout(location = 1) in vec4 tint;
out vec4 v_tint;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    v_tint = tint;
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
uniform sampler2D picture;
in vec4 v_tint;
layout(location = 0) out vec4 result;
void main() {
    result = texture(picture, vec2(0.5)) * v_tint;
}
)",
        error
    );

    // A program or target that cannot be made leaves nothing to draw.
    if (!built || !fixture.target.create(3, 1, error)) {
        return false;
    }

    make_bounce_textures(fixture.textures);

    // The tint of the triangle's three vertices, in two formats.
    constexpr std::array<unsigned char, 12> kByteTints =
        {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    constexpr std::array<float, 12> kFloatTints = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};

    glGenBuffers(1, &fixture.byte_tints);
    glBindBuffer(GL_ARRAY_BUFFER, fixture.byte_tints);
    glBufferData(GL_ARRAY_BUFFER, sizeof kByteTints, kByteTints.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &fixture.float_tints);
    glBindBuffer(GL_ARRAY_BUFFER, fixture.float_tints);
    glBufferData(GL_ARRAY_BUFFER, sizeof kFloatTints, kFloatTints.data(), GL_STATIC_DRAW);
    glGenVertexArrays(1, &fixture.vao);
    glBindVertexArray(fixture.vao);
    glEnableVertexAttribArray(1);

    return true;
}

// Draws the fixture's triangle into pixel `x` of its target.
void draw_bounce_pixel(int x) {
    glViewport(x, 0, 1, 1);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
}

// Tests that two states differing in one input give different pipelines or descriptor sets, and
// that after a bounce A, B, A with no draw between, the draw is A's again: pixel 0 is drawn with
// A, pixel 1 with B, pixel 2 after the bounce, and pixel 2 must be pixel 0, not pixel 1. The
// third draw also makes no pipeline: A's is found, not a new one or B's.
void test_a_state_bounce_draws_the_first_state_again(BounceFixture& fixture, Bounce which) {
    glBindFramebuffer(GL_FRAMEBUFFER, fixture.target.id());
    glBindVertexArray(fixture.vao);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearColor(0.25f, 0.25f, 0.25f, 1.0f);
    glClearDepth(0.5);
    glViewport(0, 0, 3, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    fixture.shader.use();
    glUniform1i(fixture.shader.uniform("picture"), 0);
    set_bounce_state(fixture, which, false);
    draw_bounce_pixel(0);
    set_bounce_state(fixture, which, true);
    draw_bounce_pixel(1);
    set_bounce_state(fixture, which, false);
    set_bounce_state(fixture, which, true);
    set_bounce_state(fixture, which, false);
    const auto before = vk::submission_counters();

    draw_bounce_pixel(2);
    const auto after = vk::submission_counters();
    const std::vector<std::uint8_t> pixels = fixture.target.read_rgba();
    constexpr std::size_t kChannels = 4;

    CHECK(after.pipelines_created == before.pipelines_created);
    CHECK(pixels.size() == 3 * kChannels);

    // A target that did not read back has no pixels to compare.
    if (pixels.size() != 3 * kChannels) {
        return;
    }

    const auto pixel = [&pixels](std::size_t x) {
        return std::vector<std::uint8_t>(
            pixels.begin() + static_cast<std::ptrdiff_t>(x * kChannels),
            pixels.begin() + static_cast<std::ptrdiff_t>((x + 1) * kChannels)
        );
    };
    CHECK(pixel(0) != pixel(1));
    CHECK(pixel(2) == pixel(0));
}

// Draws one triangle with a program made for it into the fixture's target, so that its pipeline
// is made before the fixture's, and returns the program.
renderer::Shader draw_with_an_earlier_program(const BounceFixture& fixture, std::string& error) {
    renderer::Shader earlier;

    CHECK(earlier.build(
        "a program deleted while others' pipelines stay",
        R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
layout(location = 0) out vec4 result;
void main() {
    result = vec4(1.0, 0.0, 1.0, 1.0);
}
)",
        error
    ));
    glBindFramebuffer(GL_FRAMEBUFFER, fixture.target.id());
    glBindVertexArray(fixture.vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    earlier.use();
    draw_bounce_pixel(0);

    return earlier;
}

// Runs the state-bounce test for each kind of state, on a fixture of its own. A program whose
// pipeline was made before the fixture's is deleted halfway: its pipelines go, and the fixture's,
// made after it, must stay usable (the validation layer reports a destroyed one).
void test_state_bounces() {
    BounceFixture fixture;
    std::string error;
    const bool made = make_bounce_fixture(fixture, error);

    CHECK(made);

    // Without the fixture there is nothing to draw.
    if (!made) {
        std::printf("%s\n", error.c_str());
        return;
    }

    renderer::Shader earlier = draw_with_an_earlier_program(fixture, error);

    constexpr std::array<Bounce, 4> kBounces =
        {Bounce::BlendFactor, Bounce::DepthFunc, Bounce::AttributeFormat, Bounce::BoundTexture};

    // Each kind of state.
    for (const Bounce which : kBounces) {
        test_a_state_bounce_draws_the_first_state_again(fixture, which);
    }

    earlier.release();

    // The frames that end before the deleted program's pipelines are destroyed: a frame slot's
    // deferred work runs when the slot comes round again, and the backend has two.
    constexpr int kFramesUntilDestroyed = 3;

    // Each of those frames ended.
    for (int frame = 0; frame < kFramesUntilDestroyed; ++frame) {
        vk::present();
    }

    // Each kind of state again, with the fixture's pipelines as they were made.
    for (const Bounce which : kBounces) {
        test_a_state_bounce_draws_the_first_state_again(fixture, which);
    }

    glDeleteTextures(2, fixture.textures.data());
    glDeleteBuffers(1, &fixture.byte_tints);
    glDeleteBuffers(1, &fixture.float_tints);
    glDeleteVertexArrays(1, &fixture.vao);
    CHECK(glGetError() == GL_NO_ERROR);
}

// ---- The fixed state as dynamic state (R-11, vk-extended-dynamic-state) ----

// The cull and front-face states the fixed-state test draws, one a pixel, in one pass: each
// pixel's triangle winds counter-clockwise, as GL counts it.
struct CullCase {
    bool cull = false;           // GL_CULL_FACE on.
    GLenum cull_face = GL_BACK;  // Which faces it culls.
    GLenum front = GL_CCW;       // Which winding is the front.
};

// Draws the fixed-state test's cases into `target`, one a pixel, cull and front face toggled
// between the draws with no pass between them, and returns the pixels.
std::vector<std::uint8_t> draw_cull_cases(
    const renderer::FrameBuffer& target, const renderer::Shader& shader, unsigned vao
) {
    // clang-format off: one case per row: whether it culls, what, and the front winding.
    constexpr std::array<CullCase, 5> kCases = {{
        {false, GL_BACK, GL_CCW},  // drawn
        {true, GL_BACK, GL_CCW},   // drawn: its front faces the viewer
        {true, GL_BACK, GL_CW},    // culled: its back faces the viewer
        {true, GL_FRONT, GL_CCW},  // culled: its front is culled
        {true, GL_FRONT, GL_CW},   // drawn
    }};
    // clang-format on
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glViewport(0, 0, static_cast<int>(kCases.size()), 1);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    shader.use();

    // Each case into its pixel.
    for (std::size_t n = 0; n < kCases.size(); ++n) {
        const CullCase& c = kCases[n];

        // Culling on or off for this case.
        if (c.cull) {
            glEnable(GL_CULL_FACE);
        } else {
            glDisable(GL_CULL_FACE);
        }

        glCullFace(c.cull_face);
        glFrontFace(c.front);
        glViewport(static_cast<int>(n), 0, 1, 1);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);

    return target.read_rgba();
}

// Draws the fixed-state test's depth and stencil cases into `target`, one a pixel, the states
// toggled between the draws in one pass, and returns the pixels.
std::vector<std::uint8_t> draw_depth_stencil_cases(
    const renderer::FrameBuffer& target, const renderer::Shader& shader, unsigned vao
) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vao);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glClearDepth(1.0);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    shader.use();

    glViewport(0, 0, 1, 1);
    glDepthFunc(GL_ALWAYS);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glViewport(1, 0, 1, 1);
    glDepthFunc(GL_NEVER);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glDepthFunc(GL_ALWAYS);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glViewport(2, 0, 1, 1);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);

    // Write stencil without colour, then require the written value to draw white.
    glViewport(3, 0, 1, 1);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOpSeparate(GL_FRONT_AND_BACK, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilOpSeparate(GL_FRONT_AND_BACK, GL_KEEP, GL_KEEP, GL_KEEP);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);

    // A masked depth write must leave the cleared depth, so equality fails.
    glViewport(4, 0, 1, 1);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_FALSE);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthFunc(GL_EQUAL);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glDisable(GL_DEPTH_TEST);

    return target.read_rgba();
}

// Checks that the dynamic and baked pictures agree, and that a pixel is lit exactly where `drawn`
// says.
void check_fixed_state_pixels(
    const std::vector<std::uint8_t>& dynamic,
    const std::vector<std::uint8_t>& baked,
    const std::array<bool, 5>& drawn
) {
    CHECK(dynamic == baked);
    constexpr std::size_t kChannels = 4;

    CHECK(dynamic.size() == drawn.size() * kChannels);

    // Each case's pixel is white when drawn and black when not.
    for (std::size_t n = 0; n < drawn.size() && dynamic.size() == drawn.size() * kChannels; ++n) {
        CHECK((dynamic[n * kChannels] == 255) == drawn[n]);
    }
}

// Compare baked and dynamic cull, depth and stencil state across draws in one pass.
void test_fixed_state_toggled_in_one_pass() {
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build(
        "fixed-state fixture",
        R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
layout(location = 0) out vec4 result;
void main() {
    result = vec4(1.0, 1.0, 1.0, 1.0);
}
)",
        error
    ));
    renderer::FrameBuffer target;

    CHECK(target.create(5, 1, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    namespace render_opt = renderer::render_opt;
    const bool began = render_opt::enabled(render_opt::Opt::VkExtendedDynamicState);
    const bool libraries = render_opt::enabled(render_opt::Opt::VkPipelineLibrary);

    render_opt::set(render_opt::Opt::VkPipelineLibrary, false);
    const auto before = vk::submission_counters().pipelines_created;

    render_opt::set(render_opt::Opt::VkExtendedDynamicState, true);
    const std::vector<std::uint8_t> dynamic = draw_cull_cases(target, shader, vao);
    const auto dynamic_depth = draw_depth_stencil_cases(target, shader, vao);
    const auto middle = vk::submission_counters().pipelines_created;

    render_opt::set(render_opt::Opt::VkExtendedDynamicState, false);
    const std::vector<std::uint8_t> baked = draw_cull_cases(target, shader, vao);
    const auto baked_depth = draw_depth_stencil_cases(target, shader, vao);
    const auto after = vk::submission_counters().pipelines_created;

    render_opt::set(render_opt::Opt::VkExtendedDynamicState, began);
    render_opt::set(render_opt::Opt::VkPipelineLibrary, libraries);
    check_fixed_state_pixels(dynamic, baked, {true, true, false, false, true});
    check_fixed_state_pixels(dynamic_depth, baked_depth, {true, false, false, true, false});
    CHECK(middle > before);

    // Only with extended dynamic state do the dynamic draws share pipelines the baked ones split.
    if (vk::extended_dynamic_state_supported()) {
        // The baked path creates distinct pipelines for state that the dynamic draws share.
        CHECK(after - middle > middle - before);
    }

    glDeleteVertexArrays(1, &vao);
    CHECK(glGetError() == GL_NO_ERROR);
}

// ---- Descriptor sets that outlive the frame (R-14, vk-persistent-descriptors) ----

// Makes a 1 by 1 texture of `texel` and returns its name.
unsigned one_texel_texture(const std::array<unsigned char, 4>& texel) {
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    return texture;
}

// Draws `texture`, bound to `shader`'s sampler `sampler`, into the 1 by 1 `target`.
void draw_texture_only(
    const renderer::FrameBuffer& target,
    const renderer::Shader& shader,
    unsigned vao,
    unsigned texture,
    const char* sampler
) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, 1, 1);
    shader.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(shader.uniform(sampler), 0);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
}

// Draws `texture` as draw_texture_only does and returns the pixel.
std::vector<std::uint8_t> draw_texture(
    const renderer::FrameBuffer& target,
    const renderer::Shader& shader,
    unsigned vao,
    unsigned texture,
    const char* sampler
) {
    draw_texture_only(target, shader, vao, texture, sampler);

    return target.read_rgba();
}

// Builds into `shader` a program that shows its picture's middle; returns whether it built.
bool build_picture_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "deleted texture fixture",
        R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
uniform sampler2D picture;
layout(location = 0) out vec4 result;
void main() {
    result = texture(picture, vec2(0.5));
}
)",
        error
    );
}

// Builds into `shader` a mesh-material program (the native material path, where the device has
// it) that shows its texture's middle; returns whether it built.
bool build_material_picture_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "deleted material texture fixture",
        R"(#version 410 core
in mat4 model;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1) + vec4(model[0].xyz, 0);
}
)",
        R"(#version 410 core
uniform sampler2D tex_T0;
uniform vec4 material_colour;
layout(location = 0) out vec4 result;
void main() {
    result = texture(tex_T0, vec2(0.5)) * material_colour;
}
)",
        error
    );
}

// Tests that a texture deleted and replaced by a new one, which may get the same Vulkan handles,
// never draws through the old texture's descriptor: each round draws texture A, lets frames pass
// so that A's image and views are destroyed, makes texture B of another colour and draws it, and
// requires B's colour. With `material`, through a material page's texture slots, which are kept
// across frames (vk-material-textures-kept); else through a kept descriptor set (R-14).
void test_a_deleted_texture_is_never_drawn_again(bool material) {
    renderer::Shader shader;
    std::string error;

    // The material path only where the device has it.
    if (material && !vk::gpu_materials_active()) {
        return;
    }

    CHECK(
        material ? build_material_picture_shader(shader, error)
                 : build_picture_shader(shader, error)
    );
    const char* sampler = material ? "tex_T0" : "picture";

    // The material's colour leaves the texture's as it is.
    if (material) {
        shader.use();
        glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
    }

    renderer::FrameBuffer target;

    CHECK(target.create(1, 1, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    constexpr std::array<unsigned char, 4> kRed = {255, 0, 0, 255};
    constexpr std::array<unsigned char, 4> kBlue = {0, 0, 255, 255};

    // The rounds give the driver several chances to hand out a handle again.
    constexpr int kRounds = 8;

    // The frames that end before a deleted texture's image is destroyed: a frame slot's deferred
    // work runs when the slot comes round again, and the backend has two.
    constexpr int kFramesUntilDestroyed = 3;

    // Each round: A drawn, A deleted and destroyed, B made and drawn.
    for (int round = 0; round < kRounds; ++round) {
        const unsigned first = one_texel_texture(kRed);
        const std::uint64_t material_draws = vk::gpu_material_counters().draws;
        const std::vector<std::uint8_t> red = draw_texture(target, shader, vao, first, sampler);

        // The material case really drew through a material page.
        CHECK(!material || vk::gpu_material_counters().draws > material_draws);

        CHECK(red.size() == 4 && red[0] == 255 && red[2] == 0);
        vk::present();
        glDeleteTextures(1, &first);

        // The frames after which A's image and views are gone.
        for (int frame = 0; frame < kFramesUntilDestroyed; ++frame) {
            vk::present();
        }

        const unsigned second = one_texel_texture(kBlue);
        const std::vector<std::uint8_t> blue = draw_texture(target, shader, vao, second, sampler);

        CHECK(blue.size() == 4 && blue[0] == 0 && blue[2] == 255);
        vk::present();
        glDeleteTextures(1, &second);
    }

    glDeleteVertexArrays(1, &vao);
    CHECK(glGetError() == GL_NO_ERROR);
}

// Tests that a material page full of texture slots kept from earlier frames forgets the unused
// ones instead of taking another page: frames draw three sets of textures in turn, each three
// quarters of a page, so a frame slot (there are two) never sees the same set twice running.
// After the first round no material page is made, and the last texture of each set still
// draws in its own colour through a slot given out again.
void test_kept_material_slots_make_room_without_a_new_page() {
    // Without material pages there is nothing to check.
    if (!vk::gpu_materials_active()) {
        return;
    }

    renderer::Shader shader;
    std::string error;

    CHECK(build_material_picture_shader(shader, error));
    shader.use();
    glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
    renderer::FrameBuffer target;

    CHECK(target.create(1, 1, error));
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    const unsigned count = openrac::vk::detail::g->material_texture_capacity / 4 * 3;

    constexpr std::array<std::array<unsigned char, 4>, 3> kColours = {
        {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}}
    };
    std::array<std::vector<unsigned>, 3> sets;

    // Each set has a colour of its own.
    for (std::size_t set = 0; set < sets.size(); ++set) {
        // Every texture is a separate one, so each takes a slot.
        for (unsigned n = 0; n < count; ++n) {
            sets[set].push_back(one_texel_texture(kColours[set]));
        }
    }

    // The first round fills both frame slots' pages; the rounds after it may make no page.
    constexpr int kRounds = 4;

    const auto pages = [] {
        std::size_t count = 0;

        // Both frame slots keep pages of their own.
        for (const auto& frame : openrac::vk::detail::g->frames) {
            count += frame.material_pages.size();
        }

        return count;
    };
    std::size_t made = 0;

    // Each round draws the three sets, a frame each.
    for (int round = 0; round < kRounds; ++round) {
        // The first round is over: its pages are all there may be.
        if (round == 1) {
            made = pages();
        }

        // One frame a set.
        for (std::size_t set = 0; set < sets.size(); ++set) {
            const std::uint64_t material_draws = vk::gpu_material_counters().draws;

            // All but the last are only drawn; the last one's picture is read back.
            for (unsigned n = 0; n + 1 < count; ++n) {
                draw_texture_only(target, shader, vao, sets[set][n], "tex_T0");
            }

            const auto last = draw_texture(target, shader, vao, sets[set].back(), "tex_T0");

            CHECK(last.size() == 4 && last[0] == kColours[set][0] && last[1] == kColours[set][1]);
            // The draws really went through material pages.
            CHECK(vk::gpu_material_counters().draws >= material_draws + count);
            vk::present();
        }
    }

    CHECK(pages() == made);

    // The textures are the test's own.
    for (auto& set : sets) {
        glDeleteTextures(static_cast<int>(set.size()), set.data());
    }

    glDeleteVertexArrays(1, &vao);
    CHECK(glGetError() == GL_NO_ERROR);
}

// Keeps `pixels` as the `reference` on the reference path; on the separate path (`separate`),
// checks that they match it.
void keep_or_compare(
    bool separate, const std::vector<std::uint8_t>& pixels, std::vector<std::uint8_t>& reference
) {
    // The reference path's picture is kept.
    if (!separate) {
        reference = pixels;
    } else {
        CHECK(pixels == reference);
    }
}

// Builds into `shader` a program whose draw integer selects a palette colour in the vertex stage;
// returns whether it built.
bool build_draw_integer_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "separate vertex draw integer",
        R"(#version 410 core
#define OPENRAC_DRAW_INT selected
uniform int selected;
uniform vec4 palette[4];
flat out vec4 colour;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
    colour = palette[selected & 3];
}
)",
        R"(#version 410 core
flat in vec4 colour;
layout(location=0) out vec4 result;
void main() { result = colour; }
)",
        error
    );
}

// Draws one frame of eight one-pixel draws into `target`, each with its own selection, checks its
// uploads (`separate` the separate draw uniform) and pixels, and returns them.
std::vector<std::uint8_t> draw_selection_frame(
    const renderer::Shader& shader, const renderer::FrameBuffer& target, bool separate
) {
    const std::array<int, 8> selections = {0, 1, 2, 3, -1, 0, 0x40000002, 1};

    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    shader.use();
    const std::array<float, 16> palette = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1};

    glUniform4fv(shader.uniform("palette"), 4, palette.data());
    const auto before = vk::submission_counters();

    // Eight draws, each with its own selection, one pixel each.
    for (unsigned i = 0; i < selections.size(); ++i) {
        // From the fifth draw on, palette entry 0 is cyan instead of red.
        if (i == 4) {
            glUniform4f(shader.uniform("palette[0]"), 0, 1, 1, 1);
        }

        glViewport(static_cast<int>(i), 0, 1, 1);
        glUniform1i(shader.uniform("selected"), selections[i]);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    const auto after = vk::submission_counters();

    CHECK(after.uniform_uploads - before.uniform_uploads == (separate ? 2u : 8u));
    const auto pixels = target.read_rgba();

    const std::vector<std::uint8_t> expected = {255, 0,   0,   255, 0,   255, 0,   255,
                                                0,   0,   255, 255, 255, 255, 255, 255,
                                                255, 255, 255, 255, 0,   255, 255, 255,
                                                0,   0,   255, 255, 0,   255, 0,   255};
    CHECK(pixels == expected);

    return pixels;
}

// Many draw integers share a large UBO snapshot; later writes and frames cannot alter earlier
// draws.
void test_separate_draw_uniform(unsigned vao) {
    std::vector<std::uint8_t> reference_pixels;

    // The reference path first, then the separate draw uniform, which must draw the same.
    for (const bool separate : {false, true}) {
        renderer::render_opt::set(renderer::render_opt::Opt::VkDrawUniform, separate);
        renderer::Shader shader;
        std::string error;

        CHECK(build_draw_integer_shader(shader, error));
        renderer::FrameBuffer target;

        CHECK(target.create(8, 1, error));
        glBindVertexArray(vao);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);

        // Two frames, so the second reuses what the first recorded.
        for (unsigned frame = 0; frame < 2; ++frame) {
            const auto pixels = draw_selection_frame(shader, target, separate);

            // The reference frame is kept; the separate path must match it.
            keep_or_compare(separate, pixels, reference_pixels);

            vk::present();
        }
    }

    renderer::render_opt::reset();
    CHECK(vk::submission_counters().validation_errors == 0);
}

// Returns the vertex stage of layout `kind`: a lone integer, one shared with the fragment stage, or
// an array.
std::string draw_layout_vertex(unsigned kind) {
    std::string vertex = "#version 410 core\n#define OPENRAC_DRAW_INT selected\n";

    vertex += kind == 2 ? "uniform int selected[2];\n" : "uniform int selected;\n";
    vertex += "flat out int value;\nvoid main() {\n"
              "vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);\n"
              "gl_Position=vec4(p*2.0-1.0,0,1);\nvalue=";
    vertex += kind == 2 ? "selected[0];}\n" : "selected;}\n";

    return vertex;
}

// Returns the fragment stage of layout `kind`, which reads the integer too for the shared kind.
std::string draw_layout_fragment(unsigned kind) {
    std::string fragment = "#version 410 core\nflat in int value;\n";

    // The second kind reads the integer in the fragment stage too.
    if (kind == 1) {
        fragment += "uniform int selected;\n";
    }

    fragment += "layout(location=0) out vec4 result;\nvoid main(){result=vec4(float((value";
    fragment += kind == 1 ? "+selected)&3)/3.0,0,0,1);}" : ")&3)/3.0,0,0,1);}";

    return fragment;
}

// Builds `shader` and `target`, draws four one-pixel draws of layout `kind` (`separate` the
// separate draw uniform), checks their uploads and pixels, and returns them.
std::vector<std::uint8_t> draw_layout_pixels(
    renderer::Shader& shader,
    renderer::FrameBuffer& target,
    unsigned vao,
    unsigned kind,
    bool separate
) {
    std::string error;

    CHECK(shader.build(
        "draw uniform layouts", draw_layout_vertex(kind), draw_layout_fragment(kind), error
    ));
    CHECK(target.create(4, 1, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glBindVertexArray(vao);
    shader.use();
    const auto before = vk::submission_counters();

    // Four draws, one a pixel, each selecting its own value.
    for (int i = 0; i < 4; ++i) {
        glViewport(i, 0, 1, 1);
        glUniform1i(shader.uniform("selected"), i);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    const auto after = vk::submission_counters();

    CHECK(after.uniform_uploads - before.uniform_uploads == (separate && kind == 0 ? 0u : 4u));
    const auto pixels = target.read_rgba();

    // Each pixel's red is its value, doubled for the shared kind, in steps of 85.
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(pixels[std::size_t{i} * 4] == ((kind == 1 ? i * 2 : i) & 3) * 85);
        CHECK(pixels[i * 4 + 3] == 255);
    }

    return pixels;
}

// No UBO is needed for a lone draw integer; shared-stage integers and arrays keep the old path.
void test_draw_uniform_layouts(unsigned vao) {
    // Three kinds: a lone vertex integer, one shared with the fragment stage, and an array.
    for (unsigned kind = 0; kind < 3; ++kind) {
        std::vector<std::uint8_t> reference;

        // The reference path first, then the separate draw uniform.
        for (const bool separate : {false, true}) {
            renderer::render_opt::set(renderer::render_opt::Opt::VkDrawUniform, separate);
            renderer::Shader shader;
            renderer::FrameBuffer target;
            const auto pixels = draw_layout_pixels(shader, target, vao, kind, separate);

            // The reference picture is kept; the separate path must match it.
            keep_or_compare(separate, pixels, reference);

            vk::present();
        }
    }

    renderer::render_opt::reset();
    CHECK(vk::submission_counters().validation_errors == 0);
}

// One draw's mode constants: its side, its tint and its count.
struct ModeDraw {
    int side;  // the `side` constant
    int tint;  // the `tint` constant
    int many;  // the `many` constant
};

// Draws each of `draws` with `shader` into its own pixel of `target`.
void draw_mode_frame(
    const renderer::Shader& shader,
    const renderer::FrameBuffer& target,
    const std::array<ModeDraw, 8>& draws
) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    shader.use();
    glUniform1f(shader.uniform("shade"), 128.0f / 255.0f);

    // Each draw in its own pixel.
    for (unsigned i = 0; i < draws.size(); ++i) {
        glViewport(static_cast<int>(i), 0, 1, 1);
        glUniform1i(shader.uniform("side"), draws[i].side);
        glUniform1i(shader.uniform("tint"), draws[i].tint);
        glUniform1i(shader.uniform("many"), draws[i].many);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }
}

// Builds into `shader` a program whose side, tint and count are mode constants; returns whether
// it built.
bool build_mode_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "mode constants",
        R"(#version 410 core
// openrac_mode: side unused
uniform int side;
uniform int unused;
flat out vec4 colour;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
    colour = side != 0 ? vec4(1, 0, 0, 1) : vec4(0, 0, 1, 1);
}
)",
        R"(#version 410 core
// openrac_mode: tint, side, many
uniform int tint;
uniform int side;
uniform int many;
uniform float shade;
flat in vec4 colour;
layout(location=0) out vec4 result;
void main() {
    result = colour;
    if (tint == 1) {
        result.g = shade;
    } else if (tint == 2 && side != 0) {
        result.g = 1.0;
    }
    result.a = float(many & 7) / 7.0;
}
)",
        error
    );
}

// Tests exact feature variants, repeated-key reuse and more than four values without a generic
// pipeline.
void test_mode_constants(unsigned vao) {
    using renderer::render_opt::Opt;
    const bool libraries = renderer::render_opt::enabled(Opt::VkPipelineLibrary);

    renderer::render_opt::set(Opt::VkPipelineLibrary, false);
    renderer::Shader shader;
    std::string error;

    CHECK(build_mode_shader(shader, error));
    // Their GL names stay, whatever the backend calls them.
    CHECK(shader.uniform("side") >= 0 && shader.uniform("tint") >= 0);
    CHECK(shader.uniform("many") >= 0);
    renderer::FrameBuffer target;

    CHECK(target.create(8, 1, error));
    glBindVertexArray(vao);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);

    // Six ordinary values and INT_MAX must all remain exact variants.
    const std::array<ModeDraw, 8> draws = {
        {{0, 0, 7},
         {1, 0, 6},
         {0, 1, 5},
         {1, 1, 4},
         {0, 2, 3},
         {1, 2, 2},
         {1, 0, 7},
         {0, 1, 2147483647}}
    };
    const std::vector<std::uint8_t> expected = {0,   0,   255, 255, 255, 0,   0, 219, 0,   128, 255,
                                                182, 255, 128, 0,   146, 0,   0, 255, 109, 255, 255,
                                                0,   73,  255, 0,   0,   255, 0, 128, 255, 255};
    const auto before = vk::submission_counters();

    // Each first-use key creates one exact variant; subsequent frames reuse every key.
    for (unsigned frame = 0; frame < 3; ++frame) {
        draw_mode_frame(shader, target, draws);
        const auto pixels = target.read_rgba();

        CHECK(pixels == expected);
        const auto current = vk::submission_counters();

        CHECK(current.mode_pipelines - before.mode_pipelines == draws.size());
        CHECK(current.pipelines_created - before.pipelines_created == draws.size());
        vk::present();
        vk::wait_for_pipeline_prewarm();
    }

    const auto after = vk::submission_counters();

    CHECK(after.mode_pipelines - before.mode_pipelines == draws.size());
    renderer::render_opt::set(Opt::VkPipelineLibrary, libraries);
    CHECK(vk::submission_counters().validation_errors == 0);
}

// The program uniform snapshots are checked with, as its glUniform1ui pointer reaches it.

// The objects the snapshot, timing and rollover checks draw with, and the values they upload.
struct SnapshotFixture {
    // The program whose colour sums every uniform kind.
    renderer::Shader shader;
    // The 5 by 1 target, one pixel a draw.
    renderer::FrameBuffer frame;
    // The vertex array the draws use.
    unsigned vao = 0;
    // A white texture, then a green one.
    std::array<unsigned, 2> textures{};
    // The backend's glUniform1ui.
    // Whether uniform reuse is off (OPENRAC_VK_UNIFORM_REUSE_OFF), the reference path.
    bool reference = false;
    // Two matrices, as uploaded.
    std::array<float, 32> matrices{};
    // The two vec4 values uploaded.
    std::array<float, 8> values{9, 0, 0, 0, 10, 0, 0, 0};
};

// Builds into `shader` the snapshot program, which reads a uniform of every kind; returns whether
// it built.
bool build_snapshot_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "uniform snapshot fixture",
        R"(#version 410 core

void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
uniform sampler2D tex_T0;
uniform int control;
uniform uint unsigned_control;
uniform float scalar;
uniform vec2 pair_value;
uniform vec3 triple;
uniform vec4 colour;
uniform vec4 values[2];
uniform mat4 matrices[2];
layout(location = 0) out vec4 result;

void main() {
    float checksum = float(control) + float(unsigned_control) + scalar + pair_value.x + pair_value.y
                     + triple.x + triple.y + triple.z + values[0].x + values[1].x
                     + matrices[0][1][0] + matrices[1][0][1];
    result = vec4(texture(tex_T0, vec2(0.5)).rgb * colour.rgb + checksum * 0.001, 1);
}
)",
        error
    );
}

// Returns a white texture and a green one, one texel each, sampled without filtering.
std::array<unsigned, 2> make_white_and_green() {
    std::array<unsigned, 2> textures{};

    glGenTextures(2, textures.data());

    // A white texture and a green one.
    for (unsigned i = 0; i < 2; ++i) {
        const std::array<unsigned char, 4> texel{
            static_cast<unsigned char>(i ? 0 : 255),
            255,
            static_cast<unsigned char>(i ? 0 : 255),
            255
        };
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }

    return textures;
}

// Returns two identity matrices, with 11 and 12 off their diagonals.
std::array<float, 32> two_matrices() {
    std::array<float, 32> matrices{};

    // Two identity matrices.
    for (unsigned i = 0; i < 2; ++i) {
        // Each diagonal element of the matrix.
        for (unsigned j = 0; j < 4; ++j) {
            matrices[i * 16 + j * 5] = 1;
        }
    }

    matrices[4] = 11;
    matrices[17] = 12;

    return matrices;
}

// Uses the snapshot program and uploads every uniform, the colour's red `red`.
void set_constants(const SnapshotFixture& f, float red) {
    f.shader.use();
    glUniform1i(f.shader.uniform("tex_T0"), 0);
    glUniform1i(f.shader.uniform("control"), 1);
    glUniform1ui(f.shader.uniform("unsigned_control"), 2);
    glUniform1f(f.shader.uniform("scalar"), 3);
    glUniform2f(f.shader.uniform("pair_value"), 4, 5);
    glUniform3f(f.shader.uniform("triple"), 6, 7, 8);
    glUniform4f(f.shader.uniform("colour"), red, 0.25f, 0.125f, 1);
    glUniform4fv(f.shader.uniform("values"), 2, f.values.data());
    glUniformMatrix4fv(f.shader.uniform("matrices"), 2, GL_FALSE, f.matrices.data());
    // Ignored locations must remain ignored across the entire array.
    glUniform4fv(-1, 2, f.values.data());
    glUniformMatrix4fv(-1, 2, GL_FALSE, f.matrices.data());
}

// Binds the fixture's target and vertex array, with depth, blending, culling and scissor off.
void setup_draws(const SnapshotFixture& f) {
    glBindFramebuffer(GL_FRAMEBUFFER, f.frame.id());
    glBindVertexArray(f.vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glActiveTexture(GL_TEXTURE0);
}

// Returns the red that draw `i` of a snapshot round leaves.
float expected_red(unsigned i) {
    // The fourth draw samples the green texture.
    if (i == 3) {
        return 0.078f;
    }

    // The third draw's constants have the lower red.
    if (i == 2) {
        return 0.328f;
    }

    return 0.578f;
}

// Checks that each of the five pixels of a snapshot round follows its draw's constants and texture.
void check_snapshot_pixels(const std::vector<std::uint8_t>& pixels) {
    CHECK(pixels.size() == 20);

    // Each pixel's red and blue follow its draw's constants and texture.
    for (unsigned i = 0; i < 5 && pixels.size() == 20; ++i) {
        const float red = expected_red(i);
        const float blue = i == 3 ? 0.078f : 0.203f;

        CHECK(std::abs(float(pixels[std::size_t{i} * 4]) / 255 - red) < 0.006f);
        CHECK(std::abs(float(pixels[i * 4 + 1]) / 255 - 0.328f) < 0.006f);
        CHECK(std::abs(float(pixels[i * 4 + 2]) / 255 - blue) < 0.006f);
    }
}

// Draws one snapshot round of five draws and checks its uploads, descriptor sets and pixels;
// returns the pixels.
std::vector<std::uint8_t> draw_snapshot_round(const SnapshotFixture& f) {
    setup_draws(f);
    const auto before = vk::submission_counters();

    // Five draws, one a pixel, each with its own constants and texture.
    for (unsigned i = 0; i < 5; ++i) {
        set_constants(f, i == 2 || i == 3 ? 0.25f : 0.5f);
        glBindTexture(GL_TEXTURE_2D, f.textures[i == 3 ? 1 : 0]);
        glViewport(static_cast<int>(i), 0, 1, 1);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    const auto after = vk::submission_counters();

    CHECK(after.uniform_uploads - before.uniform_uploads == (f.reference ? 5u : 3u));
    // Two sets for the two textures; with vk-persistent-descriptors (R-14) a later round may
    // find them kept from an earlier one and make none.
    const auto made = after.descriptor_sets - before.descriptor_sets;

    const bool kept =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkPersistentDescriptors);
    CHECK(f.reference ? made == 5u : (kept ? made <= 2u : made == 2u));
    const auto pixels = f.frame.read_rgba();

    check_snapshot_pixels(pixels);

    return pixels;
}

// Read back only after recording every value/texture change: earlier draws
// must retain immutable constants and bindings. Repeat through frame-slot reuse.
void test_snapshot_rounds(const SnapshotFixture& f, test::GlContext& context) {
    // Four rounds, so frame slots are reused.
    for (unsigned round = 0; round < 4; ++round) {
        const auto pixels = draw_snapshot_round(f);

        // Readback flushes and restarts command recording in the same frame.
        // Rebinding a cached descriptor must still work afterwards.
        setup_draws(f);
        set_constants(f, 0.5f);
        glBindTexture(GL_TEXTURE_2D, f.textures[0]);
        glViewport(0, 0, 1, 1);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        CHECK(f.frame.read_rgba() == pixels);
        context.window().swap();
    }
}

// Warmed CPU recording fixture. This measures submission, not game FPS.
void time_submission(const SnapshotFixture& f, test::GlContext& context) {
    std::uint64_t uploads = 0;
    std::uint64_t sets = 0;
    std::uint64_t bytes = 0;
    std::uint64_t skipped = 0;
    double milliseconds = 0;
    constexpr unsigned kRounds = 12;
    constexpr unsigned kDraws = 1024;

    // Twelve timed rounds of many draws.
    for (unsigned round = 0; round < kRounds; ++round) {
        setup_draws(f);
        glViewport(0, 0, 5, 1);
        const auto before = vk::submission_counters();
        const auto start = std::chrono::steady_clock::now();

        // The constants change every 8 draws and the texture every 16.
        for (unsigned i = 0; i < kDraws; ++i) {
            set_constants(f, (i / 8) % 2 ? 0.25f : 0.5f);
            glBindTexture(GL_TEXTURE_2D, f.textures[(i / 16) % 2]);
            openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        }

        const auto elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        const auto after = vk::submission_counters();

        // The first two rounds warm up and are not counted.
        if (round >= 2) {
            milliseconds += elapsed;
            uploads += after.uniform_uploads - before.uniform_uploads;
            sets += after.descriptor_sets - before.descriptor_sets;
            bytes += after.uniform_upload_bytes - before.uniform_upload_bytes;
            skipped += after.uniform_writes_skipped - before.uniform_writes_skipped;
        }

        context.window().swap();
    }

    std::printf(
        "submission reference=%d draws=%u cpu_ms=%.3f uploads=%llu upload_bytes=%llu "
        "descriptor_sets=%llu skipped_writes=%llu\n",
        f.reference ? 1 : 0,
        kDraws * (kRounds - 2),
        milliseconds,
        static_cast<unsigned long long>(uploads),
        static_cast<unsigned long long>(bytes),
        static_cast<unsigned long long>(sets),
        static_cast<unsigned long long>(skipped)
    );
}

// Builds into `shader` a program that shows the payload entry its draw selects; returns whether it
// built.
bool build_rollover_shader(renderer::Shader& shader, std::string& error) {
    return shader.build(
        "uniform ring rollover",
        R"(#version 410 core

void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)",
        R"(#version 410 core
uniform int selected;
uniform vec4 payload[512];
layout(location = 0) out vec4 result;

void main() {
    result = payload[selected];
}
)",
        error
    );
}

// The 512 colours the rollover draws select from, four floats each.
using Payload = std::array<float, std::size_t{512} * 4>;

// Returns 512 colours, each channel cycling at its own rate.
Payload make_payload() {
    Payload payload{};

    // 512 colours, each channel cycling at its own rate.
    for (unsigned i = 0; i < 512; ++i) {
        payload[std::size_t{i} * 4] = float(i % 7) / 8;
        payload[i * 4 + 1] = float(i % 5) / 8;
        payload[i * 4 + 2] = float(i % 3) / 4;
        payload[i * 4 + 3] = 1;
    }

    return payload;
}

// Checks that pixel `x` of `pixels` is the payload entry the last five draws wrapped into.
void check_rolled_pixel(
    const std::vector<std::uint8_t>& pixels, const Payload& payload, unsigned x
) {
    const auto at = (1195 + x) % 512;

    // Each channel within a little more than one 8-bit step.
    for (unsigned c = 0; c < 4; ++c) {
        CHECK(std::abs(float(pixels[x * 4 + c]) / 255 - payload[std::size_t{at} * 4 + c]) < 0.006f);
    }
}

// Force the default-uniform ring across its 8 MiB chunk boundary. A new
// backing buffer needs a new descriptor; old draws must keep the old one.
void test_ring_rollover(const SnapshotFixture& f, renderer::Shader& rollover, std::string& error) {
    CHECK(build_rollover_shader(rollover, error));
    const Payload payload = make_payload();

    setup_draws(f);
    rollover.use();
    glUniform4fv(rollover.uniform("payload"), 512, payload.data());
    const auto before_rollover = vk::submission_counters();

    // 1200 draws through 512 selections, enough to cross the ring's chunk.
    for (unsigned i = 0; i < 1200; ++i) {
        glUniform1i(rollover.uniform("selected"), static_cast<int>(i % 512));
        glViewport(static_cast<int>(i % 5), 0, 1, 1);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    const auto after_rollover = vk::submission_counters();

    // Off the reference path, each new chunk takes a new set, but only a few.
    if (!f.reference) {
        CHECK(after_rollover.descriptor_sets - before_rollover.descriptor_sets >= 2);
        CHECK(after_rollover.descriptor_sets - before_rollover.descriptor_sets <= 4);
    }

    const auto rolled_pixels = f.frame.read_rgba();

    CHECK(rolled_pixels.size() == 20);

    // The last five draws, one a pixel, wrapped into the payload.
    for (unsigned x = 0; x < 5 && rolled_pixels.size() == 20; ++x) {
        check_rolled_pixel(rolled_pixels, payload, x);
    }
}

}  // namespace

// Opens a Vulkan context, runs the uniform snapshot checks, the reuse rounds and their timing, the
// ring's rollover, then the other tests.
int main() {
    test::GlContext context;
    std::string error;

    // Without Vulkan there is no snapshot to test, so the test is skipped.
    if (!context.open(error) || !vk::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return test::kSkip;
    }

    SnapshotFixture f;

    // Without the fixture's program nothing else can be drawn.
    if (!build_snapshot_shader(f.shader, error)) {
        std::printf("%s\n", error.c_str());
        return 1;
    }

    // Without the target nothing can be read back.
    if (!f.frame.create(5, 1, error)) {
        std::printf("%s\n", error.c_str());
        return 1;
    }

    glGenVertexArrays(1, &f.vao);
    f.textures = make_white_and_green();
    const auto* off = std::getenv("OPENRAC_VK_UNIFORM_REUSE_OFF");

    f.reference = off != nullptr;
    f.matrices = two_matrices();
    test_snapshot_rounds(f, context);
    time_submission(f, context);
    renderer::Shader rollover;

    test_ring_rollover(f, rollover, error);
    CHECK(glGetError() == GL_NO_ERROR);
    test_pipeline_state_changes(f.vao);
    test_bindless_upscaled_colours(f.vao, f.reference);
    test_material_optical_records(f.vao, f.reference);
    test_separate_draw_uniform(f.vao);
    test_draw_uniform_layouts(f.vao);
    test_mode_constants(f.vao);
    glDeleteTextures(2, f.textures.data());
    glDeleteVertexArrays(1, &f.vao);
    test_texel_buffer_fallbacks();
    test_state_bounces();
    test_fixed_state_toggled_in_one_pass();
    test_a_deleted_texture_is_never_drawn_again(false);
    test_a_deleted_texture_is_never_drawn_again(true);
    test_kept_material_slots_make_room_without_a_new_page();

    return test::result();
}
