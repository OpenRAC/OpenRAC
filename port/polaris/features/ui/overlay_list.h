// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a mod draws over the game (openrac_overlay, game/common/mod_overlay.cpp), gathered for a
// frame: filled rectangles, text and the mods' pictures (overlay_images.h, interface 1.41) as
// triangles in the game's 512 x 448 picture, in the order they were asked, and a point of the level
// found on that picture. No GPU here: it is plain memory, so it is tested without a window;
// OverlayDraw puts the triangles over the frame.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::renderer::ui {

// The picture the positions are in, whatever the frame's size.
constexpr float kOverlayWidth = 512.0f;
constexpr float kOverlayHeight = 448.0f;

// What one frame may hold: past it a mod's drawing is left out, never the frame's time.
constexpr std::size_t kOverlayVerticesMax = 1u << 16;

// A corner of a triangle: where in the picture, where in its picture (0..1 from the top left; 0 for
// a rectangle's or a letter's, which have none) and R G B A.
struct OverlayVertex {
    float x = 0;                         // Across the picture, from its left.
    float y = 0;                         // Down the picture, from its top.
    float u = 0;                         // Across the sampled picture, 0..1.
    float v = 0;                         // Down the sampled picture, 0..1.
    std::array<std::uint8_t, 4> rgba{};  // The colour, R G B A.
};

// How rectangles and text blend over the frame. A value this build does not know is refused, never
// drawn some other way.
enum class OverlayBlend : std::uint32_t {
    Alpha = 0,     // the colour by its alpha over the frame's (straight, not premultiplied)
    Add = 1,       // the frame's colour plus the colour times its alpha
    Subtract = 2,  // the frame's colour minus the colour times its alpha, not below 0
};

// Whether `blend` is one this build draws.
bool overlay_blend_known(std::uint32_t blend);

// A run of vertices that share one blend mode and one picture: one call to the GPU. The list keeps
// the order of what was asked, merging neighbours that share both, so a frame of rectangles and
// text with one blend stays one run.
struct OverlayBatch {
    std::uint32_t first = 0;                   // The first vertex.
    std::uint32_t count = 0;                   // How many vertices the run has.
    OverlayBlend blend = OverlayBlend::Alpha;  // How the run blends over the frame.
    int image = 0;  // The picture (overlay_images.h) the run samples; 0 for none (plain colour).
};

// One frame's rectangles and text, in the order drawn.
class OverlayList {
public:
    // Starts a frame shown `aspect` wide to 1 tall; text keeps its shape on any aspect. Rectangles
    // and text are blended as Alpha until set_blend says otherwise.
    void begin(float aspect);

    // How the rectangles and text that follow are laid over the frame. False, and nothing changed,
    // for a blend this build lacks.
    bool set_blend(std::uint32_t blend);

    // A rectangle from (x, y), its top left, of `colour` (0xRRGGBBAA).
    void rect(float x, float y, float w, float h, std::uint32_t colour);

    // One line of UTF-8 from (x, y), its top left, `height` tall, in the font of canvas.h: letters
    // as capitals, a character the font lacks as a blank cell.
    void text(float x, float y, float height, std::uint32_t colour, std::string_view line);

    // How wide `line` is at `height`, in the picture's units.
    [[nodiscard]] float text_width(float height, std::string_view line) const;

    // Picture `image` centred on (x, y), `w` by `h` in the picture's units down (so that it keeps
    // its shape on any aspect: w == h is square as shown), turned `angle` radians counter-clockwise
    // as shown, each texel times `colour` (0xRRGGBBAA). Nothing for an id of 0 or below or a size
    // that is not above 0.
    void image(int image, float x, float y, float w, float h, float angle, std::uint32_t colour);

    // Picture `image` over the four corners `xy` (x, y pairs in the picture's units: top left, top
    // right, bottom left, bottom right, as given, not kept in shape) from the places `uv` in the
    // picture (0..1 from its top left), each texel times `colour`.
    void image_quad(
        int image,
        const std::array<float, 8>& xy,
        const std::array<float, 8>& uv,
        std::uint32_t colour
    );

    // The aspect begin() was given (the frame's width to its height, as shown).
    [[nodiscard]] float aspect() const { return m_aspect; }

    // Returns the frame's vertices so far.
    [[nodiscard]] std::span<const OverlayVertex> vertices() const { return m_vertices; }

    // Returns the frame's runs so far, in the order drawn.
    [[nodiscard]] std::span<const OverlayBatch> batches() const { return m_batches; }

private:
    // Appends the quad's two triangles to the batch of `blend` and `image`.
    void quad(OverlayBlend blend, int image, const std::array<OverlayVertex, 4>& corners);

    // Appends one glyph of canvas.h's font from (x, y), its top left, each of its pixels `pixel`
    // wide and tall: a rectangle per run of lit pixels in a row.
    void glyph(
        const char* rows, float x, float y, std::array<float, 2> pixel, std::uint32_t colour
    );

    float m_aspect = 4.0f / 3.0f;                // The frame's width to its height, as shown.
    OverlayBlend m_blend = OverlayBlend::Alpha;  // The blend of what is asked next.
    std::vector<OverlayVertex> m_vertices;       // The frame's vertices.
    std::vector<OverlayBatch> m_batches;         // The frame's runs over m_vertices.
};

// Where `world` is on the picture with this camera, into `x` and `y`: true when it is in front of
// the camera and on the picture.
bool overlay_project(
    const Mat4& view, const Mat4& projection, const Vec3& world, float& x, float& y
);

// 1 up to `near_distance`, falling to 0 at `far_distance`.
float overlay_fade(float distance, float near_distance, float far_distance);

}  // namespace openrac::renderer::ui
