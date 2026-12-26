# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# The native PC port (README.md). Configure from this directory:
#
#   cmake --preset release && cmake --build --preset release && ctest --preset release
#
# The game programs (openrac-rac1-pal, one per port/game/<id>) are built from a decompilation's C by
# trespasser; they need Clang (to read that C) and Python 3. The programs
# that open a window need SDL3, found on the system or fetched by CMake.
cmake_minimum_required(VERSION 3.24)
# macOS 12 is the oldest system the port runs on. Set before project(), which reads it; a toolchain
# file (Android's NDK) or a choice made with -D stays.
if(CMAKE_HOST_APPLE AND NOT CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0 CACHE STRING "Oldest macOS the programs run on")
endif()
project(openrac_port LANGUAGES C CXX)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(OPENRAC_IOS ON)
  add_compile_definitions(OPENRAC_IOS=1)
endif()
# macOS: the menu bar's code is Objective-C++ (platform/macos_app.mm), and an SDL3 that is built
# here (Dependencies.cmake) is Objective-C. Enabled here, for every directory below.
if(APPLE)
  enable_language(OBJC OBJCXX)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON) # the guest contract uses GNU statement expressions and cleanup
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No C++ modules here. Without this, C++20 targets (SDL's too) are scanned by a clang-scan-deps
# that may be another clang than the compiler (Windows' system LLVM), which fails.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Programs find the shared libraries built here (libopenrac-shaders) by a path relative to
# themselves, so a copied build folder (an installer's copy) still finds them.
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
# macOS has no $ORIGIN, so CMake writes the build folder's full path there, which no other Mac has.
# @loader_path is the program's own folder, where the copy keeps the libraries
# (tools/check_macos_rpaths.py checks it).
if(APPLE)
  list(APPEND CMAKE_BUILD_RPATH "@loader_path")
endif()
# On Linux the folder is written as RPATH, not RUNPATH: the loader reads RPATH before
# LD_LIBRARY_PATH, so another OpenRAC's libopenrac-shaders on that path is never loaded.
# Android's loader reads RUNPATH only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_link_options("LINKER:--disable-new-dtags")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The port is 64-bit only: game memory is a 4 GB reservation.")
endif()
if(MSVC AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "Build the port with Clang (clang-cl on Windows): the guest contract "
                      "needs __int128 and GNU C extensions that MSVC's C compiler lacks.")
endif()

# macOS: Apple's libc++ before macOS 13.3 has no floating-point std::to_chars, which std::format
# needs. Its availability markup is off and common/apple_to_chars.cpp supplies them, with the rest
# of what that turns on and macOS 12 lacks.
if(APPLE)
  add_compile_definitions(_LIBCPP_DISABLE_AVAILABILITY)
endif()

# Experimental lighting (port/polaris/enhanced) is compiled in and chosen when the game starts: the
# `enhanced_rendering` setting, which the launcher's Mods entry writes, or OPENRAC_ENHANCED=1. Off
# by default, so a build with it draws as one without it until a player turns it on (polaris/core/settings/enhanced_rendering.h).
# OFF leaves it out altogether.
option(OPENRAC_ENHANCED_RENDERING "Compile in the experimental Vulkan lighting and shadows (off at run time by default)" ON)
if(OPENRAC_ENHANCED_RENDERING)
  add_compile_definitions(OPENRAC_ENHANCED_RENDERING=1)
endif()

# The general Object Viewer is ready; additive object-light authoring remains opt-in work in progress.
option(OPENRAC_LIGHT_AUTHORING "Compile experimental object-light authoring and attached light profiles" OFF)
if(OPENRAC_LIGHT_AUTHORING)
  add_compile_definitions(OPENRAC_LIGHT_AUTHORING=1)
endif()

option(OPENRAC_PORT_WINDOW "Build the programs that open a window (needs SDL3)" ON)
option(OPENRAC_GPU_MARKERS "Compile opt-in Vulkan GPU profiler labels" OFF)
option(OPENRAC_PORT_GAMES "Build the games from their decompilations (needs Clang and Python 3)" ON)
option(OPENRAC_PORT_GAMES_IN_ALL "Build the games' programs with the default target, not only when named" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(BuildMemory)
if("$ENV{OPENRAC_CI_DEPENDENCY_SOURCES}" STREQUAL "1")
  include(CiDependencySources)
endif()
include(Warnings)
include(Tests)
include(FastBuild)
include(Optimize)
# Windows: version resources on the shipped programs and libraries.
if(WIN32)
  enable_language(RC)
  # The port uses standard C and POSIX names on every platform. The Microsoft
  # CRT marks these as deprecated in favour of its own _s and _ names.
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
endif()
include(WindowsVersionInfo)
# Android (the android-arm64 preset, the NDK's toolchain file): docs/port/ANDROID.md.
if(ANDROID)
  include(Android)
endif()

enable_testing()

openrac_add_c_test(rac1_hud_panels INCLUDES tests/hud_panels_stub)

# ---- common: the log, crash reports, JSON, PS2 float arithmetic, helpers; no dependencies ----
# OpenRAC's version and the checkout's commit (common/build_info.h), written at every build and
# replaced only when they change (cmake/BuildInfo.cmake).
set(OPENRAC_BUILD_INFO "${CMAKE_BINARY_DIR}/generated/build_info.cpp")
add_custom_target(openrac_build_info
  COMMAND "${CMAKE_COMMAND}" "-DREPO=${PROJECT_SOURCE_DIR}/.." "-DOUT=${OPENRAC_BUILD_INFO}"
          -P "${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake"
  BYPRODUCTS "${OPENRAC_BUILD_INFO}"
  COMMENT "OpenRAC's version and commit"
  VERBATIM)
add_library(openrac_common STATIC
  common/breadcrumbs.cpp
  common/cache_file.cpp
  common/cache_folder.cpp
  common/crash.cpp
  common/crash_symbols.cpp
  common/env.cpp
  common/json.cpp
  common/log.cpp
  common/parallel.cpp
  common/perf_capture.cpp
  common/jpeg_text.cpp
  common/png_text.cpp
  common/precise_wait.cpp
  common/profiler.cpp
  common/process.cpp
  common/ps2_float.cpp
  common/sampler.cpp
  common/slow_cpu.cpp
  common/staged_file.cpp
  common/stats.cpp
  common/system_info.cpp
  common/wad.cpp
  common/zip_writer.cpp
  "${OPENRAC_BUILD_INFO}"
)
add_dependencies(openrac_common openrac_build_info)
if(APPLE)
  target_sources(openrac_common PRIVATE common/apple_to_chars.cpp)
endif()
target_include_directories(openrac_common PUBLIC .)
include(Tracy)
if(OPENRAC_GPU_MARKERS)
  target_compile_definitions(openrac_common PRIVATE OPENRAC_GPU_MARKERS=1)
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(openrac_common PUBLIC ${CMAKE_DL_LIBS})  # dladdr, for the crash report
  # timer_create (common/sampler.cpp) lives in librt before glibc 2.34.
  include(CheckLibraryExists)
  check_library_exists(rt timer_create "" OPENRAC_HAVE_LIBRT)
  if(OPENRAC_HAVE_LIBRT)
    target_link_libraries(openrac_common PUBLIC rt)
  endif()
endif()
if(ANDROID)
  target_link_libraries(openrac_common PUBLIC openrac_android_compat)  # backtrace below API 33
endif()
openrac_warnings(openrac_common)

openrac_add_test(mod_play_queries INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/include")
# The built-in editor runtime's sums (game/rac1/editor_runtime): cutscene timeline and behaviour presets.
openrac_add_test(editor_runtime_timeline INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/game/rac1/editor_runtime")
openrac_add_test(editor_runtime_presets INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/game/rac1/editor_runtime")
# The built-in editor runtime's cutscene player and behaviours, loaded against a host table of the
# test's own (pins their calls for the refactor).
openrac_add_test(editor_runtime_cutscenes
                 SOURCES tests/editor_runtime_cutscenes_test.cpp game/rac1/editor_runtime/cutscenes.cpp
                         game/rac1/editor_runtime/behaviours.cpp
                         game/rac1/editor_runtime/editor_runtime.cpp
                 INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/game/rac1/editor_runtime"
                          "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/include")
openrac_add_test(log LIBS openrac_common)
if(WIN32 AND CMAKE_BUILD_TYPE MATCHES "^(Debug|RelWithDebInfo)$")
  openrac_add_test(crash_symbols LIBS openrac_common)
  add_dependencies(crash_symbols_test log_test)
endif()
find_package(Threads REQUIRED)
target_link_libraries(openrac_common PUBLIC Threads::Threads)  # common/parallel.cpp
openrac_add_test(breadcrumbs LIBS openrac_common Threads::Threads)
openrac_add_test(breadcrumbs_no_alloc LIBS openrac_common)
openrac_add_test(joining_thread LIBS openrac_common Threads::Threads)
openrac_add_test(env LIBS openrac_common)
openrac_add_test(env_at_exit LIBS openrac_common)
openrac_add_test(stats LIBS openrac_common)
openrac_add_test(perf_capture LIBS openrac_common)
openrac_add_test(zip_writer LIBS openrac_common)
openrac_add_test(png_text LIBS openrac_common)
openrac_add_test(jpeg_text LIBS openrac_common)
openrac_add_test(parallel LIBS openrac_common Threads::Threads)
openrac_add_test(slow_cpu LIBS openrac_common)
openrac_add_test(precise_wait LIBS openrac_common)
openrac_add_test(sampler LIBS openrac_common)
openrac_add_test(staged_file LIBS openrac_common)
openrac_add_test(result INCLUDES .)
openrac_add_test(c_boundary LIBS openrac_common)
openrac_add_test(json LIBS openrac_common)
openrac_add_test(wad LIBS openrac_common)
openrac_add_test(crash_report LIBS openrac_common)

# The multiplayer menus (mpui/README.md) and the servers' descriptions, knowing no game. The games
# reach them through openrac/mp_front.h and openrac/mp_ui.h.
add_library(openrac_mpui STATIC
  mpui/description.cpp
  mpui/front/chrome.cpp
  mpui/front/common.cpp
  mpui/front/front.cpp
  mpui/front/icons.cpp
  mpui/front/painter.cpp
  mpui/front/server_pages.cpp
  mpui/front/text_edit.cpp
  mpui/front/ui.cpp
  mpui/front/screens/clan.cpp
  mpui/front/screens/create.cpp
  mpui/front/screens/find.cpp
  mpui/front/screens/friends.cpp
  mpui/front/screens/lobby.cpp
  mpui/front/screens/online.cpp
  mpui/front/screens/person.cpp
  mpui/front/screens/popups.cpp
  mpui/front/screens/results.cpp
  mpui/front/screens/rules.cpp
  mpui/front/screens/server.cpp
  mpui/front/screens/servers.cpp
  mpui/front/screens/staging.cpp
  mpui/front/screens/loading.cpp
  mpui/front/screens/stats.cpp
)
# The multiplayer's own texts in the games' languages (mpui/words.h).
add_library(openrac_words STATIC mpui/words.cpp mpui/words_table.cpp)
target_include_directories(openrac_words PUBLIC .)
openrac_warnings(openrac_words)
target_link_libraries(openrac_mpui PUBLIC openrac_common openrac_words PRIVATE openrac_nanosvg)
openrac_warnings(openrac_mpui)
openrac_add_test(mpui_words LIBS openrac_words)
openrac_add_test(mpui_description LIBS openrac_mpui)
openrac_add_test(mpui_front LIBS openrac_mpui)
# The C contract the games use (game/common/lib/mp_ui.cpp), on its own.
openrac_add_test(mp_ui SOURCES tests/mp_ui_test.cpp game/common/lib/mp_ui.cpp
                 INCLUDES . game/common/include runtime/include LIBS openrac_mpui)
openrac_add_test(frame_pacing INCLUDES .)
openrac_add_test(latency_sleep INCLUDES .)
openrac_add_test(swapchain_images INCLUDES .)
openrac_add_test(shadow_atlas INCLUDES .)
openrac_add_test(joint_name INCLUDES .)
# HDR output's arithmetic and choices (common/hdr.h); no GPU.
openrac_add_test(hdr INCLUDES .)
openrac_add_test(frame_counter INCLUDES .)
openrac_add_test(render_worker SOURCES tests/render_worker_test.cpp
  game/common/frontend/render_worker.cpp INCLUDES . LIBS openrac_common Threads::Threads)
openrac_add_test(settings SOURCES tests/settings_test.cpp game/common/settings.cpp
                          LIBS openrac_common)
# Texture packs: names by hash, replacement, the dump (polaris/assets/textures/texture_pack.h).
openrac_add_test(texture_pack SOURCES tests/texture_pack_test.cpp polaris/assets/textures/texture_pack.cpp polaris/assets/textures/texture_dump.cpp polaris/assets/textures/texture_watch.cpp
                              INCLUDES . LIBS openrac_common)
# Pictures the game makes of two others and a mask (polaris/assets/textures/masked_pictures.h).
openrac_add_test(masked_pictures
  SOURCES tests/masked_pictures_test.cpp polaris/assets/textures/masked_pictures.cpp INCLUDES .)
# The launcher's colours for the options drawer (game/common/ui_colors.h).
openrac_add_test(ui_colors SOURCES tests/ui_colors_test.cpp game/common/ui_colors.cpp
                           INCLUDES . LIBS openrac_common)
# The in-game menu's entries, and every option the old menus had (game/common/menu_catalog.h).
openrac_add_test(menu_catalog SOURCES tests/menu_catalog_test.cpp game/common/menu_catalog.cpp
                              INCLUDES .)
# The CPU picture of the developer menu and the mods' menu pages (polaris/features/ui/canvas.h).
openrac_add_test(ui_canvas SOURCES tests/ui_canvas_test.cpp polaris/features/ui/canvas.cpp INCLUDES .)
# What mods draw over the game, gathered on the CPU, and a point of the level found on the picture.
openrac_add_test(ui_overlay_list SOURCES tests/ui_overlay_list_test.cpp polaris/features/ui/overlay_list.cpp
                 polaris/features/ui/canvas.cpp INCLUDES .)
# The mods' overlay pictures (polaris/features/ui/overlay_images.h): owners, limits and let-gos.
openrac_add_test(overlay_images LIBS openrac_overlay_images)
openrac_add_test(scripted_moby_colour SOURCES polaris/enhanced/tests/scripted_moby_colour_test.cpp
                                      INCLUDES .)
openrac_add_test(pause_options INCLUDES .)
openrac_add_test(exit_words INCLUDES .)
# How wide a mod's page of the game's widgets is drawn (game/common/menu_fit.h).
openrac_add_test(menu_fit INCLUDES .)
# Which undrawn ticks keep the window's last picture (game/common/program/undrawn_ticks.h).
openrac_add_test(undrawn_ticks INCLUDES .)
# A movie's sound kept ahead of the device, and its clock (game/common/program/movie_clock.h).
openrac_add_test(movie_clock INCLUDES .)
# Which lines for the launcher's Discord presence are said (game/common/program/presence_line.h).
openrac_add_test(presence_line
  SOURCES tests/presence_line_test.cpp game/common/program/presence_line.cpp INCLUDES . game/common)
# Which sends one picture goes on over when the game's picture spans its sends
# (game/common/program/picture_lists.h).
openrac_add_test(picture_lists INCLUDES .)
# The split-screen views each moby is drawn in (game/common/frontend/view_mobys.h).
openrac_add_test(view_mobys INCLUDES .)
# The mobys' colour passes and their depth writes (polaris/features/scene/moby_passes.h).
openrac_add_test(moby_passes INCLUDES .)
# Which streamed terrain chunk is drawn, of several with as many fragments (polaris/features/scene/terrain_chunk.h).
openrac_add_test(terrain_chunk INCLUDES .)
# How each tick's frames start: cleared, the last picture, or under the tick's 2D
# (game/common/frontend/tick_picture.h).
openrac_add_test(tick_picture INCLUDES .)
# Far mobys the game leaves asleep, animated in the picture only
# (game/common/frontend/sleeping_mobys.h).
openrac_add_test(sleeping_mobys INCLUDES .)
# A mod's energy material on the effects a moby makes: their colour, brightness and size
# (game/common/frontend/energy_effects.h).
openrac_add_test(energy_effects INCLUDES . "${PROJECT_SOURCE_DIR}/../sdk/include")
# Where a menu's mobys drawn with a camera of their own go, alone and over a level's world drawn
# under it (game/common/frontend/menu_layers.h).
openrac_add_test(menu_layers INCLUDES .)

# The game fixes (game/common/fixes.h): rac1's list of differences, checked as the configure reads it
# (cmake/Differences.cmake), and its fixes through the settings file. Needs no game.
include(Differences)
openrac_write_fixes(rac1 pal "${CMAKE_BINARY_DIR}/generated/openrac_fixes_test_rac1_pal.cpp")
# settings.cpp now persists the upstream game-fix registry as well.
target_sources(settings_test PRIVATE game/common/fixes.cpp
  "${CMAKE_BINARY_DIR}/generated/openrac_fixes_test_rac1_pal.cpp")
target_include_directories(settings_test PRIVATE game/common)

openrac_add_test(game_fixes
  SOURCES tests/game_fixes_test.cpp game/common/fixes.cpp game/common/settings.cpp
          "${CMAKE_BINARY_DIR}/generated/openrac_fixes_test_rac1_pal.cpp"
  INCLUDES . game/common game/common/include runtime/include
  DEFINITIONS "OPENRAC_RAC1_HOST=\"${PROJECT_SOURCE_DIR}/game/rac1/host\""
  LIBS openrac_common)

# ---- runtime: game memory, the guest contract, the executable loader ----
add_library(openrac_runtime STATIC
  runtime/crash.cpp
  runtime/ee.cpp
  runtime/elf.cpp
  runtime/guest.cpp
  runtime/host_env.cpp
  runtime/memory.cpp
)
target_include_directories(openrac_runtime PUBLIC runtime/include)
target_link_libraries(openrac_runtime PUBLIC openrac_common)
if(WIN32)
  target_link_libraries(openrac_common PUBLIC dbghelp advapi32)
endif()
openrac_warnings(openrac_runtime)

openrac_add_test(runtime SOURCES tests/runtime_test.cpp tests/guest_c.c LIBS openrac_runtime)
openrac_add_test(ios_controller INCLUDES "${PROJECT_SOURCE_DIR}")
openrac_add_test(expanded_memory SOURCES tests/expanded_memory_test.cpp LIBS openrac_runtime)
openrac_add_test(guest_split SOURCES tests/guest_split_test.cpp LIBS openrac_runtime)
openrac_add_test(ee_ops SOURCES tests/ee_ops_test.cpp LIBS openrac_runtime)
openrac_add_test(memory_elf SOURCES tests/memory_elf_test.cpp LIBS openrac_runtime)
if(APPLE AND NOT OPENRAC_IOS)
  # Run the existing guest contract checks against iOS's Mach aliases as well as POSIX shared memory.
  openrac_add_test(ios_memory SOURCES tests/runtime_test.cpp tests/guest_c.c runtime/memory.cpp
    DEFINITIONS OPENRAC_IOS=1 LIBS openrac_runtime)
endif()
# The C entry point to the OPENRAC_* table (openrac/host_env.h), from C.
openrac_add_c_test(host_env LIBS openrac_runtime)

# ---- native mods (docs/port/MODS.md): manifests, the list, the loader ----
openrac_add_c_test(level_descriptor
  SOURCES tests/level_descriptor_test.c
  INCLUDES game/common/include runtime/include)

openrac_add_test(ship_destination
  SOURCES tests/ship_destination_test.cpp tests/ship_destination_unit.c
  INCLUDES tests/ship_destination_stubs game/common/include
  LIBS openrac_runtime)

openrac_add_test(cdvd_mount
  SOURCES tests/cdvd_mount_test.cpp game/common/lib/cdvd.c game/common/lib/disc_files.cpp
  INCLUDES game/common/include
  LIBS openrac_runtime openrac_assets_disc)

openrac_add_test(custom_map
  SOURCES tests/custom_map_test.cpp game/common/program/custom_map.cpp
  INCLUDES game/common LIBS openrac_common)
# Each field of a map record: its limits and the message a refusal gives.
openrac_add_test(custom_map_fields
  SOURCES tests/custom_map_fields_test.cpp game/common/program/custom_map.cpp
  INCLUDES . game/common LIBS openrac_common)
# --control's commands and answers (game/common/program/control.h), against a fake game.
openrac_add_test(control_protocol
  SOURCES tests/control_protocol_test.cpp tests/control_protocol_stubs/game.c
          game/common/program/control.cpp
  INCLUDES . game/common game/common/include runtime/include LIBS Threads::Threads)
# The game program's command line (game/common/program/options.h).
openrac_add_test(program_options
  SOURCES tests/program_options_test.cpp tests/program_options_stubs/game.c
          game/common/program/options.cpp game/common/program/custom_map.cpp
  INCLUDES . game/common game/common/include runtime/include LIBS openrac_common)
# A game's own small text files in the data home (openrac/data_file.h).
openrac_add_test(data_file
  SOURCES tests/data_file_test.cpp game/common/program/data_file.cpp common/staged_file.cpp
  INCLUDES . game/common game/common/include)
# The 2D layer's sharper cells (polaris/assets/textures/sharp_cells.h), a library of their own: the
# renderer draws from them, and the built-ins and the mods' interface (openrac_api.sharp_cells) set
# them, in builds without a window too.
add_library(openrac_sharp_cells STATIC polaris/assets/textures/sharp_cells.cpp)
target_include_directories(openrac_sharp_cells PUBLIC .)
openrac_warnings(openrac_sharp_cells)
# The mods' overlay pictures (polaris/features/ui/overlay_images.h), a library of their own for the same
# reason: the mods' interface (openrac_api.overlay_image_create) keeps them, the renderer's overlay
# draws them.
add_library(openrac_overlay_images STATIC polaris/features/ui/overlay_images.cpp)
target_include_directories(openrac_overlay_images PUBLIC .)
openrac_warnings(openrac_overlay_images)

include(Luau)
add_library(openrac_mods STATIC
  game/common/button_labels.cpp
  game/common/mod_api/camera.cpp
  game/common/mod_api/core.cpp
  game/common/mod_api/figures.cpp
  game/common/mod_api/graphics.cpp
  game/common/mod_api/hero.cpp
  game/common/mod_api/hooks.cpp
  game/common/mod_api/input.cpp
  game/common/mod_api/menus.cpp
  game/common/mod_api/party.cpp
  game/common/mod_api/play.cpp
  game/common/mod_api/saves.cpp
  game/common/mod_api/settings.cpp
  game/common/mod_api/sound.cpp
  game/common/mod_api/system.cpp
  game/common/mod_api/touch.cpp
  game/common/mod_api/visuals.cpp
  game/common/mod_api/world.cpp
  game/common/mod_library.cpp
  game/common/mod_manifest.cpp
  game/common/mod_menu_rows.cpp
  game/common/mod_play.cpp
  game/common/mod_scripts.cpp
  game/common/mod_touch.cpp
  game/common/mods.cpp
)
target_include_directories(openrac_mods PUBLIC game/common game/common/include "${PROJECT_SOURCE_DIR}/../sdk/include")
target_link_libraries(openrac_mods PUBLIC openrac_runtime ${CMAKE_DL_LIBS}
                      PRIVATE openrac_luau openrac_sharp_cells openrac_overlay_images)
openrac_warnings(openrac_mods)

openrac_add_test(mod_manifest LIBS openrac_mods)
# What the mods ask of the on-screen pad's buttons (mod_touch.h).
openrac_add_test(mod_touch LIBS openrac_mods)
# The pad's buttons as the player's device has them (button_labels.h): the mods' labels and tokens.
openrac_add_test(button_labels LIBS openrac_mods)
# When the mods' pages of the game's menus take the pad (mod_ui.h): only while the title stays.
openrac_add_test(mod_ui_menus INCLUDES game/common)
# The shared progress of rac1 (game/rac1/host/shared.c) on an array in place of game memory.
openrac_add_c_test(rac1_shared INCLUDES tests/rac1_shared_stub)
# What each of rac1's particles is from tick to tick, for the frames between ticks.
openrac_add_c_test(rac1_particle_ids INCLUDES game/rac1/host
  SOURCES tests/rac1_particle_ids_test.c game/rac1/host/particle_ids.c)

# A mod built as a mod is (a shared library against the SDK's header alone), loaded by the real
# loader with hook points of the test's own; test-old is built for interface 1.5, as a mod made
# before the snapshot calls is.
openrac_add_test(mod_loader LIBS openrac_mods openrac_sharp_cells openrac_overlay_images)
foreach(which a b old current)
  # No openrac_warnings yet: -Wextra warns on the C's {sizeof x} initialisers.
  add_library(mod_loader_test_${which} MODULE tests/mod_loader_test_mod.c)
  target_include_directories(mod_loader_test_${which} PRIVATE "${PROJECT_SOURCE_DIR}/../sdk/include")
  target_compile_definitions(mod_loader_test_${which} PRIVATE "TEST_MOD_ID=\"test-${which}\"")
  if(which STREQUAL "old")
    target_compile_definitions(mod_loader_test_${which} PRIVATE OPENRAC_MOD_TARGET_MINOR=5)
  elseif(NOT which STREQUAL "current")
    target_compile_definitions(mod_loader_test_${which} PRIVATE OPENRAC_MOD_TARGET_MINOR=19)
  endif()
  set_target_properties(mod_loader_test_${which} PROPERTIES C_VISIBILITY_PRESET hidden PREFIX "")
  string(TOUPPER "${which}" upper)
  target_compile_definitions(mod_loader_test PRIVATE
    "OPENRAC_TEST_MOD_${upper}=\"$<TARGET_FILE:mod_loader_test_${which}>\"")
  add_dependencies(mod_loader_test mod_loader_test_${which})
endforeach()
set_tests_properties(mod_loader PROPERTIES ENVIRONMENT "OPENRAC_IDENTITY_KEY=0123456789abcdef0123456789abcdef")

# Script mods (docs/port/MODS.md, section 11): the real loader and Luau with a game of the test's own,
# its binding generated from tests/script_binding_test.json, beside the native test mod.
openrac_add_test(mod_scripts SOURCES tests/mod_scripts_test.cpp tests/script_binding_test.c
  DEFINITIONS "OPENRAC_TEST_MOD_A=\"$<TARGET_FILE:mod_loader_test_a>\"" LIBS openrac_mods)
add_dependencies(mod_scripts_test mod_loader_test_a)

# The script runtime's C entry point stops an exception at the C boundary (common/c_boundary.h): a
# script mod on a hook point of the test's own whose call throws, reported to the log.
openrac_add_test(mod_boundary LIBS openrac_mods)
openrac_add_test(mod_visuals LIBS openrac_mods)
# A mod's material on one moby (interface 1.23): the call, the renderer's list and when it ends.
openrac_add_test(mod_material LIBS openrac_mods)
# The mods' interface functions the conventions pass splits (mod_api/internal.h), pinned before it.
openrac_add_test(mod_api INCLUDES game/common LIBS openrac_mods)
# The mods' play state (mod_play.h): figures, reset_play, drop_figures and play_update, pinned
# before the conventions pass splits them.
openrac_add_test(mod_play INCLUDES game/common LIBS openrac_mods)
# The 2D layer's sharper cells of several owners (polaris/assets/textures/sharp_cells.h): the built-ins'
# and each mod's pages kept apart and drawn together.
openrac_add_test(sharp_cells LIBS openrac_sharp_cells)

# The bindings the generator writes are what their tables give, and the tables' hook points the
# hook rows of every disc's libraries.tsv.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
  add_test(NAME rac3_front_commands COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rac3_front_commands.py")
  add_test(NAME mod_binding COMMAND "${Python3_EXECUTABLE}" -m unittest discover
           -s "${PROJECT_SOURCE_DIR}/../sdk/tools" -p "test_gen_binding.py")
  if(TARGET crash_symbols_test)
    add_test(NAME crash_symbols_local COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_crash_symbols.py"
      "$<TARGET_FILE:crash_symbols_test>" "$<TARGET_FILE:log_test>")
  endif()
endif()

openrac_add_c_test(rac4_io
  SOURCES tests/rac4_io_test.c game/rac4-ntsc/host/pad.c game/rac4-ntsc/host/sound.c
          game/common/lib/pad.c
  INCLUDES runtime/include game/common/include)
# Deadlocked's DMA sends, program break, startup and VU0 sine, pinned before their refactor.
openrac_add_c_test(rac4_host NO_FP_CONTRACT MATH
  SOURCES tests/rac4_host_test.c game/rac4-ntsc/host/dma.c game/rac4-ntsc/host/entry.c
          game/rac4-ntsc/host/heap.c game/rac4-ntsc/host/trig.c game/common/lib/vu0_sine.c
  INCLUDES . runtime/include game/common/include
  LIBS openrac_ps2float)
openrac_add_c_test(graph_dma INCLUDES runtime/include game/common/include)
# Program-table selection at the real rac3 loader boundary, using synthetic records.
openrac_add_test(rac3_program
  SOURCES tests/rac3_program_test.cpp game/rac3-pal/host/program.c game/rac3-pal/host/pal60_data.c
  INCLUDES . runtime/include game/common/include game/rac3-pal/host)
if(Python3_FOUND)
  set(program_ntsc_dir "${CMAKE_CURRENT_BINARY_DIR}/tests/rac3_program_ntsc")
  add_custom_command(
    OUTPUT "${program_ntsc_dir}/program.c" "${program_ntsc_dir}/pal60_data.c"
           "${program_ntsc_dir}/rac3_program_test.cpp"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/trespasser/translator/match/release_host.py"
      --names "${CMAKE_CURRENT_SOURCE_DIR}/game/rac3-ntsc/host/rac3_names.tsv"
      --out "${program_ntsc_dir}"
      "${CMAKE_CURRENT_SOURCE_DIR}/game/rac3-pal/host/program.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/game/rac3-pal/host/pal60_data.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/rac3_program_test.cpp"
    DEPENDS trespasser/translator/match/release_host.py game/rac3-ntsc/host/rac3_names.tsv
      game/rac3-pal/host/program.c game/rac3-pal/host/pal60_data.c tests/rac3_program_test.cpp
    VERBATIM)
  openrac_add_test(rac3_program_ntsc
    SOURCES "${program_ntsc_dir}/rac3_program_test.cpp" "${program_ntsc_dir}/program.c"
            "${program_ntsc_dir}/pal60_data.c"
    INCLUDES . tests runtime/include game/common/include game/rac3-ntsc/host game/rac3-pal/host)
endif()
# Native rac3 pad updates and shared report mods with synthetic RAM, no game or platform library.
openrac_add_test(rac3_pad_state
  SOURCES tests/rac3_pad_state_test.cpp game/rac3-pal/host/pad.c game/common/lib/pad.c
  INCLUDES . runtime/include game/common/include game/rac3-pal/host)
if(Python3_FOUND)
  # Carry only the port's own fixture and host source; this does not run hostgen or read game data.
  set(pad_ntsc_dir "${CMAKE_CURRENT_BINARY_DIR}/tests/rac3_pad_ntsc")
  add_custom_command(
    OUTPUT "${pad_ntsc_dir}/pad.c" "${pad_ntsc_dir}/rac3_pad_state_test.cpp"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/trespasser/translator/match/release_host.py"
      --names "${CMAKE_CURRENT_SOURCE_DIR}/game/rac3-ntsc/host/rac3_names.tsv"
      --out "${pad_ntsc_dir}"
      "${CMAKE_CURRENT_SOURCE_DIR}/game/rac3-pal/host/pad.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/rac3_pad_state_test.cpp"
    DEPENDS trespasser/translator/match/release_host.py game/rac3-ntsc/host/rac3_names.tsv
      game/rac3-pal/host/pad.c tests/rac3_pad_state_test.cpp
    VERBATIM)
  openrac_add_test(rac3_pad_ntsc
    SOURCES "${pad_ntsc_dir}/rac3_pad_state_test.cpp" "${pad_ntsc_dir}/pad.c" game/common/lib/pad.c
    INCLUDES . tests runtime/include game/common/include game/rac3-ntsc/host game/rac3-pal/host)
endif()
openrac_add_c_test(mc_card INCLUDES runtime/include game/common/include LIBS openrac_runtime)
openrac_add_c_test(guest_format INCLUDES . runtime/include game/common/include LIBS openrac_runtime)
# The other games' saves on the first card: read, never written (the Barlow vendor's free weapons).
openrac_add_c_test(mc_shared_card INCLUDES runtime/include game/common/include LIBS openrac_runtime)

# ---- assets, media, audio, the extractor: no window ----
openrac_add_c_test(crate_init NO_STRICT_ALIASING WRAPV NO_FP_CONTRACT)

include(Assets)

# The EE FPU's float arithmetic for C (openrac/ps2float.h): the model of common/ps2_float.h behind C
# entry points, for the functions hostgen translates with it (hostgen.json "ps2_float") and the
# port's own C that computes as the console does. The games' library links it (cmake/Games.cmake).
add_library(openrac_ps2float STATIC runtime/ps2float.cpp)
target_link_libraries(openrac_ps2float PUBLIC openrac_runtime)
openrac_warnings(openrac_ps2float)

openrac_add_c_test(ps2float NO_FP_CONTRACT LIBS openrac_ps2float)

# Encoders are offline; enhanced builds also decode blocks for asset checks and CPU reference sampling.
option(OPENRAC_PROBE_BAKER "Build the offline Embree 4 probe baker" OFF)
if(OPENRAC_ENHANCED_RENDERING OR OPENRAC_PROBE_BAKER)
  include(ProbeCompression)
endif()

# Probe assets and CPU sampling need neither a graphics context nor Embree.
add_library(openrac_lighting STATIC
  polaris/enhanced/lighting/probes.cpp
  polaris/enhanced/lighting/probe_fit.cpp
  polaris/enhanced/lighting/probe_texture.cpp
  polaris/enhanced/lighting/probe_depth.cpp
  polaris/enhanced/lighting/probe_atlas.cpp
  polaris/enhanced/lighting/probe_regions.cpp
  polaris/enhanced/lighting/probe_bricks.cpp
  polaris/enhanced/lighting/probe_brick_build.cpp
  polaris/enhanced/lighting/probe_brick_candidates.cpp
  polaris/enhanced/lighting/probe_brick_gpu.cpp
  polaris/enhanced/lighting/environment.cpp
  polaris/enhanced/lighting/environment_filter.cpp
  polaris/enhanced/lighting/bake_lz4.cpp)
target_include_directories(openrac_lighting PUBLIC .)
option(OPENRAC_BAKE_LZ4 "Enable LZ4 bake asset storage" ON)
if(OPENRAC_BAKE_LZ4)
  include(BakeLz4)
  target_link_libraries(openrac_lighting PRIVATE openrac_bake_lz4)
  target_compile_definitions(openrac_lighting PRIVATE OPENRAC_BAKE_LZ4=1)
endif()
if(TARGET openrac_astc_decode)
  target_link_libraries(openrac_lighting PRIVATE openrac_astc_decode openrac_bc6)
  target_compile_definitions(openrac_lighting PRIVATE OPENRAC_PROBE_COMPRESSION=1)
endif()
# Shared probe-format timings use the same optional profiling backend as the offline baker.
target_link_libraries(openrac_lighting PRIVATE openrac_common)
openrac_warnings(openrac_lighting)
openrac_add_test(environment SOURCES polaris/enhanced/tests/environment_test.cpp LIBS openrac_lighting)
openrac_add_test(probe_bricks SOURCES polaris/enhanced/tests/probe_bricks_test.cpp LIBS openrac_lighting)
foreach(name IN ITEMS probes probe_atlas probe_regions probe_decode pin)
  openrac_add_test(lighting_${name} SOURCES polaris/enhanced/tests/lighting/${name}.cpp
                                    LIBS openrac_lighting)
  set_tests_properties(lighting_${name} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
include(ProbeBake)

openrac_add_c_test(joint_matrices NO_STRICT_ALIASING)
openrac_add_c_test(particle_allocate)
openrac_add_c_test(classic_ripple NO_STRICT_ALIASING NO_FP_CONTRACT MATH
  SOURCES tests/classic_ripple_test.c game/rac1-ntsc/hand/functional/FUN_L01_00262038.c)
openrac_add_c_test(hero_animation NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(hero_effects NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(hero_items NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(figure_tracks INCLUDES . game/common/include runtime/include)
openrac_add_c_test(hero_attach NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(moby_bounds NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(moby_view NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_place NO_FP_CONTRACT MATH)
openrac_add_c_test(camera_script NO_FP_CONTRACT)
openrac_add_c_test(hero_grab NO_FP_CONTRACT MATH)
openrac_add_c_test(wide_view NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_manipulators NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(map_reveal NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(moby_lighting NO_STRICT_ALIASING NO_FP_CONTRACT)
openrac_add_c_test(particle_update)
openrac_add_c_test(scale_matrix)
openrac_add_c_test(rows_multiply NO_FP_CONTRACT)
openrac_add_c_test(vendor_draw NO_STRICT_ALIASING NO_FP_CONTRACT MATH)

# The shared rac1 host C's scene actors, with PAL's table and a stand-in for its prototypes.
openrac_add_c_test(scene_actors NO_STRICT_ALIASING WRAPV
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)

# The shared rac1 host C's posed mobys' animation (a co-op figure, a moby the host drives).
openrac_add_c_test(pose_anim MATH INCLUDES game/common/include)

# The shared rac1 host C's level digest, what two games sharing a level must agree on.
openrac_add_c_test(sim_digest)

# The shared rac1 host C's bigger moby pool, with PAL's table and the same stand-in.
openrac_add_c_test(moby_pool NO_STRICT_ALIASING WRAPV
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)

# The shared rac1 host C's figures' shots: each weapon noted, replayed or tracked, with PAL's table
# and the same stand-in.
openrac_add_c_test(figure_shots NO_STRICT_ALIASING WRAPV MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)

# The mod-only spatial hash: tombstones must keep probe chains intact and recycle emptied cells.
openrac_add_c_test(expanded_moby_grid NO_STRICT_ALIASING MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)

# The shared rac1 host C's level world under the pause menu (the mods' mobys made and deleted
# among the level's, the level's camera), with PAL's table and the same stand-in.
openrac_add_c_test(world_menu NO_STRICT_ALIASING WRAPV MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)
# A moby's update under a stand-in, and this game's hero held (rac1/host/hero_grab.c, PAL's table).
openrac_add_c_test(hero_guard NO_STRICT_ALIASING WRAPV MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)
openrac_add_c_test(hero_killed NO_STRICT_ALIASING WRAPV MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host)
# A game started from code after the title's Load and Quit saves nothing to the player's card.
openrac_add_c_test(play_card NO_STRICT_ALIASING WRAPV MATH
  INCLUDES tests/rac1_host game/common/include runtime/include game/rac1-pal/host ../sdk/include)

openrac_add_c_test(resource_bank NO_STRICT_ALIASING)
openrac_add_c_test(exe_moby_grid NO_STRICT_ALIASING)
openrac_add_c_test(hero_lean NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_gait NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_heading NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_contact NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(hero_vertical NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(particle53 NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(planar_limit NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(checkpoint_restore NO_STRICT_ALIASING NO_FP_CONTRACT MATH)
openrac_add_c_test(save_parts INCLUDES "${PROJECT_SOURCE_DIR}/../sdk/include")
# Going Commando's nanotech render anchors before and after their crates break.
openrac_add_c_test(rac2_effect_attachment INCLUDES game/rac2/host runtime/include)
openrac_add_c_test(rac2_hero_attachments INCLUDES game/rac2/host)
# Every moby of the hero, for photo mode's Ratchet: Hidden (openrac/hero_mobys.h).
openrac_add_c_test(hero_mobys INCLUDES game/common/include)
openrac_add_c_test(rac2_gh_fixes MATH)
openrac_add_c_test(rac2_bolt_totals)
# Going Commando's bolt pickup limit as a level's copy of moby_spawn_bolt_pickups forms it.
openrac_add_c_test(rac2_bolt_limit)
# Going Commando's enemy copies for the mods (moby_copy_check, moby_copy) on a level laid out as
# LoadLevelData leaves one.
openrac_add_c_test(rac2_enemy_copies NO_STRICT_ALIASING MATH
  INCLUDES tests/rac2_host game/rac2/host game/rac2-ntsc/host runtime/include)
openrac_add_c_test(rac2_options_language
  INCLUDES runtime/include game/common/include "${PROJECT_SOURCE_DIR}/../sdk/include")
# Going Commando's weapon shots for the mods (on_weapon_fire, weapon_refire, on_shot_end,
# moby_spawn_live, weapon_look, moby_status) and its moby loop, on a level of the test's own.
openrac_add_c_test(rac2_weapon_shots NO_STRICT_ALIASING MATH
  INCLUDES tests/rac2_host game/rac2/host game/rac2-ntsc/host runtime/include game/common/include
  "${PROJECT_SOURCE_DIR}/../sdk/include")
# Going Commando's target picks on screen or not for the mods' weapons (weapon_ignore_culling).
openrac_add_c_test(rac2_weapon_culling NO_STRICT_ALIASING MATH
  INCLUDES tests/rac2_host game/rac2/host game/rac2-ntsc/host runtime/include game/common/include
  "${PROJECT_SOURCE_DIR}/../sdk/include")
# Going Commando's saves as the play calls read them, on a save the game wrote.
openrac_add_c_test(rac2_save INCLUDES game/rac2/host
  DEFINITIONS "RAC2_SAVE_FIXTURE=\"${PROJECT_SOURCE_DIR}/../launcher/core/tests/fixtures/rac2/save-oozla.bin\"")
# Up Your Arsenal's saves as the play calls read them, on a slot the game wrote.
openrac_add_c_test(rac3_save INCLUDES game/rac3-pal/host
  DEFINITIONS "RAC3_SAVE_FIXTURE=\"${PROJECT_SOURCE_DIR}/../launcher/core/tests/fixtures/rac3/save-empty.bin\"")
# Retail channel 5 and its wide companion, without the game or a network connection.
openrac_add_test(rac3_mp_backdrop SOURCES tests/rac3_mp_backdrop_test.cpp
  game/rac3-pal/host/mp_backdrop.c INCLUDES . game/rac3-pal/host)
openrac_add_c_test(rac3_mp_results
  INCLUDES tests/rac3_host game/common/include runtime/include game/rac3-pal/host)
openrac_add_c_test(rac3_mp_filters INCLUDES game/rac3-pal/host)
# Exercise the real stream, lobby, chat and party implementations without linking a disc.
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  openrac_add_c_test(rac3_mp_netcore NO_STRICT_ALIASING WRAPV NO_FP_CONTRACT MATH
    INCLUDES tests/rac3_host game/rac3-pal/host game/common/include runtime/include . ../sdk/include
    LIBS openrac_words)
  target_sources(rac3_mp_netcore_test PRIVATE game/common/lib/social.c
    game/rac3-pal/host/mp_front_records.c tests/rac3_mp_records_test.c
    game/rac3-pal/host/mp_front_settings.c tests/rac3_mp_settings_test.c
    game/rac3-pal/host/mp_bot_host.c game/rac3-pal/host/mp_bot_link.c tests/rac3_mp_bots_test.c
    game/rac3-pal/host/mp_known.c game/rac3-pal/host/mp_rules.c game/rac3-pal/host/mp_status.c)
  openrac_add_test_run(rac3_mp_records rac3_mp_netcore records)
  openrac_add_test_run(rac3_mp_settings rac3_mp_netcore settings)
  openrac_add_test_run(rac3_mp_bots rac3_mp_netcore bots)
  openrac_add_c_test(rac3_mp_hits NO_STRICT_ALIASING MATH
    INCLUDES tests/rac3_host game/rac3-pal/host game/common/include runtime/include . ../sdk/include)
  # The maps' fixes on guest memory: the game functions no check reaches are stripped.
  openrac_add_c_test(rac3_mp_fixes NO_STRICT_ALIASING WRAPV NO_FP_CONTRACT MATH
    INCLUDES tests/rac3_host/mp_fixes tests/rac3_host game/rac3-pal/host game/common/include
    runtime/include . ../sdk/include)
  foreach(stripped rac3_mp_netcore_test rac3_mp_fixes_test)
    target_compile_options(${stripped} PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
      target_link_options(${stripped} PRIVATE -Wl,-dead_strip)
    else()
      target_link_options(${stripped} PRIVATE -Wl,--gc-sections)
    endif()
  endforeach()
  if(NOT APPLE)
    target_link_libraries(rac3_mp_netcore_test PRIVATE pthread)
  endif()
endif()
openrac_add_c_test(rac3_mp_playback NO_STRICT_ALIASING MATH
  SOURCES tests/rac3_mp_playback_test.c game/rac3-pal/host/mp_timeline.c
  INCLUDES tests/rac3_host game/rac3-pal/host game/common/include runtime/include)
# The bots' ways over a small map of the test's own.
openrac_add_c_test(rac3_mp_bot_nav NO_STRICT_ALIASING MATH
  SOURCES tests/rac3_mp_bot_nav_test.c game/rac3-pal/host/mp_bot_nav.c
  INCLUDES tests/rac3_host game/rac3-pal/host game/common/include runtime/include)
openrac_add_c_test(rac3_mp_known INCLUDES game/rac3-pal/host game/common/include runtime/include)
openrac_add_c_test(rac3_mp_text SOURCES tests/rac3_mp_text_test.c game/rac3-pal/host/mp_text.c
  INCLUDES game/rac3-pal/host)
# Build the disc's login code against the same generated-prototype stand-in as the keyboard.
add_library(rac3_mp_login_host OBJECT EXCLUDE_FROM_ALL
  game/rac3-pal/host/mp_link.c game/rac3-pal/host/mp_packets.c)
target_include_directories(rac3_mp_login_host PRIVATE
  . tests/rac3_host game/rac3-pal/host game/common/include runtime/include)
openrac_add_test(player_login
  SOURCES tests/player_login_test.cpp game/common/lib/player_login.cpp assets/disc/checksum.cpp common/staged_file.cpp
  INCLUDES . game/common/include runtime/include LIBS openrac_words)
add_dependencies(player_login_test rac3_mp_login_host)
# Native buddy, ignore and clan replies on the inherited launcher pipe.
openrac_add_c_test(rac3_mp_social
  SOURCES tests/rac3_mp_social_test.c game/rac3-pal/host/mp_social.c game/common/lib/social.c
  INCLUDES tests/rac3_host game/rac3-pal/host game/common/include runtime/include)
# Up Your Arsenal's online lines in the port's log: whole lines, warnings apart, the long ones in
# pieces.
openrac_add_c_test(rac3_mp_log SOURCES tests/rac3_mp_log_test.c game/rac3-pal/host/mp_log.c
  INCLUDES game/common/include runtime/include game/rac3-pal/host)
# Up Your Arsenal's multiplayer as its line for the launcher's Discord presence says it.
openrac_add_c_test(rac3_mp_presence NO_STRICT_ALIASING
  SOURCES tests/rac3_mp_presence_test.c game/rac3-pal/host/mp_presence.c
  INCLUDES game/common/include runtime/include game/rac3-pal/host)
# Up Your Arsenal's on-screen keyboard: the first letter deleted, and typing after it.
openrac_add_c_test(rac3_mp_keyboard
  SOURCES tests/rac3_mp_keyboard_test.c game/rac3-pal/host/mp_keyboard.c
  INCLUDES tests/rac3_host runtime/include)
# Up Your Arsenal's multiplayer images as each copy of SendImage hands them over, let go with the
# executable, and its 2D screen from the frame block a split-screen view does not move.
openrac_add_c_test(rac3_mp_images NO_STRICT_ALIASING
  INCLUDES . game/common/include runtime/include game/rac3-pal/host)
# The map camera, collision state, split view and native reticle records.
openrac_add_c_test(rac3_mp_ping NO_STRICT_ALIASING MATH
  INCLUDES game/common/include runtime/include game/rac3-pal/host . ../sdk/include
  LIBS openrac_words)
# Read-only fair-play observation against held-out traces and synthetic guest memory.
openrac_add_c_test(rac3_mp_fairplay NO_STRICT_ALIASING MATH
  INCLUDES tests/rac3_host game/common/include runtime/include game/rac3-pal/host)
# The multiplayer identity ceiling, replicated fields and per-program table reset.
openrac_add_c_test(rac3_mp_wide NO_STRICT_ALIASING
  INCLUDES game/common/include runtime/include game/rac3-pal/host)
# The Hovership's steering step: the numbers it reads and never sets start at 0, in C or from the disc.
openrac_add_c_test(rac3_hovership NO_STRICT_ALIASING
  SOURCES tests/rac3_hovership_test.c game/rac3-pal/host/hovership.c
  INCLUDES tests/rac3_host runtime/include)
# The pieces of a broken moby: the places of those its mask leaves out read 0 when some are set on fire.
openrac_add_c_test(rac3_crate_debris NO_STRICT_ALIASING
  SOURCES tests/rac3_crate_debris_test.c game/rac3-pal/host/crate_debris.c
  INCLUDES tests/rac3_host runtime/include)
# The strips that carry the Flux Rifle's scope on to a wide picture's sides.
openrac_add_c_test(rac3_scope_sides
  SOURCES tests/rac3_scope_sides_test.c
  INCLUDES game/rac3-pal/host game/common/include runtime/include)
# Up Your Arsenal's alpha-fail masks through the levels' host C (render.c, textures.c,
# effect_state.c) on a synthetic level. Also the mobys MobyProc's world pass finds hidden.
openrac_add_c_test(rac3_effect_masks NO_STRICT_ALIASING MATH
  SOURCES tests/rac3_effect_masks_test.c game/rac3-pal/host/render.c game/rac3-pal/host/textures.c
          game/rac3-pal/host/effect_state.c game/common/lib/strip_state.c game/common/lib/ui_state.c
          game/common/lib/world_quad.c
  INCLUDES tests/rac3_host game/rac3-pal/host . game/common/include runtime/include)
# The card filter against the game's calls on a real folder: a party never writes a player's saves.
openrac_add_c_test(mc_filter SOURCES tests/mc_filter_test.c game/common/lib/mc.c
                   INCLUDES game/common/include runtime/include)
# The card kept before the game writes a player's game blank or deletes it.
openrac_add_c_test(mc_backup SOURCES tests/mc_backup_test.c game/common/lib/mc.c
                   INCLUDES game/common/include runtime/include)
# The save mark: only a game a mod changed is marked, and a continued game stays marked.
openrac_add_c_test(mc_mark SOURCES tests/mc_mark_test.c game/common/lib/mc.c
                   INCLUDES game/common/include runtime/include)

if(OPENRAC_PORT_WINDOW)
  include(Window)
endif()
include(Render)
if(OPENRAC_PORT_WINDOW)
  openrac_link_graph_fixtures(
    agx area_filter area_light_overlay atmosphere atmosphere_precision colour_graph depth_combine
    early_lighting enhanced_rendering environment_selection foliage_gpu fsr3_frame fsr3_motion
    fur fur_detail fur_lighting fur_shell graph_immediate_work
    gtao gtao_depth gtao_horizon local_lights moby_energy_shader moby_obsidian_shader
    moby_platinum_shader photo_dof gpu_draw
    precise_depth probe_compression_gpu probe_depth_gpu probe_gpu probe_sphere_culling
    render_equivalence_support render_opt renderer_shader shader_error shadow_graph sun_shadow
    surface_normals texture_blocks_gl texture_filter tracy_vulkan vulkan_buffer
    vulkan_failure vulkan_hdr vulkan_prewarm vulkan_uniform water_gpu water_runtime wetness_gpu
  )
endif()
include(GpuTests)
openrac_configure_gpu_tests(${openrac_parallel_gpu_tests})
add_test(NAME gpu_test_config
         COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_gpu_tests.py")

# ---- the games, from their decompilations (port/game/*/hostgen.json) ----
if(OPENRAC_PORT_GAMES)
  include(Games)
  openrac_add_games()
  # Each version's table names every function and address the shared host C uses, and nothing
  # else (port/game/rac1/README.md; Going Commando's carried releases: release_carry.py); no disc
  # needed.
  foreach(version rac1-pal rac1-ntsc rac1-pal1 rac1-jp rac2-pal rac2-ntsc2 rac3-ntsc)
    add_test(NAME ${version}_host_table
             COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/trespasser/translator/match/hostnames.py" check
                     "${PROJECT_SOURCE_DIR}/game/${version}")
    set_tests_properties(${version}_host_table PROPERTIES LABELS game-${version})
  endforeach()
  # The port's own C for the US code (hand.tsv's rows) against it: every call and global the C
  # reaches is one the retail function reaches, or allow.tsv says why not
  # (port/game/rac1-ntsc/README.md). Skipped (77) without the retail program the decompilation's
  # setup places. The other releases take this C (rac2: "primary_hand"; rac1: carried).
  foreach(version rac1-ntsc rac2-ntsc)
    string(TOUPPER "${version}" id)
    string(REPLACE "-" "_" id "${id}")
    set(xcheck_args "")
    if(OPENRAC_${id}_ASM_SOURCE)
      set(xcheck_args --asm-source "${OPENRAC_${id}_ASM_SOURCE}")
    endif()
    add_test(NAME ${version}_hand_xcheck
             COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/trespasser/translator/match/xcheck.py" check
                     "${PROJECT_SOURCE_DIR}/game/${version}" --gen "${CMAKE_BINARY_DIR}/games/${version}/gen"
                     ${xcheck_args})
    set_tests_properties(${version}_hand_xcheck PROPERTIES SKIP_RETURN_CODE 77 LABELS game-${version})
  endforeach()
  add_test(NAME xcheck_tool
           COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/trespasser/tests/test_xcheck.py")
  # Every rac1 version binds each function, its C type and its data alike, or parity.tsv says why.
  add_test(NAME parity_tool
           COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/trespasser/tests/test_parity.py")
  # No translated C calls a function hostgen has no C for (an empty body that does nothing), or
  # checks/stub_calls.tsv says why. Skipped (77) for a version not built here. rac1 and rac2: rac3
  # and rac4 have thousands (most of their code has no C yet). rac2 also fails on a direct call to a
  # level hook (--game), which skips the level's own function.
  foreach(version rac1-pal rac1-ntsc rac1-pal1 rac1-jp rac2-ntsc rac2-pal rac2-ntsc2)
    set(stub_calls_args "")
    if(version MATCHES "^rac2-")
      set(stub_calls_args --game "${PROJECT_SOURCE_DIR}/game/${version}/hostgen.json")
    endif()
    add_test(NAME ${version}_stub_calls
             COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/trespasser/translator/checks/stub_calls.py"
                     --gen "${CMAKE_BINARY_DIR}/games/${version}/gen"
                     --allow "${PROJECT_SOURCE_DIR}/game/${version}/checks/stub_calls.tsv"
                     ${stub_calls_args})
    set_tests_properties(${version}_stub_calls PROPERTIES SKIP_RETURN_CODE 77 LABELS game-${version})
  endforeach()
endif()
