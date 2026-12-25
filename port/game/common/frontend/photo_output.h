// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What photo mode's Enter saves: the photo's size (Full HD, 4K, ...), its shape (16:9, 1:1, ...)
// and its file type (PNG, JPG, ...), and the pixels that makes on this device. Pure arithmetic,
// so the panel can show the exact result before the photo is taken.

#pragma once

#include <array>
#include <string>

#include "polaris/features/scene/screenshot.h"

namespace openrac::frontend::photo_output {

// A photo size: its short name and the pixels of the picture's short side (0: the window's own).
struct Size {
    const char* name;  // The name on the panel.
    int short_side;    // Pixels of the short side; 0 for the window's own.
};

// The sizes, as the panel offers them. "4K" is 3840 x 2160 at 16:9, 2160 x 2160 at 1:1.
inline constexpr std::array<Size, 8> kSizes = {{
    {"Window", 0},
    {"SD", 480},
    {"HD", 720},
    {"Full HD", 1080},
    {"QHD", 1440},
    {"4K", 2160},
    {"5K", 2880},
    {"8K", 4320},
}};

// A photo shape: its name and width over height (0: the picture's own shape).
struct Shape {
    const char* name;  // The name on the panel.
    float aspect;      // Width over height; 0 for the picture's own shape.
};

// The shapes, as the panel offers them.
inline constexpr std::array<Shape, 10> kShapes = {{
    {"Picture", 0.0f},
    {"16:9", 16.0f / 9.0f},
    {"16:10", 16.0f / 10.0f},
    {"4:3", 4.0f / 3.0f},
    {"3:2", 3.0f / 2.0f},
    {"1:1", 1.0f},
    {"4:5", 4.0f / 5.0f},
    {"9:16", 9.0f / 16.0f},
    {"21:9", 21.0f / 9.0f},
    {"32:9", 32.0f / 9.0f},
}};

// A file type: how it is written, its name on the panel and its file extension.
struct Format {
    scene::ImageFile file;  // How the file is written.
    const char* name;       // The name on the panel.
    const char* extension;  // The file extension, with its dot.
};

// The file types, as the panel offers them. PNG keeps every pixel; JPG is a quarter of the size.
inline constexpr std::array<Format, 4> kFormats = {{
    {scene::ImageFile::Png, "PNG", ".png"},
    {scene::ImageFile::Jpg, "JPG", ".jpg"},
    {scene::ImageFile::Bmp, "BMP", ".bmp"},
    {scene::ImageFile::Tga, "TGA", ".tga"},
}};

// The kFormats entry for `format`, held to the table.
const Format& format_at(int format);

// What the device can draw in one frame.
struct Limits {
    int largest_side = 0;      // pixels, the GPU's largest texture side
    double most_pixels = 0.0;  // pixels a frame may have, for memory
};

// The photo Enter makes now.
struct Plan {
    int width = 0;         // the saved picture, in pixels
    int height = 0;        // the saved picture's height, in pixels
    int frame_width = 0;   // the world's frame it is cut from; 0: read from the window
    int frame_height = 0;  // the world's frame's height; 0: read from the window
    bool limited = false;  // smaller than asked: the device cannot draw that much
};

// The shape's width over height for a `box_width` x `box_height` picture.
float shape_aspect(int shape, int box_width, int box_height);

// The photo for `size` and `shape` (indexes of kSizes and kShapes) in a picture of `box_width` x
// `box_height` window pixels. The frame is the picture drawn larger or smaller, just enough to
// hold the photo; past `limits` the photo is made smaller and `limited` set.
Plan plan(int size, int shape, int box_width, int box_height, const Limits& limits);

// The left, right, bottom and top shares of a `aspect` picture that `shape` cuts off.
std::array<float, 4> bars(int shape, float aspect);

// "3840 x 2160", for the panel and the notes.
std::string pixels_text(const Plan& plan);

}  // namespace openrac::frontend::photo_output
