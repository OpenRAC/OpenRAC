// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pad's buttons as the player's device has them (game/common/button_labels.h, mod interface
// 1.31): the game's icons on a PlayStation pad, letters on the others, the bound keys on the
// keyboard and mouse, and the overlay's text with its button tokens. The expected labels are the
// names each pad maker prints on its buttons and the font's tokens of openrac_mod.h.

#include <cstring>
#include <string>

#include "button_labels.h"
#include "check.h"
#include "openrac/openrac_mod.h"

namespace bl = openrac::button_labels;

namespace {

// Returns the key names a mod could paint: keys on Cross, Square and Circle, and both sticks.
bl::KeyNames vendor_keys() {
    bl::KeyNames k;

    k[0] = "Space";   // Cross
    k[1] = "KeyF";    // Square
    k[3] = "Escape";  // Circle
    k[8] = "WASD";    // the left stick
    k[9] = "Mouse";   // the right stick

    return k;
}

// Checks that a PlayStation pad, or none, gets the font's icons and the shoulders' names.
void playstation() {
    const bl::Device d;  // no pad connected, or a PlayStation one
    int kind = 0;

    CHECK(bl::label(OPENRAC_PAD_SQUARE, d, {}, kind) == OPENRAC_UI_SQUARE);
    CHECK(kind == OPENRAC_BUTTONS_PLAYSTATION);
    CHECK(bl::label(OPENRAC_PAD_CROSS, d, {}, kind) == OPENRAC_UI_CROSS);
    CHECK(bl::label(OPENRAC_PAD_R2, d, {}, kind) == OPENRAC_UI_R2);
    CHECK(bl::label(OPENRAC_PAD_L3, d, {}, kind) == OPENRAC_UI_LEFT_STICK);
    CHECK(bl::label(OPENRAC_PAD_START, d, {}, kind) == "START");
    // The keys a mod painted are the keyboard's only.
    CHECK(bl::label(OPENRAC_PAD_SQUARE, d, vendor_keys(), kind) == OPENRAC_UI_SQUARE);
    // The face buttons stay the font's icons; the shoulders are named.
    CHECK(bl::overlay_text(OPENRAC_UI_SQUARE " Buy all", d, {}) == "\x13 Buy all");
    CHECK(bl::overlay_text(OPENRAC_UI_L1 "/" OPENRAC_UI_R1, d, {}) == "L1/R1");
}

// Checks that a lettered pad gets its maker's letters, by the place of each button.
void letters() {
    bl::Device d;

    d.pad = bl::Pad::Xbox;
    int kind = 0;

    CHECK(bl::label(OPENRAC_PAD_SQUARE, d, {}, kind) == "X" && kind == OPENRAC_BUTTONS_LETTERS);
    CHECK(bl::label(OPENRAC_PAD_CROSS, d, {}, kind) == "A");
    CHECK(bl::label(OPENRAC_PAD_TRIANGLE, d, {}, kind) == "Y");
    CHECK(bl::label(OPENRAC_PAD_CIRCLE, d, {}, kind) == "B");
    CHECK(bl::label(OPENRAC_PAD_L2, d, {}, kind) == "LT");
    CHECK(bl::overlay_text(OPENRAC_UI_SQUARE " Buy all", d, {}) == "X Buy all");
    // A Nintendo pad by place: the bottom button is its B.
    d.pad = bl::Pad::Nintendo;
    CHECK(bl::label(OPENRAC_PAD_CROSS, d, {}, kind) == "B");
    CHECK(bl::label(OPENRAC_PAD_SQUARE, d, {}, kind) == "Y");
}

// Checks that the keyboard gets the bound key's name, and the game's icon where no key is bound.
void keys() {
    bl::Device d;

    d.keys = true;
    d.pad = bl::Pad::Xbox;  // the keyboard is in use, whatever pad is connected
    int kind = 0;

    CHECK(bl::label(OPENRAC_PAD_SQUARE, d, vendor_keys(), kind) == "F");
    CHECK(kind == OPENRAC_BUTTONS_KEYS);
    CHECK(bl::label(OPENRAC_PAD_CROSS, d, vendor_keys(), kind) == "SPACE");
    CHECK(bl::label(OPENRAC_PAD_L3, d, vendor_keys(), kind) == "WASD");
    CHECK(bl::label(OPENRAC_PAD_R3, d, vendor_keys(), kind) == "MOUSE");
    // No key on the icon (none presses it here, or the prompts are off): the game's own icon.
    CHECK(bl::label(OPENRAC_PAD_TRIANGLE, d, vendor_keys(), kind) == OPENRAC_UI_TRIANGLE);
    CHECK(kind == OPENRAC_BUTTONS_PLAYSTATION);
    CHECK(bl::overlay_text(OPENRAC_UI_SQUARE " Buy all", d, vendor_keys()) == "[F] Buy all");
}

// Checks that no button, two buttons or a value past the pad's give no label.
void not_a_button() {
    const bl::Device d;
    int kind = 0;

    CHECK(bl::label(0, d, {}, kind).empty() && kind == OPENRAC_HOOK_UNKNOWN);
    CHECK(bl::label(OPENRAC_PAD_CROSS | OPENRAC_PAD_SQUARE, d, {}, kind).empty());
    CHECK(kind == OPENRAC_HOOK_UNKNOWN);
    CHECK(bl::label(0x10000u, d, {}, kind).empty() && kind == OPENRAC_HOOK_UNKNOWN);
}

// Checks the C form: the stored device and key names, a label cut to its buffer, and bad buffers.
void into() {
    bl::set_device({true, bl::Pad::PlayStation});
    bl::set_key_names(vendor_keys());
    char out[8];

    CHECK(bl::label_into(OPENRAC_PAD_SQUARE, out, sizeof out) == OPENRAC_BUTTONS_KEYS);
    CHECK(std::strcmp(out, "F") == 0);
    char small[3];

    CHECK(bl::label_into(OPENRAC_PAD_CROSS, small, sizeof small) == OPENRAC_BUTTONS_KEYS);
    CHECK(std::strcmp(small, "SP") == 0);  // cut to fit
    CHECK(bl::label_into(OPENRAC_PAD_CROSS, nullptr, 8) == OPENRAC_HOOK_UNKNOWN);
    CHECK(bl::label_into(0, out, sizeof out) == OPENRAC_HOOK_UNKNOWN && out[0] == '\0');
    CHECK(bl::overlay_text(OPENRAC_UI_SQUARE " Buy all") == "[F] Buy all");
    CHECK(bl::overlay_text("No tokens") == "No tokens");
    bl::set_device({});
    bl::set_key_names({});
    CHECK(bl::label_into(OPENRAC_PAD_SQUARE, out, sizeof out) == OPENRAC_BUTTONS_PLAYSTATION);
    CHECK(std::strcmp(out, OPENRAC_UI_SQUARE) == 0);
}

// The device stored is the one device() returns.
void test_the_device_is_stored() {
    bl::set_device({true, bl::Pad::Nintendo});
    const bl::Device d = bl::device();

    CHECK(d.keys && d.pad == bl::Pad::Nintendo);
    bl::set_device({});
    CHECK(!bl::device().keys && bl::device().pad == bl::Pad::PlayStation);
}

// A key's two-line icon label is one line in a button's label ("NUM\n4" from key_labels.h's
// icon_label), and a button with no icon cell keeps the PlayStation name on the keyboard.
void test_key_labels_on_one_line() {
    bl::Device d;

    d.keys = true;
    bl::KeyNames k;

    k[0] = "Numpad4";  // Cross
    int kind = 0;

    CHECK(bl::label(OPENRAC_PAD_CROSS, d, k, kind) == "NUM 4" && kind == OPENRAC_BUTTONS_KEYS);
    CHECK(bl::label(OPENRAC_PAD_START, d, k, kind) == "START");
    CHECK(kind == OPENRAC_BUTTONS_PLAYSTATION);
    // An unbound face icon stays the font's token in the overlay's text, a shoulder its name.
    CHECK(bl::overlay_text(OPENRAC_UI_TRIANGLE OPENRAC_UI_L2, d, k) == "\x12L2");
}

// The tokens are 0x10 to 0x19 (OPENRAC_UI_CROSS to OPENRAC_UI_RIGHT_STICK); the bytes beside
// them are text, and a lettered pad's shoulder is its letter in the overlay's text.
void test_token_ends() {
    CHECK(!bl::has_token("\x0f") && !bl::has_token("\x1a") && !bl::has_token(""));
    CHECK(bl::has_token("a\x10") && bl::has_token("\x19"));
    bl::Device d;

    d.pad = bl::Pad::Xbox;
    CHECK(bl::overlay_text("\x0f" OPENRAC_UI_R1 "\x1a", d, {}) == "\x0fRB\x1a");
    CHECK(bl::overlay_text(OPENRAC_UI_RIGHT_STICK, d, {}) == "RS");
}

// A one-byte buffer holds only the closing NUL; the kind is still returned.
void test_label_into_a_one_byte_buffer() {
    bl::set_device({});
    bl::set_key_names({});
    char one[1] = {'x'};

    CHECK(bl::label_into(OPENRAC_PAD_START, one, sizeof one) == OPENRAC_BUTTONS_PLAYSTATION);
    CHECK(one[0] == '\0');
    CHECK(bl::label_into(OPENRAC_PAD_START, one, 0) == OPENRAC_HOOK_UNKNOWN);
}

}  // namespace

int main() {
    test_the_device_is_stored();
    test_key_labels_on_one_line();
    test_token_ends();
    test_label_into_a_one_byte_buffer();
    playstation();
    letters();
    keys();
    not_a_button();
    into();

    return openrac::test::result();
}
