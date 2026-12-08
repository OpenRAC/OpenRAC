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

    for (int axis = 0; axis < 3; ++axis) {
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

    if (!model) {
        return nullptr;
    }

    std::vector<CameraWalls::Triangle> triangles;

    for (const Primitive& primitive : mesh.models[*model].primitives) {
        for (std::uint32_t i = 0; i + 2 < primitive.index_count; i += 3) {
            const std::uint32_t at = primitive.first_index + i;

            if (at + 2 >= mesh.indices.size()) {
                break;
            }

            CameraWalls::Triangle triangle{};
            bool usable = true;

            for (std::uint32_t corner = 0; corner < 3; ++corner) {
                const std::uint32_t index = mesh.indices[at + corner];

                if (index >= mesh.vertices.size()) {
                    usable = false;
                    break;
                }

                const Vertex& vertex = mesh.vertices[index];

                if (corner == 0 && water(vertex)) {
                    usable = false;
                    break;
                }

                for (int axis = 0; axis < 3; ++axis) {
                    triangle[corner][static_cast<std::size_t>(axis)] = vertex.position[axis];
                }
            }

            if (usable) {
                triangles.push_back(triangle);
            }
        }
    }

    return std::make_shared<const CameraWalls>(std::move(triangles));
}

}  // namespace openrac::scene
