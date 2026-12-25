// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The ground of a level as the extractor writes it, terrain.glb: read to know the base map's
// ground, and written for a custom map. It reads only that one form of glTF, from the player's own
// disc; nothing a server sends comes here.

#pragma once

#include <array>
#include <string>
#include <vector>

#include "assets/online_map/map_file.h"

namespace openrac::assets::online_map {

// One corner of the ground as it is drawn.
struct GroundCorner {
    std::array<f32, 3> place{};
    std::array<f32, 3> normal{};
    std::array<f32, 2> picture_place{};
    std::array<f32, 4> colour{};
};

// The base map's ground.
struct BaseGround {
    std::vector<GroundCorner> corners;  // Every part's corners, one part after another.
    std::vector<u32> triangles;         // Three corners each, in the file's order.
    disc::Sha256Digest digest{};        // Of the places the triangles name, as the map file has it.
    int pieces = 0;                     // One above the highest number of a piece.
};

// A part of the custom ground with one material.
struct GroundPart {
    int piece = 0;
    std::size_t material = 0;  // In CustomGround::materials.
    std::vector<GroundCorner> corners;
    std::vector<u32> triangles;  // Three of `corners` each.
};

// How a part looks.
struct GroundMaterial {
    std::string picture;  // The picture's path beside the ground's file.
    bool hold_across = false;
    bool hold_down = false;
};

// A custom map's ground, ready to be written. Parts of one piece follow each other.
struct CustomGround {
    std::vector<GroundMaterial> materials;
    std::vector<GroundPart> parts;
    int base_pieces = 0;  // Pieces from here on are always drawn.
};

// Reads the terrain.glb in `bytes`. Throws AssetError when it is not one the extractor writes.
[[nodiscard]] BaseGround read_terrain(ByteView bytes);

// Returns `ground` as the bytes of a terrain.glb.
[[nodiscard]] std::vector<u8> write_terrain(const CustomGround& ground);

}  // namespace openrac::assets::online_map
