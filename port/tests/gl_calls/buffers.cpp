// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tests' OpenGL calls (gl_calls.h): buffers, vertex arrays and draws.

#include <cstddef>
#include <cstdint>

#include "polaris/backends/vulkan/pipelines/programs.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/gl_calls/numbers.h"
#include "tests/gl_calls/state.h"

namespace openrac::gl {

using namespace vk::detail;

namespace {

GLuint* buffer_binding(GLenum target) {
    // The binding point each target writes to; the element buffer is the vertex array's.
    switch (target) {
        case GL_ARRAY_BUFFER:
            return &bindings().array_buffer;
        case GL_ELEMENT_ARRAY_BUFFER:
            return &vertex_array().elements;
        case GL_UNIFORM_BUFFER:
            return &bindings().uniform_buffer;
        case GL_TEXTURE_BUFFER:
            return &bindings().texture_buffer;
        case GL_SHADER_STORAGE_BUFFER:
            return &bindings().storage_buffer;
        default:
            return nullptr;
    }
}

// True for GL's static usages (GL_STATIC_DRAW, _READ, _COPY): filled once, drawn many times.
bool is_static_usage(GLenum usage) {
    return usage == GL_STATIC_DRAW || usage == kGlStaticRead || usage == kGlStaticCopy;
}

}  // namespace

void glBindBuffer(GLenum target, GLuint name) {
    check_live(g->buffers, name, "buffer");

    // A buffer bound for storage is marked, so it is made writable by shaders.
    if (target == GL_SHADER_STORAGE_BUFFER) {
        ++draw_state_changes.state;

        // Only a name that is a buffer.
        if (auto* b = g->buffers.find(name)) {
            mark_storage(*b);
        }
    }

    // The element buffer is the vertex array's.
    if (target == GL_ELEMENT_ARRAY_BUFFER) {
        ++draw_state_changes.geometry;
    }

    // A target with no binding point is ignored.
    if (GLuint* b = buffer_binding(target)) {
        *b = name;
    }
}

void glBindBufferBase(GLenum target, GLuint index, GLuint buffer) {
    ++draw_state_changes.state;

    // A storage binding point also marks its buffer as one shaders may write.
    if (target == GL_SHADER_STORAGE_BUFFER && index < kUniformBindings) {
        bind_storage_at(index, buffer);
    }

    // A uniform binding point keeps its buffer's CPU mirror.
    if (target == GL_UNIFORM_BUFFER && index < kUniformBindings) {
        g->state.uniform_bindings[index] = buffer;

        // A uniform block's bytes are read on the CPU when it is shorter than the block.
        if (Buffer* b = g->buffers.find(buffer)) {
            buffer_bytes(*b);
            b->keep_mirror = true;
        }
    }

    // The generic binding point of the target, when it has one.
    if (GLuint* b = buffer_binding(target)) {
        *b = buffer;
    }
}

void glBindVertexArray(GLuint name) {
    check_live(g->vertex_arrays, name, "vertex array");
    draw_state_changes.geometry += name != g->state.vertex_array ? 1u : 0u;
    g->state.vertex_array = name;
}

void glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    ++draw_state_changes.state;

    const GLuint* binding = buffer_binding(target);
    Buffer* b = binding != nullptr ? g->buffers.find(*binding) : nullptr;

    // No buffer bound, or a negative size.
    if (b == nullptr || size < 0) {
        return;
    }

    fill_buffer(*b, data, static_cast<std::size_t>(size), is_static_usage(usage));
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    ++draw_state_changes.state;

    const GLuint* binding = buffer_binding(target);
    Buffer* b = binding != nullptr ? g->buffers.find(*binding) : nullptr;

    // An empty update needs no source bytes and preserves the buffer.
    if (size == 0) {
        return;
    }

    // Subtraction checks the range without overflowing offset + size on malformed input.
    if (b == nullptr || offset < 0 || size <= 0 || data == nullptr
        || static_cast<std::size_t>(offset) > b->size
        || static_cast<std::size_t>(size) > b->size - static_cast<std::size_t>(offset)) {
        refuse(Refusal::Size);
        return;
    }

    update_buffer(*b, static_cast<std::size_t>(offset), static_cast<std::size_t>(size), data);
}

void glDeleteBuffers(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named buffer.
    for (GLsizei i = 0; i < n; ++i) {
        drop_buffer(names[i]);
    }
}

void glDeleteVertexArrays(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named vertex array.
    for (GLsizei i = 0; i < n; ++i) {
        g->vertex_arrays.erase(names[i]);

        // A deleted vertex array that is bound leaves the default one bound.
        if (g->state.vertex_array == names[i]) {
            g->state.vertex_array = 0;
        }
    }
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    draw(topology_of(mode), count, 1, false, VK_INDEX_TYPE_UINT16, 0, first);
}

void glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    draw(topology_of(mode), count, instances, false, VK_INDEX_TYPE_UINT16, 0, first);
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    const VkIndexType wide = type == GL_UNSIGNED_INT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;

    draw(topology_of(mode), count, 1, true, wide, reinterpret_cast<std::uintptr_t>(indices), 0);
}

void glEnableVertexAttribArray(GLuint index) {
    ++draw_state_changes.state;

    // An index past the attribute count is ignored.
    if (index < kAttributes) {
        vertex_array().attributes[index].enabled = true;
        vertex_array().mesh = 0;
    }
}

void glGenBuffers(GLsizei n, GLuint* names) {
    // Each name is a new, empty buffer.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->buffers.add();
    }
}

void glGenVertexArrays(GLsizei n, GLuint* names) {
    // Each name is a new vertex array.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->vertex_arrays.add();
    }
}

void glVertexAttribDivisor(GLuint index, GLuint divisor) {
    ++draw_state_changes.state;

    // An index past the attribute count is ignored.
    if (index < kAttributes) {
        vertex_array().attributes[index].divisor = divisor;
        vertex_array().mesh = 0;
    }
}

// NOLINTNEXTLINE(readability-function-size): glVertexAttribPointer, GL's own parameter list
void glVertexAttribPointer(
    GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer
) {
    ++draw_state_changes.state;

    // An index past the attribute count is ignored.
    if (index >= kAttributes) {
        return;
    }

    Attribute& a = vertex_array().attributes[index];

    a.format = vertex_format(type, size, normalized != GL_FALSE, false);
    // 0 is for vertices that touch.
    a.stride = static_cast<unsigned>(stride != 0 ? stride : size * type_bytes(type));
    a.offset = reinterpret_cast<std::uintptr_t>(pointer);
    a.buffer = bindings().array_buffer;
    vertex_array().mesh = 0;
}

}  // namespace openrac::gl
