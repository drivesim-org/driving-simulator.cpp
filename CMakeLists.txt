# SPDX-License-Identifier: AGPL-3.0-only
#
# DriveSim: Your Streets — C++ game built on Progressive Engine (external/progressive-engine).
#
#   Browser (Emscripten):   emcmake cmake -B build-web -G Ninja && cmake --build build-web
#                           -> build-web/site/  (index.html, fahrsim.js, fahrsim.wasm, ...)
#   Native (tests, tools):  cmake -B build -G Ninja && cmake --build build && ctest --test-dir build
#
# See docs/PORT.md for how the port is laid out and how to work on it.

cmake_minimum_required(VERSION 3.20)
project(fahrsim-cpp LANGUAGES CXX C)
# (Android: every library goes into one shared object, libmain.so -- cmake/android.cmake)
if(ANDROID)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(FAHRSIM_WASM "Build the WebAssembly target (Emscripten)" ${EMSCRIPTEN})
# The game in a window of its own (SDL3, experimental -- docs/SDL.md): the program fahrsim-sdl.
option(FS_SDL3 "Build fahrsim-sdl, the game in an SDL3 window (native only)" OFF)
# Optimisation level: native builds prioritise iteration speed for tests/tools, WASM is player-facing.
if(FAHRSIM_WASM)
  set(FAHRSIM_OPT "-O2" CACHE STRING "optimisation level")
else()
  set(FAHRSIM_OPT "-O1" CACHE STRING "optimisation level")
endif()

# Share compiler cache (ccache) across worktrees so parallel checkouts reuse object files.
find_program(CCACHE ccache)
if(CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(CMAKE_CXX_COMPILER_LAUNCHER env "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}" CCACHE_NOHASHDIR=1
      "CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime" "${CCACHE}")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-fpch-preprocess)
  endif()
endif()

# --- Progressive Engine submodule --------------------------------------------
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine/CMakeLists.txt")
  message(FATAL_ERROR "Progressive Engine submodule not found at external/progressive-engine. Run: git submodule update --init --recursive")
endif()
if(ANDROID AND NOT FAHRSIM_WASM)
  set(FS_SDL3 ON)
endif()
set(PE_WASM ${FAHRSIM_WASM} CACHE BOOL "" FORCE)
if(FAHRSIM_WASM)
  set(PE_SDL OFF CACHE BOOL "" FORCE)
else()
  set(PE_SDL ${FS_SDL3} CACHE BOOL "" FORCE)
endif()
set(PE_TESTS OFF CACHE BOOL "" FORCE)
set(PE_TOOLS OFF CACHE BOOL "" FORCE)
set(PE_OPT "${FAHRSIM_OPT}" CACHE STRING "" FORCE)
set(PE_GAME_NAME "DriveSim" CACHE STRING "" FORCE)
set(PE_GAME_SITE "https://drivesim.org" CACHE STRING "" FORCE)
set(PE_APP_TITLE "DriveSim: Your Streets" CACHE STRING "" FORCE)
set(PE_LOG_TAG "fahrsim" CACHE STRING "" FORCE)
set(PE_ANDROID_PACKAGE "org.drivesim.app" CACHE STRING "" FORCE)
set(PE_I18N_BUILTIN_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/i18n/builtin.cpp" CACHE FILEPATH "" FORCE)
set(PE_I18N_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src" CACHE PATH "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine")

# --- game sources ------------------------------------------------------------
file(GLOB_RECURSE FAHRSIM_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(FILTER FAHRSIM_SOURCES EXCLUDE REGEX "/src/app/")
list(FILTER FAHRSIM_SOURCES EXCLUDE REGEX "/src/i18n/builtin\\.cpp$")

set(FAHRSIM_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src" "${PE_INCLUDE_DIR}" "${PE_CONFIG_INCLUDE_DIR}")
set(FAHRSIM_WARN -Wall -Wextra -Wno-unused-parameter)

if(FAHRSIM_WASM)
  # Optional subset filter: -DFAHRSIM_LAYERS="core;platform" builds only matching folders.
  set(FAHRSIM_LAYERS "" CACHE STRING "only these folders of src/ (empty: all)")
  set(FAHRSIM_PE_WASM_SOURCES ${PE_WASM_SOURCES})
  if(FAHRSIM_LAYERS)
    string(REPLACE ";" "|" layer_regex "${FAHRSIM_LAYERS}")
    list(FILTER FAHRSIM_SOURCES INCLUDE REGEX "/src/(${layer_regex})/")
    list(FILTER FAHRSIM_PE_WASM_SOURCES INCLUDE REGEX "/src/(${layer_regex})/")
  endif()
  add_executable(fahrsim
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_web.cpp"
    ${FAHRSIM_PE_WASM_SOURCES}
    ${FAHRSIM_SOURCES})
  # Emscripten 3.1.74's clang (20.0.0git) crashes (signal 11) optimising render/tiles.cpp at -O2;
  # at -O1 it compiles cleanly. The file decodes tiles off the hot render path.
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/render/tiles.cpp" PROPERTIES COMPILE_OPTIONS "-O1")
  target_include_directories(fahrsim PRIVATE ${FAHRSIM_INCLUDE_DIRS})
  target_compile_options(fahrsim PRIVATE ${FAHRSIM_OPT} ${FAHRSIM_WARN} -fwasm-exceptions -pthread -sUSE_ZLIB=1)
  target_precompile_headers(fahrsim PRIVATE ${PE_PCH})
  set(FAHRSIM_SITE "${CMAKE_BINARY_DIR}/site")
  file(MAKE_DIRECTORY "${FAHRSIM_SITE}")
  set_target_properties(fahrsim PROPERTIES OUTPUT_NAME "fahrsim" SUFFIX ".js"
                        RUNTIME_OUTPUT_DIRECTORY "${FAHRSIM_SITE}")
  target_link_options(fahrsim PRIVATE
    ${FAHRSIM_OPT} -fwasm-exceptions -pthread -sUSE_ZLIB=1
    "SHELL:-s WASM=1"
    "SHELL:-s MIN_WEBGL_VERSION=2"
    "SHELL:-s MAX_WEBGL_VERSION=2"
    "SHELL:-s ALLOW_MEMORY_GROWTH=1"
    "SHELL:-s INITIAL_MEMORY=268435456"
    "SHELL:-s MAXIMUM_MEMORY=3758096384"
    "SHELL:-s STACK_SIZE=4194304"
    # Full multithreading in WebAssembly: the core ThreadPool runs on pthread workers
    # (fahrsim.worker.js). The browser requires cross-origin isolation (SharedArrayBuffer):
    # web/sw.js registers a Service Worker that adds COOP/COEP headers.
    "SHELL:-s PTHREAD_POOL_SIZE=4"
    "SHELL:-s PTHREAD_POOL_SIZE_STRICT=0"
    "SHELL:-s ENVIRONMENT=web,worker"
    "SHELL:-s EXIT_RUNTIME=0"
    "SHELL:-s EXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8','HEAPF32','HEAPF64','HEAP32']"
    "SHELL:-s EXPORTED_FUNCTIONS=['_main','_malloc','_free','_fs_info','_fs_ready','_fsx_back','_fsp_back_guard']"
    "SHELL:-s EXPORT_EXCEPTION_HANDLING_HELPERS=1"
    "SHELL:-s ASSERTIONS=0"
    )
  # Browser host-layer JS libraries from Progressive Engine.
  set(FAHRSIM_JS_LIBS ${PE_WASM_JS_LIBS})
  foreach(lib IN LISTS FAHRSIM_JS_LIBS)
    target_link_options(fahrsim PRIVATE "SHELL:--js-library ${lib}")
  endforeach()
  set_property(TARGET fahrsim APPEND PROPERTY LINK_DEPENDS ${FAHRSIM_JS_LIBS})
  # Copy the web shell beside the compiled WASM module.
  add_custom_command(TARGET fahrsim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${FAHRSIM_SITE}"
    COMMENT "the page (web/) beside the module")
else()
  # Native / SDL3 / Android: each game directory under src/ is one static library (fs_world, fs_sim ...),
  # linked together with Progressive Engine's layers (pe_core, pe_platform, pe_engine, pe_i18n, pe_audio, pe_input).
  enable_testing()
  add_compile_options(${FAHRSIM_OPT} ${FAHRSIM_WARN})
  include_directories(${FAHRSIM_INCLUDE_DIRS})

  set(FS_EGL_FOUND ${PE_EGL_FOUND})
  set(FS_PNG_FOUND ${PE_PNG_FOUND})
  if(FS_ANGLE_DIR)
    include_directories(BEFORE SYSTEM "${FS_ANGLE_DIR}/include")
    if(WIN32)
      add_compile_definitions(EGL_NO_PLATFORM_SPECIFIC_TYPES NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
  endif()
  if(FS_EGL_FOUND)
    add_compile_definitions(FS_NATIVE_GL=1)
  endif()
  if(FS_PNG_FOUND)
    add_compile_definitions(FS_HAVE_PNG=1)
  endif()

  set(FS_LAYERS "")
  file(GLOB FS_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src/*")
  foreach(d IN LISTS FS_DIRS)
    get_filename_component(layer "${d}" NAME)
    if(IS_DIRECTORY "${d}" AND NOT layer STREQUAL "app")
      file(GLOB_RECURSE layer_sources CONFIGURE_DEPENDS "${d}/*.cpp")
      if(layer STREQUAL "i18n")
        list(FILTER layer_sources EXCLUDE REGEX "/src/i18n/builtin\\.cpp$")
      endif()
      if(layer_sources)
        add_library(fs_${layer} STATIC ${layer_sources})
        target_precompile_headers(fs_${layer} REUSE_FROM pe_pch)
        list(APPEND FS_LAYERS fs_${layer})
      endif()
    endif()
  endforeach()
  list(APPEND FS_LAYERS ${PE_LAYERS})
  # pe_platform carries PE_SYSTEM_LIBS (ZLIB, Threads, plutovg, SheenBidi, HarfBuzz, EGL/ANGLE, libpng, net) PUBLICly.
  set(FS_SYSTEM_LIBS pe_platform)

  # Link the requested layers (all game + engine layers when none are named), regardless of link order.
  function(fs_link target)
    set(libs ${ARGN})
    if(NOT libs)
      set(libs ${FS_LAYERS})
    else()
      if(TARGET pe_physics AND ("fs_render" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_sim" IN_LIST libs) AND NOT "pe_physics" IN_LIST libs)
        list(APPEND libs pe_physics)
      endif()
      if(TARGET pe_water AND ("fs_render" IN_LIST libs OR "fs_game" IN_LIST libs) AND NOT "pe_water" IN_LIST libs)
        list(APPEND libs pe_water)
      endif()
      if(TARGET pe_net AND ("fs_net" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_ui" IN_LIST libs OR "fs_editor" IN_LIST libs) AND NOT "pe_net" IN_LIST libs)
        list(APPEND libs pe_net)
      endif()
      if(TARGET pe_reality AND ("fs_reality" IN_LIST libs OR "pe_net" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_ui" IN_LIST libs OR "fs_render" IN_LIST libs OR "fs_editor" IN_LIST libs) AND NOT "pe_reality" IN_LIST libs)
        list(APPEND libs pe_reality)
      endif()
      if(TARGET pe_geo AND ("fs_world" IN_LIST libs OR "pe_reality" IN_LIST libs OR "fs_reality" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_ui" IN_LIST libs OR "fs_net" IN_LIST libs OR "fs_editor" IN_LIST libs OR "fs_patch" IN_LIST libs OR "fs_render" IN_LIST libs) AND NOT "pe_geo" IN_LIST libs)
        list(APPEND libs pe_geo)
      endif()
      if(TARGET pe_worldedit AND ("fs_editor" IN_LIST libs OR "fs_ui" IN_LIST libs OR "fs_game" IN_LIST libs) AND NOT "pe_worldedit" IN_LIST libs)
        list(APPEND libs pe_worldedit)
      endif()
      if(TARGET pe_spatial AND ("fs_world" IN_LIST libs OR "pe_worldedit" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_render" IN_LIST libs OR "fs_editor" IN_LIST libs OR "fs_patch" IN_LIST libs OR "fs_ui" IN_LIST libs OR "fs_sim" IN_LIST libs) AND NOT "pe_spatial" IN_LIST libs)
        list(APPEND libs pe_spatial)
      endif()
      if(TARGET pe_engine AND ("fs_worldgen" IN_LIST libs OR "fs_render" IN_LIST libs OR "pe_water" IN_LIST libs OR "pe_spatial" IN_LIST libs OR "pe_reality" IN_LIST libs OR "pe_worldedit" IN_LIST libs) AND NOT "pe_engine" IN_LIST libs)
        list(APPEND libs pe_engine)
      endif()
      if(TARGET pe_input AND ("fs_ui" IN_LIST libs OR "fs_game" IN_LIST libs) AND NOT "pe_input" IN_LIST libs)
        list(APPEND libs pe_input)
      endif()
      if(TARGET fs_audio AND ("fs_game" IN_LIST libs OR "fs_render" IN_LIST libs) AND NOT "fs_audio" IN_LIST libs)
        list(APPEND libs fs_audio)
      endif()
      if(TARGET pe_audio AND ("fs_audio" IN_LIST libs OR "fs_game" IN_LIST libs OR "fs_render" IN_LIST libs) AND NOT "pe_audio" IN_LIST libs)
        list(APPEND libs pe_audio)
      endif()
      if(TARGET fs_i18n AND ("fs_game" IN_LIST libs OR "fs_ui" IN_LIST libs) AND NOT "fs_i18n" IN_LIST libs)
        list(APPEND libs fs_i18n)
      endif()
      if(TARGET pe_i18n AND ("fs_i18n" IN_LIST libs OR "pe_audio" IN_LIST libs OR "pe_net" IN_LIST libs) AND NOT "pe_i18n" IN_LIST libs)
        list(APPEND libs pe_i18n)
      endif()
      if(TARGET pe_platform AND NOT "pe_platform" IN_LIST libs)
        list(APPEND libs pe_platform)
      endif()
      if(TARGET pe_core AND NOT "pe_core" IN_LIST libs)
        list(APPEND libs pe_core)
      endif()
    endif()
    list(REMOVE_DUPLICATES libs)
    if(APPLE)
      target_link_libraries(${target} PRIVATE ${libs})
    else()
      string(REPLACE ";" "," group "${libs}")
      target_link_libraries(${target} PRIVATE "$<LINK_GROUP:RESCAN,${group}>")
    endif()
    target_precompile_headers(${target} REUSE_FROM pe_pch)
  endfunction()

  if(ANDROID)
    # Android builds only libmain.so for the APK (no host tools or tests).
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/android.cmake")
    return()
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_native.cpp")
    add_executable(fahrsim "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_native.cpp")
    fs_link(fahrsim)
  endif()

  # tests/<name>_test.cpp -> one executable each; tools/dev/<name>.cpp -> one tool each.
  # Built only when asked for (tools/t.sh <name> builds and runs one, tools/check.sh builds all).
  # A line "// LINK: world core platform" names the layers it needs (resolved against fs_* or pe_*); without it, all.
  file(GLOB FAHRSIM_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.cpp")
  # Keep game-integrated engine checks (shaping vs Chromium in CI and core ThreadPool).
  foreach(pe_test pageview_test threadpool_test)
    if(EXISTS "${PE_ROOT_DIR}/tests/${pe_test}.cpp")
      list(APPEND FAHRSIM_TESTS "${PE_ROOT_DIR}/tests/${pe_test}.cpp")
    endif()
  endforeach()
  file(GLOB FAHRSIM_TOOLS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/dev/*.cpp")
  set(FAHRSIM_KNOWN_FAILING "")
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/known-failing.txt")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/known-failing.txt" FAHRSIM_KNOWN_FAILING)
  endif()
  set(FAHRSIM_ALL_TESTS "")
  foreach(t IN LISTS FAHRSIM_TESTS FAHRSIM_TOOLS)
    get_filename_component(tname "${t}" NAME_WE)
    add_executable(${tname} EXCLUDE_FROM_ALL "${t}")
    target_include_directories(${tname} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    set(wanted "")
    file(STRINGS "${t}" link_line REGEX "^// LINK:" LIMIT_COUNT 1)
    if(link_line)
      string(REGEX REPLACE "^// LINK:[ ]*" "" link_line "${link_line}")
      string(REGEX REPLACE "[ ]+" ";" link_names "${link_line}")
      foreach(n IN LISTS link_names)
        if(TARGET fs_${n})
          list(APPEND wanted fs_${n})
        elseif(TARGET pe_${n})
          list(APPEND wanted pe_${n})
        endif()
      endforeach()
    endif()
    fs_link(${tname} ${wanted})
    if(t MATCHES "/tests/")
      list(APPEND FAHRSIM_ALL_TESTS ${tname})
      add_test(NAME ${tname} COMMAND ${tname} WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
      list(FIND FAHRSIM_KNOWN_FAILING ${tname} known)
      if(NOT known EQUAL -1)
        set_tests_properties(${tname} PROPERTIES DISABLED TRUE)
      endif()
    endif()
  endforeach()
  add_custom_target(tests DEPENDS ${FAHRSIM_ALL_TESTS})

  # The game in an SDL3 window (docs/SDL.md): `pe_sdl` from Progressive Engine,
  # the program fahrsim-sdl (src/app/main_sdl.cpp) and its smoke test (tests/sdl/).
  if(FS_SDL3)
    foreach(target fahrsim-sdl sdl_smoke_test)
      if(target STREQUAL "fahrsim-sdl")
        add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_sdl.cpp")
        if(WIN32)
          set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE ON)
        endif()
      else()
        add_executable(${target} EXCLUDE_FROM_ALL "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdl/${target}.cpp")
        add_test(NAME ${target} COMMAND ${target} WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
      endif()
      target_compile_definitions(${target} PRIVATE "FS_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
      fs_link(${target} pe_sdl ${FS_LAYERS})
      target_link_libraries(${target} PRIVATE pe_sdl)
    endforeach()
  endif()
endif()
