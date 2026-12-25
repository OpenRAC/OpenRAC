// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How vertices make shapes.

#pragma once

#include <cstdint>

namespace openrac::renderer::gpu {

enum class Topology : std::uint8_t {
    Triangles,
    TriangleStrip,
    Lines,
};

// Returns how many triangles `count` vertices make.
[[nodiscard]] std::uint64_t triangles_of(Topology topology, unsigned count);

// Returns how many triangles `count` vertices make.
[[nodiscard]] std::uint64_t triangles_of(Topology topology, unsigned count);

}  // namespace openrac::renderer::gpu
