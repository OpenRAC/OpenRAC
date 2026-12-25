// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The choice of the enhanced renderer (enhanced_rendering.h).

#include "polaris/core/settings/enhanced_rendering.h"

#include <optional>
#include <string_view>

#include "common/env.h"

namespace openrac::renderer {
namespace {

// The choice; empty until it is made or first asked for.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): one for the whole session
std::optional<bool> g_chosen;

// Returns the choice OPENRAC_ENHANCED or OPENRAC_PROBE_GI make when the setting has not.
bool chosen_by_environment() {
    // OPENRAC_ENHANCED decides when it has a value; without one, a probe bake to light with does.
    if (!env::value(env::Var::Enhanced).value_or("").empty()) {
        return env::flag(env::Var::Enhanced);
    }

    const std::string_view probes = env::value(env::Var::ProbeGi).value_or("");

    return !probes.empty() && probes != "0";
}

}  // namespace

bool enhanced_rendering_enabled() {
    // Nothing chose before.
    if (!g_chosen) {
        g_chosen = chosen_by_environment();
    }

    return *g_chosen;
}

void set_enhanced_rendering(bool on) {
    g_chosen = on;
}

}  // namespace openrac::renderer
