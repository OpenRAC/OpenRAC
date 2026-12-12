// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// PNG text (common/png_text.h): chunks put after the header with the right length, type, fields
// and CRC, the rest of the file kept, and no file for a bad keyword or a file that is no PNG.

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "common/png_text.h"
#include "common/zip_writer.h"

namespace {

namespace text = openrac::png_text;

// The smallest file the writer is given: signature, a 13-byte IHDR and an IEND. Only the chunk
// layout counts here, not the image.
std::vector<std::uint8_t> tiny_png() {
    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const std::vector<std::uint8_t> header = {0, 0, 0, 13, 'I', 'H', 'D', 'R'};

    png.insert(png.end(), header.begin(), header.end());
    png.insert(png.end(), 13 + 4, 0x11);  // IHDR's data and CRC
    const std::vector<std::uint8_t> end = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};

    png.insert(png.end(), end.begin(), end.end());

    return png;
}

// Returns the big-endian 32-bit word at `at` in `b`, as PNG stores its lengths and CRCs.
std::uint32_t read32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) << 24 | static_cast<std::uint32_t>(b[at + 1]) << 16
           | static_cast<std::uint32_t>(b[at + 2]) << 8 | b[at + 3];
}

// Pins that the text chunks go right after the header with their length, type, fields and CRC.
void chunks_after_the_header() {
    const std::vector<std::uint8_t> png = tiny_png();
    const std::vector<text::Entry> entries = {{"Software", "OpenRAC"}, {"OpenRAC photo", "a = 1"}};
    const auto out = text::add(png, entries);

    CHECK(out.has_value());

    // The rest of the checks need the file.
    if (!out) {
        return;
    }

    const std::vector<std::uint8_t>& b = *out;

    // The first chunk, right after the 33 bytes of signature and header.
    const std::size_t at = 33;
    const std::uint32_t length = read32(b, at);

    CHECK(length == 8 + 5 + 7);  // keyword, five zero bytes, text
    CHECK(std::string(b.begin() + at + 4, b.begin() + at + 8) == "iTXt");
    CHECK(std::string(b.begin() + at + 8, b.begin() + at + 16) == "Software");
    CHECK(std::string(b.begin() + at + 21, b.begin() + at + 28) == "OpenRAC");
    const std::vector<std::uint8_t> covered(b.begin() + at + 4, b.begin() + at + 8 + length);

    CHECK(read32(b, at + 8 + length) == openrac::zip_writer::crc32(covered));

    // The second follows it, and the file ends as it did.
    const std::size_t second = at + 12 + length;

    CHECK(std::string(b.begin() + second + 4, b.begin() + second + 8) == "iTXt");
    CHECK(b.size() == png.size() + (12 + length) + (12 + 13 + 5 + 5));
    CHECK(std::equal(png.begin() + at, png.end(), b.end() - (png.size() - at)));
    CHECK(std::equal(png.begin(), png.begin() + at, b.begin()));
}

// Pins that an empty, padded, double-spaced, non-Latin-1 or over-long keyword writes no file.
void bad_keywords_write_nothing() {
    const std::vector<std::uint8_t> png = tiny_png();

    // PNG keywords are 1 to 79 Latin-1 bytes with no leading, trailing or double space.
    for (const std::string_view keyword : {"", " lead", "trail ", "two  spaces", "caf\xc3\xa9"}) {
        const std::vector<text::Entry> entries = {{std::string(keyword), "x"}};

        CHECK(!text::add(png, entries).has_value());
    }

    const std::vector<text::Entry> long_one = {{std::string(80, 'k'), "x"}};

    CHECK(!text::add(png, long_one).has_value());
}

// Pins that a file with a broken signature, or ten zero bytes, gets no text.
void not_a_png() {
    const std::vector<text::Entry> entries = {{"Software", "OpenRAC"}};
    std::vector<std::uint8_t> png = tiny_png();

    png[1] = 'J';
    CHECK(!text::add(png, entries).has_value());
    CHECK(!text::add(std::vector<std::uint8_t>(10, 0), entries).has_value());
}

}  // namespace

// Runs each case in turn.
int main() {
    chunks_after_the_header();
    bad_keywords_write_nothing();
    not_a_png();
    return openrac::test::result();
}
