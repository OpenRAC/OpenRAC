// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// OpenGL programs kept as the driver's own binaries (glGetProgramBinary), so that a program built
// again from the same sources is loaded rather than compiled: each level's renderers build the same
// programs again when the level loads, and each run builds them all at its first level. The
// compile, half a second and more on some drivers, held the frame then.
//
// Kept in memory for the run, and in files for later runs: common/cache_folder.h's folder,
// gl_programs, a folder per driver (its vendor, renderer and version) and a file per program,
// named by a hash of its sources. A program loaded from a binary is the program the driver built
// from those sources (the binary is its own output), so nothing drawn changes. The driver checks a
// binary as it takes it: one it refuses (a driver updated under the same version, a damaged file)
// is forgotten, and the program is compiled and kept again. Files nobody loaded for 30 days go.
//
// Some drivers take as long over a binary as over a compile (50 to 80 ms each on AMD's, three
// seconds for a level's programs). So a program a level lets go of is not deleted but parked, its
// uniforms back at zero, and the next level's build of the same sources takes it as it is.
//
// OpenGL and OpenGL ES with at least one binary format; the Vulkan backend keeps its own SPIR-V
// and pipeline caches. OPENRAC_GL_PROGRAM_CACHE names another folder, or off for none at all.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

#include "renderer/gl/gl.h"

namespace openrac::renderer::shader_variants {
// The variant tracker of one GL context (shader_variants.h).
class Context;
}  // namespace openrac::renderer::shader_variants

namespace openrac::renderer::program_cache {

// The key of a program made of these final stage sources (as handed to glShaderSource).
struct Key {
    std::uint64_t name = 0;   // Names the file.
    std::uint64_t check = 0;  // A second hash, compared on loading.
};

// Returns the key of the program linked from `vertex` and `fragment`.
Key key(std::string_view vertex, std::string_view fragment);

// True when programs are kept: a GL context with binary formats, and the cache not turned off.
bool enabled();

// Returns a linked program of `key`'s sources, its uniforms at zero: a parked one, else a new one
// loaded from the binary kept under `key`. 0 when there is neither, or the driver refused the
// binary (which forgets it).
gl::GLuint load(const Key& key);

// Keeps `program`, which its owner is done with, for the next load() of the same sources. False
// when it cannot be kept (made without this cache, or too many kept already): the caller deletes
// it.
bool park(gl::GLuint program);

// Asks the driver to keep the program's binary retrievable. Call it before glLinkProgram.
void prepare(gl::GLuint program);

// Keeps linked `program`'s binary under `key`, in memory and in its file.
void store(const Key& key, gl::GLuint program);

// What load() and store() did since the start (the tests, and the log at the first level).
struct Counts {
    int reused = 0;    // Parked programs taken again.
    int loaded = 0;    // Programs made from a binary.
    int compiled = 0;  // Binaries kept after a compile.
    int refused = 0;   // Binaries the driver did not take.
};

// Returns the counts since the start or the last reset().
Counts counts();

// Forgets the binaries kept in memory and the driver they belong to, and reads the environment
// again: a test that changes OPENRAC_GL_PROGRAM_CACHE, or a context of another driver.
void reset();

// Owns logical program tracking for this GL context; cache resets preserve its live programs.
shader_variants::Context& variant_context();

// Loads bounded exact feature sets observed for these sources on this driver.
std::vector<std::vector<int>> feature_sets(const Key& key, std::size_t modes);

// Records one observed set beside the driver's program binaries for the next level or run.
void note_feature_set(const Key& key, const std::vector<int>& values);

}  // namespace openrac::renderer::program_cache
