// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Coverage report published after the hinted grids have been verified.

#pragma once

#include <filesystem>
#include <ostream>
#include <span>

namespace openrac::lighting {
struct GiHintFit;
struct FreeProbeField;

// Name of the GI hint report file.
inline constexpr char kGiHintReportName[] = "gi-coverage-hints.json";

// Check sampled positions against the finished assets, including resumed grids.
void report_gi_hints(
    const std::filesystem::path& output,
    std::span<const GiHintFit> fits,
    std::ostream& log,
    const FreeProbeField& free_field
);
}  // namespace openrac::lighting
