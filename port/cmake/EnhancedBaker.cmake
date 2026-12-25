# SPDX-License-Identifier: GPL-3.0-or-later
# Native enhanced-baker executable, Android packaging and launcher-flow regression tests.
# This executable uses only the viewer's CPU level loader; it never opens a
# window or creates a graphics context. Embree stays out of viewer/game targets.
if(OPENRAC_PROBE_BAKER)
  set(baker_dir "${CMAKE_CURRENT_SOURCE_DIR}/polaris/enhanced/tools/baker")
  set(debug_preview_html "${baker_dir}/debug_preview.html")
  set(debug_preview_css "${baker_dir}/preview/layout.css")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${debug_preview_html}" "${debug_preview_css}")
  file(READ "${debug_preview_html}" OPENRAC_DEBUG_PREVIEW_HTML)
  file(READ "${debug_preview_css}" preview_style)
  string(REPLACE "__PREVIEW_STYLE__" "${preview_style}"
    OPENRAC_DEBUG_PREVIEW_HTML "${OPENRAC_DEBUG_PREVIEW_HTML}")
  set(debug_preview_scripts "")
  foreach(name IN ITEMS hint_profile hint_fit hint_handles hint_editor structure_editor reflection_editor)
    set(preview_script "${baker_dir}/preview/${name}.js")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${preview_script}")
    file(READ "${preview_script}" preview_source)
    string(APPEND debug_preview_scripts "${preview_source}\n")
  endforeach()
  string(REPLACE "__GI_HINTS_SCRIPT__" "${debug_preview_scripts}"
    OPENRAC_DEBUG_PREVIEW_HTML "${OPENRAC_DEBUG_PREVIEW_HTML}")
  configure_file(polaris/enhanced/tools/baker/output/debug_preview_html.h.in
    generated/debug_preview_html.h @ONLY)
  add_executable(openrac-enhanced-baker
    # Entry points and batch execution.
    polaris/enhanced/tools/baker/batch.cpp
    polaris/enhanced/tools/baker/batch_command.cpp
    polaris/enhanced/tools/baker/main.cpp
    polaris/enhanced/tools/baker/probe_device.cpp
    # Pipeline.
    polaris/enhanced/tools/baker/pipeline/bake_json.cpp
    polaris/enhanced/tools/baker/pipeline/coordinator.cpp
    polaris/enhanced/tools/baker/pipeline/coordinator_protocol.cpp
    polaris/enhanced/tools/baker/pipeline/coordinator_streams.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_cache.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_config.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_events.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_level.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_sources.cpp
    polaris/enhanced/tools/baker/pipeline/pipeline_system.cpp
    polaris/enhanced/tools/baker/pipeline/stage_file.cpp
    # Sources.
    polaris/enhanced/tools/baker/sources/emission_audit.cpp
    polaris/enhanced/tools/baker/sources/emission_catalog.cpp
    polaris/enhanced/tools/baker/sources/emission_migration.cpp
    polaris/enhanced/tools/baker/sources/emission_prepare.cpp
    polaris/enhanced/tools/baker/sources/emission_review.cpp
    polaris/enhanced/tools/baker/sources/emission_textures.cpp
    polaris/enhanced/tools/baker/sources/interior_inputs.cpp
    polaris/enhanced/tools/baker/sources/interior_prepare.cpp
    polaris/enhanced/tools/baker/sources/interior_sources.cpp
    polaris/enhanced/tools/baker/sources/interior_stage.cpp
    # Planning.
    polaris/enhanced/tools/baker/planning/automatic_plan.cpp
    polaris/enhanced/tools/baker/planning/batch_grids.cpp
    polaris/enhanced/tools/baker/planning/brick_placement.cpp
    polaris/enhanced/tools/baker/planning/coverage_hints.cpp
    polaris/enhanced/tools/baker/planning/structure_hints.cpp
    polaris/enhanced/tools/baker/planning/structure_render_picks.cpp
    polaris/enhanced/tools/baker/planning/coverage_stage.cpp
    polaris/enhanced/tools/baker/planning/final_plan.cpp
    polaris/enhanced/tools/baker/planning/floor_matching.cpp
    polaris/enhanced/tools/baker/planning/medial_report.cpp
    polaris/enhanced/tools/baker/planning/region_boxes.cpp
    polaris/enhanced/tools/baker/planning/region_coverage.cpp
    polaris/enhanced/tools/baker/planning/region_merge.cpp
    polaris/enhanced/tools/baker/planning/region_partition.cpp
    polaris/enhanced/tools/baker/planning/region_plan.cpp
    polaris/enhanced/tools/baker/planning/region_plan_report.cpp
    polaris/enhanced/tools/baker/planning/region_refine.cpp
    polaris/enhanced/tools/baker/planning/region_seeds.cpp
    polaris/enhanced/tools/baker/planning/surface_apron.cpp
    # Output.
    polaris/enhanced/tools/baker/output/gi_hint_report.cpp
    polaris/enhanced/tools/baker/output/original_texture_cache.cpp
    polaris/enhanced/tools/baker/output/gi_support_audit.cpp
    polaris/enhanced/tools/baker/output/structure_placement_report.cpp
    polaris/enhanced/tools/baker/output/batch_registration.cpp
    polaris/enhanced/tools/baker/output/debug_preview.cpp
    polaris/enhanced/tools/baker/output/debug_medial.cpp
    polaris/enhanced/tools/baker/output/debug_spatial.cpp
    polaris/enhanced/tools/baker/output/environment_stage.cpp
    polaris/enhanced/tools/baker/output/environment_water_inputs.cpp
    polaris/enhanced/tools/baker/output/probe_output.cpp
    polaris/enhanced/tools/baker/output/probe_packaging.cpp
    polaris/enhanced/tools/baker/output/report.cpp
    polaris/enhanced/tools/baker/output/report_storage.cpp
    # Water.
    polaris/enhanced/tools/water/water_bake.cpp
    polaris/enhanced/tools/water/water_fields.cpp
    polaris/enhanced/tools/water/water_input.cpp
    polaris/enhanced/tools/water/water_mesh.cpp
    polaris/enhanced/tools/water/water_output.cpp
    polaris/enhanced/tools/water/water_raster.cpp
    polaris/enhanced/tools/water/pokitaru_coast.cpp
    polaris/enhanced/tools/water/coastal_wave.cpp
    polaris/enhanced/tools/water/water_source.cpp
    polaris/enhanced/tools/water/water_source_image.cpp
    polaris/enhanced/tools/water/water_source_strips.cpp
    polaris/enhanced/tools/water/water_source_tiles.cpp
  )
  target_include_directories(openrac-enhanced-baker PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_link_libraries(openrac-enhanced-baker PRIVATE openrac_probe_scene openrac_probe_bake
    openrac_interior_inference openrac_assets_world openrac_astc_encode openrac_stb embree)
  target_link_libraries(openrac-enhanced-baker PRIVATE openrac_vulkan openrac_platform openrac_sdl3)
  openrac_warnings(openrac-enhanced-baker)
  openrac_windows_version_info(openrac-enhanced-baker "OpenRAC Enhanced graphics baker")
  if(Python3_FOUND AND NOT ANDROID)
    add_test(NAME enhanced_original_texture_cache COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/polaris/enhanced/tools/baker/test_original_texture_cache.py"
      "$<TARGET_FILE:openrac-enhanced-baker>")
    add_test(NAME enhanced_water_sources COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/polaris/enhanced/tools/baker/test_water_sources.py"
      "$<TARGET_FILE:openrac-enhanced-baker>")
    # Process startup and Tracy instrumentation slow down when CI runs bake groups together.
    set_tests_properties(enhanced_water_sources PROPERTIES TIMEOUT 60)
    add_test(NAME enhanced_baker_cli COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/polaris/enhanced/tools/baker/test_baker_cli.py"
      "$<TARGET_FILE:openrac-enhanced-baker>")
    set_tests_properties(enhanced_baker_cli PROPERTIES TIMEOUT 120)
    add_test(NAME enhanced_baker_pipeline COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/polaris/enhanced/tools/baker/test_native_pipeline.py"
      "$<TARGET_FILE:openrac-enhanced-baker>")
    set_tests_properties(enhanced_baker_pipeline PROPERTIES TIMEOUT 120)
    add_test(NAME enhanced_baker_pin COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/polaris/enhanced/tools/baker/test_baker_pin.py"
      "$<TARGET_FILE:openrac-enhanced-baker>")
    set_tests_properties(enhanced_baker_pin PROPERTIES TIMEOUT 120)
    set_property(TEST enhanced_water_sources enhanced_baker_cli enhanced_baker_pipeline enhanced_baker_pin
      APPEND PROPERTY LABELS baker)
    if(WIN32)
      set_tests_properties(enhanced_water_sources enhanced_baker_cli enhanced_baker_pipeline enhanced_baker_pin PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:embree>")
    endif()
  endif()
  if(ANDROID)
    # Android runs programs only from the app's library folder: named like a library, as the
    # games' -cli programs are (cmake/Games.cmake), finding libc++_shared.so beside it.
    set_target_properties(openrac-enhanced-baker PROPERTIES OUTPUT_NAME "libopenrac-enhanced-baker.so"
                                                        BUILD_RPATH "\$ORIGIN")
  endif()
endif()
