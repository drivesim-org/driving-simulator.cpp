# Baking patches into a map part (fs_bake, slice T1 stage 1)

A patch of the world editor works as an **overlay**: the game applies it whenever the map is opened (docs/EDITOR.md 3.5,
3.6). That is right for one's own work and for small changes. For everything public the admin **bakes** accepted patches
into a **modified part** of the map: a tar of rebuilt tiles and map files that the game loads in place of the map's own –
nothing is applied or meshed anew on the players' devices, and a 1.7.7 game can read the part too.

Overlay first, bake second (EDITOR.md 1, principle 3): the bake does not interpret a patch by itself. It opens the map as
the game does – the loader with the applier on every chunk, the tile manager with the applier on every tile, the editor's
core for the roads made anew and the baked things taken away – and writes down what the game then has.

## The admin's steps

```bash
# 1. the patch from the server (server/, the CLI of the original repository; docs/EDITOR.md 3.7)
patches get p-7kq2mz9axb -o p-7kq2mz9axb.fspatch.json
#    (optional) what it would do on this build of the map – and its refs brought up to it after a rebuild
tools/t.sh patchtool check   --map /srv/site/map p-7kq2mz9axb.fspatch.json
tools/t.sh patchtool refresh --map /srv/site/map p-7kq2mz9axb.fspatch.json

# 2. the bake: proven, then written into the map's folder
tools/t.sh fs_bake --map /srv/site/map p-7kq2mz9axb.fspatch.json [more patches …] [--title "Baunatal, pavements"]

# 3. publish the map folder as maps are published (the part is one more file: parts/N.tar, and map.json lists it)
# 4. tell the server
patches state p-7kq2mz9axb applied
```

`fs_bake` prints every operation – `baked`, or `LEFT` with the reason – and notes (for example that the network's
structure changed). Then it **proves** the bake (below); only if the proof holds does it write:

- `DIR/parts/N.tar` – the part. `N` is one more than every part `map.json` lists (`--part N` to choose).
- `DIR/map.json` `"parts"` – its entry: `{"n", "file": "parts/N.tar", "type": "modified", "tiles": [...], "maps": [...],
  "title", "patches": [ids]}` (an entry of the same number is replaced).
- `DIR/patches/<id>-rest.fspatch.json` – what stage 1 cannot bake, per patch that has any, listed in `map.json`
  `"patches"` like any overlay patch (`patchtool list` shows it). Its operations name the things of the tiles' lists by
  their place only (the bake renumbers the lists), and what the baked operations made by the map's numbers.
- A patch the map listed as an overlay and that is in the part now is taken off `"patches"` (it would apply twice); its
  file stays.

Options: `--dry` (report and proof, nothing written), `-o OUT.tar` (the tar there as well), `--no-verify` (no proof),
`--type unstable` (a test build: the game loads it only with `?part=unstable` or `?part=N`).

**Every bake holds the part it was baked over.** The bake reads the map with its current part (the newest), so the new
part has all its tiles and map files – those the bake wrote anew, and the others taken over as they are stored. The newest
part alone is the whole state of the map; older parts can be deleted once the new one is published.

**After a full rebuild of the map** the parts are of the old build: take them off `map.json`, bring the patches up to the
new build (`patchtool refresh`) and bake them again.

## What the game does with parts

`map.json` `"parts"` lists them (world/mappart.h). When a map is opened (`MapLoader::open`) the game takes **one**: by
default the newest of type `modified` – as 1.7.7 loads "modified-latest-stable" (ts:`src/world/tileversions.ts`). The
page's `?part=base` takes none, `?part=N` that one, `?part=unstable` the newest test build. Every file the part holds is
read from it (`PartFiles`): its chunks (before any overlay patch is applied to them), its tiles (`partTileFetch`, before
`TileManager::patchTile`), and its `net.bin.gz`, which is a **diff** over the map's own net (world/netdiff.h – a diff made
against another network is not applied, with a warning). A part that is missing or is not a tar is left out with a
warning: the map is used without it.

What fs_bake adds to the manifest (`"bake"`, ignored by 1.7.7): the build it was baked on, the part it was baked over, the
patches it holds, the roads it changed (the game hands them to the route planner's overlay as roads a patch changed, so
routes follow the loaded roads as they do with the overlay) and those it took away (shut for the planner), and how many
roads and junctions the map has with it (`MapLoader::mapEdges/mapNodes`: the roads a later patch makes are numbered after
them).

A region of map-assets may list parts in its own `map.json` the same way (paths relative to its folder); `fs_bake` itself
works on a map folder (`--map`).

## What stage 1 bakes, and what stays an overlay

| Edits | Baked into | Stays an overlay patch |
| --- | --- | --- |
| Roads' and junctions' attributes, signal programmes; structure (split, join, weld, new and deleted roads, moved junctions, centre lines) | the chunks `w/…json.gz` as the applier makes them; the planner's values of changed roads (kinds, speeds, classes – as tools/build-graph.ts works them out) as the net diff | – (a change of structure: the planner follows the roads where they are loaded, far away it plans on the map's net until the map is built again – the tool says so) |
| Cross-sections and lines that show (lanes, widths, pavements, markings …) | the tiles: the baked ground, paint and structures with the old footprints masked out and the meshes made anew (`RoadRegen`) appended | – |
| Signs, objects, trees, parked cars (and the walls of the cars' outlines) | the tiles' lists (trees as plain `trees` numbers) – as built (2.6.0, lane p): an object's `dy`, `pitch`, `roll`, `sx`/`sy`/`sz`, `on`, `g` go into the baked list as they are (`game_attach_realmap_test` proves a model on a wall) | – |
| (2.6.0, lane g) A garage, a thing that opens, a filling (`fill`) | the tiles' lists: a garage is an object of kind `garage` with its `p` and `op`, a thing that opens an object with its `op`; a filling is baked as its things – the objects the applier makes of it (`patch/fillset.h`), each with `f` – so a game without the patch has the same things; the `fill` itself and a `del` of one are not left over | – |
| Areas: zone, limit, built-up, lit, access, who may not use the roads, road-works rate, lights' failure rate, no trees, cover, parking | the chunks and tiles | the rules asked by place: traffic, people (the area is split) |
| Height and cover rasters | as the applier leaves them (`hgt`, `cov`, `cedge`) | – |
| Buildings, road paint and ground paths deleted | the masked index of the meshes; the collision rings without the deleted buildings | – |
| Buildings changed other than deleted (moved, turned, resized, higher, new, roofs of every form, eaves, colours) – 2.4.0 | the tile's buildings' mesh: the old house masked out of its index, the house made anew appended (with its facade numbers: the section `bldg_a16`, which the tile then holds itself instead of working them out from the faces' runs); its outline among the collision rings in place of the old | – |
| A building's facade details, pictures, collision switch – N6 | the details into `fdet_*` (the house's own measured ones masked, the new ones appended – the game draws a tile's `fdet` since 2.4.0); the pictures into `skin_*` and the header's `skins`, their assets beside the tiles; a house without collision keeps its outline with every side skipped (`collSkip`; in a tile without `clr` the outline goes) | a house with a picture whose asset the patch does not carry (not free: only its address): **all** of that house's operations stay (a building is baked whole or not at all) |
| A picture on the ground's surfaces (an area's rule `tex`) – 2.6.0, lane t | the tiles: the triangles the picture takes go out of the tile's `ground` index (the tile's own and those of roads made anew) and into its `skin_*` with their u, v, a run per picture beside the buildings' (the header's `skins`); the mesh laid on the terrain for `on: "ground"` likewise; the picture's asset – and its normal and ARM maps – beside the tiles | – (a 1.7.7 game does not draw `skin_*`: it shows the road without those triangles – a part with pictures on the ground is for 2.x games) |
| (2.6.0, lane b) A building of the map **kept** (`keep`), walls of several materials, pictures | as drawn: the tile's own triangles of the kept house are masked and written again from the overlay (moved, stretched, restyled, cut into the pieces of each material – `bldg_a16` carries the pieces' facade numbers); a triangle with a picture is **not** in `bldg_*` any more, only in `skin_*` (before 2.6.0 it was in both, the picture 2 cm over the stock); a band's picture is named by the patch (`assetsNamed` reads `fw.*.wt`, `.bands.*.wt`, `.split`) | as the row above; tiles baked before 2.6.0 keep their doubled triangles until baked again |
| The far view – N6 | far.bin.gz's points round the tiles written, worked out from them as tools/build-far.ts does (height, cover, the buildings' heights) | – |
| Collision shapes and a thing's (not a building's) collision switch | – | the tile format has no record of them (the change of the thing itself is baked, the switch split off) |
| Rails, stops, the trams' lines and their timetables – N6 | the region's files `rails.json.gz`, `stops.json.gz`, `lines.json.gz`, `timetable.json.gz` as the patches make them (those that differ); the tracks drawn anew into the tiles' `struct` (rails, their bed, a bridge of their own), the rails of the map's tracks that went masked out of it (below: "Rails") | – |
| The city buses' lines (`busline`) – 2.6.x, roads | the region's `buslines.json.gz` as the patches make it (routed as the game routes it), the buses of the lines' headways in `timetable.json.gz` (below: "The city buses' lines") | – |
| Services, prices | – | overlay (they live in patches) |
| World rules `gen.kerbR` and `gen.woodEdge` inside an area – 2.6.x, roads | the chunks (the junctions' corners and the roads' cuts as the applier makes them, the roads meshed anew into the tiles) and the tiles' tree lists | – (over the whole map they stay: a bake writes the pieces it loads) |
| Game content (notes, routes, works sites, lessons …), the other world rules, `hide` | – | their home is the patch |
| Saved views, camera paths, scenes (2.6.0, lane c) | – | the editor's and the movie renderer's: their home is the patch |
| An operation the applier did not apply (orphaned, unsupported) | – | stays, as it would in a game |

## Rails, stops and lines (N6)

The tracks, the stops, the trams' lines and their timetables are files of the whole region, which the game builds its
trams, their lines, the stops' furniture, the departure boards and the level crossings from (docs/EDITOR.md 5.8 "As
built (N3, N4)").  The bake reads them as the game reads them – the map's, with the part it bakes over – and makes of
them what a game makes with the patches (`patch::applyTransit`, the same call the game's `railEditRails` …
`railEditTimetable` make); each file that then differs from the map's goes into the part under its own name, as the map
has it (`rails.json.gz` `{"rails": […]}`, `stops.json.gz`, `lines.json.gz`, `timetable.json.gz`).  The game reads them
from the part like every other map file (`PartFiles`): with the part and without the patch it has the same tracks,
switches, stops, lines and trips – nothing is applied or drawn anew.

The picture goes into the tiles as the game draws it with the patch (`RailPicture`, the same class): the pieces drawn
anew (made, moved, cut and moved, or given a bridge of their own) – their two rails, their bed of ballast where they do
not run in a road, their bridge's slab, parapets and piers – are appended to the tile's `struct` mesh; the rails of the
map's pieces that went or moved are masked out of it (those of a piece that stays where both lie are kept).  The level
crossings and their St Andrew's crosses that the editor makes with a new track are operations on roads and signs:
baked as those are.  The bake looks at the tiles of every track drawn anew or taken away, besides the patches' box.

What changes for refs: the part's tracks are numbered anew (a piece taken away is no longer in the list; the parts of a
cut and the new ones are numbered after the map's) – an operation of the rest patch names a track by its ends and middle
only; the stop places and lines keep their numbers (a stop or a line taken away keeps its place, empty).  A patch made on
the map before the bake and listed as an overlay beside the part names the tracks by the old numbers: refresh it
(`patchtool refresh`) or make it again over the part.  A deleted track's ballast stays in the ground's cover (the cover
does not know which of its cells a track made: the map's next build has it right), and a later patch that takes away a
track baked this way masks its rails only, not its bed.

`fs_bake` prints which of the four files the part holds anew and how many tracks were drawn into the tiles and taken out
of them; a line of the trams that has no way over the tracks with the patches is noted (it runs no more – as in a game
with the patches).

## The proof

`fs_bake` (and the tests `bake_test`, `bake_realmap_test`) open the map twice: with the patches as the overlay, and with
the part and only the rest as the overlay. Round the place the patches act, they must be the same world (`proveBake`,
`WorldShot` in src/editor/bake.h): every road and junction loaded (records as the world holds them), and for every tile the
part holds and those round the patches' box: the signs, objects, trees, parked cars, the triangles of ground, paint,
structures, buildings, facade details and pictures as drawn (the tile's own, masked, and those made anew – each
triangle by its corners and their bytes; the tracks' picture among the structures), the collision rings by the sides
that are in the way, the walls, the height and cover rasters; (N6) the far view's points round the tiles the part writes
– in the part's far.bin.gz, and worked out from the tiles as the game has them with the patches; and (N6, rails) every
track, stop place, pole, line and timetable entry the game builds its trams from. If they differ, nothing is written
and the differences are printed.

## The export to the map's build (`patchtool to-observed`, N6)

```bash
tools/t.sh patchtool to-observed --map /srv/site/map p-7kq2mz9axb.fspatch.json -o ~/driving-simulator.ts/tools/mapgen
```

writes what the patches say in the facts lists of the original's map build – `observed-roads.json` (tags by OSM way,
nodes moved), `observed-buildings.json` (`add`, `removeAt`), `observed-facades.json`, `observed-trees.json`,
`observed-terrain.json`, and (N6, rails) new tracks as new ways of the railway in `observed-roads.json` `newWays`
(`railway=tram|light_rail|rail`, `electrified`, `connect`: their ends join the railway they meet – the build cuts its
tracks there, the switch; a cut of a track says nothing more) – merged into those already in the folder, and prints every
operation the lists cannot say
(`LEFT …`, exit 1): those stay patches (docs/EDITOR.md 3.5 "As built (N6)").  After the next full build of the map the
exported operations are in the map itself; the patch is then refreshed (`patchtool refresh`) and what is left of it
applied or baked again.

## A new map (G2, 2.5.0)

A map made in the editor (docs/EDITOR.md 5.8 "New map as built") is shared as one patch file that carries the map
(`"map": {…}`).  `fs_bake --new-map FILE --map DIR` makes the empty folder `DIR` the map's – `map.json` with
`"base": "empty"` (its counts of roads and junctions are 0, and exact: the patch's roads are numbered from 0), its tiles
of bare ground (heights and cover, made of the map's seed as the game makes them), its chunks and its network, empty –
and then bakes the file's patch into it as above: `DIR/parts/1.tar`, listed in `DIR/map.json`, with what stage 1 cannot
bake as an overlay patch beside it.  The folder is then an ordinary map: a site serves it as its map (`map/`), the
game reads the part over the empty tiles.

```
tools/t.sh fs_bake --new-map fahrsim-map-Testland.fspatch.json --map /srv/site/map
```

## 2.6.0, lane n: what follows a road's record is baked

The bake's world sets the hooks the game sets (`BakeWorld::open`): the cars of a parking strip patches changed (lane
s's `stripCars`) and the lamps and trees along the roads they changed (`streetThings`) are in the tiles' lists as the
game makes them, and so in the tiles written. The structures made anew that stand on a road – a median's hedge, a
build-out's shrub and beacon – are in the `struct` mesh written (the overlay, as the bridges'); the hedge's line goes
into `collSeg`, the line of a hedge that is gone or made anew out of it (`bakedTile`'s `roads`). Left: the walls of
bridges' parapets and tunnels made anew are still not written into `collSeg` (the game collides with them from the
overlay only while the patch is applied – a baked bridge made by a patch has its picture, not its parapets' walls).

**A tunnel's lamps** (2.5.0's overlay "glow" of a tunnel made by a patch) are baked: written into the tile's `struct`
mesh in their light colour (`fileLayer`). A tile's file has no layer that shines by itself – in a baked tunnel the
lamps are lit as its walls are, not unlit-bright as while the patch is applied.

**2.6.0's operations, checked (lane n, after merging v26 of 2026-12-09):** a thing's place in three dimensions
(lane p's `dy`, pitch, roll, size per axis, `on` – members of `object`, written with the tile's lists), an area's
picture on the ground (lane t's rule `tex` – drawn into the tiles as the game draws it), a parking area's cars and
lines (lane s – the tiles' lists and `pmark`), a roundabout's central island (an `area` with `cover`), a roundabout
taken away (`weld` and a junction's `set`), a bus lane's times (`bl` bits of a road's record), a timetable per day type
(`tt` of a tram line – `timetable.json.gz`) are baked; a note's kind and "to myself only" (lane x – game content),
`gen.signH` (a world rule) stays in the patch, named `LEFT` with its reason by `notBaked`; a bus line with its `tt`
(`busline`) is baked since 2.6.x (roads – below).

## The city buses' lines (2.6.x, roads)

A bus line of a patch says where it calls (`calls`), not which roads it drives; the game routes it when the map is
opened (`patch::applyBusLines`, game/game_busedit.cpp).  The bake does the same (`BakeWorld::readBuses`): the map's
`buslines.json.gz` (with its part) as the base, the stop places as the patches have them, and the router the game
uses – a call's road from the loaded world where it is loaded, else from the whole map's network (`net.bin.gz`,
`NetIndex`), the way between the calls over that network with the roads the patches changed followed (`RouteOverlay`,
as `Game::editorNetReady`).  What comes out goes into the part as the region's `buslines.json.gz` – named by the map's
build and the number of the map's own stop places (`BusLines::fits`: what the game checks before it runs a file's
lines; a map without a file of its own gets one) – and the buses of every line with a headway timetable into
`timetable.json.gz` (`addBusHeadways`, as the game adds them when it reads the timetable).  A game with the part and
without the patch runs the same lines over the same ways with the same buses; the proof compares the lines and the
timetable's buses with the other transit files.  A line that finds no way is baked as the game has it – running no
more – and the tool says so.  The roads' numbers in the file are those of the map with the part: a later full build
of the map renumbers them – the part is then baked again from the refreshed patch, as every part is.

## A region of map-assets – as built (2.6.x, maps)

```bash
tools/t.sh fs_bake --assets map-assets --map map-assets/regions/he --parts-out web/parts bea.fspatch.json
```

A region's tiles are not in its folder: they lie in the shared parts of map-assets.  `--assets DIR` (a checkout of
map-assets: `index.json`, the parts `N.tar`, `regions.json`, `regions/<id>/`) reads them out of the parts
(`world/sharedparts.h`, the newest part that holds a tile – as 1.7.7 takes it), so a region bakes as any map; the part
goes into the region's folder (`regions/<id>/parts/N.tar`, listed in its `map.json` – the port opens a region's map.json
with its parts as any map's: its chunks, its net diff, its tiles).  Then it is **entered in map-assets**:

- `index.json` gets its entry – the next number (one more than the index's `latest`), `file` its path in map-assets,
  `type`, `codec: gzip`, `region` (the port's; 1.7.7 reads n, file, type, codec, tiles, maps) and `tiles` – **only when
  the part changes no road**: 1.7.7 takes a region's tiles from the newest part of the index that holds them, but its
  roads (chunks, net) from the region's own files – the tiles of a part that changed roads would show roads 1.7.7 does
  not drive, so such a part is entered without its tiles (1.7.7 then shows the region as it was; the tool says so).
  Never `maps`: 1.7.7 serves a part's `maps` to the site's own map by their path, and a region's `w/…` is not the site's.
- `regions.json` gives the region the part among its `tiles` (the parts the port reads its tiles from by byte range).
- `--parts-out WEB/parts` writes that byte-range index (`WEB/parts/regions/<id>/parts/N.json`, as
  `tools/build-part-index.mjs` writes the base parts' – `world/regiontiles.h` reads it).

The region is the folder `--map` names under `DIR/regions/`, or `--region ID`.  Tested by `mapcut_lines_test` (the
entry, the byte-range index – each tile's bytes where it says –, regions.json, entered twice still once, an unknown
region refused); nothing of it touches the map's build.

## Not yet

~~Parts for a region's entry in map-assets' `index.json`~~ (above, 2.6.x); the terrain conformed to a road made wider (the bake writes the heights
as the applier leaves them; slice R5 brings raster edits).
