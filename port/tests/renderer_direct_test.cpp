// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer on a real GPU context (headless: SDL's offscreen
// driver, Mesa's llvmpipe in CI): a few GIF packets drawn into a 512 x 448
// framebuffer through the Renderer, then pixels read back. Skipped (exit 77)
// where no OpenGL 4.1 context can be made.
//
// The expected colours are the GS's blend and test rules worked out by hand for each packet, within
// a step of 3 for the GPU's rounding.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "common/breadcrumbs.h"
#include "renderer/direct/direct.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer_gif_builder.h"
#include "renderer_gl_context.h"

namespace {

using namespace openrac::renderer;
using openrac::test::GifBuilder;
using openrac::test::prim;
using openrac::test::rgbaq;
using openrac::test::xyz2;

// The console's picture size in pixels, the framebuffer's.
constexpr int kWidth = 512;
constexpr int kHeight = 448;

// The framebuffer's pixels as read back.
struct Pixels {
    // Four bytes a pixel, red first, rows from the top.
    std::vector<std::uint8_t> rgba;

    // Returns the pixel at (x, y) as blue, green and red bytes, red lowest.
    [[nodiscard]] std::uint32_t at(int x, int y) const {
        const auto i = (static_cast<std::size_t>(y) * kWidth + x) * 4;

        return rgba[i] | (rgba[i + 1] << 8) | (rgba[i + 2] << 16);
    }
};

// Returns whether `got` is within 3 of `rgb`, and prints the difference when it is not.
bool close(std::uint32_t got, const std::array<std::uint32_t, 3>& rgb, int where_x, int where_y) {
    const auto [r, g, b] = rgb;
    auto near = [](std::uint32_t a, std::uint32_t e) {
        return (a > e ? a - e : e - a) <= 3;
    };
    const bool ok =
        near(got & 0xFF, r) && near((got >> 8) & 0xFF, g) && near((got >> 16) & 0xFF, b);

    // Print both colours, so a failure shows what was drawn.
    if (!ok) {
        std::fprintf(
            stderr,
            "pixel (%d, %d) is %06x, expected %02x%02x%02x (BGR order)\n",
            where_x,
            where_y,
            got,
            b,
            g,
            r
        );
    }

    return ok;
}

// Adds to `p` the draw environment, a red sprite and a blue one blended over its right half.
void add_sprites(GifBuilder& p, std::uint64_t sprite) {
    // The draw environment: depth on, always passing.
    p.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
          )},
         {gs::kZbuf1, std::uint64_t{1} << 24},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)}}
    );

    // 1. A red sprite, 10..49 square.
    p.ad(
        {{gs::kPrim, sprite},
         {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
         {gs::kXyz2, xyz2(10, 10, 0)},
         {gs::kXyz2, xyz2(50, 50, 0)}}
    );
    // 2. Blue at alpha 0x40 (half) blended over its right half: (Cs - Cd) * As + Cd.
    p.ad(
        {{gs::kAlpha1, openrac::test::alpha_reg(0, 1, 0, 1)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, true)},
         {gs::kRgbaq, rgbaq(0, 0, 0xFF, 0x40)},
         {gs::kXyz2, xyz2(30, 10, 0)},
         {gs::kXyz2, xyz2(70, 50, 0)}}
    );
}

// Adds to `p` a 4 x 4 32-bit texture and an 8-bit texture with its CLUT, each drawn as a sprite.
void add_textures(GifBuilder& p) {
    // 3. A 4 x 4 32-bit texture sent by IMAGE transfer, drawn 40 x 40 with UV.
    std::vector<std::uint8_t> texels;

    // Sixteen texels of a red ramp against a green one.
    for (int i = 0; i < 16; ++i) {
        texels.insert(
            texels.end(),
            {static_cast<std::uint8_t>(i * 16), static_cast<std::uint8_t>(255 - i * 16), 0x30, 0x80}
        );
    }

    p.image(0x1000, 1, gs::kPsmct32, 4, 4, texels);
    p.ad(
        {{gs::kTex0_1, openrac::test::tex0(0x1000, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kTex1_1, 0},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(100, 100, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(140, 140, 0)}}
    );

    // 4. An 8-bit texture with a 256-entry CLUT in CSM1 order.
    std::vector<std::uint8_t> clut(std::size_t{256} * 4);

    // Each palette index sits where the CSM1 order puts it.
    for (std::uint32_t i = 0; i < 256; ++i) {
        const std::uint32_t at = csm1_position(i) * 4;

        clut[at] = static_cast<std::uint8_t>(i);
        clut[at + 1] = 0x20;
        clut[at + 2] = static_cast<std::uint8_t>(255 - i);
        clut[at + 3] = 0x80;
    }

    p.image(0x2000, 1, gs::kPsmct32, 16, 16, clut);
    p.image(0x2100, 1, gs::kPsmt8, 2, 2, {0x08, 0x10, 0x00, 0xFF});
    p.ad(
        {{gs::kTex0_1,
          openrac::test::tex0(0x2100, 1, gs::kPsmt8, 1, 1, true, 0x2000, gs::kPsmct32)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(160, 100, 0)},
         {gs::kUv, openrac::test::uv(2, 2)},
         {gs::kXyz2, xyz2(200, 140, 0)}}
    );
}

// Adds to `p` sprites drawn through a depth test, a scissor and an alpha test.
void add_tests(GifBuilder& p, std::uint64_t sprite) {
    // 5. Depth, reversed as on the console: green near (z 1000), then blue
    // farther (z 500) with GEQUAL, overlapping it.
    p.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Gequal
          )},
         {gs::kPrim, sprite},
         {gs::kRgbaq, rgbaq(0, 0xFF, 0, 0x80)},
         {gs::kXyz2, xyz2(200, 200, 1000)},
         {gs::kXyz2, xyz2(260, 260, 1000)},
         {gs::kRgbaq, rgbaq(0, 0, 0xFF, 0x80)},
         {gs::kXyz2, xyz2(230, 230, 500)},
         {gs::kXyz2, xyz2(290, 290, 500)}}
    );

    // 6. The scissor clips a white sprite to 300..319.
    p.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
          )},
         {gs::kScissor1, openrac::test::scissor(300, 319, 300, 319)},
         {gs::kPrim, sprite},
         {gs::kRgbaq, rgbaq(0xFF, 0xFF, 0xFF, 0x80)},
         {gs::kXyz2, xyz2(280, 280, 0)},
         {gs::kXyz2, xyz2(340, 340, 0)},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)}}
    );

    // 7. Alpha test GEQUAL 0x40: a sprite at alpha 0x20 fails and keeps
    // nothing; with FB_ONLY it still writes colour.
    p.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              true, gs::AlphaTest::Gequal, 0x40, gs::AlphaFail::Keep, gs::DepthTest::Always
          )},
         {gs::kPrim, sprite},
         {gs::kRgbaq, rgbaq(0xFF, 0xFF, 0, 0x20)},
         {gs::kXyz2, xyz2(400, 10, 0)},
         {gs::kXyz2, xyz2(440, 50, 0)},
         {gs::kTest1,
          openrac::test::test_reg(
              true, gs::AlphaTest::Gequal, 0x40, gs::AlphaFail::FbOnly, gs::DepthTest::Always
          )},
         {gs::kXyz2, xyz2(450, 10, 0)},
         {gs::kXyz2, xyz2(490, 50, 0)}}
    );
}

// Adds to `p` a Gouraud triangle and two sprites blended with weights above 1.
void add_triangle_and_weights(GifBuilder& p) {
    // 8. A Gouraud triangle: red, green and blue corners.
    p
        .ad({{gs::kTest1,
              openrac::test::test_reg(
                  false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
              )},
             {gs::kPrim, prim(gs::PrimKind::Triangle, true, false, false)},
             {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
             {gs::kXyz2, xyz2(20, 400, 0)},
             {gs::kRgbaq, rgbaq(0, 0xFF, 0, 0x80)},
             {gs::kXyz2, xyz2(120, 400, 0)},
             {gs::kRgbaq, rgbaq(0, 0, 0xFF, 0x80)},
             {gs::kXyz2, xyz2(20, 300, 0)}},
            true);

    // 9. Weights above 1, which GL's factors would clamp: Cs * As + Cd at As 0xFF and Cs * FIX + Cd
    // at FIX 0xC0, over black (Oltanis's ice adds its layers so).
    p.ad(
        {{gs::kAlpha1, openrac::test::alpha_reg(0, 2, 0, 1)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, true)},
         {gs::kRgbaq, rgbaq(0x40, 0x20, 0, 0xFF)},
         {gs::kXyz2, xyz2(360, 400, 0)},
         {gs::kXyz2, xyz2(400, 440, 0)},
         {gs::kAlpha1, openrac::test::alpha_reg(0, 2, 2, 1, 0xC0)},
         {gs::kRgbaq, rgbaq(0x40, 0x20, 0, 0x80)},
         {gs::kXyz2, xyz2(420, 400, 0)},
         {gs::kXyz2, xyz2(460, 440, 0)}}
    );
}

// Adds to `p` a panel whose first draw is rejected, then sampled by a later sprite.
void add_rejected_panel(GifBuilder& p, std::uint64_t sprite) {
    // A rejected first draw leaves the panel unallocated until a later sprite samples it.
    constexpr std::uint64_t kPanelPage = 0x180;

    p.ad(
        {{gs::kFrame1, kPanelPage | (4u << 16)},
         {gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Never
          )},
         {gs::kScissor1, openrac::test::scissor(0, 255, 0, 255)},
         {gs::kPrim, sprite},
         {gs::kRgbaq, rgbaq(255, 0, 0, 128)},
         {gs::kXyz2, xyz2(20, 20, 0)},
         {gs::kXyz2, xyz2(40, 40, 0)}}
    );
    p
        .ad({{gs::kFrame1, 8u << 16},
             {gs::kTest1,
              openrac::test::test_reg(
                  false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
              )},
             {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
             {gs::kTex0_1, openrac::test::tex0(kPanelPage * 32, 4, gs::kPsmct32, 8, 8, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kRgbaq, rgbaq(128, 128, 128, 128)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(17, 34, 0)},
             {gs::kUv, openrac::test::uv(256, 256)},
             {gs::kXyz2, xyz2(25, 45, 0)}},
            true);
}

// Returns the GIF packets of the scene the checks read: sprites, textures, depth, scissor, alpha
// test, a Gouraud triangle and a panel drawn after a rejected draw.
std::vector<std::uint8_t> packets() {
    GifBuilder p;
    const std::uint64_t sprite = prim(gs::PrimKind::Sprite, false, false, false);

    add_sprites(p, sprite);
    add_textures(p);
    add_tests(p, sprite);
    add_triangle_and_weights(p);
    add_rejected_panel(p, sprite);

    return p.bytes;
}

// Declared here for test_skipped_tick_uploads, which ends with it.
void test_pass_breadcrumbs(Renderer& renderer, const FrameInput& input, FrameBuffer& frame);

// Checks that `direct` retains a skipped tick's texture in `renderer`, but none of its sprite
// geometry.
void check_skipped_tick_retained(Renderer& renderer, DirectRenderer* direct) {
    GifBuilder skipped;
    std::vector<std::uint8_t> green;

    // Sixteen green texels for the 4 x 4 texture.
    for (int i = 0; i < 16; ++i) {
        green.insert(green.end(), {0, 255, 0, 128});
    }

    skipped.image(0x1000, 1, gs::kPsmct32, 4, 4, green);
    skipped.ad(
        {{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(255, 0, 0, 128)},
         {gs::kXyz2, xyz2(10, 10, 0)},
         {gs::kXyz2, xyz2(20, 20, 0)}}
    );
    CHECK(direct->retain_uploads(skipped.bytes));
    CHECK(direct->interpreter().vertices().empty());
    CHECK(direct->interpreter().draws().empty());
    const auto retained = renderer.textures().resolve(
        gs::Tex0::decode(openrac::test::tex0(0x1000, 1, gs::kPsmct32, 2, 2, true)), {}
    );
    CHECK(retained != renderer.textures().placeholder());
}

// A skipped tick retains a one-shot texture, but none of that tick's sprite geometry.
void test_skipped_tick_uploads() {
    Renderer renderer;
    auto hud = std::make_unique<DirectRenderer>("hud", Bucket::Hud);
    auto* direct = hud.get();
    std::string error;

    CHECK(renderer.add(std::move(hud), error));
    CHECK(renderer.init(error));
    // Gameplay can skip only after an initial frame has populated the GPU's fallback texture.
    renderer.textures().gl_texture(renderer.textures().placeholder());
    check_skipped_tick_retained(renderer, direct);
    GifBuilder shown;

    shown.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
          )},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
         {gs::kTex0_1, openrac::test::tex0(0x1000, 1, gs::kPsmct32, 2, 2, true)},
         {gs::kTex1_1, 0},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kRgbaq, rgbaq(128, 128, 128, 128)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(30, 30, 0)},
         {gs::kUv, openrac::test::uv(4, 4)},
         {gs::kXyz2, xyz2(40, 40, 0)}}
    );
    FrameBuffer frame;

    CHECK(frame.create(kWidth, kHeight, error));
    FrameInput input;

    input.packets[static_cast<std::size_t>(Bucket::Hud)] = shown.bytes;
    // The window can discard world depth before a HUD whose depth tests always pass.
    input.before_hud = [](const auto&) {
        using namespace openrac::gl;

        // Only a backend with the call can drop the depth.
        if (glInvalidateFramebuffer != nullptr) {
            constexpr GLenum kDiscarded[] = {GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};

            glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, kDiscarded);
        }
    };
    renderer.render(input, {frame.id(), kWidth, kHeight});
    const Pixels pixels{frame.read_rgba()};

    CHECK(close(pixels.at(15, 15), {0, 0, 0}, 15, 15));
    CHECK(close(pixels.at(35, 35), {0, 255, 0}, 35, 35));
    // One representative HUD draw fits on the bounded trail with its Vulkan graph scopes.
    test_pass_breadcrumbs(renderer, input, frame);
}

// What a frame left on the breadcrumb trail.
struct FrameMarkers {
    bool clear = false;          // a "frame clear" marker
    bool hud = false;            // a "hud" marker
    bool correct_thread = true;  // every marker on the thread of the frame
};

// Returns the markers of frame `frame_id` on the trail, and whether all are on `thread`.
FrameMarkers frame_markers(openrac::crash::BreadcrumbThread thread, std::int64_t frame_id) {
    using namespace openrac::crash;
    FrameMarkers markers;
    Breadcrumbs::Snapshot entries{};
    const auto count = breadcrumbs().snapshot(entries);

    // The trail holds earlier frames too; only this frame's markers count.
    for (std::size_t i = 0; i < count; ++i) {
        // This frame's marker.
        if (entries[i].value == frame_id) {
            markers.correct_thread &= entries[i].thread == thread;
            markers.clear |= std::string_view(entries[i].message) == "frame clear";
            markers.hud |= std::string_view(entries[i].message) == "hud";
        }
    }

    return markers;
}

// Actual renderer passes inherit either trail's frame and leave the rendered pixels unchanged.
void test_pass_breadcrumbs(Renderer& renderer, const FrameInput& input, FrameBuffer& frame) {
    using namespace openrac::crash;
    const auto baseline = frame.read_rgba();

    // Once on the main thread's trail and once on the render thread's.
    for (const auto thread : {BreadcrumbThread::Main, BreadcrumbThread::Render}) {
        const std::int64_t frame_id = thread == BreadcrumbThread::Main ? 9001 : 9002;

        {
            const BreadcrumbScope context(thread, frame_id);
            renderer.render(input, {frame.id(), kWidth, kHeight});
        }
        const FrameMarkers markers = frame_markers(thread, frame_id);

        CHECK(markers.clear && markers.hud && markers.correct_thread);
        CHECK(frame.read_rgba() == baseline);
    }
}

// Draws the scene of packets() into `frame`, checks its pixels, and that a second frame from the
// same packets draws the same.
void test_scene(Renderer& renderer, FrameBuffer& frame) {
    const std::vector<std::uint8_t> hud = packets();
    FrameInput input;

    input.packets[static_cast<std::size_t>(Bucket::Hud)] = hud;
    renderer.render(input, {frame.id(), kWidth, kHeight});
    const Pixels px{frame.read_rgba()};

    CHECK(renderer.last_stats().draw_calls >= 8);
    CHECK(close(px.at(15, 30), {0xFF, 0, 0}, 15, 30));            // red
    CHECK(close(px.at(20, 40), {0, 0, 0}, 20, 40));               // newly cleared panel over red
    CHECK(close(px.at(40, 30), {0x7F, 0, 0x7F}, 40, 30));         // half blue over red
    CHECK(close(px.at(60, 30), {0, 0, 0x7F}, 60, 30));            // half blue over black
    CHECK(close(px.at(5, 5), {0, 0, 0}, 5, 5));                   // the clear colour
    CHECK(close(px.at(105, 105), {0, 0xFF, 0x30}, 105, 105));     // texel (0, 0)
    CHECK(close(px.at(135, 105), {0x30, 0xCF, 0x30}, 135, 105));  // texel (3, 0)
    CHECK(close(px.at(105, 135), {0xC0, 0x3F, 0x30}, 105, 135));  // texel (0, 3)
    CHECK(close(px.at(165, 105), {0x08, 0x20, 0xF7}, 165, 105));  // index 0x08
    CHECK(close(px.at(195, 105), {0x10, 0x20, 0xEF}, 195, 105));  // index 0x10
    CHECK(close(px.at(195, 135), {0xFF, 0x20, 0x00}, 195, 135));  // index 0xFF
    CHECK(close(px.at(240, 240), {0, 0xFF, 0}, 240, 240));        // the nearer green stays
    CHECK(close(px.at(280, 280), {0, 0, 0xFF}, 280, 280));        // blue where nothing is nearer
    CHECK(close(px.at(310, 310), {0xFF, 0xFF, 0xFF}, 310, 310));
    CHECK(close(px.at(290, 310), {0, 0, 0}, 290, 310));  // scissored out
    CHECK(close(px.at(330, 330), {0, 0, 0}, 330, 330));
    CHECK(close(px.at(420, 30), {0, 0, 0}, 420, 30));          // failed, KEEP
    CHECK(close(px.at(470, 30), {0xFF, 0xFF, 0}, 470, 30));    // failed, FB_ONLY: colour written
    CHECK(close(px.at(380, 420), {0x7F, 0x3F, 0}, 380, 420));  // As 0xFF: twice Cs, nearly
    CHECK(close(px.at(440, 420), {0x60, 0x30, 0}, 440, 420));  // FIX 0xC0: Cs and a half
    const std::uint32_t mixed = px.at(50, 370);

    CHECK((mixed & 0xFF) > 0x20 && ((mixed >> 8) & 0xFF) > 0x20 && ((mixed >> 16) & 0xFF) > 0x20);

    // A second frame from the same packets draws the same (the uploads are
    // cached, the registers keep their values).
    renderer.render(input, {frame.id(), kWidth, kHeight});
    CHECK(frame.read_rgba() == px.rgba);
}

// Checks the window's last columns when it is four times the chip's picture.
void test_window_edge(Renderer& renderer) {
    // Four times the chip's picture: a sprite from half a pixel past the screen's last column (the
    // HUD's air meter slid away) covers no pixel of the chip and leaves none in the window; one
    // from half a pixel before it fills the last game column (from half a game pixel before it, as
    // the whole 2D layer sits on the window: DirectRenderer, convert).
    std::string error;
    constexpr int kScale = 4;
    FrameBuffer big;

    CHECK(big.create(kWidth * kScale, kHeight * kScale, error));
    GifBuilder p;

    p
        .ad({{gs::kTest1,
              openrac::test::test_reg(
                  false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
              )},
             {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             {gs::kRgbaq, rgbaq(0xFF, 0, 0, 0x80)},
             {gs::kXyz2, xyz2(511.5, 100, 0)},
             {gs::kXyz2, xyz2(553.5, 200, 0)},
             {gs::kRgbaq, rgbaq(0, 0xFF, 0, 0x80)},
             {gs::kXyz2, xyz2(510.5, 300, 0)},
             {gs::kXyz2, xyz2(552.5, 400, 0)}},
            true);
    FrameInput scaled;

    scaled.packets[static_cast<std::size_t>(Bucket::Hud)] = p.bytes;
    renderer.render(scaled, {big.id(), kWidth * kScale, kHeight * kScale});
    const std::vector<std::uint8_t> rgba = big.read_rgba();

    auto at = [&](int x, int y) {
        const auto i = (static_cast<std::size_t>(y) * kWidth * kScale + x) * 4;
        return static_cast<std::uint32_t>(rgba[i] | (rgba[i + 1] << 8) | (rgba[i + 2] << 16));
    };

    // The last four columns of the window.
    for (int x = kWidth * kScale - 4; x < kWidth * kScale; ++x) {
        CHECK(close(at(x, 150 * kScale), {0, 0, 0}, x, 150 * kScale));
        CHECK(close(at(x, 350 * kScale), {0, 0xFF, 0}, x, 350 * kScale));
    }

    CHECK(
        close(at(kWidth * kScale - 7, 350 * kScale), {0, 0, 0}, kWidth * kScale - 7, 350 * kScale)
    );
    big.release();
}

// Checks that tiles marked `whole` cover the widescreen sides of a picture `picture` of the window
// wide, and unmarked ones keep the original picture's width.
void check_tiles(Renderer& renderer, float picture, bool whole) {
    std::string error;
    FrameBuffer wide;
    constexpr int kWideWidth = 768;

    CHECK(wide.create(kWideWidth, kHeight, error));
    GifBuilder tiles;

    tiles.image(0x1000, 1, gs::kPsmct32, 1, 1, {0xFF, 0, 0, 0x80});
    tiles.ad(
        {{gs::kTest1,
          openrac::test::test_reg(
              false, gs::AlphaTest::Always, 0, gs::AlphaFail::Keep, gs::DepthTest::Always
          )},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
         {gs::kTex0_1, openrac::test::tex0(0x1000, 1, gs::kPsmct32, 0, 0, true)},
         {gs::kTex1_1, 0},
         {0x7F, (GifInterpreter::kWholeMarker << 48) | (whole ? 1u : 0u)}}
    );

    // Tiles of 32 pixels over the whole picture.
    for (int y = 0; y < kHeight; y += 32) {
        // Each tile of the row.
        for (int x = 0; x < kWidth; x += 32) {
            tiles.ad(
                {{gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
                 {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80)},
                 {gs::kUv, openrac::test::uv(0, 0)},
                 {gs::kXyz2, xyz2(x, y, 0)},
                 {gs::kUv, openrac::test::uv(1, 1)},
                 {gs::kXyz2, xyz2(x + 32, y + 32, 0)}}
            );
        }
    }

    tiles.ad({{0x7F, GifInterpreter::kWholeMarker << 48}}, true);
    FrameInput tiled;

    tiled.packets[static_cast<std::size_t>(Bucket::Hud)] = tiles.bytes;
    renderer.render(tiled, {wide.id(), kWideWidth, kHeight, picture});
    const auto pixels = wide.read_rgba();

    auto red = [&](int x) {
        return pixels[(std::size_t{200} * kWideWidth + x) * 4];
    };
    CHECK(red(kWideWidth / 2) > 250);
    CHECK((red(4) > 250) == (whole || picture == 1.0f));
    CHECK((red(kWideWidth - 5) > 250) == (whole || picture == 1.0f));
}

// Checks tiles over each picture width, both marked as covering the whole window and not.
void test_widescreen_tiles(Renderer& renderer) {
    // A full-screen effect made of textured tiles must cover widescreen sides.
    // Unmarked HUD textures retain the original picture's width.
    for (const float picture : {1.0f, 5.0f / 6.0f, 0.75f, 0.5f}) {
        // Tiles marked as covering the whole window, and tiles left unmarked.
        for (const bool whole : {false, true}) {
            check_tiles(renderer, picture, whole);
        }
    }
}

}  // namespace

// Opens a GL context, runs the skipped tick check, then draws the scene and checks its pixels,
// the repeat, the window's edge at four times the size, and widescreen tiles.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // Without a context nothing can be drawn, so the test is skipped.
    if (!context.open(why)) {
        std::printf("SKIP: no OpenGL 4.1 core context: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_skipped_tick_uploads();

    Renderer renderer;
    std::string error;

    CHECK(renderer.add_game_renderers(error));
    CHECK(renderer.init(error));

    // A renderer that did not start cannot draw the scene.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    FrameBuffer frame;

    // Without a framebuffer there is nothing to read back.
    if (!frame.create(kWidth, kHeight, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    test_scene(renderer, frame);
    test_window_edge(renderer);
    test_widescreen_tiles(renderer);

    frame.release();
    renderer.release();

    return openrac::test::result();
}
