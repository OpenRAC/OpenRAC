// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the inverse DCT, written before the refactor that makes its index
// arithmetic explicit. The expected hashes are pinned from a run of the code as it is today
// (conventions 20.4, 24.2), not derived. The transform is in single precision and rounds at the
// end, so a sample whose exact value lies within 0.001 of a half could round either way on
// another compiler: the random blocks leave such samples out of their hash, judged against a
// double precision reference.

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "media/idct.h"
#include "tests/check.h"

using namespace openrac::media;

namespace {

using Block = std::array<std::int32_t, 64>;

// FNV-1a of the four bytes of `v`, continuing from `h`.
std::uint64_t fnv(std::uint64_t h, std::int32_t v) {
    const auto u = static_cast<std::uint32_t>(v);

    // Four bytes, lowest first.
    for (int k = 0; k < 4; ++k) {
        h = (h ^ ((u >> (8 * k)) & 0xFF)) * 0x100000001B3ull;
    }

    return h;
}

// FNV-1a of the samples of `b`, continuing from `h`.
std::uint64_t hash_block(std::uint64_t h, const Block& b) {
    // Every sample in raster order.
    for (const std::int32_t v : b) {
        h = fnv(h, v);
    }

    return h;
}

// f[y][x] = sum over v, u of C(u) C(v) / 4 F[v][u] cos((2x + 1) u pi / 16) cos((2y + 1) v pi / 16).
std::array<double, 64> reference(const Block& in) {
    std::array<double, 64> out{};

    // Each output sample.
    for (int y = 0; y < 8; ++y) {
        // Each sample of the row.
        for (int x = 0; x < 8; ++x) {
            double sum = 0;

            // Each coefficient.
            for (int k = 0; k < 64; ++k) {
                const int v = k / 8;
                const int u = k % 8;
                const double cu = u == 0 ? std::numbers::sqrt2 / 2 : 1;
                const double cv = v == 0 ? std::numbers::sqrt2 / 2 : 1;

                sum += cu * cv / 4 * in[k] * std::cos((2 * x + 1) * u * std::numbers::pi / 16)
                       * std::cos((2 * y + 1) * v * std::numbers::pi / 16);
            }

            out[y * 8 + x] = sum;
        }
    }

    return out;
}

// True when no sample of `in`'s exact transform lies within 0.001 of a half.
bool clear_of_halves(const Block& in) {
    const std::array<double, 64> ref = reference(in);

    // Each sample.
    for (const double v : ref) {
        // A sample near a half.
        if (std::abs(v - std::floor(v) - 0.5) < 0.001) {
            return false;
        }
    }

    return true;
}

// Transforms `b` into the running hash `h`, checking first that no sample lies near a half.
void add(std::uint64_t& h, Block b) {
    CHECK(clear_of_halves(b));
    inverse_dct(b);
    h = hash_block(h, b);
}

// Blocks chosen by hand: DC only, one coefficient at each position, and saturated levels.
void test_chosen_blocks() {
    std::uint64_t h = 0xCBF29CE484222325ull;

    // DC-only blocks.
    for (const std::int32_t dc : {1, -1, 7, 1024, 1025, 2047, -2048}) {
        Block b{};

        b[0] = dc;
        add(h, b);
    }

    // One coefficient at each position, both signs.
    for (int k = 0; k < 64; ++k) {
        // A positive and a negative level.
        for (const std::int32_t level : {99, -41}) {
            Block b{};

            b[k] = level;
            add(h, b);
        }
    }

    // Every coefficient saturated, alternating in sign.
    Block s{};

    // Alternate 2047 and -2048.
    for (int k = 0; k < 64; ++k) {
        s[k] = (k & 1) ? -2048 : 2047;
    }

    add(h, s);
    CHECK(h == 0x0F654C4A762EB6B9ull);
}

// Random sparse blocks, hashed without the samples that lie near a half.
void test_random_blocks() {
    std::uint32_t seed = 12'345;

    // A linear congruential generator.
    auto next = [&seed] {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 16) & 0x7FFF;
    };
    std::uint64_t h = 0xCBF29CE484222325ull;
    int left_out = 0;

    // Two thousand blocks.
    for (int n = 0; n < 2000; ++n) {
        Block b{};
        const unsigned count = 1 + next() % 12;

        // A few coefficients at random positions.
        for (unsigned c = 0; c < count; ++c) {
            b[next() % 64] = static_cast<std::int32_t>(next() % 601) - 300;
        }

        const std::array<double, 64> ref = reference(b);

        inverse_dct(b);

        // Each sample not near a half.
        for (int k = 0; k < 64; ++k) {
            const double frac = ref[k] - std::floor(ref[k]);

            // A sample near a half is left out.
            if (std::abs(frac - 0.5) < 0.001) {
                ++left_out;
                continue;
            }

            h = fnv(h, b[k]);
        }
    }

    CHECK(h == 0xE915F12607E33437ull);
    CHECK(left_out == 323);
}

}  // namespace

// Runs each check; the exit code is 1 when any of them failed.
int main() {
    test_chosen_blocks();
    test_random_blocks();
    return openrac::test::result();
}
