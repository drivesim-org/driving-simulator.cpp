#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Does the packaged desktop app draw the drive?  (CI: .github/workflows/desktop.yml – docs/SDL.md.)
# Runs the program as a player would get it (from the unpacked package: web/ and fonts/ beside it,
# the map over the network) until it has drawn FRAMES pictures after the game is ready, writes the
# last one (--shot: the window's picture, the HUD over the 3D world) and checks it (check-shot.py).
#
#   tools/ci/desktop-render-check.sh PROGRAM OUT_DIR [FRAMES, 300] [-- more options for the program]
#
# OUT_DIR gets shot.png, log.txt, check.json.  The display: what SDL finds (a virtual X display –
# xvfb-run – on Linux; the runner's desktop on Windows and macOS).
set -u
program="$1" out="$2" frames="${3:-300}"
shift 3 2>/dev/null || shift $#
[ "${1:-}" = "--" ] && shift
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
rm -f "$out/shot.png"
start=$SECONDS
# (a quarter of an hour at most: software rendering is slow, the map comes over the network)
timeout 900 "$program" --frames="$frames" --shot="$out/shot.png" --mute --novsync --size=1280x720 "$@" > "$out/log.txt" 2>&1
status=$?
echo "desktop-render-check: the program answered $status after $((SECONDS - start)) s"
cat "$out/log.txt" | head -60
[ $status = 0 ] || { echo "desktop-render-check: FAILED – the program did not end well"; exit 1; }
[ -f "$out/shot.png" ] || { echo "desktop-render-check: FAILED – no picture written"; exit 1; }
grep -q "fahrsim-sdl: ready after" "$out/log.txt" || { echo "desktop-render-check: FAILED – the game never said it was ready"; exit 1; }
"${PYTHON:-python3}" "$here/check-shot.py" "$out/shot.png" --json "$out/check.json" || { echo "desktop-render-check: FAILED – the picture"; exit 1; }
echo "desktop-render-check: passed"
