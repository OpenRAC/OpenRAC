// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Size Matters' meshes: where a vertex lands on the screen and in which colour.
//
// The game sends a state (matrices, three lights, fog, a tint) and then packets (rac5_mesh.h); one of
// its vertex programs works out the rest. This is what those programs compute, in plain floats: the
// reference for a shader, checked against recorded packets (port/game/rac5-ntsc/DRAWING.md).
//
//   Static    the vertex's colour times the tint, plus one point light
//   Skinned   three lights on the normal, plus the ambient colour, times the tint
//   Shrub     three lights on the normal, plus the ambient colour
//   Tie       as Skinned, times the vertex's colour
//
// Static, shrub and tie meshes can also be drawn a second time with a texture projected on them, in one
// colour (MeshState::projected).
//
// Colours of the state are in the console's units, 0x80 the full colour. Only what is seen is given:
// the game's programs also leave out triangles that cross the screen's guard band or cut them, which
// a graphics card does by itself.

#pragma once

#include <array>
#include <optional>

#include "assets/geometry/rac5_mesh.h"

namespace openrac::assets::rac5 {

using Vector3 = std::array<f32, 3>;
using Vector4 = std::array<f32, 4>;

// Four columns: a point is x times the first, plus y times the second, plus z times the third, plus the
// last.
using Matrix = std::array<Vector4, 4>;

// A bone of a skinned mesh.
struct BoneState {
    Matrix matrix{};
    // One over the length of each of the matrix's axes, for the normals.
    Vector3 inverse_scale{1.0f, 1.0f, 1.0f};
};

// A light that a static mesh takes: its colour divided by `falloff` times the distance squared.
struct PointLight {
    Vector3 position{};
    f32 falloff = 1.0f;
    Vector3 colour{};
};

// What the game sets before it sends packets.
struct MeshState {
    Matrix world{};
    Matrix view{};
    Matrix projection{};
    // From the projection's cube to the console's screen, in pixels, with its depth.
    Matrix screen{};

    // The scale of a static mesh's positions, for its point light alone.
    f32 position_scale = 1.0f;
    // One over the world matrix's scale, for the normals.
    f32 normal_scale = 1.0f;

    // The part of the colour that fog leaves, in 255ths: `base` plus `slope` over the depth.
    f32 fog_base = 255.0f;
    f32 fog_slope = 0.0f;

    std::array<f32, 2> uv_scale{1.0f, 1.0f};
    std::array<f32, 2> uv_offset{};

    // The three directions by axis: the x of each, the y of each, the z of each.
    std::array<Vector3, 3> light_directions{};
    std::array<Vector3, 3> light_colours{};
    Vector4 ambient{};
    Vector3 added{};
    // Static: times the vertex's colour, 0x80 for no change. Others: 1 for no change.
    Vector4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    std::optional<PointLight> point_light;

    std::array<BoneState, kMeshBones> bones{};
    // Every vertex takes the bones by its weights, not one bone alone.
    bool several_bones = false;

    // From the mesh's own space to a texture that is projected on it. The ambient colour (static: the
    // tint) is then the only one.
    std::optional<Matrix> projected;
};

// A vertex as the graphics chip gets it.
struct ShadedVertex {
    // On the screen, before the division by `position[3]`.
    Vector4 position{};
    // Across and down the texture, both to be divided by the third.
    Vector3 uv{0.0f, 0.0f, 1.0f};
    // 0 to 255, 0x80 the full colour.
    Vector4 colour{};
    // The part of the colour that fog leaves, 0 to 255.
    f32 fog = 255.0f;
};

// Works out one vertex of a mesh of `kind`.
ShadedVertex shade_mesh_vertex(MeshKind kind, const MeshState& state, const MeshVertex& vertex);

}  // namespace openrac::assets::rac5
