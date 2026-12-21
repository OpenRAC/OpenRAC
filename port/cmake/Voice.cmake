# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# Voice input and DSP are separate from the game's SDL output. No second engine or file codecs.
include(FetchContent)
FetchContent_Declare(miniaudio
  URL https://raw.githubusercontent.com/mackron/miniaudio/877ea4a7c2601c7b0f2a44e83dfac42e6470fea6/miniaudio.h
  URL_HASH SHA256=6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e
  DOWNLOAD_NAME miniaudio.h DOWNLOAD_NO_EXTRACT TRUE)
FetchContent_MakeAvailable(miniaudio)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/voice_miniaudio.c"
     CONTENT "#define MINIAUDIO_IMPLEMENTATION\n#include <miniaudio.h>\n" @ONLY)
add_library(openrac_miniaudio STATIC "${CMAKE_CURRENT_BINARY_DIR}/generated/voice_miniaudio.c")
target_include_directories(openrac_miniaudio SYSTEM PUBLIC "${miniaudio_SOURCE_DIR}")
target_compile_definitions(openrac_miniaudio PUBLIC MA_NO_ENGINE MA_NO_RESOURCE_MANAGER
  MA_NO_NODE_GRAPH MA_NO_DECODING MA_NO_ENCODING MA_NO_GENERATION)
target_link_libraries(openrac_miniaudio PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
if(APPLE)
  target_link_libraries(openrac_miniaudio PRIVATE "-framework CoreAudio" "-framework AudioToolbox"
    "-framework CoreFoundation")
endif()

option(OPENRAC_SYSTEM_OPUS "Use a locally installed Opus 1.6.1 for voice" OFF)
if(OPENRAC_SYSTEM_OPUS)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VOICE_OPUS REQUIRED IMPORTED_TARGET opus=1.6.1)
  set(voice_codec PkgConfig::VOICE_OPUS)
else()
  FetchContent_Declare(opus
    URL https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
    URL_HASH SHA256=6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  function(openrac_voice_codec)
    set(OPUS_BUILD_TESTING OFF)
    set(OPUS_BUILD_PROGRAMS OFF)
    set(OPUS_BUILD_SHARED_LIBRARY OFF)
    set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF)
    set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF)
    FetchContent_MakeAvailable(opus)
    configure_file("${opus_SOURCE_DIR}/COPYING" "${CMAKE_BINARY_DIR}/licenses/opus/LICENSE.txt" COPYONLY)
  endfunction()
  openrac_voice_codec()
  set(voice_codec opus)
endif()

add_library(openrac_voice STATIC voice/codec.cpp voice/datagram.cpp voice/device.cpp
  voice/jitter.cpp voice/mixer.cpp voice/session.cpp voice/spatial.cpp voice/transport.cpp)
target_include_directories(openrac_voice PUBLIC "${PROJECT_SOURCE_DIR}" game/common/include)
target_link_libraries(openrac_voice PUBLIC openrac_miniaudio ${voice_codec}
  PRIVATE MbedTLS::mbedcrypto Threads::Threads)
if(APPLE)
  target_sources(openrac_voice PRIVATE voice/permission.mm)
  set_target_properties(openrac_voice PROPERTIES OBJCXX_STANDARD 20)
  target_link_libraries(openrac_voice PRIVATE "-framework AVFoundation" "-framework Foundation")
elseif(ANDROID)
  target_link_libraries(openrac_voice PRIVATE openrac_sdl3 log android)
elseif(WIN32)
  target_compile_definitions(openrac_voice PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(openrac_voice PRIVATE ws2_32)
endif()
openrac_warnings(openrac_voice)
openrac_add_test(voice LIBS openrac_voice)
