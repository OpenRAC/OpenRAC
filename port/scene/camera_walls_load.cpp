// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads a level's collision export (collision.glb) into CameraWalls.

#include <cmath>

#include "scene/camera_walls.h"
#include "scene/level.h"

namespace openrac::scene {

namespace {

// The collision export paints water faces this colour (linear RGB); the camera may pass them.
bool water(const Vertex& vertex) {
    const float palette[3] =
        {static_cast<float>(std::pow(.2, 2.2)), static_cast<float>(std::pow(.45, 2.2)), 1.0f};

    // A vertex is water only when all three channels match the water colour.
    for (int axis = 0; axis < 3; ++axis) {
        // One channel off the water colour makes it a wall.
        if (std::abs(vertex.colour[axis] - palette[axis]) >= 1e-5f) {
            return false;
        }
    }

    return true;
}

}  // namespace

std::shared_ptr<const CameraWalls> load_camera_walls(
    const std::filesystem::path& path, std::string& error
) {
    LevelData mesh;
    const auto model = load_model(path, mesh, error);

    // The file could not be read; load_model has set `error`.
    if (!model) {
        return nullptr;
    }

    std::vector<CameraWalls::Triangle> triangles;

    // Gather the triangles of every primitive of the export's model.
    for (const Primitive& primitive : mesh.models[*model].primitives) {
        // Each three indices of the primitive make one triangle.
        for (std::uint32_t i = 0; i + 2 < primitive.index_count; i += 3) {
            const std::uint32_t at = primitive.first_index + i;

            // A primitive that runs past the index buffer is cut where the buffer ends.
            if (at + 2 >= mesh.indices.size()) {
                break;
            }

            CameraWalls::Triangle triangle{};
            bool usable = true;

            // Copy the three corners, dropping the triangle if one is bad or it is water.
            for (std::uint32_t corner = 0; corner < 3; ++corner) {
                const std::uint32_t index = mesh.indices[at + corner];

                // An index past the vertex buffer makes the triangle unusable.
                if (index >= mesh.vertices.size()) {
                    usable = false;
                    break;
                }

                const Vertex& vertex = mesh.vertices[index];

                // A face is painted one colour, so its first corner tells whether it is water.
                if (corner == 0 && water(vertex)) {
                    usable = false;
                    break;
                }

                // Copy the corner's position.
                for (int axis = 0; axis < 3; ++axis) {
                    triangle[corner][static_cast<std::size_t>(axis)] = vertex.position[axis];
                }
            }

            // Keep only triangles whose corners were all read and that are not water.
            if (usable) {
                triangles.push_back(triangle);
            }
        }
    }

    return std::make_shared<const CameraWalls>(std::move(triangles));
}

}  // namespace openrac::scene
