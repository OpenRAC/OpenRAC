// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the report of a structure bake (structure_placement_report.h).

#include "enhanced/tools/baker/output/structure_placement_report.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/probes.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
namespace {
// What one group and side of the structure grids light.
struct Coverage {
    unsigned sampled = 0;        // Receivers checked.
    unsigned covered = 0;        // Receivers a grid lights.
    std::vector<Float3> misses;  // Up to 256 receivers no grid lights.
};

// Returns `a` minus `b`.
Float3 sub(Float3 a, Float3 b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

// Returns the length of `a`.
float length(Float3 a) {
    return std::sqrt(bake_detail::dot(a, a));
}

// Decodes each planned grid of `plan`, adding its record to `grids` and its count of eligible
// probes to `log`.
std::vector<ProbeVolume> decode_grids(
    const StructurePlan& plan, std::ostream& grids, std::ostream& log
) {
    std::vector<ProbeVolume> volumes;

    // Decode each grid.
    for (unsigned index = 0; index < plan.grids.size(); ++index) {
        const auto& grid = plan.grids[index];
        auto decoded = decode_probes(bake_json::source_bytes(grid.asset));

        const auto valid =
            std::ranges::count_if(decoded.probes, [](const Probe& p) { return p.valid; });
        grids << (index ? "," : "") << "{\"group\":" << grid.group << ",\"asset\":\""
              << grid.asset.filename().string() << "\",\"side\":\""
              << (grid.interior ? "interior" : "exterior") << "\",\"valid\":" << valid
              << ",\"planned\":" << std::ranges::count(grid.mask, 1) << '}';
        log << grid.asset.filename().string() << ": " << valid
            << " eligible baked structure probes\n";
        volumes.push_back(std::move(decoded));
    }

    return volumes;
}

// True when `grid`, decoded as `volume`, lights `receiver` and has a valid probe near it.
bool grid_covers(
    const StructurePlan& plan,
    const StructureGrid& grid,
    const ProbeVolume& volume,
    const StructurePlan::Receiver& receiver
) {
    const auto lighting = sample_local_probes(volume, receiver.position, receiver.normal);

    // The grid must light the receiver.
    if (!lighting || lighting->coverage <= 0 || lighting->visibility <= 0) {
        return false;
    }

    // Look for a valid probe near it.
    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        // Invalid probes are skipped.
        if (!volume.probes[i].valid) {
            continue;
        }

        const auto p = volume.position(i);
        const auto delta = sub(p, receiver.position);

        // Close enough, in front of the surface, and visible.
        if (length(delta) <= grid.grid.spacing[0] * 1.75f
            && bake_detail::dot(delta, receiver.normal) >= 0
            && plan.visible(receiver.position, p)) {
            return true;
        }
    }

    return false;
}

// True when a grid of `receiver`'s group and side covers it.
bool receiver_covered(
    const StructurePlan& plan,
    const std::vector<ProbeVolume>& volumes,
    const StructurePlan::Receiver& receiver
) {
    // Stop at the first grid that covers it.
    for (unsigned index = 0; index < plan.grids.size(); ++index) {
        const auto& grid = plan.grids[index];

        // Only grids of its group and side.
        if (grid.group != receiver.group || grid.interior != receiver.interior) {
            continue;
        }

        // A grid that covers it ends the search.
        if (grid_covers(plan, grid, volumes[index], receiver)) {
            return true;
        }
    }

    return false;
}

// Writes each group's and side's coverage of `totals` to `grids`.
void write_coverage(
    std::ostream& grids, const std::map<std::pair<unsigned, bool>, Coverage>& totals
) {
    bool comma = false;

    // Write each group's totals.
    for (const auto& [key, counts] : totals) {
        grids << (comma ? "," : "") << "{\"group\":" << key.first << ",\"side\":\""
              << (key.second ? "interior" : "exterior") << "\",\"covered\":" << counts.covered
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
    const std::filesystem::path& output, const StructurePlan& plan, std::ostream& log
) {
    // Only a plan with a preview is reported.
    if (plan.preview.empty()) {
        return;
    }

    auto text = plan.preview;

    text.pop_back();
    std::ostringstream grids;

    grids << ",\"baked_grids\":[";
    const auto volumes = decode_grids(plan, grids, log);

    grids << "],\"coverage\":[";
    std::map<std::pair<unsigned, bool>, Coverage> totals;

    // Check each receiver.
    for (const auto& receiver : plan.receivers) {
        const bool covered = receiver_covered(plan, volumes, receiver);
        auto& counts = totals[{receiver.group, receiver.interior}];

        ++counts.sampled;
        counts.covered += covered;

        // Keep up to 256 misses.
        if (!covered && counts.misses.size() < 256) {
            counts.misses.push_back(receiver.position);
        }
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
