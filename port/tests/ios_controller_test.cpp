// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The iOS launcher's controller input (ios/controller_input.h): a button held when the launcher
// opens presses nothing, presses and releases are edges, and a pause releases every button. The
// expected values are the button bits the test itself sets.
#include "ios/controller_input.h"
#include "tests/check.h"

int main() {
    openrac::ios::ControllerInput input;
    // The launcher's button bits, by their place in ios/controller.mm's list: accept and right.
    constexpr uint32_t kAccept = 1u << 4;
    constexpr uint32_t kRight = 1u << 3;

    // Opening the launcher with Cross held must not start a game.
    CHECK(input.update(kAccept, true).down == 0);
    CHECK(input.update(kAccept, true).down == 0);
    input.update(0, true);
    CHECK(input.update(kAccept, true).down == kAccept);
    CHECK(input.update(kAccept, true).down == 0);
    CHECK(input.update(0, true).up == kAccept);
    // D-pad, stick and multiple controllers are merged before edge detection.
    CHECK(input.update(kRight, true).down == kRight);
    CHECK(input.update(kRight, true).up == 0);
    CHECK(input.update(0, true).up == kRight);  // Includes controller disconnection.
    // A system dialog/background transition releases the JavaScript repeat immediately.
    input.update(kRight, true);
    CHECK(input.update(kRight | kAccept, false).up == kRight);
    CHECK(input.update(kRight | kAccept, true).down == 0);
    CHECK(input.update(kRight | kAccept, true).down == 0);
    input.update(0, true);
    CHECK(input.update(kAccept, true).down == kAccept);

    return openrac::test::result();
}
