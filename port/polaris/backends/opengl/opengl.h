// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The OpenGL backend of polaris/gpu, for devices without a usable Vulkan 1.1: OpenGL ES 3.2 on
// Android, OpenGL 4.1 core on Windows and Linux. It draws the Classic picture. Only the window
// includes this header; it makes the context (platform/window.cpp).

#pragma once

#include <filesystem>
#include <string>

namespace openrac::renderer::gpu::opengl {

// Returns the function `name` of the current context, or null.
using Loader = void (*(*)(const char* name))();

// Makes the current OpenGL context what polaris/gpu draws with. Built programs are kept in the
// folder `programs` for the next run; empty keeps none. False, with `error` set, when the context
// lacks something the renderers need. The calling thread must keep the context.
[[nodiscard]] bool open(Loader load, const std::filesystem::path& programs, std::string& error);

// Lets go of the context, which must still be current. Does nothing when none is open.
void close();

}  // namespace openrac::renderer::gpu::opengl
