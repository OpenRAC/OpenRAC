// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reserved specialization IDs shared by shader assembly and pipeline creation, without Vulkan
// headers.
#pragma once
#include <cstddef>
#include <cstdint>

namespace openrac::vkgl::detail {
// Specialisation constant id of the flag that says the pipeline's clip z is already 0..w.
inline constexpr std::uint32_t kClipZeroToOneConstant = 900;
// Specialisation constant id of the material texture capacity.
inline constexpr std::uint32_t kMaterialTextureCapacityConstant = 901;
// Specialisation constant id of the first feature mode; mode n takes this plus n.
inline constexpr std::uint32_t kModeConstantBase = 1000;
// The most feature modes one pipeline variant can fix.
inline constexpr std::size_t kModeConstants = 47;
}  // namespace openrac::vkgl::detail
