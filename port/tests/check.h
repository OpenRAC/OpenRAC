// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The port's test harness: CHECK records a failure and goes on; a test
// program returns openrac::test::result() from main, so CTest sees the failures.

#pragma once

#include <cstdio>

namespace openrac::test {

// Returns the count of failed checks so far, which CHECK adds to through the reference.
inline int& failures() {
    static int count = 0;

    return count;
}

// Returns the test program's exit code: 0 when every check passed, 1 after printing the count.
inline int result() {
    // Any failed check fails the whole program, so CTest marks it failed.
    if (failures() != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures());
        return 1;
    }

    return 0;
}

}  // namespace openrac::test

// Records a failure with its file, line and condition when `cond` is false, and carries on.
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++openrac::test::failures();                                                           \
        }                                                                                          \
    } while (0)
