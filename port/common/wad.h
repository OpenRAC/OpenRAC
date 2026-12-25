// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The games' WAD compression: a 16-byte header ("WAD", then the stream's size at +3) and LZO-like
// packets, which every Ratchet & Clank game decompresses the same way (rac1's func_0020C468). The
// same reading as extractor/formats.py's wad(), which the extractor uses on the disc's files; the
// interface texture runs (polaris/assets/textures/interface_run.h) use it to find where a texture's
// bytes lie on the disc.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace openrac::wad {

// The size of a stream's header, which holds the magic and the stream's size (seen in game code:
// func_0020C468).
inline constexpr std::size_t kHeaderBytes = 16;

// The most a stream may decompress to, 64 MiB, unless the caller says otherwise.
inline constexpr std::size_t kDefaultLimit = std::size_t{64} << 20;

// Returns whether `data` starts like a WAD stream: the magic and a size that fits in `data`.
bool looks_like_stream(std::span<const std::uint8_t> data);

// Returns the stream's size in bytes, from its header (16 or more), or nothing when it has no
// header.
std::optional<std::size_t> stream_size(std::span<const std::uint8_t> data);

// Returns `data` (a stream from its header on; bytes after its size are not read) decompressed, or
// nothing when it is not a valid stream or would pass `limit` bytes. With `enough`, it stops once
// that many bytes are out: the stream's start (maybe a little more), its rest not read nor checked.
std::optional<std::vector<std::uint8_t>> decompress(
    std::span<const std::uint8_t> data,
    std::size_t limit = kDefaultLimit,
    std::size_t enough = SIZE_MAX
);

}  // namespace openrac::wad
