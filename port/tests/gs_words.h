// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The words the games name a texture, a blend and the tests by, for the renderer tests. The bit
// layouts are the graphics chip's (documented: the GS User's Manual).

#pragma once

#include <cstdint>

#include "polaris/features/direct/gs.h"

namespace openrac::renderer::gs {

// TEX1: how a texture is filtered and how its mip level is picked (documented).
struct Tex1 {
    bool lcm;            // LOD from the formula when false, fixed when true.
    std::uint32_t mxl;   // The highest mip level.
    bool mmag;           // Linear magnification.
    std::uint32_t mmin;  // Minification filter, 0 to 5.

    // Decodes the register's value.
    static Tex1 decode(u64 v) {
        return {bits(v, 0, 1) != 0, bits(v, 2, 3), bits(v, 5, 1) != 0, bits(v, 6, 3)};
    }
};

// The alpha test's compares (TEST.ATST, documented).
enum class AlphaTest : std::uint8_t {
    Never = 0,
    Always = 1,
    Less = 2,
    Lequal = 3,
    Equal = 4,
    Gequal = 5,
    Greater = 6,
    Notequal = 7,
};

// What a pixel that fails the alpha test still writes.
enum class AlphaFail : std::uint8_t {
    Keep = 0,
    FbOnly = 1,
    ZbOnly = 2,
    RgbOnly = 3
};

// The depth test's compares (TEST.ZTST, documented).
enum class DepthTest : std::uint8_t {
    Never = 0,
    Always = 1,
    Gequal = 2,
    Greater = 3
};

// TEST: the alpha, destination alpha and depth tests (documented).
struct Test {
    bool ate;           // Alpha test on.
    AlphaTest atst;     // Alpha test compare.
    std::uint8_t aref;  // Alpha test reference.
    AlphaFail afail;    // What a pixel that fails the alpha test writes.
    bool date;          // Destination alpha test on.
    bool datm;          // Destination alpha test mode.
    bool zte;           // Depth test on.
    DepthTest ztst;     // Depth test compare.

    // Decodes the register's value.
    static Test decode(u64 v) {
        return {
            bits(v, 0, 1) != 0,
            static_cast<AlphaTest>(bits(v, 1, 3)),
            static_cast<std::uint8_t>(bits(v, 4, 8)),
            static_cast<AlphaFail>(bits(v, 12, 2)),
            bits(v, 14, 1) != 0,
            bits(v, 15, 1) != 0,
            bits(v, 16, 1) != 0,
            static_cast<DepthTest>(bits(v, 17, 2))
        };
    }

    bool operator==(const Test&) const = default;
};

// ZBUF: the depth buffer's place and format (documented).
struct Zbuf {
    std::uint32_t zbp;  // Base, in pages of 32 blocks.
    std::uint8_t psm;   // 0 Z32, 1 Z24, 2 Z16, 0xA Z16S (low 4 bits of PSMZ*).
    bool zmsk;          // No depth writes.

    // Decodes the register's value.
    static Zbuf decode(u64 v) {
        return {bits(v, 0, 9), static_cast<std::uint8_t>(bits(v, 24, 4)), bits(v, 32, 1) != 0};
    }
};

}  // namespace openrac::renderer::gs

namespace openrac::test {

namespace gs = openrac::renderer::gs;

// Returns TEX0: the texture's base, width, format and size as powers of two, colour component,
// and its palette's base and format.
// NOLINTNEXTLINE(readability-function-size): one input per field of TEX0, used by many tests
inline std::uint64_t tex0(
    std::uint32_t tbp,
    std::uint32_t tbw,
    std::uint8_t psm,
    std::uint32_t tw,
    std::uint32_t th,
    bool tcc,
    std::uint32_t cbp = 0,
    std::uint8_t cpsm = 0
) {
    return std::uint64_t{tbp} | (std::uint64_t{tbw} << 14) | (std::uint64_t{psm} << 20)
           | (std::uint64_t{tw} << 26) | (std::uint64_t{th} << 30) | (std::uint64_t{tcc} << 34)
           | (std::uint64_t{cbp} << 37) | (std::uint64_t{cpsm} << 51);
}

// Returns TEST: the alpha test, its reference and failure mode, and the depth test, which is on.
inline std::uint64_t test_reg(
    bool ate, gs::AlphaTest atst, std::uint8_t aref, gs::AlphaFail afail, gs::DepthTest ztst
) {
    return std::uint64_t{ate} | (static_cast<std::uint64_t>(atst) << 1) | (std::uint64_t{aref} << 4)
           | (static_cast<std::uint64_t>(afail) << 12) | (std::uint64_t{1} << 16)
           | (static_cast<std::uint64_t>(ztst) << 17);
}

// Returns ALPHA: the blend's inputs A, B, C and D, and the fixed alpha `fix`.
inline std::uint64_t alpha_reg(
    std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint8_t fix = 0
) {
    return std::uint64_t{a} | (std::uint64_t{b} << 2) | (std::uint64_t{c} << 4)
           | (std::uint64_t{d} << 6) | (std::uint64_t{fix} << 32);
}

}  // namespace openrac::test
