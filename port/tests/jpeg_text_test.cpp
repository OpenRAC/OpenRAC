// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// JPEG text (common/jpeg_text.h): comment segments after the JFIF header with the right marker,
// length and text, a long text split, the rest of the file kept, and no file for a non-JPEG.
// The expected bytes follow the JPEG segment layout: a comment is FF FE, then a two-byte length
// that counts itself.

#include <cstdint>
#include <string>
#include <vector>

#include "check.h"
#include "common/jpeg_text.h"

namespace {

namespace text = openrac::jpeg_text;

constexpr std::size_t kJfifEnd = 2 + 2 + 16;  // SOI, then APP0's marker and its 16 counted bytes

// A start marker, a JFIF header and an end marker: only the segment layout counts here.
std::vector<std::uint8_t> tiny_jpeg() {
    std::vector<std::uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0};

    jpeg.resize(kJfifEnd, 0x11);
    jpeg.insert(jpeg.end(), {0xFF, 0xD9});

    return jpeg;
}

// Checks that an entry is one comment segment right after the JFIF header, its text the keyword,
// a new line and the value.
void test_comments_after_the_header() {
    const std::vector<std::uint8_t> jpeg = tiny_jpeg();
    const std::vector<openrac::png_text::Entry> entries = {{"OpenRAC photo", "a = 1"}};
    const auto out = text::add(jpeg, entries);

    CHECK(out.has_value());

    // With no file there is nothing more to read; the check above has failed already.
    if (!out) {
        return;
    }

    const std::vector<std::uint8_t>& b = *out;

    CHECK(b[kJfifEnd] == 0xFF && b[kJfifEnd + 1] == 0xFE);
    const std::size_t length = static_cast<std::size_t>(b[kJfifEnd + 2]) << 8 | b[kJfifEnd + 3];

    CHECK(length == 2 + 13 + 1 + 5);  // itself, keyword, new line, text
    CHECK(
        std::string(b.begin() + kJfifEnd + 4, b.begin() + kJfifEnd + 2 + length)
        == "OpenRAC photo\na = 1"
    );
    CHECK(b.size() == jpeg.size() + 2 + length);
    CHECK(b[b.size() - 2] == 0xFF && b.back() == 0xD9);
}

// Checks that a text longer than one segment holds is split into full segments.
void test_long_text_splits() {
    const std::vector<openrac::png_text::Entry> entries = {{"k", std::string(70'000, 'x')}};
    const auto out = text::add(tiny_jpeg(), entries);

    CHECK(out.has_value());

    // With no file there is nothing more to read; the check above has failed already.
    if (!out) {
        return;
    }

    const std::vector<std::uint8_t>& b = *out;
    const std::size_t second = kJfifEnd + 2 + 65'535;

    CHECK(b[kJfifEnd + 2] == 0xFF && b[kJfifEnd + 3] == 0xFF);
    CHECK(b[second] == 0xFF && b[second + 1] == 0xFE);
}

// Checks that a file that is not a JPEG, or is empty, gives no file.
void test_not_a_jpeg() {
    const std::vector<openrac::png_text::Entry> entries = {{"k", "x"}};

    CHECK(!text::add(std::vector<std::uint8_t>{0x89, 'P'}, entries).has_value());
    CHECK(!text::add(std::vector<std::uint8_t>{}, entries).has_value());
}

}  // namespace

int main() {
    test_comments_after_the_header();
    test_long_text_splits();
    test_not_a_jpeg();
    return openrac::test::result();
}
