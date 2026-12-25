// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe volumes packed as the GPU reads them, for tests that compare GPU sampling with the CPU.

#pragma once
#include "polaris/enhanced/lighting/probes.h"

namespace openrac::test {
// Exercise the exact baked representation, including GPU format quantization.
inline lighting::ProbeVolume gpu_probes(const lighting::ProbeVolume& source) {
    return lighting::decode_gpu_probes(lighting::encode_probes(source));
}

// Returns each region of `source` as `gpu_probes` gives it.
inline std::vector<lighting::ProbeVolume> gpu_regions(
    const std::vector<lighting::ProbeVolume>& source
) {
    std::vector<lighting::ProbeVolume> out;

    // Convert each volume.
    for (const auto& volume : source) {
        out.push_back(gpu_probes(volume));
    }

    return out;
}
}  // namespace openrac::test
