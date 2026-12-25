// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A shader program and the constants it reads, given to it as one struct instead of value by value.

#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/core/shader.h"

namespace openrac::renderer::gpu {

// One field of a program's constants struct: the uniform of the same name in the shader.
struct Constant {
    std::string_view name;   // The uniform's name in the shader.
    std::size_t offset = 0;  // Where the field is in the struct.
    std::size_t size = 0;    // Its bytes.
};

// Describes `field` of `type`, whose name must be the uniform's. A macro, because only the
// preprocessor can turn a field into its name.
#define OPENRAC_GPU_CONSTANT(type, field)                                                          \
    ::openrac::renderer::gpu::Constant {                                                           \
        #field, offsetof(type, field), sizeof(type::field)                                         \
    }

// Bytes of a constants struct that go to one place of the program's uniform block.
struct ConstantRun {
    std::size_t from = 0;  // Where they start in the struct.
    std::size_t to = 0;    // Where they start in the block.
    std::size_t size = 0;  // Their count.
};

// What a program is made of. Its sampler `tex_T<n>` reads the n-th texture of a draw.
struct ProgramDesc {
    std::string_view name;                  // Names it in errors and captures.
    std::string_view vertex;                // The vertex shader's source.
    std::string_view fragment;              // The fragment shader's source.
    std::span<const Constant> constants{};  // The fields of its constants struct.
};

// A linked program and where its constants go.
//
// Move-only. The destructor frees nothing: the owner calls release() while the graphics device is
// open. Only the thread that draws uses it.
class Program {
public:
    // Builds the program, replacing any held before. False, with `error` set, when a shader does
    // not build or a constant names no uniform of its size.
    bool build(const ProgramDesc& desc, std::string& error);

    // Frees the program.
    void release();

    // True between build() and release().
    [[nodiscard]] explicit operator bool() const { return m_shader.id() != 0; }

    // The backend's name of the program.
    [[nodiscard]] unsigned id() const { return m_shader.id(); }

    // Where the constants struct goes, in as few runs as its layout allows.
    [[nodiscard]] std::span<const ConstantRun> constants() const { return m_constants; }

private:
    Shader m_shader;
    std::vector<ConstantRun> m_constants;
};

}  // namespace openrac::renderer::gpu
