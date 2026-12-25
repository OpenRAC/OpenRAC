// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The buffers and textures of this folder, made with the backend's calls.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/env.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/stats.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::gpu {

namespace {
// What limits() gives in place of the device's, for a test of a smaller device.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): one for the whole device
std::optional<Limits> g_test_limits;

// The backend of the open device.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): one for the whole device
Backend* g_backend = nullptr;

// Returns what OPENRAC_HIDE_FORMATS calls `format`; nothing for whole pixels.
std::string_view family_of(Format format) {
    // The blocks a graphics card has or lacks together share a name.
    switch (format) {
        case Format::Bc1:
        case Format::Bc2:
        case Format::Bc3:
        case Format::Bc6Float:
        case Format::Bc7:
            return "bc";
        case Format::Astc4:
            return "astc";
        case Format::Astc8:
            return "astc-hdr";
        default:
            return {};
    }
}

// Returns whether OPENRAC_HIDE_FORMATS names `format`, to try what a device without it does.
bool hidden(Format format) {
    const std::string_view family = family_of(format);

    // One name after each comma.
    for (const auto part : std::views::split(env::value(env::Var::HideFormats).value_or(""), ',')) {
        // Whole pixels have no name.
        if (!family.empty() && std::string_view(part.begin(), part.end()) == family) {
            return true;
        }
    }

    return false;
}
}  // namespace

Limits limits() {
    // Nothing can be asked without a device.
    if (!ready()) {
        return {};
    }

    return g_test_limits.value_or(backend().limits());
}

void set_test_limits(const std::optional<Limits>& limits) {
    g_test_limits = limits;
}

bool ready() {
    return g_backend != nullptr;
}

Backend& backend() {
    return *g_backend;
}

void set_backend(Backend* opened) {
    g_backend = opened;
}

DeviceInfo device_info() {
    return ready() ? backend().info() : DeviceInfo{};
}

bool takes(Format format) {
    return ready() && !hidden(format) && backend().takes(format);
}

int samples_for(int wanted) {
    return ready() ? backend().samples_for(wanted) : 1;
}

void finish() {
    backend().finish();
}

void set_wrap(unsigned texture, Wrap across, Wrap down) {
    backend().set_wrap(texture, across, down);
}

void set_filter(unsigned texture, Filter enlarged, Filter reduced) {
    backend().set_filter(texture, enlarged, reduced);
}

void set_anisotropy(unsigned texture, float samples) {
    backend().set_anisotropy(texture, samples);
}

std::size_t picture_bytes(Format format, int width, int height) {
    // Returns the bytes of whole pixels, `bytes` each.
    const auto pixels = [&](std::size_t bytes) {
        return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * bytes;
    };
    // Returns the bytes of blocks with `side` pixels a side, `bytes` each. A picture that ends
    // inside a block has all of it.
    const auto blocks = [&](int side, std::size_t bytes) {
        const auto count = [side](int pixels_across) {
            return static_cast<std::size_t>((pixels_across + side - 1) / side);
        };

        return count(width) * count(height) * bytes;
    };

    // Each format has its own size.
    switch (format) {
        case Format::R8:
            return pixels(1);
        case Format::Rgba8:
        case Format::Rg16:
        case Format::Rg16Float:
        case Format::R32Float:
        case Format::Depth24:
        case Format::Depth24Stencil8:
        case Format::Depth32Float:
        case Format::Rgb11Float:
        case Format::R32Whole:
            return pixels(4);
        case Format::Rgba16Float:
        case Format::Rg32Float:
        case Format::Depth32FloatStencil8:
            return pixels(8);
        case Format::Rgba32Float:
        case Format::Rgba32Whole:
            return pixels(16);
        case Format::Bc1:
            return blocks(4, 8);
        case Format::Bc2:
        case Format::Bc3:
        case Format::Bc6Float:
        case Format::Bc7:
        case Format::Astc4:
            return blocks(4, 16);
        case Format::Astc8:
            return blocks(8, 16);
    }

    return 0;
}

bool is_blocks(Format format) {
    return format >= Format::Bc1;
}

Buffer::Buffer(Buffer&& other) noexcept
    : m_id(std::exchange(other.m_id, 0)),
      m_size(std::exchange(other.m_size, 0)) {}

Buffer& Buffer::operator=(Buffer&& other) noexcept {
    // Moving onto itself would drop the buffer.
    if (this != &other) {
        m_id = std::exchange(other.m_id, 0);
        m_size = std::exchange(other.m_size, 0);
    }

    return *this;
}

void Buffer::write(std::span<const std::byte> bytes, Usage usage) {
    // The first write makes it.
    if (m_id == 0) {
        m_id = backend().make_buffer();
    }

    stats::count_buffer_upload(bytes.size());
    backend().write_buffer(m_id, bytes.data(), bytes.size(), usage);
    m_size = bytes.size();
}

void Buffer::reserve(std::size_t size, Usage usage) {
    // The first call makes it.
    if (m_id == 0) {
        m_id = backend().make_buffer();
    }

    backend().write_buffer(m_id, nullptr, size, usage);
    m_size = size;
}

void Buffer::update(std::size_t offset, std::span<const std::byte> bytes) {
    // The GPU would read past the end of a buffer that is too short.
    if (offset > m_size || bytes.size() > m_size - offset) {
        throw std::invalid_argument("a buffer's update does not fit in it");
    }

    // An empty update changes nothing.
    if (!bytes.empty()) {
        stats::count_buffer_upload(bytes.size());
        backend().update_buffer(m_id, offset, bytes);
    }
}

void Buffer::release() {
    // Nothing was made before the first write.
    if (m_id != 0) {
        backend().free_buffer(m_id);
    }

    m_id = 0;
    m_size = 0;
}

void TexelBuffer::write(std::span<const std::byte> bytes, Format format, Usage usage) {
    m_buffer.write(bytes, usage);
    show(format);
}

void TexelBuffer::reserve(std::size_t size, Format format, Usage usage) {
    m_buffer.reserve(size, usage);
    show(format);
}

void TexelBuffer::update(std::size_t offset, std::span<const std::byte> bytes) {
    m_buffer.update(offset, bytes);
}

void TexelBuffer::show(Format format) {
    // The texture keeps showing the buffer when only its bytes change.
    if (m_texture != 0 && m_format == format) {
        return;
    }

    // The first write makes it.
    if (m_texture == 0) {
        m_texture = backend().make_texture();
    }

    backend().view_buffer(m_texture, format, m_buffer.id());
    m_format = format;
}

void TexelBuffer::release() {
    // Nothing was made before the first write.
    if (m_texture != 0) {
        backend().free_texture(m_texture);
    }

    m_texture = 0;
    m_buffer.release();
}

Texture::Texture(Texture&& other) noexcept
    : m_id(std::exchange(other.m_id, 0)),
      m_width(std::exchange(other.m_width, 0)),
      m_height(std::exchange(other.m_height, 0)) {}

Texture& Texture::operator=(Texture&& other) noexcept {
    // Moving onto itself would drop the texture.
    if (this != &other) {
        m_id = std::exchange(other.m_id, 0);
        m_width = std::exchange(other.m_width, 0);
        m_height = std::exchange(other.m_height, 0);
    }

    return *this;
}

bool Texture::make(const TextureDesc& desc, std::span<const std::byte> pixels) {
    // Without pixels only its place is made.
    if (pixels.empty()) {
        return make(desc, std::span<const std::span<const std::byte>>{});
    }

    return make(desc, std::span(&pixels, 1));
}

bool Texture::make(const TextureDesc& desc, std::span<const std::span<const std::byte>> levels) {
    int width = desc.width;
    int height = desc.height;

    // The GPU would read past the end of a picture that is too short.
    for (const std::span<const std::byte> level : levels) {
        // Each level is given whole.
        if (level.size() != picture_bytes(desc.format, width, height)) {
            throw std::invalid_argument("a texture's size does not match its pixels");
        }

        width = std::max(width / 2, 1);
        height = std::max(height / 2, 1);
    }

    // The first call makes it.
    if (m_id == 0) {
        m_id = backend().make_texture();
    }

    m_width = desc.width;
    m_height = desc.height;

    // No device takes a texture without a pixel.
    if (width <= 0 || height <= 0) {
        return false;
    }

    std::uint64_t bytes = picture_bytes(desc.format, desc.width, desc.height);

    // The smaller copies made from the picture take a third more.
    if (desc.sampler.reduced == Filter::Smooth && levels.size() == 1) {
        bytes += bytes / 3;
    }

    // Every level given is uploaded.
    if (!levels.empty()) {
        const std::uint64_t given = std::accumulate(
            levels.begin(),
            levels.end(),
            std::uint64_t{0},
            [](std::uint64_t sum, std::span<const std::byte> level) { return sum + level.size(); }
        );

        stats::count_upload(given);
        bytes = std::max(bytes, given);
    }

    stats::size_texture(m_id, bytes);

    return backend().write_texture(m_id, desc, levels);
}

void Texture::write(int width, int height, std::span<const std::uint8_t> rgba, Filter filter) {
    const std::size_t size = picture_bytes(Format::Rgba8, width, height);

    // The GPU would read past the end of a picture that is too short.
    if (width <= 0 || height <= 0 || rgba.size() < size) {
        throw std::invalid_argument("a texture's size does not match its pixels");
    }

    const TextureDesc desc{
        .width = width,
        .height = height,
        .sampler =
            {.enlarged = filter == Filter::Nearest ? filter : Filter::Linear, .reduced = filter},
    };

    make(desc, std::as_bytes(rgba.first(size)));
}

void Texture::update(const Rect& area, std::span<const std::byte> pixels) {
    // The backend does not check what it copies into.
    if (area.x < 0 || area.y < 0 || area.width > m_width - area.x
        || area.height > m_height - area.y) {
        throw std::invalid_argument("a texture's update does not fit in it");
    }

    stats::count_upload(pixels.size());
    backend().update_texture(m_id, area, pixels);
}

bool Texture::copy_from(const RenderTarget& target) {
    const bool sized = m_id != 0 && m_width == target.width && m_height == target.height;

    // A new size needs new storage; a texture without any cannot be read by a draw.
    if (!sized && !make({.width = target.width, .height = target.height})) {
        release();
        return false;
    }

    backend().copy_to_texture(target.framebuffer, m_id, m_width, m_height);

    return true;
}

void Texture::release() {
    // Nothing was made before the first write.
    if (m_id != 0) {
        stats::size_texture(m_id, 0);
        backend().free_texture(m_id);
    }

    m_id = 0;
    m_width = 0;
    m_height = 0;
}

bool Surface::make(Format format, int width, int height, int samples) {
    release();
    m_id = backend().make_surface(format, width, height, samples);

    return m_id != 0;
}

void Surface::release() {
    // Nothing was made before the first make().
    if (m_id != 0) {
        backend().free_surface(m_id);
    }

    m_id = 0;
}

bool Framebuffer::make(const Attachments& pictures) {
    release();
    m_id = backend().make_framebuffer(pictures);

    return m_id != 0;
}

void Framebuffer::release() {
    // Nothing was made before the first make().
    if (m_id != 0) {
        backend().free_framebuffer(m_id);
    }

    m_id = 0;
}

namespace {
// Reads `area` of `framebuffer` into `values`, four for each pixel.
template <typename Value>
void read_checked(unsigned framebuffer, const Rect& area, std::span<Value> values) {
    // The backend would write past the end of memory that is too small.
    if (area.width <= 0 || area.height <= 0
        || values.size() / 4 / static_cast<std::size_t>(area.width)
               < static_cast<std::size_t>(area.height)) {
        throw std::invalid_argument("the pixels read do not fit in the memory given for them");
    }

    backend().read(framebuffer, area, std::is_same_v<Value, float>, values.data());
}
}  // namespace

void read(unsigned framebuffer, const Rect& area, std::span<std::byte> bytes) {
    read_checked(framebuffer, area, bytes);
}

void read(unsigned framebuffer, const Rect& area, std::span<float> values) {
    read_checked(framebuffer, area, values);
}

}  // namespace openrac::renderer::gpu
