// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Texture packs' KTX2 and SVG pictures (polaris/assets/textures/pack_pictures.h). The KTX2 files in
// tests/data/pack_pictures were made for this test from quadrants.png (by make.py there):
// an 8x8 picture, red, green, blue and see-through white quarters.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/pack_pictures.h"

using namespace openrac;
using namespace openrac::renderer;
namespace fs = std::filesystem;

namespace {

// The folder of the test's pictures, which CMake names.
const fs::path kData = PACK_PICTURES_DATA;

// An SVG whose left half is red and whose right half is see-through.
constexpr const char* kHalf =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><rect width="5" height="10" fill="#ff0000"/></svg>)";

// Returns the bytes of `file`; none when it cannot be read.
std::vector<std::uint8_t> read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A texel's red, green, blue and alpha, each 0 to 255.
using Rgba = std::array<int, 4>;

// Returns the texel of `image` at `x`, `y`.
Rgba at(const Rgba8Image& image, int x, int y) {
    const auto i = (static_cast<std::size_t>(y) * image.width + x) * 4;

    return {image.pixels[i], image.pixels[i + 1], image.pixels[i + 2], image.pixels[i + 3]};
}

// Whether every channel of `a` is within `tolerance` of `b`'s.
bool near(const Rgba& a, const Rgba& b, int tolerance) {
    // The four channels, red to alpha.
    for (int c = 0; c < 4; ++c) {
        // One channel too far is enough.
        if (std::abs(a[c] - b[c]) > tolerance) {
            return false;
        }
    }

    return true;
}

// The four quarters of an 8x8 picture, checked at a texel inside each.
bool quadrants(const Rgba8Image& image, int tolerance) {
    return image.width == 8 && image.height == 8
           && near(at(image, 1, 1), {255, 0, 0, 255}, tolerance)
           && near(at(image, 6, 1), {0, 255, 0, 255}, tolerance)
           && near(at(image, 1, 6), {0, 0, 255, 255}, tolerance) && at(image, 6, 6)[3] <= tolerance;
}

// Writes the low `bytes` bytes of `value` into `out` at `at`, least significant first.
void put32(std::vector<std::uint8_t>& out, std::size_t at, std::uint64_t value, int bytes = 4) {
    // One byte at a time, lowest first.
    for (int i = 0; i < bytes; ++i) {
        out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * i));
    }
}

// A KTX2 file of one level: `format` (a Vulkan format), width x height, `data` as its level.
std::vector<std::uint8_t> ktx2(
    std::uint32_t format,
    std::uint32_t width,
    std::uint32_t height,
    const std::vector<std::uint8_t>& data,
    std::uint32_t faces = 1
) {
    // The 80-byte header and one 24-byte level entry (documented: the KTX2 specification).
    std::vector<std::uint8_t> out(104, 0);

    const std::array<std::uint8_t, 12> id{
        0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'
    };
    std::copy(id.begin(), id.end(), out.begin());
    // The fields: format, type size, width, height, faces, levels, the level's offset and sizes.
    put32(out, 12, format);
    put32(out, 16, 1);
    put32(out, 20, width);
    put32(out, 24, height);
    put32(out, 36, faces);
    put32(out, 40, 1);
    put32(out, 80, out.size(), 8);
    put32(out, 88, data.size(), 8);
    put32(out, 96, data.size(), 8);
    out.insert(out.end(), data.begin(), data.end());

    return out;
}

// Checks that Basis and plain KTX2 files decode to the test picture, with no blocks unless asked
// for.
void test_ktx2_pictures_decode() {
    std::string why;

    // Basis Universal, both kinds: UASTC is close to the source, ETC1S rougher.
    const auto uastc =
        pack_pictures::decode_ktx2(read(kData / "quadrants-uastc.ktx2"), BlockFormat::None, why);
    CHECK(uastc && quadrants(uastc->image, 8));
    const auto zstd = pack_pictures::decode_ktx2(
        read(kData / "quadrants-uastc-zstd.ktx2"), BlockFormat::None, why
    );
    CHECK(zstd && quadrants(zstd->image, 8));
    const auto etc1s =
        pack_pictures::decode_ktx2(read(kData / "quadrants-etc1s.ktx2"), BlockFormat::None, why);
    CHECK(etc1s && quadrants(etc1s->image, 40));
    // Plain RGBA8, Zstandard-compressed by a tool and stored as it is.
    const auto packed = pack_pictures::decode_ktx2(
        read(kData / "quadrants-rgba8-zstd.ktx2"), BlockFormat::None, why
    );
    CHECK(packed && quadrants(packed->image, 0));
    const std::vector<std::uint8_t> texels{1, 2, 3, 4, 5, 6, 7, 8};
    const auto plain = pack_pictures::decode_ktx2(ktx2(37, 2, 1, texels), BlockFormat::None, why);

    CHECK(plain && plain->image.width == 2 && plain->image.pixels == texels);
    // No blocks unless asked for.
    CHECK(uastc && !uastc->blocks && etc1s && !etc1s->blocks);
}

// Checks the blocks in `format` of both Basis kinds, a mip chain, and plain texels.
void check_blocks_in(BlockFormat format) {
    std::string why;
    const std::vector<std::uint8_t> texels{1, 2, 3, 4, 5, 6, 7, 8};

    // Both Basis kinds give the same one level of four blocks.
    for (const char* name : {"quadrants-uastc.ktx2", "quadrants-etc1s.ktx2"}) {
        const auto picture = pack_pictures::decode_ktx2(read(kData / name), format, why);

        CHECK(
            picture && quadrants(picture->image, 40) && picture->blocks
            && picture->blocks->format == format && picture->blocks->width == 8
            && picture->blocks->levels.size() == 1 && picture->blocks->bytes() == 64
        );
    }

    // A chain made by basisu -mipmap: 8x8, 4x4, 2x2 and 1x1, a block each below 8x8.
    const auto mips =
        pack_pictures::decode_ktx2(read(kData / "quadrants-uastc-mips.ktx2"), format, why);
    CHECK(
        mips && quadrants(mips->image, 8) && mips->blocks && mips->blocks->levels.size() == 4
        && mips->blocks->bytes() == 64 + 3 * 16
    );
    // Plain texels are never blocks, nor a picture whose sides are not whole blocks.
    const auto texels_only = pack_pictures::decode_ktx2(ktx2(37, 2, 1, texels), format, why);

    CHECK(texels_only && !texels_only->blocks);
}

// Checks that blocks for the GPU come beside the picture, one set a level, and never for plain
// texels.
void test_ktx2_blocks_for_the_gpu() {
    // Blocks for the GPU: each level of the file, 16 bytes a 4x4 block, beside the RGBA8 picture.
    for (const BlockFormat format : {BlockFormat::Bc7, BlockFormat::Astc4x4}) {
        check_blocks_in(format);
    }
}

// Checks that formats only some GPUs read, a cube map, a short or damaged file, a size past the
// caps and a file that is not KTX2 are refused.
void test_bad_ktx2_files_are_refused() {
    std::string why;
    const std::vector<std::uint8_t> texels{1, 2, 3, 4, 5, 6, 7, 8};

    // Refused: formats only some GPUs read, a cube map, a short file, a size past the caps, a file
    // that is not KTX2.
    why.clear();
    CHECK(!pack_pictures::decode_ktx2(
        ktx2(145, 4, 4, std::vector<std::uint8_t>(16)), BlockFormat::None, why
    ));
    CHECK(why.find("some GPUs only") != std::string::npos);
    CHECK(!pack_pictures::decode_ktx2(ktx2(37, 2, 1, texels, 6), BlockFormat::None, why));
    CHECK(!pack_pictures::decode_ktx2(ktx2(37, 4, 4, texels), BlockFormat::None, why));
    CHECK(!pack_pictures::decode_ktx2(ktx2(37, 9000, 1, texels), BlockFormat::None, why));
    CHECK(!pack_pictures::decode_ktx2(ktx2(37, 4096, 4097, texels), BlockFormat::None, why));
    CHECK(!pack_pictures::decode_ktx2(read(kData / "quadrants.png"), BlockFormat::None, why));
    auto damaged = read(kData / "quadrants-uastc-zstd.ktx2");

    damaged.resize(damaged.size() - 8);
    CHECK(!pack_pictures::decode_ktx2(damaged, BlockFormat::None, why));
}

// Checks an SVG's size, its stretch and top alpha, a group's opacity and a blur.
void test_svg_size_alpha_groups_and_blurs() {
    // Eight times the texture, less for a big one, the longest side at most 4096, never below the
    // texture.
    CHECK((pack_pictures::svg_size(32, 16) == std::pair{256, 128}));
    CHECK((pack_pictures::svg_size(128, 128) == std::pair{1024, 1024}));
    CHECK((pack_pictures::svg_size(512, 256) == std::pair{3072, 1536}));
    CHECK((pack_pictures::svg_size(512, 64) == std::pair{3072, 384}));
    CHECK((pack_pictures::svg_size(1024, 1024) == std::pair{4096, 4096}));
    CHECK((pack_pictures::svg_size(2048, 512) == std::pair{4096, 1024}));
    CHECK((pack_pictures::svg_size(8192, 8) == std::pair{8192, 8}));

    // Stretched to the size asked: the left half red, the right half see-through. Full opacity is
    // the game's opaque alpha, 128.
    std::string why;
    const auto image = pack_pictures::rasterize_svg(kHalf, 40, 20, why);

    CHECK(image && image->width == 40 && image->height == 20);
    CHECK(image && near(at(*image, 5, 10), {255, 0, 0, 128}, 0) && at(*image, 30, 10)[3] == 0);
    // A clear texel takes the colour of the nearest drawn one: filtered, the edge fades to red,
    // not to black.
    CHECK(image && near(at(*image, 30, 10), {255, 0, 0, 0}, 0));

    // The <svg> tag may ask for another top alpha, up to 255.
    CHECK(pack_pictures::svg_max_alpha(kHalf) == 128);
    CHECK(pack_pictures::svg_max_alpha(R"(<svg data-max-alpha="255">)") == 255);
    CHECK(pack_pictures::svg_max_alpha(R"(<svg data-max-alpha='64'>)") == 64);
    CHECK(pack_pictures::svg_max_alpha(R"(<svg data-max-alpha="999">)") == 255);
    CHECK(pack_pictures::svg_max_alpha(R"(<svg><g data-max-alpha="255"/>)") == 128);
    const auto full = pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg" data-max-alpha="255" viewBox="0 0 10 10"><rect width="10" height="10" fill="#ff0000"/></svg>)",
        8,
        8,
        why
    );
    CHECK(full && near(at(*full, 4, 4), {255, 0, 0, 255}, 0));

    // A group's opacity multiplies its children's own, as Inkscape's layers do.
    const auto faded = pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><g style="opacity:0.2"><rect style="opacity:1" width="10" height="10" fill="#ff0000"/></g></svg>)",
        8,
        8,
        why
    );
    CHECK(faded && near(at(*faded, 4, 4), {255, 0, 0, 26}, 2));

    // A blur spreads a square's edge: half way between inside and outside it is half see-through.
    const auto blurred = pack_pictures::rasterize_svg(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" data-max-alpha="255" viewBox="0 0 40 40"><defs><filter id="b" x="-1" y="-1" width="3" height="3"><feGaussianBlur stdDeviation="3"/></filter></defs><rect x="10" y="10" width="20" height="20" fill="#000" filter="url(#b)"/></svg>)svg",
        40,
        40,
        why
    );
    CHECK(blurred && at(*blurred, 20, 20)[3] > 240);
    CHECK(blurred && at(*blurred, 10, 20)[3] > 64 && at(*blurred, 10, 20)[3] < 192);
    CHECK(blurred && at(*blurred, 6, 20)[3] > 0);
}

// Checks that a picture embedded in an SVG is drawn and a hidden one is not.
void test_svg_embedded_pictures() {
    std::string why;

    // A picture embedded in the file is drawn, one hidden (display:none) is not.
    const std::string blue_png =
        "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEElEQVR4nGNgYPj/"
        "H4KhDAA/0gf5tBJPzQAAAABJRU5ErkJggg==";
    const auto pictured = pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" viewBox="0 0 10 10"><image style="display:none" x="5" width="5" height="10" xlink:href=")"
            + blue_png + R"("/><image width="5" height="10" xlink:href=")" + blue_png
            + R"("/></svg>)",
        8,
        8,
        why
    );
    CHECK(
        pictured && near(at(*pictured, 1, 4), {0, 0, 255, 128}, 0) && at(*pictured, 6, 4)[3] == 0
    );
}

// Checks that SVG text is drawn with the fonts added, and a pack's own font by its file name.
void test_svg_text_and_fonts() {
    std::string why;

    // Text is drawn with the fonts added (the game adds its own); an unknown family uses the first.
    std::ifstream font_file(PACK_PICTURES_FONT, std::ios::binary);

    static const std::vector<std::uint8_t> font{
        std::istreambuf_iterator<char>(font_file), std::istreambuf_iterator<char>()
    };
    CHECK(!font.empty());
    pack_pictures::add_svg_font("Inter", font);
    const auto text = pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 40 20"><text x="2" y="16" font-family="Some Font" font-size="16" fill="#000">HI</text></svg>)",
        80,
        40,
        why
    );
    int inked = 0;

    // Count the texels with any alpha, the 4th byte of each.
    for (std::size_t a = 3; text && a < text->pixels.size(); a += 4) {
        inked += text->pixels[a] != 0 ? 1 : 0;
    }

    CHECK(text && inked > 100);

    // A pack's own font, named by its file: Orbitron, given as fonts/Wide.ttf, draws other texels.
    const fs::path fonts = fs::temp_directory_path() / "openrac_pack_pictures_fonts";

    fs::create_directories(fonts);
    fs::copy_file(
        fs::path(PACK_PICTURES_FONT).parent_path() / "Orbitron.ttf",
        fonts / "Wide.ttf",
        fs::copy_options::overwrite_existing
    );
    std::ofstream(fonts / "readme.txt") << "not a font";
    pack_pictures::add_svg_fonts(fonts);
    const auto wide = pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 40 20"><text x="2" y="16" font-family="Wide" font-size="16" fill="#000">HI</text></svg>)",
        80,
        40,
        why
    );
    CHECK(wide && text && wide->pixels != text->pixels);
    fs::remove_all(fonts);
}

// Checks that a text that is not an SVG, one with no size or too large, and a link to a file draw
// nothing.
void test_bad_svgs_and_links_draw_nothing() {
    std::string why;

    // Not an SVG, no size, too large: nothing.
    CHECK(!pack_pictures::rasterize_svg("not an svg", 8, 8, why));
    CHECK(!pack_pictures::rasterize_svg(
        R"(<svg xmlns="http://www.w3.org/2000/svg"></svg>)", 8, 8, why
    ));
    CHECK(!pack_pictures::rasterize_svg(kHalf, 9000, 8, why));
    // A link to another file draws nothing from it: no file is read.
    const std::string linked =
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="8" height="8"><image xlink:href=")"
        + (kData / "quadrants.png").generic_string() + R"(" width="8" height="8"/></svg>)";
    const auto linked_image = pack_pictures::rasterize_svg(linked, 8, 8, why);

    CHECK(!linked_image || at(*linked_image, 4, 4)[3] == 0);
}

// Checks SVG files: read at svg_size() of the texture, an editor's file drawn, and one past the cap
// not read.
void test_svg_files() {
    // From a file, at svg_size() of the texture; a file past the cap is not read.
    const fs::path folder = fs::temp_directory_path() / "openrac_pack_pictures_test";

    fs::create_directories(folder);
    std::ofstream(folder / "half.svg") << kHalf;
    const auto loaded = pack_pictures::load_svg(folder / "half.svg", 8, 4);

    CHECK(loaded && loaded->width == 64 && loaded->height == 32);
    // An editor's file with a large hidden picture (Inkscape keeps them) still draws its shapes.
    std::ofstream(
        folder / "editor.svg"
    ) << R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" viewBox="0 0 10 10"><image style="display:none" width="10" height="10" xlink:href="data:image/png;base64,)"
      << std::string(std::size_t{5} << 20, 'A')
      << R"("/><rect width="5" height="10" fill="#ff0000"/></svg>)";
    const auto editor = pack_pictures::load_svg(folder / "editor.svg", 8, 4);

    CHECK(editor && near(at(*editor, 4, 8), {255, 0, 0, 128}, 0));
    std::ofstream(folder / "big.svg") << kHalf << std::string(pack_pictures::kMaxSvgBytes, ' ');
    CHECK(!pack_pictures::load_svg(folder / "big.svg", 8, 4));
    CHECK(!pack_pictures::load_ktx2(folder / "missing.ktx2", BlockFormat::None));
    fs::remove_all(folder);
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_ktx2_pictures_decode();
    test_ktx2_blocks_for_the_gpu();
    test_bad_ktx2_files_are_refused();
    test_svg_size_alpha_groups_and_blurs();
    test_svg_embedded_pictures();
    test_svg_text_and_fonts();
    test_bad_svgs_and_links_draw_nothing();
    test_svg_files();

    return test::result();
}
