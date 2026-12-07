# The real-map tests in CI

The tests that read the real map – most `game_*`, `worldgen_road_test`, `*_realmap_test`, `groundlookup_test`,
`mapview_test`, the `*_play_test`s … (41 at 2.2.3) – skip in build.yml's native job: there is no map there. They
run in CI with the map in the job **Real map** of build.yml (the workflow `.github/workflows/realmap.yml`), so a
helper does not have to run them for 30–60 minutes each on the build machine.

## Use

```bash
# everything: build.yml's jobs and the real-map tests of the branch
gh workflow run build.yml -R drivesim-org/driving-simulator.cpp --ref <branch>
# only some real-map tests (grep -E on the test names) – or none of them: -f realmap=none
gh workflow run build.yml -R drivesim-org/driving-simulator.cpp --ref <branch> -f realmap='game_bike|railcross'
gh run list -R drivesim-org/driving-simulator.cpp -b <branch> -L 1        # the run's id
gh run watch <id> -R drivesim-org/driving-simulator.cpp
gh run view <id> -R drivesim-org/driving-simulator.cpp                    # a failed test: "X Real map / Real-map tests 3"
gh run view <id> -R drivesim-org/driving-simulator.cpp --log-failed | grep -E "::error|FAIL"
gh run download <id> -R drivesim-org/driving-simulator.cpp -n realmap-logs-3   # <test>.log of each test of shard 3
```

The run's page (summary) has one table of all real-map tests: result, time, note. Each failure is also an
annotation (`<test>: failed after 312s (exit 1)`), and the job's log has the last 400 lines of each test in a
group of its own; the artifacts `realmap-logs-0` … `realmap-logs-5` hold the whole logs.

- It runs on pushes to main and on every `gh workflow run build.yml` (not on pull requests). It is part of
  build.yml's result: a real-map test that fails makes the run red.
- A test counts as failed when it exits with an error, takes longer than 50 minutes (`FS_REALMAP_TIMEOUT`), or
  **skips** for want of the map or of OpenGL ES (any `SKIP…`/`no map` line in its output): in this job both are
  there, a skip means a path or a set-up went wrong.
- Known failures: `tests/known-failing-realmap.txt` (`<test>  # what fails, since when`). Such a test still runs,
  its failure is shown as a warning (⚠ known-failing in the table) and does not make the run red; when it passes,
  the run says so – take it off the list then. (`tests/known-failing.txt` is CMake's list for the native job: it
  disables a test outright, so the real-map ones are not there.)
- A new real-map test needs nothing: every `tests/*_test.cpp` that names `realMapDir`/`openRealMap`
  (`tests/game_realmap.h`), `MAP_DIR` or `public/map` is one (`tools/ci/realmap-tests.sh list`).

Locally the real-map tests stay as they were (`tools/t.sh game_bike_test` with the original's
`/home/user/driving-simulator/public/map`); a local run is now only needed to look at something closely.

## How it works

- **build** (one job): builds only the real-map tests (`cmake --build -t <tests>`), strips them and passes them on
  as the artifact `realmap-bin` (3 days).
- **test** (6 shards side by side): each takes the binaries and the map, and runs its share of the tests one
  after the other from the repository's top (`tools/ci/realmap-tests.sh run`). OpenGL ES off screen is Mesa's
  llvmpipe (EGL surfaceless). The shares are made by `tools/ci/realmap-tests.sh shard I 6`: longest first, each to
  the shard with the least so far, by the minutes in `tests/realmap-minutes.txt` (5 for a test not listed) – update
  that file from a run's table when the shards get uneven.
- **report**: all shards' results in one table (the run's summary).
- **The map.** Nordhessen, the map GitHub Pages serves beside the 1.7.7 game
  (<https://drivesim-org.github.io/driving-simulator.ts/map/>; ~0.9 GB, ~30,000 files). Pages has no listing,
  so `tools/ci/fetch-map.sh fetch DIR` takes it from where that site's build takes it: the release of
  drivesim-org/driving-simulator.ts named by its `map.release` (map.tar.00 … in parts, tiles-patch.tar over it,
  the small timetable/bus-line/sign/service files). It then compares map.json's meta with the one Pages serves
  and warns when they differ. Most `game_*` tests name `/home/user/driving-simulator/public/map/` outright: the
  job links that folder to the map (and sets `MAP_DIR` for the others).
- **Which map.** CI's map is Pages' current one (release karte-2026-11-16c with its tiles-patch of 2026-11-20).
  The original's folder on the build machine (`/home/user/driving-simulator/public/map`) is older: patch of
  2026-11-19 – `w/50_49.json.gz` (the chunk round the first start place), `net.bin.gz` and some tiles differ.
  `tests/fixtures/worldgen-road.txt` is made from Pages' map (2026-12-07: `node tools/diff/worldgen_road.ts --root
  /home/user/driving-simulator --map <dir with Pages' map.json and w/50_49.json.gz>`), so `worldgen_road_test`
  passes in CI and fails on the machine's older map (138 lines differ, in the area of road surfaces only) until
  that map is brought up to date: `cd /home/user/driving-simulator && npm run map:fetch` (tools/fetch-map.ts, the
  same release and patch – 0.9 GB, mind the free disk; it replaces public/map, which every helper reads). All other
  real-map tests pass on both.
- **The cache.** The map is kept in the Actions cache under its version (`realmap-<release>-<generated>-
  <patched>`, `tools/ci/fetch-map.sh key`, from Pages' map.json) – a new map or a new patch is a new key. Only runs
  on main write it (one copy of ~0.9 GB, not one per branch: a repository's cache holds 10 GB, and the Windows
  build's MSYS2 packages live there too); every branch's run reads main's. A branch run before main has the
  map's current version fetches it in each shard (about a minute from GitHub's releases).

## Timings

First run: <https://github.com/drivesim-org/driving-simulator.cpp/actions/runs/47795170929> (branch v23-ci,
2026-12-07, the map fetched in each shard – no cache yet on a branch):

- build of the 41 tests: 8 min (beside build.yml's other jobs, which take as long);
- each shard: ~1.5 min to set up (packages, binaries, the map from the release: 0.9 GB in ~40 s), then its tests;
- the tests: 75 min in all on the x86-64 runners (llvmpipe) – what takes 30–60 min each on the PineTab takes
  seconds to a few minutes here. The longest: game_watchtram_test 18.6 min (known-failing: it runs to its end),
  game_stops_test 8.8, game_planefly_test 7.5, game_watchcar_test 6.4, game_teleportwheels_test 5.1; most take
  under a minute (`tests/realmap-minutes.txt` has all of them);
- with the shards spread by those minutes: run <https://github.com/drivesim-org/driving-simulator.cpp/actions/runs/47803496821>
  took **22 minutes** from start to the table (build 6.5, shards 7–15, game_watchtram_test alone 14), the same
  as build.yml's other jobs plus ~10 min; the first run, spread by name only, took 41 (one shard had both
  game_watchtram_test and game_stops_test). Times vary by ±30 % between runs (game_watchcar_test 6.4 → 8.5 min).
