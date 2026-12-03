#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# OpenGL ES 3 for the desktop apps on Windows and macOS (docs/SDL.md, .github/workflows/desktop.yml):
# ANGLE's libEGL and libGLESv2 – as Chromium builds them, taken out of an Electron release (with
# SwiftShader beside them, and their licences) – and the Khronos headers (EGL, GLES3, KHR), into one
# folder for cmake -DFS_ANGLE_DIR=…  On Windows (MSYS2) the import libraries are made with gendef
# and llvm-dlltool.
#
#   tools/ci/angle.sh win32-x64|darwin-arm64|darwin-x64 OUT_DIR
set -euo pipefail
platform="$1" out="$2"
ELECTRON=v45.3.4
EGL_REGISTRY=aa39a34729e6d20b0b982e279c351976a5c91075
GL_REGISTRY=6af574a14089ccfee87efe230ebcdd8742859813
mkdir -p "$out/include/EGL" "$out/include/KHR" "$out/include/GLES3" "$out/licences"
get() { curl -fsSL --retry 5 --retry-delay 10 --retry-all-errors -o "$2" "$1"; }

for f in EGL/egl.h EGL/eglext.h EGL/eglplatform.h KHR/khrplatform.h; do
  get "https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/$EGL_REGISTRY/api/$f" "$out/include/$f"
done
for f in GLES3/gl3.h GLES3/gl3platform.h; do
  get "https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/$GL_REGISTRY/api/$f" "$out/include/$f"
done

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
get "https://github.com/electron/electron/releases/download/$ELECTRON/electron-$ELECTRON-$platform.zip" "$work/electron.zip"
case "$platform" in
  win32-*)
    unzip -q -j -o "$work/electron.zip" libEGL.dll libGLESv2.dll d3dcompiler_47.dll vk_swiftshader.dll vk_swiftshader_icd.json -d "$out"
    unzip -q -j -o "$work/electron.zip" LICENSE LICENSES.chromium.html -d "$out/licences"
    for lib in libEGL libGLESv2; do
      (cd "$work" && gendef "$out/$lib.dll" > /dev/null && llvm-dlltool -m i386:x86-64 -d "$lib.def" -D "$lib.dll" -l "$out/$lib.dll.a")
    done
    ;;
  darwin-*)
    libs="$(unzip -Z1 "$work/electron.zip" | grep -E '/Libraries/(libEGL\.dylib|libGLESv2\.dylib|libvk_swiftshader\.dylib|vk_swiftshader_icd\.json)$' | grep -v '/Versions/Current/' || true)"
    [ -n "$libs" ] || { unzip -Z1 "$work/electron.zip" | grep -iE 'egl|gles|swiftshader'; echo "angle.sh: no ANGLE in the zip"; exit 1; }
    echo "$libs"
    (cd "$work" && unzip -q -o electron.zip $(echo "$libs" | sed 's/ /?/g') LICENSE LICENSES.chromium.html)
    while IFS= read -r f; do cp "$work/$f" "$out/"; done <<< "$libs"
    cp "$work/LICENSE" "$work/LICENSES.chromium.html" "$out/licences/"
    # (linked as @rpath/…: the app finds them in its Frameworks/; changed, so signed again – ad hoc)
    for lib in libEGL libGLESv2; do
      install_name_tool -id "@rpath/$lib.dylib" "$out/$lib.dylib"
      otool -L "$out/$lib.dylib" | head -8
    done
    codesign --force -s - "$out"/*.dylib
    ;;
  *) echo "angle.sh: which platform is $platform?" >&2; exit 2 ;;
esac
ls -la "$out"
