# Engine performance research for 2.7.0

What the renderer does today, what it costs, and what can be changed to draw faster —
without changing how the picture looks. Written from the code as it stands at `v2.3.0`
(`10d4827`); every claim names the file and line it comes from.

Nothing here is implemented. It is a menu to pick from, in the order I would pick it.

---

## 1. What a frame costs today

### 1.1 The frame, in order

| Step | Where | Cost |
| --- | --- | --- |
| Scene graph matrices | `renderer.cpp:1532` `scene.updateMatrixWorld()` | walks every object every frame, even the ones that never move |
| Collect lights + build draw lists | `renderer.cpp:1546` `d.project(scene, camera, …)` | one recursive walk; frustum test per mesh |
| Shadow map | `renderer.cpp:1557` `d.renderShadow(...)` | a second full walk of the same scene, into a depth texture |
| Sort | `renderer.cpp:1574-1586` | `std::stable_sort` on opaque and on transparent, by (renderOrder, program, material, depth) |
| Draw opaque | `renderer.cpp:1588` | one `glDrawElements` per item |
| Draw transparent | `renderer.cpp:1589` | same, back-to-front |
| Mirrors (cockpit) | `game_frame.cpp:638` | **before** `app.render()` — one whole extra `renderer.render()` per mirror |

So in cockpit view with mirrors on, the scene is traversed and drawn **three times a frame**:
once per side mirror, then the main pass, and inside each of those the shadow pass.

### 1.2 What is already counted

`Renderer::Info` (`renderer.h:80-93`) tracks `calls`, `triangles`, `points`, `lines`, `culled`,
`programs`, `geometries`, `textures`. It is shown in the HUD (`game_frame.cpp:1411-1413`) and
logged by `tools/dev/view.cpp:145-152` with a per-mesh triangle breakdown.

**Caveat, worth knowing before reading any number:** `info.reset()` only runs when the target is
the screen (`renderer.cpp:1527`), and mirrors render *before* that (`game_frame.cpp:638`). Mirror
triangles are therefore wiped from the counter. The number on screen is main pass + shadow pass
only. Real GPU work in cockpit view is higher by one or two whole scene passes.

### 1.3 Order of magnitude

From `docs/STATUS.md:154`: 36 tiles, 8326 roads, **71 draw calls and 625 000 triangles** at
1280×720 with shadows; looking down, 16 calls and 237 000 triangles. The owner measures
**300k–3M** in one scene depending on view and quality.

Draw calls are already low (one merged mesh per tile layer). **Draw calls are not the problem.
Triangles, passes and per-frame CPU work are.**

---

## 2. Where the triangles actually come from

Tile = 500 m (`world/grid.h:24`), streamed around the camera within `viewRadius`
(`render/tiles.h:82`, default 1400 m; presets 350–3000 m in `game/settings.h:64-71`).

Each loaded tile (`render/tiles.cpp:340-383`) contributes:

| Layer | Mesh name | LOD? | Casts shadow? |
| --- | --- | --- | --- |
| Terrain | inside an `LOD` group | **yes** — strides `{1,2,4}` at 0 / 650 / 1150 m (`tiles.cpp:333`) | no |
| Ground (paths, surfaces) | `ground` | no | no |
| Road paint | `mark` | no | no (renderOrder 1) |
| Structures (walls, fences, bridges) | `struct` | no | **yes** (`tiles.cpp:367`) |
| Buildings | `bldg` | no | **yes** (`tiles.cpp:378`) |
| Facade details | `fdet` | **yes** — off beyond 380 m (`facadedetail.cpp:117-119`) | yes (via group) |
| Trees | 4 kinds × instanced per tile | **yes** — hi/lo geometry at 420 m + count thinning (`props.cpp:396-402`) | only on `propShadows` |
| Street lamps, small props | instanced per tile | distance thinning only | no |
| Grass | one instanced mesh per tile | count thinning only (`grass.cpp:160-166`) | no |
| Far terrain (hills) | chunks, rebuilt by step | **yes** — step 1/2/4 at 5 km / 14 km (`far.cpp:79`) | explicitly off (`far.cpp:188`) |

**The gap:** terrain and trees have LOD; **`ground`, `mark`, `struct` and `bldg` do not.** A tile's
buildings are drawn at full resolution out to `viewRadius` — 3000 m on `ultra`, i.e. 36+ tiles of
untouched building geometry. This is the single biggest triangle lever in the game.

Second: **grass**. One blade = one quad = 2 triangles (`grass.cpp:20-25`), spaced every 3.5 m
(`grass.cpp:99`), thinned by distance but drawn to **900 m** (`grass.cpp:164`) at density ×1.0.
On "No mercy" a grassy tile near the camera can hold tens of thousands of blades; several such
tiles in view add up to hundreds of thousands of triangles for a surface that could be a texture.

### 2.1 Vehicles: traffic, buses, trams, trains

The vehicles are the other big block, and they are handled *worse* than the scenery in one
specific way: **they have no LOD at all.**

| What | Count in view | Meshes each | LOD |
| --- | --- | --- | --- |
| Traffic cars | `targetCount = traffic × 34 × areaTraffic` (`game.cpp:1155`) — 0.6 × 34 ≈ **20** at default | ~24 meshes (`car.cpp:308-420`) | **none** |
| City buses | as many as the traffic has | full model + displays | **none** |
| Emergency vehicles | as many as are called | own model (`emergency.cpp:665`) | **none** |
| Trams and trains | `target = 4`, capped at `max(target+8, target×6) = 32` vehicles (`rail.h:381`, `rail.cpp:966`) | 1–4 cars × (body + optional pantograph + 4 door-leaf groups + 2 displays) | **none** |

Each traffic car is a `CarExterior`: paint, trim, pillars, glass, 4 wheels × (tyre + rim), 10 lamp
boxes, grille, mirror housings, 2 number plates, 4 lettering strips — all separate `Mesh` objects
(`car.cpp:308-420`). Geometry is shared through `SHELL_CACHE` (`car.cpp:253`), but **every mesh
instance is its own draw call**, so 20 cars ≈ 480 draw calls before anything else in the frame.
That, not triangles, is why the draw-call count is 71 for tiles but the traffic is the other half.

The tram body is a lofted shell — skirt, belt, window band, roof, with door openings cut into it —
at one resolution forever (`trams.cpp:191-300`). With the detail on, each car additionally carries
four groups of door leaves plus two destination displays (a 512×96 canvas texture per line,
`trams.cpp:430-453`). A tram never receives shadow (`trams.cpp` sets none) yet casts one
(`trams.cpp:499`), so its shadow map work is not free either.

**Why vehicles are a special case:** they move, so a static LOD baked at load is useless — but
nothing stops the *renderer* from picking a level per frame, which is what trees already do
(`props.cpp:396-402`). Traffic cars could keep a full model within ~40 m and a merged
"one body + four wheels" model beyond; trams could drop door leaves and displays beyond ~200 m
(they are unreadable at that range anyway) and loft the body at a coarser section count.

### 2.2 Public transport scenery: stops, shelters, overhead line, boards

`TransitScene` (`transit.h:43`) builds what is near the camera and drops it again — but its
distances are much tighter than the rest of the game's, which is *good*, and its cost is
concentrated in a few places:

- **Stops** are built within `radius = 320 m` and one per frame (`transit.cpp:87-97`, budget 1).
  Each stop is a shelter, bench, bin, sign, platform and its people — but they are **merged** into
  one mesh per material by `mergeStatic` (`stopmodels.cpp:1424`), so a stop is a handful of draws,
  not dozens. This part is already well done.
- **Overhead line and masts** within `trackRadius = 420 m` (`transit.h:49`), also merged
  (`transit.cpp:494`).
- **Level crossings** within `REACH = 700 m` (`levelcrossings.cpp:19`).
- **Departure boards** are the expensive item: each has its own canvas and texture, redrawn when
  its rows change (`stopmodels.cpp:1787-1800`), and woken only within 130 m (big) / 80 m (small)
  (`transit.cpp:105`). That gating is already right. But `departures()` is computed per board per
  refresh, and `liveTrips()` is asked once per refresh for all of them (`transit.cpp:95-100`) —
  worth checking that a screen full of boards does not re-run the timetable search per board.

Nothing here needs LOD. What it needs is for the **whole transit group** to be distance-gated as a
unit rather than built per place: at 320 m a stop's shelter is a few pixels, yet it is drawn at
full detail with its waiting people.

### 2.3 Pedestrians, cyclists, wildlife

People are instanced per body part — thigh, shin, torso, arm, head, item — each an
`InstancedMesh` with its own count and bounding sphere (`people.cpp:650-759`). That is good: one
draw per part for the whole crowd, and the count is capped (`crowdTarget`, `game.cpp:1157`).

But **every visible person is drawn at full joint detail regardless of distance**, and the crowd
target scales with quality only, not with how far away the people are. A pedestrian 300 m away is
still a torso, two arms, a head and an item. Cyclists and wildlife (`cyclist.cpp`, `animals.cpp`)
are individual `Mesh`es with `castShadow = true`.

### 2.4 Cranes, forklifts, airfield, roadworks

These are built only where the player is (`crane.cpp`, `forkliftyard.cpp`, `roadworks.cpp:206`),
dropped beyond `DROP = 820 m` (`roadworks.cpp:22`), and are mostly merged or instanced. Roadworks
crowds are capped at 300 poses and drawn within `CROWD_NEAR = 420 m` (`roadworks.cpp:24,413`).
This category is in reasonable shape; the only real cost is that a roadworks site is built at full
detail at 600 m (`BUILD`, `roadworks.cpp:21`) and stays until 820 m.

### 2.5 What is *not* a problem

Worth recording so it does not get "optimized": the **player's own vehicle** (with the cockpit
detail) is one vehicle and is drawn once; the **theory scenes** and **show scenes** are separate
groups toggled as wholes; the **sky dome** is one sphere with `frustumCulled = false` and
`renderOrder = -1000` (`sky.cpp:50-51`), i.e. drawn first and cheap; the **far terrain** is already
chunked and stepped. The **HUD, maps and menus** are HTML, not GL.

---

## 3. What already works (so it is not on the list)

- Frustum culling per mesh, by bounding sphere (`renderer.cpp:1201-1217`), counted in `info.culled`.
- Terrain LOD, tree LOD + instance thinning, facade-detail cutoff, far-terrain chunk stepping (table above).
- Instancing: 23 files use `InstancedMesh` — trees, lamps, grass, parked cars, signal heads, wheels, people.
- VAOs cached per geometry, attributes uploaded only when their version changes (`renderer.cpp:649-720`).
- Draw sort minimising program/material switches (`renderer.cpp:1574-1586`), frame uniforms set once
  per program per frame (`renderer.cpp:1332-1338`).
- One sun shadow map, no point/spot shadows, small depth-only shader (`shaders.cpp:398-421`).
- Mirrors already use a short far plane `min(450, 0.4 × viewRadius)` (`game_frame.cpp:634`) and can
  stagger to one mirror per frame (`game_frame.cpp:644`).
- `shadowMap.autoUpdate = false` is honoured (`renderer.cpp:1557`) — mirrors already use it
  (`mirrorzoom.cpp:61-67`).
- Grass/tree instance counts are trimmed per tile by distance *and* by the quality preset.

---

## 4. The gaps, ranked by expected win

### 0. Traffic cars: merge each car into fewer meshes (biggest single draw-call win)

This is not a triangle problem, it is a **draw-call** problem, and it is the one place in the game
where batching genuinely pays. A `CarExterior` is ~24 separate meshes (`car.cpp:308-420`): paint,
trim, pillars, glass, 8 wheel meshes (4 × tyre+rim), 10 lamp boxes, grille, 2 mirror housings,
2 plates, 4 lettering strips. Twenty cars on screen is ~480 draw calls.

They cannot be instanced across cars (each has its own paint colour and plate texture), but each
car can be **merged by material** the way `mergeStatic` already does for stops
(`stopmodels.cpp:1424`): the opaque solids that share `paint` into one mesh, the lamps into one,
the lettering into one. That takes a car from ~24 draws to ~6. Geometry is already shared
(`SHELL_CACHE`, `car.cpp:253`), so only the index buffers change.

Worth doing before any LOD work on vehicles: it is a pure win, changes no pixels, and it makes the
per-pass counters (§5) tell a truer story.

### 0b. Vehicle LOD — the one thing vehicles do not have

Everything else in the game has distance-based detail; the vehicles do not. Traffic cars, buses,
emergency vehicles, trams and trains are all drawn at full detail at any distance within their
spawn radius (cars 330 m, `traffic.h:268`; trams `far = 900 m`, `rail.h:389`).

Concretely:

- **Traffic cars beyond ~40 m:** one merged body mesh + four wheels, no glass, no plates, no
  lettering, no mirror housings. The glass and lettering are transparent/polygon-offset planes that
  cost overdraw as well as draws.
- **Trams beyond ~200 m:** drop the door leaves (four groups per car, `trams.cpp:515`) and the two
  destination displays (a 512×96 texture each, `trams.cpp:430`) — both are unreadable at that range
  — and loft the body with fewer sections along its length.
- **People beyond ~60 m:** drop to a single merged "figure" mesh instead of six instanced parts.

All three are the same pattern trees already use (`props.cpp:396-402`): one `LOD`-style switch per
object, chosen per frame from the camera distance.

### A. LOD for the baked tile layers — biggest win, low risk

`ground`, `mark`, `struct`, `bldg` are single meshes with one index buffer. Terrain already does
exactly this trick: build index buffers at strides 1/2/4 and swap by distance inside an `LOD`
(`tiles.cpp:320-336`). The same can be done for the other layers, with a material swap instead of
a geometry swap where the shader matters (facades already have `plainMat_` vs `bldgMat_`,
`tiles.cpp:66-70`).

Expected: buildings and structures are a large share of near-to-mid triangles. A stride-2 level
beyond ~600 m and stride-4 beyond ~1200 m removes 75 % / 94 % of their triangles in the distance,
with no visible change at those ranges (a building 1 km away is a few dozen pixels).

**Note the constraint:** the map format's index buffers are baked per tile
(`bake.cpp:380` writes U16 or U32 by vertex count). Strided index buffers can be generated in C++
at tile load, exactly as `indexFor(stride)` already does for terrain — no map rebuild needed.

### B. Shadow-pass cost

Today: one 3072² (far) or 1536² (near) map, box 120 m / 55 m (`game.cpp:1111`), redrawn **every
frame**, with every `castShadow` object in the frustum (`renderer.cpp:1400-1431`). Casters include
all buildings, all structures, all cars, and (on high+) all trees (`props.cpp:263`).

Levers, cheapest first:

1. **Distance cutoff for casters.** The shadow box is 120 m; anything whose bounding sphere cannot
   reach it is already skipped by the shadow frustum test (`renderer.cpp:1403`), but the *list* is
   still built by a full scene walk. Cut the caster list to objects within ~1.5× the box.
2. **`shadowMap.autoUpdate = false` on a timer** — redraw the shadow map every 2nd or 3rd frame.
   Shadows move with the sun (slow) and the box follows the car (fast), but the box is snapped to
   texels already (`sky.cpp:84-96`), so a 2-frame-old map is nearly indistinguishable. Saves up to
   half of the shadow pass.
3. **Smaller map / cascades.** The three.js GLSL already contains a two-cascade `getSunShadow`
   path (`three_glsl.cpp:2791-2836`) — but `replaceLightNums` hard-wires `NUM_SUN_LIGHT_SHADOWS`
   to 0 (`shaders.cpp:79`), so it is dead code today. Turning it on means: two shadow cameras, two
   maps (one tight near cascade, one coarse far), and setting `SUN_LIGHT_CASCADES` uniforms
   (`sunShadowMatrix`, `sunShadowCascade` — already declared at `three_glsl.cpp:2519-2520`).
   Result: crisp shadows near the car *and* shadows out to the horizon, at similar total cost.
   This is the classic 2016 fix and the code is half-present.

### C. Mirrors: the hidden multiplier

Cockpit view with `mirrors = "full"` renders the whole scene twice more (`game_frame.cpp:641`),
each into a 256×448 target (`fleet.cpp:338`). Small targets, but the *geometry* cost is full:
culling, sorting, and a draw per item, twice. Plus a `HudMirror` render for the inside mirror
(`hudmirror.cpp:119`) and possibly a `MirrorZoom` render when looking into one (`mirrorzoom.cpp:64`).

Levers:

- Mirror passes should run with **reduced detail**: a flag the renderer honours that drops
  `ground`/`mark` detail levels, grass, facade details and props beyond ~100 m. A mirror 256 px
  wide does not need 3000 m of scenery.
- The "one mirror per picture" mode already exists (`game_frame.cpp:644`) — consider making it the
  default and letting `full` be the opt-in.
- Count mirror work in `info` (reset only on the screen pass) so the HUD tells the truth.

### D. Per-frame CPU work in the renderer

- **`scene.updateMatrixWorld()` walks everything every frame** (`renderer.cpp:1532`), including all
  tiles, props and grass, most of which are static. Only objects that moved need it. A dirty flag
  or a "static subtree" cut (tiles set `matrixAutoUpdate = false` already — `tiles.cpp:332-382`)
  would remove most of that walk.
- **`project()` recursion** (`renderer.cpp:1219-1285`) visits every object in the scene graph every
  frame, twice (main + shadow), even to reject it. With ~36 tiles × ~8 meshes + props + grass +
  traffic, that is thousands of virtual-ish dispatches per pass.
- **Bounding sphere recomputation:** `inFrustum` calls `computeBoundingSphere()` when the optional
  is empty (`renderer.cpp:1206,1212`) — fine — but `s.applyMatrix4(o.matrixWorld)` runs a
  `getMaxScaleOnAxis()` (three sqrt) per object per pass. Cache the world-space sphere where the
  matrix has not changed.
- **Sorting** two `std::stable_sort`s per frame over every item. With few draw calls this is small,
  but a counting/bucketing sort keyed by (program, material) is linear and removes the allocation.

### E. Grass — the cheapest visual trade

Blades are real geometry. Options, from least invasive:

1. **Cut the draw distance.** 900 m → ~150 m (`grass.cpp:164`). Beyond that the ground texture
   reads the same. One-line change, very large triangle saving on grassy views.
2. **Raise the spacing** with distance (3.5 m near, 7 m far) instead of only lowering the count.
3. **Replace blades with a ground texture pass** far away: the cover raster already exists per tile
   (`coverN × coverN`, `tiles.cpp:301-314`) and the terrain shader already samples it. A
   "grassiness" term in the terrain fragment shader costs no triangles at all.
4. Keep real blades only within ~40 m, as an instanced ring around the camera.

### F. Transparency and overdraw

There is no depth prepass. Opaque items are sorted by (renderOrder, program, material, depth)
(`renderer.cpp:1574-1580`) — depth last, so overdraw is not minimised. 40 transparent materials
exist across `src/render`, most `depthWrite = false` (glass, glows, pools, spray).

- **Sort opaque strictly front-to-back by depth within the same program** — the sort key already
  has `z` (`renderer.cpp:1294`), it is simply not the primary key. This lets early-Z reject
  shaded fragments. Free win, no visual change (opaque = opaque).
- A **depth prepass** (draw depth only, then draw colour with depth-equal) is the textbook fix but
  costs a second pass; only worth it if profiling shows heavy overdraw (glass-heavy cockpit,
  dense traffic). Measure before building it.

### G. Program / state switching

`programFor` (`renderer.cpp:831-905`) keys programs by a 32-bit variant plus light counts
(`renderer.cpp:842-844`). Light counts are part of the key, so **the moment a second directional
or spot light enters the scene, every lit material recompiles**. Today the scene has one sun, one
hemisphere, and (at night) two spotlights added by the headlights (`headlights.cpp:61-62`, added
to the scene at `headlights.cpp:112`).

- The night headlights are added to the scene **once it first gets dark and stay there**
  (`headlights.cpp:109-112`), so every lit material has the 2-spotlight variant compiled and pays
  for two spot-light loops in the fragment shader **all day** if the player drove at night earlier.
  Removing them from the scene when `intensity == 0` (or keeping them out until dark) avoids the
  extra program variant and the per-fragment spot lighting.
- Texture binds happen per draw (`bindMaterialTextures`, `renderer.cpp:1144-1165`), though
  `useTexture` skips the GL call when the unit already holds the texture. Grouping draws by
  material (already partly done by the sort) is what keeps this cheap.

### H. Batching and instancing (what WebGL 2 really offers)

WebGL 2 has no `glMultiDrawElementsIndirect` and no GPU-driven culling. What it does have:

- **`glMultiDrawElements` / `glMultiDrawArrays`** (WebGL 2 core): several index ranges in one
  call, one program, one material. For a tile's layers that share a material (e.g. all `mark`
  geometry across several tiles), this cuts draw calls without merging buffers.
- **Merged index ranges**: `BufferGeometry` already supports `groups` (`renderer.cpp:1269-1277`)
  and `drawRange`. Generating one big index buffer per (material, region) at tile load is the
  classic approach; the trade is memory and rebuild cost when a tile is masked
  (`tiles.cpp:120` `mask()` rewrites indices).
- **Merging per object, not across objects:** the highest-value use of this is §0 — merging the
  ~24 meshes of one traffic car into ~6 by material. It needs no new machinery: `mergeStatic`
  (`stopmodels.cpp:1424`) already does exactly this for stops, and the car's materials are already
  shared (`car.cpp:282`).
- **Instancing where it is not used yet:** traffic cars share geometry already (comment at
  `renderer.cpp:665`), but each car is its own `Mesh` with its own matrix and its own paint colour,
  so a single `InstancedMesh` across cars is *not* possible without per-instance colour (which
  `InstancedMesh` does support — `instanceColor`, `renderer.cpp:735-742`). That would turn 20 cars
  × 6 meshes into 6 draws total. Worth costing against the simpler per-car merge.
- Parked cars are already instanced per tile (`parked.cpp:126`), sign posts are instanced but their
  plates are not (`signs.cpp:583` vs `signs.cpp:671`), and people are instanced (`people.cpp:650`).

Realistic expectation: tile draw calls are already low and batching them buys little; **the traffic
is where the draws are**, and merging/instancing cars is the one batching change that will show up
in a profile. Triangle count, passes and CPU walk remain the other levers.

### I. Resolution and antialiasing

- The context is created with `antialias = true` by default (`glhost.h:18`, `gl_web.cpp:44`) —
  MSAA is on, and its cost scales with resolution. There is no setting for it. A graphics option
  "antialiasing: off / 2× / 4×" is a large, easily understood lever on weak GPUs.
- `render3d` (fraction of the screen the 3D picture takes) and `pixelCap` already exist
  (`app.cpp:263`) and the very-low preset uses them. Worth exposing as an explicit "render scale"
  slider for mid-range devices: 0.75× costs ~44 % of the pixels.

### J. Bigger structural moves (3.0.0-scale, or later)

| Idea | What it buys | What it costs |
| --- | --- | --- |
| **WebGPU backend** behind the same `Renderer` interface | indirect draw, compute culling, better threading; the WebGL 2 path stays for old browsers | a second backend to keep in step with three.js's shaders; Emscripten/WebGPU maturity |
| **GPU occlusion culling** (Hi-Z from the previous frame) | hides everything behind hills and buildings — big in a road game with terrain | needs a depth pyramid pass and a compute/indirect path; WebGL 2 can fake it with a fullscreen depth-downsample + `drawElementsInstanced` count trick, but it is fiddly |
| **Impostors / billboards for distant trees** | trees are instanced but still real geometry at every distance; a camera-facing quad with an atlas is ~2 triangles vs ~100 | needs an atlas bake per tree kind + season; the season system already recolours materials (`props.cpp:186-196`) |
| **Clustered/forward+ light indexing** | irrelevant today (1 dir + 1 hemi + 2 spot) | not needed |

---

## 5. How to measure before and after

The tooling exists; use it, or the numbers will be guesses.

1. **`tools/dev/view.cpp`** — native, off-screen: prints first-frame ms, mean/worst frame ms, fps,
   draw calls, triangles, culled, programs, geometries, textures, **and a per-mesh triangle
   breakdown** (`view.cpp:145-175`). Run it at a fixed camera on a fixed region before and after
   each change. This is the primary benchmark.
2. **`tools/dev/fps.mjs`** — headless browser: fps, median/p95/worst frame time, plus
   `window.__fs.info()` (calls, triangles). Use it to confirm native numbers survive into
   Emscripten.
3. **`tools/dev/shot.mjs`** — picture diff: any change that alters the image must be checked here.
   LOD and grass changes are the ones most likely to show.
4. **Per-pass counters** — extend `Info` with `mainTriangles`, `shadowTriangles`, `mirrorTriangles`
   so the three passes stop hiding inside one number (§1.2).
5. **A fixed test scene** — a region, a camera position, a quality preset, N frames. Without this,
   every measurement is noise: the view changes what is loaded.

Suggested order of work, each step measured before the next:

1. Per-pass counters + fixed benchmark scene (no behaviour change).
2. Merge each traffic car's meshes by material (§0) — pure draw-call win, no pixel change.
3. Opaque front-to-back sort (§F) — measure; expect a small win, no risk.
4. Grass distance cut (§E.1) — measure triangle drop; decide the number by looking at `shot.mjs`.
5. Tile-layer LOD (§A) — the big one; build strides at load, verify with `shot.mjs` at 600/1200 m.
6. Vehicle LOD: traffic cars, trams, people (§0b).
7. Shadow caster distance cutoff + `autoUpdate` timer (§B.1-2).
8. Mirror detail reduction (§C).
9. Static-subtree matrix update skip (§D).
10. Only then consider cascades (§B.3), instancing traffic across cars (§H), WebGPU (§J).

---

## 6. Summary

The engine is a competent three.js-style renderer: culling, instancing, LOD where it was written,
VAO and uniform caching, sorted draws. It is not a modern one in three specific ways — **no
occlusion culling, no cascades (though the shader for them is present and switched off), no depth
prepass** — and it carries three structural costs that are largely self-inflicted:

1. **Baked tile layers have no LOD** — terrain and trees do, buildings and roads do not.
2. **Vehicles have no LOD at all**, and a traffic car is ~24 separate draw calls.
3. **Mirrors re-render the whole scene.**

The scenery side of the game (stops, shelters, overhead line, roadworks, level crossings) is
already in good shape: built near, dropped far, merged per material, boards gated by readability.
The work is on the two things that are drawn *everywhere at once* — the tile layers and the
vehicles.

For 2.7.0 the highest return per unit of risk is: measure properly with per-pass counters, merge
traffic cars by material, cut grass distance, give the four baked layers the treatment terrain
already has, and stop the shadow pass from walking and redrawing more than its 120 m box needs.
Everything else is refinement.

---

## 7. As built (2.6.x, lane perf)

### 7.0 How it is measured: the benchmark scene

`tests/perf_bench_realmap_test.cpp` (a real-map test: CI's job "Real map", `-f realmap=perf_bench`; locally
`tools/t.sh perf_bench_realmap_test`).  The real map, the game's first start place, **"No mercy"** graphics, traffic
`1`, `mirrors=full`, the fair afternoon (weather off, summer), **1280×720**, `rndSeed(26)`.  The world runs until the
tiles are loaded (142 tiles) and the traffic has come (≈ 33 cars), then it is **held still** (each frame has the same
moment, dt 0) and drawn from three views: `street` (behind the car), `cockpit` (driver's seat, both outside mirrors
drawn every frame), `above` (60 m over the car, 18° down – the town and its tiles out to 3 km).

- **Pictures:** each change on its own against the 2.6.0 way, the whole picture read back and compared pixel by pixel;
  a control (the same moment drawn twice) must give 0 differing pixels.  Pictures in `out/` (artifact `realmap-logs-N`).
- **Numbers:** the 2.6.0 way ("before") and each part's way, in rounds that take turns (before, after, before …;
  4 rounds × 10 frames by default, `FS_BENCH_ROUNDS` / `FS_BENCH_FRAMES`), each frame timed up to the picture being
  finished (one pixel read back).  `BENCH …` lines: median frame time, p90, the spread of the rounds' medians, draw
  calls and triangles per pass.
- **Which machine:** CI's x86-64 runners with Mesa llvmpipe (the GPU is the CPU).  Absolute frame times differ from
  one runner to the next by up to 40 % (the same code: 137 ms in one run, 194 ms in another), so **only numbers of
  the same run are compared**; within a run the rounds' medians stay within ±1–3 %.  llvmpipe pays little per draw
  call and much per pixel and triangle: a draw-call saving shows on it far less than on a phone's GPU in a browser,
  a triangle saving more.  The counters (calls, triangles) are exact on every machine.

### 7.1 Per-pass counters

`Renderer::Info` has `main`, `shadow` and `offscreen` (calls, triangles each): the screen's own draws, the sun's
shadow map drawn for it, and everything drawn into targets since the screen's picture before – the mirrors, which
2.6.0's `calls` / `triangles` did not show (they are reset with each screen picture and the mirrors come first).
`frameCalls()` / `frameTriangles()` are the whole frame; the HUD's triangle count beside the fps shows that now, and
`window.__fs.info()` has `passes: {main, shadow, offscreen: [calls, triangles]}`.

Before any change (2.6.0's way, run 48402996636):

| View | Frame (llvmpipe) | Calls (main / shadow / mirrors) | Triangles (main / shadow / mirrors) |
| --- | --- | --- | --- |
| street | 123.6 ms | 1127 (1067 / 60 / 0) | 1.61 M (1.45 M / 158 k / 0) |
| cockpit | 219.2 ms | 1775 (1102 / 60 / 613) | 3.40 M (1.49 M / 158 k / 1.75 M) |
| above | 141.8 ms | 1490 (1441 / 49 / 0) | 1.89 M (1.75 M / 140 k / 0) |

So in the cockpit the two mirrors cost more triangles than the screen's own picture, and 2.6.0's counter hid them.

### 7.2 Part A (perf-1): traffic cars merged by material, opaque front to back, grass reach

- **Traffic cars merged by material** (§0, issue #8 item 11): `src/render/vehicleparts.{h,cpp}` `mergeParts`, option
  `merged` of `CarExterior`, on for the traffic (`mergeTrafficCars`).  How a vehicle declares its parts:
  **docs/VEHICLE-PARTS.md**.  28 meshes a car → 19; on the scene 36 cars, 1401 → 1101 meshes in the traffic's group.
  **0 pixels differ** in all three views.
- **Opaque front to back** (§F): `Renderer::opaqueFrontToBack` (on) – within a program the opaque draws go nearest
  first (2.6.0: by material, then depth).  0, 0 and 2 pixels differ (by 1 of 255, in `above`: surfaces lying exactly in
  one another swap which is drawn last) – "no visual change", which the test holds it to (≤ 0.01 % of the pixels, ≤ 3
  steps).  On llvmpipe no measurable gain (it shades after the depth test either way); it is for GPUs whose early
  depth test it feeds.
- **Grass reach** (§E.1): `GrassRenderer::reach` 150 m (2.6.0: a tile's blades by its middle's distance out to 900 m,
  the first rows of the tile).  Now in cells of 100 m, each its own instanced mesh, its blades in an even mix so that a
  cell thins evenly, full within 75 m of its nearest corner, thinner to 150 m, none beyond.  1 / 0 / 15 pixels differ:
  beyond 150 m a blade (5–8 cm wide, 22–38 cm tall) is smaller than a pixel at 720 rows.  (Only "No mercy" draws grass.)

Measured (run 48402996636, the same run's rounds):

| View | Frame before → after | Calls before → after | Triangles before → after |
| --- | --- | --- | --- |
| street | 123.6 → 123.4 ms (−0.2 %) | 1127 → 1053 (−6.6 %) | 1.606 M → 1.599 M |
| cockpit | 219.2 → 218.2 ms (−0.5 %) | 1775 → 1669 (−6.0 %) | 3.402 M → 3.380 M |
| above | 141.8 → 141.0 ms (−0.5 %) | 1490 → 1335 (−10.4 %) | 1.892 M → 1.886 M |

The frame time does not move beyond the rounds' spread on llvmpipe – as §H expected for batching ("frame time will
not move much"); the triangle work is parts B and C.

### 7.3 Part B (perf-2): tile-layer LOD, vehicle LOD

- **Tile layers** (§A): `src/render/tilelod.{h,cpp}`.  The layers are triangle soups, so the terrain's strides
  (every other row) would tear holes; what is left out far off are the triangles that are **thin** there – a
  triangle's thickness is its smallest height, in metres.  At load (`TileManager`'s `mesh()`, after the normals are
  made) each of `ground`, `mark`, `struct`, `bldg` puts its triangles thickest first; each frame
  (`TileManager::detailFor`, from `App::render` with the camera) a tile draws the first n of them – those at least a
  quarter of a pixel thick (720 rows, 60°) at the tile's nearest point: `thinFor(d) = 0.0004·d` beyond 400 m, all
  within 400 m.  The count is the geometry's new `renderCount` (engine.h): the renderer's limit only – raycasts and the
  editor's picking see every triangle, the editor's masks keep the order of what they leave.  No map rebuild, no
  second index buffer.
- **Traffic cars** (§0b, item 12): `addFarLevel` – beyond 40 m without mirror housings, grille, plates, lettering;
  the wheels held still and merged (tyres one mesh, rims one).  The scheme: docs/VEHICLE-PARTS.md §3.
- **Trams** (§0b): beyond 200 m (`RailActors::farFrom`, of the camera) doors drawn shut without their leaves, no
  destination displays.  (The tram body's lofting and the people's figures are left as they were: on the scene the
  trams are not among the largest, and the people's parts are instanced already – see the table below.)

Pictures (all against 2.6.0's way):

| Change | street | cockpit | above |
| --- | --- | --- | --- |
| layers thickest first instead of the map's order (all drawn) | 0 | 0 | 46 px (faces lying in one another far off swap) |
| tile-layer LOD | 0 | 0 | 603 px (0.065 %) |
| traffic cars' far level | 0 | 0 | 42 px |

Measured (run 48412831984, one runner, rounds taking turns; perf-1 and perf-2 against 2.6.0's way):

| View | 2.6.0 | perf-1 | perf-2 | Calls 2.6.0 → perf-2 | Triangles 2.6.0 → perf-2 |
| --- | --- | --- | --- | --- | --- |
| street | 185.7 ms | 183.7 (−1.1 %) | **161.9 (−12.8 %)** | 1153 → 973 | 1.565 M → 1.335 M (−14.7 %) |
| cockpit | 313.6 ms | 310.5 (−1.0 %) | **287.9 (−8.2 %)** | 1792 → 1545 | 3.270 M → 3.009 M (−8.0 %) |
| above | 218.9 ms | 218.1 (−0.4 %) | **174.9 (−20.1 %)** | 1458 → 1161 | 1.852 M → 1.413 M (−23.7 %) |

The rounds' medians spread ±0.5 % (street, above) to ±0.6 % (cockpit) around each median.  What the picture is made of
now (cockpit, perf-2, by triangles): the screen's `ground` 371 k, the mirrors' trees 337 k and people 323 k, the
screen's `bldg` 266 k, the mirrors' `bldg` 220 k and `ground` 214 k – the mirrors are part C.

### 7.4 Part C (perf-3): shadows, mirrors, headlights, smooth edges

- **Shadow map kept** (§B.2): `Renderer::shadowMap.every` (the game: 2) – the screen's picture draws the sun's map
  anew only every 2nd time **while the shadow camera stands where it stood** (its matrix the same to the bit: the car
  still, the sun as it was); as soon as it moves, every picture again – so the own car's shadow never lags while
  driving; standing, the traffic's shadows may lag one picture.  `shadowMap.targetsReuse` (on): a picture into a target
  (a mirror) uses the screen's map instead of drawing its own – 2.6.0 drew the same map three times a frame in the
  cockpit.  The held-still scene: 0 pixels differ.
- **Mirrors with less detail** (§C): `game_frame.cpp` around the mirrors (`Game::mirrorDetailCut`): no standing grass,
  no facade details, the tile layers' thin triangles left out by `thinForMirror(d) = 0.002·d` (no near zone), and
  `Renderer::smallCull = 0.004` – a mesh whose bounding sphere is smaller than a quarter of a degree from the mirror's
  eye is left out (instanced meshes are not).  212 pixels of the cockpit's picture differ (0.023 %, in the mirrors).
- **Headlights out of the scene while off** (§G, item 7): `PlayerLights` takes its two spot lights out of the scene
  when they are off (day, nobody at the wheel, switched off) and back in when on – so after one night drive the lit
  materials go back to the programs without two spot loops.  `render_far_test`.  (Not on the day-time bench scene.)
- **Smooth edges** (§I): setting `antialias` (on), in the settings under the 3D resolution, in the browser only – the
  WebGL context's multisampling, which is fixed when the context is made: it counts from the next start of the page.
  The native builds have none to switch (their picture is the game's own framebuffer, without multisampling).  The
  render scale was a setting already ("3D resolution", `render3d`).
- **Not built, measured:** the static-subtree matrix skip (§D) – `scene.updateMatrixWorld()` takes 1.2–1.5 ms and the
  walk that finds what to draw 0.6 ms of a 160–310 ms frame on CI (`Info::matricesMs`, `projectMs`): under 1 %, and the
  tiles' groups get children from other code (signs, trees, parked cars, garage doors) that moves them without telling
  – no safe dirty flag without changing that code.  The shadow caster cutoff (§B.1): the casters outside the sun's box
  are already left out by its frustum, and the walk that collects them is the main pass's – nothing left to save.

Measured (run 48412831984, perf-3 against perf-2 and 2.6.0, the same rounds as §7.3):

| View | perf-2 | perf-3 | vs 2.6.0 | Calls (main / shadow / mirrors) perf-3 | Mirrors' triangles perf-2 → perf-3 |
| --- | --- | --- | --- | --- | --- |
| street | 161.9 ms | 158.4 (−2.2 %) | −14.7 % | 922 / 0 (kept) / 0 | – |
| cockpit | 287.9 ms | **238.8 (−17.1 %)** | **−23.9 %** | 954 / 0 (kept) / 358 | 1.638 M → 1.078 M (−34 %) |
| above | 174.9 ms | 169.3 (−3.2 %) | −22.7 % | 1121 / 0 (kept) / 0 | – |

(The shadow pass shows 0 on the frame read out: the held-still scene keeps its map every other frame.)
