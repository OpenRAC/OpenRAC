// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's layered water (polaris/features/effects/effects.h, StripLayers) drawn by
// EffectRenderer on a real GPU: a mask strip and the strip it weighs, against the chip's blend
// worked out here. OPENRAC_GL_API picks Vulkan or OpenGL. Skipped (exit 77) where it cannot start.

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

// The layered water's image: texel i has the colour i and the alpha i / 2, 0x80 at most.
constexpr int kTexels = 256;

// A strip over the whole target that samples texel `texel` with vertex colour `rgba`, and its four
// vertices added to `vertices`: the state Up Your Arsenal's layered water sets (TEST 0x513F1).
EffectStrip layer_strip(std::vector<EffectVertex>& vertices, int texel, std::uint32_t rgba) {
    EffectStrip strip;

    strip.first = static_cast<std::uint32_t>(vertices.size());
    strip.count = 4;
    strip.image = 1;
    strip.before_mobys = true;
    strip.state.alpha_test = {Compare::Never, 0x3F, FailWrites::Colour};

    // Corner k is at the right with bit 0 and at the top with bit 1.
    for (int k = 0; k < 4; ++k) {
        const float x = (k & 1) != 0 ? 1.0f : -1.0f;
        const float y = (k & 2) != 0 ? 1.0f : -1.0f;

        vertices.push_back({x, y, 0.0f, (static_cast<float>(texel) + 0.5f) / kTexels, 0.5f, rgba});
    }

    return strip;
}

// The chip's (Cd - Cs) Ad + Cd (`boost`) or Cs Ad + Cd, cut to a whole number and clamped.
int chip_blend(bool boost, int cs, int cd, int ad) {
    const int weighed = boost ? (cd - cs) * ad : cs * ad;

    return std::clamp(cd + (weighed >> 7), 0, 255);
}

// The largest distance, over a spread of Cs, Cd and Ad, between the chip's blend and a mask strip
// and its light drawn on a target of `samples` samples a pixel.
int layered_error(TexturePool& textures, const UiImage& image, bool boost, int samples) {
    FrameBuffer target;
    std::string error;

    CHECK(target.create(kSide, kSide, error, samples));
    RenderState state{textures, {target.id(), kSide, kSide}, {}};
    EffectRenderer effects("layered strips", EffectPart::Liquids);

    CHECK(effects.init(state, error));
    int worst = 0;

    // Every 51st value of each: 0, the full range's ends and what lies past 1.0 (0x80).
    for (int at = 0; at < 6 * 6 * 6; ++at) {
        const int cs = at % 6 * 51;
        const int cd = at / 6 % 6 * 51;
        const int texel = at / 36 * 51;
        std::vector<EffectVertex> vertices;
        std::array<EffectStrip, 2> strips{
            layer_strip(vertices, texel, 0xFF808080u), layer_strip(vertices, cs, 0x00808080u)
        };

        strips[0].state.blend = {true, 0, 0, 0, 1, BlendWeight::Constant, 1.0f};
        strips[1].state.blend = boost ? Blend{true, -1, 0, 1, 1, BlendWeight::DestinationAlpha}
                                      : Blend{true, 1, 0, 0, 1, BlendWeight::DestinationAlpha};
        const float grey = static_cast<float>(cd) / 255.0f;

        gpu::set_target(target.id(), {0, 0, kSide, kSide});
        gpu::clear({.colour = {{grey, grey, grey, 1.0f}}, .depth = 0.0f});
        FrameInput input;

        input.strips = strips;
        input.strip_vertices = vertices;
        input.effect_images = {&image, 1};
        effects.render(input, state);
        const std::vector<std::uint8_t> pixels = target.read_rgba();
        // The mask's alpha: 0xFF from the vertices times the texel's.
        const int ad = 0xFF * std::min(texel / 2, 0x80) >> 7;
        const int wanted = chip_blend(boost, cs, cd, ad);

        // Every pixel's three colour bytes; the light leaves its own alpha, 0.
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            worst = std::max(worst, std::abs(pixels[i] - (i % 4 == 3 ? 0 : wanted)));
        }
    }

    effects.release();
    target.release();

    return worst;
}

// A mask strip and the strip it weighs draw the chip's blends with the mask's alpha up to 0xFF:
// the added light exactly; the boost to 2 in 255, as its three draws each round to a byte.
void test_layered_strips_draw_the_chips_blends() {
    TexturePool textures;
    auto texels = std::make_shared<Rgba8Image>(kTexels, 1);

    // Each texel's colour is its place.
    for (int i = 0; i < kTexels; ++i) {
        const auto level = static_cast<std::uint32_t>(i);

        texels->set_texel(i, 0, std::min(level / 2, 0x80u) << 24 | level * 0x010101u);
    }

    const UiImage image{0x6C617965726564ull, texels, nullptr};  // any hash names the content once

    // One sample a pixel, then what the device gives of four.
    for (const int samples : {1, 4}) {
        const int add = layered_error(textures, image, false, samples);
        const int boost = layered_error(textures, image, true, samples);

        std::printf(
            "layered strips, %d samples: add off by %d, boost by %d\n", samples, add, boost
        );
        CHECK(add == 0);
        CHECK(boost <= 2);
    }
}

}  // namespace

// Runs the test on the graphics API asked for; skips without it.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // A machine without that API skips the test, as CTest is told.
    if (!context.open(why)) {
        std::printf("SKIP: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_layered_strips_draw_the_chips_blends();

    return openrac::test::result();
}
