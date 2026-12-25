// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The joint number a glTF node's name gives (polaris/features/scene/level.cpp): joint_NNN, the form the exporters
// name a skin's joints in, numbered as the game numbers them.

#pragma once

#include <algorithm>
#include <limits>
#include <string_view>

namespace openrac::scene {

// The NNN of a name `joint_` followed by digits (joint_12 is 12), else `fallback`: a name with no
// digit right after the prefix (no digits, a sign, a space) and any other name. Whatever follows
// the digits is ignored, as atoi did: the exporter's joint_071_post, the post-scale node of joint
// 71, is 71 too, so both take the joint's posed matrix (a Ratchet glove would stretch without it).
// Not clamped: the caller decides what a number past the palette's 255 is. A number too big for an
// int is INT_MAX.
inline int joint_number(std::string_view name, int fallback) {
    constexpr std::string_view kPrefix = "joint_";

    // A name that is only the prefix, or does not start with it, names no joint.
    if (name.size() <= kPrefix.size() || name.substr(0, kPrefix.size()) != kPrefix) {
        return fallback;
    }

    constexpr long long kMax = std::numeric_limits<int>::max();
    long long number = 0;
    bool digits = false;

    // Read the digits after the prefix, capped at INT_MAX so a long run cannot overflow.
    for (const char c : name.substr(kPrefix.size())) {
        // The number ends at the first non-digit; the rest of the name is ignored.
        if (c < '0' || c > '9') {
            break;
        }

        digits = true;
        number = std::min(number * 10 + (c - '0'), kMax);
    }

    return digits ? static_cast<int>(number) : fallback;
}

}  // namespace openrac::scene
