// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/gs_state.rs:
// ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The GS's TEST_1 (alpha and depth test) values the world's draws set, and their alpha references.
// Every world pass has the form "alpha test GEQUAL AREF, AFAIL RGB_ONLY, Z test GEQUAL": a pixel
// with As >= AREF writes its blended colour and Z, one with As < AREF its colour alone.
//
// TEST_1 words, as ReRAC read them from the NTSC-U executable (addresses are
// NTSC-U, SCUS_971.99):
//
//   tfrag, tie (main list), moby, billboard pass 1   0x5360B  AREF 0x60
//       (ResetGsRegisters' table NTSC-U 0x13CFC0; mobys: DrawMobysSetup and
//       the per-moby block NTSC-U 0x1DEDC0)
//   tie, second list (not modelled: every tie is drawn as the main list)
//                                                    0x5340B  AREF 0x40
//   shrub mesh, opaque list                          0x5320B  AREF 0x20
//   shrub mesh, fading list                          0x530CB  AREF 0x0C
//   shrub billboard pass 2: ATST NEVER, RGB_ONLY     0x53001  colour only
//   fading moby (distance fade below 0x80)           0x5308B  AREF 0x08
//   sky gouraud / textured shell                     0x30000 / 0x3180B: ZTST ALWAYS
//   HUD and 2D                                       0x5380B

#pragma once

#include <cstdint>

namespace openrac::renderer::world {

// The GS TEST_1 register's fields (public GS documentation, register 0x47).
struct Test1 {
    bool ate = false;  // alpha test on
    std::uint8_t atst =
        0;  // 0 NEVER, 1 ALWAYS, 2 LESS, 3 LEQUAL, 4 EQUAL, 5 GEQUAL, 6 GREATER, 7 NOTEQUAL
    std::uint8_t aref = 0;   // alpha reference
    std::uint8_t afail = 0;  // 0 KEEP, 1 FB_ONLY, 2 ZB_ONLY, 3 RGB_ONLY
    bool zte = false;        // depth test on
    std::uint8_t ztst = 0;   // 0 NEVER, 1 ALWAYS, 2 GEQUAL, 3 GREATER

    // Splits a TEST_1 value into its fields.
    static constexpr Test1 decode(std::uint64_t v) {
        return Test1{
            (v & 1) != 0,
            static_cast<std::uint8_t>((v >> 1) & 7),
            static_cast<std::uint8_t>((v >> 4) & 0xFF),
            static_cast<std::uint8_t>((v >> 12) & 3),
            ((v >> 16) & 1) != 0,
            static_cast<std::uint8_t>((v >> 17) & 3),
        };
    }

    // True for "As >= AREF writes Z, else colour only" (ATE, GEQUAL,
    // RGB_ONLY, ZTE, ZTST GEQUAL): the form of every world pass.
    [[nodiscard]] constexpr bool is_z_write_split() const {
        return ate && atst == 5 && afail == 3 && zte && ztst == 2;
    }
};

// The TEST_1 values the world's draws set (documented: ReRAC gs_state.rs).
namespace test1 {
inline constexpr std::uint64_t kWorld = 0x5360B;
inline constexpr std::uint64_t kTieSecondList = 0x5340B;
inline constexpr std::uint64_t kShrubFadingList = 0x530CB;
inline constexpr std::uint64_t kMobyFading = 0x5360B + (8 << 4) - 0x600;  // 0x5308B
inline constexpr std::uint64_t kHud = 0x5380B;
}  // namespace test1

// The alpha references of those values.
inline constexpr std::uint8_t kArefWorld = Test1::decode(test1::kWorld).aref;
inline constexpr std::uint8_t kArefShrubFading = Test1::decode(test1::kShrubFadingList).aref;
inline constexpr std::uint8_t kArefMobyFading = Test1::decode(test1::kMobyFading).aref;

}  // namespace openrac::renderer::world
