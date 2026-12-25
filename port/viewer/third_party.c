/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The implementations of the viewer's single-header libraries, compiled once
 * here with warnings off (port/cmake/Window.cmake): cgltf (MIT, Johannes
 * Kuhlmann) reads glTF; stb_image and stb_image_write (MIT or public domain,
 * Sean Barrett) read and write PNG (stb_image also reads a texture pack's animated
 * GIFs, polaris/assets/textures/texture_pack.h, and the JPEG of
 * game/common/frontend/prepare_draws.cpp), and stb_vorbis (the same) decodes the mods'
 * .ogg sounds (game/common/frontend/mod_media.cpp). Both are fetched by CMake at pinned
 * versions (port/cmake/Dependencies.cmake); neither is in the repository. */

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_JPEG
#include <stb_image.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <stb_vorbis.c>
