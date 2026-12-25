// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files of tests/gl_calls share.

#pragma once

#include <type_traits>

#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_numbers.h"

namespace openrac::gl {

// What OpenGL remembers between two calls and the backend has no use for: the objects a call works
// on without naming them, and how the rows of the pixels given to it lie.
struct Bindings {
    GLuint active_unit = 0;
    GLuint array_buffer = 0;
    GLuint uniform_buffer = 0;
    GLuint texture_buffer = 0;
    GLuint storage_buffer = 0;
    GLuint renderbuffer = 0;
    int unpack_alignment = 4;
    int unpack_row_length = 0;  // In pixels; 0 is the picture's width.
    int pack_alignment = 4;
};

// Returns the bindings; every test program has one thread that draws.
inline Bindings& bindings() {
    static Bindings all;

    return all;
}

// Sets `field`, a state draws read, and counts the change when it is one (vk-draw-state-kept).
template <class T>
void set_draw_state(T& field, std::type_identity_t<T> value) {
    // Renderers set what is set already between most draws.
    if (field != value) {
        field = value;
        ++vk::detail::draw_state_changes.state;
    }
}

}  // namespace openrac::gl
