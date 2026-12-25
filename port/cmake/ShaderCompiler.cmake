# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
include_guard(GLOBAL)
if(NOT TARGET openrac_renderer_vulkan)
  return()
endif()

option(OPENRAC_SHADER_RUNTIME_COMPILER "Allow development-time compilation of missing Vulkan variants" ON)
option(OPENRAC_SHADER_PACKAGE "Generate and embed built-in Vulkan shaders during the build" ON)
set(OPENRAC_SHADER_COMPILER "" CACHE FILEPATH "Host openrac-shader-compiler executable for cross builds")
option(OPENRAC_SHADER_OPTIMIZE "Run the SPIR-V performance passes on Vulkan shaders" ON)

# The *shader* files of every folder but build/ and tests/. A glob over the whole port also walks
# the build folders and finds the headers written below, so each new build configured twice.
file(GLOB shader_roots LIST_DIRECTORIES true "${PROJECT_SOURCE_DIR}/*")
list(FILTER shader_roots EXCLUDE REGEX "/(build|tests)$")
set(shader_patterns "")
foreach(root IN LISTS shader_roots)
  if(IS_DIRECTORY "${root}")
    list(APPEND shader_patterns "${root}/*shader*.h" "${root}/*shader*.cpp")
  endif()
endforeach()
file(GLOB_RECURSE shader_inputs CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/polaris/*.vert" "${PROJECT_SOURCE_DIR}/polaris/*.frag"
  "${PROJECT_SOURCE_DIR}/polaris/*.comp" "${PROJECT_SOURCE_DIR}/polaris/*.glsl"
  ${shader_patterns})
file(GLOB_RECURSE shader_assembly_inputs CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/polaris/*.cpp" "${PROJECT_SOURCE_DIR}/polaris/*.h" "${PROJECT_SOURCE_DIR}/polaris/*.inc"
  "${PROJECT_SOURCE_DIR}/tools/shader_compiler/*.cpp" "${PROJECT_SOURCE_DIR}/tools/shader_compiler/*.h")
list(APPEND shader_inputs ${shader_assembly_inputs} "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_LIST_DIR}/ShaderSources.cmake")
list(REMOVE_DUPLICATES shader_inputs)
list(FILTER shader_inputs EXCLUDE REGEX "/(build|tests)/")
list(SORT shader_inputs)
list(APPEND shader_inputs "${PROJECT_SOURCE_DIR}/cmake/Dependencies.cmake")
if(TARGET openrac_fsr3_shaders)
  list(APPEND shader_inputs "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr3/fsr3_sources.h")
endif()
set(version "OpenRAC shader package 3\n")
string(APPEND version "optimize=${OPENRAC_SHADER_OPTIMIZE}\n")
if(OPENRAC_ENHANCED_RENDERING)
  string(APPEND version "enhanced=1\n")
else()
  string(APPEND version "enhanced=0\n")
endif()
if(TARGET openrac_fsr3_shaders)
  string(APPEND version "fsr3=1\n")
else()
  string(APPEND version "fsr3=0\n")
endif()
foreach(input IN LISTS shader_inputs)
  file(SHA256 "${input}" hash)
  if(input STREQUAL "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr3/fsr3_sources.h")
    set(relative "sdk/fsr3_sources.h")
  else()
    file(RELATIVE_PATH relative "${PROJECT_SOURCE_DIR}" "${input}")
  endif()
  string(APPEND version "${relative} ${hash}\n")
endforeach()
string(SHA256 version "${version}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${shader_inputs})
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(CONFIGURE OUTPUT "${generated}/shader_package_version.h"
  CONTENT "// Generated; do not edit.\n#define OPENRAC_SHADER_PACKAGE_VERSION \"${version}\"\n" @ONLY)

add_library(openrac_shader_data STATIC
  polaris/backends/vulkan/pipelines/shader_package.cpp polaris/backends/vulkan/pipelines/shader_package_codec.cpp
  polaris/backends/vulkan/pipelines/shader_clip_distance.cpp
  polaris/backends/vulkan/cache/spirv_cache_file.cpp)
if(NOT TARGET openrac_bake_lz4)
  include(BakeLz4)
endif()
target_include_directories(openrac_shader_data PUBLIC . PRIVATE "${generated}")
target_link_libraries(openrac_shader_data PUBLIC openrac_common PRIVATE openrac_bake_lz4 openrac_zstd_decoder)
openrac_warnings(openrac_shader_data)
# Only the shader compiler and the package's test write packages.
add_library(openrac_shader_package_writer STATIC polaris/backends/vulkan/pipelines/shader_package_writer.cpp)
target_link_libraries(openrac_shader_package_writer PUBLIC openrac_shader_data PRIVATE openrac_zstd)
openrac_warnings(openrac_shader_package_writer)

set(backend_version "SPIR-V reflection format 3\n")
string(APPEND backend_version "optimize=${OPENRAC_SHADER_OPTIMIZE}\n")
foreach(input IN ITEMS polaris/backends/vulkan/pipelines/shader_backend.cpp
    polaris/backends/vulkan/pipelines/shader_reflection.cpp
    polaris/backends/vulkan/pipelines/shader_optimization.cpp
    polaris/backends/vulkan/pipelines/native_shader_backend.cpp
    polaris/backends/vulkan/pipelines/shader_compiler_internal.h
    polaris/backends/vulkan/pipelines/shader_specialization.h
    polaris/backends/vulkan/pipelines/shader_clip_distance.cpp polaris/core/shader_precision.h
    polaris/backends/vulkan/pipelines/shader_compiler.h polaris/backends/vulkan/cache/spirv_cache_file.cpp
    cmake/Dependencies.cmake)
  file(SHA256 "${PROJECT_SOURCE_DIR}/${input}" hash)
  string(APPEND backend_version "${input} ${hash}\n")
endforeach()
if(TARGET openrac_fsr3_shaders)
  file(SHA256 "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr3/fsr3_sources.h" hash)
  string(APPEND backend_version "${hash}")
endif()
string(SHA256 backend_version "${backend_version}")
file(CONFIGURE OUTPUT "${generated}/shader_backend_version.h" CONTENT
  "#define OPENRAC_SHADER_BACKEND_VERSION \"${backend_version}\"\n" @ONLY)

add_library(openrac_shader_backend STATIC
  polaris/backends/vulkan/pipelines/shader_backend.cpp
  polaris/backends/vulkan/pipelines/shader_optimization.cpp
  polaris/backends/vulkan/pipelines/shader_reflection.cpp
  polaris/backends/vulkan/pipelines/native_shader_backend.cpp)
target_include_directories(openrac_shader_backend PUBLIC . PRIVATE "${generated}")
target_link_libraries(openrac_shader_backend PRIVATE openrac_glslang SPIRV-Tools-opt)
target_compile_definitions(openrac_shader_backend PUBLIC
  OPENRAC_SHADER_OPTIMIZE=$<BOOL:${OPENRAC_SHADER_OPTIMIZE}>)
openrac_warnings(openrac_shader_backend)

add_library(openrac_shader_recipes STATIC
  polaris/features/shader_recipes.cpp
  polaris/enhanced/renderer/scene_shader_recipes.cpp
  polaris/enhanced/renderer/compiled_shader_recipes.cpp
  polaris/backends/vulkan/pipelines/native_shader_recipes.cpp
  polaris/enhanced/fsr3/compiled_shader_recipes.cpp)
get_property(shader_text GLOBAL PROPERTY OPENRAC_SHADER_TEXT_TARGETS)
target_link_libraries(openrac_shader_recipes PUBLIC openrac_enhanced_shader_sources PRIVATE ${shader_text})
add_library(openrac_shader_build_report STATIC tools/shader_compiler/build_report.cpp)
target_link_libraries(openrac_shader_build_report PUBLIC openrac_common)
openrac_warnings(openrac_shader_build_report)
openrac_add_test(shader_compiler_report LIBS openrac_shader_build_report)
add_library(openrac_shader_lint STATIC tools/shader_compiler/shader_lint.cpp)
target_include_directories(openrac_shader_lint PUBLIC "${PROJECT_SOURCE_DIR}")
openrac_warnings(openrac_shader_lint)
openrac_add_test(shader_lint LIBS openrac_shader_lint openrac_shader_backend)
add_executable(openrac-shader-compiler
  tools/shader_compiler/main.cpp tools/shader_compiler/compiler.cpp
  tools/shader_compiler/compile_variants.cpp
  tools/shader_compiler/file_io.cpp tools/shader_compiler/package_output.cpp)
target_link_libraries(openrac-shader-compiler PRIVATE
  openrac_shader_backend openrac_shader_package_writer openrac_shader_recipes
  openrac_shader_build_report openrac_shader_lint)
if(TARGET openrac_fsr3_shaders)
  target_compile_definitions(openrac_shader_recipes PRIVATE OPENRAC_SHADER_FSR3=1)
  target_include_directories(openrac_shader_recipes SYSTEM PRIVATE ${sdk_includes})
  target_include_directories(openrac_shader_recipes PRIVATE "${generated}/fsr3")
  target_compile_definitions(openrac-shader-compiler PRIVATE OPENRAC_SHADER_FSR3=1)
  target_include_directories(openrac-shader-compiler SYSTEM PRIVATE ${sdk_includes})
  target_include_directories(openrac-shader-compiler PRIVATE "${generated}/fsr3")
endif()
openrac_warnings(openrac-shader-compiler)
openrac_warnings(openrac_shader_recipes)
# The game lists the same programs, to make them before its first level (programs_ahead.h).
target_link_libraries(openrac_enhanced_viewer PRIVATE openrac_shader_recipes)

target_link_libraries(openrac_renderer_vulkan PRIVATE openrac_shader_data)
target_compile_definitions(openrac_renderer_vulkan PRIVATE
  OPENRAC_SHADER_RUNTIME_COMPILER=$<BOOL:${OPENRAC_SHADER_RUNTIME_COMPILER}>)
if(OPENRAC_SHADER_RUNTIME_COMPILER)
  target_link_libraries(openrac_renderer_vulkan PRIVATE openrac_shader_backend)
endif()

set(package_dir "${generated}/shader_package")
set(package_source "${package_dir}/shader_package_data.cpp")
if(OPENRAC_SHADER_PACKAGE)
  set(shader_needs_host_compiler "${CMAKE_CROSSCOMPILING}")
  # macOS architecture selection does not set CMAKE_CROSSCOMPILING. Universal
  # tools can run locally when they include the host architecture.
  if(APPLE AND CMAKE_OSX_ARCHITECTURES
      AND NOT "${CMAKE_HOST_SYSTEM_PROCESSOR}" IN_LIST CMAKE_OSX_ARCHITECTURES)
    set(shader_needs_host_compiler TRUE)
  endif()
  if(OPENRAC_SHADER_COMPILER)
    set(compiler "${OPENRAC_SHADER_COMPILER}")
    set(compiler_dependency "${compiler}")
  elseif(shader_needs_host_compiler)
    include(ExternalProject)
    # The host's compiler on PATH first: the target's toolchain (the NDK's Clang) has no host
    # C library of its own.
    set(path_only NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH NO_CMAKE_FIND_ROOT_PATH)
    find_program(shader_host_cc NAMES clang cc gcc ${path_only})
    find_program(shader_host_cxx NAMES clang++ c++ g++ ${path_only})
    find_program(shader_host_cc NAMES clang cc gcc NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    find_program(shader_host_cxx NAMES clang++ c++ g++ NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(host_dir "${CMAKE_CURRENT_BINARY_DIR}/shader-compiler-host")
    set(host_args
      "-DCMAKE_C_COMPILER:FILEPATH=${shader_host_cc}"
      "-DCMAKE_CXX_COMPILER:FILEPATH=${shader_host_cxx}"
      "-DCMAKE_BUILD_TYPE:STRING=Release" "-DCMAKE_TOOLCHAIN_FILE:FILEPATH="
      "-DOPENRAC_SHADER_PACKAGE:BOOL=OFF" "-DOPENRAC_PORT_GAMES:BOOL=OFF"
      "-DOPENRAC_ENHANCED_RENDERING:BOOL=${OPENRAC_ENHANCED_RENDERING}"
      "-DOPENRAC_FSR3:BOOL=${OPENRAC_FSR3}"
      "-DOPENRAC_SHADER_OPTIMIZE:BOOL=${OPENRAC_SHADER_OPTIMIZE}"
      "-DPython3_EXECUTABLE:FILEPATH=${Python3_EXECUTABLE}")
    if(APPLE)
      list(APPEND host_args "-DCMAKE_OSX_ARCHITECTURES:STRING=${CMAKE_HOST_SYSTEM_PROCESSOR}")
    elseif(CMAKE_HOST_UNIX)
      # The tool opens no window: a Linux host without X11 or Wayland headers (the Android
      # build's runner) still configures SDL, which otherwise stops there.
      list(APPEND host_args "-DSDL_UNIX_CONSOLE_BUILD:BOOL=ON")
      # Its C++ runtime built in: a compiler newer than the system (pixi's) would otherwise
      # leave the tool asking for a libstdc++ the system lacks.
      if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
        list(APPEND host_args
          "-DCMAKE_EXE_LINKER_FLAGS:STRING=$ENV{LDFLAGS} -static-libstdc++ -static-libgcc")
      endif()
    endif()
    # Reuse the parent's pinned dependency sources, with independent native build files.
    get_cmake_property(shader_variables VARIABLES)
    foreach(variable IN LISTS shader_variables)
      # Read only *_SOURCE_DIR values: reading every variable trips CMake 4's
      # deprecated-variable policy (CMP0218).
      if(NOT variable MATCHES "^([a-zA-Z0-9_]+)_SOURCE_DIR$")
        continue()
      endif()
      string(TOUPPER "${CMAKE_MATCH_1}" dependency)
      if(IS_DIRECTORY "${${variable}}" AND NOT dependency MATCHES "^(FETCHCONTENT|OPENRAC_PORT|CMAKE)")
        list(APPEND host_args "-DFETCHCONTENT_SOURCE_DIR_${dependency}:PATH=${${variable}}")
      endif()
    endforeach()
    if(CMAKE_HOST_WIN32)
      set(host_executable "${host_dir}/openrac-shader-compiler.exe")
    else()
      set(host_executable "${host_dir}/openrac-shader-compiler")
    endif()
    ExternalProject_Add(openrac_shader_compiler_host
      SOURCE_DIR "${PROJECT_SOURCE_DIR}" BINARY_DIR "${host_dir}"
      CMAKE_GENERATOR Ninja CMAKE_ARGS ${host_args} "-DCMAKE_INSTALL_PREFIX:PATH=<INSTALL_DIR>"
      BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target openrac-shader-compiler
      BUILD_BYPRODUCTS "${host_executable}" BUILD_ALWAYS TRUE INSTALL_COMMAND "")
    set(compiler "${host_executable}")
    set(compiler_dependency "${host_executable}")
  else()
    set(compiler "$<TARGET_FILE:openrac-shader-compiler>")
    set(compiler_dependency openrac-shader-compiler)
  endif()
  add_custom_command(OUTPUT "${package_dir}/shader_package_data.cpp"
    BYPRODUCTS "${package_dir}/shaders.bin" "${package_dir}/shaders.json" "${package_dir}/shader-compiler.log"
    COMMAND "${compiler}" --output "${package_dir}" --expect-fingerprint "${version}"
    DEPENDS ${compiler_dependency} ${shader_inputs} "${generated}/shader_package_version.h"
    COMMENT "Compiling OpenRAC Vulkan shader variants" VERBATIM)
else()
  set(package_source polaris/backends/vulkan/pipelines/empty_shader_package.cpp)
endif()
# The package is the same for every game and version of a build, so it is one shared library,
# libopenrac-shaders, beside the programs (on Android in the APK's library folder), not a copy in
# each program. iOS builds one game into its app, so the package stays built in there.
option(OPENRAC_SHARED_SHADER_PACKAGE "Shaders as one shared library beside the programs" ON)
if(OPENRAC_SHADER_PACKAGE AND OPENRAC_SHARED_SHADER_PACKAGE AND NOT OPENRAC_IOS)
  add_library(openrac_shader_package SHARED "${package_source}")
  # Only bytes and one C function, compiled as C: it needs no C++ runtime.
  set_source_files_properties("${package_source}" PROPERTIES LANGUAGE C)
  set_target_properties(openrac_shader_package PROPERTIES OUTPUT_NAME openrac-shaders)
  if(WIN32)
    target_compile_definitions(openrac_shader_package PRIVATE "OPENRAC_SHADER_PACKAGE_API=__declspec(dllexport)")
    openrac_windows_version_info(openrac_shader_package "OpenRAC Vulkan shaders")
  else()
    target_compile_definitions(openrac_shader_package PRIVATE
      "OPENRAC_SHADER_PACKAGE_API=__attribute__((visibility(\"default\")))")
  endif()
else()
  add_library(openrac_shader_package STATIC "${package_source}")
endif()
openrac_warnings(openrac_shader_package)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  # The generated archive is one contiguous literal, beyond the standard's minimum supported size.
  target_compile_options(openrac_shader_package PRIVATE -Wno-overlength-strings)
endif()
add_library(openrac_builtin_shaders STATIC
  polaris/backends/vulkan/pipelines/builtin_shader_package.cpp
  polaris/backends/vulkan/pipelines/error_shader.cpp)
target_link_libraries(openrac_builtin_shaders PUBLIC openrac_shader_data openrac_shader_package)
openrac_warnings(openrac_builtin_shaders)
target_link_libraries(openrac_renderer_vulkan PRIVATE openrac_builtin_shaders)
if(OPENRAC_SHADER_PACKAGE)
  openrac_add_test(shader_package
    LIBS openrac_shader_package_writer openrac_builtin_shaders openrac_shader_backend)
  openrac_add_test(shader_package_vulkan LIBS openrac_renderer openrac_platform openrac_shader_recipes)
  openrac_add_test(shader_error INCLUDES "${generated}"
    LIBS openrac_renderer openrac_platform openrac_builtin_shaders)
  openrac_add_test_run(shader_error_strict shader_error --strict)
  set_tests_properties(shader_error shader_error_strict PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT
    "OPENRAC_ENHANCED=0;OPENRAC_VULKAN_PIPELINE_CACHE=0")
  set_property(TEST shader_error_strict APPEND PROPERTY ENVIRONMENT "OPENRAC_SHADER_PACKAGE_STRICT=1")
  if(TEST fsr3_shaders)
    set_property(TEST fsr3_shaders APPEND PROPERTY ENVIRONMENT "OPENRAC_SHADER_PACKAGE_STRICT=1")
  endif()
  openrac_add_test_run(shader_package_vulkan_fp32 shader_package_vulkan)
  openrac_add_test_run(shader_package_vulkan_compatibility shader_package_vulkan)
  set_tests_properties(shader_package_vulkan_compatibility PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT
    "OPENRAC_ENHANCED=0;OPENRAC_VULKAN_PIPELINE_CACHE=0;OPENRAC_SHADER_PACKAGE_STRICT=1")
  set_tests_properties(shader_package_vulkan_fp32 PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT
    "OPENRAC_ENHANCED=1;OPENRAC_VULKAN_PIPELINE_CACHE=0;OPENRAC_SHADER_PACKAGE_STRICT=1;OPENRAC_GPU_MATERIALS_OFF=1;OPENRAC_RENDER_OPT_OFF=shader-float16,vk-draw-uniform")
  set_tests_properties(shader_package_vulkan PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT
    "OPENRAC_ENHANCED=1;OPENRAC_VULKAN_PIPELINE_CACHE=0;OPENRAC_SHADER_PACKAGE_STRICT=1")
endif()
