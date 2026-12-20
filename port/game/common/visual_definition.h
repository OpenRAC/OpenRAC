// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Validates and owns a mod's generic render definition; no game classes or presentation defaults live here.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "openrac/openrac_mod.h"

namespace openrac::mods {

// An immutable registered variant with owned overlay pixels; the public pointer is never retained.
struct VisualDefinition {
    int id;                            // Private render identity, outside native class ids.
    openrac_visual_definition style;   // The mod's copied options; overlay.rgba is null here.
    std::vector<std::uint8_t> pixels;  // Copied straight-alpha RGBA8, or empty without an overlay.
};

// Returns whether every component is finite and lies in the inclusive unit interval.
inline bool visual_unit_values(const float* values, std::size_t count) {
    return std::all_of(values, values + count, [](float value) {
        return std::isfinite(value) && value >= 0 && value <= 1;
    });
}

// Rejects non-finite transforms, unknown flags and scales outside the supported range; scale 0 is
// the game's own framing.
inline bool valid_visual_frame(const openrac_visual_frame& frame) {
    const std::array values{
        frame.x,
        frame.y,
        frame.z,
        frame.scale,
        frame.pitch,
        frame.yaw,
        frame.roll,
        frame.pivot[0],
        frame.pivot[1],
        frame.pivot[2]
    };
    return (frame.flags & ~(OPENRAC_VISUAL_SPIN | OPENRAC_VISUAL_PIVOT)) == 0 && frame.scale >= 0
           && frame.scale <= 1000 && std::all_of(values.begin(), values.end(), [](float value) {
                  return std::isfinite(value);
              });
}

// Checks the bounded image, its faces and its crop before any pixels are copied.
inline bool valid_visual_overlay(const openrac_visual_overlay& overlay) {
    // An absent overlay needs neither a pixel buffer nor face-selection settings.
    if (overlay.width == 0 && overlay.height == 0) {
        return overlay.rgba == nullptr;
    }

    return overlay.width > 0 && overlay.height > 0 && overlay.width <= OPENRAC_VISUAL_IMAGE_MAX
           && overlay.height <= OPENRAC_VISUAL_IMAGE_MAX && overlay.rgba != nullptr
           && overlay.faces > 0 && (overlay.faces & ~63u) == 0
           && visual_unit_values(overlay.source_uv, 4)
           && overlay.source_uv[0] < overlay.source_uv[2]
           && overlay.source_uv[1] < overlay.source_uv[3];
}

// Checks the extensible struct before registration; unused ramp stops are ignored.
inline bool valid_visual_definition(const openrac_visual_definition& definition) {
    // Native source ids never name another registered definition, preventing recursive imports.
    if (definition.size < sizeof definition || definition.source_class < 0
        || definition.source_class > 0xFFFF
        || (definition.flags
            & ~(OPENRAC_VISUAL_NEUTRAL_TEXTURE | OPENRAC_VISUAL_NEUTRAL_MATERIAL
                | OPENRAC_VISUAL_REPLACE_COLOUR))
               != 0
        || definition.colour_axis > 2 || definition.colour_count > OPENRAC_VISUAL_COLOURS_MAX
        || !visual_unit_values(definition.tint, 4) || !valid_visual_overlay(definition.overlay)) {
        return false;
    }

    for (const auto& frame : definition.frames) {
        if (!valid_visual_frame(frame)) {
            return false;
        }
    }

    for (std::uint32_t n = 0; n < definition.colour_count; ++n) {
        if (!visual_unit_values(definition.colours[n], 4) || !std::isfinite(definition.positions[n])
            || definition.positions[n] < 0 || definition.positions[n] > 1
            || (n && definition.positions[n] <= definition.positions[n - 1])) {
            return false;
        }
    }

    return definition.colour_count < 2
           || (definition.positions[0] == 0
               && definition.positions[definition.colour_count - 1] == 1);
}

// Copies validated options and pixels while the caller's buffers are alive; allocation may throw to the API boundary.
inline std::shared_ptr<const VisualDefinition> copy_visual_definition(
    int id, const openrac_visual_definition& source
) {
    auto result = std::make_shared<VisualDefinition>();
    result->id = id;
    result->style = source;
    if (source.overlay.width) {
        const std::size_t bytes =
            static_cast<std::size_t>(source.overlay.width) * source.overlay.height * 4;
        result->pixels.assign(source.overlay.rgba, source.overlay.rgba + bytes);
    }
    result->style.overlay.rgba = nullptr;
    return result;
}

}  // namespace openrac::mods
