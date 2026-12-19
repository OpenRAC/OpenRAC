// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The session a play the launcher started (platform/launcher_session.h): what OPENRAC_SESSION may
// hold, and the lines the launcher reads (launcher/core/src/session.rs reads the same form).
#include "platform/launcher_session.h"
#include "tests/check.h"

namespace {

using openrac::platform::launcher_session::line;
using openrac::platform::launcher_session::parse;

// Checks that an id and a protocol are read from the launcher's form.
void test_parse() {
    const auto session = parse("a1B2c3:1");

    CHECK(session.has_value());
    CHECK(session->id == "a1B2c3");
    CHECK(session->protocol == 1);
    CHECK(parse("x:12")->protocol == 12);
}

// Checks that values the launcher never writes are no session.
void test_refused() {
    CHECK(!parse("").has_value());
    CHECK(!parse("abc").has_value());
    CHECK(!parse(":1").has_value());
    CHECK(!parse("abc:").has_value());
    CHECK(!parse("abc:0").has_value());
    CHECK(!parse("abc:-1").has_value());
    CHECK(!parse("abc:1x").has_value());
    // A space or a colon in the id would break the line the launcher splits.
    CHECK(!parse("a b:1").has_value());
    CHECK(!parse("a:b:1").has_value());
    CHECK(!parse(std::string(65, 'a') + ":1").has_value());
}

// Checks the lines the launcher looks for.
void test_line() {
    CHECK(line("shown", "a1") == "openrac-session: shown a1");
    CHECK(line("leaving", "a1") == "openrac-session: leaving a1");
}

}  // namespace

int main() {
    test_parse();
    test_refused();
    test_line();
    return openrac::test::result();
}
