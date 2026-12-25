// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the debug overlay shows of the device, the textures and the programs. This folder keeps the
// counts as it makes, frees and draws; each costs an add. Only the render thread uses them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::renderer::gpu::stats {

// The textures alive, those of framebuffers included, and the bytes of their pixels: what was asked
// for, not what the driver set aside.
struct Textures {
    std::size_t count = 0;
    std::uint64_t bytes = 0;
};

[[nodiscard]] Textures textures();

// A program as the overlay lists it.
struct Program {
    unsigned id = 0;
    std::string name;           // The one it was built with.
    std::string vertex_file;    // Under port/; empty when the source is no built-in file.
    std::string fragment_file;  // The same for the fragment shader.
    std::uint64_t binds = 0;    // How often a draw changed to it since reset_binds().
    std::uint64_t binds_total = 0;
};

// Returns the programs alive, in the order of their ids.
[[nodiscard]] std::vector<Program> programs();

// Sets every program's `binds` back to 0.
void reset_binds();

// Returns why programs did not build, oldest first and at most 32.
[[nodiscard]] const std::vector<std::string>& failures();

// ---- Called by polaris/gpu and Shader ----

// Texture `texture` now takes `bytes`; 0 frees it.
void size_texture(unsigned texture, std::uint64_t bytes);

// `bytes` of pixels, or of a buffer, went to the device.
void count_upload(std::uint64_t bytes);
void count_buffer_upload(std::uint64_t bytes);

// Program `program` was made from these sources, freed, or did not build.
void add_program(
    unsigned program, std::string_view name, std::string_view vertex, std::string_view fragment
);
void remove_program(unsigned program);
void add_failure(std::string text);

// The draws that follow use `program`.
void count_bind(unsigned program);

// The draws that follow go to another framebuffer.
void count_target();

// A draw of `triangles`.
void count_draw(std::uint64_t triangles);

}  // namespace openrac::renderer::gpu::stats
