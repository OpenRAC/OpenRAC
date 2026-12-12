// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/wad.rs
// (tests): ISC License, Copyright (c) 2026 ReRAC contributors.
//
// WAD decompression on hand-made packets, and compression round trips. The test_ functions pin
// today's behaviour for the conventions refactor (characterisation tests).

#include "assets/disc/wad.h"

#include <random>

#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::disc;

namespace {

// Returns a WAD stream of `packets` after a 16-byte header: "WAD", its total size, a name.
std::vector<u8> wad(std::initializer_list<u8> packets) {
    std::vector<u8> v = {'W', 'A', 'D', 0, 0, 0, 0, 'T', 'E', 'S', 'T', 0, 0, 0, 0, 0};

    v.insert(v.end(), packets);
    const u32 size = static_cast<u32>(v.size());

    std::memcpy(v.data() + 3, &size, 4);

    return v;
}

// Returns the characters of `s` as bytes.
std::vector<u8> text(std::string_view s) {
    return {s.begin(), s.end()};
}

// Returns whether the plain decoder refuses `stream` with an AssetError.
bool throws(const std::vector<u8>& stream) {
    // Only an AssetError counts as a refusal.
    try {
        wad_decompress(stream);
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Checks literals, matches, the dummy and pad packets, and the malformed streams the plain decoder
// refuses.
void decoding() {
    CHECK(wad_decompress(wad({0x01, 'a', 'b', 'c', 'd', 0xc0, 0x00})) == text("abcdddddddd"));
    CHECK(
        wad_decompress(wad({0x01, 'x', 'y', 'z', 'w', 0x21, 0x02, 0x00, '!', '?'}))
        == text("xyzwwww!?")
    );
    // A dummy packet carrying two literals, and a pad packet ending the stream.
    CHECK(
        wad_decompress(wad({0x01, 'a', 'b', 'c', 'd', 0x11, 0x02, 0x00, 'e', 'f'}))
        == text("abcdef")
    );
    CHECK(wad_decompress(wad({0x01, 'a', 'b', 'c', 'd', 0x12, 0x00, 0x00, 0xee})) == text("abcd"));
    // Two literal packets in a row are malformed.
    CHECK(throws(wad({0x01, 'a', 'b', 'c', 'd', 0x01, 'e', 'f', 'g', 'h'})));
    // A match before the start of the output.
    CHECK(throws(wad({0x01, 'a', 'b', 'c', 'd', 0x21, 0xfc, 0x00})));
    CHECK(throws(text("WAD")));
    CHECK(!is_wad(text("WAX0000000000000000")));
    CHECK(wad_compressed_size(wad({0x01, 'a', 'b', 'c', 'd'})) == 21);
}

// The game's routine on a stream with `after` in memory past it and `before` ahead of the output.
GameWadOutput as_game(
    std::vector<u8> stream,
    std::initializer_list<u8> after = {},
    std::initializer_list<u8> before = {}
) {
    stream.insert(stream.end(), after);
    const std::vector<u8> memory_before(before);

    return wad_decompress_as_game(stream, memory_before);
}

// Returns whether the game's routine traps on `stream`, seen as an AssetError.
bool game_traps(const std::vector<u8>& stream) {
    // Only an AssetError counts as a trap.
    try {
        as_game(stream);
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Checks where the game's routine differs from the plain decoder: reads past the stream and
// before the output, its traps, and its spare bytes.
void game_routine() {
    // Clean streams: the same output, and the size is all of it.
    const GameWadOutput clean = as_game(wad({0x01, 'a', 'b', 'c', 'd', 0xc0, 0x00}));

    CHECK(clean.bytes == text("abcdddddddd"));
    CHECK(clean.size == 11);
    // A literal run past the compressed size: the routine reads it from the memory after the
    // stream, then stops at its end check. The header says one byte less than the run needs.
    std::vector<u8> cut = wad({0x01, 'a', 'b', 'c', 'd'});

    cut[3] = 0x14;
    CHECK(throws(cut));
    const GameWadOutput past = as_game(cut, {0xc0, 0x00});

    CHECK(past.bytes == text("abcd"));
    CHECK(past.size == 4);
    // Two literal packets in a row, and a literal packet after little literals: the routine
    // traps on both (teq).
    CHECK(game_traps(wad({0x01, 'a', 'b', 'c', 'd', 0x01, 'e', 'f', 'g', 'h'})));
    CHECK(game_traps(wad({0x01, 'a', 'b', 'c', 'd', 0x41, 0x00, 'e', 0x01, 'f', 'g', 'h', 'i'})));
    // A match before the output reads the memory there.
    const GameWadOutput back = as_game(wad({0x40, 0x00}), {}, {'x', 'y'});

    CHECK(back.bytes == text("yyy"));
    // Little literals store three bytes: the last packet's spare ones stay written past the
    // output, which is the routine's result.
    const GameWadOutput spill =
        as_game(wad({0x01, 'a', 'b', 'c', 'd', 0x41, 0x00, 'e'}), {'f', 'g'});
    CHECK(spill.bytes == text("abcddddefg"));
    CHECK(spill.size == 8);
}

// Checks that `data` compresses and comes back the same through both decoders.
void round_trip(const std::vector<u8>& data) {
    const std::vector<u8> packed = wad_compress(data);

    CHECK(is_wad(packed));
    CHECK(wad_compressed_size(packed) == packed.size());
    std::vector<u8> back;

    // A refusal prints the size, and the check after it fails.
    try {
        back = wad_decompress(packed);
    } catch (const AssetError& e) {
        std::fprintf(stderr, "round trip of %zu bytes: %s\n", data.size(), e.what());
    }

    CHECK(back == data);
    // The game's routine reads every stream the encoder makes the same way. Its little literals
    // read three bytes, so memory goes on after the stream.
    std::vector<u8> memory = packed;

    memory.insert(memory.end(), {0, 0});
    const GameWadOutput game = wad_decompress_as_game(memory, {});

    CHECK(std::vector<u8>(game.bytes.begin(), game.bytes.begin() + game.size) == data);
}

// Checks round trips of empty, random, long, repeating and far-matching data, from a fixed seed.
void compression() {
    std::mt19937 rng(1234);

    round_trip({});

    // A spread of small sizes, and sizes in runs around 18 and 275 bytes.
    for (const std::size_t n : {1, 2, 3, 4, 5, 17, 18, 19, 272, 273, 274, 275, 276, 277, 600}) {
        std::vector<u8> random(n);

        // Random bytes, which compress poorly.
        for (u8& b : random) {
            b = static_cast<u8>(rng());
        }

        round_trip(random);
    }

    // Long incompressible data: many literal packets, chunk padding.
    std::vector<u8> noise(100000);

    // Random bytes, which compress poorly.
    for (u8& b : noise) {
        b = static_cast<u8>(rng());
    }

    round_trip(noise);
    // Runs, text, repeats at every window: little, medium, big and far matches.
    round_trip(std::vector<u8>(70000, 0));
    std::vector<u8> mixed;

    // Lines of text that repeat at many distances.
    for (int i = 0; i < 4000; ++i) {
        const std::string line =
            std::format("line {} of a level's text, value {}\n", i % 97, (i * 7919) % 1000);
        mixed.insert(mixed.end(), line.begin(), line.end());

        // Every 50th line, 300 random bytes break the repeats.
        if (i % 50 == 0) {
            // One random byte each.
            for (int k = 0; k < 300; ++k) {
                mixed.push_back(static_cast<u8>(rng()));
            }
        }
    }

    round_trip(mixed);
    std::vector<u8> far(16384 + 9000);

    // Random bytes, so the only match is the far repeat added below.
    for (u8& b : far) {
        b = static_cast<u8>(rng());
    }

    const std::vector<u8> head(far.begin(), far.begin() + 4000);

    far.insert(far.end(), head.begin(), head.end());  // repeats 25384 bytes back: a far match
    round_trip(far);
    const std::vector<u8> packed = wad_compress(std::vector<u8>(70000, 0));

    CHECK(packed.size() < 1000);
}

// Characterisation tests: they pin today's behaviour of both decoders for the conventions
// refactor.

// A header whose compressed size is smaller than the header is refused by both decoders; the plain
// one also refuses a size past its buffer.
void test_a_size_below_the_header_throws() {
    std::vector<u8> small = wad({0x01, 'a', 'b', 'c', 'd'});

    small[3] = 8;
    CHECK(throws(small));
    CHECK(game_traps(small));
    // A size past the buffer.
    small[3] = 0xff;
    CHECK(throws(small));
}

// A far match whose window bit is set, or whose displacement is not zero, is a match and not a pad:
// past the output's start it is refused.
void test_far_matches_with_a_displacement_are_matches() {
    // 0x19: window bit set, displacement 0; 0x11 with 4 0: displacement 1.
    CHECK(throws(wad({0x01, 'a', 'b', 'c', 'd', 0x19, 0x00, 0x00})));
    CHECK(throws(wad({0x01, 'a', 'b', 'c', 'd', 0x11, 0x04, 0x00})));
}

// The game's routine reads far matches from the memory before the output, 0x8000 + d bytes back
// with the window bit set and 0x4000 + d without.
void test_the_game_reads_far_matches_before_the_output() {
    std::vector<u8> before(0x8000);

    // A pattern, so each byte read shows where it came from.
    for (std::size_t i = 0; i < before.size(); ++i) {
        before[i] = static_cast<u8>(i);
    }

    const GameWadOutput window =
        wad_decompress_as_game(wad({0x01, 'a', 'b', 'c', 'd', 0x19, 0x00, 0x00}), before);

    CHECK((window.bytes == std::vector<u8>{'a', 'b', 'c', 'd', 4, 5, 6}));
    // 0x4001 back from 4 bytes of output is `before`'s byte 0x4003.
    const GameWadOutput near =
        wad_decompress_as_game(wad({0x01, 'a', 'b', 'c', 'd', 0x11, 0x04, 0x00}), before);

    CHECK((near.bytes == std::vector<u8>{'a', 'b', 'c', 'd', 0x03, 0x04, 0x05}));
}

}  // namespace

// Runs the WAD checks.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    decoding();
    game_routine();
    compression();
    test_a_size_below_the_header_throws();
    test_far_matches_with_a_displacement_are_matches();
    test_the_game_reads_far_matches_before_the_output();

    return openrac::test::result();
}
