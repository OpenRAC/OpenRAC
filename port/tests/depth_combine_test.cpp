// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Compares shadow combination against arithmetic and the original barriers, including exact R32F samples.
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "polaris/backends/vulkan/passes/native_compute.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/core/shader.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

namespace {
// A vertex shader that draws one triangle over the whole target.
constexpr auto kVertex = R"(#version 410 core
void main(){ vec2 p=vec2((gl_VertexID<<1)&2, gl_VertexID&2); gl_Position=vec4(p*2.-1.,0.,1.); }
)";
// A fragment shader that shows the sampled depth, or with compare_mode black where it equals the
// reference.
constexpr auto kFragment = R"(#version 410 core
uniform sampler2D depth;
uniform sampler2D reference_depth;
uniform int compare_mode;
out vec4 colour;
void main(){
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    float value=texelFetch(depth,pixel,0).r;
    if(compare_mode!=0) {
        float reference=texelFetch(reference_depth,pixel,0).r;
        colour=vec4(value==reference?vec3(0):vec3(1),1);
    } else colour=vec4(vec3(value),1);
}
)";

using namespace openrac;
using namespace gl;

// The width and height of the cached map, the combined output and the display target, in texels.
constexpr int kSize = 8;

// The dynamic atlas is twice the cached map's size each way.
constexpr int kAtlasSize = kSize * 2;

// The texels of the cached map and of the atlas.
constexpr std::size_t kTexels = static_cast<std::size_t>(kSize) * kSize;
constexpr std::size_t kAtlasTexels = static_cast<std::size_t>(kAtlasSize) * kAtlasSize;

// Four floats a texel, as the RGBA32F uploads take them.
constexpr std::size_t kChannels = 4;

// The texel at (x, y) of a row-major map `width` texels wide, as a float index.
std::size_t texel(int x, int y, int width) {
    return static_cast<std::size_t>(y * width + x) * kChannels;
}

// The textures, shader and target one run of the test owns; the depths are filled once.
struct Inputs {
    // The cached map, the dynamic atlas, and two R32F combine outputs.
    unsigned textures[4]{};
    std::array<float, kTexels * kChannels> cached{};        // The cached map's depths.
    std::array<float, kAtlasTexels * kChannels> dynamic{};  // The dynamic atlas's depths.
    renderer::FrameBuffer target;                           // Where the display shader draws.
    renderer::Shader display;                               // Shows or compares a depth texture.
    unsigned vao = 0;                                       // The empty vertex array it draws with.
};

// Fills and uploads the cached map and atlas, allocates the two outputs, and builds the display.
void set_up(Inputs& in, std::string& error) {
    glGenTextures(4, in.textures);

    // The cached map holds depths of (i % 7) eighths, a pattern that repeats every seven texels.
    for (std::size_t i = 0; i < kTexels; ++i) {
        in.cached[i * kChannels] = static_cast<float>(i % 7) / 8;
    }

    // The atlas holds the same steps in another order, so either map can be the larger.
    for (std::size_t i = 0; i < kAtlasTexels; ++i) {
        in.dynamic[i * kChannels] = static_cast<float>((i * 3) % 7) / 8;
    }

    // Texture 0 is the cached map at its size, texture 1 the dynamic atlas at twice it.
    for (unsigned i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, in.textures[i]);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            gl::GL_RGBA32F,
            i == 0 ? kSize : kAtlasSize,
            i == 0 ? kSize : kAtlasSize,
            0,
            GL_RGBA,
            GL_FLOAT,
            i == 0 ? in.cached.data() : in.dynamic.data()
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }

    glBindTexture(GL_TEXTURE_2D, in.textures[2]);
    CHECK(
        vk::allocate_storage_texture(
            in.textures[2], openrac::renderer::gpu::Format::R32Float, kSize, kSize
        )
    );
    glBindTexture(GL_TEXTURE_2D, in.textures[3]);
    CHECK(
        vk::allocate_storage_texture(
            in.textures[3], openrac::renderer::gpu::Format::R32Float, kSize, kSize
        )
    );
    CHECK(in.target.create(kSize, kSize, error));
    CHECK(in.display.build("depth union test", kVertex, kFragment, error));
    glGenVertexArrays(1, &in.vao);
}

// Draws `texture` into the target with the display shader; with `compare`, black where it equals
// texture unit 1, else its depth as grey. Returns the target's pixels.
std::array<unsigned char, kTexels * 4> show(const Inputs& in, unsigned texture, bool compare) {
    std::array<unsigned char, kTexels * 4> pixels{};

    glBindFramebuffer(GL_FRAMEBUFFER, in.target.id());
    glViewport(0, 0, kSize, kSize);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glBindVertexArray(in.vao);
    in.display.use();
    glUniform1i(in.display.uniform("depth"), 0);
    glUniform1i(in.display.uniform("compare_mode"), compare ? 1 : 0);

    // Only a compare draw samples the reference, from texture unit 1.
    if (compare) {
        glUniform1i(in.display.uniform("reference_depth"), 1);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glReadPixels(0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    return pixels;
}

// Checks that every pixel of a compare draw is black: the two outputs sampled to equal floats.
void check_all_equal(const std::array<unsigned char, kTexels * 4>& pixels) {
    // Each pixel's colour channels.
    for (std::size_t at = 0; at < kTexels; ++at) {
        CHECK(pixels[at * 4] == 0 && pixels[at * 4 + 1] == 0 && pixels[at * 4 + 2] == 0);
    }
}

// Checks that each pixel is the larger of the cached depth shifted by `shift` texels, with
// wrap-around, and the atlas depth at (3, 5).
void check_union(
    const Inputs& in, const std::array<unsigned char, kTexels * 4>& pixels, int shift
) {
    // Each pixel, row by row: the larger of the wrapped cached depth and the atlas depth at (3, 5).
    for (int at = 0; at < kSize * kSize; ++at) {
        const int x = at % kSize;
        const int y = at / kSize;
        const std::size_t wrapped = texel((x + shift) % kSize, (y + shift) % kSize, kSize);
        const float atlas = in.dynamic[texel(x + 3, y + 5, kAtlasSize)];

        const int expected =
            static_cast<int>(std::lround(255 * std::max(in.cached[wrapped], atlas)));

        CHECK(std::abs(static_cast<int>(pixels[texel(x, y, kSize)]) - expected) <= 1);
    }
}

// The combined depth is the larger of the cached map, shifted by the offset with wrap-around, and
// the atlas at (3, 5); two recordings of the same combine give equal floats.
void test_offsets_wrap_the_cached_map(const Inputs& in, test::GlContext& context) {
    // Offsets below zero, zero, inside and past the size all wrap the cached map.
    for (const int offset : {-9, 0, 3, 15}) {
        // Compare repeated graph recordings using separate R32F outputs.
        CHECK(
            vk::combine_shadow_depth(
                in.textures[0],
                in.textures[1],
                in.textures[3],
                {offset, offset},
                {3, 5, kSize, kSize}
            )
        );
        CHECK(
            vk::combine_shadow_depth(
                in.textures[0],
                in.textures[1],
                in.textures[2],
                {offset, offset},
                {3, 5, kSize, kSize}
            )
        );
        const auto pixels = show(in, in.textures[2], false);
        const int shift = (offset % kSize + kSize) % kSize;

        check_union(in, pixels, shift);

        // Equality is tested on the sampled float values, not their quantised display colours.
        glActiveTexture(GL_TEXTURE0 + 1);
        glBindTexture(GL_TEXTURE_2D, in.textures[3]);
        check_all_equal(show(in, in.textures[2], true));
        context.window().swap();
    }
}

// Repeated writes and read-only aliases combine; an output that is also an input, or a region
// past the atlas, is refused.
void test_aliases_and_invalid_regions(const Inputs& in) {
    // Repeated writes and duplicate read-only aliases retain a valid graph boundary.
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
        CHECK(
            vk::combine_shadow_depth(
                in.textures[0], in.textures[0], in.textures[2], {1, -1}, {0, 0, kSize, kSize}
            )
        );
    }

    CHECK(!vk::combine_shadow_depth(
        in.textures[2], in.textures[0], in.textures[2], {0, 0}, {0, 0, kSize, kSize}
    ));
    CHECK(!vk::combine_shadow_depth(
        in.textures[0],
        in.textures[1],
        in.textures[2],
        {0, 0},
        {std::numeric_limits<int>::max(), 0, kSize, kSize}
    ));
}

// A depth and stencil shadow map combines as its depth: each pixel is the larger of the cached
// depth and the cleared 0.625, the same in every recording.
void test_a_depth_stencil_map_combines_its_depth(const Inputs& in, std::string& error) {
    // Real shadow maps carry depth/stencil together on the legacy backend.
    renderer::FrameBuffer depth_target;

    CHECK(depth_target.create(kSize, kSize, error, 1, true));
    glBindFramebuffer(GL_FRAMEBUFFER, depth_target.id());
    glDepthMask(GL_TRUE);
    glClearDepth(.625);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    // Stencil contents are irrelevant to the depth-only sampled view.
    const unsigned discard = GL_STENCIL_ATTACHMENT;

    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard);

    // The first and the last recording go to output 2, the middle one to output 3.
    for (const unsigned output : {in.textures[2], in.textures[3], in.textures[2]}) {
        CHECK(
            vk::combine_shadow_depth(
                in.textures[0], depth_target.depth_texture(), output, {0, 0}, {0, 0, kSize, kSize}
            )
        );
    }

    const auto depth_pixels = show(in, in.textures[2], false);

    // Each pixel is the larger of the cached depth and the cleared depth 0.625.
    for (std::size_t at = 0; at < kTexels; ++at) {
        const int expected =
            static_cast<int>(std::lround(255 * std::max(in.cached[at * 4], .625f)));

        CHECK(std::abs(static_cast<int>(depth_pixels[at * 4]) - expected) <= 1);
    }

    // The two combinations from the depth target sampled to equal floats, so every pixel is black.
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, in.textures[3]);
    check_all_equal(show(in, in.textures[2], true));
    depth_target.release();
}

}  // namespace

int main() {
    test::GlContext context;
    std::string error;

    // The combination runs only on the Vulkan backend; without it the test reports a skip.
    if (!context.open(error) || !vk::active()) {
        return test::kSkip;
    }

    Inputs in;

    set_up(in, error);
    test_offsets_wrap_the_cached_map(in, context);
    test_aliases_and_invalid_regions(in);
    test_a_depth_stencil_map_combines_its_depth(in, error);
    CHECK(vk::submission_counters().validation_errors == 0);
    glDeleteVertexArrays(1, &in.vao);
    in.display.release();
    in.target.release();
    glDeleteTextures(4, in.textures);
    renderer::render_opt::reset();

    return test::result();
}
