#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# OpenGL ES 3 for the macOS app (docs/SDL.md, .github/workflows/desktop.yml): ANGLE's libEGL and
# libGLESv2 (Metal and OpenGL back ends) with their headers, built by vcpkg (port "angle", BSD-3-Clause)
# into one folder for cmake -DFS_ANGLE_DIR=… (include/, lib/, the licence in licences/).
# (Electron and Chromium link ANGLE into their framework on macOS – no dylibs to take; on Windows,
#  MSYS2's package mingw-w64-clang-x86_64-angleproject is used instead.)
#
#   tools/ci/angle.sh OUT_DIR        (macOS; takes 20–40 minutes – CI keeps OUT_DIR in its cache)
set -euo pipefail
out="$1"
VCPKG_COMMIT=4702e381dbbd9b54d3f7e1eb565cd8981c1814cd   # (master of 2026-11-14)
triplet="$( [ "$(uname -m)" = arm64 ] && echo arm64-osx-dynamic || echo x64-osx-dynamic )"
if [ -f "$out/lib/libGLESv2.dylib" ]; then echo "angle.sh: $out is there (cache)"; exit 0; fi
work="${RUNNER_TEMP:-/tmp}/vcpkg"
[ -d "$work" ] || git clone -q https://github.com/microsoft/vcpkg.git "$work"
git -C "$work" checkout -q "$VCPKG_COMMIT"
"$work/bootstrap-vcpkg.sh" -disableMetrics > /dev/null
"$work/vcpkg" install --clean-after-build "angle[metal]:$triplet"
inst="$work/installed/$triplet"
mkdir -p "$out/lib" "$out/include" "$out/licences"
cp -R "$inst/include/EGL" "$inst/include/GLES3" "$inst/include/KHR" "$out/include/"
[ -d "$inst/include/GLES2" ] && cp -R "$inst/include/GLES2" "$out/include/"
cp "$inst/share/angle/copyright" "$out/licences/ANGLE-LICENSE.txt"
# (vcpkg names them liblibEGL_angle.dylib and liblibGLESv2_angle.dylib: here they get the names SDL and
#  the linker look for, linked as @rpath/… – the app finds them in its Frameworks/)
for lib in libEGL libGLESv2; do
  cp -L "$inst/lib/lib${lib}_angle.dylib" "$out/lib/$lib.dylib"
  chmod u+w "$out/lib/$lib.dylib"
  install_name_tool -id "@rpath/$lib.dylib" "$out/lib/$lib.dylib"
done
for f in "$out"/lib/libEGL.dylib "$out"/lib/libGLESv2.dylib; do
  for dep in $(otool -L "$f" | awk 'NR > 1 && /@rpath\// {print $1}'); do
    name="${dep#@rpath/}"
    case "$name" in
      liblibEGL_angle.dylib) install_name_tool -change "$dep" "@rpath/libEGL.dylib" "$f" ;;
      liblibGLESv2_angle.dylib) install_name_tool -change "$dep" "@rpath/libGLESv2.dylib" "$f" ;;
      libEGL.dylib|libGLESv2.dylib) ;;
      # (what else they need from vcpkg – zlib –, beside them)
      *) [ -f "$out/lib/$name" ] || { cp -L "$inst/lib/$name" "$out/lib/$name"; chmod u+w "$out/lib/$name"; } ;;
    esac
  done
done
codesign --force -s - "$out"/lib/*.dylib
otool -L "$out"/lib/*.dylib
ls -la "$out" "$out/lib"
