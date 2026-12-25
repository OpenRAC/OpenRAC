// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests caller-driven face projection, alpha compositing, colour ramps and private-copy semantics with synthetic data.
#include <algorithm>
#include <array>
#include <vector>

#include "polaris/features/scene/visual_frame.h"
#include "polaris/features/scene/visual_model.h"
#include "tests/check.h"

namespace {
// All six outward faces keep an upright left-to-right image orientation.
void test_box_faces() {
    openrac::scene::Model cube;

    cube.min = {-1, -1, -1};
    cube.max = {1, 1, 1};
    openrac_visual_overlay overlay{1, 1, nullptr, {0, 0, 1, 1}, 63};

    // Each face combines one axis and one outward sign.
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2;
        const int sign = face % 2 ? 1 : -1;
        const int horizontal = axis == 0 ? 1 : 0;
        const int vertical = axis == 2 ? 1 : 2;
        const int right = axis == 1 ? -sign : sign;
        std::array<openrac::scene::Vertex, 3> triangle{};

        triangle[0].position[axis] = static_cast<float>(sign);
        triangle[0].position[horizontal] = static_cast<float>(-right);
        triangle[0].position[vertical] = -1;
        triangle[1] = triangle[0];
        triangle[1].position[horizontal] = static_cast<float>(right);
        triangle[2] = triangle[0];
        triangle[2].position[vertical] = 1;
        CHECK(openrac::scene::visual_model::face_axis(triangle, cube, overlay) == axis);
        openrac::scene::visual_model::face_uv(triangle, cube, axis);
        CHECK(triangle[0].uv[0] == 0 && triangle[0].uv[1] == 1);
        CHECK(triangle[1].uv[0] == 1 && triangle[1].uv[1] == 1);
        CHECK(triangle[2].uv[0] == 0 && triangle[2].uv[1] == 0);
    }

    overlay.faces = 0;
    const std::array<openrac::scene::Vertex, 3> empty{};

    CHECK(openrac::scene::visual_model::face_axis(empty, cube, overlay) == -1);
}

// Transparent overlay pixels preserve the source; opaque pixels replace it, independent of any game texture.
void test_overlay_alpha() {
    openrac::renderer::Rgba8Image source(2, 1);

    source.pixels = {10, 20, 30, 255, 40, 50, 60, 255};
    const std::vector<std::uint8_t> pixels{200, 100, 50, 0, 200, 100, 50, 255};
    const openrac_visual_overlay overlay{2, 1, pixels.data(), {0, 0, 1, 1}, 63};
    const auto result = openrac::scene::visual_model::overlay_image(source, overlay, pixels);

    CHECK(result.pixels == std::vector<std::uint8_t>({10, 20, 30, 255, 200, 100, 50, 255}));
    const auto mixed =
        openrac::scene::visual_model::over_pixel({10, 20, 30, 255}, {200, 100, 50, 128});
    CHECK(mixed == (std::array<std::uint8_t, 4>{105, 60, 40, 255}));
    CHECK(source.pixels == std::vector<std::uint8_t>({10, 20, 30, 255, 40, 50, 60, 255}));
}

// Mod colours and neutralisation affect only the imported variant's copies.
void test_colour_copy() {
    using namespace openrac::scene;
    LevelData level;
    openrac::renderer::Rgba8Image image(1, 1);

    image.pixels = {160, 80, 40, 255};
    level.images.push_back(image);
    level.image_paths.push_back("synthetic");
    level.translucent_images.push_back(false);
    Material material;

    material.image = 0;
    level.materials.push_back(material);

    for (std::uint32_t n = 0; n < 3; ++n) {
        Vertex vertex{};

        vertex.position[2] = static_cast<float>(n) / 2;
        std::fill_n(vertex.colour, 4, 1.0f);
        level.vertices.push_back(vertex);
        level.indices.push_back(n);
    }

    Model model;

    model.max = {1, 1, 1};
    Primitive primitive;

    primitive.index_count = 3;
    model.primitives.push_back(primitive);
    level.models.push_back(model);
    level.models.push_back(model);
    openrac_visual_definition style{};

    style.size = sizeof style;
    style.colour_axis = 2;
    style.colour_count = 2;
    style.positions[1] = 1;
    style.colours[0][0] = style.colours[0][3] = 1;
    style.colours[1][2] = style.colours[1][3] = 1;
    std::fill_n(style.tint, 4, 1.0f);
    style.flags = OPENRAC_VISUAL_NEUTRAL_TEXTURE | OPENRAC_VISUAL_NEUTRAL_MATERIAL;
    CHECK(visual_model::apply(level, 1, style, {}));
    CHECK(level.images[0].pixels == image.pixels && level.models[0].primitives[0].material == 0);
    CHECK(level.images[1].pixels == std::vector<std::uint8_t>({160, 160, 160, 255}));
    CHECK(level.vertices[0].colour[0] == 1 && level.vertices[0].colour[2] == 1);
    CHECK(level.vertices[3].colour[0] == 1 && level.vertices[3].colour[2] == 0);
    CHECK(level.vertices[4].colour[0] == .5f && level.vertices[4].colour[2] == .5f);
    CHECK(level.vertices[5].colour[0] == 0 && level.vertices[5].colour[2] == 1);
    CHECK(!visual_model::apply(level, 2, style, {}));
}

// Each supplied frame converts directly without changing native calibration tables.
void test_framing() {
    const openrac_visual_frame frame{
        2, 3, 4, .5f, 10, 20, 30, {6, 7, 8}, OPENRAC_VISUAL_SPIN | OPENRAC_VISUAL_PIVOT
    };
    const auto result = openrac::scene::visual_frame(frame);

    CHECK(result.model.x == 2 && result.model.y == 3 && result.z == 4 && result.model.size == .5f);
    CHECK(result.model.pitch == 10 && result.model.yaw == 20 && result.model.roll == 30);
    CHECK(result.model.pivot_x == 6 && result.model.pivot_y == 7 && result.model.pivot_z == 8);
    CHECK(result.model.spin && result.model.pivot_enabled);
}
}  // namespace

// Reports allocation failures as a failed test rather than escaping the process entry.
int main() {
    try {
        test_box_faces();
        test_overlay_alpha();
        test_colour_copy();
        test_framing();
        return openrac::test::result();
    } catch (...) {
        return 1;
    }
}
