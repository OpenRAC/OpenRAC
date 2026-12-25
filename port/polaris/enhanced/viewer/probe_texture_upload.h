// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared device-format validation before direct uploads of compressed probe assets.

#pragma once
#include <stdexcept>

#include "polaris/enhanced/lighting/probe_texture.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"

namespace openrac::lighting {
// Returns the stored GPU format, or throws within the owning loader when a local rebake is needed.
inline renderer::gpu::Format probe_texture_storage(ProbeTextureFormat format) {
    using renderer::gpu::Format;

    // Blocks are uploaded as they are where the device reads them.
    if (format == ProbeTextureFormat::Bc6h && renderer::gpu::takes(Format::Bc6Float)) {
        return Format::Bc6Float;
    }

    // Phones have the other kind of blocks.
    if (format == ProbeTextureFormat::Astc8x8 && renderer::gpu::takes(Format::Astc8)) {
        return Format::Astc8;
    }

    // A compressed bake the GPU cannot read needs a rebake.
    if (format != ProbeTextureFormat::R11G11B10) {
        throw std::runtime_error(
            "probe texture compression is unsupported on this GPU; rebake lighting"
        );
    }

    return Format::Rgb11Float;
}
}  // namespace openrac::lighting
