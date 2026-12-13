// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// RAC1's precomputed visibility set: the baked grid of camera cells, each naming a mask of what
// can be seen from it, and the per-frame choice of mask the renderer draws with.
//
// Based on the layout and the lookup in docs/engine/formats/OCCLUSION.md (the sources line for
// `(documented)` below). It leaves out the octant override and the loading of the mappings that
// give each object its visibility word; the level loader does those.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace openrac::scene {

// RAC1's sparse baked camera grid; see docs/engine/formats/OCCLUSION.md.
// select() shows everything outside the grid; follow() keeps the last mask there, as retail does.
struct Pvs {
    // One frame's visibility: bit b of the 1,024 is `mask[b >> 3] & (1 << (b & 7))` (documented).
    using Mask = std::array<std::uint8_t, 128>;
    // The visibility word of bit 1023, which every frame's mask sets, so "always visible"; given to
    // anything the mappings leave out (documented).
    static constexpr std::uint16_t kAlways = 0x7f80;
    // The grid's bytes as the level holds them; empty when the level has none.
    std::vector<std::uint8_t> grid;
    // The last mask a camera inside the grid found, kept for when it leaves (see follow()).
    Mask previous{};
    // True once previous holds a found mask.
    bool has_previous = false;
    // The game's own mask this tick, when the game exposes it: outside the grid a level's code
    // picks the fallback (Drek's Fleet's fighter uses octant masks), so it wins there.
    std::optional<Mask> game;

    // Returns a mask that shows everything.
    static Mask all_visible() {
        Mask mask;

        mask.fill(255);
        return mask;
    }

    // Returns whether the object with visibility word `word` (byte index in the high byte, one bit
    // in the low byte) shows under `mask`. A word that is not one byte and one bit always shows.
    static bool visible(const Mask& mask, std::uint16_t word) {
        const unsigned byte = word >> 8;
        const unsigned bit = word & 255;

        // Uninitialised/malformed words must never hide an object.
        return byte >= mask.size() || !bit || (bit & (bit - 1)) || (mask[byte] & bit);
    }

    // Returns the mask for `camera`, or a mask that shows everything when the camera is in no cell.
    // Unlike follow() it keeps no state.
    [[nodiscard]] Mask select(const std::array<float, 3>& camera) const {
        const auto mask = find(camera);

        return mask ? *mask : all_visible();
    }

    // Retail's per-frame mask (UpdateOcclusion): a camera outside the grid keeps the last mask
    // found, so the game never draws what its cells hide there (Pokitaru's rooms under the sea
    // floor, seen from the water). Before any cell is found, everything shows.
    Mask follow(const std::array<float, 3>& camera) {
        // A camera in a cell takes that cell's mask and keeps it for later frames outside the grid.
        if (const auto mask = find(camera)) {
            previous = *mask;
            has_previous = true;
            return *mask;
        }

        // Outside the grid, the game's own fallback mask comes before the kept one.
        if (game) {
            return *game;
        }

        return has_previous ? previous : all_visible();
    }

    // Returns the mask of the cell `camera` is in, or of the cells next to it when that cell is
    // empty, with bit 1023 set. Empty when no cell is found or the grid is malformed. This is
    // the lookup of ParseOcclGrid (documented).
    [[nodiscard]] std::optional<Mask> find(const std::array<float, 3>& camera) const {
        const auto cell = cell_of(camera);

        // A camera with no cell finds no mask.
        if (!cell) {
            return std::nullopt;
        }

        Mask mask{};

        // The camera's own cell is empty or outside the grid.
        if (!lookup(*cell, mask)) {
            bool found = false;

            // Retail's normal fallback unions adjacent cells. Try all six conservatively.
            for (unsigned axis = 0; axis < 3; ++axis) {
                // The cells one step below and one step above on this axis.
                for (const int step : {-1, 1}) {
                    auto neighbour = *cell;

                    neighbour[axis] += step;
                    found |= lookup(neighbour, mask);
                }
            }

            // None of the six neighbours has a mask either.
            if (!found) {
                return std::nullopt;
            }
        }

        // Bit 1023, the "always visible" word, is set in every frame's mask (documented).
        mask.back() |= 128;

        return mask;
    }

private:
    // Returns the cell `camera` is in, 4 units wide on each axis (documented); none when a
    // coordinate is not finite or does not fit in an int.
    static std::optional<std::array<int, 3>> cell_of(const std::array<float, 3>& camera) {
        std::array<int, 3> cell{};

        // Cells are 4 units wide on each axis (documented).
        for (unsigned k = 0; k < 3; ++k) {
            const double c = double(camera[k]) * .25;

            // A coordinate that is not finite or does not fit in an int has no cell.
            if (!std::isfinite(c) || c < std::numeric_limits<int>::min() + 1.0
                || c > std::numeric_limits<int>::max() - 1.0) {
                return std::nullopt;
            }

            cell[k] = static_cast<int>(c);  // retail truncates, including negative coordinates
        }

        return cell;
    }

    // Returns the grid's little-endian 16-bit word at byte `at`.
    [[nodiscard]] unsigned u16(std::size_t at) const {
        return grid[at] | (unsigned(grid[at + 1]) << 8);
    }

    // Walks the grid's z, y and x nodes for cell `c` and ORs its mask into `out`; false when the
    // cell is empty or a read would leave the grid.
    bool lookup(const std::array<int, 3>& c, Mask& out) const {
        // The grid starts with the mask array's offset and the z node's base and count.
        if (grid.size() < 8) {
            return false;
        }

        const std::size_t masks = u16(0) | (std::size_t(u16(2)) << 16);

        // The mask array has to start after that header and inside the grid.
        if (masks < 8 || masks > grid.size()) {
            return false;
        }

        std::size_t node = 4;

        // The grid's nodes are z first, then y, then x; each is a base, a count and its slots.
        for (int axis = 2; axis >= 0; --axis) {
            // The node's base and count have to lie before the mask array.
            if (node > masks || masks - node < 4) {
                return false;
            }

            const auto offset = std::int64_t(c[axis]) - u16(node);
            const unsigned count = u16(node + 2);

            // The slots have to fit before the masks, and the cell in the node's range.
            if (count > (masks - node - 4) / 2 || offset < 0 || offset >= count) {
                return false;
            }

            const unsigned slot = u16(node + 4 + std::size_t(offset) * 2);

            // z and y slots point at the next node; x slots name a mask.
            if (axis) {
                // Slot 0 marks an empty row in a z or y node (documented).
                if (!slot) {
                    return false;
                }

                node = std::size_t(slot) * 4;
            } else if (!or_mask(masks, slot, out)) {
                return false;
            }
        }

        return true;
    }

    // ORs the mask in x slot `slot` of the mask array at `masks` into `out`, so neighbour lookups
    // add up. False for slot 0xffff, an empty x cell (0 being a real mask, documented), or a mask
    // that does not lie in the grid.
    bool or_mask(std::size_t masks, unsigned slot, Mask& out) const {
        const std::size_t at = masks + std::size_t(slot) * out.size();

        // Slot 0xffff marks an empty x cell; the mask has to lie in the grid.
        if (slot == 0xffff || at > grid.size() || grid.size() - at < out.size()) {
            return false;
        }

        // Copy the 128-byte mask, ORed so neighbour lookups add up.
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] |= grid[at + i];
        }

        return true;
    }
};

}  // namespace openrac::scene
