// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The configuration every Embree device of the offline baker is made with. Embree picks its ray
// kernels (SSE2, SSE4.2, AVX, AVX2, AVX-512) from the CPU it runs on, and their hits differ in the
// last bits, so a bake differs a little from one CPU to the next. OPENRAC_EMBREE_MAX_ISA caps the
// kernels for the tests that pin a bake's exact result; unset, Embree uses the CPU's best.

#pragma once

#include <string>

#include "common/env.h"

#include <embree4/rtcore.h>

namespace openrac::lighting {

// Makes an Embree device with `config` (Embree's own "name=value,..." text, which may be empty)
// and the OPENRAC_EMBREE_MAX_ISA cap when it is set. Null when Embree cannot make one.
[[nodiscard]] inline RTCDevice new_embree_device(std::string config) {
    // The cap joins the caller's settings.
    if (const auto isa = env::value(env::Var::EmbreeMaxIsa)) {
        config += (config.empty() ? "" : ",") + std::string("max_isa=") + std::string(*isa);
    }

    return rtcNewDevice(config.empty() ? nullptr : config.c_str());
}
}  // namespace openrac::lighting
