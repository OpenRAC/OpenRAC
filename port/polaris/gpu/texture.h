// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A picture the shaders read.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "polaris/gpu/format.h"

namespace openrac::renderer {
struct RenderTarget;
}  // namespace openrac::renderer

namespace openrac::renderer::gpu {

struct Rect;

// How a picture's pixels are read between and beside them.
enum class Filter : std::uint8_t {
    Nearest,
    Linear,
    Smooth,       // Linear, with smaller copies so that it stays smooth when drawn small.
    NearestCopy,  // The nearest pixel of the smaller copy nearest in size.
};

// What a shader reads outside a picture.
enum class Wrap : std::uint8_t {
    Repeat,
    Clamp,
};

// How a texture is read.
struct Sampler {
    Filter enlarged = Filter::Linear;  // Where it is drawn larger than it is; Nearest or Linear.
    Filter reduced = Filter::Linear;   // Where it is drawn smaller.
    Wrap across = Wrap::Clamp;
    Wrap down = Wrap::Clamp;
};

// Reads the nearest pixel, and the last one outside the picture.
inline constexpr Sampler kNearest{.enlarged = Filter::Nearest, .reduced = Filter::Nearest};

// Reads between pixels, with the picture repeated in both directions.
inline constexpr Sampler kLinearRepeat{.across = Wrap::Repeat, .down = Wrap::Repeat};

// A texture's size, how its pixels are stored and how it is read.
struct TextureDesc {
    int width = 0;
    int height = 0;
    Format format = Format::Rgba8;
    Sampler sampler{};
    float anisotropy = 1.0f;  // How many more pixels are read where it is seen at an angle.
    bool storage = false;     // Whether compute programs write it; it is made without pixels.
};

// A texture. The destructor frees nothing: release() does, while the graphics device is open.
class Texture {
public:
    Texture() = default;
    ~Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    // Takes the other's texture; the other is left empty.
    Texture(Texture&& other) noexcept;
    // Takes the other's texture; the other is left empty. Frees nothing.
    Texture& operator=(Texture&& other) noexcept;

    // Makes it anew with `pixels`, first row first, tightly packed in its format; without them the
    // GPU fills it. A Smooth one gets its smaller copies made. Throws std::invalid_argument when
    // `pixels` has another size. Returns false when the device takes no such texture.
    bool make(const TextureDesc& desc, std::span<const std::byte> pixels = {});

    // The same, with the smaller copies given too, each half as wide and as high as the last.
    bool make(const TextureDesc& desc, std::span<const std::span<const std::byte>> levels);

    // Replaces the picture with `rgba`, `width` x `height` pixels, first row first, clamped at its
    // sides.
    void write(int width, int height, std::span<const std::uint8_t> rgba, Filter filter);

    // Replaces the pixels in `area` with `pixels`, in the format it was made with.
    void update(const Rect& area, std::span<const std::byte> pixels);

    // Replaces the picture with the colour of `target`, one sample a pixel, bottom row first.
    // Returns false when the device has no memory for a picture of that size; the texture is then
    // freed, and its id() 0.
    [[nodiscard]] bool copy_from(const RenderTarget& target);

    // Frees it.
    void release();

    // The backend's name of the texture; 0 before it is made.
    [[nodiscard]] unsigned id() const { return m_id; }

    [[nodiscard]] int width() const { return m_width; }

    [[nodiscard]] int height() const { return m_height; }

private:
    unsigned m_id = 0;
    int m_width = 0;
    int m_height = 0;
};

// Sets what the draws after this read outside texture `texture`.
void set_wrap(unsigned texture, Wrap across, Wrap down);

// Sets how the draws after this read between the pixels of texture `texture`. A `reduced` that
// reads smaller copies needs a texture that has them.
void set_filter(unsigned texture, Filter enlarged, Filter reduced);

// Sets the TextureDesc::anisotropy of texture `texture`.
void set_anisotropy(unsigned texture, float samples);

}  // namespace openrac::renderer::gpu
