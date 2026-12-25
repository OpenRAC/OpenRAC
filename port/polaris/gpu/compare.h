// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which depths pass a depth test.

#pragma once

#include <cstdint>

namespace openrac::renderer::gpu {

// Depth is reversed: nearer is greater.
enum class Compare : std::uint8_t {
    Always,
    Never,
    Less,
    Equal,
    GreaterEqual,
    Greater,
};

}  // namespace openrac::renderer::gpu
