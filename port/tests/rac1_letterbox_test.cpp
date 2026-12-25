// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The real RAC1 PAL letterbox wrapper (game/rac1/host/letterbox.c), and with it the code rac2
// shares (game/common/lib/letterbox.h), over a synthetic original operation: it steps the height
// and appends a packet of the bars' shape. All words live in the fixture; the cursor values are
// invented RAM addresses.

#include <cstdint>
#include <vector>

#include "game/common/lib/letterbox.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "polaris/core/frame/ui_records.h"
#include "rac1_letterbox/game_protos.h"
#include "tests/check.h"

namespace {

// The list cursor's address (letterbox.c, PAL v2.00) and its word in the fixture.
constexpr gaddr kCursor = 0x00161000;
constexpr gaddr kCursorWord = 0x10;

// Invented reached list positions; the bars' packet is 0x80 bytes (draw_letterbox_bars).
constexpr gaddr kList = 0x1000;
constexpr gaddr kPacket = 0x80;
constexpr std::size_t kWords = 0x2000 / sizeof(std::uint32_t);

// The packet's fields: PRIM, RGBAQ and the eight vertices, in bytes from its start.
constexpr gaddr kPrim = 0x20, kColour = 0x28, kVertices = 0x40;
constexpr std::uint32_t kBlack = 0x80000000u;  // the bars' colour
constexpr std::uint32_t kDepth = 0xFFFFF3u;    // their depth
// The picture's edges, in the chip's 12.4 screen coordinates.
constexpr std::uint32_t kLeft = 1792 * 16, kRight = kLeft + 512 * 16;
constexpr std::uint32_t kTop = 1824 * 16, kBottom = kTop + 448 * 16;

struct Fixture;
// The fixture now running, for the C functions below; null between tests.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks get no context
Fixture* g_fixture = nullptr;

// Owns the game words and what the wrapper records.
struct Fixture {
    std::vector<std::uint32_t> words = std::vector<std::uint32_t>(kWords);  // the mapped game words
    std::vector<openrac_game_ui_rect> quads;                                // the recorded quads
    std::vector<gaddr> anchors;  // the list position each was recorded at
    gaddr anchor = 0;            // the last position given
    int game_calls = 0;          // how often the original operation ran
    std::uint32_t height;        // the bars' height after the step, in pixels; 0 draws nothing
    bool window = true;          // whether the 2D layer is recorded

    // Installs the fixture with the cursor at kList.
    explicit Fixture(std::uint32_t bars) : height(bars) {
        CHECK(g_fixture == nullptr);
        g_fixture = this;
        openrac_guest_base = reinterpret_cast<std::uint8_t*>(words.data());
        openrac_guest_ram_size = GUEST_RAM_SIZE;
        cursor() = kList;
    }

    // Revokes the borrowed storage before its owner goes.
    ~Fixture() {
        openrac_guest_base = nullptr;
        g_fixture = nullptr;
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;

    // The word at a byte address.
    std::uint32_t& word(gaddr at) { return words.at(at / 4); }

    // The list cursor.
    std::uint32_t& cursor() { return word(kCursorWord); }
};

// Checks one recorded bar, from column `x0` to `x1` and row `y0` to `y1` in strip order, as the
// packet has them.
void check_bar(
    const openrac_game_ui_rect& q,
    std::uint32_t x0,
    std::uint32_t x1,
    std::uint32_t y0,
    std::uint32_t y1
) {
    // Down one column, then down the other.
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(q.x[i] == (i < 2 ? x0 : x1));
        CHECK(q.y[i] == (i % 2 == 0 ? y0 : y1));
    }

    CHECK(q.z == kDepth && q.rgba == kBlack);
    CHECK(q.flags == (openrac::renderer::kUiFlat | openrac::renderer::kUiOpaque));
}

// Bars on the picture: one game step, and both bars recorded right after its packet.
void test_bars_are_recorded_once() {
    constexpr std::uint32_t kBar = 19;
    Fixture fixture(kBar);

    func_001F5148();
    CHECK(fixture.game_calls == 1 && fixture.cursor() == kList + kPacket);
    CHECK(fixture.quads.size() == 2);

    // The top bar, then the bottom one.
    if (fixture.quads.size() == 2) {
        check_bar(fixture.quads[0], kLeft, kRight, kTop, kTop + kBar * 16);
        check_bar(fixture.quads[1], kRight, kLeft, kBottom, kBottom - kBar * 16);
        CHECK(fixture.anchors[0] == kList + kPacket && fixture.anchors[1] == kList + kPacket);
    }
}

// Bars all the way out append nothing: nothing to record.
void test_no_bars() {
    Fixture fixture(0);

    func_001F5148();
    CHECK(fixture.game_calls == 1 && fixture.cursor() == kList && fixture.quads.empty());
}

// Bars asked for at half their height stay on the picture's edges (rac2's cutscenes in 16:9 on a
// narrower picture), and at none there are no bars.
void test_smaller_bars() {
    constexpr std::uint32_t kBar = 20;
    Fixture fixture(kBar);

    func_001F5148__game();
    openrac_record_letterbox(kCursorWord, kList, 0.0f);
    CHECK(fixture.quads.empty());
    openrac_record_letterbox(kCursorWord, kList, 0.5f);
    CHECK(fixture.quads.size() == 2);

    // The top bar, then the bottom one.
    if (fixture.quads.size() == 2) {
        check_bar(fixture.quads[0], kLeft, kRight, kTop, kTop + kBar * 8);
        check_bar(fixture.quads[1], kRight, kLeft, kBottom, kBottom - kBar * 8);
    }
}

// With no window nothing is recorded.
void test_no_window() {
    Fixture fixture(24);

    fixture.window = false;
    func_001F5148();
    CHECK(fixture.game_calls == 1 && fixture.quads.empty());
}

// With a cursor through the uncached alias the bars are placed at its address in RAM.
void test_aliased_cursor() {
    Fixture fixture(24);

    fixture.cursor() = GUEST_RAM_UNCACHED + kList;
    func_001F5148();
    CHECK(fixture.quads.size() == 2);
    CHECK(!fixture.anchors.empty() && fixture.anchors[0] == kList + kPacket);
}

}  // namespace

extern "C" {

// The real C wrapper reads the fixture's words through the normal guest-memory contract.
std::uint8_t* openrac_guest_base = nullptr;
std::uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE;

// Maps the list cursor to its fixture word; any other address is a test failure.
gaddr openrac_test_data_address(gaddr canonical) {
    CHECK(canonical == kCursor);
    return kCursorWord;
}

// The original operation: the bars' packet at the cursor, when they are on the picture.
void func_001F5148__game(void) {
    Fixture& f = *g_fixture;

    ++f.game_calls;

    // Bars all the way out: no packet.
    if (f.height == 0) {
        return;
    }

    const gaddr at = f.cursor() & (GUEST_RAM_SIZE - 1);
    const std::uint32_t bar = f.height * 16;

    const std::uint32_t corners[8][2] = {
        {kLeft, kTop},
        {kLeft, kTop + bar},
        {kRight, kTop},
        {kRight, kTop + bar},
        {kRight, kBottom},
        {kRight, kBottom - bar},
        {kLeft, kBottom},
        {kLeft, kBottom - bar},
    };

    f.word(at) = 0x10000007u;
    f.word(at + 12) = 0x50000007u;
    f.word(at + kPrim) = 0x104u;
    f.word(at + kColour) = kBlack;

    // The strip's vertices, position then depth.
    for (gaddr i = 0; i < 8; ++i) {
        f.word(at + kVertices + i * 8) = corners[i][0] | corners[i][1] << 16;
        f.word(at + kVertices + i * 8 + 4) = kDepth;
    }

    f.cursor() += kPacket;
}

// Keeps the list position the next record is placed at.
void openrac_frame_anchor(gaddr list_cursor) {
    g_fixture->anchor = list_cursor;
}

// The bars have no texture: none is given.
int openrac_frame_texture(const openrac_frame_texture_desc* /*texture*/) {
    CHECK(false);

    return 0;
}

// The bars are no strips.
int openrac_frame_strip(const openrac_frame_strip_desc* /*strip*/) {
    CHECK(false);

    return 0;
}

// Keeps a quad; without a window nothing is recorded.
int openrac_frame_ui_quad(const openrac_game_ui_rect* quad) {
    Fixture& f = *g_fixture;

    // No window, or the 2D layer replayed.
    if (!f.window) {
        return 0;
    }

    f.quads.push_back(*quad);
    f.anchors.push_back(f.anchor);

    return 1;
}

}  // extern "C"

// Runs the production wrapper over every case.
int main() {
    test_bars_are_recorded_once();
    test_no_bars();
    test_smaller_bars();
    test_no_window();
    test_aliased_cursor();

    return openrac::test::result();
}
