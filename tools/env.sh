# SPDX-License-Identifier: AGPL-3.0-only
# Sourced by the tools: where the repository is, and how the compiler cache treats precompiled headers.
FS_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime
FS_BUILD="${FS_BUILD:-$FS_ROOT/build}"
# One build at a time on this machine, whoever starts it and in whichever copy of the repository:
# several agents compile here, and four small cores serve one build well and five builds not at all.
# (fs_locked <command …> waits its turn; FS_NOLOCK=1 runs at once.)
FS_LOCK="${FS_LOCK:-/tmp/fahrsim-build.lock}"
_fs_mem_avail_mb() {
  [ -r /proc/meminfo ] && awk '/^MemAvailable:/ { printf "%d", $2 / 1024 }' /proc/meminfo || echo 999999
}
_fs_swap_free_mb() {
  [ -r /proc/meminfo ] && awk '/^SwapFree:/ { printf "%d", $2 / 1024 }' /proc/meminfo || echo 999999
}
_fs_wait_ram() {
  local min_avail="${1:-1500}" min_swap="${2:-192}" waited=0 avail sfree
  while [ "$waited" -lt 180 ]; do
    avail="$(_fs_mem_avail_mb)"
    sfree="$(_fs_swap_free_mb)"
    if [ "$avail" -ge "$min_avail" ] && { [ "$avail" -ge 2400 ] || [ "$sfree" -ge "$min_swap" ]; }; then
      break
    fi
    sleep 3
    waited=$((waited + 3))
  done
}
_fs_exec_bounded() {
  export MALLOC_ARENA_MAX="${MALLOC_ARENA_MAX:-2}"
  if [ -d /var/tmp ] && [ -w /var/tmp ]; then
    mkdir -p /var/tmp/drivesim_tmp 2>/dev/null || true
    export TMPDIR="/var/tmp/drivesim_tmp"
  fi
  if command -v choom > /dev/null 2>&1; then
    choom -n +900 -- "$@"
  else
    "$@"
  fi
}
fs_jobs() {
  local req="${FS_JOBS:-}"
  local avail
  avail="$(_fs_mem_avail_mb)"
  if [ "$avail" -lt 5500 ]; then
    echo 1
  elif [ -n "$req" ]; then
    echo "$req"
  else
    echo 2
  fi
}
fs_locked() {
  if [ -n "$FS_NOLOCK" ] || ! command -v flock > /dev/null; then
    _fs_wait_ram 1500 384
    _fs_exec_bounded "$@"
  else
    flock "$FS_LOCK" bash -c '
      . "'"$FS_ROOT/tools/env.sh"'"
      _fs_wait_ram 1500 384
      _fs_exec_bounded "$@"
    ' _ "$@"
  fi
}
# a program run (a test, a tool) takes one of two run slots machine-wide (or 1 serialized slot when RAM is tight):
# several helpers each loading the map at once, beside the builds, ran the machine out of memory (8 GB – it rebooted twice)
fs_run() {
  if [ -n "$FS_NOLOCK" ] || ! command -v flock > /dev/null; then
    _fs_wait_ram 1400 384
    _fs_exec_bounded "$@"
    return
  fi
  if [ "$(_fs_mem_avail_mb)" -lt 5500 ]; then
    fs_locked "$@"
    return
  fi
  while true; do
    for slot in 1 2; do
      exec {fd}> "/tmp/fahrsim-run-$slot.lock"
      if flock -n "$fd"; then
        _fs_wait_ram 1400 384
        _fs_exec_bounded "$@"
        local st=$?; exec {fd}>&-; return $st
      fi
      exec {fd}>&-
    done
    sleep 3
  done
}
fs_configure() {
  # (again when a test or a tool is newer than the build's plan: its "// LINK:" line is read when the plan is made;
  #  and when FS_CMAKE_ARGS asks for something the plan was not made with – e.g. FS_CMAKE_ARGS=-DFS_SDL3=ON, docs/SDL.md)
  if [ ! -f "$FS_BUILD/build.ninja" ] || [ -n "$(find "$FS_ROOT/tests" "$FS_ROOT/tools/dev" -maxdepth 1 -name '*.cpp' -newer "$FS_BUILD/build.ninja" 2>/dev/null | head -1)" ] ||
     { [ -n "$FS_CMAKE_ARGS" ] && [ "$(cat "$FS_BUILD/.cmake-args" 2>/dev/null)" != "$FS_CMAKE_ARGS" ]; }; then
    # shellcheck disable=SC2086
    fs_locked cmake -S "$FS_ROOT" -B "$FS_BUILD" -G Ninja $FS_CMAKE_ARGS > "$FS_BUILD.configure.log" 2>&1 || { cat "$FS_BUILD.configure.log"; return 1; }
    [ -z "$FS_CMAKE_ARGS" ] || echo "$FS_CMAKE_ARGS" > "$FS_BUILD/.cmake-args"
  fi
}
