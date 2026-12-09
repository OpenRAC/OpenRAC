// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Text put into a PNG file: each entry an iTXt chunk (UTF-8, not compressed) placed right after
// the image header, so image viewers and tools (exiftool, ImageMagick, Pillow) show it as the
// picture's text. Photo mode writes how each photo was made this way (docs/port/PHOTO_MODE.md).

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace openrac::png_text {

// One text entry: its keyword (1 to 79 printable ASCII characters, no space at either end and
// none doubled, as the PNG specification asks) and its UTF-8 text.
struct Entry {
    std::string keyword;
    std::string text;
};

// Returns `png` with an iTXt chunk for each entry, in their order, after its header chunk. Empty
// when `png` does not start with a PNG signature and header chunk, or a keyword is not valid.
std::optional<std::vector<std::uint8_t>> add(
    std::span<const std::uint8_t> png, std::span<const Entry> entries
);

}  // namespace openrac::png_text
