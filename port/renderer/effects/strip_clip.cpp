// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "renderer/effects/strip_clip.h"

#include <cmath>
#include <cstdint>

namespace openrac::renderer {

namespace {

// A vertex while it is cut: its place in clip space, its world position, ST and colour.
struct ClipVertex {
    std::array<float, 4> p{};
    float x = 0, y = 0, z = 0, s = 0, t = 0;
    std::array<float, 4> rgba{};
};

// CLIP's bits for one vertex: +x 1, -x 2, +y 4, -y 8, +z 16, -z 32, each against |w|.
unsigned clip_flags(const std::array<float, 4>& p, float scale) {
    const float w = std::fabs(p[3]);
    const float x = p[0] * scale, y = p[1] * scale;

    return (x > w ? 1u : 0u) | (x < -w ? 2u : 0u) | (y > w ? 4u : 0u) | (y < -w ? 8u : 0u)
           | (p[2] > w ? 16u : 0u) | (p[2] < -w ? 32u : 0u);
}

ClipVertex mix(const ClipVertex& a, const ClipVertex& b, float k) {
    ClipVertex v;

    for (int i = 0; i < 4; ++i) {
        v.p[i] = a.p[i] + (b.p[i] - a.p[i]) * k;
        v.rgba[i] = a.rgba[i] + (b.rgba[i] - a.rgba[i]) * k;
    }

    v.x = a.x + (b.x - a.x) * k;
    v.y = a.y + (b.y - a.y) * k;
    v.z = a.z + (b.z - a.z) * k;
    v.s = a.s + (b.s - a.s) * k;
    v.t = a.t + (b.t - a.t) * k;

    return v;
}

// The distance to one plane, positive inside: the program's numerator (w + z for z = -w).
float inside(const ClipVertex& v, int plane) {
    switch (plane) {
        case 0:
            return v.p[3] + v.p[2];  // z = -w
        case 1:
            return v.p[3] + v.p[0];  // x = -w
        case 2:
            return v.p[3] - v.p[0];  // x = w
        case 3:
            return v.p[3] + v.p[1];  // y = -w
        default:
            return v.p[3] - v.p[1];  // y = w
    }
}

// Whether CLIP calls a vertex past one plane.
bool outside(const ClipVertex& v, int plane) {
    static constexpr std::array<unsigned, 5> kBit = {32, 2, 1, 8, 4};

    return (clip_flags(v.p, 1.0f) & kBit[static_cast<std::size_t>(plane)]) != 0;
}

// One plane's cut over the polygon, edge by edge from the last vertex to the first, as the program
// walks it: an edge leaving keeps its cut, one coming back the cut and its end.
std::vector<ClipVertex> cut(const std::vector<ClipVertex>& polygon, int plane) {
    std::vector<ClipVertex> out;

    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const ClipVertex& from = polygon[(i + polygon.size() - 1) % polygon.size()];
        const ClipVertex& to = polygon[i];
        const bool from_out = outside(from, plane), to_out = outside(to, plane);

        if (from_out && to_out) {
            continue;
        }

        if (from_out || to_out) {
            const float a = inside(from, plane), b = inside(to, plane);

            out.push_back(mix(from, to, a / (a - b)));
        }

        if (!to_out) {
            out.push_back(to);
        }
    }

    return out;
}

EffectVertex effect_vertex(const ClipVertex& v) {
    std::uint32_t rgba = 0;

    for (int i = 0; i < 4; ++i) {
        // FTOI0 cuts towards zero; the bytes stay in 0..255.
        const float byte = std::fmin(std::fmax(v.rgba[i], 0.0f), 255.0f);

        rgba |= static_cast<std::uint32_t>(byte) << (8 * i);
    }

    return {v.x, v.y, v.z, v.s, v.t, rgba};
}

}  // namespace

void clip_strip_triangle(
    const std::array<float, 16>& clip,
    const std::array<EffectVertex, 3>& triangle,
    std::vector<EffectVertex>& out
) {
    std::vector<ClipVertex> polygon(3);
    unsigned any = 0, all = ~0u, all_scaled = ~0u;

    for (std::size_t i = 0; i < 3; ++i) {
        const EffectVertex& e = triangle[i];
        ClipVertex& v = polygon[i];

        for (int r = 0; r < 4; ++r) {
            v.p[r] = clip[r] * e.x + clip[4 + r] * e.y + clip[8 + r] * e.z + clip[12 + r];
            v.rgba[r] = static_cast<float>((e.rgba >> (8 * r)) & 0xFF);
        }

        v.x = e.x;
        v.y = e.y;
        v.z = e.z;
        v.s = e.s;
        v.t = e.t;
        const unsigned flags = clip_flags(v.p, 1.0f);

        any |= flags;
        all &= flags;
        all_scaled &= clip_flags(v.p, 3.0f);
    }

    constexpr unsigned kCut = 0x2F;  // every plane but z = w

    if ((any & kCut) == 0) {
        out.insert(out.end(), triangle.begin(), triangle.end());
        return;
    }

    if ((all & kCut) != 0 || (all_scaled & 0x0F) != 0) {
        return;
    }

    for (int plane = 0; plane < 5 && polygon.size() >= 3; ++plane) {
        polygon = cut(polygon, plane);
    }

    // The GS draws the cut polygon as a fan from its first vertex.
    for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
        out.push_back(effect_vertex(polygon[0]));
        out.push_back(effect_vertex(polygon[i]));
        out.push_back(effect_vertex(polygon[i + 1]));
    }
}

}  // namespace openrac::renderer
