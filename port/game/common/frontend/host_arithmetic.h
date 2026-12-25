// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The host's own floating-point arithmetic, for drawing on the game's thread: that thread rounds
// toward zero as the console did (runtime/ee.cpp), and a picture drawn so differs a little.

#pragma once

#include <cfenv>

namespace openrac::frontend {

// The calling thread computes as the host does until the scope ends.
class HostArithmetic {
public:
    HostArithmetic() {
        std::fegetenv(&m_games);
        std::fesetenv(FE_DFL_ENV);
    }

    ~HostArithmetic() { std::fesetenv(&m_games); }

    HostArithmetic(const HostArithmetic&) = delete;
    HostArithmetic& operator=(const HostArithmetic&) = delete;
    HostArithmetic(HostArithmetic&&) = delete;
    HostArithmetic& operator=(HostArithmetic&&) = delete;

private:
    std::fenv_t m_games{};  // What the thread had.
};

}  // namespace openrac::frontend
