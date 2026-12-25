// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A PNG with one IDAT of stored deflate blocks (png_file.h).

#include "assets/online_map/png_file.h"

#include <algorithm>
#include <span>
#include <string_view>

#include "common/zip_writer.h"

namespace openrac::assets::online_map {
namespace {

constexpr std::size_t kPixelBytes = 4;

// Appends `value`, highest byte first, as PNG stores every number.
void put32(std::vector<u8>& out, u32 value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<u8>(value >> shift));
    }
}

// Appends the chunk `name` with `data` to `out`.
void put_chunk(std::vector<u8>& out, std::string_view name, const std::vector<u8>& data) {
    // The checksum is over the name and the data.
    std::vector<u8> body(name.begin(), name.end());

    body.insert(body.end(), data.begin(), data.end());
    put32(out, static_cast<u32>(data.size()));
    out.insert(out.end(), body.begin(), body.end());
    put32(out, zip_writer::crc32(body));
}

// Returns zlib's checksum of `data`.
u32 adler32(std::span<const u8> data) {
    constexpr u32 kModulus = 65'521;
    u32 low = 1;
    u32 high = 0;

    for (const u8 byte : data) {
        low = (low + byte) % kModulus;
        high = (high + low) % kModulus;
    }

    return high << 16 | low;
}

// Returns `data` as a zlib stream of stored blocks.
std::vector<u8> store(std::span<const u8> data) {
    // The most bytes a stored block holds.
    constexpr std::size_t kMostStored = 65'535;

    // Deflate with a 32 KB window, no preset dictionary, the fastest level.
    std::vector<u8> out = {0x78, 0x01};

    for (std::size_t at = 0; at < data.size(); at += kMostStored) {
        const std::span<const u8> part = data.subspan(at, std::min(kMostStored, data.size() - at));
        const auto size = static_cast<u32>(part.size());

        // Whether it is the last block, then its size and the size's complement, lowest byte first.
        out.push_back(at + part.size() == data.size() ? 1 : 0);
        out.push_back(static_cast<u8>(size));
        out.push_back(static_cast<u8>(size >> 8));
        out.push_back(static_cast<u8>(~size));
        out.push_back(static_cast<u8>(~size >> 8));
        out.insert(out.end(), part.begin(), part.end());
    }

    put32(out, adler32(data));

    return out;
}

}  // namespace

std::vector<u8> make_png(const Picture& picture) {
    const std::size_t row_bytes = picture.width * kPixelBytes;
    std::vector<u8> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<u8> head;
    std::vector<u8> rows;

    put32(head, picture.width);
    put32(head, picture.height);
    // Eight bits a channel, RGBA, then the only compression, filter and row order there are.
    head.insert(head.end(), {8, 6, 0, 0, 0});

    // Each row starts with its filter; 0 is none.
    for (std::size_t y = 0; y < picture.height; ++y) {
        const std::span<const u8> row =
            std::span<const u8>(picture.pixels).subspan(y * row_bytes, row_bytes);

        rows.push_back(0);
        rows.insert(rows.end(), row.begin(), row.end());
    }

    put_chunk(out, "IHDR", head);
    put_chunk(out, "IDAT", store(rows));
    put_chunk(out, "IEND", {});

    return out;
}

}  // namespace openrac::assets::online_map
