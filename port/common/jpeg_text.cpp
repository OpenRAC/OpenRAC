// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "common/jpeg_text.h"

#include <algorithm>
#include <string>

namespace openrac::jpeg_text {

namespace {

constexpr std::uint8_t kMarker = 0xFF;     // every JPEG marker starts with it (documented: T.81)
constexpr std::uint8_t kStart = 0xD8;      // SOI, the file's first marker
constexpr std::uint8_t kJfif = 0xE0;       // APP0, the JFIF header, which must follow SOI
constexpr std::uint8_t kComment = 0xFE;    // COM
constexpr std::size_t kMostText = 65'533;  // a segment's length field counts itself, 16 bits

// Appends one COM segment holding `text`.
void put_segment(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> text) {
    // The length counts its own two bytes and the text, most significant byte first.
    const std::size_t length = text.size() + 2;

    out.insert(out.end(), {kMarker, kComment});
    out.push_back(static_cast<std::uint8_t>(length >> 8));
    out.push_back(static_cast<std::uint8_t>(length & 0xFF));
    out.insert(out.end(), text.begin(), text.end());
}

}  // namespace

std::optional<std::vector<std::uint8_t>> add(
    std::span<const std::uint8_t> jpeg, std::span<const png_text::Entry> entries
) {
    // Not a JPEG.
    if (jpeg.size() < 2 || jpeg[0] != kMarker || jpeg[1] != kStart) {
        return std::nullopt;
    }

    std::size_t at = 2;

    // A JFIF header stays right after the start marker: the comments go after it.
    if (jpeg.size() >= at + 4 && jpeg[at] == kMarker && jpeg[at + 1] == kJfif) {
        const std::size_t length = static_cast<std::size_t>(jpeg[at + 2]) << 8 | jpeg[at + 3];

        at = std::min(jpeg.size(), at + 2 + length);
    }

    std::vector<std::uint8_t> out(jpeg.begin(), jpeg.begin() + static_cast<std::ptrdiff_t>(at));

    // Each entry, split into segments that fit.
    for (const png_text::Entry& entry : entries) {
        const std::string whole = entry.keyword + "\n" + entry.text;

        const std::span<const std::uint8_t> bytes(
            reinterpret_cast<const std::uint8_t*>(whole.data()), whole.size()
        );

        // One segment per kMostText bytes.
        for (std::size_t from = 0; from < bytes.size(); from += kMostText) {
            put_segment(out, bytes.subspan(from, std::min(kMostText, bytes.size() - from)));
        }
    }

    out.insert(out.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(at), jpeg.end());

    return out;
}

}  // namespace openrac::jpeg_text
