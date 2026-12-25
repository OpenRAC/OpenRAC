// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files that open and close the device share (vk_device.cpp).

#pragma once

#include <cstdint>
#include <string>

namespace openrac::vk::detail {

// `v`, a Vulkan version, as text ("1.3.280").
std::string version_text(std::uint32_t v);

// Opens the pipeline cache with what the last run saved; false when the device refuses it.
bool make_pipeline_cache();

// Saves the pipeline cache for the next run.
void save_pipeline_cache();

}  // namespace openrac::vk::detail
