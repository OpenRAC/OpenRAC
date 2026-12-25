// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GLSL program's code (shader.h): the stages handed to the graphics backend, the samplers'
// slots and the places of the constants.

#include "polaris/core/shader.h"

#include <cstring>
#include <format>
#include <span>
#include <utility>
#include <vector>

#include "common/log.h"
#include "polaris/assets/textures/texture_filter.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/shader_recipe.h"
#include "polaris/core/shader_sources.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/stats.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

namespace {

// How many samplers tex_T<n> a program can have, from tex_T0 on.
constexpr int kSamplerSlots = 8;

// Returns the source handed to the backend for a stage, with the enhanced rendering's switch.
std::string stage_source(std::string_view source) {
    // Give shader stages the same single opt-in as the C++ resource gates.
    if (renderer::enhanced_rendering_available()) {
        return shader_enhanced_source(source, true);
    }

    return std::string(source);
}

// Builds `source` and returns it, or 0 with the reason in `error`.
unsigned make_program(const gpu::ProgramSource& source, std::string& error) {
    std::string log;
    const unsigned program = gpu::backend().make_program(source, log);

    // The driver's log often ends in a newline.
    while (!log.empty() && (log.back() == '\0' || log.back() == '\n')) {
        log.pop_back();
    }

    // It did not build.
    if (program == 0) {
        error = std::format("{}: {}", source.name, log);
        gpu::stats::add_failure(error);
    } else if (!log.empty()) {
        // A program that stands in for a missing variant is built, and says so.
        log::error("{}: {}", source.name, log);
    }

    return program;
}

// Gives the samplers of `program` their texture slots, once for all.
void place_samplers(unsigned program) {
    const auto place = [program](const char* sampler, int slot) {
        gpu::Backend& backend = gpu::backend();

        backend.set_constant(
            program, backend.place_of(program, sampler), std::as_bytes(std::span(&slot, 1))
        );
    };

    // Each sampler tex_T<n> reads slot n.
    for (int slot = 0; slot < kSamplerSlots; ++slot) {
        place(std::format("tex_T{}", slot).c_str(), slot);
    }

    place("upscaled_texture_colours", kUpscaledTextureColoursUnit);
}

}  // namespace

unsigned make_program_ahead(const ShaderRecipe& recipe) {
    const auto source = [&recipe](std::string_view text) {
        return recipe.raw ? std::string(text) : stage_source(text);
    };

    // The same text a renderer gives (Shader::build), as it names the packaged program.
    const std::string vertex = source(recipe.vertex);
    const std::string fragment =
        source(shader_fragment_source(recipe.fragment, enhanced_rendering_available()));
    const std::string compute = source(recipe.compute);
    std::string log;

    return gpu::backend().make_program(
        {.name = recipe.name,
         .vertex = vertex,
         .fragment = fragment,
         .compute = compute,
         .ahead = true},
        log
    );
}

// The program belongs to a context that may be gone by now; release() frees it while the context
// is current.
Shader::~Shader() = default;

Shader::Shader(Shader&& other) noexcept
    : m_program(std::exchange(other.m_program, 0)),
      m_locations(std::move(other.m_locations)),
      m_lists(std::move(other.m_lists)) {
    other.m_lists.clear();
}

Shader& Shader::operator=(Shader&& other) noexcept {
    // Moving into itself leaves the shader as it is.
    if (this != &other) {
        m_program = std::exchange(other.m_program, 0);
        m_locations = std::move(other.m_locations);
        m_lists = std::move(other.m_lists);
        other.m_locations.clear();
        other.m_lists.clear();
    }

    return *this;
}

bool Shader::build(
    std::string_view name,
    std::string_view vertex,
    std::string_view fragment,
    std::string& error,
    gpu::ProgramUse use
) {
    // Both stages take the enhanced switch.
    const std::string vertex_text = stage_source(vertex);

    const std::string fragment_text =
        stage_source(shader_fragment_source(fragment, renderer::enhanced_rendering_available()));
    const unsigned program = make_program(
        {.name = name, .vertex = vertex_text, .fragment = fragment_text, .use = use}, error
    );

    // Why is already in `error`.
    if (program == 0) {
        return false;
    }

    release();
    m_program = program;
    gpu::stats::add_program(m_program, name, vertex, fragment);
    place_samplers(m_program);

    return true;
}

bool Shader::build_compute(std::string_view name, std::string_view source, std::string& error) {
    const std::string text = stage_source(source);
    const unsigned program = make_program({.name = name, .compute = text}, error);

    // Why is already in `error`.
    if (program == 0) {
        return false;
    }

    release();
    m_program = program;
    gpu::stats::add_program(m_program, name, {}, {});

    return true;
}

void Shader::write(int at, std::span<const std::byte> values) const {
    gpu::backend().set_constant(m_program, at, values);
}

void Shader::use() const {
    gpu::stats::count_bind(m_program);
    gpu::backend().use_program(m_program);
}

int Shader::uniform(const char* name) const {
    const auto found = m_locations.find(name);

    // A cached location counts only if the name at that address is still the same. One pass over
    // the two texts: the name's length is not counted first.
    if (found != m_locations.end() && std::strcmp(found->second.name.c_str(), name) == 0) {
        return found->second.location;
    }

    const int location = gpu::backend().place_of(m_program, name);

    m_locations[name] = Location{name, location};

    return location;
}

std::span<const int> Shader::uniforms(std::span<const char* const> names) const {
    // A list asked for before has its locations.
    for (const LocationList& list : m_lists) {
        if (list.names == names.data()) {
            return list.locations;
        }
    }

    LocationList& list = m_lists.emplace_back(names.data());

    list.locations.reserve(names.size());

    // Each name is looked up as uniform() does.
    for (const char* name : names) {
        list.locations.push_back(uniform(name));
    }

    return list.locations;
}

void Shader::release() {
    // Only a built program has anything to delete.
    if (m_program != 0) {
        gpu::stats::remove_program(m_program);
        gpu::backend().free_program(m_program);
        m_program = 0;
    }

    m_locations.clear();
    m_lists.clear();
}

}  // namespace openrac::renderer
