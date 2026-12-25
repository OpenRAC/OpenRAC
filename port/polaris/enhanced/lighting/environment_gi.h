// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection captures sample the same free-probe field and sparse fallback as gameplay.

#pragma once
#include <stdexcept>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/environment_bake.h"
#include "polaris/enhanced/lighting/probe_bricks.h"
#include "polaris/enhanced/lighting/probe_regions.h"

namespace openrac::lighting::bake_detail {

class CaptureGi {
public:
    explicit CaptureGi(
        std::span<const ProbeVolume> volumes,
        const ProbeBricks* bricks = nullptr,
        const ProbeVolume* captures = nullptr
    )
        : m_sparse(volumes.empty() ? nullptr : &volumes.front()),
          m_bricks(bricks),
          m_captures(captures) {
        if (volumes.size() != 1 || (bricks == nullptr) != (captures == nullptr)) {
            throw std::runtime_error(
                "reflection GI requires one sparse fallback and optional free captures"
            );
        }
    }

    // Classify support for placement reports without sampling local lighting.
    [[nodiscard]] std::optional<float> support(
        Float3 p, Float3 n, Float3 view, const EnvironmentBakeSettings& options
    ) const {
        const auto view_offset = mul(view, options.view_bias);

        if (m_bricks) {
            return free_probe_support(
                *m_bricks, *m_sparse, *m_captures, p, n, options.normal_bias, view_offset
            );
        }

        return sample_probes(*m_sparse, p, n, options.normal_bias, view_offset) ? std::optional{0.f}
                                                                                : std::nullopt;
    }

    std::optional<ProbeSample> sample_result(
        Float3 p,
        Float3 n,
        Float3 view,
        const EnvironmentBakeSettings& options,
        ProbeRegionSupport* support = nullptr
    ) const {
        const auto view_offset = mul(view, options.view_bias);
        float local_weight = 0;

        auto result = m_bricks ? sample_free_probe_bricks(
                                     *m_bricks,
                                     *m_sparse,
                                     *m_captures,
                                     p,
                                     n,
                                     options.normal_bias,
                                     view_offset,
                                     local_weight
                                 )
                               : sample_probes(*m_sparse, p, n, options.normal_bias, view_offset);

        if (support) {
            *support =
                result ? ProbeRegionSupport{local_weight, 1 - local_weight} : ProbeRegionSupport{};
        }

        return result;
    }

    // Returns the GI irradiance at `p` facing `n`, seen from `view`.
    [[nodiscard]] Float3 sample(
        Float3 p, Float3 n, Float3 view, const EnvironmentBakeSettings& options
    ) const {
        const auto value = sample_result(p, n, view, options);

        return value ? value->irradiance : Float3{};
    }

private:
    const ProbeVolume* m_sparse;
    const ProbeBricks* m_bricks;
    const ProbeVolume* m_captures;
};

}  // namespace openrac::lighting::bake_detail
