// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Report baked probe support at points sampled during hint fitting.

#include "polaris/enhanced/tools/baker/output/gi_hint_report.h"

#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "polaris/enhanced/tools/baker/output/probe_packaging.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/planning/coverage_hints.h"

namespace openrac::lighting {
namespace {
void write_point(std::ostream& out, Float3 point) {
    out << '[' << point[0] << ',' << point[1] << ',' << point[2] << ']';
}

// Count all misses and retain a bounded set of markers for the offline preview.
void write_baked_coverage(
    std::ostream& report, const GiHintFit& fit, std::ostream& log, const FreeProbeField& free_field
) {
    const auto asset = kStandaloneProbeBricks;
    const auto count = free_field.lookup.words.empty() ? 0u : free_field.lookup.probe_count();

    report << ",\"asset\":\"" << asset << "\",\"probes\":" << count
           << ",\"samples\":" << fit.samples.size()
           << ",\"inferred_wall_samples\":" << fit.inferred_wall_samples << ",\"uncovered\":[";
    unsigned missed = 0;

    // Check each sample.
    for (const auto& sample : fit.samples) {
        float local_weight = 1;

        const auto lit = count ? sample_free_probe_bricks(
                                     free_field.lookup,
                                     free_field.sparse,
                                     free_field.captures,
                                     sample.position,
                                     sample.normal,
                                     .02f,
                                     {},
                                     local_weight
                                 )
                               : std::nullopt;

        const bool missing =
            !lit || local_weight <= 0 || lit->coverage <= 0 || lit->visibility <= 0;

        // Lit samples are fine.
        if (!missing) {
            continue;
        }

        ++missed;

        // Keep up to 256 misses.
        if (missed <= 256) {
            // Separate the records.
            if (missed > 1) {
                report << ',';
            }

            write_point(report, sample.position);
        }
    }

    report << "],\"missed\":" << missed;
    log << fit.samples.size() - missed << '/' << fit.samples.size() << " samples covered by "
        << asset << '\n';
}
}  // namespace

void report_gi_hints(
    const std::filesystem::path& output,
    std::span<const GiHintFit> fits,
    std::ostream& log,
    const FreeProbeField& free_field
) {
    const auto path = output / kGiHintReportName;

    // No hints, no report.
    if (fits.empty()) {
        std::filesystem::remove(path);
        return;
    }

    std::ostringstream report;

    report << std::setprecision(std::numeric_limits<float>::max_digits10) << "{\"hints\":[";

    // Write each hint.
    for (std::size_t i = 0; i < fits.size(); ++i) {
        const auto& fit = fits[i];

        report << (i ? "," : "") << "{\"index\":" << i
               << ",\"request\":" << bake_json::json_text(fit.request);
        log << "GI coverage hint " << i + 1 << ": ";

        // A hint without a grid reports its issue.
        if (!fit.grid) {
            // The messages are fixed literals and contain no JSON delimiter characters.
            report << ",\"issue\":\"" << fit.issue << "\"";

            // And where it happened.
            if (fit.issue_position) {
                report << ",\"position\":";
                write_point(report, *fit.issue_position);
            }

            log << fit.issue << '\n';
        } else {
            write_baked_coverage(report, fit, log, free_field);
        }

        report << '}';
    }

    report << "]}\n";

    // A failed write is an error.
    if (const auto result = write_stage_file(path, report.str()); !result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace openrac::lighting
