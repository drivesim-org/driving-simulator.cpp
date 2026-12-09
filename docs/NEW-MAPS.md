# New maps: how a map comes into the game

A region – the player says "map" – is a folder in the map assets of the type script repository
(`https://raw.githubusercontent.com/drivesim-org/driving-simulator.ts/main/map-assets/`), named in
its `regions.json`. This port only reads maps; nothing in it writes one. There are three ways to
get a map into the game, and they answer different questions.

## 1. Build a map from its sources: a whole new area

This is what the type script repository does, in GitHub Actions (its `build-map-*.yml`, one per
state or country). It needs, for the rectangle it cuts:

- OpenStreetMap (Geofabrik) – roads, lanes, signs, land use, railway,
- a terrain model of 1 m per pixel (DGM1, or what the country's open data calls it),
- building models (LoD2 / CityGML) where they exist,
- optionally GTFS for bus and tram timetables.

The result is `map.json`, `w/<cx>_<cz>.json.gz`, `net.bin.gz` and the small files, and its tiles
(`tiles/<ix>_<iz>.fsb`, 500 m squares) – 20 to 30 GB of terrain per run, which is why it runs on a
runner and not on a laptop. `docs/MAP_DATA.md` of the type script repository tells every step.

## 2. Cut a new region out of one that is published: a new map without any sources

Regions share one world frame (origin E 528000 / N 5678000), and their tiles are shared too: what
lies inside a 500 m square is the same in every region it belongs to. So a town within a county can
become a region of its own by taking the chunks of the road network inside a rectangle and
pointing its tiles at the same parts (`N.tar`) the big map's tiles lie in:

```sh
node tools/build-subregion.mjs --region he --id he-kassel --name "Kassel" --box -4000,-4000,4000,4000 --copy
node tools/build-subregion.mjs --region suedwest --id suedwest-darmstadt --place "Darmstadt-Mitte" --size 8000 --copy
```

It writes `map-assets/regions/<id>/` (`map.json`, its `w/` chunks, and with `--copy` the net, far
view, rails, stops, lines and timetable of the big map) and prints the entry for `regions.json`.
Nothing is published by it: put the folder into map-assets and add the entry, as
`tools/build-regions.ts` does after a build.

No terrain, no OpenStreetMap and no gigabytes are needed, so this also works on a laptop, and it
is the way to get a small map of a place the players ask for. The rectangle is grown to whole
chunks (4 km squares counted from `GRID_OFFSET`, `src/world/grid.h`), because the network is cut
along their edges. Tiles that lie in no part with an index are left out and named: a map should
never ask for ground that is not there.

The port's own tool does the same for a map folder, and more (2.5, docs/MAPCUT.md): `tools/dev/maptool segment`
cuts a piece by any box, a side of a line or a list of tiles (not only whole chunks – the roads are cut where they
leave the piece and end at an end of the map), `split` cuts a map in two, and `combine` puts maps or pieces together,
stitching their roads where they meet and deciding who keeps the tiles where regions overlap. The game's editor makes
its plan on the world map ("More" → "Maps: overlaps and plans").

## 3. Keep the parts' index up to date: so that new maps are playable here

This port does not download a whole part to open a region, it asks for the bytes of the tiles it
needs (`src/world/regiontiles.cpp`). For that it must know where each tile begins in each part,
and `web/parts/<N>.json` says so – made once per part by

```sh
node tools/build-part-index.mjs                 # what is missing only
node tools/build-region-parts.mjs               # which parts hold the tiles of each region
```

A part never changes once it is published, so this is only ever added to. When new maps appear in
map-assets and this index has no entry for their parts, the game opens them on no ground at all:
the network loads, `TileManager::heightAt` answers NaN (`src/render/tiles.cpp`). Run both scripts
after every release of new maps and commit what they write.
