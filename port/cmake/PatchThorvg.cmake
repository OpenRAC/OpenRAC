# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors

find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${PATCH}"
  WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE already_applied ERROR_QUIET)
if(NOT already_applied STREQUAL "0")
  execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${PATCH}"
    WORKING_DIRECTORY "${SOURCE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
endif()
