#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Does the packaged desktop app draw its menus and the drive, and can they be used?  (CI:
# .github/workflows/desktop.yml – docs/SDL.md.)  Runs the program as a player would get it (from the
# unpacked package: web/ and fonts/ beside it, the map over the network) through a scripted run
# (--script, fingers as SDL tells of them): the start menu, a tap on its start button, the drive, a tap on
# the street block (the pause menu), its settings, back, resume, the drive again, then back to the menu –
# a picture at each stop, each checked (check-shot.py: the drive's with the HUD over the 3D world, the
# menus' with the interface on them).
#
#   tools/ci/desktop-render-check.sh PROGRAM OUT_DIR [FRAMES, ignored] [-- more options for the program]
#
# OUT_DIR gets news.png ("What's new", shown at the first start), menu.png, shot.png (the drive), pause.png, settings.png, back.png, menu-again.png,
# menu-ar.png and menu-hi.png (2.5: the menu in Arabic and Hindi, the program started again), log*.txt,
# check*.json.  The display: what SDL finds (a virtual X display – xvfb-run – on Linux; the runner's desktop
# on Windows and macOS).
set -u
program="$1" out="$2" frames="${3:-300}"
shift 3 2>/dev/null || shift $#
[ "${1:-}" = "--" ] && shift
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
rm -f "$out"/*.png
start=$SECONDS
script="until:.news;shot:news;tap:.news .x-close;until:.st-go;shot:menu;tap:.st-go;state:drive;wait:30000;shot:shot;tap:.hud .nav;state:pause;until:.pause-resume;shot:pause"
script="$script;tap:.pause-small|Settings;until:.settings-tabs;shot:settings;tap:.x-close;until:.pause-resume;tap:.pause-resume;state:drive;wait:4000;shot:back"
script="$script;tap:.hud .nav;state:pause;until:.pause-quit;tap:.pause-quit;state:menu;until:.st-go;shot:menu-again"
# (a quarter of an hour at most: software rendering is slow, the map comes over the network)
timeout 900 "$program" --lang=en --script="$script" --shot="$out/shot.png" --mute --novsync --size=1280x720 "$@" > "$out/log.txt" 2>&1
status=$?
echo "desktop-render-check: the program answered $status after $((SECONDS - start)) s"
cat "$out/log.txt" | head -300
[ $status = 0 ] || { echo "desktop-render-check: FAILED – the program did not end well"; exit 1; }
grep -q "fahrsim-sdl: ready after" "$out/log.txt" || { echo "desktop-render-check: FAILED – the game never said it was ready"; exit 1; }
grep -q "fahrsim-sdl: script: done" "$out/log.txt" || { echo "desktop-render-check: FAILED – the scripted run did not end"; exit 1; }
for p in news menu shot pause settings back menu-again; do
  [ -f "$out/$p.png" ] || { echo "desktop-render-check: FAILED – no picture $p.png"; exit 1; }
done
"${PYTHON:-python3}" "$here/check-shot.py" "$out/shot.png" --json "$out/check.json" || { echo "desktop-render-check: FAILED – the drive's picture"; exit 1; }
"${PYTHON:-python3}" "$here/check-shot.py" "$out/back.png" --json "$out/check-back.json" || { echo "desktop-render-check: FAILED – the drive after the pause"; exit 1; }
for p in news menu pause settings menu-again; do
  "${PYTHON:-python3}" "$here/check-shot.py" "$out/$p.png" --menu --differs "$out/shot.png" --json "$out/check-$p.json" || { echo "desktop-render-check: FAILED – the picture $p.png"; exit 1; }
done
# (2.5, lane y) the menu in Arabic (right to left, joined letters) and in Hindi (conjuncts, vowel signs): the program
# started again with --lang, its menu taken (menu-ar.png, menu-hi.png) and checked as the menus are
for lang in ar hi; do
  timeout 600 "$program" --lang=$lang --script="tapif:.news .x-close;until:.st-go;wait:3000;shot:menu-$lang" --shot="$out/shot-$lang.png" --mute --novsync --size=1280x720 "$@" > "$out/log-$lang.txt" 2>&1
  status=$?
  grep -E "script|ready" "$out/log-$lang.txt" | head -20
  [ $status = 0 ] && [ -f "$out/menu-$lang.png" ] || { echo "desktop-render-check: FAILED – the menu in $lang (the program answered $status)"; tail -40 "$out/log-$lang.txt"; exit 1; }
  "${PYTHON:-python3}" "$here/check-shot.py" "$out/menu-$lang.png" --menu --differs "$out/shot.png" --json "$out/check-menu-$lang.json" || { echo "desktop-render-check: FAILED – the picture menu-$lang.png"; exit 1; }
done
echo "desktop-render-check: passed"
