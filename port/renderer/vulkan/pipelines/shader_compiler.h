// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The renderer's GLSL (#version 410 core, as renderer/gl/shader.h writes it) made into SPIR-V for
// Vulkan, with what an OpenGL program would answer about its uniforms: the Vulkan side of
// renderer/gl/gl.h (vkgl.h) links programs with this. glslang (BSD-3-Clause) compiles under its
// relaxed Vulkan rules, the ones made for OpenGL's GLSL: the loose uniforms go into one uniform
// block (gl_DefaultUniformBlock, std140), samplers and blocks get bindings, inputs and outputs
// locations matched by name between the stages.
//
// Two changes to the source make it mean in Vulkan what it meant in OpenGL: the vertex stage
// maps OpenGL's depth (-w..w) to Vulkan's (0..w) after the shader's own main(), and nothing
// else is needed for y, since both APIs put a framebuffer's row 0 at NDC y = -1 (vkgl.cpp turns
// the picture right way up only on its way to the screen).

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::vkgl {

// What a sampler uniform reads: Vulkan's descriptor and image view kind.
enum class SamplerKind {
    Texture2D,
    Texture2DArray,
    Cube,
    Buffer
};

// One uniform of a linked program, as reflection reports it.
struct ProgramUniform {
    std::string name;                           // The name, without "[0]" for an array.
    std::uint32_t gl_type = 0;                  // The GL type value, such as GL_FLOAT_VEC4.
    int offset = -1;                            // Offset in the default block; -1 for a sampler.
    int array_size = 1;                         // Element count; 1 for a non-array.
    int array_stride = 0;                       // Bytes between elements (std140).
    bool sampler = false;                       // True for a sampler uniform.
    int binding = -1;                           // A sampler's binding; -1 when it has none.
    SamplerKind kind = SamplerKind::Texture2D;  // A sampler's descriptor kind.
};

// One uniform or storage block of a linked program.
struct ProgramBlock {
    std::string name;        // The block's name.
    int binding = -1;        // Its binding in set 0; -1 when it has none.
    int size = 0;            // Its size in bytes.
    bool read_only = false;  // True for a storage block declared readonly.
};

// Distinguishes retained vertex geometry from an unknown-interface viewport diagnostic.
enum class GraphicsFallback {
    None,
    Vertex,
    Fullscreen
};

// A compiled program: the SPIR-V of its stages and what reflection found in them.
struct CompiledProgram {
    // Runtime substitution state; never written to the SPIR-V cache or package codec.
    GraphicsFallback fallback = GraphicsFallback::None;
    std::vector<std::uint32_t> vertex;    // Vertex SPIR-V; empty for a compute program.
    std::vector<std::uint32_t> fragment;  // Fragment SPIR-V; empty for a compute program.
    std::vector<std::uint32_t> compute;   // Compute SPIR-V; empty for a graphics program.
    // The default block's binding; -1 when the program has no loose uniforms.
    int default_binding = -1;
    int default_size = 0;                  // The default block's size in bytes.
    std::vector<ProgramUniform> uniforms;  // Loose uniforms and samplers.
    std::vector<ProgramBlock> blocks;      // Uniform blocks other than the default one.
    std::vector<ProgramBlock> storage;     // Storage blocks.

    // The vertex stage's inputs (glBindAttribLocation is not used by the renderer: its shaders
    // give every input a location), with their GL type: one the vertex array does not feed reads
    // GL's default (0, 0, 0, 1) of that kind.
    struct Attribute {
        std::string name;           // The input's name.
        int location = -1;          // Its location; a matrix has one per column.
        std::uint32_t gl_type = 0;  // Its GL type; a matrix gives its column type.
    };

    std::vector<Attribute> attributes;  // One per location the vertex stage reads.
};

// Compiles one stage alone, for glCompileShader's status and log (no SPIR-V is kept). A stage
// that compiled before is known from the SPIR-V cache and not compiled again (R-12).
bool check_stage(bool vertex, std::string_view source, std::string& log);
// Same as check_stage, for a compute stage.
bool check_compute_stage(std::string_view source, std::string& log);

// Returns the compiler's version text the SPIR-V cache is made for: glslang's version and the
// version of the backend's compile options (R-12). A cache of another is dropped whole.
std::string spirv_compiler_version();

// Compiles and links the two stages. False, with the compiler's words in `log`, on failure. With
// spirv-disk-cache a program compiled before (the same sources, the same compiler) comes from the
// open context's SPIR-V cache, and only a program compiled now counts in shader_compiles.
bool compile_program(
    std::string_view vertex,
    std::string_view fragment,
    CompiledProgram& out,
    std::string& log,
    std::string_view compute = {}
);

// Explicit Vulkan descriptor classes, without GL uniform remapping.
enum class NativeBindingKind : std::uint8_t {
    Constants,
    SampledImage,
    StorageImage,
    Sampler,
};

// One reflected native descriptor; names and counts come from the linked shader.
struct NativeShaderBinding {
    std::string name;        // Resource name, without an array suffix.
    NativeBindingKind kind;  // Vulkan descriptor class.
    unsigned binding;        // Explicit binding in descriptor set zero.
    unsigned count;          // Array length, or one for a scalar resource.
};

// Native compute bytecode and descriptor layout, owned by the calling subsystem.
struct NativeComputeShader {
    std::vector<std::uint32_t> code;            // SPIR-V for Vulkan 1.1.
    std::vector<NativeShaderBinding> bindings;  // Linked active resources.
};

// Compiles explicit Vulkan GLSL without rewriting bindings, depth or uniforms.
// Include views must remain valid until this call returns; missing includes return an empty view.
[[nodiscard]] bool compile_native_compute(
    std::string_view source,
    std::string_view definitions,
    const std::function<std::string_view(std::string_view)>& include,
    NativeComputeShader& out,
    std::string& error
);

}  // namespace openrac::vkgl
