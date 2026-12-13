// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Inspects one task of an emissive review and prints what the review camera sees.

#pragma once

#include <filesystem>
#include <iosfwd>
#include <string_view>

namespace openrac::lighting {
// Writes the emissive candidates seen from review task `task_id`'s camera to `out` as JSON. Throws
// when the task or level is bad.
void inspect_emissive_task(
    const std::filesystem::path& levels,
    const std::filesystem::path& review,
    std::string_view task_id,
    std::ostream& out
);
}  // namespace openrac::lighting
