#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Does the APK draw the drive?  (CI: .github/workflows/android.yml, job "emulator" – docs/SDL.md.)
# With an emulator (or a phone) on adb: install the APK, start it, wait until the game says it is
# ready (logcat, tag fahrsim), let it draw a while, take the screen (screencap) and check the picture
# (tools/ci/check-shot.py: the 3D world with the HUD over it) and the log (no crash, still running).
#
#   tools/ci/android-render-check.sh drivesim-…-x86_64.apk OUT_DIR [minutes to wait for ready, 20]
#
# OUT_DIR gets screen.png (and screens taken while waiting), logcat.txt, check.json.
# (2.4) NETCHECK=1: the app first checks the network (HTTPS and wss:// to drivesim.org – the property
# debug.drivesim.netcheck, main_sdl.cpp), and the check fails unless logcat says "net-check: passed".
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
adb shell am start -W -n "$app/org.libsdl.nativeapp.NativeActivity"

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
  # (a picture a minute while it loads – what it showed, if it never gets ready)
  if [ $(((SECONDS - start) / 60)) -ge "$shot" ]; then
    adb exec-out screencap -p > "$out/waiting-$shot.png" 2>/dev/null
    shot=$((shot + 1))
  fi
done
echo "android-render-check: ready: ${ready:-no} after $((SECONDS - start)) s"
grep -E " fahrsim *:" "$out/logcat.txt" | head -40
status=0
if [ -n "$ready" ]; then
  # (the tiles around the start place come in, the HUD is painted: give it a while)
  sleep 45
  # (the game's window must have the focus – nothing of the system's over it)
  for i in 1 2 3 4 5 6; do
    focus="$(adb shell dumpsys window 2>/dev/null | grep -m1 -E 'mCurrentFocus' || true)"
    echo "android-render-check: focus: $focus"
    case "$focus" in *"$app"*) break ;; esac
    adb shell input keyevent KEYCODE_BACK; sleep 10
  done
  case "$focus" in *"$app"*) ;; *) echo "android-render-check: FAILED – the game's window does not have the focus"; status=1 ;; esac
  adb exec-out screencap -p > "$out/screen.png"
  python3 "$here/check-shot.py" "$out/screen.png" --json "$out/check.json" || status=1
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
if [ -n "$ready" ] && [ "${ANDROID_CHECK_RESTART:-1}" = 1 ] && ! crashed; then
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
        sleep 30
        adb exec-out screencap -p > "$out/screen-restarted.png"
        python3 "$here/check-shot.py" "$out/screen-restarted.png" --json "$out/check-restarted.json" || status=1
      else
        status=1
      fi
    fi
  fi
  adb shell cmd locale set-app-locales "$app" --locales "" 2>/dev/null || true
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
