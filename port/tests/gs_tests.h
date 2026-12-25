// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The console's TEST and ALPHA words as the renderer's tests and blend, to check the settings the port
// takes from the games against.
#pragma once

#include "gs_words.h"
#include "polaris/features/direct/direct.h"

namespace openrac::test {

// Returns the alpha test of the word `test`.
inline renderer::AlphaTest alpha_test_from_gs(const renderer::gs::Test& test) {
    renderer::AlphaTest out;

    // The alpha test is read only when ATE is set.
    if (test.ate) {
        out.compare = static_cast<renderer::Compare>(test.atst);
        out.reference = test.aref;
        out.fail = static_cast<renderer::FailWrites>(test.afail);
    }

    return out;
}

// Returns the depth test of the word `test`.
inline renderer::DepthTest depth_test_from_gs(const renderer::gs::Test& test) {
    using renderer::DepthCompare;
    // The chip's depth tests in the order of their numbers: never, always, at least, greater.
    constexpr DepthCompare kCompare[] = {
        DepthCompare::Never, DepthCompare::Always, DepthCompare::GreaterEqual, DepthCompare::Greater
    };
    renderer::DepthTest out;

    out.enabled = test.zte;
    out.compare = kCompare[static_cast<int>(test.ztst)];

    return out;
}

using renderer::translate_blend;

// Returns the GPU's blend of the word `alpha`.
inline renderer::GpuBlend translate_blend(const renderer::gs::Alpha& alpha) {
    return renderer::translate_blend(renderer::blend_from_gs(alpha));
}

}  // namespace openrac::test
