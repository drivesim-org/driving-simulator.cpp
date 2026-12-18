# SPDX-License-Identifier: AGPL-3.0-only
#
# DriveSim: Your Streets — the C++ port (WebAssembly in the browser, native for development).
#
#   Browser (Emscripten):   emcmake cmake -B build-web -G Ninja && cmake --build build-web
#                           → build-web/site/  (index.html, fahrsim.js, fahrsim.wasm, …)
#   Native (tests, tools):  cmake -B build -G Ninja && cmake --build build && ctest --test-dir build
#
# See docs/PORT.md for how the port is laid out and how to work on it.

cmake_minimum_required(VERSION 3.20)
project(fahrsim-cpp LANGUAGES CXX)
# (Android: every library goes into one shared object, libmain.so – cmake/android.cmake)
if(ANDROID)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(FAHRSIM_WASM "Build the WebAssembly target (Emscripten)" ${EMSCRIPTEN})
# the game in a window of its own (SDL3, experimental – docs/SDL.md): the program fahrsim-sdl
option(FS_SDL3 "Build fahrsim-sdl, the game in an SDL3 window (native only)" OFF)
# how hard the compiler works: the native build is for tests and tools (quick to build),
# the browser build is what players run
if(FAHRSIM_WASM)
  set(FAHRSIM_OPT "-O2" CACHE STRING "optimisation level")
else()
  set(FAHRSIM_OPT "-O1" CACHE STRING "optimisation level")
endif()

# The compiler's results are kept (ccache) and shared by every copy of the repository on the
# machine: paths are taken relative to the copy's root, so that a file compiled in one worktree
# is not compiled again in the next (several agents work in worktrees of their own, and each
# merge of main would otherwise rebuild everything in each of them).
find_program(CCACHE ccache)
if(CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(CMAKE_CXX_COMPILER_LAUNCHER env "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}" CCACHE_NOHASHDIR=1
      "CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime" "${CCACHE}")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # (what ccache needs to keep results of files that use the precompiled header)
    add_compile_options(-fpch-preprocess)
  endif()
endif()

# --- sources -----------------------------------------------------------------
# src/<dir>/<name>.{h,cpp} mirror the original's src/<dir>/<name>.ts.  What only one
# host has lives in src/platform/web (the browser) and src/platform/native (this machine);
# the two entry points are src/app/main_web.cpp and src/app/main_native.cpp.
file(GLOB_RECURSE FAHRSIM_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(FILTER FAHRSIM_SOURCES EXCLUDE REGEX "/src/app/")
set(FAHRSIM_WEB_SOURCES ${FAHRSIM_SOURCES})
list(FILTER FAHRSIM_WEB_SOURCES INCLUDE REGEX "/src/platform/web/")
set(FAHRSIM_NATIVE_SOURCES ${FAHRSIM_SOURCES})
list(FILTER FAHRSIM_NATIVE_SOURCES INCLUDE REGEX "/src/platform/native/")
list(FILTER FAHRSIM_SOURCES EXCLUDE REGEX "/src/platform/(web|native|sdl)/")

set(FAHRSIM_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(FAHRSIM_WARN -Wall -Wextra -Wno-unused-parameter)
# the standard headers nearly every file includes, parsed once
set(FAHRSIM_PCH <algorithm> <array> <cmath> <cstdint> <cstdio> <cstdlib> <cstring> <functional>
    <map> <memory> <optional> <set> <string> <unordered_map> <unordered_set> <utility> <vector>)

if(FAHRSIM_WASM)
  # (bringing the port up: -DFAHRSIM_LAYERS="core;platform" builds only those folders of src/)
  set(FAHRSIM_LAYERS "" CACHE STRING "only these folders of src/ (empty: all)")
  if(FAHRSIM_LAYERS)
    string(REPLACE ";" "|" layer_regex "${FAHRSIM_LAYERS}")
    list(FILTER FAHRSIM_SOURCES INCLUDE REGEX "/src/(${layer_regex})/")
  endif()
  add_executable(fahrsim "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_web.cpp" ${FAHRSIM_SOURCES} ${FAHRSIM_WEB_SOURCES})
  # Emscripten 3.1.74's clang (20.0.0git) crashes (signal 11) optimising render/tiles.cpp at -O2,
  # here and on GitHub's machines alike; at -O1 it compiles.  The file loads tiles: it is not what
  # a frame costs.  (Try again with the next Emscripten.)
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/render/tiles.cpp" PROPERTIES COMPILE_OPTIONS "-O1")
  target_include_directories(fahrsim PRIVATE ${FAHRSIM_INCLUDE_DIRS})
  target_compile_options(fahrsim PRIVATE ${FAHRSIM_OPT} ${FAHRSIM_WARN} -fwasm-exceptions -sUSE_ZLIB=1)
  target_precompile_headers(fahrsim PRIVATE ${FAHRSIM_PCH})
  set(FAHRSIM_SITE "${CMAKE_BINARY_DIR}/site")
  file(MAKE_DIRECTORY "${FAHRSIM_SITE}")
  set_target_properties(fahrsim PROPERTIES OUTPUT_NAME "fahrsim" SUFFIX ".js"
                        RUNTIME_OUTPUT_DIRECTORY "${FAHRSIM_SITE}")
  target_link_options(fahrsim PRIVATE
    ${FAHRSIM_OPT} -fwasm-exceptions -sUSE_ZLIB=1
    "SHELL:-s WASM=1"
    "SHELL:-s MIN_WEBGL_VERSION=2"
    "SHELL:-s MAX_WEBGL_VERSION=2"
    "SHELL:-s ALLOW_MEMORY_GROWTH=1"
    "SHELL:-s INITIAL_MEMORY=268435456"
    "SHELL:-s MAXIMUM_MEMORY=3758096384"
    "SHELL:-s STACK_SIZE=4194304"
    "SHELL:-s ENVIRONMENT=web"
    "SHELL:-s EXIT_RUNTIME=0"
    "SHELL:-s EXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8','HEAPF32','HEAPF64','HEAP32']"
    "SHELL:-s EXPORTED_FUNCTIONS=['_main','_malloc','_free','_fs_info','_fs_ready','_fsx_back','_fsp_back_guard']"
    # (an uncaught C++ exception is written to the console with its message: getExceptionMessage)
    "SHELL:-s EXPORT_EXCEPTION_HANDLING_HELPERS=1"
    "SHELL:-s ASSERTIONS=0"
    )
  # the browser's side of the host layer: every src/platform/web/library_*.js
  file(GLOB FAHRSIM_JS_LIBS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/web/library_*.js")
  foreach(lib IN LISTS FAHRSIM_JS_LIBS)
    target_link_options(fahrsim PRIVATE "SHELL:--js-library ${lib}")
  endforeach()
  set_property(TARGET fahrsim APPEND PROPERTY LINK_DEPENDS ${FAHRSIM_JS_LIBS})
  # the page around the module: copied beside it
  add_custom_command(TARGET fahrsim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${FAHRSIM_SITE}"
    COMMENT "the page (web/) beside the module")
else()
  # Native: each directory under src/ is one static library (fs_world, fs_sim …), every source
  # compiled once.  No NDEBUG: assert() is live everywhere in the native build.
  enable_testing()
  add_compile_options(${FAHRSIM_OPT} ${FAHRSIM_WARN})
  include_directories(${FAHRSIM_INCLUDE_DIRS})
  find_package(ZLIB REQUIRED)
  # the native host draws with OpenGL ES 3 through EGL (off screen), for pictures without a browser
  if(ANDROID)
    # (Android – cmake/android.cmake: EGL and GLES 3 are the NDK's; there is no libpng – the
    #  canvas writes its PNGs with plutovg, and the game's frame is not written as one there)
    set(FS_EGL_FOUND TRUE)
    set(FS_SDL3 ON)
  else()
    # --- v22/apps: Windows and macOS have no OpenGL ES of their own – ANGLE's libEGL and libGLESv2
    # (and the Khronos headers in include/) from a folder: -DFS_ANGLE_DIR=… (docs/SDL.md, .github/workflows/desktop.yml)
    set(FS_ANGLE_DIR "" CACHE PATH "a folder with ANGLE's libEGL and libGLESv2 (and include/: EGL, GLES3, KHR)")
    find_package(PkgConfig)
    if(FS_ANGLE_DIR)
      find_library(FS_ANGLE_EGL NAMES EGL libEGL PATHS "${FS_ANGLE_DIR}" "${FS_ANGLE_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
      find_library(FS_ANGLE_GLES NAMES GLESv2 libGLESv2 PATHS "${FS_ANGLE_DIR}" "${FS_ANGLE_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
      include_directories(BEFORE SYSTEM "${FS_ANGLE_DIR}/include")
      if(WIN32)
        # (EGL's header without <windows.h>: its near/far/min/max macros are names in the game)
        add_compile_definitions(EGL_NO_PLATFORM_SPECIFIC_TYPES NOMINMAX WIN32_LEAN_AND_MEAN)
      endif()
      add_library(fs_angle INTERFACE)
      target_link_libraries(fs_angle INTERFACE "${FS_ANGLE_EGL}" "${FS_ANGLE_GLES}")
      set(FS_EGL_FOUND TRUE)
    elseif(PkgConfig_FOUND)
      pkg_check_modules(FS_EGL IMPORTED_TARGET egl glesv2)
    endif()
    if(PkgConfig_FOUND)
      pkg_check_modules(FS_PNG IMPORTED_TARGET libpng)
    endif()
    # --- end v22/apps
  endif()
  if(FS_EGL_FOUND)
    add_compile_definitions(FS_NATIVE_GL=1)
  endif()
  if(FS_PNG_FOUND)
    add_compile_definitions(FS_HAVE_PNG=1)
    # (v22/apps: libpng outside the compiler's own places – Homebrew's on macOS)
    include_directories(SYSTEM ${FS_PNG_INCLUDE_DIRS})
  endif()

  # the precompiled header every library and test shares
  file(WRITE "${CMAKE_BINARY_DIR}/fs_pch.cpp" "// the standard headers, parsed once\n")
  add_library(fs_pch STATIC "${CMAKE_BINARY_DIR}/fs_pch.cpp")
  target_precompile_headers(fs_pch PRIVATE ${FAHRSIM_PCH})

  set(FS_LAYERS "")
  file(GLOB FS_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src/*")
  foreach(d IN LISTS FS_DIRS)
    get_filename_component(layer "${d}" NAME)
    if(IS_DIRECTORY "${d}" AND NOT layer STREQUAL "app")
      file(GLOB_RECURSE layer_sources CONFIGURE_DEPENDS "${d}/*.cpp")
      list(FILTER layer_sources EXCLUDE REGEX "/src/platform/(web|sdl)/")
      if(layer_sources)
        add_library(fs_${layer} STATIC ${layer_sources})
        target_precompile_headers(fs_${layer} REUSE_FROM fs_pch)
        list(APPEND FS_LAYERS fs_${layer})
      endif()
    endif()
  endforeach()
  if(TARGET fs_world AND TARGET fs_geo)
    target_link_libraries(fs_world PUBLIC fs_geo)
  endif()
  # the native 2D canvas paints with plutovg and reads SVG pictures with plutosvg (third_party/, MIT);
  # its fonts are in third_party/fonts (SIL OFL) – platform/native/canvas_native.cpp, canvas_fonts.cpp
  enable_language(C)
  file(GLOB FS_PLUTO_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutovg/source/*.c" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutosvg/source/plutosvg.c")
  add_library(fs_pluto STATIC ${FS_PLUTO_SOURCES})
  target_include_directories(fs_pluto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutovg/include" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutosvg/source")
  target_compile_definitions(fs_pluto PUBLIC PLUTOVG_BUILD_STATIC PLUTOSVG_BUILD_STATIC PRIVATE PLUTOVG_BUILD PLUTOSVG_BUILD)
  # (the pixels are painted here: quick code even in the quick native build; their warnings are theirs)
  target_compile_options(fs_pluto PRIVATE -O2 -w)
  find_library(FS_MATH_LIBRARY m)
  if(FS_MATH_LIBRARY)
    target_link_libraries(fs_pluto PUBLIC ${FS_MATH_LIBRARY})
  endif()
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/platform/native/canvas_native.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/native/canvas_fonts.cpp"
    PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutovg/include;${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutosvg/source;${CMAKE_CURRENT_SOURCE_DIR}/third_party/plutovg/source"
               COMPILE_DEFINITIONS "PLUTOVG_BUILD_STATIC;PLUTOSVG_BUILD_STATIC;FS_FONT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts\"")
  # --- 2.5, lane y: text shaping and right-to-left (docs/SDL.md "The page without a browser") ---
  # SheenBidi (third_party/sheenbidi, Apache-2.0): the Unicode Bidirectional Algorithm – one source (unity build).
  add_library(fs_sheenbidi STATIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sheenbidi/Source/SheenBidi.c")
  target_include_directories(fs_sheenbidi PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sheenbidi/Headers")
  target_compile_definitions(fs_sheenbidi PRIVATE SB_CONFIG_UNITY)
  target_compile_options(fs_sheenbidi PRIVATE -O2 -w)
  # HarfBuzz (MIT): shaping – Arabic letters joined, Devanagari and Bengali conjuncts and vowel signs.  The machine's
  # (pkg-config) on Linux when it has one; else its release, fetched and built as one source (src/harfbuzz.cc) with
  # its own font functions (no FreeType, ICU or GLib) – Windows, macOS, Android, and -DFS_FETCH_HARFBUZZ=ON.
  option(FS_FETCH_HARFBUZZ "build HarfBuzz from its release even where the machine has one" OFF)
  if(NOT FS_FETCH_HARFBUZZ AND NOT ANDROID AND NOT WIN32 AND NOT APPLE AND PkgConfig_FOUND)
    pkg_check_modules(FS_HB IMPORTED_TARGET harfbuzz)
  endif()
  if(FS_HB_FOUND)
    # (its headers and library only – not its -pthread, which would keep the precompiled header from being used)
    add_library(fs_harfbuzz INTERFACE)
    target_include_directories(fs_harfbuzz SYSTEM INTERFACE ${FS_HB_INCLUDE_DIRS})
    target_link_libraries(fs_harfbuzz INTERFACE ${FS_HB_LINK_LIBRARIES})
  else()
    include(FetchContent)
    # (SOURCE_SUBDIR names no CMakeLists: only fetched – the one source is built here)
    FetchContent_Declare(harfbuzz
      URL https://github.com/harfbuzz/harfbuzz/releases/download/14.6.0/harfbuzz-14.6.0.tar.xz
      URL_HASH SHA256=d07a007327277708a2a73ae437887cdbaf282937f6d03ca5467723e9099af586
      SOURCE_SUBDIR fs-not-built)
    FetchContent_MakeAvailable(harfbuzz)
    add_library(fs_harfbuzz STATIC "${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc")
    target_include_directories(fs_harfbuzz SYSTEM PUBLIC "${harfbuzz_SOURCE_DIR}/src")
    set_target_properties(fs_harfbuzz PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
    target_compile_options(fs_harfbuzz PRIVATE -O2 -w -fno-exceptions -fno-rtti)
  endif()
  target_link_libraries(fs_platform PUBLIC fs_harfbuzz fs_sheenbidi)
  # --- end 2.5, lane y
  set(FS_SYSTEM_LIBS ZLIB::ZLIB fs_pluto)
  if(ANDROID)
    list(APPEND FS_SYSTEM_LIBS EGL GLESv3)
  elseif(TARGET fs_angle)
    list(APPEND FS_SYSTEM_LIBS fs_angle)
  elseif(FS_EGL_FOUND)
    list(APPEND FS_SYSTEM_LIBS PkgConfig::FS_EGL)
  endif()
  if(FS_PNG_FOUND)
    list(APPEND FS_SYSTEM_LIBS PkgConfig::FS_PNG)
  endif()
  # (2.4, lane w: the network – platform/native/netstream.h: WinHTTP on Windows, Network.framework's TLS on Apple's)
  if(WIN32)
    list(APPEND FS_SYSTEM_LIBS winhttp)
  elseif(APPLE)
    list(APPEND FS_SYSTEM_LIBS "-framework Network")
  endif()
  # link these layers (all of them when none are named), whatever order they need each other in
  function(fs_link target)
    set(libs ${ARGN})
    if(NOT libs)
      set(libs ${FS_LAYERS})
    endif()
    if(APPLE)
      # (v22/apps: Apple's linker looks through every archive again by itself – CMake has no RESCAN for it)
      target_link_libraries(${target} PRIVATE ${libs} ${FS_SYSTEM_LIBS})
    else()
      string(REPLACE ";" "," group "${libs}")
      target_link_libraries(${target} PRIVATE "$<LINK_GROUP:RESCAN,${group}>" ${FS_SYSTEM_LIBS})
    endif()
    target_precompile_headers(${target} REUSE_FROM fs_pch)
  endfunction()

  if(ANDROID)
    # (no programs to run on this machine, no tests: only the library the APK carries)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/android.cmake")
    return()
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_native.cpp")
    add_executable(fahrsim "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_native.cpp")
    fs_link(fahrsim)
  endif()

  # tests/<name>_test.cpp → one executable each;  tools/dev/<name>.cpp → one tool each.
  # Built only when asked for (tools/t.sh <name> builds and runs one, tools/check.sh all).
  # A line "// LINK: world core platform" in the file names the layers it needs; without it, all.
  file(GLOB FAHRSIM_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.cpp")
  file(GLOB FAHRSIM_TOOLS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/dev/*.cpp")
  # tests known to fail (kept visible: each is a fault to be found, see tests/known-failing.txt)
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

  # The game in an SDL3 window (docs/SDL.md): src/platform/sdl beside the native host, the
  # program fahrsim-sdl (src/app/main_sdl.cpp) and its smoke test (tests/sdl/).
  if(FS_SDL3)
    if(NOT FS_EGL_FOUND)
      message(FATAL_ERROR "FS_SDL3 needs OpenGL ES 3 (egl, glesv2)")
    endif()
    find_package(SDL3 REQUIRED CONFIG)
    file(GLOB FS_SDL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/sdl/*.cpp")
    add_library(fs_sdl STATIC ${FS_SDL_SOURCES})
    target_precompile_headers(fs_sdl REUSE_FROM fs_pch)
    target_link_libraries(fs_sdl PUBLIC SDL3::SDL3)
    foreach(target fahrsim-sdl sdl_smoke_test)
      if(target STREQUAL "fahrsim-sdl")
        add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_sdl.cpp")
        # (v22/apps: on Windows a program with a window of its own, no console beside it)
        if(WIN32)
          set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE ON)
        endif()
      else()
        add_executable(${target} EXCLUDE_FROM_ALL "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdl/${target}.cpp")
        add_test(NAME ${target} COMMAND ${target} WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
      endif()
      target_compile_definitions(${target} PRIVATE "FS_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
      fs_link(${target} fs_sdl ${FS_LAYERS})
      target_link_libraries(${target} PRIVATE SDL3::SDL3)
    endforeach()
  endif()
endif()
