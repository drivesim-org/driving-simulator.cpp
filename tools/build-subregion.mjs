// SPDX-License-Identifier: AGPL-3.0-only
// A new map cut out of a map that is already published – without building anything:
// no terrain, no OpenStreetMap, no LoD2, just the files the game loads.
//
// Every region in map-assets is complete in itself: its `map.json` says which tiles
// (500 m) and which chunks of the road network (4 km) exist, and it keeps its own copy
// of every chunk and of the small files.  So a part of it – a town within a county, say –
// can become a region of its own by taking only the chunks inside a rectangle, and by
// pointing its tiles at the same parts the big map's tiles lie in: the tiles are shared,
// they are the same 500 m squares in the same world frame (origin E 528000 / N 5678000).
//
//   node tools/build-subregion.mjs --region he --id he-kassel --name "Kassel" \
//        --box -21000,-2000,-5000,12000 [--out map-assets] [--index regions.json]
//
// Writes, under `<out>/regions/<id>/`:
//
//   map.json              the index: extent, places, spawns, tile and chunk sets
//   w/<cx>_<cz>.json.gz   the road network of the chunks inside the rectangle
//   net/far/air/rails/stops/lines/timetable   copied from the big map (--copy)
//
// and prints the entry for `regions.json`.  The rectangle is grown to whole chunks,
// which are 4 km squares counted from GRID_OFFSET (world/grid.h): the network is cut
// along their edges, and a chunk only makes sense as a whole.
//
// Nothing here changes what is published: to get the map into the game, put the folder
// into map-assets (as tools/build-regions.ts does) and add its entry to regions.json.
import { existsSync, mkdirSync, writeFileSync, readFileSync, readdirSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gunzipSync, gzipSync } from 'node:zlib';

const here = dirname(fileURLToPath(import.meta.url));
const arg = (name, def) => {
  const i = process.argv.indexOf(name);
  return i > 0 ? process.argv[i + 1] : def;
};
const flag = (name) => process.argv.includes(name);

const from = arg('--from', 'https://raw.githubusercontent.com/drivesim-org/driving-simulator.ts/main/map-assets/').replace(/\/*$/, '/');
const parts = resolve(arg('--parts', join(here, '../web/parts')));
const out = resolve(arg('--out', join(here, '../map-assets')));
const parent = arg('--region', '');
const id = arg('--id', '');
const name = arg('--name', at || id);
const indexFile = arg('--index', '');
const box = arg('--box', '').split(',').map(Number);
const at = arg('--place', ''); // a place of the big map to centre the rectangle on
const size = Number(arg('--size', '8000')); // metres the rectangle measures with --place
const copy = flag('--copy');
const snapTiles = flag('--tiles-only', false); // keep whole tiles even at the edge

if (!parent || !id || (!at && (box.length !== 4 || box.some((v) => !Number.isFinite(v))))) {
  console.log(`usage: node tools/build-subregion.mjs --region <published> --id <new> --name "<name>" (--box x0,z0,x1,z1 | --place "<town>")
       [--from map-assets-URL] [--parts web/parts] [--out map-assets] [--index regions.json] [--copy]

  --region  the region to cut out of (regions.json of map-assets)
  --id      the id of the new region
  --box     the rectangle, in world metres (as map.json: minX, minZ, maxX, maxZ)
  --place   instead: centre the rectangle on this place of the big map
  --size    how many metres the rectangle measures then (default 8000)
  --copy    take the small files of the big map along (net, rails, stops, lines, timetable, far, air)`);
  process.exit(1);
}

const GRID_OFFSET = 200000;
const TILE = 500;
const CHUNK = 4000;
const gridIndex = (v, size) => Math.floor((v + GRID_OFFSET) / size);
const gridStart = (i, size) => i * size - GRID_OFFSET;

const get = async (url) => {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`${url}: HTTP ${res.status}`);
  return Buffer.from(await res.arrayBuffer());
};

/** One bit per square of the rectangle (x0, z0) … (x0 + w - 1, z0 + h - 1), row by row, least significant bit first. */
const bitsOf = (has, x0, z0, w, h) => {
  const bytes = new Uint8Array(Math.ceil((w * h) / 8));
  for (let j = 0; j < h; j++)
    for (let i = 0; i < w; i++)
      if (has.has(`${x0 + i}_${z0 + j}`)) bytes[(j * w + i) >> 3] |= 1 << ((j * w + i) & 7);
  return { x0, z0, w, h, bits: Buffer.from(bytes).toString('base64') };
};
const bitsToSet = (g) => {
  const buf = Buffer.from(g.bits, 'base64');
  const set = new Set();
  for (let j = 0; j < g.h; j++)
    for (let i = 0; i < g.w; i++) {
      const n = j * g.w + i;
      if (buf[n >> 3] & (1 << (n & 7))) set.add(`${g.x0 + i}_${g.z0 + j}`);
    }
  return set;
};

// ---------------------------------------------------------------- the big map's index
const mapUrl = `${from}regions/${parent}/map.json`;
const index = JSON.parse(await get(mapUrl));
const meta = index.meta;
console.log(`${parent}: ${meta.name} – ${index.nodes} nodes, ${index.edges} edges, ${bitsToSet(index.tiles).size} tiles`);

// the rectangle: given, or a square around a place of the big map
let bx0, bz0, bx1, bz1;
if (at) {
  const want = at.toLowerCase();
  const kinds = { city: 0, town: 1, suburb: 2, village: 3, neighbourhood: 4, hamlet: 5, locality: 6 };
  const hit = (index.places ?? []).filter((p) => p.name.toLowerCase() === want)[0] ??
    (index.places ?? []).filter((p) => p.name.toLowerCase().includes(want))
      .sort((a, b) => (kinds[a.kind] ?? 9) - (kinds[b.kind] ?? 9))[0];
  if (!hit) throw new Error(`no place called "${at}" in ${parent} (its map.json names ${(index.places ?? []).length})`);
  bx0 = hit.x - size / 2; bz0 = hit.z - size / 2; bx1 = hit.x + size / 2; bz1 = hit.z + size / 2;
  console.log(`place ${hit.name} (${hit.kind}) at ${hit.x} ${hit.z}`);
} else {
  [bx0, bz0, bx1, bz1] = box;
}
const cx0 = gridIndex(bx0, CHUNK), cx1 = gridIndex(bx1 - 1e-6, CHUNK);
const cz0 = gridIndex(bz0, CHUNK), cz1 = gridIndex(bz1 - 1e-6, CHUNK);
const minX = gridStart(cx0, CHUNK), minZ = gridStart(cz0, CHUNK);
const maxX = gridStart(cx1 + 1, CHUNK), maxZ = gridStart(cz1 + 1, CHUNK);
if (cx1 < cx0 || cz1 < cz0) throw new Error(`--box is smaller than one chunk (${CHUNK} m)`);
console.log(`cut: chunks ${cx0}_${cz0} … ${cx1}_${cz1} (${(cx1 - cx0 + 1) * (cz1 - cz0 + 1)}), box ${minX} ${minZ} ${maxX} ${maxZ}`);
const inside = (x, z) => x >= minX && x < maxX && z >= minZ && z < maxZ;

// ---------------------------------------------------------------- which tiles exist, and where
const tx0 = gridIndex(minX, TILE), tx1 = gridIndex(maxX - 1e-6, TILE);
const tz0 = gridIndex(minZ, TILE), tz1 = gridIndex(maxZ - 1e-6, TILE);
const parentTiles = bitsToSet(index.tiles);
const wanted = new Set();
for (let z = tz0; z <= tz1; z++)
  for (let x = tx0; x <= tx1; x++) if (parentTiles.has(`${x}_${z}`)) wanted.add(`${x}_${z}`);
if (!wanted.size) throw new Error('the rectangle holds no tile of the big map');

const regions = JSON.parse(await get(from + 'regions.json'));
const own = regions.regions.find((r) => r.id === parent);
const prefer = new Set(own ? own.tiles : []);
const partByTile = new Map();
const wantedParts = new Map();
const missing = new Set(wanted);
for (const f of readdirSync(parts).filter((f) => /^\d+\.json$/.test(f)).sort((a, b) => +a.slice(0, -5) - +b.slice(0, -5))) {
  const p = JSON.parse(readFileSync(join(parts, f), 'utf8'));
  if (!p.tiles) continue;
  for (const t of Object.keys(p.tiles)) {
    // the first part that holds a tile wins: the parts we prefer are read first
    if (!missing.has(t)) continue;
    partByTile.set(t, p.file);
    missing.delete(t);
    if (!wantedParts.has(p.file)) wantedParts.set(p.file, { file: p.file, tiles: 0, preferred: prefer.has(p.file) });
    wantedParts.get(p.file).tiles++;
  }
}
// the parts of the big map first, so that tiles we share with it come from them
const ordered = [...wantedParts.values()].sort((a, b) => (b.preferred ? 1 : 0) - (a.preferred ? 1 : 0) || b.tiles - a.tiles);
const tileList = ordered.map((p) => p.file);
console.log(`tiles: ${wanted.size} wanted, ${partByTile.size} in parts (${tileList.join(' ')})`);
if (missing.size) console.log(`${missing.size} tiles lie in no part that has an index: the map will have no ground there`);

// ---------------------------------------------------------------- the road network
const dir = join(out, 'regions', id);
mkdirSync(join(dir, 'w'), { recursive: true });
const chunks = new Set();
let nodes = 0, edges = 0;
for (let cz = cz0; cz <= cz1; cz++) {
  for (let cx = cx0; cx <= cx1; cx++) {
    const key = `${cx}_${cz}`;
    if (!chunks.has(key)) chunks.add(key);
    let buf;
    for (let attempt = 1; ; attempt++) {
      try {
        buf = await get(`${from}regions/${parent}/w/${key}.json.gz`);
        break;
      } catch (e) {
        if (e.message.endsWith('HTTP 404')) {
          buf = null;
          break;
        }
        if (attempt >= 4) throw e;
        await new Promise((r) => setTimeout(r, 2000 * attempt));
      }
    }
    if (!buf) continue; // the big map has no road network here
    const chunk = JSON.parse(gunzipSync(buf).toString());
    nodes += (chunk.nodes ?? []).length;
    edges += (chunk.edges ?? []).length;
    writeFileSync(join(dir, 'w', `${key}.json.gz`), gzipSync(JSON.stringify(chunk)));
  }
}
// chunks that carry no network must not be in the set: the loader would ask for them
const kept = new Set();
for (const key of chunks) if (existsSync(join(dir, 'w', `${key}.json.gz`))) kept.add(key);
console.log(`network: ${kept.size} chunks, ${nodes} nodes, ${edges} edges`);
if (!kept.size) throw new Error('no chunk inside the rectangle has a road network');

// ---------------------------------------------------------------- index, places, spawns
const places = (index.places ?? []).filter((p) => inside(p.x, p.z));
const spawns = (index.spawns ?? []).filter((p) => inside(p.x, p.z));
const json = {
  version: 2,
  meta: {
    name,
    generated: new Date().toISOString(),
    ...(meta.patched ? { patched: meta.patched } : {}),
    minX, maxX, minZ, maxZ,
    tileSize: meta.tileSize ?? TILE,
    originE: meta.originE, originN: meta.originN,
    attribution: meta.attribution ?? [],
  },
  places, spawns,
  ...(index.yard && inside(index.yard.x, index.yard.z) ? { yard: index.yard } : {}),
  tiles: bitsOf(wanted, tx0, tz0, tx1 - tx0 + 1, tz1 - tz0 + 1),
  chunks: bitsOf(kept, cx0, cz0, cx1 - cx0 + 1, cz1 - cz0 + 1),
  nodes, edges,
};
writeFileSync(join(dir, 'map.json'), JSON.stringify(json));
console.log(`places: ${places.length}, spawns: ${spawns.length}${spawns.length ? '' : ' (none – the game asks where to start)'}`);

// ---------------------------------------------------------------- the small files
if (copy) {
  for (const f of ['net.bin.gz', 'far.bin.gz', 'air.json.gz', 'rails.json.gz', 'stops.json.gz', 'lines.json.gz', 'timetable.json.gz', 'buslines.json.gz', 'signs.json.gz', 'services.json.gz']) {
    try {
      writeFileSync(join(dir, f), await get(`${from}regions/${parent}/${f}`));
      console.log(`copied ${f}`);
    } catch {
      /* the big map has none: the game needs it not */
    }
  }
}

// ---------------------------------------------------------------- the entry for regions.json
const entry = { id, name, box: [minX, minZ, maxX, maxZ], map: `regions/${id}/map.json`, tiles: tileList };
console.log(`\nregions.json:\n${JSON.stringify(entry)}`);
if (indexFile) {
  const all = existsSync(indexFile) ? JSON.parse(readFileSync(indexFile, 'utf8')) : { latest: '', regions: [] };
  all.regions = all.regions.filter((r) => r.id !== id);
  all.regions.push(entry);
  all.latest = id;
  writeFileSync(indexFile, JSON.stringify(all, null, 2));
  console.log(`written to ${indexFile} (${all.regions.length} regions)`);
}
console.log(`\nthe map lies in ${dir}; to publish it, put its folder into map-assets/regions/ and add the entry above.`);
