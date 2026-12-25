// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// An off-screen render target: an RGBA8 colour texture and a depth-stencil
// buffer. The renderer draws a frame into one (OpenGOAL renders the game at
// its own resolution and scales it to the window), and the headless checks
// read their pixels back from one.
//
// With more than one sample a pixel (anti-aliasing) the target drawn into is
// a pair of multisampled buffers, which cannot be sampled, read or scaled:
// the colour texture then belongs to a second framebuffer the samples are
// resolved into (resolved()), as OpenGOAL does for its own multisampled frame.

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

// A framebuffer's colour (one sample a pixel) as RGBA bytes, top row first.
std::vector<std::uint8_t> read_rgba(unsigned framebuffer, int width, int height);

// An off-screen render target: its framebuffers, colour texture and depth, as the file comment
// describes.
//
// Not copyable. The destructor frees nothing: release() frees the pictures, and it must
// run while the graphics device is open.
class FrameBuffer {
public:
    FrameBuffer() = default;
    // Frees nothing; the owner calls release() while the device is open.
    // NOLINTNEXTLINE(performance-trivially-destructible): defined in framebuffer.cpp, which tests replace with stubs of their own
    ~FrameBuffer();
    FrameBuffer(const FrameBuffer&) = delete;
    FrameBuffer& operator=(const FrameBuffer&) = delete;

    // Makes a `width` x `height` target with a colour texture and a depth-stencil, releasing any it
    // held before. False, with `error` set, when the driver cannot complete it.
    // `samples`: 1 for a plain target; more is held to what the driver offers (max_samples()).
    // texture_depth exposes a sampleable depth/stencil texture (single-sample only).
    // float_colour: the colour in half floats (RGBA16F), for an HDR frame (docs/port/HDR.md).
    bool create(
        int width,
        int height,
        std::string& error,
        int samples = 1,
        bool texture_depth = false,
        bool float_colour = false
    );
    // Makes a single-sample RGBA8 target with no depth, for colour copies and readback, or with
    // `plain_depth` a 24-bit depth without stencil. False, with `error` set, when the driver cannot
    // complete it.
    bool create_colour(int width, int height, std::string& error, bool plain_depth = false);
    // Makes a depth-only target: a sampleable depth texture and no colour or stencil at all, for
    // a map that only depth is drawn into (the shadow atlas). A tile-based GPU then gives the
    // pass's tiles no colour storage and has no stencil to keep. colour_texture() is 0. False,
    // with `error` set, when the driver cannot complete it.
    bool create_depth(int width, int height, std::string& error);
    // Frees the pictures and returns the target to its empty state. The device must be open.
    void release();

    // The framebuffer to draw into.
    [[nodiscard]] unsigned id() const { return m_framebuffer.id(); }

    // What was drawn, as a framebuffer with one sample a pixel, for reading it, sampling it or
    // copying it at another size: id() itself, or the multisampled target resolved now.
    // NOLINTNEXTLINE(modernize-use-nodiscard): also called for its side effect, the resolve
    unsigned resolved() const;

    // The samples were resolved into resolve_target() and let go, not stored
    // (vk::resolve_dropping_samples): resolved() gives that colour until the samples are drawn
    // again (samples_written) or given it back (restore_samples).
    void samples_dropped() { m_samples_let_go = true; }

    // The samples were let go (samples_dropped) and nothing has drawn since.
    [[nodiscard]] bool samples_let_go() const { return m_samples_let_go; }

    // Puts the resolved colour back in every sample, for a frame that draws over the last one.
    void restore_samples();

    // A frame draws into the samples anew (it clears them or covers them whole).
    void samples_written() { m_samples_let_go = false; }

    // The resolved colour (after resolved(), when the target is multisampled).
    [[nodiscard]] unsigned colour_texture() const { return m_colour.id(); }

    // Zero for the usual depth, which no shader can read.
    [[nodiscard]] unsigned depth_texture() const { return m_depth_texture.id(); }

    // The samples a pixel the target was made with, after create's clamp.
    [[nodiscard]] int samples() const { return m_samples; }

    // The colour is in half floats (create's float_colour).
    [[nodiscard]] bool float_colour() const { return m_float; }

    // The framebuffer resolved() fills, without filling it; 0 for a target of one sample a pixel.
    [[nodiscard]] unsigned resolve_target() const { return m_resolve.id(); }

    // The most samples a pixel the driver gives a target (1 when it has no multisampling).
    static int max_samples();

    // The target's width in pixels.
    [[nodiscard]] int width() const { return m_width; }

    // The target's height in pixels.
    [[nodiscard]] int height() const { return m_height; }

    // The colour buffer as RGBA bytes, top row first.
    // NOLINTNEXTLINE(modernize-use-nodiscard): also called for its side effect, a synchronous readback
    std::vector<std::uint8_t> read_rgba() const;

    // Makes the colour anew so that compute programs can write it. False when the device cannot; a
    // colour that they write already stays.
    [[nodiscard]] bool let_compute_write();

    // Whether compute programs can write the colour (let_compute_write()).
    [[nodiscard]] bool compute_writes() const { return m_compute_writes; }

    // Replaces the colour with `rgba`, tightly packed bytes of the target's size.
    void write(std::span<const std::uint8_t> rgba);

    // Copy to another framebuffer (0: the window), scaled to fill
    // dst_width x dst_height with linear filtering.
    void blit_to(unsigned target, int dst_width, int dst_height) const;

private:
    // What create() was asked for.
    struct TargetRequest {
        int width = 0;               // Width in pixels.
        int height = 0;              // Height in pixels.
        int samples = 1;             // Samples asked for, before the device holds them.
        bool texture_depth = false;  // True for a sampleable depth texture.
        bool float_colour = false;   // True for RGBA16F colour.
    };

    // Creates the target a create() call asked for.
    bool create_target(const TargetRequest& request, std::string& error);

    // Makes the pictures `request` asks for and the framebuffers over them. False when the device
    // cannot.
    bool make_pictures(const TargetRequest& request);

    // Makes m_colour, a linear-filtered texture of the target's size, RGBA16F when `float_colour`
    // and RGBA8 otherwise, that compute programs can write when `storage`. m_width and m_height must
    // be set first.
    bool make_colour(bool float_colour, bool storage = false);

    // Makes m_depth_texture in `format`, the target's size.
    bool make_depth(gpu::Format format);

    // Releases everything and says in `error` that the target `what` could not be made. False.
    bool fail(std::string_view what, std::string& error);

    gpu::Framebuffer m_framebuffer;  // The framebuffer drawn into.
    gpu::Texture m_colour;           // The colour; empty for a depth-only target.
    gpu::Texture m_depth_texture;    // The depth, when it can be sampled.
    gpu::Surface m_depth;            // The depth, when it cannot.
    gpu::Framebuffer m_resolve;      // The framebuffer holding m_colour, when multisampled.
    gpu::Surface m_multisample;      // The multisampled colour buffer, when multisampled.
    int m_samples = 1;               // Samples a pixel, as the device holds them.
    bool m_float = false;            // True for half-float colour (float_colour()).
    bool m_compute_writes = false;   // True once let_compute_write() made the colour.
    bool m_samples_let_go = false;   // True while the samples are let go (samples_let_go()).
    int m_width = 0;                 // Width in pixels.
    int m_height = 0;                // Height in pixels.
};

}  // namespace openrac::renderer
