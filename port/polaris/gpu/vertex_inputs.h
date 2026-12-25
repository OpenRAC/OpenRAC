// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the vertex shader reads for each vertex and for each instance.

#pragma once

#include <cstddef>
#include <span>

#include "polaris/gpu/buffer.h"

namespace openrac::renderer::gpu {

// The fields of one buffer.
struct VertexStream {
    unsigned buffer = 0;        // Its name (Buffer::id()).
    VertexLayout layout{};      // Where each field is and which input it goes to.
    std::size_t start = 0;      // Where the first element is in the buffer.
    bool per_instance = false;  // One element an instance instead of one a vertex.
};

// The buffers a mesh is drawn from. They keep their names when they are written again, so this is
// made once. The destructor frees nothing: release() does, while the graphics device is open.
class VertexInputs {
public:
    VertexInputs() = default;
    ~VertexInputs() = default;
    VertexInputs(const VertexInputs&) = delete;
    VertexInputs& operator=(const VertexInputs&) = delete;
    // Takes the other's inputs; the other is left empty.
    VertexInputs(VertexInputs&& other) noexcept;
    // Takes the other's inputs; the other is left empty. Frees nothing.
    VertexInputs& operator=(VertexInputs&& other) noexcept;

    // Makes it anew: `streams` for the vertex shader, and `indices`, a buffer's name or 0.
    // Where two streams have the same input, the later one feeds it. Without streams the shader
    // works every vertex out from its number.
    void make(std::span<const VertexStream> streams, unsigned indices = 0);

    // Frees it.
    void release();

    // The backend's name of it; 0 before it is made.
    [[nodiscard]] unsigned id() const { return m_id; }

private:
    unsigned m_id = 0;
};

// Makes the draws that follow read `inputs`, a VertexInputs' id().
void use_inputs(unsigned inputs);

// Makes the draws that follow take their indices from `indices`, a Buffer's id(). It stays in the
// inputs in use.
void use_indices(unsigned indices);

}  // namespace openrac::renderer::gpu
