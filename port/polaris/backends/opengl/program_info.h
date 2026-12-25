// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the backend knows of a program: its constants, their values, and the linked programs that
// the context runs for it.
//
// A shader names its modes (polaris/core/shader_modes.h): constants that pick the code a draw runs.
// A program with modes gets one more linked program for each set of their values, with the values
// written into its text. The driver then leaves out the code that the draw does not run, which an
// old graphics card would pay for in every pixel. Until that one is ready, the general one draws
// the same picture.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "polaris/backends/opengl/numbers.h"

namespace openrac::renderer::gpu::opengl {

// One uniform of a program.
struct Uniform {
    std::string name;           // Without the "[0]" of an array.
    GLenum type = 0;            // Its GLSL type.
    std::size_t count = 1;      // How many elements an array has.
    std::size_t size = 0;       // The bytes of one element.
    std::size_t offset = 0;     // Where its values are in ProgramInfo::values.
    std::size_t place = 0;      // What Backend::place_of() gives for its first element.
    std::uint64_t changed = 0;  // The number of its last change (ProgramInfo::changes).
    bool is_mode = false;       // Whether the shader names it as a mode.
};

// A program that the context links or has linked.
struct Executable {
    enum class State : std::uint8_t {
        New,      // Nothing was asked for yet.
        Linking,  // The driver works on it.
        Ready,
        Failed,  // The driver does not take it.
    };

    State state = State::New;
    unsigned name = 0;
    std::string vertex;                // Its text, until it is linked.
    std::string fragment;              // The same.
    std::array<unsigned, 2> stages{};  // The shaders, until it is linked.
    std::vector<GLint> at;          // The location of each uniform; -1 for what it does not read.
    std::vector<std::byte> values;  // What the context has for its constants.
    std::uint64_t seen = 0;         // The changes that `values` has.
};

// A program as the renderers know it. Its name is the general one's.
struct ProgramInfo {
    std::vector<Uniform> uniforms;  // In the order of their offsets and their places.
    std::vector<std::byte> values;  // What the renderers want for them.
    std::uint64_t changes = 0;      // How many there were.
    std::size_t key = 0;            // Stands for its text.
    unsigned clip_distances = 0;    // How many planes its vertex shader cuts at.
    std::string vertex;             // Its text, when it has modes.
    std::string fragment;           // The same.
    std::vector<int> modes;         // The values of its modes, in the uniforms' order.
    bool modes_changed = false;     // Whether `drawn` may be another one now.
    Executable general;             // Reads its modes as constants.
    std::map<std::vector<int>, Executable> exact;  // By the values of the modes.
    Executable* drawn = nullptr;                   // The one that draws; null for the general one.
};

}  // namespace openrac::renderer::gpu::opengl
