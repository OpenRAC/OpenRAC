// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Switches the renderer between its GPU-driven paths and their CPU references, for tests that
// compare the two.
#pragma once
#include <cstring>

#include "common/stats.h"
#include "renderer/gl/gl.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif
namespace openrac::test {
// Turns the legacy material shader reference on when `legacy`, through its stats probe.
inline void gpu_material_reference(bool legacy) {
    stats::probe("OPENRAC_GPU_MATERIALS_OFF", "Legacy material shader reference (reload shaders)");

    // Only the probe registered above is switched.
    for (auto* probe : stats::probes()) {
        // The probe is found by its variable's name.
        if (std::strcmp(probe->variable, "OPENRAC_GPU_MATERIALS_OFF") == 0) {
            probe->on = legacy;
        }
    }
}

// Turns the CPU reference for GPU-driven draws on when `cpu`, through its stats probe.
inline void gpu_draw_reference(bool cpu) {
    stats::probe("OPENRAC_GPU_DRIVEN_OFF", "CPU reference for GPU draw comparisons");

    // Only the probe registered above is switched.
    for (auto* probe : stats::probes()) {
        // The probe is found by its variable's name.
        if (std::strcmp(probe->variable, "OPENRAC_GPU_DRIVEN_OFF") == 0) {
            probe->on = cpu;
        }
    }
}

// Returns whether the renderer draws GPU-driven now; never without Vulkan.
inline bool gpu_draw_active() {
#if defined(OPENRAC_VULKAN)
    return vkgl::gpu_driven_active();
#else
    return false;
#endif
}
}  // namespace openrac::test
