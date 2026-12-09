// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the report of a structure bake (structure_placement_report.h).

#include "enhanced/tools/baker/output/structure_placement_report.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "enhanced/lighting/interior_inference_internal.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
using interiors::detail::dot;
using interiors::detail::length;
using interiors::detail::sub;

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

    grids << "],\"coverage\":[";

    struct Coverage {
        unsigned sampled = 0, covered = 0;
        std::vector<Float3> misses;
    };

    std::map<std::pair<unsigned, bool>, Coverage> totals;

    // Check each receiver.
    for (const auto& receiver : plan.receivers) {
        bool covered = false;

        // Stop at the first grid that covers it.
        for (unsigned index = 0; index < plan.grids.size() && !covered; ++index) {
            const auto& grid = plan.grids[index];

            // Only grids of its group and side.
            if (grid.group != receiver.group || grid.interior != receiver.interior) {
                continue;
            }

            const auto& volume = volumes[index];
            const auto lighting = sample_local_probes(volume, receiver.position, receiver.normal);

            // The grid must light the receiver.
            if (!lighting || lighting->coverage <= 0 || lighting->visibility <= 0) {
                continue;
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
                    && dot(delta, receiver.normal) >= 0 && plan.visible(receiver.position, p)) {
                    covered = true;
                    break;
                }
            }
        }

        auto& counts = totals[{receiver.group, receiver.interior}];

        ++counts.sampled;
        counts.covered += covered;

        // Keep up to 256 misses.
        if (!covered && counts.misses.size() < 256) {
            counts.misses.push_back(receiver.position);
        }
    }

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

    grids << "]}";
    text += grids.str();

    // A failed write is an error.
    if (const auto written = write_stage_file(output / kStructurePlacementReport, text); !written) {
        throw std::runtime_error(written.error().message);
    }
}
}  // namespace openrac::lighting
