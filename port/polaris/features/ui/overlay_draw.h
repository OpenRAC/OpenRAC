// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// An OverlayList's triangles blended over a framebuffer. It keeps its
// program and buffer from the first draw on; the textures it samples are an OverlayTextures', which
// several draws can share. release() frees each while the graphics device is open.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>

#include "polaris/features/ui/overlay_list.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/program.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::ui {

// A texture for each mod's picture (overlay_images.h) drawn, made when first drawn and let go once
// the picture is, and the plain white one rectangles and text sample. One for all the overlay's
// draws, so a picture drawn in two of them is uploaded once: the draws that share it use the same
// textures and run in turn, on the thread
// that holds the graphics, so it has no lock.
class OverlayTextures {
public:
    OverlayTextures() = default;
    OverlayTextures(const OverlayTextures&) = delete;
    OverlayTextures& operator=(const OverlayTextures&) = delete;
    OverlayTextures(OverlayTextures&&) = delete;
    OverlayTextures& operator=(OverlayTextures&&) = delete;
    ~OverlayTextures() = default;

    // The texture of picture `image` (0: the plain white one), made the first time; 0 when there
    // is no such picture.
    unsigned texture(int image);

    // Lets go of the textures of pictures that are gone, once for each change of the pictures.
    void sweep();

    // How many pictures have a texture.
    std::size_t size() const { return m_textures.size(); }

    // Frees the textures; the graphics device is open.
    void release();

private:
    gpu::Texture m_white;                              // The plain white texture.
    std::unordered_map<int, gpu::Texture> m_textures;  // Each picture's texture, by picture id.
    std::uint64_t m_swept = 0;  // overlay_images::changes() at the last sweep.
};

// Draws a frame of what mods put over the game, sampling the shared OverlayTextures. Its shader,
// vertex array and buffer are made on the first draw. Not copyable.
class OverlayDraw {
public:
    // Samples `textures`' textures, which outlives it.
    explicit OverlayDraw(OverlayTextures& textures) : m_textures(textures) {}

    OverlayDraw(const OverlayDraw&) = delete;
    OverlayDraw& operator=(const OverlayDraw&) = delete;
    OverlayDraw(OverlayDraw&&) = delete;
    OverlayDraw& operator=(OverlayDraw&&) = delete;
    ~OverlayDraw() = default;

    // Blends `vertices` over `framebuffer`, `width` x `height` pixels, the picture stretched over
    // it, by alpha and keeping the frame's own alpha. Nothing for no vertices.
    void draw(unsigned framebuffer, int width, int height, std::span<const OverlayVertex> vertices);

    // The same for a frame of rectangles and text with per-batch blend modes: each of `batches`
    // (an OverlayList's, over its `vertices`) in turn, so what was asked first is under what was
    // asked after.
    void draw(
        unsigned framebuffer,
        int width,
        int height,
        std::span<const OverlayVertex> vertices,
        std::span<const OverlayBatch> batches
    );

    // Frees its program and buffer if a draw made them; not the textures (OverlayTextures').
    void release();

private:
    // Builds the program on the first call. False when it did not build, then and on every call
    // after.
    bool ready();

    OverlayTextures& m_textures;  // The shared textures; the caller owns them.
    gpu::Program m_program;       // The overlay's program.
    gpu::Buffer m_vertices;       // The vertices of the frame.
    bool m_failed = false;        // True once the shader failed to build.
};

}  // namespace openrac::renderer::ui
