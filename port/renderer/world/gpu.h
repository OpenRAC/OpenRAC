// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GL objects the world renderers build on: buffers, vertex arrays,
// record buffers (a buffer read by the shaders through a buffer texture, the
// OpenGL 4.1 stand-in for the storage buffers ReRAC's WGSL reads), sampler
// objects for the game's wrap and filter states, and the composition of the
// world shaders from their shared parts.
//
// Shader sources live in renderer/shaders/world (embedded by CMake into
// world_shaders.h). A stage file starts with "#version 410 core"; the shared
// parts (world_common.glsl, display_blend.glsl, world_lights.glsl) have no
// version line and are inserted after it. Uniform blocks are bound by name to
// fixed binding points (GLSL 4.10 has no binding qualifier), samplers by
// renderer/gl/shader.h's tex_T<n> rule.

#pragma once

#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "renderer/gl/shader.h"
#include "renderer/world/draw_data.h"

namespace openrac::renderer::world {

// Uniform block binding points.
inline constexpr unsigned kWorldViewBinding = 0;
inline constexpr unsigned kWorldLightsBinding = 1;

// A GL buffer object.
class GpuBuffer {
public:
    GpuBuffer() = default;
    ~GpuBuffer() = default;
    // Takes the other's buffer; the other is left empty.
    GpuBuffer(GpuBuffer&& other) noexcept;
    // Takes the other's buffer; the other is left empty.
    GpuBuffer& operator=(GpuBuffer&& other) noexcept;
    GpuBuffer(const GpuBuffer&) = delete;
    GpuBuffer& operator=(const GpuBuffer&) = delete;

    // Replaces the contents (grows the buffer as needed).
    void upload(unsigned target, const void* data, std::size_t bytes, bool dynamic);

    // Uploads a span of plain values, as the byte form above.
    template <typename T>
    void upload(unsigned target, std::span<const T> data, bool dynamic) {
        upload(target, data.data(), data.size_bytes(), dynamic);
    }

    // Returns the GL buffer name; 0 before the first upload.
    [[nodiscard]] unsigned id() const { return m_buffer; }

    // Returns the size of the buffer's store in bytes.
    [[nodiscard]] std::size_t size() const { return m_size; }

    // Deletes the GL buffer; the object can be uploaded to again.
    void release();

private:
    unsigned m_buffer = 0;   // GL buffer name; 0 when none is made
    std::size_t m_size = 0;  // bytes in the store
};

// Records the shaders index with texelFetch: a buffer of 32-bit words seen
// as RGBA32UI texels (four words a texel) or R32UI (one word a texel).
class RecordBuffer {
public:
    // How the shaders see the words: four to a texel, or one.
    enum class Format {
        Rgba32ui,  // four words a texel
        R32ui,     // one word a texel
    };

    RecordBuffer() = default;
    // Frees nothing: the owner calls release() while the context is current.
    ~RecordBuffer() = default;
    RecordBuffer(RecordBuffer&&) noexcept = default;
    RecordBuffer& operator=(RecordBuffer&&) noexcept = default;
    RecordBuffer(const RecordBuffer&) = delete;
    RecordBuffer& operator=(const RecordBuffer&) = delete;

    // Uploads the words (padded to whole texels; never empty on the GPU).
    void upload(std::span<const std::uint32_t> words, Format format, bool dynamic);
    // Binds the buffer texture to texture unit `unit`.
    void bind(int unit) const;
    // Deletes the texture and its buffer.
    void release();

private:
    GpuBuffer m_buffer;                  // the words
    unsigned m_texture = 0;              // GL buffer texture name; 0 before the first upload
    Format m_format = Format::Rgba32ui;  // the format of the last upload
};

// Words of a record: floats by their bits, in order.
class Words {
public:
    // Appends a float by its bits.
    Words& f(float v);
    // Appends a word.
    Words& u(std::uint32_t v);
    // Appends floats by their bits.
    Words& f(std::initializer_list<float> v);
    // Appends words.
    Words& u(std::initializer_list<std::uint32_t> v);
    // Appends a matrix's 16 floats in order.
    Words& mat(const Mat4& m);
    // Pads with zeros to a multiple of four words (a whole texel).
    Words& align4();

    // Returns the words so far.
    std::vector<std::uint32_t>& data() { return m_words; }

    // The read-only form of data().
    [[nodiscard]] const std::vector<std::uint32_t>& data() const { return m_words; }

    // Returns the number of words so far.
    [[nodiscard]] std::size_t size() const { return m_words.size(); }

private:
    // The record's words in order.
    std::vector<std::uint32_t> m_words;
};

// A vertex array with its vertex and index buffers.
class Mesh {
public:
    Mesh() = default;
    // Frees nothing: the owner calls release() while the context is current.
    ~Mesh() = default;
    // Takes the other's GL objects; the other is left empty.
    Mesh(Mesh&&) noexcept;
    // Takes the other's GL objects; the other is left empty.
    Mesh& operator=(Mesh&&) noexcept;
    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;

    // One vertex attribute of the interleaved layout.
    struct Attribute {
        unsigned location;   // shader attribute location
        int components;      // components per vertex
        unsigned type;       // GL_FLOAT, GL_UNSIGNED_INT, ...
        bool integer;        // read as an integer (glVertexAttribIPointer)
        std::size_t offset;  // byte offset in the vertex
    };

    // Creates the arrays from interleaved vertices of `stride` bytes.
    void create(
        std::span<const std::uint8_t> vertices,
        std::size_t stride,
        std::span<const Attribute> attributes,
        std::span<const std::uint32_t> indices,
        bool dynamic = false
    );
    // Replaces the contents, same layout.
    void update(std::span<const std::uint8_t> vertices, std::span<const std::uint32_t> indices);

    // Sets a per-instance attribute stream (divisor 1) of one uint each.
    void set_instance_ids(unsigned location, std::span<const std::uint32_t> ids);

    // Binds the vertex array.
    void bind() const;
    // Draws the indices, or the vertices in order when there are none.
    void draw(unsigned mode = 0x0004) const;  // GL_TRIANGLES by default
    // Draws `instances` instances the same way; none when `instances` is 0 or less.
    void draw_instanced(int instances, unsigned mode = 0x0004) const;

    // Returns the number of indices.
    [[nodiscard]] std::size_t index_count() const { return m_index_count; }

    // Returns the number of vertices.
    [[nodiscard]] std::size_t vertex_count() const { return m_vertex_count; }

    // True when there is nothing to draw.
    [[nodiscard]] bool empty() const {
        return m_vao == 0 || (m_index_count == 0 && m_vertex_count == 0);
    }

    // Deletes the vertex array and its buffers.
    void release();

private:
    unsigned m_vao = 0;              // GL vertex array name; 0 when none is made
    GpuBuffer m_vertices;            // interleaved vertices
    GpuBuffer m_indices;             // indices; empty when drawn in order
    GpuBuffer m_instances;           // per-instance ids
    std::size_t m_index_count = 0;   // indices last uploaded
    std::size_t m_vertex_count = 0;  // vertices last uploaded
    std::size_t m_stride = 0;        // bytes per vertex
    bool m_dynamic = false;          // created for frequent updates
};

// Returns the bytes of a vector of plain structs, for a vertex upload.
template <typename T>
std::span<const std::uint8_t> bytes_of(const std::vector<T>& v) {
    return {reinterpret_cast<const std::uint8_t*>(v.data()), v.size() * sizeof(T)};
}

// Returns a shader stage with the shared parts inserted after its first line.
std::string compose(std::string_view stage, std::initializer_list<std::string_view> parts);

// A world program's sources: its name, its two stages and the shared parts composed into both.
struct WorldShaderSources {
    std::string_view name;                          // The program's name, for its errors.
    std::string_view vertex;                        // The vertex stage.
    std::string_view fragment;                      // The fragment stage.
    std::initializer_list<std::string_view> parts;  // Inserted after each stage's first line.
};

// Builds a world program: the stages composed with their parts, the WorldView
// and WorldLights blocks bound to their binding points.
bool build_world_shader(Shader& shader, const WorldShaderSources& sources, std::string& error);

// Sampler objects for the states the game uses.
class SamplerCache {
public:
    // Returns the sampler for `state`, making it on first use.
    unsigned get(const SamplerState& state);
    // Deletes every cached sampler.
    void release();

private:
    // One cached sampler and the state it was made for.
    struct Entry {
        SamplerState state;  // the state
        unsigned sampler;    // its GL sampler name
    };

    // The samplers made so far, searched in order.
    std::vector<Entry> m_entries;
};

}  // namespace openrac::renderer::world
