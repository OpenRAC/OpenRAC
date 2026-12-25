// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Captured effect anchors (effect_attachment.h), independent of mesh selection and live RAM.
#include "game/common/frontend/effect_attachment.h"

#include <algorithm>
#include <bit>
#include <cstddef>

#include "game/common/frontend/geometry.h"
#include "game/common/profile.h"
#include "polaris/core/renderer.h"

namespace openrac::frontend {
namespace {

// Maximum per-tick displacement accepted as retained particle history, in world units.
constexpr float kMaximumEffectStep = 4.0f;

// How far a corner may move apart from the quad's centre in a tick, as a share of the quad's
// diagonal, for the last tick's corners to be the same quad's (a turn of up to 60 degrees).
// A callback numbers its quads in draw order, so when the game skips one, the next quad takes its
// id. Blarg's tube panes then take the corners of a pane at an angle to them, which move apart by
// about the whole diagonal (measured).
constexpr float kMaximumCornerSpread = 0.5f;

// The squared distance within which two corners are one point: a thousandth of a unit.
constexpr float kSameCorner = 1e-6f;

// Returns the squared length of the XYZ difference of `a` and `b`.
float distance_squared(const renderer::Vec3& a, const renderer::Vec3& b) {
    float sum = 0.0f;

    // Only XYZ counts; the homogeneous coordinate is not a place.
    for (std::size_t axis = 0; axis < a.size(); ++axis) {
        sum += (a[axis] - b[axis]) * (a[axis] - b[axis]);
    }

    return sum;
}

// Returns the XYZ of `corner`.
renderer::Vec3 place_of(const float (&corner)[4]) {
    return {corner[0], corner[1], corner[2]};
}

// Returns the XYZ of `corner`.
renderer::Vec3 place_of(const std::array<float, 4>& corner) {
    return {corner[0], corner[1], corner[2]};
}

// Whether `previous` holds the corners of `quad` itself, moved by `step` (its centre's move). It
// is another quad when a corner moves apart from the centre by more than kMaximumCornerSpread of
// the diagonal, or when a last corner lies on another of this tick's corners: a neighbour that
// shares an edge with the quad (the panes of a ring of glass, each turned a little from the last).
bool same_shaped_quad(
    const renderer::EffectQuad& quad,
    const std::array<std::array<float, 4>, 4>& previous,
    const renderer::Vec3& step
) {
    const float diagonal = distance_squared(place_of(quad.corner[0]), place_of(quad.corner[3]));
    const float limit = kMaximumCornerSpread * kMaximumCornerSpread * diagonal;

    // Each corner's own move, less the centre's, is how far it moved apart from the rest.
    for (std::size_t corner = 0; corner < previous.size(); ++corner) {
        const renderer::Vec3 now = place_of(quad.corner[corner]);
        const renderer::Vec3 last = place_of(previous[corner]);
        const renderer::Vec3 moved{now[0] - last[0], now[1] - last[1], now[2] - last[2]};

        // A corner that left the others is a corner of another quad.
        if (distance_squared(moved, step) > limit) {
            return false;
        }

        // A last corner on another corner of this tick belongs to a neighbour sharing that point.
        for (std::size_t other = 0; other < previous.size(); ++other) {
            const renderer::Vec3 point = place_of(quad.corner[other]);

            // A corner on itself, or on a point it shares with this one (a quad folded into a
            // line), says nothing about a neighbour.
            if (other == corner || distance_squared(point, now) < kSameCorner) {
                continue;
            }

            // The last corner sits on a corner of this tick that it is not.
            if (distance_squared(last, point) < kSameCorner) {
                return false;
            }
        }
    }

    return true;
}

// Returns the FNV-1a hash of the bits of the 16 floats at `values`.
std::uint64_t hash_floats(const float* values) {
    std::uint64_t hash = 0xCBF29CE484222325ull;

    // Each float's bits, a byte at a time.
    for (std::size_t i = 0; i < 16; ++i) {
        const auto bits = std::bit_cast<std::uint32_t>(values[i]);

        // The four bytes of the float, low byte first.
        for (std::uint32_t shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((bits >> shift) & 0xFFu)) * 0x100000001B3ull;
        }
    }

    return hash;
}

}  // namespace

std::uint64_t quad_place(const float (&corner)[4][4]) {
    return hash_floats(&corner[0][0]);
}

std::uint64_t quad_place(const std::array<std::array<float, 4>, 4>& corner) {
    return hash_floats(corner[0].data());
}

bool keeps_place(
    const renderer::EffectQuad& quad,
    const std::array<std::array<float, 4>, 4>& previous,
    const QuadPlaces& last_places,
    const QuadPlaces& places
) {
    // A sprite keeps its own shape and moves by its centre alone.
    if (quad.rigid) {
        return false;
    }

    return last_places.contains(quad_place(quad.corner)) || places.contains(quad_place(previous));
}

std::optional<EffectParent> captured_effect_parent(
    std::span<const host::LiveMoby> previous,
    std::span<const host::LiveMoby> current,
    std::uint32_t address,
    float alpha
) {
    // Only the same game address can carry geometry across captured ticks.
    const auto matches = [address](const host::LiveMoby& moby) {
        return moby.address == address;
    };
    const auto from = std::find_if(previous.begin(), previous.end(), matches);
    const auto to = std::find_if(current.begin(), current.end(), matches);

    // First appearances and deleted anchors have no adjacent transform pair.
    if (from == previous.end() || to == current.end()) {
        return std::nullopt;
    }

    // Reused slots and teleports cannot move an old display list with the new occupant.
    if (from->class_id != to->class_id || !same_moby(from->matrix, to->matrix)) {
        return std::nullopt;
    }

    return EffectParent{from->matrix, to->matrix, blend_matrix(from->matrix, to->matrix, alpha)};
}

void follow_effect_parent(renderer::EffectQuad& quad, const EffectParent& parent) {
    // Sprite offsets are world-space additions to the anchor's position, not local mesh vertices.
    if (quad.rigid) {
        // One displacement for every corner preserves sprite size and orientation.
        for (auto& corner : quad.corner) {
            // Only XYZ follows the anchor; the captured homogeneous coordinate remains unchanged.
            // Elements 12 to 14 of a column-major matrix are its translation.
            for (std::size_t axis = 0; axis < 3; ++axis) {
                corner[axis] += parent.drawn[12 + axis] - parent.current[12 + axis];
            }
        }

        return;
    }

    // Shaped callback geometry retains its local placement through the parent's displayed axes.
    for (auto& corner : quad.corner) {
        follow_moby(parent.current, parent.drawn, corner);
    }
}

void follow_strip_parent(float point[3], const EffectParent& parent, bool position_only) {
    // The anchor's move between the tick the strip was laid out at and the frame drawn.
    if (position_only) {
        // Elements 12 to 14 of a column-major matrix are its translation.
        for (std::size_t axis = 0; axis < 3; ++axis) {
            point[axis] += parent.drawn[12 + axis] - parent.previous[12 + axis];
        }

        return;
    }

    follow_moby(parent.previous, parent.drawn, point);
}

void blend_effect_quad(
    renderer::EffectQuad& quad, const std::array<std::array<float, 4>, 4>& previous, float alpha
) {
    renderer::Vec3 step{};

    // Opposite strip corners give each quad's centre without depending on sprite orientation.
    // Half the sum of corners 0 and 3 is the centre; the step is the change of that centre.
    for (std::size_t axis = 0; axis < step.size(); ++axis) {
        step[axis] =
            (quad.corner[0][axis] + quad.corner[3][axis] - previous[0][axis] - previous[3][axis])
            * 0.5f;
    }

    // A freed slot can name an unrelated particle on its next appearance.
    if (!(renderer::dot(step, step) < kMaximumEffectStep * kMaximumEffectStep)) {
        return;
    }

    // Random sprite rotations must retain their current shape instead of shrinking between angles.
    if (quad.rigid) {
        // Each corner moves back by the centre's step still to come at `alpha`.
        for (auto& corner : quad.corner) {
            // Only XYZ moves; the homogeneous coordinate stays as captured.
            for (std::size_t axis = 0; axis < step.size(); ++axis) {
                corner[axis] -= step[axis] * (1.0f - alpha);
            }
        }

        return;
    }

    // An id that moved to another quad of the same callback names a quad of another shape.
    if (!same_shaped_quad(quad, previous, step)) {
        return;
    }

    // Shaped effects interpolate all four homogeneous coordinates as the captured quad did.
    for (std::size_t corner = 0; corner < previous.size(); ++corner) {
        // Each coordinate of the corner moves from its previous value by `alpha` of the change.
        for (std::size_t axis = 0; axis < previous[corner].size(); ++axis) {
            quad.corner[corner][axis] =
                previous[corner][axis]
                + (quad.corner[corner][axis] - previous[corner][axis]) * alpha;
        }
    }
}

}  // namespace openrac::frontend
