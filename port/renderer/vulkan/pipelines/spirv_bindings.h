// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Descriptor bindings declared by one compiled SPIR-V stage, independent of its CPU reflection.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace openrac::vkgl {
// Returns the bindings of the variables in descriptor set 0 of a SPIR-V module, including those
// with no set decoration.
inline std::vector<std::uint32_t> spirv_set0_bindings(std::span<const std::uint32_t> code) {
    // SPIR-V OpDecorate, Binding and DescriptorSet (instruction and Decoration tables).
    constexpr std::uint32_t kHeaderWords = 5;
    constexpr std::uint32_t kOpDecorate = 71;
    constexpr std::uint32_t kBinding = 33;
    constexpr std::uint32_t kDescriptorSet = 34;

    std::unordered_map<std::uint32_t, std::uint32_t> binding_of;
    std::unordered_map<std::uint32_t, std::uint32_t> set_of;

    // Walk the SPIR-V instructions after the header; each starts with its word count.
    for (std::size_t at = kHeaderWords; at < code.size();) {
        const std::uint32_t count = code[at] >> 16;

        // A zero or overlong word count means the module is malformed, so stop reading it.
        if (count == 0 || count > code.size() - at) {
            break;
        }

        // Collect the binding and descriptor set decorations of each variable id.
        if ((code[at] & 0xffffu) == kOpDecorate && count >= 4) {
            // The decoration kind picks which map the value goes into.
            if (code[at + 2] == kBinding) {
                binding_of[code[at + 1]] = code[at + 3];
            } else if (code[at + 2] == kDescriptorSet) {
                set_of[code[at + 1]] = code[at + 3];
            }
        }

        at += count;
    }

    std::vector<std::uint32_t> out;

    // Report the binding of each decorated variable that is in set 0.
    for (const auto& [id, binding] : binding_of) {
        const auto set = set_of.find(id);

        // A variable with no set decoration is counted as set 0 here.
        if (set == set_of.end() || set->second == 0) {
            out.push_back(binding);
        }
    }

    return out;
}
}  // namespace openrac::vkgl
