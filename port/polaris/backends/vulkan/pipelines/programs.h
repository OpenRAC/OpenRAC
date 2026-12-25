// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The backend's shaders and programs, and their uniforms (gpu::Program and the internal copies).

#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <volk.h>

namespace openrac::vk::detail {

struct Program;

// Creates a stage from its GLSL; the link compiles it.
unsigned create_shader(VkShaderStageFlagBits stage, std::string_view text);

// Checks one stage and keeps what it says of it (Shader::log).
void compile_shader(unsigned name);

// Releases the stage text after its owning program has linked.
void delete_shader(unsigned name);

// Creates an owned program before attaching its stages.
unsigned create_program();

// Associates an existing stage with the program that will link it.
void attach_shader(unsigned program, unsigned shader);

// Builds the executable only after every driver prerequisite succeeds.
void link_program(unsigned name);

// Retires linked resources after the frames that can reference them.
void delete_program(unsigned name);

// Selects the program that subsequent draws and uniform writes consume.
void use_program(unsigned name);

// Encodes the reflected uniform and array element in a location.
int uniform_location(unsigned program, const char* name);

// Writes `bytes` at offset `to` of `p`'s uniforms, which has room for them; the same bytes as
// before cost nothing.
void write_constants(Program& p, std::size_t to, std::span<const std::byte> bytes);

// Sets the uniform at `location` of `p` (uniform_location) to `values`: one value, or an
// array's elements one after another from there on. A sampler takes its texture unit. Nothing
// happens at -1.
void set_uniform(Program& p, int location, std::span<const std::byte> values);

}  // namespace openrac::vk::detail
