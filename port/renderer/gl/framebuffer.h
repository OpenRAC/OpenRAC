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
// resolved into (resolved()), as OpenGOAL does for its own multisampled frame. Where the GPU resolves
// the samples itself (resolves_itself()), the second framebuffer holds the texture they go to.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace openrac::renderer {

// A framebuffer's colour (one sample a pixel) as RGBA bytes, top row first.
std::vector<std::uint8_t> read_rgba(unsigned framebuffer, int width, int height);

// An off-screen render target: its framebuffers, colour texture and depth, as the file comment
// describes.
//
// Not copyable. The destructor frees nothing: release() frees the GL objects, and it must run
// while the GL context exists.
class FrameBuffer {
public:
    FrameBuffer() = default;
    // Frees nothing; the owner calls release() while the context exists.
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
    // Makes a single-sample RGBA8 target with no depth, for colour copies and readback. False,
    // with `error` set, when the driver cannot complete it.
    bool create_colour(int width, int height, std::string& error);
    // Makes a depth-only target: a sampleable depth texture and no colour or stencil at all, for
    // a map that only depth is drawn into (the shadow atlas). A tile-based GPU then gives the
    // pass's tiles no colour storage and has no stencil to keep. colour_texture() is 0. False,
    // with `error` set, when the driver cannot complete it.
    bool create_depth(int width, int height, std::string& error);
    // Frees the GL objects and returns the target to its empty state. The GL context must exist.
    void release();

    // The framebuffer to draw into.
    [[nodiscard]] unsigned id() const { return m_framebuffer; }

    // What was drawn, as a framebuffer with one sample a pixel, for reading it, sampling it or
    // copying it at another size: id() itself, or the multisampled target resolved now.
    // NOLINTNEXTLINE(modernize-use-nodiscard): also called for its side effect, the resolve
    unsigned resolved() const;

    // The samples were resolved into resolve_target() and let go, not stored (on Vulkan,
    // vkgl::resolve_dropping_samples): resolved() gives that colour until the samples are drawn
    // again (samples_written) or given it back (restore_samples).
    void samples_dropped() { m_samples_let_go = true; }

    // The samples were let go (samples_dropped) and nothing has drawn since.
    [[nodiscard]] bool samples_let_go() const { return m_samples_let_go; }

    // Puts the resolved colour back in every sample, for a frame that draws over the last one
    // (as GL_EXT_multisampled_render_to_texture does on a phone's GL).
    void restore_samples();

    // A frame draws into the samples anew (it clears them or covers them whole).
    void samples_written() { m_samples_let_go = false; }

    // The resolved colour (after resolved(), when the target is multisampled).
    [[nodiscard]] unsigned colour_texture() const { return m_colour; }

    // Zero for the usual renderbuffer-backed depth target.
    [[nodiscard]] unsigned depth_texture() const { return m_texture_depth ? m_depth : 0; }

    // The samples a pixel the target was made with, after create's clamp.
    [[nodiscard]] int samples() const { return m_samples; }

    // The colour is in half floats (create's float_colour).
    [[nodiscard]] bool float_colour() const { return m_float; }

    // The framebuffer resolved() fills, without filling it; 0 for a target of one sample a pixel.
    [[nodiscard]] unsigned resolve_target() const { return m_resolve; }

    // The samples are resolved into the colour texture by the GPU itself, as they are written out
    // (GL_EXT_multisampled_render_to_texture): resolve_target() can be read at any time, with
    // nothing to copy first.
    [[nodiscard]] bool resolves_itself() const { return m_implicit; }

    // The most samples a pixel the driver gives a target (1 when it has no multisampling).
    static int max_samples();

    // The target's width in pixels.
    [[nodiscard]] int width() const { return m_width; }

    // The target's height in pixels.
    [[nodiscard]] int height() const { return m_height; }

    // The colour buffer as RGBA bytes, top row first.
    // NOLINTNEXTLINE(modernize-use-nodiscard): also called for its side effect, a synchronous readback
    std::vector<std::uint8_t> read_rgba() const;

    // Copy to another framebuffer (0: the window), scaled to fill
    // dst_width x dst_height with linear filtering.
    void blit_to(unsigned target, int dst_width, int dst_height) const;

private:
    // Selects whether target creation may use the implicit resolve extension.
    enum class ResolveMode {
        AllowImplicit,
        ExplicitOnly
    };

    // What create() was asked for.
    struct TargetRequest {
        int width = 0;               // Width in pixels.
        int height = 0;              // Height in pixels.
        int samples = 1;             // Samples asked for, before max_samples() holds them.
        bool texture_depth = false;  // True for a sampleable depth texture.
        bool float_colour = false;   // True for RGBA16F colour.
    };

    // Creates the target, retrying with an explicit resolve if implicit setup is rejected.
    bool create_target(const TargetRequest& request, std::string& error, ResolveMode resolve_mode);

    // Attaches multisampled colour and gives the bound depth renderbuffer its samples, for an
    // explicit resolve. The target's framebuffer is bound.
    void attach_explicit_samples(unsigned colour_format, unsigned depth_format);

    // Makes the single-sample depth (a texture when `texture_depth`, else storage for the bound
    // renderbuffer) and attaches the colour texture. The target's framebuffer is bound.
    void attach_single_sample(bool texture_depth, bool float_depth, unsigned depth_format);

    // Releases what it held, keeps the request's sizes, makes the colour texture, the depth's
    // renderbuffer (unless the depth is a texture) and the framebuffer, and leaves both bound.
    // False, with `error` set and nothing held, for a multisampled sampleable depth.
    bool begin_target(const TargetRequest& request, std::string& error);

    // Attaches the depth (a texture when `texture_depth`, else the renderbuffer) and returns the
    // framebuffer's status, after making the resolve framebuffer of a multisampled target; leaves
    // framebuffer 0 bound.
    unsigned attach_depth_and_check(bool texture_depth);

    // Makes m_colour, a linear-filtered texture of the target's size, RGBA16F when `float_colour`
    // and RGBA8 otherwise. m_width and m_height must be set first.
    void allocate_colour(bool float_colour);

    unsigned m_framebuffer = 0;    // The framebuffer drawn into; 0 when empty.
    unsigned m_colour = 0;         // The colour texture; 0 for a depth-only target.
    unsigned m_depth = 0;          // The depth, a texture or a renderbuffer by m_texture_depth.
    bool m_texture_depth = false;  // True when m_depth is a texture.
    unsigned m_resolve = 0;        // The framebuffer holding m_colour, when multisampled.
    unsigned m_multisample = 0;    // The multisampled colour buffer of an explicit resolve.
    int m_samples = 1;             // Samples a pixel, after the clamp to max_samples().
    bool m_implicit = false;       // True when the GPU resolves itself (resolves_itself()).

    bool m_float = false;           // True for half-float colour (float_colour()).
    bool m_samples_let_go = false;  // True while the samples are let go (samples_let_go()).
    int m_width = 0;                // Width in pixels.
    int m_height = 0;               // Height in pixels.
};

}  // namespace openrac::renderer
