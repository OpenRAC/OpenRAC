// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native effect quads (EffectQuad::native) drawn by EffectRenderer on a real GPU context
// (headless: SDL's offscreen driver): a native quad draws the same pixels as its twin drawn from
// GS words, and a native blend weighed by the target's alpha follows that alpha. Pixels are
// compared with each other and with the cleared target, never with captured values. Skipped
// (exit 77) where no Vulkan device can be made.

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "check.h"
#include "gs_words.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effects.h"
#include "renderer_gl_context.h"
#include "tests/gl_calls/gl_calls.h"

namespace {

using namespace openrac::renderer;
using namespace openrac::gl;

// The target's side, in pixels.
constexpr int kSide = 16;

// The pool block the GS-word twin samples its texture at.
constexpr std::uint32_t kKey = 0x100;

// An orange texel, alpha 0x40 (0x80 = 1.0): a half-weighted source.
constexpr std::uint32_t kTexel = 0x400040FFu;

// A quad over the whole target (identity camera: clip space), white at full alpha.
EffectQuad whole_quad() {
    EffectQuad quad{};

    // Corner k is at the right with bit 0 and at the top with bit 1, its texel likewise.
    for (int k = 0; k < 4; ++k) {
        quad.corner[k][0] = (k & 1) != 0 ? 1.0f : -1.0f;
        quad.corner[k][1] = (k & 2) != 0 ? 1.0f : -1.0f;
        quad.corner[k][3] = 1.0f;
        quad.rgba[k] = 0x80808080u;
        quad.st[k][0] = static_cast<float>(k & 1);
        quad.st[k][1] = static_cast<float>(k >> 1);
    }

    return quad;
}

// Draws `quads` (with `images`) over a target cleared to `clear` (RGBA, 0 to 1) and reads it back.
std::vector<std::uint8_t> draw(
    TexturePool& textures,
    std::span<const EffectQuad> quads,
    std::span<const UiImage> images,
    const std::array<float, 4>& clear
) {
    FrameBuffer target;
    std::string error;

    CHECK(target.create(kSide, kSide, error));
    RenderState state{textures, {target.id(), kSide, kSide}, {}};
    EffectRenderer effects("native material effects", EffectPart::All);

    CHECK(effects.init(state, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, kSide, kSide);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    FrameInput input;

    input.effects = quads;
    input.effect_images = images;
    effects.render(input, state);
    std::vector<std::uint8_t> pixels = target.read_rgba();

    effects.release();
    target.release();

    return pixels;
}

// The one-texel image the quads sample: kept by content, and placed at kKey.
UiImage texel_image(TexturePool& textures) {
    auto image = std::make_shared<Rgba8Image>(1, 1);

    image->set_texel(0, 0, kTexel);
    textures.place(kKey, textures.add(*image, AlphaScale::Gs, "native material twin"));
    return {0x6E617469766531ull, image, nullptr};  // any hash names the content once
}

// A quad mixing its texel over the target by the source alpha draws the same pixels from the game's
// image as from a texture the window keeps.
void test_an_image_draws_as_a_kept_texture() {
    TexturePool textures;
    const std::array<UiImage, 1> images{texel_image(textures)};
    EffectQuad kept = whole_quad();
    EffectQuad image = whole_quad();

    kept.key = kKey;
    image.image = 1;
    const std::array<float, 4> grey{0.25f, 0.5f, 0.75f, 1.0f};
    const std::vector<std::uint8_t> clear = draw(textures, {}, images, grey);
    const std::vector<std::uint8_t> from_key = draw(textures, {&kept, 1}, images, grey);
    const std::vector<std::uint8_t> from_image = draw(textures, {&image, 1}, images, grey);

    CHECK(from_key != clear);
    CHECK(from_image == from_key);
}

// Cs Ad + Cd adds nothing where the target's alpha is 0 and adds where it is 1 (its colour alone
// written, as the source's alpha would replace the target's); a material that keeps the colour
// and writes only alpha changes the alpha alone.
void test_the_targets_alpha_weighs_a_blend() {
    TexturePool textures;
    const std::array<UiImage, 1> images{texel_image(textures)};
    EffectQuad add = whole_quad();

    add.image = 1;
    add.state.blend = Blend::of(BlendMode::Add);
    add.state.blend.weight = BlendWeight::DestinationAlpha;
    add.state.colour_writes = kWriteRed | kWriteGreen | kWriteBlue;
    const std::array<float, 4> unweighted{0.25f, 0.25f, 0.25f, 0.0f};
    const std::array<float, 4> weighted{0.25f, 0.25f, 0.25f, 1.0f};

    CHECK(draw(textures, {&add, 1}, images, unweighted) == draw(textures, {}, images, unweighted));
    CHECK(draw(textures, {&add, 1}, images, weighted) != draw(textures, {}, images, weighted));
    EffectQuad mask = add;

    mask.state.blend.source_k = 0;
    mask.state.blend.dest_k = 0;
    mask.state.colour_writes = kWriteAlpha;
    const std::vector<std::uint8_t> before = draw(textures, {}, images, weighted);
    const std::vector<std::uint8_t> after = draw(textures, {&mask, 1}, images, weighted);
    bool colour_kept = true;
    bool alpha_written = false;

    // Each pixel keeps its colour bytes; the alpha bytes take the texel's.
    for (std::size_t i = 0; i + 3 < after.size(); i += 4) {
        colour_kept = colour_kept && after[i] == before[i] && after[i + 1] == before[i + 1]
                      && after[i + 2] == before[i + 2];
        alpha_written = alpha_written || after[i + 3] != before[i + 3];
    }

    CHECK(colour_kept && alpha_written);
}

}  // namespace

// Runs the tests in order on Vulkan; skips without one.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // A machine without Vulkan skips the test, as CTest is told.
    if (!context.open(why)) {
        std::printf("SKIP: no Vulkan device: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_an_image_draws_as_a_kept_texture();
    test_the_targets_alpha_weighs_a_blend();

    return openrac::test::result();
}
