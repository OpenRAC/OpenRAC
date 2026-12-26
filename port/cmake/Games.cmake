# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# The games, each built from its decompilation's C: tools/hostgen writes the C
# again for the port (game memory, calls by code address), the build compiles
# it with the game's own host code and the library replacements every game
# shares, and links it into the game's program, openrac-<id>.
#
# A game is a directory port/game/<id>/ with a hostgen.json (its id, title,
# serial, decompilation, entry...), a libraries.tsv and, if it needs any, host
# C of its own in host/. Every such game whose decompilation is present is
# built; OPENRAC_<ID>_SOURCE (OPENRAC_RAC1_PAL_SOURCE, ...) points one at
# another copy of its decompilation (your own checkout, further along).
# A port that is only being tried has a hostgen.trial.json instead: nothing
# builds it but a folder that names it in OPENRAC_TRIAL_GAMES.
#
# The decompilations are only read: hostgen works on copies in the build tree.

find_package(Python3 COMPONENTS Interpreter REQUIRED)
include(MacApp)
include(Transport)
if(OPENRAC_IOS)
  include(IosApp)
endif()
include(Differences)

# How many hostgen translations Ninja runs at once. Their reading and writing of the C use every
# core, but their assembly stage is one process, and a second executable's translation (Up Your
# Arsenal's multiplayer game) is nothing else: one at a time, a game's two translations took as
# long as both. As many run side by side as the memory holds (BuildMemory.cmake), from one to four;
# OPENRAC_HOSTGEN_PARALLEL says otherwise. Each run picks its worker count when it starts, from the
# memory left then (hostgen --share, --reserve-mb).
set(OPENRAC_HOSTGEN_PARALLEL "" CACHE STRING "How many hostgen translations run at once (empty: as many as the memory holds, up to 4)")
if(OPENRAC_HOSTGEN_PARALLEL MATCHES "^[1-9][0-9]*$")
  set(openrac_hostgen_depth ${OPENRAC_HOSTGEN_PARALLEL})
else()
  set(openrac_hostgen_depth ${OPENRAC_HOSTGEN_POOL})
endif()
set_property(GLOBAL APPEND PROPERTY JOB_POOLS openrac_hostgen=${openrac_hostgen_depth})
# The memory the compiles beside a translation may take, at 0.5 GB each (resources.py COMPILE_MB).
math(EXPR openrac_hostgen_reserve "${OPENRAC_COMPILE_POOL} * 512")
set(openrac_hostgen_memory --share ${openrac_hostgen_depth} --reserve-mb ${openrac_hostgen_reserve})

set(OPENRAC_HOSTGEN  "${CMAKE_CURRENT_LIST_DIR}/../tools/hostgen/hostgen.py")
set(OPENRAC_PARITY   "${CMAKE_CURRENT_LIST_DIR}/../tools/versionmap/parity.py")
set(OPENRAC_GAME_DIR "${CMAKE_CURRENT_LIST_DIR}/../game")
set(OPENRAC_REPO_DIR "${CMAKE_CURRENT_LIST_DIR}/../..")

set(OPENRAC_TRIAL_GAMES "" CACHE STRING "Games to build as well whose port is being tried (port/game/<id>/hostgen.trial.json)")

# How the games' C is compiled: as the console's C expects (wrapping integers,
# signed char, no type-based aliasing, no fused multiply-add).
set(OPENRAC_GAME_C_FLAGS -fno-strict-aliasing -fwrapv -fsigned-char -ffp-contract=off)

# The library replacements every game shares (port/game/common/lib).
file(GLOB openrac_game_common_sources CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/common/lib/*.c"
     "${OPENRAC_GAME_DIR}/common/lib/*.cpp")
add_library(openrac_game_common STATIC ${openrac_game_common_sources})
# The 2D layer every game shares (port/ui, openrac/ui.h): built in, as its quads go through the
# recorder these replacements hold.
target_sources(openrac_game_common PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ui/ui.cpp")
target_include_directories(openrac_game_common PUBLIC "${OPENRAC_GAME_DIR}/common/include")
# openrac_ps2float: the console's float arithmetic, for the functions hostgen.json "ps2_float" names
# and the port's own C that computes as the console does (openrac/ps2float.h).
target_link_libraries(openrac_game_common PUBLIC openrac_runtime openrac_ps2float)
# The asset readers the library replacements use (the WAD decompressor).
if(TARGET openrac_assets_disc)
  target_link_libraries(openrac_game_common PUBLIC openrac_assets_disc)
  # program/levels.cpp reads a level's program from the player's image (load_level_program).
  target_compile_definitions(openrac_game_common PUBLIC OPENRAC_HAS_DISC=1)
endif()
# The multiplayer menus behind openrac/mp_front.h and openrac/mp_ui.h (lib/mp_front.cpp, mp_ui.cpp).
target_link_libraries(openrac_game_common PUBLIC openrac_mpui)
# The sound engine the sound library's replacement drives (lib/sound_engine.cpp).
target_link_libraries(openrac_game_common PUBLIC openrac_audio)
# The moby animation code the blend snapshot runs (lib/moby_snapshot.cpp).
if(TARGET openrac_assets_geometry)
  target_link_libraries(openrac_game_common PUBLIC openrac_assets_geometry)
endif()
target_compile_options(openrac_game_common PRIVATE ${OPENRAC_GAME_C_FLAGS})
openrac_warnings(openrac_game_common)

# The native UI core can be checked without game code, a window or the runtime library.
openrac_add_test(ui_core SOURCES tests/ui_core_test.cpp ui/ui.cpp
  INCLUDES . game/common/include runtime/include)

# The VAG streams of the sound engine, on a disc image the test writes.
openrac_add_test(sound_engine SOURCES "${CMAKE_CURRENT_LIST_DIR}/../tests/sound_engine_test.cpp"
  INCLUDES "${CMAKE_CURRENT_LIST_DIR}/.." LIBS openrac_game_common)

# The native sound client's answer/callback order, without a game or audio device.
openrac_add_test(snd_client SOURCES tests/snd_client_test.cpp tests/snd_client_rac2.c
                 INCLUDES game/rac2-ntsc/host LIBS openrac_game_common)

# The decomps are git submodules (docs/SOURCES.md). A build folder made before that keeps its old
# cached OPENRAC_<ID>_SOURCE; a submodule is empty until it is checked out, and upstream's own
# until OpenRAC's patches go on. hostgen then fails far from the cause (no units read: every
# libraries.tsv row "no function of this program"). Each is put right here: the path reset to the
# default, and the one tree checked out and patched as tools/sources.py init does (init itself
# also unapplies every other tree, which would undo work in progress in them).
function(openrac_fix_source id ID default)
  # OPENRAC_REPO_DIR ends in "/../..": compare normalized paths.
  cmake_path(SET default NORMALIZE "${default}")
  cmake_path(SET actual NORMALIZE "${OPENRAC_${ID}_SOURCE}")
  cmake_path(SET games NORMALIZE "${OPENRAC_REPO_DIR}/games")
  if(NOT EXISTS "${actual}/src" AND NOT actual STREQUAL default)
    message(STATUS "openrac-${id}: OPENRAC_${ID}_SOURCE was ${actual}, a path from before the decomps "
                   "became submodules: now ${default}")
    set(OPENRAC_${ID}_SOURCE "${default}" CACHE PATH "The decompilation openrac-${id} is built from" FORCE)
    set(actual "${default}")
  endif()
  file(RELATIVE_PATH rel "${games}" "${actual}")
  if(rel MATCHES "^\\.\\.")
    return()  # a decomp outside the checkout: the player's own, set up their way
  endif()
  cmake_path(GET games PARENT_PATH repo)
  if(NOT EXISTS "${actual}/.git")
    message(STATUS "openrac-${id}: checking out games/${rel}")
    execute_process(COMMAND git -c core.autocrlf=false submodule update --init --depth 1 -- "games/${rel}"
                    WORKING_DIRECTORY "${repo}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_VARIABLE err)
    if(failed)
      message(WARNING "openrac-${id}: could not check out games/${rel} (python3 tools/sources.py init): ${err}")
      return()
    endif()
  endif()
  file(GLOB patches "${actual}-patches/*.patch")
  if(NOT patches AND NOT IS_DIRECTORY "${actual}-patches/files")
    return()
  endif()
  # tools/sources.py apply records what it changed in the submodule's git folder.
  set(git_dir "${actual}/.git")
  if(NOT IS_DIRECTORY "${git_dir}")
    file(READ "${git_dir}" git_file)
    string(REGEX REPLACE "^gitdir: *([^\n]*).*" "\\1" git_dir "${git_file}")
    if(NOT IS_ABSOLUTE "${git_dir}")
      set(git_dir "${actual}/${git_dir}")
    endif()
  endif()
  if(EXISTS "${git_dir}/openrac-patches.json")
    file(READ "${git_dir}/openrac-patches.json" state)
    string(JSON files ERROR_VARIABLE no_files TYPE "${state}" files)
    string(JSON edit ERROR_VARIABLE no_edit GET "${state}" edit)
    if((NOT no_files AND files STREQUAL "ARRAY") OR (NOT no_edit AND edit))
      return()
    endif()
  endif()
  message(STATUS "openrac-${id}: applying OpenRAC's patches to games/${rel}")
  execute_process(COMMAND "${Python3_EXECUTABLE}" tools/sources.py apply "${rel}"
                  WORKING_DIRECTORY "${repo}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_VARIABLE err)
  if(failed)
    message(WARNING "openrac-${id}: could not apply the patches to games/${rel}: ${err}")
  endif()
endfunction()

# The port's own copies of headers of the decompilation that a hostgen.json names ("headers", which
# hostgen finds before the decompilation's), in OUT: an edit there changes the C hostgen writes, so
# hostgen runs again. The folder can be another version's (rac3-ntsc: ../rac3-pal/headers).
function(openrac_port_headers out json config_dir)
  string(JSON headers ERROR_VARIABLE no_headers GET "${json}" headers)
  set(files "")
  if(NOT no_headers)
    file(GLOB_RECURSE files CONFIGURE_DEPENDS "${config_dir}/${headers}/*.h")
  endif()
  set(${out} ${files} PARENT_SCOPE)
endfunction()

# OUT is ON when INTERFACE (hostgen.json "asm" "interface") has a function translated from the disc.
# One with none only holds what the disc's code says of the C's parameters: its program has no part.
function(openrac_interface_has_assembly out interface missing)
  set(${out} OFF PARENT_SCOPE)
  if(missing OR NOT EXISTS "${interface}")
    return()
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${interface}")
  file(STRINGS "${interface}" assembly REGEX "\"asm\":true" LIMIT_COUNT 1)
  if(assembly)
    set(${out} ON PARENT_SCOPE)
  endif()
endfunction()

function(openrac_add_game config)
  file(READ "${config}" json)
  string(JSON id GET "${json}" id)
  string(JSON source GET "${json}" source)
  get_filename_component(config_dir "${config}" DIRECTORY)
  string(TOUPPER "${id}" ID)
  string(REPLACE "-" "_" ID "${ID}")
  string(REPLACE "-" "_" target_id "${id}")
  set(OPENRAC_${ID}_SOURCE "${OPENRAC_REPO_DIR}/${source}" CACHE PATH
      "The decompilation openrac-${id} is built from")
  openrac_fix_source("${id}" "${ID}" "${OPENRAC_REPO_DIR}/${source}")
  set(game_source "${OPENRAC_${ID}_SOURCE}")
  # Where the game's setup wrote the assembly, if not in that decompilation (another copy of it).
  set(OPENRAC_${ID}_ASM_SOURCE "" CACHE PATH "Where openrac-${id}'s assembly is, if not in its decompilation")
  # The player's disc image, read for the instructions of the functions with no C (retail.py).
  set(OPENRAC_${ID}_RETAIL_IMAGE "" CACHE FILEPATH "The disc image openrac-${id}'s functions with no C are translated from")
  set(asm_source "${game_source}")
  set(asm_args "")
  if(OPENRAC_${ID}_ASM_SOURCE)
    set(asm_source "${OPENRAC_${ID}_ASM_SOURCE}")
    set(asm_args --asm-source "${asm_source}")
  endif()
  set(gen "${CMAKE_CURRENT_BINARY_DIR}/games/${id}/gen")

  if(NOT EXISTS "${game_source}")
    message(STATUS "openrac-${id}: not built, no decompilation at ${game_source}")
    return()
  endif()

  # What hostgen will write, known now so the build can depend on it. The listing follows
  # hostgen.json (its sources and skips), so a change there configures again.
  set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${config}")
  # So does rac3-pal's tables/frontbin_copies.tsv: a unit of its own for each row.
  get_filename_component(config_dir "${config}" DIRECTORY)
  if(EXISTS "${config_dir}/tables/frontbin_copies.tsv")
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${config_dir}/tables/frontbin_copies.tsv")
  endif()
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${OPENRAC_HOSTGEN}" --game "${config}"
            --source "${game_source}" --out "${gen}" --list
    OUTPUT_VARIABLE listing
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "hostgen could not list the sources of ${id}")
  endif()
  string(REPLACE "\n" ";" listing "${listing}")
  set(outputs "")
  set(sources "")
  foreach(file IN LISTS listing)
    if(file)
      list(APPEND outputs "${gen}/${file}")
      if(file MATCHES "\\.c$")
        list(APPEND sources "${gen}/${file}")
      endif()
    endif()
  endforeach()

  file(GLOB_RECURSE inputs CONFIGURE_DEPENDS
    "${game_source}/src/*.c" "${game_source}/src/*.h" "${game_source}/include/*.h"
    "${game_source}/candidates/*.c" "${game_source}/nonmatching/*.tsv" "${game_source}/nonmatching/*.c")
  # rac3-decomp's optional address view reads these in addition to src/ and include/.
  # Track the appearance of the exporter when switching from an address-named pin.
  if(id MATCHES "^rac3-")
    file(GLOB address_inputs CONFIGURE_DEPENDS
      "${game_source}/config/names.tsv" "${game_source}/config/mp_core/*.txt" "${game_source}/tests/mp_*.c"
      "${game_source}/tools/rename.py" "${game_source}/tools/symbols.py" "${game_source}/tools/names.py"
      "${game_source}/tools/srcfiles.py" "${game_source}/tools/targets.py" "${game_source}/tools/gp.py")
    list(APPEND inputs ${address_inputs})
  endif()
  # The decompilation's own tables that hostgen.json names.
  string(JSON catalogue_count ERROR_VARIABLE no_catalogues LENGTH "${json}" catalogues)
  if(NOT no_catalogues AND catalogue_count GREATER 0)
    math(EXPR last "${catalogue_count} - 1")
    foreach(i RANGE ${last})
      string(JSON catalogue GET "${json}" catalogues ${i})
      list(APPEND inputs "${game_source}/${catalogue}")
    endforeach()
  endif()
  # Alias tables ("aliases"): headers, or a build's table of derived values outside include/.
  string(JSON alias_count ERROR_VARIABLE no_aliases LENGTH "${json}" aliases)
  if(NOT no_aliases AND alias_count GREATER 0)
    math(EXPR last "${alias_count} - 1")
    foreach(i RANGE ${last})
      string(JSON alias_table GET "${json}" aliases ${i})
      if(EXISTS "${game_source}/${alias_table}")
        list(APPEND inputs "${game_source}/${alias_table}")
      endif()
    endforeach()
  endif()
  # The bodies of relocatable modules ("modules", hostgen's modules.py): the decompilation's tables of them, its
  # C++ sources, and the port's tables of their names.
  string(JSON module_names ERROR_VARIABLE no_modules GET "${json}" modules names)
  if(NOT no_modules)
    file(GLOB_RECURSE module_inputs CONFIGURE_DEPENDS "${game_source}/src/*.cc" "${config_dir}/${module_names}/*.tsv")
    list(APPEND inputs ${module_inputs} "${game_source}/config/levels/bodies.tsv"
         "${game_source}/config/levels/code_intervals.tsv" "${game_source}/config/boot/symbols.tsv")
  endif()
  string(JSON places ERROR_VARIABLE no_places GET "${json}" places)
  if(NOT no_places AND EXISTS "${game_source}/${places}")
    list(APPEND inputs "${game_source}/${places}")
  endif()
  string(JSON symbol_count ERROR_VARIABLE no_symbols LENGTH "${json}" symbols)
  if(NOT no_symbols AND symbol_count GREATER 0)
    math(EXPR last "${symbol_count} - 1")
    foreach(i RANGE ${last})
      string(JSON symbols GET "${json}" symbols ${i})
      if(EXISTS "${game_source}/${symbols}")
        list(APPEND inputs "${game_source}/${symbols}")
      endif()
    endforeach()
  endif()
  # The names the decompilation's build derives ("derived"): its build's table when that checkout
  # was built (the port's copy beside hostgen.json is among the tables below).
  string(JSON derived_build ERROR_VARIABLE no_derived GET "${json}" derived build)
  if(NOT no_derived AND EXISTS "${game_source}/${derived_build}")
    list(APPEND inputs "${game_source}/${derived_build}")
  endif()
  # The assembly the game's setup wrote (hostgen.json "asm", when enabled): functions with no C are
  # translated from it (asmc.py), so hostgen runs again when it changes. Missing directories (no
  # disc set up, as in CI) add nothing.
  string(JSON asm_enabled ERROR_VARIABLE no_asm GET "${json}" asm enabled)
  if(NOT no_asm AND asm_enabled)
    string(JSON asm_dirs LENGTH "${json}" asm dirs)
    if(asm_dirs GREATER 0)
      math(EXPR last "${asm_dirs} - 1")
      foreach(i RANGE ${last})
        string(JSON asm_dir GET "${json}" asm dirs ${i})
        if(IS_DIRECTORY "${asm_source}/${asm_dir}")
          file(GLOB_RECURSE asm_files CONFIGURE_DEPENDS "${asm_source}/${asm_dir}/*.s")
          list(APPEND inputs ${asm_files})
        endif()
      endforeach()
    endif()
    # The retail program itself (retail.py): the player's disc image (OPENRAC_<ID>_RETAIL_IMAGE,
    # which tools/build_port.py --disc sets), else the executable and level dumps the
    # decompilation's setup placed ("asm" "retail"). Where none is there, only the assembly counts.
    if(OPENRAC_${ID}_RETAIL_IMAGE)
      list(APPEND asm_args --retail-image "${OPENRAC_${ID}_RETAIL_IMAGE}")
      if(EXISTS "${OPENRAC_${ID}_RETAIL_IMAGE}")
        list(APPEND inputs "${OPENRAC_${ID}_RETAIL_IMAGE}")
      endif()
    else()
      string(JSON retail_exe ERROR_VARIABLE no_retail GET "${json}" asm retail exe)
      if(NOT no_retail AND EXISTS "${asm_source}/${retail_exe}")
        list(APPEND inputs "${asm_source}/${retail_exe}")
      endif()
      # The disc image the decompilation's setup links ("asm" "retail" "image"): hostgen runs again
      # when it appears or changes, so a build configured before it was linked is not left with
      # the stubs it wrote without it.
      string(JSON retail_image ERROR_VARIABLE no_retail GET "${json}" asm retail image)
      if(NOT no_retail)
        if(EXISTS "${asm_source}/${retail_image}")
          list(APPEND inputs "${asm_source}/${retail_image}")
        endif()
        get_filename_component(retail_image_dir "${asm_source}/${retail_image}" DIRECTORY)
        if(IS_DIRECTORY "${retail_image_dir}")
          list(APPEND inputs "${retail_image_dir}")
        endif()
      endif()
      string(JSON retail_dump ERROR_VARIABLE no_retail GET "${json}" asm retail dump)
      if(NOT no_retail AND IS_DIRECTORY "${asm_source}/${retail_dump}")
        file(GLOB retail_manifests CONFIGURE_DEPENDS "${asm_source}/${retail_dump}/level_*/manifest.json")
        list(APPEND inputs ${retail_manifests})
      endif()
    endif()
  endif()
  # hostgen's own code (in a function, CMAKE_CURRENT_LIST_DIR is the caller's directory, so the
  # tool's is taken from OPENRAC_HOSTGEN, set where this file was read), and the headers it reads
  # the decompilation with.
  get_filename_component(hostgen_dir "${OPENRAC_HOSTGEN}" DIRECTORY)
  file(GLOB tool CONFIGURE_DEPENDS "${hostgen_dir}/*.py" "${hostgen_dir}/include/*.h")
  # Its unit tests write nothing the build uses.
  list(FILTER tool EXCLUDE REGEX "/test_[^/]*\\.py$")
  file(GLOB tables CONFIGURE_DEPENDS "${config_dir}/*.json" "${config_dir}/*.tsv" "${config_dir}/tables/*"
       "${config_dir}/release/*" "${config_dir}/checks/*"
       "${config_dir}/hand/*" "${OPENRAC_GAME_DIR}/common/*.tsv")
  string(JSON query_points ERROR_VARIABLE no_query_points GET "${json}" play_queries)
  if(NOT no_query_points)
    list(APPEND tables "${config_dir}/${query_points}")
  endif()
  openrac_port_headers(port_headers "${json}" "${config_dir}")
  list(APPEND tables ${port_headers})
  # hostgen rewrites only the files whose text changed, so after an edit only
  # those recompile: the stamp says when it last ran, the files are byproducts
  # whose times the build looks at again.
  # Handwritten replacements can live below hand/functional and other subfolders.
  # Track their contents, not only the immediate directory entry, on edits.
  file(GLOB_RECURSE hand_inputs CONFIGURE_DEPENDS "${config_dir}/hand/*")
  # The primary release's, which this one reads in its own names ("hand_shared", release_hand.py).
  string(JSON hand_shared ERROR_VARIABLE no_hand_shared GET "${json}" hand_shared dir)
  if(NOT no_hand_shared)
    file(GLOB_RECURSE shared_hand CONFIGURE_DEPENDS "${config_dir}/${hand_shared}/*")
    list(APPEND hand_inputs ${shared_hand})
  endif()
  # The parity check reads the tables, headers and release names of the game's programs and the
  # game's reasons.
  string(REGEX REPLACE "-.*" "" parity_game "${id}")
  file(GLOB parity_inputs CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/${parity_game}-*/libraries.tsv"
       "${OPENRAC_GAME_DIR}/${parity_game}-*/host/${parity_game}_version.h"
       "${OPENRAC_GAME_DIR}/${parity_game}-*/release/release_names.json"
       "${OPENRAC_GAME_DIR}/${parity_game}-*/release/release_carry.json"
       "${OPENRAC_GAME_DIR}/${parity_game}-*/release/data_moves.tsv"
       "${OPENRAC_GAME_DIR}/${parity_game}/parity.tsv")
  get_filename_component(parity_dir "${OPENRAC_PARITY}" DIRECTORY)
  list(APPEND parity_inputs "${OPENRAC_PARITY}" "${parity_dir}/data_moves.py")
  # A game whose assembly a build without the disc calls through slots (hostgen.json "asm"
  # "interface", tools/hostgen/asmext.py): its program, for the part built from the disc later
  # (asmdev.py), and its symbols exported to that part.
  # Each program of the game has its own (the executables below, in gen/<folder>); the program is
  # built with slots when any of them has an interface.
  string(JSON asm_interface ERROR_VARIABLE no_interface GET "${json}" asm interface)
  set(OPENRAC_${ID}_ASM_PART OFF)
  set(main_asm_args ${asm_args})
  set(part_exports "")
  openrac_interface_has_assembly(main_has_assembly "${config_dir}/${asm_interface}" "${no_interface}")
  if(main_has_assembly AND NOT OPENRAC_${ID}_RETAIL_IMAGE)
    list(APPEND main_asm_args --program-out "${gen}/program.pickle")
    set(OPENRAC_${ID}_ASM_PART ON)
    if(EXISTS "${config_dir}/asm_part_exports.def")
      list(APPEND part_exports "${config_dir}/asm_part_exports.def")
    endif()
  endif()

  add_custom_command(
    OUTPUT "${gen}/hostgen.stamp"
    BYPRODUCTS ${outputs}
    # Every version of the game binds each function alike, or port/game/<game>/parity.tsv says
    # why not (tools/versionmap/parity.py): a version that runs other code does not build.
    COMMAND "${Python3_EXECUTABLE}" "${OPENRAC_PARITY}" --program "${id}"
    COMMAND "${Python3_EXECUTABLE}" "${OPENRAC_HOSTGEN}" --game "${config}"
            --source "${game_source}" --out "${gen}" --quiet ${main_asm_args} ${openrac_hostgen_memory}
    COMMAND "${CMAKE_COMMAND}" -E touch "${gen}/hostgen.stamp"
    DEPENDS ${inputs} ${tool} ${tables} ${hand_inputs} ${parity_inputs}
    COMMENT "hostgen: ${id} from ${game_source}"
    JOB_POOL openrac_hostgen
    VERBATIM)
  # Other executables of the disc built into the same program ("executables": each a hostgen.json
  # in a folder beside the game's, whose "prefix" starts every C name it writes): Up Your Arsenal's
  # multiplayer game, I5BOOTN.ELF, which the boot program starts by LoadExecPS2. Each is translated
  # into gen/<folder> and compiled into the game's library with the first.
  set(stamps "${gen}/hostgen.stamp")
  string(JSON exe_count ERROR_VARIABLE no_exes LENGTH "${json}" executables)
  if(NOT no_exes AND exe_count GREATER 0)
    math(EXPR last "${exe_count} - 1")
    foreach(i RANGE ${last})
      string(JSON exe_config GET "${json}" executables ${i})
      set(exe_config "${config_dir}/${exe_config}")
      get_filename_component(exe_dir "${exe_config}" DIRECTORY)
      get_filename_component(exe_name "${exe_dir}" NAME)
      set(exe_gen "${gen}/${exe_name}")
      set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${exe_config}")
      execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${OPENRAC_HOSTGEN}" --game "${exe_config}"
                --source "${game_source}" --out "${exe_gen}" --list
        OUTPUT_VARIABLE exe_listing
        RESULT_VARIABLE status)
      if(NOT status EQUAL 0)
        message(FATAL_ERROR "hostgen could not list the sources of ${id}'s ${exe_name}")
      endif()
      string(REPLACE "\n" ";" exe_listing "${exe_listing}")
      set(exe_outputs "")
      foreach(file IN LISTS exe_listing)
        if(file)
          list(APPEND exe_outputs "${exe_gen}/${file}")
          if(file MATCHES "\\.c$")
            list(APPEND sources "${exe_gen}/${file}")
          endif()
        endif()
      endforeach()
      file(GLOB exe_tables CONFIGURE_DEPENDS "${exe_dir}/*.json" "${exe_dir}/*.tsv")
      file(READ "${exe_config}" exe_json)
      openrac_port_headers(exe_headers "${exe_json}" "${exe_dir}")
      list(APPEND exe_tables ${exe_headers})
      # Its own interface: its own program for the part, in its own folder.
      set(exe_asm_args ${asm_args})
      string(JSON exe_interface ERROR_VARIABLE no_exe_interface GET "${exe_json}" asm interface)
      openrac_interface_has_assembly(exe_has_assembly "${exe_dir}/${exe_interface}" "${no_exe_interface}")
      if(exe_has_assembly AND NOT OPENRAC_${ID}_RETAIL_IMAGE)
        list(APPEND exe_asm_args --program-out "${exe_gen}/program.pickle")
        set(OPENRAC_${ID}_ASM_PART ON)
        if(EXISTS "${exe_dir}/asm_part_exports.def")
          list(APPEND part_exports "${exe_dir}/asm_part_exports.def")
        endif()
      endif()
      add_custom_command(
        OUTPUT "${exe_gen}/hostgen.stamp"
        BYPRODUCTS ${exe_outputs}
        COMMAND "${Python3_EXECUTABLE}" "${OPENRAC_HOSTGEN}" --game "${exe_config}"
                --source "${game_source}" --out "${exe_gen}" --quiet ${exe_asm_args} ${openrac_hostgen_memory}
        COMMAND "${CMAKE_COMMAND}" -E touch "${exe_gen}/hostgen.stamp"
        DEPENDS ${inputs} ${tool} ${exe_tables} "${OPENRAC_GAME_DIR}/common/libraries.tsv"
        COMMENT "hostgen: ${id}'s ${exe_name} from ${game_source}"
        JOB_POOL openrac_hostgen
        VERBATIM)
      list(APPEND stamps "${exe_gen}/hostgen.stamp")
    endforeach()
  endif()
  # The Windows program's exports for the part: one program's list as it is, several programs'
  # (Up Your Arsenal's game and its multiplayer game) as one, each name once (what both read of
  # the runtime; tools/asm_part.py merged_exports), written again when one changes.
  list(LENGTH part_exports part_export_count)
  if(part_export_count EQUAL 1)
    set(part_exports_def "${part_exports}")
  elseif(part_export_count GREATER 1)
    set(part_exports_def "${CMAKE_BINARY_DIR}/generated/asm_part_exports_${target_id}.def")
    set(rows "")
    foreach(def IN LISTS part_exports)
      set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${def}")
      file(STRINGS "${def}" def_rows REGEX "^[ \t]+[^ \t]")
      list(APPEND rows ${def_rows})
    endforeach()
    list(REMOVE_DUPLICATES rows)
    list(SORT rows)
    list(JOIN rows "\n" merged)
    file(CONFIGURE OUTPUT "${part_exports_def}" CONTENT "EXPORTS\n${merged}\n" @ONLY)
  endif()
  add_custom_target(openrac_${target_id}_hostgen DEPENDS ${stamps})
  # Every call through a known code address passes its arguments as the function there takes them,
  # by position (Windows x64) as well as by kind (tools/hostgen/abicheck.py), and the game's host C
  # declares the game functions it calls or replaces as game_protos.h has them.
  # Labelled with its program (game-rac1-pal, game-rac2-ntsc...): CI runs a program's tests in that
  # program's job (.crow/port-linux.yaml).
  string(JSON game_name GET "${json}" game)
  add_test(NAME ${id}_call_abi COMMAND "${Python3_EXECUTABLE}" "${hostgen_dir}/abicheck.py" "${gen}"
           --host "${config_dir}/host")
  set_tests_properties(${id}_call_abi PROPERTIES SKIP_RETURN_CODE 77 LABELS game-${id})

  # The game: generated C, and the game's own host C if it has any.
  file(GLOB host CONFIGURE_DEPENDS "${config_dir}/host/*.c")
  # Host C over functions of the program's modules (hostgen.json "modules": Size Matters' drawing), and the
  # C++ that it calls.
  set(level_host_cpp "")
  if(NOT no_modules)
    file(GLOB level_host CONFIGURE_DEPENDS "${config_dir}/host/levels/*.c")
    file(GLOB level_host_cpp CONFIGURE_DEPENDS "${config_dir}/host/levels/*.cpp")
    list(APPEND host ${level_host})
  endif()
  # The host C as written, for the check that each fix it reads is listed for this disc.
  set(fix_readers ${host})
  # Host C one game shares between its versions ("host_shared": directories relative to the game's,
  # rac1's ../rac1/host): compiled into each version's program on its own, finding that version's
  # names and addresses in the version's host/ (rac1_version.h).
  set(shared_includes "")
  string(JSON shared_count ERROR_VARIABLE no_shared LENGTH "${json}" host_shared)
  if(NOT no_shared AND shared_count GREATER 0)
    math(EXPR last "${shared_count} - 1")
    foreach(i RANGE ${last})
      string(JSON shared_dir GET "${json}" host_shared ${i})
      file(GLOB shared_host CONFIGURE_DEPENDS "${config_dir}/${shared_dir}/*.c")
      list(APPEND fix_readers ${shared_host})
      list(APPEND shared_includes "${config_dir}/${shared_dir}")
      # Another release of one decompilation (hostgen.json "release"): the shared C in the
      # release's function names, written in one pass from its table (tools/hostgen/release_host.py).
      string(JSON release_table ERROR_VARIABLE no_release GET "${json}" release table)
      string(JSON release_game GET "${json}" game)
      set(release_names "${config_dir}/host/${release_game}_names.tsv")
      if(NOT no_release AND EXISTS "${release_names}")
        set(renamed_dir "${gen}/host_shared")
        set(renamed "")
        foreach(file IN LISTS shared_host)
          get_filename_component(file_name "${file}" NAME)
          list(APPEND renamed "${renamed_dir}/${file_name}")
        endforeach()
        add_custom_command(
          OUTPUT ${renamed}
          COMMAND "${Python3_EXECUTABLE}" "${hostgen_dir}/release_host.py"
                  --names "${release_names}" --out "${renamed_dir}" ${shared_host}
          DEPENDS ${shared_host} "${release_names}" "${hostgen_dir}/release_host.py"
          COMMENT "release_host: ${id}'s shared host C"
          VERBATIM)
        set(shared_host ${renamed})
      endif()
      list(APPEND host ${shared_host})
    endforeach()
  endif()
  # Script mods: the game's binding (port/game/<game>/script_binding.c, generated by
  # sdk/tools/gen_binding.py, beside its host C rather than in it: it holds every disc's addresses)
  # or, for a game with none, the one that refuses them.
  set(binding "${OPENRAC_GAME_DIR}/${game_name}/script_binding.c")
  if(NOT EXISTS "${binding}")
    set(binding "${OPENRAC_GAME_DIR}/common/script_binding_none.c")
  endif()
  add_library(openrac_${target_id}_game STATIC ${sources} ${host} ${binding})
  target_include_directories(openrac_${target_id}_game PUBLIC "${gen}")
  target_include_directories(openrac_${target_id}_game PRIVATE "${config_dir}/host" ${shared_includes}
                             "${PROJECT_SOURCE_DIR}/../sdk/include")
  target_link_libraries(openrac_${target_id}_game PUBLIC openrac_game_common)
  if(level_host_cpp)
    add_library(openrac_${target_id}_host_cpp STATIC ${level_host_cpp})
    target_link_libraries(openrac_${target_id}_host_cpp PRIVATE openrac_game_common openrac_assets_geometry)
    target_link_libraries(openrac_${target_id}_game PUBLIC openrac_${target_id}_host_cpp)
  endif()
  # The PAL host and the NTSC release generated from it both carry the server wire.
  if(host MATCHES "(^|/|;)mp_net[.]c(;|$)")
    target_link_libraries(openrac_${target_id}_game PUBLIC openrac_transport)
    # Supply the build target only to the card writer, including its generated regional copy.
    foreach(source IN LISTS host)
      if(source MATCHES "(^|/)mp_chat[.]c$")
        set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_DEFINITIONS
          "OPENRAC_CARD_TARGET=\"${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}\""
          "OPENRAC_CARD_OFFICIAL=$<BOOL:${OPENRAC_OFFICIAL_BUILD}>")
      endif()
    endforeach()
  endif()
  if(UNIX)
    target_link_libraries(openrac_${target_id}_game PUBLIC m)  # host maths the games call (fabsf...)
  endif()
  target_compile_options(openrac_${target_id}_game PRIVATE ${OPENRAC_GAME_C_FLAGS})
  add_dependencies(openrac_${target_id}_game openrac_${target_id}_hostgen)
  # The decompilation's C is read as it is: its warnings are its own.
  set_source_files_properties(${sources} PROPERTIES COMPILE_OPTIONS "-w")
  if(host)
    set_source_files_properties(${host} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;${OPENRAC_C_FORMAT_CHECK}")
  endif()

  # On Android the game is the library SDL's activity loads and whose main it calls
  # (libopenrac-<id>.so). The launcher runs what needs no window (--check-levels) as a program,
  # libopenrac-<id>-cli.so below: a few lines that call the library's main.
  if(ANDROID)
    add_library(openrac-${id} SHARED "${OPENRAC_GAME_DIR}/common/main.cpp")
    target_compile_definitions(openrac-${id} PRIVATE OPENRAC_ANDROID_ACTIVITY=1)
    # Its calls to its own functions bound inside it, as in a program (cmake/Android.cmake).
    target_link_options(openrac-${id} PRIVATE LINKER:-Bsymbolic-functions)
    set(targets openrac-${id})
  else()
    add_executable(openrac-${id} "${OPENRAC_GAME_DIR}/common/main.cpp")
    set(targets openrac-${id})
    # openrac-<id>-states: the same program without the window (no renderer, sound output or
    # input), for tools that only need the game's state: the editor's moby start states
    # (--moby-states, program/moby_states.h).
    add_executable(openrac-${id}-states "${OPENRAC_GAME_DIR}/common/main.cpp")
    list(APPEND targets openrac-${id}-states)
  endif()
  # The game fixes of this disc (cmake/Differences.cmake), which the game's host C reads through
  # openrac_game_fix: in every program, with a window or without.
  string(JSON game GET "${json}" game)
  string(REGEX REPLACE "^${game}-" "" version "${id}")
  set(fixes_cpp "${CMAKE_BINARY_DIR}/generated/openrac_fixes_${target_id}.cpp")
  openrac_write_fixes("${game}" "${version}" "${fixes_cpp}" READERS ${fix_readers})
  # The host program's source folders in game/common (port/game/README.md), globbed like the
  # library replacements so that a new file there adds no line here.
  # program/: the program itself (its options, vsync, levels, sound, movies, the host side of
  # game_host.h), in every program, with a window or without.
  file(GLOB program_sources CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/common/program/*.cpp")
  # frontend/: the window, frame pacing, interpolation, world submission, input; with a window only.
  file(GLOB frontend_sources CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/common/frontend/*.cpp")
  # debug/: the debug overlay's panels and the menu; with a window only.
  file(GLOB debug_sources CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/common/debug/*.cpp")
  string(JSON program_title GET "${json}" title)
  foreach(target IN LISTS targets)
    openrac_windows_version_info(${target} "OpenRAC - ${program_title}")
    if(OPENRAC_${ID}_ASM_PART)
      set_target_properties(${target} PROPERTIES ENABLE_EXPORTS ON)
      # program/asm_part.cpp: this program looks for the part (a build with the disc has none).
      target_compile_definitions(${target} PRIVATE OPENRAC_ASM_PART_SLOTS=1)
      # On Windows a program exports only what it names: what the part reads of it
      # (tools/asm_part.py exports), each of its programs' list in one.
      if(WIN32 AND part_exports)
        target_sources(${target} PRIVATE "${part_exports_def}")
      endif()
    endif()
    target_link_libraries(${target} PRIVATE openrac_${target_id}_game openrac_runtime openrac_mods)
    target_sources(${target} PRIVATE "${OPENRAC_GAME_DIR}/common/fixes.cpp" "${fixes_cpp}"
                                     ${program_sources} "${OPENRAC_GAME_DIR}/common/lib/kernel.c")
    target_include_directories(${target} PRIVATE "${OPENRAC_GAME_DIR}/common")
    if(MINGW)
      target_link_libraries(${target} PRIVATE winmm)
    endif()
    # Up Your Arsenal's custom online maps, which its host C asks for (mp_map_store.h).
    if(host MATCHES "(^|/|;)mp_custom_map[.]c(;|$)")
      target_sources(${target} PRIVATE "${OPENRAC_GAME_DIR}/rac3-pal/mp_map_store.cpp")
      target_link_libraries(${target} PRIVATE openrac_online_map)
    endif()
    # The window: the renderer draws what the game holds in memory (game/common/frontend.h).
    if(TARGET openrac_scene_renderer AND TARGET openrac_platform AND NOT target MATCHES "-states$")
      target_sources(${target} PRIVATE "${OPENRAC_GAME_DIR}/common/frontend.cpp"
                                       "${OPENRAC_GAME_DIR}/common/controls_store.cpp"
                                       "${OPENRAC_GAME_DIR}/common/debug_menu.cpp"
                                       "${OPENRAC_GAME_DIR}/common/debug_overlay.cpp"
                                       "${OPENRAC_GAME_DIR}/common/exit_menu.cpp"
                                       "${OPENRAC_GAME_DIR}/common/menu_catalog.cpp"
                                       "${OPENRAC_GAME_DIR}/common/mod_menu.cpp"
                                       "${OPENRAC_GAME_DIR}/common/mod_overlay.cpp"
                                       "${OPENRAC_GAME_DIR}/common/mod_ui.cpp"
                                       "${OPENRAC_GAME_DIR}/common/options_menu.cpp"
                                       "${OPENRAC_GAME_DIR}/common/settings.cpp"
                                       "${OPENRAC_GAME_DIR}/common/ui_colors.cpp"
                                       ${frontend_sources} ${debug_sources})
      # The scene draws the level and the live mobys.
      # frame.cpp's freecam check (game/common/moby_proc.cpp) is every game's, not only a profile's.
      target_link_libraries(${target} PRIVATE openrac_scene_renderer openrac_viewer_lib
                                              openrac_renderer_ui openrac_platform openrac_imgui openrac_fsr3
                                              openrac_game_moby_proc openrac_pack_pictures)
      # What the window reads of the game's memory: the game's profile (game/common/profile.h), the
      # version's own (port/game/<id>/profile.cpp), else the game's, openrac_game_<game>_profile
      # from port/game/<game>/profile.cpp, else the one that reports no game state.
      if(EXISTS "${config_dir}/profile.cpp")
        target_sources(${target} PRIVATE "${config_dir}/profile.cpp")
      elseif(TARGET openrac_game_${game_name}_profile)
        target_link_libraries(${target} PRIVATE openrac_game_${game_name}_profile)
      else()
        target_sources(${target} PRIVATE "${OPENRAC_GAME_DIR}/common/profile_none.cpp")
      endif()
      target_link_libraries(${target} PRIVATE Threads::Threads)
      openrac_built_in_mods(${target} ${game_name})
      # The debug overlay's moby class names: the editor's table, as text.
      openrac_moby_class_names(names_cpp)
      target_sources(${target} PRIVATE "${names_cpp}")
      target_compile_definitions(${target} PRIVATE OPENRAC_FRONTEND=1)
      if(host MATCHES "(^|/|;)mp_net[.]c(;|$)")
        if(NOT TARGET openrac_voice)
          include(Voice)
        endif()
        target_link_libraries(${target} PRIVATE openrac_voice)
        target_compile_definitions(${target} PRIVATE OPENRAC_VOICE=1)
      endif()
      # The debug tools ask the Vulkan backend itself (vk.h) for its tile-based guess and split
      # pass timing; openrac_fsr3 links it wherever Vulkan is built.
      # The window's icon: the game's own or the launcher's, embedded as PNG bytes.
      openrac_window_icon("${config_dir}" "${target_id}" icon_c)
      target_sources(${target} PRIVATE "${icon_c}")
      # The launcher play's logo intro (game/common/intro.h, frontend/logo_intro.cpp).
      openrac_intro_logo(intro_c)
      target_sources(${target} PRIVATE "${intro_c}" "${OPENRAC_GAME_DIR}/common/intro.cpp")
      # The art behind the bar while Enhanced's shaders are made (frontend/prepare_draws.cpp).
      openrac_compile_art(${game_name} art_c)
      target_sources(${target} PRIVATE "${art_c}")
      # The in-game menu's typefaces (debug/menu_ui.cpp).
      openrac_menu_fonts(fonts_c)
      target_sources(${target} PRIVATE "${fonts_c}")
      # The on-screen pad's action sets and icons (frontend/touch_controls.cpp).
      openrac_touch_files(touch_c)
      target_sources(${target} PRIVATE "${touch_c}")
      # The game's name as players see it, in the window's title and on macOS its bundle's name
      # (cmake/MacApp.cmake): the title in its catalogue entry (games/<game>/game.json) and the
      # version's video standard, "Ratchet & Clank (PAL)", "Ratchet & Clank (NTSC)".
      cmake_path(SET catalogue NORMALIZE "${OPENRAC_REPO_DIR}/games/${game}/game.json")
      file(READ "${catalogue}" catalogue_json)
      string(JSON title GET "${catalogue_json}" title)
      # The disc's own title where its release has one ("titles": Going Commando's PAL is Locked and Loaded).
      string(JSON own_title ERROR_VARIABLE no_own_title GET "${catalogue_json}" titles "${version}")
      if(NOT no_own_title)
        set(title "${own_title}")
      endif()
      string(JSON video ERROR_VARIABLE no_video GET "${catalogue_json}" versions "${version}" disc video)
      if(NOT no_video)
        set(title "${title} (${video})")
      endif()
      set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${catalogue}")
      target_compile_definitions(${target} PRIVATE "OPENRAC_GAME_TITLE=\"${title}\"")
      if(OPENRAC_IOS)
        openrac_ios_app(${target})
      elseif(APPLE)
        set(icon "${config_dir}/icon-macos.png")
        if(NOT EXISTS "${icon}")
          set(icon "${PROJECT_SOURCE_DIR}/../launcher/src-tauri/icons/icon.icns")
        endif()
        openrac_macos_app(${target} NAME "${title}" ID "dev.openrac.${id}" ICON "${icon}" GAME)
      endif()
      if(TARGET openrac_media)
        target_link_libraries(${target} PRIVATE openrac_media)
        target_compile_definitions(${target} PRIVATE OPENRAC_MOVIES=1)
      endif()
    endif()
    openrac_warnings(${target})
  endforeach()
  # Android runs programs only from the app's library folder, so the windowless program is named
  # like a library too (docs/port/ANDROID.md). It holds no game code: it calls the game library's
  # main, so the APK carries each game once. It finds that library, libSDL3.so and
  # libc++_shared.so beside it, in the same folder.
  if(ANDROID)
    add_executable(openrac-${id}-cli "${PROJECT_SOURCE_DIR}/android/game_cli.c")
    target_link_libraries(openrac-${id}-cli PRIVATE openrac-${id})
    openrac_warnings(openrac-${id}-cli)
    set_target_properties(openrac-${id}-cli PROPERTIES OUTPUT_NAME "libopenrac-${id}-cli.so"
                                                     BUILD_RPATH "\$ORIGIN")
    list(APPEND targets openrac-${id}-cli)
  endif()
  # OPENRAC_PORT_GAMES_IN_ALL off: the game is built only when named (CI builds the rest of the
  # port in one job and each program in its own).
  if(NOT OPENRAC_PORT_GAMES_IN_ALL)
    set_target_properties(openrac_${target_id}_game ${targets} PROPERTIES EXCLUDE_FROM_ALL ON)
  endif()
endfunction()

# The window's icon as a C array (openrac_icon_png, openrac_icon_png_size): the game's icon if
# present in port/game/<id>/icon.png, or OpenRAC's launcher icon as a fallback. On macOS the
# window's icon is the Dock's, which macOS draws as given, so there it is icon-macos.png: the same
# picture in Apple's shape (launcher/src-tauri/icons/make_macos_icon.py --picture).
function(openrac_window_icon game_dir target_id out)
  set(png "${game_dir}/icon.png")
  if(OPENRAC_IOS)
    # The distributed app carries OpenRAC branding, never a retail game's artwork.
    set(png "${PROJECT_SOURCE_DIR}/../launcher/src-tauri/icons/128x128.png")
  elseif(APPLE AND EXISTS "${game_dir}/icon-macos.png")
    set(png "${game_dir}/icon-macos.png")
  endif()
  if(NOT EXISTS "${png}")
    set(png "${PROJECT_SOURCE_DIR}/../launcher/src-tauri/icons/128x128.png")
  endif()
  set(c "${CMAKE_BINARY_DIR}/generated/openrac_icon_${target_id}.c")
  set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${png}")
  file(READ "${png}" hex HEX)
  string(LENGTH "${hex}" n)
  math(EXPR size "${n} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  file(CONFIGURE OUTPUT "${c}" CONTENT "/* Generated from ${png} by cmake/Games.cmake. */
const unsigned char openrac_icon_png[] = {${bytes}};
const unsigned int openrac_icon_png_size = ${size}u;
")
  set(${out} "${c}" PARENT_SCOPE)
endfunction()

# The logo the launcher play's intro draws, as bytes (openrac_intro_logo_svg,
# openrac_intro_logo_svg_size): OpenRAC's logo for dark backgrounds, docs/assets/openrac-logo-dark.svg.
function(openrac_intro_logo out)
  set(svg "${OPENRAC_REPO_DIR}/docs/assets/openrac-logo-dark.svg")
  set(c "${CMAKE_BINARY_DIR}/generated/openrac_intro_logo.cpp")
  set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${svg}")
  file(READ "${svg}" hex HEX)
  string(LENGTH "${hex}" n)
  math(EXPR size "${n} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  file(CONFIGURE OUTPUT "${c}" CONTENT "/* Generated from ${svg} by cmake/Games.cmake. */
extern const unsigned char openrac_intro_logo_svg[] = {${bytes}};
extern const unsigned int openrac_intro_logo_svg_size = ${size}u;
")
  set(${out} "${c}" PARENT_SCOPE)
endfunction()

# The art of the screen shown while shaders are made, as bytes (openrac_compile_art_jpg,
# openrac_compile_art_jpg_size): game/common/compile_art/<game>.jpg, the launcher's picture of the
# game; empty for a game without one, and in the distributed iOS app.
function(openrac_compile_art game_name out)
  set(jpg "${OPENRAC_GAME_DIR}/common/compile_art/${game_name}.jpg")
  set(c "${CMAKE_BINARY_DIR}/generated/openrac_compile_art_${game_name}.cpp")
  set(bytes "0")
  set(size 0)
  if(EXISTS "${jpg}" AND NOT OPENRAC_IOS)
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${jpg}")
    file(READ "${jpg}" hex HEX)
    string(LENGTH "${hex}" n)
    math(EXPR size "${n} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  endif()
  file(CONFIGURE OUTPUT "${c}" CONTENT "/* Generated from ${jpg} by cmake/Games.cmake. */
extern const unsigned char openrac_compile_art_jpg[];
extern const unsigned int openrac_compile_art_jpg_size;
const unsigned char openrac_compile_art_jpg[] = {${bytes}};
const unsigned int openrac_compile_art_jpg_size = ${size}u;
")
  set(${out} "${c}" PARENT_SCOPE)
endfunction()

# The mods built into a game's program (game/common/built_in_mods.h), with a window only: the
# game's built_in_mods.cpp and its keyboard and mouse (game/<game>/keyboard_mouse), or
# built_in_mods_none.cpp for a game with none. Ratchet & Clank and Going Commando share one
# manifest (game/common/keyboard_mouse/openrac-mod.json), embedded as a C++ string
# (openrac_keyboard_mouse_manifest). A game with game/<game>/editor_runtime also carries the player
# of what OpenRAC Editor packs with a map (its cutscenes and behaviours), with its manifest
# (openrac_editor_runtime_manifest).
function(openrac_built_in_mods target game_name)
  set(dir "${OPENRAC_GAME_DIR}/${game_name}")
  if(NOT EXISTS "${dir}/built_in_mods.cpp")
    target_sources(${target} PRIVATE "${OPENRAC_GAME_DIR}/common/built_in_mods_none.cpp")
    return()
  endif()
  set(manifests "keyboard_mouse=${OPENRAC_GAME_DIR}/common/keyboard_mouse/openrac-mod.json")
  set(sources "${dir}/built_in_mods.cpp" "${dir}/keyboard_mouse/keyboard_mouse.cpp"
              "${OPENRAC_GAME_DIR}/common/key_prompts.cpp")
  if(EXISTS "${dir}/editor_runtime")
    list(APPEND manifests "editor_runtime=${dir}/editor_runtime/openrac-mod.json")
    list(APPEND sources "${dir}/editor_runtime/editor_runtime.cpp" "${dir}/editor_runtime/cutscenes.cpp"
                        "${dir}/editor_runtime/behaviours.cpp")
  endif()
  set(cpp "${CMAKE_BINARY_DIR}/generated/openrac_${game_name}_built_in_manifests.cpp")
  set(content "/* Generated by cmake/Games.cmake from the built-in mods' openrac-mod.json. */\n")
  foreach(pair IN LISTS manifests)
    string(FIND "${pair}" "=" at)
    string(SUBSTRING "${pair}" 0 ${at} name)
    math(EXPR at "${at} + 1")
    string(SUBSTRING "${pair}" ${at} -1 json)
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${json}")
    file(READ "${json}" hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(APPEND content "extern const unsigned char openrac_${name}_manifest[] = {${bytes}0};\n")
  endforeach()
  file(CONFIGURE OUTPUT "${cpp}" CONTENT "${content}")
  target_sources(${target} PRIVATE ${sources} "${cpp}")
  target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/../sdk/include")
endfunction()

# The in-game menu's typefaces as C++ arrays (openrac_font_<name>, openrac_font_<name>_size), from
# game/common/fonts/ (its README.md says where they come from).
function(openrac_menu_fonts out)
  set(c "${CMAKE_BINARY_DIR}/generated/openrac_menu_fonts.cpp")
  set(dir "${OPENRAC_GAME_DIR}/common/fonts")
  set(content "/* Generated from ${dir} by cmake/Games.cmake. */\n")
  foreach(pair IN ITEMS "inter:Inter-Regular.ttf" "inter_semibold:Inter-SemiBold.ttf"
                        "inter_medium:Inter-Medium.ttf"
                        "orbitron:Orbitron.ttf")
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 name)
    list(GET pair 1 file)
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${file}")
    file(READ "${dir}/${file}" hex HEX)
    string(LENGTH "${hex}" n)
    math(EXPR size "${n} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(APPEND content "extern const unsigned char openrac_font_${name}[] = {${bytes}};\n"
                          "extern const unsigned int openrac_font_${name}_size = ${size}u;\n")
  endforeach()
  file(CONFIGURE OUTPUT "${c}" CONTENT "${content}")
  set(${out} "${c}" PARENT_SCOPE)
endfunction()

# The on-screen pad's action sets and icons (game/common/touch/: sets/*.json, icons/*.svg), each
# file's bytes under its path in that folder, for game/common/frontend/touch_controls.cpp.
function(openrac_touch_files out)
  set(c "${CMAKE_BINARY_DIR}/generated/openrac_touch_files.cpp")
  set(dir "${OPENRAC_GAME_DIR}/common/touch")
  file(GLOB_RECURSE files RELATIVE "${dir}" CONFIGURE_DEPENDS "${dir}/sets/*.json" "${dir}/icons/*.svg")
  list(SORT files)
  set(content "// Generated from ${dir} by cmake/Games.cmake.\n"
              "struct OpenracTouchFile { const char* path; const unsigned char* data; unsigned int size; };\n")
  set(table "")
  set(i 0)
  foreach(file IN LISTS files)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${file}")
    file(READ "${dir}/${file}" hex HEX)
    string(LENGTH "${hex}" n)
    math(EXPR size "${n} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(APPEND content "static const unsigned char touch_${i}[] = {${bytes}0};\n")
    string(APPEND table "    {\"${file}\", touch_${i}, ${size}u},\n")
    math(EXPR i "${i} + 1")
  endforeach()
  string(APPEND content "extern const OpenracTouchFile openrac_touch_files[] = {\n${table}    {nullptr, nullptr, 0u}};\n"
                        "extern const unsigned int openrac_touch_file_count = ${i}u;\n")
  file(CONFIGURE OUTPUT "${c}" CONTENT "${content}")
  set(${out} "${c}" PARENT_SCOPE)
endfunction()

# Every game in port/game/ (the directories with a hostgen.json), and the ones OPENRAC_TRIAL_GAMES names.
function(openrac_add_games)
  file(GLOB configs CONFIGURE_DEPENDS "${OPENRAC_GAME_DIR}/*/hostgen.json")
  foreach(game IN LISTS OPENRAC_TRIAL_GAMES)
    list(APPEND configs "${OPENRAC_GAME_DIR}/${game}/hostgen.trial.json")
  endforeach()
  foreach(config IN LISTS configs)
    if(OPENRAC_IOS AND NOT config MATCHES "/${OPENRAC_IOS_GAME}/hostgen.json$")
      continue()
    endif()
    openrac_add_game("${config}")
  endforeach()
endfunction()

# The editor's moby class names (extractor/moby_classes.tsv: class number, name, with its notice in
# its first lines) as one string, openrac_moby_class_names, for the debug overlay's moby list.
function(openrac_moby_class_names out)
  set(tsv "${PROJECT_SOURCE_DIR}/../extractor/moby_classes.tsv")
  set(cpp "${CMAKE_BINARY_DIR}/generated/openrac_moby_class_names.cpp")
  if(EXISTS "${tsv}")
    file(READ "${tsv}" text)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${tsv}")
  else()
    set(text "")
  endif()
  file(CONFIGURE OUTPUT "${cpp}" CONTENT "// Generated from extractor/moby_classes.tsv by cmake/Games.cmake.
extern const char *const openrac_moby_class_names;
const char *const openrac_moby_class_names = R\"tsv(${text})tsv\";
" @ONLY)
  set(${out} "${cpp}" PARENT_SCOPE)
endfunction()
