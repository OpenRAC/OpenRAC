// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Every program of the Enhanced graphics made at once (programs_ahead.h).

#include "polaris/enhanced/renderer/programs_ahead.h"

#include <chrono>
#include <string_view>

#include "common/log.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/submit.h"

namespace openrac::enhanced {
namespace {

// The views of a shadow atlas, drawn at once where the device can.
constexpr unsigned kAtlasViews = 5;

// Whether the device can have the program of `recipe`.
bool possible(const renderer::ShaderRecipe& recipe) {
    constexpr std::string_view kViewportArray = "GL_ARB_shader_viewport_layer_array";

    // The backend's own, which it made as it opened.
    if (recipe.native) {
        return false;
    }

    return vk::indexed_viewports_supported(kAtlasViews)
           || recipe.vertex.find(kViewportArray) == std::string::npos;
}

}  // namespace

ProgramsAhead::ProgramsAhead() {
    renderer::renderer_shader_recipes(m_recipes, true);
    renderer::scene_shader_recipes(m_recipes, true);
    renderer::enhanced_shader_recipes(m_recipes);
    renderer::fsr_shader_recipes(m_recipes);
}

float ProgramsAhead::link(double seconds) {
    using Clock = std::chrono::steady_clock;

    const auto& recipes = m_recipes.entries;
    const auto until = Clock::now() + std::chrono::duration<double>(seconds);

    // At least one a call.
    while (m_next < recipes.size()) {
        const renderer::ShaderRecipe& recipe = recipes[m_next++];

        // Kept while the driver works on it.
        if (const unsigned program = possible(recipe) ? renderer::make_program_ahead(recipe) : 0;
            program != 0) {
            m_programs.push_back(program);
        }

        // The rest at the next call.
        if (Clock::now() >= until) {
            break;
        }
    }

    return static_cast<float>(m_next) / static_cast<float>(recipes.size());
}

void ProgramsAhead::release(bool whole) {
    // Its pipelines stay with the backend.
    for (const unsigned program : m_programs) {
        renderer::gpu::backend().free_program(program);
    }

    // A run that ended early leaves the rest to the next one.
    if (whole) {
        renderer::gpu::programs_made();
        log::info("{} programs of the whole game made ahead", m_programs.size());
    }

    m_programs.clear();
}

}  // namespace openrac::enhanced
