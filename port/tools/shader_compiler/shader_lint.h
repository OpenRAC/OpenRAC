// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Finds undefined behaviour in compiled shaders: the kind that looks right on one driver and wrong
// on another.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openrac::shader_compiler {
// What a shader must not do.
enum class ShaderRule {
    UnwrittenOutput,  // A fragment output that a path to the end leaves unwritten.
    UnwrittenRead,    // A local variable read on a path that never wrote it.
    UnevenDerivative  // A derivative, or a sample that takes its level from one, where
                      // neighbouring pixels may have taken another path.
};

// One broken rule, once for each place in a shader.
struct ShaderFault {
    ShaderRule rule;
    std::string place;  // "function:variable", or the output's name.
    bool operator==(const ShaderFault&) const = default;
};

// Checks one unoptimised SPIR-V module. Malformed code throws std::runtime_error.
std::vector<ShaderFault> lint_shader(std::span<const std::uint32_t> code);

// Returns whether a person has looked at the fault and found it harmless (the list says why).
bool is_reviewed(const ShaderFault& fault);

// Returns the fault as one line for the build's log.
std::string describe(const ShaderFault& fault);
}  // namespace openrac::shader_compiler
