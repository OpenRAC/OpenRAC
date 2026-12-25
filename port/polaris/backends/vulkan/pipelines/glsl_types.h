// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// glslang's numbers for GLSL's types, which its reflection answers with
// (TObjectReflection::glDefineType). The SPIR-V cache and the shader package keep them.

#pragma once

#include <cstdint>

namespace openrac::vk::glsl {

using Type = std::uint32_t;

inline constexpr Type kInt = 0x1404;
inline constexpr Type kUint = 0x1405;
inline constexpr Type kVec2 = 0x8B50;
inline constexpr Type kVec3 = 0x8B51;
inline constexpr Type kVec4 = 0x8B52;
inline constexpr Type kIvec2 = 0x8B53;
inline constexpr Type kIvec3 = 0x8B54;
inline constexpr Type kIvec4 = 0x8B55;
inline constexpr Type kMat2 = 0x8B5A;
inline constexpr Type kMat3 = 0x8B5B;
inline constexpr Type kMat4 = 0x8B5C;
inline constexpr Type kUvec2 = 0x8DC6;
inline constexpr Type kUvec3 = 0x8DC7;
inline constexpr Type kUvec4 = 0x8DC8;

inline constexpr Type kSampler2D = 0x8B5E;
inline constexpr Type kSamplerCube = 0x8B60;
inline constexpr Type kSampler2DArray = 0x8DC1;
inline constexpr Type kSamplerBuffer = 0x8DC2;
inline constexpr Type kIntSampler2D = 0x8DCA;
inline constexpr Type kIntSamplerCube = 0x8DCC;
inline constexpr Type kIntSampler2DArray = 0x8DCF;
inline constexpr Type kIntSamplerBuffer = 0x8DD0;
inline constexpr Type kUintSampler2D = 0x8DD2;
inline constexpr Type kUintSamplerCube = 0x8DD4;
inline constexpr Type kUintSampler2DArray = 0x8DD7;
inline constexpr Type kUintSamplerBuffer = 0x8DD8;

// Returns the bytes one element of a uniform of `type`, which is no sampler, takes in its block.
[[nodiscard]] constexpr int element_bytes(Type type) {
    // The types the shaders use; the rest are single numbers.
    switch (type) {
        case kMat4:
            return 64;
        case kMat3:
            return 48;  // Three padded columns.
        case kMat2:
            return 32;
        case kVec4:
        case kIvec4:
        case kUvec4:
            return 16;
        case kVec3:
        case kIvec3:
        case kUvec3:
            return 12;
        case kVec2:
        case kIvec2:
        case kUvec2:
            return 8;
        default:
            return 4;
    }
}

}  // namespace openrac::vk::glsl
