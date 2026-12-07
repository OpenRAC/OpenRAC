// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/tfrag_light.rs
// (module ps2) and moby_anim.rs (ftoi): ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The PS2's float arithmetic on bit patterns (ps2_float.h, which says what is modelled): the
// functions too large to inline there.

#include "common/ps2_float.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace openrac::ps2 {

namespace {

// Returns the integer square root of `n`, rounded down.
u64 isqrt(u64 n) {
    // A double's root can be a little off for large `n`; the two loops correct it.
    auto r = static_cast<u64>(std::sqrt(static_cast<double>(n)));

    // Too large: step down until r squared fits.
    while (r * r > n) {
        --r;
    }

    // Too small: step up while the next root still fits.
    while ((r + 1) * (r + 1) <= n) {
        ++r;
    }

    return r;
}

// Returns a key that orders bit patterns as their values: sign and magnitude become one signed
// number, so -0 and +0 compare equal.
s64 order_key(u32 x) {
    // A negative pattern's magnitude becomes a negative key.
    return (x & kSign) != 0 ? -static_cast<s64>(x & kMax) : static_cast<s64>(x);
}

using detail::exponent;
using detail::mantissa;
using detail::pack;

}  // namespace

u32 div(u32 a, u32 b) {
    const u32 sign = (a ^ b) & kSign;

    // Division by zero gives the largest magnitude of the quotient's sign (documented).
    if (exponent(b) == 0) {
        return sign | kMax;
    }

    // Zero divided by anything else is a signed zero.
    if (exponent(a) == 0) {
        return sign;
    }

    const u64 q = (mantissa(a) << 24) / mantissa(b);  // in [2^23, 2^25)

    // Bit 23 of `q` is worth 2^(ea - eb - 1), as `a` was shifted by 24, not 23; 127 is the bias.
    return pack(sign, q, exponent(a) - exponent(b) + 127 - 1);
}

u32 sqrt(u32 x) {
    // The root of zero is +0.
    if (exponent(x) == 0) {
        return 0;
    }

    // An odd exponent moves one bit into the mantissa so the halved exponent is whole; `odd` is 0
    // or 1 for negative exponents too. The 23 extra bits keep the root's 24 significant bits.
    const int e = exponent(x) - 127;
    const int odd = ((e % 2) + 2) % 2;
    const u64 r = isqrt(mantissa(x) << (23 + odd));  // in [2^23, 2^24)

    return pack(0, r, (e - odd) / 2 + 127);
}

u32 itof12(s32 i) {
    // Zero has no top bit for pack(); it is +0.
    if (i == 0) {
        return 0;
    }

    // The magnitude goes through 64 bits so the most negative s32 has one too.
    const u64 magnitude =
        i < 0 ? u64{0} - static_cast<u64>(static_cast<s64>(i)) : static_cast<u64>(i);

    // Bit 23 of the magnitude is worth 2^(23 - 12): 12 fraction bits, biased by 127.
    return pack(i < 0 ? kSign : 0, magnitude, 127 + 23 - 12);
}

u32 itof0(s32 i) {
    // Zero has no top bit for pack(); it is +0.
    if (i == 0) {
        return 0;
    }

    // The magnitude goes through 64 bits so the most negative s32 has one too.
    const u64 magnitude =
        i < 0 ? u64{0} - static_cast<u64>(static_cast<s64>(i)) : static_cast<u64>(i);

    // Bit 23 of the magnitude is worth 2^23, biased by 127.
    return pack(i < 0 ? kSign : 0, magnitude, 127 + 23);
}

f32 to_host(u32 x) {
    // Exponent 255 is an ordinary number on the console (documented); the host would read it as
    // infinity or NaN, so it becomes the largest float of its sign.
    if (exponent(x) == 0xff) {
        return (x & kSign) != 0 ? -std::numeric_limits<f32>::max()
                                : std::numeric_limits<f32>::max();
    }

    return std::bit_cast<f32>(x);
}

u32 max(u32 a, u32 b) {
    // On equal keys the first operand is kept.
    return order_key(b) > order_key(a) ? b : a;
}

u32 min(u32 a, u32 b) {
    // On equal keys the first operand is kept.
    return order_key(b) < order_key(a) ? b : a;
}

s32 ftoi(u32 x, int n) {
    const int e = exponent(x);

    // Exponent 0 is zero (documented).
    if (e == 0) {
        return 0;
    }

    const bool negative = (x & kSign) != 0;

    // Exponent 255 is a number far past the s32 range, so it saturates; the host cannot multiply it
    // as a float.
    if (e == 255) {
        return negative ? std::numeric_limits<s32>::min() : std::numeric_limits<s32>::max();
    }

    // The magnitude times 2^n, exact in a double, truncated toward zero.
    double v = std::trunc(static_cast<double>(to_float(x & ~kSign)) * std::ldexp(1.0, n));

    // The sign goes back on after truncation, so negative values also truncate toward zero.
    if (negative) {
        v = -v;
    }

    // Values past the s32 range saturate, as the VU's ftoi does (documented).
    v = std::clamp(
        v,
        static_cast<double>(std::numeric_limits<s32>::min()),
        static_cast<double>(std::numeric_limits<s32>::max())
    );

    return static_cast<s32>(v);
}

}  // namespace openrac::ps2
