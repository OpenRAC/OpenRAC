# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# What drawing costs, measured and switched: the optimisation registry, which every render
# optimisation registers with (polaris/core/settings/render_opt.h, docs/port/RENDER_PERF.md), and its tests.
#
#   openrac_render_opt  the registry: a library of its own, apart from openrac_renderer, because it
#                       has no GPU or window in it and its tests run in the headless preset too
#                       (the renderer module's one other target besides openrac_renderer_world
#                       and openrac_renderer_vulkan)
#
# The renderers link it where they exist, so that their draw code can ask it. Tests:
#
#   render_opt              the table and OPENRAC_RENDER_OPT_OFF's parsing, everywhere
#   render_opt_environment  the variable read and applied, as this file sets it
#   render_opt_vulkan       the Vulkan backend's render counters follow the draws (skipped, 77,
#                           where Vulkan cannot open)
#   vulkan_buffer           a static buffer's data drawn through the backend's
#                           changes to where it keeps it (skipped, 77, where Vulkan cannot open)
#   vulkan_present          the one copy to the screen against the two it replaces, on stand-ins
#                           of the screen (skipped, 77, where Vulkan cannot open)
#   cull_coverage           the zero-coverage cull's CPU reference against a software rasteriser,
#                           everywhere
#   vulkan_present_timing   the device opened with each presentation extension switched off, and
#                           presenting (skipped, 77, where Vulkan cannot open)
#
# Included from port/CMakeLists.txt after cmake/Window.cmake, with or without the window.

include_guard(GLOBAL)

add_library(openrac_render_opt STATIC polaris/core/settings/render_opt.cpp)
target_link_libraries(openrac_render_opt PUBLIC openrac_common)
openrac_warnings(openrac_render_opt)

# The graph planner has no graphics API dependency; its validation tests also run headlessly.
add_library(openrac_renderer_graph STATIC
  polaris/core/graph/command_buffer.cpp polaris/core/graph/submission.cpp
  polaris/core/graph/frame_graph.cpp polaris/core/graph/ranges.cpp
  polaris/core/graph/compile.cpp polaris/core/graph/describe.cpp polaris/core/graph/frame_context.cpp)
target_link_libraries(openrac_renderer_graph PUBLIC openrac_common)
openrac_warnings(openrac_renderer_graph)
openrac_add_test(frame_graph LIBS openrac_renderer_graph)
openrac_add_test(frame_context LIBS openrac_renderer_graph)
openrac_add_test(graph_submission LIBS openrac_renderer_graph)
openrac_add_test(graph_breadcrumbs LIBS openrac_renderer_graph)
add_test(NAME render_graph_boundary
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_graph_boundary_test.py")

if(TARGET openrac_renderer_vulkan)
  target_link_libraries(openrac_renderer_vulkan PRIVATE openrac_renderer_graph)
endif()
if(TARGET openrac_vulkan)
  target_link_libraries(openrac_vulkan PUBLIC openrac_renderer_graph)
  openrac_add_test(graph_state_translation LIBS openrac_vulkan)
endif()

# Vulkan's build-time archive and optional runtime compiler share the CPU bytecode/reflection codec.
if(TARGET openrac_renderer_vulkan)
  include(ShaderCompiler)
endif()

# The renderers whose draw code asks the registry.
foreach(renderer openrac_renderer openrac_renderer_vulkan)
  if(TARGET ${renderer})
    target_link_libraries(${renderer} PUBLIC openrac_render_opt)
  endif()
endforeach()

if(TARGET openrac_renderer_vulkan)
  # With the Vulkan renderer, the same program also draws to check the counters (--vulkan).
  openrac_add_test(render_opt
    DEFINITIONS OPENRAC_RENDER_OPT_TEST_VULKAN=1
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  openrac_add_test_run(render_opt_vulkan render_opt --vulkan)
  set_tests_properties(render_opt_vulkan PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
else()
  openrac_add_test(render_opt LIBS openrac_render_opt)
endif()

# One entry and one name that is no entry's: the unknown one is warned of and ignored
# (tests/render_opt_test.cpp, kUnknownInEnvironment).
openrac_add_test_run(render_opt_environment render_opt --environment)
set_tests_properties(render_opt_environment PROPERTIES ENVIRONMENT
  "OPENRAC_RENDER_OPT_OFF=registry-selftest,no-such-optimisation")

openrac_add_test(render_test_shards INCLUDES .)
openrac_add_test(render_baseline_file INCLUDES .)

# ---- The benchmark and the equivalence harness (tests/render_fixture.h's synthetic scene) ----
#
#   openrac_render_bench       draws the scene and prints its frames and counters as JSON lines
#                              (port/tools/perf/render_bench.py runs it over a matrix)
#   render_bench_smoke         ten frames of it at 160x90, to keep it working
#   render_equivalence_vulkan* two registry halves on against off, frame by frame
#
# Both draw on the Vulkan renderer through the scene's renderer, so they exist where both do; both
# exit 77 (skipped) where Vulkan cannot open. The equivalence test is written out rather than
# made by openrac_add_test, whose test takes the program's name (PROGRESS.md's follow-ups ask
# cmake/Tests.cmake for a NAME option).
if(TARGET openrac_renderer_vulkan AND TARGET openrac_viewer_lib)
  add_executable(openrac_render_bench tests/render_bench.cpp)
  target_link_libraries(openrac_render_bench PRIVATE
    openrac_viewer_lib openrac_platform)
  openrac_warnings(openrac_render_bench)
  # A build of the test programs alone (the *_test targets, as CI's Fedora job builds them) builds
  # the benchmark too, which render_bench_smoke runs.
  add_custom_target(render_bench_test)
  add_dependencies(render_bench_test openrac_render_bench)
  # Keep the large scene's batched draws, culling and texture reupload out of the pixel matrix.
  # Written out: it runs the benchmark, a program of its own, not a <subject>_test.
  add_test(NAME render_bench_smoke
           COMMAND openrac_render_bench --frames 10 --warmup 2 --size 160x90 --scenario reupload)
  set_tests_properties(render_bench_smoke PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")

  openrac_add_test(render_equivalence_support
    LIBS openrac_renderer openrac_renderer_vulkan openrac_platform)
  set_tests_properties(render_equivalence_support PROPERTIES SKIP_RETURN_CODE 77
    LABELS render-equivalence-focused FIXTURES_SETUP render_equivalence_features ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")

  openrac_add_test(render_equivalence
    LIBS openrac_viewer_lib openrac_platform NO_TEST)
  # GpuTests gives this process a private, initially empty shader/pipeline cache.
  set(equivalence_baselines "${CMAKE_CURRENT_BINARY_DIR}/test-cache/equivalence-baselines.bin")
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-cache")
  openrac_add_test_run(render_equivalence_prepare_vulkan render_equivalence
    --prepare "${equivalence_baselines}")
  set_tests_properties(render_equivalence_prepare_vulkan PROPERTIES
    FIXTURES_SETUP render_equivalence_baselines PROCESSORS 2
    LABELS render-equivalence SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  option(OPENRAC_RENDER_EQUIVALENCE_FOUR_SHARDS
    "Run four software Vulkan equivalence shards instead of two" OFF)
  set(equivalence_tests render_equivalence_vulkan render_equivalence_vulkan_remaining)
  if(OPENRAC_RENDER_EQUIVALENCE_FOUR_SHARDS)
    list(APPEND equivalence_tests render_equivalence_vulkan_shard_2 render_equivalence_vulkan_shard_3)
  endif()
  list(LENGTH equivalence_tests shard_count)
  set(shard_index 0)
  foreach(test IN LISTS equivalence_tests)
    openrac_add_test_run("${test}" render_equivalence
      --baseline "${equivalence_baselines}" --shard "${shard_index}" "${shard_count}")
    math(EXPR shard_index "${shard_index} + 1")
  endforeach()
  if(OPENRAC_ENHANCED_RENDERING)
    openrac_add_test_run(shadow_scroll_vulkan render_equivalence --compatibility-baseline
      "${equivalence_baselines}.compatibility" --opt shadow-scroll-reuse)
    set_tests_properties(shadow_scroll_vulkan PROPERTIES SKIP_RETURN_CODE 77
      FIXTURES_REQUIRED render_equivalence_baselines ENVIRONMENT
      "OPENRAC_VULKAN_VALIDATION=1;OPENRAC_SCROLLING_SHADOWS=1")
  endif()
  # Tier T1 (Vulkan 1.1 with dynamic rendering through its extension) draws the same frames.
  add_test(NAME render_equivalence_tier1_vulkan COMMAND "${CMAKE_COMMAND}"
    "-DPROGRAM=$<TARGET_FILE:render_equivalence_test>" "-DBASELINES=${equivalence_baselines}"
    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/test-cache/equivalence-tier1.bin"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompareTierFrames.cmake")
  set_tests_properties(render_equivalence_tier1_vulkan PROPERTIES
    LABELS render-equivalence FIXTURES_REQUIRED render_equivalence_baselines ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1;OPENRAC_VULKAN_PIPELINE_CACHE=0")
  # The same without dynamic rendering, on render pass objects.
  add_test(NAME render_equivalence_render_passes_vulkan COMMAND "${CMAKE_COMMAND}"
    "-DPROGRAM=$<TARGET_FILE:render_equivalence_test>" "-DBASELINES=${equivalence_baselines}"
    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/test-cache/equivalence-render-passes.bin"
    -DRENDER_PASSES=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompareTierFrames.cmake")
  set_tests_properties(render_equivalence_render_passes_vulkan PROPERTIES
    LABELS render-equivalence FIXTURES_REQUIRED render_equivalence_baselines ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1;OPENRAC_VULKAN_PIPELINE_CACHE=0")
  # The pass tape is on only for Adreno before 650: forced on here, against secondary buffers.
  openrac_add_test_run(pass_tape_vulkan render_equivalence --opt vk-pass-tape)
  set_tests_properties(pass_tape_vulkan PROPERTIES SKIP_RETURN_CODE 77
    LABELS render-equivalence ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1;OPENRAC_PASS_TAPE=1")
  option(OPENRAC_VULKAN_TEST_SEED_CACHE
    "Seed selected Vulkan rendering tests from the local equivalence build" OFF)
  set(vulkan_seed_tests ${equivalence_tests})
  if(OPENRAC_VULKAN_TEST_SEED_CACHE)
    # Output tests with overlapping world shaders. Cache and cold-start tests
    # keep their own setup, and the baseline producer must start empty.
    foreach(test IN ITEMS shadow_scroll_vulkan early_lighting_vulkan surface_chain
        sky_chain sky_chain_separate sky_chain_scroll probe_gpu_vulkan
        hero_shadow_vulkan sun_shadow_vulkan)
      if(TEST "${test}")
        get_property(environment TEST "${test}" PROPERTY ENVIRONMENT)
        if("OPENRAC_VULKAN_VALIDATION=1" IN_LIST environment
            AND NOT environment MATCHES "(^|;)OPENRAC_VULKAN_PIPELINE_CACHE=")
          list(APPEND vulkan_seed_tests "${test}")
        endif()
      endif()
    endforeach()
  endif()
  set(equivalence_cache_dir "${CMAKE_CURRENT_BINARY_DIR}/test-cache/vulkan")
  add_test(NAME render_equivalence_seed_vulkan COMMAND "${CMAKE_COMMAND}"
    "-DCACHE_DIR=${equivalence_cache_dir}"
    "-DTESTS=${vulkan_seed_tests}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SeedEquivalenceCaches.cmake")
  set_tests_properties(render_equivalence_seed_vulkan PROPERTIES
    LABELS render-equivalence
    FIXTURES_REQUIRED render_equivalence_baselines
    FIXTURES_SETUP render_equivalence_caches)
  list(APPEND openrac_parallel_gpu_tests ${equivalence_tests})
  set_tests_properties(${equivalence_tests} PROPERTIES SKIP_RETURN_CODE 77
    LABELS render-equivalence ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  set_property(TEST ${vulkan_seed_tests} APPEND PROPERTY FIXTURES_REQUIRED render_equivalence_caches)
  if(OPENRAC_RENDER_EQUIVALENCE_FOUR_SHARDS)
    # Start the longest runnable tests first on a runner with no timing history.
    set_tests_properties(render_equivalence_prepare_vulkan PROPERTIES COST 90)
    set_tests_properties(${equivalence_tests} PROPERTIES COST 150)
    set_property(TEST ${equivalence_tests} APPEND PROPERTY ENVIRONMENT "LP_NUM_THREADS=1")
  endif()
endif()

# These deterministic image tests can overlap on software Vulkan. Keep cache and
# presentation tests on the shared lock; CTest --parallel still caps total processes.
foreach(test sun_shadow_vulkan sun_shadow_filter_reference_vulkan)
  if(TEST "${test}")
    list(APPEND openrac_parallel_gpu_tests "${test}")
  endif()
endforeach()
foreach(test probe_gpu_vulkan gtao_vulkan gtao_horizon_vulkan shadow_scroll_vulkan)
  if(TEST "${test}")
    # Reserve two scheduler slots for these heavier matrices.
    set_tests_properties("${test}" PROPERTIES PROCESSORS 2)
  endif()
endforeach()
if(TEST probe_gpu_vulkan)
  # This material matrix benefits from fewer Mesa workers even while running alone.
  set_property(TEST probe_gpu_vulkan APPEND PROPERTY ENVIRONMENT "LP_NUM_THREADS=2")
endif()

# ---- The backend's own behaviour, pinned for the render packages ----
#
#   vulkan_buffer   a static buffer drawn, rewritten in part, filled again, read through 8-bit
#                   indices and as a uniform block, frame after frame (tests/vulkan_buffer_test.cpp)
#   vulkan_present  the one copy to the screen against the two (tests/vulkan_present_test.cpp)
#   cull_coverage   the zero-coverage cull's CPU reference (polaris/core/gpu_draw.h) against a software
#                   rasteriser (tests/cull_coverage_test.cpp); no GPU, so every preset runs it
openrac_add_test(cull_coverage INCLUDES .)
#   vulkan_present_timing  the presentation extensions switched off one by one
if(TARGET openrac_renderer_vulkan)
  openrac_add_test(vulkan_buffer
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  set_tests_properties(vulkan_buffer PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  openrac_add_test(vulkan_present
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  set_tests_properties(vulkan_present PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  openrac_add_test_run(vulkan_present_swapchain vulkan_present --swapchain)
  set_tests_properties(vulkan_present_swapchain PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1;VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT")
  # vulkan_prewarm  a run's pipelines made again on the pre-warm worker in the next run, a damaged
  #                 manifest and one of a program no longer built ignored
  #                 (tests/vulkan_prewarm_test.cpp); its pipeline cache and manifest are its own
  openrac_add_test(vulkan_prewarm
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  set_tests_properties(vulkan_prewarm PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  openrac_add_test(vulkan_present_timing
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  set_tests_properties(vulkan_present_timing PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  # vulkan_hdr       HDR output's encode pass against common/hdr.h's arithmetic, on stand-ins of
  #                  the screen (tests/vulkan_hdr_test.cpp)
  # surface_format   the swapchain's format and colour space, SDR as before and HDR's fallbacks
  #                  (tests/surface_format_test.cpp); no GPU
  openrac_add_test(vulkan_hdr
    LIBS openrac_renderer openrac_platform openrac_renderer_vulkan)
  set_tests_properties(vulkan_hdr PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "OPENRAC_VULKAN_VALIDATION=1")
  openrac_add_test(surface_format LIBS openrac_renderer_vulkan)
  # spirv_cache  the SPIR-V cache: programs from it the same words as compiled afresh, its file
  #              read back, and a damaged, stale or colliding entry compiled afresh
  #              (tests/spirv_cache_test.cpp); it needs no GPU
  openrac_add_test(spirv_cache LIBS openrac_renderer_vulkan)
  openrac_add_test(shader_precision LIBS openrac_renderer_vulkan)
endif()

# Required feature owners run the comparisons that live outside the generic scene.
set(equivalence_feature_tests fsr3_motion fsr3_frame fsr3_sdk motion_blur
  effect_material surface_normals vulkan_uniform vulkan_present vulkan_present_timing
  shadow_scroll_vulkan vulkan_prewarm)
foreach(test IN LISTS equivalence_feature_tests)
  if(TEST "${test}" AND TEST render_equivalence_vulkan)
    set_property(TEST "${test}" APPEND PROPERTY FIXTURES_SETUP render_equivalence_features)
    set_property(TEST "${test}" APPEND PROPERTY LABELS render-equivalence-focused)
  endif()
endforeach()
if(TEST render_equivalence_vulkan)
  set_property(TEST ${equivalence_tests} APPEND PROPERTY
    FIXTURES_REQUIRED render_equivalence_features)
endif()
