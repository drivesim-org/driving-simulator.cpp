#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Does the APK draw its menus and the drive, and can they be used?  (CI: .github/workflows/android.yml, job
# "emulator" – docs/SDL.md.)  With an emulator (or a phone) on adb: install the APK, start it with a scripted run
# through the interface (the intent's extra "args": --script=…, fingers as SDL tells of them): the start menu, a
# tap on its start button, the drive, a tap on the street block (the pause menu), its settings, back, resume,
# the drive again, back to the menu.  At each stop the app says "script: shot NAME" in logcat and waits: the
# screen is taken then (screencap) and checked (tools/ci/check-shot.py: the drive's with the HUD over the 3D
# world, the menus' with the interface on them); and the log (no crash, still running).
#
#   tools/ci/android-render-check.sh drivesim-…-x86_64.apk OUT_DIR [minutes for each scripted run, 20]
#     (the first run draws the world for the first time on the runner's software renderer and takes far longer
#      than the ones after it, whose map and shaders are already there: CI gives it 75 – android.yml)
#
# OUT_DIR gets menu.png, screen.png (the drive), pause.png, settings.png, back.png, menu-again.png, menu-ar.png and
# menu-hi.png (2.5: the menu in Arabic and Hindi, the app started anew), (and screens taken while waiting), logcat.txt,
# check*.json.
# (2.4) NETCHECK=1: the app first checks the network (HTTPS and wss:// to drivesim.org – the property
# debug.drivesim.netcheck, main_sdl.cpp), and the check fails unless logcat says "net-check: passed".
# (2.5) ANDROID_CHECK_PROVOKE_ANR=1: before the start another app (Settings) is made to freeze on a key – an "ANR" of
# a foreign app since the boot, as the runner's key 82 can cause in the launcher – to show the check copes with it.
set -u
apk="$1" out="$2" minutes="${3:-20}"
here="$(cd "$(dirname "$0")" && pwd)"
app=org.drivesim.app
mkdir -p "$out"
adb wait-for-device
adb shell getprop ro.build.version.release
adb shell getprop ro.product.cpu.abi
adb shell dumpsys SurfaceFlinger 2>/dev/null | grep -iE "GLES|EGL" | head -5
# (the emulator's network comes up a while after it has booted: the map comes over it)
for i in $(seq 1 36); do
  # (Android's own check: a network that reached the internet is VALIDATED; the emulator does not answer pings)
  adb shell dumpsys connectivity 2>/dev/null | grep -q "VALIDATED" && { echo "android-render-check: the network is there"; break; }
  sleep 5
done
adb logcat -c
adb install -r -g "$apk" || { echo "android-render-check: the APK did not install"; exit 1; }
adb logcat -v threadtime > "$out/logcat.txt" 2>&1 &
logpid=$!
trap 'kill $logpid 2>/dev/null' EXIT
# (no "… isn't responding" dialogs of the emulator's own apps over the picture – the launcher is slow under
#  software rendering; an ANR of the game itself is still seen in logcat)
adb shell settings put global hide_error_dialogs 1
# (the screen stays on and unlocked while the game runs)
adb shell svc power stayon true
adb shell wm dismiss-keyguard 2>/dev/null || adb shell input keyevent 82
[ -n "${NETCHECK:-}" ] && adb shell setprop debug.drivesim.netcheck 1
# (2.4) The emulator's own apps' "… isn't responding" / "… keeps stopping" dialogs.  The emulator runner presses
# a key (82, the menu) the moment the emulator has booted; when the launcher has no focused window yet (a busy
# boot), Android waits for one and then raises an ANR of the launcher – up to 20 s later, after this script has
# begun, even after the game has started.  hide_error_dialogs (above) is read at the next configuration change
# only, so the dialog came anyway: it stayed over the game and held the input focus (dumpsys window: the
# launcher's), the game had lost the focus (paused at once) – run 48142587117, both attempts.  Such a dialog is
# not the game's: the app it belongs to is stopped (its dialogs go with its process).  An ANR of our own app is
# never touched – crashed() counts it.
foreign_dialogs() {   # the packages whose error dialogs are shown (not ours)
  adb shell dumpsys window windows 2>/dev/null |
    grep -oE "Window\{[0-9a-f]+ u[0-9]+ Application (Not Responding|Error): [A-Za-z0-9_.:]+\}" |
    sed -E 's/.*: ([^}]+)\}$/\1/; s/:.*//' | grep -vx "$app" | sort -u
}
clear_foreign_dialogs() {   # the answer 0 when there was none
  local pkgs p
  pkgs="$(foreign_dialogs)"
  [ -z "$pkgs" ] && return 0
  for p in $pkgs; do
    echo "android-render-check: \"$p isn't responding\" (or fell) – its dialog over the screen: $p stopped"
    adb shell am force-stop "$p" 2>/dev/null
  done
  sleep 2
  # (a process that cannot be stopped – a persistent one: its dialog's "Wait" tapped)
  if [ -n "$(foreign_dialogs)" ]; then
    local bounds
    bounds="$(timeout 30 adb shell 'uiautomator dump /sdcard/fs-ui.xml >/dev/null 2>&1; cat /sdcard/fs-ui.xml' 2>/dev/null |
      grep -oE 'resource-id="android:id/aerr_wait"[^>]*bounds="\[[0-9]+,[0-9]+\]\[[0-9]+,[0-9]+\]"' | grep -oE '[0-9]+' | tail -4 | tr '\n' ' ')"
    if [ -n "$bounds" ]; then
      set -- $bounds
      echo "android-render-check: … its \"Wait\" tapped"
      adb shell input tap $(((${1} + ${3}) / 2)) $(((${2} + ${4}) / 2))
      sleep 2
    fi
  fi
  return 1
}
# Another app that froze since the boot ("ANR in PKG" in the log) or holds the input focus while the game is in front:
# stopped. (An ANR'd launcher whose dialog stayed hidden – hide_error_dialogs – kept the focus while the game was
# drawn in front: run 48180979239.)
stop_foreign_focus() {   # $1: the focus line of dumpsys window
  local p
  p="$(printf '%s\n' "$1" | grep -oE 'u[0-9]+ [A-Za-z0-9_.]+/' | head -1 | sed -E 's/^u[0-9]+ //; s#/$##')"
  if [ -n "$p" ] && [ "$p" != "$app" ] && [ "$p" != "com.android.systemui" ]; then
    echo "android-render-check: $p holds the focus over the game – $p stopped, home pressed, the game brought back"
    adb shell am force-stop "$p" 2>/dev/null
    # (the focus can stay on the dead window: home makes a new one, the game's task is then brought to the front again)
    adb shell input keyevent KEYCODE_HOME
    sleep 3
    adb shell am start -n "$app/org.libsdl.nativeapp.NativeActivity" >/dev/null 2>&1
    sleep 3
    return 0
  fi
  return 1
}
stop_frozen_apps() {
  local p
  for p in $(adb logcat -d 2>/dev/null | grep -oE 'ANR in [A-Za-z0-9_.]+' | sed 's/ANR in //' | sort -u | grep -vx "$app"); do
    echo "android-render-check: $p did not respond after the boot – $p stopped, home pressed (a fresh launcher window)"
    adb shell am force-stop "$p" 2>/dev/null
    adb shell input keyevent KEYCODE_HOME
    sleep 5
  done
}
# Who has the focus – read from the live state only.  (2.5) `dumpsys window` begins, once any app had an ANR since
# the boot, with "WINDOW MANAGER LAST ANR": the whole window state saved at that ANR, its mCurrentFocus too, kept
# unchanged for two hours.  `dumpsys window | grep -m1 mCurrentFocus` read that snapshot – the launcher's window of
# the ANR after the runner's key 82 (runs 48180979239, 48199472923, 48220355435: the same window id throughout,
# though the launcher was stopped five times and the game held the focus).  Likewise `dumpsys input` ends with
# "Input Dispatcher State at time of last ANR".
wm_focus() {   # the window manager's focus: mCurrentFocus of the live windows (`dumpsys window windows` has no
  # LAST ANR part; the snapshot's own "WINDOW MANAGER …" headings fooled a skip of that part: run 48226296794)
  local f
  f="$(adb shell dumpsys window windows 2>/dev/null | tr -d '\r' | grep -m1 'mCurrentFocus=')"
  [ -n "$f" ] || f="$(adb shell dumpsys window displays 2>/dev/null | tr -d '\r' | grep -m1 'mCurrentFocus=')"
  printf '%s\n' "$f"
}
input_focus() {   # the input dispatcher's focused window on its focused display – where a key goes
  adb shell dumpsys input 2>/dev/null | tr -d '\r' | awk '
    /at time of last ANR/ { exit }
    /^ *FocusedDisplayId:/ && d == "" { d = $2 }
    /^ *FocusedWindows:/ { inw = 1; next }
    inw && /displayId=-?[0-9]+/ { match($0, /displayId=-?[0-9]+/); w[substr($0, RSTART + 10, RLENGTH - 10)] = $0; next }
    { inw = 0 }
    END { if (d != "" && (d in w)) print w[d]; else for (k in w) { print w[k]; break } }'
}
focus_dumps() {   # $1: a name – the whole state kept in OUT_DIR (window manager, input dispatcher, activities)
  adb shell dumpsys window > "$out/dumpsys-window-$1.txt" 2>&1
  adb shell dumpsys input > "$out/dumpsys-input-$1.txt" 2>&1
  adb shell dumpsys activity activities > "$out/dumpsys-activities-$1.txt" 2>&1
}
# (2.5) ANDROID_CHECK_PROVOKE_ANR=1: Settings opened and frozen (SIGSTOP, adb as root), a key sent to it: the input
# dispatcher reports it unresponsive after 5 s – an ANR of a foreign app, with its window state saved as the
# runner's key 82 can leave it.  Then thawed, stopped, home; the check must still find the game's focus.
provoke_anr() {
  local pid i
  echo "android-render-check: provoking an ANR of another app (Settings frozen on a key)"
  adb root > /dev/null 2>&1; sleep 3; adb wait-for-device
  adb shell am start -W -a android.settings.SETTINGS > /dev/null 2>&1
  sleep 5
  pid="$(adb shell pidof com.android.settings 2>/dev/null | tr -d '\r')"
  if [ -z "$pid" ] || ! adb shell kill -STOP "$pid"; then
    echo "android-render-check: could not freeze Settings (pid '$pid') – no ANR provoked"
  else
    local keys=""
    timeout 20 adb shell input keyevent 82 > /dev/null 2>&1 & keys="$!"
    sleep 1
    timeout 20 adb shell input keyevent 82 > /dev/null 2>&1 & keys="$keys $!"
    for i in $(seq 1 30); do
      adb shell dumpsys window lastanr 2>/dev/null | grep -q "com.android.settings" && break
      sleep 2
    done
    adb shell dumpsys window lastanr 2>/dev/null | grep -m3 -E "ANR time|Window \{|mCurrentFocus" || true
    adb shell kill -CONT "$pid"
    wait $keys 2>/dev/null
  fi
  adb shell am force-stop com.android.settings
  adb shell input keyevent KEYCODE_HOME
  adb unroot > /dev/null 2>&1; sleep 3; adb wait-for-device
  sleep 5
  # (adb root and unroot each began adbd anew: the logcat reader ended with it – read on, into the same file)
  adb logcat -v threadtime -T 1 >> "$out/logcat.txt" 2>&1 &
  echo "android-render-check: after it – the snapshot's focus: $(adb shell dumpsys window 2>/dev/null | grep -m1 mCurrentFocus | tr -d '\r')"
  echo "android-render-check: after it – the live focus: $(wm_focus)"
}
[ "${ANDROID_CHECK_PROVOKE_ANR:-}" = 1 ] && provoke_anr
stop_frozen_apps
# Before the game starts: the screen settled – a window has the focus (the launcher's, so the key it waited
# for is delivered) and no such dialog, twice in a row (at most 90 s).
calm=0
for i in $(seq 1 30); do
  focus="$(wm_focus)"
  if clear_foreign_dialogs && case "$focus" in *"mCurrentFocus=Window{"*) true ;; *) false ;; esac; then
    calm=$((calm + 1)); [ "$calm" -ge 2 ] && break
  else
    calm=0
  fi
  sleep 3
done
echo "android-render-check: before the start:$focus"
echo "android-render-check: before the start, input: $(input_focus)"
script="tapif:.news .x-close;until:.st-go;shot:menu;tap:.st-go;state:drive;wait:30000;shot:shot;tap:.hud .nav;state:pause;until:.pause-resume;shot:pause"
script="$script;tap:.pause-small|Settings;until:.settings-tabs;shot:settings;tap:.x-close;until:.pause-resume;tap:.pause-resume;state:drive;wait:4000;shot:back"
# (2.5, G5: the world editor – a finger on the road ahead offers "Edit"; the road's limit one step up; Done saves the
#  patch into the device's Downloads.  No picture of the offer: a shot's 6 s pause outlasts the offer)
script="$script;tapground:12;until:.world-tap button[data-key=editHere];tap:.world-tap button[data-key=editHere];state:edit"
script="$script;until:.ed-row[data-key=mf] .ed-step|+;shot:editor;tap:.ed-row[data-key=mf] .ed-step|+;until:.ed-count|Changes;wait:4000;shot:editor-changed"
script="$script;tap:.ed-bar .ed-done;until:.ed-dialog .ed-done;shot:editor-done;tap:.ed-dialog .ed-done;state:drive;wait:4000;shot:after-editor"
script="$script;tap:.hud .nav;state:pause;until:.pause-quit;tap:.pause-quit;state:menu;until:.st-go;shot:menu-again;tap:.st-go;state:drive"
# (the extra goes through the shell on the device: quoted for it)
# (The emulator renders 2400 x 1080 in software (SwiftShader): the default medium preset draws shadows,
#  facades, far view and props, which took minutes per frame there and let the world tap's short offer expire
#  before the "Edit" tap arrived.  The game's own very-low preset is meant for weak devices and keeps the
#  3D world and interface checks intact while letting each frame finish in time.)
adb shell "am start -W -n $app/org.libsdl.nativeapp.NativeActivity --es args '--lang=en --quality=verylow --editor-save=download --script=$script'"

# Only our app's crashes count – not those of the emulator's other processes (a search box that fell with SIGILL
# once failed a run): the lines our process wrote itself (its pid, the third column of `-v threadtime`) and the
# system's lines that name our package.
ourpids() {
  { grep -oE "Start proc [0-9]+:$app[/ ]" "$out/logcat.txt" | grep -oE "[0-9]+"
    awk '$6 ~ /^fahrsim/ || $6 ~ /^SDL/ {print $3}' "$out/logcat.txt"
    adb shell pidof "$app" 2>/dev/null | tr ' ' '\n'
  } | grep -E "^[0-9]+$" | sort -u | tr '\n' ' '
}
ourlog() {
  awk -v pids="$(ourpids)" 'BEGIN { n = split(pids, p, " "); for (i = 1; i <= n; i++) ours[p[i]] = 1 } ($3 in ours)' "$out/logcat.txt"
}
crashed() {
  ourlog | grep -qE "Fatal signal|FATAL EXCEPTION|fahrsim *: gone: signal" ||
    grep -qE "ANR in $app|Process $app .*has died|Process $app \(pid [0-9]+\) has died" "$out/logcat.txt"
}
start=$SECONDS shot=0 ready=""
while [ $((SECONDS - start)) -lt $((minutes * 60)) ]; do
  sleep 10
  if grep -q "fahrsim-sdl: ready after" "$out/logcat.txt"; then ready=yes; break; fi
  if crashed; then echo "android-render-check: it fell (logcat)"; break; fi
  # (the game could not start – the activity's process lives on.  Not "it answered 0": at the start, when
#  the screen is turned sideways, the activity is made again and the game begins anew)
  if grep -qE "fahrsim *: fahrsim-sdl: the game did not start" "$out/logcat.txt"; then echo "android-render-check: the game did not start"; break; fi
  if ! adb shell pidof "$app" > /dev/null; then echo "android-render-check: the app is not running"; break; fi
  # (a late dialog of the emulator's own apps – the launcher's ANR – taken away while it loads)
  clear_foreign_dialogs
  # (a picture a minute while it loads – what it showed, if it never gets ready)
  if [ $(((SECONDS - start) / 60)) -ge "$shot" ]; then
    adb exec-out screencap -p > "$out/waiting-$shot.png" 2>/dev/null
    shot=$((shot + 1))
  fi
done
echo "android-render-check: ready: ${ready:-no} after $((SECONDS - start)) s"
grep -E " fahrsim *:" "$out/logcat.txt" | head -40
status=0
# the scripted run's stops: each "script: shot NAME" in the log (after start number $1) is taken while the app waits
shots_taken=0
take_shots() {   # until "script: done" (or a failure) after start number $1; at most $2 s
  local since="$1" t=$SECONDS
  while [ $((SECONDS - t)) -lt "$2" ]; do
    local lines
    lines="$(awk -v since="$since" '/ fahrsim *: started \(the stack/ { n++ } n >= since && / fahrsim *: fahrsim-sdl: script: (shot |done|FAILED)/ { print }' "$out/logcat.txt")"
    local count
    count="$(printf '%s\n' "$lines" | grep -c "script: shot " || true)"
    while [ "$shots_taken" -lt "$count" ]; do
      shots_taken=$((shots_taken + 1))
      local name
      name="$(printf '%s\n' "$lines" | grep "script: shot " | sed -n "${shots_taken}p" | sed -E 's/.*script: shot ([^ ]+).*/\1/')"
      [ "$name" = shot ] && name=screen
      [ -n "${3:-}" ] && name="$name-$3"
      adb exec-out screencap -p > "$out/$name.png" 2>/dev/null
      echo "android-render-check: took $name.png"
    done
    if printf '%s\n' "$lines" | grep -q "script: FAILED"; then printf '%s\n' "$lines" | grep "script: FAILED"; return 1; fi
    if printf '%s\n' "$lines" | grep -q "script: done"; then return 0; fi
    if crashed || ! adb shell pidof "$app" > /dev/null; then return 1; fi
    sleep 1
  done
  return 1
}
if [ -n "$ready" ]; then
  # (the game's window must have the focus – nothing of the system's over it: the window manager's focus and the
  #  input dispatcher's, where a key or a finger's key-like input really goes, both the game's)
  focused=""
  for i in 1 2 3 4 5 6; do
    focus="$(wm_focus)" infocus="$(input_focus)"
    echo "android-render-check: focus: $focus"
    echo "android-render-check: input focus: $infocus"
    case "$focus|$infocus" in *"$app"*"|"*"$app"*) focused=yes; break ;; esac
    [ "$i" = 1 ] && focus_dumps not-focused
    # (a dialog of another app over the game: that app stopped; else – a panel of the system's – the back key.
    #  The game's own window focused by the window manager, not yet by the input dispatcher: only waited for)
    case "$focus" in
      *"$app"*) ;;
      *) if clear_foreign_dialogs && ! stop_foreign_focus "$focus"; then adb shell input keyevent KEYCODE_BACK; fi ;;
    esac
    sleep 10
  done
  focus_dumps focus-check
  [ -n "$focused" ] || { echo "android-render-check: FAILED – the game's window does not have the focus"; status=1; }
  if take_shots 1 $((minutes * 60)); then
    echo "android-render-check: the scripted run went through"
  else
    echo "android-render-check: FAILED – the scripted run did not go through"; status=1
  fi
  grep -E " fahrsim *: fahrsim-sdl: script" "$out/logcat.txt" | head -60
  for p in screen back after-editor; do
    [ -f "$out/$p.png" ] || { echo "android-render-check: FAILED – no picture $p.png"; status=1; continue; }
    python3 "$here/check-shot.py" "$out/$p.png" --json "$out/check-$p.json" || status=1
  done
  [ -f "$out/check-screen.json" ] && cp "$out/check-screen.json" "$out/check.json"
  for p in menu pause settings menu-again; do
    [ -f "$out/$p.png" ] || { echo "android-render-check: FAILED – no picture $p.png"; status=1; continue; }
    python3 "$here/check-shot.py" "$out/$p.png" --menu --differs "$out/screen.png" --json "$out/check-$p.json" || status=1
  done
  # (2.5, G5: the editor over the 3D world, Done's question, and the patch in the device's Downloads)
  for p in editor editor-changed editor-done; do
    [ -f "$out/$p.png" ] || { echo "android-render-check: FAILED – no picture $p.png"; status=1; continue; }
    python3 "$here/check-shot.py" "$out/$p.png" --editor --differs "$out/back.png" --json "$out/check-$p.json" || status=1
  done
  if grep -E " fahrsim *: fahrsim-sdl: saved .*\.fspatch" "$out/logcat.txt"; then
    adb shell "ls -l /sdcard/Download/DriveSim/" || true
  else
    echo "android-render-check: FAILED – Done saved no patch into Downloads"; status=1
  fi
else
  adb exec-out screencap -p > "$out/screen.png" 2>/dev/null
  status=1
fi
if [ -n "${NETCHECK:-}" ]; then
  adb shell setprop debug.drivesim.netcheck 0
  echo "android-render-check: the network check:"
  grep -E "net-check: |fahrsim-sdl: wss" "$out/logcat.txt" | head -20
  grep -q "net-check: passed" "$out/logcat.txt" || { echo "android-render-check: FAILED – the network check (HTTPS, wss://)"; status=1; }
fi
# The activity made anew – as Android does when the screen turns at the start, a theme or the language changes
# (2.2.3: the second start fell, signal 11, when the first game's leftovers ran into it).  The app's own language is
# set (a change the activity does not take itself: Android relaunches it), once while it drives and once more a few
# seconds into the new start (while it loads); then it must get ready again and draw, without a crash.
starts() { grep -cE " fahrsim *: started \(the stack" "$out/logcat.txt"; }
waitstarts() {   # until there are more than $1 starts (at most $2 s)
  local t=$SECONDS
  while [ "$(starts)" -le "$1" ] && [ $((SECONDS - t)) -lt "$2" ]; do sleep 2; done
  [ "$(starts)" -gt "$1" ]
}
if [ -n "$ready" ] && [ "${ANDROID_CHECK_RESTART:-1}" = 1 ] && ! crashed && [ "$status" = 0 ]; then
  echo "android-render-check: the activity made anew (the app's language set: Android relaunches it)"
  n0=$(starts)
  adb shell cmd locale set-app-locales "$app" --locales de-DE
  if ! waitstarts "$n0" 90; then
    echo "android-render-check: FAILED – the activity was not made anew after the language was set"; status=1
  else
    sleep 5
    echo "android-render-check: … and again while it loads"
    n1=$(starts)
    adb shell cmd locale set-app-locales "$app" --locales en-US
    if ! waitstarts "$n1" 90; then
      echo "android-render-check: FAILED – the activity was not made anew the second time"; status=1
    else
      t=$SECONDS again=""
      while [ $((SECONDS - t)) -lt $((minutes * 60)) ]; do
        sleep 10
        # (ready after the last start)
        if awk '/ fahrsim *: started \(the stack/ { r = 0 } / fahrsim *: fahrsim-sdl: ready after/ { r = 1 } END { exit !r }' "$out/logcat.txt"; then again=yes; break; fi
        if crashed; then break; fi
        if ! adb shell pidof "$app" > /dev/null; then break; fi
      done
      echo "android-render-check: ready again after the restarts: ${again:-no} after $((SECONDS - t)) s (starts: $(starts))"
      if [ -n "$again" ]; then
        # (the activity made anew keeps its intent: the scripted run goes through once more – its drive is checked)
        shots_taken=0
        if take_shots "$(starts)" $((minutes * 60)) restarted; then
          python3 "$here/check-shot.py" "$out/screen-restarted.png" --json "$out/check-restarted.json" || status=1
        else
          echo "android-render-check: FAILED – the scripted run after the restarts did not go through"; status=1
        fi
      else
        status=1
      fi
    fi
  fi
  adb shell cmd locale set-app-locales "$app" --locales "" 2>/dev/null || true
fi
# (2.5, lane y) The menu in Arabic (right to left, joined letters) and in Hindi (conjuncts, vowel signs): the app
# started anew with --lang, its menu taken (menu-ar.png, menu-hi.png) and checked as the menus are.
if [ -n "$ready" ] && ! crashed; then
  for lang in ar hi; do
    adb shell am force-stop "$app"
    sleep 2
    n0=$(starts)
    adb shell "am start -W -n $app/org.libsdl.nativeapp.NativeActivity --es args '--lang=$lang --quality=verylow --script=tapif:.news .x-close;until:.st-go;wait:3000;shot:menu'"
    if ! waitstarts "$n0" 90; then
      echo "android-render-check: FAILED – the app did not start in $lang"; status=1; continue
    fi
    shots_taken=0
    if take_shots "$(starts)" $((minutes * 60)) "$lang" && [ -f "$out/menu-$lang.png" ]; then
      python3 "$here/check-shot.py" "$out/menu-$lang.png" --menu --differs "$out/screen.png" --json "$out/check-menu-$lang.json" || status=1
    else
      echo "android-render-check: FAILED – the menu in $lang"; status=1
    fi
  done
fi
if crashed; then
  echo "android-render-check: FAILED – logcat says it crashed:"
  echo "android-render-check: our process(es): $(ourpids)"
  ourlog | grep -E -B2 -A40 "Fatal signal|FATAL EXCEPTION|gone: |DEBUG|backtrace" | head -120
  grep -E -A10 "ANR in $app|Process $app .*has died" "$out/logcat.txt" | head -40
  # (the tombstone – debuggerd's lines, tag DEBUG – of our process: the backtrace)
  grep -nE " (DEBUG|crash_dump64|tombstoned) *:" "$out/logcat.txt" | grep -A80 -m1 "$app" | head -100
  status=1
fi
if ! adb shell pidof "$app" > /dev/null; then
  echo "android-render-check: FAILED – the app is no longer running"
  status=1
fi
kill $logpid 2>/dev/null
echo "android-render-check: $([ $status = 0 ] && echo passed || echo FAILED)"
exit $status
