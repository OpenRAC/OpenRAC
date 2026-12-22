// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A texture pack KTX2 kept on the GPU in blocks (TexturePool::set_blocks): BC7 or ASTC 4x4 where
// the context reads them, RGBA8 where it does not, each mip level of the file drawn as it is. And a
// PCSX2 pack's DDS blocks (set_drawn_blocks), BC1 to BC3 where the context reads S3TC.
// Run on OpenGL, ES (texture_blocks_gl_es), the Vulkan renderer (texture_blocks_gl_vulkan) and a
// context whose block formats are hidden (texture_blocks_gl_rgba8). Skipped (exit 77) where no
// context can be made.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/textures/pack_pictures.h"
#include "renderer/textures/texture_pool.h"
#include "renderer_gl_context.h"
#include "tests/graph_fixture.h"

namespace {

using namespace openrac;
using namespace openrac::gl;
using namespace openrac::renderer;
namespace fs = std::filesystem;

// The folder of the test's KTX2 pictures, set by the build.
const fs::path kData = PACK_PICTURES_DATA;
// The side of the target and of the pictures, in pixels.
constexpr int kSide = 8;

// A full-screen triangle whose texture coordinates run 0 to 1 over the target.
constexpr auto kVertex = R"(#version 410 core
out vec2 v_uv;
void main() {
    vec2 corner = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = corner;
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Samples the texture at the mip level `lod`.
constexpr auto kFragment = R"(#version 410 core
uniform sampler2D image;
uniform float lod;
in vec2 v_uv;
out vec4 colour;
void main() {
    colour = textureLod(image, v_uv, lod);
}
)";

// Returns the bytes of `file`.
std::vector<std::uint8_t> read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A pixel's red, green, blue and alpha, 0 to 255.
using Rgba = std::array<int, 4>;

// Returns whether every channel of `a` and `b` agrees within `tolerance`.
bool near(const Rgba& a, const Rgba& b, int tolerance) {
    // Each of red, green, blue and alpha.
    for (int c = 0; c < 4; ++c) {
        // One channel off by more than the tolerance is enough to differ.
        if (std::abs(a[c] - b[c]) > tolerance) {
            return false;
        }
    }

    return true;
}

// `texture` drawn over the 8x8 target at mip level `lod`: its four corners show the picture's
// four quarters (red, green, blue, see-through) at every level of the chain.
bool draws_quadrants(const Shader& shader, unsigned texture, float lod) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
    shader.use();
    glUniform1i(shader.uniform("image"), 0);
    glUniform1f(shader.uniform("lod"), lod);
    glClearColor(0.5f, 0.5f, 0.5f, 0.5f);
    glClear(GL_COLOR_BUFFER_BIT);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    std::array<std::uint8_t, static_cast<std::size_t>(kSide) * kSide * 4> pixels{};

    glReadPixels(0, 0, kSide, kSide, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    const auto at = [&](int x, int y) {
        const std::size_t i = (static_cast<std::size_t>(y) * kSide + x) * 4;
        return Rgba{pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]};
    };
    constexpr int kTolerance = 40;

    const bool ok = near(at(0, 0), {255, 0, 0, 255}, kTolerance)
                    && near(at(7, 0), {0, 255, 0, 255}, kTolerance)
                    && near(at(0, 7), {0, 0, 255, 255}, kTolerance) && at(7, 7)[3] <= kTolerance;

    // Print the corners on a failure, so the log shows what the GPU drew.
    if (!ok) {
        std::printf(
            "level %.0f: %d,%d,%d,%d %d,%d,%d,%d %d,%d,%d,%d %d,%d,%d,%d\n",
            static_cast<double>(lod),
            at(0, 0)[0],
            at(0, 0)[1],
            at(0, 0)[2],
            at(0, 0)[3],
            at(7, 0)[0],
            at(7, 0)[1],
            at(7, 0)[2],
            at(7, 0)[3],
            at(0, 7)[0],
            at(0, 7)[1],
            at(0, 7)[2],
            at(0, 7)[3],
            at(7, 7)[0],
            at(7, 7)[1],
            at(7, 7)[2],
            at(7, 7)[3]
        );
    }

    return ok;
}

// `texture` drawn over the 8x8 target at mip level `lod`: every pixel `colour`.
bool draws_colour(const Shader& shader, unsigned texture, float lod, const Rgba& colour) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    shader.use();
    glUniform1i(shader.uniform("image"), 0);
    glUniform1f(shader.uniform("lod"), lod);
    glClearColor(0.5f, 0.5f, 0.5f, 0.5f);
    glClear(GL_COLOR_BUFFER_BIT);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    std::array<std::uint8_t, static_cast<std::size_t>(kSide) * kSide * 4> pixels{};

    glReadPixels(0, 0, kSide, kSide, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    constexpr int kTolerance = 8;
    const Rgba seen{pixels[0], pixels[1], pixels[2], pixels[3]};

    // Print the pixel on a failure, so the log shows what the GPU drew.
    if (!near(seen, colour, kTolerance)) {
        std::printf(
            "level %.0f: %d,%d,%d,%d\n",
            static_cast<double>(lod),
            seen[0],
            seen[1],
            seen[2],
            seen[3]
        );
        return false;
    }

    return true;
}

// A PCSX2 pack's picture in BC1 or BC3 blocks, 8x8 down to 1x1, each level one solid colour of
// `colours` (RGB565), alpha `alpha` in BC3.
CompressedImage solid_chain(
    BlockFormat format, const std::array<std::uint16_t, 4>& colours, int alpha
) {
    CompressedImage blocks;

    blocks.format = format;
    blocks.width = kSide;
    blocks.height = kSide;

    // Each level halves the side, down to 1x1.
    for (std::size_t level = 0; level < colours.size(); ++level) {
        const int side = std::max(kSide >> level, 1);
        const std::size_t count = static_cast<std::size_t>((side + 3) / 4) * ((side + 3) / 4);
        std::vector<std::uint8_t> bytes;

        // One BC block covers 4x4 pixels, so a level smaller than that is still one block.
        for (std::size_t n = 0; n < count; ++n) {
            // BC3's alpha half: both end values `alpha`, every index 0.
            if (format == BlockFormat::Bc3) {
                const std::array<std::uint8_t, 8> alphas{
                    static_cast<std::uint8_t>(alpha), static_cast<std::uint8_t>(alpha)
                };
                bytes.insert(bytes.end(), alphas.begin(), alphas.end());
            }

            // The colour half: both end colours the level's, every index 0.
            const auto low = static_cast<std::uint8_t>(colours[level] & 0xff);
            const auto high = static_cast<std::uint8_t>(colours[level] >> 8);
            const std::array<std::uint8_t, 8> colour{low, high, low, high, 0, 0, 0, 0};

            bytes.insert(bytes.end(), colour.begin(), colour.end());
        }

        blocks.levels.push_back(std::move(bytes));
    }

    return blocks;
}

// A PCSX2 pack's DDS blocks drawn in place of a small original (set_drawn_blocks): BC1 and BC3
// where the GPU takes S3TC, each level the file's own; else decoded, with the chain made from the
// first level.
void test_drawn_blocks(const Shader& shader) {
    const bool s3tc = TexturePool::takes_blocks(BlockFormat::Bc1);

    std::printf("S3TC blocks: %s\n", s3tc ? "yes" : "no (RGBA8)");
    constexpr std::uint16_t kRed = 0xf800;
    constexpr std::uint16_t kGreen = 0x07e0;
    constexpr std::uint16_t kBlue = 0x001f;
    constexpr std::uint16_t kWhite = 0xffff;
    const std::array<std::uint16_t, 4> colours{kRed, kGreen, kBlue, kWhite};

    const std::array<Rgba, 4> drawn{
        Rgba{255, 0, 0, 255}, Rgba{0, 255, 0, 255}, Rgba{0, 0, 255, 255}, Rgba{255, 255, 255, 255}
    };
    TexturePool pool;
    const TextureHandle bc1 = pool.add(Rgba8Image(2, 2), AlphaScale::Full, "bc1", true);

    pool.set_drawn_blocks(
        bc1, std::make_shared<const CompressedImage>(solid_chain(BlockFormat::Bc1, colours, 255))
    );
    const unsigned bc1_gl = pool.gl_texture(bc1);

    CHECK(bc1_gl != 0 && pool.has_blocks(bc1) == s3tc);

    // Each level is the file's own with blocks; decoded, every level is the first's colour.
    for (std::size_t level = 0; level < drawn.size(); ++level) {
        CHECK(
            draws_colour(shader, bc1_gl, static_cast<float>(level), s3tc ? drawn[level] : drawn[0])
        );
    }

    const TextureHandle bc3 = pool.add(Rgba8Image(2, 2), AlphaScale::Full, "bc3", true);
    constexpr int kHalf = 128;

    pool.set_drawn_blocks(
        bc3, std::make_shared<const CompressedImage>(solid_chain(BlockFormat::Bc3, colours, kHalf))
    );
    CHECK(draws_colour(
        shader, pool.gl_texture(bc3), 1.0f, s3tc ? Rgba{0, 255, 0, kHalf} : Rgba{255, 0, 0, kHalf}
    ));
    // The original stays for what the CPU reads.
    CHECK(pool.image(bc3).width == 2);
    pool.release_gl();
}

// A level's picture (set_level_picture) leaves memory once its GL texture is made, by a draw or by
// prepare(), and the texture still draws it; made anew after that, it is the game's own.
void test_level_picture_released(const Shader& shader) {
    constexpr int kRedSide = 4;
    Rgba8Image red(kRedSide, kRedSide);

    // Opaque red in every texel.
    for (std::size_t i = 0; i < red.pixels.size(); i += 4) {
        red.pixels[i] = 255;
        red.pixels[i + 3] = 255;
    }

    const auto picture = std::make_shared<const Rgba8Image>(std::move(red));
    TexturePool pool;
    const TextureHandle drawn = pool.add(Rgba8Image(2, 2), AlphaScale::Full, "drawn", true);
    const TextureHandle prepared = pool.add(Rgba8Image(2, 2), AlphaScale::Full, "prepared", true);

    pool.set_level_picture(drawn, {picture, nullptr});
    pool.set_level_picture(prepared, {picture, nullptr});
    CHECK(picture.use_count() == 3);
    pool.prepare(std::array{prepared});
    CHECK(picture.use_count() == 2);
    CHECK(draws_colour(shader, pool.gl_texture(drawn), 0.0f, {255, 0, 0, 255}));
    CHECK(picture.use_count() == 1);
    CHECK(draws_colour(shader, pool.gl_texture(prepared), 1.0f, {255, 0, 0, 255}));
    // The chain is the 4x4 picture's: three levels.
    CHECK(pool.prepare_draw_texture(prepared).second == 3);

    pool.release_gl();
    CHECK(draws_colour(shader, pool.gl_texture(drawn), 0.0f, {0, 0, 0, 0}));

    // Blocks go the same way, and their level count stays.
    const std::array<std::uint16_t, 4> colours{0xf800, 0xf800, 0xf800, 0xf800};  // RGB565 red
    const auto blocks =
        std::make_shared<const CompressedImage>(solid_chain(BlockFormat::Bc1, colours, 255));
    const TextureHandle packed = pool.add(Rgba8Image(2, 2), AlphaScale::Full, "packed", true);

    pool.set_level_picture(packed, {nullptr, blocks});
    CHECK(draws_colour(shader, pool.gl_texture(packed), 0.0f, {255, 0, 0, 255}));
    CHECK(blocks.use_count() == 1);
    CHECK(pool.prepare_draw_texture(packed).second == 4);
    pool.release_gl();
}

// Returns the name the log gives `format`.
const char* format_name(BlockFormat format) {
    // BC7 and ASTC 4x4 are the formats a GPU keeps a pack's pictures in.
    if (format == BlockFormat::Bc7) {
        return "BC7";
    }

    // ASTC 4x4 is the other one.
    if (format == BlockFormat::Astc4x4) {
        return "ASTC 4x4";
    }

    return "none (RGBA8)";
}

// Checks that a mip chain's blocks are kept for a world texture and a 2D layer's, and every level
// of the world's draws the file's own quarters.
void test_mip_chain(
    const Shader& shader, TexturePool& pool, const pack_pictures::Picture& mips, TextureHandle world
) {
    const bool blocks = TexturePool::gpu_block_format() != BlockFormat::None;

    pool.set_blocks(world, mips.blocks);
    const TextureHandle flat = pool.add(mips.image, AlphaScale::Gs, "flat");

    pool.set_blocks(flat, mips.blocks);
    const std::array handles{world, flat};
    const PreparedTextures made = pool.prepare(handles);

    CHECK(pool.has_blocks(world) == blocks && pool.has_blocks(flat) == blocks);
    // Blocks: every level of the file for the world's (64 + 3 x 16 bytes), the first for the
    // 2D layer's; else RGBA8 (8x8 with its chain, 8x8 alone).
    CHECK(made.resident_bytes == (blocks ? 112u + 64u : 4u * (64 + 16 + 4 + 1) + 4u * 64));

    // Each level of the world's is the file's own, the four quarters at every size.
    for (const float lod : {0.0f, 1.0f, 2.0f}) {
        CHECK(draws_quadrants(shader, pool.gl_texture(world), lod));
    }

    CHECK(draws_quadrants(shader, pool.gl_texture(flat), 0.0f));

    // The image stays for what the CPU reads.
    CHECK(
        pool.image(world).width == kSide
        && pool.image(world).pixels.size() == std::size_t{8} * 8 * 4
    );
}

// Checks that blocks of another size, or a world texture whose file has one level, are refused,
// and that a 2D layer's texture takes a one-level file's blocks.
void test_refused_blocks(
    const Shader& shader, TexturePool& pool, const pack_pictures::Picture& mips, BlockFormat format
) {
    const bool blocks = TexturePool::gpu_block_format() != BlockFormat::None;
    std::string why;

    // Refused, RGBA8 instead: blocks of another size than the texture, and a world texture
    // whose file has one level (the GPU cannot make a chain from blocks).
    const TextureHandle other = pool.add(Rgba8Image(4, 4), AlphaScale::Full, "other", true);

    pool.set_blocks(other, mips.blocks);
    CHECK(pool.gl_texture(other) != 0 && !pool.has_blocks(other));
    const auto single =
        pack_pictures::decode_ktx2(read(kData / "quadrants-uastc.ktx2"), format, why);
    CHECK(single && (single->blocks != nullptr) == blocks);

    // A single-level picture takes no blocks for the world, but a 2D layer's texture does.
    if (single) {
        const TextureHandle lone = pool.add(single->image, AlphaScale::Full, "lone", true);

        pool.set_blocks(lone, single->blocks);
        CHECK(!pool.has_blocks(lone));
        CHECK(draws_quadrants(shader, pool.gl_texture(lone), 0.0f));
        // A 2D layer's texture takes them: one level is all it draws.
        const TextureHandle hud = pool.add(single->image, AlphaScale::Gs, "hud");

        pool.set_blocks(hud, single->blocks);
        CHECK(
            draws_quadrants(shader, pool.gl_texture(hud), 0.0f) && pool.has_blocks(hud) == blocks
        );
    }
}

// Checks a movie's picture over two frames, through the pool's one texture for it.
void test_movie_picture(const Shader& shader, TexturePool& pool) {
    // A movie's picture (set_picture) keeps its one GL texture: the next frame's texels go into it.
    std::vector<std::uint8_t> picture(static_cast<std::size_t>(kSide) * kSide * 4, 0);

    pool.set_picture(0x700, 1, kSide, kSide, picture);
    gs::Tex0 tex0{};

    tex0.tbp0 = 0x700;
    tex0.tbw = 1;
    tex0.psm = gs::kPsmct32;
    tex0.tw = 3;
    tex0.th = 3;
    const TextureHandle movie = pool.resolve(tex0, {0, false, 0x80});
    const unsigned movie_gl = pool.gl_texture(movie);

    CHECK(movie_gl != 0 && !draws_quadrants(shader, movie_gl, 0.0f));

    // Paint the movie's next frame as the four quarters: red, green, blue and see-through.
    for (int y = 0; y < kSide; ++y) {
        // One row of the picture, left to right.
        for (int x = 0; x < kSide; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * kSide + x) * 4;
            const bool right = x >= kSide / 2;
            const bool down = y >= kSide / 2;

            picture[i] = !right && !down ? 255 : 0;
            picture[i + 1] = right && !down ? 255 : 0;
            picture[i + 2] = !right && down ? 255 : 0;
            picture[i + 3] = right && down ? 0 : 255;
        }
    }

    pool.set_picture(0x700, 1, kSide, kSide, picture);
    CHECK(pool.resolve(tex0, {0, false, 0x80}) == movie);
    CHECK(pool.gl_texture(movie) == movie_gl);
    CHECK(draws_quadrants(shader, movie_gl, 0.0f));
    pool.forget_picture(0x700);
}

// Checks that the context offers the format the first argument names, if there is one.
void test_the_format_asked_for(int argc, char** argv, BlockFormat format) {
    // An argument names the format the context must offer (bc7, astc, none), so that a CI driver
    // that loses one is noticed; without one, whatever the context has is tried.
    if (argc > 1) {
        const std::string wanted = argv[1];

        CHECK(
            (wanted == "bc7" && format == BlockFormat::Bc7)
            || (wanted == "astc" && format == BlockFormat::Astc4x4)
            || (wanted == "none" && format == BlockFormat::None)
        );
    }
}

// Builds the test's shader into `shader`, printing the build log when there is one.
void build_shader(Shader& shader) {
    std::string error;

    CHECK(shader.build("texture blocks", kVertex, kFragment, error));

    // Print the shader's build log, so a failed build says why.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }
}

// Makes `target` the 8x8 picture the draws go into, with blending and depth off; returns the
// vertex array the draws use, for the caller to delete.
unsigned draw_into(FrameBuffer& target) {
    std::string error;

    CHECK(target.create_colour(kSide, kSide, error));
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, kSide, kSide);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);

    return vao;
}

}  // namespace

int main(int argc, char** argv) {
    test::GlContext context;
    std::string why;

    // The test needs an OpenGL context; without one it is skipped, not failed.
    if (!context.open(why, kSide * 8, kSide * 8)) {
        std::printf("SKIP: no OpenGL context: %s\n", why.c_str());
        return test::kSkip;
    }

    const BlockFormat format = TexturePool::gpu_block_format();
    const bool blocks = format != BlockFormat::None;

    std::printf("blocks: %s\n", format_name(format));

    test_the_format_asked_for(argc, argv, format);
    Shader shader;

    build_shader(shader);
    FrameBuffer target;
    const unsigned vao = draw_into(target);

    // A chain made by basisu -mipmap (8x8 down to 1x1), as a world texture (a mip chain) and as
    // a 2D layer's (one level).
    const auto mips =
        pack_pictures::decode_ktx2(read(kData / "quadrants-uastc-mips.ktx2"), format, why);
    CHECK(mips && (mips->blocks != nullptr) == blocks);

    // The other checks need the mip chain; without it there is nothing more to draw.
    if (!mips) {
        return test::result();
    }

    TexturePool pool;
    const TextureHandle world = pool.add(mips->image, AlphaScale::Full, "world", true);

    test_mip_chain(shader, pool, *mips, world);
    test_refused_blocks(shader, pool, *mips, format);
    test_movie_picture(shader, pool);
    test_drawn_blocks(shader);
    test_level_picture_released(shader);

    // After the context's textures are let go, the blocks are uploaded again.
    pool.release_gl();
    CHECK(
        draws_quadrants(shader, pool.gl_texture(world), 1.0f) && pool.has_blocks(world) == blocks
    );

    CHECK(glGetError() == GL_NO_ERROR);
    pool.release_gl();
    glDeleteVertexArrays(1, &vao);

    return test::result();
}
