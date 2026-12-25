// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer on a real GPU context (headless: SDL's offscreen
// driver, Mesa's llvmpipe in CI): recorded quads drawn into a 512 x 448
// framebuffer through the Renderer, then pixels read back. Skipped (exit 77)
// where no Vulkan device can be made.
//
// The expected colours are the console's blend and test rules worked out by hand for each quad, within
// a step of 3 for the GPU's rounding.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "common/breadcrumbs.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/direct/direct.h"
#include "polaris/gpu/target.h"
#include "renderer_gl_context.h"
#include "tests/gl_calls/gl_calls.h"
#include "ui_frame.h"

namespace {

using namespace openrac::renderer;
using openrac::test::blended;
using openrac::test::flat_rect;
using openrac::test::tex0;
using openrac::test::textured;
using openrac::test::UiFrame;
namespace gs = openrac::renderer::gs;

// White at the games' full strength.
constexpr std::uint32_t kGrey = 0x8080'8080u;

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

// Adds to `frame` a red rectangle and a blue one blended over its right half.
void add_rects(UiFrame& frame) {
    // 1. Red, 10 to 49 square. 2. Blue at alpha 0x40 (half) over its right half.
    frame.quad(flat_rect({10, 10}, {50, 50}, 0x8000'00FFu));
    frame.quad(blended(flat_rect({30, 10}, {70, 50}, 0x40FF'0000u)));
}

// Adds to `frame` a 4 x 4 32-bit image and an 8-bit one with its palette, each drawn.
void add_images(UiFrame& frame) {
    constexpr std::uint32_t kImage = 0x1000;
    constexpr std::uint32_t kPalette = 0x2000;
    constexpr std::uint32_t kIndices = 0x2100;
    // 3. The 32-bit image, drawn 40 x 40.
    std::vector<std::uint8_t> texels;

    // Sixteen texels of a red ramp against a green one.
    for (int i = 0; i < 16; ++i) {
        texels.insert(
            texels.end(),
            {static_cast<std::uint8_t>(i * 16), static_cast<std::uint8_t>(255 - i * 16), 0x30, 0x80}
        );
    }

    frame.image(kImage, 4, 4, texels);
    frame.quad(textured(
        flat_rect({100, 100}, {140, 140}, kGrey), tex0(kImage, 1, gs::kPsmct32, 2, 2, true), {4, 4}
    ));

    // 4. The 8-bit image with its 256 colours in the console's order.
    std::vector<std::uint8_t> palette(std::size_t{256} * 4);

    // Each palette index sits where that order puts it.
    for (std::uint32_t i = 0; i < 256; ++i) {
        const std::uint32_t at = csm1_position(i) * 4;

        palette[at] = static_cast<std::uint8_t>(i);
        palette[at + 1] = 0x20;
        palette[at + 2] = static_cast<std::uint8_t>(255 - i);
        palette[at + 3] = 0x80;
    }

    frame.image(kPalette, 16, 16, palette);
    frame.image(kIndices, 2, 2, {0x08, 0x10, 0x00, 0xFF}, gs::kPsmt8);
    frame.quad(textured(
        flat_rect({160, 100}, {200, 140}, kGrey),
        tex0(kIndices, 1, gs::kPsmt8, 1, 1, true, kPalette, gs::kPsmct32),
        {2, 2}
    ));
}

// Adds to `frame` rectangles drawn through a depth test, a scissor and an alpha test.
void add_tests(UiFrame& frame) {
    // 5. Depth, reversed as on the console: green near (1000), then blue farther (500), drawn only
    // where nothing is nearer, overlapping it.
    UiQuad near_rect = flat_rect({200, 200}, {260, 260}, 0x8000'FF00u, 1000);
    UiQuad far_rect = flat_rect({230, 230}, {290, 290}, 0x80FF'0000u, 500);

    near_rect.state.depth = far_rect.state.depth = {true, DepthCompare::GreaterEqual};
    frame.quad(near_rect);
    frame.quad(far_rect);

    // 6. The scissor clips a white rectangle to 300..319.
    UiQuad cut = flat_rect({280, 280}, {340, 340}, 0x80FF'FFFFu);

    cut.scissor = {300, 319, 300, 319};
    frame.quad(cut);

    // 7. An alpha test for 0x40 or more: a rectangle at alpha 0x20 fails and keeps nothing; one that
    // keeps a failed pixel's colour still writes it.
    UiQuad failed = flat_rect({400, 10}, {440, 50}, 0x2000'FFFFu);
    UiQuad kept = flat_rect({450, 10}, {490, 50}, 0x2000'FFFFu);

    failed.state.alpha_test = {Compare::GreaterEqual, 0x40, FailWrites::Nothing};
    kept.state.alpha_test = {Compare::GreaterEqual, 0x40, FailWrites::Colour};
    frame.quad(failed);
    frame.quad(kept);
}

// Adds to `frame` a shaded quad and two rectangles blended with weights above 1.
void add_shades_and_weights(UiFrame& frame) {
    // 8. Shaded between red, green, blue and red corners.
    UiQuad shaded = flat_rect({20, 300}, {120, 400});

    shaded.flags = kUiFlat | kUiOpaque | kUiCorners | kUiShaded;
    shaded.corners[0] = shaded.corners[3] = 0x8000'00FFu;
    shaded.corners[1] = 0x8000'FF00u;
    shaded.corners[2] = 0x80FF'0000u;
    frame.quad(shaded);

    // 9. Weights above 1, which the GPU's factors would clamp: the source by its alpha 0xFF and by
    // the constant 0xC0, added to black (Oltanis's ice adds its layers so).
    Blend constant = Blend::of(BlendMode::Add);

    constant.weight = BlendWeight::Constant;
    constant.constant = 1.5f;
    frame.quad(blended(flat_rect({360, 400}, {400, 440}, 0xFF00'2040u), Blend::of(BlendMode::Add)));
    frame.quad(blended(flat_rect({420, 400}, {460, 440}, 0x8000'2040u), constant));
}

// Adds to `frame` a panel whose first draw is rejected, then sampled by a later quad.
void add_rejected_panel(UiFrame& frame) {
    // A rejected first draw leaves the panel unallocated until a later quad samples it.
    constexpr std::uint32_t kPlace = 0x3000;
    UiQuad rejected = flat_rect({20, 20}, {40, 40}, 0x8000'00FFu);

    rejected.state.depth = {true, DepthCompare::Never};
    frame.panel(kRecordedTargets, 256, 256, kPlace);
    frame.quad(rejected);
    frame.command(FrameOp::TargetEnd);
    frame.quad(textured(
        flat_rect({17, 34}, {25, 45}, kGrey), tex0(kPlace, 4, gs::kPsmct32, 8, 8, true), {256, 256}
    ));
}

// Returns the scene the checks read: rectangles, images, depth, scissor, alpha test, shades and a
// panel drawn after a rejected draw.
UiFrame scene() {
    UiFrame frame;

    add_rects(frame);
    add_images(frame);
    add_tests(frame);
    add_shades_and_weights(frame);
    add_rejected_panel(frame);

    return frame;
}

// Returns what the renderer draws `frame` from.
FrameInput input_of(const UiFrame& frame) {
    FrameInput input;

    input.recording = &frame.recording;
    input.splices = frame.splices;

    return input;
}

// Declared here for test_images_of_a_skipped_tick, which ends with it.
void test_pass_breadcrumbs(Renderer& renderer, const FrameInput& input, FrameBuffer& frame);

// Checks that `direct` keeps a skipped tick's image in `renderer`.
void check_skipped_tick_kept(Renderer& renderer, DirectRenderer* direct) {
    UiFrame skipped;
    std::vector<std::uint8_t> green;

    // Sixteen green texels for the 4 x 4 image.
    for (int i = 0; i < 16; ++i) {
        green.insert(green.end(), {0, 255, 0, 128});
    }

    skipped.image(0x1000, 4, 4, green);
    skipped.quad(flat_rect({10, 10}, {20, 20}, 0x8000'00FFu));
    direct->keep_images(skipped.recording, skipped.splices);
    const auto kept = renderer.textures()
                          .resolve(gs::Tex0::decode(tex0(0x1000, 1, gs::kPsmct32, 2, 2, true)), {});

    CHECK(kept != renderer.textures().placeholder());
}

// A skipped tick keeps an image sent once, but none of what that tick draws.
void test_images_of_a_skipped_tick() {
    Renderer renderer;
    auto hud = std::make_unique<DirectRenderer>("hud", Bucket::Hud);
    auto* direct = hud.get();
    std::string error;

    CHECK(renderer.add(std::move(hud), error));
    CHECK(renderer.init(error));
    // Gameplay can skip only after an initial frame has populated the GPU's fallback texture.
    renderer.textures().gpu_texture(renderer.textures().placeholder());
    check_skipped_tick_kept(renderer, direct);
    UiFrame shown;

    shown.quad(textured(
        flat_rect({30, 30}, {40, 40}, kGrey), tex0(0x1000, 1, gs::kPsmct32, 2, 2, true), {4, 4}
    ));
    FrameBuffer frame;

    CHECK(frame.create(kWidth, kHeight, error));
    FrameInput input = input_of(shown);

    // The window can discard world depth before a HUD whose depth tests always pass.
    input.passes.at(AfterWorld::KeepWorld) = [](const auto&) {
        using namespace openrac::gl;

        constexpr GLenum kDiscarded[] = {GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, kDiscarded);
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

// Draws scene() into `frame`, checks its pixels, and that a second frame of it draws the same.
void test_scene(Renderer& renderer, FrameBuffer& frame) {
    const UiFrame shown = scene();
    const FrameInput input = input_of(shown);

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
    CHECK(close(px.at(420, 30), {0, 0, 0}, 420, 30));        // failed, nothing kept
    CHECK(close(px.at(470, 30), {0xFF, 0xFF, 0}, 470, 30));  // failed, its colour kept
    CHECK(
        close(px.at(380, 420), {0x7F, 0x3F, 0}, 380, 420)
    );  // alpha 0xFF: twice the source, nearly
    CHECK(close(px.at(440, 420), {0x60, 0x30, 0}, 440, 420));  // 1.5 times the source
    const std::uint32_t mixed = px.at(45, 345);                // inside the shades' first triangle

    CHECK((mixed & 0xFF) > 0x20 && ((mixed >> 8) & 0xFF) > 0x20 && ((mixed >> 16) & 0xFF) > 0x20);

    // A second frame of the same commands draws the same.
    renderer.render(input, {frame.id(), kWidth, kHeight});
    CHECK(frame.read_rgba() == px.rgba);
}

// Checks the window's last columns when it is four times the game's picture.
void test_window_edge(Renderer& renderer) {
    // Four times the game's picture: a sprite from half a pixel past the screen's last column (the
    // HUD's air meter slid away) covers no pixel of the game and leaves none in the window; one
    // from half a pixel before it fills the last game column (from half a game pixel before it, as
    // the whole 2D layer sits on the window: UiPainter::convert).
    std::string error;
    constexpr int kScale = 4;
    FrameBuffer big;

    CHECK(big.create(kWidth * kScale, kHeight * kScale, error));
    UiFrame edges;

    edges.quad(flat_rect({511.5, 100}, {553.5, 200}, 0x8000'00FFu));
    edges.quad(flat_rect({510.5, 300}, {552.5, 400}, 0x8000'FF00u));
    const FrameInput scaled = input_of(edges);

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

// Adds the 2D renderer to `renderer` and starts it. False, with the reason in `error`, when it does
// not start.
bool add_direct(Renderer& renderer, std::string& error) {
    return renderer.add(std::make_unique<DirectRenderer>("hud", Bucket::Hud), error) != nullptr
           && renderer.init(error);
}

// Checks that tiles drawn under FrameOp::Wide (`whole`) cover the widescreen sides of a picture
// `picture` of the window wide, and others keep the original picture's width.
void check_tiles(Renderer& renderer, float picture, bool whole) {
    std::string error;
    FrameBuffer wide;
    constexpr int kWideWidth = 768;

    CHECK(wide.create(kWideWidth, kHeight, error));
    constexpr int kTile = 32;
    const std::uint64_t image = tex0(0x1000, 1, gs::kPsmct32, 0, 0, true);
    UiFrame tiles;

    tiles.command(FrameOp::Wide, whole ? 1 : 0);
    tiles.image(0x1000, 1, 1, {0xFF, 0, 0, 0x80});

    // Tiles over the whole picture.
    for (int y = 0; y < kHeight; y += kTile) {
        // Each tile of the row.
        for (int x = 0; x < kWidth; x += kTile) {
            const openrac::test::Point from{static_cast<double>(x), static_cast<double>(y)};

            tiles.quad(
                textured(flat_rect(from, {from.x + kTile, from.y + kTile}, kGrey), image, {1, 1})
            );
        }
    }

    const FrameInput tiled = input_of(tiles);

    renderer.render(tiled, {wide.id(), kWideWidth, kHeight, picture});
    const auto pixels = wide.read_rgba();

    auto red = [&](int x) {
        return pixels[(std::size_t{200} * kWideWidth + x) * 4];
    };
    CHECK(red(kWideWidth / 2) > 250);
    CHECK((red(4) > 250) == (whole || picture == 1.0f));
    CHECK((red(kWideWidth - 5) > 250) == (whole || picture == 1.0f));
}

// Checks that a screen effect weighed by distance keeps the world's depth, which the frame lets go
// before a HUD that does not read it; and that one over the whole frame does not.
void test_a_screen_effects_depth_is_kept(Renderer& renderer, FrameBuffer& frame) {
    // The effect's depth in the game's units: none, then one far off.
    for (const std::uint32_t depth : {0U, 0x1000U}) {
        UiFrame effects;
        ScreenEffect effect;

        effect.kind = ScreenEffectKind::Soften;
        effect.depth = depth;
        effect.near_plane = 1.0f;
        effect.far_plane = 1000.0f;
        effects.recording.screen_effects.push_back(effect);
        effects.command(FrameOp::ScreenEffect);

        FrameInput input = input_of(effects);
        RenderTarget target{frame.id(), kWidth, kHeight};

        target.depth_lens = {0.0f, 1.0f};

        // As the frontend does before the HUD (retain_world, scene_hud.cpp).
        input.passes.at(AfterWorld::KeepWorld) = [&](const auto& drawn) {
            CHECK(renderer.hud_reads_depth() == (depth != 0));

            // Read after this, the depth would stop the frame.
            if (!renderer.hud_reads_depth()) {
                gpu::drop(drawn.framebuffer, gpu::kDepth);
            }
        };
        renderer.render(input, target);
    }
}

// Checks that an effect weighed by distance can follow a render that keeps its depth, as a split
// screen view's does (render_view, split_views.cpp).
void test_a_views_depth_is_kept(Renderer& renderer, FrameBuffer& frame) {
    RenderTarget target{frame.id(), kWidth, kHeight};
    ScreenEffect effect;
    ScreenEffects effects;
    FrameInput input;

    target.depth_lens = {0.0f, 1.0f};
    effect.kind = ScreenEffectKind::Soften;
    effect.depth = 0x1000U;
    effect.near_plane = 1.0f;
    effect.far_plane = 1000.0f;
    input.keep_depth = true;
    renderer.render(input, target);

    // Let go, the depth would stop the effect.
    try {
        effects.apply(effect, target, frame.resolved());
    } catch (const std::runtime_error& failure) {
        std::fprintf(stderr, "%s\n", failure.what());
        CHECK(false);
    }

    effects.release();
}

// Checks tiles over each picture width, both covering the whole window and not.
void test_widescreen_tiles() {
    Renderer renderer;
    std::string error;

    CHECK(add_direct(renderer, error));

    // A full-screen effect made of textured tiles must cover widescreen sides.
    // Other HUD textures retain the original picture's width.
    for (const float picture : {1.0f, 5.0f / 6.0f, 0.75f, 0.5f}) {
        // Tiles covering the whole window, and tiles that keep the picture's place.
        for (const bool whole : {false, true}) {
            check_tiles(renderer, picture, whole);
        }
    }

    renderer.release();
}

}  // namespace

// Opens a GPU context, runs the skipped tick check, then draws the scene and checks its pixels,
// the repeat, the window's edge at four times the size, and widescreen tiles.
int main() {
    openrac::test::GlContext context;
    std::string why;

    // Without a context nothing can be drawn, so the test is skipped.
    if (!context.open(why)) {
        std::printf("SKIP: no Vulkan device: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    test_images_of_a_skipped_tick();

    Renderer renderer;
    std::string error;

    CHECK(add_direct(renderer, error));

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
    test_a_screen_effects_depth_is_kept(renderer, frame);
    test_a_views_depth_is_kept(renderer, frame);
    test_widescreen_tiles();

    frame.release();
    renderer.release();

    return openrac::test::result();
}
