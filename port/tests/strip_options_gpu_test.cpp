// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a game that hands its world over in strips asks of them (openrac/frame.h), drawn by
// EffectRenderer on a real GPU: fog over the inverse of the depth (OPENRAC_STRIP_FOG_INVERSE), a
// line on the screen, and a textured strip's alpha test (OPENRAC_STRIP_ALPHA_TEST).
// OPENRAC_GL_API picks Vulkan or OpenGL. Skipped (exit 77) where it cannot start.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/effects/effects.h"
#include "polaris/gpu/target.h"
#include "renderer_gl_context.h"

namespace {

using namespace openrac::renderer;

// The target's side, in pixels.
constexpr int kSide = 16;
// The grey the target is cleared to, and the image's.
constexpr int kBehind = 50;
constexpr int kImage = 200;
// The strip's depth at the left and at the right of the picture.
constexpr float kNearSide = 1.0f;
constexpr float kFarSide = 4.0f;

// Looks down -z with the depth as w, as the window's camera does.
Camera camera() {
    Camera c;

    c.projection = {};
    c.projection[0] = c.projection[5] = 1.0f;
    c.projection[11] = -1.0f;
    c.projection[14] = 0.1f;

    return c;
}

// A strip over the whole target, nearer at the left than at the right, and its four vertices added
// to `vertices`.
EffectStrip slanted_strip(std::vector<EffectVertex>& vertices) {
    EffectStrip strip;

    strip.count = 4;
    strip.image = 1;

    // Corner k is at the right with bit 0 and at the top with bit 1.
    for (int k = 0; k < 4; ++k) {
        const float depth = (k & 1) != 0 ? kFarSide : kNearSide;
        const float x = (k & 1) != 0 ? 1.0f : -1.0f;
        const float y = (k & 2) != 0 ? 1.0f : -1.0f;

        vertices.push_back(
            {x * depth, y * depth, -depth, (k & 1) != 0 ? 1.0f : 0.0f, 0.5f, 0x80808080u}
        );
    }

    return strip;
}

// An image of `kImage` grey, its left half with the alpha `left` and its right half opaque.
UiImage image(std::uint32_t left) {
    auto texels = std::make_shared<Rgba8Image>(2, 1);

    texels->set_texel(0, 0, left << 24 | kImage * 0x010101u);
    texels->set_texel(1, 0, 0x80u << 24 | kImage * 0x010101u);

    return {0x7374726970ull + left, texels, nullptr};  // any hash names the content once
}

// The red of the middle row's pixels after `strip` is drawn with `picture`.
std::array<int, kSide> drawn_row(
    TexturePool& textures,
    const UiImage& picture,
    const EffectStrip& strip,
    const std::vector<EffectVertex>& vertices
) {
    FrameBuffer target;
    std::string error;

    CHECK(target.create(kSide, kSide, error, 1));
    RenderState state{textures, {target.id(), kSide, kSide}, {}};
    EffectRenderer effects("strip options", EffectPart::All);

    CHECK(effects.init(state, error));
    const float grey = static_cast<float>(kBehind) / 255.0f;

    gpu::set_target(target.id(), {0, 0, kSide, kSide});
    gpu::clear({.colour = {{grey, grey, grey, 1.0f}}, .depth = 0.0f});
    FrameInput input;

    input.camera = camera();
    input.strips = {&strip, 1};
    input.strip_vertices = vertices;
    input.effect_images = {&picture, 1};
    effects.render(input, state);
    const std::vector<std::uint8_t> pixels = target.read_rgba();
    std::array<int, kSide> row{};

    // Four bytes a pixel.
    for (std::size_t x = 0; x < row.size(); ++x) {
        row[x] = pixels.at((kSide / 2 * kSide + x) * 4);
    }

    effects.release();
    target.release();

    return row;
}

// F = offset + slope / depth, worked out at every pixel and cut to 0 to 255, towards black.
void test_fog_over_the_inverse_of_the_depth() {
    TexturePool textures;
    const UiImage picture = image(0x80);
    // Slope and offset: within the bounds, over them at the near side, under them at the far one.
    const std::array<std::array<float, 2>, 3> lines{
        {{200.0f, 20.0f}, {400.0f, 0.0f}, {300.0f, -150.0f}}
    };

    // Each line of fog over the same strip.
    for (const auto& [slope, offset] : lines) {
        std::vector<EffectVertex> vertices;
        EffectStrip strip = slanted_strip(vertices);

        strip.fogged = strip.fog_inverse = true;
        strip.fog = {slope, offset, 0.0f, 255.0f};
        const std::array<int, kSide> row = drawn_row(textures, picture, strip, vertices);
        int worst = 0;

        // One over the depth goes evenly over the screen.
        for (int x = 0; x < kSide; ++x) {
            const float part = (static_cast<float>(x) + 0.5f) / kSide;
            const float over_depth = (1.0f - part) / kNearSide + part / kFarSide;
            const float f = std::clamp(offset + slope * over_depth, 0.0f, 255.0f);
            const int wanted = static_cast<int>(kImage * f / 255.0f);

            worst = std::max(worst, std::abs(row[static_cast<std::size_t>(x)] - wanted));
        }

        std::printf("fog %.0f + %.0f / depth: off by %d\n", offset, slope, worst);
        CHECK(worst <= 2);
    }
}

// The clear half of the image leaves what is behind it with the strip's test on, and is drawn over
// it without.
void test_a_textured_strips_alpha_test() {
    TexturePool textures;
    const UiImage picture = image(0);
    std::vector<EffectVertex> vertices;
    EffectStrip strip = slanted_strip(vertices);
    // The same depth all over: the halves of the image are the halves of the target.
    vertices = {
        {-1.0f, -1.0f, -1.0f, 0.0f, 0.5f, 0x80808080u},
        {1.0f, -1.0f, -1.0f, 1.0f, 0.5f, 0x80808080u},
        {-1.0f, 1.0f, -1.0f, 0.0f, 0.5f, 0x80808080u},
        {1.0f, 1.0f, -1.0f, 1.0f, 0.5f, 0x80808080u},
    };
    // Drawn without a blend, which would leave the clear half out by itself.
    strip.state.blend.enabled = false;
    strip.state.alpha_test = {Compare::Greater, 0, FailWrites::Nothing};
    strip.state.texture_alpha = true;
    strip.tested = true;
    const std::array<int, kSide> tested = drawn_row(textures, picture, strip, vertices);

    CHECK(std::abs(tested.front() - kBehind) <= 1);
    CHECK(std::abs(tested.back() - kImage) <= 1);

    strip.tested = false;
    const std::array<int, kSide> untested = drawn_row(textures, picture, strip, vertices);

    CHECK(std::abs(untested.front() - kImage) <= 1);
    CHECK(std::abs(untested.back() - kImage) <= 1);
}

}  // namespace

// Runs the tests on the graphics API asked for; skips without it.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // A machine without that API skips the test, as CTest is told.
    if (!context.open(why)) {
        std::printf("SKIP: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_fog_over_the_inverse_of_the_depth();
    test_a_textured_strips_alpha_test();

    return openrac::test::result();
}
