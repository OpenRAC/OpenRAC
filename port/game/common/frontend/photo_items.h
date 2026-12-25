// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What Ratchet wears and holds in photo mode's poses: his helmet, boots, gloves, weapon and Clank
// are mobys of their own that the game puts on his joints. When photo mode draws him in another
// pose, each is moved with the joint it was on. Matrices only: no game memory is read or written.

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::frontend::photo_items {

// A joint's matrix as the kept scene holds it: column-major, the translation in mesh units.
using Columns = renderer::Mat4;

// The game's own pose of a moby in one tick.
struct Posed {
    renderer::Mat4 matrix = renderer::identity();  // The moby's mesh units to the world.
    std::vector<Columns> joints;   // Each joint's frame in the moby, before its inverse bind.
    std::vector<Columns> palette;  // Each joint's skinning matrix, empty for an unposed moby.
};

// A moby on the hero: the hero's joint it is on, and its own joints that lie on a joint of his.
struct Item {
    std::size_t joint = 0;                       // The hero's joint the whole moby follows.
    std::vector<std::optional<std::size_t>> on;  // For each of its joints, the hero's under it.
    renderer::Mat4 place =
        renderer::identity();  // The moby's frame in the hero's, as the game had.
};

// An item as drawn: its matrix, its skinning matrices and how far its middle moved.
struct Drawn {
    renderer::Mat4 place = renderer::identity();  // The moby's frame in the hero's frame.
    std::vector<Columns> palette;                 // Its skinning matrices.
};

// Finds the joint of `hero` that `item` is on. `carriers` are items found before it, with their
// poses: one on a carrier's joint (the lamp on Clank's antenna) follows the carrier's own joint.
// None when it is on no joint: a thrown weapon stays where it flies.
[[nodiscard]] std::optional<Item> find_item(
    const Posed& hero,
    const Posed& item,
    std::span<const Item> carriers,
    std::span<const Posed> carrier_poses
);

// Returns how far each joint of the hero moved from the skinning matrices `game` to `drawn`, both
// in his own frame. A joint the game drew at no size has not moved.
[[nodiscard]] std::vector<renderer::Mat4> joint_moves(
    std::span<const Columns> game, std::span<const Columns> drawn
);

// Returns `item`, whose skinning matrices the game had as `palette`, moved by the hero's `moves`.
[[nodiscard]] Drawn move_item(
    const Item& item, std::span<const Columns> palette, std::span<const renderer::Mat4> moves
);

}  // namespace openrac::frontend::photo_items
