// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Size Matters' meshes: the packets that its drawing functions send, as vertices.
//
// Every mesh of the game is cut into packets of triangle strips. A packet is a VIF list with a GIF tag
// (how many vertices, how they are drawn) and three to five arrays, one element a vertex. Each of the
// game's kinds of mesh has one form of list, the same in every packet of the first level and of the
// flights between levels; read_mesh_packet refuses any other. The game's functions that send them, in
// LEVEL_01.REL (the boot program holds copies of some):
//
//   Static    0x086530 (the level and its fixed parts), 0x085F08
//   Skinned   0x088350, SKIN_DrawMesh
//   Shrub     0x082DA8
//   Tie       0x034A18, 0x090568, 0x1CC810 (crates), 0x085AF0, 0x1C6690, 0x085580
//
// Numbers are as the game's vertex programs scale them. The strips have no restart marks: a new strip
// is a new packet.

#pragma once

#include <array>
#include <vector>

#include "assets/bytes.h"

namespace openrac::assets::rac5 {

// The game's kinds of mesh, by the form of their packets.
enum class MeshKind : u8 {
    Static,   // texture coordinates, a colour, a position
    Skinned,  // texture coordinates, a normal, a position, bones
    Shrub,    // texture coordinates, a normal, a position
    Tie,      // texture coordinates, a normal, a colour, a position
};

// The matrices of bones that a skinned packet can use at once.
constexpr std::size_t kMeshBones = 6;

// One vertex. What its kind of mesh does not have keeps the value given here.
struct MeshVertex {
    // Static: whole numbers. Shrub: parts of 32768. Skinned: -1 to 1. The matrix scales them.
    std::array<f32, 3> position{};
    std::array<f32, 3> normal{};
    std::array<f32, 2> uv{};
    // 1 is the full colour; the console can go to nearly twice that.
    std::array<f32, 4> colour{1.0f, 1.0f, 1.0f, 1.0f};
    // Static: how strongly a texture projected on the mesh shows here (MeshState::projected).
    f32 projected_alpha = 1.0f;
    // The share of each bone, for a mesh drawn with several bones a vertex.
    std::array<f32, kMeshBones> weights{};
    // The bone that turns the normal, and the position of a mesh with one bone a vertex.
    u8 bone = 0;
};

// One packet: a triangle strip.
struct MeshPacket {
    std::vector<MeshVertex> vertices;
    bool textured = false;
    bool blended = false;
    bool fogged = false;
};

// Reads a packet of `kind` from its VIF list. Codes that set constants of the vertex program are passed
// over. Throws AssetError when the list has another form than the kind's.
MeshPacket read_mesh_packet(MeshKind kind, ByteView list);

// Reads a block of geometry as a level keeps it: the packets of `kind` one after the other. Throws
// AssetError as read_mesh_packet does, and when the last packet is not drawn.
std::vector<MeshPacket> read_mesh(MeshKind kind, ByteView block);

}  // namespace openrac::assets::rac5
