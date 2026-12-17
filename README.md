# DriveSim: Your Streets

**DriveSim: Your Streets** (<https://drivesim.org>; until 2.1.1 "Fahrsim Baunatal") is the free 3D driving-school
simulator on real road networks. This is the **main, authoritative C++ / WebAssembly repository** of the game,
targeting desktop (OpenGL ES / SDL), mobile (Android), and browsers (Emscripten / WebGL 2) with high performance on
weak devices and zero garbage-collection pauses.

**The game:** <https://drivesim.org> (the official site).
**Test builds:** <https://drivesim-org.github.io/driving-simulator.cpp/> (every push to `main`).
**Historical legacy prototype (v1.7.7, TypeScript — unmaintained):** <https://github.com/drivesim-org/driving-simulator.ts>.

## 3.0.0 Alpha Development Previews (Work in Progress)

> **Note:** 3.0.0 is currently in active alpha development — the captures below show work-in-progress rendering, landmarks, public transit, emergency services, and opt-in JBeam vehicle destruction.

| | |
| --- | --- |
| ![Theodor-Heuss-Allee 7 dusk PBR lighting and Passat B5.5 taillights](docs/alpha-3.0.0/01_tha7_dusk_pbr_taillights.jpg)<br>*Baunatal dusk PBR lighting & multi-chamber Passat B5.5 taillights* | ![Kassel Rathaus from the tram stop](docs/alpha-3.0.0/02_kassel_rathaus_tram_stop.jpg)<br>*Kassel Rathaus, golden lions & tram junction* |
| ![Baunatal Stadtmitte ZOB KVG tram](docs/alpha-3.0.0/03_baunatal_zob_kvg_tram.jpg)<br>*Baunatal Stadtmitte ZOB — live KVG tram at platform* | ![Baunatal neighborhood wide aerial](docs/alpha-3.0.0/04_baunatal_neighborhood_wide.jpg)<br>*Baunatal expanded residential neighborhood* |
| ![Emergency police response corridor](docs/alpha-3.0.0/05_emergency_police_corridor.jpg)<br>*German emergency services & right-of-way corridor* | ![40% offset crash test deformation](docs/alpha-3.0.0/06_jbeam_offset_crash_40pct.jpg)<br>*Opt-in JBeam 40% offset barrier impact* |

![250 km/h concrete wall crash test](docs/alpha-3.0.0/07_jbeam_wall_crash_250kmh.jpg)

*Opt-in JBeam 250 km/h concrete wall annihilation test.*

> **Status: being brought up.** The foundation is in place (see below); the game itself is being moved onto it.
> What works and what is still missing is listed under [Progress](#progress), updated as it changes.

## How it is built

- **C++20 flagship architecture.** Core simulation, procedural worldgen, PBR WebGL2/GLES renderer, transit timetable
  engine, JBeam/physics, and multi-platform hosts live natively in this repository (`src/world/`, `src/worldgen/`,
  `src/sim/`, `src/render/`, `src/ui/`, `src/game/`), validated directly against real-world OpenStreetMap, DEM/LiDAR
  `.fsb` terrain, GTFS transit schedules, and automated visual/physics regression suites (`tests/`).
- **A renderer of our own** (`src/engine`) draws with WebGL 2 / OpenGL ES – uploading buffer arrays once, culling what
  lies outside the frustum before it reaches the GPU, and sorting draws so shaders and materials change rarely.
- **The page is still the page.** Menus and the display are real HTML/CSS elements styled directly from C++ through a
  thin DOM bridge (`src/platform/dom.h`) across all 28 languages.
- **One program, native & web hosts:** the browser (Emscripten), native Linux/Windows/macOS desktop, Android, and
  headless QA/render tooling – without duplicating game logic across platforms.
- **On-demand regional map streaming:** tiles are fetched incrementally by byte-range request (`src/world/regiontiles`)
  instead of blocking on a monolithic archive download.

[docs/PORT.md](docs/PORT.md) contains build instructions, internal module conventions, and testing workflows
(together with historical migration notes from earlier versions).

## Building

```bash
# tests and tools on this machine
tools/check.sh                       # build everything, run every test
tools/t.sh lanes_test                # build and run one test or tool

# the browser build
source ~/emsdk/emsdk_env.sh
emcmake cmake -S . -B build-web -G Ninja && cmake --build build-web     # → build-web/site/
node tools/dev/serve.mjs             # serves it on http://127.0.0.1:5180/ with the map of the original's checkout
node tools/dev/shot.mjs "" shot.png  # a picture of it from a headless browser
```

Needs: a C++26 compiler (GCC ≥ 14, Clang ≥ 17, Emscripten ≥ 3.1.74), CMake ≥ 3.25, Ninja, zlib, libpng and OpenGL ES 3 with EGL for the native side;
Emscripten 3.1.74 for the browser build; Node ≥ 24 for the tools.

## Progress

| Part | State |
| --- | --- |
| Host layer: page, files, storage, clock, 2D canvas, graphics context – in the browser and natively | works, tested in a headless browser |
| Renderer with three.js's shaders, shadow map, culling | written; every material's program compiles on the test GPU |
| Deploy to GitHub Pages on every push | works |
| Regional maps: index of where each tile lies in the 376 archives | done (`web/parts`) |
| Map: road network in pieces, lanes, routes, tiles | active |
| Driving: vehicle dynamics, traffic, signals, rules, the autopilot's driver | active |
| Scene graph, geometries, maths (three.js r187) | maths done and checked against three.js; the rest in progress |
| The 28 languages as data | in progress |
| Sound | in progress |
| Settings, navigation, lessons, vehicle definitions | in progress |
| The picture: tiles, sky, vehicles, signs | tiles and sky translated; the rest to do |
| The game: menu, driving, cameras, display, big map with all regions, autopilot trips | to do |

## Licence

AGPL-3.0-only, as the original (see [LICENSE](LICENSE)). Notices for the map data, three.js and other material:
[NOTICE.md](NOTICE.md).
