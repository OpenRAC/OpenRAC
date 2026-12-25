// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// tie_relight.h's relighting: the directional pass, the point lights' pass and the class's remap,
// each in the vector unit's float32 steps rounded toward zero, after the editor's
// extractor/gc_tie_colours.py.

#include "polaris/features/scene/tie_relight.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace openrac::scene {

namespace {

// A double result as float32 rounded toward zero, the vector unit's rounding (gc_tie_colours._t32).
float t32(double x) {
    // Zero is exact in float32 and needs no rounding.
    if (x == 0.0) {
        return 0.0f;
    }

    const float f = static_cast<float>(x);

    // The cast rounded to nearest; a result that grew in magnitude is stepped back toward zero.
    if (std::fabs(static_cast<double>(f)) > std::fabs(x)) {
        // One step toward zero, as std::nextafter(f, 0.0f) but without the library call: f is
        // not zero here, so its magnitude bits drop by one for either sign.
        return std::bit_cast<float>(std::bit_cast<std::uint32_t>(f) - 1u);
    }

    return f;
}

// Returns `a` times `b` as the vector unit gives it, rounded toward zero.
float mul(float a, float b) {
    return t32(static_cast<double>(a) * static_cast<double>(b));
}

// Returns `a` plus `b` as the vector unit gives it, rounded toward zero.
float add(float a, float b) {
    return t32(static_cast<double>(a) + static_cast<double>(b));
}

// The executable's table of (cos, sin) of k turns / 256 that a slot's normal code indexes.
const std::array<std::array<float, 2>, 256>& trig() {
    static const auto table = [] {
        std::array<std::array<float, 2>, 256> t{};

        // Fill the table once, one entry per 256th of a turn.
        for (int k = 0; k < 256; ++k) {
            const double a = k * 2.0 * 3.14159265358979323846 / 256.0;

            t[static_cast<std::size_t>(k)] =
                {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
        }

        return t;
    }();

    return table;
}

// Returns `v` scaled to unit length in the vector unit's rounding, or zero for a zero vector.
std::array<float, 3> unit(const float* v) {
    const float length = add(add(mul(v[0], v[0]), mul(v[1], v[1])), mul(v[2], v[2]));

    // A zero vector has no direction; it lights nothing.
    if (length <= 0.0f) {
        return {0.0f, 0.0f, 0.0f};
    }

    const float q = t32(1.0 / std::sqrt(static_cast<double>(length)));

    return {mul(v[0], q), mul(v[1], q), mul(v[2], q)};
}

// A colour's four bytes, red first, as ints so sums of them do not wrap.
using Rgba = std::array<int, 4>;

// Returns the four bytes of the RGBA word `w`, red in the low byte.
Rgba bytes(std::uint32_t w) {
    return {
        static_cast<int>(w & 0xFF),
        static_cast<int>((w >> 8) & 0xFF),
        static_cast<int>((w >> 16) & 0xFF),
        static_cast<int>(w >> 24)
    };
}

// The unit columns of an instance's matrix, the light directions' turn into its space.
using Axes = std::array<std::array<float, 3>, 3>;

// The lit slots of one instance: its colours before the class's remap.
using LitSlots = std::array<Rgba, 512>;

// Returns the first three columns of `m`, each scaled to unit length (gc_tie_colours.light_slots).
Axes unit_axes(const renderer::Mat4& m) {
    Axes axes{};

    // Each of the matrix's first three columns, scaled to unit length.
    for (std::size_t j = 0; j < 3; ++j) {
        const double length = std::sqrt(
            static_cast<double>(m[4 * j]) * m[4 * j]
            + static_cast<double>(m[4 * j + 1]) * m[4 * j + 1]
            + static_cast<double>(m[4 * j + 2]) * m[4 * j + 2]
        );
        const float w = length != 0.0 ? t32(1.0 / length) : 0.0f;

        axes[j] = {mul(m[4 * j], w), mul(m[4 * j + 1], w), mul(m[4 * j + 2], w)};
    }

    return axes;
}

// Returns the unit direction `light` turned into the instance's space by `axes`.
std::array<float, 3> into(const Axes& axes, const std::array<float, 3>& light) {
    std::array<float, 3> r{};

    // Turn the light by each unit axis, negated so the dot with a normal facing the light is
    // positive.
    for (std::size_t j = 0; j < 3; ++j) {
        r[j] = -add(
            add(mul(axes[j][0], light[0]), mul(axes[j][1], light[1])), mul(axes[j][2], light[2])
        );
    }

    return r;
}

// Lights the first slots into `lit` by the two directional lights of `set`, turned by `axes`.
// Returns how many slots it lit: the fewest of the slots, the class's normals and 512.
std::size_t light_directional(
    const TieRelightClass& cls,
    std::span<const std::uint32_t> slots,
    std::span<const float, 16> set,
    const Axes& axes,
    LitSlots& lit
) {
    const float* c0 = set.data();
    const float* c1 = set.data() + 8;
    const auto r0 = into(axes, unit(set.data() + 4));
    const auto r1 = into(axes, unit(set.data() + 12));
    const float ceiling = t32(65537.9);

    const std::size_t count = std::min({slots.size(), cls.normals.size(), std::size_t{512}});

    // Light each slot by the set's two directional lights.
    for (std::size_t i = 0; i < count; ++i) {
        const Rgba colour = bytes(slots[i]);
        const std::uint16_t code = cls.normals[i];
        const auto& lo = trig()[code & 0xFF];
        const auto& hi = trig()[code >> 8];
        const std::array<float, 3> n{mul(lo[0], hi[0]), mul(lo[1], hi[0]), hi[1]};
        float d0 = add(add(mul(n[0], r0[0]), mul(n[1], r0[1])), mul(n[2], r0[2]));
        float d1 = add(add(mul(n[0], r1[0]), mul(n[1], r1[1])), mul(n[2], r1[2]));

        d0 = std::max(d0, mul(d0, c0[3]));
        d1 = std::max(d1, mul(d1, c1[3]));
        Rgba v{0, 0, 0, colour[3]};

        // Each of red, green and blue: the slot's colour plus both lights, around a 65536 bias.
        for (std::size_t k = 0; k < 3; ++k) {
            float a = add(65536.0f, static_cast<float>(colour[k] / 128.0));

            a = add(a, mul(c0[k], d0));
            a = add(a, mul(c1[k], d1));
            a = std::min(a, ceiling);
            const double scaled = std::nearbyint((static_cast<double>(a) - 65536.0) * 128.0);

            v[k] = static_cast<int>(std::clamp(scaled, 0.0, 255.0));
        }

        lit[i] = v;
    }

    return count;
}

// What the point lights' pass of one instance works from.
struct PointPass {
    // The instance's class.
    const TieRelightClass& cls;
    // The class-to-world matrix.
    const renderer::Mat4& m;
    // The matrix's unit columns.
    const Axes& axes;
    // How many slots have a position.
    std::size_t placed = 0;
    // The class scale / 1024.
    float s = 0.0f;
    // The slots being lit.
    LitSlots& lit;
};

// One point light as the pass applies it.
struct PointTerm {
    // The light.
    const TiePointLight& light;
    // Its reach, at least 1.
    float reach = 0.0f;
    // One over the reach.
    float q = 0.0f;
    // Its colour in slot units, over its reach.
    std::array<float, 3> colour{};
};

// Returns slot `i`'s place in the world: the scaled matrix columns times its position, plus the
// translation.
std::array<float, 3> slot_place(const PointPass& pass, std::size_t i) {
    const float x = pass.cls.positions[3 * i];
    const float y = pass.cls.positions[3 * i + 1];
    const float z = pass.cls.positions[3 * i + 2];
    const auto& m = pass.m;
    const float s = pass.s;
    std::array<float, 3> p{};

    // The slot's place in the world: the scaled matrix columns times its position, plus the
    // translation.
    for (std::size_t r = 0; r < 3; ++r) {
        p[r] =
            add(add(add(mul(mul(m[r], s), x), mul(mul(m[4 + r], s), y)), mul(mul(m[8 + r], s), z)),
                m[12 + r]);
    }

    return p;
}

// Returns slot `i`'s normal turned into the world by the unit columns.
std::array<float, 3> slot_normal(const PointPass& pass, std::size_t i) {
    const std::uint16_t code = pass.cls.normals[i];
    const auto& lo = trig()[code & 0xFF];
    const auto& hi = trig()[code >> 8];
    const float n0 = mul(lo[0], hi[0]);
    const float n1 = mul(lo[1], hi[0]);
    const float n2 = hi[1];
    const auto& axes = pass.axes;
    std::array<float, 3> n{};

    // The slot's normal turned into the world by the unit columns.
    for (std::size_t r = 0; r < 3; ++r) {
        n[r] = add(add(mul(axes[0][r], n0), mul(axes[1][r], n1)), mul(axes[2][r], n2));
    }

    return n;
}

// Adds the term of the point light `term` to slot `i`.
void light_slot(const PointPass& pass, const PointTerm& term, std::size_t i) {
    const auto p = slot_place(pass, i);
    auto n = slot_normal(pass, i);

    // The first slot's normal is turned by vf17 to vf19, not the unit columns: the
    // directional programs (0x2C0, 0x420) leave there their last batch's light terms times
    // the back factors (0x2F48xx's prologue). With both back factors 0 those are 0, so
    // the slot is lit as if it faced the light edge-on; otherwise they hold the dots of
    // slots past the class's count, which are not known here, and 0 is taken too.
    // The first slot takes a zero normal, as the paragraph above says.
    if (i == 0) {
        n = {0.0f, 0.0f, 0.0f};
    }

    const auto& light = term.light;

    const float v[3] = {
        add(light.position[0], -p[0]), add(light.position[1], -p[1]), add(light.position[2], -p[2])
    };
    const float dd = add(add(mul(v[0], v[0]), mul(v[1], v[1])), mul(v[2], v[2]));

    // A slot at the light's own position has no direction to it and is not lit.
    if (dd <= 0.0f) {
        return;
    }

    const float inv = t32(1.0 / std::sqrt(static_cast<double>(dd)));
    const float d = mul(dd, inv);
    const float rd = add(term.reach, -d);
    const float fall = mul(term.q, rd);

    const float dot =
        add(add(mul(mul(v[0], inv), n[0]), mul(mul(v[1], inv), n[1])), mul(mul(v[2], inv), n[2]));
    const float f = std::max(add(dot, fall), 0.0f);

    // Add the light's term to red, green and blue, each clamped at 255.
    for (std::size_t k = 0; k < 3; ++k) {
        const int term_k = std::max(static_cast<int>(mul(mul(term.colour[k], rd), f)), 0);

        pass.lit[i][k] = std::min(pass.lit[i][k] + term_k, 255);
    }
}

// Adds the point light `light` to every placed slot, when its reach touches the instance's
// bounding sphere `sphere` (centre, radius).
void add_point_light(
    const PointPass& pass, const TiePointLight& light, const std::array<float, 4>& sphere
) {
    const float reach = std::max(light.reach, 1.0f);

    const float away[3] =
        {add(sphere[0], -light.position[0]),
         add(sphere[1], -light.position[1]),
         add(sphere[2], -light.position[2])};
    const float both = add(sphere[3], reach);

    const float d2 = add(add(mul(away[0], away[0]), mul(away[1], away[1])), mul(away[2], away[2]));

    // A light whose reach does not touch the instance's bounding sphere adds nothing to it.
    if (add(d2, -mul(both, both)) >= 0.0f) {
        return;
    }

    PointTerm term{light, reach, t32(1.0 / static_cast<double>(reach))};

    // The light's colour in slot units, over its reach.
    for (std::size_t k = 0; k < 3; ++k) {
        term.colour[k] = mul(mul(light.colour[k], 128.0f), term.q);
    }

    // Light each slot that has a position.
    for (std::size_t i = 0; i < pass.placed; ++i) {
        light_slot(pass, term, i);
    }
}

// Mixes each of the class's vertices into `out` from the slots its remap entry names
// (gc_tie_colours.mix).
void mix_vertices(
    const TieRelightClass& cls, const LitSlots& lit, std::vector<std::uint32_t>& out
) {
    const std::size_t vertices = cls.vertices.size() / 5;

    out.resize(vertices);

    // Mix each vertex's colour from the slots its remap entry names.
    for (std::size_t v = 0; v < vertices; ++v) {
        const std::uint16_t* r = cls.vertices.data() + 5 * v;
        const auto& a = lit[r[1] & 511];
        const auto& b = lit[r[2] & 511];
        const auto& c = lit[r[3] & 511];
        const auto& d = lit[r[4] & 511];
        Rgba x{};

        // Each of the four channels, by the entry's kind (tie_relight.h lists them).
        for (std::size_t k = 0; k < 4; ++k) {
            // The kinds are fixed blends of up to four slots; any other kind is black.
            switch (r[0]) {
                case 1:
                    x[k] = a[k];
                    break;
                case 2:
                    x[k] = (a[k] + b[k]) >> 1;
                    break;
                case 3:
                    x[k] = (3 * a[k] + b[k]) >> 2;
                    break;
                case 4:
                    x[k] = (2 * a[k] + b[k] + c[k]) >> 2;
                    break;
                case 5:
                    x[k] = (a[k] + b[k] + c[k] + d[k]) >> 2;
                    break;
                default:
                    x[k] = 0;
                    break;
            }
        }

        out[v] = static_cast<std::uint32_t>(x[0]) | static_cast<std::uint32_t>(x[1]) << 8
                 | static_cast<std::uint32_t>(x[2]) << 16 | static_cast<std::uint32_t>(x[3]) << 24;
    }
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
void relight_tie(
    const TieRelightClass& cls,
    std::span<const std::uint32_t> slots,
    const renderer::Mat4& m,
    std::span<const float, 16> set,
    std::vector<std::uint32_t>& out,
    std::span<const TiePointLight> points,
    const std::array<float, 4>& sphere
) {
    // The light directions in the instance's space, through its unit axes
    // (gc_tie_colours.light_slots).
    const Axes axes = unit_axes(m);
    LitSlots lit{};
    const std::size_t count = light_directional(cls, slots, set, axes, lit);

    // Slot 511 holds the class's flat colour, which no light changes.
    if (cls.flat) {
        lit[511] = bytes(*cls.flat);
    }

    // The point lights' pass, on the lit slots (0x2F4688): the slot's position by the matrix's
    // columns times the class scale / 1024, its normal by the unit columns.
    const PointPass pass{
        cls, m, axes, std::min(count, cls.positions.size() / 3), mul(cls.scale, 1.0f / 1024.0f), lit
    };

    // Add each point light the instance's list names.
    for (const TiePointLight& light : points) {
        add_point_light(pass, light, sphere);
    }

    mix_vertices(cls, lit, out);
}

}  // namespace openrac::scene
