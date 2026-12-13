// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the direct renderer's CPU half (renderer/direct/direct.cpp), written
// before the refactor that splits its long functions: GIF and VIF parsing, register writes, the
// kicks, conversion, draw state, sprites, the rounded text frame, the HUD's placement, recorded
// commands, frame uploads and the blend translation. The expected values were copied from a run of
// the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say what the code does, not
// what it should do. A value marked "pinned as found" looks wrong and is kept so a refactor that
// changes it is noticed. Floats are printed to four places, so the text is the same on every
// platform. Run with the argument "env" (and OPENRAC_UI_RESIDUAL and OPENRAC_SHOW_MISSING set), it
// pins the paths those variables open instead.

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
#include "common/log.h"
#include "renderer/direct/direct.h"
#include "renderer/frame/frame_record.h"
#include "renderer/frame/ui_records.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pool.h"
#include "renderer_gif_builder.h"

namespace {

using namespace openrac::renderer;
using openrac::test::GifBuilder;
using openrac::test::prim;
using openrac::test::rgbaq;
using openrac::test::xyz2;

// The GS register the port's markers write.
constexpr std::uint8_t kNop = 0x7F;
// The block the draw buffer starts at (direct.h's default).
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
// tests, writes, scissor, fog and the port's own flags.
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
        {"fog", s.fog, d.fog},
        {"fog_colour", s.fog_colour, d.fog_colour},
        {"frame_source", s.frame_source, d.frame_source},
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

// Returns one vertex: position, texture coordinates, colour and fog.
std::string vertex_text(const DirectVertex& v) {
    return std::format(
        "{} {} {} | {} {} {} | {:02X}{:02X}{:02X}{:02X} {}",
        number(v.x),
        number(v.y),
        number(v.z),
        number(v.s),
        number(v.t),
        number(v.q),
        v.rgba[0],
        v.rgba[1],
        v.rgba[2],
        v.rgba[3],
        number(v.fog)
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

// The same for an interpreter.
std::string dump(const GifInterpreter& gif, bool vertices = true) {
    return dump(gif.draws(), gif.vertices(), vertices);
}

// Returns only the vertices' positions, four to a line.
std::string positions(const GifInterpreter& gif) {
    std::string out;

    // Each vertex's x and y, a line broken after every fourth.
    for (std::size_t i = 0; i < gif.vertices().size(); ++i) {
        const DirectVertex& v = gif.vertices()[i];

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

// Returns FRAME: base page, width in 64-pixel units, masked bits.
std::uint64_t frame_reg(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t fbmsk = 0) {
    return std::uint64_t{fbp} | (std::uint64_t{fbw} << 16) | (std::uint64_t{fbmsk} << 32);
}

// Returns XYOFFSET for a buffer `width` x `height` pixels centred on 2048.
std::uint64_t offset_reg(std::uint32_t width, std::uint32_t height) {
    return (std::uint64_t{2048 - width / 2} << 4) | (std::uint64_t{2048 - height / 2} << 36);
}

// Returns ZBUF: format (low 4 bits) and the write mask.
std::uint64_t zbuf_reg(std::uint32_t psm, bool zmsk) {
    return (std::uint64_t{psm} << 24) | (std::uint64_t{zmsk} << 32);
}

// Returns TEX1: magnify and minify filters.
std::uint64_t tex1_reg(bool mmag, std::uint32_t mmin) {
    return (std::uint64_t{mmag} << 5) | (std::uint64_t{mmin} << 6);
}

// Returns CLAMP: the wrap modes across and down.
std::uint64_t clamp_reg(std::uint32_t wms, std::uint32_t wmt) {
    return std::uint64_t{wms} | (std::uint64_t{wmt} << 2);
}

// Returns BITBLTBUF for a copy from `sbp` to `dbp`.
std::uint64_t blit_reg(
    std::uint32_t sbp, std::uint32_t sbw, std::uint32_t dbp, std::uint32_t dbw, std::uint8_t dpsm
) {
    return std::uint64_t{sbp} | (std::uint64_t{sbw} << 16) | (std::uint64_t{dbp} << 32)
           | (std::uint64_t{dbw} << 48) | (std::uint64_t{dpsm} << 56);
}

// Returns TRXPOS: source and destination corners.
std::uint64_t trxpos_reg(std::uint32_t sx, std::uint32_t sy, std::uint32_t dx, std::uint32_t dy) {
    return std::uint64_t{sx} | (std::uint64_t{sy} << 16) | (std::uint64_t{dx} << 32)
           | (std::uint64_t{dy} << 48);
}

// Returns a marker for the NOP register: `kind` in the top 16 bits, `low` below.
std::uint64_t marker(std::uint64_t kind, std::uint64_t low) {
    return (kind << 48) | low;
}

// Two opposite corners of a sprite, in screen pixels.
struct SpriteCorners {
    double x0;  // The first corner's x.
    double y0;  // The first corner's y.
    double x1;  // The second corner's x.
    double y1;  // The second corner's y.
};

// Adds an untextured sprite between `corners` in `colour`, blended when `abe`.
void add_sprite(GifBuilder& b, SpriteCorners corners, std::uint64_t colour, bool abe = false) {
    b.ad(
        {{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, abe)},
         {gs::kRgbaq, colour},
         {gs::kXyz2, xyz2(corners.x0, corners.y0, 0x100)},
         {gs::kXyz2, xyz2(corners.x1, corners.y1, 0x100)}}
    );
}

// Returns `w` x `h` 32-bit texels, each a different colour, alpha 0x80.
std::vector<std::uint8_t> texels(std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint8_t> out;

    // One texel at a time, its colour from its index.
    for (std::uint32_t i = 0; i < w * h; ++i) {
        out.insert(
            out.end(),
            {static_cast<std::uint8_t>(i * 7), static_cast<std::uint8_t>(i * 3), 0x40, 0x80}
        );
    }

    return out;
}

// Returns an image of `w` x `h` texels, opaque grey, with the given hash.
UiImage ui_image(int w, int h, std::uint64_t hash) {
    auto image = std::make_shared<Rgba8Image>();

    image->width = w;
    image->height = h;
    image->pixels.assign(static_cast<std::size_t>(w) * h * 4, 0x80);

    return UiImage{hash, image, nullptr};
}

// PACKED data: PRE, then every descriptor the interpreter reads, kicks that draw and kicks that do
// not (ADC, the 3 registers), and the reserved descriptors.
void test_gif_packed_descriptors() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;
    // A triangle with fog, Gouraud: every descriptor once, in one loop of 16 registers.
    const std::uint64_t triangle = prim(gs::PrimKind::Triangle, true, false, false) | (1u << 5);

    const std::uint64_t regs = 0x6 | (0x8ull << 4) | (0x7ull << 8) | (0x9ull << 12) | (0x2ull << 16)
                               | (0x1ull << 20) | (0xAull << 24) | (0x4ull << 28) | (0xCull << 32)
                               | (0xDull << 36) | (0x3ull << 40) | (0xFull << 44) | (0xBull << 48)
                               | (0x5ull << 52) | (0x4ull << 56) | (0x5ull << 60);
    b.tag(1, true, gs::GifTag::kPacked, 0, regs, true, static_cast<std::uint32_t>(triangle));
    const auto xy = [](double x, double y) {
        return static_cast<std::uint64_t>((1792.0 + x) * 16.0)
               | (static_cast<std::uint64_t>((1824.0 + y) * 16.0) << 32);
    };
    b.qword(openrac::test::tex0(0x2000, 1, gs::kPsmct32, 2, 2, true), 0);   // TEX0_1
    b.qword(clamp_reg(1, 1), 0);                                            // CLAMP1
    b.qword(openrac::test::tex0(0x2100, 1, gs::kPsmct32, 3, 3, false), 0);  // TEX0_2
    b.qword(clamp_reg(0, 0), 0);                                            // CLAMP2
    b.qword(0x3F00'0000ull | (0x3E80'0000ull << 32), 0x4000'0000ull);       // ST, Q 2
    b.qword(0x10 | (0x20ull << 32), 0x30 | (0x40ull << 32));                // RGBAQ
    b.qword(0, 0x40ull << 36);                                              // FOG
    b.qword(xy(10, 10), (0x200ull << 4) | (1ull << 47));                    // XYZF2, ADC
    b.qword(xy(20, 10), 0x200ull << 4);                                     // XYZF3
    b.qword(xy(30, 30), 0x300);                                             // XYZ3
    b.qword(0x40 | (0x50ull << 32), 0);                                     // UV
    b.qword(0, 0);                                                          // NOP
    b.qword(0, 0);                                                          // reserved
    b.qword(xy(100, 100), 0x400 | (1ull << 47));                            // XYZ2, ADC
    b.qword(xy(200, 100), (0x400ull << 4) | (0x80ull << 36));               // XYZF2
    b.qword(xy(100, 200), 0x400);                                           // XYZ2
    CHECK(gif.gif(b.bytes));
    pin("packed descriptors",
        dump(gif),
        "draw 0+3 | ztest=1 fog=1\n"
        "  -0.6094 0.5536 -0.9999 | 0.5000 0.2500 2.0000 | 10203040 0.0000\n"
        "  -0.2188 0.5536 -0.9999 | 0.5000 0.2500 2.0000 | 10203040 0.5020\n"
        "  -0.6094 0.1071 -0.9999 | 0.5000 0.2500 2.0000 | 10203040 0.5020\n"
        "vertices 3\n");
}

// REGLIST data: an odd count of words padded to a quadword, A+D and NOP descriptors skipped; and a
// packet that ends inside a tag fails with its size.
void test_gif_reglist_and_errors() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    // PRIM, RGBAQ, A+D (skipped), NOP (skipped), RGBAQ: five words, three quadwords.
    b.tag(
        1, false, gs::GifTag::kReglist, 5, 0x0 | (0x1 << 4) | (0xE << 8) | (0xF << 12) | (0x1 << 16)
    );
    b.qword(prim(gs::PrimKind::Triangle, false, false, false), rgbaq(0x11, 0x22, 0x33, 0x80));
    b.qword(0xDEAD, 0xBEEF);
    b.qword(rgbaq(0x44, 0x55, 0x66, 0x70), 0);
    // Three XYZ2 words in loops of one register: two quadwords.
    b.tag(3, true, gs::GifTag::kReglist, 1, 0x5);
    const auto xyz = [](double x, double y) {
        return static_cast<std::uint64_t>((1792.0 + x) * 16.0)
               | (static_cast<std::uint64_t>((1824.0 + y) * 16.0) << 16) | (0x55ull << 32);
    };
    b.qword(xyz(0, 0), xyz(64, 0));
    b.qword(xyz(0, 64), 0);
    CHECK(gif.gif(b.bytes));
    pin("reglist",
        dump(gif),
        "draw 0+3 | ztest=1\n"
        "  -1.0000 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 44556670 1.0000\n"
        "  -0.7500 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 44556670 1.0000\n"
        "  -1.0000 0.7143 -1.0000 | 0.0000 0.0000 1.0000 | 44556670 1.0000\n"
        "vertices 3\n");
    // Eight bytes after the last tag are no tag.
    const std::vector<std::uint8_t> short_packet(8, 0);

    CHECK(!gif.gif(short_packet));
    pin("short packet error", gif.error() + "\n", "GIF packet of 8 bytes ends inside a tag\n");
}

// Checks that IMAGE data running past a call is carried into the next one, and that IMAGE and
// DISABLE data with no transfer open is passed over; `gif` is cleared.
void test_gif_carried_image(GifInterpreter& gif) {
    // An upload of a 4 x 4 texture whose IMAGE data comes in two calls, then a sprite drawing it.
    GifBuilder up;

    up.image(0x2000, 1, gs::kPsmct32, 4, 4, texels(4, 4));
    const std::size_t cut = up.bytes.size() - 32;

    CHECK(gif.gif(std::span(up.bytes).first(cut)));
    CHECK(gif.gif(std::span(up.bytes).subspan(cut)));
    // IMAGE and DISABLE data with no transfer open is passed over.
    GifBuilder stray;

    stray.tag(1, false, gs::GifTag::kImage, 0, 0);
    stray.qword(1, 2);
    stray.tag(1, false, gs::GifTag::kDisable, 0, 0);
    stray.qword(3, 4);
    stray
        .ad({{gs::kTex0_1, openrac::test::tex0(0x2000, 1, gs::kPsmct32, 2, 2, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(100, 100, 0)},
             {gs::kUv, openrac::test::uv(4, 4)},
             {gs::kXyz2, xyz2(140, 140, 0)}},
            true);
    CHECK(gif.gif(stray.bytes));
    pin("carried image",
        dump(gif),
        "draw 0+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1\n"
        "  -0.6094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.4531 0.5536 -1.0000 | 1.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.6094 0.3750 -1.0000 | 0.0000 1.0000 1.0000 | 80000080 1.0000\n"
        "  -0.4531 0.5536 -1.0000 | 1.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.4531 0.3750 -1.0000 | 1.0000 1.0000 1.0000 | 80000080 1.0000\n"
        "  -0.6094 0.3750 -1.0000 | 0.0000 1.0000 1.0000 | 80000080 1.0000\n"
        "vertices 6\n");
}

// A tag cut by the end of a packet outside a VIF DIRECT, and image data running past a packet,
// are carried into the next call; image data with no transfer open (IMAGE and DISABLE) is dropped.
void test_gif_carried_parts() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    add_sprite(b, {10, 10, 50, 50}, rgbaq(0x80, 0, 0, 0x80));
    // Cut in the middle of the A+D data: nothing drawn until the rest comes.
    const std::size_t half = b.bytes.size() - 24;

    const std::vector<std::uint8_t> first(
        b.bytes.begin(), b.bytes.begin() + static_cast<std::ptrdiff_t>(half)
    );
    const std::vector<std::uint8_t> rest(
        b.bytes.begin() + static_cast<std::ptrdiff_t>(half), b.bytes.end()
    );
    CHECK(gif.gif(first));
    const std::size_t drawn_after_first = gif.draws().size();

    CHECK(gif.gif(rest));
    pin("carried tag",
        std::format("after first {}\n", drawn_after_first) + dump(gif),
        "after first 0\n"
        "draw 0+6 | ztest=1\n"
        "  -0.9609 0.9554 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.8047 0.9554 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9609 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.8047 0.9554 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.8047 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9609 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "vertices 6\n");
    gif.clear();
    test_gif_carried_image(gif);
}

// The VIF codes stepped over (with their data words), DIRECT and DIRECTHL, and a DIRECT of the
// largest size (immediate 0: 65536 quadwords of empty tags).
void test_vif_codes() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder p1;

    add_sprite(p1, {0, 0, 32, 32}, rgbaq(0x80, 0x10, 0, 0x80));
    GifBuilder p2;

    add_sprite(p2, {64, 64, 96, 96}, rgbaq(0, 0x80, 0x10, 0x80));
    std::vector<std::uint8_t> stream;

    const auto word = [&](std::uint32_t w) {
        // Four bytes, the lowest first.
        for (int i = 0; i < 4; ++i) {
            stream.push_back(static_cast<std::uint8_t>(w >> (i * 8)));
        }
    };

    // Every code that carries no data.
    for (const std::uint32_t code :
         {0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x10u, 0x11u, 0x13u}) {
        word(code << 24);
    }

    word(0x20u << 24);  // STMASK and its word
    word(0xFFFF'FFFFu);
    word(0x30u << 24);

    // STROW's four words.
    for (int i = 0; i < 4; ++i) {
        word(0x5000'0000u);
    }

    word(0x31u << 24);

    // STCOL's four words.
    for (int i = 0; i < 4; ++i) {
        word(0x5100'0000u);
    }

    word(0x8000'0000u);  // NOP with the interrupt bit
    word(0x5000'0000u | static_cast<std::uint32_t>(p1.bytes.size() / 16));
    stream.insert(stream.end(), p1.bytes.begin(), p1.bytes.end());
    word(0x5100'0000u | static_cast<std::uint32_t>(p2.bytes.size() / 16));
    stream.insert(stream.end(), p2.bytes.begin(), p2.bytes.end());
    word(0x5000'0000u);
    stream.resize(stream.size() + std::size_t{65'536} * 16, 0);
    CHECK(gif.vif(stream));
    pin("vif codes",
        dump(gif, false),
        "draw 0+12 | ztest=1\n"
        "vertices 12\n");
}

// VIF streams that fail or drop: a DIRECT past the stream's end, a code that feeds a VU program, a
// PACKED tag cut by its DIRECT's end (dropped, the next DIRECT read afresh), and bytes carried from
// a GIF call outside a DIRECT that leave a DIRECT's packet ending inside a tag.
void test_vif_failures() {
    TexturePool textures;
    GifInterpreter gif(textures);
    const std::vector<std::uint8_t> past = {0x02, 0x00, 0x00, 0x50, 0, 0, 0, 0};

    CHECK(!gif.vif(past));
    std::string errors = gif.error() + "\n";
    const std::vector<std::uint8_t> mscal = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14};

    CHECK(!gif.vif(mscal));
    errors += gif.error() + "\n";
    // A PACKED tag that wants one quadword more than its DIRECT holds, then a whole sprite.
    GifBuilder sprite;

    add_sprite(sprite, {0, 0, 16, 16}, rgbaq(0x80, 0x80, 0x80, 0x80));
    std::vector<std::uint8_t> stream = {0x01, 0x00, 0x00, 0x50};
    GifBuilder cut;

    cut.tag(1, false, gs::GifTag::kPacked, 1, gs::kPackedAd);
    stream.insert(stream.end(), cut.bytes.begin(), cut.bytes.end());
    const auto qwords = static_cast<std::uint8_t>(sprite.bytes.size() / 16);

    stream.insert(stream.end(), {qwords, 0x00, 0x00, 0x50});
    stream.insert(stream.end(), sprite.bytes.begin(), sprite.bytes.end());
    CHECK(gif.vif(stream));
    errors += std::format("after the cut tag {} draws\n", gif.draws().size());
    // 24 bytes outside a DIRECT (a tag and half its data) carried; a DIRECT of one quadword then
    // leaves eight bytes over.
    GifBuilder half;

    half.tag(1, false, gs::GifTag::kPacked, 1, gs::kPackedAd);
    half.bytes.resize(24, 0);
    CHECK(gif.gif(half.bytes));
    std::vector<std::uint8_t> direct = {0x01, 0x00, 0x00, 0x50};

    direct.resize(20, 0);
    const bool read = gif.vif(direct);

    errors += std::format("joined read {}: {}\n", int{read}, gif.error());
    pin("vif failures",
        errors,
        "VIF DIRECT at 0x0 runs past the stream\n"
        "VIF command 0x14 at 0x4 feeds a VU program; the direct renderer reads only DIREC\n"
        "~T data\n"
        "after the cut tag 1 draws\n"
        "joined read 0: GIF packet of 40 bytes ends inside a tag\n");
}

// Context 2's registers (TEX1, CLAMP, XYOFFSET, SCISSOR, ALPHA, TEST, FRAME, ZBUF) and FOGCOL,
// drawn through a sprite in context 2 with blending and fog; and an unknown register.
void test_register_context_two() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    const std::uint64_t test = openrac::test::test_reg(
        true, gs::AlphaTest::Gequal, 0x40, gs::AlphaFail::FbOnly, gs::DepthTest::Gequal
    );
    b
        .ad({{gs::kTex1_2, tex1_reg(true, 4)},
             {gs::kClamp2, clamp_reg(1, 0)},
             {gs::kXyoffset2, offset_reg(640, 448)},
             {gs::kScissor2, openrac::test::scissor(10, 629, 20, 427)},
             {gs::kAlpha2, openrac::test::alpha_reg(0, 1, 0, 1)},
             {gs::kTest2, test},
             {gs::kFrame2, frame_reg(0, 10, 0xFF00'0000u)},
             {gs::kZbuf2, zbuf_reg(2, true)},
             {gs::kFogcol, 0x12'3456},
             {gs::kTexflush, 0},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, true, false, true) | (1u << 5)},
             {gs::kRgbaq, rgbaq(0x80, 0x40, 0x20, 0x60)},
             {gs::kXyz2,
              (std::uint64_t{2048 - 320 + 100} * 16) | (std::uint64_t{2048 - 224 + 50} * 16 << 16)
                  | (0x1234ull << 32)},
             {gs::kXyz2,
              (std::uint64_t{2048 - 320 + 200} * 16) | (std::uint64_t{2048 - 224 + 150} * 16 << 16)
                  | (0x1234ull << 32)}},
            true);
    CHECK(gif.gif(b.bytes));
    pin("context two",
        dump(gif),
        "draw 0+6 | blend=1 atest=5 aref=64 afail=1 ztest=1 zcompare=2 zwrite=0 writes=7 \n"
        "~sx0=8 sx1=503 sy0=20 sy1=427 fog=1 fog_colour=1193046\n"
        "  -0.6875 0.7768 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "  -0.3750 0.7768 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "  -0.6875 0.3304 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "  -0.3750 0.7768 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "  -0.3750 0.3304 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "  -0.6875 0.3304 -0.8578 | 0.0000 0.0000 1.0000 | 80402060 1.0000\n"
        "vertices 6\n");
}

// PRMODE in place of PRIM's attributes (PRMODECONT 0), TEX2 rewriting TEX0's format, TEXA, and the
// XYZF registers written through A+D.
void test_register_prmode_and_tex2() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    b.image(0x2000, 1, gs::kPsmct32, 4, 4, texels(4, 4));
    b
        .ad({{gs::kTex0_1, openrac::test::tex0(0x2000, 1, gs::kPsmct16, 2, 2, true)},
             {gs::kTex2_1, std::uint64_t{gs::kPsmct32} << 20},
             {gs::kTexa, 0x80 | (0x80ull << 32)},
             {gs::kPrmodecont, 0},
             {gs::kPrmode, prim(gs::PrimKind::Point, false, true, false, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, true, false, true)},
             {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyzf2, xyz2(10, 10, 0x22) | (0x11ull << 56)},
             {gs::kUv, openrac::test::uv(4, 4)},
             {gs::kXyzf2, xyz2(30, 30, 0x22) | (0x33ull << 56)},
             {gs::kPrmodecont, 1},
             {gs::kTex2_2, std::uint64_t{gs::kPsmct16} << 20},
             {gs::kFog, 0x7Full << 56},
             {gs::kXyzf3, xyz2(50, 50, 0x22)},
             {gs::kXyzf2, xyz2(60, 60, 0x22)}},
            true);
    CHECK(gif.gif(b.bytes));
    pin("prmode and tex2",
        dump(gif),
        "draw 0+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1\n"
        "  -0.9609 0.9554 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.2000\n"
        "  -0.8828 0.9554 -1.0000 | 1.0000 0.0000 1.0000 | 80808080 0.2000\n"
        "  -0.9609 0.8661 -1.0000 | 0.0000 1.0000 1.0000 | 80808080 0.2000\n"
        "  -0.8828 0.9554 -1.0000 | 1.0000 0.0000 1.0000 | 80808080 0.2000\n"
        "  -0.8828 0.8661 -1.0000 | 1.0000 1.0000 1.0000 | 80808080 0.2000\n"
        "  -0.9609 0.8661 -1.0000 | 0.0000 1.0000 1.0000 | 80808080 0.2000\n"
        "draw 6+6 | blend=1 ztest=1\n"
        "  -0.8047 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "  -0.7656 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "  -0.8047 0.7321 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "  -0.7656 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "  -0.7656 0.7321 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "  -0.8047 0.7321 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 0.0000\n"
        "vertices 12\n");
}

// Returns the off-screen targets `gif` noted and those drawn since the last call, as the markers
// pin writes them; the drawn ones are taken.
std::string block_lines(GifInterpreter& gif) {
    std::string blocks = "offscreen";

    // The off-screen targets noted.
    for (const std::uint32_t block : gif.offscreen_blocks()) {
        blocks += std::format(" {:X}", block);
    }

    blocks += "\ndrawn";

    // The targets drawn since the last call.
    for (const std::uint32_t block : gif.take_drawn_blocks()) {
        blocks += std::format(" {:X}", block);
    }

    return blocks;
}

// Sends `gif` two sprites: the first inside the whole, picture and unclipped markers, after a
// native quad past the list and a frame marker; the second after a moby marker.
void send_marked_sprites(GifInterpreter& gif) {
    GifBuilder b;

    b.ad(
        {{kNop, marker(GifInterpreter::kUiQuadMarker, 3)},
         {kNop, marker(GifInterpreter::kFrameMarker, 0)},
         {kNop, marker(GifInterpreter::kWholeMarker, 1)},
         {kNop, marker(GifInterpreter::kPictureMarker, 1)},
         {kNop, marker(GifInterpreter::kUnclippedMarker, 1)}}
    );
    add_sprite(b, {0, 0, 16, 16}, rgbaq(0x80, 0, 0, 0x80));
    b.ad(
        {{kNop, marker(GifInterpreter::kWholeMarker, 0)},
         {kNop, marker(GifInterpreter::kPictureMarker, 0)},
         {kNop, marker(GifInterpreter::kUnclippedMarker, 0)},
         {kNop, marker(GifInterpreter::kMobyMarker, 0x2'0000'1000ull)}}
    );
    add_sprite(b, {20, 0, 36, 16}, rgbaq(0, 0x80, 0, 0x80));
    CHECK(gif.gif(b.bytes));
}

// The NOP markers: a native quad past the list (nothing), the frame marker with and without a
// snapshot, the whole, picture and unclipped markers around sprites, and mobys on screen (with and
// without set_screen_mobys) and off-screen (with a depth clear only for the first).
void test_register_markers() {
    TexturePool textures;
    GifInterpreter gif(textures);

    send_marked_sprites(gif);
    // With a snapshot, the frame marker draws it over the screen; with screen mobys, a moby marker
    // is a draw of its own, the first clearing depth.
    g_frame_snapshot.texture = 9;
    gif.set_screen_mobys(true);
    GifBuilder c;

    c
        .ad({{kNop, marker(GifInterpreter::kFrameMarker, 0)},
             {kNop, marker(GifInterpreter::kMobyMarker, 0x1'0000'2000ull)},
             {kNop, marker(GifInterpreter::kMobyMarker, 0x1'0000'3000ull)},
             {gs::kFrame1, frame_reg(0x180, 4)},
             {gs::kXyoffset1, offset_reg(256, 256)},
             {kNop, marker(GifInterpreter::kMobyMarker, 0x3'0000'4000ull)},
             {kNop, marker(GifInterpreter::kMobyMarker, 0x3'0000'5000ull)}},
            true);
    CHECK(gif.gif(c.bytes));
    g_frame_snapshot.texture = 0;
    const std::string blocks = block_lines(gif);

    pin("markers",
        dump(gif) + blocks + "\n",
        "draw 0+6 | ztest=1 whole=1 picture=1 unclipped=1\n"
        "  -1.0000 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9375 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -1.0000 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9375 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9375 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -1.0000 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "draw 6+6 | ztest=1\n"
        "  -0.9219 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  -0.8594 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  -0.9219 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  -0.8594 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  -0.8594 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  -0.9219 0.9286 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "draw 12+6 | textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0 snapshot=1\n"
        "  -1.0000 1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
        "  1.0000 1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
        "  -1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
        "  1.0000 1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
        "  1.0000 -1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
        "  -1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
        "draw 18+0 mobys=5567012093678329856 clear_depth=1 |\n"
        "draw 18+0 mobys=5567012093678333952 |\n"
        "draw 18+0 mobys=5567012102268272640 centre_x=16384 centre_y=16384 clear_depth=1 \n"
        "~| target=12288\n"
        "draw 18+0 mobys=5567012102268276736 centre_x=16384 centre_y=16384 | target=12288\n"
        "vertices 18\n"
        "offscreen 3000\n"
        "drawn 3000\n");
}

// TRXDIR: a copy out of the draw buffer kept as part of the frame (and sampled), a copy between
// other blocks passed over, a transfer back to the host passed over; and an upload over a frame
// copy forgets it.
void test_register_transfers() {
    TexturePool textures;
    GifInterpreter gif(textures);
    GifBuilder b;

    b.ad(
        {{gs::kFrame1, frame_reg(kDrawBuffer / 32, 8)},
         {gs::kBitbltbuf, blit_reg(kDrawBuffer + 8 * 32, 8, 0x2800, 4, gs::kPsmct32)},
         {gs::kTrxpos, trxpos_reg(16, 4, 0, 0)},
         {gs::kTrxreg, std::uint64_t{64} | (std::uint64_t{32} << 32)},
         {gs::kTrxdir, 2},
         {gs::kBitbltbuf, blit_reg(0x3000, 4, 0x3400, 4, gs::kPsmct32)},
         {gs::kTrxdir, 2},
         {gs::kTrxdir, 1},
         {gs::kTex0_1, openrac::test::tex0(0x2800, 4, gs::kPsmct32, 6, 5, false)},
         {gs::kTex1_1, tex1_reg(true, 1)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, xyz2(100, 100, 0)},
         {gs::kUv, openrac::test::uv(64, 32)},
         {gs::kXyz2, xyz2(164, 132, 0)}}
    );
    // The same block uploaded to: the frame copy is forgotten and the texture drawn.
    b.image(0x2800, 4, gs::kPsmct32, 4, 4, texels(4, 4));
    b
        .ad({{gs::kTex0_1, openrac::test::tex0(0x2800, 4, gs::kPsmct32, 6, 5, false)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(200, 100, 0)},
             {gs::kUv, openrac::test::uv(4, 4)},
             {gs::kXyz2, xyz2(264, 132, 0)}},
            true);
    CHECK(gif.gif(b.bytes));
    pin("transfers",
        dump(gif),
        "draw 0+6 | textured=1 mag=1 min=1 clamp_s=1 clamp_t=1 ztest=1 frame_source=1\n"
        "  -0.6094 0.5536 -1.0000 | 0.0312 0.9196 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.5536 -1.0000 | 0.1562 0.9196 1.0000 | 80808080 1.0000\n"
        "  -0.6094 0.4107 -1.0000 | 0.0312 0.8482 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.5536 -1.0000 | 0.1562 0.9196 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.4107 -1.0000 | 0.1562 0.8482 1.0000 | 80808080 1.0000\n"
        "  -0.6094 0.4107 -1.0000 | 0.0312 0.8482 1.0000 | 80808080 1.0000\n"
        "draw 6+6 | tex=2 textured=1 mag=1 min=1 clamp_s=1 clamp_t=1 ztest=1\n"
        "  -0.2188 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
        "  0.0312 0.5536 -1.0000 | 0.0625 0.0000 1.0000 | 80808080 1.0000\n"
        "  -0.2188 0.4107 -1.0000 | 0.0000 0.1250 1.0000 | 80808080 1.0000\n"
        "  0.0312 0.5536 -1.0000 | 0.0625 0.0000 1.0000 | 80808080 1.0000\n"
        "  0.0312 0.4107 -1.0000 | 0.0625 0.1250 1.0000 | 80808080 1.0000\n"
        "  -0.2188 0.4107 -1.0000 | 0.0000 0.1250 1.0000 | 80808080 1.0000\n"
        "vertices 12\n");
}

// Returns the GIF stream of test_kick_kinds: each primitive kind through its kicks, each kick in
// its own red.
std::vector<std::uint8_t> kick_kind_stream() {
    GifBuilder b;

    const auto colour = [](std::uint8_t r) {
        return GifBuilder::Write{gs::kRgbaq, rgbaq(r, 0x40, 0x20, 0x80)};
    };
    b.ad(
        {{gs::kPrim, prim(gs::PrimKind::Point, false, false, false)},
         colour(1),
         {gs::kXyz2, xyz2(5, 5, 0)},
         {gs::kPrim, prim(gs::PrimKind::Line, false, false, false)},
         colour(2),
         {gs::kXyz2, xyz2(10, 10, 0)},
         colour(3),
         {gs::kXyz2, xyz2(40, 20, 0)},
         {gs::kXyz2, xyz2(50, 50, 0)},
         {gs::kXyz2, xyz2(50, 50, 0)},
         {gs::kPrim, prim(gs::PrimKind::LineStrip, true, false, false)},
         colour(4),
         {gs::kXyz2, xyz2(60, 10, 0)},
         colour(5),
         {gs::kXyz2, xyz2(70, 30, 0)},
         {gs::kXyz3, xyz2(80, 10, 0)},
         {gs::kXyz2, xyz2(90, 30, 0)}}
    );
    b.ad(
        {{gs::kPrim, prim(gs::PrimKind::Triangle, false, false, false)},
         colour(6),
         {gs::kXyz2, xyz2(100, 100, 0)},
         colour(7),
         {gs::kXyz2, xyz2(140, 100, 0)},
         colour(8),
         {gs::kXyz2, xyz2(100, 140, 0)},
         {gs::kPrim, prim(gs::PrimKind::TriangleStrip, true, false, false)},
         colour(9),
         {gs::kXyz2, xyz2(200, 100, 0)},
         {gs::kXyz2, xyz2(240, 100, 0)},
         {gs::kXyz3, xyz2(200, 140, 0)},
         {gs::kXyz2, xyz2(240, 140, 0)},
         {gs::kPrim, prim(gs::PrimKind::TriangleFan, true, false, false)},
         colour(10),
         {gs::kXyz2, xyz2(300, 300, 0)},
         {gs::kXyz2, xyz2(340, 300, 0)},
         {gs::kXyz2, xyz2(340, 340, 0)},
         {gs::kXyz2, xyz2(300, 340, 0)}}
    );
    b
        .ad({{gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
             colour(11),
             {gs::kXyz2, xyz2(400, 400, 0)},
             {gs::kXyz3, xyz2(420, 420, 0)},
             {gs::kXyz2, xyz2(430, 400, 0)},
             {gs::kXyz2, xyz2(440, 420, 0)},
             {gs::kPrim, 7},
             {gs::kXyz2, xyz2(1, 1, 0)},
             {gs::kXyz2, xyz2(2, 2, 0)}},
            true);

    return b.bytes;
}

// Each primitive kind through its kicks: points, lines (one of no length), line strips, triangles,
// strips, fans and sprites; a sprite completed by XYZ3 draws nothing; the invalid kind drops its
// vertices. Pinned as found: the line of no length gets a quad of no area (its fixed normal is
// along x, and both ends are the same point), so it covers no pixel.
void test_kick_kinds() {
    TexturePool textures;
    GifInterpreter gif(textures);

    CHECK(gif.gif(kick_kind_stream()));
    pin("kick kinds",
        dump(gif),
        "draw 0+48 | ztest=1\n"
        "  -0.9805 0.9777 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9766 0.9777 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9805 0.9732 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9766 0.9777 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9766 0.9732 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9805 0.9732 -1.0000 | 0.0000 0.0000 1.0000 | 01402080 1.0000\n"
        "  -0.9616 0.9532 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.9603 0.9575 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8444 0.9086 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.9603 0.9575 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8431 0.9128 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8444 0.9086 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8027 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8066 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8027 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8066 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8066 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.8027 0.7768 -1.0000 | 0.0000 0.0000 1.0000 | 03402080 1.0000\n"
        "  -0.7674 0.9544 -1.0000 | 0.0000 0.0000 1.0000 | 04402080 1.0000\n"
        "  -0.7639 0.9564 -1.0000 | 0.0000 0.0000 1.0000 | 04402080 1.0000\n"
        "  -0.7283 0.8651 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.7639 0.9564 -1.0000 | 0.0000 0.0000 1.0000 | 04402080 1.0000\n"
        "  -0.7248 0.8671 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.7283 0.8651 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6892 0.9544 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6858 0.9564 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6502 0.8651 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6858 0.9564 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6467 0.8671 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6502 0.8651 -1.0000 | 0.0000 0.0000 1.0000 | 05402080 1.0000\n"
        "  -0.6094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 08402080 1.0000\n"
        "  -0.4531 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 08402080 1.0000\n"
        "  -0.6094 0.3750 -1.0000 | 0.0000 0.0000 1.0000 | 08402080 1.0000\n"
        "  -0.0625 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 09402080 1.0000\n"
        "  -0.2188 0.3750 -1.0000 | 0.0000 0.0000 1.0000 | 09402080 1.0000\n"
        "  -0.0625 0.3750 -1.0000 | 0.0000 0.0000 1.0000 | 09402080 1.0000\n"
        "  0.1719 -0.3393 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.3281 -0.3393 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.3281 -0.5179 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.1719 -0.3393 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.3281 -0.5179 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.1719 -0.5179 -1.0000 | 0.0000 0.0000 1.0000 | 0A402080 1.0000\n"
        "  0.6797 -0.7857 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "  0.7188 -0.7857 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "  0.6797 -0.8750 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "  0.7188 -0.7857 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "  0.7188 -0.8750 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "  0.6797 -0.8750 -1.0000 | 0.0000 0.0000 1.0000 | 0B402080 1.0000\n"
        "vertices 48\n");
}

// Returns the GIF stream of test_convert_targets: a sprite into the panel at block 0x3000, the
// panel sampled on screen by UV and STQ, the frame sampled into the panel, and STQ passed through.
std::vector<std::uint8_t> convert_target_stream() {
    GifBuilder b;

    // Something drawn into the panel at block 0x3000 makes it a target.
    b.ad(
        {{gs::kFrame1, frame_reg(0x180, 4)},
         {gs::kXyoffset1, offset_reg(256, 256)},
         {gs::kScissor1, openrac::test::scissor(0, 255, 0, 255)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, false, false)},
         {gs::kRgbaq, rgbaq(0x80, 0, 0, 0x80)},
         {gs::kXyz2, (std::uint64_t{1920 + 8} * 16) | (std::uint64_t{1920 + 8} * 16 << 16)},
         {gs::kXyz2, (std::uint64_t{1920 + 72} * 16) | (std::uint64_t{1920 + 40} * 16 << 16)}}
    );
    // Back on screen, the panel sampled by UV, then by STQ.
    b.ad(
        {{gs::kFrame1, frame_reg(kDrawBuffer / 32, 8)},
         {gs::kXyoffset1, offset_reg(512, 448)},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
         {gs::kTex0_1, openrac::test::tex0(0x3000, 4, gs::kPsmct32, 8, 8, true)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(8, 8)},
         {gs::kXyz2, xyz2(10, 10, 0)},
         {gs::kUv, openrac::test::uv(72, 40)},
         {gs::kXyz2, xyz2(74, 42, 0)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, false)},
         {gs::kSt, 0x3E00'0000ull | (0x3E80'0000ull << 32)},
         {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80, 2.0f)},
         {gs::kXyz2, xyz2(100, 10, 0)},
         {gs::kSt, 0x3F00'0000ull | (0x3F00'0000ull << 32)},
         {gs::kXyz2, xyz2(164, 42, 0)}}
    );
    // Into the panel again, sampling the draw buffer (the frame): its s squeezed to the picture.
    b.ad(
        {{gs::kFrame1, frame_reg(0x180, 4)},
         {gs::kXyoffset1, offset_reg(256, 256)},
         {gs::kTex0_1, openrac::test::tex0(kDrawBuffer, 8, gs::kPsmct32, 9, 9, false)},
         {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
         {gs::kUv, openrac::test::uv(0, 0)},
         {gs::kXyz2, (std::uint64_t{1920} * 16) | (std::uint64_t{1920} * 16 << 16)},
         {gs::kUv, openrac::test::uv(512, 448)},
         {gs::kXyz2, (std::uint64_t{2176} * 16) | (std::uint64_t{2176} * 16 << 16)}}
    );
    // On screen with an offset of 0: positions as they are, untextured STQ passed through.
    b
        .ad({{gs::kFrame1, frame_reg(0, 8)},
             {gs::kXyoffset1, 0},
             {gs::kPrim, prim(gs::PrimKind::Triangle, true, false, false)},
             {gs::kSt, 0x3F80'0000ull | (0x4000'0000ull << 32)},
             {gs::kRgbaq, rgbaq(0x10, 0x20, 0x30, 0x40, 0.5f)},
             {gs::kXyz2, std::uint64_t{16} * 16 | (std::uint64_t{16} * 16 << 16)},
             {gs::kXyz2, std::uint64_t{48} * 16 | (std::uint64_t{16} * 16 << 16)},
             {gs::kXyz2, std::uint64_t{16} * 16 | (std::uint64_t{48} * 16 << 16)}},
            true);

    return b.bytes;
}

// convert(): a texel of an off-screen target (UV and STQ), a texel of the frame into an off-screen
// target on a picture narrower than the target, STQ passed through, and a buffer whose offset is
// outside 64 to 1024 pixels (not scaled).
void test_convert_targets() {
    TexturePool textures;
    GifInterpreter gif(textures);

    gif.set_picture(0.75f, false);
    CHECK(gif.gif(convert_target_stream()));
    pin("convert targets",
        dump(gif),
        "draw 0+6 | ztest=1 sx1=255 sy1=255 target=12288\n"
        "  -0.9688 0.9688 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.7188 0.9688 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9688 0.8438 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.7188 0.9688 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.7188 0.8438 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "  -0.9688 0.8438 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
        "draw 6+12 | textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1 source=12288\n"
        "  -0.9609 0.9554 -1.0000 | 0.0156 0.9844 1.0000 | 80000080 1.0000\n"
        "  -0.7109 0.9554 -1.0000 | 0.1406 0.9844 1.0000 | 80000080 1.0000\n"
        "  -0.9609 0.8125 -1.0000 | 0.0156 0.9219 1.0000 | 80000080 1.0000\n"
        "  -0.7109 0.9554 -1.0000 | 0.1406 0.9844 1.0000 | 80000080 1.0000\n"
        "  -0.7109 0.8125 -1.0000 | 0.1406 0.9219 1.0000 | 80000080 1.0000\n"
        "  -0.9609 0.8125 -1.0000 | 0.0156 0.9219 1.0000 | 80000080 1.0000\n"
        "  -0.6094 0.9554 -1.0000 | 0.0312 0.9375 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.9554 -1.0000 | 0.1250 0.9375 1.0000 | 80808080 1.0000\n"
        "  -0.6094 0.8125 -1.0000 | 0.0312 0.8750 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.9554 -1.0000 | 0.1250 0.9375 1.0000 | 80808080 1.0000\n"
        "  -0.3594 0.8125 -1.0000 | 0.1250 0.8750 1.0000 | 80808080 1.0000\n"
        "  -0.6094 0.8125 -1.0000 | 0.0312 0.8750 1.0000 | 80808080 1.0000\n"
        "draw 18+6 | textured=1 clamp_s=1 clamp_t=1 ztest=1 frame_source=1 target=12288\n"
        "  -1.0000 1.0000 -1.0000 | 0.1250 1.0000 1.0000 | 80808080 1.0000\n"
        "  0.0000 1.0000 -1.0000 | 0.8750 1.0000 1.0000 | 80808080 1.0000\n"
        "  -1.0000 0.0000 -1.0000 | 0.1250 0.0000 1.0000 | 80808080 1.0000\n"
        "  0.0000 1.0000 -1.0000 | 0.8750 1.0000 1.0000 | 80808080 1.0000\n"
        "  0.0000 0.0000 -1.0000 | 0.8750 0.0000 1.0000 | 80808080 1.0000\n"
        "  -1.0000 0.0000 -1.0000 | 0.1250 0.0000 1.0000 | 80808080 1.0000\n"
        "draw 24+3 | ztest=1\n"
        "  -0.9375 0.9286 -1.0000 | 1.0000 2.0000 0.5000 | 10203040 1.0000\n"
        "  -0.8125 0.9286 -1.0000 | 1.0000 2.0000 0.5000 | 10203040 1.0000\n"
        "  -0.9375 0.7857 -1.0000 | 1.0000 2.0000 0.5000 | 10203040 1.0000\n"
        "vertices 27\n");
}

// Returns the screen part of the draw state test's GIF stream: a sprite with FBMSK masking red
// and alpha in a 416-line buffer, and a repeating texture drawn inside one copy, then past it.
std::vector<std::uint8_t> masked_and_repeating_stream() {
    // FBMSK with red and alpha masked; a 416-line buffer cut at its last line.
    GifBuilder b;

    b.ad(
        {{gs::kFrame1, frame_reg(0, 8, 0xFF00'00FFu)},
         {gs::kXyoffset1, offset_reg(512, 416)},
         {gs::kScissor1, openrac::test::scissor(0, 511, 0, 415)}}
    );
    add_sprite(b, {10, 10, 40, 40}, rgbaq(0x80, 0x80, 0x80, 0x80));
    // A repeating texture drawn inside one copy, then past it.
    b.image(0x2000, 1, gs::kPsmct32, 4, 4, texels(4, 4));
    b
        .ad({{gs::kFrame1, frame_reg(0, 8)},
             {gs::kXyoffset1, offset_reg(512, 448)},
             {gs::kScissor1, openrac::test::scissor(0, 511, 0, 447)},
             {gs::kClamp1, clamp_reg(0, 0)},
             {gs::kTex0_1, openrac::test::tex0(0x2000, 1, gs::kPsmct32, 2, 2, true)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(100, 100, 0)},
             {gs::kUv, openrac::test::uv(4, 4)},
             {gs::kXyz2, xyz2(140, 140, 0)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(200, 100, 0)},
             {gs::kUv, openrac::test::uv(8, 4)},
             {gs::kXyz2, xyz2(240, 140, 0)}},
            true);

    return b.bytes;
}

// ensure_draw(): a recorded panel named by a FRAME block (its alias added, then pointed at another
// panel), FBMSK's channels, a 416-line buffer's scissor reaching the picture's last line, and a
// repeating texture clamped while its texels stay inside one copy.
void test_ensure_draw_states() {
    TexturePool textures;
    GifInterpreter gif(textures);
    FrameRecording r;
    FrameCommand begin;

    begin.op = FrameOp::TargetBegin;
    begin.index = kRecordedTargets + 1;
    begin.width = 256;
    begin.height = 128;
    r.commands.push_back(begin);
    FrameCommand second = begin;

    second.index = kRecordedTargets + 2;
    r.commands.push_back(second);
    FrameCommand end;

    end.op = FrameOp::TargetEnd;
    r.commands.push_back(end);
    const auto run = [&](std::uint32_t command) {
        const std::vector<FrameSplice> splices{{0, command}};
        gif.set_commands(&r, splices, 0);
        gif.finish_commands();
    };
    GifBuilder panel;

    panel.ad({{gs::kFrame1, frame_reg(0x180, 4)}});
    add_sprite(panel, {0, 0, 16, 16}, rgbaq(0x80, 0, 0, 0x80));
    run(0);
    CHECK(gif.gif(panel.bytes));
    run(1);
    // A new state: the second panel's draw.
    GifBuilder again;

    again.ad({{gs::kFrame1, frame_reg(0x180, 4)}});
    add_sprite(again, {0, 0, 16, 16}, rgbaq(0, 0x80, 0, 0x80));
    CHECK(gif.gif(again.bytes));
    run(2);
    std::string aliases = "aliases";

    // Each GS block and the panel it names.
    for (const auto& [block, id] : gif.panel_aliases()) {
        aliases += std::format(" {:X}={:X}", block, id);
    }

    CHECK(gif.gif(masked_and_repeating_stream()));
    pin("ensure draw",
        dump(gif, false) + aliases + "\n",
        "draw 0+6 | ztest=1 target=65537\n"
        "draw 6+6 | ztest=1 target=65538\n"
        "draw 12+6 | ztest=1 writes=6\n"
        "draw 18+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 ztest=1\n"
        "draw 24+6 | tex=2 textured=1 tcc=1 clamp_t=1 ztest=1\n"
        "vertices 30\n"
        "aliases 3000=10002\n");
}

// Uploads a 16 x 16 glyph to block 0x2000: an opaque block in the middle of a clear cell.
void upload_glyph(GifInterpreter& gif) {
    GifBuilder up;
    std::vector<std::uint8_t> glyph(std::size_t{16} * 16 * 4, 0);

    // A glyph: an opaque block in the middle of a clear cell.
    for (int y = 4; y < 12; ++y) {
        // Each texel of the row inside the block.
        for (int x = 4; x < 12; ++x) {
            const auto at = (static_cast<std::size_t>(y) * 16 + x) * 4;

            glyph[at] = glyph[at + 1] = glyph[at + 2] = 0xFF;
            glyph[at + 3] = 0x80;
        }
    }

    up.image(0x2000, 1, gs::kPsmct32, 16, 16, glyph);
    CHECK(gif.gif(up.bytes));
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
    q.clamp = clamp_reg(1, 1);

    return q;
}

// Native quads through their marker: a sprite, a glyph (drawn from its distance field), one with a
// colour per corner and its own CLAMP, and a flat shaded one.
void test_native_quads() {
    TexturePool textures;
    GifInterpreter gif(textures);

    upload_glyph(gif);
    const std::vector<UiQuad> quads = {
        native_quad(kUiSprite, 10, 10),
        native_quad(kUiGlyph, 60, 10),
        native_quad(kUiCorners | kUiClamp, 110, 10),
        native_quad(kUiFlat | kUiCorners | kUiShaded, 160, 10),
    };
    gif.set_ui_quads(quads);
    GifBuilder b;

    b
        .ad({{kNop, marker(GifInterpreter::kUiQuadMarker, 0)},
             {kNop, marker(GifInterpreter::kUiQuadMarker, 1)},
             {kNop, marker(GifInterpreter::kUiQuadMarker, 2)},
             {kNop, marker(GifInterpreter::kUiQuadMarker, 3)}},
            true);
    CHECK(gif.gif(b.bytes));
    pin("native quads",
        dump(gif),
        "draw 0+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 blend=1 ztest=1\n"
        "  -0.9609 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 10204080 1.0000\n"
        "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080 1.0000\n"
        "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080 1.0000\n"
        "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 10204080 1.0000\n"
        "  -0.8359 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 10204080 1.0000\n"
        "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 10204080 1.0000\n"
        "draw 6+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 ztest=\n"
        "~1 distance=1 field=3\n"
        "  -0.7656 0.9554 1.0000 | 0.0000 0.0312 1.0000 | 10204080 1.0000\n"
        "  -0.6406 0.9554 1.0000 | 1.0000 0.0312 1.0000 | 10204080 1.0000\n"
        "  -0.7656 0.8125 1.0000 | 0.0000 0.9688 1.0000 | 10204080 1.0000\n"
        "  -0.6406 0.9554 1.0000 | 1.0000 0.0312 1.0000 | 10204080 1.0000\n"
        "  -0.7656 0.8125 1.0000 | 0.0000 0.9688 1.0000 | 10204080 1.0000\n"
        "  -0.6406 0.8125 1.0000 | 1.0000 0.9688 1.0000 | 10204080 1.0000\n"
        "draw 12+6 | tex=2 textured=1 tcc=1 clamp_s=1 clamp_t=1 blend=1 ztest=1\n"
        "  -0.5703 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00002080 1.0000\n"
        "  -0.4453 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00002080 1.0000\n"
        "  -0.5703 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080 1.0000\n"
        "  -0.4453 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 000000A0 1.0000\n"
        "  -0.5703 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 000000A0 1.0000\n"
        "  -0.4453 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 000000A0 1.0000\n"
        "draw 18+6 | blend=1 ztest=1\n"
        "  -0.3750 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 20000080 1.0000\n"
        "  -0.2500 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00200080 1.0000\n"
        "  -0.3750 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080 1.0000\n"
        "  -0.2500 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00200080 1.0000\n"
        "  -0.3750 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00002080 1.0000\n"
        "  -0.2500 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 000000A0 1.0000\n"
        "vertices 24\n");
}

// Adds a whole-screen fill in black with `alpha` to `b`, blended when `abe`.
void add_fill(GifBuilder& b, bool abe, std::uint8_t alpha) {
    b.ad({{gs::kAlpha1, openrac::test::alpha_reg(0, 1, 0, 1)}});
    add_sprite(b, {-0.5, -0.5, 511.5, 447.5}, rgbaq(0, 0, 0, alpha), abe);
}

// Returns the plain GIF stream of test_emit_sprite_cases: a sprite past the last column, the
// three fills, and the draw buffer's copy onto the display buffer.
std::vector<std::uint8_t> plain_fill_stream() {
    GifBuilder b;

    add_sprite(b, {511.5, 100, 553.5, 200}, rgbaq(0x80, 0, 0, 0x80));
    add_fill(b, false, 0x80);
    add_fill(b, true, 0x80);
    add_fill(b, true, 0x40);
    b
        .ad({{gs::kFrame1, frame_reg(0, 8)},
             {gs::kTex0_1, openrac::test::tex0(kDrawBuffer, 8, gs::kPsmct32, 9, 9, false)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, false, true)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(0, 0, 0)},
             {gs::kUv, openrac::test::uv(512, 448)},
             {gs::kXyz2, xyz2(512, 448, 0)}},
            true);

    return b.bytes;
}

// emit_sprite(): a sprite past the last column (nothing), a whole-screen fill (the frame's clear,
// left out), the same fill blended at half strength, over the world, and over the last picture
// (drawn), a fill from -0.5 to 511.5 (to the edges), the draw buffer's copy onto the display
// buffer (left out), and a sprite past the picture on a wide target with the HUD at its sides.
void test_emit_sprite_cases() {
    TexturePool textures;
    GifInterpreter gif(textures);
    std::string out;

    CHECK(gif.gif(plain_fill_stream()));
    out += "plain\n" + dump(gif);
    // Over the world and over the last picture, the full-strength fills are drawn.
    gif.clear();
    gif.set_over_world(true);
    GifBuilder w;

    add_fill(w, true, 0x80);
    add_fill(w, false, 0x80);
    CHECK(gif.gif(w.bytes));
    out += "over world\n" + dump(gif, false);
    gif.clear();
    gif.set_over_world(false);
    gif.set_over_last_picture(true);
    CHECK(gif.gif(w.bytes));
    out += "over last picture\n" + dump(gif, false);
    gif.set_over_last_picture(false);
    // A wide target with the HUD at its sides: past the picture's edge is still drawn.
    gif.clear();
    gif.set_picture(0.75f, true);
    GifBuilder wide;

    add_sprite(wide, {512.5, 100, 540, 120}, rgbaq(0, 0x80, 0, 0x80));
    add_sprite(wide, {700, 100, 740, 120}, rgbaq(0, 0, 0x80, 0x80));
    CHECK(gif.gif(wide.bytes));
    out += "wide\n" + dump(gif);
    pin("emit sprite",
        out,
        "plain\n"
        "draw 0+6 | blend=1 ztest=1\n"
        "  -1.0020 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
        "  1.0000 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
        "  -1.0020 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
        "  1.0000 1.0022 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
        "  1.0000 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
        "  -1.0020 -1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 00000040 1.0000\n"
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
        "  1.0020 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  1.1094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  1.0020 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  1.1094 0.5536 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  1.1094 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
        "  1.0020 0.4643 -1.0000 | 0.0000 0.0000 1.0000 | 00800080 1.0000\n"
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
    const auto strip =
        [](GifBuilder& b, double top, double bottom, double left, double right, std::uint8_t red) {
            b.ad(
                {{gs::kPrim, prim(gs::PrimKind::TriangleStrip, false, false, true)},
                 {gs::kRgbaq, rgbaq(red, 4, 4, 0x60)},
                 {gs::kXyz2, xyz2(left, top, 0xFF'FFF0)},
                 {gs::kXyz2, xyz2(right, top, 0xFF'FFF0)},
                 {gs::kXyz2, xyz2(left, bottom, 0xFF'FFF0)},
                 {gs::kXyz2, xyz2(right, bottom, 0xFF'FFF0)}}
            );
        };
    std::string out;

    // A frame; one bar out of place; one colour off; a box too small for its bevels.
    for (int variant = 0; variant < 4; ++variant) {
        TexturePool textures;
        GifInterpreter gif(textures);
        GifBuilder b;
        const double top = 100;
        const double bottom = variant == 3 ? 106 : 140;
        const double left = 100;
        const double right = 300;

        strip(b, top, bottom, left, right, 4);
        strip(b, top + 1, bottom - 1, left - 2, left, 4);
        strip(b, top + 2, bottom - 2, left - 3, left - 2, 4);
        strip(b, top + 4, bottom - 4, left - 4, left - 3, 4);
        strip(b, top + 1, bottom - 1, right, right + 2, 4);
        strip(b, top + 2, bottom - 2, right + 2, right + 3, variant == 2 ? 5 : 4);
        strip(b, top + (variant == 1 ? 5 : 4), bottom - 4, right + 3, right + 4, 4);
        CHECK(gif.gif(b.bytes));
        out += std::format("variant {}\n", variant) + dump(gif, false) + positions(gif) + "\n";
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

// The HUD's sides between two kHudSideMarker markers: plain (each element out whole or kept in
// the middle), stretched (a bar across the screen with glyphs on it, and a line of glyphs inside
// the middle), and
// split at a line (two blocks out to the edges, a piece in the band going with its neighbour).
void test_hud_side() {
    std::string out;

    // Plain, stretched and split.
    for (int mode = 0; mode < 3; ++mode) {
        TexturePool textures;
        GifInterpreter gif(textures);
        GifBuilder b;
        std::uint64_t open = 32;

        // The marker's mode bits.
        if (mode == 1) {
            open |= GifInterpreter::kHudStretch;
        } else if (mode == 2) {
            open |= GifInterpreter::kHudSplit | (std::uint64_t{283} << 34);
        }

        add_sprite(b, {0, 300, 8, 308}, rgbaq(1, 1, 1, 0x80));  // before the marker: stays
        b.ad({{kNop, marker(GifInterpreter::kHudSideMarker, open)}});
        add_sprite(b, {10, 10, 60, 30}, rgbaq(0x80, 0, 0, 0x80));
        add_sprite(b, {230, 10, 280, 30}, rgbaq(0, 0x80, 0, 0x80));
        add_sprite(b, {450, 10, 500, 30}, rgbaq(0, 0, 0x80, 0x80));
        add_sprite(b, {20, 400, 490, 404}, rgbaq(0x80, 0x80, 0, 0x80));

        // Glyphs on the bar: a line of four on its left, one alone on its right.
        for (int i = 0; i < 4; ++i) {
            const double left = 60 + i * 12;

            add_sprite(b, {left, 398, left + 10, 406}, rgbaq(0x40, 0x40, 0x80, 0x80));
        }

        add_sprite(b, {470, 398, 480, 406}, rgbaq(0x40, 0x40, 0x80, 0x80));

        // A line of glyphs across the middle, 10 pixels wide and apart by 2.
        for (int i = 0; i < 4; ++i) {
            const double left = 230 + i * 12;

            add_sprite(b, {left, 200, left + 10, 212}, rgbaq(0, 0x80, 0x80, 0x80));
        }

        add_sprite(b, {278, 100, 288, 110}, rgbaq(0x80, 0, 0x80, 0x80));  // near the split line
        b.ad({{kNop, marker(GifInterpreter::kHudSideMarker, 0)}}, true);
        CHECK(gif.gif(b.bytes));
        out += std::format("mode {}\n", mode) + positions(gif) + "\n";
    }

    pin("hud side", out, kHudSide);
}

// What the "native items" pin expects.
constexpr std::string_view kNativeItemsAndPlaces =
    "draw 0+6 | blend=1 zwrite=0\n"
    "  -1.0020 1.0022 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  1.0000 1.0022 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -1.0020 -1.0000 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  1.0000 1.0022 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  1.0000 -1.0000 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -1.0020 -1.0000 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "draw 6+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 zwrite\n"
    "~=0\n"
    "  -0.9609 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 10000080 1.0000\n"
    "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00100080 1.0000\n"
    "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8359 0.9554 1.0000 | 1.0000 0.0000 1.0000 | 00100080 1.0000\n"
    "  -0.8359 0.8125 1.0000 | 1.0000 1.0000 1.0000 | 00000090 1.0000\n"
    "  -0.9609 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080 1.0000\n"
    "draw 12+6 | tex=2 textured=1 tcc=1 clamp_t=1 blend=1 zwrite=0\n"
    "  -0.8047 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.6797 0.9554 1.0000 | 2.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8047 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00001080 1.0000\n"
    "  -0.6797 0.9554 1.0000 | 2.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  -0.6797 0.8125 1.0000 | 2.0000 1.0000 1.0000 | 00000090 1.0000\n"
    "  -0.8047 0.8125 1.0000 | 0.0000 1.0000 1.0000 | 00000090 1.0000\n"
    "draw 18+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 zwrit\n"
    "~e=0 distance=1 field=3\n"
    "  -0.6484 0.9554 1.0000 | 0.0000 0.0625 1.0000 | 00001080 1.0000\n"
    "  -0.5859 0.9554 1.0000 | 1.0000 0.0625 1.0000 | 00001080 1.0000\n"
    "  -0.6484 0.8661 1.0000 | 0.0000 0.9375 1.0000 | 00001080 1.0000\n"
    "  -0.5859 0.9554 1.0000 | 1.0000 0.0625 1.0000 | 00000090 1.0000\n"
    "  -0.5859 0.8661 1.0000 | 1.0000 0.9375 1.0000 | 00000090 1.0000\n"
    "  -0.6484 0.8661 1.0000 | 0.0000 0.9375 1.0000 | 00000090 1.0000\n"
    "draw 24+6 | blend=1 zwrite=0 sx0=120 sx1=139 sy1=39\n"
    "  -0.5703 0.9554 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.4141 0.9554 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.5703 0.7768 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  -0.4141 0.9554 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  -0.4141 0.7768 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -0.5703 0.7768 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "draw 30+6 | blend=1 zwrite=0 sy1=511 target=65539\n"
    "  -0.9844 0.9844 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8594 0.9844 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.9844 0.8594 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8594 0.9844 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  -0.8594 0.8594 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -0.9844 0.8594 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "draw 36+18 | blend=1 zwrite=0\n"
    "  -1.0859 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8906 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -1.0859 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  -0.8906 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  -0.8906 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -1.0859 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -0.0625 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  0.0547 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  -0.0625 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  0.0547 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  0.0547 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  -0.0625 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  0.8828 -0.3393 1.0000 | 0.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  1.0781 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00001080 1.0000\n"
    "  0.8828 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00001080 1.0000\n"
    "  1.0781 -0.3393 1.0000 | 8.0000 0.0000 1.0000 | 00000090 1.0000\n"
    "  1.0781 -0.4286 1.0000 | 8.0000 8.0000 1.0000 | 00000090 1.0000\n"
    "  0.8828 -0.4286 1.0000 | 0.0000 8.0000 1.0000 | 00000090 1.0000\n"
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
    GifInterpreter gif(textures);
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

    gif.set_commands(&r, splices, 0);
    gif.finish_commands();
    pin("native items", dump(gif), kNativeItemsAndPlaces);
}

// What the "run command" pin expects.
constexpr std::string_view kRunCommandOps =
    "draw 0+6 | textured=1 combine=1 mag=1 min=1 clamp_s=1 clamp_t=1 zwrite=0 whole=1\n"
    "~ view_picture=11\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  0.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  0.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  0.0000 -1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "draw 6+6 | blend=1 zwrite=0\n"
    "  -1.0234 0.9107 1.0000 | 0.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -0.6328 0.9107 1.0000 | 1.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -1.0234 0.6875 1.0000 | 0.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "  -0.6328 0.9107 1.0000 | 1.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -0.6328 0.6875 1.0000 | 1.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "  -1.0234 0.6875 1.0000 | 0.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "draw 12+0 mobys=8589938688 clear_depth=1 |\n"
    "draw 12+6 | blend=1 ztest=1 zcompare=2 writes=9\n"
    "  -0.9609 0.9107 0.0000 | 0.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -0.5703 0.9107 0.0000 | 1.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -0.9609 0.6875 0.0000 | 0.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "  -0.5703 0.9107 0.0000 | 1.0000 0.0000 1.0000 | 30201040 1.0000\n"
    "  -0.5703 0.6875 0.0000 | 1.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "  -0.9609 0.6875 0.0000 | 0.0000 1.0000 1.0000 | 30201040 1.0000\n"
    "draw 18+6 | zwrite=0\n"
    "  -1.0000 1.0000 -1.0000 | 0.0000 0.0000 1.0000 | 80000080 1.0000\n"
    "  1.0000 1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80000080 1.0000\n"
    "  -1.0000 -1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80000080 1.0000\n"
    "  1.0000 1.0000 -1.0000 | 1.0000 0.0000 1.0000 | 80000080 1.0000\n"
    "  1.0000 -1.0000 -1.0000 | 1.0000 1.0000 1.0000 | 80000080 1.0000\n"
    "  -1.0000 -1.0000 -1.0000 | 0.0000 1.0000 1.0000 | 80000080 1.0000\n"
    "draw 24+6 | tex=2 textured=1 tcc=1 mag=1 min=1 clamp_s=1 clamp_t=1 blend=1 dk=0 \n"
    "~zwrite=0 sharp=1\n"
    "  -0.6094 0.5536 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.2188 0.5536 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6094 0.3304 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  -0.2188 0.5536 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.2188 0.3304 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6094 0.3304 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "draw 30+6 | textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0 sharp=1 whole=1 sn\n"
    "~apshot_picture=21\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 -1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "draw 36+0 snapshot=22 |\n"
    "draw 36+0 effect=1 threshold=64 blur=2 |\n"
    "draw 36+6 | zwrite=0 sx0=5 sx1=49 sy0=6 sy1=59 target=65540\n"
    "  -1.0000 1.0000 1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 1.0000 1.0000 | 1.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  1.0000 -1.0000 1.0000 | 1.0000 1.0000 1.0000 | 80808080 1.0000\n"
    "  -1.0000 -1.0000 1.0000 | 0.0000 1.0000 1.0000 | 80808080 1.0000\n"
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
// picture band, the last frame, mobys, a native quad past the list and the fills.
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
        frame_op(FrameOp::EffectQuad),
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
    GifInterpreter gif(textures);

    gif.set_view_pictures({11, 0, 0, 0});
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

    gif.set_screen_mobys(true);
    gif.set_commands(&r, splices, 0);
    gif.finish_commands();
    pin("run command", dump(gif), kRunCommandOps);
}

// What the "draw frame upload" pin expects.
constexpr std::string_view kDrawFrameUpload =
    "variant 0\n"
    "draw 0+24 | tex=2 textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0\n"
    "  -0.9609 0.9107 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.9107 -1.0000 | 0.6250 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.9107 -1.0000 | 0.6250 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.6250 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7321 -1.0000 | 0.0000 0.6250 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.5000 0.6250 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7321 -1.0000 | 0.0000 0.6250 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.6250 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.5000 0.6250 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.6250 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7321 -1.0000 | 0.6250 0.6250 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.5000 0.6250 1.0000 | 80808080 1.0000\n"
    "vertices 24\n"
    "variant 1\n"
    "draw 0+24 | textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0 snapshot=1\n"
    "  -0.9609 0.9107 -1.0000 | 0.0195 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.1445 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0195 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.1445 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0195 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.9107 -1.0000 | 0.1445 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.9107 -1.0000 | 0.1758 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.9107 -1.0000 | 0.1758 0.9554 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.1758 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7679 -1.0000 | 0.0195 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7321 -1.0000 | 0.0195 0.8661 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.1445 0.8661 1.0000 | 80808080 1.0000\n"
    "  -0.9609 0.7321 -1.0000 | 0.0195 0.8661 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7679 -1.0000 | 0.1445 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.1758 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.1445 0.8661 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7679 -1.0000 | 0.1758 0.8839 1.0000 | 80808080 1.0000\n"
    "  -0.6484 0.7321 -1.0000 | 0.1758 0.8661 1.0000 | 80808080 1.0000\n"
    "  -0.7109 0.7321 -1.0000 | 0.1445 0.8661 1.0000 | 80808080 1.0000\n"
    "vertices 24\n"
    "variant 2\n"
    "draw 0+12 | tex=2 textured=1 combine=1 clamp_s=1 clamp_t=1 zwrite=0\n"
    "  -0.9609 -0.9196 -1.0000 | 0.0000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -0.9196 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 -1.0625 -1.0000 | 0.0000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -0.9196 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -1.0625 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.9609 -1.0625 -1.0000 | 0.0000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -0.9196 -1.0000 | 0.5000 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 -0.9196 -1.0000 | 0.6250 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -1.0625 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 -0.9196 -1.0000 | 0.6250 0.0000 1.0000 | 80808080 1.0000\n"
    "  -0.6484 -1.0625 -1.0000 | 0.6250 0.5000 1.0000 | 80808080 1.0000\n"
    "  -0.7109 -1.0625 -1.0000 | 0.5000 0.5000 1.0000 | 80808080 1.0000\n"
    "vertices 12\n"
    "variant 3\n"
    "vertices 0\n";

// A 32-bit upload into the draw buffer is drawn into the frame, one quad per page run: from its
// own texture, from the snapshot when its bytes are what the port answered a read-back with, and
// near the draw buffer's last line; an upload not on a page start is not drawn. Pinned as found:
// near the last line, a run that starts past it is dropped but one that starts before it is drawn
// whole, past the picture's bottom (to line 462 of 448).
void test_draw_frame_upload() {
    std::string out;

    // Its own pixels, from the snapshot, past the last line, and off a page start.
    for (int variant = 0; variant < 4; ++variant) {
        TexturePool textures;
        GifInterpreter gif(textures);
        const std::vector<std::uint8_t> data = texels(80, 40);
        GifBuilder b;
        const std::uint32_t block = variant == 3 ? kDrawBuffer + 16 : kDrawBuffer;

        b.ad(
            {{gs::kBitbltbuf, blit_reg(0, 0, block, 8, gs::kPsmct32)},
             {gs::kTrxpos, trxpos_reg(0, 0, 10, variant == 2 ? 430 : 20)},
             {gs::kTrxreg, std::uint64_t{80} | (std::uint64_t{40} << 32)},
             {gs::kTrxdir, 0}}
        );
        b.tag(static_cast<std::uint32_t>(data.size() / 16), true, gs::GifTag::kImage, 0, 0);
        b.bytes.insert(b.bytes.end(), data.begin(), data.end());

        // The snapshot answered a read-back with exactly these bytes.
        if (variant == 1) {
            g_frame_snapshot.texture = 5;
            g_frame_snapshot.answered = {hash_bytes(data.data(), data.size())};
        }

        CHECK(gif.gif(b.bytes));
        g_frame_snapshot.texture = 0;
        g_frame_snapshot.answered.clear();
        out += std::format("variant {}\n", variant) + dump(gif);
    }

    pin("draw frame upload", out, kDrawFrameUpload);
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
constexpr std::string_view kTranslateBlendTable = "0000 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "0001 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "0002 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "0010 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "0011 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "0012 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "0020 40: 1 0 8006 0.5000 0 0.0000 1\n"
                                                  "0020 C0: 1 0 8006 1.0000 0 0.0000 1\n"
                                                  "0021 40: 0 1 8006 0.5000 0 0.0000 1\n"
                                                  "0021 C0: 0 1 8006 1.0000 0 0.0000 1\n"
                                                  "0022 40: 0 0 8006 0.5000 0 0.0000 1\n"
                                                  "0022 C0: 0 0 8006 1.0000 0 0.0000 1\n"
                                                  "0100 40: 1 302 800A 0.0000 0 0.0000 0\n"
                                                  "0101 40: 1 303 8006 0.0000 5 0.0000 1\n"
                                                  "0102 40: 302 302 800A 0.0000 0 0.0000 1\n"
                                                  "0110 40: 1 304 800A 0.0000 0 0.0000 0\n"
                                                  "0111 40: 304 305 8006 0.0000 0 0.0000 1\n"
                                                  "0112 40: 304 304 800A 0.0000 0 0.0000 1\n"
                                                  "0120 40: 1 8003 800A 0.5000 0 0.0000 0\n"
                                                  "0120 C0: 1 8003 800A 1.0000 0 0.0000 0\n"
                                                  "0121 40: 8003 8004 8006 0.5000 0 0.0000 1\n"
                                                  "0121 C0: 8003 8004 8006 1.0000 0 0.0000 0\n"
                                                  "0122 40: 8003 8003 800A 0.5000 0 0.0000 1\n"
                                                  "0122 C0: 8003 8003 800A 1.0000 0 0.0000 0\n"
                                                  "0200 40: 1 0 8006 0.0000 0 0.0000 0\n"
                                                  "0201 40: 1 1 8006 0.0000 1 0.0000 1\n"
                                                  "0202 40: 1 0 8006 0.0000 1 0.0000 1\n"
                                                  "0210 40: 1 0 8006 0.0000 0 0.0000 0\n"
                                                  "0211 40: 304 1 8006 0.0000 0 0.0000 1\n"
                                                  "0212 40: 304 0 8006 0.0000 0 0.0000 1\n"
                                                  "0220 40: 1 0 8006 0.5000 0 0.0000 0\n"
                                                  "0220 C0: 1 0 8006 1.0000 0 0.0000 0\n"
                                                  "0221 40: 8003 1 8006 0.5000 0 0.0000 1\n"
                                                  "0221 C0: 1 1 8006 1.0000 2 1.5000 1\n"
                                                  "0222 40: 8003 0 8006 0.5000 0 0.0000 1\n"
                                                  "0222 C0: 1 0 8006 1.0000 2 1.5000 1\n"
                                                  "1000 40: 303 302 8006 0.0000 0 0.0000 1\n"
                                                  "1001 40: 302 1 800B 0.0000 0 0.0000 0\n"
                                                  "1002 40: 302 302 800B 0.0000 0 0.0000 1\n"
                                                  "1010 40: 305 304 8006 0.0000 0 0.0000 1\n"
                                                  "1011 40: 304 1 800B 0.0000 0 0.0000 0\n"
                                                  "1012 40: 304 304 800B 0.0000 0 0.0000 1\n"
                                                  "1020 40: 8004 8003 8006 0.5000 0 0.0000 1\n"
                                                  "1020 C0: 8004 8003 8006 1.0000 0 0.0000 0\n"
                                                  "1021 40: 8003 1 800B 0.5000 0 0.0000 0\n"
                                                  "1021 C0: 8003 1 800B 1.0000 0 0.0000 0\n"
                                                  "1022 40: 8003 8003 800B 0.5000 0 0.0000 1\n"
                                                  "1022 C0: 8003 8003 800B 1.0000 0 0.0000 0\n"
                                                  "1100 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "1101 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "1102 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "1110 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "1111 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "1112 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "1120 40: 1 0 8006 0.5000 0 0.0000 1\n"
                                                  "1120 C0: 1 0 8006 1.0000 0 0.0000 1\n"
                                                  "1121 40: 0 1 8006 0.5000 0 0.0000 1\n"
                                                  "1121 C0: 0 1 8006 1.0000 0 0.0000 1\n"
                                                  "1122 40: 0 0 8006 0.5000 0 0.0000 1\n"
                                                  "1122 C0: 0 0 8006 1.0000 0 0.0000 1\n"
                                                  "1200 40: 1 302 8006 0.0000 0 0.0000 1\n"
                                                  "1201 40: 306 1 8006 0.0000 3 0.0000 1\n"
                                                  "1202 40: 0 302 8006 0.0000 0 0.0000 1\n"
                                                  "1210 40: 1 304 8006 0.0000 0 0.0000 1\n"
                                                  "1211 40: 0 1 8006 0.0000 0 0.0000 0\n"
                                                  "1212 40: 0 304 8006 0.0000 0 0.0000 1\n"
                                                  "1220 40: 1 8003 8006 0.5000 0 0.0000 1\n"
                                                  "1220 C0: 1 8003 8006 1.0000 0 0.0000 0\n"
                                                  "1221 40: 306 1 8006 0.0000 4 0.5000 1\n"
                                                  "1221 C0: 306 1 8006 0.0000 4 1.5000 0\n"
                                                  "1222 40: 0 8003 8006 0.5000 0 0.0000 1\n"
                                                  "1222 C0: 0 8003 8006 1.0000 0 0.0000 0\n"
                                                  "2000 40: 303 0 8006 0.0000 0 0.0000 1\n"
                                                  "2001 40: 1 1 800B 0.0000 1 0.0000 1\n"
                                                  "2002 40: 1 0 800B 0.0000 1 0.0000 1\n"
                                                  "2010 40: 305 0 8006 0.0000 0 0.0000 1\n"
                                                  "2011 40: 304 1 800B 0.0000 0 0.0000 1\n"
                                                  "2012 40: 304 0 800B 0.0000 0 0.0000 1\n"
                                                  "2020 40: 8004 0 8006 0.5000 0 0.0000 1\n"
                                                  "2020 C0: 8004 0 8006 1.0000 0 0.0000 0\n"
                                                  "2021 40: 8003 1 800B 0.5000 0 0.0000 1\n"
                                                  "2021 C0: 1 1 800B 1.0000 2 1.5000 1\n"
                                                  "2022 40: 8003 0 800B 0.5000 0 0.0000 1\n"
                                                  "2022 C0: 1 0 800B 1.0000 2 1.5000 1\n"
                                                  "2100 40: 1 302 800A 0.0000 0 0.0000 1\n"
                                                  "2101 40: 0 303 8006 0.0000 0 0.0000 1\n"
                                                  "2102 40: 0 302 800A 0.0000 0 0.0000 1\n"
                                                  "2110 40: 1 304 800A 0.0000 0 0.0000 1\n"
                                                  "2111 40: 0 305 8006 0.0000 0 0.0000 1\n"
                                                  "2112 40: 0 304 800A 0.0000 0 0.0000 1\n"
                                                  "2120 40: 1 8003 800A 0.5000 0 0.0000 1\n"
                                                  "2120 C0: 1 8003 800A 1.0000 0 0.0000 0\n"
                                                  "2121 40: 0 8004 8006 0.5000 0 0.0000 1\n"
                                                  "2121 C0: 0 8004 8006 1.0000 0 0.0000 0\n"
                                                  "2122 40: 0 8003 800A 0.5000 0 0.0000 1\n"
                                                  "2122 C0: 0 8003 800A 1.0000 0 0.0000 0\n"
                                                  "2200 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "2201 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "2202 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "2210 40: 1 0 8006 0.0000 0 0.0000 1\n"
                                                  "2211 40: 0 1 8006 0.0000 0 0.0000 1\n"
                                                  "2212 40: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "2220 40: 1 0 8006 0.5000 0 0.0000 1\n"
                                                  "2220 C0: 1 0 8006 1.0000 0 0.0000 1\n"
                                                  "2221 40: 0 1 8006 0.5000 0 0.0000 1\n"
                                                  "2221 C0: 0 1 8006 1.0000 0 0.0000 1\n"
                                                  "2222 40: 0 0 8006 0.5000 0 0.0000 1\n"
                                                  "2222 C0: 0 0 8006 1.0000 0 0.0000 1\n"
                                                  "native: 0 0 8006 0.0000 0 0.0000 1\n"
                                                  "native: 8003 8004 8006 1.0000 0 0.0000 0\n";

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
            const GlBlend g = translate_blend(alpha);

            out += std::format(
                "{}{}{}{} {:02X}: {:X} {:X} {:X} {} {} {} {}\n",
                a,
                bb,
                c,
                d,
                fix,
                g.src,
                g.dst,
                g.equation,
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
        const GlBlend g = translate_blend(blend);

        out += std::format(
            "native: {:X} {:X} {:X} {} {} {} {}\n",
            g.src,
            g.dst,
            g.equation,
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

// Collects the log's recent lines that contain one of `keys`, from where the key starts.
std::string log_lines(std::initializer_list<std::string_view> keys) {
    struct Found {
        std::initializer_list<std::string_view> keys;
        std::string text;
    } found{keys, {}};

    openrac::log::recent_lines(
        [](const char* text, std::size_t length, void* context) {
            auto& f = *static_cast<Found*>(context);
            const std::string_view line(text, length);

            // The first key the line holds, from where it starts.
            for (const std::string_view key : f.keys) {
                const std::size_t at = line.find(key);

                // A line with the key is kept from it on.
                if (at != std::string_view::npos) {
                    f.text += std::string(line.substr(at)) + "\n";
                    break;
                }
            }
        },
        &found
    );

    return found.text;
}

// OPENRAC_DUMP_DRAWS's log (g_dump_draws): the registers that place draws, a primitive, a sprite,
// an upload and a frame upload, and a recorded fill with its own depth.
void test_dump_logs() {
    TexturePool textures;
    GifInterpreter gif(textures);

    g_dump_draws = true;
    GifBuilder b;

    b.ad(
        {{gs::kFrame1, frame_reg(0, 8)},
         {gs::kTex0_1, openrac::test::tex0(0x2000, 1, gs::kPsmct32, 2, 2, true, 0x2400)},
         {gs::kPrim, prim(gs::PrimKind::Triangle, false, false, false)},
         {gs::kRgbaq, rgbaq(1, 2, 3, 4)},
         {gs::kXyz2, xyz2(1, 2, 0)},
         {gs::kXyz2, xyz2(30, 2, 0)},
         {gs::kXyz2, xyz2(1, 30, 0)}}
    );
    add_sprite(b, {40, 40, 60, 60}, rgbaq(5, 6, 7, 8));
    b.image(kDrawBuffer, 8, gs::kPsmct32, 2, 2, texels(2, 2));
    CHECK(gif.gif(b.bytes));
    FrameRecording r;
    FrameCommand fill;

    fill.op = FrameOp::Fill;
    fill.depth_bits = 16;
    fill.depth_value = 0x1234;
    fill.depth_write = true;
    r.commands.push_back(fill);
    const std::vector<FrameSplice> splices{{0, 0}};

    gif.set_commands(&r, splices, 0);
    gif.finish_commands();
    g_dump_draws = false;
    pin("dump logs",
        log_lines(
            {"reg 0x", "  tex0", "prim ", "sprite (", "upload to", "frame upload", "recorded fill"}
        ),
        "reg 0x4c = 0x0000000000080000 (bitbltbuf sbp 0x0 dbp 0x0 dbw 0 trxpos 0,0->0,0 t\n"
        "~rxreg 0x0)\n"
        "reg 0x06 = 0x0004800488006000 (bitbltbuf sbp 0x0 dbp 0x0 dbw 0 trxpos 0,0->0,0 t\n"
        "~rxreg 0x0)\n"
        "  tex0 tbp 0x2000 psm 0x0 cbp 0x2400 csa 0 cld 0\n"
        "prim 3 (1793,1826) uv (0,0) stq (0,0,1) fst false rgba 01020304 tme false psm 0x\n"
        "~0 cbp 0x2400 tbw 1 tbp 0x2000 tw 4 th 4 abe false alpha 0101 fix 0x0 fbp 0x0 fb\n"
        "~msk 0x0 test a00/00/f0 d00 z11\n"
        "prim 3 (1822,1826) uv (0,0) stq (0,0,1) fst false rgba 01020304 tme false psm 0x\n"
        "~0 cbp 0x2400 tbw 1 tbp 0x2000 tw 4 th 4 abe false alpha 0101 fix 0x0 fbp 0x0 fb\n"
        "~msk 0x0 test a00/00/f0 d00 z11\n"
        "prim 3 (1793,1854) uv (0,0) stq (0,0,1) fst false rgba 01020304 tme false psm 0x\n"
        "~0 cbp 0x2400 tbw 1 tbp 0x2000 tw 4 th 4 abe false alpha 0101 fix 0x0 fbp 0x0 fb\n"
        "~msk 0x0 test a00/00/f0 d00 z11\n"
        "sprite (1832,1864)-(1852,1884) uv (0,0)-(0,0) rgba 05060708 tme false psm 0x0 cb\n"
        "~p 0x2400 tbw 1 tbp 0x2000 mag false min 0 abe false alpha 0101 fix 0x0 scissor \n"
        "~0-511x0-447 fbp 0x0 fbmsk 0x0 test a00/00/f0 d00 z11\n"
        "reg 0x53 = 0x0000000000000000 (bitbltbuf sbp 0x0 dbp 0x1000 dbw 8 trxpos 0,0->0,\n"
        "~0 trxreg 2x2)\n"
        "upload to block 0x1000 width 8 psm 0x0 at 0,0 size 2x2\n"
        "upload to block 0x1000: frame pixel 0,0, its own pixels (snapshot of 0 blocks)\n"
        "recorded fill (0,0)-(0,0) whole true rgba 80808080 depth 0x1234/16 bits test 0 w\n"
        "~rite true channels 0xf\n");
}

// With OPENRAC_UI_RESIDUAL and OPENRAC_SHOW_MISSING set: each residual kind and place logged once
// (a native quad's not at all), and a missing texture drawn rather than writing nothing.
void test_residual_and_missing() {
    TexturePool textures;
    GifInterpreter gif(textures);
    UiQuad native;

    native.x[1] = native.x[3] = 16;
    native.y[2] = native.y[3] = 16;
    native.flags = kUiFlat;
    const std::vector<UiQuad> quads{native};

    gif.set_ui_quads(quads);
    GifBuilder b;

    add_sprite(b, {10, 10, 20, 20}, rgbaq(1, 2, 3, 4));
    add_sprite(b, {10, 10, 20, 20}, rgbaq(1, 2, 3, 4));
    add_sprite(b, {30, 10, 40, 20}, rgbaq(1, 2, 3, 4));
    b
        .ad({{kNop, marker(GifInterpreter::kUiQuadMarker, 0)},
             {gs::kTex0_1, openrac::test::tex0(0x3800, 1, gs::kPsmct32, 2, 2, true)},
             {gs::kAlpha1, openrac::test::alpha_reg(0, 1, 2, 1, 0x30)},
             {gs::kPrim, prim(gs::PrimKind::Sprite, false, true, true, true)},
             {gs::kRgbaq, rgbaq(0x80, 0x80, 0x80, 0x80)},
             {gs::kUv, openrac::test::uv(0, 0)},
             {gs::kXyz2, xyz2(100, 100, 0)},
             {gs::kUv, openrac::test::uv(4, 4)},
             {gs::kXyz2, xyz2(120, 120, 0)}},
            true);
    CHECK(gif.gif(b.bytes));
    pin("residual and missing",
        dump(gif, false) + log_lines({"ui residual"}),
        "draw 0+18 | ztest=1\n"
        "draw 18+6 | tex=1 textured=1 tcc=1 clamp_s=1 clamp_t=1 blend=1 weight=2 constant\n"
        "~=48 ztest=1\n"
        "vertices 24\n"
        "ui residual: prim 6 textured 0 tbp 0x0 psm 0x0\n"
        "ui residual at: draw #1 prim 6 tbp 0x0 xy (1802.0,1834.0) rgba 01020304 tex 0x0 \n"
        "~psm 0x0 tbw 0 abe false alpha 0101 fix 0x0\n"
        "ui residual at: draw #2 prim 6 tbp 0x0 xy (1812.0,1844.0) rgba 01020304 tex 0x0 \n"
        "~psm 0x0 tbw 0 abe false alpha 0101 fix 0x0\n"
        "ui residual at: draw #5 prim 6 tbp 0x0 xy (1822.0,1834.0) rgba 01020304 tex 0x0 \n"
        "~psm 0x0 tbw 0 abe false alpha 0101 fix 0x0\n"
        "ui residual at: draw #6 prim 6 tbp 0x0 xy (1832.0,1844.0) rgba 01020304 tex 0x0 \n"
        "~psm 0x0 tbw 0 abe false alpha 0101 fix 0x0\n"
        "ui residual: prim 6 textured 1 tbp 0x3800 psm 0x0\n"
        "ui residual at: draw #7 prim 6 tbp 0x3800 xy (1892.0,1924.0) rgba 80808080 tex 4\n"
        "~x4 psm 0x0 tbw 1 abe true alpha 0121 fix 0x30\n"
        "ui residual at: draw #8 prim 6 tbp 0x3800 xy (1912.0,1944.0) rgba 80808080 tex 4\n"
        "~x4 psm 0x0 tbw 1 abe true alpha 0121 fix 0x30\n");
}

}  // namespace

int main(int argc, char** argv) {
    // With "env", only the paths the environment opens are pinned.
    if (argc > 1 && std::string_view(argv[1]) == "env") {
        test_residual_and_missing();
        return openrac::test::result();
    }

    test_gif_packed_descriptors();
    test_gif_reglist_and_errors();
    test_gif_carried_parts();
    test_vif_codes();
    test_vif_failures();
    test_register_context_two();
    test_register_prmode_and_tex2();
    test_register_markers();
    test_register_transfers();
    test_kick_kinds();
    test_convert_targets();
    test_ensure_draw_states();
    test_native_quads();
    test_emit_sprite_cases();
    test_round_ui_frame();
    test_hud_side();
    test_native_items_and_places();
    test_run_command_ops();
    test_draw_frame_upload();
    test_frame_pixel();
    test_translate_blend_table();
    test_dump_logs();

    return openrac::test::result();
}
