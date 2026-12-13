// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The launcher's colours for the drawer (game/common/ui_colors.h): what OPENRAC_UI_COLORS sets, as
// the launcher writes it (launcher/core/src/theme.rs), and what it leaves at the launcher's own.

#include "check.h"
#include "game/common/ui_colors.h"

namespace {

using namespace openrac::ui_colors;

// Checks that the launcher's colour string sets the colours it names and leaves the rest alone.
void test_reads_the_launchers_colours() {
    const Colors own;

    CHECK(own.panel == rgba(0x24, 0x22, 0x1e));
    const Colors nord = parse("panel=#3b4252,line=#d8dee938,amber=#FFD23F");

    CHECK(nord.panel == rgba(0x3b, 0x42, 0x52));
    CHECK(nord.line == rgba(0xd8, 0xde, 0xe9, 0x38));
    CHECK(nord.amber == rgba(0xff, 0xd2, 0x3f));
    CHECK(nord.text == own.text);  // left as it was
    // What it cannot read keeps the launcher's own: a name it does not know, a value that is not
    // a colour, a pair without a value.
    const Colors odd = parse("glow=#ffffff,panel=red,text=#12345,soft,dim=#12345678,,");

    CHECK(odd.panel == own.panel && odd.text == own.text && odd.soft == own.soft);
    CHECK(odd.dim == rgba(0x12, 0x34, 0x56, 0x78));
    CHECK(parse("").panel == own.panel);
    // A game's accent: its bar's stripes and ink, apart from the deeper ink of the same prefix.
    const Colors rac3 =
        parse("bar-stripe=#efcc4d,bar-stripe-alt=#d7ac27,bar-ink=#2a2000,bar-ink-deep=#1c1500");
    CHECK(
        rac3.bar_stripe == rgba(0xef, 0xcc, 0x4d) && rac3.bar_stripe_alt == rgba(0xd7, 0xac, 0x27)
    );
    CHECK(rac3.bar_label == rgba(0x2a, 0x20, 0x00) && rac3.bar_ink == rgba(0x1c, 0x15, 0x00));
}

// Checks that mix blends between two colours, stops at the far end, and fade scales the alpha.
void test_mixes_and_fades() {
    const Color black = rgba(0, 0, 0);
    const Color white = rgba(255, 255, 255);

    // 255 halfway is 127.5, rounded up to 128; a weight past 1 stops at the far colour.
    CHECK(mix(black, white, 0.0f) == black);
    CHECK(mix(black, white, 1.0f) == white);
    CHECK(mix(black, white, 0.5f) == rgba(128, 128, 128));
    CHECK(mix(black, white, 9.0f) == white);
    CHECK(fade(white, 0.5f) == rgba(255, 255, 255, 128));
    CHECK(fade(white, 0.0f) == rgba(255, 255, 255, 0));
}

// A name given twice takes its last colour.
void test_the_last_pair_for_a_name_wins() {
    CHECK(parse("panel=#000000,panel=#ffffff").panel == rgba(255, 255, 255));
}

// A colour is '#' and three or four pairs of hex digits, either case; anything else, or a name
// with a space before it (pinned as found: names are not trimmed), keeps the launcher's own.
void test_a_colour_is_hex_pairs_only() {
    const Colors own;

    CHECK(parse("panel=#ABCDEF").panel == rgba(0xab, 0xcd, 0xef));
    CHECK(parse("panel=#00000000").panel == rgba(0, 0, 0, 0));
    CHECK(parse("panel=#gg0000").panel == own.panel);
    CHECK(parse("panel=#-10000").panel == own.panel);
    CHECK(parse("panel=").panel == own.panel);
    CHECK(parse("panel=000000").panel == own.panel);
    CHECK(parse(" panel=#000000").panel == own.panel);
}

// mix clamps its weight below 0 and rounds each channel half away from zero (std::lround), alpha
// included.
void test_mix_clamps_and_rounds() {
    const Color clear = rgba(0, 0, 0, 0);
    const Color white = rgba(255, 255, 255);

    CHECK(mix(clear, white, -2.0f) == clear);
    // 255 * 0.25 = 63.75, rounded to 64.
    CHECK(mix(clear, white, 0.25f) == rgba(64, 64, 64, 64));
    // 3 * 0.5 = 1.5, rounded to 2.
    CHECK(mix(clear, rgba(3, 3, 3, 3), 0.5f) == rgba(2, 2, 2, 2));
}

// fade clamps its weight above 1, rounds the alpha half away from zero and keeps the colour.
void test_fade_clamps_and_rounds() {
    // 0x81 = 129: halved, 64.5, rounded to 65.
    CHECK(fade(rgba(10, 20, 30, 0x81), 0.5f) == rgba(10, 20, 30, 65));
    CHECK(fade(rgba(10, 20, 30, 0x81), 3.0f) == rgba(10, 20, 30, 0x81));
    CHECK(fade(rgba(10, 20, 30, 0x81), -1.0f) == rgba(10, 20, 30, 0));
}

}  // namespace

int main() {
    test_reads_the_launchers_colours();
    test_mixes_and_fades();
    test_the_last_pair_for_a_name_wins();
    test_a_colour_is_hex_pairs_only();
    test_mix_clamps_and_rounds();
    test_fade_clamps_and_rounds();

    return openrac::test::result();
}
