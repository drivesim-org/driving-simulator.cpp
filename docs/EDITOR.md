# The in-game world / map / game editor – design

Status: **accepted as the working basis; the foundation is being built** (section 7.1 says what exists; where
the code came out different from the first design, the text here was changed with it). Branch `editor` is the editor's long-lived
integration branch; `main` stays releasable for 2.1.x. The user's request and the lead's item list are in
`editor-request.md` (the brief); section 9 maps every item of it to a slice.

Pointers are `file:line` in this tree (`src/…`, the port) or in the original (`ts:` = `/home/user/driving-simulator`,
whose working tree stands 17 commits after v1.7.7 and carries the map pipeline in `tools/`).

Contents: 1 decisions in short · 2 the world as it is today · 3 the patch · 4 the editor's core · 5 the UI ·
6 architecture in the code · 7 the plan · 8 risks and open questions · 9 every requested item and its slice.

---------------------------------------------------------------------------------------------------------------------

## 1. The decisions in short

1. **The patch is a list of semantic operations on the world, as JSON.** One document, two encodings: plain
   `*.fspatch.json` (readable, diffable, mergeable by hand or with git) and `*.fspatch` – the game's own `FSB1`
   container (`src/world/tilefmt.h:245` `packSections`) with the same JSON as its header and binary sections for what
   is bulky (height and cover rasters, textures, models), gzipped. The undo/redo log of the editor *is* this list.
2. **Things are referenced by three keys at once**: the number in this build of the map (fast path, valid while
   `meta.generated` matches), the source id where the map has one (OSM way + end nodes, OSM node, relation), and a
   geometric anchor with a fingerprint (fallback after a rebuild). An operation whose target cannot be found is kept
   and reported as *orphaned*, never applied to a guess.
3. **Overlay first, bake second, pipeline third.** Every operation can be applied by the game at load time as an
   overlay (the admin lists the patch in the map's index). The same C++ code applies it live in the editor and in a
   native tool that bakes patches into an ordinary "modified" map part. A third path exports what the original
   pipeline already understands (`observed-*.json`) so that the next full map build contains the edit itself.
4. **One applier, three users.** `applyOps(base records) → patched records` is the only code that interprets a patch.
   The loader calls it on each chunk and tile as it arrives, the editor calls it again for the objects an operation
   dirtied, the bake tool calls it for a whole map.
5. **Roads and buildings are baked triangles today – the map mesher has to come into C++.** The tiles carry road
   surfaces, paint, structures and buildings as four anonymous meshes built by ~6 600 lines of TypeScript in the
   original's `tools/mapgen`. Live editing of roads needs that code in the game (`src/worldgen`, a faithful
   translation, staged). Until its first stage lands, the editor edits everything that the game generates at load
   time anyway – which is a lot (section 2.4) – and can already *hide/delete* baked things by masking triangles.
6. **The road network already knows how to change under a running game.** `World::add/remove` and the
   `MapListener`s exist for chunk streaming; lanes, signals, traffic, road events and collisions follow them. A
   network edit is a small "replace" through the same door. Tile-attribute edits re-announce one tile through
   `Game::onTile`. Both are modest changes; the mesher port and the split of `TileManager::build` are the invasive
   ones.
7. **2.2.0 ships an editor without mesh regeneration** (signs, signals, rules, zones, trees, objects, cars, prices,
   routes, notes, aerial compare, hide/delete, patch download/upload); **2.3.0 is the road release** (cross-section,
   centre line, junctions, pavements, terrain); buildings and assets, network building and transit, and the "game
   builder" follow up to 3.0.0.

---------------------------------------------------------------------------------------------------------------------

## 2. The world as the game loads it today

### 2.1 The files of a map

A map is a folder (the site's own map, `public/map`, ≈ 915 MB, 29 268 tiles, 520 chunks) or a region of map-assets.

| File | What | Read by |
| --- | --- | --- |
| `map.json` | index: `meta` (name, `generated`, `patched`, bounds, tile size, origin), places, spawns, yard, which tiles and chunks exist, counts of nodes and edges | `MapIndexJson` `src/world/types.h:656`, `MapLoader::open` `src/world/loader.cpp:56` |
| `w/<cx>_<cz>.json.gz` | the road network in 4 km chunks: nodes, edges, signal controllers, with their numbers in the whole map | `WorldChunkJson` `types.h:648`, `MapLoader::addWork` `loader.cpp:194` → `World::add` `src/world/world.cpp:586` |
| `net.bin.gz` | every road of the region in a few numbers: routes, tours, the big map | `NetData`, `loader.h:137`, `src/world/netfile.h`, `routegraph.h` |
| `tiles/<ix>_<iz>.fsb` | 500 m tiles: terrain, cover, four meshes, attribute lists (2.3) | `src/world/tilefmt.h`, `TileManager` `src/render/tiles.h:50` |
| `rails.json.gz` | tracks as paths with joints, stops on them | `RailJson` `types.h:162`, `loader.h:142`, `RailNetwork` `src/sim/rail.h:297` |
| `stops.json.gz`, `lines.json.gz`, `buslines.json.gz`, `timetable.json.gz` | stop places/poles/platforms, tram lines, bus lines (by road numbers of one build), timetables | `types.h:201`, `:254`, `:284`, `:413` |
| `signs.json.gz` | sign posts the tiles lack, rules with times – an existing **load-time overlay** on the tiles' signs | `src/world/extrasigns.h`, merged at `src/game/game.cpp:836` |
| `services.json.gz` | fuel stations and car washes (areas, roofs, price sign) | `src/world/services.h`; prices: `src/world/fuelprices.h` (Tankerkönig key or typical prices) |
| `addresses.json.gz`, `air.json.gz`, `far.bin.gz` | addresses, airfields, the far view | `loader.h:147-157` |

Everything is in one world frame for all regions: metres, x east, z south, ETRS89 / UTM 32N with origin
E 528000 / N 5678000 (`src/world/regions.h:17`, `docs/AERIAL.md`). **A coordinate means the same place in every
region and every build** – the anchor of the patch's references.

### 2.2 The road network (records, editable as data)

- **Edge** (`EdgeJson` `types.h:468`, runtime `Edge` `world.h:69`): end nodes `a b`, class `c`, name/ref, centre line
  `p`/`q` (3D, cm), lanes forward/backward `lf lb`, lane width `lw`, carriageway width `w`, margin `mg`, speed limits
  `mf mb`, zone `z` (30/20/7), surface `s`, pavement widths `sl sr`, flags `f` (bridge, tunnel, roundabout, link, lit,
  solid centre, marked, edge lines, **urban**, minor service, dual, bicycle road – `types.h:80`), access `ac`
  (`types.h:103`), junction cut-backs `ca cb`, layer `ly`, turn lanes `tf tb`, **OSM way id `o`**, crossings `x`
  (`EdgeCrossingJson` `types.h:451`: station, kind zebra/signal/…, width, island, signal group), banned turns `bn`,
  the sides beyond the lanes `xl xr` (`RoadSideJson` `src/world/xsection.h:56`: parking kind/orientation/depth/marked,
  cycle lane or track, verge width/paved/trees, kerb kind, gutter, edge line, frontage hedge/fence/wall, pavement
  material), median contents `md`, calming `cm`, build-outs `bo`, mouth `mk`, give-way line `gl`, zigzags `zz zs`,
  road texts `rt`.
- **Node** (`NodeJson` `types.h:539`, `Node` `world.h:161`): position, junction plane gradient, control type
  (`types.h:114`), arms with role (priority/yield/stop/right-before-left/minor), signal group and stop-line distance
  (`ArmJson` `types.h:529`), signal controller `sc`, fillet radii `fr`, turning circle `tc`, **OSM node id `o`**.
- **Signal controller** (`SignalControllerJson` `types.h:565`): position, number of groups, **phases** (duration +
  one letter per group R/Y/G/A/O), offset, pedestrian-light flag. One group per *arm* (`ArmJson.g`), not per lane or
  turn. The green arrow beside a light is computed, not stored (`src/sim/arrows.h`). Lights out of order are decided
  per day by a hash (`src/sim/signals.cpp:58` `lightsOutBy`, `World::lightsOut` `world.h:264`).
- Junction geometry (cuts, fillets, the carriageway ring and kerb lines) is **computed** from those records by code
  the game already has: `computeJunctionCuts` / `buildJunctionShape` (`world.h:222-225`). So are the lanes and the
  paths through junctions (`LaneGraph` `src/world/lanes.h:173`) and the road surface the physics feel
  (`World::surfaceAt` `world.cpp:741`, returns edge, node, station, lateral offset, zone – `SurfaceHit` `world.h:198`).

### 2.3 A tile (`TileHeader` `tilefmt.h:211`; written by ts:`tools/build-tiles.ts:255-383`)

| Part | Form | Identity inside the tile |
| --- | --- | --- |
| `hgt` terrain | (n × n) u16 grid, 5 m cells, 4 cm steps (`tileGround` `tilefmt.h:301`); conformed to the roads at build time (ts:`tools/mapgen/terrain.ts`) | cell |
| `cov`, `cedge` ground cover | 2 m raster of classes (`src/world/cover.h`), distance-to-edge raster | cell |
| `ground` mesh | road surfaces, pavements, kerbs, verges, paths, cycle tracks: positions + 1 byte material (`GroundMat` `tilefmt.h:124`) | **none** |
| `mark` mesh | paint: lines, zebras, arrows, texts | **none** |
| `struct` mesh | bridges, walls, fences, guard rails, rails' bed: rgb per vertex | **none** |
| `bldg` mesh | walls and roofs: style + rgb, facade numbers (u, v, wall length, wall height – `src/world/facade.h`) | **none** |
| `fdet_*` mesh | measured facade details (windows, doors, balconies) where observed | none |
| `signs` | list of `SignPost` (`tilefmt.h:165`): position, yaw, plates top to bottom as codes (`"205"`, `"1002-12"`, `"310:Name"`), height, big | position only |
| `objects` | list of `TileObject` (`tilefmt.h:180`): kind (in practice `lamp` – ts:`tools/mapgen/objects.ts:172`), position, yaw, parameter | position only |
| `treeXZ` + `treeHK` | per tree: place (0.1 m), height, kind (`tilefmt.h:282-290`) | position only |
| `parked`, `parkedK` | parked cars placed by the build (`src/world/parked.h`); since S1 held as a list in the loaded tile (`UnpackedTile::parkedCars()`), which patches change and `render/parked` draws | position only |
| `collQ`/`collCnt`/`collSkip`, `collSeg` | collision: footprint rings of buildings (with per-ring counts), wall segments | ring index |

The four meshes become four `Mesh`es per tile (`TileManager::build` `src/render/tiles.cpp:184-360`); their vertex
arrays move into the meshes' attributes (`tiles.h:34-38`) and stay readable there (the ray pick uses them). The
terrain mesh (three detail levels, skirts, the cover texture) is built at load from `hgt`/`cov` in the same function.

### 2.4 Baked or generated – what an edit has to touch

| Thing | Stored as | Becomes visible by | Edit cost |
| --- | --- | --- | --- |
| Speed limits, zones, access, built-up, lit, names, turn bans, roles | edge/node attributes | sim, rules, signs placed **at build time** | data only (signs separately) |
| Lanes, widths, pavements, kerbs, parking strips, medians, markings, zebras, calming | edge attributes | **baked** `ground` + `mark` (ts:`tools/mapgen/roadmesh.ts`, `roadside.ts`, `median.ts`, `islands.ts`, `streetpaint.ts`) | mesher needed |
| Centre lines, junction shapes, bridges | edge/node geometry | baked `ground`/`mark`/`struct`, conformed `hgt` | mesher + terrain |
| Signs | tile list (+ `signs.json.gz` overlay) | generated at load: `Signs::add` `src/render/signs.h:52`, art `src/render/signart.h`, catalogue `web/signs` | list edit |
| Signal heads, pedestrian lights | from nodes/arms/crossings | generated: `render/actors`, `src/world/pedlights.h` | data only |
| Signal programmes | controller record | `SignalSystem` `src/game/game.cpp:352` | data only |
| Street lights, small objects | tile list | generated: `Props::add` `src/render/props.h:47` | list edit |
| Trees | tile sections | generated (instanced) by props; trunks in the collider `game.cpp:862` | list edit |
| Parked cars | tile sections | generated: `src/render/parked.h:32` | list edit |
| Buildings | footprint rings for collisions; walls and roofs only as triangles | **baked** `bldg`; windows are drawn by the facade shader from the wall numbers | mask + regenerate; windows follow the numbers |
| Facade details | triangles only | **baked** `fdet` (`src/render/facadedetail.cpp:47-49`) | regenerate from a facts list (as ts:`tools/mapgen/observed-facades.json`) |
| Terrain, cover | rasters | terrain mesh built at load | raster edit + rebuild one tile's terrain |
| Collision | rings/segments per tile | `SceneryCollider::add/remove` `src/sim/collision.h:41-43`, fed in `Game::onTile` `game.cpp:823` | list edit |
| Rails, stops, lines, timetables | region-wide JSON | `RailNetwork`, `RailTraffic` (`rail.h:297`, `:354`), stop models, boards | rebuild the subsystem |
| Fuel stations, prices | `services.json.gz`, live prices | `render/services`, `fuelprices.h` | data only |
| Road works, demonstrations | nothing stored: hash of road number and date (`src/sim/roadevents.h`) | generated per day | rule modifiers (new) |
| Lessons, set routes, exam | **code**: `LESSONS` `src/game/nav.h:145`, `src/game/routepresets.h`, `src/game/lessonplaces.h` | menus, the lesson runner | registries (new) |
| Practice yard / test place | `map.json` `yard` (`YardJson` `types.h:153`) | laid out by code over the terrain during a lesson (`game/ce`, `render/drillyard`) | data + registry |
| Traffic amount | one global setting (`Settings.traffic` `src/game/settings.h:232`) | the traffic's spawner | area rules (new) |
| Water | a cover class in `cov`; drawn by `src/render/water.h` | generated | raster edit |
| The "reality" layer | nothing in the map: aerial pictures fetched live (`src/reality/aerial.h`); 1.7.7's street-photo view (ts:`src/ui/reality.ts`, `src/reality/providers.ts`, `local.ts`) is not ported | live | not edited – used to compare (4.12) |

### 2.5 Ids – what survives a map rebuild

| Thing | Id in the files | Stable across rebuilds? |
| --- | --- | --- |
| Edge, node, controller | index in the whole map (`World::edges` is `Sparse<Edge>` by that number, `world.h:245`) | **no** – renumbered by every build; `buslines`/`signs.json.gz` name the build they belong to for that reason (`types.h:278-282`) |
| Edge, node | OSM way id / node id `o` (`world.h:109`, `:180`; present in the chunks) | yes, as long as OSM keeps the object; a way is cut into several edges, so an edge is (way, OSM node at a, OSM node at b); the pipeline's own ways have negative ids made from their names (ts:`tools/mapgen/observedroads.ts:41-44`) |
| Building | LoD2 GUID or `w<osm id>` – **in the pipeline only** (ts:`tools/mapgen/observed.ts`), not in the tile | not available at run time; footprint ring is |
| Sign, object, tree, parked car | none | position only |
| Rail piece | index in `rails.json.gz` | no; geometry is |
| Stop place, line | index; name / `ref`, bus lines also the OSM relation (`types.h:297`) | name, ref, relation: mostly |
| Tile, chunk | grid indices in the shared frame | **yes** |

### 2.6 Regions, parts, index files

- `map-assets/regions.json` (original repository, read over raw.githubusercontent): per region id, name, box, the
  path of its `map.json` and the parts that hold its tiles (`src/world/regions.h:10-16`, `:36`).
- `map-assets/index.json`: `{"latest": N, "files": [{"n", "file": "N.tar", "type": "base", "codec", "tiles": [keys]}]}`
  – 406 parts, each a tar of gzipped tiles. The original has three part types (ts:`src/world/tileversions.ts:8-17`):
  `base`, `modified` (a stable patch of rebuilt tiles – **loaded by default, and what an unknown type is read as**,
  `:33-38`), `unstable`. A modified part may also carry map files (`maps`: `w/…json.gz`, the net as a diff –
  ts:`src/world/patchpart.ts:28-40`, `src/world/netdiff.h`). **As built (T1):** the port reads modified parts that a
  map's own `map.json` lists (`"parts"`, `src/world/mappart.h`): the newest of type `modified` by default, `?part=base|N|
  unstable` to choose – the minimal form of the version picker; docs/BAKE.md. (Map packs stay on the list, `docs/STATUS.md`.)
- The port fetches single tiles by byte range out of the parts with its own index, `web/parts/N.json` (918 files)
  and `web/parts/regions.json` for corrections (`src/world/regiontiles.h`, `tools/build-part-index.mjs`,
  `tools/build-region-parts.mjs`).
- The site's own map can be patched after its build: `tiles-patch.tar` + `patch.json`, whose time becomes
  `meta.patched` and part of every tile's address (ts:`tools/fetch-map.ts:16-22`, `types.h:606`).

### 2.7 Correction mechanisms that already exist (the editor must fit them, not replace them)

The original pipeline reads hand-made fact lists at build time – the editor is, in effect, a GUI for them:

| List (ts:`tools/mapgen/…`) | Keyed by | Says |
| --- | --- | --- |
| `observed-roads.json` (`observedroads.ts:1-50`) | OSM way / node id | tag corrections (parking, pavements, kerbs, cycleways, widths, verge, median), shifts of ways and nodes, new ways, removed ways, new areas, splits/merges |
| `observed-buildings.json` (`observed.ts`) | LoD2 GUID / `w<id>` | wall and roof colour, material, roof shape; buildings to add (outline, height, roof flat/gable/hip) and to remove |
| `observed-facades.json` | GUID + wall by its two ground corners | windows, doors, shop fronts, balconies in wall metres |
| `observed-trees.json`, `observed-greenery.json` | coordinates | single trees; woods, groups, rows, hedges by outline and density |

### 2.8 What already follows a changing world

- Network: `MapLoader::listen` (`loader.h:106`); `sim/follow.h` keeps lanes, spawn roads, signal controllers and
  green arrows in step; road events (`game.cpp:463`), build-out collisions (`game.cpp:466`). `World::remove` keeps
  what it took out valid until the next call (`world.h:15-16`, `:286-291`).
  **As built (2.2):** that contract is not enough for edits – the editor takes roads out several times between two
  steps of the simulation (one change of the inspector is two or three `set`s), and whoever kept a lane, a path
  through a junction or a road of the first change pointed into memory given back by the second: the crash of
  `game_roads_test` (3 runs of 4, in `Game::headlights` by the rule monitor's lane; under the test's check first in
  `Cyclists::rightmost`).  Now everybody is told as things go and lets go at once (`world/goneroads.h`): the traffic's
  cars (the path they came by, the lane they move over to, a way back onto their line, the way of a call – an
  emergency vehicle whose way went goes), the cyclists (who rides there goes; the others forget the paths), the
  emergencies, the rule monitor (`RuleMonitor::roadsGone`, as after `placed` when the vehicle was there), through
  `sim/follow.h`; the vehicle that drives itself, the navigation (it looks for its way anew once the new roads are
  in), the HUD's way, the allowed roads, the goal of a placing, through `game/roadsgone.h`.  Tests make what is let
  go of unusable instead of giving it back (`world/gonecheck.h`, `goneUnusable`): a pointer kept is found every
  time (`road_actors_test`, `game_roads_test`).  The traffic round the player is no longer cleared on an edit.
- Tiles: one door, `Game::onTile(tile, loaded)` (`game.cpp:823`) – services, places for cars, the sign overlay, lane
  clearing, props, grass, signs, the collider's discs and rings – for arriving and leaving alike.
- Not following anything: `RailNetwork` (built once from the list), stops/lines/timetable objects, the route graph
  of the whole region (`NetData` is shared and const), `far.bin`.

### 2.9 What exists that the editor reuses

| Need | Exists | Where |
| --- | --- | --- |
| A tap on the world offering actions | the bar with "Teleport here" / "Drive there": tap detection (one finger, short, not a drag), `claimed`, bar following its place | `src/ui/worldtap.h:37-102`, wired `src/game/game_frame.cpp:86-103`, setting `teleportTap` `settings.h:175` |
| Ray pick into the map | `pickMapSpot`: tile meshes by name (`bldg`/`ground`/`mark`/`struct`) or terrain (`rayGround` `src/game/spawnplace.h:170`), returns point + coarse kind | `src/ui/mapreport.h:33-47`, `mapreport.cpp:46-70` |
| A marking mode over the drive | `MapReportPick` (bar, tap, ✕), form with big buttons, list, GeoJSON | `src/ui/mapreport.h:52-130`, `src/game/game_mapreport.cpp` |
| Local store + upload with retry-once ids | `MapReports`, `sendMapReports`, server capability discovery via `GET /api/v1/info` | `src/game/mapreports.h:104-146` |
| Server | accounts/tokens, admin role, images by multipart (25 MB), rate limits, CLI; branch `server/map-reports` adds `POST /api/v1/map-reports` + admin list | ts:`server/PROTOCOL.md`, `server/src/*` |
| Free camera | `FlyCam` with keys, mouse, stick, two-finger lift, pinch for speed | `src/game/flycam.h:35-76`, `game_frame.cpp:105-114` |
| Big map, drawing on it | `BigMap`, layers panel, `matchStroke` (a drawn line laid onto the roads) | `src/ui/bigmap.h`, `src/ui/maplayers.h`, `src/ui/pathdraw.h:88` |
| Aerial photographs | 14 German states' open DOP20 (0.2 m/px) by WMS in the map's frame, Sentinel-2 2016 elsewhere, tile cache, credits, the not-free list | `src/reality/aerial.{h,cpp}`, `docs/AERIAL.md`, `src/ui/bigmap_aerial.cpp` |
| UI layer | `dom::El` – real elements in the browser, an in-memory tree natively that tests click on | `external/progressive-engine/src/platform/dom.h`, `external/progressive-engine/src/platform/native/dom_native.cpp` |
| Sign graphics | 159 SVGs + manifest (title, shape) + drawn signs with values | `web/signs/{svg,manifest.json,signs.json}`, `src/render/signart.h` |
| Containers, codings | `packSections`/`unpackSections`, `CODING_GRID` for rasters | `tilefmt.h:92-116`, `:245`, `:279` |
| Test town, real-map harness | a grid town as `WorldJson`; tests on the real map | `tests/town.h`, `tests/game_realmap.h` |

**Missing and needed** (new platform pieces): saving a file to the user (`plat` has only the clipboard,
`external/progressive-engine/src/platform/plat.h:109`), picking a file, a store for large blobs (localStorage is the only store; patches with
assets do not fit), a model loader (there is none: every model in the game is code), image textures from user files
(`loadImage`/decode exist, `external/progressive-engine/src/platform/canvas.h:61-73`). **In the SDL/Android build the HTML menus are not painted
at all** (`docs/SDL.md` "Not yet") – only the small HUD of `src/ui/sdlhud.cpp`; an editor UI there needs the native
DOM painter first (section 5.9, slice G5).  (2.4, lane n: that painter is built – `external/progressive-engine/src/platform/native/pageview`
paints the whole page with the site's sheets, `docs/SDL.md` "The page without a browser"; `sdlhud` is gone.  2.5, G5:
the editor is offered and used there – 5.9 "As built (G5, 2.5.0)".)

(As built: saving – F2, `plat::saveFile` (2.5, G5: the apps' save dialog, Android's Downloads – `plat::native::saveHook`;
sharing – `plat::shareFile`); picking – S5, `plat::pickFile`, natively also `FS_PICK_FILE` and the SDL
app's system dialog (`plat::native::pickHook`, SDL3 `SDL_ShowOpenFileDialog`; 2.5: Android's documents' picker); the store for large blobs, the model
loader and image textures – B4, 4.11 and 5.4 "As built (B4)".)

---------------------------------------------------------------------------------------------------------------------

## 3. The patch

### 3.1 Document

```jsonc
{
  "fspatch": 1,                              // format version; a game refuses a higher major, ignores unknown fields
  "id": "p-7Kq2mZ9aXb",                      // random, 8–40 of A-Za-z0-9_- (as map reports); the identity for merging/upload
  "title": "Baunatal: Friedrich-Ebert-Allee, pavements",
  "author": "name or ''",  "created": "2026-12-02T18:30:00Z",  "game": "2.2.0",
  "licence": "CC0-1.0",                      // of the edits themselves (open question 5)
  "base": [{ "region": "", "generated": "2026-11-12T…", "patched": "2026-11-19T…" }],   // the builds it was made on
  "box": [minX, minZ, maxX, maxZ],  "tiles": ["343_400", …],  "chunks": ["42_50", …],   // where it acts (for lazy use)
  "needs": ["net", "tile-attr", "regen-road"],     // capabilities the applier must have (older games skip the patch)
  "sources": [{ "id": "s1", "name": "HVBG DOP20 2026", "licence": "§ 24 HVGG", "derive": true }],
  "assets": [{ "id": "a-3f9c…", "kind": "texture|model", "name": "brick_wall_02", "mime": "image/jpeg",
               "bytes": 412345, "sha256": "…", "in": "asset:a-3f9c…" | "url:https://…",
               "licence": { "spdx": "CC0-1.0", "author": "Poly Haven", "source": "https://polyhaven.com/a/brick_wall_02" } }],
  "ops": [ … ]                               // in order; section 3.3
}
```

**Assets as built (B4, `src/patch/assets.h`).** An asset's `id` is `a-` and the first 24 hex digits of the SHA-256
of its bytes (`sha256` has all 64); a document that says another id for a hash is not believed.  Its entry also
has `box` and `tris` (a model's bounds in metres and triangles – every game knows its collision box without reading
the model) or `w`, `h`, `tile` (a picture's pixels and the metres it covers).  `listAssets` (called by `describe`)
writes the list from what the operations use – an object's `a`, a building's `wt` / `rt` – each once, in order, and
adds `assets` to `needs`.  `in` is `asset:<id>` when the licence lets the bytes go with the patch (`licenceProblem`:
a free SPDX id – CC0-1.0, CC-BY(-SA)-3.0/4.0, MIT –, the author where the licence needs one, a source address unless
it is own work), else `url:<its source>` (other players' games fetch it from there, checked by its hash) or
`none` (a grey stand-in of the model's size is drawn).  The bytes are added as sections when the file is made
(`patchFile` → `bundleAssets`): the device keeps them once, apart from its patches.  A file read in (the patch
manager's import, `PatchStore::import`; a patch the map's index lists, `patch::attach`) gives its sections to the
game (`takeAssets`: size and hash checked, a section that is not what its entry says is left out); an imported patch's
assets go into the player's library.  Limits (4.10): a model ≤ 20 000 triangles and 2 MB on a phone (100 000 and 8 MB
on a desktop), a picture ≤ 1024 px (2048) and 4 MB after import; the library's tab "In this patch" warns from 8 MB of
assets and says when a patch exceeds the server's 32 MB.  The bake tool (T1, lane E) has no part reader on this
branch: "assets beside the part" waits for it – the overlay at load is the way assets reach a game now.

**Encodings, and why.**

- `*.fspatch.json`: the document alone, UTF-8, two-space indented, one operation per line where it fits. For patches
  without binary data. Readable in a review, diffable, concatenable by hand, fine in git.
- `*.fspatch`: `"FSB1" | u32 length | JSON document | sections` – the tile container the game and the
  original's tools both read and write already (`tilefmt.h:5-9`). The game writes it without gzip (it has an
  inflater only) and reads it either way; a tool or a server may gzip the file. Sections: `asset:<id>` (bytes), `hgt:<tile>` /
  `cov:<tile>` (rasters, `CODING_GRID`), nothing else. The JSON stays at byte 8 and can be cut out with any tool.
- Not chosen: a binary log (unreadable, hard to merge); a tar or zip (a second container format to carry in C++ and
  WASM for no gain); one JSON with base64 assets (33 % bigger, parsed as one string on a phone); JSON Lines (ops are
  small and the header is needed anyway – but the writer puts one op per line, so line tools still work).

Numbers: every value is in the unit the map's own files use for that member (metres; a sign's `yaw` in radians
as `SignPost::yaw`; limits in km/h) – the patch speaks the map's language and the inspector translates. Places are
written with 2 decimals. A point thing's `y` may be left out of an `add` or a move: the applier then takes the
terrain's height there (the editor writes the height it sees, which on a pavement is a little above the terrain).

A document read by a game keeps every member the game does not know (`PatchDoc::more`, `Op::more`,
`src/patch/format.h`) and writes it back, so an older game does not strip a newer patch.

### 3.2 References

Every operation names its target by a **ref**; a ref carries all it knows:

```jsonc
{ "k": "edge", "n": 124101, "osm": [23456789, 2139918666, 1564084019],   // way, node at a, node at b
  "at": [[x,z],[x,z],[x,z]], "len": 182.4, "cls": 11, "name": "Schulstraße" }
```

Resolution order, per kind:

| Kind `k` | 1 fast (same build) | 2 source id | 3 geometric anchor + fingerprint | Sub-address |
| --- | --- | --- | --- | --- |
| `edge` | `n` if `base` matches the map's `meta.generated` | OSM way + OSM ids of both end nodes; way alone if it gives exactly one edge | the three anchor points (25/50/75 % of the centre line) all within 8 m of one edge, bearing within 20°, length within 25 %, class tier within one step | station as metres **and** fraction; side `L`/`R`; lane index from the right per direction |
| `node` | `n` | OSM node id | nearest junction within 6 m with the same number of arms (±1) | arm by bearing |
| `signal` | `n` | the OSM ids of its junction nodes | controller within 15 m | group by the arm's bearing |
| `crossing`, `calm`, `buildout`, `roadtext` | – | edge ref + station | – | – |
| `sign` | tile + index | – | post within 2 m with the same top plate; else the only post within 5 m; plus optional edge ref + station + side, tried first when the road moved | plate index |
| `object`, `tree`, `parked` | tile + index | – | same kind within 1.5 m (trees 1 m) | – |
| `building` | tile + ring index | the pipeline id once tiles carry it (tile format v3, slice G6) | footprint ring with centroid within 3 m and intersection-over-union ≥ 0.6 (as built: girth within 25 % – 4.8 "baked things") | wall by its two ground corners (as `observed-facades.json`), roof |
| `paint` | – | – | a place and a radius: all the road paint of the tiles within it (4.8 "baked things") | – |
| `rail` | `n` | – | both ends within 3 m and the middle within 2 m | station |
| `stop` | `n` | – | same name and kind within 60 m | pole / platform by position |
| `line`, `busline` | `n` | bus: OSM relation | `ref` + `from` + `to` | stop by its place in the line |
| `service` | `n` | – | same kind within 40 m | pump roof, price sign |
| `tile`, `chunk`, areas | grid indices / polygons in world metres | always valid | – | cell |
| anything a patch created | `"p": "<patch id>:<local number>"` | always valid; other patches may refer to it | – | – |

A tree a patch plants is drawn **before** the tile's own (`render/props.cpp`, by `treeIds`): on the lower graphics
levels, and far away, only the first share of a tile's trees – shuffled once – is drawn, and a tree somebody planted
on purpose is to be among them.

A **point thing moved into another tile** is written by the editor as `del` + `add` (a `set` that leaves the tile is
reported as unsupported): each tile is patched by itself as it loads, and the tile it arrives in does not have the
record. Signs the game adds itself from `signs.json.gz` (`extrasigns`) are put into the tile's list **before** the
operations are applied (`PatchSet::gameSigns`, set by the game): a post the file adds has `ed` = 1 000 000 + its place
in the file's list for that tile (`ED_EXTRA_SIGN`) and is changed, moved or deleted like any other; a post of the tile
whose plates the file replaces (`r`) has those plates when a patch looks at it, so an edit of them holds. (Before S1
the game merged them after the patches, in `Game::onTile`, and such an edit was overridden at every load.) The game
stands the added posts on the ground in `onTile` (`ExtraSigns::stand`), when there is a ground.

At run time every sign, object, tree and parked car carries what it is for the editor (`SignPost::ed`,
`TileObject::ed`, `UnpackedTile::treeIds`, `UnpackedTile::carIds`, `src/world/tilefmt.h`): its place in the tile's own list (the fast key `n`), or −2 and
below for a thing a patch made (`PatchSet::madeBy` gives its `p`).

Rules: (1) a ref that resolves by step 3 is rewritten with the new `n`/ids when the patch is next saved by an editor
or `patchtool refresh`; (2) two candidates equally good → orphan, not a guess; (3) the applier returns a report per
patch: applied / no-op / orphaned / conflicting operations with reasons – shown in the patch manager and printed by
the tools; (4) orphans stay in the document untouched.

### 3.3 Operations

Five generic verbs plus a few structural ones. Every op has `"op"`, a target `"t"` (a ref) where it has one, an
optional `"id"` (unique in the patch, needed to be referred to), `"note"`, `"src"` (a source id).

| Op | Meaning | Example |
| --- | --- | --- |
| `set` | attributes of one thing; each key has the new value and, as `was`, the value seen when editing | `{"op":"set","t":{edge},"v":{"mf":30,"z":30},"was":{"mf":50,"z":0}}` |
| `geom` | replace the geometry of one thing (centre line, footprint, rail path, area outline); `was` is a hash of the old one | `{"op":"geom","t":{edge},"p":[x,y,z,…],"was":"h:9a1f…"}` |
| `add` | a new thing of a kind with all its attributes; gets the id `p:<patch>:<n>` | `{"op":"add","id":"17","k":"sign","v":{"x":…,"z":…,"yaw":90,"s":["274-30","1040-30:22:00-06:00"]}}` |
| `del` | the thing is gone (and what hangs on it: a road's crossings, a stop's poles unless `keep`) | `{"op":"del","t":{sign}}` |
| `hide` | editor state only ("delete for now"): not applied by games, kept so that a session can be resumed | `{"op":"hide","t":{building}}` |
| `split`, `join` | cut an edge at a station into two (a new node), or make two edges at a plain joint one | `{"op":"split","t":{edge},"s":64.2,"id":"18"}` |
| `weld`, `unweld` | make two nodes one junction / detach an arm into a node of its own (`unweld`: named, not applied by 2.x – reported as such, 5.11) | |
| `area` | a polygon (or a list of tile cells) with a rule, applied to whatever lies in it – now and after a rebuild | `{"op":"area","id":"20","p":[[x,z],…],"rule":{"zone":30}}` |
| `raster` | cells of a tile's height raster: the change of a rectangle of its grid in centimetres, `CODING_GRID`, base64 in `d` – in the container the section `hgt:<tile>:<n>` named by `in` (as built R5: 5.8; the cover is changed by `area` rules, S7) | `{"op":"raster","t":{"k":"tile","tile":"343_400"},"k":"hgt","v":{"i":12,"j":40,"w":9,"h":7,"d":"…"}}` |
| `rule` | a world-wide or map-wide parameter (built in N7: 5.8 "World-wide rules") | `{"op":"rule","id":"4","k":"gen.verge","v":0.6,"in":{"urban":1}}` |
| `content` | game content: a lesson, a route, a test place, an event rule, a price, a note | `{"op":"content","k":"route","id":"21","v":{…}}` |
| `fill` | (2.6.0, lane g: 5.8.2) many things from one record: models drawn at random from a set and put down in a volume – expanded by the applier, the same things in every game | `{"op":"fill","id":"9","k":"object","p":[x,z,…],"v":{"set":[{"a":"a-…","w":2,"b":[…]}],"n":40,"seed":7,"on":"stack",…}}` |

Kinds for `add`/`set`/`del`: `edge node signal crossing calm buildout roadtext sign object tree trees(bulk) parked car
building wall(facade facts) collider rail stop line busline service` and the content kinds `note lesson route yard
event price works` (built: `note`, `price`, `route`, `works` – 5.7, 5.8 "as built"; each is named, to be deleted or
written anew, by the patch that made it: `{"k":"price","p":"<patch id>:<its id>"}`). Attribute names are the files' own (`mf`, `sl`, `xl.p` …) – the patch speaks the map's language, the
inspector translates. `area` rules: `zone` (30/20/10/7/5 → edges' `z` + limits), `urban` (flag), `lit`, `access`
(`ac`, or by vehicle kind: `no: ["hgv","bus","motor"]`), `peds: 0`, `traffic` (0…2 × the setting), `event`
(`{"kind":"lightsOut","rate":3}` / `roadworks` / `demo`, rate 0 = never), `cover` (`forest`, `meadow`, `paved`,
`none` = remove grass), `trees` (`{"density":"dense|medium|sparse","leaf":"broad|conifer|mixed","seed":7}` – filled
by the applier exactly as ts:`tools/mapgen/greenery.ts` fills observed woods, so it is reproducible).

**Views, camera paths, scenes (2.6.0, lane c).** Three more kinds of `content`, which no game applies – they are the
editor's and the movie renderer's, and travel in the patch so that whoever opens it stands where its author stood:
`view` ({id, name, n, mode, x, y, z, yaw, pitch, fov, dist, hour} – `editor/tools/views.h`), `campath` ({id, name, ease,
look: {k, x, y, z}, keys: [{t, x, y, z, yaw, pitch, fov, view}]} – `campath.h`) and `scene` ({id, name, start: {x, z,
yaw}, hour, weather, w, h, fps, steps: [{k, t, d, ref, mode, text, sub, x, z, n}]} – `scene.h`).  Each has an id of its
own (`v-…`, `c-…`, `s-…`) that survives being written anew (a scene names its views and paths by it); of two with
one id the later holds; a `del` with `{"k":"view|campath|scene","p":"<patch>:<op id>"}` takes one away.  The applier
marks them applied and does nothing else (`patch/apply.cpp`, the block of lane c); the bake leaves them in the rest
patch (`notBaked`).  A scene for the movie tool is a document of its own, cut out of the patch with what it uses:
`{"fsscene": 1, "scene": {…}, "views": […], "paths": […]}` (`sceneDocument`; the panel's "Export").

**Single bits of a flag member** (built in S2): a key `"<member>&<bit>"` – `"f&256"` (built-up), `"f&16"` (lit),
`"no&1"` (closed) – sets (1) or clears (0) that one bit of a whole-number member and leaves the others as the map has
them; `was` holds the bit's old value under the same key (`patch/apply.cpp` `setMembers`).  A patch therefore never
writes a whole flag word, and a rebuilt map that gained another flag keeps it.

**Who may not use a road** (new member `no` of a road's record, built in S2; the map's build writes none):
bits 1 closed to everything that drives · 2 no motor vehicles · 4 no lorries · 8 no buses · 16 no bicycles ·
32 nobody on foot (`NoUse`, `src/world/types.h`).  The lanes (`LaneGraph::drivable`, `route`), the traffic, the
cyclists, the people on foot (no pavement of such a road is walked on), the rule monitor (the fault of Zeichen 250)
and both route planners read it.

**The network's structure (as built, R2 – `src/patch/netops.{h,cpp}`).**  On roads and junctions the applier does:

| Op | Written as | Does |
| --- | --- | --- |
| `del` | `{"op":"del","t":{edge}}` | the road goes; its arms go from its junctions (a junction left with none goes too); turns forbidden into it are none any more |
| `geom` | `{"op":"geom","t":{edge},"p":[x,y,z,…],"was":"h:…"}` | another centre line; its first and last place stay at its junctions whatever the list says (a junction is moved by itself); `was` is `netLineHash` of the line seen – another one now: applied, reported as a conflict |
| `set` of a node's `x`, `z` (`y`) | as any `set` | the junction moves; the ends of its roads go with it – also in a chunk that holds only a road to it |
| `split` | `{"op":"split","id":"7","t":{edge},"v":{"s":64.2}}` | cut `s` metres from its start: the road keeps the part up to there, a new road (`{"k":"edge","p":"<patch>:7"}`) is the rest, a new junction (`{"k":"node","p":"<patch>:7"}`) lies between; what is on the road (crossings, calming, build-outs, texts, zigzags) goes with the part it lies on |
| `join` | `{"op":"join","t":{node}}` | the two roads of a junction with two arms become one – the one of the lower number stays, the other and the junction go |
| `weld` | `{"op":"weld","t":{node},"v":{"into":{node with "at"}}}` | the junction is made one with `into`: its roads end there, a road between the two goes |
| `add` of kind `edge` | `{"op":"add","k":"edge","id":"9","v":{record members…,"p":[…],"a":{node}|null,"b":…}}` | a new road (`p:<patch>:9`) along `p` as written (the editor puts its ends on its junctions – a chunk without a junction's record has to make the same road); an end without a junction gets a new one (`p:<patch>:9.a`, `….b`) |

New roads and junctions get the numbers after the map's own (`map.json` `edges`, `nodes` → `MapLoader::mapEdges`,
`PatchSet::firstEdge`), in the order of the operations of all patches in use – the same in every chunk; a patch names
them by `p` (a ref by its number holds only as long as the patches before it are the same).  A junction whose roads
changed gets its arms in their order round it again (`armAngle` of `roads.ts`), who gives way to whom (the map's
build's rules of `control.ts` step 2, without the signs OpenStreetMap maps; a junction with lights keeps its
programme, a road added there gives way) and where the roads end and how round the corners are (`computeAllCuts` on
a small world of the junction and its roads).  **Chunks:** a junction is in the chunk its place lies in, a road in
the chunk of each of its ends, and every chunk is patched by itself; so each operation does in a chunk what the
chunk's records and the operation's own data allow, what lands outside the chunk is left out at the end, and what
would need another chunk's records is refused – by places alone, so alike in every chunk: a cut where neither end's
chunk is, a join over a junction whose neighbours lie in other chunks, junctions welded across a chunk's edge, a
junction moved into another chunk (`road_structure_test` lays the test town across two chunks).  Where a changed
junction's road reaches into another chunk, that chunk keeps the road's old cut at the junction until the road is
read from the junction's own chunk (the first chunk read gives the world its road – a seam of centimetres at most).
`PatchSet::netGone` keeps the records of the roads taken away (what the tiles show of them is masked:
`RoadRegen::gone`), `netBase` those of every road a structural change touched.  Compaction never folds an operation
on the network into one before a structural change (a road's change after a cut is of its first part only).

**Compaction.** The editor's session log holds every step (for undo). On save it is normalised: consecutive `set`s
of the same key on the same thing fold into one (keeping the first `was`), a `geom` replaces earlier `geom`s of the
same thing, `add` followed by `set`/`geom` folds into the `add`, `add` + `del` of the same thing vanish. The result
is the smallest list with the same effect – the file a reviewer reads.

### 3.4 Conflicts (two patches, or a patch and a rebuilt map)

Patches apply in the order the index lists them; inside a patch in file order. The unit of conflict is
(thing, attribute key) for `set`, the thing for `geom`/`del`/structure, the cell for `raster`.

| Case | Result | Reported as |
| --- | --- | --- |
| current value = `was` | apply | applied |
| current value = new value (OSM or an earlier patch already did it) | nothing | **obsolete** – the admin may prune it |
| current value differs from both | apply (the later, deliberate edit wins) | **conflict** with both values |
| `set`/`geom` on a thing a previous op deleted | skip | orphaned (deleted by `<patch>`) |
| `del` on a thing changed by an earlier patch | delete | conflict (note) |
| `geom` when the `was` hash differs | apply if the old geometry is within 3 m of the remembered one (Hausdorff), else skip | conflict / orphaned |
| two `split`s of one edge | both, by station in metres from the same end, re-based after the first | applied |
| `raster` on cells another patch changed | deltas add for heights, the later wins for cover | conflict (cells) |
| same asset id | identical by hash – stored once | – |

`patchtool merge a b … -o c` writes one compacted document (new id, `"merged": [ids]`); `patchtool check --map DIR`
prints the report without changing anything; the patch manager in the game shows the same report with "open in the
editor at this place" per line. Nothing is ever resolved silently.

### 3.5 How a patch is applied

```
                 map files (w/ chunks, tiles, rails, stops, …)        patches (ordered)
                              │                                            │
                              ▼                                            ▼
   LOAD-TIME OVERLAY   MapLoader ──chunk──▶ applyNet(chunk, ops) ──▶ World::add ──▶ listeners (lanes, signals, …)
   (every game)        TileManager ─tile──▶ applyTile(tile, ops) ──▶ build ──▶ Game::onTile ──▶ props, signs, collider
                       region files ──────▶ applyRegion(rails/stops/lines/services, ops)
                       registries ◀──────── content ops (lessons, routes, rules, events, prices, notes)

   LIVE (editor)       op ──▶ dirty set (things, tiles, chunks) ──▶ the same three functions on the dirty part only
                              ──▶ World::replace / tile re-announce / regen jobs (section 4.9)

   BAKE (native tool)  for every chunk and tile a patch touches: read, apply, regenerate, write
                       ──▶ a "modified" part: tar of tiles + manifest.json {type, tiles, maps}  (patchpart.ts:11-40)
   EXPORT (tool)       ops ──▶ observed-roads/-buildings/-facades/-trees/-greenery.json ──▶ the next full map build
```

Which path each kind of edit takes:

| Edits | Overlay at load | Bake | Pipeline export |
| --- | --- | --- | --- |
| Signs, small objects, trees (also bulk/forest), parked and placed cars, notes | yes, cheap (lists) | yes | trees, woods, hedges (`observed-trees`, `-greenery`); signs → `signs.json.gz` posts with `r` |
| Edge/node attributes without mesh effect (limits, zone, access, urban, lit, names, bans, roles), signal programmes, area rules | yes, cheap | yes (chunks, net diff – `netdiff.h` – when the structure is unchanged) | tags by way id (`observed-roads` `tags`) where OSM has a tag for it |
| Cross-section, markings, crossings, pavements, parking, medians | yes – needs `regen-road`; cost per tile at load (budget in 4.10) | **recommended** for anything public | tags by way id (`parking:*`, `sidewalk:*`, `kerb`, `cycleway:*`, `width`, `verge:*`, `median:contents`) |
| Centre lines, new/removed roads, junctions, bridges, tunnels | yes – `regen-road` + terrain; heavier | recommended | `shift`, `nodes`, `newWays`, `remove`, `split`, `merge` |
| Buildings: delete/hide | yes (triangle mask) | yes | `remove` |
| Buildings: move, scale, new, roof, colours, facade details | yes – needs `regen-bldg` | recommended | `add`/`remove`, colours, roof shape, `observed-facades` |
| Terrain, cover | yes (raster sections) | yes | no (the pipeline has no such list yet; proposed as `observed-terrain.json`, slice N6) |
| Rails, stops, lines | yes (region files patched at load) | yes | new ways / removed ways for tracks; the rest stays a patch |
| Imported models/textures | yes (assets in the patch) | yes (assets beside the part) | no |
| Lessons, routes, test places, events, prices, world rules for the game | yes – **overlay is their only home** | copied into the part's `content.json` | world rules of the generators → pipeline constants |

**As built (T1, stage 1 – `src/editor/bake.{h,cpp}`, `tools/dev/fs_bake.cpp`, docs/BAKE.md):** the bake opens the map
headless as the game does (`BakeWorld`: loader + `applyNet`, tile manager + `applyTile`, the editor's core for
`RoadRegen` and `maskBaked`) with only the patches it is given, loads the network and the tiles round them one by one and
writes what the game then has: the chunks `applyNet` changed, each changed tile with its lists, the masked index of its
meshes and the meshes made anew appended (a parking area's paint into the paint), the collision rings without deleted
buildings, the cars' walls, the rasters; the planner's values of the changed roads as a net diff; in the manifest
(`"bake"`) the roads changed and gone, the counts of roads and junctions with the part, the patches it holds. Operations
the stage cannot bake – buildings with facade details, imported pictures or a collision switch (2.4.0 bakes the
other changed and new buildings: docs/BAKE.md), collision shapes and switches, rails, stops, lines (N6 bakes
them: below), services, the far view, content, world rules, `hide`, areas' rules asked by place, and whatever the applier did not apply – stay in
an overlay patch `<id>-rest` beside the part. Every bake is proven before it is written: the map with the patches as the
overlay and the map with the part (and the rest) are compared (`proveBake`). Not as designed: content ops are not copied
into a `content.json` of the part – they stay in the rest patch, their only home.

**As built (N6, 2.4.0, lane k – `src/editor/bake.cpp`, `src/editor/observed.{h,cpp}`, `src/render/tiles{,_patch}.cpp`,
`tools/dev/patchtool.cpp`; tests `bake_stage2_test`, `bake_buildings_test`, `observed_export_test`):**
- *Buildings, whole:* facade details (the tile's `fdet_pos/_idx/_a8`: the map's own as masked, those made anew
  appended – the game draws them now, see 4.8 "Buildings made anew"), imported pictures (sections `skin_pos` i16,
  `skin_uv` f32, `skin_idx` u32, `skin_run` u32 – first index and count per asset – and the header's `skins`, the asset
  ids; the assets beside the tiles in the part as lane G's B4 puts them; `TileManager::addSkins` draws them among the
  tile's own meshes, masked like the buildings when a later patch changes the house) and the collision switch (the
  outline stays in the collision rings with every side skipped in `collSkip` – the baked tile still knows the house by
  it; in a tile without `clr` the outline goes, as the game reads no skipped sides there).  A building with a picture
  whose asset the patch does not carry (not free, an address only) stays whole in the rest patch.
- *The far view:* the points of far.bin.gz within half a cell of the tiles the part writes are worked out anew from
  them as tools/build-far.ts works them out (heights, cover, how tall the buildings are – only the corners the masked
  index still draws), with the map's base and step, and the part holds the new far.bin.gz (`FarWork`, `packFar`).  The
  proof compares them with the same points worked out from the tiles as the game has them with the patches as overlay.
- *The proof* covers the tile's own details, the pictures and the collision rings by the sides that are in the way.
- *Export* (`patchtool to-observed [--map DIR] FILE… [-o DIR]`, `ed::toObserved`): roads' attributes as OSM tags by
  way (name, ref, maxspeed, zone:maxspeed, lanes, width, motor_vehicle, access/hgv/bus/bicycle/foot = no, lit),
  junctions moved (`nodes`), trees put in, houses new and made anew (`add`, the editor's roof forms as the list's
  nearest with `roofForm` beside it) and the map's houses changed or deleted (`removeAt`: a place in the outline –
  the tiles do not know the models' identifiers), the new houses' walls (`observed-facades`, by the add's id, as
  `wallLayout` lays them out), the ground's changes (`observed-terrain.json`: `changes` – `at` [x, z] of the first
  point, `step`, `w`, `h`, `cm` row by row).  Merged into the lists in the folder given (a way's tags member by member,
  an entry of the same id replaced).  Left, with the reason: the network's structure, a direction's limit or lanes
  (the way's direction is not known), signs, objects, cars, signals, cross-sections, areas, trees taken away,
  pictures, content.  The original's pipeline reads `observed-terrain.json` and `removeAt` on its branch
  `observed-terrain` (drivesim-org/driving-simulator.ts – tools/mapgen/observedterrain.ts).
- *Rails, stops, lines* (2.4.0, lane k2 – on lane t's N3/N4; tests `bake_stage2_test`, `bake_realmap_test`,
  `game_rails_test`, `observed_export_test`): the bake opens the region's `rails.json.gz`, `stops.json.gz`,
  `lines.json.gz`, `timetable.json.gz` as the game does (with the part it bakes over: `BakeWorld::readTransit`) and
  makes of them what the game makes with the patches (`patch::applyTransit`); each that differs goes into the part
  under its own name – the game reads it from there as any map file, with nothing to apply.  The tracks' picture
  (`BakeWorld::drawTransit`: lane t's `RailPicture` over the bake's tile manager, the ground under the piers read from
  the tiles first) is baked as the overlays are: the overlay "rails" appended to the tile's `struct`, the map's rails
  that went masked out of its index (`maskAlso`).  The bake looks at the tiles of every track drawn anew or taken
  away (`BakeResult::box`).  The rest patch names tracks by their ends and middle (the part numbers them anew); stop
  places and lines keep their numbers.  The proof compares every entry of the four files as the game builds from them
  (`WorldShot::transit`) besides the tiles.  The export: a new track is a new way of the railway in
  `observed-roads.json` `newWays` (`railway`, `electrified`, `connect` – the build's `observedroads.ts` joins its ends to
  the railway they meet, where `rails.ts` cuts the tracks: the switch), a cut says nothing more; left: a track of the
  map changed or taken away (the tracks' files do not know its OpenStreetMap way), a track on a bridge of its own,
  stops and lines (the build reads them from OpenStreetMap's data directly).  Not baked: a deleted track's ballast in
  the ground's cover (it stays until the map's next build), `busline` (2.5.0: the editor makes bus lines – applied by
  every game, 5.8 "as built (2.5.0, lane z)" –, but the bake leaves them in the rest).

A game applies an op only if it has the capability the patch names in `needs`; a 2.2.0 game meeting a patch with
`regen-road` applies the data part (physics, traffic and rules follow the new road) and leaves the picture – and says
so in the patch manager. That is acceptable for one's own work in progress, not for a public map: hence "bake
recommended".

### 3.6 The index entries (how the admin applies a patch)

**A map's own index** – `map.json` gains one optional field; the loader reads it in `MapLoader::open`:

```jsonc
"patches": [
  { "file": "patches/p-7kq2mz9axb.fspatch.json", "id": "p-7kq2mz9axb", "bytes": 48213,
    "box": [286, -400, 1286, 673], "needs": ["net", "tile-attr"], "title": "…", "on": true }
]
```

One line per patch, in apply order (`MapPatchJson`, `src/world/types.h`); `"on": false` keeps it listed but unused.
Patches are fetched like any other map file, through `MapFiles` (`MapLoader::file`), when the map is opened
(`patch::attach`, `src/patch/attach.h`) – all that are `on`; one that is missing or broken is left out with a
warning. (Fetching a patch only when the player comes near its `box`, and a hash in the entry, wait until patches
get large.) The tiles and chunks themselves do not change, so their addresses stay as they are. A map in one
piece (`world.json`, test maps) may carry the list too, but its network is not patched at load yet.

**Regions of map-assets** – a region's entry in `regions.json` takes the same optional `"patches": [...]`
(`Region::patches`, `src/world/regions.h`; the game puts them behind those of the region's own `map.json`). The
files lie in the region's folder and are named relative to it, exactly as in a map folder
(`regions/<id>/patches/p-….fspatch.json` → `"file": "patches/p-….fspatch.json"`), so one reader serves both; an
entry whose file would lead out of the folder is ignored. Listing them in `regions.json` rather than in the
region's `map.json` keeps the list out of a file that every rebuild of the region writes anew.

**Applying a patch is one command** (`tools/dev/patchtool.cpp`; `WHERE` is `--map DIR` for a map folder, or
`--assets DIR --region ID` for a region of map-assets, `DIR` being the folder that holds `regions.json`):

```
tools/t.sh patchtool apply --map /srv/site/map  bea.fspatch.json            # the site's own map
tools/t.sh patchtool apply --assets ~/driving-simulator/map-assets --region kassel  bea.fspatch.json
```

`apply` prints what the applier does with every operation on that map (the report of 3.2) and – only if nothing is
orphaned or unsupported – copies the file to `<map folder>/patches/` and writes the entry (one of the same id is
replaced in its place); `--force` lists it all the same. Then commit / publish the map as maps are published. The
steps by themselves: `patchtool check WHERE file…` (the report alone, exit 1 when an operation is orphaned or
unsupported; of a region only the road network can be checked – its tiles lie in the parts), `patchtool add WHERE
file`, `patchtool remove WHERE <id>` (the file stays), `patchtool list WHERE`. `patchtool merge a b … -o c [--title
…]` makes one compacted patch of several, in the order given (a new id, `"merged": [ids]`, authors and bases joined;
the things each one added keep names of their own – `m1-a3` – and whoever refers to them, in any of the patches,
follows; `patch::mergePatches`, `src/patch/refresh.h` – the same function merges in the game's patch manager).
`patchtool refresh WHERE file [-o OUT]` brings a patch up to the map's build after a rebuild: it is applied as
`check` applies it, the applier tells what each operation's target turned out to be (`resolvedHook`), and every
target that was found – by its source ids or by where it is – gets the ref this build has for it (number, OSM
ids, anchors, length), the patch naming this build as its base (`refreshRefs`); a target that was not found keeps
its ref and is reported as orphaned (exit 1), a thing a patch made is named by the patch and needs nothing. Of a
region of map-assets only the refs into the road network are refreshed (its tiles lie in the parts). `check`,
`apply` and `refresh` also print what a patch says it was **traced from** (`sources`: name, licence, whether map
data may be derived – 4.12). The global `index.json` `files` list is **not** used
for editor patches: 1.7.7 reads an unknown part type as a `modified` tar (ts:`tileversions.ts:33-38`) and would try to unpack a
patch as tiles. Baked results, in contrast, go exactly there as ordinary `modified` parts – which is what that list
is for – once the port reads modified parts (slice N6 brings that with the bake tool). **As built (T1):** a map folder
lists its parts in its own `map.json` (`"parts"`, the shape of an `index.json` entry); `fs_bake` writes the part and
the entry, and the operations it cannot bake as an overlay patch listed beside it (docs/BAKE.md).

**The player's own patches** need no admin: patches kept on the device (4.11) are applied after the map's own, for
that player only, switched by the setting "Use my edits when I play" (on).

### 3.7 Download, save, upload

- **Finish in the editor** ("Done"): the session is compacted and stored on the device, then, by the settings:
  - *browser*: the file is downloaded like any file of a web site (`plat::saveFile(name, mime, bytes)` – new: a Blob
    and a link with `download`); name `fahrsim-<region>-<yyyymmdd>-<title>.fspatch` (`.json` when it has no binary);
  - *native / SDL*: written to the user's documents folder (SDL's save dialog where there is one);
  - *Android*: written to the app's shared files folder and offered to the system's share sheet;
  - *server*: if one is set (`Settings.server`) and its `/api/v1/info` lists `patches`, the patch is uploaded and
    marked as sent (`patch::sendPatch`, `src/patch/store_upload.h`: multipart `meta` + `file`, the file byte for
    byte what the device keeps, the account's token if there is one). The server keeps a patch sent again once,
    so a sending whose answer was lost is simply sent again; a patch changed after it was sent is "not sent"
    again and goes up as a new revision. Before the first sending the player agrees once to the licence of the
    edits (CC0 1.0 – said in the "Done" question, or asked by the manager's "Send").
- **Settings**: `editor` on/off (default **on** – the "Edit" offer on a tap; in the game's settings); and, set in
  the patch manager (below) and kept with the game's settings: `editorSave` `download+server` (default) |
  `download` | `server` | `ask` (the "Done" question has a switch for each way) | `device` (keep only);
  `editorUseMine` (apply my finished patches while playing, on – the work in progress is seen in any case);
  `editorAuthor` (a name put into patches, default empty); `editorLicenceOk` (the remembered consent).
  `editorAerial` comes with S6.
- **The patch manager** (bar → "More" → "My patches"; `src/ui/editor/patches.{h,cpp}`, the editor's side in
  `src/editor/patches.cpp`): the patches on the device, newest first – name, number of changes, day, whether it is
  for another map, sent / the server's word on it (waiting for review, accepted, rejected, part of the map now).
  Per patch: a switch (applies or not – the world follows at once), **Go on editing** (the patch becomes the
  session again: its operations as one step, new things get ids it does not have yet, "Done" keeps it under the
  same id; only while no other work is in progress), **Rename**, **Download** (the file again), **Send**,
  **Delete** (asked first), and **Report**: what the applier said – sums as chips (applied, already on the map,
  conflicts, target not found, not possible yet, not loaded here) and one line per operation that was not simply
  applied, with **Go there**. **Merge patches** (two or more of this map kept): every card gets one switch
  "Take this one", "Merge the chosen (n)" makes one compacted patch of them – in the order they were made, under a
  new id, its title the titles joined – which takes their place on the device and in the world
  (`Editor::mergePatches`); the patches merged are gone from the device (their ids are kept in `merged`). **Import a file** (`plat::pickFile`: JSON text or container, gzipped or not) keeps a
  patch from somewhere else and applies it if it is of this map. The applier's reasons (`OpReport::why`) are
  English text for tools; the manager shows the state in the player's language.
- **Server** (original repository, `server/`, on the model of `server/map-reports`; capability `patches`):

  | Endpoint | Who | What |
  | --- | --- | --- |
  | `POST /api/v1/patches` (multipart: `meta` JSON `{id, title, region, box, game, ops: n, licence}` + `file`) | anyone, token recorded if sent | 201 `{"patch": {…}}`; the same `id` with the same hash again → 200 (kept once); the same `id` with another hash → a new **revision** of it by the same uploader, 409 `id_taken` for anybody else |
  | `GET /api/v1/patches?mine=1` | account | own uploads and their state |
  | `GET /api/v1/patches?region=&state=new\|accepted\|rejected\|applied&bbox=&limit=` | admin | list, newest first, with `total` |
  | `GET /api/v1/patches/<id>` · `/file` · `/report?map=<generated>` | admin (owner: own) | meta · bytes · the applier's report stored by the CLI |
  | `PATCH /api/v1/patches/<id>` `{"state", "note"}` · `DELETE` | admin | review |
  | `GET /api/v1/patches/applied?region=` | anyone | ids, titles, authors (and, since G4, `accountName`) of applied patches (for credits and for the game to mark "applied – you may delete your copy") |

  Limits (in `info.limits`): `patchBytes` 33 554 432 (32 MB), `patchOps` 50 000, per hour and account or IP
  `FAHRSIM_PATCHES_PER_HOUR` (default 20), total store `FAHRSIM_PATCH_STORE_BYTES` (default 5 GB → 503
  `patches_full`). The server validates the container, the JSON against the format's schema, the declared size and
  hash, that every asset has a licence entry, and strips nothing. CLI: `patches`, `patches get <id> -o file`,
  `patches state <id> accepted`, `patches report <id> <map> [file]`, `patches delete <id>`. The admin's path from
  there: `patches get` → `patchtool apply WHERE file` (3.6; overlay) or `fs-bake` (part) → commit/publish as maps
  are published today → `patches state <id> applied`.

  As built (branch `server/patches` of the original repository, on `server/map-reports`; `server/src/patches.ts`,
  `server/PROTOCOL.md` "Patches of the world editor", `server/tests/patches.test.ts`): the table above, with these
  particulars – a revision is taken only from the *account* that sent the patch (a patch sent without an account
  cannot be revised: 409 `id_taken`); a revision replaces the file, counts `revision` up and puts the state back to
  `new`; `meta.licence` must be one of `info.patchLicences` (`FAHRSIM_PATCH_LICENCES`, default `CC0-1.0`; else 422
  `licence_required`); the file is served as it came (`application/octet-stream`); the applier's report is put
  with `PUT /api/v1/patches/<id>/report?map=` (admin) or the CLI and dropped when a new revision arrives;
  `/patches/applied` lists the patches in state `applied`. The game reads the states of its sent patches – with an
  account `?mine=1`, and `/patches/applied` without one – whenever the editor or the patch manager is opened
  (`patch::refreshPatchStates`; nothing is asked while no patch was sent): a card says "waiting for review" /
  "accepted" / "rejected" / "part of the map now", and under the last "You may delete your copy".

  **As built (G4, 2.5.0): the server workflow in the game.** *The review queue* – the admin panel ("Account /
  server" → "Admin", for a server whose `info` lists `patches`) has **Review the patches** (`ui/patchqueue.{h,cpp}`;
  the requests in `net/patchreview.{h,cpp}` through the game's one `ServerClient`): tabs by state (waiting, accepted,
  rejected, part of the map – the open one with how many it lists), a card per patch (title; who sent it – the patch's
  author, else the account, else "guest"; region; changes; day; version when revised; the admin's note) with
  **Look on the map** (the file is fetched and `OnlineHost::reviewPatch` – `Game::reviewPatch`, `game_editor.cpp` –
  goes on with the drive from the pause menu, opens the editor where the patch's `box` is, imports the patch as a
  *review copy* – `StoredPatch::review`, shown in "My patches" as "from the review queue", never sent from there –
  and opens the patch manager with the applier's report of it on this map; another map, no map or no editor now:
  a line says why), **Report** (`GET …/report` – the text `patchtool` stored, with the map's build and day; or "none
  stored yet"), **Download** (`fahrsim-<region>-<id>.fspatch[.json]`), **Accept** / **Reject** / **Part of the map
  now** with a note to the player (≤ 1000 characters; a decided patch's review copy is deleted – `reviewDone`),
  **Delete** (asked first). **Merge**: in the accepted tab every card has "Choose for merging"; "Merge the chosen
  into one file (n)" fetches them and saves one patch (`patch::mergePatches`, as `patchtool merge` does) for
  `patchtool apply` – the hint says the path: apply, publish the map, then mark them "part of the map". *The
  player's side* – `refreshPatchStates` also takes the admin's note from `?mine=1` (`StoredPatch::note`, kept on
  the device); a card of "My patches" shows "The server's note: …". *Credits* – `GET /patches/applied?region=` now
  carries `accountName` (branch `server/patches`, PROTOCOL.md); "About" lists under "Map changes by players" who
  changed what of the open map (`patch::appliedPatches`, `patch::credits`: the patch's author, else the account
  that sent it; most first; patches without a name last), filled when the server answers (`Hud::aboutCredits`).
  Not built: ~~the game storing the applier's report on the server (`PUT …/report` stays the CLI's), a bbox filter
  of the queue~~ (2.6.0, lane x: below), the queue listing a revision's earlier files (the server keeps only the
  newest – it would have to keep them first; the server branch was not changed in 2.6.0 – what it would have to offer:
  the PROTOCOL wish below).
  **PROTOCOL wish (2.6.0, lane x) – earlier revisions in the queue.** For the review queue to list and open a patch's
  earlier revisions the server (branch `server/patches`, PROTOCOL.md) would have to: (1) on `PUT /api/v1/patches/{id}`
  of a patch it has, keep the file it had as a revision instead of overwriting it – numbered from 1, with when it came,
  its sha256, its size, its number of operations and the state and note it had; (2) list them:
  `GET /api/v1/patches/{id}/revisions` → `{"revisions": [{"rev": 1, "received": "…", "sha256": "…", "bytes": n,
  "ops": n, "state": "rejected", "note": "…"}, …]}` (newest last; the queue's own entry stays the newest);
  (3) hand one out: `GET /api/v1/patches/{id}/revisions/{rev}` → the file as it was sent (`application/json` or
  gzip, as stored); (4) let an admin take one away: `DELETE /api/v1/patches/{id}/revisions/{rev}`; (5) say in
  `GET /api/v1/capabilities` (`"revisions": true`) that it can. The game would then show in a queue card "Earlier:
  n" with each revision's date and state, "Look at it on the map" (applied instead of the newest, as a review patch)
  and "Differences" (`patchtool diff` of the two files). Nothing of it is built on either side.
  **As built (2.6.0, lane x; `net_patches_test`, CI "Real server (patches)"):** a patch of the queue that is applied
  in this game – the admin looked at it on the map – has **"Store this game's report"** in its card: what this
  game's applier says of it (`net::reportOf`, the words of `patchtool check`) goes to the server for the game's
  build of the map (`reviewStoreReport`, `PUT …/report?map=`), and the card shows what the server keeps now.
  **"Only near me"** lists the patches whose box reaches within 1.5 km of where the player is, on the map the
  player is on (`patchNear`; client-side – the server's list has no bbox parameter); the tab counts what is listed.
  The two controls' words are editor texts (`ed.x26.pq.*`, fetched when the queue opens).
  *The step's silent failure in CI (three runs on 2026-12-09):* the admin panel shows "Patches" at once and loads
  its accounts afterwards; when that list arrived after the queue's own, `drawAdmin` drew the admin panel over the
  queue, the test waited 10 s for a card that was no longer shown and then pressed a button of nothing – it died
  with everything it had printed still in stdout's buffer. Fixed in the product (`AdminPanel::away`: a panel that
  was left draws nothing), the test prints line by line and stops where it cannot go on (`NEED`), and
  `tools/net-server.mjs` says when its command was ended by a signal. Tests:
  `net_patches_test` – the answers read without a server, then against the real server of `server/patches` (CI
  "Real server (patches)"): a player and a guest send patches, the admin's panel lists them, the admin looks at
  one, reads its stored report, downloads one, accepts with a note, rejects with one, merges two accepted ones,
  marks one part of the map, deletes one; the player's game reads "accepted" with the note, then "applied", and
  the credits name the account; `game_review_test` (real map, CI "Real map") – "Look on the map" in the game: from
  the pause menu, another map's patch refused, this map's applied as the queue's copy where the editor opens, "My
  patches" with it (no "Send"), the copy gone once decided, the player's own patch of the same id left alone.

---------------------------------------------------------------------------------------------------------------------

## 4. The editor's core

### 4.1 Editor mode

A new game state beside `drive` and `menu`: `edit`. Entered from (a) the **"Edit" button in the tap bar** – a third
button in `WorldTap`'s bar (`worldtap.h:73-75`), shown when `settings.editor` is on and the state allows what
teleporting allows (`Game::canTeleport` `src/game/game_map.cpp:282-284`: a drive of one's own, no lesson, no demo);
(b) the pause menu ("World editor"); (c) the big map ("Edit here"); (d) `?edit=1`. The tap that opened the bar is
picked again with the editor's pick, so the editor opens **with the tapped thing selected and its inspector up**.

While editing (as built in F3, `src/game/game_editor.cpp`): the game is in the state `edit`, which the frame treats
like a pause – no step of the vehicle, the traffic, the lights or the rules; the HUD is away; the camera is the
editor's and the world loads round the place it looks at (`Game::focus`). The Escape key leaves, as ✕ does. After
roads were changed, the vehicle is put into its lane anew on leaving (what it kept of the road is of the road
before). The toggle "world runs" (traffic and lights moving while one edits) comes with S4, where it is first
needed to watch a programme (S4 built it for the lights alone: "Let the lights run" in the programme's inspector;
traffic stays still). (2.6.0, lane x: "The world runs" of the panel More steps the whole world – see 5.1's "as built (2.6.0, lane x)".) Leaving:
"Done" (save flow 3.7), "Keep editing later" (session stays on the device), "Drive here" (leave and teleport to the
camera's place to try the edit – the patch stays applied through `editorUseMine`).

### 4.2 Cameras and hands

| Camera | Use | Mouse / keys | Fingers (no keyboard) |
| --- | --- | --- | --- |
| **Top** (default on a phone) | drawing, roads, areas, aerial compare; looks straight down, narrow field of view, north up or rotated | drag pans, wheel zooms, right-drag rotates | one finger pans, pinch zooms, twist rotates |
| **Orbit** | objects, buildings; turns round the selection or the tapped point | drag orbits, shift-drag pans, wheel dollies | one finger orbits, two fingers pan, pinch dollies |
| **Fly** | getting around; `FlyCam` as it is | as `flycam.h:9-17` | the stick flies, one finger looks, two fingers lift, pinch = speed |
| **Walk / drive check** | eye height on the road, along a lane | arrows | stick; "ride this lane" plays the camera along a lane at its limit |

**As built (2.6.0, lane c – `src/editor/camera.*`).** All four cameras are built: *Top* and *Orbit* as before (the
bar's view button), and – chosen in the panel **Views** (the bar's camera button, or More → Views) – *Fly* and *Walk*.
They are the same `EditCamera`: the eye is what stays, the place "looked at" is kept `dist` in front of it (so that
everything that asks where the view looks – the world's loading, "put it here" – goes on working).  Fly: a drag looks
round from the eye (also upwards: the pitch reaches 75° up), two fingers (shift-drag, the right button) move the eye
sideways and up, a pinch or the wheel flies forwards and back the way it looks; it keeps 0.6 m above the ground.
Walk: the same with the eye 1.7 m above the ground and moving over it.  Changing the camera keeps the eye where it
is where that can be.  **Drive check:** the panel's "Drive along the road here (at its limit)" plays the camera –
Walk, the eye 1.2 m above the road – along the road nearest where it looks, the way it looks, in the right-hand
lane at the road's limit (50 km/h where none is known), on through each junction to the road that turns least (not
beyond 120°, no road twice, 1.5 km at most); "Stop driving", or the end, gives the camera back
(`ed::laneCourse` / `laneCourseAt`, `editor_views_test`).  Not built: `FlyCam`'s keys and stick in the editor (the
editor's hands are the shell's: drag, two fingers, pinch); a way chosen at the junctions (the drive check goes the
straightest way – a set route is driven by a scene's "drive" step).

One rule keeps hands unambiguous: **a finger that goes down on a handle or on the selected thing manipulates; a
finger that goes down anywhere else moves the camera; a tap selects; a long press opens the context ring** (edit /
add here / paste / note / measure from here). Tools that draw (road, area, footprint, brush) take the first finger
for drawing while they are armed and say so in the hint line; two fingers still move the camera. Buttons ≥ 44 px,
the middle of the screen stays free (panels are sheets at the bottom on a phone, columns at the sides on a desktop).
"Focus" (double tap / `F`) frames the selection; the corner mini map shows where one is.

### 4.3 Picking

As built in F3: `pickThing(origin, dir, world, filter) → Thing { kind, ref, x y z, record, label, tile, ed }`
(`src/editor/pick.{h,cpp}`). It asks `pickMapSpot` for what the tiles' meshes and the ground say, then looks through
the lists of the loaded tiles for a sign, lamp or tree whose shape (an upright post of its height, a little thicker
with distance – a finger is not a needle) the ray passes in front of that; a road is found with
`World::surfaceAt`. `sub` (lane, wall, plate), the handles and the cycling through what lies under a finger come
with the slices that need them. `findThing(ref)` finds a thing again after its tile was made anew. The plan:
candidates in this order, the nearest wins unless the layer filter excludes it:

1. **Handles** of the active gizmo (screen-space, generous radius on touch: 22 px).
2. **Things with a place of their own** – *pick proxies*, kept per loaded tile and built when the editor opens or a
   tile arrives: a capsule per sign post (plus a quad per plate → `sub` = plate), per lamp/object, per tree (trunk
   and crown sphere), a box per parked/placed car, per signal head, pedestrian light and stop pole, per service
   element, a quad per note. A few thousand primitives per tile in a small grid; a ray test is microseconds.
3. **Tile meshes** by triangle (as today), then identity from where the point lies:
   - `bldg` → the footprint ring that contains the point, grown by 0.6 m for eaves (`collPts`/`collCnt`) → building
     (ring index); `sub` = the wall (by the triangle's two lowest corners) or `roof` (normal upwards);
   - `ground` / `mark` → `World::surfaceAt(x, z, y)` → edge or node, station, lateral offset → with `sideLayout`
     (`xsection.h:123-145`) the **element of the cross-section**: lane *i* of direction F/B, hard strip, cycle lane,
     parking strip, kerb, verge, cycle track, pavement; a crossing if the station lies in one; paint if the mesh was
     `mark`. Off the network (`zone` 2): a path or a paved area → `cover` cell;
   - `struct` → the nearest edge with a bridge flag under the point, else a wall/fence/guard-rail run (nearest
     `collSeg`), else "structure".
4. **Terrain** (`rayGround`) → cover class and cell, or a rail piece / stop platform if within its width.

Repeated taps at the same place cycle through what lies under the finger (pavement → road → junction → area rule →
ground). The breadcrumb in the inspector shows the chain and lets one go up ("lane 2 ▸ Schulstraße ▸ junction").

### 4.4 Selection

- Single (tap), add/remove (tap with the "+" toggle on, or shift), **box** (drag with the box tool), **lasso**,
  **paint** (brush over things), **area** (everything inside a drawn or existing polygon), "select similar" (same
  kind and one attribute, e.g. all 274-50 signs in view, all lamps on this road), "select connected" (a road from
  junction to junction, a street by name, a line's stops), by layer, by a filter expression built in the list panel
  (kind + attribute + comparison; no typing needed: pickers).
- The selection is a list of refs; it survives undo/redo and regeneration (refs, not pointers).
- Selection outline: the engine draws selected meshes/proxies again with a flat colour and an edge shader; roads as
  their footprint polygon, areas as their outline, on top of the terrain (depth-tested with a small bias).

### 4.5 Gizmos and handles

- **Move / rotate / scale** for placed things: on a phone a ring (yaw) with a centre pad (move on the ground) and
  two knobs (height, uniform scale) rather than Blender's three arrows – thumbs cannot hit thin arrows; the desktop
  gets axes and planes too. Numeric entry in the inspector always.
- **Line handles** (road centre lines, rail paths, fences, routes): a dot per vertex, a small "+" at each segment's
  middle, the ends snap to junctions; drag a vertex, tap "+" to insert, long-press a vertex to delete; a "smooth"
  and a "straighten" action for a run of vertices; the junction ends show the cut and fillet as arcs with their own
  knobs. Heights follow the ground unless "own height" is on (bridges, ramps).
- **Outline handles** (footprints, areas, parking fields, platforms): vertices, edge middles (drag an edge parallel
  to itself – the natural way to make a house narrower), a rotate knob, "make right angles".
- **Width handles** on a road's cross-section in the 3D view: a bar across the road at the picked station with a
  knob at every boundary (lane edge, kerb, pavement edge); dragging one changes that element's width and shows the
  number; the same model as the cross-section editor (5.5).
- While dragging, only cheap previews are drawn (lines, the footprint, a ghost); geometry regenerates on release.

### 4.6 Inspector and bulk edit

One **schema table** drives everything (`src/editor/schema.cpp`): per kind a list of properties
`{key, label key, type, unit, range, step, enum values, group, affects}`. Types: number (stepper + slider + numeric
pad of the editor's own – no system keyboard needed), integer, toggle, enum (big buttons or a sheet), flags, colour,
text (the only case that raises the keyboard), sign code (opens the sign changer), material (opens the library),
reference (pick in the world). `affects` names what must be regenerated (4.9) – the regeneration matrix lives in
this table and nowhere else.

A multi-selection shows the properties common to all selected kinds; a value that differs reads "mixed"; setting it
sets it on all (one undo step, one `set` op per thing after compaction). Relative edits ("+0.5 m", "×0.8") for
numbers. "Copy properties" / "paste properties" between things of one kind.

### 4.7 Layers, hiding, the object list

Layers are the **kinds**, grouped: Roads (carriageways, markings, pavements, crossings, parking, medians) · Signs ·
Signals · Street furniture (lamps, mirrors, bollards, …) · Buildings (walls, roofs, facade details) · Vegetation
(trees, forest, grass, hedges) · Terrain · Water · Rails and stops · Cars (parked, placed) · Areas and rules ·
Game (routes, lessons, events, test places) · Notes · Collision (drawn as wire shapes) · Aerial picture. Per layer:
visible, selectable (lock), and a count in view. Hiding a layer hides it in the editor only.

"**Delete for now**" on a selection writes `hide` ops: the things vanish in the editor and are listed under
"Hidden"; "delete for good" turns them into `del`, "bring back" removes the op. Baked things (a building, a
stretch of road paint) are hidden by masking their triangles (4.9), so this works from the first release.

The **list panel** is the object tree: region ▸ tile or street ▸ things, searchable by name/kind, with the
session's changes as a second tab ("Changes": every op, tap to fly there, swipe to revert that one op).

### 4.8 Undo/redo, copy/paste, patterns, notes, measuring, snapping, validation

- **Undo/redo**: the session is the op list plus a cursor. Each op stores `was`, so its inverse is computed, not
  stored. Undo = move the cursor back and re-apply the dirty things from base (the applier is the only code path, so
  undo cannot drift). A gesture (a drag, a bulk edit, a tool's "apply") is one step. Sessions autosave to the device
  every few seconds and after each step; a crash loses nothing.
- **Copy / paste**: copies the selected things as `add` ops relative to the selection's centre; paste puts them at
  the tapped place, turned by the knob, snapped to the ground (and to a road's direction if dropped on a road).
  **Patterns**: "repeat along a line" (every *d* metres, left/right, alternate – lamps, bollards, trees, bays),
  "fill an area" (grid or scattered with a seed), "mirror to the other side of the road", "copy this cross-section
  to the selected roads", "copy this facade to the selected walls". A pattern is stored as its result (plain `add`s),
  so every game can apply it. Clipboard items can be kept as named **stamps** in the library (stored with the user's
  assets) – "build new objects from existing ones".
- **Notes**: `content` ops of kind `note` (place, text, optional colour/category, optional ref to a thing, state
  open/done). Shown as pins in the editor and on the big map; never shown in play. They travel in the patch, so a
  reviewer sees them; "note to self only" keeps one out of exports.
- **Measuring**: distance (polyline, along the ground or straight), area, height difference, slope, a road's width
  at a station, angle. Results stay as dimmed dimension lines until cleared; one tap turns a measurement into a note.
- **Notes and measuring as built (S6, first part;** `src/editor/tools/note_edit.cpp`, `src/ui/editor/notes.{h,cpp}`,
  `tests/editor_notes_test.cpp`**):** "More" → "Notes": a few words typed and put where the view looks – a `content`
  operation of kind `note` (`{x, z, text, done}`) –, the list with "dealt with / open", "go there" and delete, and
  every note as a pin over the picture (yellow: open). A note changed is written anew (`del` of the old one – by
  whichever patch – and a new one), which folds away inside one patch; `PatchSet::notes()` leaves out what a later
  operation deleted. "Measure" of the same panel: the taps are the points of a tape (`ShellHost::placeTap`) – its
  bar says the length along the ground and, from three points on, the level area they enclose; "keep as a note"
  writes the numbers into a note at the tape's middle; nothing else of a measurement reaches the patch.
  **Richer measuring (S6, second part):** beside the length along the ground the bar says, where they mean
  something, the distance **straight** from the first point to the last (a tape with a bend), the **height
  difference** between them and the **slope** in per cent, the **angle** at the last bend, the area, and – for a
  point tapped on a carriageway – **how wide the road is there** (`tapeStraight`, `tapeRise`, `tapeSlope`,
  `tapeAngle`, `NotesHost::roadWidth`). ~~Colour / category of a note, a ref to a thing, "note to self only"~~ and
  ~~dimension lines that stay are still to come~~ – **built in 2.6.0, lane x** (below).
  **Dimension lines (2.6.0, lane x;** `src/editor/tools/dimension.{h,cpp}`, `src/ui/editor/dimensions.{h,cpp}`,
  test `editor_dims26_test`**):** while a sign or a thing is selected, a line from its middle to the kerb of the nearest
  road (its carriageway's edge, same level), to the nearest wall of a building (not of one the patches took away; not
  for a thing fixed to a wall) and to the nearest other sign or thing – each within 15 m – is drawn over the picture,
  thin and dashed, with its length at its middle (`ShellOutline::label`, drawn by the shell as a text of the outline
  layer). The thing's sheet has "Distances": a row per line, the distance typed (the phone's number keyboard, a comma
  as good as a point) or stepped by − / + (10 cm) – the thing moves along the line until it stands that far away, one
  step (`setDimension` → `Editor::moveTo`); a switch hides the lines (kept on the device). **Lines that stay:** the
  tape's bar has "Keep as a dimension line": the tape is kept (on the device, for the map it was measured on –
  `fahrsim2.editor.dimlines`) and drawn dimmed with its length until "Clear the dimension lines (n)" of the panel; the
  tape while it is out shows its length at its middle too. Nothing of it reaches a patch.
  **As built (2.6.0, lane x; test `editor_notes26_test`):** a note has a **kind** – plain, to do, question, fault,
  idea (member `cat`; `Editor::noteCats`) – chosen for the next note in the panel and changed on a note's card by a
  tap; the pin has the kind's colour. A note **about a thing** (member `of`: the thing's ref): while something that
  can be changed is selected the panel offers "About what is selected" – the note stands at the thing, its card
  names it, "Go there" selects it. A note **to myself only** (member `own`) stays in the patch on the device and is
  left out of what `patch::sendPatch` sends and of the file the patch manager's Export / Share hands out
  (`patch::withoutOwnNotes`; the file "Done" hands the player is the device's own and keeps it). Setting "done"
  keeps all three. A game of 2.5 reads such notes as plain ones (it passes the members over).
- **Snapping** (each a toggle in one sheet): to the ground; to vertices and edges of nearby outlines; to road centre
  lines, kerbs and lane edges; to junction nodes (welding); to right angles and to parallels of the nearest road or
  wall; to a grid (0.1/0.5/1 m); to angle steps (5°/15°). Snap targets come from the pick proxies and `World`'s
  grids (`segmentsInBox` `world.h:348`).
  **As built (S6, second part;** `src/editor/snap.{h,cpp}`, the sheet in `NotesPanel::snapPanel`**):** "More" →
  "Snapping" – four switches (junctions, corners of outlines, the middle of roads, the edges of roads' carriageways)
  and two rows of steps (the angle to the piece drawn before: off / 90° / 15° / 5°; a grid: off / 0.1 / 0.5 / 1 m),
  kept on the device (`fahrsim2.editor.snap`). `snapPlace` puts a place by the first that is within a finger's width
  (16 px on the ground): a junction, a corner, a road's middle, a road's edge; else the angle's step; else the grid.
  The shell asks it (`ShellHost::snap`) for the taps and drags of the tools – an area's corners (drawn or pulled),
  a route's places, the tape's points – and for a thing that is moved by a drag. To the ground is no switch: things
  always stand on it. Not built: kerbs and lane edges as lines of their own (the carriageway's edge stands for
  them), right angles and parallels to the nearest wall, welding. (2.6.0, lane p: still not built – the lane's hours
  went into placing in 3D, 5.8.1; a model does cling to a wall, its storeys, its window grid and its neighbours there.)
- **Validation** runs on the dirty set after each step and on demand for the view; findings are pins with a
  one-tap fix where one exists:

  | Finding | Check | Fix offered |
  | --- | --- | --- |
  | Pavement overlaps a carriageway or another pavement | footprints of neighbouring edges/junction corners intersect beyond 0.2 m | trim the pavement at the kerb line · drop it on that side over the stretch |
  | Pavement crosses a road without a crossing | a pavement/path footprint over a carriageway with no crossing at that station | add a crossing (unmarked/zebra) · lower the kerb |
  | Two roads on top of each other | centre lines within half a width over > 10 m on the same layer | merge into one road · mark one as hidden |
  | Lanes do not continue (3 → 2 without a taper, a lane into nothing) | `LaneGraph` connectors at the joint | add a taper of the map-wide angle · add a turn lane |
  | Junction arms cut too short / corners cross | `computeJunctionCuts` results | recompute cuts · set a radius |
  | Building stands in a road, a pavement or another building | ring against footprints/rings | move out by the smallest shift · mark as intended |
  | Windows do not fit a wall after a resize; a door hangs in the air | facade numbers vs. wall size; fdet rectangles outside the wall | re-lay windows · snap the door to the ground · remove what does not fit |
  | Something stands in a lane | `clearlanes` (`src/sim/clearlanes.h`) | move beside the lane · delete |
  | Sign contradictions (274-30 inside a zone 20, two priority signs, a stop sign without a stop line) | rules table | replace · add the line |
  | Signal programme: conflicting greens, a group never green, amber shorter than 3 s | conflict matrix from the junction's paths | fix inter-greens · restore the generated programme |
  | A lesson's place or a route's road no longer exists | refs | re-pick · re-route |
  | Orphaned / conflicting ops of loaded patches | applier report | open at place · drop the op |

  **As built (R6, lane D;** `src/editor/validate.{h,cpp}`, `src/ui/editor/findings.{h,cpp}`, `tests/editor_validate_test.cpp`,
  `tests/game_editor_validate_test.cpp`**):** a `Validator` keeps, for every loaded road, junction and tile, a
  fingerprint of what its checks read (a road's widths, lanes, pavements, limits, ends, line; a junction's arms, roles,
  control, turns; a tile's posts and things) and the findings it had.  `update(budget)` compares the fingerprints
  (a walk over what is loaded) and checks again only what changed – a road that changed with the roads, junctions and
  tiles round it (30 m), a tile that changed with the junctions on it –, in slices of a few milliseconds a picture;
  a piece of the map that comes or goes is a change like a step.  The findings (`Finding`: kind, place, the road /
  other road / junction / sign or thing, numbers, the fixes – the one-tap fix first – and `sure`):

  | Kind | Check | Fixes (first = one tap) |
  | --- | --- | --- |
  | `walkOverRoad` | a pavement of a road over another road's carriageway beyond 0.2 m, ≥ 3 samples of 4 m, roads alongside (within 32°), same level, out of junctions' areas (15 m round a junction both share) | narrow it to what fits (quarter metres, ≥ 1 m) · no pavement on that side |
  | `walkOverWalk` | two pavements on each other beyond 0.2 m (each pair once) | both narrowed by half the overlap · no pavement on that side |
  | `roadsOnTop` | centre lines within half a width (≥ 1 m) over ≥ 12 m, alongside within 18° | delete the shorter (not sure: never in "fix all") |
  | `kerbJump`, `walkGap` | at a junction of two roads with the same lanes: carriageways differing by > 1 m; a pavement (≥ 1 m) on one side that the road going on (same name) does not have | as wide as the road before · the pavement carried on (sure where it is one street) |
  | `roadNarrow`, `lanesWide` | the lanes' widths (`lw` × lanes) more than 0.5 m over what the carriageway leaves them, or 1.5 m under | lanes as wide as the carriageway allows · widen the road (first where lanes would be < 2.25 m) |
  | `dangling` | a dead end that points at another road's carriageway within 5 m (or a junction within 8 m), same level and chunk | joined to the junction (`weld`) · to the road (`split` + `weld` into the new junction, one step) |
  | `noWayOut`, `noTurn` | a junction with traffic coming and none leaving; an arm from which every way on is forbidden (`bn`) | make the shortest road coming in two-way (sure if there is only one) · allow the turns from it |
  | `priorityMissing`, `priorityWrong` | at a junction of signs (not lights, a roundabout, lights out), its tiles loaded: an arm that gives way / stops without 205 / 206 read by its traffic within 30 m of its line; a plate of the priority family that says another role (a missing 306 is no fault: a priority road is signed where it begins) | the arm's signs as its role wants (`junctionSignOps`' rules for that arm) |
  | `limitSign`, `zoneSign` | a post with 274-N / 274.1 read in a direction that is driven, ≥ 25 m before the road's end in that direction, no supplementary plate, saying another limit / zone than the road | the plate says the road's limit (sure) · the road takes the sign's rule (`signMeaning`) · the plate goes |
  | `noEntrySign`, `arrowSign` | on a one-way road: 267 within 30 m of an end read by the traffic that may drive in; 220-10 / 220-20 pointing against the way it is driven | turned round to the other side of the road · the other arrow · the plate goes |
  | `stopOff` | a `bus_stop` of a tile more than its pavement + 8 m off the nearest road buses may use (60 m), or on its carriageway | moved to the kerb (sure within 25 m) |
  | `inLane` | a post or a thing (not a bollard) on a carriageway, 0.4 m inside its edge, out of junctions' areas | moved beside the road · deleted |

  A fix is a `Step` of the operations a hand would make – `set`s of road members through the section model
  (`sectionChange`, with the junctions' cuts and corners following as `changeRoads` does), `set`/`del`/`add` of posts
  and things (a move into another tile is `del` + `add` as `Editor::moveTo`), `split`/`weld`/`del` of the network –
  put in force by `Editor::apply`: shown at once, undone as one.  `fixAll` makes the first fix of every sure finding
  given in one step (road changes of several findings on one road merged, each thing changed once, the network's
  structure last).  The screen: a button in the bar (a clipboard with a mark) with the number of findings; its panel
  lists those within 300 m of the place looked at, or all loaded, the nearest first (40 rows), each with "Go there"
  (the view goes, the thing is selected) and its fixes, and "Fix all here"; the inspector of a road, a junction, a
  post or a thing lists its own findings, a road's with "Fix all on this road"; an orange mark over the picture at
  each finding within 600 m.  On the real map round the start (`game_editor_validate_test`): see the numbers printed
  there.  **Not built:** a pavement crossing a road without a crossing (the map's minor ways are baked ground, not
  roads – a footway drawn in the editor joins what it crosses), junctions' corners that cross, buildings in roads,
  windows after a resize, a signal programme's findings (they stay in the programme's own sheet, S4), lessons' and
  routes' places, ~~the applier's orphaned operations~~ (the patch manager's report shows them with "go there";
  **2.6.0, lane x: findings of their own**, below).
  **As built (2.6.0, lane x) – checks of 2.6.0's things** (`validate.cpp` `checkTile26`, `orphanFindings`; test
  `editor_validate26_test`), each with a one-tap fix in the Findings panel and in the thing's own sheet:
  - `anchorGone` – a thing fixed to a wall (`on.k` "wall") or standing on a thing ("top") whose building or thing
    is not there (in a loaded tile): **"Let it stand free"** (`set on = null`: it stays where it is) or "Delete it";
  - `stacked` – a thing put within 12 cm of another of the same kind, model and height (a copy on its original: one
    is seen, two collide, two are saved): **"Delete it"** takes the later one;
  - `thingsOverlap` – a model whose footprint's middle lies inside another model's box, both on the ground and
    neither fixed to anything: **"Move it out beside the other"** (along the line of the two middles, clear by a
    hand's width) or "Delete it"; not offered by "fix all" (a vase on a table is lifted and is none);
  - `modelMissing` / `pictureMissing` – a thing whose model, or a picture on its model (`tex`), has no bytes on
    this device (a patch from elsewhere without its assets): "Delete it" / **"Take the picture off"**; the finding
    goes by itself when the asset arrives;
  - `orphanOp` – an operation of the player's own patches in force (the work in progress above all) that the
    applier reports as orphaned – its thing is gone: found where the thing was, **"Take the change out"** drops it
    from its patch (`Editor::dropOps`; no step – there is nothing to undo); "fix all" takes all of them.
  ~~*Still not built:* junctions' corners that cross, buildings in roads, a signal programme's findings, lessons' and
  routes' places, a garage door that cannot open, a ground area's picture that is missing~~ – **built in 2.6.0's
  second pass, below**; ~~still not built: windows after a resize~~ (**2.6.x, editor:** a building's inspector says when windows, doors,
  balconies or shop fronts put on its walls by hand no longer fit them – after a resize, a corner pulled, a lower house
  (`wallMisfits`: out of the wall's length, over its eaves, a balcony above the last storey) – and offers "Move them
  onto the walls" (each moved along its wall, and down, until it fits) and "Take away what does not fit"
  (`fitWalls`, one step each); test `editor_buildings_test`).
  **As built (2.6.0, lane x, second pass)** (`validate.cpp` `checkNode26`, `checkBuildings26`, `checkDoors26`,
  `contentFindings26`; tests `editor_checks26_test` – the test town's lights and a junction –, `editor_validate26_test`;
  on the real map round the start `game_editor_validate_test` finds 5 `cornersCross`, 2 `buildingInRoad`, no finding
  of the lights' programmes):
  - `cornersCross` – two kerb lines of one junction's corners cross (corners too round for the angle their roads meet
    at): **"Both corners half as round"** (the junction's `fr` for the two corners, the roads' cuts following, as the
    corner's radius in the junction's sheet does – `cutsWithRadii`);
  - `buildingInRoad` – a building of the map whose middle, or two of whose corners, stand 1.5 m and more inside a
    driven road's carriageway on the ground's level (not one the patches took away): "Delete the building" (`del` of
    the building – out of the tile's picture and its collisions; not in "fix all");
  - `signalConflict` – the lights give green at once to two approaches whose ways cross (not the opposite approach;
    junctions with arrow signals per turn are left to their programme's sheet): **"Red for one of them while the other
    has green"** – the one that keeps a green of its own; a controller of several junctions is found once;
  - `signalNeverGreen` – an approach's group is never green: **"Green together with a way that does not cross it"**
    (its letters as those of a group none of whose approaches crosses it) where there is such a group, else by hand
    in the programme's sheet;
  - `doorBlocked` – a thing standing where a door that opens (a model with `op`: "swing", "up" – lane p's record;
    and each bay's door of lane g's garage – up-and-over doors and two leaves; sectional and roller doors go up inside it) swings out in front of it: **"Move it out beside the
    other"** (beyond the door's reach, along the way it swings) or "Delete it"; what stands behind the door (in the
    garage) is no finding;
  - `routePlaceGone` – a place of a set route of the patches with no driven road within 25 m (where its tile is loaded):
    **"Onto the nearest road (n m)"** or "Leave this place out" (more than two places);
  - `lessonRouteGone`, `lessonYardGone` – a lesson naming a set route there is not (neither the patches' nor the
    game's own: `Validator::gameRoute`) or a test place there is not: **"Drive without a set route"**, **"On the
    map's practice yard"** (a lesson of kind "place" is put right in its sheet); they have no place and are listed near
    every place;
  - `areaPictureMissing` – an area's picture on the ground (`rule.tex`) is not on this device: **"Take the picture off
    the area"** (an area that was only the picture goes with it).
  The fixes of the routes, lessons and areas are the editor's own steps (`putRoute`, `putLesson`, `setAreaRule` /
  `removeArea`); "fix all" makes each sure one.

**As built in S3** (`src/editor/tools/object.{h,cpp}`, `src/ui/editor/library.{h,cpp}`; `tests/editor_things_test.cpp`,
`tests/game_editor_things_test.cpp`) – for the things with a place of their own in a tile's list: signs, the small
things (`object`: lamp, mirror, bollard, bench, bin), trees, parked cars (`parked`):

- **Add** (`＋`): every kind as a tile with a picture and its name, placed where the view looks; "Wood in an area";
  what was copied.
- **Several selected** (the dashed frame in the bar; the editor's `selected` + `others`, lane A's names): "a tap adds" (a tap on a selected
  thing takes it away again), a **box** or a **lasso** drawn on the picture with one finger (two still move the view) –
  a thing is taken by where its foot, or a point 1.5 m above it, is on the screen –, "all like this one" (the same
  top plate / kind of object / kind of tree / car model) within 150 m or as far as the world is loaded. Each other
  selected thing has a small ring of its own.
- **The inspector of several**: "Selected: n" and how many of each kind; the properties all of them have – a number
  goes up or down by its step *from what each has* (a row of trees of several heights stays one), a choice is set for
  all, a value that differs reads "different"; Move (a drag moves all by the way the one under the finger went),
  Copy, Repeat along a line, Repeat as rows, Hide for now, Delete. Every one of them is **one step** of plain
  operations (`set` / `del` / `add` / `hide`), undone as one.
- **Copy / paste / patterns**: a copy is the things' records round their middle; "Put down the copy" places it at
  every tap until the tool is left; "Repeat along a line" – copies every *d* metres (a stepper) from the thing to
  where one taps; "Repeat as rows" – a grid of the same distance. Stored as their result (`add`s). Turning the copy,
  left/right/alternate along a road and "fill an area" for other kinds than trees wait for B5.
- **A wood**: the outline is drawn with a finger, density (4 / 7 / 12 m) and kinds (broadleaf, conifers, mixed,
  fruit trees, shrubs) chosen under the bar; the trees are planted as plain `add tree` operations (`fillTrees`: a
  jittered grid, the same for the same seed, none on a road or pavement; at most 3 000 a step) – not the `area`
  rule `trees` of 3.3, which stays the plan for woods larger than a patch can list. "Remove what is in an area" is
  the lasso and Delete.
- **Hide for now** writes `hide`; while there is an editor the applier takes hidden things of the tiles' lists away as
  `del` does (`PatchSet::hiding`), a game leaves them. They come back with undo, or from the list:
- **"Hidden"** (in "Things here": the button "Hidden · n"; `hiddenThings`, `showHidden`, `deleteHidden` in
  `tools/object`, `ThingsUi::drawHidden`): every `hide` of the player's own patches – the work in progress and the
  finished ones kept on the device –, the last hidden first; a row goes to the place, **brings back** (the `hide` is
  taken out of its patch: `Editor::dropOps` – out of the session's steps, or the stored patch is kept anew without
  it; this is not a step and cannot be undone, the thing is simply there again) or **deletes for good** (brought back,
  then a `del` as an ordinary step); "Bring back all". Hides of a patch the map's index lists cannot be changed here
  and are not listed.
- **Baked things** (round 2; `src/editor/tools/baked.{h,cpp}`, `src/game/editor_baked.h`): what `TileManager::mask`
  allows – one mask per tile and layer, asked with the middle of each triangle, nothing else known of a triangle:
  - a **building** is known by the outline its tile keeps for the collisions (`collPts`/`collCnt`, one ring per
    building – what there is at run time until tiles carry the pipeline's ids, G6). Its ref: `{"k":"building",
    "tile", "n": the ring's place in the list, "at": the ring's middle, "len": its girth}`; found again by `n` on the
    same build if the middle agrees, else by a middle within 3 m and a girth within a quarter (not the
    intersection-over-union of 3.2: a ref does not carry the outline). Masked: the triangles of "bldg" whose middle
    lies in the ring or within 0.3 m of it – of a wall on the ring that lies on a neighbour's ring too only the one
    facing out of this ring goes (B1 round 4; the neighbour's own faces into it and stays: a closed side). A tap on a building selects it; its inspector has "Hide for now" and
    "Delete". `del` holds in every game (`Game::onTile` masks, and leaves the ring out of the collider:
    `bakedRings`); `hide` only in the editor.
  - **road paint** has no identity at all: what is taken away is *all the paint within r metres of a place*
    (`{"k":"paint","at":[x,z],"len":r}`, 1–15 m, the layer "mark") – in a road's inspector, round the place the road
    was tapped at. The mask of the roads made anew (R1, the same layer) and this one are one predicate
    (`maskBaked` asks `RoadRegen::masked`; the editor masks again after the roads did).
  - **Not possible this way, said plainly:** nothing baked can be *changed* or moved by a mask alone (no triangles are
    made – a building is changed by being made anew: "Buildings made anew" below); a
    building cannot be picked on the big map (B1 round 4: "Things here" lists buildings); the far view has no
    buildings of its own (its measured facade details, `fdet`, would too – but the game does not draw them yet); the places a car may
    be put down at (`spawnCars`) and the minimap still know a deleted building; a wall shared with a hidden neighbour
    is not closed; paint that R1 drew anew for a changed road is an overlay and is not masked (change the road
    instead); kerbs, pavements and the road surface ("ground"), bridges and walls ("struct") are not offered – a hole
    in the ground mesh shows the terrain under it, which needs the generator (R2–R4), not a mask. An operation whose
    building is not found is reported orphaned; a `del` whose tile is not loaded stays pending in the report.
- **Buildings made anew** (B1; `src/editor/tools/building.{h,cpp}`, `src/ui/editor/building.{h,cpp}`,
  `tests/editor_buildings_test.cpp`, `tests/game_editor_buildings_test.cpp`): a change of a building is a `set` on its
  ref (the map's outline stays its name however it is changed) whose members say the building: `p` the outline (x, z, …
  counter-clockwise), `h` the walls to the eaves, `r` the ridge above them, `roof` flat / gable / hip, `dir` the way
  the ridge runs (along the outline's first or second side; none: the longer, as the map's build), `st` / `rs` the walls'
  and the roof's style, `wc` / `rc` their colours.  The first change writes every member – measured from the baked
  triangles of the outline (`measureBuilding`: the outline made plain, the roof's lowest and highest corners, gable
  walls above the eaves or none, the commonest styles and colours) – so a patch says the whole building; later
  changes only what they change, and the `set`s of all patches apply member by member.  Where a tile comes
  (`maskBaked`, in the editor and in `Game::onTile`) such a building's baked triangles are masked as a deleted one's
  (of a wall a neighbour shares only the side facing out of it goes – round 4 below), the building is raised by the map's own `gen::extrude` into one overlay mesh
  "bldg" of the tile that names it (`TileManager::overlay` takes "bldg" with eight numbers per corner: style, r, g, b
  and the facade numbers u, v, L, H in metres – the shader lays the windows out in whole cells of each wall's new
  length and height, so none is cut and none overlaps), and its new outline is in the collisions in place of the old
  (`bakedRings`).  A tap on it finds it by its new outline.  Its inspector: Move (a drag – `Editor::moveTo`), Corners (a
  tap moves the nearest corner of the outline there; not where the outline would cross itself or a side be shorter
  than 0.5 m), Turn (15° a step), Length and Width (0.5 m a step along its longest side and across it; not under 2 m),
  Storeys (2.9 m each and 0.4 m, the map's build's rule) and the height to the eaves (0.5 m); each is one step, undone
  as one.  A building hidden or deleted is not made either.  `patch::describe` names the tile and `regen-bldg`
  (`mask-bldg` for a deletion).  The overlay is kept in the tile that lists the outline, wherever the building is
  moved to; a mask never touches an overlay (`TileManager::mask` skips them).
  *Round 4 (2.2.0, finishing B1/B2):*
  - **A new house**: "Add" → "New house" arms a tool whose taps are the corners of the outline – on the ground, or on
    the picture from the air in the view from above (the aerial layer lets the taps through; on hilly ground the flat
    picture is a metre or two off, see 4.12). A corner within 10° of a right angle to the last side is put at it
    (`snapCorner`); three corners at a right angle are a rectangle; the last corner is squared to the first side
    where it is near it (`houseOutline`). The sheet under the bar: the corners so far, storeys, roof form (flat /
    gable / hip – pitched on four corners only), "Take the last corner back", "Finish the house". The house is an
    `add` of kind `building` whose `v` is the whole record of the members above plus `tile` (the tile that lists it:
    where its middle was drawn); its name is `p` = `<patch>:<id>` and later changes are `set`s on that (folded into
    the `add` when the patch is saved, a `del` in the same session removes both). Walls and roof in the colours the
    map's build gives a house at that place. Applied like the changed ones (`remadeBuildings`, `Game::onTile` → the
    tile's overlay, its outline in the collisions), and every inspector row works on it. Undo/redo as one step.
  - **Terraced houses**: an outline (moved, turned, resized, a corner pulled, a new house drawn) is cut back where it
    reaches into a building that stands (`clipToNeighbours`: per building it overlaps, the cut along the side of
    that building that leaves the most; refused if less than half is left) – the house ends at its neighbour's
    wall. A wall of a house made anew that lies along another building's outline for most of its length is a
    party wall (`partyWalls`): blank – no window grid of the shader's (style + 16), no details – so no window of it
    lies on or above the neighbour's facade. The mask of a changed building takes of the two walls on a shared line
    the one that faces *out* of its outline (by the triangle's winding: `TileManager::maskFaces`); the neighbour's
    own wall, facing into it, stays – the neighbour stays closed when the house moves away, and no old wall with old
    windows is left in the plane of the new one (before, both walls stayed).
  - **Picking**: a tap meets the buildings made anew and the new ones by their new outlines first (the one whose
    outline holds the place, else the nearest within 0.8 m); the map's outlines of buildings that are changed,
    hidden or deleted are no longer offered – a tap near where a moved house stood finds its neighbour, not it.
    "Things here" lists buildings (the map's by their outlines' middles, those made anew and the new ones where they
    stand now, not those hidden or deleted); a row selects one and goes there.
  - **The far view**: the game draws buildings only in the loaded tiles (`far.bin` has no buildings; `render/far`
    draws ground only), and a tile that is let go and comes again is masked and made anew in `Game::onTile` – the
    real-map test lets the tile go 20 km away and back and finds the same triangles (no old building back).
  - **Facades (B2)**: windows by rule (width, height, sill, gap – columns follow from the wall's length, rows are
    the storeys), a door with steps, balconies, and **shop fronts**: "Shop front", a tap on a wall → a glazed front
    on the ground storey (4 m × 2.6 m, width and height in the inspector), kept beside the door; the storey's windows
    there give way (`shop` = wall, middle, width, height).
  *2.4.0 (lane B, finishing B1 and B2 – `src/editor/tools/building_roof.{h,cpp}`, `src/editor/tools/facade.{h,cpp}`,
  `src/ui/editor/facade.{h,cpp}`; tests `editor_roofs_walls_test`, `bake_buildings_test`, `game_editor_roofs_walls_test`
  (real map)):*
  - **Roof forms** (`roofForms`): beside the map's flat, gable and hipped roofs – which stay the map's own
    `gen::extrude`, so that a house changed only in its size looks as the map's build makes it – **half-hipped**
    (`halfhip`: the gable to 0.6 of the height, then a short hip), **pent** (`pent`: one plane, the high wall up to
    it; `dir` 0 … 3 – the ridge's two ways, each with the high side on either side; "Turn the ridge" goes round all
    four), **mansard** (a steep lower part to 0.7 of the height at about 68°, then a low hipped top) and **pyramid**
    (one plane from each side to the point above the middle). The four-cornered ones are the lowest of a few planes over
    the outline's own frame (s along the ridge, t across): the planes meet in their ridges and hips by themselves, the
    walls go up to the roof's line along them (`roofLine`, also what the wall view draws above the eaves); a pyramid
    stands on any convex outline (`roofFits`). A roof is no higher than its form allows (`roofLimit`: the map's 0.39 of
    the width for the gabled ones, 0.6 of it for a pent roof). The house's inspector has the seven forms (one the
    outline cannot have is shown paler and says why), the roof's height for every pitched form, and the **eaves**
    (`ov`: 0 … 1.5 m, a quarter of a metre a step): the roof grown by them on every side, boards under them and an
    edge (`setOverhang`). A new house can have any of the forms ("Add" → "New house"). Members: `roof` takes the new
    names, `ov` is written only where there are eaves (an older record stays as it was).
  - **The wall view** (`wallView`, `tapWall`, the inspector's section "Wall view"): one wall of the house drawn flat in
    metres (CSS boxes in a box of the wall's proportions: the wall in its colour, the gable cut to the roof's line, the
    storeys, every window, door with its steps, balcony and shop front as the house will have them – `wallLayout`, the
    code that makes them; v24-fix3: never smaller than 18 px a metre – a storey or a column of windows a finger wide –,
    a longer wall scrolls sideways in a frame of its own (at most 320 px high), a high one upwards – it opens at its foot, the storeys –, "Size of the drawing" − / + makes it up
    to 3.4 × bigger; a tap is placed by where the drawing is on the screen, scrolled or not). The wall is chosen with the arrows ("Wall 2 of 4") or by "Tap a wall" and a tap on the
    house. A brush says what a tap on the drawing puts there: a **window** of its own (as large as the wall's windows by
    rule, its middle where tapped), a **door** (1.0 × 2.1 m; as many steps as the wall's doors have), a **balcony** on
    the storey tapped (with its door; not on the ground storey), a **shop front**, or **Remove** (what lies there goes –
    a window of the row cannot go alone: fewer columns or storeys do that, and the view says so). What does not fit
    (on the wall's ends, on a door, over the eaves) is not put and the view says so. The wall's windows by rule:
    **columns** (as many as fit, or a number – 0 is a blank wall – spread evenly), the **storeys** that have them (from,
    up to), their **width, height, sill**; the **steps** up to its doors; "As the building's rule" takes back what the
    wall says of its own (and the building's one door, balcony or shop front on it). A party wall is drawn blank and
    takes nothing. Member `fw`: `{"<wall>": {"win", "cols", "rows", "one", "doors", "balc", "shops"}}` (building.h) – a
    wall named by its first corner's place in the outline, places in wall metres; every change one step, a `set` of
    `fw` (and of `door`/`balc`/`shop` where the building's own goes). All of it is laid out by one function
    (`wallLayout`): doors first, then shop fronts beside them, balconies storey by storey, the wall's own windows, then
    the rule's windows wherever nothing else is – nothing overlaps, nothing leaves the wall, on every wall of every
    size (`editor_roofs_walls_test` tries 2 000 of them). "Copy this facade onto the others" (B5) takes the walls' own
    facades along, at the same share of each wall's length.
  - **Baked** (`fs_bake`): a building changed or new is baked into the tile (docs/BAKE.md) – with its facade details,
    its pictures and its collision switch since N6 (2.4.0, lane k); only one whose picture's asset cannot go into the
    part (not free: the patch carries its address only) stays whole in the rest patch.
  - **The map's own measured details** (N6, lane k): the game draws a tile's `fdet` as 1.7.7 does (`TileManager`
    `addDetail` → `buildFacadeDetail`, the walls of `bldg_obs` marked so that the shader draws no window grid there,
    built when facades are switched on for tiles that came without); a building changed, moved or deleted takes its
    details with it (`maskBaked`: a detail belongs to the building whose outline is the nearest, up to 2.5 m out of it –
    a balcony –, `TileManager::maskFaces(…, "fdet", …)`, kept with the tile for details built later).
  *As built (2.6.0, lane b – the user's requests 7, 10, 11; `src/editor/tools/building_keep.{h,cpp}`,
  `building_paint.{h,cpp}`; tests `editor_skin_edges_test`, `editor_house_details_test`, `editor_wall_materials_test`,
  `game_editor_buildings26_test` (real map)):*
  - **Buildings kept as they are** (member `keep`): until 2.6.0 every change of a building of the map made it anew by
    the map's extrusion – a door added to a house turned its measured roof into a gable and lost its measured
    details.  Now a building of the map is *kept* from its first change on: the record still says the whole building
    (measured, as before) and `keep: 1`; what is drawn are **the tile's own triangles of it** (`bakedHouses`: styles,
    colours and facade numbers per corner, its measured `fdet` details), masked in the tile's mesh and put into the
    tile's overlays – so a bake writes them as they are.  Whose a triangle is, is asked once per tile
    (`bakedOwners`, which `maskBaked` uses too): in the outline or on it; of a wall on a line two buildings share
    the one facing out of this one; and the roof's triangles that hang on those further out (eaves, their boards,
    their edge – before, those more than 0.3 m out of the outline stayed in the air when a house was changed).
    The kept house follows its record: an outline that is the measured one **moved, turned, made longer or wider**
    (`keepFits`: one map of the plane puts every measured corner within 6 cm) carries every corner of the mesh
    along, `h` stretches the walls to the new eaves, `r` the roof above them; the walls' facade numbers go with
    them, so the shader lays its windows out to the new sizes; another wall or roof style or colour than was
    measured changes each corner's by as much.  **Made anew** (the map's extrusion, `keep` taken out of the record)
    only by what cannot be carried: a roof form chosen, the ridge turned, eaves, a corner pulled, an outline cut at
    a neighbour.  "Its measured shape again" (`keepBuilding`) brings the map's walls and roof back and keeps what was
    added.  A record of 2.4/2.5 (no `keep`) is made anew as it always was.
  - **Details on a kept house** (`raiseKept`, `BuildingSpec::detailedWall`): only the wall something is put on is
    drawn with geometry – its triangles get style + 16 (no shader grid) and `wallLayout` lays out the door, window,
    balcony, shop front *among the windows the map's shader draws there* (`shaderWindows`: the shader's own rule –
    cell sizes by style, length and height – worked out per face of the map from its facade numbers,
    `KeptWalls::windows`), so the wall looks as before but for what the new thing stands in.  A wall with measured
    details of the map keeps them; those something new lies on give way; a rule of the wall's own (columns, storeys,
    sizes) lays the wall out anew.  On a slope each wall counts from its own foot (`KeptWalls::foot`).
  - **Found in the UI**: the building's inspector opens with **"Add to this house"** – Door · Window · Balcony ·
    Steps · Garage door · Shop front.  One pressed arms the tool `b26:<what>`; the tap that follows meets the
    house's wall (the tap's ray against the walls of its outline: which wall, how far along, how high – from above
    the wall nearest the tapped ground) and puts it there (`houseTap` → `tapWall`); "Wall view" scrolls to the
    drawing, "Paint a wall: tap it" shows the tapped wall there.  The wall view's brushes have the garage's door
    (2.5 × 2.1 m), one more step to the nearest door, and the line between two materials.
  - **Several materials on one house** (request 11; `WallMaterial`, `WallFacade::mat` / `band` / `split` / `beyond`;
    record `fw.<wall>.st|wc|wt`, `.bands.{plinth|ground|upper|gable}`, `.split: [u, {…}]`): a wall of its own style,
    colour or picture; its storey bands (the plinth to a height of its own, the ground storey to 2.9 m, the storeys
    above, the gable above the eaves); the part beyond a line up the wall.  `paintBuilding` cuts the wall's
    triangles at the bands' heights and at the line (the facade numbers interpolated, so the shader's windows stay
    whole across the cut) and gives each piece its style and colour per corner – on kept houses and on those made
    anew alike.  The wall view: the part (a part with a material of its own is marked), the seven styles, the
    style's colours, the library's pictures or "No picture here", the plinth's height, the line's place,
    "As the rest of the wall", "All walls like this one" (`paintAllWalls`; the line at the same share of each
    wall).  "This facade onto the others" (B5) takes the materials along.  `patch::assetsNamed` finds a band's
    picture, so it goes with the patch.
  - **Pictures are drawn once** (request 10): a triangle with an imported picture is *taken out of* the building's
    mesh and drawn with the picture's material at its own corners (before: the whole house in its stock look and a
    copy of each triangle 2 cm out along its own normal over it – at every ridge, eave and corner the copies parted
    and the stock showed).  The roof's picture lies on what faces up, in metres level along each face and up its
    slope (before: laid flat from above – streaks on steep faces); the boards under eaves and the eaves' edge keep
    their plain colour; a gable is wall (the walls' picture, or the gable band's own).
  - **A party wall blank only where the neighbour stands** (`wallsAgainst`): the stretches along a wall where
    another outline lies within 25 cm; a wall against its neighbour from end to end is blank whole as before, one
    against it for a stretch is cut at the stretch's ends, has its windows beside it, and takes no door there.
  - **A wall plain where a model is attached** (asked by lane p; `WallFacade::blank`, record `fw.<wall>.blank:
    [[u0, v0, u1, v1] …]`; `blankFacadeOp` / `unblankFacadeOp` / `blankFacadeAt` in editor/tools/facade.h): the window
    by rule, the map's own window (`KeptWalls::windows`) or measured detail that overlaps a rectangle is not drawn.
    The functions give the `set` on the building – by its ref, selected or not (`buildingOf`, `buildingChangeOp`) –
    for the caller's own step beside the object's `add` / `set` / `del` (`TileObject::on` {k: "wall"}); a house of
    the map stays kept, only that wall's windows become geometry.  A house made anew gets its windows as geometry on
    every wall then (the rule's, or the usual ones) – the shader's grid cannot leave one window out.
  - **A row of houses** (`rowOfHouses`; the inspector's "Houses in a row" and "Add n more beside wall w"): the
    selected house again and again out of the wall shown in the wall view, each a new building with the house's
    whole record (its facades and materials with it), wall to wall – the walls between them party walls; the row
    ends before a building that stands.  One step.
  - *Windows after a resize* (validation's finding): the windows by rule are laid out anew by `wallLayout` whenever
    the building is drawn; a kept house's shader windows follow the scaled facade numbers; what was put on a wall
    by hand is kept on the wall (clamped) or, where it no longer fits, not drawn – the record keeps it.
  ~~Not yet: a model's real roof shape~~ (2.6.0: kept, see above – a *chosen* roof form is still one of the seven),
  ~~a patterned row of houses~~, ~~a party wall's blank part only where the neighbour stands~~.
  Not built (2.6.0): the cut of an outline against buildings of tiles that are not loaded; a kept house whose
  corner is pulled or whose outline is cut keeps its roof (it is made anew then); the roof's line of a kept house
  in the wall view (the drawing ends at the eaves); ~~a garage's door that opens~~ (2.6.0, lane g: "Add" → "Garage
  door on a wall", 5.8.2); a picture per roof face.
- **A copy turned** (the paste tool's "Turn the copy", 15° a step; `pasteThings(…, turn)`), and **copies along the
  road** (`repeatAlongRoad`; in the line tool: "This side / Other side / Both sides in turn" – a side chosen arms the
  tool, and the tap that follows says where the copies end: every *d* metres from the things towards that place, as far
  as it; the function without an end puts them both ways): every *d* metres both
  ways along the road the things stand at (the nearest centre line within 40 m), as far as that one road goes between
  its junctions, each as far from the middle as the original and turned with the road – across the road turned
  round. Not over a junction into the next road, and no snapping of a pasted copy to a road's direction.
- **Patterns (B5, 2.3.0, lane F;** `src/editor/tools/pattern.{h,cpp}`, `src/ui/editor/pattern.{h,cpp}`, the area tool of
  `ui/editor/library.cpp`; `tests/editor_patterns_test.cpp`, `tests/game_editor_collision_test.cpp`**):**
  - *Fill an area* ("Add" → "Fill an area"; the wood's tool generalised – "Wood in an area" is the same tool with
    trees): what goes in – a street lamp, a mirror, a bollard, a bench, a bin, a parked car, a tree, or the copy –,
    how far apart, in rows or scattered, and in rows how far each lies off its point (exactly / a little / much: 0,
    15 %, 35 % of the spacing) and how the rows are turned (15° a step; each thing turned with them). `fillPlaces`
    lays a grid in the outline's own frame, centred in its box; scattered is the wood's `treePlaces`. None on a road
    (but cars). Plain `add`s, at most 3 000 a step.
  - *Mirror* (the inspector of several things): across the middle of the road they stand at (the nearest centre line
    within 40 m) – else the north–south line through their middle –, in place (`set` of x, z, yaw; del + add into
    another tile) or as copies; the facing is mirrored as a mirror does it (a bench facing the road on this side faces
    it from the other).
  - *A road's cross-section onto the other roads selected* (several roads: the road's inspector, "This cross-section
    onto the other roads"): lane A's model – `sectionOf` / `sectionChange` / `turned` (a road running the other way
    gets it turned) – through `Editor::changeRoads`, one step, the junctions follow as for the strip.
  - *A building's facade onto the others selected* (several buildings, the one selected first is the source): windows
    by rule, the walls' style and colour, the roof's style and colour, steps, and door, balconies, shop front on the
    same wall (by its place in the outline) at the same share of its length – where the wall is long enough. A
    building of the map changed for the first time gets its whole record (as `changeBuilding`).
  - *Stamps*: "Keep as a stamp" (several things, or one: a name – the only place that asks for the keyboard) keeps the
    placed things and the collision shapes round their middle in `fahrsim2.editor.stamps` on the device; "Add" lists
    them, a stamp pressed is the copy's tool (put down at every tap, turned in its bar); "More" → "Stamps": put down,
    delete. Stamps are the player's, not part of a patch (what is put down is).
  - *Not yet:* stamps in `plat::blobs()` and in the asset library (B4), ~~a patterned row of houses~~ (2.6.0, lane
    b: `rowOfHouses`), fill along a road's side only ("repeat along the road" does it for one row).
- **Things here** (the magnifying glass in the bar): what stands within 150 m of the place looked at, the nearest first, by kind with counts; a
  row pressed selects the thing and moves the view to it; "select all of these".  (2.5.0, lane z) While the sheet of
  what was picked from it is open, the list folds away (`Shell::foldForSheet`, as "Rails, stops and lines" does) and is
  back, of the same kind, when the sheet is closed; not while things are being added to the selection (the list is
  what they are picked from there).  (`editor_things_test`.)
- **Parked cars**: the tile's cars are a list (`UnpackedTile::parkedCars()`, from the sections `parked`/`parkedK`)
  that patches change as kind `parked` (x, y, z, yaw, model, colour): one of the map build's cars taken away or
  recoloured, one put there for good in any of the four models the game has as parked cars and its twelve colours.
  The collision walls of the outlines follow (`patchCarWalls`, in `Game::onTile`). The driveable vehicles' models
  (bus, lorry, tractor …) are animated models of the player's vehicle and are not placeable yet (B4).
- **Fuel stations and retile**: `Game::onTile` runs the service stations' code again for a tile made anew; the
  station's model goes and comes back once, cleared roofs and outlines stay cleared. One fault was found and fixed:
  `clearRoofs` took trees under a station's roof out of the list without their numbers (`treeIds`), so every later
  tree of such a tile carried its neighbour's number and an edit of one tree changed another. (`service_roofs_test`: a
  station's roof over one of two trees on the small test map – seen failing with the fix taken out.)

### 4.9 Live regeneration – what each edit rebuilds

The dirty set of an op is derived from the schema's `affects`:

| `affects` | Example edits | Rebuilt | Cost target (phone) |
| --- | --- | --- | --- |
| `none` | notes, lesson texts, prices | nothing | – |
| `rule` | limits, zone, access, urban, lit, bans, roles, area rules, event rates | the edge/node record via `World::replace` → lanes' limits, rule monitor, traffic; no picture | < 2 ms |
| `signal` | phases, offset | the controller record; `SignalSystem` re-reads that controller | < 1 ms |
| `tile-list` | signs, objects, trees, cars | the tile's lists → re-announce the tile (`onTile(false)` then `onTile(true)`), later narrowed to the layer concerned | 5–30 ms per tile, one tile per frame |
| `road-mark` | lane count within the same width, markings, crossings, road text, parking marks | `World::replace`; mask + regenerate **paint** of the edge and its two junctions | 10–40 ms |
| `road-section` | widths, pavements, kerbs, verges, medians, parking strips, calming | the above + **ground** of the edge, its junctions and the arms that meet there (their cuts move); terrain conform in the cells within 6 m; proxies; collider segments | 30–150 ms, sliced |
| `road-line` | centre line, node moves, split/join, new/removed road | the above for every edge at the touched nodes; heights along the line (`elevation`), terrain conform; signs that hang on the road follow by their edge-relative address; the route overlay (new/closed edges) | 0.1–0.5 s, sliced over frames |
| `bldg` | move, scale, rotate, roof, colours, footprint | mask the building's triangles, regenerate its mesh with facade numbers (windows re-laid by the shader), its ring, its fdet | 5–30 ms |
| `terrain` | brush, mountain, flatten | `hgt` of the touched tiles → their terrain meshes; things that stand on the ground get their heights again on re-announce; roads **keep** their own heights unless "roads follow" is on | 20–60 ms per tile |
| `cover` | forest, remove grass, paved | `cov` cells → the tile's cover texture; grass (`Grass::add`) | 10–30 ms |
| `rail` | track path, single ↔ double | `rails` list → rebuild `RailNetwork` and `RailTraffic`; track meshes (mask + regenerate `struct`/`ground`) | 0.2–1 s (the whole region's list; done once per gesture) |
| `transit` | stops, lines | stop models (re-announce), lines/timetable objects rebuilt | 50–200 ms |

As built (R1, first stages – `src/editor/tools/roadregen.{h,cpp}`, `TileManager::overlay`): after a `set` on a road
whose members show (`roadMemberShows`: lanes, widths, pavements, sides, arrows, marking flags) the editor marks
the road, the whole junctions at its ends and every road that meets there; takes their **footprints as the world
has them before the first change** (the road's line between its cuts, out to pavement + skirt; the junction's ring
grown by its corners' pavements) – that is what the tiles' baked `ground` and `mark` hold of them, and it is masked
out; then meshes everything marked so far together (`gen::RoadMesher`: surfaces, kerbs, pavements, verges, junction
areas and corners, lane and edge lines, stop and give-way lines, arrows, cycle lanes, bay lines, crossings) and puts
each tile's part in as one overlay mesh per layer, with the tile's own material and under the layer's name (so picking
and the layers switch see it as the road).  A tile that comes again gets its part again.  With them (R1 round 2):
the **street detail** of `streetpaint.ts` (`worldgen/streetpaint`: shark teeth of tables, build-outs from the road's
`bo`, zigzags, road texts, mouths over a pavement, cycle crossings) and the **medians' ground** (`worldgen/median`);
of a **bridge** the structures (deck sides, parapets, piers) are meshed by themselves and put in as the tile's
`struct` overlay, the tile's own structures masked within the bridge's footprint (+1.5 m; a structure of something
else in that footprint – a bridge crossing it – goes with it).  Paint a patch takes away (lane B, `editor/tools/
baked`) is left out of the paint made anew, too (`RoadRegen::paintGone`).  **A road made wider moves its junctions'
corners**: the step that changes `w`, `sl` or `sr` also sets where the roads that meet there end (`ca`, `cb`) and the
corners' radii (the node's `fr`) as the map's build would (`world/cutsanew`, `road.h` `junctionCutsFor`), and the stop
lines follow: `Arm::stopS` is the mapped line (`ArmJson.sl`, kept as `Arm::stopRec` – before, `nodeRecord` wrote the
computed `stopS` back as `sl`, so a line once pushed out by a wider junction stayed out) or the junction's rim,
whichever lies further out.  Not made anew: traffic islands (`islands.ts` reads OpenStreetMap's areas and tags,
which the game does not have – a masked island is gone), frontage and verge trees of `roadside.ts` (they stand beyond
the masked footprint and stay as baked; of `roadside.ts` only `kerbedBox` is translated, for the build-outs), the
trees and parked cars of build-outs and medians (things of the tiles' lists: they stay where the map has them),
`roadextras.ts` (it derives `cm`, `mk`, `bo` from OpenStreetMap tags when the map is built – the game reads its
results from the records; nothing to make anew), the beacons and shrub beds of build-outs (structures: the baked ones
stay), the parapets' collision walls (the tile's list), the **terrain's conforming to a wider road** – the terrain is
the tile's baked height raster; R5 changes it at run time (5.8 "As built (R5)") but nothing calls it when a road is
made wider: a road made wider on a slope has the terrain's own edge where the map put it (a verge may be buried or
float by a few centimetres up to the height difference across the new width) – "Sink the ground under this road" in
its inspector, or the validator's `groundOverRoad`, lays it under the new width –, and
time slicing (a change is meshed in one go; the sets are small).

**At load** (a player who plays with a patch, the editor never opened): the applier keeps, for every road a patch
changed in a way that shows, the record the map's files have of it (`PatchSet::netBase`); when such a road comes
into the world (`Game::editorRoadsCame` → `Editor::roadsCame` – the editor's core is made then, without its screen)
it is marked as above with a footprint as wide as that record (what the tiles show) and meshed anew.  A patch with
such a change names `regen-road` in its `needs` (`patch::describe`).

**The buildings' mesher (B1, first part – `src/worldgen/buildings.{h,cpp}`, `src/worldgen/facadedetail.{h,cpp}`,
lane B):** ts:`tools/mapgen/buildings.ts` and `facadedetail.ts` translated into `fs::gen` – `addLod2Buildings`
(a model's wall and roof polygons with their facade numbers, what was seen on site: colours, styles, roofs made flat,
models left out, the published list; walls with measured windows, doors, balconies, shop fronts, plinths into `fdet`
and `bldgObs`), `flattenRoof`, `steepestRoofNy`, `styleFor`, `fallbackHeights`, `extrude` (walls, gable and hip roofs
on rectangles, flat lids), `ccw`, `FootIndex`, `addOsmBuildings` (OpenStreetMap footprints where no model covers them,
the buildings added from the aerial pictures), the palettes and the seed; `matchWall`, `emitWallDetail`.  Not
translated: `lod2Units` and the readers of the observed lists (the pipeline's files, which no game has – the lists are
arguments).  One addition of the game's: `Extrusion::ridgeAxis` (the way a ridge runs, chosen in the editor; without
it the original's rule).  Proven as R1 was: `tools/diff/worldgen_buildings.ts` takes 227 buildings within 140 m of a
place in Baunatal out of the map's tiles (each face of the tile's building mesh back as a polygon, walls with their feet
on the ground again, the collision ring as the footprint), gives them to the original's mesher as models (with real
entries of the observed lists, rules for measured walls, a part "as published") and as OpenStreetMap footprints (kinds,
levels, heights dealt out; a municipality with a hole; added buildings with gable, hip and flat roofs), and writes what
it was given (`tests/fixtures/worldgen-buildings-in.txt.gz`) and what it made (`worldgen-buildings.txt`, 482 lines:
each model, each footprint and each added building by itself, then all of them per tile);
`tests/worldgen_buildings_test.cpp` gives the port the same and compares line by line – it needs no map.

How it stays fast: (1) **dirty sets are small and exact** (refs → tiles/chunks); (2) **previews while dragging,
regeneration on release**, debounced; (3) regeneration jobs run in **time slices** between frames with a budget
(the pattern of `MapLoader::update(…, budgetMs)` `loader.h:121`), newest request per thing wins; (4) regenerated
geometry is **separate overlay meshes per tile and layer** (same materials, so the picture matches) while the baked
meshes only lose triangles through an index-buffer mask – nothing baked is rebuilt or re-uploaded as a whole;
(5) the mask of a road is "triangles whose centre lies in the old footprint of the dirty edges/junctions" (computed
from the *base* records, so it is stable under repeated edits), exact once tiles carry owner runs (slice G6);
(6) far tiles are not regenerated until they come into view – the op list is the truth, the meshes are a cache.

### 4.10 Limits on a phone

The browser build may grow to 2 GB (`CMakeLists.txt:90-92`), a phone tab dies long before; the game's own load is
the baseline. Editor budgets, enforced with a visible meter ("edit memory") and soft refusals:

| What | Phone | Desktop |
| --- | --- | --- |
| Tiles kept while editing (view radius) | 600 m in Top, 900 m otherwise (`TileManager::viewRadius`, 1400 in play) | 1400 m |
| Overlay (regenerated) geometry | 150 000 triangles | 600 000 |
| Pick proxies | built only for tiles within 500 m | all loaded |
| Aerial drape | one 2048² texture, 16 source tiles cached | 4096², 64 |
| Session ops in memory | 5 000 (older steps are compacted into the saved patch and drop out of undo) | 50 000 |
| Imported texture | ≤ 1024² (downscaled on import) – *the preset "phone"; since 2.6.0 the player's to set, below* | ≤ 2048² – *the preset "desktop"* |
| Imported model | ≤ 20 000 triangles, ≤ 2 MB – *preset "phone"* | ≤ 100 000, ≤ 8 MB – *preset "desktop"* |
| Patch file | warn at 8 MB (*the player's to set*), refuse at 32 MB (the server's limit) | same |
| Overlay regeneration at load, per tile (playing with patches) | ≤ 25 ms per frame slice, at most one tile per frame; a tile with more than ~300 m of regenerated road is flagged "better baked" in the report | same |

**As built (2.6.0, lane t) – the limits for imported files are the player's** (request 6: "currently hard fixed at
8 MB, want sometimes more / or disable limit"; `world/assets.h` `ImportLimits`, test `asset_limits_test`).  The three
rows above are presets now: **phone**, **desktop** (what a device gets until its player says otherwise), **large**
(64 MB models, 500 000 triangles, pictures of 4096 and 16 MB, the patch's word of warning from 32 MB) and **none**
(nothing is refused, nothing made smaller).  Each value by itself – a model's file, its triangles, a picture's file, a
picture's longest side, where the patch's warning begins – with − / + in steps of two (… 512 MB, 1 GB, no limit);
0 means no limit.  Kept on the device (`fahrsim2.editor.limits`); "This device's own limits again" forgets them.
Where: More → Assets → the tab **Limits**, reached from the library's line "Limits now · …" and from the sheet of an
import that is over one ("Change the limits").  An import over a limit is **not just refused**: its sheet says what
it weighs when drawn (`importMemory`: each picture's pixels × 4 and a third for the smaller copies, the triangles'
corners), and offers **Reduce** – its pictures drawn again at half their longest side, a model's inside its `.glb`,
which is packed anew (`reduceImport`, `gltf::rebuildGlb`) – as often as one likes; triangles are not reduced (their
number is shown; the limit can be raised).  A word of warning stands in the sheet from a quarter of what the device
can spend on imported assets (96 MB on a phone, 768 MB else – an estimate, not a measurement of the browser), and in
the limits' sheet whenever they are above the device's preset.  **The server's limit is not the player's**: a patch
that is uploaded may be 32 MB (`PATCH_BYTES_MAX`, `store_upload.cpp`) whatever the device allows – said in the
limits' sheet and beside a patch that is larger, with "download it as a file instead".

### 4.11 Storage on the device

As built in F3: everything is JSON text in localStorage, beside the settings – `fahrsim2.editor.session` (the open
session: its steps and the cursor, written after every step – `src/editor/session.h`), `fahrsim2.editor.patches`
(the list: id, title, when, region, operations, on/off, sent and the server's state) and `fahrsim2.editor.patch.<id>` (a finished patch as its
`*.fspatch.json` text; at most 1 MB – `src/patch/store.h`), and – the editor's own choices, never part of a patch –
`fahrsim2.editor.aerial` (the picture from the air: which source, the own service's address, how it is shown –
4.12) and `fahrsim2.editor.snap` (the snapping sheet – 4.8). At the next start `App::ownPatches` puts the stored
patches of the region that are on, and the session in progress, into the map's set before the first chunk is read.

(R5 as built: a patch with changes of the terrain is kept as JSON text with its numbers in base64 – a mountain is a
few tens of kB, so localStorage still does.)  Later, with the first patches that carry large binary sections (B4
assets): `plat::blobs()` – named byte
blobs, IndexedDB in the browser, files in the app's folder natively – for `ed/patches/<id>`, `ed/assets/<hash>`
(imported files, shared by patches) and `ed/stamps/<name>`; localStorage then keeps only the list.

As built (B4, lane G): `plat::blobs()` (`external/progressive-engine/src/platform/plat.h` `Blobs`: get / put / remove / keys, each a task) – IndexedDB
in the browser (database `fahrsim2`, store `blobs`; `library_fahrsim.js` `fsp_blob`), files in a folder natively
(`plat::native::keepBlobs`; the SDL app keeps them beside its localStorage in its pref folder), memory in tests.  It
holds the bytes of the player's imported assets under `ed/assets/<sha256>`; their list (meta, licence, a small
picture as a data: address) is `fahrsim2.editor.assets` in localStorage (`patch::Assets`, `src/patch/assets.h`).  The
patches themselves stay JSON text in localStorage – an asset is named in a patch by its id, its bytes are added to
the file only when it is made (`patchFile`), so a patch with a model of 2 MB is still a few kB on the device.

### 4.12 Aerial compare

- **Source.** The game's own layer: the states' orthophotos at 0.2 m/px where a state publishes them openly, in the
  map's frame without reprojection (`docs/AERIAL.md` table: 14 states, licences from "no restriction" to CC BY 4.0
  and dl-de/by-2.0 – all allow deriving data with attribution), credits shown in the corner as the big map does.
  Sentinel-2 (10 m/px) is too coarse to trace a house and is shown only as orientation. "Satellite" in the request is
  therefore **aerial photographs** in practice.
- **Where no free source exists** (Hamburg, Sachsen-Anhalt until its CORS header is fixed, every region abroad until
  its national open service is checked the way AERIAL.md checked the German ones – candidates to check: basemap.at
  Orthofoto, swisstopo SWISSIMAGE, PDOK Luchtfoto, IGN BD ORTHO, Luxembourg's and Belgium's open orthophotos), the
  project's rule applies – support, don't leave out:
  1. **the user's own service**: a WMS / WMTS / XYZ address typed into the settings, with the user's own key if the
     service needs one (kept on the device, never written into a patch), with a note that the service sees the IP and
     the area;
  2. **the user's own files**: a JPEG/PNG with a world file (`.jgw`/`.pgw`) or placed by hand with two reference
     points ("tap a corner in the picture, tap the same corner in the world", twice); kept in `ed/assets`, never
     uploaded;
  3. links out: the same place in the state's geoportal / OpenAerialMap / the user's map app.
  For (1) and (2) the editor asks once per source "May map data be derived from it?" and records the answer and the
  source's name in the patch (`sources[].derive`); ops traced with a source carry `src`. The admin sees it in the
  report and decides. Commercial imagery whose terms forbid deriving (the reason `docs/MAP_DATA.md` of the original
  gives for not using it) is thereby neither silently used nor made impossible to look at.
- **How it is shown.** (a) *Drape*: the pictures for the view rendered into one texture and laid on the terrain and
  road meshes by world x/z (a patch of the tile materials, as the season hook does – `TileManager::setMaterialHook`
  `tiles.h:65`), with an opacity slider; (b) *swipe*: a vertical divider dragged across the screen, picture left,
  world right; (c) *blink*: hold a button to flip; (d) *outlines over the picture*: buildings, kerbs and markings of
  the world as lines on the pure picture – the mode for tracing footprints and checking pavements. All in the Top
  camera, where a drape is true to scale.

**As built (S6, second part;** `src/ui/editor/aerial.{h,cpp}`, `tests/editor_aerial_test.cpp`**)** – "More" →
"Picture from the air":

- *Off until switched on.* Every picture is fetched by the player's browser from a service that learns the IP
  address and the area: the panel says so, the picture is off whenever the editor is opened, and switching it on
  puts the view above (the only view a picture is true to scale in; from the side the layer is hidden).
- *Sources.* **Open aerial photos** – the game's own layer (`reality/aerial.h`): the 14 states' open orthophotos
  with Sentinel-2 under them, each state's credit in the corner while its pictures are on the screen; where no
  state has open pictures (Hamburg, Sachsen-Anhalt) the panel names the state's own portal, and it always links the
  place looked at in OpenStreetMap and OpenAerialMap ("This place elsewhere" – to look at, in another tab). **My own service** – an
  address typed in: a WMS (it must speak EPSG:25832, the map's frame – asked on the game's tile grid) with its
  layer, or tiles by `{z}/{x}/{y}` (Web Mercator, laid onto the map's frame by their corners as Sentinel's are);
  its name and licence as the player says them. The address – with a key, if it has one – is kept on the device
  (`fahrsim2.editor.aerial`) and never written into a patch. **My own picture** – a JPEG or PNG chosen from the
  device, placed by its world file (`.jgw` / `.pgw`, six numbers, in ETRS89 / UTM 32N) or, without one, laid into
  the view and **fitted by two points** (a place tapped in the picture, then where it is in the world – twice: the
  picture is moved, turned and scaled). The picture stays in memory for the visit; it is neither uploaded nor kept
  (keeping it needs `plat::blobs()`, 4.11).
- *How it is shown.* **Over the world** with an opacity (a slider, 10–100 %), **side by side** (the picture left
  of a divider that is dragged by its knob – or by the slider – the world right of it), **alone** with a button
  that shows the world while it is held ("blink"). Outlines of the world over the pure picture are not built.
- *Where it lies.* The layer is a 2D canvas of the page over the game's picture, drawn north up for the place
  looked at and laid onto the page by where the camera sees that place and two places beside it – so it follows
  the view however it is turned and zoomed (to a pixel and a half over the screen, the test says). It is **flat**:
  not draped onto the terrain (the design's (a)). On sloping ground, and for what stands above the ground, the
  picture is off by height ÷ viewing distance × the distance from the middle of the screen – a metre or two at the
  edge when looking at a hillside from 200 m. What is traced should be looked at in the middle of the screen.
- *Provenance.* While a picture is shown, every step made names it: each operation gets `src` (the source's id)
  and the patch lists it in `sources` – `{id, name, licence, derive}`: a state's survey by its name and licence
  (`derive: true` – all of them allow it with their credit), the own service by the name and licence the player
  typed and the answer to "May map data be derived from it?" (asked in the panel: yes / no; not said: no member),
  a picture file by its file name. Sources no operation in force names are not listed (`Session::doc`); a patch
  opened again keeps its list. `patchtool check` / `apply` print them, so the admin sees what was traced from what.
  Sentinel-2 alone (10 m a pixel) is no source to trace from and is not noted.
- *Not built (left of S6):* ~~the drape onto the terrain meshes~~ (**built in 2.6.x, editor lane – below**); ~~outlines over the picture; WMTS capabilities and services in other
  frames than EPSG:25832; the national open services abroad; keeping a picture file between visits~~ (**2.6.0, lane x,
  below**); a setting `editorAerial` (the choice lives in its own entry on the device instead – the settings' header
  is read by nearly every file).
- **As built (2.6.x, editor) – the picture on the ground:** a fourth way of showing it, **"On the ground"**
  (`AerialPrefs::mode` "ground"): the panel draws its picture north up into its canvas as before, for a square round
  the place looked at (twice what the screen shows there, 160 … 3000 m, in steps of √2; its middle in steps of a
  quarter of it, so it is not drawn anew every picture), and that canvas is the texture of a grid of 97 × 97 points laid
  onto `TileManager::heightAt` 12 cm over the ground (`src/render/aerialdrape.{h,cpp}` `AerialDrape`, hung into the
  game's scene; unlit, the slider's strength, no fog, no shadow, pushed towards the camera by the depth offset so the
  terrain's own triangles do not show through). Points whose ground is not loaded take their neighbours' height and
  the grid is laid again a second later. It is a mesh of its own, not a pass of the tiles' materials (those stay the
  renderer's and the look's), so it works from every view, the side view too, and on slopes the picture is where the
  ground is. Tests `editor_lane26x_test` (the grid on a hill, ground missing, the strength), `game_editor26x_test` (real
  map: from the side view, its points on the terrain round the car).
- **As built (2.6.0, lane x;** `src/ui/editor/aerial.{h,cpp}`, `src/reality/aerial.cpp` `s2Url`, test
  `editor_aerial26_test`**):**
  - *The world's outlines over the picture* (a switch, on as it comes, kept on the device): the buildings' outlines (not
    those the patches took away) and both kerbs of every carriageway round the place looked at (as far as the screen
    reaches, at most 400 m) as thin lines over the picture – yellow and cyan –, in every mode, for tracing footprints
    and checking pavements.
  - *WMTS:* an address of a service's capabilities ("…WMTSCapabilities.xml", "SERVICE=WMTS") has "Read the service's
    layers": its layers that have a tile matrix set in Web Mercator (EPSG:3857 / 900913 / GoogleMapsCompatible) are
    listed by title; one tapped becomes the own service's tiles – by the layer's own template (REST: `{TileMatrixSet}`,
    `{Style}`, `{TileMatrix}`, `{TileRow}`, `{TileCol}`) or by key and value at the service's GetTile address (a matrix
    named "<prefix>:0" keeps its prefix). A layer only in other frames is left out.
  - *A WMS in another frame:* the own WMS's frame is chosen – the map's (UTM 32N, as before), Web Mercator (EPSG:3857)
    or latitude / longitude (EPSG:4326, WMS 1.3.0's order) – and asked as tiles of Web Mercator, each by its box in that
    frame (`{bbox}`, `{bbox4326}` in the address – `s2Url`), laid onto the map's frame by their corners as Sentinel's
    are. Other frames (UTM 33N, Gauß-Krüger) are not offered: their pictures are turned against Web Mercator's and
    would have to be warped.
  - *Open services of the neighbouring countries* ("Open aerial photos of the neighbouring countries", each a tap that
    makes it the own service with its name and licence and "may be derived": yes): Austria (basemap.at Orthofoto, CC BY
    4.0), Switzerland (swisstopo SWISSIMAGE, free with the source named), the Netherlands (PDOK Luchtfoto, CC BY 4.0),
    France (IGN BD ORTHO via the Géoplateforme, Licence Ouverte 2.0), Luxembourg (Geoportail, CC0), Czechia (ČÚZK
    Ortofoto, CC BY 4.0) – tiles of Web Mercator, each address answered with a picture when this was written; the
    licences as their providers state them.
  - *The picture file kept between visits:* its bytes in the device's store of large files (`plat::blobs`,
    `ed/aerial/picture`), its name, how it lies and "may be derived" with the panel's choices; the next visit has it
    back where it lay; "Forget the picture" takes it off the device. A store that is full keeps it for the visit only
    and says so.

---------------------------------------------------------------------------------------------------------------------

## 5. The UI

### 5.1 Frame

```
 PHONE (landscape, as the game is held)                       DESKTOP
 ┌──────────────────────────────────────────────────────┐     ┌────┬──────────────────────────────────┬─────────┐
 │ ✕  ↶ ↷   Schulstraße ▸ lane 2      ◧ layers  ⋯  Done │     │tool│ ✕ ↶ ↷  breadcrumb      layers Done│ list /  │
 │┌──┐                                              ┌──┐│     │bar │                                  │ layers  │
 ││☝ │                                              │⌖ ││     │    │                                  ├─────────┤
 ││✥ │              (the world – free)              │▦ ││     │    │            the world             │inspector│
 ││＋│                                              │🛰 ││     │    │                                  │         │
 ││✎ │                                              │📏││     │    │                                  │         │
 │└──┘                                              └──┘│     │    ├──────────────────────────────────┤         │
 │ hint: drag a knob to change a width · two fingers pan │     │    │ hint line · findings (3) · memory │         │
 │▁▁▁▁▁▁▁▁▁▁▁▁▁ inspector sheet (peek / half / full) ▁▁▁▁│     └────┴──────────────────────────────────┴─────────┘
 └──────────────────────────────────────────────────────┘
```

- Left rail: the tools – select ☝, move ✥, add ＋ (opens the "what" sheet), draw ✎ (road / area / footprint / rail /
  route, the last used on top), and the tool of the selected kind (road section, sign changer, programme …).
- Right rail: camera ⌖ (top/orbit/fly/walk), layers ▦, aerial 🛰 (source, opacity, swipe), measure 📏, snap, findings.
- The inspector is a bottom sheet with three heights on a phone; "peek" shows the thing's name, its three most used
  properties as chips and the kind's main tool button – most quick edits never open more.
- `⋯`: patches (manager), notes list, settings of the editor, help. `Done`: the save flow.

As built in F3 (`src/ui/editor/shell.{h,cpp}`, `web/css/editor.css`): one bar at the top – ✕ leave, ↶ ↷, the
number of changes, the view (from above / from the side), ＋ add (sign, lamp, tree where the view looks), ▦ layers,
☰ changes, Done – with the panels of add, layers and changes opening under it; the inspector as the sheet at the
bottom (a column at the right from 900 px), with "Move", "Duplicate", "Delete" and one row per property: a stepper
for numbers and angles, big buttons for choices, a text field for names and for a sign's plates. A transparent layer
of the editor's own lies over the whole picture and takes the fingers (a tap selects, a drag turns the view or – in
the view from above – moves it, two fingers move and zoom, the wheel zooms; with "Move" on, a drag puts the selected
thing where the finger lets go), so nothing of the drive's controls underneath gets them. The left and right rails
and the peek height of the sheet come as the tools that fill them do.

Since S5 the bar's buttons carry **drawn icons** (`src/ui/editor/icons.{h,cpp}`: small SVG line drawings of the
editor's own, in the button's colour – no letters or symbols of a font, which differ from device to device), each
with its meaning as title and accessible name; `iconButton` makes any button of the editor (icon, words, title).
The bar ends with `⋯` **More** – a panel for what is no tool of the bar: "My patches" (the manager of 3.7) now,
the notes, measuring and the picture from the air as their slices come. The counter reads "Changes: 3" – a
counted text is written with the number behind a colon, as the base dictionaries do ("Sent: 2"), so that no
language needs a plural form the program would have to choose.

After the first look at it in a browser (390×844, 844×390, 1280×800): on a phone held **upright** the bar is two
rows (leave, undo, redo, the count, Done – under them the tools), a panel ends above the inspector's sheet; held
**sideways** the inspector is a column at the right as on a wide screen and the panels open beside it. While a tool is
armed (an outline drawn or pulled, the tape, a route) the sheet is away on a phone: the picture is the tool's. Switches
are drawn boxes (`ed-tick`, icons `tickOn` / `tickOff`), rows of worded buttons wrap rather than cut their words, and
"alone" of the picture from the air has its hold button on the picture too (the panel covers a phone's picture).
Outlines are drawn on the ground itself, so that a corner is taken in hand where it is seen.

### 5.2 The "Edit" offer and first use

*As built (2.6.0, lane s):* **first-use cards** (`ui/editor/cards.h`, drawn by the shell under the bar, out of the
picture's middle): the editor's own card the first time it opens ("Select several" moves many things together;
"More" has a search), a placed thing's ("Collision … Edit collision" further down its sheet), a house's ("Put a
door", then the wall – an existing house too), a road's (its lanes, parking and pavements are in "Cross-section") –
each once per device ("Got it"; kept under `fahrsim2.editor.cards`), none while a panel, a tool or a question is open;
"Show the tips again" is found by the search. **The search of "More"** (`ui/editor/commands.h`): a field at the top
of the panel; every word typed must be in a command's name, its explanation or its English key words (case
ignored, also Greek and Cyrillic) – "collision", "door", "several" find the three things the user of 2.5 asked for
and did not find, with a line that says where the control is; a tap does it or says so in the hint line. The
commands are the entries of "More" and `ShellHost::commands`. Test: `editor_shell26_test`. *Not built of F3's
list:* ~~a 3D outline of the selection (the ring at its foot stays), per-change revert in the Changes list, the
"world runs" toggle~~ – built in 2.6.0 by lane x, below.

**As built (2.6.0, lane x) – the shell's leftovers of F3.**
- **One change taken back by itself** (`editor/revert.cpp`, `Editor::revertStep`; test `editor_changes26_test`): every
  row of the list "Changes" has a "Take back" button. The step leaves the changes in force and is kept where the
  undone ones are, so "Redo" brings it back; the world is made anew from the map's records as an undo does. What
  builds on it goes with it (`Editor::stepFollowers`): a later change of the same thing (its `was` is what it saw), a
  change of a thing the step made, any later change of roads after one that changed how the roads hang together
  (cut, joined, drawn, deleted, reshaped), later changes of a tile's list after a deletion in it. Then the button asks
  once more ("Take back with n more"; the hint line says how many) before it does it.
- **"The world runs"** (panel More, found by the search too; `Game::stepEditWorld`, test
  `game_editor_leftovers26_test`): while it is on, the lights, the trams, the traffic and the people are stepped
  round the place the editor looks at (as the watcher's view steps them, 40 m above the ground – nobody brakes for
  the camera); the player's own vehicle stands as an obstacle. Off again when the editor is left. "Let the lights
  run" of a programme's sheet stays (lights alone).
- **What is selected, in three dimensions** (`ui/editor/selbox.h`, tests `editor_selbox26_test`,
  `game_editor_leftovers26_test`): the edges of the box the selected thing stands in – a round thing's cylinder –
  drawn over the picture through the camera (a `path.sel3d` of the outlines' layer): a model's bounds, a lamp's or a
  sign's height, a tree as high as it is, a parked car's box, a house as high as its walls where it was met, a
  collision shape from its foot to its top. It goes along while the thing is moved, and is found anew when the thing
  changes. The mark at its foot stays; roads, areas and the ground keep the outlines their tools draw. (Not the
  design's "meshes drawn again with an edge shader" – a box, which also says the size of things that are thin.)
- **"May map data be derived from it?" is read** (`patch::notDerivable`, test `editor_changes26_test`): a patch with
  a change traced from a source that says no is kept and handed out as a file, but not sent to a server – "Done"
  says so before it is pressed, `patch::sendPatch` refuses before any request (`not_derivable`), the patch manager
  and the drive's tip say why.

Tap in the drive → the bar now reads `⤓ Teleport here · 🚗 Drive there · ✎ Edit`. First use shows three cards (what a
patch is; nothing changes for others until an admin applies it; where the file goes). The offer can be switched off
in the settings ("World editor: offer on a tap").

### 5.3 Adding things

`＋` opens a sheet of categories with pictures: Road · Pavement / path · Crossing · Sign · Traffic light · Lamp /
mirror / furniture · Tree / forest · Building · Parking · Car · Area / zone · Rail · Stop · Route · Lesson place ·
Note · From library. Choosing one arms the matching tool at the tapped place (for the context ring) or waits for a
tap. "From existing": any selected thing has "duplicate" and "use as template".

### 5.4 The asset library

Tabs: **Built-in** (every kind the game can generate, as cards with a turntable picture: signs by family, lamps,
shelters, cars by model, roof and wall styles, ground materials, tree kinds) · **Mine** (imported textures and models,
stamps) · **In this patch** · **Poly Haven**.

- **Import**: pick a file (`plat::pickFile`): textures JPEG/PNG/WebP (one colour map; optional normal/roughness maps
  are accepted and ignored until the renderer has them – 2.6.0: drawn, "Detailed materials" below), models **glTF binary (`.glb`)** – static meshes, node
  transforms, base colour factor and texture; no skins, no animation. The import sheet shows size, triangles, the
  model on the ground with a 1.75 m figure for scale, lets one set scale, up axis, ground offset and a simple
  **collision shape** (none / box / footprint ring / disc), and asks for the **licence** (CC0 · CC BY 4.0 with
  author · own work, released as CC0 or CC BY 4.0 · other/not free). "Other/not free" assets may be used on the
  device and are **not embedded** in patches that leave it: the patch names them by hash and name, other players
  see a neutral placeholder and the asset's source link – supported, not left out.
- **Poly Haven**: every asset there is CC0. Two ways: (1) always – a link to polyhaven.com, the user downloads the
  `.glb` / 1k–2k texture there and imports it; the import recognises the file name and fills in licence, author and
  source link; (2) a browse panel over Poly Haven's public API (categories, thumbnails, one-tap import at 1k) –
  **only if their API terms allow use from this game** (it may be used commercially; to be checked before the panel
  is built, open question 4). NOTICE.md gets a section listing embedded third-party assets per published patch.
**As built (B4, lane G – `external/progressive-engine/src/engine/gltf`, `src/patch/assets`, `src/render/assetmodels`, `src/editor/tools/{asset,
polyhaven}`, `src/ui/editor/assets`; tests `asset_import_test`, `editor_assets_test`, `game_assets_realmap_test`).**

- **Where:** "More" → "Assets" (a panel with the tabs *Mine*, *In this patch*, *Poly Haven*); "Add" has a tile
  "Imported model"; the inspector of a thing has its model, its size, "Another model" / "Use an imported model" and
  "Its own shape again"; the inspector of a building "Imported pictures": on the walls, on the roof, how many metres
  one picture covers; several things selected: "Use an imported model for them".  There are no built-in cards (the
  "Add" panel of S3 is that); the stamps of B5 are reached from *Mine*.
- **Import** (`readImport`): `.glb`; a `.gltf` only when everything is inside it (data: addresses – a .gltf with
  files beside it is refused with the advice to take the .glb: the browser's file input hands over one file);
  PNG / JPEG / WebP.  A picture larger than the limit's side is drawn smaller into a canvas and kept as JPEG.  The
  sheet shows name, triangles, size in metres, bytes (a picture: its pixels and how many metres of wall it covers,
  3 m unless said), what was left out (animations, skins), and asks the licence: CC0 · CC BY 4.0 · CC BY-SA 4.0 ·
  own work (CC0, with the author's name) · not free; author and source address.  "Keep" stays off until a licence
  is chosen.  A file whose name is Poly Haven's (`<slug>_1k.glb`, `<slug>_diff_2k.jpg`) gets CC0, "Poly Haven" and
  its page filled in.  A small picture is made for the card (a picture's middle; a model's triangles drawn from the
  front right, `thumbnail`).  The scale / up axis / ground offset of the design are not asked at import: the size of
  a placed model is set per thing (`s`), glTF is y-up in metres by its specification, and the origin is the foot.
- **The glTF reader** (`external/progressive-engine/src/engine/gltf.h`): meshes of mode 4 (triangles) with positions, normals, uv; indices of
  8/16/32 bits; normalised integer attributes; nodes with matrix or TRS, nested, baked into the vertices (a mirrored
  node's triangles turned round); materials: base colour factor and texture (also `EXT_texture_webp`), normal and
  metallic-roughness textures (2.3: kept, not drawn; **2.6.0: drawn** where the detailed materials are on, with the
  occlusion texture – `render/skinmat`, "As built (2.6.0, lane t)" below; else lambert with the
  base colour, transparent for BLEND, alpha test for MASK, double-sided); pictures in buffer views, data:
  addresses or files beside a .gltf.  Refused: Draco / meshopt (`extensionsRequired`), sparse accessors, an index
  past the vertices, a chunk past the end.  `packGlb` makes a .gltf and its files one .glb (what Poly Haven's import
  keeps).
- **Using:** a model put down is an object of kind `model` with `a` (and `s`, `yaw`); a lamp, a bench … with `a`
  is drawn with the model instead of its own shape and keeps what it is (a lamp's light, a bench's post); the
  model's meshes are made once per asset and shared by every thing that uses it (`AssetModels::instance`); until
  the bytes are there (a patch that names an asset by address, or not at all) a grey box of the model's size stands
  in.  **Collision:** a thing with a model stands in the box of its model's footprint, turned with it, as high as
  it (`patch::modelShape`, `Game::onTile`) – switched off with B3's "col" like any thing.  A **picture on a
  building** is drawn over the building as the map's mesher makes it anew (B1): its walls with u, v in pictures
  along and up each wall, its roof in pictures east and south, a mesh per picture and tile (`skin:<asset>`, an
  overlay of the tile).  ~~Textures on the ground and on a placed model's material (the design's last line) are not
  built.~~ Built in 2.6.0: "As built (2.6.0, lane t)" below.
- **Poly Haven** – decided by their API's terms (`github.com/Poly-Haven/Public-API` ToS.md, read 2026-12-07: free
  for any use including commercial; every call names the software by Referer or User-Agent; content shown from the
  live API says where it comes from, without implying endorsement; scraping the web site is forbidden): **the
  browse panel is built** – search (`/search?q=&t=`), their CDN's thumbnails, one tap imports (`/info`, `/files`): a
  model's glTF at 1k (2k on a desktop) with its buffer and pictures packed into one .glb – on a phone without the
  normal / roughness / AO maps, which are not drawn –, a texture's colour map as JPEG at 1k / 2k with its real size
  from `dimensions`; licence CC0, the authors from `/info`, the asset's page as source.  The browser sends the
  game's address as Referer itself; the native game sends `User-Agent: DriveSim-YourStreets-editor`.  The tab is
  called "Poly Haven" and says "Powered by Poly Haven – free models and textures (CC0) from polyhaven.com".  The link
  to polyhaven.com and the import of a file downloaded there are there as well, with or without the API.  The game
  ships none of their assets.

**As built (2.6.0, lane t – requests 5 and 6; "the main idea of the editor is to model with polyhaven.com";
`src/editor/tools/{polyhaven,asset_import,surface}`, `src/ui/editor/{assets,surface}`, `src/render/{skinmat,
assetmodels,tiles_patch}`, `external/progressive-engine/src/engine/gltf`, `src/patch/assets`, `src/world/assets`; tests `polyhaven_link_test`,
`asset_limits_test`, `gltf_pbr_test`, `editor_surface_test`, `game_surface_realmap_test`).**

- **Paste a link.**  At the top of More → Assets, whatever the tab, is a field "Paste a link from polyhaven.com".  A
  pasted text that is a link is opened at once (no second tap, no keyboard): `polyhaven.com/a/<slug>` – with or
  without `https://`, `www.`, a language before `/a/`, a query or a fragment (`parseLink`; a page of theirs that is no
  asset, another site, or words are said to be none) – asks their API what it is (`/info/<slug>`) and imports it
  (`/files/<slug>`): the sheet with its licence (CC0, the authors, the page) filled in; **"Keep" arms it** – a model
  for placing (the panel shuts, the next tap on the ground puts it down: two taps after the paste), a texture for the
  surface tool (below); an **HDRI** becomes the sky of the editing session.  Any other http(s) address that ends in
  `.glb`, `.gltf`, `.png`, `.jpg`, `.jpeg` or `.webp` is fetched as a file (a `.gltf` with the buffers and pictures
  beside it at the same address, packed into one `.glb`); its licence is asked, the address is its source.  A server
  that does not let the page read it (no CORS) is said so, with "download it and use Import a file".  Beside the
  field is **Paste**: the clipboard's text is put into the field and opened (`plat::pasteText` – the browser's
  `navigator.clipboard.readText`, which may ask the player first; the apps: the system's clipboard through SDL); a
  browser that does not let a page read the clipboard says so, and pasting into the field works everywhere.
- **A picture on any surface** (request 5).  *Deviation from the plan:* the picture is **not a member `tex` of each
  kind of record** but **an area with the rule `tex`** – `{"a": asset, "m": metres one picture covers, "r": its turn
  in degrees, "on": which surfaces, "of": what it was made for, "l": the line it runs along}` – so one mechanism
  serves roads, junctions, parking areas, paths and bare ground, a game that has the patch draws it without the
  editor, and no record of the road network changed.  Inside the area's outline the triangles of the ground's mesh
  (the tile's own baked one and the one made anew by `RoadRegen`) whose material the part names are **taken out of
  that mesh and drawn in a mesh of the picture instead** (`TileManager::setSurfaces`, `render/tiles_patch.cpp`
  `surface`): the same triangles, so the stock surface shows neither under nor beside the picture (request 10's
  fault cannot happen here); whenever the ground's mask or its overlay changes – a road made wider, a tile that
  comes – it is done again over it.  Parts: `road` (the carriageway's materials: asphalt, concrete, paving, setts,
  gravel, dirt, bays), `walk` (pavements, paths, cycle tracks), `kerb`, `verge`, `all`, and `ground` – the terrain,
  on which a mesh of the picture is laid 4 cm up, cut to the outline in cells of 2 m and at the tiles' rims –, `both`.
  u, v are in pictures: along a road (v its station, u across – the line is kept in `l`), else as the map's axes
  from the outline's first corner, turned by `r`.  **Where:** select a road, a junction or an area → the box
  **Surface** of the inspector, one row per part ("Carriageway", "Pavements and paths", "Kerbs", "Verges",
  "Everything paved"; an area: "The ground", "Everything paved", "Ground and everything paved") – "Choose a picture"
  opens the library in a choosing mode (Mine, Poly Haven, or a pasted link: the picture taken or kept there comes
  back to the row), then − / + (metres a picture covers), turn by 45°, remove.  Or from a picture's card: **"Put on a
  surface"** – a bar offers the selected thing's parts, or one taps: a road gets it on its carriageway, a building on
  its walls (lane B's `wt`), an area the player drew on its ground and everything paved in it, the bare ground a
  square of it (12 m; − / + in the bar) that is an area like any other and is reshaped as one.  A road's picture is
  an area made for it (`of: "edge:<number>:<part>"`, its footprint between its junctions as the outline): it is
  listed among the areas, and it **does not follow** a road whose line is changed afterwards – take it away and put
  it on again.  *Not built of the list:* a parking strip of a road by itself (it is part of `road`: bays are drawn
  with the carriageway's paving), a decal polygon without an area (an area with `on: "ground"` is that).
- **A picture on a model's material.**  A thing drawn with an imported model has, in the same Surface box, "The whole
  model" and one row per material of its model: the picture is drawn in place of that material's own, on the
  model's own uv (`TileObject::tex`: `{"<material>" | "*": {"a": asset}}`; `AssetModels::instance(id, tex)`; a named
  material wins over `*`).  The picture is not scaled or turned there (the model's uv say how it lies).
- **Detailed materials** (the design's "optional normal/roughness maps … until the renderer has them").  The
  renderer has them: `render/skinmat` makes the engine's standard material – Phong, as the engine draws
  MeshStandardMaterial – with a patch of its shader: the **normal map** in the frame of the picture's u, v worked out
  from the screen's derivatives (no tangents needed), the **roughness and metalness** (the ARM map's green and blue ×
  the material's factors) as a Blinn-Phong lobe of the standard material's width and Fresnel colour, the
  **occlusion** (red) on the sky's light.  For a glTF model's normal, metallic-roughness and occlusion textures
  (`gltf::buildObject` with a maker), and for a picture's own maps: a Poly Haven texture is imported with its
  `nor_gl` and `arm` maps as assets of their own that the picture names (`AssetMeta::nor`, `::arm`, role `nor` /
  `arm`; they go into a patch with it and are not listed in the library by themselves).  **On or off:** More →
  Assets → Limits → "Draw normal and roughness maps" – on on a desktop, off on a phone until its player switches it
  on (three more pictures per asset); switching re-makes every such material in place, so what stands in the world
  follows at once, and while off the maps are neither downloaded with new imports nor decoded.  *Not built:* KTX or
  another compressed format (a phone's import is made smaller by the limits' side instead); displacement maps.
- **Poly Haven's panel.**  Beside the search: the **categories** of a kind with their counts (`/categories/<type>`),
  the **order** (most used, newest, by name), **pages**, the **resolution** of the next imports (1k / 2k / 4k – a
  texture is still made no larger than the limits' side, which the panel says), **favourites** (a mark on every
  card, kept on the device), **"In this map"** (what the work in progress uses of theirs), and **"Import all shown"**
  – every asset of the page kept with their licence, up to a quarter of what the device can spend on imported assets
  in one go; what a limit refuses or the memory does not take is counted and said.  The list of a kind and category
  is asked once (`/assets?t=&c=`) and looked through here.  **HDRIs:** a pasted HDRI link fetches its 1k `.hdr`
  (Radiance RGBE, read by `skyOfHdr`, tone-mapped) and shows it as a dome inside the game's own sky while editing –
  "The game's own sky again" in the Limits tab, and leaving the editor, take it away; it is never part of the map.
  *Not built:* the HDRI as the light (the sun and the sky's colours stay the game's – only the picture changes),
  browsing HDRIs in the panel (a link is the way), a `.glb`'s animations played (they are passed over and the
  import sheet says so, as before).
- **Quick look** (request 16, added 2026-12-09: "camera stays on its place, and I just quickly change textures of
  background objects"; `SurfaceUi::dressBar`, test `editor_look_test`).  More → **Quick look** switches a mode on in
  which nothing but the look is edited.  **The camera is held**: while the mode is on no drag, pinch or wheel moves
  the view (`Shell::lockView`) – the bar says so and has "Unlock camera" / "Hold the camera"; leaving the mode
  frees it.  The player taps one thing after another, and a bar at the screen's edge shows for what was tapped (a)
  what of it can be dressed – a house: its walls, the wall tapped, its roof; a road: carriageway, pavements, kerbs, verges; a junction; an
  area: its ground; a tree or a thing: its model – and (b) a strip of choices, thumbnails of 64 px: the last used,
  the library's own, the player's Poly Haven favourites, and what Poly Haven has for that kind of surface (asked
  once per kind: "asphalt", "pavement", "concrete", "grass", "wall", "roof", "ground"; "tree", "bench", "lamp" … for
  models).  **One tap on a choice puts it on** – one of Poly Haven's is fetched at 1k, kept with its licence and put
  on; a model from the strip takes the place of a thing's own shape, and of a tree –, "Undo" takes the last one
  back, the next tap on the picture goes on.  **"The same for …"** spreads the last choice: the whole street of a
  road; **all houses like this** – for the walls those with the same kind of wall the map says (house, commercial,
  public, brick …), for the roof those with the same form and covering, within 300 m; every thing of that kind in
  the loaded tiles.  It writes what the Surface box writes (an area's `tex`, a building's `wt` / `rt` through lane
  B's functions, an object's `a`); a tree that gets a model is a tree deleted and a thing of kind `model` put where
  it stood (two steps, undone together by the bar's Undo; 2.6.13: one step of both, the tree's turn and height kept –
  `replaceTree` of "Trees with a model" below).  What Quick look puts on a house or a road lies over the
  Poly Haven look.  A house has three targets: **Walls** (all of them: its `wt`), **Wall** – the one wall that
  was tapped, through lane B's per-wall materials (`paintWall`; "The same for all like this" then makes the
  house's other walls like it, `paintAllWalls`) – and **Roof**.  The storey bands of a wall (plinth, ground, upper,
  gable) are the wall view's, not this mode's.
- **The Poly Haven look** (request 17, added 2026-12-09: "all textures come from polyhaven, where possible, so that
  the game will already look like modern graphics game"; `editor/tools/look`, `render/tiles_patch.cpp` `setLook`,
  tests `editor_look_test`, `game_look_realmap_test`).  One switch – in the game's **Settings → graphics** and in
  More → Assets → Limits – kept on the device and in force in the whole game, while driving too.
  **The table is a data file**, `web/data/polyhaven-look.json` (the same text is built into the game for when it
  cannot be fetched): per stock material the name of a texture at polyhaven.com – the ground's fourteen materials
  (asphalt, old asphalt, concrete, kerb, paving, bay, sett, sidewalk, cycle track, gravel, dirt, path, verge,
  grass), the terrain (`grass`, `soil`), the buildings by the kind of wall and roof the map says (`brick`,
  `plaster`, `concrete`; `roofTiles`, `roofFlat`, `roofMetal`) – and per texture its title, authors, the metres a
  picture covers and its bytes.  Whoever runs a site changes single entries there (another texture's name, added
  under `textures`); an entry that names a texture not listed, or a file that is no table, leaves the built-in one
  in force (said in the console).
  **How it is drawn:** not with meshes made anew – the tiles' own materials keep their shaders (so the **seasons,
  the wet road, snow and tyre marks are drawn as before**), and only the colour they start from is the texture's:
  the ground's materials take the texture's colour per material id (three of them – asphalt, pavements, paving –
  their normal map too where the detailed materials are on), the terrain's cover colours take the *detail* of the
  grass's or the soil's texture (its colour over its mean; green ground the grass's, the rest the soil's), walls
  and roofs take the detail of their kind's texture over their own colour – so a field stays a field and a yellow
  house stays yellow, with the photographed grain.  The pictures are laid in the tile's own coordinates with a
  whole number of pictures on a tile's side (no jitter far from the map's origin, no seam at the tiles' rims).  A
  shader the season or the water gives a material later gets the look again (`lookFollow`, every frame).
  **Download:** nothing is in the repository or in a map; switching on fetches what is missing – **1k on a phone,
  2k on a desktop, 4k if chosen** (a texture a limit for imported files refuses at that size is taken at 1k) –
  about 11 MB at 1k and 45 MB at 2k, said beside the switch before anything is fetched, with the progress; kept in
  the device's asset library like any import, so afterwards the look works **without the network**.  **Fallback
  per material:** a material whose texture is not here is drawn exactly as the game draws it (the shader has no
  branch for it).  **Credits:** every texture with its authors under the switch and in the game's **About**
  ("Poly Haven", CC0).  A picture a patch or Quick look puts on a surface lies over the look.
  **What still stays stock:** trees and street furniture (Poly Haven's tree models have tens to hundreds of
  thousands of triangles each; the game draws thousands of trees as instances of a few hundred triangles – a
  replacement needs simplified models nobody has made yet, so none is offered rather than one that stalls a
  phone), vehicles, people, paint and signs, the far view beyond the tiles, buildings when the graphics setting
  "facades" is off, ~~and roughness / shine on the look's surfaces (their shaders are the game's diffuse ones – the
  detailed maps are drawn on pictures put on single surfaces and on models)~~ (built in 2.6.x, look-1: below).
- **As built (2.6.0 fix, after the look check of 2026-12-09)** – the check's pictures showed the look worse than
  stock but for the asphalt: white plaster as speckled grey stone, verges autumn-brown strips (Leafy Grass drawn by
  its colour), grass repeating in stripes, one crack of the asphalt every 3 m, no difference in rain, 64 MB with
  14 MB fetched twice.  Now: **other textures** chosen through Poly Haven's API, each with its reason in the
  table (`why`): Clean Asphalt (no crack of its own), White Stucco 02 (a light, fine-grained render), Sparse Grass (for
  verges, grass tracks and the terrain's grass), Dirt (soil, dirt, paths), Brick Pavement 02 (grey pavers for
  paving and bays); **colour:** the ground's materials listed under `detail` (kerb, cycle, gravel, dirt, path,
  verge, grass) keep the map's colour and take the texture's brightness only, as terrain, walls and roofs always
  do (walls in the eye's scale – fsFacade's colours are sRGB); asphalt, concrete, paving, setts and pavements take
  the texture's colour at the stock colour's brightness (Clean Asphalt by its own colour was near black); **no visible repeats:** `fsPhTex` draws two of eight shifted copies chosen by a noise over
  the world and blended where they meet, and from 10 m on a copy 3.3 times as large blended in; regular patterns
  (`pattern`: bricks, pavers, setts, roof tiles, corrugated iron) are drawn as they are; **download:** each file at
  the resolution the limits for imported files take as it is (`polyFitRes`, asked before fetching – nothing is
  fetched twice), the normal map only (no ARM map: the look draws none), the size said is what is fetched – about
  13 MB at 1k and 44 MB at 2k (measured in the browser: 41.9 MB said, 42.3 MB fetched, every file once); **rain:** `game_look_realmap_test` drives in the rain and compares the road's
  darkening with the look and without.
- **As built (2.6.x, look-1: the look's light)** – the fix's verdict was that the textures were not the problem: the
  ground, the terrain and the buildings are Lambert materials, light is spread evenly and nothing shines, so a photo
  looks printed on.  With the look on, the three kinds' own shaders (season, wetness, snow, tyre marks kept) get
  another **light** (`render/tiles_patch.cpp` `LOOK_LIGHT`, put in after `lights_lambert_pars_fragment`; everything
  in blocks marked `2.6.x lane look`): `RE_Direct` is GGX/Smith/Schlick specular plus Lambert diffuse for the sun and
  every lamp, with a **roughness per material** (`fsPhGroundLight`: asphalt 0.74, setts 0.6, paving / slabs / kerbs
  0.8, gravel / dirt / grass 0.95; `fsPhWallLight`: plaster 0.88, brick 0.82, roof tiles 0.58, flat roofs 0.9, metal
  roofs 0.42 with F0 0.25, window glass 0.05 with F0 0.08), rougher where the texture is darker than its mean (joints,
  cracks); **wet** (the stock wet shader's `uFsWet`): hard surfaces 0.3, puddles 0.07 – sun and street lamps shine
  in the road.  **The sky reflected** (`fsPhIndirectSpecular`): the game's Sky's own uniforms (`TileLook::sunDir`,
  `zenith`, `horizon`, `sunColor` – night and weather reach it), blurred to their mean with the roughness, weighed by
  Karis's approximation of the split-sum lookup (no cube map); windows show the sky, a wet road the horizon.
  **Ambient occlusion:** `RE_IndirectDiffuse` and specular times `fsPhAo`, the sun's light times 0.6 … 1 of it;
  the ground's from a map of the houses round the camera (`TileManager::lookAo`: the `bldg` meshes' roofs rasterised
  into 512 × 512 cells of 0.5 m – a phone 256 –, blurred twice by a box of ±1 m, made anew when the camera has gone
  64 m or the tiles changed; next to a wall about half the cell is house, in a corner three quarters), the walls'
  at their foot (the map's walls reach 1.6 m below the ground: measured from the ground) and under the eaves.
  **Normal maps** on walls and roofs (`fsPhWallNormal`: a tangent frame from the screen's derivatives of the wall's
  metres – the meshes have no tangents; the table's new `buildingNormals`: plaster, concrete, brick, roof tiles,
  metal roofs) and on setts (`groundNormals` + `sett`); a texture already on the device whose normal map the look
  draws now gets it fetched once (`lookNeedsNormal`, `PolyOptions::colour = false`).  **One sampler per texture**
  and at most 13 on the ground (`LOOK_GROUND_SAMPLERS`): WebGL 2 promises 16 units a shader – 17 crashed the
  browser's build.  **Fog and sky that fit** (`LOOK_FOG`, `Sky::setLook`): the fog towards the sun as light as the
  sky is there (the stock sky's own glow terms), a little haze from nearer on (0.02 at 100 m, 0.14 at 1 km, at most 0.3); the
  look's sky a deeper blue overhead, the same colour at the horizon (so the fog fits), fair-weather clouds (5 layers
  of noise, a phone 3).  **Phones** (`TileLook::cheap` = not the detailed materials): no normal maps on walls and
  roofs, the smaller shade map, the cheaper clouds.  Tests: `editor_look_test` (the shaders' text, the shade map
  round a house and when it is made anew, at most 14 of the look's samplers), `game_look_realmap_test` (the light,
  the sky, the shade map round the camera in the drive, on and off).  Pictures: the look notes' `20-*.png`.
- **As built (2.6.x, look-2: street furniture)** – the table's new `models` (`LookModel`: per use – `lamp`, `bench` – a
  Poly Haven model, its height in metres (0: its own), bytes, authors, why): **Street Lamp 01** (Josh Dean; 30 600
  triangles, its own 3.9 m drawn at the stock lamp's 7.3 m – the arm then reaches 1.3 m as the stock one) and
  **Painted Wooden Bench** (Kirill Sannikov; 630 triangles, its own size).  Fetched with the look's textures where the
  detailed materials are on (`lookFetchModels`, with their maps: about 4 MB at 1k, 14 MB at 2k – said beside the
  switch), kept in the asset library, credited in About (`lookModelCredits`).  **Drawn** (`render/props.cpp`
  `PropRenderer::setLookModels` / `lookChoose`, blocks `2.6.x lane look`): one instanced mesh per mesh of the model in
  `lookGroup`; the nearest `lookNear` things of the kind within 110 m (24, a phone 8) get the model – their stock
  instance is scaled to nothing, put back when they are no longer among the nearest – chosen anew when the viewer has
  gone 6 m or tiles came or went; the model brought to the stock frame by itself (its foot – the middle of its lowest
  tenth – at the origin, a lamp turned so that its arm points along −z as the stock head does).  Until the model's
  bytes are here and after the look is off: all stock.  The lamps' glass and light pools at night stay the stock ones.
  **Not built – trees:** Poly Haven's trees are not usable for a street of trees: the deciduous ones are 0.3–4.8
  million triangles and 200 MB+ (jacaranda_tree 1k: 215 MB), the conifers 0.4–17 million (the small saplings 22–25 MB);
  none is a roadside tree of a size a phone or the asset limits take.  An impostor (the model rendered once into
  billboards) would be the way – for 2.7.  (2.6.13: built for the trees the editor replaces – "Trees with a model" below:
  in full near, a lighter copy, a picture far off; the look's switch itself still leaves the map's trees stock.)  Tests: `editor_look_test` (the table's models, credits, sizes),
  `game_look_realmap_test` (a model under the lamp's name in the library: the nearest lamps drawn with it, at most
  24, stock again when the look is off).
- **Trees with a model – as built (2.6.13, lane trees; the user's request of 2026-12-10: "make sure editor can easily
  select model of stock tree and replace it to selected model from polyhaven")** – `patch/treemodel`,
  `editor/tools/treemodel`, `ui/editor/trees`, `render/treemodels`; tests `editor_treemodel_test`,
  `game_trees_realmap_test`.  Quick look's way (a tree deleted and a thing of kind `model` put there, two steps) is
  still there; this is the direct one.
  **Where:** tap any tree in the normal editor – its sheet begins (`ShellHost::inspectorLead`, above its rows) with
  **"Replace with a model…"** and **"All trees like this…"**.  A tree drawn with a model says its model, its triangles
  and bytes (with a warning if heavy) and has "Another model…", "All trees like this…", **"Back to the stock tree"**,
  **"All back to the stock tree"**.
  **The picker** (a panel under the bar; cards of ≥ 96 px with 72 px pictures, every button ≥ 44 px, nothing over the
  middle of the picture): the link field (a pasted `polyhaven.com/a/<slug>` of a model is fetched and used at once;
  Paste beside it), **Your models** (the last used first, then the library's models), **Poly Haven's trees and
  plants** (the categories Trees, Plants, Ground cover, Flowers; a search; the player's favourites first).  Every card
  says its **triangles and bytes before anything is fetched** – the triangles from their list (`PolyHit::polycount`),
  the bytes from `/files` (`polyModelBytes`: the 1k glTF and the files it names, without the normal / ARM maps where
  they are not drawn) – and "Heavy" or **"Over your limits"**.  A model over the device's limits (More → Assets →
  Limits: the player's own or the device's preset) is refused before its download with both numbers and the limits'
  ("{name} is too large for your limits: 312 k triangles and 215 MB (allowed: 100 k triangles, 8 MB)"); "Limits…"
  opens that tab – the limits are the player's to raise, never raised behind their back.  **One tap** on a model
  replaces the tree; "Own size" takes the model as imported instead of the stock tree's height.
  **One tree** (`replaceTree`): one step of two operations – the tree `del`, an object `add` where it stood:
  `{k: "model", a, s: the stock tree's height / the model's height, yaw: the stock tree's turn (render/props.cpp's hash
  of its place in the list and its kind), p: "tree:<kind>:<height>"}`.  `p` is how everything knows it is a tree: the
  renderer draws it with the trees, the collision is a trunk (a post of 0.44 m as high as the model – not the box round
  its crown, which a car would hit in the air: `patch::modelShape`), and "Back to the stock tree" knows what to put
  back.  A tree with a model already gets another one by a `set` of `a` and `s`.
  **All trees like this** (`replaceAllLike`): where – **In view** (the screen's corners on the ground, at most 400 m),
  **In this area** (the smallest area the tree stands in, if any), **Loaded tiles**, **Whole map** (a square of 300 km)
  – each chip with the count of the map's trees of that kind there (in the loaded tiles; the whole map's others as
  their tiles load); one model or several (a tap adds or takes one away; drawn at random by weight), "Turned at random"
  or as the stock trees, size ± 0 / 15 / 30 %; "Replace N trees" – **one step**: an `area` whose rule is
  `treeModel {kind, set: [{a, w, b}], own, s: [from, to], turn, seed}`.  The applier (`PatchSet::applyLists`, block
  "2.6.13 lane trees") makes the trees of that kind in the outline such objects when each tile is made, after the
  operations of the tile – a tree replaced by itself before is gone already, one changed is taken as it is now –,
  named `<patch>:<area>#<tile>.<the tree's number>`; what an operation does to one of them (change, delete) is done
  right after the rule (`PatchSet::madeBy` says they are objects).  A tree a patch planted stays a tree, except one
  "Back to the stock tree" put back (its `add` says `back`) – that is the map's again for every other area, not for
  the one whose model it was.  The latest area wins.  The editor makes only the loaded tiles in the outline anew and touches no road
  (`Editor::regen`, `onlyTreeRule`).
  **Back:** one – a step of the model `del` and a tree `add` of the stock kind and height where it stood (with
  `back`); all – the area of the rule that made it taken away (one step), or for trees replaced one by one every model
  with that asset standing for a tree in the loaded tiles (one step).
  **Drawn** (`render/treemodels.h`, `PropRenderer::treeModels`, its group in the game's scene): instanced – per model
  one instanced mesh per mesh of it, the geometry and materials of AssetModels shared (as look-2's lamps) – in three
  levels chosen anew when the viewer has gone 4 m or tiles came or went: **in full** the nearest within 35 m, as many
  as a budget of triangles takes (`treeFullCount`: 1.5 million on a computer, 300 000 on a phone, 1 … 48); **a lighter
  copy** up to 96 more within 90 m (`thinned`: the large meshes keep a share of their triangles taken in pairs – a
  leaf is two –, the leaves (alpha-tested materials) grown by 1/√share, at most 2.5, so the crown stays as dense; the
  small opaque ones – the trunk – whole; at most 12 000 triangles, a phone 3 000; a model so heavy that its copy would
  keep less than a fifth of its leaves – Poly Haven's saplings of 400 000 triangles kept 3 %, a few twigs in the air –
  has none: its picture is drawn from 35 m on); **a picture** beyond (an impostor):
  the model drawn once, unlit, from the front with an orthographic camera into a target of 256 × 256 (a phone 128) by
  the game's renderer when the model is first here, shown on three crossed upright quads (each both ways round,
  normals up) that turn with the tree, alpha-tested – 12 triangles a tree, no shadow.  Without a renderer (the headless
  tests) the lighter copy is drawn to 400 m instead.  Until a model's bytes are here – a patch that names an asset not
  on this device – the tree is drawn as the stock tree of its kind and height; so is a heavy model's tree beyond the
  full ones until its picture is made.  Far off a share of the pictures is drawn as of the stock trees (beyond 420 m
  0.55, 800 m 0.3, 1200 m 0.16 times the graphics setting's density – the same trees each time).
  **Measured** (`game_trees_realmap_test`, CI's x86-64 runner, Mesa llvmpipe, 800 × 450, "high", from behind the car at
  the first start place): every broadleaf tree of the loaded tiles made the recorded shrub – 21 165 trees, of them
  drawn 2 in full, 31 lighter, 5 620 as pictures – 107.1 ms a frame with the stock trees, 118.7 ms with the models
  (+11 %), 170 000 of the frame's 1.38 million triangles theirs.  The test also looks at a replaced tree from 18 m
  (10 600 pixels of the models), from 220 m over the roofs (8 400 pixels of pictures) and at the pictures up close
  (9 000 pixels), and reads the picture back (9 235 of its 65 536 pixels the model).
  **Saved, after a restart, baked:** the operations are the patch's like any (the asset goes with it as every model
  does); `fs_bake` writes the models into the tiles' lists and the asset into the part – an area wider than 20 km (the
  whole map) stays in the patch, as a world rule over the whole map does (a bake writes the pieces it loads).
  `game_trees_realmap_test` proves it on the real map: the tree replaced through its sheet and the picker (the
  recorded Sorrel Shrub), all like it in the view, "Done", baked and `proveBake` (the map with the part is the map
  with the patch), every tree of that kind in the loaded tiles in a second patch, the game started again – both from
  the device, drawn, the trunk in the way – and the frame time with the stock trees and with them (`BENCH trees=…`).
  *Not built:* a model made lighter at import (the bytes a tree model costs are the asset's own: Poly Haven's
  deciduous trees stay over every default limit – the player raises the limits, or takes a plant or a sapling); the
  picture lit by the sun's direction (its quads take the light from above); seasons on a model's leaves.
- **Tests do not reach polyhaven.com**: `tests/fixtures/polyhaven` holds answers of their API recorded once (their
  data, CC0) and cut down; the bytes served under the recorded download addresses are the tests' own fixtures.

- **Using** (the design): drag a card into the world (place), onto a selected thing (replace its model / texture), or tap "apply
  to selection" (bulk). Textures apply to: a building's walls or roof (tiling in metres), a ground area (a new
  ground material slot), a placed model's material.

### 5.5 The road editor (the most important part)

Select a road (tap; "select connected" takes it from junction to junction or the whole named street; a multi-selection
edits all at once). The road tool has four views of the same data:

**(a) Cross-section editor** – the main view; a strip across the bottom, drawn to scale, looking along a → b:

```
  ◀ a→b ▶   Schulstraße · residential · 182 m · 30 zone                        [copy section] [paste] [flip] [presets ▾]
 ┌────────┬──────┬────┬─┬──────────┬──────────┬─┬───────────┬────────┬───────┐
 │pavement│ verge│park│▌│  lane ↓  │  lane ↑  │▌│ cycle lane│ verge  │pavement│     ▌ = kerb (raised / lowered / flush)
 │  2.0   │ 1.0  │2.0 │ │   3.0    │   3.0    │ │    1.5    │  0.8   │  1.8   │     tap = select element (inspector)
 └───┬────┴──┬───┴─┬──┴─┴────┬─────┴────┬─────┴─┴─────┬─────┴───┬────┴───┬───┘     drag a boundary = width
    [+]     [+]   [+]       [+]        [+]           [+]       [+]      [+]         [+] = insert an element here
   carriageway 8.0 m (kerb to kerb) · total 17.1 m                                  long-press = delete / replace
```

  - Elements and their properties (all existing fields – `types.h:483-527`, `xsection.h:56-99`): lanes per
    direction (count, width, turn arrows, bus/cycle marking), **direction** per lane group (flip, one-way ↔ two-way:
    `lf`/`lb`), centre line (none / dashed / solid / double), edge lines, hard strip, cycle lane (advisory/own, red),
    parking strip (parallel/diagonal/perpendicular, on road / half on kerb / on kerb, marked bays, tree bulbs every
    n m), kerb kind and gutter, verge (grass/paved, trees), cycle track, pavement (width, material), frontage
    (hedge/fence/wall/lawn, height), median of a dual road (grass/paved/hedge/trees/parking) and **"remove the
    separation"**: merges the two carriageways of a dual road (or a road and its separately mapped pavement) into one
    edge with one asphalt surface – a `join`-style structural op the tool proposes when it detects the pair.
  - Presets: residential 30, main road with cycle lanes, rural two-lane, 2+1, motorway carriageway (3 lanes + hard
    shoulder), bus street, pedestrian zone, living street, track … – a preset is a cross-section plus class, limit
    and flags; "new autobahn" is the preset *motorway* drawn with the road tool (two carriageways at the standard
    distance, with a median).
  - "Applies to": the whole road · from here to the next junction · between two stations (splits the edge there).
  As built (S2 + R1's first stages, `src/editor/tools/road.{h,cpp}`, `roadregen.{h,cpp}`): the strip itself is R2 (below);
  until then the cross-section is edited by rows of the inspector – direction (both / one way forwards / backwards;
  "forwards" is the arrow the screen draws on the selected road), lanes per direction, carriageway width, pavement
  left / right (0: none).  A change of the lanes or the width shares the width out among the lanes as the map's build
  does (`lw` follows); a one-way street made two-way gets a lane each way; arrows painted on lanes whose number
  changed go.  The road, the junctions at its ends and the roads that meet there are **meshed anew at once** by the
  map's own mesher and shown as overlay meshes of their tiles (4.9); undo makes them anew again.
  As built (R2, `src/editor/tools/roadnet_edit.cpp`, `src/ui/editor/roadnet.{h,cpp}`): under a selected road's rows
  **"Delete road"** (all roads selected, one step) and **"Change its line"** – the points of its middle line drawn over
  the picture, a point pulled with a finger, a tap on the line makes one more, its ends stay at its junctions,
  "Remove this point", "Finish" / "Cancel" in the tool's bar.  Such a step reaches more than the roads it names
  (`Editor::regenWide`): the junctions at their ends and every road that meets there are read from their chunks as
  every patch leaves them, put into the world, and what the chunks no longer hold is taken out (`MapLoader::edit`
  with the roads to drop; a junction whose record names a road that now ends elsewhere does not keep it as an arm –
  `World::replaceEnd`); the roads a patch made and no longer makes (an undone step's) go.  Whoever kept something of
  them lets go (`world/goneroads.h`); the route planner's network shuts the roads that are gone
  (`editorCloseGone`, also when a chunk with such a road is read at load); their picture: the footprint of a road
  that went – or whose line or ends changed – where the tiles have it, and where it lies now (`RoadRegen::cover`: a
  median under a road made of both carriageways, a path under a road moved there), masked; everything at its
  junctions made anew.  Further rows: **"Cut here"** (where the road was tapped: a junction of two roads there),
  at either end **"Join with the road before / after it"** (a junction of two roads – the arrow says which way is
  "after") and **"One junction with the one near its start / end"** (another junction within 25 m, in the same
  chunk), and on a carriageway of a dual road **"Make one road of both directions"** – the request's "remove the
  separation" (`Editor::mergeCarriageways`): the other carriageway (`carriagewayPartner`: one way the other way,
  alongside on its left as it is driven, within 40 m) is deleted, the junctions at the road's ends move to the
  middle between the two, the other's junctions are welded onto them (a side road hanging there moves over, a short
  link across the median goes), the road gets the middle line, the lanes of both (each direction its own limit),
  as wide as both, the outer side (pavement, parking, verge) of each, no median, not dual – one step of ordinary
  operations.  The two have to end at the same cross roads (within 45 m of each other); where they do not, the
  inspector says to cut them or to select a stretch between the same cross roads.  **"New road"** of the panel
  More (`Editor::addRoad`): its places tapped one after the other (the snapping sheet applies), its kind chosen in
  the tool's bar – street, main road, one-way street, living street, service road, track, **footway, path**
  (closed to everything that drives: `no` = 1) –; an end on a junction (within 8 m) or on a road's carriageway joins
  it there (the road is cut), and so does every road it crosses (not a bridge or a tunnel – they pass over or
  under): the cuts of one road are written from its start on, each after the one before cutting the part after it;
  the new road is one `add` per stretch between its junctions, a town's (built-up, lit, pavements) where the
  nearest road is in a town.  **Not yet:** the minor ways the map's build bakes into the ground (ts:`paths.ts` –
  they are no roads of the network) cannot be taken away or changed yet; people on foot walk the pavements of roads,
  and a new footway is made of two such (level with a strip between them: `k` flush) – so they walk it.
  As built (R2, the strip – model `src/editor/tools/section.{h,cpp}`, UI `src/ui/editor/section.{h,cpp}`): at the
  top of a selected road's sheet, the road as seen along its arrow, its bands from left to right – pavement, cycle
  track, verge, parking (on the kerb / half on it), kerb, parking on the road, cycle lane, hard strip, the lanes
  (each with the way it is driven), the same mirrored, and on a carriageway of a dual road the median on the side of
  the other; each band as wide as it is (at least 44 px), carriageway and total width above.  A tap selects a band:
  its width with a ± stepper in quarter metres (the lanes: each of them – the carriageway grows), its choices (kerb
  raised / lowered / flush; parking on the road / half on the kerb / on the kerb, parallel / diagonal /
  perpendicular; cycle lane advisory, red; cycle track of paving stones; verge paved, trees; median grass / paved /
  hedge / trees and, where the other carriageway is found, "Make one road of both directions"), "Remove", and on a
  lane "Another lane this way" (one-way ↔ two-way is removing the last lane of a direction or adding one).  "+" at
  either end lists what that side can have more of.  The bands are the record's own members (`w`, `lw`, `lf`/`lb`,
  `mg`, `md`, `sl`/`sr` and the sides' members `xl.*`/`xr.*` – a `set` op names a side's member by a dotted key, and
  its `was` is keyed the same way); a band coming or going keeps the others' widths (the lanes their width, a
  pavement its width when a verge comes before it).  **Presets** (no class or limit – they keep the road's): town
  street with pavements, with parking, main road with cycle lanes, rural road (hard strips, edge lines), two lanes
  each way, one-way street (as the road is driven now, the cars on its right); what stands behind the pavement
  stays.  **Quick fixes** of the strip: "No pavement here" left / right / both, both pavements' width at once, "Swap
  sides", "Mirror left onto right" / "right onto left", copy the section and paste it onto any roads.  Every change
  is one step for all roads selected (a road selected that runs the other way gets the section turned round:
  `Editor::changeRoads`), meshed anew at once with its junctions, undone as one.  **Not yet (2.3.0):** dragging a
  boundary (the stepper sets widths), "Applies to" a stretch, "Pavement only up to the junction", "Widen to the
  picture", "Fix all findings"; lane markings and arrows per lane stay the inspector's rows.
  As built (2.3.0, lane A – `src/editor/tools/turns{.h,.cpp,_edit.cpp}`, `src/ui/editor/section.cpp`, `junction.cpp`):
  **a band's outer boundary is dragged** – a grip a finger wide on the band's outer edge (on the left of the road
  its left edge, on the right its right one; of the lanes the one next to the kerb, for all of them); while the
  finger moves the band shows its width (5 cm steps, at the band's own scale of metres per pixel), let go it is one
  step as the stepper's.  **"Applies to"**: the whole road or *a stretch* – from / to in metres from its start (5 m
  steppers, at first 20 m either side of where the road was tapped); every change of the strip then goes to that
  stretch only (`Editor::changeStretch`): the road is cut at both stations (`split`, none within a metre of an end)
  and the part between gets the change, selected afterwards – one step.  **"Pavement only up to the junction"** (at
  its start / at its end, where it meets three roads or more; `Editor::trimWalksAt`): how far this road's pavements
  reach into the roads it meets – their half width with pavements over the sine of the angle, plus this road's
  half width over the tangent – and where that is beyond the road's own end (its cut) the last metres become a
  stretch without pavement.  **A lane tapped** has its **arrows** (left / straight on / right, each a switch –
  `Editor::setLaneTurns`, the road's `tf` / `tb`), on the lane next to the middle of a road driven both ways the
  **middle line** (none – no lane lines at all, `f&64` off – / dashed / solid: `f&64`, `f&32`), on the lane next to the
  kerb the **edge line** of its side (painted / none / as the road's class says: the side's `el`).  Not built: a
  solid line *between* two lanes of a direction (the mesher dashes them; it needs a member of the road's record in
  `world/types.h`), bus lanes, "Widen to the picture", "Fix all findings" (R6).
- **(b) Centre line** – the line handles of 4.5 in the 3D/Top view, with the aerial picture under it; "shift the
  whole road" (the pipeline's `shift`), "align to the picture" by dragging; elevation profile strip (heights along
  the road, bridge/tunnel ramps as handles).
- **(c) Junction** – select a junction: arms with their roles (priority/yield/stop/right-before-left: tap the arm,
  pick; the signs and lines follow), control type (none / signs / lights / roundabout / merge), corner radii and cuts
  as knobs, turn lanes and allowed turns as an arrow matrix (tap an arrow to forbid/allow – `bn`), crossings on each
  arm (none/unmarked/zebra/signal, width, island), stop line distance, mouth over a continuous pavement (`mk`).
- **(d) Along the road** – a strip plan (stations left to right): crossings, zebras, calming, build-outs, road
  texts, bus-stop zigzags, parking bays, signs that belong to the road, lamps (spacing), where the limit or the zone
  changes; drag to move along, tap "+" to add.

  As built (R3, lane C – `src/editor/tools/junction{.h,.cpp,_edit.cpp}`, `src/ui/editor/junction.{h,cpp}`): a tap into
  the area of a junction of three roads or more selects the **junction** (kind `node`; a road's inspector also has
  "Junction at its start / end"; a tap into a junction with lights still selects its lights, S4).  Its sheet has four
  tabs, one shown at a time: **Right of way** – each arm with an arrow pointing where it lies and its road's name,
  Priority · Give way · Stop · Right before left (one step: the junction's `arms` written whole, its control `t`
  follows – all right before left `CTRL_RBL`, any sign `CTRL_SIGNS`; lights, roundabouts, merges keep theirs), and
  **the signs follow** in the same step where the tiles are loaded (`junctionSignOps`: a post of the priority family
  205 / 206 / 301 / 306 read by who comes on that arm, within 30 m of its line, gets the plate the role wants, or loses
  it – the post with it if it was its only plate – where the arm is right before left now; an arm with a role and no
  such post gets one, on the right, 2 m before the line), and the distance of its line (`ArmJson.sl`, ±0.5 m);
  **Turns** – from each arm a switch per arm to leave on (the road's `bn`: via junction, to road; written without
  `was`, the world keeps them in another order); **Corners** – each corner's radius ±1 m (`fr` written whole; where
  its roads end, `ca`/`cb`, worked out with the radii wanted – `cutsWithRadii` in `world/cutsanew.h`, as far as the
  roads leave room); **Crossings** – none / a crossing without markings / a zebra over each arm, its middle 2.5 m
  beyond the junction's rim, 4 m wide (the road's `x`).  "Move" with a drag puts the junction elsewhere (`set` of its
  x, z – lane A's applier: its roads' ends go with it; not into another chunk).  A junction's change is made anew in
  the world with the roads of its arms (`Editor::regen` queues them; their chunks are read with every patch applied
  and put in through `MapLoader::edit`): the lanes' conflicts (who yields), the rule monitor, the traffic and the
  autopilot have it at once, the picture (give-way lines, corners) is meshed anew.
  **Along the road** (5.5 (d)), under a road's rows: a bar from its start to its end with a mark for each thing on it
  and a row each – zebra crossings, crossings without markings, pedestrian lights (shown, not changed), speed humps,
  raised tables, bumps, cushions (`cm`), build-outs (`bo`, with a beacon, 5 m) – moved along by 2 m steps, taken
  away; buttons add one where the road was tapped (kept off its junctions' areas); the marks are pins over the
  picture.  `cm`, `bo`, `mk`, `zz`, `zs`, `rt` now make the road's picture anew (`roadMemberShows`).  The people on
  foot use a new zebra at once (they walk to `Edge::xings`), the cars stop for whoever waits at it or is on it.
  Build-outs are written from what the road keeps of them (`Edge::narrow`): an entry the road had no room for (it
  never showed) is dropped with the next change.  **Not yet (2.3.0):** the control type as its own choice (lights /
  roundabout made or taken away), turn lanes and arrows, islands and the width of a crossing, road texts, bus-stop
  zigzags, parking bays, lamps and limit changes in the strip, dragging the strip's marks.
  As built (2.3.0, lane A – `src/editor/tools/turns{.h,.cpp,_edit.cpp}`, `src/ui/editor/junction.cpp`): above the
  junction's tabs, **what rules it** – Priority signs · Right before left · Traffic lights (a roundabout is shown
  where there is one; a merge or the map's end cannot be changed) – one step each (`Editor::setControl`): *signs*
  give the pair of arms that makes the best road through priority and the others "give way" (the map build's
  `pickPriorityPair`, ts:control.ts), *right before left* every arm, and the signs follow as for a role (S1/R3
  `junctionSignOps`); *lights* make a controller with the programme the map's build gives a junction it signals
  (ts:control.ts step 3: two groups – the roads along the most important one and those across –, 28 s / 18 s of
  green, amber 3 s or 4 s where the main road is 70 or faster, its offset from its place; one group: 42 s), the arms
  get their groups and keep their roles for when the lights are out (a junction of right before left gets a road
  through), its signs stay; "Programme of the lights" opens S4's sheet, and that sheet has "The junction" back.
  Lights taken away: the junction's `sc` is −1 again – the controller stays in the chunk unused (a crossing whose
  light it serves keeps it, and now draws its own heads).  **The patch:** `{"op":"add","k":"signal","id":"5",
  "v":{x, z, groups, phases, off,"node":{node ref}}}` – the applier puts the controller into the chunk of that
  junction and sets its `sc`; a new controller is numbered after every controller the map can have:
  `max(4096, nodes / 50)` and on, in the order of the operations of all patches in use (`PatchSet::numberNet`, the
  key `s:<patch>:<id>`; northern Hesse has 911 controllers for 237 615 junctions) – the same in every chunk.  The
  editor's road change brings a junction's controller with it (`Editor::regenNet`) and tells the game
  (`signalChanged`): the lights run, their heads stand, the lanes' conflicts follow the groups.  S4's live change
  (`applySignal`) looks for a controller in the chunk as every patch leaves it (one a patch made is in no file).
  **Lanes** – a tab: for each arm driven into it, each lane from the left with left / straight on / right as
  switches (only the ways the junction has from there; `Editor::setArmLaneTurns`), "Usual arrows" (every arm with
  two lanes or more: the left lane left, the right one right, the others straight on – `usualTurns`) and "No
  arrows".  The record is OpenStreetMap's turn:lanes (`tf`, `tb`), which the lane graph already obeyed
  (`world/lanes.cpp` `parseTurns`: a lane leads only where its entry says) and the mesher paints; the traffic and the
  autopilot drive the lane graph's paths; the rule monitor reports **`laneArrow`** (minor; Zeichen 297) when the
  player leaves a junction where the arrows of the lane they came on do not point but another lane's do.
  **A roundabout** (the fourth choice; `Editor::makeRoundabout`): a ring round the junction's middle – its middle
  line 0.6 × the widest road + 8 m out, at least 11 m – is built of ordinary structural operations in one step: each
  road is cut where it meets the ring (`split`), its part inside goes (`del`; the junction, left without roads, goes
  with it), and between the cuts one-way roads (`add` of kind `edge`, one lane of 4.5 m, `EF_ROUNDABOUT`, 30 km/h
  in a town, 40 outside, a pavement on the outside in a town, the class of the most important road) are driven
  anticlockwise; the applier's roles (`NetEdit::rolesOf`, the map build's rule) make the new junctions
  `CTRL_ROUNDABOUT` with the ring's priority and give way for who comes in – so the lanes' conflicts, the traffic,
  the autopilot and the rule monitor (the indicator rules of a roundabout) follow; each road coming in gets a post
  with 205 over 215 on its right, 4 m before the ring.  Refused (said under the row): fewer than three roads, a road
  too short for the ring or a bridge, two roads meeting the ring within 6 m of each other, a ring reaching into
  another chunk.  Undo takes it all back.  Not built: ~~a roundabout *taken away* (back to one junction) other than by
  undo~~ (2.6.0, lane n: **Take the roundabout away** in the sheet of any junction of a ring – the map's or a made
  one: `Editor::removeRoundabout` welds the ring's junctions into one (`weld`; the ring's roads go with it), moves it
  to the ring's middle (`set` x, z – the roads coming in end there; the applier's roles make it an ordinary junction)
  and takes the posts with 215 round it away, one step; refused with a reason when the ring does not close in the
  loaded part or reaches into another piece; `editor_roundabout26_test`), ~~a central island of its own (the ground shows
  inside the ring)~~ (2.6.0, lane n: made with the ring – an area of grass half a metre inside its inner edge,
  `area {cover: grass}` – and taken away with it), ~~splitter islands, more than one lane on the
  ring~~ (2.6.x, roads – below).

  **As built (2.6.x, roads – a ring of two lanes, splitter islands;** `Editor::makeRoundabout(lanes, splitters)` in
  `src/editor/tools/turns_edit.cpp`, the choices in `src/ui/editor/junction.cpp`; test `editor_roads26x_test`**).**
  Under the control's row of a junction that is no roundabout the sheet asks how the ring is made: **One lane / Two
  lanes** and **Splitter islands** (44 px choices; the defaults are 2.4.0's ring).  *Two lanes:* the ring's roads are
  8 m wide with two lanes of 4 m (`lf` 2), its radius at least 14 m (wider for wide roads); the lane graph, the traffic,
  the autopilot and the rule monitor take the two lanes as on any one-way road of two lanes (the test sees cars on
  both).  *Splitter islands:* each road coming in that is driven both ways and long enough ends at a **fork** 16 m
  out from the ring's outer edge (`split`, the inner part `del`); from the fork two one-way halves of 3.5 m (the road's
  class and name, a pavement on the outer side where the road had one) meet the ring at junctions of their own
  3.25 m either side of the road's line – the way in on the right of who comes in, the way out on the left, the exit
  before the entry going round; the ring's roads run between all those junctions (the ring makes the junctions it
  needs: `add edge` with an end of its own).  Between the halves an island of grass (`area {cover: grass}`, clear of
  both halves and the ring's outer edge – the test checks no corner lies on a carriageway) with **222** (keep right)
  at its nose; the 205/215 post stands on the right of the way in.  A road too short for its fork gets no island (the
  ring cuts it as before).  **Take the roundabout away** finds the forks too (a junction of three roads whose two
  one-way roads both meet the ring) and welds them into the middle with the ring – the halves go as the ring's roads
  do, the islands and the 222 posts with the ring's island and posts; undo / redo as one step.  The bake takes it as
  roads, areas and signs (`bake.cpp:notBaked(netKind)`).

  As built (2.4.0, lane e – `src/editor/tools/{along_edit,roadline,roadline_edit}.cpp`, `roadline.h`, additions to
  `section.cpp`, `junction{,_edit}.cpp`, `src/ui/editor/{roadnet,junction,shell}.cpp`, `src/worldgen/roadmesh.cpp`,
  `src/world/{xsection,world}.cpp`; tests `editor_road_leftovers_test`, `game_editor_road_leftovers_test` (real map)):
  the leftovers of R2, R3 and R4.
  - **Presets** (R2): four more – *motorway carriageway* (three lanes of 3.75 m the way the road is driven, hard
    strips of 0.75 m, lines and edge lines, asphalt), *living street* (one surface: 2 × 2.75 m, the kerbs flush, 1.5 m
    of pavement each side, paved, no lines, zone 7 with its limit), *pedestrian zone* (the same 2 × 2.25 m with 3.5 m
    each side, no motor vehicles – `no&2`), *track* (two directions on 3 m, nothing beside it, gravel).  The design's
    "2+1" (lanes that alternate along the road) and "bus street" (buses only) need members the road's record does not
    have (a lane count that changes along a road; a "buses only" rule – `no` forbids buses with everything else).
    (Both came later: "bus street" with lane u, 2.4.0; "2+1" with lane z, 2.5.0 – "as built (2.5.0, lane z)" below.)
  - **The middle line moved sideways** (R3 (b) "shift the whole road", "align to the picture"): in "Change its line"
    the bar has ◀ ▶ (0.25 m to the left / right of the road's arrow), and a drag that starts on the road between its
    points moves the whole line with the finger, sideways (`shiftedLine`: its ends stay at their junctions; it eases
    over within its junction's area + 6 m of each end, points put in there).  With the picture from the air shown
    (S6) that is aligning it to the picture.
  - **"Widen / narrow to the picture"** (the quick fix): the line tool draws both kerbs dashed; a kerb dragged moves
    out or in with the finger (the other kerb stays: the width changes by the drag, the middle by half of it –
    `kerbMoved`; the lanes at least 2 m each), the bar says the width.  "Finish" makes one step of both
    (`Editor::fitRoad`: the section's `set`s – the lanes share the width, the junctions' corners follow as
    `changeRoads` lays them – and the `geom` of the line, through `nextStep`).
  - **Along the road** (R3 (d)): **road texts** (`rt` – added as "BUS" on the side tapped, read by who drives there;
    its words in a field, A–Z and 0–9 up to 12 – the mesher has block letters for those only –, the usual ones a tap
    away: BUS, SCHULE, STOP, TAXI, 30, P, FEUERWEHR; turned round), **zigzags over a stretch** (`zs`, a bus stop's
    Zeichen 299: 30 m on the side tapped, length ± 5 m) and **driveways** (R4's leftover, below); each moved by ± 2 m,
    or **its mark dragged along the strip's bar** (any thing along the road, not pedestrian lights – one step when it
    is let go), taken away.
  - **Driveways – the kerb lowered at stations along a pavement** (R4): a new member of a side, `dw` ([from, to, …]
    metres from a; `xl.dw` / `xr.dw` in a patch, `world/xsection.h`): the mesher puts stations at either end and
    half a metre beyond (`DRIVEWAY_RAMP`), lowers the kerb's top there to the lowered kerb's 3 cm (`drivewayFactor`),
    and the strip beyond the kerb ramps up to the pavement's height; the world's surface (`World::surfaceAt` – what
    the wheels and the people stand on) is as low there and ramps the same way.  Only on a side with a raised kerb
    and a pavement; 4 m at first, 2 … 15 m (± 1 m); none over another.
  - **The junction** (R3 (c)): its tab Corners has, under the corners' radii, **where each road ends** (its cut
    `ca` / `cb`, ± 0.5 m – the corners keep their radii as far as the roads leave room); its tab Crossings has for
    each arm with a crossing **its width** (± 0.5 m, 2 … 10 m) and for each arm **"Over a continuous pavement"** (the
    road's `mk`: a lowered kerb across its mouth, the pavement running on – at both ends of that road, as the
    record has it).  A fault found on the way: a junction whose road's line was changed (or that was cut, joined,
    welded) is made whole again after all of a chunk's operations (`NetEdit::finish`: its cuts and corners worked
    out as the map's build does) – which threw away a cut or a corner set *later* in the patch.  Now such a later
    `set` of `ca` / `cb` / `fr` stays (`NetEdit::keepSet`).
  - **The sheet on a phone held upright** (the 2.3.0 phone check: a junction's sheet covered 68 % of the picture):
    a junction's sheet begins at 40 % (`ed-low`), and every sheet has a **grip** at its top (a finger's height, a
    pill drawn) – dragged, the sheet is as high as wanted (a fifth of the picture to 85 %), and stays so while the
    editor is open.
  **Not built, and why:** bus lanes and a solid line *between* two lanes of one direction (both need members of the
  road's record and the lane graph's rules – who may use a lane, who may change lanes – that 1.7.7's map has no
  data for; with N5's signal groups per lane they come as one change – the solid line came with N5, 5.6 "as built
  (2.4.0, N5)"; bus lanes came with lane u – "as built (2.4.0, lane u)" below); the elevation profile with bridge / tunnel
  ramps as handles (it is N2's – bridges and tunnels); the strip's lamps (S3's "repeat along a line" places them),
  limit changes (a stretch's limit is "Applies to: a stretch" of the section strip, or "Cut here" and the limit),
  parking bays (R4's parking fields); a crossing's island and a signalled crossing (the islands are R1's `islands`
  – below –, a crossing's lights are S4's controller); a roundabout taken back to one junction other than by undo,
  ~~its central and splitter islands, more lanes on the ring~~ (2.6.0 lane n; 2.6.x roads – above).  **Frontage** (`roadside.ts`'s hedge, fence, wall or
  lawn behind the pavement, the verge's young trees): its members (`ft`, `fh`, `fo`, `vt`) are the road's own, and
  its gaps could mostly be found without OpenStreetMap (buildings from the tiles' rings, other roads from the world;
  not the paved yards OpenStreetMap maps as areas) – but what the map's build made of it is not only triangles:
  each hedge, fence and wall is a run of the tile's collision segments, and the verge's trees are entries of the
  tile's tree list.  Made anew, a hedge taken away would leave its baked wall standing invisibly (the regenerated
  roads change triangles only; B3's switches act on single walls), and the struct triangles masked in its band
  would take the barriers OpenStreetMap maps there (`objects.ts`) with them, which cannot be told apart in a tile.
  So frontage waits for G6 (owner runs in the tiles: which triangles and walls belong to which road) – until then
  the section strip keeps what stands behind the pavement as the map has it (a preset keeps it too).  **Traffic islands** (`islands.ts`) are drawn from OpenStreetMap's areas and tags
  (`area:highway=traffic_island`, `crossing:island=yes` on a node, the space between split branches with their
  `median:contents`) which no game has: an island the editor would make needs a record of its own first.

  As built (2.4.0, lane u – bus lanes; `src/world/{types.h,world,lanes}`, `src/editor/tools/{section,buslane}.cpp`,
  `src/ui/editor/section.cpp`, `src/worldgen/{roadmesh,streetpaint}.cpp`, `src/sim/{traffic,rules,cyclists}.cpp`;
  tests `editor_bus_lanes_test`, `game_bus_lanes_test` (real map)):
  - *The record.* A new member of the road, `bl` (`BusLaneBits`, world/types.h – `bl` in a patch, a `set` like any
    member of the record, re-meshed as one of `roadMemberShows`): 1 the right-most lane of who drives a → b is a bus
    lane (Zeichen 245), 2 the same b → a, 4 "Taxi frei" (1026-30), 8 "Radverkehr frei" (1022-10), 16 its surface red.
    A bus lane is only where its direction has two lanes or more (`busLaneOf`; the strip offers it only there, and
    a direction left with one lane loses it).  A road turned round (`netops`) and a section turned round take the
    bits with their directions.  No map file has it: the 1.7.7 map build reads no `lanes:psv` / `busway=lane` /
    `bus:lanes` tags (the road's record has no member for them), and its `highway=busway` roads are in the network
    as `ACCESS_PRIVATE` like any private road – the map's own bus lanes cannot be read from the map as it is; they
    need the map build to write `bl` (a slice of the pipeline, not of the game).
  - *A street for buses only* – `NoUse` `NO_NOT_BUS` (`no&64`): the inspector's "Buses only", the area rules' list,
    the preset "Street for buses only"; every vehicle but a bus is shut out (the player's car: reported as a road
    shut to it; the traffic's cars: not `drivable`; the buses follow their lines).
  - *The editor.* On the section strip the lane next to the kerb of a direction with two lanes has "Bus lane – Buses
    only in this lane"; a road with one has "Also allowed in it: Taxis, Bicycles, Red surface"; the strip draws a bus
    lane red with "BUS".  Presets "Main road with bus lanes" (2 × 2 lanes of 3.25 m, the outer ones bus lanes,
    pavements of 2.5 m, marked) and "Street for buses only".  Whatever changes a road's `bl` (or its lanes, where it
    has bus lanes) – the strip, a preset, paste – puts into the same step the **sign at the start of each bus lane**
    (`busLaneSignOps`): a post with a 245 read by who drives it within 40 m of the lane's start gets the plates the
    record says (245, 1026-30, 1022-10) or loses them (the post with them, when they were its only ones); none – a
    new post 3 m into the lane on the right beyond the kerb.  Only where the tiles are loaded (as the junction's
    priority signs).
  - *The paint* (the mesher, made anew on a change): the boundary between the bus lane and the next is a broad line
    (25 cm, Zeichen 295) broken (3 m line, 3 m gap – Zeichen 340) over the last `BUS_LANE_OPEN` = 30 m before the
    stop line at its end (on a road otherwise not marked too: it is part of the bus lane); "BUS" in the lane every 60 m (one at least) read by who drives it; red under it where the
    record says so.
  - *The lane graph.* The bus lane is lane 0 of its direction (`Lane::bus`).  Who turns right at the junction at its
    end does so from the bus lane and from the lane beside it (over the broken line); a path from another lane does
    not lead into a bus lane (into the lane beside it instead).  A way (`LaneGraph::route`: the autopilot, the
    navigation) never goes from another lane into a bus lane, unless the vehicle is a bus (`onBusLanes`).
  - *The traffic.* A car does not take a path into a bus lane (`chooseNext`) and does not come into being on one; a
    bus on the lane beside a bus lane moves over into it where that leads its way on (and while 30 m are left; not
    over a solid line between the lanes) – a bus without a line too; cyclists ride in a bus lane only with
    "Radverkehr frei".
  - *The rule monitor.* A vehicle that is not a bus along a bus lane for more than 20 m outside the last 30 m before
    its junction: `busLane` (minor, "Drove along a bus lane" – Anlage 2 StVO Zeichen 245), in 28 languages.  The
    player drives no taxi or bicycle on a road – their plates matter to the traffic's cyclists only.
  - *Not built:* a bus lane on the left (beside the median) or one that runs over a stretch only (use "Applies to: a
    stretch" – the road is cut there); a lane count that changes along a road other than by cutting
    the road ("Applies to: a stretch" of the section strip cuts the road: two roads with their own
    lanes, which meet at the cut as at any junction of two roads – 2+1 roads do it so, below); ~~times on the sign (a bus lane from 7 to 9 only)~~
    (2.6.0, lane n: the lane's sheet has **Bus lane holds** – always / Mon–Fri 7–9, 16–19 h / Mon–Sat 6–20 h, the
    record's `bl` bits 32 `BL_PEAK` and 64 `BL_DAY` (`busLaneTimes`); the sign gets the panel 1042-33 with the times;
    by the game's clock (`Traffic::clockMs`, `Traffic::busLaneNow`) the traffic keeps out of it and the rule monitor
    reports `busLane` only while it holds – outside its times it is a lane for everybody; the navigation's routes keep
    out of it at all times; `buslane_times26_test`); taxis in the traffic (it has none).

  As built (2.5.0, lane z – **2+1 roads**: `src/editor/tools/passing_edit.cpp`, the preset in `section.cpp`,
  `src/ui/editor/section.cpp`, `Traffic::passing` in `src/sim/traffic.cpp`, `RoadMesher::mergeArrow`; flag
  `EF_PASSING` = 8192 in `world/types.h`, the record's `f&8192`; tests `editor_passing_test`, `game_passing_test` (real
  map)).  The lane count changes along the road the only way the record can have it – the road is cut, each stretch
  is a road of its own:
  - *The preset* "2+1 road (alternating overtaking lane)" of the section strip (`Editor::makeTwoPlusOne`): the one road
    selected is cut into stretches of about 1000 m (`PASSING_STRETCH`; two at least, each 100 m at least –
    `PASSING_MIN`; refused, said under the presets, on a shorter road, a bridge, a tunnel, a roundabout's road or a
    carriageway of a dual road), each three lanes of 3.5 m with hard strips of 0.5 m – two forwards on the first,
    two backwards on the next and so on –, marked, edge lines, asphalt, the double centre line and `EF_PASSING`.  One
    step (splits and sets of ordinary operations, as "Applies to: a stretch"); the first stretch selected.  The preset
    pressed on a stretch of a 2+1 road moves its passing lane over to the other side (lf ↔ lb); another preset takes
    `EF_PASSING` away.
  - *The lane graph* needs nothing new: at a cut (a junction of two roads) both lanes of the two lead straight into
    the one (`completeNode`: lane i into lane min(i, n − 1); the junction's merge rule says who goes first), the one
    into the lane at the kerb of the two.
  - *The paint*: the line between the directions double (as on a road of four lanes), three arrows bent to the right
    (Zeichen 297.1) 30, 80 and 130 m before the passing lane ends.
  - *The traffic* (`Traffic::passing`, on a stretch with `EF_PASSING` and two lanes its way; not buses, emergency
    calls, cars going round something): behind someone slower within 60 m – a car of the traffic or the player – that
    it is catching up with and that is 2.5 m/s slower than it would like to go, with 160 m of the passing lane left, it
    moves over onto the passing lane at once where there is room (else not now); on the passing lane it goes back to
    the right once nobody is there from a car length behind it to 35 m ahead (the player's car too), and in the last
    120 m whatever – if there is no room, the lanes' merge at the cut takes it.
  - *Not built:* the lane-end taper drawn in the road's surface (the stretch's three lanes run to the cut, where the
    junction's area joins them); a 2+1 over several roads selected at once (one road at a time; a road's junctions
    end its stretches); ~~the player told off for driving on in the passing lane (Rechtsfahrgebot)~~ (**2.6.x,
    editor:** on a stretch with `EF_PASSING` and two lanes the player's way, driving on in the left one at more than 8 m/s
    with no car of the traffic on the lane at the kerb from a car length behind to 80 m ahead, for longer than
    `RuleMonitor::PASSING_FREE` (8 s), is the fault `keepRight` (minor); the stretch's last 150 m do not count – test
    `editor_lane26x_test`).

**Quick fixes** (the request's "overlapping, wrongly modelled pavement, quick and great to fix") – one-tap actions
on a selection, each a short list of ordinary ops:

| Fix | Does |
| --- | --- |
| "No pavement here" (left / right / both) | `sl`/`sr` = 0 over the selection |
| "Pavement only up to the junction" | trims overlapping pavements of the arms at the kerb lines |
| "These two are one road" | merges a duplicated carriageway or a pavement mapped as its own way into the road |
| "Make one asphalt" | removes median/kerb between selected carriageways (`md` = 0, join) |
| "Widen / narrow to the picture" | drag the kerb onto the aerial picture: width and shift in one |
| "Swap sides", "Mirror to the other side" | exchanges `xl`/`xr`, or copies one to the other |
| "Fix all findings on this road" | runs the validation fixes that are unambiguous |

Pedestrian ways of their own ("minor roads": paths, steps, cycle tracks away from roads) are drawn with the same
line tool with a path preset; today they exist only as baked ground (ts:`tools/mapgen/paths.ts`), so the patch adds
a `path` kind (line + width + surface) that the generator meshes and the pedestrians may use.

As built (R4, lane B – `src/editor/tools/footpath.{h,cpp}`, `ground_edit.cpp`, `src/ui/editor/ground.{h,cpp}`,
`tests/editor_r4_test.cpp`, `tests/game_r4_test.cpp`): no `path` kind of its own – a footpath the editor makes **is a
footway of the network** (lane A's `addRoad`, kind `footway` / `path`: a strip between two pavements level with it,
`no` = 1), because the people on foot walk the pavements of roads (`sim/pedestrians`): so they walk every footpath,
it joins the streets it meets (they are cut there), and its line is changed as any road's ("Change its line").
- **The paths the map's build drew into the ground** (ts:`paths.ts` – strips of the tile's `ground` mesh in a path's
  material: `GM_PATH`, `PAVING`, `SETT`, `ASPHALT_OLD`, `CONCRETE`, `GRAVEL`, `DIRT`, not on a road's surface) are
  **selectable**: a tap onto the bare ground looks for such a triangle there and follows the strip both ways
  (`bakedPathAt`: steps of 1.5 m, each place put into the strip's middle, up to 45° of bend a step, 400 m at most) –
  the thing of kind `path`, named in a patch by its middle line (`at`), its width (`len`) and its material
  (`code`).  Its sheet says its width and length and has **"Delete"** – `{"op":"del","t":{"k":"path",…}}`: every game
  masks the triangles of that material whose middle lies in the strip (`inPathStrip`; not beyond its ends, so the
  pavement it meets stays), together with the roads' own mask of the ground (`maskBaked`) – and **"Make it a path
  you can change"** (`Editor::replacePath`): one step of the `del` and lane A's new road along its middle line, its
  ends moved onto the kerb of a road within 4 m of them (so it joins the street), as wide as the strip
  (`footpathMembers`: a strip of 0.2 m between two pavements of the rest, at least 0.9 m each – a path narrower than
  2 m becomes 2 m) and of its material (the pavements' `wm`, the road's `s` by `surfaceOfGround`).  A tool's own
  operations go into the step another function makes through `Editor::nextStep` (taken by `commit`).  The roads made
  anew (`RoadRegen`) forget the footprints of the roads and junctions a patch made once they are not in the world any
  more (`forgetGone`, at every `after`: an undone new road, the piece of a road it cut off, their junctions, `cover`'s
  footprint of a road that went) – before, the ground under an undone new road stayed masked until the map was
  loaded anew.
- **New footpaths and pavements drawn anywhere** (More → "Paths and pavements": width 2 / 2.5 / 3 / 4 / 5 m, surface
  usual / paving stones / slabs / asphalt / cobbles / gravel / earth; "New footpath", "New pavement" – its places
  tapped one after the other): `Editor::addFootpath`, the same footway.  A footway's sheet (any road with `no` & 1,
  class track, kerbs flush) has its **width −/+ 0.5 m** and its **surface** (`Editor::setFootpaths`, through
  `changeRoads`).
- **"No people on foot here"**: an outline tapped, an area with lane C's rule `no` = 32 (`NO_PEDESTRIAN`).
- A road's own pavements – add, width, kerb, material – are the section strip's (R2, above); **not built (R4):**
  driveways and lowered kerbs at stations along a pavement (they need a member of the side and the mesher to read
  it), a `path` that is no road (a strip the mesher draws without the network), steps.

**As built (N1, N2 – 2.4.0, lane x: `src/editor/tools/newroad{.h,.cpp,_edit.cpp}`, lane A's `roadnet_edit.cpp`
`roadLine` / `addRoadWith`, `src/worldgen/elevation.{h,cpp}`, `src/worldgen/tunnel.{h,cpp}`, `src/ui/editor/structure.{h,cpp}`;
tests `newroad_test`, `game_newroads_test` – real map).**
- **New roads and motorways.**  The bar of "New road" has two kinds more – **Motorway** and **Slip road** – and, for
  every kind, **where it crosses roads**: *Junction* (as before: each road crossed is cut and joined), *Bridge over*,
  *Tunnel under* (a motorway: over, unless chosen otherwise).  (v24-fix3: these choices are folded into one button
  that says them – "Motorway · 2 lanes each way · Bridge over" – and unfold when it is tapped; the first place tapped
  folds them again: unfolded, the bar took 56–64 % of a phone held upright.)  A motorway is drawn as one line; two carriageways are
  made of it (`motorwayRecord`: the map's own record of such a carriageway – A 44: lanes of 3.75 m, hard strips of
  1.5 m, no limit, `EF_DUAL`), one each way, each on its side of the line (driven on the right), 2 · 3 · 4 lanes
  (`Editor::motorwayLanes`).  A slip road (`slipRoadRecord`: class motorway link, one lane one way as drawn, 80 km/h,
  `EF_LINK`) that ends on a carriageway cuts it there; the applier makes that junction a **merge** (or, leaving the
  carriageway, a diverge) by the map build's rule – lane A's `NetEdit::rolesOf` is control.ts step 2 already; steps 1,
  4 and 5 read OpenStreetMap's signs, crossings and turn restrictions, which a drawn road does not have, and step 3's
  lights are the junction view's "Traffic lights".  The heights of every new road are those the map's build gives a
  road: **tools/mapgen/elevation.ts translated** (`gen::solveElevation`: the terrain under its points, relaxed along
  it, the junctions and roads it meets held at their heights by pins, bridges' and tunnels' points free, the
  grade-separation pass, the junction planes `fitJunctionPlane`).  Over or under: where it crosses a road its height
  is lifted to the deck the build asks for (5.4 m over a road of standing, 3.6 m over a lesser one – deck to road)
  or lowered under it by a tube's height and the road's deck, flat over the crossed road's footprint, with ramps of
  4 % (motorways), 6 % (main roads), 8 % (others) – `gradeSeparated`; the stretch whose deck stands more than a metre
  clear of the ground becomes a **bridge** (its own road, `EF_BRIDGE`, layer 1), the stretch that lies deep enough for
  a tube and its cover a **tunnel** (`EF_TUNNEL`, layer −1) – `structureStretches`; between them junctions of two
  roads.  (The roads of the map it crosses keep their heights: elevation.ts's dip of the lower road is off,
  `dipBelow` – the deck takes the whole headroom.)  **The signs of its junctions** are tools/mapgen/signs.ts
  `junctionSigns` and `limitSigns` translated (`junctionPosts`, `postBeside`): give way / stop / priority (205, 206,
  306 / 301), a roundabout's 205 + 215, none on an acceleration lane, the motorway sign 330.1 where a slip road leaves
  a road towards a motorway, a zone's beginning and end, no entry at the far end of a one-way road (267), a dead end
  (357), access plates, a limit after the junction – on the new roads all of them, on the map's roads at those
  junctions only who gives way to whom, and nothing that stands there already.  They are worked out once the world
  has the new junctions (their roles, cuts and stop lines are the applier's) and go **into the same step** (one undo
  takes road and signs; `Editor::signNewRoads`).  The planner's network: the new roads' ways and turns come in through
  the route overlay (S2's `RouteOverlay::follow` – `appendEdge`/`put` grow the graph; the numbers after the map's own,
  `PatchSet::numberNet`) – the navigation, the drive by itself and the traffic use them.  The ways one can drive around on
  (`NetIndex::main`, routegraph's `mainWays`: there and back again) are worked out anew whenever the overlay changed
  the network's turns (`editorMainAnew`) – "Drive there" goes onto a new road that leads somewhere (a motorway with a
  slip road off its far end), not onto one that ends nowhere.  A road drawn from a road's dead end (or from a junction
  of two roads, which has no area) begins at it – joined, not drawn beside it.  A drive to a place (the big map's, a trip's stops) goes to the road
  the editor made there when it is the nearest (`Game::edgeNear` asks the loaded world for roads the overlay has – the
  index of the whole map does not know them).  The numbers of what patches make begin after the map's own (`MapLoader::mapEdges`,
  `mapNodes`); a map patched after its build (meta `patched`: Nordhessen's chunks and net.bin have 4 roads and 6
  junctions more than its map.json counts) gets a margin of 4096 (`PATCHED_MAP_MARGIN`) – else a new motorway took the
  numbers of the map's roads and junctions there and was joined to them.
- **Bridges and tunnels.**  A road's sheet has **"Make a bridge here"** and **"Make a tunnel here"**: around the road it
  crosses nearest to where it was tapped (within 80 m; else 30 m round that place) the road gets a point every 5 m,
  the stretch spans straight from one end to the other (a deck, a tube – as elevation.ts's free structure points),
  lifted over (lowered under) the roads it crosses with their headroom, the rest of the road ramps to it; it is cut at
  both ends of the stretch (lane A's `changeStretch`) and the part between gets the flag and layer – one step, the
  part selected (`Editor::makeStructure`).  On a bridge or tunnel – one the editor made or one of the map's – the
  **handles**: the **height of the deck** (the depth of a tunnel's road under the ground) − / + 0.5 m
  (`liftStructure`: its road higher or lower, the junctions of two roads at its ends with it – a junction's `set` of
  x, y, z –, the roads beyond ramped to it over the ramps' length, not further than their far ends; at a junction of
  more roads its end stays and the structure ramps itself), the **ramps** − / + 10 m (`setRamps`), the room over the
  roads crossed (`clearanceOf`), **"Give crossing roads their headroom"** (`clearBeneath`: elevation.ts's rule – the
  deck raised, the tunnel lowered, by what is missing) and **"No bridge here" / "No tunnel here"** (`removeStructure`:
  the flag off, the road and its ramps on the terrain again).  The bridges' picture is R1's (deck sides, parapets,
  piers of `roadmesh`).  **A tunnel's picture** (`worldgen/tunnel`, made anew with the roads by `RoadRegen`, also at
  load for whoever plays with the patch): the **tube** – walls and a ceiling 5.2 m over the road, seen from inside –,
  a **portal** where the ground closes over it, and for every road below the ground (a tunnel's approach, a cutting)
  **walls** from below the road up to the ground beside it (where the road's middle lies below the ground – a road
  along a slope is none), with collision walls; **the opening in the terrain
  mesh**: the terrain's triangles over the road's footprint that lie above the road are masked out where the road runs
  in a cutting and where the ground over a tube is thinner than 1.2 m (`terrainOpen`; `TileManager::mask` of the layer
  "terrain" – every level of the tile's LOD).  A car drives on the road under the terrain as on any road (the ground
  under the wheels is the road's surface where there is one at the car's height).
  The collision walls of what is made anew – a new bridge's parapets, the walls of cuttings and tubes – stop a car
  as the map's own do (`RoadRegen::walls` → `EditorHost::roadWalls`: the game's collider has them under a key of their
  own beside each tile's).
- **Not built (2.5.0):** tunnels' lights (built in 2.5.0: below, "a tunnel's lamps"); the terrain's own heights changed under a cutting (it is masked, not
  dug: the ground beside a cutting stays where it was – R5's brushes do that by hand); interchanges as one tool
  (a slip road is drawn by itself – built in 2.5.0, below); ~~a bridge's deck dragged in the 3D view (the handles are steppers in the sheet)~~ – built in 2.6.x (maps lane), below.  *Not built in 2.6.x by the roads
  lane, and why:* the editor's drags reach a tool as places on the ground (`ShellHost::placeDrag` – the ground under
  the finger); a deck's height is not a place on the ground, it needs the finger's way up or down the screen (or a
  vertical plane through the deck to cast it on), which the shell did not pass.

**Fixed (2.6.x, maps) – the ramp between two structures close together.**  A road beyond a structure ramps from the
junction's new height to the ground and, from the ramp's end, keeps its own heights (`Editor::structureOps`).  Where the
road already ramped to another structure – a bridge and a tunnel 100 m apart, as `game_newroads_test` builds them – its
own heights at the ramp's end were not the ground: the profile stepped there (0.8 m in 5 m), a kink that threw the car at
50–60 km/h; it spun, drove on backwards and now and then over the median onto the other carriageway – the test's flaky
"through the tunnel" / "arrived".  Now the ramp aims at the ground near the junction and blends into the road's own
heights over the second half of the ramp (`rampHeight`, newroad.h): smooth where it ends.  Tests: `editor_deckdrag_test`
(the profile between a bridge's and a tunnel's ramps), `game_newroads_test` (the car never spins: forwards all the way).

**As built (2.6.x, maps) – a bridge's deck dragged in the 3D view** (`src/editor/tools/deckdrag.{h,cpp}`; the shell's
`ShellHost::rayDrag` in a marked block of `src/ui/editor/shell.{h,cpp}`; wired in `game_editor.cpp`; test
`editor_deckdrag_test`).  The shell now hands a tool a drag by **the ray through the finger** (`rayDrag`, asked once when
a drag begins, before `placeDrag`; then on, lifted, broken off – a second finger breaks it off).  With a bridge or a
tunnel selected, a drag that begins within 4 m of its road's middle line (the ray's nearest approach) takes the deck; the
finger's ray then meets the upright plane through the place taken, facing the camera, and how far above or below that
place it meets it is the lift, in the sheet's steps of 0.5 m (at most 30 m).  While the finger moves the shell says the
lift ("Up or down by +1.5 m"); lifted, `Editor::liftStructure` lifts the deck by it – one step, the junctions at its ends
and the ramps beyond with it, undone by one undo; broken off, nothing.  A drag elsewhere moves the view as ever.  The
sheet says it under the deck's stepper ("Or take the deck in the picture and pull it up or down"; for a tunnel "the
road").  Texts `ed.mp.*` in 28 languages; audit row "ed-structure-deckdrag".

**As built (2.5.0, lane z – the interchange: `src/editor/tools/interchange.{h,cpp}`, `Editor::roadLine`'s shared cuts and
`emitCuts` in `roadnet_edit.cpp`, the button in `src/ui/editor/structure.cpp`; tests `editor_interchange_test`,
`game_interchange_test` – real map).**  A motorway's carriageway or a road it crosses, tapped within 120 m of the
crossing, has **"Interchange here (diamond)"** in its sheet (`planInterchange`): the crossing nearest the tap of a
carriageway (one-way, class motorway) with a road (trunk … residential), and the other carriageway's crossing of
the same road beside it (opposite way, within 90 m).  On each side a line is drawn as a slip road (`slipRoadRecord`,
`roadLine` "join"): from the carriageway 260 m before the crossing, measured along it over the carriageways that go on from its
junctions (320, 400 where that lies on a bridge or beyond its end), a curve out to the road crossed 45 m beside the carriageway (60 … 150 m where the road is a bridge there), and on
from that point back onto the carriageway as far after the crossing – cut at both ends (the applier's roles: a diverge
and a merge where who comes on the slip road gives way) and in the middle, where the two slip roads meet the road
crossed at a junction of four roads (its control the applier's: who comes off the slip roads gives way).  Both sides
cut the road crossed: the lines of one step collect their cuts (`SharedCut`) and `emitCuts` makes them in order along
each road before the new roads – two lines drawn one by one would each cut the same road as it was.  One step, the
signs of the junctions in it (`signNewRoads`: 330.1 at the start of each on-ramp, the give-way signs).  Refused, said
in the sheet: "No room for an interchange here" (the carriageways or the road crossed not on the ground where the slip
roads would meet them), "No motorway crosses a road here".  *Not built:* other shapes (~~a half or full cloverleaf~~ –
2.6.x, roads, below –, a trumpet), traffic lights at the slip roads' junctions (the junction view's "Traffic lights" does it), lanes added on
the road crossed for turning.

**As built (2.6.x, roads – interchange shapes: `planInterchange(…, InterchangeShape)`, `loopLine`, `linesCross` in
`src/editor/tools/interchange.cpp`, `Editor::makeInterchange(x, z, shape)`, the buttons in `src/ui/editor/structure.cpp`;
test `editor_interchange_shapes_test`).**  Where the diamond is offered, the sheet also has **"Interchange here (half
cloverleaf)"** and **"(cloverleaf)"**.  Both keep the diamond's two sides (their slip roads and the junction on the
road crossed) and add loops – slip roads of their own at 40 km/h, one lane, one way, each turning right through three
quarters of a circle: the **half cloverleaf** on each side the loop from the road crossed onto the carriageway (in
the quarter before the crossing: it leaves the road crossed going outwards, turns round and merges onto the
carriageway close before the crossing), the **cloverleaf** also the loop from the carriageway onto the road crossed
(in the quarter after it: it leaves the carriageway close after the crossing and joins the road crossed heading
towards the motorway) – between the two loops the carriageway's weave under or over the road crossed.  A loop's circle
is 32, 40 or 50 m round (the first that fits), 8 m clear of the carriageway's edge and 6 m of the road crossed's;
where it meets the carriageway (20 … 80 m from the crossing) and the road crossed (14 m apart for the two loops of a
side) must be on the ground; the diamond's junction on the road crossed then lies beyond the loops (`beyond`).  No
line of the plan may cross another where neither is joined (`linesCross` – the lines of one step are not yet roads, so
`roadLine` could not join them): else, or where nothing fits, "No room for the loops here".  One step with the
diamond's cuts (`emitCuts` – a side of a cloverleaf cuts the road crossed three times) and its signs.  *Not built:* a
trumpet (a road that ends at the motorway – the plan looks for crossings), a full cloverleaf's collector lanes.

**As built (2.5.0, lane z – a tunnel's lamps: `worldgen/tunnel.cpp`, the tiles' `glow` – `MeshAcc glow` of
`TileData`, the overlay "glow" of `TileManager` in an unlit material of its vertex colours; test
`editor_rail_tunnel_test`).**  Under the ceiling of every tube the editor makes or changes (made anew by `RoadRegen`),
on both sides, a strip of light 1.5 m by 28 cm every 12 m (`TUNNEL_LAMP_EVERY`), warm white and always on – drawn
unlit, so it shines by day and by night; a cutting has none.  *Not built:* light thrown by them (the tube's walls are
lit as the scene is); the lamps in a baked map (the bake writes the tiles' own meshes, which have no such layer – a
baked tunnel has its tube without lamps).

### 5.6 Signs, signals

**Sign changer.** Select a post (or `＋ Sign` at a place – it stands at the road's edge, facing oncoming traffic,
height by the usual rules). The sheet shows the post as it stands, plates top to bottom, drag to reorder, ✕ to
remove a plate, "+" to add from the **catalogue**: the 159 graphics of `web/signs` grouped by family (danger /
priority / mandatory / prohibition / information / supplementary) with the official titles from `manifest.json`,
search by number, recently used, and the drawn signs with a value (`signart.h`): limit (a number pad), time panel
(from–to, days), mass, width, distance, town sign and direction signs with **text**. **Combined signs**: several
plates on one post (the model already is a list, `tilefmt.h:171`). **Two-sided**: a toggle "also on the back" adds a
second plate set facing the other way (stored as a second post entry at the same place with yaw + 180°, flagged so
that the renderer draws one pole). **Custom shields**: motorway number (blue hexagon), federal road (yellow),
European route (green), exit number, motorway direction board (blue, lines of text with arrows and shields) –
templates drawn by `signart` from parameters: `"shield:A:49"`, `"board:blue|Kassel-Süd|↗|A49"`; a patch may also
carry its own SVG as an asset for a truly custom plate. Bulk: "replace every 274-50 on the selected roads by
274-30". The sign's **rule** (what it makes the road) is offered with it: "also set the limit of this road from here
to …" – signs and rules stay two things, but the editor proposes the pair in both directions.

As built in S1 (`src/editor/tools/sign.{h,cpp}`, `src/ui/editor/signs.{h,cpp}`, `tests/editor_signs_test.cpp`,
`tests/game_editor_signs_test.cpp`):

- The **catalogue** is the 159 graphics of `web/signs` (titles from `manifest.json`) plus every sign `render/signart`
  draws (`signArtList()`), ≈ 400 entries in seven groups (danger, priority, mandatory, prohibitions, information,
  directions and road numbers, additional plates), searched by number or by words of the name, with the signs used
  last as a group of their own. A tile shows the graphic, or – for a sign the game draws – a small canvas drawn by
  the game's own code. A sign that shows something of its own (a time, a mass, a name) asks for it after it was
  chosen: usual values as buttons, and a field to type.
- In the inspector a post's **plates** are cards, top to bottom, each with ↑ ↓ ✕; a card pressed opens the catalogue
  to replace it, "Add a plate" to append. The last plate taken away deletes the post. The line of codes to type
  stays below as the quick way for who knows the numbers.
- **Two-sided**: not a second post entry but a member of the post, `b` – the plates of its back, top to bottom
  (`SignPost::b`, `tilefmt.h`; no file of the map build has it). One record, one pole, one `set` in the patch;
  `SignRenderer::build` draws the back plates turned half round. The back has its own list of cards.
- **Custom shields and boards** are codes of the official catalogue with the words after the colon, as the town sign
  always was (`310:Name`), not the `shield:`/`board:` names first thought of: `401:7` (federal road, yellow),
  `405:49` (motorway, blue six-cornered shield), `406:12` (junction number), `410:45` (European route), `437:Name`
  (street name), `385:Name` (place board, green), `448` / `449:line|line|line` (blue motorway boards), and the
  pointed direction signs `415` / `418` (yellow), `419` / `432` (white), `430` (blue, to the motorway) with `-10`
  pointing left and `-20` right, `:Name|second line`. An own SVG as an asset waits for B4.
- **The rule a sign stands for.** The game derives no rule from a sign: limits, zones and the built-up area are
  members of the road. So the changer offers the pair: when the selected post carries a plate that stands for a rule
  its road does not have – `274-N` (the limit, for the direction that reads the sign), `274.1` (zone), `325.1`
  (walking pace), `310` / `311` (built-up area on / off), `1020-30` (residents only) – the inspector shows one button
  saying so in words ("Set the speed limit of Schulstraße to 30 km/h"); pressed, the road is changed in the same
  session through `MapLoader::edit`, and lanes, rule monitor and traffic have it at once. **One-way signs** (round
  2): "no entry" (267) – for the direction that reads it – and the arrow of 220-10 / 220-20 where it points along the
  road offer "Make … a one-way street"; the lanes follow as the road inspector's "direction" does (`roadChange`).
  Priority signs (205, 206, 301, 306) are roles of junction arms: the junction view (R3, 5.5 "As built (R3)") sets the
  role and the signs follow it there.
- **The other direction** (round 2; `roadSignOffer` / `placeRoadSigns` in `tools/sign`, `SignUi::drawRoad`): a road
  (or several) selected whose limit or zone a patch of the player's changed has the button "Put up the signs for
  this: n" – one step that puts a post where each such road begins, for each direction that is driven, on the right
  of who comes (zone 30: 274.1, walking pace: 325.1, else 274-N), and where the one road that goes on begins (its
  own speed again). A road that just continues another with the same rule gets none; after a junction only what is
  not the usual speed (50 built-up, 100 outside) is signed; a post at that beginning that says another speed gets the
  new plate instead of a second post. Zone *ends* (274.2) are put up by the area tool (5.7), not here.
- **A plate replaced on many posts**: several things selected with signs among them – their plates as buttons
  ("Replace a plate on all of them"), the catalogue says by what, `replacePlate` does it as one step. The posts are
  chosen as any several things are (box, lasso, "all like this one"); ~~"the signs along the selected roads" as a
  selection of its own is not built~~ – **built in 2.6.0 by lane x**: a road's sheet has "Select the signs along
  it: n" (`signsAlongRoads`, ui/editor/signs.h – the posts within 8 m of the carriageway's edge of the selected
  road and the others selected with it); a tap selects them in the road's place, and the sheet of several things
  offers the plates to replace, moving and deleting as ever. Test: `editor_changes26_test`.
- **Road mirror**, bollard, bench, litter bin: new kinds of `TileObject` drawn by `render/props` (`propKinds()`),
  placed and replaced by one another through the object's "Kind"; each stands in the collider as a post.

**Traffic lights.** Select a signalised junction: a top view with the arms numbered by group and a **programme
strip**:

```
 group  │ 0          10         20         30         40         50      cycle 60 s   offset 12 s
 1 N–S  │ ▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▒░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░▚     ▓ green  ▒ amber  ░ red  ▚ red+amber
 2 E–W  │ ░░░░░░░░░░░░░░░░░░░░░░░░▚▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▒░░░░░░░░░░░     drag a boundary = duration
 3 ped  │ ░░░░░░░░░░░░░░░░░░░░░░░░░▓▓▓▓▓▓▓▓▓▓▓▓░░░░░░░░░░░░░░░░░░░░░░     tap a bar = state · [+ group] [+ phase]
```

"What it has": per arm – main head, repeat head, pedestrian heads (with button), the **green-arrow plate** (today
computed: override on/off), and a **separate arrow signal for a turn** (right or left). The last needs signal groups
per *turn* instead of per arm – a change in `sim/signals`, `lanes` and everything that asks `Arm::sg`
(`world.h:48-51`); it is its own slice (N5 – built in 2.4.0, below), until then the strip edits durations, offsets,
pedestrian phases and the green arrow. Also here: "out of order: never / as everywhere / more often here (× n)" – an `event` rule on the
controller – and "restore the generated programme".

**As built in S4** (`src/editor/tools/signal.{h,cpp}` the model, `signal_edit.cpp` the editor's side,
`src/ui/editor/programme.{h,cpp}` the screen, `tests/editor_signal_test.cpp`):

- *Selecting.* A tap into the middle of a junction with lights (within 8 m of it), or onto a crossing with a light
  of its own, selects the **controller** – a thing of kind `signal`, named by the roads that meet there; a road
  selected near one (45 m) has the button "Traffic lights here" in its inspector.
- *The record.* A controller is what the map's files hold – `phases` (duration + one letter per group: G A R Y O),
  `off`, `ped` – plus four members only the editor writes (`SignalControllerJson`, `src/world/types.h`; left out of
  a record that does not use them): `out` (how many times as often as elsewhere the lights are out of order for a
  day; 0 never), `nf` / `nt` (switched off – flashing amber – every day from that hour to that one, also over
  midnight), `ga` (the green-arrow plate per group: 0 as worked out, 1 none, 2 wherever a right turn is free long
  enough). Every change is one `set` on the controller with `was` (`{"op":"set","t":{"k":"signal","n":…,"at":[x,z]},
  "v":{"phases":[…]}}`); a null value takes a member away. `Editor::setMembers` sets several members in one step.
- *The timeline.* One row per group, the cycle to scale as boxes in the lights' colours (red-and-amber striped), a
  scale every 10 s, each approach of a group as a small arrow turned to where it lies, and a mark where the
  programme stands now (`SignalSystem::cycleTime`).
- *What can be changed* (big buttons, no keyboard): the offset; the **times between the main phases** – amber, red
  and amber, red for all – each for every such phase at once; per phase its duration, what each group shows (a tap
  goes round green → amber → red → red-and-amber), its place in the order (earlier / later), a copy, delete; per
  group its green and the time the people crossing its road have (its red less the 1.5 s of clearance – the
  pedestrians' lights follow the vehicles', so "the pedestrian phase" *is* that red), and its green-arrow plate;
  the pedestrians' button (`ped`: a crossing's light that rests on the vehicles' green until asked); out of order
  never / as everywhere / more often (× 4) / very often (× 20); switched off at night with its two hours;
  "Restore the map's programme" (the members as the chunk's own file has them, as one step).
- *What is wrong* is said under the phases (`checkProgramme`): an amber shorter than 3 s, a group that never gets
  green, green that goes to red without amber, no phases. Conflicting greens need the junction's paths and come
  with the validation slice (R6).
- *Live.* After a step the controller's record is read from its chunk's file (the chunk of its place – for a few,
  that of a neighbour: looked for), every patch applied, the world's copy replaced (`MapLoader::edit` with only
  `signals`) and the game told (`EditorHost::signalChanged`): `SignalSystem::reread` takes the cycle, the groups
  and "out of order" anew, the green arrows of its junctions are worked out again, and where "out of order" is
  another answer now the junctions are put together anew (a junction whose lights are out is ruled by its signs –
  `World::lightsOut` is asked when a junction is completed). "Let the lights run" steps the lights (only them) while
  the editor is open, to watch a programme; the full "world runs" toggle of 4.1 is still to come.
- *Out of order, in the game.* `lightsOutWith` (`src/sim/signals.h`) is the world's and the lights' answer: the day's
  lot with the record's rate, and the hours of `nf`/`nt` by the game's clock (looked at every 5 s:
  `SignalSystem::refreshDark`). The port never wired 1.7.7's daily lot (`lightsOutBy(day, share)` – `app.cpp` said
  "when that layer is merged"); it stays off unless `?lightsout=` asks for a share, but a controller with a rate
  gets the original's share (6 %) times its rate. Whether the lot comes back for every light is the lead's call.
- *For N5* (separate arrow signals per turn): the lists are per group, not per approach – `ga`, the rows, the
  cells; an arrow signal will be a further group of the same controller with letters of its own in every phase,
  and `Arm::sg` becomes a group per turn. Nothing in the patch format changes for that.

**As built (2.4.0, N5 – Signals II)** (`src/editor/tools/signal{,_edit}.cpp`, `src/ui/editor/programme.cpp`,
`src/world/{types.h,world,lanes}`, `src/sim/{traffic,autodriver,rules,arrows,queues,emergency}.cpp`,
`src/render/actors.{h,cpp}`; tests `editor_signal_turns_test`, `game_signal_turns_test` (real map)):

- *The record.* An approach's arrow signals are a member of its arm in the junction's record, `tg`: the group for
  straight on, left, right (−1: the arm's own `g`; a U-turn goes with the left) – left out where there is none, so
  no map file changes.  An arrow signal is a group of the controller like any other: a row of the timeline, letters
  in every phase.  The world reads it into `Arm::turnLamp` / `turnSg` (−1 while the lights are out), and
  `Arm::groupFor(turn)` is the light that rules who takes that turn.
- *Who obeys it.* The traffic (at the line and on the tracks' gap check), the autopilot (the junction ahead and the
  one behind it), the emergency vehicles, the queue meter and the rule monitor ask the light of the turn they take –
  the rule monitor the one of the turn the lane leads to, or, where a lane leads several ways with different lights,
  the one the indicator says (none: straight on); a red-light offence is judged by that light.  The lane graph
  (`LaneGraph::yields`) compares the groups of the two *turns*: two groups never green (or amber) together in the
  programme (`greenTogether`) keep their paths apart – nobody gives way; where they are (an arrow that runs on
  beside the main green), the usual rules of one green count.  A programme changed while a junction has arrows is
  worked out again (`LaneGraph::unresolve`, in `Game::editorSignalChanged`).  A crossing of the map with a light of the
  junction's, on an approach, whose group is the approach's, is the light of the turn the vehicle takes (traffic,
  autopilot).  The people on foot at such a junction also wait while an arrow of a turn into the road they cross –
  or of a turn from that road's own approach – is lit (`Crowd::arrowInto`: their light follows the vehicles beside
  them, which have red then); a car waiting for the red of its arrow is not "stuck" (the traffic
  takes away cars that stand 45 s – an arrow's phase makes the cycle longer).  An approach with an arrow for turning
  right has no green-arrow plate (`findArrow`), and the plate's foes are the groups of the turns that cross it.
- *The heads.* Beside every main head of such an approach stands a head of three arrow lamps (red, amber, green –
  the lenses arrow-shaped, pointing the way): the right turn's on the head's right, the left turn's on its left,
  straight on's left of that; each is a `HeadSpot` of its own (`turn`), so the timers over the heads count its
  light too.
- *The editor.* The programme's sheet has "Arrow signals for turns": every approach of the controller (its arrow
  and road) with the turns it has (`turnsWithSignal` – the ways of `armWays`) as buttons Left / Straight on /
  Right, pressed where it has its own light.  Pressed (`Editor::setTurnSignal`): one step of two `set`s – the
  controller's `phases` and `groups` (and `ga`, where the record has one: none for the arrow), the junction's
  `arms` with `tg`.  The new group (`freeGroup`: one no approach and no crossing uses and that is red throughout,
  else a new one) is red in every phase, and gets a phase of its own before the approach's green begins
  (`withTurnGroup`: red and amber 1 s, green 8 s, amber 3 s, red for all 2 s; everybody else red) – fully
  protected; its durations, letters and order are then the strip's like any other phase's.  Pressed again, the
  arrow goes (`withoutGroup`: the last group's letters go, another one is red throughout; phases red for all
  after red for all are left out – the programme as before).  "Restore the map's programme" takes the arrows of
  its junctions away in the same step.  The arrow groups have rows of their own on the timeline, marked with the
  turn's icon.
- *Not built:* an arrow that runs on beside the main green (a "leading" or "trailing" arrow) is made by changing
  the letters on the strip – the editor proposes only the protected phase; a light per *lane* (a lane that turns
  and goes straight on is ruled by the turn the car takes); a separate light for cyclists.
  *Not built in 2.6.x either (roads lane), and why:* the record has a group per arm (`g`) and per turn (`tg`); a light
  per lane is a group per lane of an approach, and everything that reads a light would have to ask it by lane – the
  lane graph's yields (`greenTogether` compares the groups of two *turns*; with lanes it would compare lanes, and a
  shared lane would yield by its own group), the traffic, the autopilot, the emergency vehicles, the queue meter, the
  rule monitor (a red-light offence judged by the lane's light), the heads drawn over each lane, the programme's sheet.
  A cyclists' light needs the cyclists (`sim/cyclists.cpp`) to stop at a junction's line by a group of their own –
  today they ride with the vehicles' light of their arm and have no stop line – and a head with a bicycle lens.  Both
  are one change across `sim/`, `render/` (the heads, while two other lanes change the renderer) and the editor, that
  could not be compiled and proven through CI alone (no local builds on this machine) in the lane's hours: left whole
  for a lane of its own rather than half-landed.
- *A solid line between the lanes of one direction* (lane e's leftover, 5.5 "as built (2.4.0)"): a flag of the road,
  `EF_SOLID_LANES` (`f&4096` in a patch – the bit keys of S2; no map file has it), switched in the road's inspector
  ("Solid lines between the lanes"; the road is meshed anew).  The mesher paints the lines between the lanes of
  each direction solid all along (Zeichen 295); the rule monitor reports a change of lanes over it (`solidLane`,
  minor – "Changed lanes over a solid line", Anlage 2 StVO Zeichen 295); a bus does not move over to the lane its
  line needs across it (it finds its way back as when it has lost its line), and a car going round something in
  its lane takes the next lane only round road works.  One flag for the whole road and both directions: a line
  solid over a stretch only is "Applies to: a stretch" of the section strip (R2).
- **Bus lanes** came with lane u (2.4.0): 5.5 "as built (2.4.0, lane u)".

### 5.7 Areas and zones

Draw a polygon (tap corners, or lasso, or "the area between these roads", or pick a town's outline) and give it one
or more rules (3.3): zone 30 / 20 / 10 / walking pace (7) / 5; built-up area (sets `EF_URBAN` → default limits,
lamps, town signs offered at the roads crossing its edge); no pedestrians; no motor vehicles / no lorries / no buses
/ residents only; traffic amount (a slider 0…200 %); events (road works more/less/never, lights out, a demonstration
route); forest (density, leaf, seed) or single trees scattered; remove grass (cover → paved/gravel/bare); water.
The edge of a zone gets its signs proposed ("12 roads cross the edge – place zone signs?"). Areas are things like any
other (select, reshape, copy, delete) and are drawn translucent on the Areas layer.

**As built in S7, first part** (`src/patch/arearules.{h,cpp}` the registry, the applier's part in
`src/patch/apply.cpp`, `src/editor/tools/area.{h,cpp}` and `area_edit.cpp`, `src/ui/editor/areas.{h,cpp}`,
`tests/editor_area_test.cpp`, `tests/game_area_test.cpp`):

- *Drawing.* "More" → "Areas and rules" → "New area": a small bar of the tool appears under the top bar ("Tap the
  corners of the area …", take back the last corner, finish, cancel) and every tap on the ground is a corner
  (`ShellHost::placeTap`); the outline grows over the picture as lines of the page (`Shell::drawOutlines` – each
  corner put where the camera sees it; every area is drawn, the selected one and the one being drawn in the accent
  colour). "Finish" makes the area – one `area` operation with an id, without a rule yet – and selects it.
- *An area as a thing* (kind `area`) is named by the patch that made it: `{"k":"area","p":"<patch id>:<its id>"}`.
  The list of the panel shows every area of the patches in use and of the work in progress; a tap looks at it and
  selects it.
- *Picking an area on the picture.* A tap onto the **bare ground** inside an area selects the area – the smallest
  one round the place (`Editor::areaAt`); a tap onto an area's **line** selects it whatever stands there
  (`AreasPanel::tapped`, within some 13 px); and the inspector of anything that lies in an area has the entry "The
  area here" (`AreasPanel::extra`), since a tap onto a road or a tree means the road or the tree.
- *Reshaping.* "Change the outline" of the area's inspector arms a tool (`AreasPanel::beginReshape`): the corners are
  drawn as dots; a **drag that begins on a corner** pulls it (the shell asks an armed tool once per drag whether the
  place under the finger is its own – `ShellHost::placeDrag` –, else the drag moves the view as ever), a **tap on the
  line** makes a corner there, a tap on a corner takes it in hand (drawn larger) and the bar's bin takes it out –
  three stay. "Finish" writes the area anew with the same rules (`Editor::setAreaOutline`: `del` + `area`, one
  step; what the old outline reached and what the new one reaches are made anew); cancel leaves it.
- *Rules* – the inspector's rows of big buttons, each "nothing said" or a value: zone none / 30 / 20 / 10 / walking
  pace / 5 (`zone`: the roads' zone and limit), built-up (`urban`), street lights (`lit`), traffic and people on
  foot as set / none / less / more (`traffic`, `people`: 0, 0.5, 2 times the setting), traffic lights out of order
  as everywhere / never / more often / very often (`out`: the rate of every controller in the area that does not
  say so itself), "no trees here" (`trees: 0`: the trees of the tiles' lists inside the outline go).
  Changing a rule writes the area anew – `del` of the old one (a `del` whose target is an area: the applier takes it
  out of its list, whichever patch made it) and a new `area` with the same outline – one step; in one patch the
  pair folds away when the patch is saved (`compact`: an `area` makes a thing as an `add` does).
- *Who applies what.* Attributes of roads and controllers and the tiles' trees: the applier, at load time and live
  (the editor makes the roads whose middle lies in the outline, the lights in it and the tiles it touches anew).
  Traffic and people: asked by place (`patch::AreaRules::factor`) – the game multiplies its setting by what the area
  the *player* is in says, once a second (the traffic lives round the player, so "how much traffic a place has" is
  how much there is while one is there).
  **As built (2.6.0, lane x – the audit's rows "area traffic / people only global"):** the density *inside* the
  area. A car or a person comes into being at a place with the chance that place's factor has
  (`Traffic::density`, `Crowd::density` – asked in `Traffic::spawn` / `Crowd::spawn`); the count round the player is
  the setting times the mean of the factor over the ground the traffic comes into being on (`patch::areaDensity`:
  the place and three rings out to 330 m for cars, 140 m for people), so standing at the edge of a "none" gives
  about half the cars – all of them outside it; a car that drives into a "none" goes once it is 180 m and more
  from the player. Tests: `editor_density26_test` (the test town), `game_area_test` (real map).
- *The zone's signs.* "Put up the zone's signs": where a loaded road crosses the outline, the zone's sign for those
  who drive in – on their right, 3 m before the edge – and its end for those who drive out (`zoneSigns`): 30 →
  274.1 / 274.2, walking pace → 325.1 / 325.2, 20 / 10 / 5 → 274-n / 278-n; ordinary `add`s of signs, one step.
- *Who may not use the roads* (after S2): a switch each for no pedestrians, closed to all vehicles, no motor
  vehicles, no lorries, no buses, no bicycles – the rule `no` holds lane A's `NoUse` bits and the applier puts them
  onto every road of the area, on top of what a road says itself (`Edge::no`: lanes, routes, rules, people follow).
- *Road works.* A road's record has `rw` (`Edge::works`): how many times as likely as elsewhere it has a work zone
  on a day – 0 never, 1 as everywhere, 1000 and more every day. The road's inspector has the row "Road works"
  (as everywhere / never / more often / always here – the last is "place a road-works site": the zone the game
  makes there by its own rules, `sim/roadevents` `worksOn`); an area's rule `roadworks` gives its roads a rate
  unless a road says so itself. ~~(A site at an exact station, with a chosen side and length, is still to come.)~~ (It came
  with S7: below – a side and 10 … 400 m.)
- *A site at an exact place* (`content` of kind `works`: `{x, z, len}`; `src/sim/workssites.h`): the road's
  inspector has "Road works exactly here" – a site of 30 m where the road was tapped, **on the side that was
  tapped** (the place is kept 1.5 m beside the road's middle: the side is read from the place, so it survives a
  rebuilt map that turns the road round) –, and a card per site of the stretch: 10 m shorter / longer (10 … 400 m),
  "Other side", delete, and a line when the game cannot set a zone up there (asked of the road at once –
  `worksAt`; the zone itself – signs, beacons, the light – stands as soon as the game has made the day's zones,
  at the latest when the drive goes on; in the editor the site is a pin). `RoadEvents::addRoad` asks
  `fixedWorksHook` for every road that comes; a road with a site gets **that** zone every day (`worksAt`: how the
  traffic passes is chosen as for the day's own zones – a light or signs on a road with a lane each way, a closed
  lane where a direction has two; the zone is moved only as far as its taper needs room before the junctions) and
  no zone of the day's chance. Not possible on a bridge, in a tunnel, on a roundabout or slip road, on a road with
  one lane only, or across a pedestrian crossing (the limits of the game's work zones). One site per road.
- *No grass / the ground's cover.* The row "Ground" of an area: as the map says / no grass (bare earth) / paved /
  asphalt / meadow / lawn – the rule `cover` with a class name of `world/cover.h` (`none` reads as `bare`). The
  applier writes the class into the cells of the tile's **cover raster** whose middle lies in the outline
  (`PatchSet::applyTile`; cells are 2 m). Everything that shows the cover is made from that raster when a tile is
  built – the terrain's colour picture, the blades of grass of the highest graphics level, what `coverAt` answers –
  so the rule holds at load without anything else, and live the editor makes the tile's lists anew and
  `TileManager::retile` refreshes the raster and the terrain's picture. **Needs the bake:** the far view
  (`far.bin`, beyond the loaded tiles) keeps the map's colours, and the smooth edges between cover classes
  (`cedge`) are not worked out for changed cells – they get a plain edge. The raster as the file has it is kept
  behind the cells in the same section, so that an area that goes gives the ground back.
- *Painted with a finger* (R4, lane B): More → "Ground": what it becomes (no grass, lawn, meadow, paved, asphalt,
  **gravel** – `coverClass` reads it as the railway's ballast, there is no class of its own), the brush 2 / 4 / 8 / 16 m,
  "Paint with a finger" – the drag is the tool's (`ShellHost::placeDrag`), each stroke one step: an `area` with the
  rule `cover` whose outline is the stroke made as wide as the brush (`strokeOutline`: both sides, round ends, the
  inner side of a tight bend without its loop; a tap is a round dab) – or "Draw an outline" (taps).
- *Left of S7:* a demonstration's route as an area's event; areas "between these roads" / a town's outline; the
  rule `trees` with a density (woods larger than a patch can list); the proposal of town signs at a built-up
  area's edge.

**Game content as built in S7, second part** (`src/patch/content.{h,cpp}` – the registry: prices, routes, sites
read out of the patches in use, the later one holds, a `del` with a ref to one takes it away –,
`src/editor/tools/content_edit.cpp`, `src/ui/editor/gamedata.{h,cpp}`, `tests/editor_content_test.cpp`,
`tests/game_content_test.cpp`). The game reads them through three doors that ask by themselves, each in a small
header of its own so that the headers everything includes stay untouched: `svc::fixedPriceHook`
(`world/fixedprices.h`), `customRoutesHook` (`game/routeextra.h`), `fixedWorksHook` (`sim/workssites.h`); the
game sets them when a map is opened (`contentHooks`, `game_editor.cpp`) and they hold the patches' set, not the game.

### 5.8 Buildings, terrain, rails, parking, cars, prices, game content, maps

- **Buildings.** Select: outline handles (drag an edge → narrower; windows follow because the facade numbers are
  recomputed from the new wall sizes – `facade.h` – and the validation re-lays measured details), move, rotate,
  height (eaves, ridge), **roof**: flat / gable / hip / half-hip / pent / mansard / pyramid, ridge direction,
  overhang; roof and wall **style and colour** (the `BuildingStyle`s, `tilefmt.h:150`, or a library texture). **New
  house**: draw the footprint in the Top camera over the aerial picture (outline tool with right-angle snap), set
  storeys → height; "several at once": draw one, pattern it. **Facade** (a wall selected, flat view of the wall in
  metres): windows as a grid (columns, rows, size, sill height) or single rectangles, **doors**, **steps** up to a
  door, **balconies** (width, depth, floor), shop fronts – the facts model of `observed-facades.json`. **Collision**:
  the Collision layer shows every ring and segment; per object "has collision" on/off, add a box/ring/segment by
  drawing, delete one by tapping it.
  **As built (B3, 2.3.0, lane F;** `src/editor/tools/collision.{h,cpp}`, `src/ui/editor/collision.{h,cpp}`,
  `tests/editor_collision_test.cpp`, `tests/game_editor_collision_test.cpp`**):**
  - *The switch of a thing:* `{"op":"set","t":<ref>,"v":{"col":0},"was":{"col":1}}` on a sign, a small thing, a tree, a
    parked car, a building, or a wall of the tile's own (`collSeg`; ref `{"k":"wall","tile","n","at":[its middle],
    "len"}` – found again after a rebuild by a middle within 1.5 m and a length within a quarter, one only). The
    applier keeps the switches of the lists' things beside the lists (`PatchSet::collision(tile)` → `TileCollision`:
    the `ed`s without collision, the walls' switches in order, the shapes); "col" is no member of the record – a
    thing without collision says `"col": 0` in its editor record (`pick.cpp`), so a copy or a move into another tile
    (del + add) takes it along (`add` with `"col": 0`). A building's switch is a `set` the buildings' code passes over
    (`remadeBuildings` ignores a `set` of "col" alone: it is not made anew); `bakedRings` leaves its outline out.
  - *Shapes of a patch's own* (kind `collider`, `patch::CollShape`): `add` with `{x, y?, z, yaw, shape: box|cyl, w, l,
    h, of?}` – a box's four sides go into the collider as walls, a cylinder as a post (`shapePrims`); named by
    `p` = `<patch>:<id>`; `set` changes members, `del` takes it away, a move into another tile is del + add.
  - *Who obeys at once:* `Game::onTile` (shared, marked lane F) makes the tile's collisions with the switches and
    shapes – the vehicle, the forklift, a car put down, the people on foot (`circleBlocked`) –; a shape standing on a
    carriageway is also an obstacle standing for good for the traffic and the cyclists (`RoadEvents::placed`, by
    tile, given out in `withBlocks`: cars go round or wait as for a parked car). A step re-announces the tile
    (`Editor::regen`: kinds `collider`, `wall`), so all of it follows at once, and with undo.
  - *The layer "Collision"* (Layers; off until asked for – the editor's start hides it, leaving keeps it as it was):
    within 90 m of the place looked at, as lines over the picture (`collisionNear`): red what collides – outlines,
    walls, the posts of things –, grey and dashed what is switched off, cyan the shapes of patches. A tap selects a
    shape (inside it or near its outline) or a wall (`collisionAt`); things and buildings are picked as ever.
  - *Screens:* the inspector of a thing / a building: "Collision on/off" and "Put a box round it" (`shapeRound`: a
    post's, a trunk's, a bench's, a car's, a building's outline's box); several selected: "On for all" / "Off for
    all"; "Add": "Invisible barrier" (a box 3 m × 0.4 m) and "Invisible post", put where one taps next; the inspector
    of a shape: box / cylinder, width (diameter), length, height (± ¼ m, ½ m from a metre), turned 15°, "Move" (where
    one taps next), delete; of a wall: its switch and its length. `patch::describe` names the need `collision`.
  - *As built (2.6.0, lane s – the user's request 12, "do not see how to change collision box"):*
    **found**: every placed thing's and every building's sheet has the Collision block whether the layer is on or
    not – the switch, how it collides now (a picture of the shape and its size: the game's own post, trunk, car box,
    a model's bounds – `collisionOf`), and **"Edit collision"** (`editCollision`): the Collision layer comes on and
    the thing's shape is in hand – made as the thing collides now if it had none, the thing's own collision switched
    off in the same step (one obstacle, not two; "Put a box round it" left both, and gave a model a post of 0.3 m).
    The first thing ever selected shows a card that says so (5.2), and the search of "More" finds "collision" (5.1).
    **Height honoured**: a shape stands from its foot to its foot + `h`, its foot `up` metres above the ground
    (a new member, the sheet's row "Foot above the ground"); the collider (`sim/collision.h` `tallWalls`,
    `tallPosts`, `clearOf`) stops only what reaches into that – a car (1.6 m) and somebody on foot (1.8 m) pass
    under a beam at 3 m, a lorry (3.6 m) does not, the traffic no longer goes round what begins 2.5 m up; the map's
    own walls and posts are as ever (a foot and ±2.6 m). An imported model's box has its model's height, and is
    drawn on the Collision layer (it collided unseen). **Several shapes per thing**: "Another shape for it" in a
    shape's sheet; the thing's sheet lists them all. Tests: `editor_collision_edit_test`,
    `game_collision_height_test` (real map: the game's own collider).
    **A shape follows its thing**: a shape made by "Edit collision" (or added beside one) says where its thing stood
    (`ofAt`: x, z, yaw); when a tile's lists are made the applier moves and turns it as the thing was moved and
    turned since (`applyLists`, after the operations) – live, at the next start and in the bake alike; a change of
    the shape afterwards says its place anew for the thing as it stands (`changeShape`).
  - *Not built (2.6.0), said in lane s's report:* rings and segments drawn as new shapes and "as the model's shape"
    (the convex outline of its footprint) – only boxes and cylinders; a shape does not follow a thing that is moved
    into another tile (that is a `del` + `add`: a new thing) nor its scale; shapes made before 2.6 have no `ofAt` and
    stand where they were put; ~~dragging a shape's corners and typed sizes (the rows' −/+ of ¼ and ½ m)~~.
  - **As built (2.6.0, lane x) – typed sizes and pulled corners** (test `editor_collision_shape26_test`; real map:
    `game_editor_leftovers26_test`, the game's own collider): the rows width, length, height and "foot above the
    ground" of a shape's sheet have a number field between − and + (the phone's number keys; a comma or a point; to
    the centimetre; held to the row's limits; what is no number changes nothing). The selected box shows its four
    corners on the Collision layer: a drag that begins on one pulls it – the corner across stays, the box keeps its
    turn, size and middle follow (`CollisionUi::pullCorner`); a post's rim pulled makes it wider round its middle.
    While pulled the layer draws the shape as it would be (dashed, the corner in hand larger); lifting the finger is
    one step. A drag that begins anywhere else moves the view as ever.
- **Terrain.** Brushes in the Top/Orbit camera: raise/lower, smooth, flatten to a height, ramp between two points,
  and "**mountain**": pick a centre, a radius and a height (a cone/dome/ridge profile with noise and a seed) – a
  preview mesh first, applied on release as `raster` deltas over the tiles it covers. Options: roads keep their
  heights (cuttings and embankments appear) or follow. The far view (`far.bin`) is not rebuilt by the game – a
  mountain is visible from afar only after a bake (the bake tool re-runs the far build for the touched cells).
  **As built (R5, 2.3.0, lane C;** `src/patch/terrain.{h,cpp}`, `src/render/terrainedit.{h,cpp}`,
  `src/editor/tools/terrain.{h,cpp}`, `src/ui/editor/terrain.{h,cpp}`, `tests/editor_terrain_test.cpp`,
  `tests/game_terrain_test.cpp`**):**
  - *The operation:* `{"op":"raster","t":{"k":"tile","tile":"343_400"},"k":"hgt","v":{"i","j","w","h","d"}}` – the
    change in whole centimetres (int16) of every point of a rectangle (columns `i`…, rows `j`…) of the tile's grid of
    heights (`hgt`, 101 × 101 points 5 m apart on the real map), `d` the rectangle's numbers in the tiles' coding
    `CODING_GRID`, base64.  In the container the numbers are the section `hgt:<tile>:<n>` and the operation says
    `"in"` instead of `"d"` (`heightsToSections` / `heightsFromSections` in `packPatch` / `readPatch`); a patch with
    such operations is saved as a container (`*.fspatch`), the device's store keeps it as JSON text with `d` inline.
    Changes add up (3.4); compaction folds every change of a tile into one operation, and one that comes to nothing
    goes (`compactHeights`).  `describe` names the tile and the need `terrain`.  Numbers that cannot be read: orphaned.
  - *The applier* (`PatchSet::applyHeights`, called by `applyTile` before the lists): the sum of the tile's changes
    on the heights as the file has them; where a height falls below the tile's lowest the grid's base
    (`terrainMin`) moves down by whole steps.  The file's heights (and that step count) are kept behind the grid in
    the same section, so `retile` makes the tile anew from them.  What stands on the ground – signs, small things,
    trees, parked cars, standing on the file's terrain (within 6 cm; not on a pavement, a bridge, a roof) – goes up or down with it; what a patch puts there stands on
    the new ground.  Live, `TileManager::retile` calls `reheightTile`: the tile's heights (the physics' ground,
    `heightAt`; the water and the grass, which read them) and its terrain mesh follow – the corners are moved in
    place (one array of positions and of normals, shared by the three detail levels), the mesh is not built again.
  - *The brushes* (More → Terrain): raise / lower (0.1 … 2 m a dab), flatten (to a height picked by a tap, or the one
    where the stroke begins), smooth (towards the mean of the neighbours) – gentle / medium / strong –, 6 … 100 m wide.
    A drag is the brush's: a dab every 0.3 brush-radii along the way, each put into the tiles' heights at once (only
    the touched rows of the touched tiles' meshes are moved: `refreshTerrainMesh`) – no step yet; lifted, the stroke
    becomes one step (`TerrainChange` → one `raster` per tile); broken off, the heights go back.  A tap is one dab.
  - *Mountains, hills, ramps:* "Mountain here" and a tap – dome (cos²), cone, rugged (value noise of a seed: the same
    mountain in every game; the next one gets the next seed), 60 … 500 m across, 5 … 100 m high; "Hill inside an
    outline" – corners tapped, Finish: highest where it lies deepest inside; "Ramp between two places" – two taps, the
    ground between them laid on the straight slope from the one height to the other, as wide as the brush.
  - *Roads keep or follow* (`RoadKeep`): by default a change fades to nothing towards every road – none on the
    carriageway and its pavements (+0.5 m) and on junctions' areas (+3 m), all of it 6 m (`KEEP_BLEND`) further out;
    bridges and tunnels keep nothing.  "Follow the ground": the roads selected (none selected: every road the change
    reaches) take the change under them too, and in the same step their centre lines go up and down by it (`geom`)
    and the junctions at their ends with them (`set` of x, y, z – a "move" in place, so their roads' ends follow);
    their picture is made anew by R1.
  - *A road's inspector:* "Sink the ground under this road" (`sinkUnder`): every grid point within the road's reach
    (carriageway and pavements) and one grid step beyond is laid 5 cm below the road's surface there, further out the
    ground may rise one in one – the triangles between a point on the road and one beside it cannot rise over the
    pavement's edge.  "Lay the road onto the ground" (`followSelected`): a road kept while the ground round it changed
    rises or falls by the change beside it (6 m beyond its pavements), with the ground under it and its junctions.
  - *Validation* (lane D's `src/editor/validate.cpp`, blocks marked lane C): the finding `groundOverRoad` – the
    terrain of a loaded tile more than 10 cm above a road's carriageway or pavement (sampled every 2.5 m at five
    places across; not bridges, tunnels) – with the sure fix `sinkGround` (all the roads of a "fix all" in one step).
    A tile's fingerprint includes its heights.  On the real map: Altenritter Straße at (951, −651).
  - *Not yet:* ~~the far view (`far.bin`) keeps the map's terrain until a bake~~ (2.6.0, lane n: it follows – 5.11);
    buildings (baked meshes) do not follow a change of the ground under them (2.6.0, lane n: a new change leaves the
    ground under a house alone – houses keep their ground, 5.11; following needs tile format v3); roads' own baked meshes are not conformed when a road is kept on a slope that
    a ramp crosses (they keep their surface, the terrain blends to them); ~~a brush preview of the forms (a mountain is
    made at the tap, undo takes it back)~~ (2.6.0, lane n: a mountain tapped is shown in the ground first – its
    change in the tiles, not a step, the ring of its foot dashed –; its size and height with −/+ in the tool's bar, a
    tap elsewhere moves it, **Make it** makes it one step, Cancel takes it out again: `TerrainUi::previewAgain`;
    `editor_terrain_test`, `game_terrain_test`); `observed-terrain.json` (N6).
- **Rails, stops, lines.** Track tool = the line tool on `rail` (kind tram/light/train, overhead wire); "one track ↔
  two" duplicates the path at the track distance and joins the ends with switches (or removes one and closes the
  joints); switches where paths meet. **New stop**: place on a track or a road; choose what it has – shelter, bench,
  bin, board, tactile paving, lit, platform length/width/side (`STOP_FLAG_*`, `types.h:181-195`) – "how it looks" is
  these flags plus a shelter model from the library. **Lines**: select a line → its stops as a list on a strip;
  remove a stop from the line (**with** or **without** removing the stop's objects – a toggle in the confirm sheet),
  add a stop, re-route by drawing along tracks/roads (`matchStroke`); **new line**: ref, colour, draw the way, pick
  the stops, a simple headway timetable (every n minutes from–to per day type) – real timetables stay the pipeline's.
  *As built (N3, N4 – 2.4.0, lane t: `src/patch/transit.{h,cpp}`, `src/editor/tools/rail.{h,cpp}`,
  `src/editor/tools/railpicture.{h,cpp}`, `src/ui/editor/transit.{h,cpp}`, `src/game/game_railedit.cpp` with
  `game/railedit.h`; tests `transit_patch_test`, `game_rails_test` – real map):*
  - **The files as the patches have them.**  Tracks, stops, the trams' lines and their timetables are region files
    the game builds its trams from once; `patch::applyTransit` makes them anew from the map's own and every operation
    of the kinds `rail`, `stop`, `line` in use (3.3; the operations and their refs are in `patch/transit.h`), and
    marks each in the set's report (the set's own index leaves them to it).  `TransitEdits` follows the set by a
    fingerprint of those operations: a step of another kind changes nothing here; an undo is the list without the
    step.  A piece of track is named by its number in `rails.json.gz` (the build the patch was made on), by the patch
    that made it, else by its ends and its middle (3 m, 2 m); the rest of a cut by the cut's `p`.  The pieces keep
    the joints the map gave them where their ends stay; ends that are new or moved are joined to every end within
    0.6 m.  A line of the map runs the pieces that took the place of its own (the parts of a cut, a second track
    that runs the way it keeps); where that is not possible it is **routed anew over its stops** (a Dijkstra over the
    joints with the network's own rules: no turn sharper than a switch allows, a double track run on the right –
    `railWays` is `RailNetwork`'s "double track"); a new or re-routed line is routed over its calls (each on a track
    within 8 m; where the track has no stop there, one is made, named as the call).  A line that finds no way has
    none (it is listed as broken; the editor says so).  **The timetables follow:** a map's line keeps its GTFS trips
    over the stops it still has (a stop taken out is left out of every trip, one put in gets its time between its
    neighbours by the metres), a line with a headway timetable (`tt`: first and last departure, every n minutes, per
    day type) gets one pattern – 5.5 m/s between stops and 20 s at each.  `game_railedit.cpp` puts what comes out
    into the game through its own doors (`Game::railsRead`, `linesRead` with the timetable, `stopsRead` – each reads
    the map's file as the base and builds from the patched one): the trams (`RailTraffic`), their lines and
    timetabled trips (`tramSchedule`), the stops' furniture and departure boards (`TransitScene`), the level
    crossings (`LevelCrossings::setRail`), the start points of the tram, the big map's tramways – in play and in the
    editor, again after each step that changes them (not while the player drives a tram: once the tram is left).
  - (v24-fix3) While the sheet of a line, a track or a stop chosen from "Rails, stops and lines" (its list, or a tap
    on the picture) is open, the panel folds away (`Shell::foldForSheet`); the sheet closed, it is back.  Together they
    had covered a phone's screen.  An approach of a signal's arrow lights without a name is said by where it comes
    from ("From the east"), not by its group's number.
  - **N3 – tracks.**  "Rails, stops and lines" in the panel More: *New track* (tram / light rail / train, overhead
    wire or not) through the places tapped – drawn smooth, a point every 5 m; an end within 4 m of a track joins it:
    at its end, or in its middle, where that track is **cut** (`split`) and the new one leaves along it (a guide point
    10 m along the track: **a switch** – three pieces join, the trams' `waysOn` takes it); the rails' tops on the
    ground or sunk into the road they run in (`rails.ts` `railY`).  Every road it crosses on the level gets **a level
    crossing** in the same step (CrossingJson XING_TRAM / XING_RAIL, 6 m – `control.ts`) and its signs (`signs.ts`
    `crossingSigns`: 201-50 4.5 m before it each way that is driven, 151 140 m before a railway's on a bigger road):
    `LevelCrossings` makes it an installation, finds the track and works it as the map's own.  A track's sheet (a tap
    on it beside the roads; on a road "The track here"): what runs on it, the wire, **double track** (a second track
    3.6 m to its left, drawn in to its ends over 30 m – its `twin` is the piece: the lines that run the piece against
    the way it now keeps run the second; its level crossings too) and **single track** (the second goes, the lines
    come back), **"Lay the rails on what is under them"** (on the deck of a road's bridge of any height – the deck
    nearest the rail before –, on the road, on the ground), **a bridge of its own** (here: 50 m round the place
    tapped, its ends − / + 10 m, none: a straight deck between the heights at its ends – what the map's build left
    lying on the ground of a valley), delete (its level crossings go too).  **The picture** (`RailPicture`): the
    pieces made or moved are drawn as `objects.ts` draws rails (two rails 7 × 12.5 cm, 1.435 m apart) with a bed of
    ballast where they do not run in a road, and on a bridge of their own a slab, parapets and piers every 20 m – an
    overlay "rails" of each tile they cross (the tiles' material of structures); the rails of the map's pieces that
    went or moved are masked out of the tiles' "struct" mesh by a second mask beside the one `mask` is given
    (`TileManager::maskAlso`, `remask` – the masks of other lanes stay), those of pieces that stay where both lie
    kept.  The overhead wire, its masts and the signals are `TransitScene`'s, which follows the tracks by itself.
  - **N4 – stops and lines.**  *New stop*: who calls (tram, bus, both) and what it has – shelter, bench, bin,
    departure board, tactile paving, light (`STOP_FLAG_*`, the furniture `TransitScene` puts up) – chosen first, then
    a tap: a stop place with a pole there, named as the street (its name changed in its sheet; the tracks' stops of
    the old name near it are renamed too).  A bus stop by a road is served by the city buses that pass it (as the
    map's: `Game::busStopsOn`).  A stop's sheet: name, what it has, the lines that call, delete (its place stays
    numbered – bus lines name stops by their number – but is empty; the tracks' stops of its name within 60 m go, and
    the lines no longer call there).  *New line*: its stops tapped in order (each projected onto the track nearest
    its pole within 25 m), routed – tried first, "no way over the tracks" if it has none –, a number of its own
    ("E1" …), its colour, a headway timetable (every 5 … 60 minutes, first and last trip) and the line back the other
    way if asked.  A line's sheet (from the panel's list): number, colour, **its stops as a list – each taken out
    after a question with a switch "Take the stop itself away too"** (the line's `calls` set; with it the stop's
    `del`), **"Put a stop into the line"** (a tap at the stop: put where it lies along the line's way), its timetable
    (the map's, or every n minutes), delete.  The selected line's way and stops, a track, and what is being drawn are
    outlines over the picture.
  - *Not built (2.5.0):* (built in 2.5.0, lane z, below: points of a track moved, sleepers, a deleted track's
    ballast painted over) a shelter model from the library (the look is the furniture of `STOP_FLAG_*`), new bus lines over the
    roads and bus lines' stops (`busline` – bus stops are served by the buses that pass), ~~separate timetables per
    day type in the sheet (one headway for all three)~~ (2.6.0, lane n: a tram line's sheet has "Days" as a bus line's
    has – `RailEditor::setHeadway(line, every, day)`; `editor_rail_tunnel_test`), platforms drawn as areas.  (The bake of rails, stops and lines: 3.5 "As built (N6)".)
    (Bus lines: built in 2.5.0 – below.)
  *As built (2.5.0, lane z – tracks: `editor/tools/rail.cpp` `movePoint`, `ballastCover`; `railpicture.cpp`; the
  track's sheet in `ui/editor/transit.cpp`; test `editor_rail_tunnel_test`):*
  - **A point of a track moved** – the track's sheet: "Move a point of the track", then a tap on the track (the point
    nearest within a finger's reach, not an end) and a tap where it is to go (the point marked meanwhile): the point
    goes there, the points within 40 m along it follow the less the further (a cosine; `PULL_REACH`), the ends stay
    where they are joined; the rails' tops laid on the ground or the road there anew.  One step of `geom`.  (Two
    taps, not a drag: a phone's finger on the picture turns the view.)
  - **Sleepers**: a track drawn anew (`RailPicture`) has concrete sleepers every 65 cm, 2.6 m long, their tops at the
    rails' foot, on its bed of ballast and on a bridge of its own – none where the rails lie in a road; the bed and the
    slab lie 19 cm under the rails' tops now (under the sleepers' tops).
  - **A deleted track's ballast**: deleting a track of the map's (`n:`) whose line lies on the ground's cover
    COVER_RAILWAY (the half of it at least) puts into the same step an area with the rule `cover` along its line,
    4 m wide, of the cover most common 7 m beside it (not ballast, not asphalt; meadow where there is none) – the
    ground's colour of a railway goes with it, in every game and in a bake (areas with `cover` are baked).
  *As built (2.5.0, lane z – **bus lines**: `src/patch/busedit.{h,cpp}`, `src/editor/tools/busline.{h,cpp}`,
  `src/ui/editor/buslines.{h,cpp}`, `src/game/game_busedit.cpp` with `game/railedit.h`; tests `editor_buslines_test`,
  `game_buslines_test` – real map):*
  - **The file as the patches have it.**  buslines.json.gz names roads by their numbers in the map's build, a patch
    cannot: an operation of kind `busline` says where a line calls (`calls`, [x, z, name] – as a tram line's), its
    number, colour and headway (`tt`); `patch::applyBusLines` makes the file anew from the map's own and the
    operations in use and routes every line a patch made or gave calls over the roads the game has
    (`routeOverWays`: each call on one of its road's two ways, the whole shortest, between two calls `quickest` of
    the route planner – on the whole map's network with the editor's new roads, `Game::routeGraphNow`; a call is
    placed on the loaded road there, else on the whole map's).  Each call is the bus stop place within 30 m (its number
    in the line's stops).  A line of the map keeps its ways until a patch gives it calls (its calls are then its
    stops' places); deleted, it keeps its place in the list with no ways (the timetables count the lines so).  A line
    that finds no way has none (listed as broken; the editor says so).
  - **The game** (`busEditRead`, `busEditFrame`): the map's file is read as the base (`loadBusLinesJson`), the game's
    `BusLines` and the traffic's (`Traffic::setBusLines` – the buses pick their lines anew) are built from the
    result, again after each step that changes it (or when the roads the router routes on change).  A line with a
    headway gets one pattern in the buses' timetable (`patch::addBusHeadways`: 5.5 m/s between stops, 20 s at each,
    a trip every n minutes from the first to the last departure) – the timetables are read again with it
    (`busEditTimetable` in `Game::linesRead`), so the timed buses (game/timedtransit) bring its buses; a map line a
    patch re-routed or took away loses its GTFS timetable (it named its old stops).
  - **The editor.**  In the panel "Rails, stops and lines", after the tracks' part, **Bus lines**: colour, every n
    minutes, first and last trip, "And back the other way", **New bus line** – its bus stops tapped in order (a tap
    snaps to the bus stop within 25 m; "No bus stop there" else – lane t's *New stop* with *Bus* makes one), Finish:
    one step of one or two `add` operations, refused with "There is no way over the roads between these stops"; the
    bus lines that call within 800 m of the place looked at, each opening its sheet: number, colour, **its stops**
    (each taken out – the line re-routed; not below two), **"Put a stop into the line"** (a tap at the stop: put
    where the whole way is shortest), its timetable (the map's, or every n minutes – a map line then gets its stops
    as calls), delete.  The selected line's stops are drawn joined over the picture.
  - *Not built:* ~~the line drawn along its roads (the outline joins its stops straight)~~ (built in 2.6.0, lane n:
    5.11); ~~a stop of a line by a road
    where no bus stop is (the stop is made first)~~ (2.6.0, lane n: a stop of a new line – or one put into a line –
    tapped where no bus stop is is made there with it: a bus stop named after the street, with what stops have
    (`BusLinesUiHost::newStop` → `RailEditor::addStop`), a step of its own before the line's; `editor_lines26_test`); ~~separate headways per day type~~ (2.6.0, lane n: the line's
    sheet has "Days" – every day / Monday to Friday / Saturday / Sundays and holidays –, the timetable rows show and
    change that day type's entry of `tt`, `BusLineEditor::setHeadway(line, every, day)`; `editor_lines26_test`); ~~the bake of `busline`~~ (2.6.x,
    roads: baked – `BakeWorld::readBuses` routes the lines as the game does, over the loaded roads and the whole map's
    network with the patched roads followed, and the part holds `buslines.json.gz` – named by the map's build and its
    stop places, as the game checks it – and the headways' buses in `timetable.json.gz`; docs/BAKE.md "The city
    buses' lines"; `bake_roads26x_realmap_test`).
- **Parking.** Draw a field (polygon) → bays filled by size and angle, or draw single bays; kind **car / bus /
  disabled** (marking, pictogram, sign proposed), marked or not, share occupied. Along a road the cross-section's
  parking strip is the tool.
  *As built (R4, lane B – `src/patch/parking.{h,cpp}`, `src/editor/tools/parking.{h,cpp}`, the panel and sheet in
  `src/ui/editor/ground.cpp`):* a parking area is an `area` whose rule has `parking` – `{kind: car|bus|disabled,
  angle: 90|60|0, dir, dis, q, lines, one}` (patch/parking.h) –, so it is drawn, selected (a tap inside it, or on one
  of its cars), reshaped and deleted as every area is.  The rule fills the outline with bays the same way in every
  game (`parkingBays`: rows along its longest side – or `dir` –, a row at the edge, then the aisle (6 m, 4.5 at an
  angle, 3.5 along), then two rows back to back …; a bay where all its corners lie inside; car 2.5 × 5 m, disabled
  3.5 × 5, bus 3.5 × 12, along the row 2 × 5.75; `dis` bays for the disabled first).  The applier puts **cars** into a
  share `q` (0.6) of the bays (`parkingIntoTile`: the tiles' parked cars, by a hash of the area and the bay – no car
  in a bus bay, fewer in disabled ones –, with `ed` -1: they are the area's, a tap on one selects the area; their
  collision walls come as for any car a patch adds), a **sign** 314 with 1044-10 (disabled) or 1010-57 (bus) behind
  each such bay where no other bay is, and the ground **asphalt** (the cover raster, as the map's own car parks).
  The **lines**, the **wheelchair** of a disabled bay and the word **BUS** are paint: the tile's overlay `pmark`
  (paint's material, `TileManager::overlay`), made by `maskBaked` whenever a tile comes or a step changed it.
  More → "Parking": what the bays are for, how they stand, "New parking area" (corners tapped), "Single bay" (a tap:
  `bayOutline` lays it along the nearest road beyond its kerb, else square to the view; the rule's `one` – the
  outline is the bay), and the list.  A parking area's sheet: its bays counted, kind, how they stand, "Rows the other
  way", bays for the disabled −/+, cars parked none / few / half / most / all, lines painted, its outline, delete.
  *As built (2.6.0, lane s – the user's request 1: "I made a parking area, selected that there should be parked
  cars, but they did not appear. Also no parking lines are drawn"):* the cause was the layout, not the drawing –
  `parkingBays` began its rows at the box round the outline and wanted every corner of a bay strictly inside, so a
  field tapped by hand (askew by a metre, or 11 m deep) got **no bay at all**: no cars, no lines, and the sheet said
  nothing. Now: a bay's corner may lie 0.35 m beyond a side; the first row lies along the outline's longest side
  (the field's middle says which way is in); where the rows were turned ("Rows the other way") the start that fits
  the most bays is taken (tried every half metre of one period – still the same bays in every game); at least one
  car stands wherever cars were asked for (the share's part of the bays, rounded – it was a coin per bay); a field
  no bay fits in **says so** and offers "One behind the other" and "Make it one bay"; paint over ground of a tile
  that is not loaded no longer spikes down to sea level. **A road's parking strip** (the cross-section's band
  "Parking") gets its **cars**: `PatchSet::stripCars` → `stripCarsIntoTile` (editor/tools/parking.h) puts the cars
  of the strip into the tiles' lists as the map's build does (`gen::carsOf`, a port of ts:`tools/mapgen/parking.ts`
  – 60–80 % of the bays), takes the map's own cars of a strip a patch changed, moved or took away, and
  `StripWatch` makes the tiles anew when the road arrives after its tiles or is edited. Tests that look at what is
  **drawn**: `editor_parking_drawn_test` (the instances of the meshes "parkedCars" and the corners of the overlay
  "pmark" on sloping ground), `game_parking_drawn_test` (real map: the same, and the picture's pixels with and
  without lines and cars, PNGs in the job's artifact).
  Not built: ~~a strip's painted bays (`pm` has no control – the audit's row, lane n); the share of cars of a strip
  (`pq`) as a control~~ (built in 2.6.0, lane n: 5.11 – "Marked with lines", "Cars parked", "A tree every"); ~~the player told off for parking in a disabled bay~~
  (**2.6.x, editor:** standing in a bay for the disabled of a parking area in use for longer than
  `RuleMonitor::DISABLED_STAND` (20 s; with the handbrake on four times as fast) is the fault `disabledBay` (major,
  Zeichen 314 with 1044-10) – letting someone out is not; the bays come from the patches' parking areas
  (`game_editor.cpp` editorFrame → `RuleMonitor::disabledBayAt`); it is also a kind a lesson can be failed by. Tests
  `editor_lane26x_test`, `game_editor26x_test`); a car of the area moved by itself; bays along a road
  as things (the cross-section's strip is that). **Placed cars**: `＋ Car` → model, colour, plate, place, yaw; "for good" – a `car` thing
  that every game draws there (collidable; optionally enterable where the game allows getting into parked cars).
- **Petrol prices.** Select a station: per fuel "live (Tankerkönig)" / "typical" / a fixed price, or an offset
  ("always 3 ct above typical"); what it sells; the price sign's place.
  *As built (S7):* "More" → "Fuel prices" lists the stations of the map, the nearest to the place looked at first
  (and "Fuel prices here" under the inspector of anything within 45 m of a station); a station's sheet has a row
  per fuel it sells with its price now and four buttons – 10 cent or 1 cent down or up – and "As usual" where a
  price is set. A set price is `content` of kind `price` (`{osm, x, z, prices: {e5: 1.799, …}}`, one operation
  per station, found again by its OSM object or within 40 m). `svc::priceAt` – the one function the pump, the
  price sign and the big map ask – answers the set price **before** today's real one (Tankerkönig) and the
  typical one. The price sign is part of the station's model, painted when the model is built: the editor makes
  the station's tile anew (`retile` → `ServiceWorld::tile` drops and queues the site), so the sign shows the new
  price within a frame or two. Not built: ~~an offset from the typical price, what a station sells~~ (**2.6.0, lane x**:
  the station's sheet has per fuel "Above or below the usual price" in cents – the record's `off` –, added by
  `svc::priceAt` to today's or the typical price (a set price still holds before it), and "What it sells" as switches
  of the game's fuels – the record's `sells`, read by `svc::sellsAt` for the pump's fuel, the pump's display and the
  price sign, "What it sells as the map says" again; test `editor_gamedata26_test`), ~~moving the sign (it is part of
  the station's model, laid out by the map's build)~~ (**2.6.x, editor:** the station's sheet has "Price sign": "Move
  it" – the next tap is its place (within 150 m of the station; the bar says so and can cancel) –, turned by 15° either
  way, "Where the map has it"; the record's `sign: [x, z, yaw]`, read by `svc::signAt` (`world/fixedprices.h`, the hook
  set by `contentHooks`), which the station's model asks when it is built (`render/services.cpp` `SiteView`); the
  station's tile and the sign's are made anew. A station the map has no sign for gets one. Tests
  `editor_lane26x_test`, `game_editor26x_test`).
- **Routes, lessons, test places.** *Route*: draw on the roads (`matchStroke`), name, kind (tour / exam route / set
  route), start; saved as a `route` (way points laid onto roads at load, as `routepresets.h` does – so it survives a
  rebuild).
  *Set routes as built (S7):* "More" → "Set routes". **New route**: the taps on the picture are the places it
  passes, in order (a tap on a motorway asks for the motorway there, as the game's own motorway route does); the
  bar takes the last place back, finishes (two places or more) or cancels. The route is `content` of kind `route`
  (`{id, name, desc, points: [{x, z, road}]}`) – places, not roads: the game plans the way through them on the
  network as it is (`planPreset`), exactly as for its own six. Its card has the name (typed), the number of places
  and the length the game plans (or "cannot be driven"), "Go there", "Choose other places" (tapped anew), delete.
  **The game's own routes** are listed below: each "Offered" or not (`{replaces: "<id>", off: true}`), laid through
  other places (`{replaces, points}` – it keeps its id and its translated name) or "As in the game" again.
  `routePresets()` / `routePreset(id)` (`game/routeextra.h`) is what the menu's page, the big map's section, the
  start by `?start=route:<id>` and `Game::startPreset` read now in place of `ROUTE_PRESETS`. ~~Not built: drawing
  along the roads with a stroke~~ (**2.6.x, editor:** while a route is laid the bar's pen switch lets one finger draw
  the way (off, as it comes: the places are tapped and the finger moves the view); let go, the line is laid onto the roads by the big map's own matching
  (`matchStroke`, the game's route graph) and its places are put where it begins, every 300 m along it (more apart on
  a long one, 40 at most) and where it ends, after those tapped or drawn before – `GameDataPanel::dragged`,
  `GameDataHost::strokePlaces`; tests `editor_lane26x_test`, `game_editor26x_test` on a real road),
  ~~kinds (tour / exam), a description typed in the editor, translations of a route's name~~ (**2.6.0, lane x**: a
  route's card has its description, "Exam route (judged as strictly as the test)" – `kind: "exam"`, read by
  `routeKindOf`: `startPreset` makes the rule monitor strict –, and its name and description in another language
  stepped through the game's 28 (`words`) – `routeNameOf(id, lang)` / `routeDescOf` in the menu's routes, the big map and
  the drive's message; test `editor_gamedata26_test`; "tour" is no kind of its own). *Lesson*: a form – title and introduction (texts; the author's language plus optional translations),
  vehicle kinds, where (a place, a route, the test place), targets/tasks from the existing building blocks
  (`LessonDef` `nav.h:129-143`: targets, yard tasks, drills), pass conditions from the rule monitor's fault kinds;
  **edit an existing lesson** = an override record on its id. *Test place*: a yard (`YardJson`) put anywhere – a
  rectangle with surface, lines, cones, ramps from the drill yard's kit (`render/drillyard`), saved as `yard`
  things; lessons can name it.
  **Lessons and test places as built (G1, 2.5.0;** `src/patch/content.{h,cpp}` – kinds `lesson` and `yard` –,
  `src/editor/tools/lesson.{h,cpp}`, `src/ui/editor/lessons.{h,cpp}`, `src/game/lessonextra.h`, `src/game/testplace.{h,cpp}`,
  `external/progressive-engine/src/i18n/lessonwords.h`, `tests/editor_lessons_test.cpp`, `tests/game_editor_lessons_test.cpp`**):**
  - *The data.* A lesson is `content` of kind `lesson`: `{id, title, intro, words: {<lang>: {title, intro}}, kind, targets,
    route, drills, tasks, yard, vehicles, replaces, off}` – `kind` 'route' (on the road), 'exam' (on the road, the rule
    monitor as strict as in the test), 'yard' (the basic tasks of class B – or the tasks of class CE on the map's own
    yard – on a practice yard), 'place' (a test place: from its start into its goal box). A new lesson's id is "u-" and
    ten letters; one of the game's own is changed by a record with `replaces` = its id (its id and – unless the patch
    says other words – its translated title stay), not offered with `off`. Steps the game does not know, drills and
    tasks of no kind are dropped when read; a lesson with nothing to do is none. A test place is `content` of kind
    `yard`: `{id, name, x, z, rot, len, wid, edge, start: {u, w, yaw}, goal: [u0, u1, w0, w1], pieces: [{k, u, w, u1,
    w1, yaw, h}]}` – in the frame of the map's own yard (`YardFrame`: u along it, quarter turns), 20–300 × 10–200 m,
    the edge painted or kerbs, the pieces cones, painted lines, kerbs, parked cars and one ramp (the hill start's,
    10 %), at most 200. Of one id the later holds, a `del` takes one away – as for routes; both are applied, a `del`
    of nothing is orphaned; the bake leaves them in patches.
  - *The game.* `lessonList()` (game/lessonextra.h) is what every reader of `LESSONS` asks now – the menus (stage,
    carousel, the HUD's), the lesson log, `Game::begin`: the game's own (changed or not, without those switched off),
    then the patches' new ones. A list made anew keeps the one before (a running lesson points into it).
    `lessonTitle` / `lessonIntro` ask `lessonWordsHook` first: the player's language, else the author's. A lesson with
    a set route has "route:<id>" as its first step: it begins at the route's first place (no place to choose), and
    the step plans the way through the route's places from where the car is (`planPreset`) and leads it as a tour –
    an **exam route** is a lesson of kind 'exam' with a route. A lesson on a test place (`yard`) has `Game::lessonYard`
    (`LessonYard`: the place, its `YardFrame`, its `DrillLayout`): the basic tasks are laid on that frame in place of
    the map's yard; a lesson of kind 'place' is the drill "place" with the test place's own layout
    (`testPlaceLayout`, `DrillJudge(layout, …)`): the surface paved, the edge watched as a drill's lines or kerbs, the
    parked cars not to be touched, the ramp raising the ground; done when the car stands wholly in the goal box with
    the handbrake on; the cones mark the way (not hit, as on the CE yard). Its result is the drills' (stars, score,
    "drill.place.name"); the lesson log keeps it under the lesson's id. Lessons of a yard kind are offered on a map
    without a yard of its own when they name a test place that is there.
  - *The editor.* "More" → "Lessons": New lesson (its sheet opens), the patches' lessons (Open, Try it, delete), the
    test places (a tap opens one and looks at it) with "New test place here" (where the view looks, 60 × 24 m, a box
    at its far end, a gate of two cones), the game's own lessons (Offered, Change – the sheet starts from the game's
    lesson –, As in the game). A lesson's sheet: title, introduction, the kind (four switches), by kind the steps in
    order (each taken out by a tap; "Add a step": the seven kinds) and the set route driven first (none or one of
    those offered), the basic tasks / the CE tasks and where (the map's yard or a test place), the test place; the
    vehicles it is for (none: as the game has it); translations (a language stepped through the game's 28, its
    title and introduction); Try it – the editor is left and the lesson begins with the work in progress in force.
    A test place's sheet: its name, length and width (±5 m), a quarter turn, to the middle of the view, kerbs at the
    edge, the kit as switches – Cone, Parked car, Line, Kerb, Ramp (two taps: its ends), Start (faces the goal box),
    Goal box, Take away (the nearest piece within 3 m) – armed, each tap on the picture is one step; "New lesson on
    this test place"; delete. The outlines of the test places are drawn over the picture, the open one's goal box,
    start and pieces too.
  - *Not built:* ~~pass conditions chosen from the rule monitor's fault kinds~~ (**2.6.0, lane x**: a lesson's sheet has
    "Failed at once by" – the rule monitor's fault kinds as switches (`patch::LESSON_FAULTS`, named by the game's texts
    "v.<kind>.title") – and "Most faults allowed" (− / +; "as the game judges"): the record's `fails` and `most`; in the
    game (`lessonPassOf`, `Game` onViolation) such a fault, or one fault more, is made a fail and the lesson ends as
    failed; test `editor_gamedata26_test`); ~~a route drawn for the lesson alone~~
    (**2.6.x, editor:** "A route of its own" in a lesson's sheet takes the route tool of Set routes – drawn or tapped –
    and keeps its places in the lesson's record, `way`; the game's lesson drives it first as it does a set route:
    `gameLessonOf` names it `lesson:<id>`, found by `routePreset` through `lessonRouteHook`, not offered among the set
    routes); the class CE tasks on a test place (their layouts need the map's yard); ~~cones that can be hit~~ (**2.6.x,
    editor:** a cone of a task's layout – the map's yard's basic tasks and a test place's kit – that the car's outline
    meets falls over: `DrillRun::cones`, the fault `drillCone` (major, Anlage 7 FeV), the instructor says so, and it
    is drawn lying where it was pushed (`TaskLayout::down`, render/yard.cpp); it stands again for the next try. A cone
    stops nothing – it is knocked over, as a real one. Test `editor_lane26x_test`).
- **New map.** "New empty map": a name, a size, flat or gently rolling ground (seed), ground cover – a map with no
  files at all: `map.json` with `"base": "empty"` and a patch that holds everything. Built with the same tools from
  nothing; shareable as map.json + patch; bakeable into a normal map folder. A new map of a *real* place still comes
  from the pipeline (OSM, terrain models) – the editor then corrects it.
  **New map as built (G2, 2.5.0, lane nm;** `src/world/newmap.{h,cpp}`, `src/editor/mapshare.{h,cpp}`,
  `src/ui/newmap.{h,cpp}` (the menu), `src/ui/editor/newmap.{h,cpp}` ("This map"), `tools/dev/fs_bake.cpp`
  `--new-map`, `tests/editor_newmap_test.cpp`, `tests/game_newmap_test.cpp`**):**
  - *The map* is a few numbers (`NewMapSpec`: id `m-…`, name, size 1 / 2 / 4 km, ground flat or hills, cover meadow /
    fields / lawn, the hills' seed, the start x, z, yaw, when it was made) – the square ±size/2 round (0, 0) of the
    world's grid.  Its files are made when they are asked for (`newMapFiles`, a `MapFiles`): `map.json` with
    `"base": "empty"`, its meta (`generated` = when it was made), the start as its one spawn, the tiles and chunks of
    the square and `"nodes": 0, "edges": 0`; every chunk `w/…` empty; `net.bin.gz` a network of no roads (its header
    says 0 and 0 – `unpackNet` reads such a file, which has no sections); a tile (`newMapTile`) the map build's kind
    without anything on it: 101 × 101 heights in 4 cm steps from sea level (flat: 120 m; hills: three octaves of value
    noise of the seed, ±18 m – the same in every game, the same height on both sides of a border) and 250 × 250 cells
    of the cover.  The game's tiles are fetched through `newMapTileFetch` (`TileManager::fetch`).
  - *The loader* reads `"base": "empty"` (`MapLoader::emptyBase`): its counts are exact even at 0, so the patches'
    roads and junctions are numbered from 0 (`patch::attach`, `BakeWorld::open`; elsewhere a count of 0 still means
    "not said – nothing is made").
  - *Where it is kept*: the device's list in localStorage (`fahrsim2.newmaps`), the map played
    (`fahrsim2.newmap.active`, read by `App::loadWorld` before regions and stored maps – the map is opened from
    `newMapFiles` then, `App::regionId` is `new:<id>`), "open the editor after the load" (`fahrsim2.newmap.edit`).
    What is built on it is the editor's patches, kept and restored under the region `new:<id>` as any player's
    patches are (`PatchStore`, `Session`) – and applied always on this map, whatever "Use my edits" says.  On a new
    map the game offers no jump into a neighbouring region (`edgeCheck`) and the big map draws no regions' layer.
  - *The menu* (with the setting "World editor" on): a section **My maps** after the learning modes – **New map**
    (a page: name, size, ground, what grows, where a drive starts – in the middle, or near the south edge facing
    north; "Make the map": kept, chosen, the page reloaded, a free drive begun at the start and the editor opened
    there), a card per map (its page: Play, Open in the editor, Save as a file, Delete – asked first, with its
    patches and work in progress), **Open a map file**, and while one is played **Back to this site's map**.
  - *The editor:* everything is drawn with the tools there are – roads and junctions (N1), the ground (R5), trees,
    houses, rails, stops, lines, test places and lessons (G1).  "More" → **This map** (only on a new map): its name,
    size, ground and cover; **Start here** (where the view looks, the way it looks – kept with the map and in force
    for the next drive at once); **Save the map as a file**; **Send the map to the server** (where one is set); how
    it is baked.
  - *Sharing:* the map as **one patch file** (`newMapShare`): the stored patches of its region that are on, in their
    order, and the work in progress, merged; its id `map-<the map's 16 letters>` (sent again: a new revision of the
    same patch on the server, 3.7), its title the map's name, its base `[{"region": "new:<id>", "generated": …}]`, and
    the map itself in the member `"map": {"id", "name", "size", "ground", "cover", "seed", "start": [x, z, yaw],
    "created"}` – a game that does not know new maps keeps it as an unknown member and sees a patch of a map it has
    not got.  Opened ("Open a map file", `importNewMap`): the map into the list (one of the same id replaced), the
    patch into the store under its region as the patch manager's import keeps one (its assets into the library), the
    map played.  Sent: `POST /api/v1/patches` as any patch (`sendNewMap`; the server keeps it, its admin reads the
    region `new:<id>` and the `map` member).
  - *Baked:* `fs_bake --new-map FILE --map DIR` makes the empty folder `DIR` the map's (its `map.json` with
    `"base": "empty"`, the tiles, the empty chunks and network – written as the game makes them) and bakes the file's
    patch into it as any patch (3.5, docs/BAKE.md "A new map"): an ordinary map folder with a part, which a site can
    serve as its map.
  - *Tests:* `editor_newmap_test` (the numbers, tiles and ground; the loader on it; the device's list; sharing and
    opening on another device; the menu's sheet tapped through; "This map"), `game_newmap_test` (a new map loaded
    with the editor open; two roads drawn across each other – a junction; a test place and a lesson; the start put;
    Done; the car drives itself from one road through the junction onto the other, the traffic on the new roads; the
    file baked and proven; the game started again: roads, junction, lesson, start).
  - *Not built:* ~~a size other than the three; a map that is not square or not at (0, 0); several players' maps merged
    into one~~ – **built in 2.6.0, lane x**: a map's record has its width and depth (`w`, `d`: 0.5 … 16 km by half a
    kilometre) and its middle (`cx`, `cz`); its tiles, chunks, `map.json` and far view are those of that box
    (`newMapHalfX/Z`, `onNewMap`); a square of an offered size at (0, 0) is written as 2.5 wrote it. "This map" has its
    width and depth (− / +), "Its middle where the view looks" and "Merge another player's map file into it"
    (`mergeNewMapFile`: this map grows to the box round both, keeps its name and start; the other's patch is kept under
    this map's region with this map's base – "merged-<id>", replaced when merged again). The map takes a new box when it
    is next opened (as its start). Test `editor_newmap26_test`. The menu's "New empty map" still offers the three
    squares (a new size is made in "This map").
  - *The far view (2.5.0, lane z – `newMapFar` in `world/newmap.cpp`; tests `newmap_far_test`, `game_newmap_test`):*
    the map's files have a `far.bin` (made when asked, as its tiles are): the square's own ground, and round it out to
    8 km (`NEW_MAP_FAR`) land that rises gently into hills on the horizon (up to 90 m over the map's ground,
    `NEW_MAP_FAR_HILLS`, higher and lower along it by the seed, small hills nearer), under the map's cover up to 300 m
    from the square and further out woods, fields and meadows – the game's far terrain draws it beyond the tiles, as a
    real map's.  The same in every game (the seed); `fs_bake --new-map` writes it into the map's folder.  The land
    round the square is only seen: nothing is driven or built there.
- **Maps' segmenter / combiner.** A page on the world map (`WorldLayer`): the regions as boxes with their real tile
  sets, **overlaps highlighted** (the same tile keys held by two regions – harmless in play, wasteful and confusing).
  Per overlap: which region keeps the tiles (newer build / larger region / by hand, per tile or by a drawn line);
  "split this region along a line"; "combine these regions". The page produces a **plan** (JSON); the work – tile
  lists per region, for a combination also renumbering and stitching the road networks at their map-end nodes
  (`CTRL_MAP_END`, `types.h:126`) and re-cutting chunks, net, bus lines – is done by the native tool
  (`maptool segment/combine --plan`) on the admin's machine or in CI, never on a phone.
  **As built (G3, 2.5.0;** `src/patch/mapcut.{h,cpp}`, `tools/dev/maptool.cpp`, `src/editor/mapplan.{h,cpp}`,
  `src/ui/editor/mapsui.{h,cpp}`, `tests/mapcut_test.cpp`, `tests/mapcut_realmap_test.cpp` – the whole of it in
  docs/MAPCUT.md**):**
  - *The work* (`patch::cutMaps`, `maptool segment | split | combine | overlaps | --plan`): every tile of the result has
    one owner – the plan's box, side of a line or list (segment), else the map that has it, else by hand, by the side of
    a drawn line, by the rule (first listed, newer build, larger map). A junction comes from the owner of its tile; a road
    with one end taken is cut where it leaves its map's tiles (to the millimetre, 2 cm inside; what lies on it parted as
    the editor's `split` does) and ends at a new `CTRL_MAP_END`; where two maps meet, ends within 1 m on roads of the same
    class and layer are **stitched** into one junction of two arms and the planner's ways turn straight from one into the
    other. Everything is numbered anew and densely and written in chunks again; the net taken from each map's own (cut
    roads' lengths and courses by the share kept, `RG_TO_MAP_END` into ends), made from the records where it does not
    fit; tiles, far view, places, start places, yard, addresses, airfields, services, timed signs, stops, tracks, tram
    and bus lines and their timetables carried over by owner and numbered anew (a line over a seam is left out).
    Not the regions' entry: the tool prints it.
  - *The overlap page* ("More" → "Maps: overlaps and plans"): the world map (the regions' layer) with the regions' boxes
    and their overlaps in red; a tap chooses a region (up to six) and reads its tiles, drawn in the colour of the map
    that keeps each, a red edge where several hold one; the overlaps' tile counts; who keeps them (newer, larger,
    first), by hand (a tap gives a tile to the next map that has it), a line drawn by taps; "Combine these maps" /
    "Split along the line" hand out the plan file (`<id>.<op>.fsmapplan.json`) and say the `maptool --plan` command.
    Texts `ed.maps.*` in 28 languages.
  - *Not built:* a tram or bus line over a seam is left out (lines are kept whole); a road crossing the seam several
    times can be cut at two places that do not meet (they stay ends of the map); tiles of map-assets' regions in shared
    parts are listed (`--shared-tiles`), not copied; a drawn area of tiles given by hand.
- **World-wide rules.** A sheet of the generators' parameters, each with its default and a live preview on the roads
  in view: grass clearance from the carriageway, verge width defaults, kerb radius by class, taper angle where lanes
  end (3 → 2), lamp spacing, lane widths by class (`CLASS_LANE_WIDTH`, `types.h:62`), default pavement widths, sign
  mounting heights, tree density at wood edges; and of the game: default limits, traffic amount by class. Stored as
  `rule` ops, scoped world / this map / an area. Generator rules act where geometry is regenerated (edited roads at
  once; everything on a bake or a full build) – the sheet says so.
  **As built (N7, 2.3.0, lane H;** `src/patch/worldrules.{h,cpp}`, `src/editor/tools/rules_edit.cpp`,
  `src/ui/editor/rules.{h,cpp}`, `tests/patch_rules_test.cpp`, `tests/editor_rules_test.cpp`,
  `tests/game_editor_rules_test.cpp`**):**
  - *The operation:* `{"op":"rule","id":"4","k":"gen.kerb","v":0.15,"in":{"cls":[11,12],"urban":1,"area":"<patch>:<area id>"}}`
    – `in` (kept as an unknown member of the op, `Op::more`) is where it holds; every part optional, none: the whole map
    (a patch belongs to one map: "world" and "this map" are one scope). The later rule wins where two hold (the
    patches' order, then the operations'). Taken away: `{"op":"del","t":{"k":"rule","p":"<patch>:<id>"}}`; changed: that
    `del` and a new rule in one step; made and taken away in one patch: compacted away. A key this game does not know or
    a value out of range is reported unsupported, an area that is gone orphans the rule.
  - *The rules* (`patch::ruleDefs`; the usual values are the map build's, so a map without rules is exactly as before –
    `patch_rules_test` compares the records byte for byte, also with every rule at its usual value):
    `gen.verge` grass beside a road without a pavement (1.7 m, `roadmesh.ts` skirt) · `gen.vergeWalk` behind a pavement
    (0.5 m) · `gen.taper` where a road meets one of another width nearly straight, at a joint of two arms – "3 lanes →
    2" (4 m: the 2 m cut on each side of `computeJunctionCuts`; the sheet also says the angle for a lane of 3.25 m) ·
    `gen.kerb` raised kerbs (0.12 m; lowered and flush ones stay) · `gen.walk` pavements (2.2 m beside main roads, 1.8 m
    elsewhere – `roads.ts`) · `gen.lamps` lamp spacing on lit streets in town (34 / 40 m – `objects.ts addLamps`) ·
    `limit` the limit where none is signed (50 in town, 100 out of town, 80 on motorway links, 30 on service roads and
    tracks, none on motorways – `roads.ts`).
  - *What "usual" means:* a rule changes only a value that is the usual one of the road's class – a road whose limit
    is 30, a pavement mapped 2.75 m wide, a lowered kerb, a joint whose cuts are not the build's 2 m keep theirs. The
    map does not say whether a value was mapped or taken as the usual one; a road mapped with exactly the usual value
    is treated as usual.
  - *The applier* (`patch::applyRulesNet`, called by `PatchSet::applyNet` before the patches' operations on single
    roads – those win): `mf`/`mb`, the sides' new member `kh` (`RoadSideJson`, the kerb's height – `kerbHeight` takes it),
    `sl`/`sr`, the joints' `ca`/`cb`. A road whose picture a rule changes (kerb, pavement, taper, verges) is put into
    `netBase` with its record as read and meshed anew like any road an editor changed (4.9) – at load as its chunk
    comes, live in the editor at once. The verges reach the mesher through `RoadMeshOptions::verges`
    (`RoadRegen::verges` ← `Editor::ruleVerges`); the junctions' corners take a pavement's `kh` too. **Lamps**
    (`patch::relayLamps`, in `PatchSet::applyLists` before the operations): along each lit street in a tile with
    another spacing, the map's lamps where the build put them (`ed` ≥ 0, within 0.3 m) go and the street's lamps at the
    rule's spacing come (`ed` −1: not editable one by one) – along the roads the world has when the tile's lists are
    read (`PatchSet::rulesWorld`, set by the game; the network is loaded further out than the tiles).
  - *Live and undo:* a step with a `rule` (or its `del`) queues every loaded road the rule may reach whatever its
    value (`ruleEffect(…, reach)`), so undo and a changed value are made anew alike; lamps: the loaded tiles along those
    roads are told anew (`retile`). The queue is worked off bit by bit (`Editor::regenRules`): the roads of the piece of
    the map (chunk) nearest the camera (`EditorHost::viewer`), at most 60, then a picture, then the next piece. The
    picture is made anew once the roads in loaded tiles are done; a road whose picture changes where no tile is loaded
    waits (`pictureLater_`) and is made anew as soon as one of its tiles comes (`pictureCame`) – so are roads a patch
    changed that come with their piece of the map (`roadsCame`). The sheet says "Making the roads anew: n of m" and how
    many roads' pictures wait. RoadRegen finds the footprints a place lies in by a grid of 32 m (`masked` is asked for
    every triangle of a tile). On the PineTab, a taper rule on the whole loaded map (289 joints): before all at once,
    157 s without a picture; now about 6 s in all, no picture longer than about 0.85 s (`game_editor_rules_test`
    prints it).
  - *The sheet:* More → World rules: a card per rule with what it does and its usual value, the rules in force (value,
    where; − / + one step, delete), "New rule": the value (− / +), where (everywhere / in town / out of town; road
    classes as chips; an area of "Areas and rules"), "Roads it changes now: n" with a pin on each of them over the
    picture and "Show where", a warning beyond 300 roads of picture ("better an area, or bake the patch"), Apply.
  - *Not done / limits:* grass blades of the "No mercy" graphics and the tiles' baked cover raster are not moved by
    `gen.verge` (the verge strip of the road's mesh is); the corners of a junction keep their cuts and radii when a
    rule widens its pavements (the editor's own width change works them out anew – `junctionCutsFor` –, a rule does
    not); people on foot and the junction's physics take a pavement's height as `KERB_H`; picture rules over a whole
    town remesh every road of them in loaded tiles in one picture (RoadRegen meshes all it holds each time; the
    rest waits for its tiles, but what RoadRegen holds only grows while the editor is open – the sheet warns, a bake is
    the answer); the rest of the list above (~~lane widths~~, ~~kerb radius~~, ~~sign heights~~, ~~wood edges~~,
    ~~traffic by class~~) – kerb radius and wood edges: 2.6.x, roads (below).
  - **As built (2.6.x, roads)** (tests `editor_rules26x_test`, `bake_roads26x_realmap_test`): **`gen.kerbR`** "Kerb
    radius at junctions" (1 … 25 m by 0.5; usual: the build's radius by the lesser road's tier – 8 m at main roads down to
    tertiary, 5.5 m in residential streets, 3.5 / 3 m on living streets, service roads and tracks): at a junction of three roads or more (not a ring) each corner whose lesser
    road the rule's scope holds for is made as round as it says, as far as the roads leave room – worked out on the
    chunk's records as `NetEdit::cutsOf` does (a small world of the junction and its roads, `cutsWithRadii` – the
    build's corner solver with the wanted radii): the record's `fr` and the roads' cuts `ca` / `cb`; a corner of roads
    the rule does not hold for, and both corners beside a mouth over a continuous pavement (`mk`), keep the record's.
    The roads' records as read go into `netBase` (meshed anew, the junction with them), the cuts are told to the
    copies of the roads in the chunks of their other ends (`TaperSeen`, as the taper).  The sheet counts the corners'
    roads it changes.  **`gen.woodEdge`** "Trees at wood edges" (0 … 200 %, usual 100 %): the trees of a tile's list
    that stand in the cover class forest with ground of another class within 15 m (`atWoodEdge`, the tile's own cover
    raster as its file has it) – below 100 % a tree stays by a fixed draw of its place (thinned), above it some get a
    younger neighbour 3 … 5 m away on forest or open ground (`relayWoodEdges`, id −1: not editable one by one); a wood
    edge counts as out of town and of no road class (a scope of classes holds for no wood).  Live: a rule step reads
    every loaded tile's lists anew; the sheet says it changes no road.  **Baked** inside an area (`notBaked`: the rule
    of an area is applied by the bake – the junctions' records into the chunks, the roads meshed anew, the trees into
    the tiles' lists – and not left over); a rule over the whole map stays an overlay, since a bake writes only the
    pieces it loads.
  - **As built (2.6.0, lane x, second pass)** (test `editor_rules26b_test`): **`gen.laneW`** "Lane width" (2 … 5 m by
    5 cm; usual: the class's `CLASS_LANE_WIDTH`) – a road whose lanes have the usual width gets the rule's, its
    carriageway as much wider or narrower (`lw`, `w`), meshed anew like a road changed by hand; **`traffic`** "Traffic
    on these roads" (0 … 300 %, usual 100 %) – where a car comes into being the game asks the rule of the nearest
    road's class (in town or not, an area) times what an area says (`Traffic::density`, `densityMax`).
  - **As built (2.6.0, lane x) – the rule `gen.signH`** (tests `editor_rules26_test`, `patch_rules_test`): "Height
    of sign posts", 1.2 … 4.5 m in steps of 10 cm, usually 2.2 m, scoped like every rule (class, in or out of town,
    an area). The map's own posts (`ed` 0 and above) within 20 m of a driven road the rule holds for get its height
    when a tile's lists are read (`patch::relaySigns`, called by `applyLists` after the lamps' rule and before the
    patches' own operations – a height set by hand on one post wins); posts a patch put up and the game's own keep
    theirs. The editor retiles the tiles along the roads the rule reaches, as for the lamps. Not baked (a world
    rule lives in patches only).

### 5.8.1 Placing in 3D – as built (2.6.0, lane p)

The user's requests 2 and 3 of 2026-12-09: a height, an exact place, "attach to" for windows, doors, balconies and
steps that are plain models, assisted placing with a distance per axis, several things moved together.

- **The record.** `TileObject` (`world/tilefmt.h`) has, beside x, y, z, yaw, a, s: `dy` (its origin above the ground –
  `y` stays the ground it stands on, written by the editor, found by the applier), `pitch`, `roll` (Euler YXZ after
  the yaw), `sx` / `sy` / `sz` (its size along its own axes, times `s`), `on` (what it is fixed to: `{k: wall | roof |
  top, b: the ref, w, u, v, d}`), `g` (a named group); for other lanes `tex`, `op`, `f`. All optional: a patch of 2.5
  reads and is written unchanged (`patch_object3d_test`). One piece of arithmetic – `patch/object3d.h`: the axes, the
  box a thing fills, boxes too near each other, a ray into a box – serves the picture (`render/props.cpp`: models and
  the game's own small things lifted, tipped, sized), the collisions (`patch/assets.cpp modelShape`: the footprint of
  the box as it stands, from its lowest point – the collider minds what is within 2.6 m of that, so a window on the
  second storey is in nobody's way on the pavement), the editor's pick (a model is met where its box is) and the
  bake (the tiles' lists carry the members as they are). A model has a schema of its own (`schema.cpp` "model": no
  Kind row, no Facing row).
- **The exact place** (`editor/tools/place3d.h`, `ui/editor/position.h`): the inspector's "Position" box of every
  placed thing – x, height, z, and an object's three angles and its size along each axis, each typed (the phone's
  number keyboard) and with − / + in steps of 1 cm, 10 cm or 1 m (1°, 15°, 90°); "relative to" the ground here, the
  map (the height above sea level), the wall it is fixed to (along, up, off the wall) or the thing selected before;
  a place copied and pasted (all of it, or the angles only). `Editor::place` writes any of these members as one
  step (into another tile: del + add).
- **Attach to** (`editor/tools/attach.h`): `pickWall` – the wall a ray meets, with its normal, length, height, foot
  and storey (the `sub` wall of 4.3; walls are those of the building's outline as `measureBuilding` or the patches
  have it). A model fixed to a wall is turned to look out of it, its back face (by its bounds) on the wall plus a
  depth that can be set, its lowest point at a height above the wall's foot; the place clings to the storeys' floors
  and sills, to the wall's middle and window columns, to the middles and edges of what hangs there already
  (`snapOnWall`). "On top of" another thing or a roof; "Back to the ground". The library's "Put down" with a tap on
  a wall does it at once – library card, tap: the model is on the wall (`placeOnWall`, one step; a switch of the
  placing aid). The things fixed to a building or thing go with it when it is moved, turned, resized, made higher –
  in the same step (`followOps` through `Editor::followers`). Dragged ("Move"), a model is drawn where it would land
  – its ghost (`PlaceUi::dragging`, `ShellHost::moveDrag` / `moveDrop`): on the ground where the placing aid would
  put it, and, with the finger over a wall, on that wall as "Attach to" would fix it; dropped there it is fixed to
  it, dropped on the ground it stands free. The house's own window behind a model fixed to its wall is not drawn (lane b's `blankFacadeAt`, put
  into the same step; given back by `leavingWall` – `unblankFacadeOp` – when the model is moved on the wall, taken
  off it or deleted with the inspector's Delete; a switch of the placing aid, on as it comes). *Not built:* the
  window is not given back when the model is deleted among several things at once or made smaller; a
  roof's pitch (a thing on a roof stands at the eaves' height); a ghost for a model that is being put down from the
  library before the tap (a phone has no pointer to follow), and for the game's own small things.
- **Assisted placing** (`editor/tools/assist.h`, `ui/editor/assist.h` – "Placing aid" in More, beside Snapping): an
  object that is put down or moved goes to the nearest place where its box keeps the distance set along X, Y and Z
  (half a metre along X and Z as it comes) from the boxes of the other things and from buildings' outlines; "free"
  switches it off; what a thing stands too near to is said under its inspector and drawn red, with "Next free
  place". While a thing is dragged its mark is red where it may not stand (`ShellHost::moveBlocked`). Several things:
  onto one line, with equal gaps, onto one x / z, to one height. *Not built:* the ghost itself is not tinted red
  (its mark is; the red footprints show once the thing is put); the collision
  shapes of patches and the tile's own walls are not asked, only boxes and building outlines; signs, trees and
  parked cars are put where they are put.
- **Several together** (`editor/tools/group.h`; selecting several is S3's "Select several" in the bar – now also a
  button under every placed thing, and the Select panel says what can be done): a typed offset (dx, dy up, dz),
  turned round their middle, made larger or smaller from it – each one step, for placed things, the patches'
  collision shapes and buildings (their outlines); a named group (a thing of a group offers "Select the whole
  group"); "All like this one" tells models apart by their asset; a box or lasso takes buildings and collision
  shapes too when asked. *Not built:* a group as a thing of its own (it is a name on its objects; trees, signs and
  cars cannot be of one); buildings are not scaled with a group.
- Tests: `patch_object3d_test`, `editor_attach_test`, `editor_assist_test`, `editor_group_test`,
  `editor_place_ui_test`, `game_attach_realmap_test` (a model on a real house's wall at the second storey: drawn,
  colliding up there only, after a restart, baked and proven).

**Views, pictures, camera paths, scenes and movies – as built (2.6.0, lane c).**

- **Views** (request 4; `src/editor/tools/views.*`, `src/ui/editor/views.*`, `src/game/game_views.cpp`).  The bar has a
  camera button; its panel: the camera (above / side / fly / walk), "Picture of what I see", a name and "Save this
  view" – in the patch (one step, undone like any other) or "only on this device" (`localStorage` `fs.ed.views`, by
  map), optionally "with the time of day" (the world's hour then; going there sets the world's clock to it: the
  setting "daylight" becomes "clock" for the visit).  Each saved view: go there, **Picture**, **Compare**, "save the
  camera's place here again" (overwrite: the same id, name and place in the list), up / down, delete.  "Pictures of
  all n views" takes them one after the other.  A picture is the drawing buffer read back after the frame is drawn
  (`Renderer::readPixels` – in the browser too, where `plat::gl::savePng` has nothing), written as a PNG by the
  game's own writer (`external/progressive-engine/src/platform/pngwrite.*`: zlib, 8-bit RGB) and handed out by `plat::saveFile` as
  `view-<name>.png`.  The editor's screen is the page's, not the canvas's: it is not in the picture.  Before a
  view's picture the camera is put there and the game waits until the tiles round it are loaded (at most half a
  minute).  **Compare** lays the view's last picture (kept while the game runs, and in `plat::blobs` as
  `ed/views/<id>.png`) over the live picture from the same place and blinks it (`web/css/cameras.css`): what changed
  since is what flickers.  The same view gives the same picture again (`movie_frames_test`, `editor_views_test`).
  Not built: a picture at another size than the canvas's (a movie has its own size), thumbnails in the list.
- **Camera paths** (request 14; `src/editor/tools/campath.*`).  "New path through the saved views" makes a path whose
  keyframes are the views in their order, four seconds apart; a key can be set to where the camera stands now, the
  time to the next key changed in half seconds, keys added (the camera as it stands) and deleted; the flight eases
  in and out, or one of them, or runs evenly; the camera looks the way its keys look, at a place (where the editor's
  camera looks when chosen), at the player's vehicle or at the vehicle of a line ridden.  The flight is a
  Catmull-Rom spline through the eyes whose tangents are measured in time – the mean of the slopes to the two
  neighbouring keys (`engine/curves.cpp`'s curve is parametrised by the key's number, which overshoots where keys
  are close in time and far apart in space; this one is free of the engine and tested without it) – the heading the
  short way round.  "Preview" flies the editor's camera along it.
- **Scenes** (`src/editor/tools/scene.*`, `src/ui/editor/scene.*`, `src/game/scenerun.*`, `src/game/game_scene.cpp`).  A
  scene is a list of steps on one clock: camera steps that follow each other – at a view, along a path (its own time
  stretched over the step), on the player's vehicle (behind / beside / in front / the driver's seat), riding a line
  (below), the replay of the drive so far – and actions at times of their own: words over the picture (a plate in
  front of the camera, drawn into the picture, fading in and out), the autopilot driving (a round tour, to a place,
  a set route), a traffic light's next phase ("Traffic light: next phase" – the light within 60 m of where the
  camera looks goes on to the end of the phase that runs, as a tap on its timer does; an amber or a phase just begun
  is waited for), a garage door that opens, shuts or goes the other way ("Garage door": the one within 12 m of
  where the camera looks – lane g's `openablesToggleAt`).  Its head: where the vehicle is put at the start, the hour, a movie's size (720p … 8K; a picture of more than 4096 pixels a side, or than the graphics device draws at once, is drawn in parts and put together – `movieParts`, game_movie.cpp `drawParts`, with a
  warning of the memory from 1440p on) and rate (24 / 30 / 60).  **Play** leaves the editor (the world must run),
  plays the scene with a small bar (name, seconds, Stop) and returns to the editor's panel.  While it plays, the
  camera at a view, on a path or round the vehicle is the game's developer camera put there every picture, so the
  world loads round it.  The traffic lives round the player's vehicle: a flight far from it shows empty streets.
- **Movies** (`src/game/movie.h`, `game_movie.cpp`, `external/progressive-engine/src/platform/movie.h`).  **Render movie** plays the scene with a
  fixed step – every picture exactly 1 / fps of the scene's and the world's time, the world's clock its own
  meanwhile – on a canvas of the size chosen (pixel ratio 1) and keeps every picture.  Natively: PNG files
  `frame-000001.png` … in a folder – the tool `fs_movie --scene=FILE|demo --out=DIR [--size=WxH] [--fps=N]
  [--frames=N]` (`tools/dev/fs_movie.cpp`; its clock is the tool's, so two runs give the same pictures) and the app
  `drivesim --scene=FILE|demo --out=DIR [--scene-frames=N]`; both print the ffmpeg line.  In the browser
  (`external/progressive-engine/src/platform/web/library_movie.js`): WebCodecs' `VideoEncoder` (VP9, else VP8) with a WebM writer of the game's
  own (EBML header, Info, Tracks, a Cluster of SimpleBlocks from each key frame, Cues – checked in Node by
  `tools/dev/webm-check.mjs`), every picture encoded once with its own time stamp while the game waits for the
  encoder's queue; where the browser has no WebCodecs, `canvas.captureStream(0)` + `MediaRecorder` with
  `requestFrame()` a picture, in real time (the scene is stepped by the real time then; the panel says which of the
  two it is and what that means).  The file is handed out as a download.  "Export" hands the scene out as
  `scene-<name>.fsscene.json` for the tool.
- **Left for a later release:** sound in the movie; depth of field and motion blur; a timeline with tracks (2.6.0
  has the list of steps); people acting to a script; a light put to a phase of choice (the step below puts it forward by one); a camera path's
  keys dragged in the 3D picture; the MP4 container in the browser (WebM is written; MediaRecorder gives MP4 where
  the browser records nothing else).  The movie of the browser was checked in Node for its container only – a
  browser's own encoder was not run in CI.

**Riding a line – as built (2.6.0, lane c; request 15).**  The big map's list of lines (2.2.3) draws a line's course
and stops at a tap; since 2.6.0 the tap also opens the line's **card**: the courses to choose from (towards … – the
longest course of each destination, four at most), the stop to begin at (‹ ›), the view (passenger's seat / driver's
seat / behind) and **Ride this line**.  The ride (`src/game/lineride.*`, `game_lineride.cpp`): the next trip of that
course from that stop is looked up in the timetable (a day without trips of the course: the next day that has
some), the world's clock is put to the moment it stands there – no waiting at the stop – and the vehicle is watched
as any vehicle of the timetables is (`Watcher`, with a passenger's seat as a fourth view).  A strip at the foot of
the picture names the next stop and has ‹ › (ride on from the stop before / after: the clock is set to the trip's
time there), "Stops" (the list; a tap rides on from there), the speed ×1 / ×2 / ×4 (the world's clock rate) and, at
the last stop, "Way back" (the course that begins where this one ends), "Ride again" and "Back to my vehicle" – the
camera stays at the end of the line instead of falling back to wherever the timetable has something.  Ending the
ride puts the world's clock back.  A scene's camera can ride a line too.  The corner map follows the vehicle ridden
and draws the line's course in its colour with the trip's stops, the next one larger and yellow
(`HudState::rideCourse`, `patternStopSpots`).  **From the editor:** the sheet of a line in "Rails, stops and
lines" (a tram's or a bus's, the map's or one just drawn) has **Ride this line** – the editor is left, the line's
longest course with trips is ridden from its first stop (a line drawn or changed gets its trips from its headway
timetable, `patch::addBusHeadways` / the rails' timetable, read again after each step), and when the ride ends the
editor opens again where it was (`C26::rideFromEditor`).  A line without trips says why the button cannot be pressed
(`ed.c26.ride.needTimes`: give it a timetable).

### 5.8.2 Garages, things that open, bulk filling – as built (2.6.0, lane g)

The user's requests 8 ("place a garage and select whether its door is open by default; on a click on any garage in
the game it changes its door position, closed / open; best if animated") and 9 ("bulk place random objects – fill a
garage with models from Poly Haven").

**The records.** Nothing new in the tile format beyond lane p's members of an object:

- A **garage** is an object of kind `garage` (`patch/garage.h`).  Its `p` says what it is, as a short text of
  `key=value` pairs that names only what differs from the usual garage – `n` bays (1 single, 2 double, up to 12: a
  row), a bay's `w`idth, `d`epth and `h`eight inside, `roof` (`flat` | `mono` | `gable`), `door` (`up` up-and-over |
  `sectional` | `roller` | `leaves`), the door's `dw` × `dh`, the colours `wc` / `dc` / `rc`, pictures `wt` / `dt`
  (texture assets – lane t's; a patch names them with its assets, `patch/assets.cpp`), `lamp`, and `body=0`: only
  the door in its frame, for a house's wall.  Its `op` (`ObjectOpens`) says how its doors move and – `open` –
  whether they are open when the game starts.  Its own metres: the origin in the middle of its footprint on the
  ground, the doors in the wall at −z (the way a thing looks), one per bay.  `objectBounds` knows its box, so the
  editor's pick, the selection's mark and "Position" treat it as any thing; the placing aid knows it is hollow.
- A **thing that opens** is any object drawn with a model whose `op` is set: `k` `swing` (round the hinge `at`
  about the axis `ax` of its own, by `by` radians) or `slide` / `roll` (along `ax` by `by` metres), in `t` seconds,
  `open` at the start.
- A **filling** is one operation **`fill`** (`patch/fillset.h`): its outline (`p`), and in `v` the floor `y` (none:
  the ground at each place) and the height `h` of the volume, the `set` (each model with its weight `w` and its
  bounds `b`), how many (`n`), the `seed`, the ranges of turn (`yaw`), tilt and size (`s`), `on` (`floor` | `stack` |
  `tops`), the `gap`, and `ob` – the boxes of what stood in the volume when it was made.  The applier expands it
  (`expandFill`: tries of a seeded generator; a thing is kept when all its corners lie in the outline, it reaches
  into nothing and – stacked – its middle lies over what carries it: settling by the boxes, no physics) into
  objects of kind `model` with `f` = "<patch>:<id>", named "<patch>:<id>#<i>" – so a later `set` or `del` of one
  of them is an ordinary operation.  Everything the expansion needs is in the record: the same patch gives the same
  things in every game (to the last bit of the platform's sine and cosine).  A `del` of kind `fill` takes a filling
  away; made and deleted in one patch, nothing is saved.  Bake: its things are objects of the tiles (BAKE.md).

**The editor** (`editor/tools/{garage,openable,scatter}.h`, `ui/editor/{garage,scatter}.h`):

- "Add" → **Garage**: the next tap on the ground puts it down.  Its bar asks what matters before it stands – "Door
  open at the start" – and turns it by 45°; "More choices" opens the panel with everything.  Its sheet has the same
  rows, each a step: bays (Single / Double / Row), door, roof, sizes, colours, a picture of the library on the walls
  and on the doors, the lamp.
- "Add" → **Garage door on a wall**: the next tap on a house's wall (lane p's `pickWall`) puts a door alone there,
  its back in the wall – what lane b's painted garage door of "Add to this house" could not do: it opens.
- A model's sheet has **"It opens"**: No · Door, hinge left · Door, hinge right · Slides aside · Barrier · Goes up
  (the hinge and the axis from the model's bounds), then by how much, how long, "Open at the start".
- **"Random from a set"** (panel in "More"; `Editor::toolState`): the models of the library ticked, each drawn
  ×1 … ×9; "All of my library", "Only from Poly Haven" (what lane t's import – one asset, a link, a whole search
  or category – brought), the way to the assets' panel; how many; on the floor / stacked / on shelves and tables;
  random turn, tilt, size; the gap; "Another roll".  **"Fill this garage"** on a garage's sheet fills its inside (the
  walls between its bays are obstacles).  "Add" → "Fill an area" has "Random from a set" beside the lamps and
  bollards: the outline drawn is filled (a scrapyard, a market).  The sheet of a thing of a filling: "Roll again"
  (another seed), "Make them single things" (a `del` of the filling and an `add` each), "Remove the filling".

**The game** (`game/openables.h` – free of the game; `game/game_openables.cpp`; `render/garages.h`):

- A tile comes: its garages are drawn (floor, walls with the openings, roof, lamp; each door its own parts) and
  hung into the tile's picture; a model that opens is the object the tile drew for it.  Their collisions are a
  source of their own a tile (`open:<tile>`): a garage's walls with the doors' openings and the wall over each
  door (what is higher than the door does not fit), and each door as far as it is shut – a door that goes up stops
  what is higher than its lower edge, two leaves stand where they are; a model's box where it is now.  While a
  door moves the source is made anew every picture: **the collider follows the door**.
- In the drive a **tap or click** on a garage (any part of it: its nearest door) or on a thing that opens toggles
  it – asked before the road signs' cards (`WorldTap::picked`).  The key **"."** (the input action `open`) does it
  on foot within 3 m and in a standing vehicle within 8 m; the HUD's tip line says so ("Open the garage door: .")
  and is the button on a touch screen.  The demonstration drive's car has a shut garage door it looks at opened.
  The door is animated (an up-and-over panel tips up under the lintel, sections run up and back under the ceiling,
  a roller's curtain goes up, leaves swing out), with the latch's click and the thud when it is shut.
- A door stays as it was left for the session (its tile may go and come); the editor's "open at the start" changed
  meanwhile wins.  What was done when is noted: **a replay** puts every door as it was at its clock's time.
  `openablesToggleAt(game, x, z, open)` is there for a scene's script (lane c's `toggle` action).
- **Playing together.**  What a player does to a door is sent to the others of the session as its world event
  `door` (`{"id": <tile:place:bay>, "open": …}` – `net::Online::onEvent`, `openablesHeard`): there the door moves too,
  heard and noted for a replay; one whose tile a player has not got yet stands so when it comes (`Openables::told`).
  (2.6.x, editor) A player who joins later is told by the session's host what was moved before: on "join" the host
  sends the world event `doors` (`{"list": [[id, open], …]}`, within the server's 8 KB an event, at most four events –
  some 1200 doors) with every door chosen this session that differs from its record, its tile here or not
  (`Openables::chosen`, `doorsEvents`, `openablesJoined`); heard, each door is `told` as one moved by a player. Tests
  `openable_test`, `game_garage_realmap_test`.

Tests: `patch_fillset_test`, `openable_test`, `editor_garage_test`, `editor_scatter_test`,
`game_garage_realmap_test` (placed open and driven into; tapped: seen moving, shut, the car stopped by the door; the
key; the bake; the game started again), `game_scatter_realmap_test` (forty crates "from Poly Haven" into a double
garage, none through a wall; the bake; started again: the same things).

Not built (2.6.0): ~~a wall-style garage of the map turned into a real one by a tap~~ (**2.6.x, editor:** a building of
the map whose walls are a garage's – the map's build paints small low buildings so – has "Make it a real garage" in
its inspector: one step deletes it and puts a garage on its footprint – as long and deep as it, as many bays as fit
along its long side (3 m each, six at most), as high as its walls, its colour, the doors shut on the long side whose
middle a road comes nearer to (`makeGarageReal`); tests `editor_buildings_test`, `game_editor26x_test` – a painted
garage of the real map made real, opened in the game); a garage as a member of lane b's facade record (the door on
a wall is a thing fixed before the wall, not a `fw` member); ~~a stamp or a Poly Haven search *as* a set~~ (**2.6.x,
editor:** "A Poly Haven category as the set" in the panel Random from a set – a tap on one of Poly Haven's model
categories fetches its most popular twelve (those in the library already are taken as they are; CC0, kept as
"Import all" keeps them, what a limit refuses left out) and makes them the set at once – `polyCategoryModels`,
`ScatterUi::useCategory`; test `editor_scatter_test`; a stamp as a set stays not built); ~~doors over the network~~
(built, "Playing together" above – ~~the doors' states are not handed to who joins later~~: they are, 2.6.x); **the
autopilot of the traffic** (only the demonstration drive's car opens a door) – **not built in 2.6.x either, and
why:** the traffic's cars live on the lane graph only (`Traffic`, `TrafficCar::lane`/`s`): there is no manoeuvre off a
lane, no driveway in the graph from a road to a garage's door, and no state "parked" a car of the traffic could stay
in and leave again – the same missing piece as "a car of a parking area moved by itself". It needs a driveway lane
(a connector from the road's lane to the door, as a car park's aisle would be one) and a parked state in `Traffic`,
which is the traffic's own design, not an editor control; a filling's things are dropped by their boxes – round things
do not roll into the gaps.

### 5.9 The UI toolkit

The editor's screens are built on `dom::El` like every other screen, but only from a small **kit**
(`src/ui/editor/kit.{h,cpp}`): `Sheet`, `Rail`, `Row`, `Column`, `Tabs`, `List` (virtual, for thousands of rows),
`Card`, `Chip`, `IconButton`, `Stepper`, `Slider`, `NumberPad`, `EnumButtons`, `ColourField`, `Strip` (the scaled
canvases of cross-section, programme, along-the-road: one 2D canvas each), `Confirm`. The kit uses a fixed set of
CSS classes (`web/css/editor.css`: flex rows/columns, fixed heights, no floats, no grid areas) so that (1) tests can
drive it natively through the in-memory DOM, (2) a native painter of exactly that subset can show it in the
SDL/Android build later (slice G5; until then the editor is a browser feature and the SDL build hides the "Edit"
offer).

**As built (G5, 2.5.0): the editor in the desktop and Android apps.**  No painter of the kit's subset was needed: since
2.4 (lane n) the apps lay out and paint the whole page with the site's own sheets (`external/progressive-engine/src/platform/native/pageview`,
docs/SDL.md "The page without a browser"), the editor's screens with it – the bar, the panels, the inspectors, the
wall view, the cross-section's strip, the programme's timeline (all of them DOM boxes, not 2D canvases) and the
picture from the air (a canvas: painted as the corner map is).  What 2.5 added:
- **The offer.** `Game::canEdit` no longer says no where the page is painted natively (`sdlOverlayHook`): a tap on
  the 3D view offers "Edit" in the apps as in the browser.
- **The view's hands.** The editor's layer (`.ed-touch`) is part of the page, so a finger on it is the page's
  (pageview hands it pointer events with their own ids – two fingers are two pointers).  New for all hosts: two
  fingers **twisted turn** the view (`EditCamera::turn`, the angle between them – `Shell::pointerMove`).  New in the
  apps: the right and the middle mouse button reach the page too (`OverlayPointer::button`, sdl_host: a button that
  lands on the interface is the page's until it is let go; pageview: `button`/`buttons` of the events, no click, a
  `contextmenu` for the right one), so the right button drags the place looked at as in a browser.  The wheel was
  the page's already (`sdlOverlayWheelHook`).
- **Files** (`external/progressive-engine/src/platform/sdl/sdl_files.cpp`, `sdl::installFiles`): choosing – SDL's open dialog (on Android the
  documents' picker, ACTION_OPEN_DOCUMENT, which the SDL fork's NativeActivity carries; the answer is a
  `content://` address that SDL reads; its name is asked of the ContentResolver, `_display_name`) – for patches,
  assets, photos and pictures from the air alike (they all call `plat::pickFile`).  Saving (`plat::saveFile`, new
  hook `plat::native::saveHook`): on the desktop the system's save dialog, beginning in Downloads (where no dialog
  can be shown – no portal, no zenity – the file goes into Downloads, as a browser's download); on Android 10 and
  newer straight into the device's Downloads (`Download/DriveSim`, MediaStore – as a phone's browser downloads),
  before Android 10 through ACTION_CREATE_DOCUMENT.  `FS_SAVE_DIR` still wins (tests, CI).
- **Sharing** (new `plat::canShareFiles`, `plat::shareFile`): the patch manager has "Share" beside "Download" where
  the device can hand a file to another app – a phone's browser (`navigator.share({files})`), the Android app (the
  file saved into Downloads, then the share sheet: ACTION_SEND with its content:// address and the read grant).
  The desktop has no share sheet: no button there – "Download" (the save dialog) is the way.
- **The asset store** (`plat::blobs`) was native since B4: files under the app's own folder (`SDL_GetPrefPath` +
  `blobs/`), on Android the app's internal storage.
- **Lane n's leftovers**: the editor's sheet (`editor.css`) has no affordance that shows only on `:hover` (its one
  `:hover` colours a border); every icon of the editor is painted natively (the test paints all of them).  Two faults
  of the native page found on the way and mended: the 3D view's canvas was laid out as nothing and its box written
  back empty – every tap on the world was dropped in the apps (no "Teleport here" either); and a flex or grid box that
  only its `min-height` made taller kept its items at its top (the editor's 44 px buttons had their icons and words
  at the top edge, the world tap's offers too) – `pagelayout.cpp` lays them out in that height now, as browsers do.
- **CI and the server**: `fahrsim-sdl --editor-save=MODE` sets what Done does; the apps' scripted runs say
  `download`, so their test patches never go to the official server (the default is "download+server").
- Tests: `game_editor_native_test` (real map, CI): the page painted as the app paints it, every touch handed on as
  the SDL window does – the offer, the bar's icons and panels painted (tap targets ≥ 44 px), every icon, the
  gestures (pinch, twist, wheel, the right button, one finger's orbit), the road's inspector and cross-section
  strip, the limit a step up by a finger on "+", a traffic light's timeline, Done, the patch manager's Share and
  Download.  The apps' CI runs (`desktop-render-check.sh`, `android-render-check.sh`) go through the editor: a
  finger on the road ahead (`--script` step `tapground:M`), "Edit", the road's limit "+", Done – pictures `offer`,
  `editor`, `editor-changed`, `editor-done`, `after-editor` checked (`check-shot.py --editor`: the panels over the
  3D world), and the patch saved (desktop: `FS_SAVE_DIR`, the file holds the limit; Android: in Downloads, said in
  logcat).
- Not tried on a real phone or desktop by hand (the CI runs only); text shaping for Arabic/Persian/Urdu in the
  native page is another lane's.

### 5.10 Texts in 28 languages

Estimate: **≈ 850 keys** (frame and tools 60 · kinds and layers 70 · properties 230 · enum values 170 · sign
families and custom shields 40 · validation and fixes 60 · asset library and licences 45 · patches, save, server 55
· areas and rules 40 · lessons/routes/maps 50 · help and first use 30) → about 24 000 strings.

Keeping that manageable:

1. **Own namespace and own files** (built in F3): keys `ed.*`, shipped as `web/lang/editor/<code>.json`, loaded
   when the editor first opens (`src/ui/editor/texts.h`) – the game's start does not pay for them (the base files
   are ≈ 320 KB each today; S2 and R1 brought the editor's file to 94 keys). English is compiled in (`texts_en.inc`, written by `node tools/editor-texts.mjs`,
   which also checks every language's file: the same keys in the same order, the same `{placeholders}`, nothing
   empty). The first shell has 68 keys; two more are in the base dictionaries because they show before the editor
   opens (`editHere` on the tap bar, `editorTap` in the settings – `i18n-extra/<code>.json`).
2. **Schema-driven labels**: one key per property and per enum value, reused by every kind that has it; the inspector
   composes "Pavement · width", never a key per combination. Units, "mixed", "left/right", "add/delete {thing}" are
   pattern keys with parameters (`TrParams`).
3. **Reuse**: sign titles come from `manifest.json` (German official names) with the existing sign-trainer texts
   where a language has them; vehicle, surface and road-class names exist in the base dictionaries.
4. **Per slice, in batches**: each slice lists its new keys in English; translation into the other 27 is one batch
   job per slice through `i18n-extra/<code>.json` → `tools/i18n-export.mjs`, reviewed by glossary (a fixed list of
   ≈ 60 terms – kerb, verge, carriageway, patch … – translated once and reused).
   `node tools/editor-texts-batch.mjs batch.json` adds one batch (keys, one list of texts per language, the key
   they follow) to all 28 files at once; lanes put their batches at different places of the files so that their
   branches merge.
5. **Gate**: `editor_test` checks that every `ed.*` key has a text in all 28 files with English's placeholders, and
   that every property, kind, layer and step of the schema has its key; `tools/editor-texts.mjs --check` does the
   same for CI. Missing translations may fall back to English on branch `editor`, never in a release. (The
   translations of F3 were written with the code, by the same hand that wrote the English: a native reader's look
   at them before a release is still owed.)
6. User-written texts (lesson titles, notes, sign texts) are data in the patch, with optional per-language variants.

### 5.11 Controls and their effect (2.6.0)

*As built (2.6.0, lane s).* The user's request: "there are some things which are not working at the moment in the
editor … search for such stubs and make sure they all get a proper implementation". This is the search, kept as a
table the build checks: one row per control of every panel of `src/ui/editor/*.cpp` and per thing the patch format
can say (`src/patch`) – what a press writes, and who makes the effect **live** (in the running world: `src/render`,
`src/worldgen`, `src/game`, `src/sim`), at the **next start** (the applier, when the game reads the patch again) and in
the **bake** (docs/BAKE.md). "by design" in a cell: there is nothing to do there, and why (a world rule lives in
patches only; a hidden thing is hidden only while editing …). A row whose effect nobody makes – or only half – is
**open**: the last column names the lane of 2.6.0 that builds it, or takes the control out of the screen; none is to
stay when 2.6.0 is released.

- The rows are `src/editor/audit_rows.inc` (edited by hand – a new control gets its row in the same commit);
  `node tools/editor-audit.mjs` writes the table below from them, `--check` compares, `--open` lists what is open.
- `editor_audit_test` fails for: a property of the inspector's table (`editor/schema.cpp`), a member of a placed
  thing's record (`TileObject`, `world/tilefmt.cpp`), a world rule
  (`ruleDefs`), a rule of an area and a kind of content (the lists of `patch/apply.cpp`), a verb of the format
  (`patch/format.h`) or a panel file of `src/ui/editor` **without a row**; a row with an empty cell; a row naming a
  source file that is not there; an open row without its lane; this table not being the rows. With
  `FS_AUDIT_STRICT=1` an open row fails too – the release's last check.
- What it cannot see: a control added to an existing panel without a row (the panels are not machine-read – their
  controls are made in too many ways), and whether a named function still does what the row says. The first is the
  reviewer's, the second the tests' of each slice (which look at what is drawn or collided with, not at lists).
- How the first list was made (2026-12-09): every panel file read, each control followed to the operation it writes
  and each written member searched for its reader; where no reader was found the row says which search found none.

*As built (2.6.0, lane n) – the rows of roads, stops and terrain closed.* What a road's record says stands along it
is made from the record wherever the game makes a tile's lists or a road's picture – live, at the next start and in
the bake (the bake draws the world with the same code: `BakeWorld::open` sets the same hooks):

- **Things of the tiles' lists follow the road** (`editor/tools/streetthings.h`, asked by `PatchSet::applyLists`
  through `PatchSet::streetThings`; the tiles along a road whose lamps or trees changed are listed anew –
  `StreetWatch`, as lane s's `StripWatch`):
  - *"Street lighting"* (an edge's `f&16`, an area's rule `lit`): the road's record of the map is kept
    (`PatchSet::streetBase`); a street lit no more loses the map's lamps along it, a road lit now gets lamps where
    the map's build would put them (`lampPlaces`, at the world rule's spacing where there is one) – also out of town:
    whoever says "lit" means lamps. Not on bridges and in tunnels (a tunnel has its own lamps).
  - *Trees in a verge* (`xl.vt`): a young tree every 10 m in the verge's middle (`gen::vergeTreesOf`,
    tools/mapgen/roadside.ts); *trees in the median* (`md` bit 8, `gen::medianOf`); a *build-out's tree*; the trees of
    the *tree bulbs* of a parking strip (`xl.pt`, `gen::treeBulbsOf`). The map's own trees that stood there for the
    road as its files have it go (by where they stand: on a build-out's bed, in the strip, the verge, the median), the
    generators' for the road as it is now come (`ed` −1: not changed one by one – change the road).
- **Structures made anew stand on the road** (`RoadRegen`): the medians' hedges and the build-outs' shrubs and beacons
  were made by the generators into structures nobody drew – they are the tile's `struct` overlay now, beside the
  bridges', and the hedge's line is in the walls (`roadWalls`). The tile's own of them are masked
  (`furnitureMasked`: on the beds of the build-outs the tiles show on a road made anew, up to 2.5 m above it; where
  the hedge stands – the middle of the median ± 0.8 m – beside a carriageway that has or had one; nothing else on a
  carriageway or in a median: a tram's rails are structures of the tile, too), and the tile's own wall of a hedge
  goes out of the collisions (`hedgeMasked`, game.cpp; in the bake: out of `collSeg`, the new line in).
- **A parking strip's sheet** has "Marked with lines" (`pm`: the bays' lines painted – request 1's "no parking lines"),
  "Cars parked" (`pq`: as usual, or 0 … 100 % in steps of ten) and "A tree every" (`pt`: none, or every 10 … 80 m: a
  kerbed bed with a tree in place of a bay – the bed is ground made anew, no car stands there).
- **A stop's "Tactile paving" and "Lit"** are drawn (`render/stopmodels`: `tactilePaving`, `stopLamp`): white ribbed
  slabs along the kerb, a post with a lamp behind those waiting – its glass grey by day, lit with a pool of light on
  the ground from dusk (`stopLampsNight`, with the street lamps).
- **Terrain.** The far view follows without a bake: the far points inside a tile whose heights patches change are
  lifted by the change there (`game/farfollow.h`, `FarTerrain::setLift`; looked at twice a second, also while a patch
  is being made) – as the bake works out far.bin.gz. **Houses keep their ground** (`RoadKeep::keepHouses`): a
  building's walls are meshes of the tile that no change of heights moves, so a brush, a mountain, a ramp leave the
  ground under a house and a metre round it alone and run out 6 m further – said in the panel. (Buildings *following*
  the ground needs the triangles of a building known by its id: tile format v3, below.)
- **Rules that only painted** (sub-lane of n; `src/sim`): `noBus` keeps the traffic's buses without a line off a road
  (a line's buses keep their route); `noHgv` binds the lorries there are – the player's (the traffic has none); a bus
  lane "also: taxis" is driven by the traffic's taxis (4 % of the town's cars: ivory, a roof sign) and by the player in
  a taxi taken over, without a fault; cyclists ride a road's cycle lane or track; on a zigzag line no parked car
  stands, and standing at that kerb for more than 6 s is the fault "Stopped on a zigzag line".
- **A bus line's outline** runs along the roads it drives (`busLineOutline`: its ways' centre lines), its stops as
  pins; a line with no way joins its stops as before.
- **`unweld`** stays a verb the format names and this game does not apply: no control writes it, a patch that carries
  it has the operation reported as unsupported ("this game cannot apply 'unweld' to 'node'") in the patch's report, and the bake
  leaves it in the rest. (Detaching an arm into a junction of its own needs a new node's number minted by the
  operation, as `split` has – not built in 2.6.0.)
- Tests: `editor_street_things_test` (lamps, verge, median, build-out, strip; the strip's sheet through the DOM),
  `stop_look26_test`, `terrain_far26_test`, `traffic_nouse26_test`, `taxi_buslane26_test`, `cyclists_lane26_test`,
  `zigzag_rule26_test`.

<!-- audit:begin -->
562 rows, 0 open.

| Panel | Control | Writes | Live | Next start | Bake | Open |
| --- | --- | --- | --- | --- | --- | --- |
| areas.cpp | ed-area-new (+ toolbar: undoCorner, finish, cancel) | area {p, rule:{}} (an area without a rule) | by design: nothing to show until a rule is given; outline drawn by AreasPanel::outlines | apply.cpp:1341-1347 marks it Unsupported "this game knows none of the area's rules" | bake.cpp:809 (area op; empty rule) | – |
| areas.cpp | data-area=&lt;p&gt; (list item) | view | n/a | n/a | n/a | – |
| areas.cpp | ed-area-here (extra on any thing inside an area) | view | n/a | n/a | n/a | – |
| areas.cpp | rule=zone (none/30/20/10/7/5) | area rule.zone (del old area + area anew) | editor.cpp:Editor::regen(area-&gt;roadsIn-&gt;regenNet) -&gt; apply.cpp:PatchSet::applyNet(1328-1390) e.z,e.mf,e.mb -&gt; world.cpp:532 e.zone -&gt; sim/rules.cpp:286 (speed/speedWalk) | apply.cpp:applyNet 1362-1365 | bake.cpp:809-815 (chunks; BAKE.md:77) | – |
| areas.cpp | rule=urban (as map/yes/no) | area rule.urban | editor.cpp:Editor::regen(area-&gt;roadsIn-&gt;regenNet) -&gt; apply.cpp:PatchSet::applyNet(1328-1390) EF_URBAN -&gt; sim/rules.cpp:229,246; pedestrians.cpp:114; autodriver.cpp:237 | apply.cpp:applyNet 1373 | bake.cpp:809-815 (chunks) | – |
| areas.cpp | rule=lit (as map/yes/no) | area rule.lit | editor.cpp:Editor::regen(area-&gt;roadsIn-&gt;regenNet) -&gt; apply.cpp:PatchSet::applyNet (EF_LIT; the road's record of the map kept in streetBase) -&gt; game_editor.cpp:editorStreetThings (StreetWatch: the tiles along it listed anew) -&gt; apply.cpp:PatchSet::applyLists -&gt; streetthings.cpp:streetThingsIntoTile (the lamps of a street lit no more go, a road lit now gets them: worldrules.cpp:lampPlaces) -&gt; render/props.cpp (drawn, glowing at night), game.cpp (collide); game_beams.cpp:54 (full beam) | apply.cpp:applyNet + applyLists (streetThings, set by game_editor.cpp:Game::editorOwnPatches) | bake.cpp:809-815 (chunks) + bake.cpp:BakeWorld::open (streetThings) &gt; bakedTile (the tile's objects); editor_street_things_test.cpp | – |
| areas.cpp | rule=traffic (as set/none/less/more) | area rule.traffic | game_editor.cpp:Game::editorFrame (patch/arearules.cpp:areaDensity – the count round the player is the setting times the mean over the ring; sim/traffic.cpp:Traffic::spawn takes a place by Traffic::density, a car that drove into "none" goes out of sight) – editor_density26_test | same (game_editor.cpp:editorFrame runs in the drive; apply.cpp marks applied) | overlay by design: bake.cpp:47 byPlace, 819-822 (stays in the rest patch; BAKE.md:77) | – |
| areas.cpp | rule=people (as set/none/less/more) | area rule.people | game_editor.cpp:Game::editorFrame (arearules.cpp:areaDensity over 140 m; sim/pedestrians.cpp:Crowd::spawn takes a place by Crowd::density) – editor_density26_test | same | overlay by design: bake.cpp:47,819-822 | – |
| areas.cpp | rule=cover (as map/bare/paved/asphalt/meadow/grass) | area rule.cover | editor.cpp:Editor::regen 434-444 retile -&gt; apply.cpp:applyTile 886-935 (cov raster) -&gt; tiles_patch.cpp:retile 44-70 (terrain picture) | apply.cpp:applyTile 886-935 | bake.cpp:809-815 (tiles cov/cedge; BAKE.md:77-78) | – |
| areas.cpp | rule=roadworks (usual/never/more) | area rule.roadworks | editor.cpp:Editor::regen(area-&gt;roadsIn-&gt;regenNet) -&gt; apply.cpp:PatchSet::applyNet(1328-1390) e.rw -&gt; world.cpp:540 e.works -&gt; sim/roadevents.cpp:111-112 | apply.cpp:applyNet 1379 | bake.cpp:809-815 (chunks) | – |
| areas.cpp | rule=out (usual/never/more/often) | area rule.out | editor.cpp:Editor::regen 420-431 applySignal -&gt; apply.cpp:1382-1388 c.out -&gt; sim/signals.cpp:96 | apply.cpp:applyNet 1382-1388 | bake.cpp:809-815 (chunks, signals) | – |
| areas.cpp | data-no=&lt;bit&gt; x7 (noPedestrian, closed, noMotor, noHgv, noBus, noBicycle, busOnly) | area rule.no (NoUse bits) | editor.cpp:Editor::regen(area-&gt;roadsIn-&gt;regenNet) -&gt; apply.cpp:PatchSet::applyNet(1328-1390) e.no \|= -&gt; lanes.cpp:789-791 (routes, traffic), sim/rules.cpp:302 (player fault, noUse from game_editor.cpp:1344-1349), pedestrians.cpp:90, cyclists.cpp:65; noBus: traffic.cpp:Traffic::chooseNext / Traffic::spawn (buses without a line keep off; a line's buses keep their route); noHgv: the traffic has no lorries – it binds the lorries there are: the player's (traffic_nouse26_test.cpp) | apply.cpp:applyNet 1377 | bake.cpp:809-815 (chunks) | – |
| areas.cpp | ed-area-trees (switch "no trees") | area rule.trees=0 | editor.cpp:regen retile -&gt; apply.cpp:applyLists 661-678 (trees erased) -&gt; tree renderer on tile | apply.cpp:applyLists 661-678 | bake.cpp:809-815, 575-579 (tiles' trees) | – |
| areas.cpp | ed-area-reshape (+ toolbar: ed-area-corner-remove, finish, cancel; corner drag/tap) | area p (del old + area anew) | editor.cpp:Editor::regen 401-446 (old and new ring: roads, signals, tiles) | apply.cpp (as each rule) | bake.cpp:809-815 | – |
| areas.cpp | ed-area-signs | add sign {x,z,y,yaw,h:2.2,s:[plates]} per road entering the zone | editor.cpp:regen listKind -&gt; retile -&gt; apply.cpp:applyLists -&gt; render/signs.cpp | apply.cpp:applyLists | bake.cpp listKind (tiles' lists; BAKE.md:76) | – |
| areas.cpp | ed-area-delete | del area | editor.cpp:Editor::regen 401-446 | apply.cpp:index 505-520 (area out of areas_) | bake.cpp:842-848 | – |
| rules.cpp | data-rule=gen.verge: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.verge v, in:{cls,urban,area} / del rule | rules_edit.cpp:ruleCameOrWent/regenRules -&gt; worldrules.cpp:applyRulesNet 300-306 (shows) -&gt; editor.cpp:474 roads_-&gt;verges = Editor::ruleVerges (rules_edit.cpp:113-119) -&gt; RoadRegen | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.vergeWalk: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.vergeWalk v, in:{cls,urban,area} / del rule | as gen.verge (rules_edit.cpp:119) | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.taper: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.taper v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet 196-245 (e.ca/e.cb cuts at 2-arm joints) -&gt; RoadRegen | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.kerb: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.kerb v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet 270-281 (xs.kh) -&gt; worldgen/roadmesh.cpp:547-548,294-299; world.cpp:1040-1051 (ground height) | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.walk: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.walk v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet 282-295 (e.sl/e.sr) -&gt; RoadRegen (worldgen/roadmesh.cpp) | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.lamps: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.lamps v, in:{cls,urban,area} / del rule | rules_edit.cpp:ruleCameOrWent (tiles retiled) -&gt; apply.cpp:657 relayLamps (worldrules.cpp:353-392) -&gt; tile objects (lamps drawn, collide) | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet + apply.cpp:657 relayLamps | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=limit: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule limit v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet 263-269 (e.mf/e.mb) -&gt; sim/rules.cpp speed | apply.cpp:556-577 (rules_.list) + apply.cpp:1022 applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.signH: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.signH v, in:{cls,urban,area} / del rule | rules_edit.cpp:ruleCameOrWent (tiles retiled) -&gt; apply.cpp:applyLists relaySigns (worldrules.cpp) -&gt; the tile's sign posts (SignPost::h: drawn by render/signs.cpp) – editor_rules26_test | apply.cpp (rules_.list) + apply.cpp:applyLists relaySigns | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.laneW: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule gen.laneW v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet (e.lw, e.w – the carriageway as much wider) -&gt; RoadRegen (worldgen/roadmesh.cpp), lanes.cpp (the lanes' places) – editor_rules26b_test | apply.cpp (rules_.list) + apply.cpp applyRulesNet | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=traffic: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete | rule traffic v, in:{cls,urban,area} / del rule | game_editor.cpp:Game::editorFrame (Traffic::density: the rule of the nearest road's class times the area's, densityMax) -&gt; sim/traffic.cpp:Traffic::spawn – editor_rules26b_test | same (editorFrame runs in the drive) | overlay by design: bake.cpp:57 notBaked "a world rule lives in patches only" (BAKE.md:86) | – |
| rules.cpp | data-rule=gen.kerbR: ed-rule-new, draft (value −/+, data-urban, data-cls, data-area), ed-rule-apply; per rule ed-rule-less/more/delete (2.6.x roads) | rule gen.kerbR v, in:{cls,urban,area} / del rule | rules_edit.cpp:regenRules -&gt; worldrules.cpp:applyRulesNet (node.fr, the arms' e.ca/e.cb by cutsWithRadii; TaperSeen for the other chunk) -&gt; RoadRegen (the junction meshed anew), lanes.cpp – editor_rules26x_test | apply.cpp (rules_.list) + apply.cpp applyRulesNet | bake.cpp:notBaked (in an area: baked – the chunks' records, the roads meshed anew) – bake_roads26x_realmap_test; on the whole map: overlay (a bake writes the pieces it loads) | – |
| rules.cpp | data-rule=gen.woodEdge: ed-rule-new, draft (value −/+, data-area; ed-rule-woods in place of the count), ed-rule-apply; per rule ed-rule-less/more/delete (2.6.x roads) | rule gen.woodEdge v, in:{area} / del rule | rules_edit.cpp:ruleCameOrWent (every loaded tile retiled) -&gt; apply.cpp:applyTile (tileCover_) &gt; applyLists relayWoodEdges (worldrules.cpp: the trees at a forest edge thinned or a younger neighbour added) -&gt; the tile's trees drawn and collided with – editor_rules26x_test | apply.cpp (rules_.list) + apply.cpp:applyLists relayWoodEdges | bake.cpp:notBaked (in an area: baked – the tiles' tree lists) – bake_roads26x_realmap_test; on the whole map: overlay (a bake writes the pieces it loads) | – |
| rules.cpp | ed-rule-goto | view | n/a | n/a | n/a | – |
| rules.cpp | ed-rule-cancel | view | n/a | n/a | n/a | – |
| gamedata.cpp | data-station=&lt;key&gt; (list), ed-price-here, ed-price-back | view | n/a | n/a | n/a | – |
| gamedata.cpp | data-fuel=&lt;fuel&gt;: ed-price-less10/less/more/more10, ed-price-usual | content price {osm,x,z,prices:{fuel}} (del old + content anew) | editor.cpp:regen 386-398 (tile of the price sign retiled) + game_editor.cpp:contentHooks 197-200 fixedPriceHook -&gt; world/services.cpp:124 priceAt, game.cpp:745 | game_editor.cpp:contentHooks -&gt; world/services.cpp:124 | overlay by design: bake.cpp:56,69 (BAKE.md:85-86) | – |
| gamedata.cpp | data-fuel=&lt;fuel&gt;: ed-price-off-less / ed-price-off-more (2.6: an offset from the usual price) | content price.off {fuel: euros} | game_editor.cpp:contentHooks priceOffsetHook -&gt; world/services.cpp:priceAt (the pump, the price sign, the big map) – editor_gamedata26_test | same | overlay by design: bake.cpp:56,69 | – |
| gamedata.cpp | data-fuel=&lt;fuel&gt;: ed-price-sell, ed-price-sells-usual (2.6: what a station sells) | content price.sells [fuels] | game_editor.cpp:contentHooks stationSellsHook -&gt; svc::sellsAt: game/serviceworld.cpp (the pump's fuel), render/services.cpp (the pump's display, the price sign) – editor_gamedata26_test | same | overlay by design: bake.cpp:56,69 | – |
| gamedata.cpp | ed-route-new (+ toolbar undoPlace, finish, cancel; taps = places) | content route {id,name,points:[{x,z,road}]} | game_editor.cpp:contentHooks 203-221 customRoutesHook -&gt; game/routeextra.h:66 (menu routes, ?start=route:&lt;id&gt;) | same | overlay by design: bake.cpp:56,71 | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-name (input) | content route.name | game_editor.cpp:215 -&gt; routeextra.h:75,103 words | same | overlay by design | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-desc, ed-route-lang-prev/next, ed-route-word-name, ed-route-word-desc (2.6: description, other languages) | content route.desc / route.words {lang: {name, desc}} | game_editor.cpp:contentHooks -&gt; routeextra.h:routeNameOf(id, lang) / routeDescOf (the menu's routes, the big map, the drive's message) – editor_gamedata26_test | same | overlay by design | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-exam (2.6: an exam route) | content route.kind = exam | routeextra.h:routeKindOf -&gt; game_trips.cpp:startPreset (rules-&gt;strict) – editor_gamedata26_test | same | overlay by design | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-goto | view | n/a | n/a | n/a | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-relay / data-own=&lt;id&gt;: ed-route-relay | content route.points (own: + replaces=id) | game_editor.cpp:211-219 (replaces -&gt; routeextra.h) | same | overlay by design | – |
| gamedata.cpp | data-route=&lt;p&gt;: ed-route-delete / data-own: ed-route-asGame | del route | game_editor.cpp:contentHooks (Content::sync) | apply.cpp:455-463 | overlay by design | – |
| gamedata.cpp | data-own=&lt;id&gt;: ed-route-offered (switch) | content route {id,replaces,off} | game_editor.cpp:217-218 -&gt; routeextra.h (route not offered) | same | overlay by design | – |
| gamedata.cpp | ed-works-here (road inspector) | content works {x,z,len:30} | editor.cpp:regen 386-398 queueRoadAt + game_editor.cpp:226-236 fixedWorksHook -&gt; sim/roadevents.cpp:589 | game_editor.cpp:226-236 -&gt; sim/roadevents.cpp:589 | overlay by design: bake.cpp:56,71 | – |
| gamedata.cpp | data-works=&lt;p&gt;: ed-works-shorter / ed-works-longer | content works.len (10…400) | game_editor.cpp:233 worksSiteOn(e,x,z,len) | same | overlay by design | – |
| gamedata.cpp | data-works=&lt;p&gt;: ed-works-side | content works.x,z | game_editor.cpp:233 | same | overlay by design | – |
| gamedata.cpp | data-works=&lt;p&gt;: ed-works-delete | del works | editor.cpp:regen 386-398 queueRoadAt | apply.cpp:455-463 | overlay by design | – |
| notes.cpp | data-snap=nodes\|corners\|lines\|edges (switches) | device | editor/snap.cpp:51,65,80-100 | n/a | n/a | – |
| notes.cpp | data-snap=angle (off/90/15/5), data-snap=grid (off/0.1/0.5/1) | device | editor/snap.cpp:125-143 | n/a | n/a | – |
| notes.cpp | ed-note-text + ed-note-add | content note {x,z,text} | notes.cpp:NotesPanel::outlines (pin in the editor) via apply.cpp:1408 PatchSet::notes | same (editor only: a note has no effect in the drive) | overlay by design: bake.cpp:71 | – |
| notes.cpp | ed-note-cat (data-cat=none\|todo\|ask\|fix\|idea, the next note) / ed-note-kind (a note's card: the next kind) | content note.cat | notes.cpp:NotesPanel::outlines (the pin's colour: ShellOutline::cls note-&lt;cat&gt;) via apply.cpp:PatchSet::notes – editor_notes26_test | same (editor only: a note has no effect in the drive) | overlay by design: bake.cpp:71 | – |
| notes.cpp | ed-note-own (the next note) / ed-note-private (a note's card): to myself only | content note.own | patch/store_upload.cpp:withoutOwnNotes – left out of what sendPatch sends and Editor::exportPatch hands out (editor/patches.cpp); the pin's rim (note-own) – editor_notes26_test | same | overlay by design: bake.cpp:71 | – |
| notes.cpp | ed-note-of (the next note is about what is selected); a card's ed-note-about and its Go there | content note.of (the thing's ref) | notes.cpp:NotesPanel::panel (the card names the thing, Go there selects it: pick.cpp:findThing) – editor_notes26_test | same | overlay by design: bake.cpp:71 | – |
| notes.cpp | data-note=&lt;p&gt;: ed-note-state | content note.done | notes.cpp:outlines (pin active = !done) | same | overlay by design | – |
| notes.cpp | data-note=&lt;p&gt;: ed-note-goto | view | n/a | n/a | n/a | – |
| notes.cpp | data-note=&lt;p&gt;: ed-note-delete | del note | notes.cpp:outlines | apply.cpp:455-463 | overlay by design | – |
| notes.cpp | ed-measure-begin (+ toolbar back, ed-tool-cancel; taps = tape) | view | n/a | n/a | n/a | – |
| notes.cpp | ed-tool-keep | content note {x,z,text=measurement} | notes.cpp:outlines | same | overlay by design | – |
| notes.cpp | ed-tool-keepline / ed-dimlines-clear (2.6: dimension lines that stay) | device (fahrsim2.editor.dimlines, per map) | notes.cpp:outlines (dimmed lines with their lengths, shell.cpp:drawOutlines label) – editor_dims26_test | notes.cpp:NotesPanel (read back for the same map) | n/a | – |
| dimensions.cpp | data-dim=kerb\|wall\|thing: ed-dim-less / input / ed-dim-more (2.6: a distance typed or stepped) | set object\|sign.x,z (Editor::moveTo) | editor.cpp:Editor::moveTo -&gt; regen retile -&gt; apply.cpp:applyLists (the thing drawn and collides at its new place) – editor_dims26_test | apply.cpp:applyLists | bake.cpp listKind (tiles' lists) | – |
| dimensions.cpp | ed-dims-show (switch) | device (fahrsim2.editor.dims.show) | dimensions.cpp:outlines | n/a | n/a | – |
| (data) | area rule.limit | area rule.limit | apply.cpp:applyNet 1366 e.mf=e.mb | apply.cpp:1366 | bake.cpp:809-815 | – |
| (data) | area rule.access | area rule.access | apply.cpp:applyNet 1375 e.ac -&gt; world.cpp:537 e.access -&gt; routeoverlay.cpp:203 | apply.cpp:1375 | bake.cpp:809-815 | – |
| (data) | content route.desc | content route.desc | game_editor.cpp:216 -&gt; routeextra.h:75 | same | overlay by design | – |
| shell.cpp | ed-leave (bar) | session | the session | the session | n/a | – |
| shell.cpp | undo / redo (bar) | session | editor.cpp:Editor::regen | the session | n/a | – |
| shell.cpp | view button (bar) | view | shell.cpp:Shell::frame | the editor's screen | n/a | – |
| shell.cpp | panel toggles select / add / list / layers / changes / more (bar) | view | shell.cpp:Shell::drawPanel | the editor's screen | n/a | – |
| shell.cpp | ed-done (bar) | session | the session | the session | n/a | – |
| shell.cpp | done dialog: name input | session | the session | patch/store.cpp (stored title) | n/a | – |
| shell.cpp | done dialog: ed-way-download / ed-way-send | session | editor.cpp:Editor::finish (plat::saveFile) ; host.send | the session | n/a | – |
| shell.cpp | done dialog: cancel / save | session | editor.cpp:1010-1050 (store-&gt;put, patches-&gt;add) | game_editor.cpp:343 (patchStore-&gt;addTo) | n/a | – |
| shell.cpp | leave dialog: stay / go | session | the session | the session | n/a | – |
| shell.cpp | layer=signs / objects / trees / cars / roads / buildings | view | game_editor.cpp:tileLayer (105; again at 1286) ; editor.cpp:121-126 (pick filter) | the editor's screen | n/a | – |
| shell.cpp | layer=collision | view | not handled by game_editor.cpp:tileLayer; drawn by ui/editor/collision.cpp (other slice) | the editor's screen | n/a | – |
| shell.cpp | ed-more-patches | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | more=stamp / asset / rules / parking / path / brush / mountain / rail / road / area / fuel / route / lesson / join / map / note / aerial / snap | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | sheet grip | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | inspector head close | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | road: to junctions / whole street | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | placed thing: move (toggle, then drag) | set sign\|object\|tree\|parked {x,z,y} (other tile: del + add) | editor.cpp:Editor::regen -&gt; tiles_patch.cpp:retile -&gt; apply.cpp:PatchSet::applyLists | apply.cpp:PatchSet::applyTile -&gt; applyLists | bake.cpp:bakedTile (560-590) | – |
| shell.cpp | placed thing: duplicate | add sign\|object\|tree\|parked {record, x+3, z+3} | apply.cpp:PatchSet::applyLists (push) -&gt; render/props.cpp, signs.cpp, parked.cpp | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| shell.cpp | placed thing: delete | del sign\|object\|tree\|parked | apply.cpp:applyLists (720 erase) | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| shell.cpp | picture: tap / drag / pinch / wheel | view | the editor's screen | the editor's screen | n/a | – |
| shell.cpp | key=s (sign) | set sign.s | apply.cpp:applyLists -&gt; render/signs.cpp:604 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| shell.cpp | key=yaw (sign) | set sign.yaw | render/signs.cpp:591-592 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| shell.cpp | key=h (sign) | set sign.h | render/signs.cpp:596, 625 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| shell.cpp | key=big (sign) | set sign.big | render/signs.cpp:604, 633 ; game_signinfo.cpp:102 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| shell.cpp | key=k (object) | set object.k (lamp\|mirror\|bollard\|bench\|bin) | render/props.cpp:271, 315 (picture by kind) ; game.cpp:1017 (propPost disc) | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (569-573) | – |
| shell.cpp | inspector of an imported model (schema 'model') | view | by design: no Kind row and no Facing row of the table – editor/schema.cpp 'model' (no rows); its place, angles and size are position.cpp's | n/a | n/a | – |
| shell.cpp | key=yaw (object) | set object.yaw | render/props.cpp:279, 322, 338 ; patch/assets.cpp:modelShape | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (569-573) | – |
| shell.cpp | key=h (tree) | set tree.h | render/props.cpp:249 | apply.cpp:PatchSet::applyTile (Trees::put 240) | bake.cpp:bakedTile (575-580) | – |
| shell.cpp | key=kind (tree) | set tree.kind | render/props.cpp:232-246 ; game.cpp:1036-1041 (shrub: no trunk disc) | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (575-580) | – |
| shell.cpp | key=yaw (parked) | set parked.yaw | render/parked.cpp:129 ; game.cpp:1058 patchCarWalls | apply.cpp:PatchSet::applyTile (Cars::put 278) | bake.cpp:bakedTile (583-587) | – |
| shell.cpp | key=model (parked) | set parked.model | render/parked.cpp:124 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (583-587) | – |
| shell.cpp | key=colour (parked) | set parked.colour | render/parked.cpp:132 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (583-587) | – |
| shell.cpp | key=n (edge) | set edge.n | editor.cpp:Editor::regenNet -&gt; world.cpp:514 ; game/address.cpp:422, 454 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 (chunks as applyNet made them) | – |
| shell.cpp | key=r (edge) | set edge.r | world.cpp:515 ; game/address.cpp:422, 454 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=mf / key=mb (edge) | set edge.mf / edge.mb | world.cpp:530 ; sim/rules.cpp, world/lanes.cpp (maxF/maxB) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 ; net diff 1056 | – |
| shell.cpp | key=z (edge) | set edge.z (+ mf, mb) | world.cpp:532 ; sim/traffic.cpp:1390 and sim/roadevents.cpp:92 (zone 7 only) ; otherwise through mf/mb | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=dir (edge) | set edge.lf, lb, lw, mf\|mb, tf, tb | editor.cpp:Editor::regenNet + roadregen.cpp:RoadRegen ; worldgen/roadmesh.cpp:672 ; world/lanes.cpp | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles made anew (BAKE.md cross-sections row) | – |
| shell.cpp | key=lf / key=lb (edge) | set edge.lf / lb (+ lw, mf\|mb) | roadregen.cpp:RoadRegen ; worldgen/roadmesh.cpp:672 | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles (BAKE.md) | – |
| shell.cpp | key=w (edge) | set edge.w, lw (+ edge.ca/cb, node cuts) | roadregen.cpp:RoadRegen ; worldgen/roadmesh.cpp:675 | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles (BAKE.md) | – |
| shell.cpp | key=sl / key=sr (edge) | set edge.sl / sr | world.cpp:534 ; roadregen.cpp:RoadRegen (format.cpp:roadMemberShows) | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles (BAKE.md) | – |
| shell.cpp | key=ac (edge) | set edge.ac | world.cpp:537 ; world/lanes.cpp:787 (private, farm), 840 ; sim/rules.cpp:309 (residents) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 ; net diff 1056 | – |
| shell.cpp | key=closed (edge) | set edge.no&1 | world/lanes.cpp:789 ; world/routeoverlay.cpp:203 ; sim/rules.cpp:302 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=no&2 (edge) | set edge.no&2 | world/lanes.cpp:789 (traffic) ; sim/rules.cpp:302 (player) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=no&4 (edge) | set edge.no&4 | sim/rules.cpp:302 and world/lanes.cpp:819 via game_editor.cpp:1345 (player's vehicle only; sim/traffic.cpp has no lorries) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=no&8 (edge) | set edge.no&8 | sim/rules.cpp:302 and world/lanes.cpp:819 via game_editor.cpp:1346 (player's bus); traffic.cpp:Traffic::chooseNext / Traffic::spawn (the traffic's buses without a line; traffic_nouse26_test.cpp) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | ed-step-revert (list Changes: Take back, per change) | session (the step leaves the changes in force, kept for Redo) | editor/revert.cpp:Editor::revertStep (sync + regen of the step's operations, as undo) – editor_changes26_test | session.cpp (the patch is the steps in force) | n/a | – |
| shell.cpp | ed-world-runs (panel More) | nothing (while the editor is open) | game_editor.cpp:Game::stepEditWorld (signals, rail, traffic, crowd stepped round the editor's focus) – game_editor_leftovers26_test | n/a | n/a | – |
| selbox.cpp | path.sel3d (the box of what is selected, in three dimensions over the picture) | view | n/a | n/a | n/a | – |
| shell.cpp | key=no&16 (edge) | set edge.no&16 | sim/cyclists.cpp:65 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=no&32 (edge) | set edge.no&32 | sim/pedestrians.cpp:90 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=no&64 (edge) | set edge.no&64 | world/lanes.cpp:791 ; sim/rules.cpp:302 (game_editor.cpp:1348) | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| shell.cpp | key=f&256 (edge) | set edge.f&256 | sim/rules.cpp:229 ; sim/roadevents.cpp:104 ; world/routeoverlay.cpp:208 ; roadregen (format.cpp:roadMemberShows) | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026, 1109 | – |
| shell.cpp | key=f&16 (edge) | set edge.f&16 | apply.cpp:PatchSet::applyNetOps (streetBase) -&gt; game_editor.cpp:editorStreetThings -&gt; apply.cpp:PatchSet::applyLists -&gt; streetthings.cpp:streetThingsIntoTile (lamps come along the road / the map's own go) -&gt; render/props.cpp, game.cpp; game/game_beams.cpp:54 ; game/beamplay.cpp:51 (full-beam rule) | apply.cpp:PatchSet::applyNet + applyLists (streetThings) | bake.cpp:1026 + bake.cpp:BakeWorld::open (streetThings) &gt; bakedTile (objects); editor_street_things_test.cpp | – |
| shell.cpp | key=f&4096 (edge) | set edge.f&4096 | worldgen/roadmesh.cpp:745 ; sim/rules.cpp:482 ; sim/traffic.cpp:438, 463 | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles (BAKE.md) | – |
| shell.cpp | key=rw (edge) | set edge.rw (1\|0\|5\|1000) | world.cpp:540 ; sim/roadevents.cpp:111-112 | apply.cpp:PatchSet::applyNet | bake.cpp:1026 | – |
| library.cpp | kind=sign / object:lamp / object:mirror / object:bollard / object:bench / object:bin / tree / parked (Add panel) | add sign {s,h,yaw} / object {k} / tree {h,kind} / parked {model,colour,yaw} + x,y,z | apply.cpp:applyLists -&gt; render/signs.cpp, props.cpp:315, 242, parked.cpp:124 ; collisions game.cpp:1014-1058 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| library.cpp | kind=building (arms the house tool) | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | house tool: set=storeys, set=roof (form=…), act=houseBack, corner taps | view (kept until Finish) | the editor's screen | the editor's screen | n/a | – |
| library.cpp | act=houseFinish | add building {p,h,wc,st,roof,r,rs,rc,tile} | baked.cpp:maskBaked -&gt; building.cpp:remadeBuildings / overlayRemade ; collisions baked.cpp:bakedRings (game_editor.cpp:1317) | game.cpp:1089 editorBakedTile, 1095 editorBakedRings | bake.cpp:bakedTile (BAKE.md "Buildings changed … new") | – |
| library.cpp | kind=forest / kind=fill (arm the fill tool) | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | set=density, set=mix (wood), then outline drag | add tree {h,kind,x,y,z} each | apply.cpp:applyLists -&gt; render/props.cpp:242 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (575-580) | – |
| library.cpp | set=fillWhat (what=tree / object:* / parked / copy), set=fillSpacing, set=fillLayout (rows=1/0), set=fillJitter, set=fillTurn, then outline drag | add object\|parked\|clipboard kinds {…,yaw} | apply.cpp:applyLists -&gt; render/props.cpp, parked.cpp | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| library.cpp | kind=paste ; set=turn ; tap | add &lt;clip kind&gt; {clip record, yaw+turn} | apply.cpp:applyLists | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| library.cpp | tool cancel | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | tool=adding / box / lasso / likeNear / likeAll / none (Select panel) | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | tool=hidden / tool=here ; list kind chips ; "all of this kind" ; list row ; act=go | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | act=show / act=showAll (hidden list) | session (takes `hide` ops out of the patch) | editor.cpp:Editor::dropOps (491) | the session | n/a | – |
| library.cpp | act=delete (hidden list) | del &lt;thing&gt; (replaces its hide) | apply.cpp:720 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile | – |
| library.cpp | act=copy (one / many) | view (clipboard, lost on leaving) | the editor's screen | the editor's screen | n/a | – |
| library.cpp | act=repeat ; spacing stepper ; set=road (side=0/1/2) ; tap | add &lt;kind&gt; copies | apply.cpp:applyLists | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| library.cpp | act=hide (one / many) | hide sign\|object\|tree\|parked | apply.cpp:411-418 (only while PatchSet::hiding, editor.cpp:42) -&gt; applyLists 720 | by design: a game does not apply hide | n/a (bake.cpp:55 leaves it in the rest patch) | – |
| library.cpp | paint radius stepper (road inspector) | view (parameter of the two buttons below) | the editor's screen | the editor's screen | n/a | – |
| library.cpp | act=hideBaked (paint / building) | hide paint\|building | baked.cpp:eachBakedOp (142) -&gt; maskBaked ; building.cpp:763 | by design: as hide | n/a (bake.cpp:55) | – |
| library.cpp | act=deleteBaked (paint / building) | del paint\|building | baked.cpp:maskBaked (330) ; building rings baked.cpp:bakedRings (446) | game.cpp:1089 editorBakedTile, 1095 editorBakedRings | bake.cpp:bakedTile (notBaked 69-71: del is baked) | – |
| library.cpp | many: head close | view | the editor's screen | the editor's screen | n/a | – |
| library.cpp | act=move (many) | set {x,z,y} each (or del + add) | apply.cpp:applyLists | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile | – |
| library.cpp | act=rows (many) | add copies | apply.cpp:applyLists | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile | – |
| library.cpp | act=delete (many) | del each | apply.cpp:720 ; baked.cpp:maskBaked | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile | – |
| library.cpp | key=plates plate=&lt;code&gt; (many) | set sign.s | render/signs.cpp:604 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| library.cpp | key=&lt;common schema property&gt; (many: yaw, h, kind, k, model, colour, big) | set &lt;kind&gt;.&lt;key&gt; each | as the single-thing rows above | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile | – |
| icons.cpp | (no controls: iconButton helper only) | view | the editor's screen | the editor's screen | n/a | – |
| texts.cpp | (no controls: text tables) | view | the editor's screen | the editor's screen | n/a | – |
| findings.cpp | ed-findings (bar) | view | the editor's screen | the editor's screen | n/a | – |
| findings.cpp | scope=here / all | view | the editor's screen | the editor's screen | n/a | – |
| findings.cpp | ed-finding-goto | view | the editor's screen | the editor's screen | n/a | – |
| findings.cpp | fix=shareLanes / widen / narrowWalk / dropWalk / shareWalks / carryWalk / matchWidth / twoWay | set edge.{lw,w,sl,sr,lf,lb,…} | editor.cpp:Editor::regenNet + roadregen.cpp:RoadRegen | apply.cpp:PatchSet::applyNet ; editor.cpp:Editor::roadsCame | bake.cpp:1026 + tiles | – |
| findings.cpp | fix=allowTurns / prioritySigns / weld / joinRoad / delRoad | set node… / add sign / weld node / join / del edge | editor.cpp:Editor::regen (structure 291-327) -&gt; regenNet | apply.cpp:PatchSet::applyNetOps | bake.cpp:1026 (notBaked 58: split/join/weld baked) | – |
| findings.cpp | fix=standFree / dropPicture (2.6: a thing fixed to what is gone; a picture that is not here) | set object.on = null / object.tex = null | editor.cpp:Editor::regen -&gt; retile -&gt; apply.cpp:applyLists (the object's record without the member) – editor_validate26_test | apply.cpp:applyLists | bake.cpp listKind (tiles' lists) | – |
| findings.cpp | fix=moveApart / delThing (2.6: things in each other, a copy on its original, a model that is not here) | set object.x,z / del object | editor.cpp:Editor::regen -&gt; retile -&gt; apply.cpp:applyLists – editor_validate26_test | apply.cpp:applyLists | bake.cpp listKind (tiles' lists) | – |
| findings.cpp | fix=dropOp (2.6: an operation the applier could not place) | the operation leaves its patch (session or stored patch; no step) | editor.cpp:Editor::dropOps (the patch applied anew without it) – editor_validate26_test | patch/store.cpp (the stored patch without it) | n/a | – |
| findings.cpp | fix=smallerCorners (2.6: a junction's corners that cross) | set node.fr (both corners half) + edge.ca\|cb | editor.cpp:Editor::regen -&gt; regenNet (cutsanew.cpp:cutsWithRadii, the junction's shape anew) – editor_validate26_test | apply.cpp:PatchSet::applyNet | bake.cpp:1026 (chunks) | – |
| findings.cpp | fix=signalSplit / signalGreenWith (2.6: the lights' programme) | set signal.phases | editor.cpp:Editor::regen -&gt; applySignal -&gt; EditorHost::signalChanged (sim/signals.cpp reread) – editor_validate26_test | apply.cpp:applyNet (signals) | bake.cpp:1026 (chunks, signals) | – |
| findings.cpp | fix=delBuilding (2.6: a building in a carriageway) | del building | editor.cpp:Editor::maskBakedTiles (baked.cpp:maskBaked – triangles and outline gone) – editor_validate26_test | baked.cpp:bakedGone (tile masks) | bake.cpp (baked buildings deleted) | – |
| findings.cpp | fix=routeToRoad / routeDropPlace / lessonNoRoute / lessonMapYard (2.6: routes' and lessons' places) | content route.points / content lesson.route\|yard (del old + content anew) | content_edit.cpp:Editor::putRoute, lesson.cpp:Editor::putLesson -&gt; game_editor.cpp:contentHooks (routeextra.h, the lessons' menu) – editor_validate26_test | game_editor.cpp:contentHooks | overlay by design: bake.cpp:56,71 | – |
| findings.cpp | fix=dropAreaPicture (2.6: an area's picture that is not on the device) | area rule.tex = null (or del area: it was only the picture) | editor.cpp:Editor::regen retile -&gt; apply.cpp:applyTile (the area's picture gone) – editor_validate26_test | apply.cpp:applyTile | bake.cpp:809-815 | – |
| findings.cpp | fix=roadToSign / signToRoad / swapArrow / delPlate / turnSign / moveOut / moveStop / delThing | set edge.mf\|mb\|… / set sign.s\|yaw / set {x,z} / del thing | apply.cpp:applyLists ; applyNetOps | apply.cpp:PatchSet::applyTile / applyNet | bake.cpp:bakedTile ; 1026 | – |
| findings.cpp | fix=sinkGround | raster (heights) | editor.cpp:Editor::regen (341 retile) -&gt; apply.cpp:PatchSet::applyHeights | apply.cpp:PatchSet::applyTile (881) | bake.cpp (BAKE.md "Height and cover rasters") | – |
| findings.cpp | ed-find-fixall / ed-find-fixroad | as the single fixes | as the single fixes | as the single fixes | as the single fixes | – |
| patches.cpp | close | view | the editor's screen | the editor's screen | n/a | – |
| patches.cpp | ed-import | session | the session | the session | n/a | – |
| patches.cpp | ed-merge / ed-merge-take / ed-merge-do / ed-merge-cancel | session | the session | the session | n/a | – |
| patches.cpp | switch on/off (card) | session | editor/patches.cpp:Editor::usePatch (18) | game_editor.cpp:343 (patchStore-&gt;addTo) | n/a | – |
| patches.cpp | ed-open | session | the session | the session | n/a | – |
| patches.cpp | ed-rename (+ ok / cancel, title input) | session | the session | the session | n/a | – |
| patches.cpp | ed-export / ed-share | session | the session | the session | n/a | – |
| patches.cpp | ed-send (+ licence ask: cancel / ed-yes agree) | session ; device (licenceOk) | the session | game_editor.cpp:387, 1093 | n/a | – |
| patches.cpp | ed-report ; ed-goto (report line) | view | the editor's screen | the editor's screen | n/a | – |
| patches.cpp | ed-delete (+ ask: cancel / ed-yes) | session | the session | the session | n/a | – |
| patches.cpp | mode=download+server / download / server / ask / device | device | shell.cpp:Shell::askDone (host.saveMode ; game_editor.cpp:385) | game/settings.cpp (editorSave) | n/a | – |
| patches.cpp | ed-use-mine | device | - (read when the map is opened) | game_editor.cpp:343 | n/a | – |
| patches.cpp | author input | device | editor.cpp:1018 ; editor/patches.cpp:133 | game_editor.cpp:304 | n/a | – |
| mapsui.cpp | picture tap (choose a region / line point / tile by hand) | view (plan in memory) | the editor's screen | the editor's screen | n/a | – |
| mapsui.cpp | ed-maps-drop | view | the editor's screen | the editor's screen | n/a | – |
| mapsui.cpp | ed-maps-keep-newer / -larger / -first | view (goes into the plan file) | mapplan.cpp:181-182 | patch/mapcut.cpp:298 | n/a | – |
| mapsui.cpp | ed-maps-hand / ed-maps-line / ed-maps-line-clear / ed-maps-hand-clear | view (goes into the plan file) | mapplan.cpp:17-24, 170 | patch/mapcut.cpp:300-302, 409 | n/a | – |
| mapsui.cpp | ed-maps-combine / ed-maps-split | session (a file for the map-cut tool) | the session | patch/mapcut.cpp (run by hand with the printed command) | n/a | – |
| newmap.cpp | ed-nm-name input | device | host.changed | world/newmap.cpp:124-130 | n/a | – |
| newmap.cpp | ed-nm-start | device (startX, startZ, startYaw) | host.changed | world/newmap.cpp:124-130, 206 | n/a | – |
| newmap.cpp | ed-nm-save / ed-nm-send | session | the session | the session | n/a | – |
| newmap.cpp | data-dim=w\|d: ed-nm-less / ed-nm-more, ed-nm-middle (2.6: any size and shape, anywhere) | device (the map's record: w, d, cx, cz) + the shared map's member map | world/newmap.cpp:newMapTiles / newMapChunks / newMapIndex / newMapFar (the map's box when it is next loaded) – editor_newmap26_test | world/newmap.cpp (loader: map.json, tiles, far view) | fs_bake --new-map (the map's folder of that box) | – |
| newmap.cpp | ed-nm-merge (2.6: another player's map merged) | device (the map's box) + store: the other's patch under this map's region | editor/mapshare.cpp:mergeNewMapFile -&gt; patch store (the other's roads and things applied with this map's) – editor_newmap26_test | the device | fs_bake --new-map with the merged patches | – |
| (data) | imported model placed as a thing: object {k:"model", a, s, yaw} | add object {k:"model",a,s,yaw} | render/props.cpp:333-341 (picture) ; game.cpp:1071-1078 + patch/assets.cpp:modelShape (box collision) | apply.cpp:PatchSet::applyTile ; same readers | bake.cpp:bakedTile (569-573 objects with a, s) ; assets beside the tiles 1163-1202 | – |
| (data) | stamps / clipboard copies (clips of list kinds) | add sign\|object\|tree\|parked {clip record} | apply.cpp:applyLists (same as a single add) | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (560-590) | – |
| section.cpp | ed-sec-band (a band of the strip tapped) | view | the editor's screen | the editor's screen | n/a | – |
| section.cpp | ed-sec-addL / ed-sec-addR (open the add list) | view | the editor's screen | the editor's screen | n/a | – |
| section.cpp | ed-sec-add-walk; ed-sec-width of walk (stepper + grip); ed-sec-walks (both sides) | set edge.sl / edge.sr | editor.cpp:Editor::regenNet&gt;world.cpp:World::addEdge (swL/swR); roadregen.cpp:RoadRegen::after&gt;roadmesh.cpp:RoadMesher::edge | attach.cpp:patchChunk&gt;apply.cpp:PatchSet::applyNetOps; picture editor.cpp:Editor::roadsCame&gt;RoadRegen::adopt | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile (BAKE.md "Cross-sections") | – |
| section.cpp | ed-sec-add-verge; width of verge (stepper + grip) | set edge.xl.v / xr.v (+sl/sr) | roadregen.cpp:RoadRegen::after&gt;roadmesh.cpp:RoadMesher::edge (lay.verge, :312) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-add-cycle; width of cycle lane | set edge.xl.c=1, xl.cw (+w) | roadmesh.cpp:RoadMesher::sideMarkings (:872-882); world.cpp:World::addEdge marginL/R (:523) keeps the lanes clear; cyclists.cpp:cycleWayOf / cycleStrip (the cyclists ride its middle; cyclists_lane26_test.cpp) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-add-track; width of cycle track | set edge.xl.c=2, xl.cw (+sl/sr) | roadmesh.cpp:RoadMesher::edge (lay.track, :313); cyclists.cpp:cycleWayOf / cycleStrip (the cyclists ride it – also along a road without a pavement; cyclists_lane26_test.cpp) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-add-park (band "Parking"); width of park (stepper + grip) | set edge.xl.p=1 (PARK_LANE), xl.pw (+w) | world.cpp:World::addEdge marginL/R via xsection.cpp:sideInner (:523) – carriageway wider, lanes keep clear; roadmesh.cpp:RoadMesher::edge (asphalt) ; its cars (2.6): editor/tools/parking.cpp:stripCarsIntoTile &lt;- apply.cpp:applyLists (PatchSet::stripCars), the tiles made anew by game_editor.cpp:editorStripCars | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame ; cars: apply.cpp:applyLists (PatchSet::stripCars), game_editor.cpp:editorStripCars when the roads arrive | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | park "where": lane / half on kerb / on kerb | set edge.xl.p = 1\|3\|4 | xsection.cpp:sideLayout/sideInner/sideOuter (:27-37,:72-88) &gt; world.cpp:523 margins; roadmesh.cpp:311 (paving where the strip lies beyond the kerb) ; its cars (2.6): editor/tools/parking.cpp:stripCarsIntoTile &lt;- apply.cpp:applyLists (PatchSet::stripCars), the tiles made anew by game_editor.cpp:editorStripCars | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame ; cars: apply.cpp:applyLists (PatchSet::stripCars), game_editor.cpp:editorStripCars when the roads arrive | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | park "how": parallel / diagonal / perpendicular | set edge.xl.po = 0\|1\|2 (pw erased) | xsection.cpp:parkDepth/parkWidth (:18-22) – the strip's depth only ; its cars (2.6): editor/tools/parking.cpp:stripCarsIntoTile &lt;- apply.cpp:applyLists (PatchSet::stripCars), the tiles made anew by game_editor.cpp:editorStripCars | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame ; cars: apply.cpp:applyLists (PatchSet::stripCars), game_editor.cpp:editorStripCars when the roads arrive | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-add-strip; width of hard strip | set edge.mg (+w) | world.cpp:World::addEdge marginL/R (:523); roadmesh.cpp:RoadMesher::markings (edge lines) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-add-lane / ed-sec-morelane; ed-sec-remove of a lane | set edge.lf / lb, w, tf/tb="" (mf/mb for a new direction) | world.cpp:World::addEdge &gt; world/lanes.cpp (lanes for traffic); roadmesh.cpp:RoadMesher::edge,markings | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile | – |
| section.cpp | ed-sec-width of a lane (stepper + grip) | set edge.lw, w | world.cpp:World::addEdge (laneW) &gt; world/lanes.cpp:234-263; roadmesh.cpp:RoadMesher::edge | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile | – |
| section.cpp | kerb: raised / lowered / flush | set edge.xl.k / xr.k | world.cpp:528-529 kerbL/kerbR via xsection.cpp:kerbHeight &gt; world.cpp:World::surfaceAt (:1040-1050); roadmesh.cpp:RoadMesher::edge | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | cycle lane marking: advisory | set edge.xl.ca | roadmesh.cpp:RoadMesher::sideMarkings (:877) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | cycle lane marking: red | set edge.xl.cr | roadmesh.cpp:RoadMesher::sideMarkings (:875) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | cycle track surface: paving stones | set edge.xl.cs | roadmesh.cpp:RoadMesher::edge (:313) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | verge: paved | set edge.xl.vp | roadmesh.cpp:RoadMesher::edge (:312) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | verge: trees | set edge.xl.vt | apply.cpp:PatchSet::applyNetOps (netBase) -&gt; game_editor.cpp:editorStreetThings -&gt; apply.cpp:PatchSet::applyLists -&gt; streetthings.cpp:streetThingsIntoTile &gt; roadside.cpp:vergeTreesOf (a young tree every 10 m; the map's own of a verge that has none any more go) -&gt; render/props.cpp (drawn), game.cpp (trunks collide) | apply.cpp:PatchSet::applyNet + applyLists (streetThings) | bake.cpp:BakeWorld::open (streetThings) &gt; bakedTile (the tile's trees); editor_street_things_test.cpp | – |
| section.cpp | median holds: grass / paved | set edge.md (bits 1, 16) | roadregen.cpp:RoadRegen::after (:283-285) &gt; worldgen/median.cpp:medianOf (:63-64 ground material) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | median holds: hedge | set edge.md (bit 4) | roadregen.cpp:RoadRegen::after &gt; worldgen/median.cpp:medianOf (the hedge into the structures and walls made anew) &gt; RoadRegen::apply (overlay "struct", the tile's own masked: furnitureMasked / hedgeMasked; walls -&gt; game_editor.cpp roadWalls -&gt; the collider; the tile's own line out: game.cpp) | editor.cpp:Editor::roadsCame &gt; roadregen.cpp:RoadRegen::after (the same) | bake.cpp:bakedTile (the struct overlay as drawn; collSeg without the old line, with the new: RoadRegen::furnitureWallsOf); editor_street_things_test.cpp | – |
| section.cpp | median holds: trees | set edge.md (bit 8) | game_editor.cpp:editorStreetThings -&gt; apply.cpp:PatchSet::applyLists -&gt; streetthings.cpp:streetThingsIntoTile &gt; worldgen/median.cpp:medianOf (trees every 12 m; the map's own in a median that has none any more go) -&gt; render/props.cpp, game.cpp | apply.cpp:PatchSet::applyNet + applyLists (streetThings) | bake.cpp:BakeWorld::open (streetThings) &gt; bakedTile (trees); editor_street_things_test.cpp | – |
| section.cpp | lane: bus lane | set edge.bl (bit 1 / 2); add/set sign {s:[245…]} | world/lanes.cpp:257,281 lane-&gt;bus &gt; sim/traffic.cpp:207,226 (cars keep off), sim/rules.cpp:492 (player fault "busLane"); streetpaint.cpp:busLanePaint | apply.cpp:PatchSet::applyNetOps + applyLists; Editor::roadsCame | bake.cpp:notBaked(netKind, listKind)&gt;chunks + bakedTile | – |
| section.cpp | bus lane also: taxis | set edge.bl (bit 4 BL_TAXI) | editor/tools/buslane.cpp:busLanePlates (:31) – the plate 1026-30; traffic.cpp:Traffic::taxiShare / nextFor / spawn (the traffic's taxis – ivory, a roof sign: render/actors.cpp:taxiSign – drive along such a lane); rules.cpp:RuleMonitor::trackLane (a taxi taken over – game_trips.cpp:takeOverCar – has no bus-lane fault there; taxi_buslane26_test.cpp) | apply.cpp:PatchSet::applyLists (the sign); world.cpp:World::addEdge (busLanes) | bake.cpp:notBaked(netKind, listKind) | – |
| section.cpp | bus lane also: cyclists | set edge.bl (bit 8) | sim/cyclists.cpp:67; buslane.cpp:32 (plate 1022-10) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind) | – |
| section.cpp | bus lane: red | set edge.bl (bit 16) | worldgen/streetpaint.cpp:busLanePaint (:404) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | bus lane holds: always / Mon–Fri 7–9, 16–19 h / Mon–Sat 6–20 h | set edge.bl (bit 32 BL_PEAK / 64 BL_DAY); set sign {s:[245, …, 1042-33:&lt;times&gt;]} | world/types.h:busLaneTimes -&gt; sim/traffic.cpp:Traffic::busLaneNow (by the game's clock, game.cpp:clockMs: outside its times cars drive and come into being in it – chooseNext, spawn) ; sim/rules.cpp (no busLane fault outside its times); buslane.cpp:busLanePlates (the panel 1042-33) – editor_buslane26_test | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;chunks | – |
| section.cpp | ed-sec-arrow1/2/4 (a lane's arrows) | set edge.tf / tb | world.cpp:545-546 &gt; world/lanes.cpp:440 parseTurns (which lane goes where); roadmesh.cpp:RoadMesher::arrows | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile | – |
| section.cpp | ed-sec-centre0/1/2 (centre line none / dashed / solid) | set edge.f&64, f&32 | roadmesh.cpp:RoadMesher::markings (:671,:729); sim/pastblock.cpp:306 (solid), sim/rules.cpp:271 | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile | – |
| section.cpp | ed-sec-edgeline0/1/2 (edge line yes / no / as usual) | set edge.xl.el / xr.el | roadmesh.cpp:RoadMesher::markings (:781-782 edgeLineOn) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-remove (walk, verge, cycle, track, park, strip) | set edge.sl/sr, xl.v/vp/vt, xl.c/cw/ca/cr/cs, xl.p/po/pw/pm/pq/pt, mg = none | as the band's own row (roadmesh.cpp:RoadMesher::edge, world.cpp:523) | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-merge (median: merge the carriageways) | del edge, geom edge, set edge {lf,lb,w,md…}, weld/join node | roadnet_edit.cpp:Editor::regenWide &gt; netops.cpp:PatchSet::applyStructure | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) (BAKE.md "structure") | – |
| section.cpp | ed-sec-presets (open the list) | view | the editor's screen | the editor's screen | n/a | – |
| section.cpp | ed-sec-preset-town/cycle/rural/twoEach/motorway/living/pedestrian/track/busLanes/busStreet | set edge.lf,lb,w,lw,mg,sl,sr,bl,xl.*,xr.*,f&64,f&128,f&32,f&8192,s,z,mf,mb,no&2,no&64 | world.cpp:World::addEdge (:523-546); world/lanes.cpp:789-791 (no&); roadmesh.cpp:RoadMesher::edge,markings | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;chunks + bakedTile | – |
| section.cpp | ed-sec-preset-parking; ed-sec-preset-oneWay | set edge.lf,lb,w,lw,sl,sr, xl.p=1 / xr.p=1 | as the band "Parking": world.cpp:523 margins, asphalt ; its cars (2.6): editor/tools/parking.cpp:stripCarsIntoTile &lt;- apply.cpp:applyLists (PatchSet::stripCars), the tiles made anew by game_editor.cpp:editorStripCars | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame ; cars: apply.cpp:applyLists (PatchSet::stripCars), game_editor.cpp:editorStripCars when the roads arrive | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-preset-twoPlusOne | split edge; set edge.lf,lb,w,lw,mg,f&32,f&64,f&128,f&8192,s | sim/traffic.cpp:1062,1354 (EF_PASSING); roadmesh.cpp:728,812 | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) | – |
| section.cpp | ed-sec-nowalk (left / right / both) | set edge.sl/sr=…, xl.v/vp/vt, track c/cw…, p on kerb = none | roadmesh.cpp:RoadMesher::edge; world.cpp:World::addEdge | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-trimA / ed-sec-trimB (pavement only up to the junction) | split edge; set edge.sl=0, sr=0 on the part | roadnet_edit.cpp:Editor::regenWide; roadmesh.cpp:RoadMesher::edge | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) | – |
| section.cpp | ed-sec-swap; ed-sec-mirrorL / ed-sec-mirrorR; ed-sec-paste | set edge.sl,sr,xl.*,xr.* (paste: the whole section) | as the members' own rows | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| section.cpp | ed-sec-copy | view (the panel's clipboard) | the editor's screen | the editor's screen | n/a | – |
| section.cpp | ed-sec-whole / ed-sec-stretch; ed-sec-from / ed-sec-to steppers | view (the next change then: split edge + set on the part) | the editor's screen | the editor's screen | n/a | – |
| junction.cpp | ed-jn-move | set node.x, z | roadnet_edit.cpp:Editor::regenWide (netops.cpp:NetEdit::move) | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) (BAKE.md "moved junctions") | – |
| junction.cpp | ed-jn-ctl-signs / -rbl / -lights | set node.arms[].r/group, node.t, node.sc; add signal {…}; add/set/del sign | world.cpp:World::completeNode (:584-631) &gt; world/lanes.cpp priorities; game signalChanged (editor.cpp:640) | apply.cpp:PatchSet::applyNetOps (netops.cpp:922 add signal) | bake.cpp:notBaked(netKind)&gt;chunks | – |
| junction.cpp | ed-jn-ctl-roundabout | split/add/del edge, set node (a ring of roads); area {cover: grass} (its central island – 2.6 lane n, editor_roundabout26_test) | roadnet_edit.cpp:Editor::regenWide | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) | – |
| junction.cpp | ed-jn-unroundabout (a roundabout taken away) | weld node (the ring's junctions into one; the ring's roads go), set node.x, z (to the ring's middle), del/set sign (215), del area (the island) | turns_edit.cpp:Editor::removeRoundabout -&gt; roadnet_edit.cpp:Editor::regenWide (netops.cpp:NetEdit::weld, NetEdit::move, rolesOf) – editor_roundabout26_test | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind)&gt;chunks | – |
| junction.cpp | ed-jn-ring1 / ed-jn-ring2 / ed-jn-splitters (the ring a roundabout is made with: lanes, splitter islands – 2.6.x roads) | with ed-jn-ctl-roundabout: add edge {lf: 2, w: 8} (the ring); split + add edge ×2 (one-way halves from the fork), area {cover: grass} (the island), add sign 222 – removeRoundabout welds the forks with the ring | turns_edit.cpp:Editor::makeRoundabout(lanes, splitters) -&gt; roadnet_edit.cpp:Editor::regenWide (lanes.cpp: the ring's two lanes, the halves) – editor_roads26x_test | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind)&gt;chunks | – |
| junction.cpp | ed-jn-programme | view (selects the lights) | the editor's screen | the editor's screen | n/a | – |
| junction.cpp | ed-jn-tab-roles/turns/lanes/corners/crossings | view | the editor's screen | the editor's screen | n/a | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-role&lt;r&gt; (priority / give way / stop / right before left) | set node.arms[].r (+ node.t); add/set/del sign | world.cpp:World::completeNode (arm role) &gt; world/lanes.cpp, sim/rules.cpp:536 (stopSign) | apply.cpp:PatchSet::applyNetOps + applyLists | bake.cpp:notBaked(netKind, listKind) | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-line stepper | set node.arms[].sl | world.cpp:631 arm-&gt;stopRec &gt; stopS; sim/rules.cpp:573-588; roadmesh.cpp:RoadMesher::junction/markings | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind) | – |
| junction.cpp | arm=&lt;i&gt; to=&lt;j&gt; ed-jn-exit (turn allowed / banned) | set edge.bn | world.cpp:579-580 banned_ &gt; world/lanes.cpp:413, sim/rules.cpp:654 (turnBan) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;chunks | – |
| junction.cpp | corner=&lt;i&gt; ed-jn-corner stepper | set node.fr; set edge.ca / cb | netops.cpp:NetEdit::keepSet (:727-740); roadmesh.cpp:RoadMesher::junction | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-cut stepper | set edge.ca / cb | world.cpp:542-543 cutA/cutB; roadmesh.cpp:RoadMesher::junction | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-xing0/1/2 (none / unmarked / zebra) | set edge.x | world.cpp:556 xings; roadmesh.cpp:RoadMesher::crossingsOf | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-xingw stepper | set edge.x[].w | roadmesh.cpp:RoadMesher::crossingsOf; worldgen/parking.cpp:45 | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | arm=&lt;i&gt; ed-jn-mouth | set edge.mk | world.cpp:549; world/roadfeatures.h:136; streetpaint.cpp:mouthBands (:283) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | ed-jn-usualOn / ed-jn-usualOff | set edge.tf / tb (every approach) | world/lanes.cpp:440; roadmesh.cpp:RoadMesher::arrows | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind) | – |
| junction.cpp | arm=&lt;i&gt; lane=&lt;k&gt; ed-jn-turn1/2/4 | set edge.tf / tb | world/lanes.cpp:440; roadmesh.cpp:RoadMesher::arrows | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind) | – |
| junction.cpp | ed-road-junctionA / ed-road-junctionB | view | the editor's screen | the editor's screen | n/a | – |
| junction.cpp | ed-along-add-zebra / -crossing; kind=zebra\|crossing move ±2 m, drag, delete | set edge.x | world.cpp:556; roadmesh.cpp:RoadMesher::crossingsOf | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | ed-along-add-hump / -table / -cushion; move, drag, delete | set edge.cm | world.cpp:548 calm &gt; world.cpp:1038 calmLift (the surface driven on); roadmesh.cpp:239,634; streetpaint.cpp:tableTeeth | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | ed-along-add-buildout; move, drag, delete | set edge.bo | world.cpp:564 narrowingsOf &gt; sim/narrowings.cpp (kerb segments, the beacon's disc :210); streetpaint.cpp:buildOuts (ground; shrub and beacon: the structures made anew – roadregen.cpp:RoadRegen::apply overlay "struct", the tile's own on the carriageway masked: furnitureMasked; the tree: streetthings.cpp:streetThingsIntoTile) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile (ground, struct, trees as drawn); editor_street_things_test.cpp | – |
| junction.cpp | ed-along-add-text; move, drag, delete; ed-along-words input, usual words, ed-along-turn | set edge.rt | world.cpp:567 roadTexts &gt; streetpaint.cpp:texts (:361) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | ed-along-add-zigzag; move, delete; ed-along-len stepper | set edge.zs | world.cpp:566 zigzagRuns &gt; streetpaint.cpp:zigzags (:341); rules.cpp:RuleMonitor::zigzagAt (standing at that kerb for more than 6 s: the fault "zigzag", violations.cpp); worldgen/parking.cpp:carsOf (no parked car on it; zigzag_rule26_test.cpp) | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| junction.cpp | ed-along-add-driveway; move, delete; ed-along-len stepper | set edge.xl.dw / xr.dw | world.cpp:1043 drivewayFactor (the kerb driven over); roadmesh.cpp:254-257,297 | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| roadnet.cpp | ed-road-line (begin), points tapped / dragged, ed-road-point-remove, ed-road-shiftL / ed-road-shiftR, ed-tool-cancel | view (the line in hand until "Finish") | the editor's screen | the editor's screen | n/a | – |
| roadnet.cpp | ed-tool-finish (reshape) | geom edge | roadnet_edit.cpp:Editor::regenWide (netops.cpp:NetEdit::geom) | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure | bake.cpp:notBaked(netKind) (BAKE.md "centre lines") | – |
| roadnet.cpp | a kerb dragged, then ed-tool-finish | geom edge; set edge.w, lw | Editor::regenWide; roadmesh.cpp:RoadMesher::edge | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind) | – |
| roadnet.cpp | ed-road-opts (fold), ed-road-kinds choice, points tapped, ed-tool-back (undo point), ed-tool-cancel | view (the kind and points of the road being drawn) | the editor's screen | the editor's screen | n/a | – |
| roadnet.cpp | ed-tool-finish (new road) | add edge {p, c, lf, lb, w, lw, sl, sr, mf, mb, z, s, no, f, a, b…}; split edge; set edge.ca/cb; add sign (newroad_edit.cpp:signNewRoads) | roadnet_edit.cpp:Editor::regenWide &gt; netops.cpp:NetEdit::add | apply.cpp:PatchSet::applyNetOps&gt;netops.cpp:applyStructure (:952-975) | bake.cpp:notBaked(netKind) (BAKE.md "new and deleted roads") | – |
| roadnet.cpp | ed-road-split | split edge {s} | Editor::regenWide (netops.cpp:NetEdit::split) | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked ("split" :59) | – |
| roadnet.cpp | ed-road-joinA / ed-road-joinB | join node | Editor::regenWide (netops.cpp:NetEdit::join) | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked ("join" :59) | – |
| roadnet.cpp | ed-road-weldA / ed-road-weldB | weld node {into} | Editor::regenWide (netops.cpp:NetEdit::weld) | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked ("weld" :59) | – |
| roadnet.cpp | ed-road-merge | del edge, geom edge, set edge, weld/join node | Editor::regenWide | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| roadnet.cpp | ed-road-delete | del edge | Editor::regenWide (netops.cpp:NetEdit::del) | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-road-lanes-2/3/4 (a new motorway's lanes each way) | view (a choice of the road being drawn – then add edge lf/lb/w) | the editor's screen | the editor's screen | n/a | – |
| structure.cpp | ed-road-crossing-join / -over / -under | view (a choice of the road being drawn – then split/add edge, f&1 / f&2, ly, heights) | the editor's screen | the editor's screen | n/a | – |
| structure.cpp | ed-structure-interchange | add edge (ramps), split edge, set node | roadnet_edit.cpp:Editor::regenWide | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-interchange-half / ed-structure-interchange-clover (2.6.x roads: a half cloverleaf, a cloverleaf) | add edge (the diamond's slip roads and the loops, 40 km/h), split edge (carriageways, the road crossed), add sign (330.1) | interchange.cpp:planInterchange(shape) loopLine / linesCross -&gt; Editor::makeInterchange(x, z, shape) -&gt; roadnet_edit.cpp:roadLine, emitCuts -&gt; Editor::regenWide (lanes.cpp: the loops in the lane graph) – editor_interchange_shapes_test | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-make-bridge / ed-structure-make-tunnel | split edge; set edge.f&1 / f&2, ly; geom edge (heights); set node.y | Editor::regenWide; roadregen.cpp:RoadRegen::after (:286-310 bridges_, worldgen/tunnel.h tunnelOf, walls :359) | apply.cpp:PatchSet::applyNetOps&gt;applyStructure; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile (struct) | – |
| structure.cpp | ed-structure-deck stepper | geom edge (heights); set node.y; geom of the roads beyond | Editor::regenWide; RoadRegen::after | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-deckdrag (2.6.x maps: the deck / the tube's road taken in the picture, pulled up or down – shell.cpp ShellHost::rayDrag) | geom edge (heights); set node.y; geom of the roads beyond (Editor::liftStructure by the lift, one step) | deckdrag.cpp:deckDragged &gt; Editor::liftStructure &gt; Editor::regenWide; RoadRegen::after – editor_deckdrag_test | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-ramps stepper | geom edge (the roads beyond); Editor::rampMetres (kept in the editor only) | Editor::regenWide | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-fix | geom edge; set node.y | Editor::regenWide | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| structure.cpp | ed-structure-remove | geom edge; set node.y; set edge.f&1 / f&2 = 0, ly = 0 | Editor::regenWide; RoadRegen::after | apply.cpp:PatchSet::applyNetOps&gt;applyStructure | bake.cpp:notBaked(netKind) | – |
| signs.cpp | act=signsAlong (ed-road-signs-select, a road's sheet: the signs along the selected roads) | view (a selection) | n/a | n/a | n/a | – |
| signs.cpp | act=roadSigns | add sign {x,y,z,yaw,h,s}; set sign.s | editor.cpp:Editor::regen (tile lists) &gt; apply.cpp:PatchSet::applyLists &gt; render/signs.cpp | apply.cpp:PatchSet::applyLists | bake.cpp:notBaked(listKind)&gt;bakedTile (tile lists) | – |
| signs.cpp | ed-plate-card (replace), ed-plate-add, up / down, remove; side=front\|back | set sign.s (front) / sign.b (back) | apply.cpp:PatchSet::applyLists (Signs::put) &gt; render/signs.cpp:597,624-627 | apply.cpp:PatchSet::applyLists | bake.cpp:notBaked(listKind)&gt;bakedTile | – |
| signs.cpp | key=b (two-sided) | set sign.b | render/signs.cpp:624-627 | apply.cpp:PatchSet::applyLists | bake.cpp:notBaked(listKind)&gt;bakedTile | – |
| signs.cpp | ed-rule-apply | set edge.mf / mb / z / ac / f (urban bit) / lf,lb (one way) | editor.cpp:Editor::regenNet &gt; world.cpp:530-538 | apply.cpp:PatchSet::applyNetOps | bake.cpp:notBaked(netKind)&gt;chunks | – |
| signs.cpp | catalogue: search field, group=&lt;id&gt; chips, code=&lt;code&gt; tiles, value chips / two text fields / OK, close | view (until a code is taken: then set sign.s / b as above) | the editor's screen | the editor's screen | n/a | – |
| pattern.cpp | act=stampKeep; name field; cancel | view | the editor's screen | the editor's screen | n/a | – |
| pattern.cpp | act=stampSave; act=stampDelete | device (localStorage, the stamps) | the device | the device | n/a | – |
| pattern.cpp | act=stampPut; kind=stamp (tile of the add grid) | view (the stamp in hand; put down: add &lt;kind&gt; {…} per clip) | the editor's screen | the editor's screen | n/a | – |
| pattern.cpp | key=mirror act=mirror / act=mirrorCopy | set &lt;thing&gt;.x, z, y, yaw (move) or add &lt;kind&gt; {…} (copy); buildings: their own change | editor.cpp:Editor::regen &gt; apply.cpp:PatchSet::applyLists | apply.cpp:PatchSet::applyLists | bake.cpp:notBaked(listKind)&gt;bakedTile | – |
| pattern.cpp | act=facadeCopy | set building {facade members: shop, details …} | (buildings' slice: editor/tools/building.cpp remake) | (buildings' slice) | bake.cpp:notBaked "building" (:68) | – |
| pattern.cpp | act=sectionCopy | set edge.lf,lb,w,lw,mg,md,bl,sl,sr,xl.*,xr.* (the selected road's section onto the others) | as section.cpp's rows | apply.cpp:PatchSet::applyNetOps; Editor::roadsCame | bake.cpp:notBaked(netKind)&gt;bakedTile | – |
| (data) | park: ed-choice "Marked with lines" (pm); ed-n26-park-share stepper (pq: share of cars, as usual / 0–100 %); ed-n26-park-trees stepper (pt: a tree bulb every n m) | set edge.xl.pm / xr.pm, xl.pq, xl.pt | tools/section.cpp:setBandOption &gt; roadmesh.cpp:RoadMesher::sideMarkings (:885-918, the bays' lines); worldgen/parking.cpp:carsOf (pq) via tools/parking.cpp:stripCarsIntoTile; roadside.cpp:treeBulbsOf (pt: the beds – roadregen.cpp:RoadRegen::after; the trees – streetthings.cpp:streetThingsIntoTile) | apply.cpp:PatchSet::applyNetOps (setMembers generic); Editor::roadsCame; applyLists (stripCars, streetThings) | bake.cpp:notBaked(netKind)&gt;bakedTile (mark, ground; cars and trees: bake.cpp:BakeWorld::open stripCars / streetThings); editor_street_things_test.cpp | – |
| collision.cpp | kind=collider:box\|collider:cyl (Add grid) + tap | add collider {x,y,z,yaw,shape,w,l,h} | game/game.cpp:1069 shapePrims -&gt; sim/collision.cpp SceneryCollider::add; traffic+people game.cpp:1082 shapeBlocks -&gt; sim/roadevents.cpp:1086 (tile retiled by editor.cpp:373-377 regen) ; height: game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | patch/apply.cpp:772-776 applyLists -&gt; game/game.cpp:1069 onTile | rest patch only: bake.cpp:63 notBaked "tile format has no record" | – |
| collision.cpp | data-shape=box\|cyl (key=shape) | set collider.shape | tools/collision.cpp:152 shapePrims (cyl -&gt; disc, box -&gt; 4 walls) via game.cpp:1069 | patch/apply.cpp:785-799 -&gt; game.cpp:1069 | rest patch (bake.cpp:63) | – |
| collision.cpp | key=w, key=l | set collider.w, collider.l | tools/collision.cpp:153,157 shapePrims; :173-174 shapeBlocks | patch/apply.cpp:785-799 -&gt; game.cpp:1069 | rest patch (bake.cpp:63) | – |
| collision.cpp | input.ed-num of key=w / l / h / up (a typed size); a corner of the selected box or a post's rim pulled (CollisionUi::dragged) | set collider.w, l, h, up (pulled: w, l, x, z) | as key=w, key=l: tools/collision.cpp:shapePrims, shapeTall via game.cpp:Game::onTile – editor_collision_shape26_test | patch/apply.cpp:785-799 -&gt; game.cpp:1069 | rest patch (bake.cpp:63) | – |
| collision.cpp | key=h | set collider.h | game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) – the shape stands from its foot to its foot + h: tests/editor_collision_edit_test.cpp, game_collision_height_test.cpp | apply.cpp:shapeFrom -&gt; game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | rest patch (bake.cpp:63) | – |
| collision.cpp | key=up ("Foot above the ground") | set collider.up | game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) – the shape stands from its foot to its foot + h: tests/editor_collision_edit_test.cpp, game_collision_height_test.cpp | apply.cpp:shapeFrom -&gt; game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | rest patch (bake.cpp:63) | – |
| collision.cpp | act=collMore ("Another shape for it") | add collider {… of} beside the one in hand | editor/tools/collision.cpp:addShapeBeside -&gt; game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | apply.cpp:shapeFrom -&gt; game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | rest patch (bake.cpp:63) | – |
| collision.cpp | (a thing's sheet) ed-coll-is: how it collides – the shape's picture and size | view | editor/tools/collision.cpp:collisionOf -&gt; ui/editor/collision.cpp:CollisionUi::extra | n/a | n/a | – |
| collision.cpp | key=yaw (turn left/right 15 deg) | set collider.yaw | tools/collision.cpp:157 boxCorners in shapePrims; :170 shapeBlocks | patch/apply.cpp:785-799 -&gt; game.cpp:1069 | rest patch (bake.cpp:63) | – |
| collision.cpp | act=collMove + tap | set collider.x,z (other tile: del + add collider) | game.cpp:1069 shapePrims | patch/apply.cpp:785-799 | rest patch (bake.cpp:63) | – |
| collision.cpp | act=collDelete | del collider | game.cpp:1069 (shape gone after retile) | patch/apply.cpp:785 | rest patch (bake.cpp:63) | – |
| collision.cpp | act=collCancel | view | the editor's screen | the editor's screen | n/a | – |
| collision.cpp | act=collSwitch, key=col (wall tick), act=collAllOn\|collAllOff | set sign\|object\|tree\|parked\|building\|wall .col | game/game.cpp:1015 (sign),1018+1075 (object, model box),1038 (tree),1048-1058 (parked),1066 wallsWithCollision (wall); tools/baked.cpp:446-480 bakedRings (building) | patch/apply.cpp:728-741, 811-815 -&gt; same readers | building: baked (bake.cpp:64-67); others rest patch (bake.cpp:68-69, 826-838) | – |
| collision.cpp | act=collEdit ("Edit collision"; was "Put a box round it") | set &lt;thing&gt;.col 0 + add collider {x,z,yaw,shape,w,l,h,of} – one step | editor/tools/collision.cpp:editCollision (shapeRound: a model's bounds by patch/assets.cpp:modelShape) -&gt; game.cpp:Game::onTile -&gt; editor/tools/collision.cpp:shapeTall -&gt; sim/collision.cpp:SceneryCollider (tallWalls, tallPosts: clearOf) | patch/apply.cpp:772-776 | rest patch (bake.cpp:63) | – |
| collision.cpp | (layer "collision" outlines, tap picks shape/wall) | view | editor/tools/collision.cpp:collisionNear (2.6: the boxes of imported models too) -&gt; ui/editor/collision.cpp:CollisionUi::outlines | the editor's screen | n/a | – |
| assets.cpp | act=tab-mine\|tab-patch\|tab-polyhaven, act=modeOff, act=stamps, act=addModel, act=sourcePage, act=ph-open | view | the editor's screen | the editor's screen | n/a | – |
| assets.cpp | act=import | device (pending import) | the device | the device | n/a | – |
| assets.cpp | key=name | device (asset meta.name; listed in patch assets[] by patch/assets.cpp:37 listAssets) | ui/assets.cpp:card title | the device | n/a | – |
| assets.cpp | key=tile (import sheet) | device (asset meta.tile) | tools/asset_place.cpp:setBuildingPicture (default tm when put on a building) | the device | n/a | – |
| assets.cpp | act=lic-cc0\|lic-ccby\|lic-ccbysa\|lic-own\|lic-notfree, key=author, key=source, act=licence, act=saveLicence | device (asset licence {spdx,own,author,source}) | world/assets.cpp:39 licenceProblem -&gt; patch/assets.cpp:46 listAssets ("in": asset:&lt;id&gt; only if free) | patch/assets.cpp:79 takeAssets | bake.cpp:777-806 buildingHeld (asset not carried -&gt; building stays in rest) | – |
| assets.cpp | act=keep, act=importCancel, act=dismiss | device (asset library) | the device | the device | n/a | – |
| assets.cpp | act=delete | device | the device | the device | n/a | – |
| assets.cpp | act=ph-models\|ph-textures, act=ph-find, act=ph-word, act=ph-import | device (pending import) | the device | the device | n/a | – |
| assets.cpp | act=place + tap | add object {k:model,a,yaw,(s),x,y,z} | render/props.cpp:334-343 (AssetModels::instance assetmodels.cpp; its normal / roughness / occlusion maps: render/skinmat.cpp via assetmodels.cpp build); collision game/game.cpp:1072-1077 modelShape; traffic and people go round it: game.cpp roadEvents-&gt;placed (shapeBlocks of the models' boxes) | patch/apply.cpp:638 applyLists -&gt; same | bake.cpp:531 bakedTile (list kind, :51,78) + assets :1163-1202 | – |
| assets.cpp | act=placeTurn | add object.yaw | render/props.cpp:339; patch/assets.cpp:118 modelShape | patch/apply.cpp:638 | bake.cpp:531 | – |
| assets.cpp | act=placeCancel | view | the editor's screen | the editor's screen | n/a | – |
| assets.cpp | act=useModel, act=otherModel, act=replaceModels (then card) | set object.a | render/props.cpp:271,315 (own shape skipped),334 (model drawn); game.cpp:1075 | patch/apply.cpp:638 applyLists | bake.cpp:531 + :1163-1202 | – |
| assets.cpp | act=ownShape | set object.a = null | render/props.cpp:271,315 | patch/apply.cpp:638 | bake.cpp:531 | – |
| assets.cpp | key=s (act=smaller\|larger) | set object.s | render/props.cpp:336-340; patch/assets.cpp:115 modelShape | patch/apply.cpp:638 | bake.cpp:531 | – |
| assets.cpp | act=on-walls\|on-roof, act=pick-walls\|pick-roof (key=wt, key=rt) | set building.wt / building.rt (+tm) | tools/building.cpp:903-926 addSkins, :971 overlayRemade -&gt; render/tiles_patch.cpp:316 skin (assetmodels.cpp:161) | tools/baked.cpp maskBaked via game/game.cpp:1089 | bake.cpp:688 (skin_*), :777-806 | – |
| assets.cpp | act=off-walls\|off-roof | set building.wt / rt = null | tools/building.cpp:971 | game.cpp:1089 maskBaked | bake.cpp:688 | – |
| assets.cpp | key=tm | set building.tm | tools/building.cpp:925-926 (uv / tm) | game.cpp:1089 maskBaked | bake.cpp:688 | – |
| (data) | imported model's normal / metallic-roughness / AO maps; a picture's normal and ARM maps (asset meta nor, arm) | device + patch section asset:&lt;id&gt; (a model's maps in its .glb; a picture's as assets of their own, named by assetsNamed) | render/skinmat.cpp (Phong with a shader patch: normal map, roughness / metalness, occlusion) via render/assetmodels.cpp build / skin / retex – where the detailed materials are on | same (assets from the device or the patch) | bake.cpp:1163-1202 (bytes copied; the skins' material is assetmodels.cpp skin) | – |
| building.cpp | act=moveBuilding (drag) | set building.p (map's building: whole record) | tools/building.cpp:934 overlayRemade &lt;- tools/baked.cpp:330 maskBaked; collision tools/baked.cpp:446 bakedRings | game/game.cpp:1089 editorBakedTile, :1096 editorBakedRings | bake.cpp:67 + :531 bakedTile | – |
| building.cpp | act=corner (+drag) | set building.p | tools/building.cpp:608 makeBuilding | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=turn | set building.p | tools/building.cpp:608 makeBuilding | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=length, act=width | set building.p | tools/building.cpp:608 makeBuilding | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=storeys, act=height | set building.h | tools/building.cpp:621 (o.wall), :672 wallLayout | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=roofForm (data-form) | set building.roof (+r, dir) | tools/building.cpp:622-623, :639 -&gt; tools/building_roof.cpp:422 raiseBuilding | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=ridge | set building.r | tools/building.cpp:622 (o.ridge) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=ridgeTurn | set building.dir | tools/building.cpp:630 (o.ridgeAxis) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=overhang | set building.ov | tools/building.cpp:639 raiseBuilding(…, spec.ov) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=roofStyle | set building.rs | tools/building.cpp:629 (o.roofStyle) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=roofColour | set building.rc | tools/building.cpp:628 (o.roofCol) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=wallStyle | set building.st | tools/building.cpp:626 (o.style) | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=wallColour | set building.wc | tools/building.cpp:627 (o.wallCol), :673 | game.cpp:1089 | bake.cpp:531 | – |
| building.cpp | act=windows (auto \| by rule), act=winWidth\|winHeight\|winSill\|winGap | set building.win[4] (null = shader's grid) | tools/building.cpp:350-352 wallLayout -&gt; :673 emitWallDetail (spec.detailed() :658) | game.cpp:1089 | bake.cpp:531 (fdet) | – |
| building.cpp | act=door, act=balcony, act=shop (arm, then tap a wall) | set building.door[4] / balc[4] / shop[4] | tools/building.cpp:301, 318, 337 wallLayout | game.cpp:1089 | bake.cpp:531 (fdet) | – |
| building.cpp | act=doorWidth\|doorHeight, act=steps, act=doorRemove | set building.door[2,3], building.steps, door=null | tools/building.cpp:285-301 wallLayout, :675-694 steps' slabs | game.cpp:1089 | bake.cpp:531 (fdet) | – |
| building.cpp | act=balcWidth\|balcDepth, act=balcRemove | set building.balc[2,3], balc=null | tools/building.cpp:320-337 wallLayout | game.cpp:1089 | bake.cpp:531 (fdet) | – |
| building.cpp | act=shopWidth\|shopHeight, act=shopRemove | set building.shop[2,3], shop=null | tools/building.cpp:303-318 wallLayout | game.cpp:1089 | bake.cpp:531 (fdet) | – |
| facade.cpp | act=wallPrev\|wallNext, act=wallTap, act=wallScroll, act=wallZoom, act=wallBrush (data-brush) | view | the editor's screen | the editor's screen | n/a | – |
| facade.cpp | data-wall (tap on the wall drawing, by brush window\|door\|balcony\|shop\|erase) | set building.fw.&lt;wall&gt;{one,doors,balc,shops} | tools/building.cpp:302,319,339,341-349 wallLayout -&gt; :673 emitWallDetail | game.cpp:1089 maskBaked | bake.cpp:531 (fdet) | – |
| facade.cpp | act=wallCols | set building.fw.&lt;wall&gt;.cols | tools/building.cpp:355-360 wallLayout | game.cpp:1089 | bake.cpp:531 | – |
| facade.cpp | act=wallFirst, act=wallLast | set building.fw.&lt;wall&gt;.rows [from,to] | tools/building.cpp:361 wallLayout | game.cpp:1089 | bake.cpp:531 | – |
| facade.cpp | act=wallWinWidth\|wallWinHeight\|wallWinSill | set building.fw.&lt;wall&gt;.win[4] | tools/building.cpp:350 wallLayout | game.cpp:1089 | bake.cpp:531 | – |
| facade.cpp | act=wallSteps | set building.fw.&lt;wall&gt;.doors[][3] / building.steps | tools/building.cpp:285-302 wallLayout, :675 | game.cpp:1089 | bake.cpp:531 | – |
| facade.cpp | act=wallClear | set building.fw.&lt;wall&gt; = null | tools/building.cpp:270 wallLayout | game.cpp:1089 | bake.cpp:531 | – |
| ground.cpp | ed-park-kind, ed-park-angle (panel "Parking": presets for the next area) | view | the editor's screen | the editor's screen | n/a | – |
| ground.cpp | ed-park-new (+corners, finish) | area rule.parking{kind,angle} | cars: editor.cpp:401-448 regen -&gt; render/tiles_patch.cpp:18 retile -&gt; patch/apply.cpp:877-884 applyTile -&gt; patch/parking.cpp parkingIntoTile -&gt; render/parked.cpp:106; lines: tools/parking.cpp paintParking &lt;- tools/baked.cpp:443 maskBaked; asphalt: apply.cpp:913 ; 2.6: rows fitted to the outline (patch/parking.cpp:parkingBays), a field no bay fits in says so (ground.cpp:areaInspector); drawn: tests/editor_parking_drawn_test.cpp, game_parking_drawn_test.cpp | render/tiles.cpp:175 patchTile -&gt; apply.cpp:877-884; game/game.cpp:1089 -&gt; paintParking | bake.cpp:809-810 (parking baked), :583 cars, :145 pmark -&gt; mark | – |
| ground.cpp | ed-park-bay (+tap) | area rule.parking{kind,angle:0,one:true} | patch/parking.cpp parkingBays (one-bay branch @HEAD:98-110) -&gt; as above | as above | bake.cpp:809-810 | – |
| ground.cpp | ed-park-kind (area inspector) | area rule.parking.kind | patch/parking.cpp parkingBays (kind, sizes), parkingIntoTile signs 314+1044-10/1010-57; tools/parking.cpp bayPaint wheelchair/BUS | as ed-park-new | bake.cpp:809-810 | – |
| ground.cpp | ed-park-angle (area inspector), ed-park-try-along (uncommitted) | area rule.parking.angle | patch/parking.cpp parkingBays (@HEAD:57-58,137-152) | as ed-park-new | bake.cpp:809-810 | – |
| ground.cpp | ed-park-dis | area rule.parking.dis | patch/parking.cpp parkingBays (@HEAD:109,129,159) | as ed-park-new | bake.cpp:809-810 | – |
| ground.cpp | ed-park-cars (none/few/half/most/full) | area rule.parking.q | patch/parking.cpp parkingIntoTile (@HEAD:184 share, :190 bayTaken) -&gt; render/parked.cpp:106; collision walls game/game.cpp:1060 patchCarWalls ; 2.6: rows fitted to the outline (patch/parking.cpp:parkingBays), a field no bay fits in says so (ground.cpp:areaInspector); drawn: tests/editor_parking_drawn_test.cpp, game_parking_drawn_test.cpp | patch/apply.cpp:877-884 | bake.cpp:583 | – |
| ground.cpp | ed-park-lines | area rule.parking.lines | tools/parking.cpp bayPaint (`const bool lines`, worktree :127) -&gt; render/tiles_patch.cpp:316 "pmark" ; 2.6: rows fitted to the outline (patch/parking.cpp:parkingBays), a field no bay fits in says so (ground.cpp:areaInspector); drawn: tests/editor_parking_drawn_test.cpp, game_parking_drawn_test.cpp | game/game.cpp:1089 maskBaked -&gt; paintParking | bake.cpp:145 | – |
| ground.cpp | ed-park-turn | area rule.parking.dir | patch/parking.cpp parkingBays (@HEAD:61-62) | as ed-park-new | bake.cpp:809-810 | – |
| ground.cpp | ed-park-make-one (uncommitted, shown when 0 bays) | area rule.parking.one | patch/parking.cpp parkingBays one-bay branch | as ed-park-new | bake.cpp:809-810 | – |
| ground.cpp | ed-park-reshape | area p (del + new area) | editor.cpp:401-448 regen (old and new ring's tiles) | patch/apply.cpp:877-884 | bake.cpp:809-810 | – |
| ground.cpp | ed-park-delete | del area | patch/apply.cpp:508-521 (area out of areas_) + regen retile | patch/apply.cpp:508-521 | bake.cpp:842-848 | – |
| ground.cpp | ed-park-item (data-area) | view | the editor's screen | the editor's screen | n/a | – |
| ground.cpp | ed-path-width, ed-path-surf (panel presets) | view | the editor's screen | the editor's screen | n/a | – |
| ground.cpp | ed-path-new, ed-pavement-new (+points, finish) | add edge {p,…,lw,w,sl,sr,s,xl.wm,xr.wm} | patch/apply.cpp:1030 applyNetOps + tools/roadregen.cpp; worldgen/roadmesh.cpp:303, worldgen/streetpaint.cpp:301 (wm) | patch/apply.cpp:1030 applyNetOps | bake.cpp:50,78 netKind | – |
| ground.cpp | ed-nopeople-new | area rule.no = 32 (NO_PEDESTRIAN) | patch/apply.cpp:1375 (e.no \|=) -&gt; sim/pedestrians.cpp:90 | patch/apply.cpp:1375 | bake.cpp:809-810 | – |
| ground.cpp | ed-ground-cover, ed-ground-brush (presets) | view | the editor's screen | the editor's screen | n/a | – |
| ground.cpp | ed-ground-paint (dab / stroke) | area rule.cover (stroke outline) | patch/apply.cpp:910-940 (cov raster) -&gt; render/tiles_patch.cpp:44-66 retile picture | patch/apply.cpp:910-940 | bake.cpp:809-810 | – |
| ground.cpp | ed-ground-outline | area rule.cover | patch/apply.cpp:910-940 | patch/apply.cpp:910-940 | bake.cpp:809-810 | – |
| ground.cpp | ed-path-replace | del path + add edge {footway members} | tools/baked.cpp:432-441 pathTrianglesGone mask + applyNetOps | game.cpp:1089 maskBaked; apply.cpp:1030 | bake.cpp:70 (del path), :78 | – |
| ground.cpp | ed-path-delete | del path | tools/baked.cpp:432-441 | game.cpp:1089 maskBaked | bake.cpp:70 | – |
| ground.cpp | ed-path-w, ed-path-surf (road inspector of a footway) | set edge.sl, sr, xl.wm, xr.wm, s | tools/roadregen.cpp (regen netQueue_, editor.cpp:379-382); worldgen/roadmesh.cpp:303 | patch/apply.cpp:1018 applyNet | bake.cpp:78 | – |
| ground.cpp | ed-tool-finish, ed-tool-back, ed-tool-cancel | view | the editor's screen | the editor's screen | n/a | – |
| terrain.cpp | ed-ter-brush, ed-ter-size, ed-ter-strength, ed-ter-pick, ed-ter-form, ed-ter-wide, ed-ter-peak (tool settings) | view | tools/terrain.cpp:97 brushDelta, :108 mountainAt, :161 outlineHillAt (when the tool is used) | the editor's screen | n/a | – |
| terrain.cpp | ed-ter-shape (dab / stroke), ed-ter-mountain, ed-ter-outline, ed-ter-ramp | raster hgt (per tile) | tools/terrain.cpp:226 TerrainChange::change -&gt; render/terrainedit.cpp:38 reheightTile; the far view: game_editor.cpp:editorFarFollow &gt; farfollow.cpp:farLiftOf &gt; render/far.cpp:FarTerrain::setLift (its points in the changed tiles, its chunks made anew); houses keep their ground (tools/terrain.cpp:RoadKeep::keepHouses – no change under a building, so none is buried or left in the air) | patch/apply.cpp:954 applyHeights; game_editor.cpp:editorFarFollow (the far view from the patches, where no tile is loaded) | bake.cpp:60 + :531 bakedTile; far.bin.gz: bake.cpp:FarWork (the same points); terrain_far26_test.cpp | – |
| terrain.cpp | a mountain shown (the tool's bar: ed-n26-ter-wide / ed-n26-ter-peak −/+, a tap moves it, ed-n26-ter-make, cancel) | nothing until made; then raster hgt (per tile) | terrain.cpp:TerrainUi::previewAgain (TerrainChange in the tiles, not a step: drawn and walked on, the ring of its foot dashed – TerrainUi::outlines) – editor_terrain_test, game_terrain_test | as ed-ter-mountain once made | as ed-ter-mountain once made | – |
| terrain.cpp | ed-ter-roads (keep \| follow) | set node.{x,y,z} + geom edge (when follow) | editor.cpp:292-331 regen (netWide_) | patch/apply.cpp:1030 applyNetOps | bake.cpp:78 | – |
| terrain.cpp | ed-ter-sink | raster hgt | render/terrainedit.cpp:38 reheightTile | patch/apply.cpp:954 | bake.cpp:60 | – |
| terrain.cpp | ed-ter-layon | set node.y + geom edge | editor.cpp:292-331 regen | patch/apply.cpp:1030 | bake.cpp:78 | – |
| terrain.cpp | ed-tool-finish, ed-tool-back, ed-tool-cancel | view | the editor's screen | the editor's screen | n/a | – |
| aerial.cpp | ed-aerial-on | view | the editor's screen | the editor's screen | n/a | – |
| aerial.cpp | data-source=open\|own\|file, ed-aerial-address, ed-aerial-layer | device (localStorage) | ui/aerial.cpp:228-232, 297-307 (picture requests) | the device | n/a | – |
| aerial.cpp | ed-aerial-name, ed-aerial-licence | device + patch sources[] {id,name,licence} and op.src | ui/aerial.cpp:228-229 (credit shown) | the device | n/a | – |
| aerial.cpp | ed-aerial-derive (yes \| no; own service and own picture) | device + patch sources[].derive | shell.cpp:Shell::askDone ("Done" says the patch is not sent) + patch/store_upload.cpp:notDerivable, sendPatch (refused before any request) – editor_changes26_test | the device (a patch is the player's own until sent) | n/a | – |
| aerial.cpp | ed-aerial-pick, ed-aerial-world, ed-aerial-fit (+4 taps, undo, cancel) | view | the editor's screen | the editor's screen | n/a | – |
| aerial.cpp | data-mode=over\|swipe\|blink, ed-aerial-hold, ed-range (opacity / swipe) | device (localStorage) | ui/aerial.cpp:452-476 (layer opacity, clip) | the device | n/a | – |
| aerial.cpp | links OpenStreetMap / OpenAerialMap | view | the editor's screen | the editor's screen | n/a | – |
| aerial.cpp | ed-aerial-wmts, ed-aerial-wmts-layer (2.6: a WMTS's capabilities read, a layer chosen) | device (localStorage: the layer's tiles as the own address) | aerial.cpp:parseWmtsCapabilities -&gt; drawOwn (tiles of Web Mercator) – editor_aerial26_test | the device | n/a | – |
| aerial.cpp | data-crs=EPSG:25832\|EPSG:3857\|EPSG:4326 (2.6: a WMS's frame) | device (localStorage) | aerial.cpp:newCache wmsTiles -&gt; reality/aerial.cpp:s2Url {bbox}/{bbox4326} – editor_aerial26_test | the device | n/a | – |
| aerial.cpp | ed-aerial-abroad (2.6: a neighbouring country's open service) | device + patch sources[] {id,name,licence,derive} | aerial.cpp:takeAbroad -&gt; drawOwn; tracing() – editor_aerial26_test | the device | n/a | – |
| aerial.cpp | ed-aerial-forget (2.6: the picture file kept between visits) | device (plat::blobs ed/aerial/picture + localStorage fit) | aerial.cpp:restorePicture / forgetPicture – editor_aerial26_test | aerial.cpp:AerialPanel (read back at the next visit) | n/a | – |
| aerial.cpp | ed-aerial-outlines (2.6: the world's buildings and kerbs over the picture) | device (localStorage) | aerial.cpp:outlines -&gt; shell.cpp:drawOutlines – editor_aerial26_test | the device | n/a | – |
| transit.cpp | ed-tr-kind (new track: tram/light/train) | add rail {k} (held in the panel until the track is finished) | sim/rail.cpp:165 (p.kind) via game/game_railedit.cpp:railEditFrame -&gt; game_transit.cpp:Game::railsRead | game/game_railedit.cpp:railEditRails (patch/transit.cpp:Work::railOp :588) | bake.cpp:BakeWorld::readTransit + rails.json.gz (bake.cpp:1047; docs/BAKE.md:84) | – |
| transit.cpp | ed-tr-wire (new track: overhead wire) | add rail {e} | sim/rail.cpp:194 + RailTraffic::wired :1085 (pantograph); render/transit.cpp:470 (wire, masts) | game_railedit.cpp:railEditRails (transit.cpp:589) | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | ed-tr-track (New track: taps, undo corner, finish, cancel) | add rail {k,e,p}; split rail {s} where an end meets a track; set edge / add sign at level crossings | editor/tools/railpicture.cpp:RailPicture::set (rails, sleepers, bed); game_transit.cpp:Game::railsRead (trams) | game_railedit.cpp:railEditRails + railEditFrame (picture) | bake.cpp:1047 rails.json.gz; tracks drawn into the tiles' struct (bake.cpp:1054; docs/BAKE.md:101) | – |
| transit.cpp | ed-tr-calls (new stop: tram/bus/both) | add stop {kind} + pole flags | render/transit.cpp:216 (StopKind), sim/stopboards.cpp:110; game_transit.cpp:149 | game_railedit.cpp:railEditStops (transit.cpp:Work::stopOp :674) | bake.cpp:1398 stops.json.gz (BakeWorld::stopsNow) | – |
| transit.cpp | ed-tr-look (new stop: shelter, bench, bin, board) | add stop {poles[[x,z,flags]]} | render/transit.cpp:227-243 (shelter, bench, bin), sim/stopboards.cpp:108 (board) | game_railedit.cpp:railEditStops -&gt; game_transit.cpp:Game::stopsRead | bake.cpp:1398 stops.json.gz | – |
| transit.cpp | ed-tr-look (new stop: tactile, lit) | add stop {poles flags 16, 32} | render/transit.cpp:TransitScene::buildPlace &gt; stopmodels.cpp:tactilePaving (white ribbed slabs along the kerb), stopLamp (a post with a lamp; lit from dusk: game_beams.cpp &gt; stopmodels.cpp:stopLampsNight) | the same (the stops' flags: patch/transit.cpp) | bake.cpp:1398 stops.json.gz (the flags; drawn by every game from them); stop_look26_test.cpp | – |
| transit.cpp | ed-tr-stop (New stop: tap) | add stop {name,kind,x,z,poles} | render/transit.cpp:184-243 (furniture) via game_railedit.cpp:railEditFrame -&gt; Game::stopsRead | game_railedit.cpp:railEditStops (transit.cpp:657-677) | bake.cpp:1398 stops.json.gz | – |
| transit.cpp | ed-tr-every / ed-tr-first / ed-tr-last (new line) | add line {tt[[from,to,every] x3]} | patch/transit.cpp:1267-1269 (timetable) -&gt; sim/timetable.cpp via game_railedit.cpp:railEditTimetable | same | bake.cpp:1400 timetable.json.gz | – |
| transit.cpp | ed-tr-colour (new line) | add line {colour} | sim/timetable.cpp:237,286 -&gt; sim/stopboards.cpp:29,61 | game_railedit.cpp:railEditLines (transit.cpp:728) | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | ed-tr-back (new line: and back) | a second add line with the calls reversed | as the line | as the line | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | ed-tr-line (New line: stops tapped, undo, finish, cancel) | add line {ref,colour,kind:0,calls,tt} | game_railedit.cpp:railEditFrame -&gt; game_transit.cpp:Game::linesRead (trams run it) | game_railedit.cpp:railEditLines (transit.cpp:Work::lineOp :724) | bake.cpp:1399-1400 lines.json.gz, timetable.json.gz | – |
| transit.cpp | ed-tr-lineBtn (a line of the list) | view | the editor's screen | the editor's screen | n/a | – |
| transit.cpp | rail: ed-tr-kind | set rail.k | sim/rail.cpp:165 via game_railedit.cpp:railEditFrame -&gt; Game::railsRead | game_railedit.cpp:railEditRails (transit.cpp:629) | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | rail: ed-tr-wire | set rail.e | sim/rail.cpp:194,1085; render/transit.cpp:470 | game_railedit.cpp:railEditRails (transit.cpp:630) | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | rail: ed-tr-double | add rail {k,e,p,twin,deck} / del rail (+crossings) | railpicture.cpp:RailPicture::set; patch/transit.cpp:593 (twin: lines against the way run it) | game_railedit.cpp:railEditRails | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | rail: ed-tr-heights | geom rail (p, y anew) | railpicture.cpp:RailPicture::piece; sim/rail.cpp (p) | game_railedit.cpp:railEditRails (transit.cpp:610) | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | rail: ed-tr-point (Move a point: two taps) | geom rail (p) | railpicture.cpp:RailPicture::piece; sim/rail.cpp | game_railedit.cpp:railEditRails | bake.cpp:1047 rails.json.gz | – |
| transit.cpp | rail: ed-tr-bridge / ed-tr-from / ed-tr-to (-10/+10 m) / ed-tr-nobridge | geom rail (p) + set rail.deck [s0,s1] | railpicture.cpp:RailPicture::piece :87-130 (deck slab, sleepers) | game_railedit.cpp:railEditFrame (picture-&gt;set; transit.cpp:631) | tiles' struct: slab, parapets, piers (docs/BAKE.md:101) | – |
| transit.cpp | rail: ed-tr-delete | del rail; level crossings taken away; area rule.cover over the map's ballast | transit.cpp:607; railpicture.cpp (the tile's rails hidden); lines routed anew | game_railedit.cpp:railEditRails | bake.cpp:1047, 1054 (taken out of the tiles) | – |
| transit.cpp | stop: ed-tr-nameIn | set stop.name | patch/transit.cpp:694-696 (the tracks' stops and timetable names follow) -&gt; Game::stopsRead, departure boards | game_railedit.cpp:railEditStops | bake.cpp:1398 stops.json.gz | – |
| transit.cpp | stop: ed-tr-look-shelter / -bench / -bin / -board | set stop.look (+poles where it has none) | render/transit.cpp:227-243; sim/stopboards.cpp:108 | game_railedit.cpp:railEditStops (transit.cpp:712) | bake.cpp:1398 stops.json.gz | – |
| transit.cpp | stop: ed-tr-look-tactile / ed-tr-look-lit | set stop.look bits 16, 32 | render/transit.cpp:TransitScene::buildPlace &gt; stopmodels.cpp:tactilePaving, stopLamp (glass and pool of light from dusk: stopLampsNight) | the same (the stops' flags: patch/transit.cpp) | bake.cpp:1398 stops.json.gz (the flags; drawn by every game from them); stop_look26_test.cpp | – |
| transit.cpp | stop: ed-tr-deleteStop | del stop | patch/transit.cpp:685 (lines no longer call) -&gt; Game::stopsRead, linesRead | game_railedit.cpp:railEditStops | bake.cpp:1398 stops.json.gz | – |
| transit.cpp | line: ed-tr-refIn | set line.ref | patch/transit.cpp:726 -&gt; sim/timetable.cpp, boards | game_railedit.cpp:railEditLines | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | line: ed-tr-colour | set line.colour | sim/timetable.cpp:237 -&gt; sim/stopboards.cpp:29 | game_railedit.cpp:railEditLines (transit.cpp:728) | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | line: ed-tr-remove / ed-tr-withStop / ed-tr-removeOk / ed-tr-removeNo | set line.calls (+ del stop with "and the stop") | patch/transit.cpp:730 (routed anew) -&gt; Game::linesRead | game_railedit.cpp:railEditLines | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | line: ed-tr-addCall (then a stop tapped) | set line.calls | patch/transit.cpp:730 -&gt; Game::linesRead | game_railedit.cpp:railEditLines | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | line: ed-tr-day (every day / Monday to Friday / Saturday / Sundays and holidays), then ed-tr-every / -first / -last | set line.tt (that day type's entry; every day: all three) | rail.cpp:RailEditor::setHeadway(line, every, day) -&gt; patch/transit.cpp (pat.t[day] = headwayDepartures) -&gt; game_railedit.cpp:railEditTimetable -&gt; sim/timetable.cpp – editor_rail_tunnel_test (tramDays) | same | bake.cpp:1400 timetable.json.gz | – |
| transit.cpp | line: ed-tr-every / ed-tr-first / ed-tr-last | set line.tt | patch/transit.cpp:731, 1267-1269 -&gt; game_railedit.cpp:railEditTimetable -&gt; sim/timetable.cpp | same | bake.cpp:1400 timetable.json.gz | – |
| transit.cpp | line: ed-tr-deleteLine | del line | patch/transit.cpp:751 -&gt; Game::linesRead | game_railedit.cpp:railEditLines | bake.cpp:1399 lines.json.gz | – |
| transit.cpp | edge: ed-tr-here | view | the editor's screen | the editor's screen | n/a | – |
| buslines.cpp | ed-bus-colour (new line) | add busline {colour} | patch/busedit.cpp:94, 360 -&gt; world/buslines.cpp:43, sim/stopboards.cpp:61 | game/game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | ed-bus-every / ed-bus-first / ed-bus-last (new line) | add busline {tt} | patch/busedit.cpp:371-390 (bus timetable) via game_busedit.cpp:busEditFrame / busEditTimetable | game_busedit.cpp:busEditTimetable | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | ed-bus-back (new line: and back) | a second add busline, calls reversed | as the line | as the line | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | ed-bus-new (stops tapped, undo, ed-bus-finish, ed-bus-cancel) | add busline {ref,colour,calls,tt} | game_busedit.cpp:busEditFrame (the lines built anew; world/buslines.cpp) | game_busedit.cpp:busEditRead (patch/busedit.cpp) | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | ed-bus-new / ed-bus-addCall: a stop tapped where no bus stop is (made with the line) | add stop {name,kind: bus,poles} (a step of its own), then the line's add / set busline.calls | game_editor.cpp:BusLinesUiHost::newStop -&gt; rail.cpp:RailEditor::addStop -&gt; patch/transit.cpp (stops) -&gt; game_busedit.cpp:prepare (the buses' stops) – editor_lines26_test | game_railedit.cpp / game_busedit.cpp (read at start) | bake.cpp: stops as transit (BAKE.md); busline by design: overlay | – |
| buslines.cpp | ed-bus-line (data-line: a line near here) | view | the editor's screen | the editor's screen | n/a | – |
| buslines.cpp | busline selected: its outline (the line along the roads it drives, its stops as pins) | view | buslines.cpp:busLineOutline (the ways' centre lines) &gt; shell.cpp (drawn over the picture); editor_lines26_test.cpp | the editor's screen | n/a | – |
| buslines.cpp | busline: ed-bus-refIn | set busline.ref | patch/busedit.cpp:92 -&gt; world/buslines.cpp, boards | game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-colour | set busline.colour | patch/busedit.cpp:94, 360; world/buslines.cpp:43; sim/stopboards.cpp:61 | game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-remove | set busline.calls | patch/busedit.cpp:95 (routed anew) -&gt; game_busedit.cpp:busEditFrame | game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-day (every day / Monday to Friday / Saturday / Sundays and holidays), then ed-bus-every / -first / -last | set busline.tt (that day type's entry; every day: all three) | tools/busline.cpp:BusLineEditor::setHeadway &gt; patch/busedit.cpp:addBusHeadways (the pattern's departures of each day type) via game_busedit.cpp:busEditTimetable &gt; sim/timetable.cpp (the timed buses of the day); editor_lines26_test.cpp | game_busedit.cpp:busEditTimetable | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-addCall (then a stop tapped) | set busline.calls | patch/busedit.cpp:95 -&gt; game_busedit.cpp:busEditFrame | game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-every / ed-bus-first / ed-bus-last | set busline.tt | patch/busedit.cpp:96, 371-390; game_busedit.cpp:130 (timetables read again) | game_busedit.cpp:busEditTimetable | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| buslines.cpp | busline: ed-bus-delete | del busline | patch/busedit.cpp -&gt; game_busedit.cpp:busEditFrame | game_busedit.cpp:busEditRead | bake.cpp:BakeWorld::readBuses (buslines.json.gz; the headways' buses into timetable.json.gz) – bake_roads26x_realmap_test | – |
| lessons.cpp | ed-les-new | content lesson {id,title,kind,targets} | game/testplace.cpp:lessonHooks -&gt; game/lessonextra.h:lessonList (menus: ui/stage.cpp:201, carousel.cpp:369, hud_menu.cpp:390) | same (game_editor.cpp:contentHooks :189; patch/content.cpp:Content::sync) | by design: bake.cpp:77 "game content lives in patches only"; docs/BAKE.md:86 | – |
| lessons.cpp | ed-les-open / ed-les-back | view | the editor's screen | the editor's screen | n/a | – |
| lessons.cpp | ed-les-play (card and sheet) | session | game_drive.cpp:225 lessonById | the session | n/a | – |
| lessons.cpp | ed-les-delete | del of the content lesson | lessonextra.h:lessonList | same | by design: bake.cpp:77 | – |
| lessons.cpp | ed-les-newplace | content yard {id,name,x,z,rot,len,wid,edge,start,goal,pieces} | game_drive.cpp:228 testPlaceById -&gt; LessonYard; game_drills.cpp:29-32 (only while a lesson on it runs); the editor shows outlines only (lessons.cpp:outlines) | same | by design: bake.cpp:77 | – |
| lessons.cpp | ed-les-place (data-place) | view | the editor's screen | the editor's screen | n/a | – |
| lessons.cpp | ed-les-offered (data-own: a game lesson offered or not) | content lesson {id,replaces,off:true} | game/lessonextra.h:state :107 (`if (instead-&gt;off) continue`) | same | by design: bake.cpp:77 | – |
| lessons.cpp | ed-les-change / ed-les-asGame | content lesson {id=replaces, kind, targets, drills, tasks, vehicles} / its del | lessonextra.h:state :100-112 (takes the place of the game's own) | same | by design:  | – |
| lessons.cpp | ed-les-name | content lesson.title | game/testplace.cpp:16 -&gt; lessonextra.h words -&gt; i18n/lessonwords.h:lessonWordsHook | same | by design:  | – |
| lessons.cpp | ed-les-intro | content lesson.intro | testplace.cpp:17 -&gt; i18n/lessonwords.h | same | by design:  | – |
| lessons.cpp | ed-les-kind (data-kind route / exam / yard / place) | content lesson.kind (+ default targets, drills, yard) | testplace.cpp:22 (place -&gt; yard with the drill "place"); game_drive.cpp:375 (exam: rules-&gt;strict), :328 (drills) | same | by design:  | – |
| lessons.cpp | ed-les-step (data-step: taken out) / ed-les-addstep (data-target) | content lesson.targets | testplace.cpp:26 -&gt; LessonDef.targets: game/nav.cpp:491-516, game_frame.cpp:263 | same | by design:  | – |
| lessons.cpp | ed-les-route (data-route; "no route") | content lesson.route | testplace.cpp:25 (step "route:&lt;id&gt;") -&gt; game_frame.cpp:235-236 | same | by design:  | – |
| lessons.cpp | ed-les-drill (data-drill) | content lesson.drills | testplace.cpp:29 -&gt; game_drive.cpp:328 drillBegin | same | by design:  | – |
| lessons.cpp | ed-les-task (data-task couple / corner / ramp) | content lesson.tasks | testplace.cpp:30 -&gt; LessonDef.tasks (game_ce.cpp) | same | by design:  | – |
| lessons.cpp | ed-les-yard (data-yard; "the map's yard") | content lesson.yard | game_drive.cpp:227-228 (LessonYard), game_drills.cpp:29-32; ui/stage.cpp:201 (offered) | same | by design:  | – |
| lessons.cpp | ed-les-vehicle (data-vehicle; "all") | content lesson.vehicles | testplace.cpp:32 -&gt; ui/stage.cpp:197, carousel.cpp:365, hud_menu.cpp:387 | same | by design:  | – |
| lessons.cpp | ed-les-lang-prev / ed-les-lang-next | view | the editor's screen | the editor's screen | n/a | – |
| lessons.cpp | ed-les-word-title / ed-les-word-intro / ed-les-word-delete (data-lang) | content lesson.words{lang:{title,intro}} | testplace.cpp:18 -&gt; lessonextra.h:117,126 -&gt; i18n/lessonwords.h | same | by design:  | – |
| lessons.cpp | ed-les-placename | content yard.name | by design: a name for the editor's own lists (game/testplace.cpp:41 keeps it) | by design: a name for the editor's own lists (game/testplace.cpp:41 keeps it) | by design:  | – |
| lessons.cpp | ed-les-length / ed-les-width (-5 / +5 m) | content yard.len / yard.wid | testplace.cpp:44-45, :82-87 testPlaceLayout (allowed, rim) | same | by design:  | – |
| lessons.cpp | ed-les-turn | content yard.rot | testplace.cpp:46 -&gt; YardFrame (game_drills.cpp:29) | same | by design:  | – |
| lessons.cpp | ed-les-movehere | content yard.x / yard.z | testplace.cpp:42-43 -&gt; YardFrame | same | by design:  | – |
| lessons.cpp | ed-les-edge | content yard.edge | testplace.cpp:85-87 (boundary kerb / line) | same | by design:  | – |
| lessons.cpp | ed-les-piece data-piece=cone / car / line / kerb / ramp (then taps) | content yard.pieces[{k,u,w,u1,w1,yaw,h}] | testplace.cpp:88-113 testPlaceLayout; render/drillyard.cpp:60-102 (cars, kerbs, hill) | same | by design:  | – |
| lessons.cpp | ed-les-piece data-piece=start / goal | content yard.start{u,w,yaw} / yard.goal | testplace.cpp:115-116 (L.start, L.goal) | same | by design:  | – |
| lessons.cpp | ed-les-piece data-piece=remove | content yard.pieces (one taken out) | as pieces | same | by design:  | – |
| lessons.cpp | ed-les-placelesson | content lesson {kind:place, yard} | testplace.cpp:22,28 -&gt; game_drive.cpp:228,328 | same | by design:  | – |
| lessons.cpp | ed-les-placedelete | del of the content yard | lessonextra.h:testPlaceById (ui/stage.cpp:201: a yard lesson on it is no longer offered) | same | by design:  | – |
| lessons.cpp | tool bar: ed-tool-finish | view | the editor's screen | the editor's screen | n/a | – |
| lessons.cpp | data-fault=&lt;kind&gt;: ed-les-fail; ed-les-most-less / ed-les-most-more (2.6: pass conditions) | content lesson.fails [kinds], lesson.most | testplace.cpp:gameLessonOf -&gt; lessonextra.h:lessonPassOf -&gt; game.cpp:onViolation (the fault made a fail, the lesson ends failed) – editor_gamedata26_test | same | overlay by design: bake.cpp:56 | – |
| programme.cpp | ed-sig-tojunction | view | the editor's screen | the editor's screen | n/a | – |
| programme.cpp | ed-sig-run-btn | view | the editor's screen | the editor's screen | n/a | – |
| programme.cpp | ed-sig-offset (- / +) | set signal.off | sim/signals.cpp:180,189,394 (after patch/apply.cpp:PatchSet::applyNetOps :1295-1320) | same | bake.cpp:50 netKind (signal baked with the net chunk) | – |
| programme.cpp | ed-sig-kind data-kind (amber, red-and-amber, all red: - / +) | set signal.phases | sim/signals.cpp:404 codeOf (phases) | patch/apply.cpp:PatchSet::applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-phase: duration (- / +) | set signal.phases | sim/signals.cpp | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-cell (a group's light in a phase) | set signal.phases | sim/signals.cpp:404 | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-up / ed-down / ed-copy / ed-gone (a phase) | set signal.phases | sim/signals.cpp | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-arrow data-mode 0 / 1 / 2 (green-arrow plate per group) | set signal.ga | sim/arrows.cpp:165 | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-turn-btn data-turn (a turn's own light per approach) | set signal {phases,groups,ga} + set node.arms (turn groups) | Arm.turnLamp: editor/tools/signal.cpp:313, sim/signals.cpp | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-ped | set signal.ped | sim/signals.cpp:166,180 | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-out data-rate 0 / 1 / 4 / 20 | set signal.out | sim/signals.cpp:96 | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-night / ed-sig-from / ed-sig-to | set signal.nf / signal.nt | sim/signals.cpp:90-92 | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| programme.cpp | ed-sig-restore | set signal {phases,off,ped,out,nf,nt,ga,groups} back to the map's file | sim/signals.cpp | apply.cpp:applyNetOps | bake.cpp:50 netKind | – |
| (data) | sign.b (plates on the back) | set sign.b | render/signs.cpp:625-633 | apply.cpp:PatchSet::applyTile | bake.cpp:bakedTile (562-567) | – |
| (data) | op unweld (no control writes it) | unweld node | by design: not applied – no control writes it; apply.cpp:PatchSet::index marks the operation unsupported with its reason (the report of the patch: patches.cpp) | by design: the same report | by design: bake.cpp:58 leaves it in the rest patch | – |
| (data) | object.p (a free word of the map's own things: a bus stop's name) – no control | nothing (no editor action writes it; a copy carries it along) | by design: of the map's build only – tilefmt.h TileObject::p; the stops of the editor have their names in their own records (patch/transit.cpp) | by design: as live | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| position.cpp | key=pos:h (typed, − / +; frames ground \| map \| wall \| previous) | set object.dy (wall: object.on.v + x, z, dy) | render/props.cpp:PropRenderer::add (model block: objectY, Euler YXZ, objectScale) ; patch/assets.cpp:modelShape via patch/object3d.cpp:objectBox (game.cpp:1071-1078) ; editor/pick.cpp (rayBox) | apply.cpp:PatchSet::applyLists (recordFrom) ; same readers | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| position.cpp | key=pos:yaw / pos:pitch / pos:roll (typed, − / + by 1° \| 15° \| 90°) | set object.yaw / pitch / roll | render/props.cpp:PropRenderer::add (model block: objectY, Euler YXZ, objectScale) ; patch/assets.cpp:modelShape via patch/object3d.cpp:objectBox (game.cpp:1071-1078) ; editor/pick.cpp (rayBox) | apply.cpp:PatchSet::applyLists (recordFrom) ; same readers | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| position.cpp | key=pos:sx / pos:sy / pos:sz (typed, − / +) | set object.sx / sy / sz | render/props.cpp:PropRenderer::add (model block: objectY, Euler YXZ, objectScale) ; patch/assets.cpp:modelShape via patch/object3d.cpp:objectBox (game.cpp:1071-1078) ; editor/pick.cpp (rayBox) | apply.cpp:PatchSet::applyLists (recordFrom) ; same readers | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| position.cpp | act=attWall (+ tap on a wall), act=attTop (+ tap on a thing or roof), act=attGround; the library's Put down tapped onto a wall | set object {x,z,y,dy,yaw,on:{k,b,w,u,v,d}} (attGround: on, dy, pitch, roll = null) | editor/tools/attach.cpp:attachToWall / attachOnTop / attachToRoof -&gt; Editor::place -&gt; retile ; followOps (Editor::followers, editor.cpp:commit): the things fixed to a building or thing that a step moves go with it | apply.cpp:PatchSet::applyLists (the object's own x, z, dy, yaw are written: drawn where it was put without resolving `on`) | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| position.cpp | act=group / act=ungroup / group name (input) ; act=groupSelect | set object.g | editor/tools/group.cpp:nameGroup, selectGroup (the editor's selection; the game does not read it – by design) | apply.cpp:PatchSet::applyLists (kept in the record) | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| surface.cpp | act=surf-pick / surf-off / surf-on (part m:&lt;material&gt; \| m:*) of a thing with an imported model | set object.tex {&lt;material&gt;\|*: {a}} | render/props.cpp (AssetModels::instance(id, tex) – assetmodels.cpp retex: the picture's material in place of the model's own) | patch/apply.cpp applyLists -&gt; same | bake.cpp:bakedTile (the objects of the tile as the game has them) + assets | – |
| garage.cpp | kind=garage (Add) + a tap on the ground; its bar: act=garageOpen (open or shut at the start), garageTurn, garageMore; the panel garage: act=garagePlace | add object {k:garage, p, yaw, op} | game_openables.cpp:openablesTile (render/garages.cpp:GarageModel hung into the tile's picture; game/openables.cpp:walls -&gt; sim/collision.cpp tallWalls: walls with the doors' openings) ; editor/pick.cpp, patch/object3d.cpp:objectBounds (its box) | patch/apply.cpp:PatchSet::applyLists -&gt; game_openables.cpp:openablesTile | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| garage.cpp | kind=garage:door (Add) + a tap on a house's wall | add object {k:garage, p:body=0, y, yaw, op} | editor/tools/garage.cpp:placeGarageDoor (editor/pick.cpp:pickWall) -&gt; game_openables.cpp:openablesTile (render/garages.cpp: the door in its frame) | patch/apply.cpp:PatchSet::applyLists -&gt; game_openables.cpp:openablesTile | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| garage.cpp | box=garage: act=open; key=n, door, roof, w, d, h, dw, dh, wc, dc, rc, wt, dt; act=lamp (a garage's sheet; in the panel garage: the next garage's – session) | set object.p + object.op {k,at,ax,by,t,open} (one step) | editor/tools/garage.cpp:setGarage -&gt; retile -&gt; game_openables.cpp:openablesTile (GarageModel made anew; game/openables.cpp: placed open – open, its collisions) ; in play game_openables.cpp:openablesTap / openablesKey / openablesHud -&gt; game/openables.cpp:toggle, step, walls (the collider follows the door), render/garages.cpp:GarageModel::pose | patch/apply.cpp:PatchSet::applyLists -&gt; the same readers | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| garage.cpp | box=opens: key=op (none \| left \| right \| slide \| lift \| up), key=by, key=t, act=opensOpen (the sheet of a thing drawn with a model) | set object.op {k,at,ax,by,t,open} (none: null) | editor/tools/openable.cpp:setOpens -&gt; retile -&gt; game_openables.cpp:openablesTile (render/garages.cpp:poseOpening on the object the tile drew for the model; game/openables.cpp:walls – its box where it is now; game.cpp:onTile leaves it out of the tile's own) | patch/apply.cpp:PatchSet::applyLists -&gt; the same readers | bake.cpp:bakedTile (the objects of the tile as the game has them) | – |
| scatter.cpp | the panel scatter: key=set (all \| polyhaven \| none), data-model (tick, − / + how often), key=count, on, turn, tilt, sizeFrom, sizeTo, gap; act=scatterSeed, scatterAssets, scatterPanel | session | editor/tools/scatter.cpp:scatterChoice (Editor::toolState) | n/a | n/a | – |
| scatter.cpp | act=fillGarage (a garage's sheet; the panel scatter) ; Fill an area: data-what=set + the outline drawn (library.cpp) | fill {p (outline), v:{set,n,seed,yaw,tilt,s,on,gap,y,h,ob}} | editor.cpp:Editor::regen (the tiles its outline reaches) -&gt; patch/apply.cpp:PatchSet::applyLists -&gt; patch/fillset.cpp:expandFill -&gt; render/props.cpp (the models), game.cpp:onTile (their boxes in the collisions) | patch/apply.cpp:PatchSet::applyLists (patch/fillset.cpp:expandFill: the same things from the same record) | bake.cpp:bakedTile (its things are objects of the tile as the game has them) | – |
| scatter.cpp | box=filling: act=fillReroll / fillSingle / fillRemove (the sheet of a thing that is one of a filling) | del fill + fill (another seed) / del fill + add object for each thing / del fill | editor/tools/scatter.cpp:rerollFill, splitFill, removeFill -&gt; editor.cpp:Editor::regen -&gt; patch/apply.cpp:PatchSet::index (the filling taken out again) | patch/apply.cpp:PatchSet::index | bake.cpp:bakedTile (nothing of it is in the tiles' lists) | – |
| position.cpp | key=pos:x / pos:z (typed, − / +), key=step (1 cm \| 10 cm \| 1 m), key=frame, key=angle | set sign\|object\|tree\|parked {x,z,y} (other tile: del + add) ; step / frame / angle: view | editor/tools/place3d.cpp:setPlaceValue -&gt; Editor::place -&gt; retile | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile | – |
| position.cpp | act=posCopy | session | editor/tools/place3d.cpp:copyPlace (Editor::toolState) | n/a | n/a | – |
| position.cpp | act=posPaste / act=posPasteTurn | set object {x,z,dy,yaw,pitch,roll,s,sx,sy,sz} | editor/tools/place3d.cpp:pastePlace -&gt; Editor::place | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile | – |
| position.cpp | act=several | view | Editor::adding (a tap adds to the selection) + the bar's Select panel | n/a | n/a | – |
| position.cpp | several: key=many:dx/dy/dz + act=manyOffset ; key=many:turn + act=manyTurnLeft/Right ; key=many:size + act=manySize | set x,z,y (,dy, yaw, s) of every thing ; a collision shape's x,z,yaw ; a building's p | editor/tools/group.cpp:offsetThings / turnThings / scaleThings -&gt; Editor::apply | apply.cpp:PatchSet::applyLists ; building.cpp:remadeBuildings | bake.cpp:bakedTile ; buildings as any set of a building | – |
| position.cpp | several: act=align:line \| gaps \| x \| z \| height | set x,z (,dy) of every thing | editor/tools/assist.cpp:alignThings -&gt; Editor::apply | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile | – |
| assist.cpp | data-assist=on \| walls \| stick \| blank ; key=clear:x / clear:y / clear:z (typed, − / +) | device | editor/tools/assist.cpp:installAssist (Editor::placeAssist asked by add / moveTo / place) ; stick: ui/editor/position.cpp:rayTapped -&gt; attach.cpp:placeOnWall ; blank: attach.cpp:attachToWall -&gt; facade.cpp:blankFacadeAt in the same step (leavingWall: unblankFacadeOp when it moves, is taken off or deleted) | n/a (a setting of the device: fahrsim2.editor.assist) | n/a | – |
| assist.cpp | act=nextFree (under a thing that stands too near) ; the red footprints | set object {x,z,y} | editor/tools/assist.cpp:moveToFree -&gt; Editor::place ; outlines: AssistUi::outlines -&gt; shell | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile | – |
| library.cpp | data-tool=solids (Select: houses and collision shapes too) | view | library.cpp:finishDrag -&gt; editor/tools/group.cpp:solidsInside | n/a | n/a | – |
| cards.cpp | first-use card (ed-card): "Got it" (ed-card-ok) | device (fahrsim2.editor.cards: which cards were seen) | shell.cpp:Shell::drawCards &lt;- cards.cpp:Cards::due | cards.cpp:Cards::Cards (read from the device's store) | n/a | – |
| commands.cpp | the search of "More" (ed-cmd-search), a found command (ed-cmd, data-cmd) | view | shell.cpp:Shell::drawCommands &lt;- commands.cpp:commandMatches ; a tap runs the command and says its hint (Shell::say) | n/a | n/a | – |
| commands.cpp | cmd=ed.s26.cmd.tips ("Show the tips again") | device (fahrsim2.editor.cards forgotten) | game_editor.cpp (ShellHost::commands) -&gt; cards.cpp:Cards::forget | cards.cpp:Cards::Cards | n/a | – |
| surface.cpp | act=surf-pick (part road\|walk\|kerb\|verge\|all of a road or junction), then a picture of the library (assets.cpp act=pickThis); toolbar act=surf-on; tool: tap on a road | area {p: the footprint, rule.tex {a, m, r, on, of, l}} (changed: del old area + area anew) | game_editor.cpp:Game::editorFrame (patch/assets.cpp surfacePictures -&gt; render/tiles_patch.cpp TileManager::setSurfaces / surface: the triangles out of the ground's mesh, drawn in skin:&lt;asset&gt;) | same (editorFrame runs in the drive; a tile that comes: tiles_patch.cpp setSurfaces' listener) | bake.cpp:BakeWorld::open setSurfaces -&gt; bakedTile (ground index as drawn; skin_* :688) | – |
| surface.cpp | act=surf-pick (part ground\|all\|both of an area); tool: tap on an area or on the bare ground (a square: act=surf-square-less\|more) | area rule.tex {a, m, r, on} (a tap on bare ground: a new area) | as the row above; part ground / both: a mesh laid on the terrain (tiles_patch.cpp surface) | same | bake.cpp:bakedTile skin_* | – |
| surface.cpp | act=surf-less \| surf-more \| surf-turn | area rule.tex.m / .r | render/tiles_patch.cpp SurfaceUv (u, v of the picture's mesh) | same | bake.cpp:bakedTile skin_uv | – |
| surface.cpp | act=surf-off | area rule.tex = null (an area that was only the picture: del area) | render/tiles_patch.cpp unsurface (the ground's own triangles back) | same | bake.cpp:bakedTile | – |
| surface.cpp | act=surf-on-walls \| surf-on-roof; tool: tap on a building | set building.wt / building.rt (+tm) | tools/asset_place.cpp:setBuildingPicture -&gt; tools/building.cpp addSkins | game.cpp maskBaked | bake.cpp:688 (skin_*) | – |
| surface.cpp | act=surf-cancel | view | the editor's screen | the editor's screen | n/a | – |
| assets.cpp | key=link (the link field), act=link-go | device (pending import; a model: armed for placing once kept, a picture: the surface tool; an HDRI: the sky of the session) | tools/polyhaven.cpp parseLink, polyInfo, polyImportSet, linkImport, polySky -&gt; ui/assets.cpp afterKept ; game_editor.cpp setSky (a dome inside the game's sky) | the device (the sky: the session only) | n/a | – |
| assets.cpp | act=tab-limits, act=limits, act=lim-phone\|lim-desktop\|lim-large\|lim-none, act=lim-less\|lim-more (key=modelBytes\|triangles\|textureBytes\|textureSide\|patchBytes), act=lim-reset | device (the limits for imported files) | world/assets.cpp importLimits -&gt; tools/asset_import.cpp importModel, readImport ; world/assets.cpp Assets::keep ; ui/assets.cpp patchPanel | the device | n/a | – |
| assets.cpp | act=reduce (import sheet) | device (pending import made smaller) | tools/asset_import.cpp reduceImport (engine/gltf.cpp rebuildGlb) | the device | n/a | – |
| assets.cpp | act=detail (detailed materials) | device | render/skinmat.cpp setDetailed (every material made there re-made in place) | render/skinmat.cpp state (read from the device) | n/a | – |
| assets.cpp | act=skyOff | view (the session's sky) | game_editor.cpp setSky | n/a (the game's own sky) | n/a | – |
| assets.cpp | act=ph-favs, act=ph-used, act=ph-fav, act=ph-cats, act=ph-cat, act=ph-sort-popular\|new\|name, act=ph-res-1k\|2k\|4k, act=ph-prev, act=ph-next | device / view (favourites, the page shown, the resolution of the next import) | the editor's screen ; tools/polyhaven.cpp polyBrowse, polyCategories, polyImportSet (res) | the device (favourites) | n/a | – |
| assets.cpp | act=ph-all (import all shown) | device (asset library) | ui/assets.cpp importAll | the device | n/a | – |
| assets.cpp | act=pickThis, act=surface (a picture's card) | as surface.cpp's rows (the picture goes to who asked / to the surface tool) | ui/surface.cpp put, tools/surface.cpp setSurface | as surface.cpp's rows | as surface.cpp's rows | – |
| position.cpp | a model dragged (Move): the ghost where it would land; dropped on a wall | set object {x,z,y,dy,yaw,on} (on the ground: the shell's move; off a wall: on = null) | ui/editor/position.cpp:PlaceUi::dragging / dropped (ShellHost::moveDrag, moveDrop) -&gt; editor/tools/attach.cpp:attachToWallSnapped | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile | – |
| building.cpp | act=addToHouse (data-add door\|window\|balcony\|steps\|garage\|shop) + the tap on the wall (tool b26:&lt;what&gt;) | set building.fw.&lt;wall&gt;{one,doors,balc,shops} (+ keep, the whole record on the first change) | ui/editor/building.cpp:houseTap -&gt; tools/facade.cpp:tapWall -&gt; tools/building_keep.cpp:raiseKept (emitWallDetail on the kept wall) | tools/baked.cpp:maskBaked -&gt; building.cpp:overlayRemade | bake.cpp:bakedTile (bldg, fdet as drawn) | – |
| building.cpp | act=toWallView, act=toPaint (tool b26:pick) | view | the editor's screen | the editor's screen | n/a | – |
| building.cpp | act=keepAgain | set building {p,h,r,roof,rs,rc,keep:1} | tools/building.cpp:keepBuilding -&gt; building_keep.cpp:raiseKept | tools/baked.cpp:maskBaked | bake.cpp:bakedTile | – |
| building.cpp | act=rowCount, act=rowAdd | add building x n (the house's record, moved) | tools/building.cpp:rowOfHouses -&gt; remadeBuildings -&gt; overlayRemade (party walls: wallsAgainst) | tools/baked.cpp:maskBaked | bake.cpp:bakedTile | – |
| facade.cpp | act=wallBrush data-brush=garage\|steps\|split (tap on the wall drawing) | set building.fw.&lt;wall&gt;{doors, split} | tools/facade.cpp:tapWall, splitWall -&gt; building_paint.cpp:paintBuilding | tools/baked.cpp:maskBaked | bake.cpp:bakedTile | – |
| facade.cpp | act=paintPart (data-part), act=paintStyle, act=paintColour, act=paintPicture, act=plinthHeight, act=splitAt, act=partClear, act=splitRemove, act=paintAll | set building.fw.&lt;wall&gt;{st,wc,wt,bands,split} | tools/facade.cpp:paintWall, paintAllWalls -&gt; building_paint.cpp:paintBuilding (the wall cut, styles per corner; pictures out of bldg into skin:&lt;asset&gt;) | tools/baked.cpp:maskBaked -&gt; overlayRemade | bake.cpp:bakedTile (bldg, skin_*) | – |
| views.cpp | data-cam=top\|orbit\|fly\|walk (the camera) | view | editor/camera.cpp:EditCamera::setMode (shell.cpp:Shell::frame puts the picture's camera there) | the editor's screen | n/a | – |
| views.cpp | ed-c26-view-name + data-flag=device\|hour + ed-c26-view-save | content view {id,name,n,mode,x,y,z,yaw,pitch,fov,dist,hour} – or, on the device, plat::localStorage fs.ed.views | views.cpp:ViewsUi::panel (the list) via editor/tools/views.cpp:allViews | same (editor only: a view has no effect in the drive; the movie renderer reads it – game_scene.cpp) | overlay by design: bake.cpp:notBaked (views live in patches only) | – |
| views.cpp | ed-c26-road-drive / ed-c26-road-stop (the drive-check camera along the road looked at) | view | editor/tools/views.cpp:laneCourse, laneCourseAt -&gt; game_scene.cpp:Game::laneCStep (the editor's camera moved) | the editor's screen | n/a | – |
| views.cpp | data-view=&lt;id&gt;: ed-c26-view-go | view | editor/tools/views.cpp:cameraToView | the editor's screen | n/a | – |
| views.cpp | data-view=&lt;id&gt;: ed-c26-view-over (save here again) | content view (del old + content anew) | editor/tools/views.cpp:saveView | same | overlay by design | – |
| views.cpp | data-view=&lt;id&gt;: ed-c26-view-up / ed-c26-view-down | content view.n of two views (del + content anew each) | editor/tools/views.cpp:moveView | same | overlay by design | – |
| views.cpp | data-view=&lt;id&gt;: ed-c26-view-delete | del view | editor/tools/views.cpp:removeView | apply.cpp:PatchSet::index (2.6 lane c block) | overlay by design | – |
| views.cpp | ed-c26-shot, data-view=&lt;id&gt;: ed-c26-view-shot, ed-c26-shot-all (pictures) | a PNG file (plat::saveFile) – nothing in the patch | game_views.cpp:Game::afterPicture (the drawing buffer read back) -&gt; pngwrite.cpp:encodePng | n/a | n/a | – |
| views.cpp | data-view=&lt;id&gt;: ed-c26-view-compare (the last picture blinks over the live one) | device (plat::blobs ed/views/&lt;id&gt;.png) | views.cpp:ViewsUi::compare | n/a | n/a | – |
| scene.cpp | ed-c26-path-new (a path through the saved views) | content campath {id,name,ease,look,keys:[{t,x,y,z,yaw,pitch,fov,view}]} | scene.cpp:SceneUi::frame (preview) -&gt; editor/tools/campath.cpp:samplePath | game_scene.cpp:Game::laneCamera via scenerun.cpp:SceneRun::at (a scene's flight) | overlay by design: bake.cpp:notBaked (camera paths live in patches only) | – |
| scene.cpp | data-path=&lt;id&gt;: ed-c26-path-name, data-key=&lt;n&gt;: ed-c26-key-set / ed-c26-key-time −/+ / ed-c26-key-delete, ed-c26-key-add, ed-c26-ease, ed-c26-look | content campath (del old + content anew) | editor/tools/campath.cpp:savePath -&gt; samplePath | game_scene.cpp:Game::laneCamera | overlay by design | – |
| scene.cpp | data-path=&lt;id&gt;: ed-c26-path-preview, ed-c26-path-edit, ed-c26-key-go, ed-c26-back | view | scene.cpp:SceneUi::frame | the editor's screen | n/a | – |
| scene.cpp | data-path=&lt;id&gt;: ed-c26-path-delete | del campath | editor/tools/campath.cpp:removePath | apply.cpp:PatchSet::index (2.6 lane c block) | overlay by design | – |
| scene.cpp | ed-c26-scene-name + ed-c26-scene-new, ed-c26-scene-rename | content scene {id,name,start,hour,w,h,fps,steps:[]} | scene.cpp:SceneUi::panel | game_scene.cpp:Game::playScene (played from the panel, the tool fs_movie, the app's --scene) | overlay by design: bake.cpp:notBaked (scenes live in patches only) | – |
| scene.cpp | ed-c26-add-view / -path / -car / -ride / -replay / -titleStep / -drive / -signal / -door (+ ed-c26-add-one, ed-c26-title-text, ed-c26-title-sub) | content scene.steps[] {k,t,d,ref,mode,text,sub,x,z,n} | editor/tools/scene.cpp:tidyScene | game_scene.cpp:Game::laneCStep (actions), laneCamera (the camera), scenePlate (titles) via scenerun.cpp | overlay by design | – |
| scene.cpp | data-step=&lt;n&gt;: ed-c26-step-length −/+, ed-c26-step-time −/+, ed-c26-step-up / -down, ed-c26-step-delete | content scene.steps[] | editor/tools/scene.cpp:tidyScene | scenerun.cpp:SceneRun::at / due | overlay by design | – |
| scene.cpp | data-flag=placed, data-flag=hour (the scene's start) | content scene.start {x,z,yaw}, scene.hour | scene.cpp:SceneUi::sceneEditor | game_scene.cpp:Game::playScene (the vehicle put there, the world's clock) | overlay by design | – |
| scene.cpp | ed-c26-size (720p … 8K), ed-c26-fps (24/30/60), ed-c26-own (ed-c26-w x ed-c26-h @ ed-c26-rate: any size and rate) | content scene.w, scene.h, scene.fps | scene.cpp:SceneUi::sceneEditor | game_movie.cpp:Game::renderMovie (the canvas's size, the fixed step) | overlay by design | – |
| scene.cpp | ed-c26-scene-play, ed-c26-scene-movie | nothing (the scene is played / rendered in the world) | game_views.cpp:Game::editorLaneC (play) -&gt; game_scene.cpp:Game::playScene, game_movie.cpp:Game::renderMovie | n/a | n/a | – |
| scene.cpp | ed-c26-scene-export | a file &lt;name&gt;.fsscene.json (plat::saveFile) – nothing in the patch | editor/tools/scene.cpp:sceneDocument | n/a (read by the tool fs_movie and the app (main_sdl.cpp --scene)) | n/a | – |
| scene.cpp | data-scene=&lt;id&gt;: ed-c26-scene-edit | view | the editor's screen | the editor's screen | n/a | – |
| scene.cpp | data-scene=&lt;id&gt;: ed-c26-scene-delete | del scene | editor/tools/scene.cpp:removeScene | apply.cpp:PatchSet::index (2.6 lane c block) | overlay by design | – |
| transit.cpp | a line's sheet (a tram's; buslines.cpp: a bus's): ed-c26-ride-go (Ride this line) | nothing (the line is ridden in the world; the editor opens again after the ride) | game/game_views.cpp:editedLineRide -&gt; game/game_lineride.cpp:Game::rideLine | the line's trips: the patch's headway timetable (game_railedit.cpp / game_busedit.cpp) | n/a | – |
| assets.cpp | act=look (the Poly Haven look), act=look-fetch, act=look-res-1k\|2k\|4k; the same switch among the game's graphics settings (ui/hud_settings.cpp settingsLook) | device (the switch, the resolution; the look's textures kept in the asset library) | tools/look.cpp lookSpec -&gt; game_editor.cpp:Game::editorFrame -&gt; render/tiles_patch.cpp TileManager::setLook / lookFollow (the ground's, terrain's and buildings' own shaders take the textures' colours; a material whose texture is not here: as the game draws it) | same (the switch and the library are the device's; editorFrame runs in the drive) | n/a (the look is the device's, never the map's) | – |
| assets.cpp | act=link-paste | device (the clipboard's text into the link field) | platform plat::pasteText -&gt; ui/assets.cpp pasteLink -&gt; openLink | the device | n/a | – |
| surface.cpp | Quick look (More): act=dress-part, dress-use, dress-get, dress-all, dress-undo, dress-off; act=dress-lock (the view held: ui/shell.cpp lockView) | as the Surface rows: area rule.tex (a road, a junction, an area) / set building.wt, rt / set object.a / a tree: del tree + add object {k:model,a,s,yaw,p:tree:…} in one step (2.6.13) | tools/surface.cpp setSurface ; tools/asset_place.cpp setBuildingPicture, setModel ; tools/treemodel.cpp replaceTree -&gt; their rows | as their rows | as their rows | – |
| gamedata.cpp | ed-price-sign-move + a tap on the ground (toolbar: ed-price-sign-cancel), ed-price-sign-left / ed-price-sign-right (15°), ed-price-sign-map (2.6.x: the price sign moved) | content price.sign [x, z, yaw] (del old + content anew) | editor.cpp:Editor::regen (the station's tile and the sign's retiled) + game_editor.cpp:contentHooks stationSignHook -&gt; world/fixedprices.h:signAt -&gt; render/services.cpp:SiteView (the price sign drawn there) – editor_lane26x_test, game_editor26x_test | game_editor.cpp:contentHooks -&gt; world/fixedprices.h:signAt | overlay by design: bake.cpp:56,69 (BAKE.md:85-86) | – |
| gamedata.cpp | ed-tool-stroke (the pen: one finger draws) + a drag while a route is laid (ShellHost::placeDrag; 2.6.x: a route drawn as a stroke) | content route.points (as ed-route-new) | game_editor.cpp:strokePlaces (ui/pathdraw.cpp:matchStroke on the game's route graph -&gt; places every 300 m) -&gt; GameDataPanel::dragged -&gt; Editor::putRoute -&gt; game/routeextra.h (menu routes, ?start=route:&lt;id&gt;) – editor_lane26x_test, game_editor26x_test | same | overlay by design: bake.cpp:56,71 | – |
| lessons.cpp | ed-les-ownroute, ed-les-ownroute-again (2.6.x: a route drawn for the lesson alone – the route tool of Set routes) | content lesson.way [{x,z,road}] | game/testplace.cpp:gameLessonOf (def.route = lesson:&lt;id&gt;, targets route:lesson:&lt;id&gt;) + lessonHooks lessonRouteHook -&gt; game/routeextra.h:routePreset -&gt; game_frame.cpp (the step route:), game_drive.cpp (the lesson begins at its first place) – editor_lane26x_test, game_editor26x_test | same (game_editor.cpp:contentHooks; patch/content.cpp:lessonOf) | by design: bake.cpp:77 "game content lives in patches only"; docs/BAKE.md:86 | – |
| aerial.cpp | data-mode=ground (2.6.x: the picture on the ground – any view) | device (localStorage) | ui/editor/aerial.cpp:frameGround -&gt; render/aerialdrape.cpp:AerialDrape::lay (a grid on TileManager::heightAt in the game's scene) – editor_lane26x_test, game_editor26x_test | the device | n/a | – |
| building.cpp | act=fitWalls, act=dropMisfits (2.6.x: windows after a resize – shown while something put on a wall no longer fits it) | set building.fw (+ keep, the whole record on the first change) | editor/tools/facade.cpp:wallMisfits, fitWalls -&gt; building.cpp:changeBuilding -&gt; retile (worldgen facadedetail: the windows drawn where they now are) – editor_buildings_test | tools/baked.cpp:maskBaked -&gt; building.cpp:overlayRemade | bake.cpp:bakedTile (bldg, fdet as drawn) | – |
| building.cpp | act=garageReal (2.6.x: a painted garage of the map made a real one) | del building + add object {k:garage, p, yaw, op} (one step) | editor/tools/garage.cpp:makeGarageReal -&gt; game_openables.cpp:openablesTile (render/garages.cpp:GarageModel; game/openables.cpp: doors that open, their collisions) – editor_buildings_test, game_editor26x_test | patch/apply.cpp:PatchSet::applyLists -&gt; the same readers | bake.cpp:bakedTile (the building gone, the garage among the tile's objects) | – |
| scatter.cpp | act=scatterCategories, data-category=&lt;Poly Haven category&gt; (2.6.x: a category as the set) | device (the library: the category's models imported, CC0) + the set chosen (session) | editor/tools/polyhaven.cpp:polyCategoryModels (polyBrowse, polyImportSet, Assets::keep) -&gt; ScatterUi::useCategory (the set) -&gt; the fill as act=fillGarage – editor_scatter_test | the device | n/a (the fill it makes: as act=fillGarage) | – |
| trees.cpp | a tree's sheet (ShellHost::inspectorLead): act=tm-replace, then in the picker (panel trees) act=tm-use (a model of the library), act=tm-get (one of Poly Haven's: its triangles and bytes on the card, over the limits said before anything is fetched), act=tm-paste / the link field (a polyhaven.com link), act=tm-own, act=tm-mode-one | del tree + add object {k:model, a, s (the stock tree's height / the model's), yaw (the stock tree's), p:"tree:&lt;kind&gt;:&lt;h&gt;"} (one step); a tree with a model already: set object.a, s | editor/tools/treemodel.cpp:replaceTree -&gt; editor.cpp:Editor::apply -&gt; retile -&gt; render/props.cpp PropRenderer::add -&gt; render/treemodels.cpp TreeModelRenderer (instanced: full near, a lighter copy, a picture far off; the stock tree until the model is here); collision: patch/assets.cpp modelShape (a trunk of 0.44 m) – editor_treemodel_test, game_trees_realmap_test | apply.cpp:PatchSet::applyLists (the list's del and add) -&gt; the same renderer | bake.cpp:bakedTile (the tree gone from trees, the model among the tile's objects; its asset in the part) – game_trees_realmap_test | – |
| trees.cpp | act=tm-all (a tree's sheet), act=tm-mode-all, act=tm-where (data-where=view\|area\|loaded\|map, each with the count of the trees of that kind there), act=tm-turn, act=tm-spread, act=tm-use (models into the set), act=tm-go | area {p: the outline, rule.treeModel {kind, set:[{a, w, b}], own, s:[from, to], turn, seed}} (one step) | editor.cpp:Editor::regen (an area of only treeModel: its loaded tiles retiled, no road) -&gt; apply.cpp:PatchSet::applyLists (2.6.13 lane trees block: the trees of the kind in the outline become objects {k:model, p:tree:…} named &lt;patch&gt;:&lt;area&gt;#&lt;tile&gt;.&lt;n&gt;, after the tile's operations; what an operation does to one of them right after) -&gt; the renderer as the row above – editor_treemodel_test, game_trees_realmap_test | same (applyLists) | bake.cpp:splitForBake (baked into the tiles' lists; an area wider than 20 km – the whole map – stays in the patch: a bake writes the pieces it loads) – game_trees_realmap_test | – |
| trees.cpp | act=tm-back, act=tm-backAll, act=tm-another (a tree drawn with a model), act=tm-close, act=tm-cat (data-cat), act=tm-search, act=tm-limits (More -&gt; Assets -&gt; Limits) | del object + add tree {x, y, z, h, kind} (one step); all back: del of the area whose rule made them, or del + add for every model of the loaded tiles with that asset standing for a tree (one step); the picker's own choices: nothing | editor/tools/treemodel.cpp:backToStock, backAllToStock -&gt; Editor::apply / removeArea -&gt; retile -&gt; render/props.cpp (the stock tree drawn again) | apply.cpp:PatchSet::applyLists | bake.cpp:bakedTile (the tree back in the tile's trees) | – |
| findings.cpp | ed-finding-suggest (Try: &lt;fix&gt; on a card) / ed-find-trysuggested (Try suggested fixes here); algorithmic repairs for signalNeverGreen, signalConflict, cornersCross, dangling, roadsOnTop, buildingInRoad, lessonYardGone, modelMissing, floatingProp, steepSlope | set signal.phases / set node.fr + edge.ca,cb / geom edge / set building.p / content lesson / set object.k,a,dy (one undoable step) | editor/validate.cpp:trySuggestedAll, fixFinding, fixStep -&gt; Editor::apply -&gt; regen / retile / signalChanged – v280_features_test | apply.cpp:PatchSet::applyNetOps / applyLists / contentHooks | bake.cpp:bakedTile ; chunks | – |
| surface.cpp | act=surf-patch (Piece), act=surf-randcrop (Random crop), act=surf-40cm (40 cm preset), act=surf-scatter-1\|3\|5\|8 (Scatter pieces), act=surf-reroll (inspector Random crop) | area {p: small outline (&gt;= 10 cm), rule.tex {a, m, r, uo, vo, patch:1, on}} (scatter: 1..24 cropped patches in one undoable step) | editor/tools/surface.cpp:addSurfacePatch, scatterSurfacePatches, rerollSurfaceCrop -&gt; patch/assets.cpp:surfacePictures -&gt; render/tiles_patch.cpp:TileManager::surface (SurfaceUv uo/vo + GroundPatchSampler draped cell clipping) – v280_features_test | same (editorFrame runs in the drive; tiles_patch.cpp setSurfaces) | bake.cpp:bakedTile skin_* | – |
| placedped.cpp | kind=ped (Add grid) + tap on ground; toolbar act=ped-mode-pose\|periodic\|zone\|timeline, act=ped-pose-*, act=ped-turn, act=ped-cancel; inspector box=ped (look, mode, pose, yoff, iv, dur, shape, zr, zw, zd, spd, tl, loop, seed); viewport zone outline | add / set object {k:"ped", x, y, z, yaw, p:"look=..;mode=..;pose=..;yoff=..;tl=..;..."} | editor/tools/placedped.cpp:placePed, setPlacedPed -&gt; patch/placedped.cpp:placedPedFrom, placedPedZoneOutline -&gt; game/game_placedpeds.cpp:placedPedsTile, placedPedsFrame, evaluatePlacedPed (PeopleRenderer with sit/crouch/peek/timeline & 3D European models) – v280_features_test, v300_features_test | patch/apply.cpp:PatchSet::applyLists -&gt; game_placedpeds.cpp:placedPedsTile | bake.cpp:bakedTile (tile objects) | – |
| placedveh.cpp | kind=veh (Add grid) + tap on ground; toolbar act=veh-model, act=veh-turn, act=veh-cancel; inspector box=veh (model, paint, doors FL/FR/RL/RR/Hood/Rear + all, trailer tarp 0/1/2, cargo slot+kind add/clear, quick-place person seat/van_bay/peek_win/peek_hood) | add / set object {k:"veh", x, y, z, yaw, p:"model=..;paint=..;doors=..;tarp=..;cargo=.."} | editor/tools/placedveh.cpp:placeVeh, setPlacedVeh, placePedAtVeh -&gt; patch/placedveh.cpp:placedVehFrom, placedVehCargoAnchor, placedVehPersonAnchor -&gt; game/game_placedvehs.cpp:placedVehsTile, placedVehsFrame (PlayerCar+CarOpenings/CarTrailerModel + 3D cargo meshes) – v300_features_test | patch/apply.cpp:PatchSet::applyLists -&gt; game_placedvehs.cpp:placedVehsTile | bake.cpp:bakedTile (tile objects) | – |
| assets.cpp | act=phworld (Full Poly Haven map button in Poly Haven & Limits tabs), act=phworld-rad-less\|more (High-quality radius 30..250 m); same controls in Settings -&gt; Graphics (hud_settings.cpp) | device (settings.polyhavenWorld, settings.polyhavenRadius; Poly Haven textures, building variants & decimated 3D tree models cached in patch::Assets) | editor/tools/phworld.cpp:phWorldFetch, phWorldFillLook, phWorldTreeAssets, phWorldMaintain -&gt; render/tiles_patch.cpp (building variants &lt;= 13 samplers), render/props.cpp:PropRenderer::setLookTrees (foreground 3D -&gt; mid LOD -&gt; 12-tri impostor), render/assetmodels.cpp (LRU trimCache & in-place setTextureMaxSide) – v280_features_test | same (game/settings.cpp + game_editor.cpp:editorFrame) | n/a (device-side look & asset cache) | – |
<!-- audit:end -->

---------------------------------------------------------------------------------------------------------------------

## 6. Architecture in the code

### 6.1 Modules

```
 src/patch/        fs_patch     the format, refs, the applier, the on-device store        needs: world core platform
   format.{h,cpp}     PatchDoc, Op, Ref, Asset; JSON ⇄ struct; container ⇄ doc; compaction; validation of a document
   ref.{h,cpp}        resolve(Ref, PatchWorld&) → target | orphan; refresh
   apply_net.{h,cpp}  applyNet(WorldChunkJson&, ops, ctx); net overlay (new/closed edges for the route graph)
   apply_tile.{h,cpp} applyTile(UnpackedTile&, ops, ctx): lists, rasters; marks what must be regenerated
   apply_region.{h,cpp} rails, stops, lines, services
   content.{h,cpp}    registries fed by content ops: lessons, routes, yards, events, prices, notes, rules
   arearules.{h,cpp}  the areas with rules, a grid over them; queried by sim (traffic amount, pedestrians, events)
   store.{h,cpp}      patches on the device (plat::blobs), the list, sent states; upload (as mapreports)
 src/worldgen/     fs_worldgen  generators (translations of the original's tools/mapgen)   needs: world sim core
   roadmesh, roadside, median, islands, streetpaint, paths, roadextras      → ground / mark / struct triangles
   terrain (conform), elevation (heights along new lines), control (roles, programmes), signs (placing)
   buildings (footprint + roof → walls and roofs), facadedetail, parking, greenery, lamps
   tilepatch.{h,cpp}  mask (which baked triangles go) + the regenerated meshes of one tile, as plain arrays
 src/editor/       fs_editor    the editor without any UI                                  needs: patch worldgen render engine sim world
   session   (op log, cursor, undo/redo, autosave)      schema   (kinds, properties, affects)
   pick, proxies, select, snap, measure, validate       regen    (dirty sets, sliced jobs, World::replace, retile)
   camera    (top/orbit/walk; FlyCam reused)            tools/   road, section, junction, sign, signal, area, building,
   gizmo     (handles as data + hit tests)                       facade, terrain, rail, transit, parking, car, route, lesson
 src/ui/editor/    (in fs_ui)   screens on the kit: shell, inspector, layers, list, library, signs, programme,
                                section strip, patches, settings, first use; web/css/editor.css
 external/progressive-engine/src/engine/gltf.{h,cpp}        the .glb loader (static meshes) – built (B4), with render/assetmodels, patch/assets, editor/tools/{asset,polyhaven}, ui/editor/assets
 src/game/game_editor.cpp       the hub's part: state `edit`, entering/leaving, frame, wiring of hooks
 tools/dev/patchtool.cpp        check · merge · refresh · add/remove (index) · convert (json ⇄ container) · to-observed
 tools/dev/fs_bake.cpp          map + patches → a modified part            tools/dev/maptool.cpp   segment · combine
 tools/diff/worldgen_*.ts       run the original's meshers under node for the comparison tests
```

What exists after the foundation (F1–F3): `src/patch/{format,apply,attach,store}`, `src/editor/{session,schema,
pick,camera,editor}`, `src/ui/editor/{texts,shell}` with `web/css/editor.css` and `web/lang/editor/`,
`src/render/tiles_patch.cpp` (retile, masks), `src/game/game_editor.cpp`, `tools/dev/patchtool.cpp`,
`tools/editor-texts.mjs`; since S5 also `src/patch/store_upload` (sending), `src/editor/patches.cpp` (the
editor's side of the manager), `src/ui/editor/{icons,patches}`, `plat::pickFile`; since S4 `src/editor/tools/signal*`, `src/ui/editor/programme`
(kinds with an inspector of their own hang into the shell by `ShellHost::inspectors`); since S7 `src/patch/arearules`,
`src/editor/tools/area*`, `src/ui/editor/areas` (a tool that takes the taps: `ShellHost::placeTap`, `toolBar`, `outlines`;
entries and panels of "More": `ShellHost::more`, `panels`); since S2 / R1 also `src/editor/tools/{road,roadregen}`, `src/world/routeoverlay`,
`src/worldgen/{meshacc,parking,roadmesh}` (`worldgen` needs `world` and `core` only). The applier is one file (`apply.cpp`) until rails and services join it; the kit is still
the shell's own helper (`Shell::button` and the classes of `editor.css`) and becomes `kit.{h,cpp}` when a second
screen needs it (S1). `src/editor/pick.cpp` uses `ui/mapreport.h` (`pickMapSpot`), so `editor` links `ui` as well –
tests of the editor link everything.

Dependency rule: `patch` knows nothing of rendering or the editor – every game links it; `worldgen` knows nothing of
the engine (arrays in, arrays out) – the bake tool links it without a GPU; `editor` has no `dom::El` – it is tested
headless; only `ui/editor` and `game_editor.cpp` see both sides.

### 6.2 What changes in the existing code – honestly

| Where | Change | Size, risk |
| --- | --- | --- |
| `src/world/world.{h,cpp}` | **built (F2):** `World::replaceBegin(put, dropEdges)` / `replaceEnd()` – in two steps, so that listeners are told what went before what came, exactly as when a chunk is dropped and another added; built from the private `addEdge`/`completeNode`/`indexEdge` plus a single-edge removal (`takeEdge`); junctions the change does not name are made whole again from what the world knows of them (`World::nodeRecord`), without the roads that were dropped; signal records replaced in place. **Built (R2, N1):** ids for patch-made roads **appended** after the map's counts (`MapIndexJson.nodes/edges`) in op order (`PatchSet::numberNet`), so files that name roads by number stay valid | M; the "gone things stay valid until the next removal" contract (`world.h:15`) is kept; junction recomputation for neighbours is the subtle part |
| `src/world/loader.{h,cpp}` | **built:** `patchChunk` before a chunk is taken apart for the world; `edit(put, dropEdges)` that tells the listeners (gone, then come); `map.json` `patches`; `file(path)` for patch files and for the editor's re-reading of a chunk. **Built (N3, N4 – 2.4.0, lane t):** the region files (rails, stops, lines, timetables) made anew from the map's and the patches' by `patch::applyTransit` where the game reads them (`game/railedit.h`) – not in the loader | S–M |
| `src/world/netfile`, `routegraph`, `routeoverlay` | **built (S2):** `RouteOverlay` (`src/world/routeoverlay.{h,cpp}`) changes the game's own `RouteGraph` (made from the shared const `NetData`, which stays as it is) way by way and remembers what a way was: `follow(lanes, edge)` puts a loaded road in as its lanes are now – length 0 for a direction that cannot be driven, seconds at the new limit, `RG_NO_ENTRY` for a closed road, the new array `RouteGraph::no` (who may not use the way; `routeFor.noUse` / `LaneGraph::noUse` say what the vehicle is) – with the turns of every way that arrives at its ends; `closeEdge`, `appendEdge` (a patch's new road gets the first number after the map's own, so files that name roads by number stay valid) and `put` for N1; `flush` makes the turn lists anew only when a turn changed. The game (`Game::routeOverlay`, `editorRoadsCame`) feeds it from a map listener after the lanes: every road that comes – by a chunk or by an edit – and is patched (`PatchSet::netTouched`). **Limit:** a patched road enters the planner's network when its chunk has been loaded once in this session; far parts never visited are planned on as the map has them. The big map's drawing reads `NetData` and does not show closures yet | M; `routeoverlay_test`, `road_rules_test`, `game_roads_test` |
| `src/render/tiles.{h,cpp}`, `tiles_patch.cpp` | **built:** `patchTile` after unpack; the tile's lists as its file has them kept (`LoadedTile::base`); `retile(key)` tells the listeners the tile went, takes what they hung into its picture out again (signs, trees, lamps: when a tile really leaves they go with it, so nobody removes them himself), makes the lists anew through `patchTile` and tells the listeners it came; `mask(key, layer, gone)` takes triangles out of a layer's mesh by the middle of each (the whole index is kept for un-masking; `maskedIndex` is the plain function). **To come (R1, R5):** `build` split into terrain / cover texture / one layer mesh, callable again for one tile; **overlay meshes** per tile and layer | M–L; this file already needs `-O1` under Emscripten (`CMakeLists.txt:74-77`) – keep new code in a new file `tiles_patch.cpp` |
| `src/game/game.{h,cpp}`, `game_frame.cpp` | state `edit`; `onTile` made re-entrant for one tile (it is the single door already, `game.cpp:823`); the "Edit" button's host callbacks; `// --- editor ---` field block | S |
| `src/ui/worldtap.{h,cpp}` | a third button and host callback `edit(GroundPoint)`; `allowedEdit()` | S |
| `src/ui/mapreport.cpp` | `pickMapSpot` delegates to `editPick` | S |
| `src/sim/follow.h`, `signals`, `traffic`, `pedestrians`, `roadevents`, `rail` | follow `MapLoader::edit` (mostly free: it is the add/remove path); `SignalSystem` re-reads one controller; traffic amount, pedestrian and event queries ask `arearules`; `RailNetwork`/`RailTraffic` rebuildable at run time; cars on a removed road are taken out (as when a chunk leaves) | M in sum; each a small local edit |
| `src/sim/signals`, `world/lanes`, `sim/rules`, `autodriver`, `traffic` | signal groups per turn (slice N5 only) | L, behavioural risk – late, own release |
| `src/game/nav.h`, `routepresets`, `lessonplaces`, `ui/stage`, `ui/lessonroutes` | `LESSONS` and the set routes become registries = built-in + content ops | M; many readers of a `const` vector |
| `src/render/signs`, `signart` | two-sided posts, shield/board templates, plates from SVG assets | M |
| `src/render/props`, `parked` | new object kinds (mirror, bollard, bench, placed car, imported model), per-tile update of one list | M |
| `external/progressive-engine/src/platform/plat.h` (+ web, native, sdl) | `saveFile`, `pickFile`, `blobs()`, share on Android | M (three hosts; `library_fahrsim.js`) |
| `src/engine` | `.glb` loader; outline pass for the selection; aerial drape as a material patch (GLSL captured the project's way – `tools/glsl`, `gamePatch`) | M–L |
| Original repository: `tools/`, `server/` | tile format v3 (owner runs, building ids) in the map build; `observed-terrain.json`; server endpoints | M each, other repo |

The invasive parts are three: **(1) `worldgen`** – thousands of translated lines that must match the original's
output; **(2) the route-graph overlay**, because structural network edits reach route planning; **(3) the tile
manager's split and masks**. Everything else is additive or a local edit.

### 6.3 The shared applier

`applyNet`, `applyTile`, `applyRegion` are pure: records in, records out, plus a report and a "needs regeneration"
list. They take a `PatchContext` (the resolved refs, the patch-made ids, the area grid, the rules) that is built once
per map + patch list and extended when patches change. The loader passes the base chunk/tile through them before
anybody sees it; the editor keeps the **base** records of what it has dirtied (chunks: the JSON; tiles: the lists and
rasters, not the meshes) and re-applies from base after every step – so "apply at load" and "edit live" cannot
disagree, and undo is re-application. The bake tool is a loop around the same calls and `worldgen`.

### 6.4 Tests (native, headless – `tools/t.sh <name>`)

| Layer | Tests | Checks |
| --- | --- | --- |
| Format | `patch_format_test` | round trip JSON ⇄ struct ⇄ container; unknown fields kept; compaction; schema refusals; fixtures in `tests/fixtures/patches/` |
| Refs | `patch_ref_test` | resolve by number, by OSM ids, by anchor on `tests/town.h` rebuilt with shuffled numbers and shifted geometry; ambiguity → orphan |
| Applier | `patch_apply_test`, `patch_conflict_test` | every op kind on the test town and on one real chunk + tile (`game_realmap.h`); the conflict table of 3.4 line by line; idempotence (apply twice = once) |
| World | `world_edit_test`, `routeoverlay_test`, `road_rules_test` | `replace` keeps neighbours' junctions right; lanes, signals, spawn roads follow; cars on a road that changed; the route overlay finds a way over a new road and round a closed one, and a way taken back is what it was; traffic, people on foot, the rule monitor's limit, the navigation follow a road's rules at once |
| Worldgen | `worldgen_road_test`, `…_bldg_test`, `…_terrain_test` + `tools/diff/worldgen_*.ts` | the C++ mesher against the original's on the same block (counts, bounds, sampled vertices within tolerance – the project's comparison method, `docs/PORT.md`) |
| Tile patch | `tile_patch_test` | mask + overlay: no triangle of the old road left in its footprint, none lost outside; un-mask restores the index buffer bit for bit |
| Editor | `editor_session_test`, `editor_pick_test`, `editor_select_test`, `editor_validate_test`, `editor_regen_test` | undo/redo to the same bytes; picks on a test scene return kind + ref + sub; each finding and its fix; the dirty set and what was rebuilt per op kind |
| UI | `editor_ui_test` | the screens through the in-memory DOM: tap "Edit" → inspector shows the thing; change a value → an op; sign changer, programme strip, section strip by their model functions |
| Game | `game_editor_test`, `game_roads_test` | drive → tap → Edit → change a limit → Done → the patch is stored, the rule monitor sees the new limit after leaving; on the real map with the car driving itself: a limit and a closure made in the editor hold in the HUD, for the autopilot, the navigation and the planner's network without loading anew; a wider road is meshed anew in its tiles |
| Server | (original repo) `server/tests/patches.test.ts` | the endpoint table of 3.7 |
| Browser | `tools/dev/shot.mjs` steps | one picture per slice of the editor on a phone-sized view (slow: one browser at a time) |

### 6.5 The build's constraints

- **One binary in the browser**: every free function in `fs::` must be unique across all files – the editor adds
  hundreds of helpers. Rule for all editor code: sub-namespaces `fs::patch`, `fs::gen`, `fs::ed` and anonymous
  namespaces for file-local helpers; before adding a free name in `fs::`, `grep -rn "name(" src`.
- **Translations of `tools/mapgen` keep the original's names** (PORT.md) but live in `fs::gen`, since several
  (`buildTerrain`, `addLamps`, `clearSigns` …) would meet names the game already has.
- **PCH / ccache**: no `__has_include` switches; a layer includes what exists. New layers (`patch`, `worldgen`,
  `editor`) are new folders under `src/` and become libraries by the glob (`CMakeLists.txt:145-153`); the browser
  build's layer list (`FAHRSIM_LAYERS`, `docs/STATUS.md` notes) must gain them in the commit that makes them compile
  as a whole.
- **Tests' `// LINK:` lines** name the new layers; `editor` pulls `sim`, which pulls `game` (the known rule).
- **Statics**: registries (schema, kinds, content) as `static auto* t = new …` (the exit-order rule of the brief).
- **C++26, no modules**; coroutines (`Task`) for regeneration jobs and file I/O as elsewhere; no exceptions across
  the applier's API (reports instead).
- **Memory while building**: `worldgen` files are large translations – keep them split per original file, none
  above ~1 500 lines, so that one compile fits the machine; `tiles.cpp` stays untouched at `-O1`, new tile code goes
  to its own file.
- **Binary size**: the editor is in the one binary (the browser build has no dynamic linking); estimate + 1.5–2.5 MB
  of wasm before gzip for patch + editor + UI, + 1–1.5 MB for worldgen. Acceptable; the language files and CSS are
  lazy.

---------------------------------------------------------------------------------------------------------------------

## 7. The plan

Sizes: S ≈ a day of an agent, M ≈ 2–3 days, L ≈ a week, XL ≈ two weeks or more (on this machine, builds in turn).

### 7.1 Foundation – one agent, alone, in this order (nothing else can start before F3 is merged)

| Slice | Content | Size | Testable result |
| --- | --- | --- | --- |
| **F1 Patch core** ✔ | `src/patch`: `format` (both encodings, unknown members kept, compaction, `describe`), `apply` (`PatchSet`: refs for edge/node/signal/sign/object/tree by number, source ids and place; `set` on the network's records, `set add del` on the tiles' lists, `area` rules that are road attributes – zone, limit, urban, lit, access –, notes, the report), `attach` (the listed patches into the loader); hooks `MapLoader::patchChunk`, `TileManager::patchTile`; `map.json` `patches`; `tools/dev/patchtool` (check, add, remove, list, convert, describe; merge and refresh come with S5) | L | `patch_format_test`, `patch_apply_test`, `patch_load_test`; `patchtool check` on the real map |
| **F2 World edit API** ✔ | `World::replaceBegin/replaceEnd` + `nodeRecord`, `MapLoader::edit`, `TileManager::retile` (with the tile's base lists) and `mask`/`maskedIndex`, `SignalSystem::reread`, `plat::saveFile` (browser download; natively `FS_SAVE_DIR` and a list for tests). Moved to the slices that first need them: appended ids and the route overlay (S2/N1), the split of `TileManager::build` (R1/R5), `pickFile` (S5: importing a patch file) and `blobs()` (R5/B4: binary sections) | L | `world_edit_test` (the changed world equals a world made at once from the changed records: lanes, junction shapes, the ground under a grid of places); `editor_test` drives `retile` and `MapLoader::edit` with the real tile manager and loader; `tile_mask_test` |
| **F3 Editor shell** ✔ | `src/editor`: `session` (steps, undo/redo, kept on the device after every step), `schema` (sign, lamp, tree, road), `pick`, `camera` (orbit and top view; the fly camera is not wired in yet), `editor` (select, set, move – also into another tile –, delete, add, duplicate, layers, undo/redo, Done, the road path through the chunk's file and `MapLoader::edit`); `src/ui/editor`: `texts` (lazy, 28 languages, 68 keys) and `shell` (bar, inspector with steppers / choices / text, panels for add, layers and changes, the questions of Done and leaving, tap / drag / pinch, "Move" + drag instead of a 3D gizmo, a ring as the mark of the selection); `src/game/game_editor.cpp` (state `edit`, "Edit" on the tap bar, the setting `editor`, the player's patches at load); hidden in the SDL window. Not yet: box/multi selection, a 3D outline, per-change revert in the Changes list, first-use cards | XL | `editor_test` (session, camera, texts, pick, every change and its undo, the road's limit, Done, the next start, the screen pressed through the in-memory DOM), `game_editor_test` (on the real map: tap → Edit → sign, tree, lamp, limit → Done → file and store → the game started again has them) |

F1–F3 touch the hub, the loader, the tile manager and the platform – files everybody else needs – which is why one
agent does them serially. Together they are already a (small) usable editor.

### 7.2 Parallel lanes after the foundation (up to three agents)

Each lane owns files; shared files (the schema table, `game_editor.cpp`, CSS, language files) get **one file per
slice** that the shared file merely lists (`schema_road.cpp`, `tools/road.cpp`, `editor/road.css`,
`i18n-extra/editor/<slice>/<code>.json`), so lanes never edit the same lines.

| Lane | Owns | 2.2.0 | 2.3.0 | 2.4.0 | 2.5.0 | 3.0.0 |
| --- | --- | --- | --- | --- | --- | --- |
| **A – roads and generation** | `src/worldgen/**`, `src/editor/tools/{road,section,junction,terrain,rail}*`, `src/ui/editor/{section,junction,strip}*`, `tools/diff/worldgen_*` | S2 | R1, R3, R5 | (R1 stage 2: buildings' generator for B1) | N1, N2, N3 | G6 |
| **B – things** | `src/editor/tools/{sign,object,tree,building,facade,car,parking}*`, `src/ui/editor/{signs,library,facade}*`, `external/progressive-engine/src/engine/gltf*`, `src/render/{signs,signart,props,parked}` edits | S1, S3 | R2 (UI on A's generator), R4 | B1, B2, B3, B4, B5 | N4 | G5 |
| **C – patches, rules, game** | `src/patch/{store,content,arearules}*`, `src/editor/{validate,measure}*`, `src/editor/tools/{signal,area,route,lesson}*`, `src/ui/editor/{patches,programme,areas,lessons}*`, `tools/dev/{patchtool,fs_bake,maptool}.cpp`, the server branch | S4, S5, S6, S7 | R6, T1 | (T1 continues) | N5, N6, N7 | G1, G2, G3, G4 |

### 7.3 The slices

| Slice | Content | Size | Needs | Release |
| --- | --- | --- | --- | --- |
| **S1 Signs** ✔ | sign changer, catalogue, combined, two-sided, custom shields and boards, delete; rules proposed with signs; the game's own signs (`signs.json.gz`) changeable – as built: 5.6. With it the first of S3's kinds: mirror, bollard, bench, bin, and parked cars as things (`parked`: select, colour, model, move, delete, add; the collision walls follow – `patchCarWalls`). Round 2: the signs a changed rule asks for, a plate replaced on many posts. one-way signs as a rule. Left: priority signs as rules (R3). Tests: `editor_signs_test`, `game_editor_signs_test` | M–L | F | 2.2.0 |
| **S2 Road rules** ✔ (roads) | **built:** the road inspector – name, number, limit per direction, zone 30/20/10/7/5 (brings its limit), direction (both / one way either way) and lanes per direction, access (`ac`), closed, no motor vehicles / lorries / buses / bicycles / pedestrians (`no`), built-up, lit; several roads selected at once ("Select several" of the bar – lane B's panel –, "up to the junctions", "whole street" in the road's inspector), one change = one step with one `set` per road, "mixed" where they differ; bit keys in the applier; the route overlay; the navigation finds its way anew after an edit. **Not yet:** junction roles and turn bans (the junction view, R3), signs that follow a rule (S1 proposes them) | M | F | 2.2.0 |
| **S3 Things** ✔ (as built: end of 4.8 – with round 2: the "Hidden" list, buildings and road paint hidden / deleted by masks, copies turned and along a road) | lamps, **road mirrors**, bollards, benches; trees single / bulk / forest area; parked cars on/off, **placed cars**; hide / delete anything incl. baked (mask); box/lasso/similar selection; copy/paste and "repeat along a line" | L | F | 2.2.0 |
| **S4 Signals I** ✔ | the programme's timeline, the times between phases, every phase (duration, colours per group, order, copy, delete), offset, the pedestrians' button and time, green-arrow plate per group, out-of-order rate, switched off by the hour, restore the map's programme, findings; live in the game (5.6 "as built") | M | F | 2.2.0 |
| **S5 Patch I/O** ✔ | patch manager (mine, on/off, go on editing, rename, download, import, delete, report with "go there", merge several into one), the settings of "Done", upload + server branch `server/patches` + CLI, `patchtool apply / merge / refresh`, regions' `patches` entry, the admin's commands (3.6), the game reading the server's word on sent patches (incl. the applied list) | M–L | F | 2.2.0 |
| **S6 Compare, notes, measure** ✔ (4.8 and 4.12 "as built") | notes, the tape with length / straight / height / slope / angle / area / road width, the snapping sheet, the picture from the air (open orthophotos, own WMS / XYZ, own picture file; over / side by side / blink; provenance into the patch) – left: the drape onto the terrain, outlines over the picture | M | F | 2.2.0 |
| **S7 Areas and game data I** ✔ (5.7 and 5.8 "as built") | area tool with rules (zones 30/20/10/7/5 with their signs, built-up, lit, traffic and people amount, lights' failure rate, no trees, who may not use the roads, road-works rate, the ground's cover – "no grass"); an area picked by a tap, its outline reshaped; a road-works site at an exact place; petrol prices per station; set routes (new, changed, deleted, the game's own switched off or laid anew) – left: see the end of 5.7 "as built" | M–L | F, S2 | 2.2.0 |
| **R1 Road generator** (stages 1–4 ✔) | **built:** `src/worldgen/meshacc`, `parking` (the bays), `roadmesh` (all of `roadmesh.ts`: surfaces, kerbs, pavements, verges, bridges, junctions, markings, arrows, crossings) – compared line by line with the original's output on 535 roads and 481 junctions of the real map (`tools/diff/worldgen_road.ts`, `worldgen_road_test`); junction areas are cut by `worldgen/earcut` – earcut 3.2.4 translated, the version the map's build uses (the engine's is three.js's copy of 3.0.2, which cuts 38 of these junctions into other triangles); `TileManager::overlay`; the editor's live regeneration of a changed cross-section and the same at load for whoever plays with the patch (`roadregen`). Round 2: `streetpaint` and `median` (compared with the original's output on every road and junction of the chunk that has any, and on six roads given made-up tables, build-outs, zigzags and texts), `roadside`'s `kerbedBox`, bridges' structures in the overlay, junctions' corners and stop lines that follow a wider road (4.9 "As built"). **To come:** `islands` (it needs OpenStreetMap's areas and tags) and `roadside`'s frontage (its walls and trees are the tiles' lists: with G6 – 5.5 "as built (2.4.0)"), terrain conform (R5), time slices | XL | F2 | 2.3.0 |
| **R2 Cross-section editor** ✔ (5.5 "As built (R2)", "(2.3, lane A)", "as built (2.4.0)": presets, quick fixes, widen to the picture; bus lanes and buses-only streets: "as built (2.4.0, lane u)"; 2+1 roads: "as built (2.5.0, lane z)") | the section strip, presets, width handles, parking strips, kerbs, verges, cycle lanes, **remove separation**, one-way ↔ two-way, lane counts, quick fixes | L | R1 (the strip and its model can be built before R1 lands) | 2.3.0 |
| **R3 Lines and junctions** ✔ (5.5 "As built (R3)", "(2.3, lane A)", "as built (2.4.0)": the line moved / aligned, the cuts, crossings' width, mouths, road texts, zigzags, marks dragged; left: the elevation profile (N2) – see there) | centre-line handles, shift/align to picture, split/join/weld, junction view (cuts, radii, turn matrix, crossings, **zebras**), along-the-road strip, calming | L | R1 | 2.3.0 |
| **R4 Pavements, paths, parking fields** (✔ – 5.5, 5.7, 5.8 "as built (R4)"; driveways and lowered kerbs along a pavement: 5.5 "as built (2.4.0)") | add pavement / change width as its own flow, pedestrian ways as `path` things, parking fields and bays (car/bus/disabled), cover edits (remove grass, paved) | M–L | R1 | 2.3.0 |
| **R5 Terrain** ✔ (5.8 "As built (R5)") | brushes, mountain, ramps, roads keep/follow, raster ops and sections; the ground sunk under a road, the validator's finding | M–L | F2 | 2.3.0 |
| **R6 Validation** ✔ (4.8 "As built (R6)") | the findings table of 4.8 with fixes, "fix all on this road" | M | R2, R3 | 2.3.0 |
| **T1 Bake tool, stage 1** ✔ (3.5 "As built (T1)", docs/BAKE.md) | `fs_bake`: attributes, lists, rasters, masks, regenerated roads → a modified part; the port **reads** modified parts (the 2.2-list item "version picker / map parts" in its minimal form). Built: `world/mappart` (tar, manifest, `PartFiles`, net diff, the choice), `editor/bake` (`BakeWorld`, `bakedTile`, `bake`, `proveBake`), `tools/dev/fs_bake`; tests `mappart_test`, `bake_test`, `bake_realmap_test` (CI) | L | R1, S5 | 2.3.0 |
| **B1 Buildings** ✔ (4.8 "Buildings made anew", with "2.4.0") | pick by ring, move/rotate/scale with facades re-laid, delete, colours/styles, roof types and forms, new house from a footprint on the picture | L | F, `worldgen/buildings` | 2.4.0 |
| **B2 Facades** ✔ (4.8 "Buildings made anew", "2.4.0": the wall view) | wall view: windows (grid, sizes), doors, steps, balconies, shop fronts | M–L | B1 | 2.4.0 |
| **B3 Collision** ✔ (5.8 "As built (B3)") | Collision layer, per-object on/off, add/delete shapes | S–M | F | 2.4.0 → 2.3.0 |
| **B4 Assets** ✔ (5.4 "As built (B4)"; lane G) | `.glb` loader, texture import, licences, library, place / replace model and texture, stamps, Poly Haven (link + import; API panel if allowed – it is: built) | L | F | 2.4.0 → 2.3.0 |
| **B5 Patterns** ✔ (4.8 "Patterns (B5)") | fill area, mirror, copy cross-section / facade to selection, named stamps | M | S3 | 2.4.0 → 2.3.0 |
| **N1 New roads** ✔ (5.5 "As built (N1, N2)", as built (2.4.0)) | draw roads and **autobahn** (dual carriageway presets, ramps, merges), new junctions with generated control (`control`, `signs`, `elevation` translated), route overlay for new edges | L–XL | R1, R3 | 2.5.0 → 2.4.0 |
| **N2 Bridges and tunnels** ✔ (5.5 "As built (N1, N2)", as built (2.4.0)) | bridge decks and ramps as handles, fix/place bridges; tunnels: portals, tube, an opening in the terrain mesh | L | N1 | 2.5.0 → 2.4.0 |
| **N3 Rails** ✔ (5.8 "As built (N3, N4)", as built (2.4.0)) | track drawing, switches, single ↔ double, level crossings, fix rails on bridges | L | R1 | 2.5.0 → 2.4.0 |
| **N4 Stops and lines** ✔ (5.8 "As built (N3, N4)", as built (2.4.0)) | new stop and its look, lines: new, re-route, remove a stop with/without objects, headway timetable | L | N3 | 2.5.0 → 2.4.0 |
| **N5 Signals II** ✔ (5.6 "as built (2.4.0, N5)", with solid lines between the lanes; left: bus lanes – see there) | signal groups per turn: separate arrows, the heads to match | L | S4 | 2.5.0 → 2.4.0 |
| **N6 Bake, stage 2 + export** ✔ (3.5 "As built (N6, 2.4.0)", with rails, stops and lines; docs/BAKE.md "Rails, stops and lines" – left: a region's entry in map-assets' `index.json`; the pipeline drawing `observed-facades` of added houses; a deleted track's ballast in the cover) | buildings, rails, far view in `fs_bake`; `patchtool to-observed`; `observed-terrain.json` in the pipeline | L | T1, B1 | 2.5.0 → 2.4.0 |
| **N7 World-wide rules** ✔ (2.3.0, lane H) | the rules sheet, scopes, generators reading rules, preview – as built: 5.8 "World-wide rules". Tests: `patch_rules_test`, `editor_rules_test`, `game_editor_rules_test` (real map) | M | R1 | 2.3.0 |
| **G1 Lessons** ✔ as built (2.5.0) – 5.8 "Lessons and test places as built (G1, 2.5.0)" | lesson editor (new, override existing), test places / yards from the kit, exam routes | L | S7 | 3.0.0 → 2.5.0 |
| **G2 New map** ✔ as built (2.5.0) – 5.8 "New map as built (G2, 2.5.0)" | `"base": "empty"` maps, the new-map flow, sharing | M–L | N1, R5 | 3.0.0 → 2.5.0 |
| **G3 Segmenter / combiner** ✔ as built (2.5.0) – 5.8 "Maps' segmenter / combiner" as built (G3, 2.5.0), docs/MAPCUT.md | the overlap page, plans, `maptool segment/combine` | L | T1 | 3.0.0 → 2.5.0 |
| **G4 Server workflow** ✔ (as built (2.5.0): 3.7 "As built (G4)") | review queue in the game's admin panel (look on the map, report, download, accept/reject with a note, part of the map, delete, merge the chosen into one file), the player's game reading the state and the note, the applied list naming the account, credits in "About"; `net/patchreview`, `ui/patchqueue`, tests `net_patches_test` (CI "Real server (patches)"), `game_review_test` (CI "Real map") | M | S5 | 2.5.0 |
| **G5 Editor on SDL / Android** ✔ (5.9 "As built (G5, 2.5.0)") | the native painter for the kit's subset (2.4's page painter), file dialogs, share, the view's gestures; the apps' CI runs through the editor. Test: `game_editor_native_test` | L | the SDL track | 3.0.0 → 2.5.0 |
| **G6 Tile format v3** (steps 1–3 of the plan as built, 2.6.x maps) | owner runs and building ids from the map build; exact masks and building refs | M | original repo | the record, its reader and the generators' owners in 2.6.x (no tile is written with them yet); the bake writing them, the exact masks and the map build: below ("G6 – tile format v3") |

**2.2.0** = F1–F3 + S1–S7: a complete loop (tap → edit → file/server → admin lists it → everybody has it) over
everything that needs no new triangles. **2.3.0** = the road release. **2.4.0** = buildings and assets.
**2.5.0** = building networks, transit, the full bake. **3.0.0** = the game builder.

#### G6 – tile format v3: not landed in 2.6.0; the plan (lane n, 2026-12-09)

Looked at for 2.6.0 and left: a format change proven only on the few tiles a bake writes, with no map build to make
the other half (the tiles of the map itself), would be a half-landed format – and on this machine nothing of it could
be compiled or run outside CI. What is needed, in the order it can be built and proven:

1. **The record.** A tile of v3 has, beside what v2 has (the header's `v` is 3; a v2 reader ignores sections it does
   not know, so a v3 tile opens in 2.5): per mesh layer `ground`, `mark`, `struct` a section `<layer>_own` – runs
   `(owner, triangles)` over the layer's triangles in the order of its index, `owner` = 0 (nobody: terrain skirts,
   what the build cannot say), `1 + 2·edge` (a road), `2 + 2·node` (a junction), numbers of the map's net;
   `bldg_own` – runs `(building id, triangles)` over `bldg` (and `fdet_own` over the details), the id the pipeline's
   (`observed-buildings.json`'s key: the OSM way or relation); `collId` – the building id of every ring of
   `collPts` / `collCnt`. Runs, not a number per triangle: a tile has ~10⁵ triangles and ~10³ owners.
2. **The generators say who owns a triangle** (`worldgen/meshacc`): `MeshAcc::tri` appends the owner that is current
   (`gen::OwnerScope owner(ts, 1 + 2·e.id)` round `mesher.edge`, `markings`, `crossingsOf`, `streetDetailOf`,
   `medianOf`, `treeBulbsOf`; `2 + 2·n.id` round `junction`, `streetDetailAt`) – the same change in
   `tools/mapgen/meshacc.ts` of the original (`TileData.own`), which is the pipeline's half: a branch of
   `driving-simulator.ts`, merged with the next full map build.
3. **The reader** (`world/tilefmt`): `UnpackedTile::owners(layer)` → the runs (empty for v2); `tileKey`-independent,
   tested by `tile_v3_test` (a made-up tile written with runs and read again; a v2 tile reads as before).
4. **Exact masks** (`TileManager::mask`, `RoadRegen::apply`, `tools/baked.cpp`): where a layer has runs, the triangles
   whose owner is a road or junction marked go – by their number, not by their middle – and only triangles of owner 0
   are still asked by footprint (`masked(x, z)`); a building's ref is its id (`{"k":"building","id":…}`), found by
   `bldg_own`, where a tile has it – else the footprint match of 4.8. `mask_exact_test`: two roads side by side, one
   made anew – no triangle of the other goes, none of its own stays.
5. **fs_bake writes v3** for the tiles it writes: the triangles of what was made anew have their owner from the
   generators (2), the tile's own keep theirs (a v3 tile) or get 0 (a v2 tile: the bake cannot know); buildings made
   anew get ids above the pipeline's (`1e12 + n`, as roads made by patches are numbered after the map's). So an
   edited region is exact where it was edited before. `bake_v3_realmap_test`: a street widened, baked, the part
   opened, the street narrowed again – every triangle of the first bake's road is masked, a CI picture shows no sliver.
6. **Buildings follow the ground** (5.11's left-over) and frontage per road (R1's `islands` and frontage) become
   possible with 1–5: a building's triangles are known by its id, a hedge's by its road.

Proof on this machine is possible for 2, 3, 5 and for 4 on baked tiles; 1's other half and "every tile of the map
has runs" need a map build (docs/STATUS.md: not possible here).

**As built (2.6.x, maps) – steps 1–3** (`src/world/tileown.{h,cpp}`, `src/worldgen/meshacc.{h,cpp}`, `RoadMesher::build`;
test `tile_v3_test`):

- *The record* (1) as above: `<layer>_own` u32 pairs (owner, triangles) for `ground`, `mark`, `struct`; `bldg_own` /
  `fdet_own` triples (id high, id low, triangles) – an OSM way's id and a patch's house (`1e12 + n`) beyond 32 bits;
  `roadOwner(e)` = 1 + 2e, `junctionOwner(n)` = 2 + 2n; header `v` 3 (`TILE_V3`).  *Safe for every reader:* 1.7.7's
  `unpackTile` (ts:src/world/tilefmt.ts) and the port's read a section only when asked for it by name and nobody reads
  `v`; `tile_v3_test` reads every v2 section of a v3 tile the same as of the v2 tile.
- *The reader* (3): `ownerRuns(tile, layer)` – empty for v2, and empty where the runs do not add up to the layer's
  triangles (the layer is then read as v2: a v3 file baked by a tool that does not know the runs cannot mislead);
  `keptRuns` – the runs of what a mask keeps (a mask keeps the triangles' order); `runsOf` / `perTriangle`.
- *The generators* (2): `gen::currentOwner()` / `gen::OwnerScope` (one per thread); `MeshAcc::tri` notes the owner of
  each triangle in `MeshAcc::own` beside `idx`; `RoadMesher::build` opens a scope round each road (its surface,
  pavements, kerbs, bridges; its markings) and junction, and round each crossing's bars.  What other generators make
  (street detail, medians, the tiles' walls) is owner 0 – "nobody", which a mask asks by footprint as today.
- *Kept safe meanwhile:* `bakedTile` drops a layer's `<layer>_own` when it writes the layer anew (until step 5 writes
  them, stale runs could name triangles that moved).

**Left for the next round (steps 4, 5, 6 – in this order):** `RoadRegen::apply` hands its overlay meshes' owners on
(a geometry attribute of the overlay, or a list beside it); `bakedTile` writes `<layer>_own` for the layers it writes –
the tile's own triangles by `keptRuns` over the masked index (`LoadedTile::fullIndex` holds the whole one), those made
anew by their generators' owners – and sets `v` 3; `LoadedTile` keeps the runs it was read with; `TileManager::mask` /
`RoadRegen::apply` / `tools/baked.cpp` take a road's or junction's triangles by owner where a layer has runs (owner 0
still by footprint); `mask_exact_test`, `bake_v3_realmap_test` (CI) as above.  Each needs a CI round of its own; none
needs a map build.  The pipeline's half (1, `tools/mapgen/meshacc.ts` – `TileData.own`) waits for the next full map
build.

### 7.4 Risks

| Risk | Why it matters | Mitigation |
| --- | --- | --- |
| The mesher port (R1) is large and must match the original | a visible seam between baked and regenerated road would spoil the main feature | faithful translation with comparison tests per file; overlay meshes use the tiles' own materials; ship R1 only when a regenerated untouched road is indistinguishable in a picture diff |
| Masking roads without owner data | triangles of a neighbouring path or a crossing road may be taken with the road, or slivers left | footprint from base records with a tolerance; regenerate the neighbours in the dirty set; G6 makes it exact |
| Structural edits and the route graph | tours, trips, bus lines plan on `net.bin`, which the game shares as const | the overlay is consulted in one place (edge enumeration); bus lines over a deleted road are reported, not silently broken |
| Memory on phones | editing adds proxies, overlays, base copies, the aerial texture | the budgets of 4.10 with a meter; proxies and base copies only near the camera; "freeze the world" drops traffic |
| Refs after a rebuild | a patch applied to the wrong road is worse than one not applied | three keys, strict thresholds, orphan instead of guess, a report the admin must read; `patchtool check` in CI for listed patches |
| Overlay cost for players | a heavily patched area regenerates at tile load on every device | "bake recommended" flag, budgets, T1 early (2.3.0) |
| 24 000 translated strings | quality and effort | section 5.10; the glossary first |
| UI scope ("like Blender") | endless | parametric things and imported models, not a mesh modeller (8.2) |
| SDL/Android cannot show the UI | the editor would be missing there | browser first; kit restricted to a paintable subset; G5 |
| Licences of what users bring | the project and its map must stay free | licence required per asset and source; not-free stays on the device; provenance in the patch |

---------------------------------------------------------------------------------------------------------------------

## 8. Open questions – and what in the request needs another shape

### 8.1 Questions for the user (each with the recommended answer)

1. **What is the first release?** Recommended: **2.2.0 = the editor without road-mesh regeneration** (signs, lights,
   rules, zones, trees, objects, cars, prices, routes, notes, compare, hide/delete, download/upload/apply), **2.3.0 =
   roads**. The alternative – wait until roads are editable – delays everything by the mesher port.
2. **Port the map mesher to C++ (shared by game, bake tool, later the whole pipeline) or write a simpler
   editor-only mesher?** Recommended: **port it**. A second mesher would make the editor's preview differ from the
   baked map, and the port is the kind of work this project has done a hundred times.
3. **Whose patches does a player see?** Recommended: **only patches the admin listed in the map's index reach
   everybody; a player's own patches apply on their own device at once** (switchable). No automatic use of other
   people's uploads.
4. **Poly Haven:** (answered by their terms, 2026-12-07: the API is free for any use, the panel is built – 5.4 "As
   built (B4)".) Import of downloaded files with a link to the site is certain (CC0). A browse panel inside the
   game needs their API terms to allow it for a project that may be used commercially. Recommended: **ship import +
   link first, add the panel only after the terms are checked** (or with their consent).
5. **Licence of uploaded edits.** Recommended: **CC0 for the edit data** (confirmed once before the first upload),
   so that the admin can merge them into the ODbL map, into the `observed` lists and upstream to OpenStreetMap
   without asking again; embedded assets keep their own recorded licences.
6. **Editor on SDL/Android in the first releases?** Recommended: **no – browser first** (phone browsers included);
   the native builds get it when the native UI painter exists (G5). The "Edit" offer is hidden there until then.
   (2.5.0: done – the apps paint the page natively since 2.4, the editor with it; G5, 5.9 "As built (G5, 2.5.0)".)
7. **Tile format v3 (owner runs, building ids) at the next full map build?** Recommended: **yes**; the editor works
   without it, but masks and building references become exact, and the cost in the pipeline is small.
8. **"Zone 5".** The map knows 30, 20 and 7 (walking pace). Recommended: **let a zone be any of 30/20/10/7/5**, where
   5 and 10 are plain limits with zone signs (as on private grounds), 7 keeps its special right-of-way rules.

### 8.2 What is infeasible as asked, or needs a different shape

| Asked | Shape proposed | Reason |
| --- | --- | --- |
| "Like Blender … edit and change everything imaginable" | parametric things (roads, buildings, signs … edited by their properties and handles) + **imported models** made elsewhere; no free vertex/face modelling of arbitrary meshes | a mesh modeller is a product of its own, is unusable on a phone, and its results could not be regenerated, validated or merged; Blender → `.glb` → library covers the need |
| "Compare with the satellite image" | **aerial orthophotos** where a state publishes them openly (0.2 m/px, 14 German states), the user's own service or files elsewhere | free satellite pictures (Sentinel-2) have 10 m pixels – no house can be drawn on them; commercial imagery may not be derived from |
| Everything live, everywhere | small edits live; large ones (a new autobahn, a mountain over many tiles) as a preview, exact after regeneration in slices, and **baked** for public use | a phone cannot regenerate square kilometres at tile-load time for every player |
| "Separate arrow for turn right" in the light's config | durations and phases in 2.2.0; separate arrow signals in **N5** | the simulation has one signal group per arm; per-turn groups change signals, lanes, rules, the autopilot and traffic |
| Tunnels: add / change / delete | flag and heights early (R3); a real tunnel (tube, portals, hole in the ground) in **N2** (built in 2.4.0: 5.5 "As built (N1, N2)") | today a tunnel is only a flag on a road – the tiles have no tunnel geometry and the terrain is a height grid without holes |
| "New map" | an **empty map** built in the editor (G2); real places still come from the pipeline and are then corrected | the pipeline needs OSM extracts, terrain and building models of gigabytes and minutes-to-hours of build – not a phone's job |
| Maps' segmenter / combiner in the game | the **overview and the plan** in the game, the work in a native tool | combining regions renumbers and stitches whole road networks and rewrites parts of 20–100 MB |
| Public-transport timetables for new lines | a simple headway timetable; real ones stay with the GTFS build | a timetable editor is its own application |
| Mountains seen from afar | visible near at once, from afar after a bake | the far view is one prebuilt file per region |
| Admin applies a patch "like adding it to the map index file" | exactly that for overlays (`map.json` / `regions.json` `"patches"`), **not** in `map-assets/index.json` `files` | 1.7.7 reads unknown part types there as tile archives |

---------------------------------------------------------------------------------------------------------------------

## 9. Every item of the request and its slice

| # | Item (the lead's list) | Where in this design | Slice | Release |
| --- | --- | --- | --- | --- |
| 1 | On by default, a switch in the settings | 3.7 settings, 5.2 | F3 | 2.2.0 |
| 2 | Tapping any place/thing offers "Edit", like teleport | 4.1, 5.2 | F3 | 2.2.0 |
| 3 | Rich, friendly UI, phone without a keyboard; like a world editor | 4.2, 5.1, 5.9 | F3, then every slice | 2.2.0 → |
| 4 | Edit anything | 4.3 pick, 4.6 inspector (schema) | F3 + per kind | 2.2.0 → |
| 5 | Build new objects from nothing or from existing ones | 5.3, 4.8 copy/stamps, 5.4 | S3, B4, B5 | 2.2.0 / 2.4.0 |
| 6 | Selection: single, multiple, area | 4.4 | F3 (single), S3 (box, lasso, similar, area) | 2.2.0 |
| 7 | Bulk changes | 4.6 | S2, S3 | 2.2.0 |
| 8 | Copy patterns | 4.8 | S3 (along a line), B5 (fill, mirror, section/facade) | 2.2.0 / 2.4.0 |
| 9 | Layers: kinds on/off, hide / delete for now | 4.7 | F3 (visibility), S3 (hide incl. baked) | 2.2.0 |
| 10 | Patch downloaded as a file | 3.7 | F3 | 2.2.0 |
| 11 | … and sent to the server if connected; settings say which | 3.7 | S5 | 2.2.0 |
| 12 | Admin applies a patch easily (a line in the index) | 3.6 | F1 (`map.json`), S5 (regions, docs), T1 (bake) | 2.2.0 / 2.3.0 |
| 13 | Editor notes at a place | 4.8 | S6 | 2.2.0 |
| 14 | Compare a place with the satellite picture | 4.12 | S6 | 2.2.0 |
| 15 | Draw a house's ground area on the satellite picture | 5.8 buildings, 4.12 (d) | B1 | 2.4.0 |
| 16 | Everything about the selected road(s) changeable | 5.5 | S2 (rules), R2, R3 | 2.2.0 / 2.3.0 |
| 17 | Overlapping / wrongly modelled pavements quick to fix | 5.5 quick fixes, 4.8 validation | R2, R6 | 2.3.0 |
| 18 | New road | 5.5 (b), 5.3 | N1 ✔ | 2.4.0 |
| 19 | New autobahn | 5.5 presets | N1 ✔ | 2.4.0 |
| 20 | One-way ↔ two-way | 5.5 (a) | R2 | 2.3.0 |
| 21 | Number of lanes (3 → 2 …) | 5.5 (a) | R2 | 2.3.0 |
| 22 | Delete the separation (grass, kerbs → one asphalt) | 5.5 (a), quick fix "make one asphalt" | R2 | 2.3.0 |
| 23 | Pavements: add, width | 5.5 (a) | R2, R4 | 2.3.0 |
| 24 | Minor (pedestrian) ways: add / delete / change | 5.5 end | R4 | 2.3.0 |
| 25 | Zebra crossings | 5.5 (c), (d) | R3 | 2.3.0 |
| 26 | Parking slots (car, bus, disabled) | 5.8 parking, 5.5 (a) | R4 (R2 for strips) | 2.3.0 |
| 27 | Zones 30 / 20 / 5 | 5.7, 8.1 q8 | S7 | 2.2.0 |
| 28 | Where the built-up area is | 5.7 | S7 | 2.2.0 |
| 29 | Street lights (static road lights) | 2.4, S2 `lit` flag, lamps as things, pattern along a road | S2, S3 | 2.2.0 |
| 30 | Road mirrors | new object kind | S3 | 2.2.0 |
| 31 | Tunnels: add / change / delete | 8.2, 5.5 (b) | R3 (flag, heights), N2 ✔ (real tunnels) | 2.3.0 / 2.4.0 |
| 32 | Bridges: fix / place | 5.5 (b) elevation strip | N2 ✔ (heights of existing ones: R3) | 2.4.0 |
| 33 | Forbid a place for pedestrians | 5.7 `peds` | S7 | 2.2.0 |
| 34 | … for cars, for kinds of cars | 5.7 `access`, S2 per road | S2, S7 | 2.2.0 |
| 35 | How much traffic a place has | 5.7 `traffic` | S7 | 2.2.0 |
| 36 | World-wide rules (grass distance, 3 → 2 lane angle) | 5.8 rules, `rule` op | N7 ✔ | 2.3.0 |
| 37 | Friendly sign changer | 5.6 | S1 | 2.2.0 |
| 38 | Combined signs | 5.6 | S1 | 2.2.0 |
| 39 | Two-sided signs | 5.6 | S1 | 2.2.0 |
| 40 | Custom (autobahn) shields | 5.6 | S1 | 2.2.0 |
| 41 | Delete any sign (zone, parking slot, anything) | `del` on every kind; baked things by mask | S1, S3 | 2.2.0 |
| 42 | Traffic lights: the times of each phase | 5.6 programme strip | S4 | 2.2.0 |
| 43 | … what it has (e.g. a separate right-turn arrow) | 5.6, 8.2 | S4 (heads, green arrow), N5 (separate arrow signal) | 2.2.0 / 2.5.0 |
| 44 | Events at a place (a light failing more often, or never) | 5.7 `event`, 5.6 | S4 (lights), S7 (areas) | 2.2.0 |
| 45 | Road-works places | 5.7 `roadworks` (a rate, per road and per area), a site at an exact place (`content` `works`) | S7 | 2.2.0 |
| 46 | Move / shrink buildings (windows follow, no overlap) | 5.8 buildings, 4.8 validation | B1 | 2.4.0 |
| 47 | New houses | 5.8 | B1 | 2.4.0 |
| 48 | Roof type / form / texture | 5.8 | B1 (type, form, style), B4 (own texture) | 2.4.0 |
| 49 | Doors, steps, window sizes, balconies | 5.8 facade | B2 | 2.4.0 |
| 50 | Replace an object | 5.4 using | S3 (built-in kinds), B4 (models) | 2.2.0 / 2.4.0 |
| 51 | Change its texture, add a new texture | 5.4 | B4 | 2.4.0 |
| 52 | Upload a new texture / object / model, e.g. from Poly Haven | 5.4, 8.1 q4 | B4 | 2.4.0 |
| 53 | Collision boxes: add / delete per object | 5.8 buildings, 4.7 Collision layer | B3 | 2.4.0 |
| 54 | Forest into an area | 5.7 | S3 | 2.2.0 |
| 55 | A bulk of trees | 5.7, 4.8 patterns | S3 | 2.2.0 |
| 56 | Remove grass from an area | 5.7 `cover` (built in S7: the tiles' cover raster at load and live; the far view with the bake) | S7 | 2.2.0 |
| 57 | A mountain (terrain) | 5.8 terrain | R5 | 2.3.0 |
| 58 | A car parked for good | 5.8 | S3 | 2.2.0 |
| 59 | Petrol prices at a station | 5.8 | S7 | 2.2.0 |
| 60 | Rails: place / fix | 5.8 rails | N3 ✔ | 2.4.0 |
| 61 | Rails: one track ↔ two | 5.8 rails | N3 ✔ | 2.4.0 |
| 62 | New stop, and how it looks | 5.8 | N4 ✔ | 2.4.0 |
| 63 | New line (public transport route) | 5.8 | N4 ✔ | 2.4.0 |
| 64 | Remove stops from a line, with or without the stop's objects | 5.8 | N4 ✔ | 2.4.0 |
| 65 | Preset routes / paths | 5.8 routes | S7 | 2.2.0 |
| 66 | A lesson: new or edit (test map or a route in town) | 5.8 lessons | G1 ✔ | 2.5.0 |
| 67 | A test place | 5.8 | G1 ✔ | 2.5.0 |
| 68 | A new map | 5.8, 8.2 | G2 ✔ | 2.5.0 |
| 69 | Maps' segmenter / combiner (overlapping regional maps) | 5.8, 8.2 | G3 | 3.0.0 → 2.5.0 |
| 70 | Measuring, snapping, validation with one-tap fixes (asked of the design) | 4.8 | S6, R6 | 2.2.0 / 2.3.0 |
| 71 | Undo/redo as the operation log that is the patch | 3.3, 4.8 | F1, F3 | 2.2.0 |
| 72 | Change the size / width of a pavement | 5.5 (a) width handles | R2 | 2.3.0 |
| 73 | Add / change road markings, road texts | 5.5 (d) | R3 | 2.3.0 |
