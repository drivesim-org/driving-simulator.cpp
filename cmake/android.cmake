# SPDX-License-Identifier: AGPL-3.0-only
# The Android build (experimental – docs/SDL.md, "Android"): fahrsim-sdl as the library a
# NativeActivity loads, libmain.so.  What differs from the desktop's SDL build is said here.
#
# After progressive-chat's cmake/android.cmake (the same author, AGPL-3.0-only): the same fork
# of SDL3 at the same commit, with the same options.  progressive-chat asks for it through
# cmake-everywhere; here plain FetchContent does (the workflow hands it the checkout it has
# already made: -DFETCHCONTENT_SOURCE_DIR_SDL3=…).  And where progressive-chat builds an NDK of
# its own (it needs clang 23 for `import std`), this C++26 game (no modules yet) is built with the NDK the
# runner has.
#
#   cmake -S . -B build-android -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DFS_SDL3=ON
#   cmake --build build-android -t fahrsim-sdl          → build-android/libmain.so
#   tools/android/apk.sh …                              → the APK (see .github/workflows/android.yml)

# Progressive Engine (PE_SDL=ON) fetches the j4niwzis/SDL NativeActivity fork and builds `pe_sdl`.
# Here we link the game into libmain.so loaded by NativeActivity (android.app.lib_name "main").
add_library(fahrsim-sdl SHARED "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_sdl.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/app/main_android.cpp")
set_target_properties(fahrsim-sdl PROPERTIES OUTPUT_NAME main)
target_compile_definitions(fahrsim-sdl PRIVATE "FS_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
fs_link(fahrsim-sdl pe_sdl ${FS_LAYERS})
target_link_libraries(fahrsim-sdl PRIVATE SDL3::SDL3 android log)
# no symbol may stay unresolved in a library ART loads; pages of 16 KB (Android 15's devices)
target_link_options(fahrsim-sdl PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
