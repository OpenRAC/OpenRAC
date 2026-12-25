// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws through polaris/gpu on a real device: constants, textures, blending, the part drawn into,
// that a pass changes nothing for the code around it, and copies. Skips without a device.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/program.h"
#include "polaris/gpu/target.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/renderer_gl_context.h"

using namespace openrac;
using namespace openrac::renderer;

namespace {

constexpr int kSize = 8;  // Pixels across and down.

using Pixel = std::array<std::uint8_t, 4>;

// A strip of four corners, so that both topologies are drawn: three vertices cover half of it.
constexpr const char* kVertex = R"glsl(#version 410 core
void main() {
    gl_Position = vec4(gl_VertexID % 2 * 2 - 1, gl_VertexID / 2 * 2 - 1, 0.0, 1.0);
}
)glsl";

constexpr const char* kFragment = R"glsl(#version 410 core
uniform sampler2D tex_T0;
uniform float share;
uniform vec3 tint;
uniform vec4 pair[2];
out vec4 colour;
void main() {
    vec3 read = texelFetch(tex_T0, ivec2(0), 0).rgb * share;
    colour = vec4(read + tint + pair[0].rgb + pair[1].rgb, 1.0);
}
)glsl";

// The fragment shader's constants. `share` and `tint` do not touch in the shader's block.
struct Constants {
    float share = 0.0f;
    std::array<float, 3> tint{};
    std::array<float, 8> pair{};
};

constexpr std::array kConstants{
    OPENRAC_GPU_CONSTANT(Constants, share),
    OPENRAC_GPU_CONSTANT(Constants, tint),
    OPENRAC_GPU_CONSTANT(Constants, pair),
};

// Returns the pixel `x`, `y` from the top left of `target`.
Pixel pixel(const FrameBuffer& target, int x, int y) {
    const std::vector<std::uint8_t> rgba = target.read_rgba();
    const std::size_t at = (static_cast<std::size_t>(y) * kSize + static_cast<std::size_t>(x)) * 4;

    return {rgba[at], rgba[at + 1], rgba[at + 2], rgba[at + 3]};
}

// A constants struct that does not match its shader is refused, not drawn with.
void test_wrong_constants() {
    constexpr std::array kUnknown{gpu::Constant{"no_such_uniform", 0, sizeof(float)}};
    constexpr std::array kWrongSize{gpu::Constant{"tint", 0, sizeof(float)}};
    gpu::Program program;
    std::string error;

    CHECK(!program.build({"unknown", kVertex, kFragment, kUnknown}, error));
    CHECK(!program);
    CHECK(!program.build({"wrong size", kVertex, kFragment, kWrongSize}, error));
    CHECK(!program);
}

// The draws of the test: a quad of the program over `target`.
class Quads {
public:
    // Takes the program and the texture it reads.
    Quads(const gpu::Program& program, unsigned texture) : m_program(program), m_texture(texture) {}

    // Draws one quad, `mix` saying how, into `viewport` of `target`.
    void draw(
        const FrameBuffer& target,
        const Constants& constants,
        gpu::Draw mix = {},
        std::optional<gpu::Rect> viewport = {}
    ) const {
        mix.program = &m_program;
        mix.constants = gpu::constants_of(constants);
        mix.textures = {&m_texture, 1};
        mix.topology = gpu::Topology::TriangleStrip;
        mix.count = 4;
        gpu::draw_pass(
            {.name = "test quad", .target = {target.id(), kSize, kSize}, .viewport = viewport},
            {&mix, 1}
        );
    }

private:
    const gpu::Program& m_program;
    unsigned m_texture;
};

// Constants, the texture, both blends and the viewport each show in the picture.
void test_draws(const Quads& quads, const FrameBuffer& target) {
    // The source's colour is (1, 0, 0): a fifth of it, and a fifth from each constant.
    Constants constants{.share = 0.2f, .tint = {0.0f, 0.2f, 0.0f}};

    constants.pair[2] = 0.2f;
    constants.pair[4] = 0.2f;
    gpu::clear({target.id(), kSize, kSize}, {0.0f, 0.0f, 0.0f, 1.0f});
    CHECK((pixel(target, 0, 0) == Pixel{0, 0, 0, 255}));
    quads.draw(target, constants);
    CHECK((pixel(target, 0, 0) == Pixel{102, 51, 51, 255}));
    CHECK((pixel(target, kSize - 1, kSize - 1) == Pixel{102, 51, 51, 255}));

    // A quarter of white over what is there, into the bottom left corner alone.
    const gpu::Draw ease{
        .blend =
            {gpu::Factor::ConstantAlpha,
             gpu::Factor::OneMinusConstantAlpha,
             gpu::Factor::One,
             gpu::Factor::Zero},
        .blend_constant = 0.25f,
    };

    gpu::clear({target.id(), kSize, kSize}, {0.0f, 0.0f, 0.0f, 1.0f});
    quads.draw(target, {.tint = {1.0f, 1.0f, 1.0f}}, ease, gpu::Rect{0, 0, kSize / 2, kSize / 2});
    CHECK((pixel(target, 0, kSize - 1) == Pixel{64, 64, 64, 255}));
    CHECK((pixel(target, 0, 0) == Pixel{0, 0, 0, 255}));
    CHECK((pixel(target, kSize - 1, kSize - 1) == Pixel{0, 0, 0, 255}));
}

// A pass between a renderer's own calls leaves the state that renderer set.
void test_state_kept(const Quads& quads, const FrameBuffer& target, const FrameBuffer& other) {
    using namespace openrac::gl;

    glBindFramebuffer(GL_FRAMEBUFFER, other.id());
    glViewport(1, 2, 3, 4);
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    quads.draw(target, {.tint = {1.0f, 0.0f, 0.0f}});
    glClear(GL_COLOR_BUFFER_BIT);

    CHECK((pixel(other, 0, 0) == Pixel{0, 255, 0, 255}));
    CHECK((pixel(target, 0, 0) == Pixel{255, 0, 0, 255}));
    std::array<GLint, 4> viewport{};

    glGetIntegerv(GL_VIEWPORT, viewport.data());
    CHECK((viewport == std::array<GLint, 4>{1, 2, 3, 4}));
}

// A copy into a framebuffer with several samples a pixel fills them all, whatever framebuffer is
// drawn into at the time.
void test_copy_into_samples(const FrameBuffer& source, const FrameBuffer& other) {
    // A device without anti-aliasing has no such framebuffer.
    if (FrameBuffer::max_samples() < 2) {
        return;
    }

    constexpr gpu::Rect kWhole{.width = kSize, .height = kSize};
    FrameBuffer samples;
    std::string error;

    CHECK(samples.create(kSize, kSize, error, FrameBuffer::max_samples()));
    gpu::clear({source.id(), kSize, kSize}, {0.0f, 0.0f, 1.0f, 1.0f});
    gpu::set_target({other.id(), kSize, kSize});
    gpu::copy({source.id(), samples.id(), kWhole, kWhole});

    CHECK((pixel(samples, 0, 0) == Pixel{0, 0, 255, 255}));
    CHECK((pixel(samples, kSize - 1, kSize - 1) == Pixel{0, 0, 255, 255}));
    samples.release();
}

}  // namespace

// Opens a device and runs the checks on two small targets.
int main() {
    test::GlContext context;
    std::string error;

    // No device to draw with: nothing to test here.
    if (!context.open(error)) {
        std::printf("SKIP: no context: %s\n", error.c_str());
        return test::kSkip;
    }

    test_wrong_constants();
    FrameBuffer source;
    FrameBuffer target;
    gpu::Program program;

    CHECK(source.create_colour(kSize, kSize, error));
    CHECK(target.create_colour(kSize, kSize, error));
    CHECK(program.build({"test", kVertex, kFragment, kConstants}, error));
    gpu::clear({source.id(), kSize, kSize}, {1.0f, 0.0f, 0.0f, 1.0f});
    const Quads quads(program, source.colour_texture());

    test_draws(quads, target);
    test_state_kept(quads, target, source);
    test_copy_into_samples(source, target);
    program.release();
    source.release();
    target.release();

    return test::result();
}
