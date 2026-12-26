// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's painter (polaris/features/direct/ui_painter.h): recorded commands in, triangles and draws
// out. Synthetic frames; no GPU is used.

#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/features/direct/ui_painter.h"
#include "ui_frame.h"

namespace {

using namespace openrac::renderer;
using openrac::test::blended;
using openrac::test::flat_rect;
using openrac::test::strip;
using openrac::test::tex0;
using openrac::test::textured;
using openrac::test::UiFrame;

namespace gs = openrac::renderer::gs;

// Where the tests put an image, and where a panel is sampled, in the game's texture memory.
constexpr std::uint32_t kImage = 0x800;
constexpr std::uint32_t kPlace = 0x2000;

// White at the games' full strength.
constexpr std::uint32_t kGrey = 0x8080'8080u;

// Returns whether `a` and `b` agree to within float rounding (1e-4).
bool near(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}

// Paints `quads`, one command each, with `painter`.
void paint(UiPainter& painter, std::initializer_list<UiQuad> quads) {
    UiFrame frame;

    // The quads in order.
    for (const UiQuad& quad : quads) {
        frame.quad(quad);
    }

    frame.paint(painter);
}

// Returns the 32-bit texels of a grey image of `width` x `height`.
std::vector<std::uint8_t> grey_image(std::uint32_t width, std::uint32_t height) {
    return std::vector<std::uint8_t>(std::size_t{width} * height * 4, 0x40);
}

// Checks that one rectangle becomes two triangles in one draw, at its corners and depth.
void test_rectangle() {
    TexturePool textures;
    UiPainter painter(textures);

    paint(painter, {flat_rect({0, 0}, {256, 224}, 0x8000'00FFu, 100)});
    CHECK(painter.vertices().size() == 6);
    CHECK(painter.draws().size() == 1);
    // At their own positions: the shader moves them on by a fraction of the target's pixel (the
    // console samples pixels at their integer coordinates, the GPU at their centres).
    const DirectVertex& first = painter.vertices()[0];

    CHECK(near(first.x, -1.0f) && near(first.y, 1.0f));  // the top left corner
    const DirectVertex& last = painter.vertices()[4];

    CHECK(near(last.x, 0.0f) && near(last.y, 0.0f));  // the centre of the screen
    CHECK(first.rgba[0] == 0xFF && first.rgba[3] == 0x80);
    // Depth: 100 of a 24-bit buffer.
    CHECK(near(first.z, static_cast<float>(100.0 / 16777215.0 * 2.0 - 1.0)));
}

// Paints a square, a second one between `op` on and `op` off, and a third.
void paint_squares_with(UiPainter& painter, FrameOp op) {
    UiFrame frame;

    // The command goes on before the second square and off before the third.
    for (std::uint32_t n = 0; n < 3; ++n) {
        // No command comes before the first square.
        if (n > 0) {
            frame.command(op, n == 1 ? 1 : 0);
        }

        frame.quad(flat_rect({0, 0}, {64, 64}));
    }

    frame.paint(painter);
}

// Paints a square in the frame after one that ended with `op` on.
void paint_square_after_frame_with(UiPainter& painter, FrameOp op) {
    UiFrame open;

    open.command(op, 1);
    open.paint(painter);
    painter.clear();
    paint(painter, {flat_rect({0, 0}, {64, 64})});
}

// Draws between FrameOp::Unclipped on and off keep the picture's place but are not cut at its
// sides, and are not the whole target's.
void test_unclipped_keeps_the_place_but_not_the_cut() {
    TexturePool textures;
    UiPainter painter(textures);

    paint_squares_with(painter, FrameOp::Unclipped);

    // Three squares of two triangles (six vertices) each, one draw each.
    CHECK(painter.vertices().size() == std::size_t{3} * 6);
    CHECK(painter.draws().size() == 3);

    // The draws are read only when all three are there.
    if (painter.draws().size() == 3) {
        CHECK(!painter.draws()[0].state.unclipped);
        CHECK(painter.draws()[1].state.unclipped && !painter.draws()[1].state.whole);
        CHECK(!painter.draws()[2].state.unclipped);
    }
}

// A frame that ends with FrameOp::Unclipped on does not carry it into the next frame.
void test_a_new_frame_starts_clipped() {
    TexturePool textures;
    UiPainter painter(textures);

    paint_square_after_frame_with(painter, FrameOp::Unclipped);
    CHECK(painter.draws().size() == 1 && !painter.draws()[0].state.unclipped);
}

// Between FrameOp::Wide on and off the draws are the whole target's (a picture's backdrop); the
// draw after it is the picture's again, and so is the next frame's.
void test_whole_target() {
    TexturePool textures;
    UiPainter painter(textures);

    paint_squares_with(painter, FrameOp::Wide);
    CHECK(painter.vertices().size() == 18);
    CHECK(painter.draws().size() == 3);

    // The draws are read only when all three are there.
    if (painter.draws().size() == 3) {
        CHECK(!painter.draws()[0].state.whole);
        CHECK(painter.draws()[1].state.whole);
        CHECK(!painter.draws()[2].state.whole);
    }

    painter.clear();
    paint_square_after_frame_with(painter, FrameOp::Wide);
    CHECK(painter.draws().size() == 1 && !painter.draws()[0].state.whole);
}

// Checks that quads of one state share a draw, and that blending, a scissor and the state's own
// return start new ones.
void test_draw_groups() {
    TexturePool textures;
    UiPainter painter(textures);
    UiQuad cut = blended(flat_rect({0, 16}, {4, 20}));

    cut.scissor = {0, 100, 0, 100};
    paint(
        painter,
        {flat_rect({0, 0}, {4, 4}),
         // Same state: merged into the first draw.
         flat_rect({8, 0}, {12, 4}),
         blended(flat_rect({0, 8}, {4, 12})),
         cut,
         flat_rect({0, 24}, {4, 28})}
    );
    CHECK(painter.draws().size() == 4);

    // The draws are read only when all four are there.
    if (painter.draws().size() == 4) {
        CHECK(painter.draws()[0].count == 12);
        CHECK(painter.draws()[1].state.blend.enabled);
        CHECK(painter.draws()[2].state.scissor.x1 == 100);
        CHECK(painter.draws()[3].state.scissor.x1 == 511);
        CHECK(!painter.draws()[3].state.blend.enabled);
    }
}

// Returns how many vertices `quad` draws, on a picture of `picture` of the target, `wide` when the
// HUD is at the target's sides.
std::size_t vertices(const UiQuad& quad, float picture = 1.0f, bool wide = false) {
    TexturePool textures;
    UiPainter painter(textures);

    painter.set_picture(picture, wide);
    paint(painter, {quad});

    return painter.vertices().size();
}

// The console fills a pixel only when its sample point, its integer coordinates, is inside the
// primitive and the scissor; a primitive between two samples draws nothing. Drawn bigger than the
// console's picture, the GPU would fill the window pixels there: the HUD's air meter slid off the
// screen's right edge (from 511.5, the game's half-pixel offset) left a line in the last column.
void test_no_sample_no_pixel() {
    // Past the last column (511): sample 512 on is out of the scissor. Half a pixel further in it
    // covers column 511. The same as a strip (the meter's picture), two triangles.
    CHECK(vertices(flat_rect({511.5, 100}, {553.5, 292})) == 0);
    CHECK(vertices(flat_rect({510.5, 100}, {552.5, 292})) == 6);
    CHECK(vertices(strip(flat_rect({511.5, 100}, {553.5, 292}))) == 0);
    CHECK(vertices(strip(flat_rect({510.5, 100}, {552.5, 292}))) == 6);
    // Thinner than a pixel between two rows: nothing; one sixteenth over a row: that row.
    CHECK(vertices(flat_rect({10, 100.0625}, {50, 100.9375})) == 0);
    CHECK(vertices(flat_rect({10, 100}, {50, 100.0625})) == 6);
    // Nothing of no width; the right edge is out (x0 <= x < x1).
    CHECK(vertices(flat_rect({10, 10}, {10, 50})) == 0);
    // Below the last line (447).
    CHECK(vertices(flat_rect({10, 447.5}, {50, 480})) == 0);

    // Outside a smaller scissor, by its own columns (300 to 319), and half a pixel inside.
    UiQuad outside = flat_rect({319.5, 300}, {340, 319});
    UiQuad inside = flat_rect({318.5, 300}, {340, 319});

    outside.scissor = inside.scissor = {300, 319, 300, 319};
    CHECK(vertices(outside) == 0);
    CHECK(vertices(inside) == 6);
}

// The last columns of a 16:9 target (picture 0.75 of it) with the HUD at its sides: the screen is 85
// whole pixels wider on each side (as far as the HUD is moved out), so 596 is its last column there.
// Without the HUD at the sides the picture's own columns are all there is.
void test_the_hud_at_the_sides() {
    constexpr float kPicture = 0.75f;

    CHECK(vertices(flat_rect({596.5, 100}, {638.5, 292}), kPicture, true) == 0);
    CHECK(vertices(flat_rect({595.5, 100}, {637.5, 292}), kPicture, true) == 6);
    CHECK(vertices(flat_rect({-85.5, 100}, {-84.5, 292}), kPicture, true) == 6);
    CHECK(vertices(flat_rect({-86.5, 100}, {-85.5, 292}), kPicture, true) == 0);
    CHECK(vertices(flat_rect({595.5, 100}, {637.5, 292}), kPicture, false) == 0);
}

// A plain fill over the screen's last column or line goes on to its edge: the game's fills run
// from -0.5 to 511.5, and drawn there they left the right and bottom half pixel unfilled (a line
// of the old picture along them under a fade). Edges inside the screen stay where they are.
void test_fill_to_the_edges() {
    const auto corners = [](openrac::test::Point from, openrac::test::Point to) {
        TexturePool textures;
        UiPainter painter(textures);

        paint(painter, {flat_rect(from, to)});
        CHECK(painter.vertices().size() == 6);

        return painter.vertices().size() == 6
                   ? std::pair{painter.vertices()[0], painter.vertices()[4]}
                   : std::pair{DirectVertex{}, DirectVertex{}};
    };
    const auto [first, last] = corners({-0.5, 99.5}, {511.5, 447.5});

    CHECK(near(first.x, -1.0f - 0.5f / 256.0f) && near(first.y, 1.0f - 99.5f / 224.0f));
    CHECK(near(last.x, 1.0f) && near(last.y, -1.0f));
    const auto [inner_first, inner_last] = corners({9.5, 99.5}, {300.5, 200.5});

    CHECK(near(inner_last.x, 300.5f / 256.0f - 1.0f) && near(inner_last.y, 1.0f - 200.5f / 224.0f));
}

// A full-screen black fill at full strength is the frame's clear before the world (left out: the
// renderer clears) and a fade's last step after it (set_over_world: drawn over the world). Left
// out there, Maktar's arena showed the world unfaded for a tick on each side of its scene's load.
// Over the last picture shown (a tick with no world of its own) nothing clears the frame, so the
// game's clear is drawn, blended or not: the loading slides between planets clear so each tick.
void test_fill_over_the_world() {
    const UiQuad fill = flat_rect({-0.5, -0.5}, {511.5, 447.5});

    const auto drawn = [](const UiQuad& quad, bool over_world, bool over_last_picture) {
        TexturePool textures;
        UiPainter painter(textures);

        painter.set_over_world(over_world);
        painter.set_over_last_picture(over_last_picture);
        paint(painter, {quad});

        return painter.vertices().size();
    };

    CHECK(drawn(blended(fill), false, false) == 0);
    CHECK(drawn(blended(fill), true, false) == 6);
    // Unblended, it is a clear wherever it comes (the weapon upgrade's black, three passes of 16).
    CHECK(drawn(fill, true, false) == 0);
    CHECK(drawn(blended(fill), false, true) == 6);
    CHECK(drawn(fill, false, true) == 6);
}

// A recorded colour clear of the screen is left out, as the renderer has cleared the frame before
// the world. It is drawn over the last picture shown, and in a panel.
void test_recorded_clear() {
    const auto drawn = [](bool over_last_picture, bool panel) {
        TexturePool textures;
        UiPainter painter(textures);
        UiFrame frame;

        // A panel is open when the clear comes.
        if (panel) {
            frame.panel(kRecordedTargets, 64, 64);
        }

        FrameCommand clear;

        clear.op = FrameOp::Clear;
        clear.clear = kClearColour | kClearDepth;
        frame.add(clear);
        painter.set_over_last_picture(over_last_picture);
        frame.paint(painter);

        return painter.vertices().size();
    };

    CHECK(drawn(false, false) == 0);
    CHECK(drawn(true, false) == 6);
    CHECK(drawn(false, true) == 6);
}

// The NTSC games draw into a 416-line buffer, stretched onto the 448-line picture. Its scissor of
// lines 0 to 415 is the picture's 0 to 447: the scale rounded first (448 / 416 as a float, times
// 416) came to a little under 448 and cut the last line, where the cutscene bars left a line of the
// world showing under them. The renderer runs in the EE's rounding mode, toward zero, where that
// product falls short.
void test_scissor_of_a_shorter_buffer() {
    const int rounding = std::fegetround();

    CHECK(std::fesetround(FE_TOWARDZERO) == 0);
    TexturePool textures;
    UiPainter painter(textures);
    // The bottom bar: its lines 364 to 415 (380 to 431 from the 448-line picture's top).
    UiQuad bar = flat_rect({0, 380}, {512, 432});

    bar.origin[1] = (2048 - 208) * 16;
    bar.scissor = {0, 511, 0, 415};
    paint(painter, {bar});
    CHECK(painter.draws().size() == 1 && painter.vertices().size() == 6);

    // The draw is read only when it is there.
    if (painter.draws().size() == 1 && painter.vertices().size() == 6) {
        const PixelRect whole{0, 511, 0, 447};

        CHECK(painter.draws()[0].state.scissor == whole);
        // Its bottom (416) is the picture's bottom edge.
        CHECK(near(painter.vertices()[4].y, -1.0f));
    }

    CHECK(std::fesetround(rounding) == 0);
}

// Writes a marker so the CPU-only test can observe exports without a PNG encoder.
bool save_dump_marker(const std::filesystem::path& file, const Rgba8Image&) {
    return std::ofstream(file).put('x').good();
}

// Keeps a zero-alpha image when an unblended draw follows a blended one of the same pixels.
void test_empty_alpha_draw_export() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openrac_ui_empty_alpha_dump_test";
    std::error_code error;

    fs::remove_all(root, error);
    CHECK(!error);
    texture_pack::configure({}, root, {.save = save_dump_marker});
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;
    // A 4 x 4 image of red without alpha.
    std::vector<std::uint8_t> pixels(std::size_t{4} * 4 * 4);

    pixels[0] = 255;
    frame.image(kImage, 4, 4, pixels);
    const UiQuad quad =
        textured(flat_rect({0, 0}, {8, 8}), tex0(kImage, 1, gs::kPsmct32, 2, 2, true), {4, 4});

    frame.quad(blended(quad));
    frame.paint(painter);
    CHECK(painter.draws().size() == 1);
    CHECK(!fs::exists(root / "Interface"));
    paint(painter, {quad});
    CHECK(painter.draws().size() == 2);
    const Rgba8Image& shown = textures.image(painter.draws().back().state.texture);

    const fs::path saved =
        root / "Interface" / texture_pack::file_name(texture_pack::image_hash(shown));

    CHECK(fs::is_regular_file(saved));
    texture_pack::configure({}, {}, {});
    fs::remove_all(root, error);
    CHECK(!error);
}

// Checks that an image is sampled by the quads after it, and stays for the next frames.
void test_image() {
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;

    const UiQuad quad = textured(
        flat_rect({0, 0}, {8, 8}, kGrey), tex0(kImage, 1, gs::kPsmct32, 2, 2, true), {2, 4}
    );

    frame.image(kImage, 4, 4, grey_image(4, 4));
    frame.quad(quad);
    frame.paint(painter);
    CHECK(painter.draws().size() == 1 && painter.vertices().size() == 6);

    // The draw is read only when it is there.
    if (painter.draws().size() == 1 && painter.vertices().size() == 6) {
        const DirectState& s = painter.draws()[0].state;

        CHECK(s.textured && s.tcc);
        CHECK(s.texture != textures.placeholder());
        CHECK(textures.image(s.texture).texel(0, 0) == rgba(0x40, 0x40, 0x40, 0x40));
        // Texels over the texture's size: 2 of 4 across, 4 of 4 down.
        const DirectVertex& corner = painter.vertices()[4];

        CHECK(near(corner.s, 0.5f) && near(corner.t, 1.0f) && near(corner.q, 1.0f));
    }

    painter.clear();
    painter.begin_frame();
    paint(painter, {quad});
    CHECK(
        painter.draws().size() == 1 && painter.draws()[0].state.texture != textures.placeholder()
    );
}

// A frame that is not drawn keeps its images and draws nothing.
void test_images_of_a_frame_not_drawn() {
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;
    const std::uint64_t image = tex0(kImage, 1, gs::kPsmct32, 2, 2, true);

    frame.quad(flat_rect({0, 0}, {8, 8}));
    frame.image(kImage, 4, 4, grey_image(4, 4));
    painter.keep_images(frame.recording, frame.splices);
    CHECK(painter.draws().empty() && painter.vertices().empty());
    CHECK(textures.resolve(gs::Tex0::decode(image), {}) != textures.placeholder());
}

// A repeating texture that a quad shows once, its texels from one edge to the other, is sampled
// clamped: drawn bigger than the console's picture, the pixels along its edges would blend in the
// texture's other side (the multiplayer loading screen's frame, four quarters meeting at the
// middle, had a line down each seam). One that repeats it keeps the repeat, each way on its own.
void test_repeat_shown_once_is_clamped() {
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;
    const std::uint64_t image = tex0(kImage, 1, gs::kPsmct32, 2, 2, true);

    frame.image(kImage, 4, 4, grey_image(4, 4));
    frame.quad(textured(flat_rect({0, 0}, {8, 8}), image, {4, 4}));
    frame.quad(textured(flat_rect({8, 0}, {16, 8}), image, {8, 4}));
    frame.paint(painter);
    CHECK(painter.draws().size() == 2);

    // The draws are read only when both are there.
    if (painter.draws().size() == 2) {
        CHECK(painter.draws()[0].state.clamp_s && painter.draws()[0].state.clamp_t);
        CHECK(!painter.draws()[1].state.clamp_s && painter.draws()[1].state.clamp_t);
    }
}

// Paints a rectangle into panel kRecordedTargets, sampled at `place`, then `image` put at `at` as
// wide a buffer as `width`, and a quad that samples `place`. Returns that quad's state.
DirectState sampled_after_image(
    UiPainter& painter,
    std::uint32_t place,
    std::uint32_t at,
    std::uint32_t width,
    std::uint32_t height
) {
    UiFrame frame;

    frame.panel(kRecordedTargets, 256, 256, place);
    frame.quad(flat_rect({0, 0}, {16, 16}));
    frame.command(FrameOp::TargetEnd);

    // No image comes between the two when it has no size.
    if (width != 0) {
        frame.image(at, width, height, grey_image(width, height));
    }

    frame.quad(
        textured(flat_rect({0, 0}, {8, 8}), tex0(place, 4, gs::kPsmct32, 2, 2, true), {4, 4})
    );
    frame.paint(painter);
    CHECK(painter.draws().size() == 2);

    return painter.draws().empty() ? DirectState{} : painter.draws().back().state;
}

// A quad that names a panel's place samples the panel, and the world's quads can too.
void test_panel_sampled_by_its_place() {
    TexturePool textures;
    UiPainter painter(textures);
    const DirectState s = sampled_after_image(painter, kPlace, 0, 0, 0);

    CHECK(s.target == 0 && s.source == kRecordedTargets && s.clamp_s && s.clamp_t);
    const auto panels = painter.take_sampled_panels();

    CHECK(panels.size() == 1 && panels[0].block == kPlace && panels[0].id == kRecordedTargets);
}

// An image put where a panel is sampled replaces it, for the 2D's quads and the world's.
void test_image_over_a_panel() {
    TexturePool textures;
    UiPainter painter(textures);
    const DirectState s = sampled_after_image(painter, kPlace, kPlace, 4, 4);

    CHECK(s.source == 0);
    CHECK(painter.take_sampled_panels().empty());
}

// An image that starts below a panel's place and runs over it: the panel is gone. The world's quads
// drawn before the image (Up Your Arsenal's refraction rings through its frame copy) still read what
// was drawn there, once.
void test_image_that_runs_over_a_panel() {
    TexturePool textures;
    UiPainter painter(textures);
    // Two pages in: line 64 of a 256-pixel buffer.
    const DirectState s = sampled_after_image(painter, kPlace + 64, kPlace, 256, 128);

    CHECK(s.source == 0);
    const auto panels = painter.take_sampled_panels();

    CHECK(panels.size() == 1 && panels[0].block == kPlace + 64);
    CHECK(painter.take_sampled_panels().empty());
}

// A panel left open by one part of a frame goes on in the next part, and is closed by a new frame.
void test_panel_left_open() {
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame before;

    before.panel(kRecordedTargets, 64, 64);
    before.paint(painter);
    painter.clear();
    paint(painter, {flat_rect({0, 0}, {8, 8})});
    CHECK(painter.draws().size() == 1 && painter.draws()[0].state.target == kRecordedTargets);
    painter.clear();
    painter.begin_frame();
    paint(painter, {flat_rect({0, 0}, {8, 8})});
    CHECK(painter.draws().size() == 1 && painter.draws()[0].state.target == 0);
}

// A recorded frame: its commands become draws in call order, with native state
// (a fill and a flat item of the same state would share one draw).
void test_recorded_frame() {
    TexturePool textures;
    UiPainter painter(textures);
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

    painter.run(r, splices);
    CHECK(painter.draws().size() == 3);

    // The draws are read only when all three are there.
    if (painter.draws().size() == 3) {
        const DirectState& f = painter.draws()[0].state;

        CHECK(f.blend == Blend::of(BlendMode::Add) && !f.textured && !f.depth_write);
        CHECK(painter.draws()[0].count == 6);
        // The fill's quarter of the screen, in normalised coordinates.
        CHECK(near(painter.vertices()[0].x, -1.0f) && near(painter.vertices()[0].y, 1.0f));
        CHECK(near(painter.vertices()[4].x, 0.0f) && near(painter.vertices()[4].y, 0.0f));
        CHECK(painter.vertices()[0].rgba[3] == 0x40);
        CHECK(painter.draws()[1].state.blend == Blend::of(BlendMode::Mix));
        const DirectState& c = painter.draws()[2].state;

        CHECK(c.colour_writes == 0 && c.depth_write && c.depth.enabled);
        // Cleared to the far value 0 of reversed depth: -1 in the 2D pass's -1..1 clip range (0,
        // as this once checked, is the middle of the buffer, 0.5).
        CHECK(near(painter.vertices()[12].z, -1.0f));
    }
}

// An item of light is added to what is there; the next one is mixed with it again.
void test_added_light() {
    TexturePool textures;
    UiPainter painter(textures);
    FrameRecording r;
    UiItem light;

    light.flags = kUiItemFlat | kUiItemAdd;
    light.x[1] = light.x[3] = 64.0f;
    light.y[2] = light.y[3] = 64.0f;
    UiItem over = light;

    over.flags = kUiItemFlat;
    r.ui_items = {light, over};
    FrameCommand first;

    first.op = FrameOp::UiItem;
    FrameCommand second = first;

    second.index = 1;
    r.commands = {first, second};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}};

    painter.run(r, splices);
    CHECK(painter.draws().size() == 2);

    // The draws are read only when both are there.
    if (painter.draws().size() == 2) {
        CHECK(painter.draws()[0].state.blend == Blend::of(BlendMode::Add));
        CHECK(painter.draws()[1].state.blend == Blend::of(BlendMode::Mix));
    }
}

// A screen warp: a mask writes the target's alpha alone, then the frame kept so far goes over
// itself by that alpha, a part of it over the whole of the target.
void test_masked_zoom() {
    TexturePool textures;
    UiPainter painter(textures);
    FrameRecording r;
    UiItem mask;

    mask.flags = kUiItemFlat | kUiItemMask;
    mask.x[1] = mask.x[3] = 512.0f;
    mask.y[2] = mask.y[3] = 448.0f;
    r.ui_items.push_back(mask);
    FrameCommand item;

    item.op = FrameOp::UiItem;
    FrameCommand snapshot;

    snapshot.op = FrameOp::Snapshot;
    snapshot.index = kZoomPicture;
    FrameCommand zoom;

    zoom.op = FrameOp::Picture;
    zoom.index = kZoomPicture;
    zoom.part = {0.25f, 0.25f, 0.75f, 0.5f};
    zoom.rgba = 0x7F6F6F6Fu;
    zoom.blend = BlendMode::MixByTarget;
    zoom.wide = true;
    r.commands = {item, snapshot, zoom};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}, {0, 2}};

    painter.run(r, splices);
    CHECK(painter.draws().size() == 3);

    // The draws are read only when all three are there.
    if (painter.draws().size() == 3) {
        const DirectState& masked = painter.draws()[0].state;

        CHECK(!masked.blend.enabled && masked.colour_writes == kWriteAlpha);
        CHECK(painter.draws()[1].snapshot == kZoomPicture);
        const DirectState& zoomed = painter.draws()[2].state;
        const DirectVertex& top_left = painter.vertices()[painter.draws()[2].first];

        CHECK(zoomed.snapshot_picture == kZoomPicture && zoomed.linear_mag);
        CHECK(zoomed.combine == TextureCombine::Modulate);
        CHECK(zoomed.blend == Blend::of(BlendMode::MixByTarget));
        // A snapshot's first row is its bottom one.
        CHECK(near(top_left.x, -1.0f) && near(top_left.y, 1.0f));
        CHECK(near(top_left.s, 0.25f) && near(top_left.t, 0.75f));
    }
}

// A recorded screen effect is a draw of no vertices of its own, with the game's values, between
// the draws before and after it; what is drawn after it starts a draw of its own.
void test_recorded_screen_effect() {
    TexturePool textures;
    UiPainter painter(textures);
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

    painter.run(r, splices);
    CHECK(painter.draws().size() == 3);

    // The draws are read only when all three are there.
    if (painter.draws().size() == 3) {
        const DirectDraw& d = painter.draws()[1];

        CHECK(d.count == 0 && d.screen == glow && d.vertexless() && d.draws());
        CHECK(d.state.target == 0);
        CHECK(painter.draws()[0].count == 6 && painter.draws()[2].count == 6);
        CHECK(painter.draws()[2].first == 6);
        CHECK(painter.draws()[0].screen.kind == ScreenEffectKind::None);
    }
}

// A flat item of the 2D layer over the screen's last column or line goes on to its edge, as a
// quad's fill does: the pause menu's darkening runs from -0.5 to 511.5 and -0.5 to 447.5, and
// drawn there it left a line of the undarkened world along the right and bottom. Edges inside the
// screen stay where they are, and so does a textured item.
void test_flat_item_to_the_edges() {
    TexturePool textures;

    auto corners = [&](float x0, float y0, float x1, float y1, std::uint32_t flags) {
        UiPainter painter(textures);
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
        painter.run(r, splices);
        CHECK(painter.vertices().size() == 6);
        return painter.vertices().size() == 6
                   ? std::make_pair(painter.vertices()[0], painter.vertices()[4])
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

// A synthetic flat HUD element needs no image.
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
    UiPainter painter(textures);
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

    painter.run(r, splices);
    constexpr std::size_t kVerticesPerItem = 6;  // Each strip quad becomes two native triangles.

    CHECK(painter.vertices().size() == kVerticesPerItem * r.ui_items.size());

    // The vertices are only read when all the items' are there.
    if (painter.vertices().size() != kVerticesPerItem * r.ui_items.size()) {
        return;  // A failed size check must not turn the diagnostic into an out-of-bounds read.
    }

    constexpr float kShift = 2.0f * kSide / 512.0f;

    const auto x = [](float value) {
        return 2.0f * value / 512.0f - 1.0f;
    };
    CHECK(near(painter.vertices()[0].x, x(8.0f) - kShift));
    // The second part is centred on its own, but overlaps the left element and follows it out.
    CHECK(near(painter.vertices()[kVerticesPerItem].x, x(256.0f) - kShift));
    CHECK(near(painter.vertices()[2 * kVerticesPerItem].x, x(244.0f)));
    CHECK(near(painter.vertices()[3 * kVerticesPerItem].x, x(448.0f) + kShift));
    CHECK(near(painter.vertices()[4 * kVerticesPerItem].x, x(8.0f)));
}

// The words of a line keep their distances: "23 SECONDS TO RESPAWN" about the middle of a match's
// picture stays whole, and a line at the side goes out whole.
void test_line_of_text_stays_whole() {
    TexturePool textures;
    UiPainter painter(textures);
    FrameRecording r;
    constexpr float kSide = 85.0f;

    r.ui_items =
        {placed_item({130.0f, 378.0f, 150.0f, 392.0f}, 1, kSide),
         placed_item({158.0f, 378.0f, 250.0f, 392.0f}, 1, kSide),
         placed_item({262.0f, 378.0f, 290.0f, 392.0f}, 1, kSide),
         placed_item({300.0f, 378.0f, 382.0f, 392.0f}, 1, kSide),
         placed_item({20.0f, 20.0f, 60.0f, 34.0f}, 1, kSide),
         placed_item({190.0f, 20.0f, 230.0f, 34.0f}, 1, kSide)};

    for (std::size_t i = 0; i < r.ui_items.size(); ++i) {
        r.ui_items[i].line = i < 4 ? 7 : 8;
    }

    std::vector<FrameSplice> splices;

    for (std::uint32_t i = 0; i < r.ui_items.size(); ++i) {
        FrameCommand command;

        command.op = FrameOp::UiItem;
        command.index = i;
        r.commands.push_back(command);
        splices.push_back({0, i});
    }

    painter.run(r, splices);
    CHECK(painter.vertices().size() == 6 * r.ui_items.size());

    if (painter.vertices().size() != 6 * r.ui_items.size()) {
        return;
    }

    for (std::size_t i = 0; i < r.ui_items.size(); ++i) {
        const float shift = i < 4 ? 0.0f : -kSide;

        CHECK(
            near(painter.vertices()[6 * i].x, 2.0f * (r.ui_items[i].x[0] + shift) / 512.0f - 1.0f)
        );
    }
}

// What a HUD part is cut to goes out to the side with it: a part is cut where the game put it, and
// its draw is not cut at the sides. Up Your Arsenal's texts are cut to their own boxes.
void test_hud_placement_takes_its_scissor_along() {
    TexturePool textures;
    UiPainter painter(textures);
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

    painter.run(r, splices);
    CHECK(painter.vertices().size() == 12 && painter.draws().size() == 2);

    // The vertices are only read when both items' are there.
    if (painter.vertices().size() != 12 || painter.draws().size() != 2) {
        return;
    }

    const auto x = [](float value) {
        return 2.0f * value / 512.0f - 1.0f;
    };
    CHECK(near(painter.vertices()[0].x, x(20.0f - kSide)));
    CHECK(near(painter.vertices()[1].x, x(40.0f - kSide)));
    CHECK(painter.draws()[0].state.scissor.x0 == 0 && painter.draws()[0].state.scissor.x1 == 511);
    CHECK(painter.draws()[0].state.scissor.y1 == 199);
    // The part no placement moves keeps its corners and is cut by the scissor as before.
    CHECK(near(painter.vertices()[6].x, x(8.0f)));
    CHECK(painter.draws()[1].state.scissor.x0 == 20 && painter.draws()[1].state.scissor.x1 == 99);
}

// An item of a split-screen view is cut to the view, past the screen's sides too, and goes out from
// the view's own middle third, up and down as well as across; its own box moves with it.
void test_split_view_placement() {
    TexturePool textures;
    UiPainter painter(textures);
    FrameRecording r;

    // The left view of a wider picture, 356 by 448, whose canvas is 170 by 112 around (78, 224).
    const auto viewed = [](const std::array<float, 4>& rect, std::uint32_t place) {
        UiItem item = placed_item(rect, place, place != 0 ? 93.0f : 0.0f);
        constexpr float kView[4] = {-100.0f, 0.0f, 256.0f, 448.0f};

        item.flags |= kUiItemView;
        item.down = place != 0 ? 168.0f : 0.0f;
        std::copy(std::begin(kView), std::end(kView), item.view);

        return item;
    };

    // The canvas's top left, its middle, its right edge at mid height, and one cut to its own box.
    r.ui_items =
        {viewed({-7.0f, 168.0f, 3.0f, 178.0f}, 1),
         viewed({73.0f, 219.0f, 83.0f, 229.0f}, 1),
         viewed({153.0f, 219.0f, 163.0f, 229.0f}, 1),
         viewed({73.0f, 260.0f, 93.0f, 280.0f}, 2)};
    r.ui_items[3].flags |= kUiItemClip;
    constexpr float kBox[4] = {78.0f, 265.0f, 512.0f, 270.0f};

    std::copy(std::begin(kBox), std::end(kBox), r.ui_items[3].clip);
    std::vector<FrameSplice> splices;

    // Each item becomes a command of its own.
    for (std::uint32_t i = 0; i < r.ui_items.size(); ++i) {
        FrameCommand command;

        command.op = FrameOp::UiItem;
        command.index = i;
        r.commands.push_back(command);
        splices.push_back({0, i});
    }

    painter.run(r, splices);
    CHECK(painter.vertices().size() == 24 && painter.draws().size() == 1);

    // The vertices are only read when all the items' are there.
    if (painter.vertices().size() != 24 || painter.draws().size() != 1) {
        return;
    }

    const auto at = [&](std::size_t vertex, float x, float y) {
        const DirectVertex& v = painter.vertices()[vertex];

        return near(v.x, x / 256.0f - 1.0f) && near(v.y, 1.0f - y / 224.0f);
    };

    CHECK(at(0, -100.0f, 0.0f));
    CHECK(at(6, 73.0f, 219.0f));
    CHECK(at(12, 246.0f, 219.0f));
    // Cut on the left, above and below, then moved down only.
    CHECK(at(18, 78.0f, 433.0f) && at(22, 93.0f, 438.0f));
    const PixelRect& cut = painter.draws()[0].state.scissor;

    CHECK(cut.x0 == -100 && cut.x1 == 255 && cut.y0 == 0 && cut.y1 == 447);
}

// Checks that the text frame drawn by `painter` became one fan around the middle, from the bars'
// outer edges.
void check_the_fan(const UiPainter& painter) {
    // 4 corners of 8 steps and their closing step: 36 triangles around the middle.
    CHECK(painter.vertices().size() == std::size_t{36} * 3);
    float least = 1.0f;
    float most = -1.0f;

    // The fan's leftmost and rightmost x.
    for (const DirectVertex& v : painter.vertices()) {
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
    const auto bar = [](double top, double bottom, double left, double right) {
        constexpr std::uint32_t kDepth = 0xFF'FFF0;

        return strip(blended(flat_rect({left, top}, {right, bottom}, 0x6004'0404u, kDepth)));
    };

    // The frame's shape, then one step out of place.
    for (const bool frame : {true, false}) {
        TexturePool textures;
        UiPainter painter(textures);
        const double top = 100;
        const double bottom = 140;
        const double left = 100;
        const double right = 300;

        paint(
            painter,
            {bar(top, bottom, left, right),
             bar(top + 1, bottom - 1, left - 2, left),
             bar(top + 2, bottom - 2, left - 3, left - 2),
             bar(top + 4, bottom - 4, left - 4, left - 3),
             bar(top + 1, bottom - 1, right, right + 2),
             bar(top + 2, bottom - 2, right + 2, right + 3),
             bar(top + (frame ? 4 : 5), bottom - 4, right + 3, right + 4)}
        );

        // The frame's shape becomes the fan; any other stays seven rectangles.
        if (frame) {
            check_the_fan(painter);
            continue;
        }

        // One step out of place: the seven rectangles stay, two triangles each.
        CHECK(painter.vertices().size() == std::size_t{7} * 6);
    }
}

// Checks the rectangle at depth `bar`, the two depth rectangles and the plain fill drawn
// by `painter`: their depth and state.
void check_the_depth_draws(const UiPainter& painter, std::uint32_t bar) {
    const float quad = painter.vertices()[0].z;

    CHECK(quad == static_cast<float>(static_cast<double>(bar) / 16777215.0 * 2.0 - 1.0));
    CHECK(painter.vertices()[6].z == quad && painter.vertices()[11].z == quad);
    CHECK(painter.vertices()[12].z < quad);
    const DirectState& bars = painter.draws()[1].state;

    CHECK(bars.depth.enabled && bars.depth.compare == DepthCompare::GreaterEqual);
    CHECK(bars.depth_write && bars.colour_writes == kWriteColour);
    CHECK(!bars.blend.enabled && !bars.textured && painter.draws()[1].count == 12);
    const DirectState& fill = painter.draws()[2].state;

    CHECK(!fill.depth.enabled && !fill.depth_write);
}

// A depth rectangle (openrac_frame_fill_depth, the letterbox bars) after a quad at the
// same 24-bit depth takes that quad's depth exactly, tests greater-or-equal and writes it, as the
// bars' quads did; one at the 2D frames' lower depth lies behind it. A plain fill still neither
// tests nor writes depth.
void test_recorded_depth_fill_takes_a_quads_depth() {
    constexpr std::uint32_t kBar = 0xFFFFF3;    // draw_letterbox_bars' vertices
    constexpr std::uint32_t kFrame = 0xFFFFF0;  // DrawRectOverlay's vertices
    constexpr int kDepth24 = 24;
    TexturePool textures;
    UiPainter painter(textures);

    paint(painter, {flat_rect({0, 0}, {16, 16}, 0x8000'0000u, kBar)});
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

    painter.run(r, splices);

    // The rectangle, the two depth rectangles (one state) and the plain fill.
    CHECK(painter.draws().size() == 3);
    CHECK(painter.vertices().size() == 24);

    // Their depth and state, when all of them are there.
    if (painter.draws().size() == 3 && painter.vertices().size() == 24) {
        check_the_depth_draws(painter, kBar);
    }
}

// Keeps a recorder panel's scissor in the same unscaled pixel coordinates as its rectangles.
void test_recorded_panel_scissor() {
    TexturePool textures;
    UiPainter painter(textures);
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

    painter.run(recording, splices);
    CHECK(painter.draws().size() == 1);

    // Exclusive API edges become inclusive draw-state bounds without screen scaling on a panel.
    if (painter.draws().size() == 1) {
        const PixelRect expected{16, 95, 32, 127};

        CHECK(painter.draws()[0].state.scissor == expected);
    }
}

// Scales screen clips once and intersects an item's own clip with the active recorder scissor.
void test_recorded_screen_scissor() {
    TexturePool textures;
    UiPainter painter(textures);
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

    painter.run(recording, splices);
    CHECK(painter.draws().size() == 1);

    // Y is scaled by 448/512; exclusive right and bottom edges become inclusive draw bounds.
    if (painter.draws().size() == 1) {
        const PixelRect expected{128, 447, 56, 223};

        CHECK(painter.draws()[0].state.scissor == expected);
    }
}

// Checks that `painter` keeps the scissor `clip` empty for a fill, without dropping the draw.
void check_empty_scissor(UiPainter& painter, const std::array<float, 4>& clip) {
    painter.clear();
    FrameRecording recording;
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    scissor.rect = clip;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    recording.commands = {scissor, fill};
    const std::vector<FrameSplice> splices{{0, 0}, {0, 1}};

    painter.run(recording, splices);
    CHECK(painter.draws().size() == 1);

    // Empty inclusive bounds become a zero-sized GPU scissor, without dropping the draw record.
    if (painter.draws().size() == 1) {
        const PixelRect& bounds = painter.draws()[0].state.scissor;

        CHECK(bounds.x1 < bounds.x0 || bounds.y1 < bounds.y0);
    }
}

// Keeps off-target, inverted and non-finite scissors empty instead of drawing an edge pixel.
void test_empty_recorded_scissors() {
    TexturePool textures;
    UiPainter painter(textures);
    const float infinity = std::numeric_limits<float>::infinity();

    const std::array<std::array<float, 4>, 3> clips{{
        {-32.0f, 0.0f, -1.0f, 1.0f},  // Entirely left of the screen.
        {32.0f, 0.0f, 16.0f, 1.0f},   // Inverted horizontal bounds.
        {0.0f, 0.0f, infinity, 1.0f},
    }};

    // Each malformed input is isolated from the preceding frame's scissor.
    for (const auto& clip : clips) {
        check_empty_scissor(painter, clip);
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

    // Every command, in order.
    for (std::uint32_t n = 0; n < recording.commands.size(); ++n) {
        splices.push_back({0, n});
    }

    CHECK(recording.resolve_views(splices));
    TexturePool textures;
    UiPainter painter(textures);

    painter.run(recording, splices);
    CHECK(recording.views[0].screen_effects.size() == 1);
    CHECK(painter.draws().size() == 1);

    // The global post effect remains a real draw rather than being lost with the prepared one.
    if (painter.draws().size() == 1) {
        CHECK(painter.draws()[0].screen == glow);
        CHECK(painter.draws()[0].state.target == 0);
    }
}

}  // namespace

int main() {
    test_rectangle();
    test_unclipped_keeps_the_place_but_not_the_cut();
    test_a_new_frame_starts_clipped();
    test_whole_target();
    test_draw_groups();
    test_no_sample_no_pixel();
    test_the_hud_at_the_sides();
    test_fill_to_the_edges();
    test_fill_over_the_world();
    test_recorded_clear();
    test_scissor_of_a_shorter_buffer();
    test_empty_alpha_draw_export();
    test_image();
    test_images_of_a_frame_not_drawn();
    test_repeat_shown_once_is_clamped();
    test_panel_sampled_by_its_place();
    test_image_over_a_panel();
    test_image_that_runs_over_a_panel();
    test_panel_left_open();
    test_recorded_frame();
    test_masked_zoom();
    test_added_light();
    test_recorded_screen_effect();
    test_flat_item_to_the_edges();
    test_recorded_native_hud_placement();
    test_line_of_text_stays_whole();
    test_hud_placement_takes_its_scissor_along();
    test_split_view_placement();
    test_text_frame_corners_are_round();
    test_recorded_depth_fill_takes_a_quads_depth();
    test_recorded_panel_scissor();
    test_recorded_screen_scissor();
    test_empty_recorded_scissors();
    test_prepared_view_effect_is_not_replayed_on_composite();

    return openrac::test::result();
}
