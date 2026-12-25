// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The rules of the world's effect strips and quads, and how the games' blend words become the GPU's:
// no GPU is used.

#include <cmath>
#include <vector>

#include "check.h"
#include "gs_tests.h"
#include "gs_words.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effects.h"

namespace {

using namespace openrac::renderer;
using openrac::test::alpha_test_from_gs;
using openrac::test::depth_test_from_gs;
using openrac::test::translate_blend;

// Returns whether `a` and `b` agree to within float rounding (1e-4).
bool near(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}

// The world's strips and quads that sample an off-screen target take the target texture's
// coordinates: Up Your Arsenal's frame copy (effect texture -1, PSMCT16 256 x 256), which the
// Galactic Rangers' dropship's heat haze on Veldin samples through its strip routine (fx_strip) at
// each point's place in the picture, sits in the top-left quarter of a target of
// kOffscreenPixels, its first row on top. Sampled with the copy's own coordinates, the haze drew
// black squares with an upside-down corner of the picture in them.
void test_offscreen_target_coordinates() {
    const std::uint64_t copy = openrac::test::tex0(0x3300, 4, gs::kPsmct16, 8, 8, true);

    const auto at = [&](float s, float t, float want_s, float want_t) {
        const auto [ts, tt] = offscreen_target_st(copy, s, t);
        CHECK(near(ts, want_s) && near(tt, want_t));
    };
    at(0.0f, 0.0f, 0.0f, 1.0f);  // the copy's first texel: the target's top left
    at(1.0f, 1.0f, 0.5f, 0.5f);  // its last: the middle of the target, not its far corner
    at(0.5f, 0.25f, 0.25f, 0.875f);
    // The 64 x 64 copy (effect texture -3) takes an eighth of the target.
    const std::uint64_t small = openrac::test::tex0(0x3300, 1, gs::kPsmct16, 6, 6, true);

    const auto [ss, st] = offscreen_target_st(small, 1.0f, 1.0f);
    CHECK(near(ss, 0.125f) && near(st, 0.875f));
}

// Up Your Arsenal's heat haze under the Galactic Rangers' dropship's thrusters (class 6877's draw
// callback 0x003C8D60, its haze 0x003C8400) samples the game's frame copy (GetEffectTex -1) at each
// point's place in the game's picture (0x00403F20: s over its width, t down from its top). The
// window draws it from a native snapshot of its own target, first row at the bottom, the game's
// picture in the middle of a wider target; never from the chip's frame copy, which on the
// recorder's frames held no world: the haze drew black boxes.
void test_frame_copy_strips() {
    // The game's two frame-copy shapes (openrac_effect_frame_copy): 256 x 256 and
    // 64 x 64 PSMCT16, TCC, no CLUT, over any block.
    CHECK(
        (openrac::test::tex0(0x3300, 4, gs::kPsmct16, 8, 8, true) & ~0x3FFFull) == 0x620210000ull
    );
    CHECK(
        (openrac::test::tex0(0x1200, 1, gs::kPsmct16, 6, 6, true) & ~0x3FFFull) == 0x598204000ull
    );
    // The TEX0 Veldin's dropship sends for its copy strips (measured): the whole 64 bits, its shape
    // the first. Its low half alone (0x20213240, what GetEffectTex gives when read as 32-bit) has
    // neither TH nor TCC and is not a frame copy, so the copy strips would stay squares:
    // frame_copy never set, no mask pairs, no haze patches.
    CHECK((0x620213240ull & ~0x3FFFull) == 0x620210000ull);
    CHECK((0x20213240ull & ~0x3FFFull) != 0x620210000ull);

    const auto at = [](float s, float t, float k, float want_s, float want_t) {
        const auto [u, v] = frame_copy_st(s, t, k);
        CHECK(near(u, want_s) && near(v, want_t));
    };
    at(0.0f, 0.0f, 1.0f, 0.0f, 1.0f);  // the picture's top left: the snapshot's top left
    at(1.0f, 1.0f, 1.0f, 1.0f, 0.0f);  // its bottom right: the snapshot's far corner
    at(0.5f, 0.5f, 1.0f, 0.5f, 0.5f);
    // A 16:9 target, the 4:3 picture in its middle three quarters.
    at(0.0f, 0.25f, 0.75f, 0.125f, 0.75f);
    at(1.0f, 0.25f, 0.75f, 0.875f, 0.75f);
    at(0.25f, 0.0f, 0.0f, 0.25f, 1.0f);  // no picture scale: the whole target

    // The two passes: a mask strip of effect texture 0x3B (ALPHA 0x6A, (0 - 0) FIX + Cd) keeps the
    // colour and writes its alpha (the effect pass writes the source's alpha), then the copy is
    // blended in by it (ALPHA 0x54, (Cs - Cd) Ad + Cd): the destination's alpha, not the source's.
    using openrac::test::alpha_reg;
    using openrac::test::alpha_test_from_gs;
    using openrac::test::depth_test_from_gs;
    const GpuBlend mask = translate_blend(gs::Alpha::decode(alpha_reg(2, 2, 2, 1, 0x80)));

    CHECK(
        mask.mix.source == gpu::Factor::Zero && mask.mix.target == gpu::Factor::One
        && mask.mix.op == gpu::BlendOp::Add
    );
    const GpuBlend haze = translate_blend(gs::Alpha::decode(alpha_reg(0, 1, 1, 1, 0x80)));

    CHECK(
        haze.mix.source == gpu::Factor::TargetAlpha
        && haze.mix.target == gpu::Factor::OneMinusTargetAlpha && haze.mix.op == gpu::BlendOp::Add
    );
}

// Each mask and frame-copy pair of the heat haze becomes one round patch of the native haze (its
// centre, half the square's side, the mask's alpha as its strength); the pair is left out of the
// strips. A frame-copy strip with no mask over the same corners stays, and so do the others.
void test_frame_copy_haze_patches() {
    const auto square = [](std::vector<EffectVertex>& v, float x, float z, std::uint32_t alpha) {
        const auto first = static_cast<std::uint32_t>(v.size());
        // A square of side 2 around (x, 0, z), as a strip.
        v.push_back({x - 1, 0, z - 1, 0, 0, alpha << 24 | 0x804040});
        v.push_back({x + 1, 0, z - 1, 1, 0, alpha << 24 | 0x804040});
        v.push_back({x - 1, 0, z + 1, 0, 1, alpha << 24 | 0x804040});
        v.push_back({x + 1, 0, z + 1, 1, 1, alpha << 24 | 0x804040});
        return first;
    };
    std::vector<EffectVertex> v;
    std::vector<EffectStrip> strips(5);

    // Another effect first, untouched.
    strips[0].first = square(v, 50, 50, 0x80);
    strips[0].count = 4;
    // The mask (ALPHA 0x6A: (0 - 0) FIX + Cd) at half alpha, then its copy (ALPHA 0x54).
    strips[1].first = square(v, 10, 20, 0x40);
    strips[1].count = 4;
    strips[1].state.blend = blend_from_gs(gs::Alpha::decode(0x800000006Aull));
    strips[2].first = square(v, 10, 20, 0x80);
    strips[2].count = 4;
    strips[2].state.blend = blend_from_gs(gs::Alpha::decode(0x8000000054ull));
    strips[2].frame_copy = true;
    // A mask somewhere else, then a copy with no mask of its own: both kept.
    strips[3].first = square(v, 30, 20, 0x80);
    strips[3].count = 4;
    strips[3].state.blend = strips[1].state.blend;
    strips[4].first = square(v, 0, 0, 0x80);
    strips[4].count = 4;
    strips[4].state.blend = strips[2].state.blend;
    strips[4].frame_copy = true;

    std::vector<std::array<float, 5>> haze;

    frame_copy_haze(strips, v, haze);
    CHECK(haze.size() == 1);
    CHECK(strips.size() == 3);
    CHECK(
        strips[0].first == 0 && !strips[1].frame_copy && strips[1].count == 4
        && strips[2].frame_copy
    );

    // The patch is only read when there is one.
    if (haze.size() == 1) {
        const auto& p = haze[0];

        CHECK(near(p[0], 10.0f) && near(p[1], 0.0f) && near(p[2], 20.0f));
        CHECK(near(p[3], 1.0f));            // half the side
        CHECK(p[4] > 0.0f && p[4] < 0.1f);  // half the mask's alpha: a faint patch
    }
}

// Weights the GS takes above 1 (As, FIX up to 0xFF) go to the shader.
void test_blend_weights() {
    using openrac::test::alpha_reg;
    const auto blend = [](std::uint64_t bits) {
        return translate_blend(gs::Alpha::decode(bits));
    };
    const GpuBlend add_as = blend(alpha_reg(0, 2, 0, 1));  // Cs * As + Cd

    CHECK(
        add_as.source_scale == SourceScale::Alpha && add_as.mix.source == gpu::Factor::One
        && add_as.mix.target == gpu::Factor::One
    );
    const GpuBlend add_fix = blend(alpha_reg(0, 2, 2, 1, 0xC0));  // Cs * FIX + Cd, FIX 1.5

    CHECK(add_fix.source_scale == SourceScale::Fix && add_fix.fix == 1.5f && add_fix.exact);
    const GpuBlend sub_fix = blend(alpha_reg(2, 0, 2, 1, 0xA0));  // Cd - Cs * FIX

    CHECK(
        sub_fix.source_scale == SourceScale::Fix
        && sub_fix.mix.op == gpu::BlendOp::TargetMinusSource
    );
    // FIX at or below 1 keeps GL's constant. (Cs - Cd) As + Cd: Cs As from the shader, cut as the
    // chip cuts it (a menu panel's 45 at As 0x60 over black is 33, not 34).
    CHECK(blend(alpha_reg(0, 2, 2, 1, 0x80)).source_scale == SourceScale::None);
    const GpuBlend over = blend(alpha_reg(0, 1, 0, 1));

    CHECK(
        over.source_scale == SourceScale::Over && over.mix.source == gpu::Factor::One
        && over.mix.target == gpu::Factor::OneMinusSourceAlpha
    );
    CHECK(!blend(alpha_reg(0, 1, 2, 1, 0xC0)).exact);  // (Cs - Cd) FIX + Cd beyond 1
    // Cd (As + 1), Maktar's arena curtain (0x49): As written as the colour, DST_COLOR + ONE.
    const GpuBlend brighten = blend(alpha_reg(1, 2, 0, 1));

    CHECK(
        brighten.source_scale == SourceScale::WeightAlpha
        && brighten.mix.source == gpu::Factor::TargetColour
    );
    CHECK(
        brighten.mix.target == gpu::Factor::One && brighten.mix.op == gpu::BlendOp::Add
        && brighten.exact
    );
    CHECK(blend(alpha_reg(1, 2, 2, 1, 0x40)).source_scale == SourceScale::WeightFix);
    CHECK(!blend(alpha_reg(1, 2, 2, 1, 0xC0)).exact);  // Cd (FIX + 1) beyond 2
}

// A quad goes to the opaque pass only when every pixel of it is opaque, passes its tests and writes
// its depth.
void test_opaque_effects() {
    EffectQuad quad{};

    // Every corner opaque grey.
    for (auto& colour : quad.rgba) {
        colour = 0x80808080;
    }

    quad.state.alpha_test = {Compare::GreaterEqual, 0x60, FailWrites::Rgb};
    quad.state.texture_alpha = false;
    CHECK(!opaque_effect_quad(quad));  // no depth written
    quad.state.depth_write = true;
    CHECK(opaque_effect_quad(quad));  // mixed by an alpha of 1, which passes the test
    EffectQuad other = quad;

    other.state.texture_alpha = true;  // the texture's alpha is not known
    CHECK(!opaque_effect_quad(other));
    other = quad;
    other.rgba[0] = 0x7F808080;
    CHECK(!opaque_effect_quad(other));
    other = quad;
    other.frame_copy = true;
    CHECK(!opaque_effect_quad(other));
    other = quad;
    other.state.depth.compare = DepthCompare::Always;
    CHECK(!opaque_effect_quad(other));
    other = quad;
    other.state.alpha_test = {Compare::Never, 0, FailWrites::Colour};
    CHECK(!opaque_effect_quad(other));
    other = quad;
    other.state.blend = Blend::of(BlendMode::Add);
    CHECK(!opaque_effect_quad(other));

    // By a constant: 1 replaces the picture, less does not.
    other.state.blend = blend_from_gs(gs::Alpha::decode(0x8000000064ull));
    CHECK(opaque_effect_quad(other));
    other.state.blend = blend_from_gs(gs::Alpha::decode(0x6000000064ull));
    CHECK(!opaque_effect_quad(other));
    other.state.blend = Blend::of(BlendMode::Opaque);
    CHECK(opaque_effect_quad(other));
}

// The frame recorder's blends (draw_state.h BlendMode) are the GS blends the games use, to GL.
void test_native_blends() {
    using openrac::test::alpha_reg;
    // Mix (Cs - Cd) As + Cd, Add Cs As + Cd, Subtract Cd - Cs As, Multiply (0 - Cd) As + Cd.
    CHECK(
        translate_blend(Blend::of(BlendMode::Mix))
        == translate_blend(gs::Alpha::decode(alpha_reg(0, 1, 0, 1)))
    );
    CHECK(
        translate_blend(Blend::of(BlendMode::Add))
        == translate_blend(gs::Alpha::decode(alpha_reg(0, 2, 0, 1)))
    );
    CHECK(
        translate_blend(Blend::of(BlendMode::Subtract))
        == translate_blend(gs::Alpha::decode(alpha_reg(2, 0, 0, 1)))
    );
    CHECK(
        translate_blend(Blend::of(BlendMode::Multiply))
        == translate_blend(gs::Alpha::decode(alpha_reg(2, 1, 0, 1)))
    );
    CHECK(!Blend::of(BlendMode::Opaque).enabled);
    // The GS's tests as native ones: ATE off is no test; ZTE with GEQUAL.
    const gs::Test t = gs::Test::decode(0x5360Bull);  // ATE GEQUAL 0x60, RGB_ONLY; ZTE GEQUAL
    const AlphaTest a = alpha_test_from_gs(t);

    CHECK(a.compare == Compare::GreaterEqual && a.reference == 0x60);
    CHECK(
        depth_test_from_gs(t).enabled && depth_test_from_gs(t).compare == DepthCompare::GreaterEqual
    );
    CHECK(alpha_test_from_gs(gs::Test::decode(0)).compare == Compare::Always);
}

}  // namespace

int main() {
    test_blend_weights();
    test_native_blends();
    test_opaque_effects();
    test_offscreen_target_coordinates();
    test_frame_copy_strips();
    test_frame_copy_haze_patches();

    return openrac::test::result();
}
