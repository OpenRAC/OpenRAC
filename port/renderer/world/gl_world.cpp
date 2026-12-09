// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The world renderers' GL loader (gl_world.h): their function pointers, filled by load() from the
// context's loader as renderer/gl/gl.cpp does.

#include "renderer/world/gl_world.h"

namespace openrac::renderer::world::gl {

// Defines each function pointer declared in gl_world.h, empty until load() fills it.
// NOLINTBEGIN(readability-identifier-naming, cppcoreguidelines-avoid-non-const-global-variables): GL's own function names, filled by load()
#define OPENRAC_WORLD_GL_DEFINE(ret, name, params) PFN_##name name = nullptr;
OPENRAC_WORLD_GL_FUNCTIONS(OPENRAC_WORLD_GL_DEFINE)
#undef OPENRAC_WORLD_GL_DEFINE

// NOLINTEND(readability-identifier-naming, cppcoreguidelines-avoid-non-const-global-variables)

namespace {

// What load() found, kept for loaded().
struct LoadState {
    bool loaded = false;  // True once load() has succeeded.
};

// Returns the loader's state.
LoadState& load_state() {
    static LoadState state;

    return state;
}

}  // namespace

bool load(GetProcAddress get, std::string& missing) {
    missing.clear();
    // As renderer/gl/gl.cpp: a void (*)() converts to any other function pointer.
    // NOLINTBEGIN(bugprone-macro-parentheses): `name` is spliced into identifiers and a string
#define OPENRAC_WORLD_GL_LOAD(ret, name, params)                                                   \
    name = reinterpret_cast<PFN_##name>(get(#name));                                               \
    if (name == nullptr) {                                                                         \
        missing += missing.empty() ? #name : " " #name;                                            \
    }
    OPENRAC_WORLD_GL_FUNCTIONS(OPENRAC_WORLD_GL_LOAD)
#undef OPENRAC_WORLD_GL_LOAD
    // NOLINTEND(bugprone-macro-parentheses)
    load_state().loaded = missing.empty() && openrac::gl::loaded();

    return load_state().loaded;
}

bool loaded() {
    return load_state().loaded;
}

}  // namespace openrac::renderer::world::gl
