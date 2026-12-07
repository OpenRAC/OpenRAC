// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Packing of a 32-bit IEEE float into the smaller floats GPUs read: a five-bit exponent with a
// sign bit or none, as in half floats and the B10G11R11 format. Only the packing; nothing here
// unpacks.

#pragma once
#include <bit>
#include <cstdint>

namespace openrac::float_encoding {

// Returns `value` as a float with a five-bit exponent (bias 15) and `mantissa_bits` of mantissa,
// rounded to nearest with ties to even, in the low bits of the result. With `signed_value` the
// sign bit sits above the exponent; without it, a negative value packs as 0. Too large a value
// packs as infinity, too small as zero; NaN stays NaN. Used for half-float metadata and the
// unsigned 11/11/10-bit irradiance channels.
inline std::uint32_t pack_small_float(float value, unsigned mantissa_bits, bool signed_value) {
    // Bit 31 of an IEEE float is its sign; it moves to the bit above the five exponent bits.
    const auto bits = std::bit_cast<std::uint32_t>(value);
    const auto sign = signed_value ? (bits >> 31) << (mantissa_bits + 5) : 0u;

    // A format with no sign bit cannot hold a negative value; it clamps to zero.
    if (!signed_value && (bits >> 31)) {
        return 0;
    }

    // An IEEE float has 8 exponent bits above 23 mantissa bits.
    const unsigned exponent = (bits >> 23) & 255;
    const auto mantissa = bits & 0x7FFFFF;

    // The all-ones exponent is infinity or NaN; it stays so, with a NaN keeping a mantissa bit set.
    if (exponent == 255) {
        return sign | (31u << mantissa_bits) | (mantissa ? 1u << (mantissa_bits - 1) : 0u);
    }

    // Swaps the IEEE bias of 127 for the small float's bias of 15.
    const int reduced_exponent = static_cast<int>(exponent) - 127 + 15;

    // An exponent past the largest finite one (30) packs as infinity.
    if (reduced_exponent >= 31) {
        return sign | (31u << mantissa_bits);
    }

    // The right shift that drops the extra mantissa bits; a value too small for a normal exponent
    // (a denormal) shifts further, by one more for each step below the smallest exponent.
    const unsigned shift = reduced_exponent <= 0
                               ? static_cast<unsigned>(24 - mantissa_bits - reduced_exponent)
                               : 23 - mantissa_bits;

    // Past 24 bits even the hidden leading bit is gone and the value rounds to zero.
    if (shift > 24) {
        return sign;
    }

    // A denormal keeps the IEEE float's hidden leading bit (bit 23) as an explicit one.
    const auto significand = reduced_exponent <= 0 ? mantissa | 0x800000u : mantissa;
    auto rounded = significand >> shift;
    const auto remainder = significand & ((1u << shift) - 1);
    const auto halfway = 1u << (shift - 1);

    // Rounds to nearest; an exact half rounds to the even neighbour.
    if (remainder > halfway || (remainder == halfway && (rounded & 1))) {
        ++rounded;
    }

    // Addition carries a rounded mantissa into the exponent.
    return sign
           | ((reduced_exponent > 0 ? static_cast<unsigned>(reduced_exponent) << mantissa_bits : 0u)
              + rounded);
}

}  // namespace openrac::float_encoding
