// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The strip program's triangle cut of strip_clip.h, plane by plane.

#include "polaris/features/effects/strip_clip.h"

#include <cmath>
#include <cstdint>

namespace openrac::renderer {

namespace {

// effect.vert's depth push: z gains this times w before the GPU tests it (seen in effect.vert).
constexpr float kNearBias = 6.0e-7f;
// The plane number of the port's near plane, after the strip program's five.
constexpr int kPortNear = 5;

// A vertex while it is cut: its place in clip space, its world position, ST and colour.
struct ClipVertex {
    std::array<float, 4> p{};                 // Its place in clip space: x, y, z, w.
    float x = 0, y = 0, z = 0, s = 0, t = 0;  // Its world position and ST.
    std::array<float, 4> rgba{};              // Its colour, one float per byte.
};

// CLIP's bits for one vertex: +x 1, -x 2, +y 4, -y 8, +z 16, -z 32, each against |w|.
unsigned clip_flags(const std::array<float, 4>& p, float scale) {
    const float w = std::fabs(p[3]);
    const float x = p[0] * scale;
    const float y = p[1] * scale;

    return (x > w ? 1u : 0u) | (x < -w ? 2u : 0u) | (y > w ? 4u : 0u) | (y < -w ? 8u : 0u)
           | (p[2] > w ? 16u : 0u) | (p[2] < -w ? 32u : 0u);
}

// Returns the vertex `k` of the way from `a` to `b`, every field mixed alike.
ClipVertex mix(const ClipVertex& a, const ClipVertex& b, float k) {
    ClipVertex v;

    // The clip-space place and the colour, one channel at a time.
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
    // The planes in the order the program cuts them.
    switch (plane) {
        case 0:
            return v.p[3] + v.p[2];  // z = -w
        case 1:
            return v.p[3] + v.p[0];  // x = -w
        case 2:
            return v.p[3] - v.p[0];  // x = w
        case 3:
            return v.p[3] + v.p[1];  // y = -w
        case kPortNear:
            return v.p[3] - (v.p[2] + kNearBias * v.p[3]);  // the GPU's test of effect.vert
        default:
            return v.p[3] - v.p[1];  // y = w
    }
}

// Whether CLIP calls a vertex past one plane.
bool outside(const ClipVertex& v, int plane) {
    static constexpr std::array<unsigned, 5> kBit = {32, 2, 1, 8, 4};

    // The port's near plane is the GPU's test, not a CLIP bit.
    if (plane == kPortNear) {
        return inside(v, plane) < 0.0f;
    }

    return (clip_flags(v.p, 1.0f) & kBit[static_cast<std::size_t>(plane)]) != 0;
}

// One plane's cut over the polygon, edge by edge from the last vertex to the first, as the program
// walks it: an edge leaving keeps its cut, one coming back the cut and its end.
std::vector<ClipVertex> cut(const std::vector<ClipVertex>& polygon, int plane) {
    std::vector<ClipVertex> out;

    // Each edge ends at polygon[i] and starts at the vertex before it, wrapping round.
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const ClipVertex& from = polygon[(i + polygon.size() - 1) % polygon.size()];
        const ClipVertex& to = polygon[i];
        const bool from_out = outside(from, plane);
        const bool to_out = outside(to, plane);

        // An edge wholly outside adds nothing.
        if (from_out && to_out) {
            continue;
        }

        // An edge that crosses the plane adds the point where it crosses.
        if (from_out || to_out) {
            const float a = inside(from, plane);
            const float b = inside(to, plane);

            out.push_back(mix(from, to, a / (a - b)));
        }

        // An end inside the plane is kept.
        if (!to_out) {
            out.push_back(to);
        }
    }

    return out;
}

// Returns `v` as a vertex to draw, its colour cut to whole bytes.
EffectVertex effect_vertex(const ClipVertex& v) {
    std::uint32_t rgba = 0;

    // One byte per channel, red in the lowest.
    for (int i = 0; i < 4; ++i) {
        // FTOI0 cuts towards zero; the bytes stay in 0..255.
        const float byte = std::fmin(std::fmax(v.rgba[i], 0.0f), 255.0f);

        rgba |= static_cast<std::uint32_t>(byte) << (8 * i);
    }

    return {v.x, v.y, v.z, v.s, v.t, rgba};
}

// Returns `e` put in clip space by `clip`, with its colour as floats.
ClipVertex clip_vertex(const std::array<float, 16>& clip, const EffectVertex& e) {
    ClipVertex v;

    // One row of the matrix and one colour byte per step.
    for (int r = 0; r < 4; ++r) {
        v.p[r] = clip[r] * e.x + clip[4 + r] * e.y + clip[8 + r] * e.z + clip[12 + r];
        v.rgba[r] = static_cast<float>((e.rgba >> (8 * r)) & 0xFF);
    }

    v.x = e.x;
    v.y = e.y;
    v.z = e.z;
    v.s = e.s;
    v.t = e.t;

    return v;
}

// Adds the two triangles of the strip `quad` to `out`, each cut at the near plane on its own, as
// pieces of four corners in strip order.
void cut_quad_triangles(const std::array<ClipVertex, 4>& quad, std::vector<EffectVertex>& out) {
    // The triangles 0 1 2 and 1 2 3.
    for (std::size_t first = 0; first < 2; ++first) {
        const std::vector<ClipVertex> part =
            cut({quad[first], quad[first + 1], quad[first + 2]}, kPortNear);

        // A triangle wholly behind leaves nothing.
        if (part.size() < 3) {
            continue;
        }

        // A cut triangle has 3 corners (the last one twice) or 4.
        out.push_back(effect_vertex(part[0]));
        out.push_back(effect_vertex(part[1]));
        out.push_back(effect_vertex(part.size() > 3 ? part[3] : part[2]));
        out.push_back(effect_vertex(part[2]));
    }
}

}  // namespace

bool clip_quad_near(
    const std::array<float, 16>& clip,
    const std::array<EffectVertex, 4>& quad,
    std::vector<EffectVertex>& out
) {
    const std::array<ClipVertex, 4> corners{
        clip_vertex(clip, quad[0]),
        clip_vertex(clip, quad[1]),
        clip_vertex(clip, quad[2]),
        clip_vertex(clip, quad[3])
    };
    // The strip 0 1 2, 1 2 3 walks its edge as 0 1 3 2.
    const std::vector<ClipVertex> polygon{corners[0], corners[1], corners[3], corners[2]};
    int behind = 0;

    // A corner at a NaN or infinite place (a teleport, an unset position) cannot be cut: drop the
    // quad, as the GPU would draw garbage from it.
    for (const ClipVertex& v : polygon) {
        for (const float c : v.p) {
            if (!std::isfinite(c)) {
                return true;
            }
        }
    }

    // Count the corners behind the near plane.
    for (const ClipVertex& v : polygon) {
        behind += outside(v, kPortNear) ? 1 : 0;
    }

    // All in front is drawn as it is; all behind is left for the GPU to drop.
    if (behind == 0 || behind == 4) {
        return false;
    }

    const std::vector<ClipVertex> cut_polygon = cut(polygon, kPortNear);

    const std::size_t n = cut_polygon.size();

    // A twisted quad (a strip across a jump, its edge walk crossing itself) can cut to 6 corners, no
    // single polygon in front, and a degenerate one to fewer than 3. Its two triangles are cut apart;
    // what is wholly behind is dropped.
    if (n < 3 || n > 5) {
        cut_quad_triangles(corners, out);

        return true;
    }

    // The cut polygon's corners as pieces of four, in strip order. A cut convex quad has 3 to 5
    // corners: 3 as one piece with its last corner twice, 4 as one, 5 as one and a triangle.
    static constexpr std::array<std::array<std::size_t, 8>, 3> kPieces{
        {{0, 1, 2, 2, 0, 0, 0, 0}, {0, 1, 3, 2, 0, 0, 0, 0}, {0, 1, 4, 2, 2, 3, 4, 4}}
    };
    const auto& order = kPieces[n - 3];

    // Each corner of the one or two pieces.
    for (std::size_t i = 0; i < (n == 5 ? 8u : 4u); ++i) {
        out.push_back(effect_vertex(cut_polygon[order[i]]));
    }

    return true;
}

void clip_strip_triangle(
    const std::array<float, 16>& clip,
    const std::array<EffectVertex, 3>& triangle,
    std::vector<EffectVertex>& out
) {
    std::vector<ClipVertex> polygon(3);
    unsigned any = 0;
    unsigned all = ~0u;
    unsigned all_scaled = ~0u;

    // Each vertex into clip space, with its CLIP bits gathered for the whole triangle.
    for (std::size_t i = 0; i < 3; ++i) {
        const ClipVertex& v = polygon[i] = clip_vertex(clip, triangle[i]);
        const unsigned flags = clip_flags(v.p, 1.0f);

        any |= flags;
        all &= flags;
        all_scaled &= clip_flags(v.p, 3.0f);
    }

    constexpr unsigned kCut = 0x2F;  // every plane but z = w

    // No vertex past a cut plane: drawn whole.
    if ((any & kCut) == 0) {
        out.insert(out.end(), triangle.begin(), triangle.end());
        return;
    }

    // All past the same plane, or the same x or y plane at 3 times: wholly off, dropped.
    if ((all & kCut) != 0 || (all_scaled & 0x0F) != 0) {
        return;
    }

    // The planes one by one, stopping once fewer than three vertices are left.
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
