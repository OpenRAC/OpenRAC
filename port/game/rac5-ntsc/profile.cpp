// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Size Matters (NTSC-U) for the window (game/common/profile.h): the camera that the frame's meshes were drawn
// with. The game has no extracted levels and none of the first games' moving objects: its meshes come as strips
// (host/levels/mesh_strips.cpp).

#include "game/common/profile.h"

#include <cmath>

#include "host/levels/draw.h"

namespace openrac::host {
namespace {

class Rac5Profile final : public GameProfile {
public:
    // Returns the camera of the last frame; one that looks nowhere while the game draws no world.
    [[nodiscard]] GameState
    read_state(std::span<const std::uint8_t> /*ram*/, int /*level*/) const override {
        GameState state;
        float view[4][4];
        float projection[4][4];

        state.forward = {0.0f, 0.0f, 0.0f};

        if (rac5_draw_camera(view, projection) == 0) {
            return state;
        }

        // The rows of the view matrix are the camera's axes: right, up and back.
        const auto axis = [&view](std::size_t r) {
            return renderer::Vec3{view[0][r], view[1][r], view[2][r]};
        };
        const renderer::Vec3 right = axis(0);
        const renderer::Vec3 up = axis(1);
        const renderer::Vec3 back = axis(2);

        // The eye is what the matrix takes to the origin.
        for (std::size_t c = 0; c < 3; c++) {
            state.forward[c] = -back[c];
            state.up[c] = up[c];
            state.left[c] = -right[c];
            state.camera_position[c] =
                -(view[3][0] * right[c] + view[3][1] * up[c] + view[3][2] * back[c]);
        }

        state.tan_half_fov_x = 1.0f / std::abs(projection[0][0]);
        state.tan_half_fov_y = 1.0f / std::abs(projection[1][1]);

        return state;
    }

    // Its meshes are strips that the host C records; it sends no list that the window reads.
    [[nodiscard]] bool world_in_commands() const override { return true; }
};

}  // namespace

const GameProfile& game_profile(std::string_view /*game*/) {
    static const Rac5Profile profile;
    return profile;
}

}  // namespace openrac::host
