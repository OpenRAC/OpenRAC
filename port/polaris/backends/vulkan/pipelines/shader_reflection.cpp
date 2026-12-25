// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Buffer, uniform and attribute reflection from an already-linked glslang program.
#include <utility>

#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler_internal.h"

#include <glslang/Include/Types.h>

namespace openrac::vk::compiler_detail {
namespace {
// Puts the kind of descriptor a sampler of `type` reads in `kind`; false for any other type.
bool sampler_kind(glsl::Type type, SamplerKind& kind) {
    // Floats and whole numbers are read through the same descriptors.
    switch (type) {
        case glsl::kSampler2D:
        case glsl::kIntSampler2D:
        case glsl::kUintSampler2D:
            kind = SamplerKind::Texture2D;
            return true;
        case glsl::kSampler2DArray:
        case glsl::kIntSampler2DArray:
        case glsl::kUintSampler2DArray:
            kind = SamplerKind::Texture2DArray;
            return true;
        case glsl::kSamplerCube:
        case glsl::kIntSamplerCube:
        case glsl::kUintSamplerCube:
            kind = SamplerKind::Cube;
            return true;
        case glsl::kSamplerBuffer:
        case glsl::kIntSamplerBuffer:
        case glsl::kUintSamplerBuffer:
            kind = SamplerKind::Buffer;
            return true;
        default:
            return false;
    }
}

// Retains named storage blocks and their read-only qualifiers.
void reflect_storage(glslang::TProgram& program, CompiledProgram& out) {
    // Keep every storage block with its binding.
    for (int i = 0; i < program.getNumBufferBlocks(); ++i) {
        const auto& b = program.getBufferBlock(i);
        const auto* type = b.getType();

        out.storage.push_back(
            {b.name, b.getBinding(), b.size, type && type->getQualifier().isReadOnly()}
        );
    }
}

// Retains uniform-block bindings and returns the index of the default block.
int reflect_blocks(glslang::TProgram& program, CompiledProgram& out) {
    int default_index = -1;

    // Keep every uniform block's binding; one of them holds the loose uniforms.
    for (int i = 0; i < program.getNumUniformBlocks(); ++i) {
        const glslang::TObjectReflection& b = program.getUniformBlock(i);

        // Loose uniforms live in this block, so its index is returned.
        if (b.name == "gl_DefaultUniformBlock") {
            default_index = i;
            out.default_binding = b.getBinding();
            out.default_size = b.size;
        } else {
            const std::string name = b.name;

            out.blocks.push_back(ProgramBlock{name, b.getBinding(), b.size});
        }
    }

    return default_index;
}

// Retains sampler locations and the original std140 offsets of loose uniforms.
void reflect_uniforms(glslang::TProgram& program, CompiledProgram& out, int default_index) {
    // Each reflected uniform is either a sampler or a loose uniform of the default block.
    for (int i = 0; i < program.getNumUniformVariables(); ++i) {
        const glslang::TObjectReflection& u = program.getUniform(i);
        ProgramUniform pu;

        pu.name = u.name;

        // An array is reported as `name[0]`; keep the bare name.
        if (const auto bracket = pu.name.find('['); bracket != std::string::npos) {
            pu.name.resize(bracket);
        }

        pu.type = static_cast<glsl::Type>(u.glDefineType);
        pu.array_size = u.size > 0 ? u.size : 1;

        // Samplers carry a binding; other uniforms carry an offset in the default block.
        if (sampler_kind(pu.type, pu.kind)) {
            pu.sampler = true;
            pu.binding = u.getBinding();
        } else {
            // Only the default block's uniforms are kept here.
            if (u.index != default_index || default_index < 0) {
                continue;  // a member of a named block: read through the block's buffer
            }

            pu.offset = u.offset;
            const int bytes = glsl::element_bytes(pu.type);

            pu.array_stride = u.arrayStride > 0 ? u.arrayStride : (bytes + 15) / 16 * 16;
        }

        out.uniforms.push_back(std::move(pu));
    }
}

// Expands matrix inputs into the per-column locations consumed by vertex arrays.
void reflect_attributes(glslang::TProgram& program, CompiledProgram& out) {
    // Each vertex input becomes one attribute per location.
    for (int i = 0; i < program.getNumPipeInputs(); ++i) {
        const glslang::TObjectReflection& a = program.getPipeInput(i);
        // A matrix takes a location for each column.
        int columns = 1;
        std::uint32_t type = static_cast<std::uint32_t>(a.glDefineType);

        // Matrix types take one location per column, each a vector of the column type.
        switch (type) {
            case 0x8B5C:
                columns = 4;
                type = 0x8B52;
                break;  // mat4: four vec4
            case 0x8B5B:
                columns = 3;
                type = 0x8B51;
                break;  // mat3: three vec3
            case 0x8B5A:
                columns = 2;
                type = 0x8B50;
                break;  // mat2: two vec2
            default:
                break;
        }

        const int location = static_cast<int>(a.layoutLocation());

        // Add one attribute for each location the input takes.
        for (int c = 0; c < columns; ++c) {
            out.attributes.push_back({a.name, location + c, type});
        }
    }
}
}  // namespace

void reflect_program(glslang::TProgram& program, CompiledProgram& out, EShLanguage stage) {
    reflect_storage(program, out);
    const int default_index = reflect_blocks(program, out);

    reflect_uniforms(program, out, default_index);

    // Only the vertex stage has attribute inputs.
    if (stage == EShLangVertex) {
        reflect_attributes(program, out);
    }
}
}  // namespace openrac::vk::compiler_detail
