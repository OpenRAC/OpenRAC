// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "common/png_text.h"

#include <algorithm>
#include <array>

#include "common/zip_writer.h"

namespace openrac::png_text {

namespace {

// The eight bytes every PNG file starts with (documented: PNG specification, 5.2).
constexpr std::array<std::uint8_t, 8> kSignature = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

constexpr std::size_t kHeaderData = 13;  // IHDR's data bytes (documented)
constexpr std::size_t kChunkFrame = 12;  // a chunk's length, type and CRC around its data
constexpr std::size_t kMaxKeyword = 79;  // the longest keyword (documented)
constexpr unsigned char kFirstPrintable = 0x20;
constexpr unsigned char kLastPrintable = 0x7E;

// A keyword the specification allows, kept to ASCII so every reader shows it the same.
bool valid_keyword(const std::string& keyword) {
    // Empty or too long.
    if (keyword.empty() || keyword.size() > kMaxKeyword) {
        return false;
    }

    // No space at either end, and none doubled.
    if (keyword.front() == ' ' || keyword.back() == ' '
        || keyword.find("  ") != std::string::npos) {
        return false;
    }

    return std::all_of(keyword.begin(), keyword.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u >= kFirstPrintable && u <= kLastPrintable;
    });
}

// Appends `v` with its most significant byte first, as PNG stores every number.
void put32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>(v >> 16));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

// Appends one iTXt chunk: keyword, NUL, not compressed (flag and method 0), an empty language
// tag and translated keyword (each ended by a NUL), then the text (documented: 11.3.4.5).
void put_chunk(std::vector<std::uint8_t>& out, const Entry& entry) {
    std::vector<std::uint8_t> body = {'i', 'T', 'X', 't'};

    body.insert(body.end(), entry.keyword.begin(), entry.keyword.end());
    body.insert(body.end(), {0, 0, 0, 0, 0});
    body.insert(body.end(), entry.text.begin(), entry.text.end());
    // The length counts the data only, not the four type bytes.
    put32(out, static_cast<std::uint32_t>(body.size() - 4));
    out.insert(out.end(), body.begin(), body.end());
    // The CRC covers the type and the data (documented: 5.3), the same CRC-32 as zip's.
    put32(out, zip_writer::crc32(body));
}

}  // namespace

std::optional<std::vector<std::uint8_t>> add(
    std::span<const std::uint8_t> png, std::span<const Entry> entries
) {
    const std::size_t after_header = kSignature.size() + kChunkFrame + kHeaderData;
    const std::array<std::uint8_t, 8> header_start = {0, 0, 0, kHeaderData, 'I', 'H', 'D', 'R'};

    // Not a PNG, or its first chunk is not the 13-byte header the specification puts first.
    if (png.size() < after_header || !std::equal(kSignature.begin(), kSignature.end(), png.begin())
        || !std::equal(header_start.begin(), header_start.end(), png.begin() + kSignature.size())) {
        return std::nullopt;
    }

    // A keyword no reader is sure to accept: nothing is written rather than a broken file.
    if (!std::all_of(entries.begin(), entries.end(), [](const Entry& e) {
            return valid_keyword(e.keyword);
        })) {
        return std::nullopt;
    }

    std::vector<std::uint8_t> out(png.begin(), png.begin() + after_header);

    // Each entry's chunk, in the caller's order, then the image's own chunks as they were.
    for (const Entry& entry : entries) {
        put_chunk(out, entry);
    }

    out.insert(out.end(), png.begin() + after_header, png.end());

    return out;
}

}  // namespace openrac::png_text
