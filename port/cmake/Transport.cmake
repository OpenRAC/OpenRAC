# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# One TLS client on desktop and mobile. The release archive includes the generated PSA sources.
include(FetchContent)
FetchContent_Declare(mbedtls
  URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
  URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(openrac_ca
  URL https://curl.se/ca/cacert-2026-12-03.pem
  URL_HASH SHA256=e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12
  DOWNLOAD_NAME cacert.pem DOWNLOAD_NO_EXTRACT TRUE)

# Keep the library's generic option names local to its subdirectory.
function(openrac_transport_dependencies)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(ENABLE_PROGRAMS OFF)
  set(ENABLE_TESTING OFF)
  set(MBEDTLS_FATAL_WARNINGS OFF)
  set(USE_SHARED_MBEDTLS_LIBRARY OFF)
  set(USE_STATIC_MBEDTLS_LIBRARY ON)
  # Clang's GNU driver on Windows simulates MSVC, so mbedTLS takes it for MSVC and adds /W3 /utf-8,
  # which that driver reads as files. Without the simulated name, mbedTLS sees Clang.
  if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    set(CMAKE_C_SIMULATE_ID "")
  endif()
  FetchContent_MakeAvailable(mbedtls openrac_ca)
  configure_file("${mbedtls_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/mbedtls/LICENSE.txt" COPYONLY)
  # A byte array avoids string literal size limits and needs no installed path on phones.
  file(READ "${openrac_ca_SOURCE_DIR}/cacert.pem" roots HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," roots "${roots}")
  string(REPLACE "0x0a," "0x0a,\n" roots "${roots}")
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/openrac_ca.h"
       CONTENT "static const unsigned char openrac_ca[] = { @roots@ 0 };\n" @ONLY)
endfunction()
openrac_transport_dependencies()

add_library(openrac_transport STATIC game/common/net/transport.c game/common/net/pins.cpp)
target_include_directories(openrac_transport PUBLIC game/common/include
                           PRIVATE game/common "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(openrac_transport PRIVATE MbedTLS::mbedtls)
if(WIN32)
  target_link_libraries(openrac_transport PRIVATE ws2_32)
endif()
openrac_warnings(openrac_transport)

# Python's TLS server uses the upstream test pair. All connections stay on loopback.
FetchContent_GetProperties(mbedtls SOURCE_DIR mbedtls_root)
openrac_add_test(transport NO_TEST LIBS openrac_transport Threads::Threads)
add_test(NAME transport COMMAND "${Python3_EXECUTABLE}"
  "${PROJECT_SOURCE_DIR}/tests/transport_loopback.py" "$<TARGET_FILE:transport_test>"
  "${mbedtls_root}/framework/data_files")
set_tests_properties(transport PROPERTIES TIMEOUT 30)
