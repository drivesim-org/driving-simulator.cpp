# Maps cut into pieces and put together (maptool, slice G3)

A map is a folder in pieces – `map.json`, the road network in chunks (`w/<cx>_<cz>.json.gz`, 4 km squares), the tiles
(`tiles/<ix>_<iz>.fsb`, 500 m squares), the planner's network `net.bin.gz` and the small files of the region. Every map
lives in one world frame (origin E 528000 / N 5678000), so two maps can be compared tile by tile, and a map can be cut
into pieces or put together from several – regions that overlap, a town taken out of a county, a county split in two.
`tools/dev/maptool` does that work, on the admin's machine or in CI; the game's overlap page only makes the **plan**
(docs/EDITOR.md 7.3 "Maps' segmenter / combiner"; the work itself: `src/patch/mapcut.{h,cpp}`).

## The commands

```bash
# a piece of a map: a box (world metres, as map.json's meta), one side of a line, or a list of tiles
tools/t.sh maptool segment --map /srv/site/map --box -3000,-7000,0,-1000 -o /srv/maps/kassel-west
tools/t.sh maptool segment --map /srv/site/map --line 0,-9000,0,0 --side right -o /srv/maps/west
# a map split in two along a line: OUT-a is the left of the line (going along it), OUT-b the right
tools/t.sh maptool split   --map /srv/site/map --line 0,-9000,0,0 -o /srv/maps/half
# maps put together – where they overlap, the tiles go to the first listed (or --keep newer | larger)
tools/t.sh maptool combine --map /srv/maps/kassel-west --map /srv/maps/kassel-east -o /srv/maps/kassel [--name "Kassel"]
# which tiles two maps both have
tools/t.sh maptool overlaps --map map-assets/regions/he --map map-assets/regions/nds
# the plan the game's overlap page handed out (its maps by their map.json under --root, or --map for each)
tools/t.sh maptool --plan he-nds.combine.fsmapplan.json --root map-assets -o map-assets/regions/he-nds
```

Options of all of them: `--name` (the new map's name), `--id` (its id for regions.json), `--tol M` (how near two ends must
lie to be stitched, 1 m), `--shared-tiles` (list tiles the maps have no files for – a region of map-assets, whose tiles
lie in shared parts), `--assets DIR` (2.6.x: a checkout of map-assets – the tiles a map's folder has not got are copied
out of its parts, below), `--force` (write into a folder that has a map.json). A map is read as the game opens it: with its
newest part over it (docs/BAKE.md). Its overlay patches are not carried over – bake them first. The tool prints what
it did and the entry for `regions.json`; nothing is published by it (docs/NEW-MAPS.md: put the folder into map-assets,
add the entry, run `tools/build-region-parts.mjs` when its tiles come out of parts).

## What the work does

**Every tile has one owner.** The plan gives every tile of the result to one of the maps put in: segment – the tiles of
the box / the side of the line / the list; combine – a tile one map has goes to it; a tile two or more have goes to the
one named by hand for that tile, else to the map on its side of a drawn line, else by the rule: the first listed
(`first`), the newer build (`newer`, map.json `meta.generated`), the map with more tiles (`larger`). A map's chunks count
where it has no tiles (roads may run beyond the ground) within its box.

**Junctions, roads.** A junction is taken from the map that owns the tile it lies in. A road with both ends taken stays as
it is; a road with one end taken is cut where it leaves its map's tiles (the place found to the millimetre between two
tiles' owners, the cut 2 cm inside), the part outside dropped – crossings, traffic calming, build-outs, painted words,
zigzags and forbidden turns go with the part they lie on (the editor's `split`, patch/netops.h) – and it ends at a new
junction of kind *end of the map* (`CTRL_MAP_END`), as the map build ends its own roads at the map's edge. A road with no
end taken goes.

**Stitching.** Where two maps meet, an end of the map of one and an end of the other that lie within `--tol` of each
other, on roads of the same class and layer (and not of two different OpenStreetMap ways), become **one junction of two
arms** at the middle of both: the road goes on. In the planner's network the way into it turns straight into the way out,
and neither leads to the end of the map any more. Ends that find no partner stay ends of the map (the tool counts them).

**Numbers.** Junctions, roads and signal controllers are numbered anew, densely, the maps in the plan's order; the chunks
are written anew (a junction in the chunk its place lies in, a road in the chunks of both its ends, a controller in the
chunks of the junctions and crossings that use it). `map.json` counts them, its tile and chunk sets are those written, its
box that of the tiles owned, its build time the time of the work (`meta.patched` is left out).

**The planner's network** (`net.bin.gz`) is taken from each map's own where it is of these roads (every road kept is in
it with the same ends): kinds, speeds, lengths (a cut road's by the share that stayed), turns and their kinds, the course
(cut at the same share); ways into an end of the map get `RG_TO_MAP_END` and no turns. A map without a net, or whose net
is of another numbering (a part baked with new roads), has its ways made from the roads' records – kinds as
tools/build-graph.ts works them out (as fs_bake does), speeds from the limits, turns to every arm that may be driven into
(forbidden turns left out), straight / left / right / U by their angle.

**The rest.** The tiles of each owner (copied, gzipped). The far view: one grid over all, each point from the map that
owns it, else from any map that has it. Places, start places, the yard, addresses, airfields, services: by the owner of
their place. Timed signs (`signs.json.gz`): their posts by tile, their rules by road (numbered anew; a rule of a road that
went goes). Stops: the stop places by the owner of their place, numbered anew with their poles and platforms; tracks by
the owner of their middle, their joints numbered anew; a tram line goes along whole when every track it runs on was kept
from one map, a bus line when every road it drives was kept whole from one map – else it is shortened to the stretch of
it that stays, or put together with its other half (2.6.x: "Lines over a seam", below); the timetables of the lines that
went along, their stops and destinations numbered anew. Files that name the
build they belong to (`map` of signs, services, bus lines, the buses' timetable) name the new one.

## The plan

```json
{ "fsmapplan": 1, "op": "combine", "name": "Hessen + Niedersachsen", "id": "he-nds",
  "maps": [ { "id": "he", "map": "regions/he/map.json" }, { "id": "nds", "map": "regions/nds/map.json" } ],
  "keep": "newer",
  "byHand": { "412_398": 1 },
  "lines": [ { "p": [-20000, 30000, 5000, 48000], "left": 0, "right": 1 } ] }
```

`op`: `segment` (one map; `box`, `tiles` or a line with `left` or `right` 0 – the side taken), `split` (one map, a line:
two results), `combine` (two maps or more). `byHand` and the lines' sides name maps by their place in `maps`. `tol`
(m) is optional.

## The overlap page (in the game)

The editor's "More" → **"Maps: overlaps and plans"** (`src/ui/editor/mapsui.{h,cpp}`, its model
`src/editor/mapplan.{h,cpp}`): the world map with every region as a box and where two regions' boxes overlap marked in
red. A tap chooses a region (the smallest box there; up to six), its map.json is read and its tiles are drawn in its
colour – each tile in the colour of the map that keeps it, a red edge where more than one holds it. Under the map: the
chosen maps (their tiles; × leaves one out), where they overlap ("tiles in both"), who keeps those tiles (the newer build,
the larger map, the first chosen), **By hand** (a tap on a tile gives it to the next map that has it), **Draw a line**
(taps put its points; the line's sides go to the maps that lie mostly on them). **Combine these maps** (two or more) and
**Split along the line** (one map and a line) hand out the plan as a file (`<id>.<op>.fsmapplan.json`) and say the
command. The site's own map is among the regions (id `""`): give its folder with `--map`.

## Tests

- `tests/mapcut_lines_test.cpp` (2.6.x, maps) – a bus line of six stops over the seam of the town: each half keeps its
  three stops (the road cut at the seam its last / first way, the timetable with `post` / `pre`, the trips leaving D three
  minutes later), the halves combined into one line of six stops whose ways follow on over the seam and one timetable; a
  tram line and its timetables shortened; map-assets' parts read (the newest holder, a missing part) and a region's
  tiles copied; a region's part entered in map-assets (below, docs/BAKE.md).

- `tests/mapcut_test.cpp` – a made-up town of 6 × 3 junctions over x = 0 (the edge of two tiles and two chunks) with lights,
  a zebra crossing, places, stops, a bus line, timed signs and a far view: put through whole (its net made from the roads),
  cut into its west and east half (the three streets over the seam cut, their crossing, lights, places, stops, lines on
  their side), the halves combined (stitched, dense numbers, the planner's network and the loaded lanes lead over the
  seam, the autopilot drives a car over it, the traffic's cars drive from one half into the other), the plan written and
  read, a split along a line, overlapping maps (first, by hand, larger), and the overlap page: regions chosen by a tap,
  their overlap, who keeps the tile, the plan handed out and carried out – combined, by hand, split.
- `tests/mapcut_realmap_test.cpp` (CI's "Real map" job) – Nordhessen cut at x = 0 through Kassel's western quarters into two
  pieces of 6 × 3 km and combined: every road over the seam stitched, none left as an end of the map along it, the planner
  plans from one piece into the other in the time the map's own network takes, the lanes of the loaded map lead over the
  seam, the autopilot drives over a stitched street of the town, the traffic's cars cross it.

## Lines over a seam – as built (2.6.x, maps)

`src/patch/mapcutlines.{h,cpp}` (pure functions on the files' JSON), called by `cutMaps`; test `tests/mapcut_lines_test.cpp`.

- **Cut.** A line that does not stay whole – a segment, one side of a split, or a combine where another map keeps some
  of its tiles – is shortened to the **longest stretch of its route that stays**: whole roads, and at its ends a road
  cut where it leaves the map (the line then ends, or begins, at the end of the map – as the map build ends a line at
  its map's edge).  The stops on that stretch whose stop places stay go with it (a stop on the cut road where the road
  stays; its metres along the way counted from the cut where the way begins there); with fewer than two stops the line
  goes, as before.  `from` / `to` are the first and last stop kept; the way round to `back` and `back` itself stay only
  where the stretch reaches the route's end whole.  A tram line the same on its tracks (tracks are not cut: kept or
  not).  **The timetable** calls at the stops kept: the times between them as they were (a stop left out: its time
  added to the next), the trips leaving the first kept stop when they left it (`t` moved on by the time to it), `pre` /
  `post` ("comes from further back" / "goes on beyond") where stops were cut off; a pattern with fewer than two stops
  kept goes.  The tool counts the lines shortened (`MapCutResult::linesShortened`).
- **Put together.** Two halves of one bus line – the same route relation of OpenStreetMap (`osm`, not 0) in two maps,
  the first half's last way arriving at a junction where the maps were stitched and the second's first way leaving it –
  become one line: the ways and stops of both, `to` of the second, its way round and `back`.  Their timetables become
  one: the line's stops are the first half's, then the second's; the trips of each half call at its own stops, as the
  halves' timetables had them (the first half's going on beyond, the second's coming from further back).  A line over
  three maps is joined twice.  `MapCutResult::linesJoined`.  Cut a map at a seam and put the halves together again:
  the line is one line with every stop it had.
- *Not done:* tram lines are not joined (tracks of two maps are not stitched – a tram line stays shortened on each side);
  a bus line's halves whose stitch did not happen (ends further apart than `--tol`) stay two lines.

## Tiles of map-assets – as built (2.6.x, maps)

`src/world/sharedparts.{h,cpp}`: map-assets read from a checkout – `index.json` and the parts `N.tar` that are there.
`SharedParts::tile(key)` answers a tile from the newest part that holds it (as 1.7.7 takes the newest holder; a part
is walked header by header once, when its first tile is asked for, and only that tile's bytes are read);
`SharedPartsFiles` puts it under a map's files where the folder has no tile file.  `maptool … --assets DIR` uses it for
every map put in: the tiles are **copied** into the result (only those whose part is not in the checkout are still
counted as shared – `--shared-tiles`), and the tool says how many came out of the parts.  The same is fs_bake's
`--assets` (docs/BAKE.md "A region of map-assets").  Tested by `mapcut_lines_test` (two parts in memory, a tile in both:
the newer; a map whose tiles are only in the parts cut with them copied).

## Not done

- A road that runs along the seam and crosses it several times is cut at its first crossing on each side: its two cuts may
  not meet (they stay ends of the map – the tool counts them).
- ~~Tiles of regions of map-assets lie in shared parts: the tool lists them, it does not copy them~~ – copied with
  `--assets` (2.6.x, above).  A map made of copied tiles is a map folder with its own tiles; to publish it as a region of
  map-assets its tiles go into a part (as a bake's do: docs/BAKE.md).
- The overlap page draws the tiles of the regions chosen; a tile's owner by hand is given by taps (no drawn area of tiles).
