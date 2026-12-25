// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Vertices and indices on the GPU, and how a shader reads them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace openrac::renderer::gpu {

// How often a buffer's bytes are written.
enum class Usage : std::uint8_t {
    Static,  // Once, then drawn many times.
    Stream,  // Every frame or so.
};

// The bytes of `values`, a span, an array or a vector of plain values.
template <typename Values>
[[nodiscard]] std::span<const std::byte> bytes_of(const Values& values) {
    return std::as_bytes(std::span(values));
}

// Bytes the GPU reads.
//
// Not copyable. The destructor frees nothing: the owner calls release() while the graphics device
// is open. Only the thread that draws uses it.
class Buffer {
public:
    Buffer() = default;
    ~Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    // Takes the other's bytes; the other is left empty.
    Buffer(Buffer&& other) noexcept;
    // Takes the other's bytes; the other is left empty. Frees nothing.
    Buffer& operator=(Buffer&& other) noexcept;

    // Replaces everything in it with `bytes`. The first write makes it.
    void write(std::span<const std::byte> bytes, Usage usage);

    // Makes it hold `size` bytes for the GPU to fill. What it held is gone.
    void reserve(std::size_t size, Usage usage);

    // Replaces the bytes from `offset` on with `bytes`, which must fit in it.
    void update(std::size_t offset, std::span<const std::byte> bytes);

    // Frees it.
    void release();

    // The backend's name of the buffer; 0 before the first write.
    [[nodiscard]] unsigned id() const { return m_id; }

    // How many bytes it holds.
    [[nodiscard]] std::size_t size() const { return m_size; }

private:
    unsigned m_id = 0;
    std::size_t m_size = 0;
};

// What one value of a vertex is made of.
enum class VertexFormat : std::uint8_t {
    Float1,
    Float2,
    Float3,
    Float4,
    Half4,      // Four floats of 16 bits.
    UnitByte1,  // A byte, read as 0 to 1.
    UnitByte4,  // Four of them.
    Byte4,      // Four bytes, read as whole numbers.
    Whole3,     // Three whole numbers of 32 bits.
};

// One value of a vertex: the shader's input at `location`.
struct VertexField {
    unsigned location = 0;
    VertexFormat format = VertexFormat::Float2;
    std::size_t offset = 0;  // Where it is in the vertex.
};

// How the vertices of a buffer are laid out.
struct VertexLayout {
    std::span<const VertexField> fields;
    std::size_t stride = 0;  // Bytes from one vertex to the next.
};

// The size of one index.
enum class IndexType : std::uint8_t {
    Bits16,
    Bits32,
};

// The buffers a draw reads. Without any, the vertex shader makes the vertices from their number.
struct Geometry {
    const VertexLayout* layout = nullptr;
    const Buffer* vertices = nullptr;
    const Buffer* indices = nullptr;  // Without them the vertices are drawn in their own order.
    IndexType index_type = IndexType::Bits16;

    // Returns whether two draws read the same.
    bool operator==(const Geometry&) const = default;
};

}  // namespace openrac::renderer::gpu
