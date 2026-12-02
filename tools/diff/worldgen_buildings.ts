// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What the original's building mesher (tools/mapgen/buildings.ts, with facadedetail.ts) makes of a
 * piece of the real map, printed as numbers: the lines tests/worldgen_buildings_test.cpp expects
 * from the port's src/worldgen/buildings.cpp (it prints the same itself and compares with this
 * output, kept as tests/fixtures/worldgen-buildings.txt).
 *
 *   cd /home/user/driving-simulator
 *   node /path/to/port/tools/diff/worldgen_buildings.ts --out /path/to/port/tests/fixtures
 *
 * The piece: the buildings within `--reach` metres (140) of a place 300 m north of the map's
 * first start place (Baunatal), where two tiles meet.
 *
 * What the mesher is given – the pipeline's own inputs (the LoD2 models, the OpenStreetMap extract)
 * are not kept with the map, so they are taken back out of the map's tiles:
 *  - **models**: every building of the tiles as the polygons the map's build made its mesh of – the
 *    faces of the tile's building mesh (triangles that share corners), each with its outline, walls
 *    with their feet back on the ground, and the building's outline (the tile's collision ring) as
 *    its footprint.  Run through `addLod2Buildings` – with what was seen on site (real entries of
 *    observed-buildings.json and of the published list, given to these models), roofs made flat,
 *    models left out, a part "as published", and walls with measured details laid out by rule.
 *  - **footprints**: the same outlines as closed ways with `building` tags (kinds, levels, heights,
 *    roof shapes dealt out by number), the ground under them from the tiles' heights, a municipality
 *    over a part of the piece – run through `addOsmBuildings`, with the buildings observed-buildings.json
 *    adds there and some more made of the footprints (gable and hip roofs).
 *
 * Everything the mesher was given is written to worldgen-buildings-in.txt.gz, so the port's test
 * needs no map and runs wherever the tests run.
 */
import { readFileSync, writeFileSync } from 'node:fs';
import { gunzipSync, gzipSync } from 'node:zlib';
import { resolve } from 'node:path';

const args = process.argv.slice(2);
const arg = (name: string, dflt: string): string => {
  const i = args.indexOf(`--${name}`);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : dflt;
};
const root = resolve(arg('root', process.cwd()));
const mapDir = resolve(arg('map', `${root}/public/map`));
const outDir = resolve(arg('out', '.'));
const reach = Number(arg('reach', '140'));

const { TILE, gridIndex, gridStart } = await import(`${root}/src/world/grid.ts`);
const { unpackTile, tileGround, POS_XZ_SCALE, POS_Y_SCALE, UV_SCALE, BS } = await import(`${root}/src/world/tilefmt.ts`);
const { SINK } = await import(`${root}/src/world/facade.ts`);
const { pointInRing, hash01 } = await import(`${root}/src/core/geom.ts`);
const { TileSet } = await import(`${root}/tools/mapgen/meshacc.ts`);
const { addLod2Buildings, addOsmBuildings } = await import(`${root}/tools/mapgen/buildings.ts`);
const { loadObserved, loadObservedEdits } = await import(`${root}/tools/mapgen/observed.ts`);

const index = JSON.parse(readFileSync(`${mapDir}/map.json`, 'utf8'));
const at = { x: Math.round(index.spawns[0].x / 10) * 10 + 70, z: Math.round((index.spawns[0].z + 300) / 500) * 500 };
const inBox = (x: number, z: number): boolean => Math.abs(x - at.x) <= reach && Math.abs(z - at.z) <= reach;

// ---- the tiles of the piece ---------------------------------------------------------------------
interface Tile {
  key: string;
  h: any;
  hgt: ArrayLike<number>;
}
const tiles = new Map<string, Tile>();
interface Face {
  kind: number;
  style: number;
  rgb: number[];
  /** x, y, z per corner, in the order of its outline */
  pts: number[];
}
interface Found {
  ring: number[];
  faces: Face[];
}
const found: Found[] = [];
let skippedFaces = 0;

for (let ix = gridIndex(at.x - reach, TILE); ix <= gridIndex(at.x + reach, TILE); ix++) {
  for (let iz = gridIndex(at.z - reach, TILE); iz <= gridIndex(at.z + reach, TILE); iz++) {
    const key = `${ix}_${iz}`;
    const raw = readFileSync(`${mapDir}/tiles/${key}.fsb`);
    const buf = raw[0] === 0x1f && raw[1] === 0x8b ? gunzipSync(raw) : raw;
    const t = unpackTile(buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength));
    const h = t.header;
    tiles.set(key, { key, h, hgt: t.get('hgt') as ArrayLike<number> });
    const pos = t.get('bldg_pos') as Int16Array | null;
    const idx = t.get('bldg_idx') as ArrayLike<number> | null;
    const a8 = t.get('bldg_a8') as Uint8Array | null;
    const a16 = t.get('bldg_a16') as Int16Array | null;
    const cnt = t.get('collCnt') as ArrayLike<number> | null;
    const cpts = t.get('collPts') as ArrayLike<number> | null;
    if (!pos || !idx || !a8 || !a16 || !cnt || !cpts) continue;
    // the outlines of its buildings (those of the piece)
    const mine: Found[] = [];
    let o = 0;
    for (let r = 0; r < cnt.length; r++) {
      const n = cnt[r];
      const ring: number[] = [];
      let cx = 0;
      let cz = 0;
      for (let i = 0; i < n; i++) {
        ring.push(cpts[o + i * 2], cpts[o + i * 2 + 1]);
        cx += cpts[o + i * 2] / n;
        cz += cpts[o + i * 2 + 1] / n;
      }
      o += n * 2;
      if (n >= 3 && inBox(cx, cz)) mine.push({ ring, faces: [] });
    }
    // the faces of its building mesh: triangles that share corners
    const count = pos.length / 3;
    const parent = new Int32Array(count);
    for (let i = 0; i < count; i++) parent[i] = i;
    const find = (i: number): number => {
      while (parent[i] !== i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
      }
      return i;
    };
    for (let k = 0; k + 2 < idx.length; k += 3) {
      const a = find(idx[k]);
      const b = find(idx[k + 1]);
      const c = find(idx[k + 2]);
      const m = Math.min(a, b, c);
      parent[a] = m;
      parent[b] = m;
      parent[c] = m;
    }
    const trisOf = new Map<number, number[]>();
    for (let k = 0; k + 2 < idx.length; k += 3) {
      const g = find(idx[k]);
      const list = trisOf.get(g);
      if (list) list.push(k);
      else trisOf.set(g, [k]);
    }
    const toOutline = (x: number, z: number, ring: number[]): number => {
      let best = Infinity;
      const n = ring.length / 2;
      for (let i = 0; i < n; i++) {
        const j = (i + 1) % n;
        const ax = ring[i * 2];
        const az = ring[i * 2 + 1];
        const dx = ring[j * 2] - ax;
        const dz = ring[j * 2 + 1] - az;
        const l2 = dx * dx + dz * dz;
        const s = l2 > 0 ? Math.max(0, Math.min(1, ((x - ax) * dx + (z - az) * dz) / l2)) : 0;
        best = Math.min(best, Math.hypot(x - ax - dx * s, z - az - dz * s));
      }
      return best;
    };
    for (const list of trisOf.values()) {
      // the outline: the sides only one triangle has, one after the other
      const next = new Map<number, number>();
      const sides = new Set<string>();
      for (const k of list) for (let e = 0; e < 3; e++) sides.add(`${idx[k + e]}>${idx[k + ((e + 1) % 3)]}`);
      let rim = 0;
      let ok = true;
      for (const k of list) {
        for (let e = 0; e < 3; e++) {
          const a = idx[k + e];
          const b = idx[k + ((e + 1) % 3)];
          if (sides.has(`${b}>${a}`)) continue;
          if (next.has(a)) ok = false;
          next.set(a, b);
          rim++;
        }
      }
      const first = idx[list[0]];
      const start = next.has(first) ? first : [...next.keys()][0];
      const loop: number[] = [];
      for (let v = start, guard = 0; ok && guard <= rim; guard++) {
        loop.push(v);
        const w = next.get(v);
        if (w === undefined) {
          ok = false;
          break;
        }
        v = w;
        if (v === start) break;
      }
      if (!ok || loop.length !== rim || rim < 3) {
        skippedFaces++;
        continue;
      }
      const style = a8[loop[0] * 4];
      const face: Face = { kind: style >= 8 ? 1 : 0, style, rgb: [a8[loop[0] * 4 + 1], a8[loop[0] * 4 + 2], a8[loop[0] * 4 + 3]], pts: [] };
      let cx = 0;
      let cz = 0;
      const ys: number[] = [];
      const los: number[] = [];
      for (const v of loop) {
        const x = h.cx + pos[v * 3] * POS_XZ_SCALE;
        const y = h.yBase + pos[v * 3 + 1] * POS_Y_SCALE;
        const z = h.cz + pos[v * 3 + 2] * POS_XZ_SCALE;
        face.pts.push(x, y, z);
        ys.push(y);
        // (a wall's corner says how high it is above the wall's foot: where the foot was before it was sunk)
        los.push(y - a16[v * 4 + 1] * UV_SCALE);
        cx += x / loop.length;
        cz += z / loop.length;
      }
      if (face.kind === 0) {
        const lo = Math.max(...los);
        for (let i = 0; i < ys.length; i++) if (los[i] < lo - 1) face.pts[i * 3 + 1] = Math.round((ys[i] + SINK) * 100) / 100;
      }
      for (let i = 0; i < face.pts.length; i++) face.pts[i] = Math.round(face.pts[i] * 100) / 100;
      // whose it is: the outline that holds its middle, else the nearest one it lies on
      let owner: Found | null = null;
      let bestD = 0.3;
      for (const f of mine) {
        if (pointInRing(cx, cz, f.ring)) {
          owner = f;
          break;
        }
        const d = toOutline(cx, cz, f.ring);
        if (d < bestD) {
          bestD = d;
          owner = f;
        }
      }
      if (owner) owner.faces.push(face);
    }
    for (const f of mine) found.push(f);
  }
}

const ground = (x: number, z: number): number => {
  const t = tiles.get(`${gridIndex(x, TILE)}_${gridIndex(z, TILE)}`);
  return t ? tileGround(t.h, t.hgt, x, z) : NaN;
};

// ---- the models -----------------------------------------------------------------------------------
interface Unit {
  id: string;
  fn: string;
  roof: string;
  polys: number[][];
}
const seenAll = loadObserved();
const publishedAll = loadObserved(`${root}/tools/mapgen/observed-buildings.published.json`);
// (those with a roof made flat or of their own material first, then the others: every kind of entry is met)
const seenIds = [...seenAll.keys()].sort((a, b) => Number(!(seenAll.get(a).flat || seenAll.get(a).roofStyle !== undefined)) - Number(!(seenAll.get(b).flat || seenAll.get(b).roofStyle !== undefined)));
const FN: Record<number, string> = { [BS.WALL_HOUSE]: '31001_1010', [BS.WALL_GARAGE]: '31001_2463', [BS.WALL_COMMERCIAL]: '31001_2010', [BS.WALL_PUBLIC]: '31001_3010', [BS.WALL_CHURCH]: '31001_3041', [BS.WALL_PLAIN]: '31001_2523', [BS.WALL_BRICK]: '31001_1010' };
const units: Unit[] = [];
const remove = new Set<string>();
const facades = new Map<string, any[]>();
let k = 0;
for (const f of found) {
  if (f.faces.length < 3) continue;
  let base = Infinity;
  const styles = new Map<number, number>();
  let sloped = false;
  for (const face of f.faces) {
    for (let i = 1; i < face.pts.length; i += 3) base = Math.min(base, face.pts[i]);
    if (face.kind === 0) styles.set(face.style, (styles.get(face.style) ?? 0) + 1);
    else {
      const ys = face.pts.filter((_, i) => i % 3 === 1);
      if (Math.max(...ys) - Math.min(...ys) > 0.3) sloped = true;
    }
  }
  const style = [...styles.entries()].sort((a, b) => b[1] - a[1] || a[0] - b[0])[0]?.[0] ?? BS.WALL_HOUSE;
  // (every third: one of the buildings something was seen of on site – its entry of the list is this model's then)
  const id = k % 3 === 0 ? seenIds[(k / 3) % seenIds.length] : `M${k}`;
  const foot: number[] = [2];
  for (let i = 0; i < f.ring.length; i += 2) foot.push(Math.round(f.ring[i] * 100) / 100, base, Math.round(f.ring[i + 1] * 100) / 100);
  const u: Unit = { id, fn: k % 41 === 17 ? '53001_1800' : k % 37 === 5 ? '51009_1610' : FN[style], roof: sloped ? '3100' : '1000', polys: [foot] };
  for (const face of f.faces) u.polys.push([k % 29 === 9 && face.kind === 0 && face.pts.length === 9 ? 3 : face.kind, ...face.pts]);
  if (k % 23 === 11) remove.add(id);
  // measured walls, laid out by rule on some of its walls that stand on the ground
  if (k % 4 === 1) {
    const walls: any[] = [];
    for (const face of f.faces) {
      if (face.kind !== 0 || walls.length >= 2) continue;
      const n = face.pts.length / 3;
      let lo = Infinity;
      let hi = -Infinity;
      for (let i = 0; i < n; i++) {
        lo = Math.min(lo, face.pts[i * 3 + 1]);
        hi = Math.max(hi, face.pts[i * 3 + 1]);
      }
      // its two ends on the ground
      const low: number[][] = [];
      for (let i = 0; i < n; i++) if (face.pts[i * 3 + 1] < lo + 0.05) low.push([face.pts[i * 3], face.pts[i * 3 + 2]]);
      if (low.length !== 2) continue;
      const L = Math.hypot(low[1][0] - low[0][0], low[1][1] - low[0][1]);
      const H = hi - lo;
      if (L < 4 || H < 2.5) continue;
      const w: any = { a: walls.length ? low[1] : low[0], b: walls.length ? low[0] : low[1], windows: [], doors: [] };
      if (k % 8 === 1) w.base = lo;
      for (let u0 = 1; u0 + 1.1 < L - 0.5; u0 += 2.2) {
        w.windows.push([u0, 1.0, u0 + 1.1, 2.3]);
        if (H > 5) w.windows.push([u0 + 1.1, 5.1, u0, 3.8]);
      }
      // (one that hangs over the wall's end, one too small to be kept)
      w.windows.push([L - 0.4, 1.2, L + 0.6, 2.0], [0.2, 0.2, 0.25, 0.9]);
      if (L > 6) w.doors.push([0.2, 0, 1.2, 2.1]);
      if (H > 5.5) w.balconies = [[L / 2 - 1, L / 2 + 1, 2.9, 1.2], [0.5, 0.6, 2.9, 1.2]];
      if (k % 3 !== 2) w.plinth = k % 3 === 0 ? { h: 0.4, colour: '#7a7468' } : { h: 0.5 };
      if (L > 8) w.shopfront = [[L - 3, 0.3, L - 0.5, 2.4]];
      walls.push(w);
    }
    if (walls.length) facades.set(id, walls);
  }
  units.push(u);
  k++;
}
// (east of this line the map is "as published": the list it was built with, nothing made flat or left out)
const staleFrom = at.x + reach * 0.45;
const freshAt = (x: number, _z: number): boolean => x < staleFrom;

// ---- the footprints ---------------------------------------------------------------------------------
const KINDS = ['yes', 'house', 'residential', 'detached', 'garage', 'garages', 'carport', 'shed', 'hut', 'roof', 'industrial', 'retail', 'office', 'church', 'chapel', 'school', 'civic', 'barn', 'stable', 'apartments', 'yes', 'yes'];
interface Way {
  id: number;
  tags: Record<string, string>;
  refs: number[];
  coords: number[];
}
const ways: Way[] = [];
found.forEach((f, i) => {
  const hsh = (salt: number): number => hash01(i * 31 + salt);
  const tags: Record<string, string> = { building: KINDS[Math.floor(hsh(1) * KINDS.length) % KINDS.length] };
  if (hsh(2) < 0.2) tags['building:levels'] = String(1 + Math.floor(hsh(3) * 5));
  if (hsh(4) < 0.15) tags.height = hsh(5) < 0.5 ? (4 + hsh(6) * 12).toFixed(1) : `${Math.round(5 + hsh(6) * 10)} m`;
  if (hsh(7) < 0.1) tags['roof:shape'] = 'flat';
  if (hsh(8) < 0.03) tags['building:levels'] = 'two';
  if (i % 53 === 7) tags.building = 'no';
  if (i % 59 === 9) tags.location = 'underground';
  const coords = f.ring.map((v) => Math.round(v * 100) / 100);
  // (some the other way round: the mesher turns them)
  if (i % 4 === 2) {
    const n = coords.length / 2;
    const rev: number[] = [];
    for (let j = n - 1; j >= 0; j--) rev.push(coords[j * 2], coords[j * 2 + 1]);
    coords.splice(0, coords.length, ...rev);
  }
  const open = i % 61 === 13;
  if (!open) coords.push(coords[0], coords[1]);
  const refs = coords.map((_, j) => j).filter((j) => j % 2 === 0).map((j) => j / 2 + 1);
  if (!open) refs[refs.length - 1] = refs[0];
  ways.push({ id: 1000 + i, tags, refs, coords });
});
const osm = { ways, wayCoords: (w: Way): number[] => w.coords.slice() };
const terrain = { at: ground };
// a municipality over the west of the piece, with a hole
const mx = at.x + reach * 0.1;
const municipality: number[][] = [
  [at.x - reach - 50, at.z - reach - 50, mx, at.z - reach - 50, mx, at.z + reach + 50, at.x - reach - 50, at.z + reach + 50],
  [at.x - reach * 0.6, at.z - reach * 0.3, at.x - reach * 0.3, at.z - reach * 0.3, at.x - reach * 0.3, at.z + reach * 0.3, at.x - reach * 0.6, at.z + reach * 0.3],
];
const inWorld = (x: number, z: number): boolean => inBox(x, z) && !(Math.abs(x - at.x) < 12 && Math.abs(z - at.z) < 12);
const real = loadObservedEdits();
const edits = { add: real.add.filter((a: any) => inBox(a.pts[0][0], a.pts[0][1])), remove: new Set<string>() };
// more buildings to add, made of footprints of four corners
{
  let made = 0;
  for (const w of ways) {
    if (w.coords.length !== 10 || made >= 12) continue;
    const pts: Array<[number, number]> = [];
    for (let i = 0; i < 4; i++) pts.push([w.coords[i * 2], w.coords[i * 2 + 1]]);
    const a: any = { id: `obs-x${made}`, pts, height: made % 5 === 4 ? 3 : 5 + made * 0.5, roof: made % 3 === 0 ? 'gable' : made % 3 === 1 ? 'hip' : 'flat' };
    if (made % 2) a.ridge = 1.5 + made * 0.4;
    if (made % 4 === 1) a.wall = [200, 180, 150];
    if (made % 4 === 2) a.roofColour = [90, 60, 50];
    if (made % 6 === 3) a.roofStyle = BS.ROOF_METAL;
    edits.add.push(a);
    made++;
  }
  // (one too small to count)
  edits.add.push({ id: 'obs-tiny', pts: [[at.x, at.z], [at.x + 0.5, at.z], [at.x + 0.5, at.z + 0.5]], height: 3, roof: 'flat' });
  for (const w of ways) if (w.id % 47 === 3) edits.remove.add(`w${w.id}`);
}
const keep = (x: number, z: number): boolean => z > at.z - reach * 0.7;

// ---- what the mesher was given, written down ----------------------------------------------------------
const inp: string[] = [];
const num = (v: number): string => String(v);
const opt = (v: number | undefined): string => (v === undefined || !Number.isFinite(v) ? '-' : num(v));
const rgb = (c: number[] | undefined): string => (c ? `${c[0]},${c[1]},${c[2]}` : '-');
inp.push(`piece at ${at.x} ${at.z} reach ${reach} generated ${index.meta.generated} stale ${staleFrom}`);
for (const u of units) {
  inp.push(`unit ${u.id} ${u.fn} ${u.roof} ${u.polys.length}`);
  for (const p of u.polys) inp.push(`poly ${p.map(num).join(' ')}`);
}
const seenLine = (word: string, id: string, s: any): string => `${word} ${id} ${rgb(s.wall)} ${rgb(s.roof)} ${opt(s.style)} ${s.flat ? 1 : 0} ${opt(s.flatAt)} ${opt(s.roofStyle)}`;
for (const u of units) {
  if (seenAll.has(u.id)) inp.push(seenLine('seen', u.id, seenAll.get(u.id)));
  if (publishedAll.has(u.id)) inp.push(seenLine('published', u.id, publishedAll.get(u.id)));
}
for (const id of remove) inp.push(`remove ${id}`);
for (const [id, walls] of facades) {
  for (const w of walls) {
    inp.push(`wall ${id} ${w.a[0]} ${w.a[1]} ${w.b[0]} ${w.b[1]} ${opt(w.base)} ${w.plinth ? `${w.plinth.h} ${w.plinth.colour ?? '-'}` : '- -'}`);
    for (const r of w.windows ?? []) inp.push(`window ${r.map(num).join(' ')}`);
    for (const r of w.doors ?? []) inp.push(`door ${r.map(num).join(' ')}`);
    for (const r of w.balconies ?? []) inp.push(`balcony ${r.map(num).join(' ')}`);
    for (const r of w.shopfront ?? []) inp.push(`shopfront ${r.map(num).join(' ')}`);
  }
}
const grounds = new Map<string, number>();
const noteGround = (x: number, z: number): void => {
  grounds.set(`${x} ${z}`, ground(x, z));
};
for (const w of ways) {
  inp.push(`way ${w.id} ${w.refs.length >= 4 && w.refs[0] === w.refs[w.refs.length - 1] ? 1 : 0} ${Object.entries(w.tags).map(([a, b]) => `${a}=${b.replace(/ /g, '_')}`).join(' ')}`);
  inp.push(`coords ${w.coords.map(num).join(' ')}`);
  for (let i = 0; i < w.coords.length; i += 2) noteGround(w.coords[i], w.coords[i + 1]);
}
for (const a of edits.add) {
  inp.push(`add ${a.id} ${a.height} ${a.roof} ${opt(a.ridge)} ${rgb(a.wall)} ${rgb(a.roofColour)} ${opt(a.roofStyle)} ${a.pts.flat().map(num).join(' ')}`);
  for (const p of a.pts) noteGround(p[0], p[1]);
}
for (const id of edits.remove) inp.push(`gone ${id}`);
for (const [key, y] of grounds) inp.push(`ground ${key} ${Number.isFinite(y) ? y : 'nan'}`);
for (const ring of municipality) inp.push(`municipality ${ring.map(num).join(' ')}`);

// ---- what the mesher makes of it ----------------------------------------------------------------------
const t0 = gridIndex(at.x - reach - 100, TILE);
const t1 = gridIndex(at.x + reach + 100, TILE) + 1;
const u0 = gridIndex(at.z - reach - 100, TILE);
const u1 = gridIndex(at.z + reach + 100, TILE) + 1;
const tileSet = (): any => new TileSet(gridStart(t0, TILE), gridStart(u0, TILE), gridStart(t1, TILE), gridStart(u1, TILE), TILE);
const f3 = (v: number): string => (Object.is(v, -0) || Math.abs(v) < 5e-4 ? '0.000' : v.toFixed(3));
/** a mesh of some tiles as numbers: corners, indices, the sums of x, y, z (from the piece's middle), of the bytes, of the shorts, the ground and the wall its triangles cover */
const mesh = (list: any[], name: string): string => {
  let nv = 0;
  let ni = 0;
  let sx = 0;
  let sy = 0;
  let sz = 0;
  let s8 = 0;
  let s16 = 0;
  let level = 0;
  let upright = 0;
  for (const t of list) {
    const m = t[name];
    for (let i = 0; i + 2 < m.idx.length; i += 3) {
      const a = m.idx[i] * 3;
      const b = m.idx[i + 1] * 3;
      const c = m.idx[i + 2] * 3;
      const ux = m.pos[b] - m.pos[a];
      const uy = m.pos[b + 1] - m.pos[a + 1];
      const uz = m.pos[b + 2] - m.pos[a + 2];
      const vx = m.pos[c] - m.pos[a];
      const vy = m.pos[c + 1] - m.pos[a + 1];
      const vz = m.pos[c + 2] - m.pos[a + 2];
      // (signed: which way a triangle looks is part of what is compared)
      level += (uz * vx - ux * vz) / 2;
      upright += Math.hypot(uy * vz - uz * vy, ux * vy - uy * vx) / 2;
    }
    nv += m.pos.length / 3;
    ni += m.idx.length;
    for (let i = 0; i < m.pos.length; i += 3) {
      sx += m.pos[i] - at.x;
      sy += m.pos[i + 1];
      sz += m.pos[i + 2] - at.z;
    }
    for (const a of m.a8) s8 += a;
    for (const a of m.a16) s16 += a;
  }
  return `${name} ${nv} ${ni} ${f3(sx)} ${f3(sy)} ${f3(sz)} ${s8} ${f3(s16)} ${f3(level)} ${f3(upright)}`;
};
const rest = (list: any[]): string => {
  let obs = 0;
  let so = 0;
  let rings = 0;
  let corners = 0;
  let sp = 0;
  for (const t of list) {
    obs += t.bldgObs.length / 2;
    for (let i = 0; i < t.bldgObs.length; i++) so += t.bldgObs[i] * ((i % 7) + 1);
    rings += t.collCnt.length;
    for (const n of t.collCnt) corners += n;
    for (let i = 0; i < t.collPts.length; i += 2) sp += t.collPts[i] - at.x + (t.collPts[i + 1] - at.z) * 2;
  }
  return `obs ${obs} ${so} rings ${rings} ${corners} ${f3(sp)}`;
};
const all = (ts: any): string => {
  const list = [...ts.tiles.values()];
  return `${mesh(list, 'bldg')} ${mesh(list, 'fdet')} ${rest(list)}`;
};
const stat = (s: any): string => `stats ${s.lod2Units} ${s.osmFallback} ${s.triangles} ${s.footprints}`;
const newStats = (): any => ({ lod2Units: 0, osmFallback: 0, triangles: 0, footprints: 0 });
const perTile = (ts: any, out: string[]): void => {
  const list = [...ts.tiles.values()].sort((a: any, b: any) => a.ix - b.ix || a.iz - b.iz);
  for (const t of list) {
    let si = 0;
    for (const name of ['bldg', 'fdet']) for (let i = 0; i < t[name].idx.length; i++) si += t[name].idx[i] * ((i % 13) + 1);
    out.push(`tile ${t.ix} ${t.iz} ${mesh([t], 'bldg')} ${mesh([t], 'fdet')} ${rest([t])} idx ${si}`);
  }
};
const copy = (list: Unit[]): Unit[] => list.map((u) => ({ ...u, polys: u.polys.map((p) => p.slice()) }));

const lines: string[] = [];
lines.push(`piece at ${at.x} ${at.z} reach ${reach} generated ${index.meta.generated} tiles ${t0} ${u0} ${t1} ${u1}`);
lines.push(`units ${units.length} ways ${ways.length} adds ${edits.add.length} walls ${[...facades.values()].reduce((s, w) => s + w.length, 0)} faces-left-out ${skippedFaces}`);
// each model by itself
for (const u of units) {
  const ts = tileSet();
  const stats = newStats();
  const feet = addLod2Buildings(copy([u]), ts, stats, facades, remove, freshAt);
  lines.push(`unit ${u.id} ${stat(stats)} feet ${feet.length} ${all(ts)}`);
}
// all of them into the tiles; their footprints
let lod2: any[];
{
  const ts = tileSet();
  const stats = newStats();
  lod2 = addLod2Buildings(copy(units), ts, stats, facades, remove, freshAt);
  lines.push(`models ${stat(stats)} feet ${lod2.length} ${lod2.reduce((s: number, f: any) => s + f.rings.length, 0)} ${f3(lod2.reduce((s: number, f: any) => s + f.minX + f.maxX - 2 * at.x + f.minZ + f.maxZ - 2 * at.z, 0))}`);
  perTile(ts, lines);
}
// (the footprints of the models without every fifth: what the footprints of OpenStreetMap are to fill)
const sparse = lod2.filter((_: any, i: number) => i % 5 !== 2);
// each footprint by itself: with the models' footprints, and without any
for (const w of ways) {
  const one = { ways: [w], wayCoords: osm.wayCoords };
  const ts = tileSet();
  const stats = newStats();
  addOsmBuildings(one as any, ts, terrain as any, inWorld, municipality, stats, sparse, { add: [], remove: edits.remove });
  const ts2 = tileSet();
  const stats2 = newStats();
  addOsmBuildings(one as any, ts2, terrain as any, inWorld, [], stats2, undefined, { add: [], remove: new Set<string>() });
  lines.push(`way ${w.id} ${stat(stats)} ${all(ts)} alone ${stat(stats2)} ${all(ts2)}`);
}
// each added building by itself
for (const a of edits.add) {
  const ts = tileSet();
  const stats = newStats();
  addOsmBuildings({ ways: [], wayCoords: osm.wayCoords } as any, ts, terrain as any, inWorld, municipality, stats, sparse, { add: [a], remove: new Set<string>() });
  lines.push(`add ${a.id} ${stat(stats)} ${all(ts)}`);
}
// all of them into the tiles: with the models' footprints; without them; only what `keep` says
for (const [name, feet, kp] of [['footprints', sparse, undefined], ['footprints-no-models', undefined, undefined], ['footprints-kept', sparse, keep]] as Array<[string, any, any]>) {
  const ts = tileSet();
  const stats = newStats();
  addOsmBuildings(osm as any, ts, terrain as any, inWorld, municipality, stats, feet, edits, kp);
  lines.push(`${name} ${stat(stats)}`);
  perTile(ts, lines);
}

writeFileSync(`${outDir}/worldgen-buildings-in.txt.gz`, gzipSync(Buffer.from(`${inp.join('\n')}\n`, 'utf8'), { level: 9 }));
writeFileSync(`${outDir}/worldgen-buildings.txt`, `${lines.join('\n')}\n`);
console.log(`${units.length} models, ${ways.length} footprints, ${edits.add.length} to add; ${inp.length} lines of input, ${lines.length} lines to compare`);
