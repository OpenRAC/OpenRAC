// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Text put into a JPEG file: each entry a comment segment (COM) after the JFIF header, so image
// viewers and tools (exiftool, ImageMagick) show it as the picture's comment. Photo mode writes
// how each photo was made this way when it saves a JPG (docs/port/PHOTO_MODE.md).

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "common/png_text.h"

namespace openrac::jpeg_text {

// Returns `jpeg` with a comment segment for each entry, in their order: its keyword, a new line,
// then its text. A text too long for one segment goes on in the next. Empty when `jpeg` does not
// start with a JPEG start-of-image marker.
std::optional<std::vector<std::uint8_t>> add(
    std::span<const std::uint8_t> jpeg, std::span<const png_text::Entry> entries
);

}  // namespace openrac::jpeg_text
