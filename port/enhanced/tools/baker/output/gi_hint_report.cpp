// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Report baked probe support at points sampled during hint fitting.
#include "enhanced/tools/baker/output/gi_hint_report.h"

#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/planning/coverage_hints.h"

namespace openrac::lighting {
namespace {
void write_point(std::ostream& out, Float3 point) {
    out << '[' << point[0] << ',' << point[1] << ',' << point[2] << ']';
}

// Count all misses and retain a bounded set of markers for the offline preview.
void write_baked_coverage(std::ostream& report, const GiHintFit& fit, std::ostream& log) {
    const auto volume = decode_probes(bake_json::source_bytes(fit.asset));

    report << ",\"asset\":\"" << fit.asset.filename().string()
           << "\",\"probes\":" << volume.grid.probe_count() << ",\"samples\":" << fit.samples.size()
           << ",\"inferred_wall_samples\":" << fit.inferred_wall_samples << ",\"uncovered\":[";
    unsigned missed = 0;

    for (const auto& sample : fit.samples) {
        const auto lit = sample_local_probes(volume, sample.position, sample.normal);

        const bool missing = !lit || lit->coverage <= 0 || lit->visibility <= 0;

        if (!missing) {
            continue;
        }

        ++missed;

        if (missed <= 256) {
            if (missed > 1) {
                report << ',';
            }

            write_point(report, sample.position);
        }
    }

    report << "],\"missed\":" << missed;
    log << fit.samples.size() - missed << '/' << fit.samples.size() << " samples covered by "
        << fit.asset.filename().string() << '\n';
}
}  // namespace

void report_gi_hints(
    const std::filesystem::path& output, std::span<const GiHintFit> fits, std::ostream& log
) {
    const auto path = output / kGiHintReportName;

    if (fits.empty()) {
        std::filesystem::remove(path);
        return;
    }

    std::ostringstream report;

    report << std::setprecision(std::numeric_limits<float>::max_digits10) << "{\"hints\":[";

    for (std::size_t i = 0; i < fits.size(); ++i) {
        const auto& fit = fits[i];

        report << (i ? "," : "") << "{\"index\":" << i
               << ",\"request\":" << bake_json::json_text(fit.request);
        log << "GI coverage hint " << i + 1 << ": ";

        if (!fit.grid) {
            // The messages are fixed literals and contain no JSON delimiter characters.
            report << ",\"issue\":\"" << fit.issue << "\"";

            if (fit.issue_position) {
                report << ",\"position\":";
                write_point(report, *fit.issue_position);
            }

            log << fit.issue << '\n';
        } else {
            write_baked_coverage(report, fit, log);
        }

        report << '}';
    }

    report << "]}\n";

    if (const auto result = write_stage_file(path, report.str()); !result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace openrac::lighting
