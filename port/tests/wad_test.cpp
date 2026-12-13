// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The WAD reader (common/wad.h): the header checks of stream_size and looks_like_stream, and
// decompress on small streams made by hand, one for each kind of packet (the opening literal run,
// the literal runs, the short, near and far matches, the no-op and the block skip) and for each way
// a stream fails (no header, cut short, a match before the first byte, past the limit, two literal
// runs in a row).
//
// Characterisation tests: they pin today's behaviour before wad.cpp's decompress is split, so the
// refactor can be shown to change nothing. Expected values are worked out by hand from the packet
// forms that wad.cpp documents (rac1's func_0020C468); no disc data is read.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "common/wad.h"

namespace {

namespace wad = openrac::wad;

// A stream or its body, byte by byte.
using Bytes = std::vector<std::uint8_t>;

// Returns a stream: the 16-byte header ("WAD", then the stream's size at +3) and `body`.
Bytes stream(const Bytes& body) {
    const std::size_t size = wad::kHeaderBytes + body.size();
    Bytes out(wad::kHeaderBytes, 0);

    out[0] = 'W';
    out[1] = 'A';
    out[2] = 'D';
    out[3] = static_cast<std::uint8_t>(size);
    out[4] = static_cast<std::uint8_t>(size >> 8);
    out[5] = static_cast<std::uint8_t>(size >> 16);
    out[6] = static_cast<std::uint8_t>(size >> 24);
    out.insert(out.end(), body.begin(), body.end());

    return out;
}

// Returns the bytes of `text`.
Bytes bytes(const std::string& text) {
    return {text.begin(), text.end()};
}

// Returns whether decompressing `body` as a stream gives exactly `expected`.
bool gives(const Bytes& body, const Bytes& expected) {
    const auto out = wad::decompress(stream(body));

    return out && *out == expected;
}

// Returns whether decompressing `body` as a stream gives nothing.
bool fails(const Bytes& body) {
    return !wad::decompress(stream(body));
}

// stream_size reads the size after the magic, and refuses a short header, a bad magic or a size
// below the header's.
void test_stream_size_reads_the_header() {
    Bytes s = stream({1, 2, 3});

    CHECK(wad::stream_size(s) == 19u);
    CHECK(wad::looks_like_stream(s));

    // Each of the magic's three bytes is checked.
    for (std::size_t i = 0; i < 3; ++i) {
        Bytes bad = s;

        bad[i] = 'X';
        CHECK(!wad::stream_size(bad) && !wad::decompress(bad));
    }

    CHECK(!wad::stream_size(Bytes(s.begin(), s.begin() + 15)));
    CHECK(!wad::decompress(Bytes(s.begin(), s.begin() + 15)));
    // The size is little-endian, all four bytes of it.
    Bytes big = stream({});

    big[3] = 0x10;
    big[6] = 0x01;
    CHECK(wad::stream_size(big) == 0x0100'0010u);
    CHECK(!wad::looks_like_stream(big));
    CHECK(!wad::decompress(big));
    // A size below the header's is no stream.
    Bytes small = stream({});

    small[3] = 15;
    CHECK(!wad::stream_size(small) && !wad::looks_like_stream(small));
    // A stream may be followed by bytes it does not read.
    Bytes longer = stream({0x14, 'a', 'b', 'c'});

    longer.push_back(0xFF);
    CHECK(wad::looks_like_stream(longer));
    CHECK(wad::decompress(longer) == bytes("abc"));
}

// A first byte above 0x11 opens with that many bytes less 0x11; an empty stream gives nothing out.
void test_opening_literal() {
    CHECK(gives({}, {}));
    CHECK(gives({0x12, 'a'}, bytes("a")));
    CHECK(gives({0x14, 'a', 'b', 'c'}, bytes("abc")));
    // 0x11 is no opening run: it is read as a far tag, here a no-op.
    CHECK(gives({0x11, 0x00, 0x00}, {}));
    // The opening run cut short.
    CHECK(fails({0x14, 'a', 'b'}));
    CHECK(fails({0xFF}));
}

// A tag below 0x10 is a literal run of the tag plus 3 bytes, or for tag 0 of the next byte plus 18.
void test_literal_runs() {
    CHECK(gives({0x01, 'a', 'b', 'c', 'd'}, bytes("abcd")));
    Bytes body = {0x00, 0x02};
    const Bytes twenty(20, 'z');

    body.insert(body.end(), twenty.begin(), twenty.end());
    CHECK(gives(body, twenty));
    // Cut short: the run's bytes, or tag 0's count byte, are missing.
    CHECK(fails({0x01, 'a', 'b', 'c'}));
    CHECK(fails({0x00}));
    // Two literal runs in a row, or one after the opening run, make the stream invalid.
    CHECK(fails({0x01, 'a', 'b', 'c', 'd', 0x01, 'e', 'f', 'g', 'h'}));
    CHECK(fails({0x12, 'a', 0x01, 'b', 'c', 'd', 'e'}));
}

// A short match (tag 0x40 and up): count is the tag's top three bits plus 1, distance 1 plus three
// tag bits plus the next byte times 8, and the tag's low two bits give the literals after it.
void test_short_match() {
    // 0x4C: count 2 + 1, distance 1 + 3: "abc" again, no overlap.
    CHECK(gives({0x15, 'a', 'b', 'c', 'd', 0x4C, 0x00}, bytes("abcdabc")));
    // 0x40: count 3, distance 1: the last byte repeated.
    CHECK(gives({0x15, 'a', 'b', 'c', 'd', 0x40, 0x00}, bytes("abcdddd")));
    // 0xE4: count 7 + 1, distance 1 + 1: a repeat two bytes at a time.
    CHECK(gives({0x15, 'a', 'b', 'c', 'd', 0xE4, 0x00}, bytes("abcdcdcdcdcd")));
    // The next byte adds 8 to the distance: 1 + 0 + 8 reaches back to the first of nine bytes.
    CHECK(gives(
        {0x1A, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0x40, 0x01}, bytes("123456789123")
    ));
    // 0x41 and 0x43: one and three literals after the match.
    CHECK(gives({0x12, 'a', 0x41, 0x00, 'x'}, bytes("aaaax")));
    CHECK(gives({0x12, 'a', 0x43, 0x00, 'x', 'y', 'z'}, bytes("aaaaxyz")));
    // After trailing literals a literal run is invalid; after none it is read.
    CHECK(fails({0x12, 'a', 0x41, 0x00, 'x', 0x01, 'b', 'c', 'd', 'e'}));
    CHECK(gives({0x12, 'a', 0x40, 0x00, 0x01, 'b', 'c', 'd', 'e'}, bytes("aaaabcde")));
    // Cut short: the distance byte, or a trailing literal, is missing.
    CHECK(fails({0x12, 'a', 0x40}));
    CHECK(fails({0x12, 'a', 0x42, 0x00, 'x'}));
}

// A near match (0x20 to 0x3F): count is the tag's low five bits plus 2, or the next byte plus 33
// when they are 0; distance 1 plus the first byte over 4 plus the second times 64; the first byte's
// low two bits give the literals after it.
void test_near_match() {
    // 0x21: count 3; 0x0C >> 2 = 3, distance 4.
    CHECK(gives({0x15, 'a', 'b', 'c', 'd', 0x21, 0x0C, 0x00}, bytes("abcdabc")));
    // 0x20, then 0: count 33, distance 1.
    CHECK(gives({0x12, 'a', 0x20, 0x00, 0x00, 0x00}, Bytes(34, 'a')));
    // 0x22 with 0x02 in the first distance byte: count 4, distance 1, two literals after.
    CHECK(gives({0x12, 'a', 0x22, 0x02, 0x00, 'x', 'y'}, bytes("aaaaaxy")));
    // The second byte adds 64: 1 + (0xFC >> 2) + 3 * 64 = 256 reaches the first of 256 bytes.
    Bytes counting(256);

    // Bytes 0 to 255, so a copy shows where it was taken from.
    for (std::size_t i = 0; i < counting.size(); ++i) {
        counting[i] = static_cast<std::uint8_t>(i);
    }

    Bytes body = {0x00, 256 - 18};

    body.insert(body.end(), counting.begin(), counting.end());
    body.insert(body.end(), {0x21, 0xFC, 0x03});
    Bytes out = counting;

    out.insert(out.end(), {0, 1, 2});
    CHECK(gives(body, out));
    // One step of 64 further is before the first byte.
    body.back() = 0x04;
    CHECK(fails(body));
    // Cut short: the count byte, or either distance byte, is missing.
    CHECK(fails({0x12, 'a', 0x20}));
    CHECK(fails({0x12, 'a', 0x21, 0x00}));
}

// Returns a body that gives 'a' and then `n` 'z's (n at least 34): an opening run of "az", then
// near matches of distance 1.
Bytes a_then_z(std::size_t n) {
    Bytes body = {0x13, 'a', 'z'};
    std::size_t remaining = n - 1;

    // Runs of 288 (0xFF + 33), keeping at least 33 for the last one.
    while (remaining > 0) {
        std::size_t count = remaining;

        // Take 288 while 33 or more would be left, else leave exactly 33 for the next pass.
        if (remaining >= 288 + 33) {
            count = 288;
        } else if (remaining > 288) {
            count = remaining - 33;
        }

        body.insert(body.end(), {0x20, static_cast<std::uint8_t>(count - 33), 0x00, 0x00});
        remaining -= count;
    }

    return body;
}

// A far match (0x10 to 0x1F) with a distance: count is the tag's low three bits plus 2, or the next
// byte plus 9 when they are 0; distance 16 KiB plus bit 3 of the tag times 16 KiB plus the first
// byte over 4 plus the second times 64.
void test_far_match() {
    Bytes body = a_then_z(0x4000);
    Bytes out(0x4001, 'z');

    out[0] = 'a';
    CHECK(gives(body, out));
    // 0x11: count 1 + 2; 0x04 >> 2 = 1, distance 0x4001: back to the 'a'.
    body.insert(body.end(), {0x11, 0x04, 0x00});
    out.insert(out.end(), {'a', 'z', 'z'});
    CHECK(gives(body, out));
    // 0x10, then 0: count 7 + 2; 0x05: distance 0x4001 again, from the third 'z', then one literal.
    body.insert(body.end(), {0x10, 0x00, 0x05, 0x00, 'x'});
    out.insert(out.end(), 9, 'z');
    out.push_back('x');
    CHECK(gives(body, out));
    // Bit 3 adds another 16 KiB: 0x8001 is before the first byte here.
    Bytes far = a_then_z(0x4000);

    far.insert(far.end(), {0x19, 0x04, 0x00});
    CHECK(fails(far));
    // With 0x8001 bytes out it reaches back to the 'a'.
    Bytes farther = a_then_z(0x8000);

    farther.insert(farther.end(), {0x19, 0x04, 0x00});
    const auto got = wad::decompress(stream(farther));

    CHECK(got && got->size() == 0x8004 && (*got)[0x8001] == 'a' && (*got)[0x8002] == 'z');
    // Cut short: the count byte, or a distance byte, is missing.
    CHECK(fails({0x12, 'a', 0x10}));
    CHECK(fails({0x12, 'a', 0x11, 0x04}));
}

// A far tag with distance 0 and count 1 copies nothing but its trailing literals; with a larger
// count it skips to the next 0x2000-byte block of the stream.
void test_no_op_and_block_skip() {
    CHECK(gives({0x12, 'a', 0x11, 0x02, 0x00, 'x', 'y'}, bytes("axy")));
    // 0x12: count 2, distance 0: the bytes up to the block's end are skipped.
    Bytes body = {0x01, 'a', 'b', 'c', 'd', 0x12, 0x00, 0x00};

    body.resize(0x2000, 0xFF);
    CHECK(gives(body, bytes("abcd")));
    // A literal run may follow the skip.
    body.insert(body.end(), {0x01, 'e', 'f', 'g', 'h'});
    CHECK(gives(body, bytes("abcdefgh")));
    // 0x10, then 5: count 12, also a skip.
    Bytes counted = {0x01, 'a', 'b', 'c', 'd', 0x10, 0x05, 0x00, 0x00};

    counted.resize(0x2000, 0xFF);
    counted.insert(counted.end(), {0x01, 'e', 'f', 'g', 'h'});
    CHECK(gives(counted, bytes("abcdefgh")));
    // A skip past the stream's end: the stream is cut short.
    CHECK(fails({0x01, 'a', 'b', 'c', 'd', 0x12, 0x00, 0x00}));
}

// A match before the first byte out, or any packet that would pass the limit, gives nothing.
void test_bad_matches_and_the_limit() {
    CHECK(fails({0x40, 0x00}));
    CHECK(fails({0x21, 0x00, 0x00}));
    // 0xFC: distance 1 + 7 = 8, with 4 bytes out.
    CHECK(fails({0x15, 'a', 'b', 'c', 'd', 0xFC, 0x00}));
    const Bytes opening = stream({0x14, 'a', 'b', 'c'});

    CHECK(!wad::decompress(opening, 2) && wad::decompress(opening, 3) == bytes("abc"));
    const Bytes run = stream({0x01, 'a', 'b', 'c', 'd'});

    CHECK(!wad::decompress(run, 3) && wad::decompress(run, 4) == bytes("abcd"));
    const Bytes match = stream({0x15, 'a', 'b', 'c', 'd', 0x4C, 0x00});

    CHECK(!wad::decompress(match, 6) && wad::decompress(match, 7) == bytes("abcdabc"));
    const Bytes trailing = stream({0x12, 'a', 0x41, 0x00, 'x'});

    CHECK(!wad::decompress(trailing, 4) && wad::decompress(trailing, 5) == bytes("aaaax"));
}

// With `enough`, the read stops once that many bytes are out, and the rest is not checked.
void test_enough_stops_early() {
    // The literal run after the match's trailing literal would make the stream invalid, but it is
    // not read.
    const Bytes s = stream({0x15, 'a', 'b', 'c', 'd', 0x4D, 0x00, 'x', 0x01, 'e', 'f', 'g', 'h'});

    CHECK(!wad::decompress(s));
    CHECK(wad::decompress(s, wad::kDefaultLimit, 4) == bytes("abcd"));
    CHECK(wad::decompress(s, wad::kDefaultLimit, 5) == bytes("abcdabcx"));
    // The opening run is read even when nothing is wanted.
    CHECK(wad::decompress(s, wad::kDefaultLimit, 0) == bytes("abcd"));
    CHECK(wad::decompress(stream({0x01}), wad::kDefaultLimit, 0) == Bytes{});
}

}  // namespace

int main() {
    test_stream_size_reads_the_header();
    test_opening_literal();
    test_literal_runs();
    test_short_match();
    test_near_match();
    test_far_match();
    test_no_op_and_block_skip();
    test_bad_matches_and_the_limit();
    test_enough_stops_early();

    return openrac::test::result();
}
