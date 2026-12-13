// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Works out mesh emission for a level and moves it into the material catalog.

#pragma once
#include <filesystem>
#include <string>

namespace openrac::lighting {
// Measures the mesh emission of the level in `level_dir` and returns it as a material catalogue.
// Throws on failure.
[[nodiscard]] std::string calculate_mesh_emission(const std::filesystem::path& level_dir);
// Adds the measured mesh emission rules to the catalogue at `catalog_path`, writing it only when a
// rule was added. Throws on failure.
void migrate_mesh_emission(
    const std::filesystem::path& level_dir, const std::filesystem::path& catalog_path
);
}  // namespace openrac::lighting
