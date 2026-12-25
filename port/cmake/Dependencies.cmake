# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# The third-party libraries of the programs that open a window. Each is used
# from the system when it is installed there, and otherwise fetched by CMake
# at a pinned release, so a fresh checkout builds with nothing but a compiler.
# Nothing is vendored in the repository.
#
#   SDL3      window, Vulkan surface, input, audio (zlib license)
#   cgltf     glTF 2.0 reader, for the level viewer (MIT)
#   stb       stb_image and stb_image_write, for the viewer's PNGs (MIT or public domain)
#   xxHash    PCSX2 texture replacement keys (BSD-2-Clause)
#   nanosvg   the on-screen pad's SVG icons (zlib)
#   ThorVG    texture packs' SVGs: blur, text, embedded pictures (MIT)
#   Basis Universal  texture packs' KTX2 pictures: its transcoder and Zstandard decoder (Apache-2.0)
#   Dear ImGui  the games' debug overlay (MIT)
#
# To build without network access, point CMake at local clones:
#   -DFETCHCONTENT_SOURCE_DIR_SDL3=... -DFETCHCONTENT_SOURCE_DIR_CGLTF=...
#   -DFETCHCONTENT_SOURCE_DIR_STB=... -DFETCHCONTENT_SOURCE_DIR_IMGUI=...
#   -DFETCHCONTENT_SOURCE_DIR_NANOSVG=... -DFETCHCONTENT_SOURCE_DIR_BASIS_UNIVERSAL=...
#   -DFETCHCONTENT_SOURCE_DIR_THORVG=...

include_guard(GLOBAL)
include(FetchContent)

# SYSTEM keeps the port's warnings off a fetched library's headers (CMake 3.25 and later);
# EXCLUDE_FROM_ALL builds only the parts the port links (3.28). For SDL, glslang and SPIRV-Tools,
# also when SDL itself comes from the system.
set(openrac_fetch_options)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
  list(APPEND openrac_fetch_options SYSTEM)
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
  list(APPEND openrac_fetch_options EXCLUDE_FROM_ALL)
endif()

# ---- SDL3 ----
# A system SDL3 is used as it is (shared or static). A fetched one is built
# static, without its test library, tests, examples or install rules: the
# port links it into each program and ships no SDL of its own.
# OPENRAC_STATIC_SDL (the `standalone` preset): never the system's, so that the program an
# installer carries needs no SDL on the player's machine.
option(OPENRAC_STATIC_SDL "Build SDL3 into the programs even when the system has one" OFF)
if(NOT OPENRAC_STATIC_SDL)
  find_package(SDL3 CONFIG QUIET)
endif()
if(SDL3_FOUND)
  message(STATUS "SDL3: system (${SDL3_VERSION})")
else()
  # Desktop: SDL 3.4, whose HIDAPI drivers read the Steam Controllers (the 2015 one and the 2026
  # one, "Triton") themselves, without Steam Input. Android stays on 3.2: its Java side
  # (GameActivity overrides SDLActivity) was made against that one.
  if(ANDROID)
    set(openrac_sdl_tag release-3.2.24)
  else()
    set(openrac_sdl_tag release-3.4.18)
  endif()
  message(STATUS "SDL3: not installed; fetching ${openrac_sdl_tag}")
  # Android: libSDL3.so, which SDL's activity loads before the game (SDLActivity.getLibraries) and
  # whose Java side (tools/build_android.py copies it from this checkout of SDL) calls into it.
  if(ANDROID)
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  else()
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
  endif()
  if(OPENRAC_IOS)
    # iOS uses Apple's GameController backend; camera capture and raw Bluetooth HID
    # are unused and would make the Store binary reference protected user APIs.
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
  endif()
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  # SDL 3.4 stops at a missing X11 extension, and none of them is needed to play: a machine
  # without one's headers builds without it rather than not at all (a player's own build).
  if(UNIX AND NOT APPLE AND NOT ANDROID)
    foreach(extension
            XCURSOR:Xcursor/Xcursor.h XDBE:extensions/Xdbe.h XFIXES:extensions/Xfixes.h
            XINPUT:extensions/XInput2.h XRANDR:extensions/Xrandr.h XSCRNSAVER:extensions/scrnsaver.h
            XSHAPE:extensions/shape.h XSYNC:extensions/sync.h XTEST:extensions/XTest.h)
      string(REPLACE ":" ";" extension "${extension}")
      list(GET extension 0 name)
      list(GET extension 1 header)
      find_file(OPENRAC_${name}_HEADER NAMES X11/${header})
      if(NOT OPENRAC_${name}_HEADER)
        message(STATUS "SDL3: without ${name}: no X11/${header}")
        set(SDL_X11_${name} OFF CACHE BOOL "" FORCE)
      endif()
    endforeach()
    # SDL's own iconv is enough for the port. A system one outside libc (libiconv.so in a pixi
    # env) would be a library players do not have.
    set(SDL_SYSTEM_ICONV OFF CACHE BOOL "" FORCE)
  endif()
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG ${openrac_sdl_tag}
    GIT_SHALLOW TRUE
    ${openrac_fetch_options}
  )
  FetchContent_MakeAvailable(SDL3)
endif()

# One name for either kind, so the port's targets need not care.
if(NOT TARGET openrac_sdl3)
  add_library(openrac_sdl3 INTERFACE)
  if(TARGET SDL3::SDL3)
    target_link_libraries(openrac_sdl3 INTERFACE SDL3::SDL3)
  elseif(TARGET SDL3::SDL3-static)
    target_link_libraries(openrac_sdl3 INTERFACE SDL3::SDL3-static)
  else()
    message(FATAL_ERROR "SDL3 provides neither SDL3::SDL3 nor SDL3::SDL3-static")
  endif()
endif()

# ---- cgltf and stb: single headers, read by the viewer ----
# Both repositories are headers with no build of their own; each becomes an
# interface target whose headers are SYSTEM, so the port's warnings do not
# apply to them. Their implementations are compiled once, in
# viewer/third_party.c, with warnings off.
FetchContent_Declare(cgltf
  GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
  GIT_TAG v1.15
  GIT_SHALLOW TRUE
)
# stb has no releases; a commit is pinned (2026-08-01, stb_image 2.30).
FetchContent_Declare(stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG 2c980bb59875b0d32144a71867fbdebb2f77cd20
)
# Neither has a CMakeLists.txt at its top, so this only downloads them.
FetchContent_MakeAvailable(cgltf stb)

# PCSX2 names its texture replacements with XXH3. Only the portable header is needed.
FetchContent_Declare(openrac_xxhash
  URL https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.2.tar.gz)
FetchContent_MakeAvailable(openrac_xxhash)

# nanosvg (zlib): the on-screen pad's icons are SVG (game/common/touch/icons/, and a mod's own),
# drawn into a texture when the pad first shows (polaris/features/ui/touch_icons.cpp). A commit is pinned
# (2026-07-10); it has no releases. Its implementation is compiled in openrac_nanosvg, below.
# Patched so a group's opacity multiplies its children's own (a layer at 20% in Inkscape makes all
# of it 20%, also objects that say opacity:1).
FetchContent_Declare(nanosvg
  GIT_REPOSITORY https://github.com/memononen/nanosvg.git
  GIT_TAG 239e102ec2c691f2902e20ace2ed36ee4a35cfe6
  # LF on every system, so the LF patch applies (port/cmake/.gitattributes).
  GIT_CONFIG core.autocrlf=false
  PATCH_COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=<SOURCE_DIR>
    -P "${CMAKE_CURRENT_LIST_DIR}/PatchNanosvg.cmake"
  SOURCE_SUBDIR openrac-download-only
)
FetchContent_MakeAvailable(nanosvg)
if(NOT TARGET openrac_nanosvg)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/nanosvg.c"
    CONTENT "// Generated by port/cmake/Dependencies.cmake: nanosvg's implementation, once.\n#include <math.h>\n#include <stdio.h>\n#include <string.h>\n#include <stdlib.h>\n#define NANOSVG_IMPLEMENTATION\n#include \"nanosvg.h\"\n#define NANOSVGRAST_IMPLEMENTATION\n#include \"nanosvgrast.h\"\n"
    @ONLY)
  add_library(openrac_nanosvg STATIC "${CMAKE_CURRENT_BINARY_DIR}/generated/nanosvg.c")
  target_include_directories(openrac_nanosvg SYSTEM PUBLIC "${nanosvg_SOURCE_DIR}/src")
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(openrac_nanosvg PRIVATE /w)
  else()
    target_compile_options(openrac_nanosvg PRIVATE -w)
  endif()
  if(UNIX)
    target_link_libraries(openrac_nanosvg PRIVATE m)
  endif()
endif()

# ThorVG (MIT): texture packs' SVGs (polaris/assets/textures/pack_pictures.cpp). nanosvg draws no blur,
# text or embedded pictures; ThorVG draws all three. Release 1.1.4 is pinned. Only its CPU
# renderer and the SVG, PNG, JPEG and font readers are built, in openrac_thorvg, without SIMD or
# worker threads, so a pack draws the same everywhere. Without file access (no
# THORVG_FILE_IO_SUPPORT) an SVG cannot read other files. Patched so an image or text with
# display:none is hidden (Inkscape keeps hidden reference pictures so).
FetchContent_Declare(thorvg
  GIT_REPOSITORY https://github.com/thorvg/thorvg.git
  GIT_TAG 47658a80842f3b3182aded036190edf459beabe7  # v1.1.4
  PATCH_COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=<SOURCE_DIR>
    -DPATCH=${CMAKE_CURRENT_LIST_DIR}/thorvg-display-none.patch
    -P "${CMAKE_CURRENT_LIST_DIR}/PatchThorvg.cmake"
  SOURCE_SUBDIR openrac-download-only
)
FetchContent_MakeAvailable(thorvg)
if(NOT TARGET openrac_thorvg)
  set(tvg "${thorvg_SOURCE_DIR}/src")
  set(tvg_dirs common renderer renderer/cpu_engine modules/raw modules/svg modules/png/static
               modules/jpg/static modules/sfnt)
  set(tvg_sources "")
  set(tvg_includes "${CMAKE_CURRENT_BINARY_DIR}/generated/thorvg")
  foreach(dir IN LISTS tvg_dirs)
    file(GLOB found "${tvg}/${dir}/*.cpp")
    list(APPEND tvg_sources ${found})
    list(APPEND tvg_includes "${tvg}/${dir}")
  endforeach()
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/thorvg/config.h"
    CONTENT "// Generated by port/cmake/Dependencies.cmake: ThorVG's build options.\n#define THORVG_VERSION_STRING \"1.1.4\"\n#define THORVG_CPU_ENGINE_SUPPORT 1\n#define THORVG_SVG_LOADER_SUPPORT 1\n#define THORVG_PNG_LOADER_SUPPORT 1\n#define THORVG_JPG_LOADER_SUPPORT 1\n#define THORVG_SFNT_LOADER_SUPPORT 1\n#define THORVG_TTF_LOADER_SUPPORT 1\n#define THORVG_OTF_LOADER_SUPPORT 1\n"
    @ONLY)
  add_library(openrac_thorvg STATIC ${tvg_sources})
  target_include_directories(openrac_thorvg SYSTEM PUBLIC "${thorvg_SOURCE_DIR}/inc")
  target_include_directories(openrac_thorvg PRIVATE ${tvg_includes})
  target_compile_definitions(openrac_thorvg PUBLIC TVG_STATIC)
  if(WIN32)
    target_compile_definitions(openrac_thorvg PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  endif()
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(openrac_thorvg PRIVATE /w)
  else()
    target_compile_options(openrac_thorvg PRIVATE -w)
  endif()
  configure_file("${thorvg_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/thorvg/LICENSE" COPYONLY)
endif()

# Basis Universal (Apache-2.0): texture packs' KTX2 pictures (polaris/assets/textures/pack_pictures.h).
# A pack in UASTC or ETC1S works on every GPU, so the port reads those and plain RGBA8 only. Only
# its transcoder is compiled, in openrac_basisu; the encoder and its CMakeLists.txt are left out. The
# Zstandard 1.5.7 it ships is compiled as openrac_zstd_decoder, which the shader package reads with
# too, and as openrac_zstd, the whole library, for the build's tools. Release 2.50 is pinned.
FetchContent_Declare(basis_universal
  GIT_REPOSITORY https://github.com/BinomialLLC/basis_universal.git
  GIT_TAG 9bebe16726b3a61c8c213eeee3b7cffb462ef34e
  SOURCE_SUBDIR openrac-download-only
)
FetchContent_MakeAvailable(basis_universal)
if(NOT TARGET openrac_basisu)
  add_library(openrac_zstd_decoder STATIC "${basis_universal_SOURCE_DIR}/zstd/zstddeclib.c")
  target_include_directories(openrac_zstd_decoder SYSTEM PUBLIC "${basis_universal_SOURCE_DIR}/zstd")
  # The whole library has the decoder's functions too. Naming the decoder as its dependency puts it
  # first on the link line, so a tool that links both takes them all from it.
  add_library(openrac_zstd STATIC "${basis_universal_SOURCE_DIR}/zstd/zstd.c")
  target_link_libraries(openrac_zstd PUBLIC openrac_zstd_decoder)
  add_library(openrac_basisu STATIC
    "${basis_universal_SOURCE_DIR}/transcoder/basisu_transcoder.cpp")
  target_link_libraries(openrac_basisu PUBLIC openrac_zstd_decoder)
  target_include_directories(openrac_basisu SYSTEM PUBLIC
    "${basis_universal_SOURCE_DIR}/transcoder")
  target_compile_definitions(openrac_basisu PUBLIC BASISD_SUPPORT_KTX2=1 BASISD_SUPPORT_KTX2_ZSTD=1)
  # Apache-2.0 asks for its licence beside the program; Zstandard's (BSD) comes with it.
  configure_file("${basis_universal_SOURCE_DIR}/LICENSE"
    "${CMAKE_BINARY_DIR}/licenses/basis_universal/LICENSE" COPYONLY)
  configure_file("${basis_universal_SOURCE_DIR}/zstd/LICENSE"
    "${CMAKE_BINARY_DIR}/licenses/zstd/LICENSE" COPYONLY)
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(openrac_basisu PRIVATE /w)
    target_compile_options(openrac_zstd PRIVATE /w)
    target_compile_options(openrac_zstd_decoder PRIVATE /w)
  else()
    target_compile_options(openrac_basisu PRIVATE -w)
    target_compile_options(openrac_zstd PRIVATE -w)
    target_compile_options(openrac_zstd_decoder PRIVATE -w)
  endif()
endif()

if(NOT TARGET openrac_cgltf)
  add_library(openrac_cgltf INTERFACE)
  target_include_directories(openrac_cgltf SYSTEM INTERFACE "${cgltf_SOURCE_DIR}")
  add_library(openrac_stb INTERFACE)
  target_include_directories(openrac_stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")
endif()

# ---- Dear ImGui: the debug overlay of the games (game/common/debug_overlay.cpp) ----
# The core and SDL3 input backend are built here. OpenRAC records the draw data
# through its own renderer.
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.91.9b
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

if(NOT TARGET openrac_imgui)
  add_library(openrac_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
  )
  target_include_directories(openrac_imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
  target_link_libraries(openrac_imgui PUBLIC openrac_sdl3)
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(openrac_imgui PRIVATE /w)
  else()
    target_compile_options(openrac_imgui PRIVATE -w)
  endif()
endif()

# ---- Vulkan: what the renderer draws with (polaris/backends/vulkan/vk.h) ----
# Vulkan-Headers (Apache-2.0 or MIT), volk (MIT: the loader, opened at run time, so a machine
# without Vulkan gets a message and not a loader error), the Vulkan Memory Allocator (MIT) and glslang
# (BSD-3-Clause and others: the GLSL compiler, built without its optimiser, HLSL or programs).
# Apple's systems have no Vulkan of their own: there it runs on MoltenVK (Apache-2.0, Vulkan on
# Metal), which each game's application bundle carries (cmake/MacApp.cmake, below).
if(NOT TARGET openrac_vulkan)
  FetchContent_Declare(vulkan_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG vulkan-sdk-1.4.350.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR openrac-download-only
  )
  FetchContent_Declare(volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG vulkan-sdk-1.4.350.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR openrac-download-only
  )
  FetchContent_Declare(vma
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG v3.5.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR openrac-download-only
  )
  # Pool temporary SPIR-V operands in the compiler's existing per-translation arena.
  FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG vulkan-sdk-1.4.350.1
    GIT_SHALLOW TRUE
    PATCH_COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=<SOURCE_DIR>
      -P "${CMAKE_CURRENT_LIST_DIR}/PatchGlslang.cmake"
    ${openrac_fetch_options}
  )
  # The first three are only downloaded (SOURCE_SUBDIR names no directory): their headers and
  # volk's one source are compiled below.
  FetchContent_MakeAvailable(vulkan_headers volk vma)
  # Revisions from glslang's known_good.json; the optimizer preserves its SPIR-V dialect.
  FetchContent_Declare(spirv_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
    GIT_TAG 1a22b167081842915a1c78a0b5b5a353a23284aa
    SOURCE_SUBDIR openrac-download-only)
  FetchContent_Declare(spirv_tools
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Tools.git
    GIT_TAG 2ec8457ab33d539b6f1fecc998360c0b8b05ed4f
    ${openrac_fetch_options})
  FetchContent_MakeAvailable(spirv_headers)
  set(SPIRV-Headers_SOURCE_DIR "${spirv_headers_SOURCE_DIR}")
  set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
  set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
  set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
  set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
  # Optimization runs explicitly with performance passes after GLSL translation.
  set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
  set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
  set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
  set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
  set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
  set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(ENABLE_CTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
  set(openrac_shared_libs ${BUILD_SHARED_LIBS})
  set(BUILD_SHARED_LIBS OFF)
  FetchContent_MakeAvailable(spirv_tools)
  FetchContent_MakeAvailable(glslang)
  set(BUILD_SHARED_LIBS ${openrac_shared_libs})

  add_library(openrac_vulkan STATIC "${volk_SOURCE_DIR}/volk.c")
  target_sources(openrac_vulkan PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../polaris/backends/vulkan/commands/native_command_encoder.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../polaris/backends/vulkan/commands/graph_queue.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../polaris/backends/vulkan/graph/graph_state_translation.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../polaris/backends/vulkan/graph/graph_buffer_execution.cpp")
  target_include_directories(openrac_vulkan SYSTEM PUBLIC
    "${vulkan_headers_SOURCE_DIR}/include" "${volk_SOURCE_DIR}" "${vma_SOURCE_DIR}/include")
  target_compile_definitions(openrac_vulkan PUBLIC VK_NO_PROTOTYPES)
  if(ANDROID)
    target_compile_definitions(openrac_vulkan PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
  endif()
  target_link_libraries(openrac_vulkan PUBLIC ${CMAKE_DL_LIBS})
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(openrac_vulkan PRIVATE /w)
  else()
    target_compile_options(openrac_vulkan PRIVATE -w)
  endif()
  add_library(openrac_glslang INTERFACE)
  target_link_libraries(openrac_glslang INTERFACE glslang SPIRV glslang-default-resource-limits)

  # macOS: MoltenVK's library, copied into each application bundle's Contents/Frameworks, where
  # the window opens it (platform/window.cpp): a player needs nothing installed. pixi's, Homebrew's
  # (brew install molten-vk) or the Vulkan SDK's. Without it the game needs a
  # system's Vulkan loader.
  if(APPLE AND NOT OPENRAC_IOS)
    find_library(OPENRAC_MOLTENVK_LIBRARY NAMES libMoltenVK.dylib MoltenVK
      HINTS "$ENV{CONDA_PREFIX}/lib" "$ENV{VULKAN_SDK}/lib" /opt/homebrew/opt/molten-vk/lib
            /opt/homebrew/lib /usr/local/lib
      NO_CMAKE_SYSTEM_PATH
      DOC "libMoltenVK.dylib, carried in the games' application bundles")
    if(OPENRAC_MOLTENVK_LIBRARY MATCHES "\\.dylib$")
      # Its license beside it (Homebrew's keg, the SDK's tree), carried with it.
      get_filename_component(openrac_moltenvk_real "${OPENRAC_MOLTENVK_LIBRARY}" REALPATH)
      get_filename_component(openrac_moltenvk_dir "${openrac_moltenvk_real}" DIRECTORY)
      find_file(OPENRAC_MOLTENVK_LICENSE NAMES LICENSE LICENSE.txt
        PATHS "${openrac_moltenvk_dir}/.." "${openrac_moltenvk_dir}/../share/doc/MoltenVK"
        NO_DEFAULT_PATH DOC "MoltenVK's license, carried with its library")
      message(STATUS "MoltenVK: ${openrac_moltenvk_real}")
    else()
      message(WARNING "No libMoltenVK.dylib (brew install molten-vk): the games' bundles carry no "
                      "Vulkan driver, and the games need one installed")
    endif()
  endif()
endif()
