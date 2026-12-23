// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D shader's area filter (direct.frag, area_filter) against the exact mean of the texels under
// each pixel, worked out on the CPU: a texture pack's picture drawn smaller than it is.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "check.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer_gl_context.h"
#include "renderer_shaders.h"
#include "tests/graph_fixture.h"
using namespace openrac;
using namespace openrac::gl;
using openrac::renderer::FrameBuffer;
using openrac::renderer::Shader;

namespace {

// The side of the picture, in texels.
constexpr int kSide = 96;

// A full-screen triangle with the outputs direct.frag reads.
constexpr const char* kVertex = R"(#version 410 core
out vec3 v_stq;
out vec4 v_colour;
out float v_colour_w;
out float v_fog;
void main() {
 vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
 gl_Position=vec4(p*2.0-1.0,0,1);
 v_stq=vec3(p,1); v_colour=vec4(128); v_colour_w=1.0; v_fog=0.0;
})";

// Returns a noise picture, opaque unless `see_through`.
std::vector<std::uint8_t> noise(bool see_through) {
    std::vector<std::uint8_t> pixels(std::size_t{kSide} * kSide * 4);
    std::uint32_t state = 1;

    // Each byte from a linear congruential generator (Numerical Recipes' constants).
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        // Every fourth byte is an alpha.
        pixels[i] = i % 4 == 3 && !see_through ? 255 : static_cast<std::uint8_t>(state >> 24);
    }

    return pixels;
}

// Returns the mean of channel `c` over the texels under pixel (`x`, `y`) of a `side` wide output.
double mean(const std::vector<std::uint8_t>& pixels, int side, int x, int y, std::size_t c) {
    const double width = static_cast<double>(kSide) / side;
    double sum = 0.0;

    // Each texel row the pixel touches.
    for (int v = static_cast<int>(y * width); v < kSide && v < (y + 1) * width; ++v) {
        const double tall = std::min((y + 1) * width, v + 1.0) - std::max(y * width, v * 1.0);

        // Each texel of the row the pixel touches.
        for (int u = static_cast<int>(x * width); u < kSide && u < (x + 1) * width; ++u) {
            const double wide = std::min((x + 1) * width, u + 1.0) - std::max(x * width, u * 1.0);
            const std::size_t texel = static_cast<std::size_t>(v) * kSide + u;

            sum += pixels[texel * 4 + c] * tall * wide;
        }
    }

    return sum / (width * width);
}

// One way the picture is drawn.
struct Draw {
    const char* name;     // for the messages
    bool see_through;     // the picture's alpha is noise too, else it is opaque
    bool by_alpha;        // its colours count by their alpha, as in a blended draw
    std::size_t channel;  // the channel checked: 0 red, 3 alpha
    int levels;           // the mip levels the shader is told of
    int least;            // the smallest output checked
};

constexpr Draw kDraws[] = {
    // 96 texels down to 1 is seven levels.
    {"opaque colour", false, true, 0, 7, 12},
    {"see-through alpha", true, true, 3, 7, 12},
    // An unblended draw shows the colour under a clear alpha.
    {"unblended colour", true, false, 0, 7, 12},
    // A pack's blocks may have one level: exact down to four texels a pixel.
    {"one level", false, true, 0, 1, 24},
};

// Draws the picture `pixels`, held by `texture`, into `side` x `side` pixels as `draw` says and
// checks each against the mean.
void test_size(
    Shader& shader,
    unsigned texture,
    const std::vector<std::uint8_t>& pixels,
    int side,
    const Draw& draw
) {
    FrameBuffer frame;
    std::string error;

    CHECK(frame.create(side, side, error));
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, side, side);
    // Making the frame binds its own textures.
    glBindTexture(GL_TEXTURE_2D, texture);
    shader.use();
    glUniform1i(shader.uniform("textured"), 1);
    glUniform1i(shader.uniform("tcc"), 1);
    glUniform1i(shader.uniform("tfx"), 1);  // decal: the texture's own colour and alpha
    glUniform1f(shader.uniform("tex_alpha_scale"), 0.5f);
    glUniform1i(shader.uniform("area_filter"), draw.levels);
    glUniform1i(shader.uniform("area_by_alpha"), draw.by_alpha ? 1 : 0);
    test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const std::vector<unsigned char> drawn = frame.read_rgba();
    const bool alpha = draw.channel == 3;
    // Alpha 255 comes out as 127.5 / 128 of full.
    const double scale = alpha ? 255.0 / 256.0 : 1.0;
    double worst = 0.0;

    // Each pixel of the output.
    for (int y = 0; y < side; ++y) {
        // Each pixel of the row.
        for (int x = 0; x < side; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y) * side + x;
            // The frame is read from its top row, the picture starts at the bottom one.
            const double wanted = mean(pixels, side, x, side - 1 - y, draw.channel) * scale;

            worst = std::max(worst, std::abs(wanted - drawn[pixel * 4 + draw.channel]));
        }
    }

    std::printf("area filter, %s, %d to %d: worst error %.2f/255\n", draw.name, kSide, side, worst);
    // The GPU places a bilinear tap to 1/256 of a texel, and each byte is rounded.
    CHECK(worst <= 3.0);
}

// Opens a context, builds the shader and runs every check. Returns the exit code.
int run() {
    test::GlContext context;
    std::string error;

    // Without a graphics context there is nothing to draw; ctest counts the run as skipped.
    if (!context.open(error, 640, 480)) {
        std::puts(error.c_str());
        return test::kSkip;
    }

    Shader shader;

    // A shader that does not build has nothing to compare; its error is printed.
    if (!shader.build("direct", kVertex, renderer::shaders::direct_frag, error)) {
        std::puts(error.c_str());
        return 1;
    }

    unsigned vertex_array = 0;
    unsigned texture = 0;

    glGenVertexArrays(1, &vertex_array);
    glBindVertexArray(vertex_array);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);

    // Each way the picture is drawn.
    for (const Draw& draw : kDraws) {
        const std::vector<std::uint8_t> pixels = noise(draw.see_through);

        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, kSide, kSide, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenerateMipmap(GL_TEXTURE_2D);

        // One, 1.66, 2.4, 3.2 and 4 texels a pixel, and 8 (from the first mip level).
        for (const int side : {96, 58, 40, 30, 24, 12}) {
            // A smaller output needs levels this draw does not have.
            if (side >= draw.least) {
                test_size(shader, texture, pixels, side, draw);
            }
        }
    }

    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vertex_array);

    return test::result();
}

}  // namespace

int main() {
    // A failure outside the checks is printed and fails the test.
    try {
        return run();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "%s\n", failure.what());
        return 1;
    }
}
