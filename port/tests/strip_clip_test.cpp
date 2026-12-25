// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Checks clip_strip_triangle (polaris/features/effects/strip_clip.h) against the rules of rac1's strip
// program: drawn whole, dropped, or cut at the planes, with the colour cut to whole numbers. Also
// checks clip_quad_near, the port's near cut of effect quads.

#include <array>
#include <limits>
#include <vector>

#include "check.h"
#include "polaris/features/effects/strip_clip.h"

namespace {

using openrac::renderer::clip_quad_near;
using openrac::renderer::clip_strip_triangle;
using openrac::renderer::EffectVertex;

// x, y and z as they are, w always 1: the planes sit at +-1.
constexpr std::array<float, 16> kClip = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

// Returns a vertex at (`x`, `y`, `z`) with no texture coordinates and the colour `rgba`.
EffectVertex at(float x, float y, float z, std::uint32_t rgba = 0x80808080) {
    return {x, y, z, 0, 0, rgba};
}

// Returns what clip_strip_triangle makes of `triangle` against the planes at +-1.
std::vector<EffectVertex> cut(const std::array<EffectVertex, 3>& triangle) {
    std::vector<EffectVertex> out;

    clip_strip_triangle(kClip, triangle, out);
    return out;
}

// Returns what clip_quad_near adds for `quad` (near plane at z = 1), or nothing if it is not cut.
std::vector<EffectVertex> cut_quad(const std::array<EffectVertex, 4>& quad) {
    std::vector<EffectVertex> out;

    clip_quad_near(kClip, quad, out);
    return out;
}

// Whether every corner of `out` sits on or in front of the near plane z = 1.
bool in_front(const std::vector<EffectVertex>& out) {
    bool front = true;

    // Each corner against the plane, with room for float error.
    for (const EffectVertex& v : out) {
        front = front && v.z <= 1.0001f;
    }

    return front;
}

// The quad checks: whole, dropped to GL, or cut into one or two pieces.
void check_quads() {
    // All in front, or all behind: not cut.
    CHECK(cut_quad({at(0, 0, 0), at(1, 0, 0), at(0, 1, 0), at(1, 1, 0)}).empty());
    CHECK(cut_quad({at(0, 0, 3), at(1, 0, 3), at(0, 1, 3), at(1, 1, 3)}).empty());
    // The far side behind: one piece, its new corners a third of the way, the colour mixed in a
    // straight line (green 0x30 to 0 is 0x20, red 0 to 0x60 is 0x20).
    {
        const auto out = cut_quad(
            {at(0, 0, 0, 0x50003000),
             at(1, 0, 0, 0x50003000),
             at(0, 1, 3, 0x00000060),
             at(1, 1, 3, 0x00000060)}
        );
        CHECK(out.size() == 4);
        CHECK(in_front(out));
        CHECK(out.size() == 4 && (out[2].rgba & 0xFFFF) == 0x201F);
    }
    // One corner behind: five corners, two pieces. Three behind: three corners, one piece.
    {
        const auto five = cut_quad({at(0, 0, 0), at(1, 0, 0), at(0, 1, 0), at(1, 1, 3)});
        const auto three = cut_quad({at(0, 0, 0), at(1, 0, 3), at(0, 1, 3), at(1, 1, 3)});
        CHECK(five.size() == 8);
        CHECK(three.size() == 4);
        CHECK(in_front(five) && in_front(three));
    }
    // A twisted quad, two opposite corners behind (rac3's Marcadia: the cut read past its table and
    // stopped the game): each triangle cut on its own, one piece each.
    {
        const auto ends = cut_quad({at(0, 0, 3), at(1, 0, 0), at(0, 1, 0), at(1, 1, 3)});
        const auto middle = cut_quad({at(0, 0, 0), at(1, 0, 3), at(0, 1, 3), at(1, 1, 0)});
        CHECK(ends.size() == 8);
        CHECK(middle.size() == 8);
        CHECK(in_front(ends) && in_front(middle));
    }
    // A corner at NaN or infinity is dropped, not cut.
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        CHECK(cut_quad({at(nan, 0, 0), at(1, 0, 3), at(0, 1, 0), at(1, 1, 0)}).empty());
        CHECK(cut_quad({at(0, 0, inf), at(1, 0, 0), at(0, 1, 0), at(1, 1, 0)}).empty());
    }
}

}  // namespace

int main() {
    check_quads();

    // Inside every plane: the triangle as it came.
    {
        const auto out = cut({at(0, 0, 0), at(0.5f, 0, 0), at(0, 0.5f, 0)});
        CHECK(out.size() == 3);
        CHECK(out.size() == 3 && out[1].x == 0.5f && out[2].y == 0.5f);
    }
    // All three past x = w: dropped.
    CHECK(cut({at(2, 0, 0), at(3, 0, 0), at(2, 1, 0)}).empty());
    // All three past y = -w once taken 3 times, though inside the plane itself: dropped.
    CHECK(cut({at(0, -0.5f, 0), at(0.2f, -0.6f, 0), at(5, -0.5f, 0)}).empty());
    // Past the far plane only: not cut.
    CHECK(cut({at(0, 0, 2), at(0.5f, 0, 2), at(0, 0.5f, 2)}).size() == 3);
    // One vertex past x = w: cut into a fan of two triangles, every vertex on or inside the plane.
    {
        const auto out = cut({at(0, 0, 0), at(2, 0, 0, 0x80FF0000), at(0, 0.5f, 0)});
        CHECK(out.size() == 6);
        bool inside = true;

        // Every vertex of the fan has to sit on or inside x = w.
        for (const EffectVertex& v : out) {
            inside = inside && v.x <= 1.0001f;
        }

        CHECK(inside);
        // The cut on the edge from (0,0) to (2,0) is halfway: 0x80 mixed with 0xFF is 191.5,
        // cut to 191 (0xBF).
        bool half = false;

        // One vertex of the fan has to carry the halfway colour.
        for (const EffectVertex& v : out) {
            half = half
                   || (v.x > 0.999f && v.y == 0.0f && (v.rgba & 0xFF) == 0x40
                       && ((v.rgba >> 16) & 0xFF) == 0xBF);
        }

        CHECK(half);
    }
    // One vertex past the near plane z = -w: cut there.
    {
        const auto out = cut({at(0, 0, -3), at(0.5f, 0, 0), at(0, 0.5f, 0)});
        CHECK(out.size() == 6);
        bool near = true;

        // Every vertex of the fan has to sit on or inside the near plane.
        for (const EffectVertex& v : out) {
            near = near && v.z >= -1.0001f;
        }

        CHECK(near);
    }

    return openrac::test::result();
}
