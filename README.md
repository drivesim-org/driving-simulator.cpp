# DriveSim: Your Streets

[![Release](https://img.shields.io/github/v/release/drivesim-org/driving-simulator.cpp?style=flat-square)](https://github.com/drivesim-org/driving-simulator.cpp/releases)
[![Build](https://img.shields.io/github/actions/workflow/status/drivesim-org/driving-simulator.cpp/build.yml?branch=main&label=build&style=flat-square)](https://github.com/drivesim-org/driving-simulator.cpp/actions/workflows/build.yml)
[![Desktop](https://img.shields.io/github/actions/workflow/status/drivesim-org/driving-simulator.cpp/desktop.yml?branch=main&label=desktop&style=flat-square)](https://github.com/drivesim-org/driving-simulator.cpp/actions/workflows/desktop.yml)
[![Android](https://img.shields.io/github/actions/workflow/status/drivesim-org/driving-simulator.cpp/android.yml?branch=main&label=android&style=flat-square)](https://github.com/drivesim-org/driving-simulator.cpp/actions/workflows/android.yml)
[![License: AGPL-3.0](https://img.shields.io/badge/license-AGPL--3.0--only-blue?style=flat-square)](LICENSE)

**DriveSim: Your Streets** (<https://drivesim.org>; formerly *Fahrsim Baunatal* through 2.1.1) is a free, open-source 3D driving-school simulator, open-world real-road explorer, and real-world 2.5D GPS navigator built in **C++26** on top of [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

One native C++ codebase powers the **browser (WebAssembly / WebGL 2)**, **Desktop (Windows, Linux, macOS via SDL3 + OpenGL ES 3 / ANGLE)**, and **Android (native APK)** — with multi-threaded streaming, zero garbage-collection pauses, and full localization across **28 languages**.

- **Play online:** <https://drivesim.org>
- **Download Desktop & Android releases:** [GitHub Releases](https://github.com/drivesim-org/driving-simulator.cpp/releases)
- **Live test builds (`main`):** <https://drivesim-org.github.io/driving-simulator.cpp/>
- **Core 3D engine:** <https://github.com/progressiveengine-org/progressive-engine>
- **Legacy v1.7.7 TypeScript archive (unmaintained):** <https://github.com/drivesim-org/driving-simulator.ts>

---

## Screenshots

| | |
| --- | --- |
| ![Theodor-Heuss-Allee 7 dusk PBR lighting and Passat B5.5 taillights](docs/alpha-3.0.0/01_tha7_dusk_pbr_taillights.jpg)<br>*Baunatal dusk PBR lighting & multi-chamber Passat B5.5 taillights* | ![Kassel Rathaus from the tram stop](docs/alpha-3.0.0/02_kassel_rathaus_tram_stop.jpg)<br>*Kassel Rathaus, golden lions & tram junction* |
| ![Baunatal Stadtmitte ZOB KVG tram](docs/alpha-3.0.0/03_baunatal_zob_kvg_tram.jpg)<br>*Baunatal Stadtmitte ZOB — live KVG tram at platform* | ![Baunatal neighborhood wide aerial](docs/alpha-3.0.0/04_baunatal_neighborhood_wide.jpg)<br>*Baunatal expanded residential neighborhood* |
| ![Emergency police response corridor](docs/alpha-3.0.0/05_emergency_police_corridor.jpg)<br>*German emergency services & right-of-way corridor* | ![40% offset crash test deformation](docs/alpha-3.0.0/06_jbeam_offset_crash_40pct.jpg)<br>*Opt-in JBeam 40% offset barrier impact* |

![250 km/h concrete wall crash test](docs/alpha-3.0.0/07_jbeam_wall_crash_250kmh.jpg)

*Opt-in JBeam 250 km/h concrete wall impact test.*

---

## Key Features

### Real-World Maps, Scenery & Offline Packs
- **Real OpenStreetMap road networks & DEM/LiDAR terrain** across 376 on-demand regional map archives (`web/parts`), fetched incrementally via HTTP byte-range streaming.
- **Hand-crafted landmarks & procedural streetscapes** (Baunatal, Kassel, and beyond), PBR materials, dynamic day/night and weather cycles, Sierra Water rendering, and optional aerial orthophotos (German state DOP20 + Sentinel-2).
- **Offline region exporter (`.tar`)** to bundle any selected map area for offline play on Desktop and Android.

### Driving School, Traffic, Vehicles & Physics
- **Wide fleet:** passenger cars, vans, motorcycles, bicycles & e-bikes, buses, trams, aircraft, forklifts, and cranes — with vehicle tuning, off-road, racing, and opt-in **JBeam soft-body crash deformation**.
- **German driving school & rules:** traffic lights, right-of-way, road signs, speed limits, roundabouts, pedestrians, live emergency vehicles, autopilot demonstration drives, and interactive theory lessons.
- **Live public transit (NVV / GTFS):** real-time tram and bus positions synchronized with live timetables, stop departure boards, and ride-along / camera-watch modes.

### Real-World 2.5D Live GPS Navigator & Multi-Day Route Planner
- **Full-screen 2.5D live navigator:** tilted **2.5D heading-up**, 2D heading-up, and 2D north-up camera modes; smooth auto-follow with manual-pan pause & one-tap **Re-center**; floating controls for **Day/Night map theme**, **Satellite imagery**, **Voice guidance**, and zoom; live **speedometer + speed-limit sign** (highlights overspeed), current road pill, next-turn street name, secondary *"then"* turn preview, trip progress bar, arrival clock (`HH:MM`), and speed/turn-adaptive auto-zoom.
- **Adaptive terrain & pace monitor:** tracks real observed speeds across climbs, descents, and road surfaces (paved, residential, farm tracks); notifies ahead/behind/unreachable pace vs. your time budget (e.g. 56 km in 2.5 h on an e-bike) and smartly reshapes the remaining route around steep climbs while shifting skipped streets to future days.
- **Zone & multi-day unique-street explorer:** define zones by circle, box, freehand lasso, or real **OSM administrative city boundaries**; split coverage by days, km/day, hours/day, or total outing duration (including **Chill** farm-track & 2.5 h e-bike presets); inspect progress with a **Fog-of-War** coverage overlay.
- **Cyclist Safety Mode & specific road blacklist:** minimizes risky multi-lane arterial crossings, prefers cycleways and bridges, and lets you blacklist individual segments or entire named streets by tapping the map, searching street names, using class quick-filters, or blocking directly from the route's street list.
- **Pre-trip editor & mid-navigation replanning:** inspect the full route, elevation, and e-bike battery estimate before departing; add via points, reverse direction, or switch to more/fewer hills or calm roads on the go without stopping track recording.
- **Smart "Go Home", high-rate GPS + 50 Hz 3D IMU, GPX & Rain Lock:** return-home routing and outing time-budget alerts, sub-second GNSS + 3D smartphone orientation/accelerometer logging, GPX 1.1 import/export, "don't count further" pause & retroactive rollback, JSON backup/restore, and a rainproof hold-to-unlock touch shield.

### Online Multiplayer & In-Game Editors
- **Online sessions** with live player sync on the 3D streets and big map, plus photo spots and account progress sync.
- **In-game world, road, scenery, rail, and bus editors** built directly into the client.

---

## Platforms & Downloads

| Platform | Package / Access | Graphics / Runtime |
| --- | --- | --- |
| **Web (Browser)** | <https://drivesim.org> | Emscripten / WebAssembly + WebGL 2 |
| **Windows (`x86_64`)** | `drivesim-*-windows-x86_64.zip` ([Releases](https://github.com/drivesim-org/driving-simulator.cpp/releases)) | SDL3 + OpenGL ES 3 (ANGLE / Direct3D 11) |
| **Linux (`x86_64`)** | `drivesim-*-linux-x86_64.tar.gz` ([Releases](https://github.com/drivesim-org/driving-simulator.cpp/releases)) | SDL3 + Mesa EGL / OpenGL ES 3 |
| **macOS (`arm64`)** | `drivesim-*-macos-arm64.zip` ([Releases](https://github.com/drivesim-org/driving-simulator.cpp/releases)) | SDL3 + OpenGL ES 3 (ANGLE / Metal) |
| **Android** | `drivesim-*-android-{arm64-v8a,armeabi-v7a,x86_64}.apk` ([Releases](https://github.com/drivesim-org/driving-simulator.cpp/releases)) | SDL3 NativeActivity + OpenGL ES 3 |

---

## Architecture

DriveSim splits reusable engine foundations into the [`external/progressive-engine`](https://github.com/progressiveengine-org/progressive-engine) submodule and keeps game simulation, world generation, UI, and assets in this repository:

- `external/progressive-engine/` — standalone, host-neutral C++26 3D engine (Progressive Engine 0.4.0: renderer/GI, Sierra Water, JBeam/6-DOF/destructibles/articulated physics, geo/GPX, reality, spatial streaming, net/multiplayer/sync, SDL3/Android/Web platform hosts, input, audio, worldedit, i18n runtime).
- `src/world/` & `src/worldgen/` — OSM/DEM road graph, lane topology, regional tile streaming, procedural buildings, landmarks, and terrain.
- `src/sim/` — vehicle physics, JBeam deformation, traffic AI, traffic lights, pedestrians, transit timetables, and autopilot.
- `src/render/` — materials, lighting, shadows, Sierra Water, mirrors, cockpits, vehicles, and streetscape rendering.
- `src/ui/` — HTML/CSS UI driven from C++ via a thin DOM bridge, full-screen map, 2.5D live GPS navigator, planner, editors, and HUD.
- `src/game/` — game loop, modes, driving school, route planner, live GPS/IMU tracker, GPX, and release metadata.
- `src/net/` & `src/reality/` — online multiplayer/sync, live NVV transit feeds, and aerial orthophoto layers.
- `web/` — HTML entry point, stylesheets, icons, and 28 language dictionaries (`web/lang/*.json`, 3,963 keys each).
- `tests/` — native unit, UI, routing, GPS/GPX, i18n, physics, and headless real-map visual regression suites.

---

## Building from Source

### Prerequisites
- **C++26 compiler:** GCC ≥ 14, Clang ≥ 17, or Emscripten ≥ 3.1.74
- **Build tools:** CMake ≥ 3.25, Ninja, zlib, libpng, OpenGL ES 3 + EGL (for native desktop/headless builds)
- **Tools & checks:** Node.js ≥ 24

### Clone (including `progressive-engine` submodule)
```bash
git clone --recursive https://github.com/drivesim-org/driving-simulator.cpp.git
cd driving-simulator.cpp
```

### Native Build & Tests
```bash
# Build everything and run the full test suite
tools/check.sh

# Build and run a specific test target
tools/t.sh routeplanner_test
tools/t.sh gpx_tracker_test
tools/t.sh bigmap_test

# Verify repository language policy (English / German only)
node tools/check-lang.mjs
```

### WebAssembly (Browser) Build
```bash
source ~/emsdk/emsdk_env.sh
emcmake cmake -S . -B build-web -G Ninja
cmake --build build-web -j2                 # outputs build-web/site/
node tools/dev/serve.mjs                    # serves locally at http://127.0.0.1:5180/
node tools/dev/shot.mjs "" shot.png         # headless browser screenshot
```

---

## Documentation

- [docs/PORT.md](docs/PORT.md) — architecture overview, module conventions, and build/test workflows
- [docs/SDL.md](docs/SDL.md) — native Desktop (Linux/Windows/macOS) and Android APK builds
- [docs/WORLD-MAP.md](docs/WORLD-MAP.md) — multi-region world map and streaming index
- [docs/AERIAL.md](docs/AERIAL.md) — orthophoto & Sentinel-2 aerial imagery sources and credits
- [docs/CARS.md](docs/CARS.md) & [docs/VEHICLE-PARTS.md](docs/VEHICLE-PARTS.md) — vehicle definitions and modular parts
- [docs/EDITOR.md](docs/EDITOR.md) — in-game map and scenery editor guide
- [docs/NEW-MAPS.md](docs/NEW-MAPS.md) & [docs/MAPCUT.md](docs/MAPCUT.md) — adding and baking real-world maps
- [docs/REALMAP-CI.md](docs/REALMAP-CI.md) — headless real-map visual & simulation regression testing
- [docs/WIKI.md](docs/WIKI.md) — feature and gameplay reference

---

## Contributing & Licence

- **Repository language policy:** all source code, comments, documentation, and commit messages must be written in **English** (or **German** where domain-appropriate). Run `node tools/check-lang.mjs` before submitting changes.
- **Licence:** **AGPL-3.0-only** — see [LICENSE](LICENSE). Third-party map data, aerial imagery, and library attributions are listed in [NOTICE.md](NOTICE.md).
