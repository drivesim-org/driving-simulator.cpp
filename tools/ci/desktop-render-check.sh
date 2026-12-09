#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Does the packaged desktop app draw its menus and the drive, and can they be used?  (CI:
# .github/workflows/desktop.yml – docs/SDL.md.)  Runs the program as a player would get it (from the
# unpacked package: web/ and fonts/ beside it, the map over the network) through a scripted run
# (--script, fingers as SDL tells of them): the start menu, a tap on its start button, the drive, a tap on
# the street block (the pause menu), its settings, back, resume, the drive again, then back to the menu –
# a picture at each stop, each checked (check-shot.py: the drive's with the HUD over the 3D world, the
# menus' with the interface on them).  2.5 (G5): between, the world editor – a finger on the road ahead, "Edit",
# the road's speed limit a step up in the inspector, Done (the patch saved into OUT_DIR/saved, checked for it).
#
#   tools/ci/desktop-render-check.sh PROGRAM OUT_DIR [FRAMES, ignored] [-- more options for the program]
#
# OUT_DIR gets news.png ("What's new", shown at the first start), menu.png, shot.png (the drive), pause.png, settings.png, back.png,
# offer.png, editor.png, editor-changed.png, editor-done.png, after-editor.png, menu-again.png, saved/ (the patch),
# menu-ar.png and menu-hi.png (2.5: the menu in Arabic and Hindi, the program started again), scene-first.png and
# scene-last.png (2.6: a scene rendered as pictures, --scene=demo), log*.txt,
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
# (2.5, G5: the world editor – a finger on the road ahead offers "Edit"; the road's limit one step up; Done saves the
#  patch – into $out/saved, FS_SAVE_DIR: no dialog on the runner)
script="$script;tapground:12;until:.world-tap button[data-key=editHere];shot:offer;tap:.world-tap button[data-key=editHere];state:edit"
script="$script;until:.ed-row[data-key=mf] .ed-step|+;shot:editor;tap:.ed-row[data-key=mf] .ed-step|+;until:.ed-count|Changes;wait:4000;shot:editor-changed"
script="$script;tap:.ed-bar .ed-done;until:.ed-dialog .ed-done;shot:editor-done;tap:.ed-dialog .ed-done;state:drive;wait:4000;shot:after-editor"
script="$script;tap:.hud .nav;state:pause;until:.pause-quit;tap:.pause-quit;state:menu;until:.st-go;shot:menu-again"
# (twenty minutes at most: software rendering is slow, the map comes over the network)
rm -rf "$out/saved"
mkdir -p "$out/saved"
FS_SAVE_DIR="$out/saved" timeout 1200 "$program" --lang=en --editor-save=download --script="$script" --shot="$out/shot.png" --mute --novsync --size=1280x720 "$@" > "$out/log.txt" 2>&1
status=$?
echo "desktop-render-check: the program answered $status after $((SECONDS - start)) s"
cat "$out/log.txt" | head -300
[ $status = 0 ] || { echo "desktop-render-check: FAILED – the program did not end well"; exit 1; }
grep -q "fahrsim-sdl: ready after" "$out/log.txt" || { echo "desktop-render-check: FAILED – the game never said it was ready"; exit 1; }
grep -q "fahrsim-sdl: script: done" "$out/log.txt" || { echo "desktop-render-check: FAILED – the scripted run did not end"; exit 1; }
for p in news menu shot pause settings back offer editor editor-changed editor-done after-editor menu-again; do
  [ -f "$out/$p.png" ] || { echo "desktop-render-check: FAILED – no picture $p.png"; exit 1; }
done
"${PYTHON:-python3}" "$here/check-shot.py" "$out/shot.png" --json "$out/check.json" || { echo "desktop-render-check: FAILED – the drive's picture"; exit 1; }
"${PYTHON:-python3}" "$here/check-shot.py" "$out/back.png" --json "$out/check-back.json" || { echo "desktop-render-check: FAILED – the drive after the pause"; exit 1; }
for p in news menu pause settings menu-again; do
  "${PYTHON:-python3}" "$here/check-shot.py" "$out/$p.png" --menu --differs "$out/shot.png" --json "$out/check-$p.json" || { echo "desktop-render-check: FAILED – the picture $p.png"; exit 1; }
done
# (2.5, G5: the editor – its panels over the 3D world; Done asks; the drive afterwards; the patch saved, with the limit)
"${PYTHON:-python3}" "$here/check-shot.py" "$out/after-editor.png" --json "$out/check-after-editor.json" || { echo "desktop-render-check: FAILED – the drive after the editor"; exit 1; }
for p in editor editor-changed editor-done; do
  "${PYTHON:-python3}" "$here/check-shot.py" "$out/$p.png" --editor --differs "$out/back.png" --json "$out/check-$p.json" || { echo "desktop-render-check: FAILED – the picture $p.png"; exit 1; }
done
patch="$(ls "$out"/saved/*.fspatch* 2>/dev/null | head -1)"
[ -n "$patch" ] || { echo "desktop-render-check: FAILED – Done saved no patch"; exit 1; }
grep -q '"mf"' "$patch" || { echo "desktop-render-check: FAILED – the patch $patch does not hold the limit (mf)"; head -c 2000 "$patch"; exit 1; }
echo "desktop-render-check: the patch $(basename "$patch") ($(wc -c < "$patch") bytes) holds the limit"
# (2.5, lane y) the menu in Arabic (right to left, joined letters) and in Hindi (conjuncts, vowel signs): the program
# started again with --lang, its menu taken (menu-ar.png, menu-hi.png) and checked as the menus are
for lang in ar hi; do
  timeout 600 "$program" --lang=$lang --script="tapif:.news .x-close;until:.st-go;wait:3000;shot:menu-$lang" --shot="$out/shot-$lang.png" --mute --novsync --size=1280x720 "$@" > "$out/log-$lang.txt" 2>&1
  status=$?
  grep -E "script|ready" "$out/log-$lang.txt" | head -20
  [ $status = 0 ] && [ -f "$out/menu-$lang.png" ] || { echo "desktop-render-check: FAILED – the menu in $lang (the program answered $status)"; tail -40 "$out/log-$lang.txt"; exit 1; }
  "${PYTHON:-python3}" "$here/check-shot.py" "$out/menu-$lang.png" --menu --differs "$out/shot.png" --json "$out/check-menu-$lang.json" || { echo "desktop-render-check: FAILED – the picture menu-$lang.png"; exit 1; }
done
# (2.6, lane c) a scene rendered as pictures with a fixed step: the demo scene – a flight round the vehicle – begun in a
# free drive, 20 pictures of 640 × 360 into $out/scene (the first and the last are kept), the ffmpeg line said
rm -rf "$out/scene"
timeout 900 "$program" --lang=en --start=free --scene=demo --out="$out/scene" --scene-frames=20 --mute --novsync --size=640x360 "$@" > "$out/log-scene.txt" 2>&1
status=$?
grep -E "scene|ready|ffmpeg" "$out/log-scene.txt" | head -20
frames_written="$(ls "$out"/scene/frame-*.png 2>/dev/null | wc -l | tr -d ' ')"
[ $status = 0 ] && [ "$frames_written" = 20 ] || { echo "desktop-render-check: FAILED – the scene (the program answered $status, $frames_written pictures of 20)"; tail -40 "$out/log-scene.txt"; exit 1; }
grep -q "ffmpeg -framerate" "$out/log-scene.txt" || { echo "desktop-render-check: FAILED – the scene's ffmpeg line was not said"; exit 1; }
[ "$(wc -c < "$out/scene/frame-000020.png")" -gt 5000 ] || { echo "desktop-render-check: FAILED – the scene's last picture is empty"; exit 1; }
cp "$out/scene/frame-000001.png" "$out/scene-first.png" && cp "$out/scene/frame-000020.png" "$out/scene-last.png" && rm -rf "$out/scene"
echo "desktop-render-check: the scene rendered 20 pictures"
echo "desktop-render-check: passed"
