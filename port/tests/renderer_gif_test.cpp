// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer's CPU half: GIF packets in, triangles and draw groups
// out. Synthetic packets, laid out the way the game's 2D code builds them.

#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

#include "check.h"
#include "renderer/direct/direct.h"
#include "renderer/effects/effects.h"
#include "renderer/textures/texture_pack.h"
#include "renderer_gif_builder.h"

namespace {

using namespace openrac::renderer;
using openrac::test::GifBuilder;
using openrac::test::prim;
using openrac::test::rgbaq;
using openrac::test::xyz2;

// Returns whether `a` and `b` agree to within float rounding (1e-4).
bool near(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}

// Checks that one sprite becomes two triangles in one draw, at its corners and depth.
void test_sprite() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    b
        .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
             {gs::kXyz2, xyz2(0, 0, 100)},
             {gs::kXyz2, xyz2(256, 224, 100)}},
            true);
    CHECK(gif.gif(b.bytes));
    CHECK(gif.vertices().size() == 6);
    CHECK(gif.draws().size() == 1);
    // At their own positions: the shader moves them on by a fraction of the target's pixel (the
    // chip samples pixels at their integer coordinates, GL at their centres).
    const DirectVertex& first = gif.vertices()[0];

    CHECK(near(first.x, -1.0f) && near(first.y, 1.0f));  // the top left corner
    const DirectVertex& last = gif.vertices()[4];

    CHECK(near(last.x, 0.0f) && near(last.y, 0.0f));  // the centre of the screen
    CHECK(first.rgba[0] == 0xFF && first.rgba[3] == 0x80);
    // Depth: 100 of a 24-bit buffer.
    CHECK(near(first.z, static_cast<float>(100.0 / 16777215.0 * 2.0 - 1.0)));
}

// The GS register the direct renderer's markers write: NOP, which draws nothing.
constexpr std::uint8_t kNopRegister = 0x7F;

// Adds to `to` a 64-pixel square sprite whose red is `red`, so each square is a draw of its own;
// `eop` ends the packet there.
void add_square(GifBuilder& to, std::uint8_t red, bool eop) {
    to
        .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             {gs::kRgbaq, rgbaq(red, 0, 0, 0x80)},
             {gs::kXyz2, xyz2(0, 0, 0)},
             {gs::kXyz2, xyz2(64, 64, 0)}},
            eop);
}

// Draws between kUnclippedMarker's two markers keep the picture's place but are not cut at its
// sides, and are not the whole target's; the markers draw nothing.
void test_unclipped_markers_keep_the_place_but_not_the_cut() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    add_square(b, 1, false);
    b.ad({{kNopRegister, GifInterpreter::kUnclippedMarker << 48 | 1}});
    add_square(b, 2, false);
    b.ad({{kNopRegister, GifInterpreter::kUnclippedMarker << 48}});
    add_square(b, 3, true);
    CHECK(gif.gif(b.bytes));

    // Three squares of two triangles (six vertices) each, one draw each.
    CHECK(gif.vertices().size() == std::size_t{3} * 6);
    CHECK(gif.draws().size() == 3);

    // The draws are read only when all three are there.
    if (gif.draws().size() == 3) {
        CHECK(!gif.draws()[0].state.unclipped);
        CHECK(gif.draws()[1].state.unclipped && !gif.draws()[1].state.whole);
        CHECK(!gif.draws()[2].state.unclipped);
    }
}

// A frame that ends inside a pair of unclipped markers does not carry it into the next frame.
void test_a_new_frame_starts_outside_the_unclipped_markers() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder opened;

    opened.ad({{kNopRegister, GifInterpreter::kUnclippedMarker << 48 | 1}}, true);
    CHECK(gif.gif(opened.bytes));
    gif.clear();

    GifBuilder next;

    add_square(next, 4, true);
    CHECK(gif.gif(next.bytes));
    CHECK(gif.draws().size() == 1 && !gif.draws()[0].state.unclipped);
}

// Between kWholeMarker's two markers the draws are the whole target's (a picture's backdrop); the
// draw after the closing one is the picture's again, and the marker draws nothing itself.
void test_whole_target_marker() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    auto square = [](GifBuilder& to, std::uint8_t red, bool eop = false) {
        to
            .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
                 {gs::kRgbaq, rgbaq(red, 0, 0, 0x80)},
                 {gs::kXyz2, xyz2(0, 0, 0)},
                 {gs::kXyz2, xyz2(64, 64, 0)}},
                eop);
    };
    constexpr std::uint8_t kNop = 0x7F;

    square(b, 1);
    b.ad({{kNop, GifInterpreter::kWholeMarker << 48 | 1}});
    square(b, 2);
    b.ad({{kNop, GifInterpreter::kWholeMarker << 48}});
    square(b, 3, true);
    CHECK(gif.gif(b.bytes));
    CHECK(gif.vertices().size() == 18);
    CHECK(gif.draws().size() == 3);

    // The draws are read only when all three are there.
    if (gif.draws().size() == 3) {
        CHECK(!gif.draws()[0].state.whole);
        CHECK(gif.draws()[1].state.whole);
        CHECK(!gif.draws()[2].state.whole);
    }

    // A new frame starts outside any pair.
    gif.clear();
    GifBuilder c;

    c.ad({{kNop, GifInterpreter::kWholeMarker << 48 | 1}}, true);
    CHECK(gif.gif(c.bytes));
    gif.clear();
    GifBuilder d;

    square(d, 4, true);
    CHECK(gif.gif(d.bytes));
    CHECK(gif.draws().size() == 1 && !gif.draws()[0].state.whole);
}

// Checks that strips become triangles, and that XYZ3 moves a strip along without drawing.
void check_strips(GifInterpreter& gif) {
    GifBuilder b;

    // A Gouraud strip of four vertices: two triangles.
    b.ad(
        {{gs::kPrim, prim(gs::PrimKind::TriangleStrip, true, false, false)},
         {gs::kRgbaq, rgbaq(10, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kRgbaq, rgbaq(20, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(10, 0, 0)},
         {gs::kRgbaq, rgbaq(30, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 10, 0)},
         {gs::kRgbaq, rgbaq(40, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(10, 10, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(gif.vertices().size() == 6);
    CHECK(gif.vertices()[0].rgba[0] == 10);
    CHECK(gif.vertices()[5].rgba[0] == 40);
    gif.clear();

    // XYZ3 moves the strip along without drawing; flat shading takes the
    // last vertex's colour.
    GifBuilder c;

    c.ad(
        {{gs::kPrim, prim(gs::PrimKind::TriangleStrip, false, false, false)},
         {gs::kRgbaq, rgbaq(1, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(10, 0, 0)},
         {gs::kXyz3, xyz2(0, 10, 0)},
         {gs::kRgbaq, rgbaq(9, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(10, 10, 0)}}
    );
    CHECK(gif.gif(c.bytes));
    CHECK(gif.vertices().size() == 3);
    CHECK(gif.vertices()[0].rgba[0] == 9);
    gif.clear();
}

// Checks that a fan becomes triangles around its first vertex, that PRIM drops the queued
// vertices, and that lines and points become quads.
void check_fans_and_kicks(GifInterpreter& gif) {
    // A fan of five vertices: three triangles around the first.
    GifBuilder d;

    d.ad(
        {{gs::kPrim, prim(gs::PrimKind::TriangleFan, true, false, false)},
         {gs::kXyz2, xyz2(50, 50, 0)},
         {gs::kXyz2, xyz2(60, 50, 0)},
         {gs::kXyz2, xyz2(60, 60, 0)},
         {gs::kXyz2, xyz2(50, 60, 0)},
         {gs::kXyz2, xyz2(40, 60, 0)}}
    );
    CHECK(gif.gif(d.bytes));
    CHECK(gif.vertices().size() == 9);
    CHECK(near(gif.vertices()[6].x, gif.vertices()[0].x));  // every triangle starts at the pivot
    gif.clear();

    // A PRIM write in the middle drops the vertices queued before it.
    GifBuilder e;

    e.ad(
        {{gs::kPrim, prim(gs::PrimKind::Triangle, true, false, false)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(1, 0, 0)},
         {gs::kPrim, prim(gs::PrimKind::Triangle, true, false, false)},
         {gs::kXyz2, xyz2(0, 1, 0)}}
    );
    CHECK(gif.gif(e.bytes));
    CHECK(gif.vertices().empty());
    // Lines and points become quads.
    GifBuilder f;

    f.ad(
        {{gs::kPrim, prim(gs::PrimKind::Line, true, false, false)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(100, 0, 0)},
         {gs::kPrim, prim(gs::PrimKind::Point, true, false, false)},
         {gs::kXyz2, xyz2(5, 5, 0)}}
    );
    CHECK(gif.gif(f.bytes));
    CHECK(gif.vertices().size() == 12);
}

// Checks that strips, fans, lines and points become triangles, and that XYZ3 and PRIM drop or
// move vertices as the chip does.
void test_strips_and_kicks() {
    TexturePool textures;
    GifInterpreter gif(textures);

    check_strips(gif);
    check_fans_and_kicks(gif);
}

// Checks that a PACKED tag with PRE draws its sprite with the tag's colours.
void check_packed(GifInterpreter& gif) {
    GifBuilder b;
    // PACKED with PRE: PRIM from the tag; RGBAQ, then XYZ2 twice per loop.
    const std::uint64_t regs = gs::kPackedRgbaq | (gs::kPackedXyz2 << 4);

    b.tag(
        2,
        false,
        gs::GifTag::kPacked,
        2,
        regs,
        true,
        static_cast<std::uint32_t>(prim(gs::PrimKind::Sprite, false, false, false))
    );
    b.qword(0x11 | (std::uint64_t{0x22} << 32), 0x33 | (std::uint64_t{0x80} << 32));
    b.qword(
        static_cast<std::uint64_t>((2048 - 256) * 16)
            | (static_cast<std::uint64_t>((2048 - 224) * 16) << 32),
        5
    );
    b.qword(0x11 | (std::uint64_t{0x22} << 32), 0x33 | (std::uint64_t{0x80} << 32));
    b.qword(
        static_cast<std::uint64_t>((2048 - 256 + 8) * 16)
            | (static_cast<std::uint64_t>((2048 - 224 + 8) * 16) << 32),
        5
    );
    CHECK(gif.gif(b.bytes));
    CHECK(gif.vertices().size() == 6);
    CHECK(
        gif.vertices()[0].rgba[0] == 0x11 && gif.vertices()[0].rgba[1] == 0x22
        && gif.vertices()[0].rgba[2] == 0x33
    );
    gif.clear();
}

// Checks that a REGLIST tag draws its sprite.
void check_reglist(GifInterpreter& gif) {
    // REGLIST: 64-bit register values, padded to a quadword.
    GifBuilder r;

    r.tag(1, true, gs::GifTag::kReglist, 3, gs::kPrim | (gs::kXyz2 << 4) | (gs::kXyz2 << 8));
    const std::uint64_t words[4] =
        {prim(gs::PrimKind::Sprite, false, false, false), xyz2(0, 0, 0), xyz2(4, 4, 0), 0};
    r.qword(words[0], words[1]);
    r.qword(words[2], words[3]);
    CHECK(gif.gif(r.bytes));
    CHECK(gif.vertices().size() == 6);
}

// Checks that a register payload split across transfers draws once, and that a transfer ending
// inside the tag is malformed.
void check_split_transfers(GifInterpreter& gif) {
    // A register payload can span raw GIF transfers. Nothing is drawn until
    // the rest arrives, and then the sprite is emitted exactly once.
    gif.clear();
    GifBuilder first;

    first.tag(3, true, gs::GifTag::kPacked, 1, gs::kPackedAd);
    first.qword(prim(gs::PrimKind::Sprite, false, false, false), gs::kPrim);
    CHECK(gif.gif(first.bytes));
    CHECK(gif.vertices().empty());
    CHECK(gif.error().empty());
    GifBuilder rest;

    rest.qword(xyz2(0, 0, 0), gs::kXyz2);
    rest.qword(xyz2(4, 4, 0), gs::kXyz2);
    CHECK(gif.gif(rest.bytes));
    CHECK(gif.vertices().size() == 6);
    CHECK(gif.error().empty());

    // A transfer ending inside the tag itself is still malformed.
    gif.clear();
    first.bytes.resize(8);
    CHECK(!gif.gif(first.bytes));
    CHECK(!gif.error().empty());
}

// Checks that PACKED and REGLIST tags draw as A+D does, also across split transfers.
void test_packed_and_reglist() {
    TexturePool textures;
    GifInterpreter gif(textures);

    check_packed(gif);
    check_reglist(gif);
    check_split_transfers(gif);
}

// Checks that draws of one state merge, and that blending, scissor and context start new ones.
void test_draw_groups() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    const std::uint64_t sprite = prim(gs::PrimKind::Sprite, false, false, false);

    b.ad(
        {{gs::kPrim, sprite},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(4, 4, 0)},
         // Same state: merged into the first draw.
         {gs::kPrim, sprite},
         {gs::kXyz2, xyz2(8, 0, 0)},
         {gs::kXyz2, xyz2(12, 4, 0)},
         // Blending on: a new draw.
         {gs::kAlpha1, openrac::test::alpha_reg(0, 1, 0, 1)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, true)},
         {gs::kXyz2, xyz2(0, 8, 0)},
         {gs::kXyz2, xyz2(4, 12, 0)},
         // A new scissor: another.
         {gs::kScissor1, openrac::test::scissor(0, 100, 0, 100)},
         {gs::kXyz2, xyz2(0, 16, 0)},
         {gs::kXyz2, xyz2(4, 20, 0)},
         // Context 2 has its own (default) registers.
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false, false, true)},
         {gs::kXyz2, xyz2(0, 24, 0)},
         {gs::kXyz2, xyz2(4, 28, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(gif.draws().size() == 4);
    CHECK(gif.draws()[0].count == 12);
    CHECK(gif.draws()[1].state.blend.enabled);
    CHECK(gif.draws()[2].state.scissor.x1 == 100);
    CHECK(gif.draws()[3].state.scissor.x1 == 511);
    CHECK(!gif.draws()[3].state.blend.enabled);
}

// Returns how many vertices the A+D writes `writes` draw, on a picture of `picture` of the
// target, `wide` when the HUD is at the target's sides; `textures` is shared between the draws.
std::size_t vertices(
    TexturePool& textures,
    std::initializer_list<GifBuilder::Write> writes,
    float picture = 1.0f,
    bool wide = false
) {
    GifInterpreter gif(textures);

    gif.set_picture(picture, wide);
    GifBuilder b;

    b.ad(writes, true);
    CHECK(gif.gif(b.bytes));

    return gif.vertices().size();
}

// Checks that a sprite or a strip `sprite` past the last column draws nothing, and half a pixel
// further in draws that column.
void check_the_last_column(TexturePool& textures, std::uint64_t sprite) {
    // Past the last column (511): sample 512 on is out of the scissor.
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(511.5, 100, 0)},
             {gs::kXyz2, xyz2(553.5, 292, 0)}}
        )
        == 0
    );
    // Half a pixel further in it covers column 511.
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(510.5, 100, 0)},
             {gs::kXyz2, xyz2(552.5, 292, 0)}}
        )
        == 6
    );
    // The same rectangle as a textured strip (the meter's picture), two triangles.
    const std::uint64_t strip = prim(gs::PrimKind::TriangleStrip, false, false, false);

    CHECK(
        vertices(
            textures,
            {{gs::kPrim, strip},
             {gs::kXyz2, xyz2(511.5, 100, 0)},
             {gs::kXyz2, xyz2(553.5, 100, 0)},
             {gs::kXyz2, xyz2(511.5, 292, 0)},
             {gs::kXyz2, xyz2(553.5, 292, 0)}}
        )
        == 0
    );
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, strip},
             {gs::kXyz2, xyz2(510.5, 100, 0)},
             {gs::kXyz2, xyz2(552.5, 100, 0)},
             {gs::kXyz2, xyz2(510.5, 292, 0)},
             {gs::kXyz2, xyz2(552.5, 292, 0)}}
        )
        == 6
    );
}

// Checks that a sprite `sprite` between two samples, of no width, below the last line or
// outside a smaller scissor draws nothing.
void check_thin_and_outside(TexturePool& textures, std::uint64_t sprite) {
    // Thinner than a pixel between two rows: nothing; one sixteenth over a row: that row.
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(10, 100.0625, 0)},
             {gs::kXyz2, xyz2(50, 100.9375, 0)}}
        )
        == 0
    );
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite}, {gs::kXyz2, xyz2(10, 100, 0)}, {gs::kXyz2, xyz2(50, 100.0625, 0)}}
        )
        == 6
    );
    // Nothing of no width; the right edge is out (x0 <= x < x1).
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite}, {gs::kXyz2, xyz2(10, 10, 0)}, {gs::kXyz2, xyz2(10, 50, 0)}}
        )
        == 0
    );
    // Below the last line (447).
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite}, {gs::kXyz2, xyz2(10, 447.5, 0)}, {gs::kXyz2, xyz2(50, 480, 0)}}
        )
        == 0
    );
    // Outside a smaller scissor, by its own columns (300..319).
    CHECK(
        vertices(
            textures,
            {{gs::kScissor1, openrac::test::scissor(300, 319, 300, 319)},
             {gs::kPrim, sprite},
             {gs::kXyz2, xyz2(319.5, 300, 0)},
             {gs::kXyz2, xyz2(340, 319, 0)}}
        )
        == 0
    );
    CHECK(
        vertices(
            textures,
            {{gs::kScissor1, openrac::test::scissor(300, 319, 300, 319)},
             {gs::kPrim, sprite},
             {gs::kXyz2, xyz2(318.5, 300, 0)},
             {gs::kXyz2, xyz2(340, 319, 0)}}
        )
        == 6
    );
}

// Checks the last columns of a 16:9 target with and without the HUD at its sides, for a sprite
// `sprite`.
void check_the_hud_at_the_sides(TexturePool& textures, std::uint64_t sprite) {
    // A 16:9 target with the HUD at its sides (picture 0.75 of it): the screen is 85 whole pixels
    // wider on each side (as far as the HUD is moved out), so 596 is its last column there.
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(596.5, 100, 0)},
             {gs::kXyz2, xyz2(638.5, 292, 0)}},
            0.75f,
            true
        )
        == 0
    );
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(595.5, 100, 0)},
             {gs::kXyz2, xyz2(637.5, 292, 0)}},
            0.75f,
            true
        )
        == 6
    );
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(-85.5, 100, 0)},
             {gs::kXyz2, xyz2(-84.5, 292, 0)}},
            0.75f,
            true
        )
        == 6
    );
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(-86.5, 100, 0)},
             {gs::kXyz2, xyz2(-85.5, 292, 0)}},
            0.75f,
            true
        )
        == 0
    );
    // Without the HUD at the sides the picture's own columns are all there is.
    CHECK(
        vertices(
            textures,
            {{gs::kPrim, sprite},
             {gs::kXyz2, xyz2(595.5, 100, 0)},
             {gs::kXyz2, xyz2(637.5, 292, 0)}},
            0.75f,
            false
        )
        == 0
    );
}

// The chip fills a pixel only when its sample point, its integer coordinates, is inside the
// primitive and the scissor; a primitive between two samples draws nothing. Drawn bigger than the
// chip's picture, GL would fill the window pixels there: the HUD's air meter slid off the screen's
// right edge (from 511.5, the game's half-pixel offset) left a line in the last column.
void test_no_sample_no_pixel() {
    TexturePool textures;
    const std::uint64_t sprite = prim(gs::PrimKind::Sprite, false, false, false);

    check_the_last_column(textures, sprite);
    check_thin_and_outside(textures, sprite);
    check_the_hud_at_the_sides(textures, sprite);
}

// A plain fill over the screen's last column or line goes on to its edge: the game's fills run
// from -0.5 to 511.5, and drawn there they left the right and bottom half pixel unfilled (a line
// of the old picture along them under a fade). Edges inside the screen stay where they are.
void test_fill_to_the_edges() {
    TexturePool textures;

    auto corners = [&](double x0, double y0, double x1, double y1) {
        GifInterpreter gif(textures);
        GifBuilder b;
        b
            .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
                 {gs::kRgbaq, rgbaq(0, 0, 0, 0x80)},
                 {gs::kXyz2, xyz2(x0, y0, 0)},
                 {gs::kXyz2, xyz2(x1, y1, 0)}},
                true);
        CHECK(gif.gif(b.bytes));
        CHECK(gif.vertices().size() == 6);
        return std::make_pair(gif.vertices()[0], gif.vertices()[4]);
    };
    const auto [first, last] = corners(-0.5, 99.5, 511.5, 447.5);
    CHECK(near(first.x, -1.0f - 0.5f / 256.0f) && near(first.y, 1.0f - 99.5f / 224.0f));
    CHECK(near(last.x, 1.0f) && near(last.y, -1.0f));
    const auto [inner_first, inner_last] = corners(9.5, 99.5, 300.5, 200.5);
    CHECK(near(inner_last.x, 300.5f / 256.0f - 1.0f) && near(inner_last.y, 1.0f - 200.5f / 224.0f));
}

// A full-screen black fill at full strength is the frame's clear before the world (left out: the
// renderer clears) and a fade's last step after it (set_over_world: drawn over the world). Left
// out there, Maktar's arena showed the world unfaded for a tick on each side of its scene's load.
// Over the last picture shown (a tick with no world of its own) nothing clears the frame, so the
// game's clear is drawn, blended or not: the loading slides between planets clear so each tick.
void test_fill_over_the_world() {
    TexturePool textures;

    auto vertices = [&](bool over_world, bool blended = true, bool over_last_picture = false) {
        GifInterpreter gif(textures);
        gif.set_over_world(over_world);
        gif.set_over_last_picture(over_last_picture);
        GifBuilder b;
        b
            .ad({{gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
                 {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, blended)},
                 {gs::kRgbaq, rgbaq(0, 0, 0, 0x80)},
                 {gs::kXyz2, xyz2(-0.5, -0.5, 0)},
                 {gs::kXyz2, xyz2(511.5, 447.5, 0)}},
                true);
        CHECK(gif.gif(b.bytes));
        return gif.vertices().size();
    };
    CHECK(vertices(false) == 0);
    CHECK(vertices(true) == 6);
    // Unblended, it is a clear wherever it comes (the weapon upgrade's black, three passes of 16).
    CHECK(vertices(true, false) == 0);
    CHECK(vertices(false, true, true) == 6);
    CHECK(vertices(false, false, true) == 6);
}

// The NTSC games draw into a 416-line buffer (XYOFFSET 2048 - 208), stretched onto the 448-line
// picture. Its scissor of lines 0 to 415 is the picture's 0 to 447: the scale rounded first (448 /
// 416 as a float, times 416) came to a little under 448 and cut the last line, where the cutscene
// bars left a line of the world showing under them. The renderer runs in the EE's rounding mode,
// toward zero, where that product falls short.
void test_scissor_of_a_shorter_buffer() {
    const int rounding = std::fegetround();

    CHECK(std::fesetround(FE_TOWARDZERO) == 0);
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    const std::uint64_t ofy = std::uint64_t{2048 - 208} * 16;
    const std::uint64_t ofx = std::uint64_t{2048 - 256} * 16;

    b
        .ad({{gs::kXyoffset1, ofx | (ofy << 32)},
             {gs::kScissor1, openrac::test::scissor(0, 511, 0, 415)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             // The bottom bar: its lines 364 to 415 (the default offset's 380 to 431).
             {gs::kXyz2, xyz2(0, 380, 0)},
             {gs::kXyz2, xyz2(512, 432, 0)}},
            true);
    CHECK(gif.gif(b.bytes));
    CHECK(gif.draws().size() == 1);
    const PixelRect& cut = gif.draws()[0].state.scissor;

    CHECK(cut.x0 == 0 && cut.x1 == 511 && cut.y0 == 0 && cut.y1 == 447);
    // Its bottom (416) is the picture's bottom edge.
    CHECK(near(gif.vertices()[4].y, -1.0f));
    CHECK(std::fesetround(rounding) == 0);
}

// Writes a marker so the CPU-only GIF test can observe exports without a PNG encoder.
bool save_dump_marker(const std::filesystem::path& file, const Rgba8Image&) {
    return std::ofstream(file).put('x').good();
}

// Keeps a zero-alpha upload when an unblended draw follows a source-over draw of the same pixels.
void test_empty_alpha_draw_export() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openrac_gif_empty_alpha_dump_test";
    std::error_code error;

    fs::remove_all(root, error);
    CHECK(!error);
    texture_pack::configure({}, root, {.save = save_dump_marker});
    TexturePool textures;
    GifInterpreter gif(textures);
    // A 4x4 RGBA8 image at block 0x800 has red RGB and no alpha.
    std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4);

    pixels[0] = 255;
    GifBuilder first;

    first.image(0x800, 1, gs::kPsmct32, 4, 4, pixels);
    // ALPHA 0x44 selects (Cs - Cd) * As + Cd; the first sprite is blended (seen in gs::Alpha).
    first.ad(
        {{gs::kTex0_1, openrac::test::tex0(0x800, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kAlpha1, 0x44},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, true, true)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(first.bytes));
    CHECK(gif.draws().size() == 1);
    CHECK(!fs::exists(root / "Interface"));
    GifBuilder second;

    second.ad(
        {{gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(second.bytes));
    CHECK(gif.draws().size() == 2);
    const Rgba8Image& shown = textures.image(gif.draws().back().state.texture);

    const fs::path saved =
        root / "Interface" / texture_pack::file_name(texture_pack::image_hash(shown));
    CHECK(fs::is_regular_file(saved));
    texture_pack::configure({}, {}, {});
    fs::remove_all(root, error);
    CHECK(!error);
}

// Checks that a texture the game generates is drawn but not dumped, while an ordinary upload of
// the same bytes is.
void test_generated_texture_export() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openrac_gif_generated_texture_dump_test";
    std::error_code error;

    fs::remove_all(root, error);
    CHECK(!error);
    texture_pack::configure({}, root, {.save = save_dump_marker});
    TexturePool textures;
    GifInterpreter gif(textures);
    constexpr std::uint32_t kBlock = 0x800;
    std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4);

    pixels[0] = 255;

    // Like the interpolated effect, the draw samples RGB24 and uses a fixed blend weight.
    const auto draw = [&](std::uint64_t transfer_flags) {
        GifBuilder packet;
        packet.image(kBlock, 1, gs::kPsmct32, 4, 4, pixels, transfer_flags);
        packet.ad(
            {{gs::kTex0_1, openrac::test::tex0(kBlock, 1, gs::kPsmct24, 2, 2, true)},
             {gs::kAlpha1, 0x2000000064},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, true, true)},
             {gs::kXyz2, xyz2(0, 0, 0)},
             {gs::kXyz2, xyz2(8, 8, 0)}}
        );
        CHECK(gif.gif(packet.bytes));
        return gif.draws().back().state.texture;
    };
    const TextureHandle generated = draw(gs::kGeneratedTextureUpload);

    CHECK(generated != textures.placeholder());
    const auto hash = texture_pack::image_hash(textures.image(generated));
    const fs::path saved = root / "Interface" / texture_pack::file_name(hash);

    CHECK(!fs::exists(saved));

    // An ordinary upload of the same bytes to the same block is still a dump candidate.
    CHECK(texture_pack::image_hash(textures.image(draw(0))) == hash);
    CHECK(fs::is_regular_file(saved));
    texture_pack::configure({}, {}, {});
    fs::remove_all(root, error);
    CHECK(!error);
}

// Checks that an uploaded texture is sampled by a sprite, also when sent inside a VIF stream.
void test_textures_and_vif() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    const std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4, 0x40);

    b.image(0x800, 1, gs::kPsmct32, 4, 4, pixels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(0x800, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(2, 4)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );

    // The same packet inside a VIF1 stream, as the display list carries it:
    // NOPs to align, then DIRECT with the size in quadwords.
    std::vector<std::uint8_t> vif(12, 0);
    const std::uint32_t direct = 0x50000000u | static_cast<std::uint32_t>(b.bytes.size() / 16);

    vif.push_back(static_cast<std::uint8_t>(direct));
    vif.push_back(static_cast<std::uint8_t>(direct >> 8));
    vif.push_back(static_cast<std::uint8_t>(direct >> 16));
    vif.push_back(static_cast<std::uint8_t>(direct >> 24));
    vif.insert(vif.end(), b.bytes.begin(), b.bytes.end());
    CHECK(gif.vif(vif));
    CHECK(gif.draws().size() == 1);
    const DirectState& s = gif.draws()[0].state;

    CHECK(s.textured && s.tcc);
    CHECK(s.texture != textures.placeholder());
    CHECK(textures.image(s.texture).texel(0, 0) == rgba(0x40, 0x40, 0x40, 0x40));
    // UV in texels over the texture's size: 2 of 4 across, 4 of 4 down.
    const DirectVertex& corner = gif.vertices()[4];

    CHECK(near(corner.s, 0.5f) && near(corner.t, 1.0f) && near(corner.q, 1.0f));

    // A VU program's command is not the direct path.
    std::vector<std::uint8_t> mscal = {0, 0, 0, 0x14};

    CHECK(!gif.vif(mscal));
}

// A repeating texture (CLAMP's default, REPEAT both ways) that a primitive shows once, its texels
// from one edge to the other, is sampled clamped: drawn bigger than the console's picture, the
// pixels along its edges would blend in the texture's other side (the multiplayer loading screen's
// frame, four quarters meeting at the middle, had a line down each seam). One that repeats it
// keeps the repeat, each way on its own.
void test_repeat_shown_once_is_clamped() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    const std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4, 0x40);

    b.image(0x800, 1, gs::kPsmct32, 4, 4, pixels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(0x800, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(8, 8, 0)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(8, 0, 0)},
         {gs::kUv, openrac::test::uv(8, 4)},
         {gs::kXyz2, xyz2(16, 8, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(gif.draws().size() == 2);
    CHECK(gif.draws()[0].state.clamp_s && gif.draws()[0].state.clamp_t);
    CHECK(!gif.draws()[1].state.clamp_s && gif.draws()[1].state.clamp_t);
}

// A movie's picture (TexturePool::set_picture) under Going Commando's strips: their TEX0 is
// 1024 x 1024 at the picture's block, as wide a buffer, over the 512 x 512 picture. A strip draws
// the picture's texture (not nothing), its coordinates over the picture's size.
void test_movie_picture_strips() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    constexpr std::uint32_t kBlock = 0x2000;
    std::vector<std::uint8_t> pixels(std::size_t{512} * 512 * 4, 0x40);

    textures.set_picture(kBlock, 8, 512, 512, pixels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(kBlock, 8, gs::kPsmct32, 10, 10, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(32, 416)},
         {gs::kXyz2, xyz2(32, 416, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(gif.draws().size() == 1);

    // The draw's state is only read when there is one.
    if (!gif.draws().empty()) {
        const DirectState& s = gif.draws().back().state;

        CHECK(s.textured && !s.frame_source && s.source == 0);
        CHECK(s.texture != textures.placeholder() && textures.image(s.texture).width == 512);
        CHECK(
            s.colour_writes == kWriteColour
        );  // drawn, not left out as a texture nothing was put at
        const DirectVertex& corner = gif.vertices()[4];

        CHECK(near(corner.s, 32.0f / 512.0f) && near(corner.t, 416.0f / 512.0f));
    }
}

// A block the game drew into off-screen, then uploaded a texture to (its 2D pages reuse that
// memory): a draw of the texture reads the upload, not the old target.
void test_offscreen_then_upload() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    constexpr std::uint32_t kBlock = 0x1000;
    const std::uint64_t offscreen = std::uint64_t{kBlock / 32} | (std::uint64_t{4} << 16);
    const std::uint64_t frame = std::uint64_t{8} << 16;  // the display buffer, 512 pixels wide

    b.ad(
        {{gs::kFrame1, offscreen},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(16, 16, 0)},
         {gs::kFrame1, frame}}
    );
    const std::vector<std::uint8_t> texels(std::size_t{4} * 4 * 4, 0x40);

    b.image(kBlock, 1, gs::kPsmct32, 4, 4, texels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(kBlock, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(!gif.draws().empty());

    // The draw's state is only read when there is one.
    if (!gif.draws().empty()) {
        const DirectState& s = gif.draws().back().state;

        CHECK(s.source == 0);
        CHECK(s.textured && s.texture != textures.placeholder());
    }

    // A texture starts at the target's block: the world's quads that sample it get the texture.
    CHECK(gif.take_drawn_blocks().empty());
}

// The game names a block in FRAME (its register sets name a panel's target whether or not that
// panel is drawn) where a texture of its already is: with nothing drawn there, the block is still
// that texture.
void test_frame_named_without_draw() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    constexpr std::uint32_t kBlock = 0x2000;
    const std::vector<std::uint8_t> texels(std::size_t{4} * 4 * 4, 0x40);

    b.image(kBlock, 1, gs::kPsmct32, 4, 4, texels);
    b.ad(
        {{gs::kFrame1, std::uint64_t{kBlock / 32} | (std::uint64_t{4} << 16)},
         {gs::kFrame1, std::uint64_t{8} << 16},
         {gs::kTex0_1, openrac::test::tex0(kBlock, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(!gif.draws().empty());

    // The draw's state is only read when there is one.
    if (!gif.draws().empty()) {
        const DirectState& s = gif.draws().back().state;

        CHECK(s.source == 0);
        CHECK(s.textured && s.texture != textures.placeholder());
    }
}

// An upload that starts below an off-screen target and runs over it: what was drawn there is gone.
void test_upload_over_offscreen() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    constexpr std::uint32_t kBase = 0x2000;
    constexpr std::uint32_t kTarget = kBase + 64;  // two pages in: line 64 of a 256-pixel buffer

    b.ad(
        {{gs::kFrame1, std::uint64_t{kTarget / 32} | (std::uint64_t{4} << 16)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(16, 16, 0)},
         {gs::kFrame1, std::uint64_t{8} << 16}}
    );
    const std::vector<std::uint8_t> texels(std::size_t{256} * 128 * 4, 0x40);

    b.image(kBase, 4, gs::kPsmct32, 256, 128, texels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(kTarget, 4, gs::kPsmct32, 4, 4, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(16, 16)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(b.bytes));

    // The draw's state is only read when there is one.
    if (!gif.draws().empty()) {
        CHECK(gif.draws().back().state.source == 0);
    }

    // The world's quads drawn before the upload (Up Your Arsenal's refraction rings through its
    // frame copy) still read what was drawn there, once.
    CHECK(gif.offscreen_blocks().empty());
    CHECK(gif.take_drawn_blocks() == std::vector<std::uint32_t>{kTarget});
    CHECK(gif.take_drawn_blocks().empty());
}

// A texture in the pages under the 448-line draw buffer (line 448 on) is a texture, not the frame.
void test_texture_under_draw_buffer() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    set_draw_buffer_block(0x1000, 448);
    const std::uint32_t block = 0x1000 + 14 * 8 * 32;  // page row 14: line 448
    const std::vector<std::uint8_t> texels(std::size_t{4} * 4 * 4, 0x40);

    b.ad({{gs::kFrame1, std::uint64_t{0x1000 / 32} | (std::uint64_t{8} << 16)}});
    b.image(block, 1, gs::kPsmct32, 4, 4, texels);
    b.ad(
        {{gs::kTex0_1, openrac::test::tex0(block, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    CHECK(gif.gif(b.bytes));
    CHECK(!gif.draws().empty());

    // The draw's state is only read when there is one.
    if (!gif.draws().empty()) {
        const DirectState& s = gif.draws().back().state;

        CHECK(!s.frame_source);
        CHECK(s.textured && s.texture != textures.placeholder());
    }
}

// The finished frame read back from the display buffer, which holds it stretched over its own lines:
// 512 for PAL's 448-line frame, 448 for a 416-line one (Up Your Arsenal's view through a boss's eyes
// reads lines 8 to 500 of the 512). The draw buffer's lines are the frame's own.
void test_display_buffer_read_over_its_lines() {
    TexturePool textures;

    // The t that line `line` of the buffer at `block` samples.
    auto sampled = [&](std::uint32_t block, int line) {
        GifInterpreter gif(textures);
        GifBuilder b;
        b.ad(
            {{gs::kFrame1, std::uint64_t{0x1E00 / 32} | (std::uint64_t{8} << 16)},
             {gs::kFrame1, std::uint64_t{8} << 16},
             {gs::kTex0_1, openrac::test::tex0(block, 8, gs::kPsmct32, 9, 9, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kUv, openrac::test::uv(0, line)},
             {gs::kXyz2, xyz2(0, 0, 0)},
             {gs::kUv, openrac::test::uv(256, line)},
             {gs::kXyz2, xyz2(256, 200, 0)}}
        );
        CHECK(gif.gif(b.bytes));
        CHECK(!gif.draws().empty() && gif.draws().back().state.frame_source);
        return gif.vertices().empty() ? -1.0f : gif.vertices().front().t;
    };

    set_draw_buffer_block(0x1E00, 448);
    CHECK(near(sampled(0, 256), 0.5f));
    CHECK(near(sampled(0, 500), 1.0f - 500.0f / 512.0f));
    CHECK(near(sampled(0x1E00, 224), 0.5f));

    set_draw_buffer_block(0x1E00, 416);
    CHECK(near(sampled(0, 224), 0.5f));
    set_draw_buffer_block(0x1000, 448);
}

// The frame drawn into an off-screen target (Going Commando's frame copy, which the Aranos Prison
// energy fields refract): on a target wider than the game's picture, the copy is of the picture,
// the target's middle, where the world draws the game's view; on a 4:3 target, the whole frame.
void test_frame_copy_of_the_picture() {
    TexturePool textures;

    auto span = [&](float picture) {
        GifInterpreter gif(textures);
        gif.set_picture(picture, false);
        set_draw_buffer_block(0x1000, 448);
        GifBuilder b;
        b.ad(
            {{gs::kFrame1, std::uint64_t{0x1000 / 32} | (std::uint64_t{8} << 16)},
             {gs::kFrame1, std::uint64_t{0x3340 / 32} | (std::uint64_t{4} << 16)},
             {gs::kTex0_1, openrac::test::tex0(0x1000, 8, gs::kPsmct32, 9, 9, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(0, 0, 0)},
             {gs::kUv, openrac::test::uv(512, 416)},
             {gs::kXyz2, xyz2(256, 256, 0)}}
        );
        CHECK(gif.gif(b.bytes));
        float lo = 2.0f;
        float hi = -2.0f;

        // The lowest and highest s the sprite samples.
        for (const DirectVertex& v : gif.vertices()) {
            lo = std::min(lo, v.s);
            hi = std::max(hi, v.s);
        }

        CHECK(!gif.draws().empty() && gif.draws().back().state.frame_source);
        return std::pair{lo, hi};
    };
    const auto [lo, hi] = span(1.0f);
    CHECK(near(lo, 0.0f) && near(hi, 1.0f));
    const auto [wide_lo, wide_hi] = span(0.75f);
    CHECK(near(wide_lo, 0.125f) && near(wide_hi, 0.875f));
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
    // The game's two frame-copy shapes (rac3-pal profile.cpp, frame_copy_texture): 256 x 256 and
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

    // Only a strip that samples the copy asks the pass for a snapshot.
    std::vector<EffectStrip> strips(2);

    strips[0].count = strips[1].count = 4;
    CHECK(!any_frame_copy(strips));
    strips[1].frame_copy = true;
    CHECK(any_frame_copy(strips));
    strips[1].count = 2;  // no triangle: nothing drawn
    CHECK(!any_frame_copy(strips));

    // The two passes: a mask strip of effect texture 0x3B (ALPHA 0x6A, (0 - 0) FIX + Cd) keeps the
    // colour and writes its alpha (the effect pass writes the source's alpha), then the copy is
    // blended in by it (ALPHA 0x54, (Cs - Cd) Ad + Cd): the destination's alpha, not the source's.
    using openrac::test::alpha_reg;
    const GlBlend mask = translate_blend(gs::Alpha::decode(alpha_reg(2, 2, 2, 1, 0x80)));

    CHECK(mask.src == 0u && mask.dst == 1u && mask.equation == 0x8006u);  // ZERO, ONE, ADD
    const GlBlend haze = translate_blend(gs::Alpha::decode(alpha_reg(0, 1, 1, 1, 0x80)));

    CHECK(haze.src == 0x0304u && haze.dst == 0x0305u && haze.equation == 0x8006u);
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
    strips[1].alpha = 0x800000006Aull;
    strips[2].first = square(v, 10, 20, 0x80);
    strips[2].count = 4;
    strips[2].alpha = 0x8000000054ull;
    strips[2].frame_copy = true;
    // A mask somewhere else, then a copy with no mask of its own: both kept.
    strips[3].first = square(v, 30, 20, 0x80);
    strips[3].count = 4;
    strips[3].alpha = 0x6A;
    strips[4].first = square(v, 0, 0, 0x80);
    strips[4].count = 4;
    strips[4].alpha = 0x54;
    strips[4].frame_copy = true;

    std::vector<std::array<float, 5>> haze;

    frame_copy_haze(strips, v, haze);
    CHECK(haze.size() == 1);
    CHECK(strips.size() == 3);
    CHECK(strips[0].first == 0 && strips[1].alpha == 0x6A && strips[2].frame_copy);

    // The patch is only read when there is one.
    if (haze.size() == 1) {
        const auto& p = haze[0];

        CHECK(near(p[0], 10.0f) && near(p[1], 0.0f) && near(p[2], 20.0f));
        CHECK(near(p[3], 1.0f));            // half the side
        CHECK(p[4] > 0.0f && p[4] < 0.1f);  // half the mask's alpha: a faint patch
    }
}

// Checks that the strips' TEST keeps a layer that writes no Z out of the liquids, and which
// strips drawn before the world's mobys write Z.
void check_liquid_strips() {
    CHECK(liquid_strip(0x8000000064ull, 0));         // no TEST seen: a sea, as before
    CHECK(liquid_strip(0x8000000064ull, 0x5360B));   // Z written where As >= 0x60
    CHECK(!liquid_strip(0x8000000064ull, 0x513F1));  // NEVER, FB_ONLY: no Z
    CHECK(!liquid_strip(0x4000000064ull, 0x5360B));  // FIX 0x40: not drawn solid
    // A blended strip goes with the liquids when the game sent it before the world's mobys
    // (Dobbo's water), and with the other effects when not.
    EffectStrip water;

    water.alpha = 0x3200000044ull;
    water.test = 0x5310B;
    CHECK(!liquid_pass_strip(water));
    water.before_mobys = true;
    CHECK(liquid_pass_strip(water));
    CHECK(test_writes_z(0x5310B));   // GEQUAL 0x10, RGB_ONLY: Z where the test passes
    CHECK(!test_writes_z(0x513F1));  // NEVER, FB_ONLY: the lists' additive glows, colour only
    // Z only where the list shows a surface: Dobbo's water alpha-tests what it draws; Oozla's
    // additive shine over its water (ALPHA 0x48, TEST 0x513F0: no alpha test, no ZBUF) writes none,
    // or it cut the glows of the bolts lying in the water in half.
    CHECK(before_mobys_writes_z(water));
    EffectStrip shine;

    shine.before_mobys = true;
    shine.alpha = 0x8000000048ull;
    shine.test = 0x513F0;
    CHECK(!before_mobys_writes_z(shine));
    shine.z_written = true;  // the list set ZBUF without ZMSK
    CHECK(before_mobys_writes_z(shine));
    shine.z_masked = true;
    shine.z_written = false;
    shine.test = 0x5310B;
    CHECK(!before_mobys_writes_z(shine));  // ZMSK: none, whatever the test
    EffectStrip glow = water;

    glow.test = 0x513F1;
    CHECK(!before_mobys_writes_z(glow));
    EffectStrip solid;

    solid.before_mobys = true;
    solid.alpha = 0x8000000064ull;
    solid.test = 0x513F0;
    CHECK(before_mobys_writes_z(solid));  // a solid strip, as the liquids' pass drew it before
}

// Weights the GS takes above 1 (As, FIX up to 0xFF) go to the shader, and the strips' TEST keeps
// a layer that writes no Z (Oltanis's ice) out of the liquids.
void test_blend_weights() {
    using openrac::test::alpha_reg;
    const auto blend = [](std::uint64_t bits) {
        return translate_blend(gs::Alpha::decode(bits));
    };
    const GlBlend add_as = blend(alpha_reg(0, 2, 0, 1));  // Cs * As + Cd

    CHECK(add_as.source_scale == SourceScale::Alpha && add_as.src == 1u && add_as.dst == 1u);
    const GlBlend add_fix = blend(alpha_reg(0, 2, 2, 1, 0xC0));  // Cs * FIX + Cd, FIX 1.5

    CHECK(add_fix.source_scale == SourceScale::Fix && add_fix.fix == 1.5f && add_fix.exact);
    const GlBlend sub_fix = blend(alpha_reg(2, 0, 2, 1, 0xA0));  // Cd - Cs * FIX

    CHECK(sub_fix.source_scale == SourceScale::Fix && sub_fix.equation == 0x800Bu);
    // FIX at or below 1 keeps GL's constant. (Cs - Cd) As + Cd: Cs As from the shader, cut as the
    // chip cuts it (a menu panel's 45 at As 0x60 over black is 33, not 34).
    CHECK(blend(alpha_reg(0, 2, 2, 1, 0x80)).source_scale == SourceScale::None);
    const GlBlend over = blend(alpha_reg(0, 1, 0, 1));

    CHECK(over.source_scale == SourceScale::Over && over.src == 1u && over.dst == 0x0303u);
    CHECK(!blend(alpha_reg(0, 1, 2, 1, 0xC0)).exact);  // (Cs - Cd) FIX + Cd beyond 1
    // Cd (As + 1), Maktar's arena curtain (0x49): As written as the colour, DST_COLOR + ONE.
    const GlBlend brighten = blend(alpha_reg(1, 2, 0, 1));

    CHECK(brighten.source_scale == SourceScale::WeightAlpha && brighten.src == 0x0306u);
    CHECK(brighten.dst == 1u && brighten.equation == 0x8006u && brighten.exact);
    CHECK(blend(alpha_reg(1, 2, 2, 1, 0x40)).source_scale == SourceScale::WeightFix);
    CHECK(!blend(alpha_reg(1, 2, 2, 1, 0xC0)).exact);  // Cd (FIX + 1) beyond 2

    check_liquid_strips();
}

// Checks that effect strips and quads count as opaque only when their alpha, test and texture say
// so.
void test_opaque_effects() {
    const std::array<EffectVertex, 3> vertices{
        {{0, 0, 0, 0, 0, 0x80808080}, {0, 0, 0, 0, 0, 0x80808080}, {0, 0, 0, 0, 0, 0x80808080}}
    };
    EffectStrip strip;

    strip.count = 3;
    strip.alpha = 0x8000000064ull;
    strip.test = 0x50000;  // Gaspar's scrolling lava base and overlay.
    CHECK(opaque_effect_strip(strip, vertices));
    strip.alpha = 0x6000000064ull;
    CHECK(!opaque_effect_strip(strip, vertices));
    strip.alpha = 0x7F00000064ull;
    CHECK(!opaque_effect_strip(strip, vertices));
    strip.z_written = true;
    strip.blend_disabled = true;
    CHECK(opaque_effect_strip(strip, vertices));
    strip.blend_disabled = false;
    strip.z_written = false;
    strip.alpha = 0x8000000064ull;
    strip.z_masked = true;
    CHECK(!opaque_effect_strip(strip, vertices));
    strip.z_masked = false;
    strip.test = 0x513F1;  // Every sample fails alpha and only writes colour.
    CHECK(!opaque_effect_strip(strip, vertices));
    strip.test = 0x5360A;
    strip.surface = 1;
    CHECK(!opaque_effect_strip(strip, vertices));
    strip.surface = 0;
    strip.first = 1;
    CHECK(!opaque_effect_strip(strip, vertices));

    EffectQuad quad{};

    // Every corner opaque grey.
    for (auto& colour : quad.rgba) {
        colour = 0x80808080;
    }

    quad.alpha = 0x44;
    quad.test = 0x5360B;               // The known vertex alpha passes the test.
    CHECK(!opaque_effect_quad(quad));  // TEST and ZBUF were not captured.
    quad.registers = true;
    CHECK(opaque_effect_quad(quad));
    quad.tex0 = std::uint64_t{1} << 34;  // TCC: the texture now contributes to alpha.
    CHECK(!opaque_effect_quad(quad));
    quad.tex0 = 0;
    quad.rgba[0] = 0x7F808080;
    CHECK(!opaque_effect_quad(quad));
}

// The frame recorder's blends (draw_state.h BlendMode) are the GS blends the games use, to GL.
void test_native_blends() {
    using openrac::test::alpha_reg;
    const auto same = [](const GlBlend& a, const GlBlend& b) {
        return a.src == b.src && a.dst == b.dst && a.equation == b.equation
               && a.constant == b.constant && a.source_scale == b.source_scale
               && a.exact == b.exact;
    };
    // Mix (Cs - Cd) As + Cd, Add Cs As + Cd, Subtract Cd - Cs As, Multiply (0 - Cd) As + Cd.
    CHECK(same(
        translate_blend(Blend::of(BlendMode::Mix)),
        translate_blend(gs::Alpha::decode(alpha_reg(0, 1, 0, 1)))
    ));
    CHECK(same(
        translate_blend(Blend::of(BlendMode::Add)),
        translate_blend(gs::Alpha::decode(alpha_reg(0, 2, 0, 1)))
    ));
    CHECK(same(
        translate_blend(Blend::of(BlendMode::Subtract)),
        translate_blend(gs::Alpha::decode(alpha_reg(2, 0, 0, 1)))
    ));
    CHECK(same(
        translate_blend(Blend::of(BlendMode::Multiply)),
        translate_blend(gs::Alpha::decode(alpha_reg(2, 1, 0, 1)))
    ));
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

// A recorded frame with no packets: its commands become draws in call order, with native state
// (a fill and a flat item of the same state would share one draw).
void test_recorded_frame_without_packets() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording r;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    fill.whole = false;
    fill.rect = {0.0f, 0.0f, 256.0f, 224.0f};
    fill.rgba = 0x40000000u;
    fill.blend = BlendMode::Add;
    r.commands.push_back(fill);
    UiItem flat;

    flat.flags = kUiItemFlat | kUiItemShaded;
    const float xs[4] = {0, 512, 0, 512};
    const float ys[4] = {0, 0, 448, 448};

    // The item's four corners: the whole 512 x 448 screen.
    for (int i = 0; i < 4; ++i) {
        flat.x[i] = xs[i];
        flat.y[i] = ys[i];
        flat.rgba[i] = 0x80FFFFFFu;
    }

    r.ui_items.push_back(flat);
    FrameCommand item;

    item.op = FrameOp::UiItem;
    r.commands.push_back(item);
    FrameCommand clear;

    clear.op = FrameOp::Clear;
    clear.clear = kClearDepth;
    r.commands.push_back(clear);
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}, {0, 2}};

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif({}));
    gif.finish_commands();
    CHECK(gif.draws().size() == 3);

    // The draws are read only when all three are there.
    if (gif.draws().size() == 3) {
        const DirectState& f = gif.draws()[0].state;

        CHECK(f.blend == Blend::of(BlendMode::Add) && !f.textured && !f.depth_write);
        CHECK(gif.draws()[0].count == 6);
        // The fill's quarter of the screen, in normalised coordinates.
        CHECK(near(gif.vertices()[0].x, -1.0f) && near(gif.vertices()[0].y, 1.0f));
        CHECK(near(gif.vertices()[4].x, 0.0f) && near(gif.vertices()[4].y, 0.0f));
        CHECK(gif.vertices()[0].rgba[3] == 0x40);
        CHECK(gif.draws()[1].state.blend == Blend::of(BlendMode::Mix));
        const DirectState& c = gif.draws()[2].state;

        CHECK(c.colour_writes == 0 && c.depth_write && c.depth.enabled);
        // Cleared to the far value 0 of reversed depth: -1 in the 2D pass's -1..1 clip range (0,
        // as this once checked, is the middle of the buffer, 0.5).
        CHECK(near(gif.vertices()[12].z, -1.0f));
    }
}

// A recorded screen effect is a draw of no vertices of its own, with the game's values, between
// the draws before and after it; what is drawn after it starts a draw of its own.
void test_recorded_screen_effect() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording r;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    fill.blend = BlendMode::Add;
    ScreenEffect glow;

    glow.kind = ScreenEffectKind::Glow;
    glow.tint = 0x80406080u;
    glow.threshold = 0x40;
    glow.strength = 0x60;
    glow.blur = 1;
    r.screen_effects.push_back(glow);
    FrameCommand effect;

    effect.op = FrameOp::ScreenEffect;
    effect.index = 0;
    // An index past the recording's effects draws nothing.
    FrameCommand stray = effect;

    stray.index = 5;
    r.commands = {fill, effect, stray, fill};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}, {0, 2}, {0, 3}};

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif({}));
    gif.finish_commands();
    CHECK(gif.draws().size() == 3);

    // The draws are read only when all three are there.
    if (gif.draws().size() == 3) {
        const DirectDraw& d = gif.draws()[1];

        CHECK(d.count == 0 && d.screen == glow && d.vertexless() && d.draws());
        CHECK(d.state.target == 0);
        CHECK(gif.draws()[0].count == 6 && gif.draws()[2].count == 6);
        CHECK(gif.draws()[2].first == 6);
        CHECK(gif.draws()[0].screen.kind == ScreenEffectKind::None);
    }
}

// A flat item of the 2D layer over the screen's last column or line goes on to its edge, as a
// packet's fill does: the pause menu's darkening runs from -0.5 to 511.5 and -0.5 to 447.5, and
// drawn there it left a line of the undarkened world along the right and bottom. Edges inside the
// screen stay where they are, and so does a textured item.
void test_flat_item_to_the_edges() {
    TexturePool textures;

    auto corners = [&](float x0, float y0, float x1, float y1, std::uint32_t flags) {
        GifInterpreter gif(textures);
        FrameRecording r;
        UiItem quad;
        quad.flags = flags;
        const float xs[4] = {x0, x1, x0, x1};
        const float ys[4] = {y0, y0, y1, y1};

        // The item's four corners.
        for (int i = 0; i < 4; ++i) {
            quad.x[i] = xs[i];
            quad.y[i] = ys[i];
            quad.rgba[i] = 0x60000000u;
        }

        r.ui_items.push_back(quad);
        FrameCommand item;
        item.op = FrameOp::UiItem;
        r.commands.push_back(item);
        const std::vector<FrameSplice> splices{{0, 0}};
        gif.set_commands(&r, splices, 0);
        CHECK(gif.vif({}));
        gif.finish_commands();
        CHECK(gif.vertices().size() == 6);
        return gif.vertices().size() == 6 ? std::make_pair(gif.vertices()[0], gif.vertices()[4])
                                          : std::make_pair(DirectVertex{}, DirectVertex{});
    };
    const auto [first, last] = corners(-0.5f, -0.5f, 511.5f, 447.5f, kUiItemFlat);
    CHECK(near(first.x, -1.0f - 0.5f / 256.0f) && near(first.y, 1.0f + 0.5f / 224.0f));
    CHECK(near(last.x, 1.0f) && near(last.y, -1.0f));
    const auto [inner_first, inner_last] = corners(9.5f, 99.5f, 300.5f, 200.5f, kUiItemFlat);
    CHECK(near(inner_last.x, 300.5f / 256.0f - 1.0f) && near(inner_last.y, 1.0f - 200.5f / 224.0f));
    const auto [past_first, past_last] = corners(520.5f, 99.5f, 530.5f, 200.5f, kUiItemFlat);
    CHECK(near(past_first.x, 520.5f / 256.0f - 1.0f) && near(past_last.x, 530.5f / 256.0f - 1.0f));
}

// A 2D item after a packet that drew in context 2 into an off-screen buffer (Up Your Arsenal's
// frame copy) goes where context 1 draws: the frame, not that buffer.
void test_item_after_context_two() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    b.ad(
        {{gs::kFrame1, std::uint64_t{8} << 16},
         {gs::kFrame2, std::uint64_t{0x2000 / 32} | (std::uint64_t{4} << 16)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false, false, true)},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(16, 16, 0)}}
    );
    std::vector<std::uint8_t> stream(12, 0);
    const std::uint32_t code = 0x50000000u | static_cast<std::uint32_t>(b.bytes.size() / 16);

    // The DIRECT code's four bytes, least significant first, after the three NOPs.
    for (int i = 0; i < 4; ++i) {
        stream.push_back(static_cast<std::uint8_t>(code >> (8 * i)));
    }

    stream.insert(stream.end(), b.bytes.begin(), b.bytes.end());
    FrameRecording r;
    UiItem flat;

    flat.flags = kUiItemFlat;
    const float xs[4] = {0, 512, 0, 512};
    const float ys[4] = {0, 0, 448, 448};

    // The item's four corners: the whole 512 x 448 screen.
    for (int i = 0; i < 4; ++i) {
        flat.x[i] = xs[i];
        flat.y[i] = ys[i];
        flat.rgba[i] = 0x80FFFFFFu;
    }

    r.ui_items.push_back(flat);
    FrameCommand item;

    item.op = FrameOp::UiItem;
    r.commands.push_back(item);
    const std::vector<FrameSplice> splices{{stream.size(), 0}};

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif(stream));
    gif.finish_commands();
    CHECK(gif.draws().size() == 2);

    // The draws are read only when both are there.
    if (gif.draws().size() == 2) {
        CHECK(gif.draws()[0].state.target == 0x2000);
        CHECK(gif.draws()[1].state.target == 0);
    }
}

// Returns the VIF stream of three NOPs and a DIRECT code that carries the GIF packets of `b`.
std::vector<std::uint8_t> direct(const GifBuilder& b) {
    std::vector<std::uint8_t> v(12, 0);
    const std::uint32_t code = 0x50000000u | static_cast<std::uint32_t>(b.bytes.size() / 16);

    // The DIRECT code's four bytes, least significant first, after the three NOPs.
    for (int i = 0; i < 4; ++i) {
        v.push_back(static_cast<std::uint8_t>(code >> (8 * i)));
    }

    v.insert(v.end(), b.bytes.begin(), b.bytes.end());

    return v;
}

// Recorded commands spliced into a stream: before the DIRECT at their offset, after what came
// before it; those past the stream's end at finish_commands.
void test_recorded_splices_in_a_stream() {
    TexturePool textures;
    GifInterpreter gif(textures);

    GifBuilder one;

    one.ad(
        {{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(16, 16, 0)}}
    );
    std::vector<std::uint8_t> stream = direct(one);
    const std::size_t second = stream.size();
    const std::vector<std::uint8_t> two = direct(one);

    stream.insert(stream.end(), two.begin(), two.end());
    FrameRecording r;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    fill.blend = BlendMode::Add;
    r.commands = {fill, fill};
    // The stream is the part after the world, from byte 100 of the 2D path: the first fill goes
    // between the two DIRECTs, the second after the last.
    const std::vector<FrameSplice> splices{{100 + second, 0}, {100 + stream.size(), 1}};

    gif.set_commands(&r, splices, 100);
    CHECK(gif.vif(stream));
    gif.finish_commands();
    CHECK(gif.draws().size() == 4);

    // The draws are read only when all four are there.
    if (gif.draws().size() == 4) {
        CHECK(!gif.draws()[0].state.blend.enabled);
        CHECK(gif.draws()[1].state.blend == Blend::of(BlendMode::Add));
        CHECK(!gif.draws()[2].state.blend.enabled);
        CHECK(gif.draws()[3].state.blend == Blend::of(BlendMode::Add));
    }
}

// A recorded panel takes the game's own packets between its begin and end (the draw environment
// they name is only a GS block), and a texture at that block samples the panel afterwards.
void test_recorded_panel_takes_the_streams() {
    TexturePool textures;
    GifInterpreter gif(textures);

    constexpr std::uint32_t kBlock = 0x2000;
    GifBuilder inside;

    inside.ad(
        {{gs::kFrame1, std::uint64_t{kBlock / 32} | (std::uint64_t{4} << 16)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kXyz2, xyz2(16, 16, 0)}}
    );
    GifBuilder after;

    after.ad(
        {{gs::kFrame1, std::uint64_t{0}},
         {gs::kTex0_1, openrac::test::tex0(kBlock, 4, gs::kPsmct32, 8, 8, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(0, 0, 0)},
         {gs::kUv, openrac::test::uv(16, 16)},
         {gs::kXyz2, xyz2(8, 8, 0)}}
    );
    std::vector<std::uint8_t> stream = direct(inside);
    const std::size_t second = stream.size();
    const std::vector<std::uint8_t> two = direct(after);

    stream.insert(stream.end(), two.begin(), two.end());
    FrameRecording r;
    FrameCommand begin;

    begin.op = FrameOp::TargetBegin;
    begin.index = kRecordedTargets;
    begin.width = 256;
    begin.height = 256;
    FrameCommand end;

    end.op = FrameOp::TargetEnd;
    r.commands = {begin, end};
    const std::vector<FrameSplice> splices{{0, 0}, {second, 1}};

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif(stream));
    gif.finish_commands();
    CHECK(gif.draws().size() == 2);

    // The draws are read only when both are there.
    if (gif.draws().size() == 2) {
        CHECK(gif.draws()[0].state.target == kRecordedTargets);
        CHECK(gif.draws()[1].state.source == kRecordedTargets);
        CHECK(gif.draws()[1].state.target == 0);
    }
}

// A synthetic flat HUD element needs neither an image nor a graphics packet to be recorded.
UiItem placed_item(const std::array<float, 4>& rect, std::uint32_t place, float side) {
    UiItem item;

    item.flags = kUiItemFlat | kUiItemShaded;
    item.place = place;
    item.side = side;
    item.x[0] = item.x[2] = rect[0];
    item.x[1] = item.x[3] = rect[2];
    item.y[0] = item.y[1] = rect[1];
    item.y[2] = item.y[3] = rect[3];

    return item;
}

// Overlapping HUD parts move together, while centred and unplaced items keep their positions.
void test_recorded_native_hud_placement() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording r;
    constexpr float kSide = 32.0f;  // Synthetic HUD shift, in the item's 512-wide screen pixels.

    r.ui_items =
        {placed_item({8.0f, 0.0f, 264.0f, 10.0f}, 1, kSide),
         placed_item({256.0f, 0.0f, 280.0f, 10.0f}, 1, kSide),
         placed_item({244.0f, 100.0f, 268.0f, 110.0f}, 1, kSide),
         placed_item({448.0f, 0.0f, 464.0f, 10.0f}, 1, kSide),
         placed_item({8.0f, 0.0f, 24.0f, 10.0f}, 0, 0.0f)};
    std::vector<FrameSplice> splices;

    // Each item becomes a command of its own, spliced into the stream.
    for (std::uint32_t i = 0; i < r.ui_items.size(); ++i) {
        FrameCommand command;

        command.op = FrameOp::UiItem;
        command.index = i;
        r.commands.push_back(command);
        splices.push_back({0, i});
    }

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif({}));
    gif.finish_commands();
    constexpr std::size_t kVerticesPerItem = 6;  // Each strip quad becomes two native triangles.

    CHECK(gif.vertices().size() == kVerticesPerItem * r.ui_items.size());

    // The vertices are only read when all the items' are there.
    if (gif.vertices().size() != kVerticesPerItem * r.ui_items.size()) {
        return;  // A failed size check must not turn the diagnostic into an out-of-bounds read.
    }

    constexpr float kShift = 2.0f * kSide / 512.0f;

    const auto x = [](float value) {
        return 2.0f * value / 512.0f - 1.0f;
    };
    CHECK(near(gif.vertices()[0].x, x(8.0f) - kShift));
    // The second part is centred on its own, but overlaps the left element and follows it out.
    CHECK(near(gif.vertices()[kVerticesPerItem].x, x(256.0f) - kShift));
    CHECK(near(gif.vertices()[2 * kVerticesPerItem].x, x(244.0f)));
    CHECK(near(gif.vertices()[3 * kVerticesPerItem].x, x(448.0f) + kShift));
    CHECK(near(gif.vertices()[4 * kVerticesPerItem].x, x(8.0f)));
    const float shifted = gif.vertices()[0].x;

    gif.finish_commands();
    CHECK(near(gif.vertices()[0].x, shifted));
}

// What a HUD part is cut to goes out to the side with it: a part is cut where the game put it, and
// its draw is not cut at the sides. Up Your Arsenal's texts are cut to their own boxes.
void test_hud_placement_takes_its_scissor_along() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording r;
    constexpr float kSide = 32.0f;  // Synthetic HUD shift, in the item's 512-wide screen pixels.
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    scissor.rect[0] = 20.0f;
    scissor.rect[1] = 0.0f;
    scissor.rect[2] = 100.0f;
    scissor.rect[3] = 200.0f;
    scissor.screen_width = 512.0f;
    scissor.screen_height = 448.0f;
    r.commands.push_back(scissor);
    // Over the box's left edge, wholly past its right edge, and over its left edge but not placed.
    r.ui_items =
        {placed_item({8.0f, 0.0f, 40.0f, 10.0f}, 1, kSide),
         placed_item({120.0f, 0.0f, 140.0f, 10.0f}, 1, kSide),
         placed_item({8.0f, 0.0f, 40.0f, 10.0f}, 0, 0.0f)};
    std::vector<FrameSplice> splices{{0, 0}};

    // Each item is a command after the scissor.
    for (std::uint32_t i = 0; i < r.ui_items.size(); ++i) {
        FrameCommand command;

        command.op = FrameOp::UiItem;
        command.index = i;
        r.commands.push_back(command);
        splices.push_back({0, i + 1});
    }

    gif.set_commands(&r, splices, 0);
    CHECK(gif.vif({}));
    gif.finish_commands();
    CHECK(gif.vertices().size() == 12 && gif.draws().size() == 2);

    // The vertices are only read when both items' are there.
    if (gif.vertices().size() != 12 || gif.draws().size() != 2) {
        return;
    }

    const auto x = [](float value) {
        return 2.0f * value / 512.0f - 1.0f;
    };
    CHECK(near(gif.vertices()[0].x, x(20.0f - kSide)));
    CHECK(near(gif.vertices()[1].x, x(40.0f - kSide)));
    CHECK(gif.draws()[0].state.scissor.x0 == 0 && gif.draws()[0].state.scissor.x1 == 511);
    CHECK(gif.draws()[0].state.scissor.y1 == 199);
    // The part no placement moves keeps its corners and is cut by the scissor as before.
    CHECK(near(gif.vertices()[6].x, x(8.0f)));
    CHECK(gif.draws()[1].state.scissor.x0 == 20 && gif.draws()[1].state.scissor.x1 == 99);
}

// Checks that the text frame drawn by `gif` became one fan around the middle, from the bars'
// outer edges.
void check_the_fan(const GifInterpreter& gif) {
    // 4 corners of 8 steps and their closing step: 36 triangles around the middle.
    CHECK(gif.vertices().size() == std::size_t{36} * 3);
    float least = 1.0f;
    float most = -1.0f;

    // The fan's leftmost and rightmost x.
    for (const DirectVertex& v : gif.vertices()) {
        least = std::min(least, v.x);
        most = std::max(most, v.x);
    }

    // From the bars' outer edges: 96 to 304 of 512 pixels.
    CHECK(near(least, 96.0f / 256.0f - 1.0f));
    CHECK(near(most, 304.0f / 256.0f - 1.0f));
}

// The seven flat rectangles of a bevelled text frame (rac1's DrawUIFrame) are drawn as one
// rectangle with round corners: a fan of triangles around the middle, none of them overlapping.
// Seven rectangles in another shape stay as they are.
void test_text_frame_corners_are_round() {
    const auto strip = [](GifBuilder& b, double top, double bottom, double left, double right) {
        const std::uint64_t kind = prim(gs::PrimKind::TriangleStrip, false, false, true);
        b.ad(
            {{gs::kPrim, kind},
             {gs::kRgbaq, rgbaq(4, 4, 4, 0x60)},
             {gs::kXyz2, xyz2(left, top, 0xFFFFF0)},
             {gs::kXyz2, xyz2(right, top, 0xFFFFF0)},
             {gs::kXyz2, xyz2(left, bottom, 0xFFFFF0)},
             {gs::kXyz2, xyz2(right, bottom, 0xFFFFF0)}}
        );
    };

    // The frame's shape, then one step out of place.
    for (const bool frame : {true, false}) {
        TexturePool textures;
        GifInterpreter gif(textures);
        GifBuilder b;
        const double top = 100;
        const double bottom = 140;
        const double left = 100;
        const double right = 300;

        strip(b, top, bottom, left, right);
        strip(b, top + 1, bottom - 1, left - 2, left);
        strip(b, top + 2, bottom - 2, left - 3, left - 2);
        strip(b, top + 4, bottom - 4, left - 4, left - 3);
        strip(b, top + 1, bottom - 1, right, right + 2);
        strip(b, top + 2, bottom - 2, right + 2, right + 3);
        strip(b, top + (frame ? 4 : 5), bottom - 4, right + 3, right + 4);
        CHECK(gif.gif(b.bytes));

        // The frame's shape becomes the fan; any other stays seven rectangles.
        if (frame) {
            check_the_fan(gif);
            continue;
        }

        // One step out of place: the seven rectangles stay, two triangles each.
        CHECK(gif.vertices().size() == std::size_t{7} * 6);
    }
}

// Checks the residual sprite at depth `bar`, the two depth rectangles and the plain fill drawn
// by `gif`: their depth and state.
void check_the_depth_draws(const GifInterpreter& gif, std::uint32_t bar) {
    const float residual = gif.vertices()[0].z;

    CHECK(residual == static_cast<float>(static_cast<double>(bar) / 16777215.0 * 2.0 - 1.0));
    CHECK(gif.vertices()[6].z == residual && gif.vertices()[11].z == residual);
    CHECK(gif.vertices()[12].z < residual);
    const DirectState& bars = gif.draws()[1].state;

    CHECK(bars.depth.enabled && bars.depth.compare == DepthCompare::GreaterEqual);
    CHECK(bars.depth_write && bars.colour_writes == kWriteColour);
    CHECK(!bars.blend.enabled && !bars.textured && gif.draws()[1].count == 12);
    const DirectState& fill = gif.draws()[2].state;

    CHECK(!fill.depth.enabled && !fill.depth_write);
}

// A depth rectangle (openrac_frame_fill_depth, the letterbox bars) after a residual draw at the
// same 24-bit depth takes that draw's depth exactly, tests greater-or-equal and writes it, as the
// bars' packet did; one at the 2D frames' lower depth lies behind it. A plain fill still neither
// tests nor writes depth.
void test_recorded_depth_fill_takes_the_residual_depth() {
    constexpr std::uint32_t kBar = 0xFFFFF3;    // draw_letterbox_bars' vertices
    constexpr std::uint32_t kFrame = 0xFFFFF0;  // DrawRectOverlay's vertices
    constexpr int kDepth24 = 24;
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    b
        .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             {gs::kRgbaq, rgbaq(0, 0, 0, 0x80)},
             {gs::kXyz2, xyz2(0, 0, kBar)},
             {gs::kXyz2, xyz2(16, 16, kBar)}},
            true);
    CHECK(gif.gif(b.bytes));
    const float rect[]{0.0f, 0.0f, 512.0f, 24.0f};
    FrameRecording r;

    // The bars' depth, then the 2D frames' lower one.
    for (const std::uint32_t depth : {kBar, kFrame}) {
        const auto c = depth_fill_command(
            rect,
            0x80000000u,
            BlendMode::Opaque,
            true,
            depth,
            kDepth24,
            DepthCompare::GreaterEqual,
            true,
            kWriteColour
        );
        CHECK(c.has_value());
        r.commands.push_back(c.value_or(FrameCommand{}));
    }

    FrameCommand plain;

    plain.op = FrameOp::Fill;
    r.commands.push_back(plain);
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}, {0, 2}};

    gif.set_commands(&r, splices, 0);
    gif.finish_commands();

    // The residual sprite, the two depth rectangles (one state) and the plain fill.
    CHECK(gif.draws().size() == 3);
    CHECK(gif.vertices().size() == 24);

    // Their depth and state, when all of them are there.
    if (gif.draws().size() == 3 && gif.vertices().size() == 24) {
        check_the_depth_draws(gif, kBar);
    }
}

// Keeps a recorder panel's scissor in the same unscaled pixel coordinates as its rectangles.
void test_recorded_panel_scissor() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording recording;
    FrameCommand panel;

    panel.op = FrameOp::TargetBegin;
    panel.index = kRecordedTargets;
    panel.width = 256;  // A panel smaller than the screen, with its own pixel coordinates.
    panel.height = 256;
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    // A preceding UI pass changed the screen's coordinate height.
    scissor.screen_height = 512.0f;
    scissor.rect = {16.0f, 32.0f, 96.0f, 128.0f};
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    recording.commands = {panel, scissor, fill};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}, {0, 2}};

    gif.set_commands(&recording, splices, 0);
    gif.finish_commands();
    CHECK(gif.draws().size() == 1);

    // Exclusive API edges become inclusive draw-state bounds without screen scaling on a panel.
    if (gif.draws().size() == 1) {
        const PixelRect expected{16, 95, 32, 127};

        CHECK(gif.draws()[0].state.scissor == expected);
    }
}

// Scales screen clips once and intersects an item's own clip with the active recorder scissor.
void test_recorded_screen_scissor() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording recording;
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    scissor.screen_height = 512.0f;  // Twice 256 source rows maps onto the renderer's 448 rows.
    scissor.rect = {64.0f, 64.0f, 448.0f, 256.0f};
    UiItem flat;

    flat.flags = kUiItemFlat | kUiItemClip;
    flat.screen_height = 512.0f;
    flat.clip[0] = 128.0f;
    flat.clip[1] = 0.0f;
    flat.clip[2] = 512.0f;
    flat.clip[3] = 512.0f;
    recording.ui_items.push_back(flat);
    FrameCommand item;

    item.op = FrameOp::UiItem;
    recording.commands = {scissor, item};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}};

    gif.set_commands(&recording, splices, 0);
    gif.finish_commands();
    CHECK(gif.draws().size() == 1);

    // Y is scaled by 448/512; exclusive right and bottom edges become inclusive draw bounds.
    if (gif.draws().size() == 1) {
        const PixelRect expected{128, 447, 56, 223};

        CHECK(gif.draws()[0].state.scissor == expected);
    }
}

// Checks that `gif` keeps the scissor `clip` empty for a fill, without dropping the draw.
void check_empty_scissor(GifInterpreter& gif, const std::array<float, 4>& clip) {
    gif.clear();
    FrameRecording recording;
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    scissor.rect = clip;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    recording.commands = {scissor, fill};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}};

    gif.set_commands(&recording, splices, 0);
    gif.finish_commands();
    CHECK(gif.draws().size() == 1);

    // Empty inclusive bounds become a zero-sized GPU scissor, without dropping the draw record.
    if (gif.draws().size() == 1) {
        const PixelRect& bounds = gif.draws()[0].state.scissor;

        CHECK(bounds.x1 < bounds.x0 || bounds.y1 < bounds.y0);
    }
}

// Keeps off-target, inverted and non-finite scissors empty instead of drawing an edge pixel.
void test_empty_recorded_scissors() {
    TexturePool textures;
    GifInterpreter gif(textures);
    const float infinity = std::numeric_limits<float>::infinity();

    const std::array<std::array<float, 4>, 3> clips{{
        {-32.0f, 0.0f, -1.0f, 1.0f},  // Entirely left of the screen.
        {32.0f, 0.0f, 16.0f, 1.0f},   // Inverted horizontal bounds.
        {0.0f, 0.0f, infinity, 1.0f},
    }};

    // Each malformed input is isolated from the preceding frame's scissor.
    for (const auto& clip : clips) {
        check_empty_scissor(gif, clip);
    }
}

// Prepared view effects execute only in the view pass; an unscoped effect still reaches the main
// pass.
void test_prepared_view_effect_is_not_replayed_on_composite() {
    FrameRecorder recorder;

    recorder.view_begin(0, {0, 0, 512, 224});
    FrameCommand world;

    world.op = FrameOp::World;
    world.index = 1;
    recorder.push(world);
    ScreenEffect glow;

    glow.kind = ScreenEffectKind::Glow;
    recorder.push_screen_effect(glow);
    recorder.view_end();
    recorder.push_screen_effect(glow);
    FrameRecording recording = recorder.open();
    std::vector<FrameSplice> splices;

    splices.reserve(recording.commands.size());

    // This native-only submission reaches every command, without any graphics packets.
    for (std::uint32_t n = 0; n < recording.commands.size(); ++n) {
        splices.push_back({0, n});
    }

    CHECK(recording.resolve_views(splices));
    TexturePool textures;
    GifInterpreter gif(textures);

    gif.set_commands(&recording, splices, 0);
    gif.finish_commands();
    CHECK(recording.views[0].screen_effects.size() == 1);
    CHECK(gif.draws().size() == 1);

    // The global post effect remains a real draw rather than being lost with the prepared one.
    if (gif.draws().size() == 1) {
        CHECK(gif.draws()[0].screen == glow);
        CHECK(gif.draws()[0].state.target == 0);
    }
}

}  // namespace

int main() {
    test_blend_weights();
    test_item_after_context_two();
    test_recorded_screen_effect();
    test_opaque_effects();
    test_sprite();
    test_whole_target_marker();
    test_unclipped_markers_keep_the_place_but_not_the_cut();
    test_a_new_frame_starts_outside_the_unclipped_markers();
    test_strips_and_kicks();
    test_packed_and_reglist();
    test_draw_groups();
    test_no_sample_no_pixel();
    test_fill_to_the_edges();
    test_fill_over_the_world();
    test_scissor_of_a_shorter_buffer();
    test_textures_and_vif();
    test_repeat_shown_once_is_clamped();
    test_movie_picture_strips();
    test_empty_alpha_draw_export();
    test_generated_texture_export();
    test_offscreen_then_upload();
    test_frame_named_without_draw();
    test_upload_over_offscreen();
    test_texture_under_draw_buffer();
    test_frame_copy_of_the_picture();
    test_offscreen_target_coordinates();
    test_frame_copy_strips();
    test_frame_copy_haze_patches();
    test_native_blends();
    test_recorded_frame_without_packets();
    test_flat_item_to_the_edges();
    test_recorded_splices_in_a_stream();
    test_recorded_panel_takes_the_streams();
    test_recorded_native_hud_placement();
    test_recorded_depth_fill_takes_the_residual_depth();
    test_text_frame_corners_are_round();
    test_recorded_panel_scissor();
    test_recorded_screen_scissor();
    test_empty_recorded_scissors();
    test_recorded_native_hud_placement();
    test_hud_placement_takes_its_scissor_along();
    test_display_buffer_read_over_its_lines();
    test_prepared_view_effect_is_not_replayed_on_composite();

    return openrac::test::result();
}
