#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# The real map (Nordhessen) for the real-map tests in CI (.github/workflows/realmap.yml, docs/REALMAP-CI.md).
#
#   tools/ci/fetch-map.sh key            prints the map's version, for a cache key: <release>-<generated>-<patched>
#   tools/ci/fetch-map.sh fetch DIR      fetches the map into DIR (DIR/map.json, DIR/tiles/…, …)
#
# The map is the one GitHub Pages serves beside the 1.7.7 game (https://drivesim-org.github.io/driving-simulator.ts/
# map/).  Pages has no listing of its ~30,000 files, so the map is taken from where that site's build takes it: the
# release of drivesim-org/driving-simulator.ts that its file map.release names – map.tar in parts (map.tar.00, …,
# ~0.9 GB), tiles-patch.tar unpacked over it (its time goes into map.json meta.patched), and the small files the
# release has beside them (as that repository's tools/fetch-map.ts does).  Afterwards map.json's meta is compared
# with the one Pages serves: a difference is reported (a release changed since Pages was built), not fatal.
# Needs curl, tar, python3.
set -euo pipefail
REPO="${FS_MAP_REPO:-drivesim-org/driving-simulator.ts}"
PAGES="${FS_MAP_PAGES:-https://drivesim-org.github.io/driving-simulator.ts/map/}"
CURL=(curl -fsSL --retry 5 --retry-all-errors --retry-delay 3 -A fahrsim-ci-map/1)

tag() { [ -n "${FS_MAP_RELEASE:-}" ] && echo "$FS_MAP_RELEASE" || "${CURL[@]}" "https://raw.githubusercontent.com/$REPO/main/map.release" | tr -d '[:space:]'; }

meta() {   # meta of a map.json on stdin → "<generated>-<patched>" (only what a file name may hold)
  python3 -I -c 'import json,sys,re; m=json.load(sys.stdin)["meta"]; print(re.sub(r"[^0-9A-Za-z]", "", m.get("generated","")) + "-" + re.sub(r"[^0-9A-Za-z]", "", m.get("patched","")))'
}

case "${1:-}" in
  key)
    t="$(tag)"
    echo "$t-$("${CURL[@]}" "${PAGES}map.json" | meta)"
    ;;
  fetch)
    dir="$2"
    t="$(tag)"
    base="https://github.com/$REPO/releases/download/$t"
    echo "fetch-map: release $t of $REPO"
    work="$(mktemp -d "${RUNNER_TEMP:-/tmp}/fsmap.XXXXXX")"
    # the parts, one after the other, into one tar (none on disk: tar reads them as they come)
    n=0
    {
      while :; do
        part="$(printf 'map.tar.%02d' "$n")"
        if ! "${CURL[@]}" -o "$work/part" "$base/$part" 2> "$work/err"; then
          [ "$n" -gt 0 ] && break
          # (a release with the map in one file)
          "${CURL[@]}" "$base/map.tar" || { echo "fetch-map: no map.tar(.00) in $t: $(cat "$work/err")" >&2; exit 1; }
          break
        fi
        echo "fetch-map: $part ($(stat -c %s "$work/part") bytes)" >&2
        cat "$work/part"
        rm -f "$work/part"
        n=$((n + 1))
      done
    } | tar -x -C "$work"
    [ -f "$work/map/map.json" ] || { echo "fetch-map: the release's tar has no map/map.json" >&2; exit 1; }
    # buildings built again (tiles-patch.tar: map/tiles/… and map/patch.json) – its time into map.json
    if "${CURL[@]}" -o "$work/patch.tar" "$base/tiles-patch.tar" 2> /dev/null; then
      tar -x -C "$work" -f "$work/patch.tar"
      rm -f "$work/patch.tar"
      python3 -I - "$work/map" << 'EOF'
import json, sys
d = sys.argv[1]
patched = json.load(open(d + "/patch.json")).get("patched", "")
m = json.load(open(d + "/map.json"))
m["meta"]["patched"] = str(patched)
json.dump(m, open(d + "/map.json", "w"), separators=(",", ":"), ensure_ascii=False)
print("fetch-map: tiles-patch.tar (" + str(patched) + ")")
EOF
    fi
    for f in timetable.json.gz buslines.json.gz signs.json.gz services.json.gz; do
      "${CURL[@]}" -o "$work/map/$f.new" "$base/$f" 2> /dev/null && mv "$work/map/$f.new" "$work/map/$f" || rm -f "$work/map/$f.new"
    done
    rm -rf "$dir"
    mkdir -p "$(dirname "$dir")"
    mv "$work/map" "$dir"
    rm -rf "$work"
    here="$(meta < "$dir/map.json")"
    pages="$("${CURL[@]}" "${PAGES}map.json" | meta || echo '?')"
    echo "fetch-map: $dir – $(du -sh "$dir" | cut -f1), $(find "$dir" -type f | wc -l) files, meta $here (Pages: $pages)"
    if [ "$here" != "$pages" ]; then
      echo "::warning::fetch-map: the map of release $t ($here) is not the one GitHub Pages serves ($pages)"
    fi
    ;;
  *)
    sed -n '3,6p' "$0"
    exit 2
    ;;
esac
