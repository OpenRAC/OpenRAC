# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# How many jobs of each kind Ninja runs at once, sized to the memory and CPU threads this build can
# really use (tools/openrac_common/resources.py): a container's limit, a VM's own memory, what other
# work on the machine left free. A big machine keeps every thread busy; a small one runs fewer jobs
# at a time instead of running out of memory.
#
# Pools: openrac_hostgen (Games.cmake), openrac_compile and openrac_link (every target). With
# ThinLTO, OPENRAC_LTO_JOBS backend threads per link (Optimize.cmake). OPENRAC_BUILD_MEMORY_MB in
# the environment caps the memory; OPENRAC_HOSTGEN_PARALLEL sets the hostgen pool.

find_package(Python3 COMPONENTS Interpreter)

set(OPENRAC_HOSTGEN_POOL 1)
set(OPENRAC_COMPILE_POOL 0)
set(OPENRAC_LTO_JOBS 0)
if(Python3_Interpreter_FOUND)
  # A disc image for any game: its translation's assembly stage needs about 12 GB.
  set(plan_args plan)
  get_cmake_property(cache_names CACHE_VARIABLES)
  foreach(name IN LISTS cache_names)
    # Only the image names are read: an if() with AND reads both sides, and CMake 4.4 warns when
    # code reads its deprecated cache entries (CMP0218).
    if(NOT name MATCHES "^OPENRAC_.*_RETAIL_IMAGE$")
      continue()
    endif()
    if(${name})
      set(plan_args plan --disc)
      break()
    endif()
  endforeach()
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/openrac_common/resources.py" ${plan_args}
    OUTPUT_VARIABLE plan OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE plan_failed)
  if(NOT plan_failed AND plan MATCHES "hostgen=([0-9]+) compile=([0-9]+) link=([0-9]+) lto=([0-9]+)")
    set(OPENRAC_HOSTGEN_POOL ${CMAKE_MATCH_1})
    set(OPENRAC_COMPILE_POOL ${CMAKE_MATCH_2})
    set(link_pool ${CMAKE_MATCH_3})
    set(OPENRAC_LTO_JOBS ${CMAKE_MATCH_4})
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS openrac_compile=${OPENRAC_COMPILE_POOL} openrac_link=${link_pool})
    set(CMAKE_JOB_POOL_COMPILE openrac_compile)
    set(CMAKE_JOB_POOL_LINK openrac_link)
    message(STATUS "Build jobs: ${plan}")
  endif()
endif()
