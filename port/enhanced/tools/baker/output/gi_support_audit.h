// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Audits the GI support of a finished bake at chosen surface points.

#pragma once
#include <filesystem>
#include <string>

namespace openrac::lighting {
// Decode registered GPU assets and sample explicit surface receivers without modifying the bake.
// Throws on malformed requests, inconsistent registration or invalid payloads; no partial report.
std::string audit_gi_support(
    const std::filesystem::path& directory, const std::filesystem::path& receivers
);
}  // namespace openrac::lighting
