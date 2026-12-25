// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reserved specialization IDs shared by shader assembly and pipeline creation, without Vulkan
// headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace openrac::vk::detail {
// Specialisation constant id of the flag that says the pipeline's clip z is already 0..w.
inline constexpr std::uint32_t kClipZeroToOneConstant = 900;
// Specialisation constant id of the material texture capacity.
inline constexpr std::uint32_t kMaterialTextureCapacityConstant = 901;
// Specialisation constant id of the flag that says the stage reads its modes from the uniforms
// (a pipeline any modes draw with), not from the constants below.
inline constexpr std::uint32_t kLiveModesConstant = 902;
// The prefix of the uniform a mode's live value is read from.
inline constexpr std::string_view kLiveModePrefix = "openrac_live_";
// Specialisation constant id of the first feature mode; mode n takes this plus n.
inline constexpr std::uint32_t kModeConstantBase = 1000;
// The most feature modes one pipeline variant can fix.
inline constexpr std::size_t kModeConstants = 47;
}  // namespace openrac::vk::detail
