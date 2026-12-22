// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Each game's draw_distance.tsv reads without errors, and the reader skips comments and names the
// rows it leaves out.
// The expected values are rows of the games' lists, and the classes and errors of the text given.
#include <string_view>

#include "draw_distance_lists.h"
#include "game/common/draw_distance_list.h"
#include "tests/check.h"

namespace {
using openrac::host::DrawDistanceList;

// Each game's list reads with no errors and holds the classes named in it.
void games_lists_read() {
    const DrawDistanceList rac1{openrac::host::kRac1DrawDistanceList};

    CHECK(rac1.errors().empty());
    CHECK(rac1.has(1161));  // Pokitaru's backdrop
    CHECK(!rac1.has(0));

    const DrawDistanceList rac2{openrac::host::kRac2DrawDistanceList};

    CHECK(rac2.errors().empty());
    CHECK(rac2.has(2198));  // an Electrolyzer board's controller
    CHECK(rac2.has(3927));  // Grelbin's Arctic Leviathan
    CHECK(rac2.has(4304));  // Grelbin's Y.E.T.I.

    const DrawDistanceList rac2_ties{openrac::host::kRac2DrawDistanceTies};

    CHECK(rac2_ties.errors().empty());
    CHECK(rac2_ties.has(2924));  // the arenas' trap bases
}

// Only the well-formed rows give classes, sorted and once each, and the others count as errors.
void rows_that_do_not_fit_are_named() {
    const DrawDistanceList list{"# a comment\n"
                                "\n"
                                "12\tany\tname\treason\r\n"
                                "7\tany\tname\treason\n"
                                "x\tany\tname\treason\n"
                                "8\tany\tname\n"
                                "9\tany\t\treason\n"
                                "7\tany\tname\treason\n"};
    CHECK(list.classes().size() == 2);
    CHECK(list.classes()[0] == 7 && list.classes()[1] == 12);
    CHECK(list.errors().size() == 4);
}

// Each row left out is named by its line and why, in the reader's own words.
void test_errors_name_the_line_and_the_reason() {
    const DrawDistanceList list{"# a comment\n"
                                "x\tany\tname\treason\n"
                                "8\tany\tname\n"
                                "9\tany\t\treason\n"
                                "7\tany\tname\treason\n"
                                "7\tany\tname\treason\n"};
    CHECK(list.errors().size() == 4);
    // Lines 2 and 3: not a class number, three fields; 4: an empty name; 6: 7 again.
    CHECK(list.errors()[0] == "line 2: needs class, levels, name, reason");
    CHECK(list.errors()[1] == "line 3: needs class, levels, name, reason");
    CHECK(list.errors()[2] == "line 4: an empty field");
    CHECK(list.errors()[3] == "line 6: class 7 is listed twice");
}

// A class must be a whole number of 0 or more with nothing around it, and a row exactly four
// fields; the last line needs no line end.
void test_a_class_is_a_bare_whole_number() {
    const DrawDistanceList list{"+3\ta\tb\tc\n"
                                "-3\ta\tb\tc\n"
                                "3 \ta\tb\tc\n"
                                "4\ta\tb\tc\td\n"
                                "0\ta\tb\tc\n"
                                "5\ta\tb\tc"};
    CHECK(list.errors().size() == 4);
    CHECK(list.classes().size() == 2);
    CHECK(list.has(0) && list.has(5) && !list.has(3) && !list.has(4));
}

// An empty list has no classes and no errors.
void test_an_empty_list_is_empty() {
    const DrawDistanceList list{""};

    CHECK(list.classes().empty() && list.errors().empty());
}

}  // namespace

int main() {
    games_lists_read();
    rows_that_do_not_fit_are_named();
    test_errors_name_the_line_and_the_reason();
    test_a_class_is_a_bare_whole_number();
    test_an_empty_list_is_empty();

    return openrac::test::result();
}
