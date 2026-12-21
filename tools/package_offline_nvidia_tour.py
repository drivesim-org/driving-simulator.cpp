#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Assemble the offline Arch Linux NVIDIA Baunatal red-zone grand-tour bundle."""

import argparse
import gzip
import json
import math
import os
import shutil
import stat
import subprocess
import sys
import time
from pathlib import Path

REPO = Path("/home/user/Documents/driving-simulator.cpp")
BINARY_SRC = REPO / "build" / "baunatal_redzone_grand_tour"
FPV_BINARY_SRC = REPO / "build" / "baunatal_fpv_drone_tour"
MAP_SRC = Path("/home/user/.cache/drivesim-map")
ASSETS_SRC = Path("/home/user/Documents/driving-simulator.blend/docs/game_assets")
WEB_SRC = REPO / "web"
FONTS_SRC = REPO / "external" / "progressive-engine" / "third_party" / "fonts"
FFMPEG_SRC = Path("/home/user/.local/bin/ffmpeg")
OUT_DEFAULT = Path("/home/user/baunatal_offline_nvidia_tour")

GRID_OFFSET = 200000
TILE_SIZE = 500
TILE_BOX = (-3600.0, 4500.0, -3900.0, 3600.0)
LANDMARK_BOX = (-650.0, 1450.0, -1050.0, 600.0)
LANDMARK_RADIUS_SCALE = 1.6
GL_LIBS = {"libEGL.so.1", "libGLESv2.so.2", "libGLdispatch.so.0", "libGL.so.1", "libGLX.so.0"}
BASE_LIBS = {"libc.so.6", "libm.so.6", "libmvec.so.1", "libstdc++.so.6", "libgcc_s.so.1", "libz.so.1",
             "libpng16.so.16", "libdl.so.2", "librt.so.1", "libpthread.so.0", "libresolv.so.2"}
SKIP_LIBS = {"linux-vdso.so.1", "ld-linux-x86-64.so.2"}

LAUNCHER = r'''#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Offline Baunatal Red-Zone Grand Tour launcher (Arch Linux + NVIDIA).
# Zero internet access: all map, model, sign and font data comes from ./data.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
DATA_DIR="$SCRIPT_DIR/data"
BIN="$SCRIPT_DIR/bin/baunatal_redzone_grand_tour"
FPV_BIN="$SCRIPT_DIR/bin/baunatal_fpv_drone_tour"
LOADER="$SCRIPT_DIR/lib/ld-linux-x86-64.so.2"
GL_FALLBACK="$SCRIPT_DIR/lib_gl_fallback"
BUNDLED_FFMPEG="$SCRIPT_DIR/bin/ffmpeg"

MODE="full"
FILM="car"
WIDTH=1920
HEIGHT=1080
FPS="${TOUR_FPS:-30}"
FRAMES="${TOUR_FRAMES:-0}"
BITRATE="${TOUR_BITRATE:-}"
CHECK_ONLY=0
EXTRA_BIN_ARGS=()
OUT_FILE="${TOUR_OUT:-}"
KEYFRAMES_DIR="${TOUR_KEYFRAMES:-}"

usage() {
  cat <<'EOF2'
Usage: render_baunatal_tour_nvidia.sh [--check | --preview | --4k | --8k | --fpv-*] [options]

  Car grand tour (baunatal_redzone_grand_tour):
    (no mode)      Full grand tour, 1920x1080 at 30 fps
    --preview      Fast 1080p preview (20 s, 600 frames at 30 fps)
    --4k           Full grand tour, 3840x2160 at 30 fps
    --8k           Full grand tour, 7680x4320 at 30 fps

  FPV acrobatic drone film (baunatal_fpv_drone_tour, ~3.8 min, zero-disk pipe):
    --fpv          FPV film, 1920x1080 at 60 fps
    --fpv-4k60     FPV film, 3840x2160 at 60 fps
    --fpv-8k60     FPV film, 7680x4320 at 60 fps, ~380 Mbps (fits ~15 GiB disk)
    --fpv-preview  Fast 1080p60 15 s FPV preview
    --fpv-keyframes=DIR  Render a lightweight 16-shot 1280x720 JPG storyboard

  --check     Verify offline data, bundled loader, OpenGL driver and ffmpeg encoders

Options:
  --frames=N     Limit output frames (0 = full tour)
  --fps=N        Frame rate (default 30 car / 60 FPV)
  --out=FILE     Output MP4 path
  --data-dir=DIR Override bundled data directory

Environment overrides:
  TOUR_FPS, TOUR_FRAMES, TOUR_MAX_SECONDS, TOUR_OUT, TOUR_OUT_DIR,
  FS_USE_SOFTWARE=1 (use bundled Mesa fallback GL), FS_EGL_DEVICE=1,
  FS_EGL_SURFACELESS=1 (headless NVIDIA EGL), FS_STRICT_NVIDIA=0.

The script auto-detects NVIDIA EGL vendor JSON, sets NV_PRIME/GLX/EGL env vars,
runs the binary and bundled ffmpeg through the bundled glibc loader, prefers
hevc_nvenc then h264_nvenc, and falls back cleanly to libx264.
EOF2
}

for arg in "$@"; do
  case "$arg" in
    --check) CHECK_ONLY=1 ;;
    --preview) MODE="preview"; WIDTH=1920; HEIGHT=1080; FPS="${TOUR_FPS:-30}"; FRAMES="${TOUR_FRAMES:-600}" ;;
    --4k) MODE="4k"; WIDTH=3840; HEIGHT=2160; FPS="${TOUR_FPS:-30}"; FRAMES="${TOUR_FRAMES:-0}" ;;
    --8k) MODE="8k"; WIDTH=7680; HEIGHT=4320; FPS="${TOUR_FPS:-30}"; FRAMES="${TOUR_FRAMES:-0}" ;;
    --full) MODE="full"; WIDTH=1920; HEIGHT=1080; FPS="${TOUR_FPS:-30}"; FRAMES="${TOUR_FRAMES:-0}" ;;
    --fpv) FILM="fpv"; MODE="full"; WIDTH=1920; HEIGHT=1080; FPS="${TOUR_FPS:-60}"; FRAMES="${TOUR_FRAMES:-0}" ;;
    --fpv-preview) FILM="fpv"; MODE="preview"; WIDTH=1920; HEIGHT=1080; FPS="${TOUR_FPS:-60}"; FRAMES="${TOUR_FRAMES:-900}" ;;
    --fpv-4k60) FILM="fpv"; MODE="4k60"; WIDTH=3840; HEIGHT=2160; FPS="${TOUR_FPS:-60}"; FRAMES="${TOUR_FRAMES:-0}"; BITRATE="${BITRATE:-180M}" ;;
    --fpv-8k60) FILM="fpv"; MODE="8k60"; WIDTH=7680; HEIGHT=4320; FPS="${TOUR_FPS:-60}"; FRAMES="${TOUR_FRAMES:-0}"; BITRATE="${BITRATE:-380M}" ;;
    --fpv-keyframes=*) FILM="fpv"; MODE="keyframes"; KEYFRAMES_DIR="${arg#*=}"; WIDTH=1280; HEIGHT=720; FPS=60 ;;
    --bitrate=*) BITRATE="${arg#*=}" ;;
    --frames=*) FRAMES="${arg#*=}" ;;
    --fps=*) FPS="${arg#*=}" ;;
    --out=*) OUT_FILE="${arg#*=}" ;;
    --data-dir=*) DATA_DIR="${arg#*=}" ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown option: $arg" >&2; usage >&2; exit 2 ;;
  esac
done

if [ "$FILM" = "fpv" ]; then
  BIN="$SCRIPT_DIR/bin/baunatal_fpv_drone_tour"
fi
if [ ! -x "$BIN" ]; then
  echo "ERROR: missing executable $BIN" >&2
  exit 1
fi
if [ ! -f "$DATA_DIR/map/map.json" ] || [ ! -f "$DATA_DIR/game_assets/landmarks.json" ]; then
  echo "ERROR: bundled offline data missing under $DATA_DIR" >&2
  exit 1
fi

HOST_LIBS="/usr/lib:/usr/lib64:/lib:/lib64:/usr/local/lib"
for d in /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu; do
  if [ -d "$d" ]; then HOST_LIBS="$HOST_LIBS:$d"; fi
done

NV_SMI_LINE=""
if command -v nvidia-smi >/dev/null 2>&1; then
  NV_SMI_LINE="$(nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2>/dev/null | head -n 1 || true)"
fi

NVIDIA_EGL_JSON=""
for cand in /usr/share/glvnd/egl_vendor.d/*nvidia*.json /etc/egl/egl_external_platform.d/*nvidia*.json /usr/share/glvnd/egl_vendor.d/10_nvidia.json /usr/share/glvnd/egl_vendor.d/50_nvidia.json; do
  if [ -f "$cand" ]; then NVIDIA_EGL_JSON="$cand"; break; fi
done

USE_SOFTWARE="${FS_USE_SOFTWARE:-0}"
if [ "$USE_SOFTWARE" = "1" ]; then
  LIB_PATH="$SCRIPT_DIR/lib:$GL_FALLBACK:$HOST_LIBS"
  export LIBGL_ALWAYS_SOFTWARE=1
  export GALLIUM_DRIVER="${GALLIUM_DRIVER:-llvmpipe}"
  unset __EGL_VENDOR_LIBRARY_FILENAMES __NV_PRIME_RENDER_OFFLOAD __GLX_VENDOR_LIBRARY_NAME 2>/dev/null || true
else
  LIB_PATH="$SCRIPT_DIR/lib:$HOST_LIBS:$GL_FALLBACK"
  export __NV_PRIME_RENDER_OFFLOAD=1
  export __GLX_VENDOR_LIBRARY_NAME=nvidia
  export LIBGL_ALWAYS_SOFTWARE=0
  if [ -n "$NVIDIA_EGL_JSON" ]; then
    export __EGL_VENDOR_LIBRARY_FILENAMES="$NVIDIA_EGL_JSON"
  else
    echo "WARN: NVIDIA EGL vendor JSON not found; relying on default EGL discovery" >&2
  fi
  if [ "${FS_EGL_SURFACELESS:-0}" = "1" ] || [ "${FS_EGL_DEVICE:-0}" = "1" ]; then
    export EGL_PLATFORM="${EGL_PLATFORM:-surfaceless}"
  fi
fi

echo "== Baunatal Red-Zone Grand Tour (Offline NVIDIA) =="
echo "  bundle: ${SCRIPT_DIR}"
echo "  GPU:    ${NV_SMI_LINE:-nvidia-smi not available or no NVIDIA GPU reported}"
echo "  EGL:    ${__EGL_VENDOR_LIBRARY_FILENAMES:-system default}"
echo "  loader: ${LOADER}"

run_bin() {
  if [ -x "$LOADER" ]; then
    "$LOADER" --library-path "$LIB_PATH" "$BIN" --data-dir "$DATA_DIR" "$@"
  else
    "$BIN" --data-dir "$DATA_DIR" "$@"
  fi
}

find_ffmpeg() {
  if [ -x "$BUNDLED_FFMPEG" ]; then
    echo "$BUNDLED_FFMPEG"
  elif command -v ffmpeg >/dev/null 2>&1; then
    command -v ffmpeg
  fi
}

run_ffmpeg() {
  local ff="$1"; shift
  if [ "$ff" = "$BUNDLED_FFMPEG" ] && [ -x "$LOADER" ]; then
    "$LOADER" --library-path "$LIB_PATH" "$ff" "$@"
  else
    "$ff" "$@"
  fi
}

FFMPEG_BIN="$(find_ffmpeg)"
if [ -z "$FFMPEG_BIN" ]; then
  echo "ERROR: ffmpeg not found (neither bundled $BUNDLED_FFMPEG nor system ffmpeg)" >&2
  exit 1
fi
echo "  ffmpeg: ${FFMPEG_BIN}"

if [ "$CHECK_ONLY" = "1" ]; then
  echo "-- Binary + data + route + EGL self-check (offline) --"
  if [ "$FILM" = "fpv" ]; then
    if ! run_bin --print-plan >/dev/null; then
      echo "ERROR: FPV binary self-check failed" >&2
      exit 1
    fi
  elif ! run_bin --check --width 640 --height 360; then
    echo "ERROR: binary self-check failed" >&2
    exit 1
  fi
  ENC_LIST="$(run_ffmpeg "$FFMPEG_BIN" -hide_banner -encoders 2>/dev/null || true)"
  echo "-- ffmpeg encoders --"
  for enc in hevc_nvenc h264_nvenc libx264 libx265; do
    if printf '%s\n' "$ENC_LIST" | grep -qw "$enc"; then
      echo "  $enc: available"
    else
      echo "  $enc: missing"
    fi
  done
  if printf '%s\n' "$ENC_LIST" | grep -qw hevc_nvenc; then
    echo "Encoder selection: hevc_nvenc primary, h264_nvenc secondary, libx264 fallback"
  elif printf '%s\n' "$ENC_LIST" | grep -qw h264_nvenc; then
    echo "Encoder selection: h264_nvenc primary, libx264 fallback"
  else
    echo "Encoder selection: libx264 fallback (no NVENC in ffmpeg)"
  fi
  if [ -n "$NV_SMI_LINE" ]; then
    echo "NVIDIA GPU: ${NV_SMI_LINE}"
  else
    echo "WARN: no NVIDIA GPU reported by nvidia-smi; if rendering on NVIDIA, check driver and /dev/nvidia*" >&2
  fi
  echo "CHECK OK"
  exit 0
fi

if [ "$MODE" = "keyframes" ]; then
  mkdir -p "$KEYFRAMES_DIR"
  run_bin --keyframes "$KEYFRAMES_DIR" --keyframe-count 16 --width 1280 --height 720 --hud
  echo "DONE: keyframes in $KEYFRAMES_DIR"
  exit 0
fi

if [ -z "$OUT_FILE" ]; then
  OUT_DIR="${TOUR_OUT_DIR:-$HOME/Videos}"
  if ! mkdir -p "$OUT_DIR" 2>/dev/null || [ ! -w "$OUT_DIR" ]; then
    OUT_DIR="$SCRIPT_DIR/output"
  fi
  mkdir -p "$OUT_DIR"
  if [ "$FILM" = "fpv" ]; then
    OUT_FILE="$OUT_DIR/Baunatal_RedZone_FPV_Drone_${HEIGHT}p_${FPS}fps.mp4"
  elif [ "$MODE" = "preview" ]; then
    OUT_FILE="$OUT_DIR/Baunatal_RedZone_GrandTour_NVIDIA_preview_1080p.mp4"
  else
    OUT_FILE="$OUT_DIR/Baunatal_RedZone_GrandTour_NVIDIA_${HEIGHT}p_${MODE}.mp4"
  fi
fi
mkdir -p "$(dirname "$OUT_FILE")"

if [ "$FRAMES" != "0" ]; then
  EXTRA_BIN_ARGS+=("--frames" "$FRAMES")
fi
if [ -n "${TOUR_FRAME_STRIDE:-}" ]; then
  EXTRA_BIN_ARGS+=("--frame-stride" "$TOUR_FRAME_STRIDE")
fi
if [ -n "${TOUR_SETTLE:-}" ]; then
  EXTRA_BIN_ARGS+=("--settle" "$TOUR_SETTLE")
fi
if [ -n "${TOUR_MAX_SECONDS:-}" ]; then
  EXTRA_BIN_ARGS+=("--max-seconds" "$TOUR_MAX_SECONDS")
fi

# Build ordered encoder candidates: nvenc preferred, libx264 fallback.
AVAILABLE_ENC="$(run_ffmpeg "$FFMPEG_BIN" -hide_banner -encoders 2>/dev/null || true)"
CANDIDATES=()
if printf '%s\n' "$AVAILABLE_ENC" | grep -qw hevc_nvenc; then
  CANDIDATES+=("hevc_nvenc")
fi
if printf '%s\n' "$AVAILABLE_ENC" | grep -qw h264_nvenc && [ "$WIDTH" -le 4096 ] && [ "$HEIGHT" -le 2176 ]; then
  CANDIDATES+=("h264_nvenc")
fi
if [ "$HEIGHT" -gt 2176 ] && printf '%s\n' "$AVAILABLE_ENC" | grep -qw libx265; then
  CANDIDATES+=("libx265")
fi
if printf '%s\n' "$AVAILABLE_ENC" | grep -qw libx264; then
  CANDIDATES+=("libx264")
fi
if [ "${#CANDIDATES[@]}" -eq 0 ]; then
  CANDIDATES=("libx264")
fi

shell_quote() {
  printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

FF_PREFIX=""
if [ "$FFMPEG_BIN" = "$BUNDLED_FFMPEG" ] && [ -x "$LOADER" ]; then
  FF_PREFIX="$(shell_quote "$LOADER") --library-path $(shell_quote "$LIB_PATH") $(shell_quote "$FFMPEG_BIN")"
else
  FF_PREFIX="$(shell_quote "$FFMPEG_BIN")"
fi

if [ "$FILM" = "fpv" ] && [ -z "$BITRATE" ]; then
  if [ "$HEIGHT" -ge 4000 ]; then BITRATE="380M"; elif [ "$HEIGHT" -ge 2000 ]; then BITRATE="180M"; fi
fi
if [ -n "$BITRATE" ]; then
  BR_NUM="${BITRATE%[A-Za-z]}"
  BUFSIZE="$((BR_NUM * 2))M"
fi

attempt=0
for ENC in "${CANDIDATES[@]}"; do
  attempt=$((attempt + 1))
  case "$ENC" in
    hevc_nvenc)
      if [ "$FILM" = "fpv" ] && [ -n "$BITRATE" ]; then
        VENC=(-c:v hevc_nvenc -preset p4 -tune hq -rc vbr -b:v "$BITRATE" -maxrate "$BITRATE" -bufsize "$BUFSIZE" -pix_fmt yuv420p)
      else
        VENC=(-c:v hevc_nvenc -preset p4 -tune hq -rc vbr -cq 18 -b:v 0 -pix_fmt yuv420p)
      fi
      ;;
    h264_nvenc)
      if [ "$FILM" = "fpv" ] && [ -n "$BITRATE" ]; then
        VENC=(-c:v h264_nvenc -preset p4 -rc vbr -b:v "$BITRATE" -maxrate "$BITRATE" -bufsize "$BUFSIZE" -pix_fmt yuv420p)
      else
        VENC=(-c:v h264_nvenc -preset p4 -rc vbr -cq 18 -b:v 0 -pix_fmt yuv420p)
      fi
      ;;
    libx265)
      if [ "$FILM" = "fpv" ] && [ -n "$BITRATE" ]; then
        VENC=(-c:v libx265 -preset medium -b:v "$BITRATE" -pix_fmt yuv420p)
      else
        VENC=(-c:v libx265 -preset fast -crf 20 -pix_fmt yuv420p)
      fi
      ;;
    libx264)
      if [ "$FILM" = "fpv" ] && [ -n "$BITRATE" ]; then
        VENC=(-c:v libx264 -preset medium -b:v "$BITRATE" -pix_fmt yuv420p)
      elif [ "$MODE" = "preview" ]; then
        VENC=(-c:v libx264 -preset veryfast -crf 20 -pix_fmt yuv420p)
      else
        VENC=(-c:v libx264 -preset medium -crf 18 -pix_fmt yuv420p)
      fi
      ;;
    *)
      echo "ERROR: unsupported encoder $ENC" >&2
      exit 1
      ;;
  esac

  PIPE_CMD="$FF_PREFIX -y -hide_banner -loglevel warning -stats -f rawvideo -pix_fmt rgba -s ${WIDTH}x${HEIGHT} -r ${FPS} -i - -an"
  for a in "${VENC[@]}"; do PIPE_CMD="$PIPE_CMD $(shell_quote "$a")"; done
  PIPE_CMD="$PIPE_CMD -movflags +faststart $(shell_quote "$OUT_FILE")"

  echo "-- Render attempt ${attempt}/${#CANDIDATES[@]}: mode=${MODE} ${WIDTH}x${HEIGHT} @ ${FPS} fps, frames=${FRAMES}, encoder=${ENC} --"
  echo "   output: ${OUT_FILE}"
  rm -f "$OUT_FILE"
  if run_bin --width "$WIDTH" --height "$HEIGHT" --fps "$FPS" --pipe-cmd "$PIPE_CMD" "${EXTRA_BIN_ARGS[@]}"; then
    if [ -s "$OUT_FILE" ]; then
      echo "DONE: ${OUT_FILE} ($(du -h "$OUT_FILE" | cut -f1))"
      exit 0
    fi
    echo "WARN: render succeeded but output is empty" >&2
  else
    echo "WARN: attempt ${attempt} with ${ENC} failed" >&2
  fi
  rm -f "$OUT_FILE"
done

echo "ERROR: all encoder attempts failed: ${CANDIDATES[*]}" >&2
echo "Hint: run '$0 --check'; if EGL context creation fails, try FS_EGL_SURFACELESS=1 $0 $MODE or FS_USE_SOFTWARE=1 $0 --check" >&2
exit 1
'''

DESKTOP = '''[Desktop Entry]
Version=1.0
Type=Application
Name=Render Baunatal Red-Zone Tour (NVIDIA)
Comment=1-click offline full Baunatal red-zone grand tour film render on NVIDIA GPU
Exec=/home/user/baunatal_offline_nvidia_tour/render_baunatal_tour_nvidia.sh --4k
Path=/home/user/baunatal_offline_nvidia_tour
Terminal=true
Icon=video-x-generic
Categories=AudioVideo;Video;Utility;
StartupNotify=true
'''

README = '''Baunatal Red-Zone Grand Tour - Offline Arch Linux NVIDIA Bundle
================================================================

1-click offline film renderer for the full Baunatal red zone (Z7 -> Z5 -> Z6 -> Z3 -> Z1 -> Z2 -> Z4 -> ZOB).
No internet connection is used.

Quick start
-----------
  ./render_baunatal_tour_nvidia.sh --check     verify binary, data, EGL driver, ffmpeg encoders
  ./render_baunatal_tour_nvidia.sh --preview   fast 1920x1080 preview (600 frames / 20 s)
  ./render_baunatal_tour_nvidia.sh --4k        full grand tour at 3840x2160 (30 fps)
  ./render_baunatal_tour_nvidia.sh --8k        full grand tour at 7680x4320 (30 fps)
  ./render_baunatal_tour_nvidia.sh             full grand tour at 1920x1080 (30 fps)

The desktop shortcut Render_Baunatal_Tour_NVIDIA.desktop launches the 4K full tour.
Default output goes to $HOME/Videos/Baunatal_RedZone_GrandTour_NVIDIA_<res>.mp4
(or ./output/ when $HOME/Videos is not writable). Override with --out=/path.mp4.

NVIDIA and portability
----------------------
The launcher auto-detects NVIDIA EGL vendor JSON (e.g. /usr/share/glvnd/egl_vendor.d/10_nvidia.json)
and exports __NV_PRIME_RENDER_OFFLOAD=1, __GLX_VENDOR_LIBRARY_NAME=nvidia,
__EGL_VENDOR_LIBRARY_FILENAMES=... and LIBGL_ALWAYS_SOFTWARE=0.

The binary and bundled ffmpeg run through the bundled glibc loader:
  lib/ld-linux-x86-64.so.2 --library-path lib:<host libs>:lib_gl_fallback
Bundled lib/ contains glibc, libm, libmvec, libstdc++, libgcc_s, libz, libpng16, libdl,
librt and libpthread, so the bundle runs on older Arch Linux systems with mismatched
system glibc/libstdc++/libpng/libz. Host NVIDIA/EGL libraries are loaded from /usr/lib
and multiarch dirs; lib_gl_fallback/ holds Mesa EGL/GLES libraries used only when host GL
is unavailable (or when FS_USE_SOFTWARE=1).

Encoder selection prefers hevc_nvenc, then h264_nvenc (up to 4K), then libx265 (8K if
available), and falls back cleanly to libx264 when NVENC is missing or fails.

Headless NVIDIA troubleshooting
-------------------------------
If EGL context creation fails without an X/Wayland session, try:
  FS_EGL_SURFACELESS=1 ./render_baunatal_tour_nvidia.sh --check
or run inside Xvfb / a desktop session. For a software diagnostic:
  FS_USE_SOFTWARE=1 ./render_baunatal_tour_nvidia.sh --check

Layout
------
  bin/baunatal_redzone_grand_tour   native C++ renderer (real physics + smooth drone camera)
  bin/baunatal_fpv_drone_tour       native C++ 6-DOF FPV acrobatic drone film renderer (3.8 min, zero-disk pipe)
  bin/ffmpeg                        bundled ffmpeg (hevc_nvenc, h264_nvenc, libx264)
  lib/                              bundled loader + base runtime libraries + BUNDLE_LIBS.txt
  lib_gl_fallback/                  bundled Mesa EGL/GLES fallback libraries
  data/map/                         map.json, net.bin.gz, all w/ chunks, Baunatal + patched .fsb tiles,
                                    lines/timetable/stops/rails/air/services/signs/buslines/addresses
  data/game_assets/                 manifest.json, landmarks.json, textures, Baunatal landmark GLBs,
                                    vehicle/tree/lamp GLBs (e39, passat, kastenwagen, ...), merged web assets
  data/signs/                       traffic-sign manifest, signs.json and SVG sprites
  data/lang/                        en.json, de.json, index.json
  data/fonts/                       Noto / Roboto Condensed fonts
  qa_test_strip/                    4-frame QA test strip (frame_001..004.jpg), when present
'''


def log(msg: str) -> None:
    print(f"[package] {msg}", flush=True)


def run_capture(cmd):
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return p.returncode, p.stdout
    except OSError as exc:
        return 127, str(exc)


def ldd_map(path: Path):
    rc, out = run_capture(["ldd", str(path)])
    deps = {}
    if rc != 0 and "not a dynamic" not in out:
        log(f"WARN ldd {path}: {out.strip()}")
    for line in out.splitlines():
        line = line.strip()
        if "=>" not in line:
            continue
        left, right = line.split("=>", 1)
        soname = left.strip()
        target = right.strip().split(" (", 1)[0].strip()
        if soname and target and Path(target).exists():
            deps[soname] = Path(target).resolve()
    return deps


def copy_file(src: Path, dst: Path) -> int:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    return dst.stat().st_size


def copy_tree_files(src: Path, dst: Path, skip_names=None, max_depth=None):
    total = 0
    count = 0
    if not src.is_dir():
        return 0, 0
    for root, dirs, files in os.walk(src):
        rel = Path(root).relative_to(src)
        if max_depth is not None and len(rel.parts) >= max_depth:
            dirs[:] = []
        for fn in files:
            if skip_names and fn in skip_names and rel == Path("."):
                continue
            sp = Path(root) / fn
            if sp.is_symlink() and not sp.exists():
                continue
            dp = dst / rel / fn
            total += copy_file(sp, dp)
            count += 1
    return count, total


def dir_size(path: Path) -> int:
    total = 0
    for root, _dirs, files in os.walk(path):
        for fn in files:
            try:
                total += (Path(root) / fn).stat().st_size
            except OSError:
                pass
    return total


def ensure_binary(build: bool) -> None:
    if BINARY_SRC.exists() and not build:
        return
    log("building baunatal_redzone_grand_tour and baunatal_fpv_drone_tour ...")
    cmd = "cd %s && FS_JOBS=2 ./tools/t.sh baunatal_redzone_grand_tour --help >/dev/null && FS_JOBS=2 cmake --build build --target baunatal_fpv_drone_tour >/dev/null" % REPO
    rc = subprocess.call(["bash", "-lc", cmd])
    if rc != 0 or not BINARY_SRC.exists():
        raise SystemExit("failed to build baunatal_redzone_grand_tour")
    if not FPV_BINARY_SRC.exists():
        log(f"WARN: baunatal_fpv_drone_tour not built at {FPV_BINARY_SRC}")


def package_map(out_dir: Path) -> None:
    log("copying offline map data ...")
    dst = out_dir / "data" / "map"
    dst.mkdir(parents=True, exist_ok=True)
    root_files = [
        "map.json", "net.bin.gz", "patch.json", "far.bin.gz", "lines.json.gz",
        "timetable.json.gz", "stops.json.gz", "rails.json.gz", "air.json.gz",
        "services.json.gz", "signs.json.gz", "buslines.json.gz", "addresses.json.gz",
    ]
    for fn in root_files:
        sp = MAP_SRC / fn
        if sp.exists():
            copy_file(sp, dst / fn)
        else:
            log(f"WARN: missing map source file {fn}")

    # All 4 km road chunks for uninterrupted offline streaming.
    w_src = MAP_SRC / "w"
    w_dst = dst / "w"
    w_dst.mkdir(parents=True, exist_ok=True)
    w_count = 0
    for sp in sorted(w_src.glob("*.json.gz")):
        copy_file(sp, w_dst / sp.name)
        w_count += 1
    log(f"  chunks: {w_count} files, {dir_size(w_dst) / 1e6:.1f} MB")

    # Baunatal bounding box tiles plus every patched tile from patch.json.
    min_x, max_x, min_z, max_z = TILE_BOX
    ix0 = math.floor((min_x + GRID_OFFSET) / TILE_SIZE)
    ix1 = math.floor((max_x + GRID_OFFSET) / TILE_SIZE)
    iz0 = math.floor((min_z + GRID_OFFSET) / TILE_SIZE)
    iz1 = math.floor((max_z + GRID_OFFSET) / TILE_SIZE)
    wanted = set(f"{ix}_{iz}.fsb" for ix in range(ix0, ix1 + 1) for iz in range(iz0, iz1 + 1))
    region_tile_count = len(wanted)
    patch_file = MAP_SRC / "patch.json"
    if patch_file.exists():
        try:
            patch = json.loads(patch_file.read_text(encoding="utf-8"))
            for rel in patch.get("files", []):
                if isinstance(rel, str) and rel.startswith("tiles/"):
                    wanted.add(rel.split("/", 1)[1])
        except Exception as exc:
            log(f"WARN: could not read patch.json: {exc}")

    tiles_src = MAP_SRC / "tiles"
    tiles_dst = dst / "tiles"
    tiles_dst.mkdir(parents=True, exist_ok=True)
    tile_count = 0
    tile_bytes = 0
    missing = []
    for name in sorted(wanted):
        sp = tiles_src / name
        if sp.exists():
            tile_bytes += copy_file(sp, tiles_dst / name)
            tile_count += 1
        else:
            missing.append(name)
    log(f"  tiles: {tile_count} files ({region_tile_count} region bbox x{ix0}..{ix1} z{iz0}..{iz1} + patched), {tile_bytes / 1e6:.1f} MB")
    if missing:
        log(f"  note: {len(missing)} listed tiles not present at source: {missing[:5]}")


def package_assets(out_dir: Path) -> None:
    log("copying offline game assets ...")
    dst = out_dir / "data" / "game_assets"
    dst.mkdir(parents=True, exist_ok=True)

    # 1. All top-level files of docs/game_assets (manifest, vehicles, trees, props) and textures.
    count, total = 0, 0
    for sp in sorted(ASSETS_SRC.iterdir()):
        if sp.is_file():
            total += copy_file(sp, dst / sp.name)
            count += 1
    tex_src = ASSETS_SRC / "textures"
    tex_count, tex_bytes = copy_tree_files(tex_src, dst / "textures")
    log(f"  top-level files: {count}, {total / 1e6:.1f} MB; textures: {tex_count} files, {tex_bytes / 1e6:.2f} MB")

    # 2. Baunatal red-zone landmark GLBs referenced by landmarks.json.
    lj = ASSETS_SRC / "landmarks.json"
    glbs = set()
    if lj.exists():
        data = json.loads(lj.read_text(encoding="utf-8"))
        x0, x1, z0, z1 = LANDMARK_BOX
        for b in data.get("buildings", []):
            try:
                x = float(b.get("x", 0.0))
                z = float(b.get("z", 0.0))
                r = float(b.get("radius", 240.0)) * LANDMARK_RADIUS_SCALE
            except (TypeError, ValueError):
                continue
            if x + r >= x0 and x - r <= x1 and z + r >= z0 and z - r <= z1:
                g = b.get("glb")
                if isinstance(g, str) and g:
                    glbs.add(g)
    lm_count, lm_bytes, lm_missing = 0, 0, []
    for rel in sorted(glbs):
        sp = ASSETS_SRC / rel
        if sp.exists():
            lm_bytes += copy_file(sp, dst / rel)
            lm_count += 1
        else:
            lm_missing.append(rel)
    log(f"  landmark GLBs (red zone): {lm_count} files, {lm_bytes / 1e6:.1f} MB")
    if lm_missing:
        log(f"  WARN: missing landmark GLBs: {lm_missing[:5]}")

    # 3. Merge web/game_assets (Poly Haven trees/shrubs, bumpers, clusters, steering wheels).
    web_assets = WEB_SRC / "game_assets"
    web_count, web_bytes = copy_tree_files(web_assets, dst, skip_names={"manifest.json"})
    log(f"  merged web/game_assets: {web_count} files, {web_bytes / 1e6:.1f} MB")

    # 4. Signs, language dictionaries and fonts.
    signs_count, signs_bytes = copy_tree_files(WEB_SRC / "signs", out_dir / "data" / "signs")
    lang_dst = out_dir / "data" / "lang"
    lang_dst.mkdir(parents=True, exist_ok=True)
    lang_bytes = 0
    for fn in ("en.json", "de.json", "index.json"):
        sp = WEB_SRC / "lang" / fn
        if sp.exists():
            lang_bytes += copy_file(sp, lang_dst / fn)
    fonts_count, fonts_bytes = copy_tree_files(FONTS_SRC, out_dir / "data" / "fonts")
    log(f"  signs: {signs_count} files {signs_bytes / 1e6:.2f} MB; lang: {lang_bytes / 1e6:.2f} MB; fonts: {fonts_count} files {fonts_bytes / 1e6:.2f} MB")


def package_runtime(out_dir: Path) -> None:
    log("packaging binary, portable libs and bundled ffmpeg ...")
    bin_dir = out_dir / "bin"
    lib_dir = out_dir / "lib"
    gl_dir = out_dir / "lib_gl_fallback"
    bin_dir.mkdir(parents=True, exist_ok=True)
    lib_dir.mkdir(parents=True, exist_ok=True)
    gl_dir.mkdir(parents=True, exist_ok=True)

    copy_file(BINARY_SRC, bin_dir / "baunatal_redzone_grand_tour")
    os.chmod(bin_dir / "baunatal_redzone_grand_tour", 0o755)
    if FPV_BINARY_SRC.exists():
        copy_file(FPV_BINARY_SRC, bin_dir / "baunatal_fpv_drone_tour")
        os.chmod(bin_dir / "baunatal_fpv_drone_tour", 0o755)
    else:
        log(f"WARN: FPV binary missing: {FPV_BINARY_SRC}")

    loader_src = Path("/lib64/ld-linux-x86-64.so.2")
    if not loader_src.exists():
        loader_src = Path("/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2")
    if loader_src.exists():
        copy_file(loader_src.resolve(), lib_dir / "ld-linux-x86-64.so.2")
        os.chmod(lib_dir / "ld-linux-x86-64.so.2", 0o755)
    else:
        log("WARN: ld-linux-x86-64.so.2 not found; wrapper will use system loader")

    ffmpeg_src = FFMPEG_SRC
    if not ffmpeg_src.exists():
        which = shutil.which("ffmpeg")
        if which:
            ffmpeg_src = Path(which)
    bundled_ffmpeg = False
    if ffmpeg_src.exists():
        copy_file(ffmpeg_src, bin_dir / "ffmpeg")
        os.chmod(bin_dir / "ffmpeg", 0o755)
        bundled_ffmpeg = True
        log(f"  ffmpeg: copied {ffmpeg_src} ({(bin_dir / 'ffmpeg').stat().st_size / 1e6:.1f} MB)")
    else:
        log("WARN: ffmpeg executable not found to bundle")

    exes = [BINARY_SRC] + ([FPV_BINARY_SRC] if FPV_BINARY_SRC.exists() else []) + ([ffmpeg_src] if bundled_ffmpeg else [])
    all_deps = {}
    for exe in exes:
        for soname, path in ldd_map(exe).items():
            all_deps.setdefault(soname, path)

    copied_base = set()
    for soname, path in sorted(all_deps.items()):
        if soname in GL_LIBS or soname in SKIP_LIBS:
            continue
        if soname in BASE_LIBS or soname.startswith("libstdc++"):
            copy_file(path, lib_dir / soname)
            copied_base.add(soname)
    # Common merged-libc stubs on Debian/glibc >= 2.34 needed by older glibc loaders.
    for extra in ("libpthread.so.0", "libdl.so.2", "librt.so.1", "libmvec.so.1", "libresolv.so.2"):
        if extra in copied_base or (lib_dir / extra).exists():
            continue
        for base in ("/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/lib64", "/usr/lib"):
            cand = Path(base) / extra
            if cand.exists():
                copy_file(cand.resolve(), lib_dir / extra)
                copied_base.add(extra)
                break
    log(f"  base libs: {len(copied_base)} files ({dir_size(lib_dir) / 1e6:.1f} MB incl loader)")

    # Fallback GL (Mesa EGL/GLES + transitive host deps) for machines without host GL or FS_USE_SOFTWARE=1.
    gl_copied = set()
    queue = []
    for soname, path in sorted(all_deps.items()):
        if soname in GL_LIBS:
            queue.append((soname, path))
    while queue:
        soname, path = queue.pop(0)
        if soname in gl_copied or soname in SKIP_LIBS:
            continue
        copy_file(path, gl_dir / soname)
        gl_copied.add(soname)
        for dep_soname, dep_path in ldd_map(path).items():
            if dep_soname in gl_copied or dep_soname in SKIP_LIBS or dep_soname in copied_base:
                continue
            if dep_soname in BASE_LIBS or dep_soname.startswith("libnvidia-"):
                continue
            queue.append((dep_soname, dep_path))
    log(f"  GL fallback libs: {len(gl_copied)} files ({dir_size(gl_dir) / 1e6:.1f} MB)")

    # Diagnostics manifest.
    lines = ["Baunatal Offline NVIDIA Tour - bundled runtime", f"Built: {time.strftime('%Y-%m-%d %H:%M:%S')}", ""]
    lines.append("lib/: " + ", ".join(sorted(p.name for p in lib_dir.iterdir() if p.is_file())))
    lines.append("lib_gl_fallback/: " + ", ".join(sorted(gl_copied)))
    lines.append("")
    lines.append("ldd baunatal_redzone_grand_tour:")
    lines.append(run_capture(["ldd", str(BINARY_SRC)])[1].strip())
    if FPV_BINARY_SRC.exists():
        lines.append("")
        lines.append("ldd baunatal_fpv_drone_tour:")
        lines.append(run_capture(["ldd", str(FPV_BINARY_SRC)])[1].strip())
    if bundled_ffmpeg:
        lines.append("")
        lines.append("ldd ffmpeg:")
        lines.append(run_capture(["ldd", str(ffmpeg_src)])[1].strip())
    (lib_dir / "BUNDLE_LIBS.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def package_scripts(out_dir: Path) -> None:
    script = out_dir / "render_baunatal_tour_nvidia.sh"
    script.write_text(LAUNCHER, encoding="utf-8", newline="\n")
    script.chmod(script.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    desktop = out_dir / "Render_Baunatal_Tour_NVIDIA.desktop"
    desktop.write_text(DESKTOP, encoding="utf-8", newline="\n")
    desktop.chmod(desktop.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    (out_dir / "README.txt").write_text(README, encoding="utf-8", newline="\n")


def main() -> int:
    ap = argparse.ArgumentParser(description="Package offline Arch Linux NVIDIA Baunatal tour bundle")
    ap.add_argument("--out", default=str(OUT_DEFAULT))
    ap.add_argument("--build", action="store_true", help="force rebuild of the C++ tool via tools/t.sh")
    ap.add_argument("--keep-map-assets", action="store_true", help="reuse existing map/game_assets copies")
    args = ap.parse_args()
    out = Path(args.out)

    ensure_binary(args.build)
    log(f"output bundle: {out}")
    out.mkdir(parents=True, exist_ok=True)
    for sub in ("bin", "lib", "lib_gl_fallback", "data", "qa_test_strip"):
        p = out / sub
        if p.exists() and not (args.keep_map_assets and sub == "data"):
            shutil.rmtree(p)
    if not args.keep_map_assets:
        data = out / "data"
        if data.exists():
            shutil.rmtree(data)
        data.mkdir(parents=True, exist_ok=True)
        package_map(out)
        package_assets(out)
    package_runtime(out)
    package_scripts(out)

    # Copy QA test strip if it already exists alongside the packager or in scratch.
    strip_candidates = [
        Path("/home/user/.gemini/antigravity/brain/4565fb45-82e7-425d-ac24-0a3dc8099fa7/scratch/baunatal_strip"),
        Path("/tmp/baunatal_strip"),
        out / "qa_test_strip",
    ]
    qa_dst = out / "qa_test_strip"
    for cand in strip_candidates:
        if cand.is_dir():
            jpgs = sorted(cand.glob("frame_*.jpg"))
            if len(jpgs) >= 4:
                qa_dst.mkdir(parents=True, exist_ok=True)
                for jpg in jpgs[:4]:
                    shutil.copy2(jpg, qa_dst / jpg.name)
                log(f"copied QA strip from {cand}")
                break

    total = dir_size(out)
    log(f"bundle ready: {total / 1e6:.1f} MB ({total / (1024 ** 3):.2f} GiB) in {out}")
    for sub in ("bin", "lib", "lib_gl_fallback", "data/map", "data/map/tiles", "data/map/w",
                "data/game_assets", "data/game_assets/landmarks", "data/signs", "data/fonts"):
        p = out / sub
        if p.exists():
            log(f"  {sub:28s} {dir_size(p) / 1e6:9.2f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
