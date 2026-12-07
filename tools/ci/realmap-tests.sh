#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# The real-map tests in CI (.github/workflows/realmap.yml, docs/REALMAP-CI.md).
#
#   tools/ci/realmap-tests.sh list [REGEX]                  the tests that read the real map (one name a line)
#   tools/ci/realmap-tests.sh shard I N [REGEX]             those of shard I of N (0-based; the slow ones spread)
#   tools/ci/realmap-tests.sh run BINDIR OUTDIR NAME …      runs them one after the other, from the repository's top;
#                                                           OUTDIR gets <name>.log, results.tsv and summary.md
#
# A real-map test is a tests/*_test.cpp that names the map: realMapDir()/openRealMap() (tests/game_realmap.h),
# MAP_DIR, or the original's public/map.  Without the map they skip ("SKIP: no map", "the cases on the real map
# are left out") – here a skip of that kind (or for want of OpenGL ES) counts as a failure: the map and the
# context are meant to be there.
# tests/known-failing-realmap.txt: "<name>  # why" – such a test is still run and its result shown, but a failure
# of it does not fail the job (and a pass is pointed out: it may come off the list).
# FS_REALMAP_TIMEOUT: minutes one test may take (default 50).
set -uo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"
PATTERN='realMapDir|openRealMap|game_realmap\.h|MAP_DIR|public/map'

list() {
  grep -lE "$PATTERN" tests/*_test.cpp | xargs -n1 basename | sed 's/\.cpp$//' | grep -E "${1:-.}" | sort
}

# how long each one took in CI (minutes, tests/realmap-minutes.txt: "<name> <minutes>"; unknown: 5) – the shards
# get them longest first, each to the shard with the least so far
shard() {
  local i="$1" n="$2"
  list "${3:-.}" | while read -r t; do
    m="$(awk -v t="$t" '$1 == t { print $2 }' tests/realmap-minutes.txt 2> /dev/null)"
    echo "${m:-5} $t"
  done | sort -k1,1gr -k2 | awk -v i="$i" -v n="$n" '
    { best = 0; for (s = 1; s < n; s++) if (load[s] < load[best]) best = s; load[best] += $1; if (best == i) print $2 }'
}

known() {   # the note of a known-failing test ('' if it is not one)
  awk -v t="$1" '$1 == t { sub(/^[^#]*#[ ]*/, ""); print; found = 1 } END { exit !found }' tests/known-failing-realmap.txt 2> /dev/null
}

run() {
  local bin="$1" out="$2"
  shift 2
  mkdir -p "$out"
  : > "$out/results.tsv"
  local fails=0 limit="${FS_REALMAP_TIMEOUT:-50}"
  for t in "$@"; do
    local note status t0 t1 secs code
    note="$(known "$t")"
    echo "::group::$t"
    t0=$(date +%s)
    timeout --kill-after=30 "$((limit * 60))" "$bin/$t" > "$out/$t.log" 2>&1
    code=$?
    t1=$(date +%s)
    secs=$((t1 - t0))
    # the last 400 lines into the job's log (all of it: the artifact)
    tail -n 400 "$out/$t.log"
    echo "::endgroup::"
    if [ $code = 124 ] || [ $code = 137 ]; then status="timeout"
    elif [ $code != 0 ]; then status="failed"
    elif grep -qE "SKIP|no (real )?map|no OpenGL ES|no EGL display|map without tracks" "$out/$t.log"; then status="skipped"
    else status="passed"; fi
    local shown="$status"
    if [ "$status" != passed ] && [ -n "$note" ]; then
      shown="known-failing"
      echo "::warning title=$t (known-failing)::$status after ${secs}s – $note"
    elif [ "$status" != passed ]; then
      fails=$((fails + 1))
      echo "::error title=$t::$status after ${secs}s (exit $code) – see the log above or the artifact realmap-logs-*"
    elif [ -n "$note" ]; then
      shown="passed (known-failing)"
      echo "::notice title=$t::passed, though tests/known-failing-realmap.txt lists it ($note)"
    fi
    printf '%s\t%s\t%s\t%s\t%s\n' "$t" "$shown" "$secs" "$code" "$note" >> "$out/results.tsv"
    printf '%-34s %-22s %5ss\n' "$t" "$shown" "$secs"
  done
  {
    echo "| test | result | time | note |"
    echo "|---|---|---:|---|"
    while IFS=$'\t' read -r t shown secs code note; do
      local mark=":white_check_mark:"
      case "$shown" in known-failing) mark=":warning:" ;; passed*) ;; *) mark=":x:" ;; esac
      printf '| %s | %s %s | %dm%02ds | %s |\n' "$t" "$mark" "$shown" $((secs / 60)) $((secs % 60)) "$note"
    done < "$out/results.tsv"
  } > "$out/summary.md"
  return $((fails > 0))
}

case "${1:-}" in
  list) list "${2:-.}" ;;
  shard) shard "$2" "$3" "${4:-.}" ;;
  run) shift; run "$@" ;;
  *) sed -n '3,8p' "$0"; exit 2 ;;
esac
