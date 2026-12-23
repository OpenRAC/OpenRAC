# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# Warnings for the port's own code. Generated game code gets its own, looser
# set (games/*.cmake): it is the decompilation's C, read as it is.

# A player's text must never reach a printf-style call as its format.
set(OPENRAC_C_FORMAT_CHECK "$<$<COMPILE_LANG_AND_ID:C,AppleClang,Clang,GNU>:-Wformat;-Werror=format-security>")

function(openrac_warnings target)
  if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(${target} PRIVATE /W4)
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wshadow "${OPENRAC_C_FORMAT_CHECK}"
      $<$<COMPILE_LANGUAGE:CXX>:-Wpedantic -Wconversion -Wno-sign-conversion>)
  endif()
  # The console multiplies and then adds; a fused multiply-add rounds differently.
  if(NOT MSVC)
    target_compile_options(${target} PRIVATE -ffp-contract=off)
  endif()
endfunction()
