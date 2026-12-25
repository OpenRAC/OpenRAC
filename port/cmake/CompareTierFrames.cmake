# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors

# Draws the equivalence scenes as a tier T1 device (OPENRAC_VULKAN_VERSION=1.1) and checks the
# frames against BASELINES, drawn as the device is (tier T2 on lavapipe). The files' first three
# lines (identity, size, checksum) name how they were made; the frames after them must match.
# With RENDER_PASSES the device also goes without dynamic rendering, as an older phone's.
set(ENV{OPENRAC_VULKAN_VERSION} "1.1")
if(RENDER_PASSES)
  set(ENV{OPENRAC_VULKAN_RENDER_PASSES} "1")
endif()
execute_process(COMMAND "${PROGRAM}" --prepare "${OUTPUT}" RESULT_VARIABLE result)
if(result EQUAL 77)
  message("no Vulkan here: skipped")
  return()
endif()
if(NOT result EQUAL 0)
  message(FATAL_ERROR "the tier T1 run failed (${result})")
endif()

# Returns in `out` the frames of baseline file `path`: its bytes after the third line, as hex.
function(frames_of path out)
  file(STRINGS "${path}" header LIMIT_COUNT 3)
  set(skip 0)
  foreach(line IN LISTS header)
    string(LENGTH "${line}" length)
    math(EXPR skip "${skip} + ${length} + 1")
  endforeach()
  file(READ "${path}" bytes OFFSET ${skip} HEX)
  set(${out} "${bytes}" PARENT_SCOPE)
endfunction()

frames_of("${BASELINES}" tier2)
frames_of("${OUTPUT}" tier1)
if(tier2 STREQUAL "")
  message(FATAL_ERROR "no frames in ${BASELINES}")
endif()
if(NOT tier1 STREQUAL tier2)
  message(FATAL_ERROR "tier T1 draws other frames than ${BASELINES}")
endif()
message("tier T1 frames match")
