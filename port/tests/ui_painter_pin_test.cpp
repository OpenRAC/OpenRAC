// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the 2D layer's CPU half: UiPainter's draws (quads, items, the rounded
// text frame, the HUD's placement, recorded commands), the kept frame's pixels and the blend
// translation. The expected values were copied from a run of the code (CODING_CONVENTIONS.md 20.4
// and 24.2): they say what the code does. Floats are printed to four places, so the text is the same
// on every platform. Run with the argument "env" (and OPENRAC_SHOW_MISSING set), it pins what that
// variable changes instead.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "gs_tests.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/frame/frame_record.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/direct/frame_snapshot.h"
#include "polaris/features/direct/ui_painter.h"
#include "ui_frame.h"

namespace {

using namespace openrac::renderer;
using openrac::test::blended;
using openrac::test::flat_rect;
using openrac::test::translate_blend;
using openrac::test::UiFrame;

// The block the draw buffer starts at (frame_snapshot.h's default).
constexpr std::uint32_t kDrawBuffer = 0x1000;

// Returns a float to four places, with no sign on a value that rounds to zero.
std::string number(double value) {
    // A value that rounds to zero prints without its sign.
    if (std::fabs(value) < 0.000'05) {
        value = 0.0;
    }

    return std::format("{:.4f}", value);
}

// One named value of a draw, and the value a default draw has.
struct Field {
    const char* name;  // The field's name in the output.
    long long value;   // The draw's value.
    long long base;    // The value a default draw has.
};

// Returns the fields that differ from their defaults, as " name=value".
std::string changed(std::initializer_list<Field> fields) {
    std::string out;

    // Only a field whose value is not the default's is named.
    for (const Field& f : fields) {
        // A default value is left out.
        if (f.value != f.base) {
            out += std::format(" {}={}", f.name, f.value);
        }
    }

    return out;
}

// Returns a weight in 128ths, its exact value for the chip's FIX.
long long in_128ths(float weight) {
    return std::llround(static_cast<double>(weight) * 128.0);
}

// Returns the fields of a draw state that differ from a default state: texture, sampling, blend,
// tests, writes, scissor and the port's own flags.
std::string state_text(const DirectState& s) {
    const DirectState d{};

    return changed({
        {"tex", s.texture, d.texture},
        {"textured", s.textured, d.textured},
        {"full_alpha", s.texture_full_alpha, d.texture_full_alpha},
        {"tcc", s.tcc, d.tcc},
        {"combine", static_cast<int>(s.combine), static_cast<int>(d.combine)},
        {"mag", s.linear_mag, d.linear_mag},
        {"min", s.linear_min, d.linear_min},
        {"clamp_s", s.clamp_s, d.clamp_s},
        {"clamp_t", s.clamp_t, d.clamp_t},
        {"blend", s.blend.enabled, d.blend.enabled},
        {"sk", s.blend.source_k, d.blend.source_k},
        {"sm", s.blend.source_m, d.blend.source_m},
        {"dk", s.blend.dest_k, d.blend.dest_k},
        {"dm", s.blend.dest_m, d.blend.dest_m},
        {"weight", static_cast<int>(s.blend.weight), static_cast<int>(d.blend.weight)},
        {"constant", in_128ths(s.blend.constant), in_128ths(d.blend.constant)},
        {"atest", static_cast<int>(s.alpha_test.compare), static_cast<int>(d.alpha_test.compare)},
        {"aref", s.alpha_test.reference, d.alpha_test.reference},
        {"afail", static_cast<int>(s.alpha_test.fail), static_cast<int>(d.alpha_test.fail)},
        {"ztest", s.depth.enabled, d.depth.enabled},
        {"zcompare", static_cast<int>(s.depth.compare), static_cast<int>(d.depth.compare)},
        {"zwrite", s.depth_write, d.depth_write},
        {"writes", s.colour_writes, d.colour_writes},
        {"sx0", s.scissor.x0, d.scissor.x0},
        {"sx1", s.scissor.x1, d.scissor.x1},
        {"sy0", s.scissor.y0, d.scissor.y0},
        {"sy1", s.scissor.y1, d.scissor.y1},
        {"snapshot", s.snapshot, d.snapshot},
        {"target", s.target, d.target},
        {"source", s.source, d.source},
        {"distance", s.distance_field, d.distance_field},
        {"sharp", s.sharp_scale, d.sharp_scale},
        {"field", s.field, d.field},
        {"whole", s.whole, d.whole},
        {"picture", s.picture, d.picture},
        {"unclipped", s.unclipped, d.unclipped},
        {"snapshot_picture", s.snapshot_picture, d.snapshot_picture},
        {"view_picture", s.view_picture, d.view_picture},
    });
}

// Returns one vertex: position, texture coordinates and colour.
std::string vertex_text(const DirectVertex& v) {
    return std::format(
        "{} {} {} | {} {} {} | {:02X}{:02X}{:02X}{:02X}",
        number(v.x),
        number(v.y),
        number(v.z),
        number(v.s),
        number(v.t),
        number(v.q),
        v.rgba[0],
        v.rgba[1],
        v.rgba[2],
        v.rgba[3]
    );
}

// Returns the draws, each with its state, and, when `vertices` is set, every vertex.
std::string dump(
    const std::vector<DirectDraw>& draws,
    const std::vector<DirectVertex>& list,
    bool vertices = true
) {
    std::string out;

    // One line a draw, then its vertices.
    for (const DirectDraw& d : draws) {
        const DirectDraw base{};

        out += std::format("draw {}+{}", d.first, d.count);
        out += changed({
            {"mobys", static_cast<long long>(d.mobys), 0},
            {"centre_x", in_128ths(d.centre_x), in_128ths(base.centre_x)},
            {"centre_y", in_128ths(d.centre_y), in_128ths(base.centre_y)},
            {"clear_depth", d.clear_depth, base.clear_depth},
            {"snapshot", d.snapshot, base.snapshot},
            {"effect", static_cast<int>(d.screen.kind), static_cast<int>(base.screen.kind)},
            {"tint", d.screen.tint, base.screen.tint},
            {"threshold", d.screen.threshold, base.screen.threshold},
            {"strength", d.screen.strength, base.screen.strength},
            {"blur", d.screen.blur, base.screen.blur},
        });
        out += " |" + state_text(d.state) + "\n";

        // The draw's vertices, when asked for and inside the list.
        for (std::uint32_t i = d.first; vertices && i < d.first + d.count && i < list.size(); ++i) {
            out += "  " + vertex_text(list[i]) + "\n";
        }
    }

    out += std::format("vertices {}\n", list.size());

    return out;
}

// The same for a painter.
std::string dump(const UiPainter& painter, bool vertices = true) {
    return dump(painter.draws(), painter.vertices(), vertices);
}

// Returns only the vertices' positions, four to a line.
std::string positions(const UiPainter& painter) {
    std::string out;

    // Each vertex's x and y, a line broken after every fourth.
    for (std::size_t i = 0; i < painter.vertices().size(); ++i) {
        const DirectVertex& v = painter.vertices()[i];

        out += number(v.x) + "," + number(v.y) + (i % 4 == 3 ? "\n" : " ");
    }

    return out;
}

// Returns `text` with each line longer than 80 characters broken, its rest on lines of their own
// that start with "~", so a pinned line fits the source's width.
std::string wrapped(std::string_view text) {
    constexpr std::size_t kWidth = 80;
    std::string out;

    // One line at a time, up to its newline.
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);

        out += line.substr(0, kWidth);
        line.remove_prefix(std::min(line.size(), kWidth));

        // The rest of a long line, a piece at a time.
        while (!line.empty()) {
            out += "\n~";
            out += line.substr(0, kWidth - 1);
            line.remove_prefix(std::min(line.size(), kWidth - 1));
        }

        out += '\n';
        text.remove_prefix(std::min(text.size(), end + 1));
    }

    return out;
}

// Checks `got` (its long lines wrapped) against the pinned text; on a mismatch prints what the
// code gave between markers, so it can be compared or pinned again.
void pin(const char* name, const std::string& got, std::string_view expected) {
    const std::string text = wrapped(got);

    // A mismatch is a failure, with the text the code gave.
    if (text != expected) {
        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s@@END\n", name, text.c_str());
        ++openrac::test::failures();
    }
}

// Returns a flat rectangle between two corners of the picture in `rgba` at the pins' depth.
UiQuad rect(double x0, double y0, double x1, double y1, std::uint32_t rgba) {
    constexpr std::uint32_t kDepth = 0x100;

    return flat_rect({x0, y0}, {x1, y1}, rgba, kDepth);
}

// Returns an image of `w` x `h` texels, opaque grey, with the given hash.
UiImage ui_image(int w, int h, std::uint64_t hash) {
    auto image = std::make_shared<Rgba8Image>();

    image->width = w;
    image->height = h;
    image->pixels.assign(static_cast<std::size_t>(w) * h * 4, 0x80);

    return UiImage{hash, image, nullptr};
}

// Paints two rectangles with `painter`: the first inside Wide, PictureBand and Unclipped, after a
// quad past the list and a LastFrame; the second after a Mobys.
void paint_placed_rects(UiPainter& painter) {
    UiFrame frame;

    frame.command(FrameOp::UiQuad, 3);
    frame.command(FrameOp::LastFrame);
    frame.command(FrameOp::Wide, 1);
    frame.command(FrameOp::PictureBand, 1);
    frame.command(FrameOp::Unclipped, 1);
    frame.quad(rect(0, 0, 16, 16, 0x8000'0080u));
    frame.command(FrameOp::Wide, 0);
    frame.command(FrameOp::PictureBand, 0);
    frame.command(FrameOp::Unclipped, 0);
    frame.command(FrameOp::Mobys, 0, 0x2'0000'1000ull);
    frame.quad(rect(20, 0, 36, 16, 0x8000'8000u));
    frame.paint(painter);
}

// Returns the panels `painter` says can be sampled, as " block=id"; they are taken.
std::string panel_line(UiPainter& painter) {
    std::string out = "panels";

    // Each place and the panel there.
    for (const UiPainter::Panel& panel : painter.take_sampled_panels()) {
        out += std::format(" {:X}={:X}", panel.block, panel.id);
    }

    return out + "\n";
}

// The placement commands: a quad past the list (nothing), the last frame with and without a
// snapshot, Wide, PictureBand and Unclipped around rectangles, and mobys on screen (with and without
// set_screen_mobys) and in a panel (with a depth clear only for the first).
void test_placement_commands() {
    TexturePool textures;
    UiPainter painter(textures);

    paint_placed_rects(painter);
    // With a snapshot, LastFrame draws it over the screen; with screen mobys, a Mobys is a draw of
    // its own, the first clearing depth.
    g_frame_snapshot.texture = 9;
    painter.set_screen_mobys(true);
    UiFrame frame;

    frame.command(FrameOp::LastFrame);
    frame.command(FrameOp::Mobys, 0, 0x1'0000'2000ull);
    frame.command(FrameOp::Mobys, 0, 0x1'0000'3000ull);
    frame.panel(kRecordedTargets, 256, 256, 0x3000);
    frame.command(FrameOp::Mobys, 0, 0x3'0000'4000ull);
    frame.command(FrameOp::Mobys, 0, 0x3'0000'5000ull);
    frame.paint(painter);
    g_frame_snapshot.texture = 0;
    pin("placements",
        dump(painter) + panel_line(painter),
        "draw 0+6 | ztest=1 whole=1 picture=1 unclipped=1\n"
        "  -1.0000 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "  -0.9375 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "  -1.0000 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "  -0.9375 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "  -0.9375 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "  -1.0000 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
        "draw 6+6 | ztest=1\n"
        "  -0.9219 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  -0.8594 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  -0.9219 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  -0.8594 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  -0.8594 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  -0.9219 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "draw 12+6 | textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0 snapshot=1\n"
        "  -1.0000 1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
        "  1.0000 1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
        "  -1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
        "  1.0000 1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
        "  1.0000 -1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
        "  -1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
        "draw 18+0 mobys=4294975488 clear_depth=1 |\n"
        "draw 18+0 mobys=4294979584 |\n"
        "draw 18+0 mobys=12884918272 centre_x=16384 centre_y=16384 clear_depth=1 | target\n"
        "~=65536\n"
        "draw 18+0 mobys=12884922368 centre_x=16384 centre_y=16384 | target=65536\n"
        "vertices 18\n"
        "panels 3000=10000\n");
}

// Draw states: two panels drawn through one place, the channels a quad keeps, a 416-line buffer's
// scissor reaching the picture's last line, and a repeating texture clamped while its texels stay
// inside one copy.
void test_draw_states() {
    constexpr std::uint32_t kPlace = 0x3000;
    constexpr std::uint32_t kImage = 0x2000;
    constexpr std::uint32_t kGrey = 0x8080'8080u;
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;

    // Two panels at one place: the second is what is sampled there.
    for (const std::uint32_t id : {kRecordedTargets + 1, kRecordedTargets + 2}) {
        frame.panel(id, 256, 128, kPlace);
        frame.quad(rect(0, 0, 16, 16, id == kRecordedTargets + 1 ? 0x8000'0080u : 0x8000'8000u));
    }

    frame.command(FrameOp::TargetEnd);
    UiQuad masked = rect(0, 380, 512, 432, kGrey);

    masked.origin[1] = (2048 - 208) * 16;
    masked.scissor = {0, 511, 0, 415};
    masked.state.colour_writes = kWriteGreen | kWriteBlue;
    frame.quad(masked);
    frame.image(kImage, 4, 4, std::vector<std::uint8_t>(std::size_t{4} * 4 * 4, 0x40));
    const std::uint64_t image = openrac::test::tex0(kImage, 1, gs::kPsmct32, 2, 2, true);

    frame.quad(openrac::test::textured(rect(0, 0, 8, 8, kGrey), image, {4, 4}));
    frame.quad(openrac::test::textured(rect(8, 0, 16, 8, kGrey), image, {8, 4}));
    frame.paint(painter);
    pin("draw states",
        dump(painter, false) + panel_line(painter),
        "draw 0+6 | ztest=1 target=65537\n"
        "draw 6+6 | ztest=1 target=65538\n"
        "draw 12+6 | ztest=1 writes=6\n"
        "draw 18+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1\n"
        "draw 24+6 | tex=2 textured=1 tcc=1 clamp_t=1 ztest=1\n"
        "vertices 30\n"
        "panels 3000=10002\n");
}

// Returns a 16 x 16 glyph: an opaque block in the middle of a clear cell.
std::vector<std::uint8_t> glyph() {
    std::vector<std::uint8_t> glyph(std::size_t{16} * 16 * 4, 0);

    // Each row of the block.
    for (int y = 4; y < 12; ++y) {
        // Each texel of the row inside the block.
        for (int x = 4; x < 12; ++x) {
            const auto at = (static_cast<std::size_t>(y) * 16 + x) * 4;

            glyph[at] = glyph[at + 1] = glyph[at + 2] = 0xFF;
            glyph[at + 3] = 0x80;
        }
    }

    return glyph;
}

// Returns a 32 x 32 native quad at (`x`, `y`) with `flags`, drawing the glyph at block 0x2000.
UiQuad native_quad(std::uint32_t flags, double x, double y) {
    UiQuad q;
    const double xs[4] = {x, x + 32, x, x + 32};
    const double ys[4] = {y, y, y + 32, y + 32};

    // The corners in strip order, with the texture's corners.
    for (int i = 0; i < 4; ++i) {
        q.x[i] = static_cast<std::uint32_t>((1792.0 + xs[i]) * 16.0);
        q.y[i] = static_cast<std::uint32_t>((1824.0 + ys[i]) * 16.0);
        q.u[i] = (i & 1) != 0 ? 256 : 0;
        q.v[i] = (i & 2) != 0 ? 256 : 0;
        q.corners[i] = 0x8000'0000u | (0x20u << (i * 8));
    }

    q.rgba = 0x8040'2010u;
    q.tex0 = openrac::test::tex0(0x2000, 1, gs::kPsmct32, 4, 4, true);
    q.flags = flags;
    q.origin[0] = openrac::test::kScreenLeft;
    q.origin[1] = openrac::test::kScreenTop;
    q.state.depth.enabled = false;
    q.state.depth_write = true;

    return q;
}

// Quads through their commands: a sprite, a glyph (drawn from its distance field), one with a
// colour per corner, a flat shaded one and a flat one that is not blended.
void test_native_quads() {
    TexturePool textures;
    UiPainter painter(textures);
    UiFrame frame;

    frame.image(0x2000, 16, 16, glyph());
    const std::vector<UiQuad> quads = {
        native_quad(kUiSprite, 10, 10),
        native_quad(kUiGlyph, 60, 10),
        native_quad(kUiCorners, 110, 10),
        native_quad(kUiFlat | kUiCorners | kUiShaded, 160, 10),
        native_quad(kUiFlat | kUiOpaque, 210, 10),
    };

    // Each quad in turn.
    for (const UiQuad& quad : quads) {
        frame.quad(quad);
    }

    frame.paint(painter);
    pin("native quads",
        dump(painter),
        "draw 0+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 blend=1 ztest=1\n"
        "  -0.9609 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 10204080\n"
        "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080\n"
        "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080\n"
        "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080\n"
        "  -0.8359 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 10204080\n"
        "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080\n"
        "draw 6+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 ztest=\n"
        "~1 distance=1 field=3\n"
        "  -0.7656 0.9554 1.0000 | 0.0000 0.0312 1.0000 | 10204080\n"
        "  -0.6406 0.9554 1.0000 | 1.0000 0.0312 1.0000 | 10204080\n"
        "  -0.7656 0.8125 1.0000 | 0.0000 0.9688 1.0000 | 10204080\n"
        "  -0.6406 0.9554 1.0000 | 1.0000 0.0312 1.0000 | 10204080\n"
        "  -0.7656 0.8125 1.0000 | 0.0000 0.9688 1.0000 | 10204080\n"
        "  -0.6406 0.8125 1.0000 | 1.0000 0.9688 1.0000 | 10204080\n"
        "draw 12+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 blend=1 ztest=1\n"
        "  -0.5703 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00002080\n"
        "  -0.4453 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00002080\n"
        "  -0.5703 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080\n"
        "  -0.4453 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 000000A0\n"
        "  -0.5703 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 000000A0\n"
        "  -0.4453 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 000000A0\n"
        "draw 18+6 | blend=1 ztest=1\n"
        "  -0.3750 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 20000080\n"
        "  -0.2500 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00200080\n"
        "  -0.3750 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080\n"
        "  -0.2500 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00200080\n"
        "  -0.3750 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080\n"
        "  -0.2500 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 000000A0\n"
        "draw 24+6 | ztest=1\n"
        "  -0.1797 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 10204080\n"
        "  -0.0547 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080\n"
        "  -0.1797 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080\n"
        "  -0.0547 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080\n"
        "  -0.1797 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080\n"
        "  -0.0547 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 10204080\n"
        "vertices 30\n");
}

// Returns a whole-screen fill in black with `alpha`, unblended.
UiQuad fill(std::uint8_t alpha) {
    return rect(-0.5, -0.5, 511.5, 447.5, std::uint32_t{alpha} << 24);
}

// Paints `quads` with `painter`, from no draws.
void paint(UiPainter& painter, std::initializer_list<UiQuad> quads) {
    UiFrame frame;

    // One command each.
    for (const UiQuad& quad : quads) {
        frame.quad(quad);
    }

    painter.clear();
    frame.paint(painter);
}

// Rectangles: one past the last column (nothing), a whole-screen fill (the frame's clear, left out),
// the same fill blended at half strength, over the world, and over the last picture (drawn), a fill
// from -0.5 to 511.5 (to the edges), and one past the picture on a wide target with the HUD at its
// sides.
void test_rectangles() {
    TexturePool textures;
    UiPainter painter(textures);
    std::string out;

    paint(
        painter,
        {rect(511.5, 100, 553.5, 200, 0x8000'0080u),
         fill(0x80),
         blended(fill(0x80)),
         blended(fill(0x40))}
    );
    out += "plain\n" + dump(painter);
    // Over the world and over the last picture, the full-strength fills are drawn.
    painter.set_over_world(true);
    paint(painter, {blended(fill(0x80)), fill(0x80)});
    out += "over world\n" + dump(painter, false);
    painter.set_over_world(false);
    painter.set_over_last_picture(true);
    paint(painter, {blended(fill(0x80)), fill(0x80)});
    out += "over last picture\n" + dump(painter, false);
    painter.set_over_last_picture(false);
    // A wide target with the HUD at its sides: past the picture's edge is still drawn.
    painter.set_picture(0.75f, true);
    paint(
        painter, {rect(512.5, 100, 540, 120, 0x8000'8000u), rect(700, 100, 740, 120, 0x8080'0000u)}
    );
    out += "wide\n" + dump(painter);
    pin("rectangles",
        out,
        "plain\n"
        "draw 0+6 | blend=1 ztest=1\n"
        "  -1.0020 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "  1.0000 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "  -1.0020 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "  1.0000 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "  1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "  -1.0020 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040\n"
        "vertices 6\n"
        "over world\n"
        "draw 0+6 | blend=1 ztest=1\n"
        "vertices 6\n"
        "over last picture\n"
        "draw 0+6 | blend=1 ztest=1\n"
        "draw 6+6 | ztest=1\n"
        "vertices 12\n"
        "wide\n"
        "draw 0+6 | ztest=1\n"
        "  1.0020 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  1.1094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  1.0020 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  1.1094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  1.1094 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "  1.0020 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080\n"
        "vertices 6\n");
}

// What the "round ui frame" pin expects.
constexpr std::string_view kRoundUiFrame =
    "variant 0\n"
    "draw 0+108 | blend=1 ztest=1\n"
    "vertices 108\n"
    "-0.2188,0.4643 0.1875,0.5357 0.1873,0.5391 -0.2188,0.4643\n"
    "0.1873,0.5391 0.1863,0.5424 -0.2188,0.4643 0.1863,0.5424\n"
    "0.1848,0.5458 -0.2188,0.4643 0.1848,0.5458 0.1829,0.5483\n"
    "-0.2188,0.4643 0.1829,0.5483 0.1807,0.5505 -0.2188,0.4643\n"
    "0.1807,0.5505 0.1777,0.5522 -0.2188,0.4643 0.1777,0.5522\n"
    "0.1748,0.5533 -0.2188,0.4643 0.1748,0.5533 0.1719,0.5536\n"
    "-0.2188,0.4643 0.1719,0.5536 -0.6094,0.5536 -0.2188,0.4643\n"
    "-0.6094,0.5536 -0.6123,0.5533 -0.2188,0.4643 -0.6123,0.5533\n"
    "-0.6152,0.5522 -0.2188,0.4643 -0.6152,0.5522 -0.6182,0.5505\n"
    "-0.2188,0.4643 -0.6182,0.5505 -0.6204,0.5483 -0.2188,0.4643\n"
    "-0.6204,0.5483 -0.6223,0.5458 -0.2188,0.4643 -0.6223,0.5458\n"
    "-0.6238,0.5424 -0.2188,0.4643 -0.6238,0.5424 -0.6248,0.5391\n"
    "-0.2188,0.4643 -0.6248,0.5391 -0.6250,0.5357 -0.2188,0.4643\n"
    "-0.6250,0.5357 -0.6250,0.3929 -0.2188,0.4643 -0.6250,0.3929\n"
    "-0.6248,0.3895 -0.2188,0.4643 -0.6248,0.3895 -0.6238,0.3862\n"
    "-0.2188,0.4643 -0.6238,0.3862 -0.6223,0.3828 -0.2188,0.4643\n"
    "-0.6223,0.3828 -0.6204,0.3803 -0.2188,0.4643 -0.6204,0.3803\n"
    "-0.6182,0.3781 -0.2188,0.4643 -0.6182,0.3781 -0.6152,0.3764\n"
    "-0.2188,0.4643 -0.6152,0.3764 -0.6123,0.3753 -0.2188,0.4643\n"
    "-0.6123,0.3753 -0.6094,0.3750 -0.2188,0.4643 -0.6094,0.3750\n"
    "0.1719,0.3750 -0.2188,0.4643 0.1719,0.3750 0.1748,0.3753\n"
    "-0.2188,0.4643 0.1748,0.3753 0.1777,0.3764 -0.2188,0.4643\n"
    "0.1777,0.3764 0.1807,0.3781 -0.2188,0.4643 0.1807,0.3781\n"
    "0.1829,0.3803 -0.2188,0.4643 0.1829,0.3803 0.1848,0.3828\n"
    "-0.2188,0.4643 0.1848,0.3828 0.1863,0.3862 -0.2188,0.4643\n"
    "0.1863,0.3862 0.1873,0.3895 -0.2188,0.4643 0.1873,0.3895\n"
    "0.1875,0.3929 -0.2188,0.4643 0.1875,0.3929 0.1875,0.5357\n"
    "\n"
    "variant 1\n"
    "draw 0+42 | blend=1 ztest=1\n"
    "vertices 42\n"
    "-0.6094,0.5536 0.1719,0.5536 -0.6094,0.3750 0.1719,0.5536\n"
    "-0.6094,0.3750 0.1719,0.3750 -0.6172,0.5491 -0.6094,0.5491\n"
    "-0.6172,0.3795 -0.6094,0.5491 -0.6172,0.3795 -0.6094,0.3795\n"
    "-0.6211,0.5446 -0.6172,0.5446 -0.6211,0.3839 -0.6172,0.5446\n"
    "-0.6211,0.3839 -0.6172,0.3839 -0.6250,0.5357 -0.6211,0.5357\n"
    "-0.6250,0.3929 -0.6211,0.5357 -0.6250,0.3929 -0.6211,0.3929\n"
    "0.1719,0.5491 0.1797,0.5491 0.1719,0.3795 0.1797,0.5491\n"
    "0.1719,0.3795 0.1797,0.3795 0.1797,0.5446 0.1836,0.5446\n"
    "0.1797,0.3839 0.1836,0.5446 0.1797,0.3839 0.1836,0.3839\n"
    "0.1836,0.5312 0.1875,0.5312 0.1836,0.3929 0.1875,0.5312\n"
    "0.1836,0.3929 0.1875,0.3929 \n"
    "variant 2\n"
    "draw 0+42 | blend=1 ztest=1\n"
    "vertices 42\n"
    "-0.6094,0.5536 0.1719,0.5536 -0.6094,0.3750 0.1719,0.5536\n"
    "-0.6094,0.3750 0.1719,0.3750 -0.6172,0.5491 -0.6094,0.5491\n"
    "-0.6172,0.3795 -0.6094,0.5491 -0.6172,0.3795 -0.6094,0.3795\n"
    "-0.6211,0.5446 -0.6172,0.5446 -0.6211,0.3839 -0.6172,0.5446\n"
    "-0.6211,0.3839 -0.6172,0.3839 -0.6250,0.5357 -0.6211,0.5357\n"
    "-0.6250,0.3929 -0.6211,0.5357 -0.6250,0.3929 -0.6211,0.3929\n"
    "0.1719,0.5491 0.1797,0.5491 0.1719,0.3795 0.1797,0.5491\n"
    "0.1719,0.3795 0.1797,0.3795 0.1797,0.5446 0.1836,0.5446\n"
    "0.1797,0.3839 0.1836,0.5446 0.1797,0.3839 0.1836,0.3839\n"
    "0.1836,0.5357 0.1875,0.5357 0.1836,0.3929 0.1875,0.5357\n"
    "0.1836,0.3929 0.1875,0.3929 \n"
    "variant 3\n"
    "draw 0+42 | blend=1 ztest=1\n"
    "vertices 42\n"
    "-0.6094,0.5536 0.1719,0.5536 -0.6094,0.5268 0.1719,0.5536\n"
    "-0.6094,0.5268 0.1719,0.5268 -0.6172,0.5491 -0.6094,0.5491\n"
    "-0.6172,0.5312 -0.6094,0.5491 -0.6172,0.5312 -0.6094,0.5312\n"
    "-0.6211,0.5446 -0.6172,0.5446 -0.6211,0.5357 -0.6172,0.5446\n"
    "-0.6211,0.5357 -0.6172,0.5357 -0.6250,0.5357 -0.6211,0.5357\n"
    "-0.6250,0.5446 -0.6211,0.5357 -0.6250,0.5446 -0.6211,0.5446\n"
    "0.1719,0.5491 0.1797,0.5491 0.1719,0.5312 0.1797,0.5491\n"
    "0.1719,0.5312 0.1797,0.5312 0.1797,0.5446 0.1836,0.5446\n"
    "0.1797,0.5357 0.1836,0.5446 0.1797,0.5357 0.1836,0.5357\n"
    "0.1836,0.5357 0.1875,0.5357 0.1836,0.5446 0.1875,0.5357\n"
    "0.1836,0.5446 0.1875,0.5446 \n";

// The seven rectangles of a text frame become one rectangle with round corners; one bar out of
// place, a colour that differs, or a box too small leave the seven as they are.
void test_round_ui_frame() {
    const auto bar = [](double top, double bottom, double left, double right, std::uint8_t red) {
        constexpr std::uint32_t kDepth = 0xFF'FFF0;

        return openrac::test::strip(
            blended(flat_rect({left, top}, {right, bottom}, 0x6004'0400u | red, kDepth))
        );
    };
    std::string out;

    // A frame; one bar out of place; one colour off; a box too small for its bevels.
    for (int variant = 0; variant < 4; ++variant) {
        TexturePool textures;
        UiPainter painter(textures);
        const double top = 100;
        const double bottom = variant == 3 ? 106 : 140;
        const double left = 100;
        const double right = 300;

        paint(
            painter,
            {bar(top, bottom, left, right, 4),
             bar(top + 1, bottom - 1, left - 2, left, 4),
             bar(top + 2, bottom - 2, left - 3, left - 2, 4),
             bar(top + 4, bottom - 4, left - 4, left - 3, 4),
             bar(top + 1, bottom - 1, right, right + 2, 4),
             bar(top + 2, bottom - 2, right + 2, right + 3, variant == 2 ? 5 : 4),
             bar(top + (variant == 1 ? 5 : 4), bottom - 4, right + 3, right + 4, 4)}
        );
        out +=
            std::format("variant {}\n", variant) + dump(painter, false) + positions(painter) + "\n";
    }

    pin("round ui frame", out, kRoundUiFrame);
}

// What the "hud side" pin expects.
constexpr std::string_view kHudSide =
    "mode 0\n"
    "-1.0000,-0.3393 -0.9688,-0.3393 -1.0000,-0.3750 -0.9688,-0.3393\n"
    "-0.9688,-0.3750 -1.0000,-0.3750 -1.0859,0.9554 -0.8906,0.9554\n"
    "-1.0859,0.8661 -0.8906,0.9554 -0.8906,0.8661 -1.0859,0.8661\n"
    "-0.1016,0.9554 0.0938,0.9554 -0.1016,0.8661 0.0938,0.9554\n"
    "0.0938,0.8661 -0.1016,0.8661 0.8828,0.9554 1.0781,0.9554\n"
    "0.8828,0.8661 1.0781,0.9554 1.0781,0.8661 0.8828,0.8661\n"
    "-0.9219,-0.7857 0.9141,-0.7857 -0.9219,-0.8036 0.9141,-0.7857\n"
    "0.9141,-0.8036 -0.9219,-0.8036 -0.7656,-0.7768 -0.7266,-0.7768\n"
    "-0.7656,-0.8125 -0.7266,-0.7768 -0.7266,-0.8125 -0.7656,-0.8125\n"
    "-0.7188,-0.7768 -0.6797,-0.7768 -0.7188,-0.8125 -0.6797,-0.7768\n"
    "-0.6797,-0.8125 -0.7188,-0.8125 -0.6719,-0.7768 -0.6328,-0.7768\n"
    "-0.6719,-0.8125 -0.6328,-0.7768 -0.6328,-0.8125 -0.6719,-0.8125\n"
    "-0.6250,-0.7768 -0.5859,-0.7768 -0.6250,-0.8125 -0.5859,-0.7768\n"
    "-0.5859,-0.8125 -0.6250,-0.8125 0.8359,-0.7768 0.8750,-0.7768\n"
    "0.8359,-0.8125 0.8750,-0.7768 0.8750,-0.8125 0.8359,-0.8125\n"
    "-0.1016,0.1071 -0.0625,0.1071 -0.1016,0.0536 -0.0625,0.1071\n"
    "-0.0625,0.0536 -0.1016,0.0536 -0.0547,0.1071 -0.0156,0.1071\n"
    "-0.0547,0.0536 -0.0156,0.1071 -0.0156,0.0536 -0.0547,0.0536\n"
    "-0.0078,0.1071 0.0312,0.1071 -0.0078,0.0536 0.0312,0.1071\n"
    "0.0312,0.0536 -0.0078,0.0536 0.0391,0.1071 0.0781,0.1071\n"
    "0.0391,0.0536 0.0781,0.1071 0.0781,0.0536 0.0391,0.0536\n"
    "0.0859,0.5536 0.1250,0.5536 0.0859,0.5089 0.1250,0.5536\n"
    "0.1250,0.5089 0.0859,0.5089 \n"
    "mode 1\n"
    "-1.0000,-0.3393 -0.9688,-0.3393 -1.0000,-0.3750 -0.9688,-0.3393\n"
    "-0.9688,-0.3750 -1.0000,-0.3750 -1.0859,0.9554 -0.8906,0.9554\n"
    "-1.0859,0.8661 -0.8906,0.9554 -0.8906,0.8661 -1.0859,0.8661\n"
    "-0.1016,0.9554 0.0938,0.9554 -0.1016,0.8661 0.0938,0.9554\n"
    "0.0938,0.8661 -0.1016,0.8661 0.8828,0.9554 1.0781,0.9554\n"
    "0.8828,0.8661 1.0781,0.9554 1.0781,0.8661 0.8828,0.8661\n"
    "-1.0469,-0.7857 1.0391,-0.7857 -1.0469,-0.8036 1.0391,-0.7857\n"
    "1.0391,-0.8036 -1.0469,-0.8036 -0.8906,-0.7768 -0.8516,-0.7768\n"
    "-0.8906,-0.8125 -0.8516,-0.7768 -0.8516,-0.8125 -0.8906,-0.8125\n"
    "-0.8438,-0.7768 -0.8047,-0.7768 -0.8438,-0.8125 -0.8047,-0.7768\n"
    "-0.8047,-0.8125 -0.8438,-0.8125 -0.7969,-0.7768 -0.7578,-0.7768\n"
    "-0.7969,-0.8125 -0.7578,-0.7768 -0.7578,-0.8125 -0.7969,-0.8125\n"
    "-0.7500,-0.7768 -0.7109,-0.7768 -0.7500,-0.8125 -0.7109,-0.7768\n"
    "-0.7109,-0.8125 -0.7500,-0.8125 0.9609,-0.7768 1.0000,-0.7768\n"
    "0.9609,-0.8125 1.0000,-0.7768 1.0000,-0.8125 0.9609,-0.8125\n"
    "-0.1016,0.1071 -0.0625,0.1071 -0.1016,0.0536 -0.0625,0.1071\n"
    "-0.0625,0.0536 -0.1016,0.0536 -0.0547,0.1071 -0.0156,0.1071\n"
    "-0.0547,0.0536 -0.0156,0.1071 -0.0156,0.0536 -0.0547,0.0536\n"
    "-0.0078,0.1071 0.0312,0.1071 -0.0078,0.0536 0.0312,0.1071\n"
    "0.0312,0.0536 -0.0078,0.0536 0.0391,0.1071 0.0781,0.1071\n"
    "0.0391,0.0536 0.0781,0.1071 0.0781,0.0536 0.0391,0.0536\n"
    "0.0859,0.5536 0.1250,0.5536 0.0859,0.5089 0.1250,0.5536\n"
    "0.1250,0.5089 0.0859,0.5089 \n"
    "mode 2\n"
    "-1.0000,-0.3393 -0.9688,-0.3393 -1.0000,-0.3750 -0.9688,-0.3393\n"
    "-0.9688,-0.3750 -1.0000,-0.3750 -1.0859,0.9554 -0.8906,0.9554\n"
    "-1.0859,0.8661 -0.8906,0.9554 -0.8906,0.8661 -1.0859,0.8661\n"
    "-0.2266,0.9554 -0.0312,0.9554 -0.2266,0.8661 -0.0312,0.9554\n"
    "-0.0312,0.8661 -0.2266,0.8661 0.8828,0.9554 1.0781,0.9554\n"
    "0.8828,0.8661 1.0781,0.9554 1.0781,0.8661 0.8828,0.8661\n"
    "-1.0469,-0.7857 0.7891,-0.7857 -1.0469,-0.8036 0.7891,-0.7857\n"
    "0.7891,-0.8036 -1.0469,-0.8036 -0.8906,-0.7768 -0.8516,-0.7768\n"
    "-0.8906,-0.8125 -0.8516,-0.7768 -0.8516,-0.8125 -0.8906,-0.8125\n"
    "-0.8438,-0.7768 -0.8047,-0.7768 -0.8438,-0.8125 -0.8047,-0.7768\n"
    "-0.8047,-0.8125 -0.8438,-0.8125 -0.7969,-0.7768 -0.7578,-0.7768\n"
    "-0.7969,-0.8125 -0.7578,-0.7768 -0.7578,-0.8125 -0.7969,-0.8125\n"
    "-0.7500,-0.7768 -0.7109,-0.7768 -0.7500,-0.8125 -0.7109,-0.7768\n"
    "-0.7109,-0.8125 -0.7500,-0.8125 0.9609,-0.7768 1.0000,-0.7768\n"
    "0.9609,-0.8125 1.0000,-0.7768 1.0000,-0.8125 0.9609,-0.8125\n"
    "-0.2266,0.1071 -0.1875,0.1071 -0.2266,0.0536 -0.1875,0.1071\n"
    "-0.1875,0.0536 -0.2266,0.0536 -0.1797,0.1071 -0.1406,0.1071\n"
    "-0.1797,0.0536 -0.1406,0.1071 -0.1406,0.0536 -0.1797,0.0536\n"
    "-0.1328,0.1071 -0.0938,0.1071 -0.1328,0.0536 -0.0938,0.1071\n"
    "-0.0938,0.0536 -0.1328,0.0536 -0.0859,0.1071 -0.0469,0.1071\n"
    "-0.0859,0.0536 -0.0469,0.1071 -0.0469,0.0536 -0.0859,0.0536\n"
    "-0.0391,0.5536 0.0000,0.5536 -0.0391,0.5089 0.0000,0.5536\n"
    "0.0000,0.5089 -0.0391,0.5089 \n";

// The HUD's sides between two HudSide commands: plain (each element out whole or kept in
// the middle), stretched (a bar across the screen with glyphs on it, and a line of glyphs inside
// the middle), and split at a line (two blocks out to the edges, a piece in the band going with its neighbour).
void test_hud_side() {
    std::string out;

    // Plain, stretched and split.
    for (int mode = 0; mode < 3; ++mode) {
        TexturePool textures;
        UiPainter painter(textures);
        UiFrame frame;
        std::uint64_t how = 0;

        // The side's mode bits: stretched, or split at 283.
        if (mode == 1) {
            how = 1;
        } else if (mode == 2) {
            how = 2u | (283u << 2);
        }

        frame.quad(rect(0, 300, 8, 308, 0x8001'0101u));  // before the side: stays
        frame.command(FrameOp::HudSide, 32, how);
        frame.quad(rect(10, 10, 60, 30, 0x8000'0080u));
        frame.quad(rect(230, 10, 280, 30, 0x8000'8000u));
        frame.quad(rect(450, 10, 500, 30, 0x8080'0000u));
        frame.quad(rect(20, 400, 490, 404, 0x8000'8080u));

        // Glyphs on the bar: a line of four on its left, one alone on its right.
        for (int i = 0; i < 4; ++i) {
            const double left = 60 + i * 12;

            frame.quad(rect(left, 398, left + 10, 406, 0x8080'4040u));
        }

        frame.quad(rect(470, 398, 480, 406, 0x8080'4040u));

        // A line of glyphs across the middle, 10 pixels wide and apart by 2.
        for (int i = 0; i < 4; ++i) {
            const double left = 230 + i * 12;

            frame.quad(rect(left, 200, left + 10, 212, 0x8080'8000u));
        }

        frame.quad(rect(278, 100, 288, 110, 0x8080'0080u));  // near the split line
        frame.command(FrameOp::HudSide);
        frame.paint(painter);
        out += std::format("mode {}\n", mode) + positions(painter) + "\n";
    }

    pin("hud side", out, kHudSide);
}

// What the "native items" pin expects.
constexpr std::string_view kNativeItemsAndPlaces =
    "draw 0+6 | blend=1 zwrite=0\n"
    "  -1.0020 1.0022 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  1.0000 1.0022 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  -1.0020 -1.0000 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  1.0000 1.0022 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  1.0000 -1.0000 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  -1.0020 -1.0000 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "draw 6+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 zwrite\n"
    "~=0\n"
    "  -0.9609 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 10000080\n"
    "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00100080\n"
    "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080\n"
    "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00100080\n"
    "  -0.8359 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 00000090\n"
    "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080\n"
    "draw 12+6 | tex=2 textured=1 tcc=1 clamp_t=1 blend=1 zwrite=0\n"
    "  -0.8047 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  -0.6797 0.9554 1.0000 | 2.0000 0.0000 1.0000 | 00001080\n"
    "  -0.8047 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080\n"
    "  -0.6797 0.9554 1.0000 | 2.0000 0.0000 1.0000 | 00000090\n"
    "  -0.6797 0.8125 1.0000 | 2.0000 1.0000 1.0000 | 00000090\n"
    "  -0.8047 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00000090\n"
    "draw 18+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 zwrit\n"
    "~e=0 distance=1 field=3\n"
    "  -0.6484 0.9554 1.0000 | 0.0000 0.0625 1.0000 | 00001080\n"
    "  -0.5859 0.9554 1.0000 | 1.0000 0.0625 1.0000 | 00001080\n"
    "  -0.6484 0.8661 1.0000 | 0.0000 0.9375 1.0000 | 00001080\n"
    "  -0.5859 0.9554 1.0000 | 1.0000 0.0625 1.0000 | 00000090\n"
    "  -0.5859 0.8661 1.0000 | 1.0000 0.9375 1.0000 | 00000090\n"
    "  -0.6484 0.8661 1.0000 | 0.0000 0.9375 1.0000 | 00000090\n"
    "draw 24+6 | blend=1 zwrite=0 sx0=120 sx1=139 sy1=39\n"
    "  -0.5703 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  -0.4141 0.9554 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  -0.5703 0.7768 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  -0.4141 0.9554 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  -0.4141 0.7768 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  -0.5703 0.7768 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "draw 30+6 | blend=1 zwrite=0 sy1=511 target=65539\n"
    "  -0.9844 0.9844 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  -0.8594 0.9844 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  -0.9844 0.8594 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  -0.8594 0.9844 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  -0.8594 0.8594 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  -0.9844 0.8594 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "draw 36+18 | blend=1 zwrite=0\n"
    "  -1.0859 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  -0.8906 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  -1.0859 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  -0.8906 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  -0.8906 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  -1.0859 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "  -0.0625 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  0.0547 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  -0.0625 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  0.0547 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  0.0547 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  -0.0625 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "  0.8828 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080\n"
    "  1.0781 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080\n"
    "  0.8828 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080\n"
    "  1.0781 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090\n"
    "  1.0781 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090\n"
    "  0.8828 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090\n"
    "vertices 54\n";

// Returns a UI item over `rect` (left, top, right, bottom) with `flags` and `image`, its texture
// 8 x 8 and each corner a colour of its own.
UiItem native_item(std::array<float, 4> rect, std::uint32_t flags, std::uint32_t image) {
    UiItem it;

    it.flags = flags;
    it.image = image;
    it.x[0] = it.x[2] = rect[0];
    it.x[1] = it.x[3] = rect[2];
    it.y[0] = it.y[1] = rect[1];
    it.y[2] = it.y[3] = rect[3];
    it.u[1] = it.u[3] = 8.0f;
    it.v[2] = it.v[3] = 8.0f;

    // A colour of its own for each corner.
    for (int i = 0; i < 4; ++i) {
        it.rgba[i] = 0x8000'0000u | (0x10u << (i * 8));
    }

    return it;
}

// Adds to `r` the images and the UI items of test_native_items_and_places.
void add_native_items(FrameRecording& r) {
    r.images.push_back(ui_image(8, 8, 0x1111));
    r.images.push_back(UiImage{0x2222, nullptr, nullptr});
    r.ui_items.push_back(native_item({-0.5f, -0.5f, 511.5f, 447.5f}, kUiItemFlat, 0));
    r.ui_items.push_back(native_item({10, 10, 42, 42}, kUiItemRepeat | kUiItemShaded, 0));
    UiItem past = native_item({50, 10, 82, 42}, kUiItemRepeat | kUiItemNearest, 0);

    past.u[1] = past.u[3] = 16.0f;
    r.ui_items.push_back(past);
    r.ui_items.push_back(native_item({90, 10, 106, 30}, kUiItemGlyph, 0));
    UiItem clipped = native_item({110, 10, 150, 50}, kUiItemFlat | kUiItemClip, 0);

    clipped.clip[0] = 100;
    clipped.clip[1] = 0;
    clipped.clip[2] = 140;
    clipped.clip[3] = 40;
    r.ui_items.push_back(clipped);
    r.ui_items.push_back(native_item({0, 0, 8, 8}, 0, 1));
    r.ui_items.push_back(native_item({0, 0, 8, 8}, 0, 5));
    r.ui_items.push_back(native_item({4, 4, 36, 36}, kUiItemFlat, 0));
    UiItem left = native_item({10, 300, 60, 320}, kUiItemFlat, 0);

    left.place = 7;
    left.side = 32;
    UiItem middle = left;

    middle.x[0] = middle.x[2] = 240;
    middle.x[1] = middle.x[3] = 270;
    UiItem right = left;

    right.x[0] = right.x[2] = 450;
    right.x[1] = right.x[3] = 500;
    r.ui_items.insert(r.ui_items.end(), {left, middle, right});
}

// Recorded UI items: flat (unshaded, to the screen's edges), textured (repeating inside and past
// the image, nearest), a glyph, one cut to its clip inside the recorder's scissor, one with a
// missing image (nothing), one into a recorded panel, and a HUD placement moved out at its end.
void test_native_items_and_places() {
    TexturePool textures;
    UiPainter painter(textures);
    FrameRecording r;

    add_native_items(r);
    FrameCommand scissor;

    scissor.op = FrameOp::Scissor;
    scissor.whole = false;
    scissor.rect = {120.0f, 0.0f, 512.0f, 448.0f};
    FrameCommand whole_scissor;

    whole_scissor.op = FrameOp::Scissor;
    FrameCommand begin;

    begin.op = FrameOp::TargetBegin;
    begin.index = kRecordedTargets + 3;
    begin.width = 128;
    begin.height = 64;
    FrameCommand end;

    end.op = FrameOp::TargetEnd;
    const auto ui = [](std::uint32_t index) {
        FrameCommand c;
        c.op = FrameOp::UiItem;
        c.index = index;
        return c;
    };
    r.commands =
        {ui(0),
         ui(1),
         ui(2),
         ui(3),
         scissor,
         ui(4),
         whole_scissor,
         ui(5),
         ui(6),
         ui(99),
         begin,
         ui(7),
         end,
         ui(8),
         ui(9),
         ui(10)};
    std::vector<FrameSplice> splices;

    splices.reserve(r.commands.size());

    // Every command in order.
    for (std::uint32_t i = 0; i < r.commands.size(); ++i) {
        splices.push_back({0, i});
    }

    painter.run(r, splices);
    pin("native items", dump(painter), kNativeItemsAndPlaces);
}

// What the "run command" pin expects.
constexpr std::string_view kRunCommandOps =
    "draw 0+6 | textured=1 combine=1 mag=1 min=1 clamp_s=1 clamp_t=1 zwrite=0 whole=1\n"
    "~ view_picture=11\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "  0.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "  0.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  0.0000 -1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "draw 6+6 | blend=1 zwrite=0\n"
    "  -1.0234 0.9107 1.0000 | 0.0000 0.0000 1.0000 | 30201040\n"
    "  -0.6328 0.9107 1.0000 | 1.0000 0.0000 1.0000 | 30201040\n"
    "  -1.0234 0.6875 1.0000 | 0.0000 1.0000 1.0000 | 30201040\n"
    "  -0.6328 0.9107 1.0000 | 1.0000 0.0000 1.0000 | 30201040\n"
    "  -0.6328 0.6875 1.0000 | 1.0000 1.0000 1.0000 | 30201040\n"
    "  -1.0234 0.6875 1.0000 | 0.0000 1.0000 1.0000 | 30201040\n"
    "draw 12+0 mobys=8589938688 clear_depth=1 |\n"
    "draw 12+6 | blend=1 ztest=1 zcompare=2 writes=9\n"
    "  -0.9609 0.9107 0.0000 | 0.0000 0.0000 1.0000 | 30201040\n"
    "  -0.5703 0.9107 0.0000 | 1.0000 0.0000 1.0000 | 30201040\n"
    "  -0.9609 0.6875 0.0000 | 0.0000 1.0000 1.0000 | 30201040\n"
    "  -0.5703 0.9107 0.0000 | 1.0000 0.0000 1.0000 | 30201040\n"
    "  -0.5703 0.6875 0.0000 | 1.0000 1.0000 1.0000 | 30201040\n"
    "  -0.9609 0.6875 0.0000 | 0.0000 1.0000 1.0000 | 30201040\n"
    "draw 18+6 | zwrite=0\n"
    "  -1.0000 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080\n"
    "  1.0000 1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80000080\n"
    "  -1.0000 -1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80000080\n"
    "  1.0000 1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80000080\n"
    "  1.0000 -1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80000080\n"
    "  -1.0000 -1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80000080\n"
    "draw 24+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 dk=0 \n"
    "~zwrite=0 sharp=1\n"
    "  -0.6094 0.5536 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "  -0.2188 0.5536 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  -0.6094 0.3304 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "  -0.2188 0.5536 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  -0.2188 0.3304 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  -0.6094 0.3304 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "draw 30+6 | textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0 sharp=1 whole=1 sn\n"
    "~apshot_picture=21\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "  1.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "  1.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  1.0000 -1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "draw 36+0 snapshot=22 |\n"
    "draw 36+0 effect=1 threshold=64 blur=2 |\n"
    "draw 36+6 | zwrite=0 sx0=5 sx1=49 sy0=6 sy1=59 target=65540\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080\n"
    "  1.0000 1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "  1.0000 1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080\n"
    "  1.0000 -1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080\n"
    "draw 42+0 mobys=4294975488 centre_x=12800 centre_y=6400 clear_depth=1 | target=6\n"
    "~5540\n"
    "vertices 42\n";

// Returns a recorded command of kind `o`, the rest of it left at its defaults.
FrameCommand frame_op(FrameOp o) {
    FrameCommand c;

    c.op = o;
    return c;
}

// Adds to `r` the view, the images and the screen effect test_run_command_ops reads.
void add_run_inputs(FrameRecording& r) {
    FrameView view;

    view.view = 0;
    view.rect = {0.0f, 0.0f, 256.0f, 448.0f};
    r.views.push_back(view);
    r.images.push_back(ui_image(4, 4, 0x3333));
    r.images.push_back(UiImage{0x4444, nullptr, nullptr});
    ScreenEffect glow;

    glow.kind = static_cast<ScreenEffectKind>(1);
    glow.threshold = 0x40;
    glow.blur = 2;
    r.screen_effects.push_back(glow);
}

// Returns the first commands of test_run_command_ops: the world, the HUD's sides, wide, the
// picture band, the last frame, mobys, a quad past the list and the fills.
std::vector<FrameCommand> world_and_hud_commands() {
    FrameCommand world = frame_op(FrameOp::World);

    world.view = 0;
    FrameCommand far_world = world;

    far_world.view = 3;
    FrameCommand hud = frame_op(FrameOp::HudSide);

    hud.index = 16;
    const FrameCommand hud_end = frame_op(FrameOp::HudSide);
    FrameCommand wide = frame_op(FrameOp::Wide);

    wide.index = 1;
    FrameCommand band = frame_op(FrameOp::PictureBand);

    band.index = 1;
    FrameCommand mobys = frame_op(FrameOp::Mobys);

    mobys.value = 0x2'0000'1000ull;
    FrameCommand quad = frame_op(FrameOp::UiQuad);

    quad.index = 4;
    FrameCommand fill = frame_op(FrameOp::Fill);

    fill.whole = false;
    fill.rect = {10.0f, 20.0f, 110.0f, 70.0f};
    fill.rgba = 0x4010'2030u;
    fill.blend = BlendMode::Mix;
    FrameCommand depth_fill = fill;

    depth_fill.depth_bits = 24;
    depth_fill.depth_value = 0x80'0000;
    depth_fill.depth = {true, DepthCompare::GreaterEqual};
    depth_fill.depth_write = true;
    depth_fill.writes = kWriteRed | kWriteAlpha;

    return {
        world,
        world,
        far_world,
        frame_op(FrameOp::WorldMobys),
        hud,
        fill,
        hud_end,
        wide,
        band,
        frame_op(FrameOp::LastFrame),
        mobys,
        quad,
        depth_fill,
    };
}

// Returns the last commands of test_run_command_ops: the clear, the pictures, the snapshot, the
// screen effects, a panel with its scissor, fill and mobys, and a Strip.
std::vector<FrameCommand> picture_and_effect_commands() {
    FrameCommand clear = frame_op(FrameOp::Clear);

    clear.clear = kClearColour;
    clear.rgba = 0x8000'0080u;
    FrameCommand picture = frame_op(FrameOp::Picture);

    picture.value = 1;
    picture.whole = false;
    picture.rect = {100.0f, 100.0f, 200.0f, 150.0f};
    picture.blend = BlendMode::Add;
    FrameCommand missing = picture;

    missing.value = 2;
    FrameCommand snapshot_picture = frame_op(FrameOp::Picture);

    snapshot_picture.index = 21;
    snapshot_picture.wide = true;
    FrameCommand snapshot = frame_op(FrameOp::Snapshot);

    snapshot.index = 22;
    FrameCommand prepared = frame_op(FrameOp::ScreenEffect);

    prepared.view_effect_prepared = true;
    FrameCommand past_effect = frame_op(FrameOp::ScreenEffect);

    past_effect.index = 5;
    const FrameCommand effect = frame_op(FrameOp::ScreenEffect);
    FrameCommand begin = frame_op(FrameOp::TargetBegin);

    begin.index = kRecordedTargets + 4;
    begin.width = 200;
    begin.height = 100;
    FrameCommand panel_scissor = frame_op(FrameOp::Scissor);

    panel_scissor.whole = false;
    panel_scissor.rect = {5.0f, 6.0f, 50.0f, 60.0f};
    const FrameCommand panel_fill = frame_op(FrameOp::Fill);
    FrameCommand panel_mobys = frame_op(FrameOp::Mobys);

    panel_mobys.value = 0x1'0000'2000ull;

    return {
        clear,
        picture,
        missing,
        snapshot_picture,
        snapshot,
        prepared,
        past_effect,
        effect,
        begin,
        panel_scissor,
        panel_fill,
        panel_mobys,
        frame_op(FrameOp::TargetEnd),
        frame_op(FrameOp::Strip),
    };
}

// The recorded commands not drawn as items: a view's picture at its World (once), HudSide, Wide,
// PictureBand, LastFrame, Mobys, a UiQuad past the list, fills (plain and with depth), clears, a
// picture from an image (and one missing), the snapshot's picture over a wide whole target, a
// snapshot, screen effects (prepared, past the list, drawn), a panel's scissor, and a Strip
// (which run_command passes over: its switch has no case for it).
void test_run_command_ops() {
    TexturePool textures;
    UiPainter painter(textures);

    painter.set_view_pictures({11, 0, 0, 0});
    FrameRecording r;

    add_run_inputs(r);
    r.commands = world_and_hud_commands();
    const std::vector<FrameCommand> rest = picture_and_effect_commands();

    r.commands.insert(r.commands.end(), rest.begin(), rest.end());
    std::vector<FrameSplice> splices;

    splices.reserve(r.commands.size());

    // Every command in order.
    for (std::uint32_t i = 0; i < r.commands.size(); ++i) {
        splices.push_back({0, i});
    }

    painter.set_over_last_picture(true);  // else a clear of the screen is left out
    painter.set_screen_mobys(true);
    painter.run(r, splices);
    pin("run command", dump(painter), kRunCommandOps);
}

// frame_pixel(): below the draw buffer, off a page start, of no width, inside, on a later page row,
// and past the buffer's lines.
void test_frame_pixel() {
    struct Case {
        std::uint32_t base, width;
        int x, y;
    };

    const Case cases[] = {
        {0x0800, 8, 0, 0},
        {kDrawBuffer + 8, 8, 0, 0},
        {kDrawBuffer, 0, 0, 0},
        {kDrawBuffer, 8, 10, 20},
        {kDrawBuffer, 8, 70, 40},
        {kDrawBuffer + 32 * 3, 4, 100, 50},
        {kDrawBuffer + 32 * 8 * 13, 8, 0, 0},
        {kDrawBuffer + 32 * 8 * 14, 8, 0, 0},
    };
    std::string out;

    // Each case's answer and pixel.
    for (const Case& c : cases) {
        int fx = -1;
        int fy = -1;
        const bool in = frame_pixel(c.base, c.width, c.x, c.y, fx, fy);

        out +=
            std::format("{:X} {} {},{} -> {} {},{}\n", c.base, c.width, c.x, c.y, int{in}, fx, fy);
    }

    pin("frame pixel",
        out,
        "800 8 0,0 -> 0 -1,-1\n"
        "1008 8 0,0 -> 0 -1,-1\n"
        "1000 0 0,0 -> 0 -1,-1\n"
        "1000 8 10,20 -> 1 10,20\n"
        "1000 8 70,40 -> 1 70,40\n"
        "1060 4 100,50 -> 1 36,50\n"
        "1D00 8 0,0 -> 1 0,416\n"
        "1E00 8 0,0 -> 0 0,448\n");
}

// What the "translate blend" pin expects.
constexpr std::string_view kTranslateBlendTable = "0000 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "0001 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "0002 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "0010 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "0011 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "0012 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "0020 40: 1 0 0 0.5000 0 0.0000 1\n"
                                                  "0020 C0: 1 0 0 1.0000 0 0.0000 1\n"
                                                  "0021 40: 0 1 0 0.5000 0 0.0000 1\n"
                                                  "0021 C0: 0 1 0 1.0000 0 0.0000 1\n"
                                                  "0022 40: 0 0 0 0.5000 0 0.0000 1\n"
                                                  "0022 C0: 0 0 0 1.0000 0 0.0000 1\n"
                                                  "0100 40: 1 3 2 0.0000 0 0.0000 0\n"
                                                  "0101 40: 1 4 0 0.0000 5 0.0000 1\n"
                                                  "0102 40: 3 3 2 0.0000 0 0.0000 1\n"
                                                  "0110 40: 1 6 2 0.0000 0 0.0000 0\n"
                                                  "0111 40: 6 7 0 0.0000 0 0.0000 1\n"
                                                  "0112 40: 6 6 2 0.0000 0 0.0000 1\n"
                                                  "0120 40: 1 9 2 0.5000 0 0.0000 0\n"
                                                  "0120 C0: 1 9 2 1.0000 0 0.0000 0\n"
                                                  "0121 40: 9 10 0 0.5000 0 0.0000 1\n"
                                                  "0121 C0: 9 10 0 1.0000 0 0.0000 0\n"
                                                  "0122 40: 9 9 2 0.5000 0 0.0000 1\n"
                                                  "0122 C0: 9 9 2 1.0000 0 0.0000 0\n"
                                                  "0200 40: 1 0 0 0.0000 0 0.0000 0\n"
                                                  "0201 40: 1 1 0 0.0000 1 0.0000 1\n"
                                                  "0202 40: 1 0 0 0.0000 1 0.0000 1\n"
                                                  "0210 40: 1 0 0 0.0000 0 0.0000 0\n"
                                                  "0211 40: 6 1 0 0.0000 0 0.0000 1\n"
                                                  "0212 40: 6 0 0 0.0000 0 0.0000 1\n"
                                                  "0220 40: 1 0 0 0.5000 0 0.0000 0\n"
                                                  "0220 C0: 1 0 0 1.0000 0 0.0000 0\n"
                                                  "0221 40: 9 1 0 0.5000 0 0.0000 1\n"
                                                  "0221 C0: 1 1 0 1.0000 2 1.5000 1\n"
                                                  "0222 40: 9 0 0 0.5000 0 0.0000 1\n"
                                                  "0222 C0: 1 0 0 1.0000 2 1.5000 1\n"
                                                  "1000 40: 4 3 0 0.0000 0 0.0000 1\n"
                                                  "1001 40: 3 1 1 0.0000 0 0.0000 0\n"
                                                  "1002 40: 3 3 1 0.0000 0 0.0000 1\n"
                                                  "1010 40: 7 6 0 0.0000 0 0.0000 1\n"
                                                  "1011 40: 6 1 1 0.0000 0 0.0000 0\n"
                                                  "1012 40: 6 6 1 0.0000 0 0.0000 1\n"
                                                  "1020 40: 10 9 0 0.5000 0 0.0000 1\n"
                                                  "1020 C0: 10 9 0 1.0000 0 0.0000 0\n"
                                                  "1021 40: 9 1 1 0.5000 0 0.0000 0\n"
                                                  "1021 C0: 9 1 1 1.0000 0 0.0000 0\n"
                                                  "1022 40: 9 9 1 0.5000 0 0.0000 1\n"
                                                  "1022 C0: 9 9 1 1.0000 0 0.0000 0\n"
                                                  "1100 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "1101 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "1102 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "1110 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "1111 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "1112 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "1120 40: 1 0 0 0.5000 0 0.0000 1\n"
                                                  "1120 C0: 1 0 0 1.0000 0 0.0000 1\n"
                                                  "1121 40: 0 1 0 0.5000 0 0.0000 1\n"
                                                  "1121 C0: 0 1 0 1.0000 0 0.0000 1\n"
                                                  "1122 40: 0 0 0 0.5000 0 0.0000 1\n"
                                                  "1122 C0: 0 0 0 1.0000 0 0.0000 1\n"
                                                  "1200 40: 1 3 0 0.0000 0 0.0000 1\n"
                                                  "1201 40: 5 1 0 0.0000 3 0.0000 1\n"
                                                  "1202 40: 0 3 0 0.0000 0 0.0000 1\n"
                                                  "1210 40: 1 6 0 0.0000 0 0.0000 1\n"
                                                  "1211 40: 0 1 0 0.0000 0 0.0000 0\n"
                                                  "1212 40: 0 6 0 0.0000 0 0.0000 1\n"
                                                  "1220 40: 1 9 0 0.5000 0 0.0000 1\n"
                                                  "1220 C0: 1 9 0 1.0000 0 0.0000 0\n"
                                                  "1221 40: 5 1 0 0.0000 4 0.5000 1\n"
                                                  "1221 C0: 5 1 0 0.0000 4 1.5000 0\n"
                                                  "1222 40: 0 9 0 0.5000 0 0.0000 1\n"
                                                  "1222 C0: 0 9 0 1.0000 0 0.0000 0\n"
                                                  "2000 40: 4 0 0 0.0000 0 0.0000 1\n"
                                                  "2001 40: 1 1 1 0.0000 1 0.0000 1\n"
                                                  "2002 40: 1 0 1 0.0000 1 0.0000 1\n"
                                                  "2010 40: 7 0 0 0.0000 0 0.0000 1\n"
                                                  "2011 40: 6 1 1 0.0000 0 0.0000 1\n"
                                                  "2012 40: 6 0 1 0.0000 0 0.0000 1\n"
                                                  "2020 40: 10 0 0 0.5000 0 0.0000 1\n"
                                                  "2020 C0: 10 0 0 1.0000 0 0.0000 0\n"
                                                  "2021 40: 9 1 1 0.5000 0 0.0000 1\n"
                                                  "2021 C0: 1 1 1 1.0000 2 1.5000 1\n"
                                                  "2022 40: 9 0 1 0.5000 0 0.0000 1\n"
                                                  "2022 C0: 1 0 1 1.0000 2 1.5000 1\n"
                                                  "2100 40: 1 3 2 0.0000 0 0.0000 1\n"
                                                  "2101 40: 0 4 0 0.0000 0 0.0000 1\n"
                                                  "2102 40: 0 3 2 0.0000 0 0.0000 1\n"
                                                  "2110 40: 1 6 2 0.0000 0 0.0000 1\n"
                                                  "2111 40: 0 7 0 0.0000 0 0.0000 1\n"
                                                  "2112 40: 0 6 2 0.0000 0 0.0000 1\n"
                                                  "2120 40: 1 9 2 0.5000 0 0.0000 1\n"
                                                  "2120 C0: 1 9 2 1.0000 0 0.0000 0\n"
                                                  "2121 40: 0 10 0 0.5000 0 0.0000 1\n"
                                                  "2121 C0: 0 10 0 1.0000 0 0.0000 0\n"
                                                  "2122 40: 0 9 2 0.5000 0 0.0000 1\n"
                                                  "2122 C0: 0 9 2 1.0000 0 0.0000 0\n"
                                                  "2200 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "2201 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "2202 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "2210 40: 1 0 0 0.0000 0 0.0000 1\n"
                                                  "2211 40: 0 1 0 0.0000 0 0.0000 1\n"
                                                  "2212 40: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "2220 40: 1 0 0 0.5000 0 0.0000 1\n"
                                                  "2220 C0: 1 0 0 1.0000 0 0.0000 1\n"
                                                  "2221 40: 0 1 0 0.5000 0 0.0000 1\n"
                                                  "2221 C0: 0 1 0 1.0000 0 0.0000 1\n"
                                                  "2222 40: 0 0 0 0.5000 0 0.0000 1\n"
                                                  "2222 C0: 0 0 0 1.0000 0 0.0000 1\n"
                                                  "native: 0 0 0 0.0000 0 0.0000 1\n"
                                                  "native: 9 10 0 1.0000 0 0.0000 0\n";

// Appends to `out` the line of translate_blend() for each D after `a`, `bb` and `c`, with FIX
// twice where C reads it.
void add_alpha_lines(std::string& out, std::uint8_t a, std::uint8_t bb, std::uint8_t c) {
    // D.
    for (std::uint8_t d = 0; d < 3; ++d) {
        // FIX matters only when C is 2.
        for (const std::uint8_t fix : {std::uint8_t{0x40}, std::uint8_t{0xC0}}) {
            // C other than 2 is pinned once.
            if (c != 2 && fix != 0x40) {
                continue;
            }

            const gs::Alpha alpha{a, bb, c, d, fix};
            const GpuBlend g = translate_blend(alpha);

            out += std::format(
                "{}{}{}{} {:02X}: {} {} {} {} {} {} {}\n",
                a,
                bb,
                c,
                d,
                fix,
                static_cast<int>(g.mix.source),
                static_cast<int>(g.mix.target),
                static_cast<int>(g.mix.op),
                number(g.constant),
                static_cast<int>(g.source_scale),
                number(g.fix),
                int{g.exact}
            );
        }
    }
}

// Returns the lines of translate_blend() for the two blends no ALPHA makes.
std::string native_blend_lines() {
    std::string out;

    Blend negative;

    negative.enabled = true;
    negative.source_k = -1;
    negative.dest_k = -1;
    negative.dest_m = 0;
    Blend over;

    over.enabled = true;
    over.weight = BlendWeight::Constant;
    over.constant = 1.5f;

    // The two blends no ALPHA makes.
    for (const Blend& blend : {negative, over}) {
        const GpuBlend g = translate_blend(blend);

        out += std::format(
            "native: {} {} {} {} {} {} {}\n",
            static_cast<int>(g.mix.source),
            static_cast<int>(g.mix.target),
            static_cast<int>(g.mix.op),
            number(g.constant),
            static_cast<int>(g.source_scale),
            number(g.fix),
            int{g.exact}
        );
    }

    return out;
}

// translate_blend() for every ALPHA the chip takes (A, B, D of Cs, Cd and 0, C of As, Ad and FIX,
// FIX below and above 1), and for two blends no ALPHA makes: both terms negative, and a weight
// above 1 that weighs Cd too.
void test_translate_blend_table() {
    std::string out;

    // Every A, B, C and D; FIX twice where C reads it.
    for (std::uint8_t a = 0; a < 3; ++a) {
        // B.
        for (std::uint8_t bb = 0; bb < 3; ++bb) {
            // C.
            for (std::uint8_t c = 0; c < 3; ++c) {
                add_alpha_lines(out, a, bb, c);
            }
        }
    }

    out += native_blend_lines();
    pin("translate blend", out, kTranslateBlendTable);
}

// A quad whose texture was never put anywhere: with OPENRAC_SHOW_MISSING set the placeholder is
// drawn, else nothing is written.
void test_missing_texture(bool shown) {
    TexturePool textures;
    UiPainter painter(textures);
    const std::uint64_t missing = openrac::test::tex0(0x3800, 1, gs::kPsmct32, 2, 2, true);

    paint(
        painter, {openrac::test::textured(rect(100, 100, 120, 120, 0x8080'8080u), missing, {4, 4})}
    );
    pin("missing texture",
        dump(painter, false),
        shown ? "draw 0+6 | tex=1 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1\nvertices 6\n"
              : "draw 0+6 | tex=1 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1 zwrite=0 writes=0\n"
                "vertices 6\n");
}

}  // namespace

int main(int argc, char** argv) {
    // With "env", only what the environment changes is pinned.
    if (argc > 1 && std::string_view(argv[1]) == "env") {
        test_missing_texture(true);
        return openrac::test::result();
    }

    test_placement_commands();
    test_draw_states();
    test_native_quads();
    test_rectangles();
    test_round_ui_frame();
    test_hud_side();
    test_native_items_and_places();
    test_run_command_ops();
    test_frame_pixel();
    test_translate_blend_table();
    test_missing_texture(false);

    return openrac::test::result();
}
