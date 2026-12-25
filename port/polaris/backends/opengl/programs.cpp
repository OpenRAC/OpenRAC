// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Programs and their constants in OpenGL, as the renderers know them (opengl_backend.h). The values
// are only kept here; executables.cpp hands them to the context before a draw.

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/core/shader_modes.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// Returns the bytes of one value of `type`. All its numbers have 32 bits.
std::size_t bytes_of_type(GLenum type) {
    // The others are one number, as samplers are.
    switch (type) {
        case GL_FLOAT_VEC2:
        case GL_INT_VEC2:
            return 8;
        case GL_FLOAT_VEC3:
        case GL_INT_VEC3:
            return 12;
        case GL_FLOAT_VEC4:
        case GL_INT_VEC4:
            return 16;
        case GL_FLOAT_MAT3:
            return 36;
        case GL_FLOAT_MAT4:
            return 64;
        default:
            return 4;
    }
}

// Returns whether `type` reads a buffer as texels.
bool reads_texels(GLenum type) {
    return type == GL_SAMPLER_BUFFER || type == GL_UNSIGNED_INT_SAMPLER_BUFFER;
}

// Returns whether `type` is a sampler.
bool is_sampler(GLenum type) {
    return type == GL_SAMPLER_2D || reads_texels(type);
}

// Returns how many planes `vertex`, a vertex shader's source, cuts at.
unsigned clip_distances_in(std::string_view vertex) {
    constexpr std::string_view kDistance = "gl_ClipDistance[";
    unsigned count = 0;

    // The highest number written counts.
    for (std::size_t at = vertex.find(kDistance); at != std::string_view::npos;
         at = vertex.find(kDistance, at + 1)) {
        const char digit = vertex[at + kDistance.size()];

        count = std::max(count, digit >= '0' && digit <= '7' ? unsigned(digit - '0') + 1 : 0u);
    }

    return count;
}

// Returns the element that `name` ends in, "[3]" for 3, and cuts it off; 0 without one.
std::size_t take_element(std::string_view& name) {
    const std::size_t bracket = name.ends_with(']') ? name.rfind('[') : std::string_view::npos;
    std::size_t element = 0;

    // Most uniforms are no arrays.
    if (bracket != std::string_view::npos) {
        std::from_chars(name.data() + bracket + 1, name.data() + name.size() - 1, element);
        name = name.substr(0, bracket);
    }

    return element;
}

}  // namespace

unsigned OpenGlBackend::make_program(const ProgramSource& source, std::string& log) {
    // Classic rendering has none.
    if (!source.compute.empty()) {
        log = "OpenGL draws without compute programs";
        return 0;
    }

    const std::string vertex = stage_text(source.vertex, m_dialect);
    const std::string fragment = stage_text(source.fragment, m_dialect);
    const std::string text = vertex + fragment;
    const std::size_t key = std::hash<std::string>{}(text);

    // Each level frees the programs of the last one and builds the same again.
    if (const auto parked = m_parked.find(key); parked != m_parked.end()) {
        const unsigned program = parked->second;

        m_parked.erase(parked);
        reset_values(program);

        return program;
    }

    Executable general;

    general.vertex = vertex;
    general.fragment = fragment;
    start_link(general);

    // Why is in `log`.
    if (!finish_link(general, log)) {
        return 0;
    }

    const unsigned program = general.name;
    ProgramInfo& info = m_programs[program];

    info.general = std::move(general);
    info.key = key;
    info.clip_distances = clip_distances_in(source.vertex);
    read_uniforms(program, info);
    find_places(info, info.general);
    read_modes(info, vertex, fragment);
    reset_values(program);

    return program;
}

void OpenGlBackend::read_uniforms(unsigned program, ProgramInfo& info) const {
    GLint uniforms = 0;
    GLint longest = 0;

    m_gl.GetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
    m_gl.GetProgramiv(program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &longest);
    std::string name(static_cast<std::size_t>(longest) + 1, '\0');
    std::size_t offset = 0;
    std::size_t place = 0;

    // Every uniform that the shaders read.
    for (GLint i = 0; i < uniforms; ++i) {
        GLsizei length = 0;
        GLint count = 0;
        Uniform uniform;

        m_gl.GetActiveUniform(
            program,
            static_cast<GLuint>(i),
            static_cast<GLsizei>(name.size()),
            &length,
            &count,
            &uniform.type,
            name.data()
        );
        std::string_view text(name.data(), static_cast<std::size_t>(length));

        take_element(text);
        uniform.name = text;
        uniform.count = static_cast<std::size_t>(count);
        uniform.size = bytes_of_type(uniform.type);
        uniform.offset = offset;
        uniform.place = place;

        offset += uniform.size * uniform.count;
        place += uniform.count;
        info.uniforms.push_back(std::move(uniform));
    }

    // A new program's uniforms are all 0.
    info.values.resize(offset);
}

void OpenGlBackend::read_modes(
    ProgramInfo& info, const std::string& vertex, const std::string& fragment
) {
    std::vector<std::string> names;

    shader_modes::append_names(vertex, names);
    shader_modes::append_names(fragment, names);

    // The shaders may name some that they do not read.
    for (Uniform& uniform : info.uniforms) {
        uniform.is_mode = uniform.type == GL_INT && uniform.count == 1
                          && std::ranges::find(names, uniform.name) != names.end();
        info.modes_changed |= uniform.is_mode;
    }

    // Only a program with modes is built again.
    if (info.modes_changed) {
        info.vertex = vertex;
        info.fragment = fragment;
    }
}

void OpenGlBackend::reset_values(unsigned program) {
    ProgramInfo& info = m_programs.at(program);
    std::vector<std::byte> first(info.values.size());

    // A program may not read a texture and texels from one place, not even before it is given its
    // places, so the texel samplers start at the first texel place.
    for (const Uniform& uniform : info.uniforms) {
        constexpr int kFirst = kTextureSlots;

        // The others start at 0.
        for (std::size_t at = 0; reads_texels(uniform.type) && at < uniform.count; ++at) {
            std::memcpy(&first[uniform.offset + at * uniform.size], &kFirst, sizeof(kFirst));
        }
    }

    write_values(program, 0, first);
}

void OpenGlBackend::free_program(unsigned program) {
    // The draws that follow need another one.
    if (m_input.program == program) {
        m_input.program = 0;
    }

    // make_program() takes it from here.
    m_parked.emplace(m_programs.at(program).key, program);
}

std::optional<std::size_t> OpenGlBackend::constant_place(
    unsigned program, std::string_view name, std::size_t size
) const {
    const ProgramInfo& info = m_programs.at(program);
    const auto found = std::ranges::find(info.uniforms, name, &Uniform::name);

    // A sampler is no constant.
    if (found == info.uniforms.end() || is_sampler(found->type)
        || found->size * found->count != size) {
        return std::nullopt;
    }

    return found->offset;
}

int OpenGlBackend::place_of(unsigned program, const char* name) const {
    const auto found = m_programs.find(program);

    // Nothing was built.
    if (found == m_programs.end()) {
        return -1;
    }

    std::string_view text = name;
    const std::size_t element = take_element(text);
    const std::vector<Uniform>& uniforms = found->second.uniforms;
    const auto uniform = std::ranges::find(uniforms, text, &Uniform::name);

    // The shader does not have it, or only a shorter array.
    if (uniform == uniforms.end() || element >= uniform->count) {
        return -1;
    }

    return static_cast<int>(uniform->place + element);
}

void OpenGlBackend::set_constant(unsigned program, int place, std::span<const std::byte> values) {
    // The shader does not have it, or nothing was built.
    if (place < 0) {
        return;
    }

    const ProgramInfo& info = m_programs.at(program);
    const auto wanted = static_cast<std::size_t>(place);
    // The last uniform that starts at the place or before it.
    const auto uniform = std::ranges::upper_bound(info.uniforms, wanted, {}, &Uniform::place) - 1;
    const std::size_t element = wanted - uniform->place;

    // The texel places come after the texture places.
    if (reads_texels(uniform->type)) {
        int slot = 0;

        std::memcpy(&slot, values.data(), sizeof(slot));
        slot = kTextureSlots + std::min<int>(slot, kTexelSlots - 1);
        write_values(
            program, uniform->offset + element * uniform->size, std::as_bytes(std::span(&slot, 1))
        );
        return;
    }

    // An array longer than the shader's is cut.
    const std::size_t room = (uniform->count - element) * uniform->size;

    write_values(
        program,
        uniform->offset + element * uniform->size,
        values.first(std::min(values.size(), room))
    );
}

void OpenGlBackend::write_values(
    unsigned program, std::size_t offset, std::span<const std::byte> bytes
) {
    ProgramInfo& info = m_programs.at(program);
    const std::size_t end = offset + bytes.size();

    ++info.changes;

    // The first uniform that ends after `offset`.
    auto uniform = std::ranges::partition_point(info.uniforms, [offset](const Uniform& held) {
        return held.offset + held.size * held.count <= offset;
    });

    // Each uniform that the bytes reach.
    for (; uniform != info.uniforms.end() && uniform->offset < end; ++uniform) {
        const std::size_t start = std::max(uniform->offset, offset);
        const std::size_t stop = std::min(uniform->offset + uniform->size * uniform->count, end);

        const std::byte* const wanted = &bytes[start - offset];
        std::byte* const held = &info.values[start];

        // Most keep their value from draw to draw.
        if (std::memcmp(held, wanted, stop - start) != 0) {
            std::memcpy(held, wanted, stop - start);
            uniform->changed = info.changes;
            info.modes_changed |= uniform->is_mode;
        }
    }
}

}  // namespace openrac::renderer::gpu::opengl
