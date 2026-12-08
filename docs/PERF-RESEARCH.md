# Engine performance research for 3.0.0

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
- **Instancing where it is not used yet:** traffic cars share geometry already (comment at
  `renderer.cpp:665`), but each car is its own `Mesh` with its own matrix. Making the traffic a
  single `InstancedMesh` per vehicle type would turn N draw calls into 1 and let the GPU do the
  transform. Same for the parked cars (already instanced per tile — `parked.cpp:126`), the signs
  (`signs.cpp:583` instanced posts, but plates are individual meshes at `signs.cpp:671`), and the
  people (`people.cpp:650` is instanced — good).

Realistic expectation: draw calls are already ~71. Batching might take that to ~40. **The frame
time will not move much.** Triangle count, passes and CPU walk will.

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
2. Opaque front-to-back sort (§F) — measure; expect a small win, no risk.
3. Grass distance cut (§E.1) — measure triangle drop; decide the number by looking at `shot.mjs`.
4. Tile-layer LOD (§A) — the big one; build strides at load, verify with `shot.mjs` at 600/1200 m.
5. Shadow caster distance cutoff + `autoUpdate` timer (§B.1-2).
6. Mirror detail reduction (§C).
7. Static-subtree matrix update skip (§D).
8. Only then consider cascades (§B.3), instancing traffic (§H), WebGPU (§J).

---

## 6. Summary

The engine is a competent three.js-style renderer: culling, instancing, LOD where it was written,
VAO and uniform caching, sorted draws. It is not a modern one in three specific ways — **no
occlusion culling, no cascades (though the shader for them is present and switched off), no depth
prepass** — and it carries two structural costs that are entirely self-inflicted: **baked tile
layers have no LOD**, and **mirrors re-render the whole scene**.

For 3.0.0 the highest return per unit of risk is: measure properly, cut grass distance, give the
four baked layers the same treatment terrain already has, and stop the shadow pass from walking
and redrawing more than its 120 m box needs. Everything else is refinement.
