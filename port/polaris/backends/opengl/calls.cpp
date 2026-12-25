// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Loads OpenGL's functions from the current context (calls.h).

#include "polaris/backends/opengl/calls.h"

#include <string>

namespace openrac::renderer::gpu::opengl {
namespace {

// Loads the function `name` into `call`, or adds the name to `missing`.
template <typename Call>
void load_one(Loader load, const char* name, Call& call, std::string& missing) {
    // A function pointer converts to any other and back, which is what every loader relies on.
    call = reinterpret_cast<Call>(load(name));

    // The context does not have it.
    if (call == nullptr) {
        missing.append(name).append(" ");
    }
}

}  // namespace

std::string load_required(Loader load, Calls& calls) {
    std::string missing;

    // NOLINTBEGIN(bugprone-macro-parentheses): `name` becomes a string and a member's name
#define OPENRAC_OPENGL_LOAD(ret, name, params) load_one(load, "gl" #name, calls.name, missing);
    OPENRAC_OPENGL_REQUIRED(OPENRAC_OPENGL_LOAD)
#undef OPENRAC_OPENGL_LOAD
    // NOLINTEND(bugprone-macro-parentheses)

    return missing;
}

}  // namespace openrac::renderer::gpu::opengl
