// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the report of a structure bake (structure_placement_report.h).

#include "polaris/enhanced/tools/baker/output/structure_placement_report.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/probes.h"
#include "polaris/enhanced/tools/baker/output/probe_packaging.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
namespace {
// What one group and side of the structure grids light.
struct Coverage {
    unsigned sampled = 0;           // Receivers checked.
    unsigned covered = 0;           // Receivers with any visible local lighting.
    unsigned strongly_covered = 0;  // Receivers with mostly local lighting.
    std::vector<Float3> misses;     // Up to 256 receivers no grid lights.
};

// Writes each group's and side's coverage of `totals` to `grids`.
void write_coverage(
    std::ostream& grids, const std::map<std::pair<unsigned, bool>, Coverage>& totals
) {
    bool comma = false;

    // Write each group's totals.
    for (const auto& [key, counts] : totals) {
        grids << (comma ? "," : "") << "{\"group\":" << key.first << ",\"side\":\""
              << (key.second ? "interior" : "exterior") << "\",\"covered\":" << counts.covered
              << ",\"strongly_covered\":" << counts.strongly_covered
              << ",\"samples\":" << counts.sampled << ",\"misses\":[";

        // Write its misses.
        for (std::size_t i = 0; i < counts.misses.size(); ++i) {
            if (i) {
                grids << ',';
            }

            const auto& p = counts.misses[i];

            grids << '[' << p[0] << ',' << p[1] << ',' << p[2] << ']';
        }

        grids << "]}";
        comma = true;
    }
}
}  // namespace

void report_structure_bake(
    const std::filesystem::path& output,
    const StructurePlan& plan,
    std::ostream& log,
    const FreeProbeField& free_field
) {
    // Only a plan with a preview is reported.
    if (plan.preview.empty()) {
        return;
    }

    auto text = plan.preview;

    text.pop_back();
    std::ostringstream grids;

    grids << ",\"baked_grids\":[],\"coverage\":[";
    std::map<std::pair<unsigned, bool>, Coverage> totals;

    // Check each receiver.
    for (const auto& receiver : plan.receivers) {
        float local_weight = 0;
        bool covered = false;

        if (!free_field.lookup.words.empty()) {
            const auto lit = sample_free_probe_bricks(
                free_field.lookup,
                free_field.sparse,
                free_field.captures,
                receiver.position,
                receiver.normal,
                .02f,
                {},
                local_weight
            );
            covered = lit && local_weight > 0 && lit->visibility > 0;
        }

        auto& counts = totals[{receiver.group, receiver.interior}];

        ++counts.sampled;
        counts.covered += covered;
        counts.strongly_covered += covered && local_weight >= .5f;

        // Keep up to 256 misses.
        if (!covered && counts.misses.size() < 256) {
            counts.misses.push_back(receiver.position);
        }
    }

    for (const auto& [key, counts] : totals) {
        log << "Structure " << key.first << (key.second ? " interior: " : " exterior: ")
            << counts.covered << '/' << counts.sampled << " receivers covered, "
            << counts.strongly_covered << " mostly local\n";
    }

    write_coverage(grids, totals);
    grids << "]}";
    text += grids.str();

    // A failed write is an error.
    if (const auto written = write_stage_file(output / kStructurePlacementReport, text); !written) {
        throw std::runtime_error(written.error().message);
    }
}
}  // namespace openrac::lighting
