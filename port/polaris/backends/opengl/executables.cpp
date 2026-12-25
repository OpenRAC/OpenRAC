// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The linked programs of the context (program_info.h): building them, picking the one that a draw
// needs, and handing it its constants.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "common/log.h"
#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/core/shader_modes.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// Returns the text of `calls`' log of a program or a shader, read with `get`.
template <typename Get>
std::string log_of(Get get, unsigned name) {
    std::array<GLchar, 4096> text{};

    get(name, static_cast<GLsizei>(text.size()), nullptr, text.data());

    return text.data();
}

// Returns `source` with the modes among `uniforms` written into it as they are in `modes`.
std::string with_modes(
    std::string source, const std::vector<Uniform>& uniforms, const std::vector<int>& modes
) {
    std::size_t next = 0;

    // The modes are in the uniforms' order.
    for (const Uniform& uniform : uniforms) {
        // The others stay constants.
        if (!uniform.is_mode) {
            continue;
        }

        const int value = modes[next++];

        const auto [start, end] = shader_modes::declaration(source, uniform.name);

        // The other stage may be the one that has it.
        if (start != std::string::npos) {
            source.replace(
                start, end - start, std::format("const int {} = {};", uniform.name, value)
            );
        }
    }

    return source;
}

}  // namespace

void OpenGlBackend::start_link(Executable& made) const {
    constexpr std::array<GLenum, 2> kTypes{GL_VERTEX_SHADER, GL_FRAGMENT_SHADER};
    const std::array<const std::string*, 2> texts{&made.vertex, &made.fragment};

    made.name = m_gl.CreateProgram();
    made.state = Executable::State::Linking;
    m_gl.ProgramParameteri(made.name, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);

    // An earlier run may have built it.
    if (m_cache.load(m_gl, made.name, made.vertex + made.fragment)) {
        return;
    }

    // A driver may compile both at once, so neither is asked for yet.
    for (std::size_t i = 0; i < kTypes.size(); ++i) {
        const GLchar* const start = texts[i]->data();
        const auto length = static_cast<GLint>(texts[i]->size());

        made.stages[i] = m_gl.CreateShader(kTypes[i]);
        m_gl.ShaderSource(made.stages[i], 1, &start, &length);
        m_gl.CompileShader(made.stages[i]);
        m_gl.AttachShader(made.name, made.stages[i]);
    }

    m_gl.LinkProgram(made.name);
}

bool OpenGlBackend::finish_link(Executable& made, std::string& log) const {
    const bool built_now = made.stages[0] != 0;
    GLint linked = GL_FALSE;

    m_gl.GetProgramiv(made.name, GL_LINK_STATUS, &linked);

    // The driver says why.
    if (linked == GL_FALSE) {
        log = log_of(m_gl.GetProgramInfoLog, made.name);
    }

    // The program keeps what it needs of them.
    for (const unsigned stage : made.stages) {
        GLint compiled = GL_TRUE;

        // One from a file has none.
        if (stage == 0) {
            continue;
        }

        m_gl.GetShaderiv(stage, GL_COMPILE_STATUS, &compiled);

        // Its log says more than the program's.
        if (compiled == GL_FALSE) {
            log = std::format(
                "{} shader: {}",
                stage == made.stages[0] ? "vertex" : "fragment",
                log_of(m_gl.GetShaderInfoLog, stage)
            );
        }

        m_gl.DetachShader(made.name, stage);
        m_gl.DeleteShader(stage);
    }

    // The next run takes it from its file.
    if (linked != GL_FALSE && built_now) {
        m_cache.save(m_gl, made.name, made.vertex + made.fragment);
    }

    // Nothing of a failed one is kept.
    if (linked == GL_FALSE) {
        m_gl.DeleteProgram(made.name);
        made.name = 0;
    }

    made.stages = {};
    made.vertex.clear();
    made.fragment.clear();
    made.state = linked != GL_FALSE ? Executable::State::Ready : Executable::State::Failed;

    return linked != GL_FALSE;
}

void OpenGlBackend::find_places(const ProgramInfo& info, Executable& made) const {
    // An array is handed over whole, so its start is enough.
    for (const Uniform& uniform : info.uniforms) {
        made.at.push_back(m_gl.GetUniformLocation(made.name, uniform.name.c_str()));
    }

    // A new program's uniforms are all 0.
    made.values.resize(info.values.size());
}

Executable& OpenGlBackend::drawn_by(ProgramInfo& info, bool wait) const {
    // Most programs have no modes, and most draws the last one's.
    if (!info.modes_changed) {
        return info.drawn != nullptr ? *info.drawn : info.general;
    }

    info.modes.clear();

    // Their values now.
    for (const Uniform& uniform : info.uniforms) {
        // The others change nothing here.
        if (uniform.is_mode) {
            std::memcpy(&info.modes.emplace_back(), &info.values[uniform.offset], sizeof(int));
        }
    }

    Executable& exact = info.exact[info.modes];

    // The first draw with these values.
    if (exact.state == Executable::State::New) {
        exact.vertex = with_modes(info.vertex, info.uniforms, info.modes);
        exact.fragment = with_modes(info.fragment, info.uniforms, info.modes);
        start_link(exact);
    }

    // It is asked for once.
    if (exact.state == Executable::State::Linking) {
        GLint done = GL_TRUE;

        // Without a driver that says so, the draw waits for it.
        if (m_dialect.links_aside && !wait) {
            m_gl.GetProgramiv(exact.name, GL_COMPLETION_STATUS_KHR, &done);
        }

        // The next draw asks again.
        if (done == GL_FALSE) {
            return info.general;
        }

        std::string log;

        // The general one draws the same.
        if (finish_link(exact, log)) {
            find_places(info, exact);
        } else {
            log::warn("a program with its modes written in does not build: {}", log);
        }
    }

    info.modes_changed = false;
    info.drawn = exact.state == Executable::State::Ready ? &exact : nullptr;

    return info.drawn != nullptr ? exact : info.general;
}

void OpenGlBackend::send_values(const ProgramInfo& info, Executable& made) const {
    // It has them all.
    if (made.seen == info.changes) {
        return;
    }

    // What changed since its last draw.
    for (std::size_t i = 0; i < info.uniforms.size(); ++i) {
        const Uniform& uniform = info.uniforms[i];
        const std::size_t bytes = uniform.size * uniform.count;

        const std::byte* const wanted = &info.values[uniform.offset];
        std::byte* const held = &made.values[uniform.offset];

        // It may have changed back, and a program with its modes written in does not read them all.
        if (uniform.changed <= made.seen || made.at[i] < 0
            || std::memcmp(held, wanted, bytes) == 0) {
            continue;
        }

        std::memcpy(held, wanted, bytes);
        send(made.name, made.at[i], uniform, held);
    }

    made.seen = info.changes;
}

void OpenGlBackend::send(
    unsigned program, GLint at, const Uniform& uniform, const std::byte* values
) const {
    const auto* const floats = reinterpret_cast<const GLfloat*>(values);
    const auto* const whole = reinterpret_cast<const GLint*>(values);
    const auto count = static_cast<GLsizei>(uniform.count);

    // Each kind has a call of its own.
    switch (uniform.type) {
        case GL_FLOAT:
            m_gl.ProgramUniform1fv(program, at, count, floats);
            break;
        case GL_FLOAT_VEC2:
            m_gl.ProgramUniform2fv(program, at, count, floats);
            break;
        case GL_FLOAT_VEC3:
            m_gl.ProgramUniform3fv(program, at, count, floats);
            break;
        case GL_FLOAT_VEC4:
            m_gl.ProgramUniform4fv(program, at, count, floats);
            break;
        case GL_FLOAT_MAT3:
            m_gl.ProgramUniformMatrix3fv(program, at, count, GL_FALSE, floats);
            break;
        case GL_FLOAT_MAT4:
            m_gl.ProgramUniformMatrix4fv(program, at, count, GL_FALSE, floats);
            break;
        case GL_INT_VEC2:
            m_gl.ProgramUniform2iv(program, at, count, whole);
            break;
        case GL_INT_VEC3:
            m_gl.ProgramUniform3iv(program, at, count, whole);
            break;
        case GL_INT_VEC4:
            m_gl.ProgramUniform4iv(program, at, count, whole);
            break;
        case GL_UNSIGNED_INT:
            m_gl.ProgramUniform1uiv(program, at, count, reinterpret_cast<const GLuint*>(values));
            break;
        default:
            m_gl.ProgramUniform1iv(program, at, count, whole);
            break;
    }
}

}  // namespace openrac::renderer::gpu::opengl
