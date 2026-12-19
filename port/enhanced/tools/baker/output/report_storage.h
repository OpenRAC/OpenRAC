// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string>
#include <string_view>

#include "common/json.h"

namespace openrac::lighting {

// Compresses a diagnostic payload as a single gzip member.
std::string gzip_report(std::string_view text);

// Returns whether a plain or compressed report exists at the given logical path.
bool report_exists(const std::filesystem::path& path);

// Reads a bounded diagnostic report, accepting older plain JSON files.
std::string read_report(const std::filesystem::path& path);

// Parses a diagnostic report as a JSON object.
json::Value read_report_object(const std::filesystem::path& path);

// Publishes large reports as .json.gz and keeps small reports as readable JSON.
void write_report(const std::filesystem::path& path, std::string_view text);
void write_report(
    const std::filesystem::path& path, const std::function<void(std::ostream&)>& write
);

}  // namespace openrac::lighting
