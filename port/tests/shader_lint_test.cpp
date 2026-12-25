// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shader lint finds each kind of undefined behaviour, and leaves sound shaders alone.
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/backends/vulkan/pipelines/shader_backend.h"
#include "tests/check.h"
#include "tools/shader_compiler/shader_lint.h"

using namespace openrac::shader_compiler;

namespace {
constexpr std::string_view kVertex = R"(#version 450
layout(location = 0) in vec4 position;
layout(location = 0) out vec2 uv;
layout(location = 1) flat out int side;
void main() { gl_Position = position; uv = position.xy; side = 1; }
)";

constexpr std::string_view kFragmentHead = R"(#version 450
layout(location = 0) in vec2 uv;
layout(location = 1) flat in int side;
layout(location = 0) out vec4 colour;
layout(binding = 0) uniform sampler2D picture;
uniform int mode;
)";

// Compiles `body` after the shared declarations and lints the fragment stage.
std::vector<ShaderFault> faults_of(std::string_view body) {
    openrac::vk::CompiledProgram program;
    std::string log;
    std::vector<std::vector<ShaderFault>> stages;

    // A test shader that does not compile is a mistake in this file.
    if (!openrac::vk::compiler_detail::compile_program_fresh(
            kVertex,
            std::string(kFragmentHead) + std::string(body),
            program,
            log,
            {},
            [&](std::span<const std::uint32_t> code) { stages.push_back(lint_shader(code)); }
        )) {
        throw std::runtime_error(log);
    }

    CHECK(stages.size() == 2);
    CHECK(stages.front().empty());

    return stages.back();
}

// Branches on what a whole triangle shares, and values written on every path, are sound.
void test_sound_shaders() {
    CHECK(faults_of("void main() { colour = texture(picture, uv); }").empty());
    CHECK(faults_of(R"(void main() {
        colour = vec4(0);
        if (mode != 0 || side != 0) { colour = texture(picture, uv); }
    })")
              .empty());
    CHECK(faults_of(R"(void main() {
        vec4 value;
        if (uv.x > 0.5) { value = textureLod(picture, uv, 0.0); } else { value = vec4(1); }
        colour = value + texture(picture, uv);
    })")
              .empty());
    // A discarded pixel writes nothing, and needs to write nothing.
    CHECK(faults_of("void main() { if (mode == 1) { discard; } colour = vec4(1); }").empty());
}

// A path that skips the output, also inside a function, is found.
void test_unwritten_output() {
    const std::vector<ShaderFault> expected{{ShaderRule::UnwrittenOutput, "colour"}};

    CHECK(faults_of("void main() { if (mode == 1) { colour = vec4(1); } }") == expected);
    CHECK(
        faults_of(R"(void fill() { if (mode == 1) { return; } colour = vec4(1); }
    void main() { fill(); })")
        == expected
    );
}

// A variable that only one branch writes is found where it is read.
void test_unwritten_read() {
    const std::vector<ShaderFault> expected{{ShaderRule::UnwrittenRead, "main:value"}};

    CHECK(faults_of(R"(void main() {
        vec4 value;
        if (mode == 1) { value = vec4(1); }
        colour = value;
    })") == expected);
}

// A sample or derivative that a neighbour may skip is found, also through a call or a return.
void test_uneven_derivative() {
    CHECK(faults_of(R"(void main() {
        colour = vec4(0);
        if (uv.x > 0.5) { colour = texture(picture, uv); }
    })") == (std::vector<ShaderFault>{{ShaderRule::UnevenDerivative, "main:picture"}}));
    CHECK(faults_of(R"(vec4 read(vec2 at) { return vec4(dFdx(at), dFdy(at)); }
    void main() {
        colour = vec4(0);
        if (uv.x > 0.5) { return; }
        colour = read(uv);
    })") == (std::vector<ShaderFault>{{ShaderRule::UnevenDerivative, "read"}}));
}

// Damaged code is refused, and a fault nobody looked at is not let through.
void test_edges() {
    constexpr std::array<std::uint32_t, 6> kCut{0x07230203, 0x00010000, 0, 1, 0, 0};
    bool refused = false;

    // The cut module's one instruction has a length of zero.
    try {
        lint_shader(kCut);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    CHECK(refused);
    CHECK(!is_reviewed({ShaderRule::UnevenDerivative, "main:picture"}));
    CHECK(is_reviewed({ShaderRule::UnevenDerivative, "foliage_normal"}));
}
}  // namespace

int main() {
    // An unexpected exception fails the test with its message.
    try {
        test_sound_shaders();
        test_unwritten_output();
        test_unwritten_read();
        test_uneven_derivative();
        test_edges();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "unexpected exception: %s\n", error.what());
        return 1;
    }

    return openrac::test::result();
}
