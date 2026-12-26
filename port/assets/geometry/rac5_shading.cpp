// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "assets/geometry/rac5_shading.h"

#include <algorithm>
#include <limits>

namespace openrac::assets::rac5 {
namespace {

// The brightest that lit meshes get before their own colour, and that static ones get.
constexpr f32 kLitLimit = 254.0f;
constexpr f32 kStaticLimit = 255.0f;

// How far a projected texture is drawn off the surface it lies on.
constexpr f32 kProjectedLift = 0.025f;

// 1 over `value`. Of 0 the console makes its largest number, not infinity, so that times 0 it stays 0:
// a mesh without a point light has a light with neither colour nor falloff.
f32 inverse(f32 value) {
    return value != 0.0f ? 1.0f / value : std::numeric_limits<f32>::max();
}

// `matrix` times (x, y, z, w).
Vector4 transform(const Matrix& matrix, const Vector4& v) {
    Vector4 out{};

    // Each component of the four columns.
    for (std::size_t c = 0; c < 4; c++) {
        out[c] =
            matrix[0][c] * v[0] + matrix[1][c] * v[1] + matrix[2][c] * v[2] + matrix[3][c] * v[3];
    }

    return out;
}

// The first three rows and columns of `matrix` times `v`: a direction.
Vector3 rotate(const Matrix& matrix, const Vector3& v) {
    const Vector4 out = transform(matrix, {v[0], v[1], v[2], 0.0f});

    return {out[0], out[1], out[2]};
}

// The position and the normal of a skinned vertex, in the space of the mesh.
struct Posed {
    Vector3 position{};
    Vector3 normal{};
};

// Puts a skinned vertex where its bones are. The normal follows one bone.
Posed pose(const MeshState& state, const MeshVertex& vertex) {
    const BoneState& own = state.bones[vertex.bone];
    const Vector4 at{vertex.position[0], vertex.position[1], vertex.position[2], 1.0f};
    Posed out;

    // One bone: its matrix alone.
    if (!state.several_bones) {
        const Vector4 moved = transform(own.matrix, at);
        out.position = {moved[0], moved[1], moved[2]};
    }

    // Several: each bone's place by its share.
    for (std::size_t n = 0; state.several_bones && n < kMeshBones; n++) {
        const Vector4 moved = transform(state.bones[n].matrix, at);

        // The three axes.
        for (std::size_t c = 0; c < 3; c++) {
            out.position[c] += moved[c] * vertex.weights[n];
        }
    }

    Vector3 normal = vertex.normal;

    // The bone's own scale leaves the normal.
    for (std::size_t c = 0; c < 3; c++) {
        normal[c] *= own.inverse_scale[c];
    }

    out.normal = rotate(own.matrix, normal);

    return out;
}

// The light on a normal, in the world: three directions and the ambient colour, times the tint.
Vector4 light(const MeshState& state, const Vector3& normal, bool tinted) {
    const Vector3 in_world = rotate(state.world, normal);
    Vector4 out = state.ambient;

    // Each light by how far the normal is turned to it.
    for (std::size_t n = 0; n < 3; n++) {
        f32 facing = 0.0f;

        // The directions are stored by axis.
        for (std::size_t c = 0; c < 3; c++) {
            facing += state.light_directions[c][n] * in_world[c] * state.normal_scale;
        }

        // A light behind adds nothing.
        facing = std::max(facing, 0.0f);

        // The colour, without its alpha.
        for (std::size_t c = 0; c < 3; c++) {
            out[c] += state.light_colours[n][c] * facing;
        }
    }

    // Shrubs have neither tint nor added colour.
    if (!tinted) {
        return out;
    }

    // The tint takes the alpha as well.
    for (std::size_t c = 0; c < 4; c++) {
        out[c] = out[c] * state.tint[c] + (c < 3 ? state.added[c] : 0.0f);
    }

    return out;
}

// The colour of a static mesh's vertex.
Vector4 static_colour(const MeshState& state, const MeshVertex& vertex) {
    Vector4 out{};

    // The vertex's colour is 0 to 255 for this product.
    for (std::size_t c = 0; c < 4; c++) {
        out[c] = vertex.colour[c] * 128.0f * state.tint[c];
    }

    // The point light, over the distance squared.
    if (state.point_light) {
        const PointLight& point = *state.point_light;
        f32 squared = 0.0f;

        // The three axes.
        for (std::size_t c = 0; c < 3; c++) {
            const f32 apart = vertex.position[c] * state.position_scale - point.position[c];
            squared += apart * apart;
        }

        const f32 strength = inverse(point.falloff * squared);

        // The colour, without its alpha.
        for (std::size_t c = 0; c < 3; c++) {
            out[c] += point.colour[c] * strength;
        }
    }

    // The alpha is held to the limit as well.
    for (f32& value : out) {
        value = std::min(value, kStaticLimit);
    }

    return out;
}

// The colour of a vertex under a projected texture. Only its alpha differs from vertex to vertex.
Vector4 projected_colour(MeshKind kind, const MeshState& state, const MeshVertex& vertex) {
    // Static: no darker than the full colour, and as strong as the vertex says.
    if (kind == MeshKind::Static) {
        Vector4 out = state.tint;

        // The vertex's colour is 0 to 255 for this product.
        for (std::size_t c = 0; c < 3; c++) {
            out[c] *= std::max(vertex.colour[c] * 128.0f, 128.0f);
        }

        out[3] *= vertex.projected_alpha;

        return out;
    }

    Vector4 out = state.ambient;

    // Ties: only what faces up.
    if (kind == MeshKind::Tie) {
        const Vector3 in_world = rotate(state.world, vertex.normal);
        out[3] *= std::max(in_world[1] * state.normal_scale, 0.0f);
    }

    return out;
}

}  // namespace

ShadedVertex shade_mesh_vertex(MeshKind kind, const MeshState& state, const MeshVertex& vertex) {
    Vector3 position = vertex.position;
    Vector3 normal = vertex.normal;

    // A skinned vertex goes where its bones are first.
    if (kind == MeshKind::Skinned) {
        const Posed posed = pose(state, vertex);
        position = posed.position;
        normal = posed.normal;
    }

    ShadedVertex out;
    Vector4 in_world = transform(state.world, {position[0], position[1], position[2], 1.0f});

    // Off a static mesh, up: the ground does not cut the projected texture.
    if (state.projected && kind == MeshKind::Static) {
        in_world[1] += kProjectedLift;
    }

    Vector4 seen = transform(state.view, in_world);

    // Off a tie, along the view.
    if (state.projected && kind == MeshKind::Tie) {
        seen[2] += kProjectedLift;
    }

    out.position = transform(state.screen, transform(state.projection, seen));

    // Static and tie meshes have fog at every vertex; the others have the fog of their origin.
    f32 depth = out.position[3];

    if (kind == MeshKind::Skinned || kind == MeshKind::Shrub) {
        const Vector4 origin =
            transform(state.view, transform(state.world, {0.0f, 0.0f, 0.0f, 1.0f}));
        depth = transform(state.screen, transform(state.projection, origin))[3];
    }

    out.fog = std::clamp(state.fog_base + state.fog_slope * inverse(depth), 0.0f, 255.0f);

    // Across and down the texture.
    for (std::size_t c = 0; c < 2; c++) {
        out.uv[c] = vertex.uv[c] * state.uv_scale[c] + state.uv_offset[c];
    }

    // A second drawing, with a texture projected on the mesh.
    if (state.projected) {
        const Vector4 on =
            transform(*state.projected, {position[0], position[1], position[2], 1.0f});
        out.uv = {on[0], on[1], std::max(on[2], 0.0f)};
        out.colour = projected_colour(kind, state, vertex);
        return out;
    }

    // Static meshes have their light in their colours.
    if (kind == MeshKind::Static) {
        out.colour = static_colour(state, vertex);
        return out;
    }

    out.colour = light(state, normal, kind != MeshKind::Shrub);

    // The limit is not for the alpha.
    for (std::size_t c = 0; c < 3; c++) {
        out.colour[c] = std::min(out.colour[c], kind == MeshKind::Shrub ? kStaticLimit : kLitLimit);
    }

    // A tie's vertices have a colour of their own as well.
    for (std::size_t c = 0; kind == MeshKind::Tie && c < 4; c++) {
        out.colour[c] *= vertex.colour[c];
    }

    return out;
}

}  // namespace openrac::assets::rac5
