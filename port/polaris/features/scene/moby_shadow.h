// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Moby shadows read from game memory: whether a moby casts its blob shadow this frame, along
// which direction, between which heights and how faded (from the game's MobyProc), and the
// sphere and capsule proxies its class carries, posed by its joints. Drawing them is left to
// polaris/features/effects/shadow_volume.h.

#pragma once
#include <cstdint>
#include <span>
#include <vector>

#include "polaris/features/effects/shadow_volume.h"
#include "polaris/features/scene/moby_pose.h"

namespace openrac::scene {
// One moby's shadow for this frame, as the game's MobyProc decides it.
struct MobyShadowState {
    bool enabled = false;              // True when the moby casts a shadow this frame.
    renderer::Vec3 extrusion{};        // The cast direction, 1000 units long.
    std::array<float, 2> heights{};    // Low and high world z of the ground slab it lands in.
    float scale = 0;                   // Distance fade, 0 to 1, applied to the proxies' size.
    std::uint8_t direction_index = 0;  // Which of the four shadow directions it uses.
};

// Returns the shadow state of the moby record at `moby` in `ram`, with `directions` the address
// of the game's four shadow direction vectors and `view` the camera's view matrix. Disabled
// when the record or table does not fit in `ram` or the moby casts no shadow.
// MobyProc (NTSC 0x212738..0x2128bc): selected direction, ground slab,
// mode gates and distance fade. The game updates the table and moby fields.
MobyShadowState moby_shadow_state(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
);

// Going Commando's MobyProc (0x2A6010..0x2A6188) and shadow list (func_002DFD88): the slab lies
// across the moby's up axis (matrix row +0xE0), +0x70 along it from the moby's position and +0x74
// either side; +0xBD below 0 casts along that axis reversed; the fade distance is byte +0x6F. The
// heights returned are the slab's world z where its centre is cast.
// Takes the same arguments as moby_shadow_state.
MobyShadowState moby_shadow_state_on_axis(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
);

// Returns the shadow proxies of the moby at `moby`, in world space through `model`, shrunk by
// `scale` (0 to 1). Empty when the record, class or pose cannot be read.
// The relocated class block, posed with P_j (not the mesh's P_j S_j); by `keys` when given.
std::vector<renderer::ShadowCapsule> moby_shadows(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    const renderer::Mat4& model,
    float scale = 1.0f,
    const AnimKeys* keys = nullptr
);
}  // namespace openrac::scene
