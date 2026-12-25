// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Maps runtime renderer choices into the context-free shader assembly options.

#include "common/stats.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/viewer/shader_sources.h"

namespace openrac::lighting::shader_sources {
Options runtime_options() {
    Options out;

    out.enhanced = renderer::enhanced_rendering_available();
    out.water_local = renderer::render_opt::enabled(renderer::render_opt::Opt::WaterLocalShader);
    out.gather = !stats::probe(
        "OPENRAC_SHADOW_GATHER_OFF", "Reference: individual shadow fetches (reload level)"
    );
    out.filter_reference =
        stats::probe("OPENRAC_SHADOW_FILTER_REFERENCE", "Reference: nine bilinear shadow taps");

    return out;
}
}  // namespace openrac::lighting::shader_sources
