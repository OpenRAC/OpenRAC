// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The draw callbacks' quads (game/common/lib/world_quad.h) and the settings they share with the
// strips (strip_state.h): a quad record and a matrix the test writes, the settings the game set
// before it, and the quad that reaches the window. Each setting is checked against the renderer's
// own reading of the same word (polaris/features/direct/direct.h).

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "check.h"
#include "game/common/frontend/effect_material.h"
#include "game/common/lib/strip_state.h"
#include "game/common/lib/ui_state.h"
#include "game/common/lib/world_quad.h"
#include "gs_tests.h"
#include "gs_words.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effect_state.h"

namespace {

using namespace openrac::renderer;
using openrac::frontend::effect_state;
using openrac::test::alpha_reg;
using openrac::test::alpha_test_from_gs;
using openrac::test::depth_test_from_gs;
using openrac::test::test_reg;

// The settings by the game's names for them.
constexpr std::uint32_t kTests = 0x47, kDepth = 0x4E, kTransfer = 0x50;

// The draw callbacks' tests (alpha 0x60 or more, the rest colour only; near or nearer), a mask's
// (every pixel fails and keeps its colour) and its blend, which keeps the picture's colour.
constexpr std::uint64_t kCallbackTests = 0x5360B, kMaskTests = 0x31001, kMaskBlend = 0x4A;

// A depth word that writes the depth, and one that does not.
constexpr std::uint64_t kDepthWritten = 0x100008C, kDepthKept = kDepthWritten | 1ull << 32;

// Bilinear both ways, and a wrap that holds at both edges.
constexpr std::uint64_t kLinear = 0xFF9000000260, kHeld = 1 | 1 << 2;

// Where the quad's record and its matrix are in the test's memory.
constexpr gaddr kRecord = 0x1000, kMatrix = 0x2000;

// The test's game memory.
std::array<std::uint8_t, 0x4000> g_ram{};

// The quads the window got.
std::vector<openrac_game_quad> g_quads;

// A quad record as the games lay it out.
struct Record {
    float corner[4][4];
    std::uint32_t rgba[4];
    float st[4][2];
    std::uint64_t clamp, texture, filter, blend;
};

static_assert(sizeof(Record) == 0x90);

// A record whose every value is its own, so that a swap shows, put in game memory.
Record put_record(std::uint64_t blend) {
    Record r{};

    // Each corner, its colour and its place in the texture.
    for (int k = 0; k < 4; ++k) {
        // The corner's x, y, z and w.
        for (int i = 0; i < 4; ++i) {
            r.corner[k][i] = static_cast<float>(k * 4 + i + 1);
        }

        r.rgba[k] = 0x81234560u + static_cast<std::uint32_t>(k);
        r.st[k][0] = static_cast<float>(k) / 4;
        r.st[k][1] = static_cast<float>(k) / 8;
    }

    r.clamp = kHeld;
    r.texture = openrac::test::tex0(0x123, 1, gs::kPsmt8, 5, 6, true);
    r.filter = kLinear;
    r.blend = blend;
    std::memcpy(g_ram.data() + kRecord, &r, sizeof r);

    return r;
}

// Draws the record with what an openrac_strip_image found, and returns the quad the window got.
std::optional<openrac_game_quad> draw(int found, gaddr matrix = 0) {
    openrac_world_quad quad;

    g_quads.clear();
    openrac_world_quad_read(&quad, kRecord, matrix);
    openrac_world_quad_draw(&quad, found);

    return g_quads.empty() ? std::nullopt : std::optional{g_quads.back()};
}

// The renderer's state for the quad drawn now.
EffectState drawn_state() {
    const std::optional<openrac_game_quad> quad = draw(OPENRAC_STRIP_IMAGE);
    const std::optional<EffectState> state = quad ? effect_state(quad->material) : std::nullopt;

    CHECK(state.has_value());
    return state.value_or(EffectState{});
}

// The record reaches the window as it is, its corners through the matrix when there is one.
void test_the_record_is_read_whole() {
    const Record r = put_record(alpha_reg(0, 1, 0, 1));
    const std::array<float, 16> matrix{2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 7, 11, 13, 1};

    std::memcpy(g_ram.data() + kMatrix, matrix.data(), sizeof matrix);
    openrac_strip_state_set(kTests, kCallbackTests);
    openrac_strip_state_set(kDepth, kDepthKept);
    const std::optional<openrac_game_quad> plain = draw(OPENRAC_STRIP_IMAGE);
    const std::optional<openrac_game_quad> moved = draw(OPENRAC_STRIP_PICTURE, kMatrix);

    CHECK(plain && moved);

    // The checks below read both.
    if (!plain || !moved) {
        return;
    }

    CHECK(std::memcmp(plain->corner, r.corner, sizeof r.corner) == 0);
    CHECK(std::memcmp(moved->rgba, r.rgba, sizeof r.rgba) == 0);
    CHECK(std::memcmp(moved->st, r.st, sizeof r.st) == 0);
    CHECK(plain->texture == r.texture && plain->flags == OPENRAC_QUAD_IMAGE);
    CHECK(moved->flags == OPENRAC_QUAD_FRAME_COPY);
    CHECK(plain->id == 0 && plain->parent == 0 && plain->owner == 0 && plain->attachment == 0);

    // The matrix scales x, y and z by 2, 3 and 4 and adds w times its last row.
    for (int k = 0; k < 4; ++k) {
        CHECK(moved->corner[k][0] == 2 * r.corner[k][0] + 7 * r.corner[k][3]);
        CHECK(moved->corner[k][1] == 3 * r.corner[k][1] + 11 * r.corner[k][3]);
        CHECK(moved->corner[k][2] == 4 * r.corner[k][2] + 13 * r.corner[k][3]);
        CHECK(moved->corner[k][3] == r.corner[k][3]);
    }
}

// The record's words and the tests set before it, as the renderer reads them.
void test_the_settings_are_the_records_and_the_games() {
    put_record(alpha_reg(0, 1, 0, 1));
    openrac_strip_state_set(kTests, kCallbackTests);
    openrac_strip_state_set(kDepth, kDepthWritten);
    const EffectState s = drawn_state();

    CHECK(s.blend == Blend::of(BlendMode::Mix));
    CHECK((s.alpha_test == AlphaTest{Compare::GreaterEqual, 0x60, FailWrites::Rgb}));
    CHECK((s.depth == DepthTest{true, DepthCompare::GreaterEqual}) && s.depth_write);
    CHECK(s.combine == TextureCombine::Modulate && s.texture_alpha);
    CHECK(s.linear_mag && s.linear_min && !s.repeat_s && !s.repeat_t && !s.mipmap);
    openrac_strip_state_set(kDepth, kDepthKept);
    CHECK(!drawn_state().depth_write);
    // No tests set: every pixel, no depth.
    openrac_strip_state_set(kTests, 0);
    openrac_strip_state_set(kDepth, kDepthWritten);
    const EffectState none = drawn_state();

    CHECK(none.alpha_test == AlphaTest{} && !none.depth_write);
    CHECK((none.depth == DepthTest{true, DepthCompare::GreaterEqual}));
}

// Up Your Arsenal's refraction masks: the picture keeps its colour and takes the quad's alpha,
// whatever is in front.
void test_a_mask_writes_its_alpha_alone() {
    put_record(kMaskBlend);
    openrac_strip_state_set(kTests, kMaskTests);
    openrac_strip_state_set(kDepth, kDepthWritten);
    const EffectState s = drawn_state();

    CHECK(s.blend == blend_from_gs(gs::Alpha::decode(kMaskBlend)));
    CHECK((s.alpha_test == AlphaTest{Compare::Never, 0, FailWrites::Colour}));
    CHECK(!s.depth.enabled && !s.depth_write);
}

// Every alpha test a game can set is the renderer's own reading of its word; one of the picture's
// alpha has no form here.
void test_every_alpha_test_is_the_renderers() {
    openrac_strip_settings settings{};
    openrac_material material;

    settings.blend = alpha_reg(0, 1, 0, 1);

    // Whether it tests, how, what a failing pixel leaves, the depth test, then the reference.
    for (unsigned bits = 0; bits < 2 * 8 * 4 * 4 * 2; ++bits) {
        settings.tests = test_reg(
            (bits & 1) != 0,
            static_cast<gs::AlphaTest>((bits >> 1) & 7),
            (bits >> 8) != 0 ? 0x60 : 0,
            static_cast<gs::AlphaFail>((bits >> 4) & 3),
            static_cast<gs::DepthTest>((bits >> 6) & 3)
        );
        CHECK(openrac_strip_material(&settings, &material) == 1);
        const std::optional<EffectState> s = effect_state(material);
        const gs::Test t = gs::Test::decode(settings.tests);
        const AlphaTest expected = alpha_test_from_gs(t);

        // ALWAYS is no test at all, whatever its reference and fail mode say.
        CHECK(s && s->alpha_test == (expected.compare == Compare::Always ? AlphaTest{} : expected));

        // A depth test every pixel passes is none either.
        const DepthTest depth = depth_test_from_gs(t);
        const bool tested = depth.enabled && depth.compare != DepthCompare::Always;

        CHECK(s && s->depth == (tested ? depth : DepthTest{}));
    }

    settings.tests |= 1ull << 14;
    CHECK(openrac_strip_material(&settings, &material) == 0);
}

// Every blend of operands that exist is the renderer's; one of the operand past them has none.
void test_every_blend_is_the_renderers() {
    openrac_strip_settings settings{};
    openrac_material material;

    // Each operand of the four 0 to 2: 81 blends.
    for (unsigned terms = 0; terms < 81; ++terms) {
        const auto operand = [terms](unsigned place) {
            return static_cast<std::uint8_t>(terms / place % 3);
        };

        settings.blend = alpha_reg(operand(1), operand(3), operand(9), operand(27), 0x40);
        CHECK(openrac_strip_material(&settings, &material) == 1);
        const std::optional<EffectState> s = effect_state(material);

        CHECK(s && s->blend == blend_from_gs(gs::Alpha::decode(settings.blend)));
    }

    // Each operand past the last in turn.
    for (int operand = 0; operand < 4; ++operand) {
        settings.blend = alpha_reg(0, 1, 0, 1) | 3ull << (2 * operand);
        CHECK(openrac_strip_material(&settings, &material) == 0);
    }
}

// A wrap that keeps to a part of the texture has no form, and its quad is not drawn.
void test_a_wrap_within_a_region_is_refused() {
    Record r = put_record(alpha_reg(0, 1, 0, 1));

    r.clamp = 2;
    std::memcpy(g_ram.data() + kRecord, &r, sizeof r);
    openrac_strip_state_set(kTests, kCallbackTests);
    CHECK(!draw(OPENRAC_STRIP_IMAGE).has_value());
}

// The image a texture word names, from where its texels and palette are, or from a picture the game
// sent to its place itself.
void test_the_images_a_texture_word_names() {
    openrac_game_ui_image image{};
    const std::uint64_t paletted = openrac::test::tex0(0x200, 1, gs::kPsmt8, 5, 6, true);

    CHECK(openrac_strip_paletted_image(paletted, 0x100, 0x900, &image) == OPENRAC_STRIP_IMAGE);
    CHECK(image.pixels == 0x100 && image.palette == 0x900 && image.bits == 8 && image.swizzled);
    CHECK(image.width == 32 && image.height == 64);
    CHECK(openrac_strip_paletted_image(paletted, 0, 0x900, &image) == OPENRAC_STRIP_NO_IMAGE);
    const std::uint64_t whole = openrac::test::tex0(0x240, 1, gs::kPsmct32, 6, 6, true);

    CHECK(openrac_strip_paletted_image(whole, 0x100, 0x900, &image) == OPENRAC_STRIP_NO_IMAGE);
    CHECK(openrac_strip_sent_image(whole, &image) == OPENRAC_STRIP_NO_IMAGE);
    openrac_strip_state_set(kTransfer, 0x240ull << 32);
    openrac_strip_state_picture(0x3000);
    CHECK(openrac_strip_sent_image(whole, &image) == OPENRAC_STRIP_IMAGE);
    CHECK(image.pixels == 0x3000 && image.bits == 32 && image.width == 64);
    CHECK(openrac_strip_sent_image(paletted, &image) == OPENRAC_STRIP_NO_IMAGE);
}

// A list followed from its start: the settings sent up to a draw's place, by the packets themselves
// and by a table elsewhere, over a packet left empty, and the list cleared when it is
// built again.
void test_a_followed_lists_settings_are_taken_up_to_the_draw() {
    constexpr gaddr kStart = 0x2800, kTable = 0x2C00, kOther = 0x2E00;
    const auto put = [](gaddr at, std::array<std::uint32_t, 4> words) {
        std::memcpy(g_ram.data() + at, words.data(), sizeof words);
    };
    // A head for one setting and the setting.
    const auto setting = [&](gaddr at, std::uint32_t name, std::uint32_t word) {
        put(at, {0x8001, 0x10000000, 0xE, 0});
        put(at + 16, {word, 0, name, 0});
    };
    const auto tests = [] {
        return openrac_strip_state_now().tests;
    };

    openrac_strip_state_set(kTests, 0);
    put(kStart, {0x10000002, 0, 0, 0x50000002});
    setting(kStart + 0x10, kTests, 0x11);
    put(kStart + 0x30, {});  // left empty
    put(kStart + 0x40, {0x30000002, kTable, 0, 0x50000002});
    setting(kTable, kTests, 0x22);
    put(kStart + 0x50, {0x20000000, kStart + 0x80, 0, 0});  // on past a place skipped
    put(kStart + 0x80, {0x10000002, 0, 0, 0x50000002});
    setting(kStart + 0x90, kTests, 0x33);
    openrac_ui_state_list(kStart, 0);
    openrac_ui_state_catch_up(kStart + 0x30);
    CHECK(tests() == 0x11);
    openrac_ui_state_catch_up(kStart + 0x50);
    CHECK(tests() == 0x22);
    openrac_ui_state_catch_up(kStart + 0xB0);
    CHECK(tests() == 0x33);

    // The other list, then this one again: what was followed of it is gone, and no more.
    const auto word = [](gaddr at) {
        return GREF(std::uint32_t, at);
    };

    put(kStart + 0xB0, {1, 1, 1, 1});
    openrac_ui_state_list(kOther, 1);
    openrac_ui_state_list(kStart, 1);
    CHECK(word(kStart) == 0 && word(kStart + 0xA0) == 0 && word(kStart + 0xB0) == 1);

    // A place left empty in a program's first list, which holds anything: not read as a packet.
    put(kStart, {0x35E73585, 0x37AF36EF, 0x390D3811, 0x3A5F39B2});
    openrac_ui_state_list(kStart, 0);
    openrac_ui_state_catch_up(kStart + 0x20);
    CHECK(tests() == 0x33);

    // After an initialization neither place is known to hold a list.
    openrac_ui_state_list(kOther, 1);
    openrac_ui_state_list(kStart, 0);
    openrac_ui_state_list(kOther, 1);
    CHECK(word(kStart) == 0x35E73585);
}

}  // namespace

extern "C" {

std::uint8_t* openrac_guest_base = g_ram.data();
std::uint32_t openrac_guest_ram_size = g_ram.size();

// Keeps the quad the window gets.
void openrac_game_effect_quad(const openrac_game_quad* quad) {
    g_quads.push_back(*quad);
}

// No strip is drawn here.
int openrac_frame_strip(const openrac_frame_strip_desc*) {
    return 0;
}

}  // extern "C"

// Runs each test in turn.
int main() {
    test_the_record_is_read_whole();
    test_the_settings_are_the_records_and_the_games();
    test_a_mask_writes_its_alpha_alone();
    test_every_alpha_test_is_the_renderers();
    test_every_blend_is_the_renderers();
    test_a_wrap_within_a_region_is_refused();
    test_the_images_a_texture_word_names();
    test_a_followed_lists_settings_are_taken_up_to_the_draw();

    return openrac::test::result();
}
