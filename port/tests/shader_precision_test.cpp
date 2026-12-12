// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shader precision rewrite (renderer/gl/shader_precision.h): a GLSL source with the mp_ types
// compiles to SPIR-V with and without FP16 arithmetic, the two programs keep the same uniforms
// and blocks, and a half-float texture alone adds no FP16 arithmetic. The counts are measured on
// the sample shaders below, which use mp_ types three times or more.
#include <iostream>
#include <string>

#include "renderer/gl/shader_precision.h"
#include "renderer/vulkan/pipelines/shader_compiler.h"
#include "renderer/vulkan/pipelines/spirv_precision.h"
#include "tests/check.h"

using namespace openrac;

namespace {

// A vertex shader that draws nothing, only there so the program links.
constexpr const char* kVertex = R"glsl(#version 410 core
void main() { gl_Position = vec4(0,0,0,1); }
)glsl";
// A fragment shader whose mixing uses the mp_ types, beside plain uniforms and a block.
constexpr const char* kFragment = R"glsl(#version 410 core
uniform vec4 colour;
uniform float weight;
layout(std140) uniform Lighting { vec4 light; };
layout(location=0) out vec4 result;
void main() {
    mp_vec3 c = mp_vec3(colour.rgb) * mp_float(0.75);
    c = c + mp_vec3(light.rgb) * mp_float(weight);
    c = mix(clamp(c, mp_vec3(0), mp_vec3(1)), pow(c, mp_vec3(2)), mp_float(0.5));
    result = vec4(vec3(c), colour.a);
}
)glsl";

// Checks that the rewrite declares the precision, enables FP16 only when asked, and leaves a
// rewritten source as it is.
void test_precision_sources() {
    const auto version_only =
        renderer::shader_precision_source("#version 410 core // mp_float", true);
    CHECK(version_only.starts_with("#version 450 core\n#define OPENRAC_PRECISION_DECLARED"));
    const auto fp32 = renderer::shader_precision_source(kFragment, false);
    const auto fp16 = renderer::shader_precision_source(kFragment, true);

    CHECK(
        fp32.find("#extension GL_EXT_shader_explicit_arithmetic_types_float16") == std::string::npos
    );
    CHECK(fp16.find("#define OPENRAC_USE_FP16 1") != std::string::npos);
    CHECK(renderer::shader_precision_source(fp16, true) == fp16);
}

// Compiles kFragment with 32-bit arithmetic into `full` and with FP16 into `half`, and checks that
// both compile.
void compile_both(vkgl::CompiledProgram& full, vkgl::CompiledProgram& half) {
    std::string error;
    const auto fp32 = renderer::shader_precision_source(kFragment, false);
    const auto fp16 = renderer::shader_precision_source(kFragment, true);

    CHECK(vkgl::compile_program(kVertex, fp32, full, error));

    // Print the compiler's text, so a failure shows why.
    if (!error.empty()) {
        std::cerr << error;
    }

    error.clear();
    CHECK(vkgl::compile_program(kVertex, fp16, half, error));

    // Print the compiler's text, so a failure shows why.
    if (!error.empty()) {
        std::cerr << error;
    }
}

// Checks that `full` and `half` keep the same default block, uniforms and blocks.
void check_same_reflection(const vkgl::CompiledProgram& full, const vkgl::CompiledProgram& half) {
    CHECK(full.default_size == half.default_size);
    CHECK(full.default_binding == half.default_binding);
    CHECK(full.uniforms.size() == half.uniforms.size());

    // Both programs list the same uniforms at the same offsets.
    for (std::size_t i = 0; i < full.uniforms.size() && i < half.uniforms.size(); ++i) {
        CHECK(full.uniforms[i].name == half.uniforms[i].name);
        CHECK(full.uniforms[i].gl_type == half.uniforms[i].gl_type);
        CHECK(full.uniforms[i].offset == half.uniforms[i].offset);
    }

    CHECK(full.blocks.size() == half.blocks.size());

    // A program with no blocks has no size to compare.
    if (!full.blocks.empty() && !half.blocks.empty()) {
        CHECK(full.blocks[0].size == half.blocks[0].size);
    }
}

// Checks that the FP16 program does its arithmetic in FP16 and the other in FP32, with the same
// reflection, and prints the counts.
void test_fp16_arithmetic() {
    vkgl::CompiledProgram full;
    vkgl::CompiledProgram half;

    compile_both(full, half);
    const auto a = vkgl::spirv_precision(full.fragment);
    const auto b = vkgl::spirv_precision(half.fragment);

    CHECK(a.fp16 == 0 && a.fp32 > 0);
    CHECK(b.fp16 >= 3);
    CHECK(!a.storage16 && !b.storage16);
    CHECK(!a.float64 && !b.float64);
    check_same_reflection(full, half);
    std::cout << "FP16 arithmetic instructions: " << b.fp16 << "; FP32 fallback: " << a.fp32
              << '\n';
}

// Checks that sampling a half-float texture alone adds no FP16 arithmetic.
void test_half_float_texture() {
    vkgl::CompiledProgram storage;
    std::string error;

    CHECK(
        vkgl::compile_program(
            kVertex,
            R"glsl(#version 410 core
uniform sampler2D half_float_texture;
layout(location=0) out vec4 result;
void main() { result = texture(half_float_texture, vec2(0.5)) * 0.5; }
)glsl",
            storage,
            error
        )
    );
    CHECK(vkgl::spirv_precision(storage.fragment).fp16 == 0);
}

}  // namespace

// Runs the checks in order: the rewrite, both compiles and their reflection, then the texture.
int main() {
    test_precision_sources();
    test_fp16_arithmetic();
    test_half_float_texture();

    return test::result();
}
