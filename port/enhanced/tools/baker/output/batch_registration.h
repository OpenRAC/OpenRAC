// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Runtime registries for a fully verified probe batch.

#pragma once

#include "common/result.h"

namespace openrac::lighting {
struct ProbeBatchOptions;
struct ProbeBatchResult;

// Publish fixed asset names after all probe grids and source identities have been verified.
[[nodiscard]] Result<void> register_batch_outputs(
    const ProbeBatchOptions& options, const ProbeBatchResult& batch
);
}  // namespace openrac::lighting
