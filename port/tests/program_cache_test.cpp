// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// OpenGL's program binaries (renderer/gl/program_cache.h): a program built again from the same
// sources is the one let go of before, or loaded from the binary kept in memory while that one is
// in use, a later run's from the binary's file, and it draws the pixels the compiled program
// draws, with none of the last user's uniforms; a damaged file is compiled again and kept over.
// The cache is a folder of the test's own. Skipped (exit 77) where no context can be made, or the
// context gives no program binaries.

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/program_cache.h"
#include "renderer/gl/shader.h"
#include "renderer_gl_context.h"
#include "tests/graph_fixture.h"

namespace {

using namespace openrac::gl;
using openrac::renderer::Shader;
namespace program_cache = openrac::renderer::program_cache;

// The queries the renderer itself has no use for, from the context's loader.
void(OPENRAC_GLAPI* read_uniform)(GLuint, GLint, GLfloat*) = nullptr;
void(OPENRAC_GLAPI* read_block)(GLuint, GLuint, GLenum, GLint*) = nullptr;

// A triangle over the whole frame, coloured by the pixel's place and a uniform.
constexpr const char* kVertex = R"(#version 410 core
void main() {
    vec2 corner = vec2(float((gl_VertexID & 1) * 4) - 1.0, float((gl_VertexID & 2) * 2) - 1.0);
    gl_Position = vec4(corner, 0.0, 1.0);
}
)";
constexpr const char* kFragment = R"(#version 410 core
uniform vec4 tint;
uniform sampler2D tex_T0;
out vec4 colour;
void main() {
    colour = vec4(fract(gl_FragCoord.xy / 7.0), tint.z, 1.0) * tint.w;
}
)";

// Returns the RGBA pixels `shader` draws into a 16 x 16 frame; none when no frame can be made.
std::vector<std::uint8_t> draw(const Shader& shader) {
    openrac::renderer::FrameBuffer frame;
    std::string error;

    // A frame that cannot be made gives no pixels, which the caller's size check reports.
    if (!frame.create(16, 16, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return {};
    }

    GLuint vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 16, 16);
    shader.use();
    glUniform4f(shader.uniform("tint"), 0.0f, 0.0f, 0.25f, 0.75f);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    std::vector<std::uint8_t> pixels = frame.read_rgba();

    glDeleteVertexArrays(1, &vao);
    frame.release();

    return pixels;
}

// Builds the test's program and draws with it.
std::vector<std::uint8_t> build_and_draw(const char* fragment = kFragment) {
    Shader shader;
    std::string error;
    const bool ok = shader.build("cache test", kVertex, fragment, error);

    // The compiler's log goes to stderr before the failed check.
    if (!ok) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    CHECK(ok);
    std::vector<std::uint8_t> pixels = ok ? draw(shader) : std::vector<std::uint8_t>{};

    shader.release();

    return pixels;
}

// Points OPENRAC_GL_PROGRAM_CACHE at `folder`, the test's own cache.
void set_cache_folder(const std::filesystem::path& folder) {
#if defined(_WIN32)
    _putenv_s("OPENRAC_GL_PROGRAM_CACHE", folder.string().c_str());
#else
    setenv("OPENRAC_GL_PROGRAM_CACHE", folder.string().c_str(), 1);
#endif
}

// Checks that a program is compiled and kept, then loaded from memory and from its file, drawing
// the same pixels each time; returns the compiled program's pixels.
std::vector<std::uint8_t> test_a_binary_is_kept_and_loaded() {
    // Compiled, and kept.
    const std::vector<std::uint8_t> compiled = build_and_draw();

    CHECK(compiled.size() == std::size_t{16} * 16 * 4);
    CHECK(program_cache::counts().compiled == 1 && program_cache::counts().loaded == 0);

    // Built again in this run: the program let go of, drawing the same pixels.
    CHECK(build_and_draw() == compiled);
    CHECK(program_cache::counts().compiled == 1 && program_cache::counts().loaded == 0);
    CHECK(program_cache::counts().reused == 1);

    // Built while another of its sources is in use: from the binary in memory.
    Shader in_use;
    std::string error;

    CHECK(in_use.build("cache test", kVertex, kFragment, error));
    CHECK(program_cache::counts().reused == 2);
    CHECK(build_and_draw() == compiled);
    CHECK(program_cache::counts().compiled == 1 && program_cache::counts().loaded == 1);
    in_use.release();

    // A later run (nothing in memory): from the binary's file.
    program_cache::reset();
    CHECK(build_and_draw() == compiled);
    CHECK(program_cache::counts().loaded == 1 && program_cache::counts().compiled == 0);

    return compiled;
}

// Uniforms of each kind the shaders use, an array and a block among them.
constexpr const char* kUniformFragment = R"(#version 410 core
layout(std140) uniform Place { vec4 offset; };
uniform vec4 tint[3];
uniform mat4 turn;
uniform vec3 three;
uniform vec2 two;
uniform float one;
uniform int whole;
uniform uint natural;
uniform sampler2D tex_T3;
out vec4 colour;
void main() {
    colour = turn * tint[0] + tint[1] + tint[2] + offset + vec4(three, one) + vec4(two, 0.0, 0.0)
             + vec4(float(whole) + float(natural)) + texture(tex_T3, vec2(0.0));
}
)";

// Returns the sum of the magnitudes of all the values `program`'s uniforms and block hold.
float held_values(const Shader& shader) {
    float sum = 0.0f;

    // Each uniform by its name; a matrix gives sixteen values, the others fewer.
    for (const char* name :
         {"tint[0]", "tint[1]", "tint[2]", "turn", "three", "two", "one", "whole", "natural"}) {
        std::array<GLfloat, 16> values{};
        const GLint location = shader.uniform(name);

        CHECK(location >= 0);
        read_uniform(shader.id(), location, values.data());

        // Any value left over counts, whatever its sign.
        for (const GLfloat value : values) {
            sum += std::abs(value);
        }
    }

    GLint binding = -1;

    read_block(shader.id(), glGetUniformBlockIndex(shader.id(), "Place"), 0x8A3F, &binding);

    return sum + static_cast<float>(binding);
}

// Checks that a program taken again holds none of the values its last user gave it.
void test_a_kept_program_starts_at_zero() {
    Shader shader;
    std::string error;

    CHECK(shader.build("uniform test", kVertex, kUniformFragment, error));
    CHECK(held_values(shader) == 0.0f);

    constexpr std::array<GLfloat, 16> kOnes = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

    shader.use();
    glUniform4fv(shader.uniform("tint"), 3, kOnes.data());
    glUniformMatrix4fv(shader.uniform("turn"), 1, GL_FALSE, kOnes.data());
    glUniform3f(shader.uniform("three"), 1.0f, 1.0f, 1.0f);
    glUniform2f(shader.uniform("two"), 1.0f, 1.0f);
    glUniform1f(shader.uniform("one"), 1.0f);
    glUniform1i(shader.uniform("whole"), 1);
    glUniform1ui(shader.uniform("natural"), 1);
    glUniformBlockBinding(shader.id(), glGetUniformBlockIndex(shader.id(), "Place"), 2);
    CHECK(held_values(shader) == 38.0f);

    const GLuint before = shader.id();
    const int reused = program_cache::counts().reused;

    shader.release();
    CHECK(shader.build("uniform test", kVertex, kUniformFragment, error));
    CHECK(shader.id() == before && program_cache::counts().reused == reused + 1);
    CHECK(held_values(shader) == 0.0f);
    CHECK(glGetError() == GL_NO_ERROR);
    shader.release();
}

// Checks that other sources are another program, compiled and drawing other pixels than
// `compiled`.
void test_other_sources_are_compiled(const std::vector<std::uint8_t>& compiled) {
    // Other sources are another program: compiled.
    std::string other(kFragment);

    other.replace(other.find("7.0"), 3, "5.0");
    const std::vector<std::uint8_t> different = build_and_draw(other.c_str());

    CHECK(different.size() == compiled.size() && different != compiled);
    CHECK(program_cache::counts().compiled == 1);
}

// Checks that a damaged file in `folder` is compiled again and the file kept over it is whole.
void test_a_damaged_file_is_compiled_again(
    const std::filesystem::path& folder, const std::vector<std::uint8_t>& compiled
) {
    // A damaged file is not taken: compiled again, and the file kept over it is whole.
    int damaged = 0;

    // The last byte of every cached file is changed.
    for (const auto& file : std::filesystem::recursive_directory_iterator(folder)) {
        // Only files hold binaries; folders are passed over.
        if (file.is_regular_file()) {
            std::fstream f(file.path(), std::ios::in | std::ios::out | std::ios::binary);

            f.seekp(-1, std::ios::end);
            f.put('\x5A');
            ++damaged;
        }
    }

    CHECK(damaged == 2);
    program_cache::reset();
    CHECK(build_and_draw() == compiled);
    CHECK(program_cache::counts().compiled == 1 && program_cache::counts().loaded == 0);
    program_cache::reset();
    CHECK(build_and_draw() == compiled);
    CHECK(program_cache::counts().loaded == 1);
    CHECK(glGetError() == GL_NO_ERROR);
}

}  // namespace

// Runs the cache checks in order on an OpenGL context; skips without one or without binaries.
int main() {
    // Before anything reads the environment (it is read once).
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path()
        / ("openrac_program_cache_test_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    set_cache_folder(folder);

    openrac::test::GlContext context;
    std::string why;

    // A machine with no OpenGL skips the test.
    if (!context.open(why)) {
        std::printf("SKIP: no OpenGL context: %s\n", why.c_str());
        return openrac::test::kSkip;
    }

    // A driver with no program binaries has nothing to cache, so the test skips.
    if (!program_cache::enabled()) {
        std::printf("SKIP: this context keeps no program binaries\n");
        return openrac::test::kSkip;
    }

    const std::vector<std::uint8_t> compiled = test_a_binary_is_kept_and_loaded();

    test_other_sources_are_compiled(compiled);
    test_a_damaged_file_is_compiled_again(folder, compiled);

    read_uniform = reinterpret_cast<decltype(read_uniform)>(
        openrac::platform::Window::gl_loader()("glGetUniformfv")
    );
    read_block = reinterpret_cast<decltype(read_block)>(
        openrac::platform::Window::gl_loader()("glGetActiveUniformBlockiv")
    );

    // A context with binaries has both queries.
    CHECK(read_uniform != nullptr && read_block != nullptr);

    if (read_uniform != nullptr && read_block != nullptr) {
        test_a_kept_program_starts_at_zero();
    }

    std::error_code ignored;

    std::filesystem::remove_all(folder, ignored);

    return openrac::test::result();
}
