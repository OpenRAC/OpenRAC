// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The backend's State lent to polaris/gpu. Renderers that still set their state piece by piece
// share it, so what was there comes back afterwards.

#pragma once

#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::gpu::vulkan {

// Puts back the State it found, when its work is done or fails.
class KeptState {
public:
    KeptState() : m_state(vk::detail::g->state) {}

    ~KeptState() {
        vk::detail::g->state = m_state;
        ++vk::detail::draw_state_changes.state;
    }

    KeptState(const KeptState&) = delete;
    KeptState& operator=(const KeptState&) = delete;
    KeptState(KeptState&&) = delete;
    KeptState& operator=(KeptState&&) = delete;

private:
    vk::detail::State m_state;
};

// Returns the backend's name of `sampler`, made the first time it is asked for.
[[nodiscard]] unsigned name_of(const Sampler& sampler);

}  // namespace openrac::renderer::gpu::vulkan
