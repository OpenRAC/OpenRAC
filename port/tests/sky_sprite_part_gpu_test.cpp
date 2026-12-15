// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sky's sprites (EffectQuad::sky) drawn by EffectRenderer on a real GPU context (headless:
// SDL's offscreen driver): only the sky's part and the part that draws every quad draw them, and
// the sky's part draws nothing else, so the sprites go between the sky's shells and not over the
// planets drawn after them. Pixels are compared with the cleared target, never with captured
// values. Skipped (exit 77) where no OpenGL 4.1 context can be made.

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "check.h"
#include "renderer/effects/effects.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pool.h"
#include "renderer_gif_builder.h"
#include "renderer_gl_context.h"

namespace {

using namespace openrac::renderer;
using namespace openrac::gl;

// The target's side, in pixels.
constexpr int kSide = 16;

// The pool block the quads sample their texture at.
constexpr std::uint32_t kBlock = 0x100;

// A white texel at full alpha (0x80 = 1.0).
constexpr std::uint32_t kTexel = 0x80FFFFFFu;

// A textured quad over the whole target (identity camera: clip space), white at full alpha,
// blended (Cs - Cd) As + Cd; a sky sprite when `sky` is set.
EffectQuad whole_quad(bool sky) {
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

    quad.tex0 = openrac::test::tex0(kBlock, 1, gs::kPsmct32, 0, 0, true);
    quad.alpha = openrac::test::alpha_reg(0, 1, 0, 1);
    quad.sky = sky;

    return quad;
}

// Draws `quads` with an effect renderer for `part` over a dark grey target and reads it back.
std::vector<std::uint8_t> draw(
    TexturePool& textures, EffectPart part, std::span<const EffectQuad> quads
) {
    FrameBuffer target;
    std::string error;

    CHECK(target.create(kSide, kSide, error));
    RenderState state{textures, {target.id(), kSide, kSide}, {}};
    EffectRenderer effects("sky sprite effects", part);

    CHECK(effects.init(state, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, kSide, kSide);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(0.25f, 0.25f, 0.25f, 1.0f);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    FrameInput input;

    input.effects = quads;
    effects.render(input, state);
    std::vector<std::uint8_t> pixels = target.read_rgba();

    effects.release();
    target.release();

    return pixels;
}

// Places the white texel both quads sample at kBlock.
void place_texel(TexturePool& textures) {
    Rgba8Image image(1, 1);

    image.set_texel(0, 0, kTexel);
    textures.place(kBlock, textures.add(image, AlphaScale::Gs, "sky sprite texel"));
}

// The sky's part draws a sky sprite and leaves a world effect quad to the rest.
void test_sky_part_draws_only_sky_sprites() {
    TexturePool textures;

    place_texel(textures);
    const EffectQuad sprite = whole_quad(true);
    const EffectQuad world = whole_quad(false);
    const std::vector<std::uint8_t> clear = draw(textures, EffectPart::Sky, {});

    CHECK(draw(textures, EffectPart::Sky, {&sprite, 1}) != clear);
    CHECK(draw(textures, EffectPart::Sky, {&world, 1}) == clear);
}

// The rest of the world's effects leave the sky's sprites out; the part that draws every quad
// keeps them, for renderers with no sky part.
void test_rest_leaves_sky_sprites_out() {
    TexturePool textures;

    place_texel(textures);
    const EffectQuad sprite = whole_quad(true);
    const EffectQuad world = whole_quad(false);
    const std::vector<std::uint8_t> clear = draw(textures, EffectPart::Rest, {});

    CHECK(draw(textures, EffectPart::Rest, {&sprite, 1}) == clear);
    CHECK(draw(textures, EffectPart::Rest, {&world, 1}) != clear);
    CHECK(draw(textures, EffectPart::All, {&sprite, 1}) != clear);
}

}  // namespace

// Runs the tests in order on an OpenGL 4.1 context; skips without one.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // A machine without an OpenGL 4.1 context skips the test, as CTest is told.
    if (!context.open(why)) {
        std::printf("SKIP: no OpenGL 4.1 core context: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_sky_part_draws_only_sky_sprites();
    test_rest_leaves_sky_sprites_out();

    return openrac::test::result();
}
