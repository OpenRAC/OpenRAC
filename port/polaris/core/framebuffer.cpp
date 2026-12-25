// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The off-screen render target's code (framebuffer.h): making its colour and depth storage
// (multisampled when asked), resolving the samples, reading the pixels back, and scaling the
// picture into another framebuffer.

#include "polaris/core/framebuffer.h"

#include <algorithm>
#include <format>
#include <stdexcept>

#include "polaris/core/frame/colour_transfer.h"
#include "polaris/core/precise_depth.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/target.h"

namespace openrac::renderer {

bool precise_depth() {
    return gpu::limits().precise_depth;
}

// release() frees the pictures while the device is open.
FrameBuffer::~FrameBuffer() = default;

int FrameBuffer::max_samples() {
    return gpu::limits().samples;
}

bool FrameBuffer::make_colour(bool float_colour, bool storage) {
    return m_colour.make(
        {.width = m_width,
         .height = m_height,
         .format = float_colour ? gpu::Format::Rgba16Float : gpu::Format::Rgba8,
         .storage = storage}
    );
}

bool FrameBuffer::make_depth(gpu::Format format) {
    return m_depth_texture.make(
        {.width = m_width, .height = m_height, .format = format, .sampler = gpu::kNearest}
    );
}

bool FrameBuffer::fail(std::string_view what, std::string& error) {
    error = std::format(
        "the device cannot make a {} framebuffer {}x{} with {} sample(s)",
        what,
        m_width,
        m_height,
        m_samples
    );
    release();

    return false;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
bool FrameBuffer::create(
    int width, int height, std::string& error, int samples, bool texture_depth, bool float_colour
) {
    return create_target({width, height, samples, texture_depth, float_colour}, error);
}

bool FrameBuffer::make_pictures(const TargetRequest& request) {
    const auto depth =
        precise_depth() ? gpu::Format::Depth32FloatStencil8 : gpu::Format::Depth24Stencil8;
    const bool several = m_samples > 1;

    // The colour a shader reads, and the depth it reads or does not.
    if (!make_colour(request.float_colour)
        || !(
            request.texture_depth ? make_depth(depth)
                                  : m_depth.make(depth, m_width, m_height, m_samples)
        )) {
        return false;
    }

    // A plain target draws into its texture.
    if (!several) {
        return m_framebuffer.make(
            {.colour_texture = m_colour.id(),
             .depth_texture = m_depth_texture.id(),
             .depth_surface = m_depth.id()}
        );
    }

    const auto colour = request.float_colour ? gpu::Format::Rgba16Float : gpu::Format::Rgba8;

    // A multisampled one draws into a buffer of its own, resolved into the texture.
    return m_multisample.make(colour, m_width, m_height, m_samples)
           && m_framebuffer.make(
               {.colour_surface = m_multisample.id(), .depth_surface = m_depth.id()}
           )
           && m_resolve.make({.colour_texture = m_colour.id()});
}

bool FrameBuffer::create_target(const TargetRequest& request, std::string& error) {
    release();
    m_width = request.width;
    m_height = request.height;
    m_samples = gpu::samples_for(std::max(request.samples, 1));
    m_float = request.float_colour;

    // Only a single-sample depth can be a texture, so a multisampled one is refused.
    if (request.texture_depth && m_samples != 1) {
        error = "sampleable depth requires a single-sample target";
        release();
        return false;
    }

    return make_pictures(request) || fail("colour", error);
}

bool FrameBuffer::create_colour(int width, int height, std::string& error, bool plain_depth) {
    release();
    m_width = width;
    m_height = height;

    // The depth is only tested against, never sampled.
    const bool made =
        make_colour(false) && (!plain_depth || m_depth.make(gpu::Format::Depth24, width, height))
        && m_framebuffer.make({.colour_texture = m_colour.id(), .depth_surface = m_depth.id()});

    return made || fail("colour-only", error);
}

bool FrameBuffer::create_depth(int width, int height, std::string& error) {
    release();
    m_width = width;
    m_height = height;

    const bool made = make_depth(gpu::Format::Depth32Float)
                      && m_framebuffer.make({.depth_texture = m_depth_texture.id()});

    return made || fail("depth-only", error);
}

void FrameBuffer::release() {
    m_framebuffer.release();
    m_resolve.release();
    m_colour.release();
    m_depth_texture.release();
    m_depth.release();
    m_multisample.release();
    m_samples = 1;
    m_compute_writes = false;
    m_samples_let_go = false;
    m_width = 0;
    m_height = 0;
}

bool FrameBuffer::let_compute_write() {
    m_compute_writes = m_compute_writes || make_colour(m_float, true);

    return m_compute_writes;
}

void FrameBuffer::write(std::span<const std::uint8_t> rgba) {
    // Half floats are only ever drawn.
    if (m_float) {
        throw std::invalid_argument("a framebuffer in half floats takes no bytes");
    }

    m_colour.make({.width = m_width, .height = m_height}, std::as_bytes(rgba));
}

unsigned FrameBuffer::resolved() const {
    // With one sample a pixel the target is its own resolved form.
    if (m_resolve.id() == 0) {
        return m_framebuffer.id();
    }

    // The colour texture already holds the resolved colour; no copy is needed.
    if (m_samples_let_go) {
        return m_resolve.id();
    }

    blit_colour(
        m_framebuffer.id(),
        m_resolve.id(),
        {{0, 0}, {m_width, m_height}, {0, 0}, {m_width, m_height}}
    );

    return m_resolve.id();
}

void FrameBuffer::restore_samples() {
    // The samples still hold the frame unless they were let go.
    if (!m_samples_let_go) {
        return;
    }

    m_samples_let_go = false;

    const gpu::Rect whole{.width = m_width, .height = m_height};

    gpu::copy({m_resolve.id(), m_framebuffer.id(), whole, whole});
    gpu::set_framebuffer(0);
}

std::vector<std::uint8_t> read_rgba(unsigned framebuffer, int width, int height) {
    // There is no image to read until a target has been sized.
    if (width <= 0 || height <= 0) {
        return {};
    }

    const auto row = static_cast<std::size_t>(width) * 4;
    std::vector<std::uint8_t> pixels(row * static_cast<std::size_t>(height));

    gpu::read(
        framebuffer, {.width = width, .height = height}, std::as_writable_bytes(std::span(pixels))
    );

    // The rows run bottom to top.
    for (int y = 0; y < height / 2; ++y) {
        auto top = pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * row);

        auto bottom = pixels.begin()
                      + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(height - 1 - y) * row);
        std::swap_ranges(top, top + static_cast<std::ptrdiff_t>(row), bottom);
    }

    return pixels;
}

std::vector<std::uint8_t> FrameBuffer::read_rgba() const {
    return renderer::read_rgba(resolved(), m_width, m_height);
}

void FrameBuffer::blit_to(unsigned target, int dst_width, int dst_height) const {
    // A multisampled target copies to one of another size only through its resolved colour.
    const unsigned source =
        m_samples_let_go || (m_samples > 1 && (dst_width != m_width || dst_height != m_height))
            ? resolved()
            : m_framebuffer.id();
    blit_colour(
        source,
        target,
        {{0, 0},
         {m_width, m_height},
         {0, 0},
         {dst_width, dst_height},
         dst_width != m_width || dst_height != m_height}
    );
}

}  // namespace openrac::renderer
