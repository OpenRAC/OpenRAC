// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's items on the hero (photo_items.h): the joint each is on, and its move with it.

#include "game/common/frontend/photo_items.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace openrac::frontend::photo_items {
namespace {

// The game puts an item exactly on its joint; this leaves room for rounding and a small offset.
constexpr float kReach = 0.15f;  // game units between an item and its joint
// One of an item's own joints is on a joint of the hero only when it matches his closely, so
// Clank's joints do not take the ones of Ratchet's back.
constexpr float kJointReach = 0.01f;  // game units
constexpr float kJointTurn = 0.05f;   // summed over the axes, 0 when they point the same way
// Joints can share a place: the one whose axes match is the item's. A full turn away counts as
// this many game units.
constexpr float kTurnWeight = 0.02f;

// How far a frame is from another.
struct Gap {
    float distance = 0.0f;  // Between their origins, in game units.
    float turn = 0.0f;      // 1 less the cosine between their axes, summed over the three.
};

// Returns the gap between the frames `a` and `b`, both in the world. Their sizes do not count.
Gap gap_between(const renderer::Mat4& a, const renderer::Mat4& b) {
    Gap gap;

    gap.distance = std::hypot(a[12] - b[12], a[13] - b[13], a[14] - b[14]);

    // Each axis's direction.
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const std::size_t at = axis * 4;
        const renderer::Vec3 u = renderer::normalize({a[at], a[at + 1], a[at + 2]});
        const renderer::Vec3 v = renderer::normalize({b[at], b[at + 1], b[at + 2]});

        gap.turn += 1.0f - renderer::dot(u, v);
    }

    return gap;
}

// The joint nearest a frame.
struct Nearest {
    std::size_t joint = 0;                                 // Its number.
    float score = std::numeric_limits<float>::infinity();  // Its distance, with its turn's share.
    Gap gap;                                               // How far it is.
};

// Returns the joint of `posed` nearest `frame` (in the world).
Nearest nearest_joint(const Posed& posed, const renderer::Mat4& frame) {
    Nearest best;

    // Each joint, by its place and its axes together.
    for (std::size_t j = 0; j < posed.joints.size(); ++j) {
        const Gap gap = gap_between(renderer::multiply(posed.matrix, posed.joints[j]), frame);
        const float score = gap.distance + gap.turn * kTurnWeight;

        // Nearer than the ones before.
        if (score < best.score) {
            best = {j, score, gap};
        }
    }

    return best;
}

}  // namespace

std::optional<Item> find_item(
    const Posed& hero,
    const Posed& item,
    std::span<const Item> carriers,
    std::span<const Posed> carrier_poses
) {
    const auto to_hero = renderer::inverse_affine(hero.matrix);

    // A hero drawn at no size carries nothing.
    if (!to_hero) {
        return std::nullopt;
    }

    Nearest best = nearest_joint(hero, item.matrix);

    // An item on another item's joint goes where that one goes.
    for (std::size_t i = 0; i < std::min(carriers.size(), carrier_poses.size()); ++i) {
        Nearest on = nearest_joint(carrier_poses[i], item.matrix);

        // Nearer to this carrier than to the hero.
        if (on.score < best.score) {
            on.joint = carriers[i].joint;
            best = on;
        }
    }

    // On no joint: it is loose in the world.
    if (best.gap.distance > kReach) {
        return std::nullopt;
    }

    Item found{best.joint, {}, renderer::multiply(*to_hero, item.matrix)};

    found.on.reserve(item.joints.size());

    // Each of its own joints: a boot's toe is on the hero's toe, not on his ankle.
    for (const Columns& joint : item.joints) {
        const Nearest on = nearest_joint(hero, renderer::multiply(item.matrix, joint));
        const bool close = on.gap.distance <= kJointReach && on.gap.turn <= kJointTurn;

        found.on.push_back(close ? std::optional(on.joint) : std::nullopt);
    }

    return found;
}

std::vector<renderer::Mat4> joint_moves(
    std::span<const Columns> game, std::span<const Columns> drawn
) {
    std::vector<renderer::Mat4> moves(std::min(game.size(), drawn.size()), renderer::identity());

    // The bind pose is the same in both, so it falls out of the product.
    for (std::size_t j = 0; j < moves.size(); ++j) {
        // A joint of no size has no inverse: nothing on it can follow it.
        if (const auto back = renderer::inverse_affine(game[j])) {
            moves[j] = renderer::multiply(drawn[j], *back);
        }
    }

    return moves;
}

Drawn move_item(
    const Item& item, std::span<const Columns> palette, std::span<const renderer::Mat4> moves
) {
    Drawn drawn{item.place, {palette.begin(), palette.end()}};

    // A joint the hero's drawn pose does not have.
    if (item.joint >= moves.size()) {
        return drawn;
    }

    drawn.place = renderer::multiply(moves[item.joint], item.place);
    const auto back = renderer::inverse_affine(drawn.place);

    // Drawn at no size: its joints do not show.
    if (!back) {
        return drawn;
    }

    // Each of its joints on another joint of the hero moves with that one instead.
    for (std::size_t j = 0; j < std::min(drawn.palette.size(), item.on.size()); ++j) {
        const std::optional<std::size_t> on = item.on[j];

        // The rest go with the whole item.
        if (!on || *on == item.joint || *on >= moves.size()) {
            continue;
        }

        const renderer::Mat4 there = renderer::multiply(moves[*on], item.place);

        drawn.palette[j] = renderer::multiply(renderer::multiply(*back, there), palette[j]);
    }

    return drawn;
}

}  // namespace openrac::frontend::photo_items
