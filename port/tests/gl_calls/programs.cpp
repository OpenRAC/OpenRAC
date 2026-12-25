// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tests' OpenGL calls (gl_calls.h): shaders, programs, uniforms and compute.

#include "polaris/backends/vulkan/pipelines/programs.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_calls.h"

namespace openrac::gl {

using namespace vk::detail;

namespace {

// Writes `count` floats at `location` of the program in use.
void set_floats(GLint location, const GLfloat* values, std::size_t count) {
    Program* p = g->programs.find(g->state.program);

    // With no program in use the write is ignored, as GL does.
    if (p != nullptr && values != nullptr) {
        set_uniform(*p, location, std::as_bytes(std::span(values, count)));
    }
}

}  // namespace

void glDeleteProgram(GLuint program) {
    ++draw_state_changes.state;

    vk::detail::delete_program(program);
}

void glDispatchCompute(GLuint x, GLuint y, GLuint z) {
    ++draw_state_changes.state;

    vk::detail::dispatch_compute(x, y, z);
}

// Reports link status and diagnostic length through the GL table.
void glGetProgramiv(GLuint name, GLenum what, GLint* out) {
    ++draw_state_changes.state;

    const Program* p = g->programs.find(name);

    *out = 0;

    // A name that is not a program reports 0.
    if (p == nullptr) {
        return;
    }

    // Answer the GL query asked for.
    if (what == GL_LINK_STATUS) {
        *out = p->linked ? GL_TRUE : GL_FALSE;
    } else if (what == GL_INFO_LOG_LENGTH) {
        *out = p->log.empty() ? 0 : static_cast<GLint>(p->log.size() + 1);
    }
}

// Finds a named reflected block or returns the GL invalid index.
GLuint glGetUniformBlockIndex(GLuint program, const GLchar* name) {
    ++draw_state_changes.state;

    Program* p = g->programs.find(program);

    // Only a linked program has blocks.
    if (p == nullptr || !p->linked || name == nullptr) {
        return GL_INVALID_INDEX;
    }

    // A block's index is its place in the reflected list.
    for (std::size_t i = 0; i < p->compiled.blocks.size(); ++i) {
        // Names are matched exactly.
        if (p->compiled.blocks[i].name == name) {
            return static_cast<GLuint>(i);
        }
    }

    return GL_INVALID_INDEX;
}

void glMemoryBarrier(GLbitfield /*barriers*/) {
    ++draw_state_changes.state;

    vk::detail::memory_barrier();
}

// Writes one float into the reflected default block.
void glUniform1f(GLint location, GLfloat v) {
    set_floats(location, &v, 1);
}

// Writes an integer uniform or selects a sampler's texture unit.
void glUniform1i(GLint location, GLint v) {
    // With no program in use the write is ignored, as GL does.
    if (Program* p = g->programs.find(g->state.program)) {
        set_uniform(*p, location, std::as_bytes(std::span(&v, 1)));
    }
}

// Writes an unsigned integer into the reflected default block.
void glUniform1ui(GLint location, GLuint v) {
    glUniform1i(location, static_cast<GLint>(v));
}

// Writes two floats into the reflected default block.
void glUniform2f(GLint location, GLfloat a, GLfloat b) {
    set_floats(location, std::array{a, b}.data(), 2);
}

// Writes three floats into the reflected default block.
void glUniform3f(GLint location, GLfloat a, GLfloat b, GLfloat c) {
    set_floats(location, std::array{a, b, c}.data(), 3);
}

// Writes four floats into the reflected default block.
void glUniform4f(GLint location, GLfloat a, GLfloat b, GLfloat c, GLfloat d) {
    set_floats(location, std::array{a, b, c, d}.data(), 4);
}

// Writes vector array elements using the reflected stride.
void glUniform4fv(GLint location, GLsizei count, const GLfloat* v) {
    set_floats(location, v, static_cast<std::size_t>(std::max(count, 0)) * 4);
}

// Assigns the GL buffer binding consumed by a reflected block.
void glUniformBlockBinding(GLuint program, GLuint block, GLuint binding) {
    ++draw_state_changes.state;

    Program* p = g->programs.find(program);

    // A block index the program does not have is ignored.
    if (p != nullptr && block < p->block_bindings.size()) {
        p->block_bindings[block] = binding;
    }
}

// Writes matrix array elements; none is given transposed.
void glUniformMatrix4fv(GLint location, GLsizei count, GLboolean /*transpose*/, const GLfloat* v) {
    set_floats(location, v, static_cast<std::size_t>(std::max(count, 0)) * 16);
}

void glUseProgram(GLuint program) {
    vk::detail::use_program(program);
}

}  // namespace openrac::gl
