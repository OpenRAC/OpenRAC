// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// An indexed picture replaced by the PCSX2 pack under the name PCSX2 gives its size.
#pragma once

#include <cstdint>
#include <span>

#include "polaris/assets/textures/pcsx2_pack.h"

namespace openrac::test {

// Replaces `image`, whose texels are `indices` into `palette`. `high`: named as the top byte of 32-bit
// words (PSMT8H). `pending` as pcsx2_pack::replace takes it.
inline bool replace_indexed8(
    renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    renderer::AlphaScale alpha = renderer::AlphaScale::Full,
    bool high = false,
    bool* pending = nullptr
) {
    const auto tex0 = renderer::pcsx2_pack::indexed8_tex0(image.width, image.height, high);

    return tex0 && renderer::pcsx2_pack::replace(image, *tex0, indices, palette, alpha, pending);
}

}  // namespace openrac::test
