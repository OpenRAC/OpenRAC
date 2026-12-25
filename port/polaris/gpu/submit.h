// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The draws and the compute work of a record() callback, with what is set at that moment: the
// program (Shader::use), its values, the inputs, the state and the target.

#pragma once

#include <cstdint>

#include "polaris/gpu/buffer.h"
#include "polaris/gpu/topology.h"

namespace openrac::renderer::gpu {

// Draws `count` vertices from `first` on, `instances` times.
void draw_vertices(Topology topology, unsigned first, unsigned count, unsigned instances = 1);

// Draws the full-screen triangle, whose shader works the corners out.
void draw_screen();

// Draws triangles from `count` indices from the `first` on, `instances` times.
void draw_indices(
    unsigned first, unsigned count, IndexType type = IndexType::Bits32, unsigned instances = 1
);

// Runs the compute program in use on `x` by `y` by `z` groups.
void dispatch(unsigned x, unsigned y = 1, unsigned z = 1);

// Makes what compute work wrote so far seen by the work that follows.
void finish_writes();

// When a program is drawn.
enum class ProgramUse : std::uint8_t {
    Always,
    Enhanced,  // Only with Enhanced graphics on.
};

// Whether the programs of ProgramUse::Enhanced are finished ahead too, those built already and
// those to come; off at first. Without it a player of the Classic graphics waits for shaders that
// are never drawn.
void prepare_enhanced(bool on);

// How much prepare_draws() waits for.
enum class Prepare : std::uint8_t {
    Drawable,    // What a draw needs to go without a stop.
    Everything,  // Also the driver's best version of it, which it could make behind the game.
};

// Lets the driver finish the programs for the ways in which earlier runs drew them, so that the
// game does not stop for it later. A level's load calls it until it is done: each call goes on for
// about `seconds` and returns the share done, 1 for all of it.
[[nodiscard]] float prepare_draws(double seconds, Prepare wanted);

// Whether this machine never made what the project's own runs drew with: on a first run, or after
// a change of the driver.
[[nodiscard]] bool wants_programs();

// Tells the driver that all of it is made.
void programs_made();

}  // namespace openrac::renderer::gpu
