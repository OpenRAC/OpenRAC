// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests program::PresenceLine (game/common/program/presence_line.h): which of a game's lines for
// the launcher's Discord presence is said. The expected values follow from the rule its header
// states: a changed line, once it has lasted kSettleFrames.

#include <optional>
#include <string>
#include <string_view>

#include "game/common/program/presence_line.h"
#include "tests/check.h"

namespace {

using openrac::program::PresenceLine;

// Gives `line` to `shown` for `frames` frames. Returns what was said last in them, or nothing.
std::optional<std::string> give(PresenceLine& shown, std::string_view line, int frames) {
    std::optional<std::string> said;

    // Each frame's answer; only one of them can say a line that stays the same.
    for (int n = 0; n < frames; ++n) {
        // A frame that says nothing has no answer to keep.
        if (const std::optional<std::string> now = shown.next(line)) {
            CHECK(!said);
            said = now;
        }
    }

    return said;
}

// A line is said once, on the frame it has lasted long enough.
void test_a_line_that_lasts_is_said_once() {
    PresenceLine shown;

    CHECK(!give(shown, "a", PresenceLine::kSettleFrames - 1));
    CHECK(shown.next("a") == "a");
    CHECK(!give(shown, "a", 2 * PresenceLine::kSettleFrames));
}

// A line passed through, and the return to the one said, say nothing.
void test_a_line_that_does_not_last_is_not_said() {
    PresenceLine shown;

    CHECK(give(shown, "a", PresenceLine::kSettleFrames) == "a");
    CHECK(!give(shown, "b", PresenceLine::kSettleFrames - 1));
    CHECK(!give(shown, "a", 2 * PresenceLine::kSettleFrames));
}

// An empty line says nothing at the start, and ends a line that was said.
void test_an_empty_line_ends_what_was_said() {
    PresenceLine shown;

    CHECK(!give(shown, "", 2 * PresenceLine::kSettleFrames));
    CHECK(give(shown, "a", PresenceLine::kSettleFrames) == "a");
    CHECK(give(shown, "", PresenceLine::kSettleFrames) == "");
}

}  // namespace

int main() {
    test_a_line_that_lasts_is_said_once();
    test_a_line_that_does_not_last_is_not_said();
    test_an_empty_line_ends_what_was_said();
    return openrac::test::result();
}
