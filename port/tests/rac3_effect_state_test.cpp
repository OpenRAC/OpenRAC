// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The blend of Up Your Arsenal's flat boxes (game/rac3-pal/host/effect_state.h): the settings the
// levels' VU1_addGSregister is given, at the places in the list they land, then the blend the box
// drawn there gets. A box whose blend is not proven keeps the 2D layer's own.

#include <cstdint>

#include "check.h"
#include "game/rac3-pal/host/effect_state.h"
#include "gs_words.h"
#include "openrac/frame.h"

// The settings' files read the game's lists from here (no memory: they are empty) and hand its
// strips over; no test sends one.
extern "C" {
std::uint8_t* openrac_guest_base = nullptr;
std::uint32_t openrac_guest_ram_size = 0;

int openrac_frame_strip(const openrac_frame_strip_desc*) {
    return 0;
}
}

namespace {

using openrac::test::alpha_reg;

// The settings by the game's names for them.
constexpr int kBlend = 0x42, kForcedAlpha = 0x4A, kTarget = 0x4C, kTests = 0x47;

// The bytes one setting adds to the list.
constexpr std::uint32_t kPacket = 48;

// The list pointer's word and the list's place when DrawFrame starts, in the test's addresses.
constexpr std::uint32_t kList = 0x001E1068;
constexpr std::uint32_t kListStart = 0x00400000;

// The Nitro blast's blend: the source by its alpha, added.
constexpr std::uint64_t kAdded = 0x48;

// A frame open at kListStart, the list pointer kept by hand as VU1_addGSregister moves it.
struct Frame {
    rac3_effect_state state{};      // The capture's state for this frame.
    std::uint32_t at = kListStart;  // Where the list's next packet goes.

    Frame() { rac3_effect_state_open(&state, kList, at); }

    // VU1_addGSregister(name, value): its packet appended where the list is.
    void set(int name, std::uint64_t value) {
        rac3_effect_state_set(&state, kList, at, at + kPacket, name, value);
        at += kPacket;
    }

    // The blend a flat box drawn here gets.
    [[nodiscard]] int blend() const { return rac3_effect_fill_blend(&state, kList, at); }
};

// The three blends a box has, and those that are the 2D layer's own or have no such form.
void test_a_blend_set_right_before_the_box() {
    const auto blend = [](std::uint64_t word) {
        Frame f;

        f.set(kBlend, word);
        return f.blend();
    };

    CHECK(blend(kAdded) == OPENRAC_BLEND_ADD);
    CHECK(blend(alpha_reg(2, 0, 0, 1)) == OPENRAC_BLEND_SUBTRACT);
    CHECK(blend(alpha_reg(2, 1, 0, 1)) == OPENRAC_BLEND_MULTIPLY);
    CHECK(blend(alpha_reg(0, 1, 0, 1)) == -1);
    CHECK(blend(alpha_reg(0, 2, 2, 1, 0x80)) == -1);
    CHECK(blend(kAdded | 3) == -1);
}

// A blend followed by something not seen, a quad with a blend of its own, another list, or the end
// of DrawFrame is not the box's; a setting seen or a strip in between changes nothing.
void test_a_blend_holds_until_something_unseen() {
    Frame f;

    CHECK(f.blend() == -1);
    f.set(kBlend, kAdded);
    f.set(kTests, 0);
    CHECK(f.blend() == OPENRAC_BLEND_ADD);
    rac3_effect_state_advance(&f.state, kList, f.at, f.at + 16);
    f.at += 16;
    CHECK(f.blend() == OPENRAC_BLEND_ADD);
    CHECK(rac3_effect_fill_blend(&f.state, kList + 4, f.at) == -1);
    f.at += 16;
    CHECK(f.blend() == -1);
    f.set(kTests, 0);
    CHECK(f.blend() == -1);
    f.set(kBlend, kAdded);
    rac3_effect_state_quad(&f.state);
    CHECK(f.blend() == -1);
    f.set(kBlend, kAdded);
    rac3_effect_state_close(&f.state);
    CHECK(f.blend() == -1);
}

// A target that keeps a colour, part of one or another format, or an alpha forced on, changes what
// is written; one that keeps the alpha alone does not.
void test_the_target_must_take_the_whole_colour() {
    const auto blend = [](int name, std::uint64_t word) {
        Frame f;

        f.set(name, word);
        f.set(kBlend, kAdded);
        return f.blend();
    };

    CHECK(blend(kForcedAlpha, 0) == OPENRAC_BLEND_ADD);
    CHECK(blend(kForcedAlpha, 1) == -1);
    CHECK(blend(kTarget, 0) == OPENRAC_BLEND_ADD);
    CHECK(blend(kTarget, std::uint64_t{0xFF000000} << 32) == OPENRAC_BLEND_ADD);
    CHECK(blend(kTarget, std::uint64_t{0x000000FF} << 32) == -1);
    CHECK(blend(kTarget, std::uint64_t{0x0F} << 32) == -1);
    CHECK(blend(kTarget, std::uint64_t{2} << 24) == -1);
}

}  // namespace

// Runs each test in turn.
int main() {
    test_a_blend_set_right_before_the_box();
    test_a_blend_holds_until_something_unseen();
    test_the_target_must_take_the_whole_colour();

    return openrac::test::result();
}
