// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writing a frame to a PNG, for the viewer's headless checks, and to a PNG, JPG, BMP or TGA with
// text in it for photo mode.

#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "common/png_text.h"

namespace openrac::scene {

// The picture files the port writes.
enum class ImageFile {
    Png,
    Jpg,
    Bmp,
    Tga
};

// `rgba` is width x height RGBA bytes, top row first. `text`, when given, goes into the file as
// PNG text chunks (common/png_text.h); a keyword PNG does not allow leaves the file without it.
bool write_png(
    const std::string& path,
    int width,
    int height,
    const std::vector<std::uint8_t>& rgba,
    std::span<const png_text::Entry> text = {}
);

// As write_png, in `file`'s format. A JPG keeps `text` as comments (common/jpeg_text.h); a BMP or
// TGA has no place for it, so it goes into a text file of the same name beside the picture.
bool write_image(
    const std::string& path,
    ImageFile file,
    int width,
    int height,
    const std::vector<std::uint8_t>& rgba,
    std::span<const png_text::Entry> text = {}
);

// As write_png, on a thread of its own: encoding a window's PNG stops a frame for about a second.
// Logs `written` once the file is written (a warning if it cannot be). Those still waiting at
// exit are written then.
// `done`, when given, is told on the writer's thread whether the file was written. `text` is
// write_png's.
void write_png_later(
    const std::string& path,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    const std::string& written,
    std::function<void(bool)> done = {},
    std::vector<png_text::Entry> text = {}
);

// As write_png_later, in `file`'s format (write_image).
void write_image_later(
    const std::string& path,
    ImageFile file,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    const std::string& written,
    std::function<void(bool)> done = {},
    std::vector<png_text::Entry> text = {}
);

}  // namespace openrac::scene
