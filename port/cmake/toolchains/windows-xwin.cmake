# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# Builds the Windows port on Linux, as CI's Windows build does (clang with the MSVC target), against
# the Windows SDK and C runtime that xwin downloads. For checking Windows code before a pull request;
# the Windows job of checks.yml stays the final proof.
#
#   xwin --accept-license splat --output ~/.xwin          once (Microsoft's licence)
#   cmake -S port -B port/build/windows -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/windows-xwin.cmake
#   cmake --build port/build/windows --target <target>
#
# Needs clang, lld (lld-link), llvm-rc, llvm-mt, llvm-ar and llvm-ranlib of one LLVM version. XWIN_DIR names
# the splat folder when it is not ~/.xwin.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

set(XWIN_DIR "$ENV{HOME}/.xwin" CACHE PATH "the folder xwin splat wrote")
if(NOT EXISTS "${XWIN_DIR}/crt/include")
  message(FATAL_ERROR "no Windows SDK at ${XWIN_DIR}: run xwin --accept-license splat --output ${XWIN_DIR}")
endif()

set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)
# The LLVM tools beside this clang (a distribution may keep them out of PATH, in llvm-<N>/bin).
execute_process(COMMAND clang -print-resource-dir OUTPUT_VARIABLE clang_resources OUTPUT_STRIP_TRAILING_WHITESPACE)
get_filename_component(llvm_bin "${clang_resources}/../../../bin" ABSOLUTE)
foreach(tool lld-link llvm-rc llvm-mt llvm-ar llvm-ranlib)
  string(MAKE_C_IDENTIFIER "${tool}" name)
  find_program(XWIN_${name} NAMES ${tool} HINTS "${llvm_bin}" REQUIRED)
endforeach()
set(CMAKE_LINKER "${XWIN_lld_link}")
set(CMAKE_RC_COMPILER "${XWIN_llvm_rc}")
set(CMAKE_MT "${XWIN_llvm_mt}")
set(CMAKE_AR "${XWIN_llvm_ar}")
set(CMAKE_RANLIB "${XWIN_llvm_ranlib}")

# xwin brings the release C runtime only (msvcrt, not msvcrtd): every build, CMake's own checks
# included, links it.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)

# The SDK's and the runtime's headers, as system headers so their warnings stay theirs, searched
# after clang's own as on Windows: with -isystem, the runtime's <immintrin.h> hid clang's, and
# lz4's _tzcnt_u64 became a call to a function no library has.
set(xwin_includes "")
foreach(dir crt/include sdk/include/ucrt sdk/include/um sdk/include/shared sdk/include/winrt)
  string(APPEND xwin_includes " -idirafter \"${XWIN_DIR}/${dir}\"")
endforeach()
set(CMAKE_C_FLAGS_INIT "${xwin_includes}")
set(CMAKE_CXX_FLAGS_INIT "${xwin_includes}")

# Their libraries, linked by lld.
set(xwin_libs "-fuse-ld=lld")
foreach(dir crt/lib/x86_64 sdk/lib/um/x86_64 sdk/lib/ucrt/x86_64)
  string(APPEND xwin_libs " -L\"${XWIN_DIR}/${dir}\"")
endforeach()
set(CMAKE_EXE_LINKER_FLAGS_INIT "${xwin_libs}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${xwin_libs}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${xwin_libs}")

# Look for libraries and headers in the SDK, programs on the host.
set(CMAKE_FIND_ROOT_PATH "${XWIN_DIR}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
