// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the backend does differently on some GPUs because of their driver: every such rule in one
// place. A rule names the GPUs it is for and why it exists. What a device can say itself (a
// feature, a limit, an extension) is asked of the device instead.

#pragma once

#include <volk.h>

namespace openrac::vk {

struct DriverQuirks {
    // The GPU draws in tiles (tile_based()): Arm, Qualcomm, Apple and Imagination.
    bool tile_based = false;
    // Passes go on the CPU tape, not in secondary buffers (vk-pass-tape): Adreno before 650 turns
    // its low-resolution Z off for a pass run from a secondary buffer.
    bool pass_tape = false;
    // Vertex shaders write no clip distance: Arm's shader compiler crashes on it.
    bool no_clip_distance = false;
    // A copy to one aspect of a packed depth-stencil image damages the other, and so can a
    // resolve: lavapipe.
    bool copy_damages_aspect = false;
};

// The quirks of a device. OPENRAC_TILE_BASED and OPENRAC_PASS_TAPE decide theirs when set: 1 for
// yes, anything else for no.
[[nodiscard]] DriverQuirks driver_quirks(const VkPhysicalDeviceProperties& device);

}  // namespace openrac::vk
