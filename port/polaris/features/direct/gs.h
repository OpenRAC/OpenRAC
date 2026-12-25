// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The graphics chip's words the games name a texture and its state by, as fields. The layouts are
// the chip's public documentation (the GS register map), as every PS2 emulator and homebrew SDK
// also describes them; no Sony SDK headers were used.
//
// This is a vocabulary for the records the games' data gives, not a model of the chip: the texture
// pool (texture_pool.h) treats a texture's base as a name, never as an address in a 4 MB memory.

#pragma once

#include <cstdint>

namespace openrac::renderer::gs {

// The width of a register value.
using u64 = std::uint64_t;

// Returns `count` bits of `value` from bit `first` up.
constexpr std::uint32_t bits(u64 value, int first, int count) {
    return static_cast<std::uint32_t>((value >> first) & ((u64{1} << count) - 1));
}

// ---- Pixel storage formats (TEX0.PSM) ----
enum Psm : std::uint8_t {
    kPsmct32 = 0x00,
    kPsmct24 = 0x01,
    kPsmct16 = 0x02,
    kPsmct16s = 0x0A,
    kPsmt8 = 0x13,
    kPsmt4 = 0x14,
    kPsmt8h = 0x1B,   // 8-bit index in bits 24-31 of a 32-bit pixel
    kPsmt4hl = 0x24,  // 4-bit index in bits 24-27
    kPsmt4hh = 0x2C,  // 4-bit index in bits 28-31
    kPsmz32 = 0x30,
    kPsmz24 = 0x31,
    kPsmz16 = 0x32,
    kPsmz16s = 0x3A,
};

// Bits per pixel of a format, 0 if unknown.
constexpr int bits_per_pixel(std::uint8_t psm) {
    // The size a pixel takes in memory: the 8H and 4H formats sit inside 32-bit pixels
    // (documented).
    switch (psm) {
        case kPsmct32:
        case kPsmct24:
        case kPsmt8h:
        case kPsmt4hl:
        case kPsmt4hh:
        case kPsmz32:
        case kPsmz24:
            return 32;
        case kPsmct16:
        case kPsmct16s:
        case kPsmz16:
        case kPsmz16s:
            return 16;
        case kPsmt8:
            return 8;
        case kPsmt4:
            return 4;
        default:
            return 0;
    }
}

// ---- Drawing words ----

// Texture function (TEX0.TFX).
enum class Tfx : std::uint8_t {
    Modulate = 0,
    Decal = 1,
    Highlight = 2,
    Highlight2 = 3
};

// TEX0: where a texture is, its format and size, and its CLUT (documented).
struct Tex0 {
    std::uint32_t tbp0;  // Base, in 256-byte blocks.
    std::uint32_t tbw;   // Buffer width, in 64-pixel units.
    std::uint8_t psm;    // Pixel storage format.
    std::uint32_t tw;    // Log2 width.
    std::uint32_t th;    // Log2 height.
    bool tcc;            // Take alpha from the texture.
    Tfx tfx;             // Texture function.
    std::uint32_t cbp;   // CLUT base, in blocks.
    std::uint8_t cpsm;   // CLUT format: PSMCT32 or PSMCT16(S).
    bool csm;            // CLUT storage: false CSM1, true CSM2.
    std::uint32_t csa;   // CLUT entry offset, in 16-entry units.
    std::uint32_t cld;   // CLUT buffer load control.

    // Decodes the register's value.
    static Tex0 decode(u64 v) {
        return {
            bits(v, 0, 14),
            bits(v, 14, 6),
            static_cast<std::uint8_t>(bits(v, 20, 6)),
            bits(v, 26, 4),
            bits(v, 30, 4),
            bits(v, 34, 1) != 0,
            static_cast<Tfx>(bits(v, 35, 2)),
            bits(v, 37, 14),
            static_cast<std::uint8_t>(bits(v, 51, 4)),
            bits(v, 55, 1) != 0,
            bits(v, 56, 5),
            bits(v, 61, 3)
        };
    }

    // Returns the width in texels.
    [[nodiscard]] int width() const { return 1 << tw; }

    // Returns the height in texels.
    [[nodiscard]] int height() const { return 1 << th; }
};

// Wrap modes (CLAMP.WMS/WMT).
enum class Wrap : std::uint8_t {
    Repeat = 0,
    Clamp = 1,
    RegionClamp = 2,
    RegionRepeat = 3
};

// CLAMP: how a texture wraps across and down (documented).
struct Clamp {
    Wrap wms;            // Wrap mode across.
    Wrap wmt;            // Wrap mode down.
    std::uint32_t minu;  // REGION_CLAMP: first column; REGION_REPEAT: the column mask.
    std::uint32_t maxu;  // REGION_CLAMP: last column; REGION_REPEAT: the fixed column bits.
    std::uint32_t minv;  // The same for rows.
    std::uint32_t maxv;  // The same for rows.

    // Decodes the register's value.
    static Clamp decode(u64 v) {
        return {
            static_cast<Wrap>(bits(v, 0, 2)),
            static_cast<Wrap>(bits(v, 2, 2)),
            bits(v, 4, 10),
            bits(v, 14, 10),
            bits(v, 24, 10),
            bits(v, 34, 10)
        };
    }
};

// Blend: Cv = (A - B) * C / 128 + D, where A, B and D pick Cs (the source),
// Cd (the frame buffer) or 0, and C picks As, Ad or FIX.
// ALPHA: the blend formula's selectors (documented).
struct Alpha {
    std::uint8_t a, b, c, d;  // The selectors A, B, C and D of the formula above.
    std::uint8_t fix;         // The fixed alpha C selects with 2.

    // Decodes the register's value.
    static Alpha decode(u64 v) {
        return {
            static_cast<std::uint8_t>(bits(v, 0, 2)),
            static_cast<std::uint8_t>(bits(v, 2, 2)),
            static_cast<std::uint8_t>(bits(v, 4, 2)),
            static_cast<std::uint8_t>(bits(v, 6, 2)),
            static_cast<std::uint8_t>(bits(v, 32, 8))
        };
    }

    bool operator==(const Alpha&) const = default;
};

// TEXA: the alpha given to 16-bit and 24-bit texels (documented).
struct Texa {
    std::uint8_t ta0;  // Alpha of a 24-bit texel, and of a 16-bit one with A = 0.
    bool aem;          // A black texel (RGB 0) is transparent.
    std::uint8_t ta1;  // Alpha of a 16-bit texel with A = 1.

    // Decodes the register's value.
    static Texa decode(u64 v) {
        return {
            static_cast<std::uint8_t>(bits(v, 0, 8)),
            bits(v, 15, 1) != 0,
            static_cast<std::uint8_t>(bits(v, 32, 8))
        };
    }

    bool operator==(const Texa&) const = default;
};

}  // namespace openrac::renderer::gs
