// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Opening a glTF file for the scene's readers: the level's models (load_model) and the mods' prop
// rigs (load_prop_rig).

#pragma once

#include <string>

struct cgltf_data;

namespace openrac::scene {

// Returns the glTF file `name` parsed with its buffers loaded and validated, or null with `error`
// set when it cannot be read or is not valid. The caller frees it with cgltf_free.
cgltf_data* open_gltf(const std::string& name, std::string& error);

}  // namespace openrac::scene
