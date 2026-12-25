// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The driver quirks' rules (driver_quirks.h).

#include "polaris/backends/vulkan/context/driver_quirks.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <string_view>

#include "common/env.h"

namespace openrac::vk {
namespace {

// PCI vendor ids.
constexpr std::uint32_t kImagination = 0x1010;
constexpr std::uint32_t kApple = 0x106B;
constexpr std::uint32_t kArm = 0x13B5;
constexpr std::uint32_t kQualcomm = 0x5143;

// The model in an Adreno's device name, 0 in any other name. The name reads "Adreno (TM) 610"
// (Qualcomm) or "Turnip Adreno (TM) 610" (Mesa).
int adreno_model(std::string_view name) {
    constexpr std::string_view kAdreno = "Adreno (TM) ";
    const auto at = name.find(kAdreno);

    // Another GPU's name, or one without the model.
    if (at == std::string_view::npos) {
        return 0;
    }

    int model = 0;

    std::from_chars(name.data() + at + kAdreno.size(), name.data() + name.size(), model);

    return model;
}

// Whether the variable, when it is set, or else the rule says so.
bool chosen_or(env::Var variable, bool rule) {
    const auto chosen = env::value(variable);

    return chosen ? *chosen == "1" : rule;
}

}  // namespace

DriverQuirks driver_quirks(const VkPhysicalDeviceProperties& device) {
    constexpr std::array kTiled = {kArm, kQualcomm, kApple, kImagination};
    // The first Adreno with low-resolution Z in secondary buffers (Qualcomm's and Mesa's docs).
    constexpr int kFirstSecondaryLrz = 650;
    const std::string_view name = device.deviceName;
    const int adreno = device.vendorID == kQualcomm ? adreno_model(name) : 0;

    return {
        .tile_based = chosen_or(
            env::Var::TileBased,
            std::find(kTiled.begin(), kTiled.end(), device.vendorID) != kTiled.end()
        ),
        .pass_tape = chosen_or(env::Var::PassTape, adreno > 0 && adreno < kFirstSecondaryLrz),
        .no_clip_distance = device.vendorID == kArm,
        .copy_damages_aspect = name.starts_with("llvmpipe"),
    };
}

}  // namespace openrac::vk
