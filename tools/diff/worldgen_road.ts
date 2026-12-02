// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What the original's road mesher (tools/mapgen/roadmesh.ts) makes of a piece of the real map,
 * printed as numbers: the lines tests/worldgen_road_test.cpp expects from the port's
 * src/worldgen/roadmesh.cpp (it prints the same itself and compares with this output, kept as
 * tests/fixtures/worldgen-road.txt).
 *
 *   cd /home/user/driving-simulator
 *   node /path/to/port/tools/diff/worldgen_road.ts > /path/to/port/tests/fixtures/worldgen-road.txt
 *
 * The piece: the chunk of the road network round the map's first start place (Baunatal), of it
 * the roads and junctions within `--reach` metres (700) of that place – each road's surface, each
 * junction, each road's markings and crossings by itself, and then all of them into the tiles.
 * The street detail of mapgen/streetpaint.ts (teeth of tables, build-outs, zigzags, road texts; mouths
 * over a pavement, cycle crossings): of every road and junction of the whole chunk that has any, each
 * by itself, and with the rest in the tiles.  (The build-outs are made by the map's build from the
 * nodes of a road, which the game does not have: here they are told from the record's `bo`, which
 * `buildOutEntries` makes of them – a pair of a choker as one node, any other as a node with a side.)
 */
import { readFileSync } from 'node:fs';
import { gunzipSync } from 'node:zlib';
import { resolve } from 'node:path';

const args = process.argv.slice(2);
const arg = (name: string, dflt: string): string => {
  const i = args.indexOf(`--${name}`);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : dflt;
};
const root = resolve(arg('root', process.cwd()));
const mapDir = resolve(arg('map', `${root}/public/map`));
const reach = Number(arg('reach', '700'));

const { World } = await import(`${root}/src/world/world.ts`);
const { CHUNK, TILE, gridIndex, gridStart } = await import(`${root}/src/world/grid.ts`);
const { RoadMesher } = await import(`${root}/tools/mapgen/roadmesh.ts`);
const { TileSet } = await import(`${root}/tools/mapgen/meshacc.ts`);
const { addStreetDetail } = await import(`${root}/tools/mapgen/streetpaint.ts`);
const { addMedians } = await import(`${root}/tools/mapgen/median.ts`);
const { BO, BO_STRIDE, buildOutEntries } = await import(`${root}/src/world/narrowing.ts`);

const index = JSON.parse(readFileSync(`${mapDir}/map.json`, 'utf8'));
const at = index.spawns[0];
const key = `${gridIndex(at.x, CHUNK)}_${gridIndex(at.z, CHUNK)}`;
const raw = readFileSync(`${mapDir}/w/${key}.json.gz`);
const chunk = JSON.parse((raw[0] === 0x1f && raw[1] === 0x8b ? gunzipSync(raw) : raw).toString('utf8'));
const world = new World({ version: index.version, meta: index.meta, nodes: [], edges: [], banned: [], signals: [], crossings: [], places: [], spawns: [], tiles: [] });
world.add(chunk);
// (the mesher asks the map's record for a road's give-way line: with a map in pieces the record is the chunk's)
for (const [id, e] of chunk.edges) world.json.edges[id] = e;

const near = (x: number, z: number): boolean => Math.abs(x - at.x) <= reach && Math.abs(z - at.z) <= reach;
const nodeIn = (n: any): boolean => !!n && !n.stub && near(n.x, n.z);
const edgeIn = (e: any): boolean => !!e && nodeIn(e.a) && nodeIn(e.b);
const t0 = gridIndex(at.x - reach - 100, TILE);
const t1 = gridIndex(at.x + reach + 100, TILE) + 1;
const u0 = gridIndex(at.z - reach - 100, TILE);
const u1 = gridIndex(at.z + reach + 100, TILE) + 1;
const tileSet = (): any => new TileSet(gridStart(t0, TILE), gridStart(u0, TILE), gridStart(t1, TILE), gridStart(u1, TILE), TILE);
const options = { ground: () => NaN, only: { edge: edgeIn, node: nodeIn } };

const lines: string[] = [];
const f = (v: number): string => (Object.is(v, -0) || Math.abs(v) < 5e-4 ? '0.000' : v.toFixed(3));
/** a layer of a set of tiles as numbers: vertices, indices, the sums of x, y, z (from the start place), of the attributes, of the indices */
const layer = (ts: any, name: string): string => {
  let nv = 0;
  let ni = 0;
  let sx = 0;
  let sy = 0;
  let sz = 0;
  let sa = 0;
  let area = 0;
  for (const t of ts.tiles.values()) {
    const m = t[name];
    // (the ground the triangles cover, seen from above: the same however a polygon was cut into triangles)
    for (let i = 0; i + 2 < m.idx.length; i += 3) {
      const a = m.idx[i] * 3;
      const b = m.idx[i + 1] * 3;
      const c = m.idx[i + 2] * 3;
      area += Math.abs((m.pos[b] - m.pos[a]) * (m.pos[c + 2] - m.pos[a + 2]) - (m.pos[c] - m.pos[a]) * (m.pos[b + 2] - m.pos[a + 2])) / 2;
    }
    nv += m.pos.length / 3;
    ni += m.idx.length;
    for (let i = 0; i < m.pos.length; i += 3) {
      sx += m.pos[i] - at.x;
      sy += m.pos[i + 1];
      sz += m.pos[i + 2] - at.z;
    }
    for (const a of m.a8) sa += a;
  }
  return `${name} ${nv} ${ni} ${f(sx)} ${f(sy)} ${f(sz)} ${sa} ${f(area)}`;
};
const all = (ts: any): string => `${layer(ts, 'ground')} ${layer(ts, 'mark')} ${layer(ts, 'struct')}`;

lines.push(`chunk ${key} at ${at.x} ${at.z} reach ${reach} tiles ${t0} ${u0} ${t1} ${u1}`);
const edges = world.edges.filter(edgeIn);
const nodes = world.nodes.filter(nodeIn);
lines.push(`edges ${edges.length} nodes ${nodes.length}`);
for (const e of edges) {
  const ts = tileSet();
  (new RoadMesher(world, ts, options) as any).edge(e);
  lines.push(`edge ${e.id} ${all(ts)}`);
}
for (const n of nodes) {
  const ts = tileSet();
  (new RoadMesher(world, ts, options) as any).junction(n);
  lines.push(`node ${n.id} ${all(ts)}`);
}
for (const e of edges) {
  const ts = tileSet();
  (new RoadMesher(world, ts, options) as any).markings(e);
  lines.push(`marks ${e.id} ${all(ts)}`);
}
{
  const ts = tileSet();
  (new RoadMesher(world, ts, options) as any).crossings();
  lines.push(`crossings ${all(ts)}`);
}
// the street detail: the nodes of the build-outs as the records' `bo` tells them
const features: any[] = [];
for (const [id, e] of chunk.edges) {
  if (!e.bo) continue;
  const feats: any[] = [];
  for (let i = 0; i + BO_STRIDE <= e.bo.length; i += BO_STRIDE) {
    const [s, side, len, want, flags] = e.bo.slice(i, i + BO_STRIDE);
    const tags: Record<string, string> = { traffic_calming: 'choker', length: String(len) };
    if (want > 0) tags['traffic_calming:depth'] = String(want);
    if (flags & BO.BEACON) tags.beacon = 'yes';
    if (flags & BO.BARE) tags.planted = 'no';
    if (flags & BO.NO_TREE) tags.tree = 'no';
    if (flags & BO.PAIRED) i += BO_STRIDE;
    else tags.side = side > 0 ? 'left' : 'right';
    feats.push({ kind: 'bump', s, tags });
  }
  if (JSON.stringify(buildOutEntries(feats)) !== JSON.stringify(e.bo)) throw new Error(`road ${id}: its build-outs cannot be told as nodes`);
  features[id] = feats;
}
const trees = (ts: any): string => {
  let n = 0;
  let sum = 0;
  for (const t of ts.tiles.values()) {
    n += t.trees.length;
    for (const v of t.trees) sum += v;
  }
  return `trees ${n} ${f(sum)}`;
};
const any = (ts: any): boolean => [...ts.tiles.values()].some((t: any) => t.ground.idx.length + t.mark.idx.length + t.struct.idx.length + t.trees.length > 0);
const total = { tables: 0, buildOuts: 0, mouths: 0, zigzags: 0, texts: 0, cycleCrossings: 0 };
const cx = gridStart(gridIndex(at.x, CHUNK), CHUNK);
const cz = gridStart(gridIndex(at.z, CHUNK), CHUNK);
const chunkSet = (): any => new TileSet(cx - 2 * TILE, cz - 2 * TILE, cx + CHUNK + 2 * TILE, cz + CHUNK + 2 * TILE, TILE);
// (asked only where there can be any – a table, a build-out, a zigzag, a text; a mouth, cycle lanes: the port goes
//  through every road and junction, and a line it has beyond these would be one too many)
for (const e of world.edges) {
  if (!e || e.a.stub || e.b.stub) continue;
  const j = world.json.edges[e.id];
  if (!e.calm && !features[e.id] && !j?.zz && !j?.zs?.length && !j?.rt?.length) continue;
  const ts = chunkSet();
  const st = addStreetDetail(world, ts, features, { edge: (x: any) => x === e, node: () => false });
  for (const k of Object.keys(total)) (total as any)[k] += (st as any)[k];
  if (any(ts)) lines.push(`detail-edge ${e.id} ${all(ts)} ${trees(ts)}`);
}
for (const n of world.nodes) {
  if (!n || n.stub) continue;
  if (!n.arms.some((a: any) => a.edge.mouth || a.edge.xl?.c || a.edge.xr?.c)) continue;
  const ts = chunkSet();
  const st = addStreetDetail(world, ts, features, { edge: () => false, node: (x: any) => x === n });
  for (const k of Object.keys(total)) (total as any)[k] += (st as any)[k];
  if (any(ts)) lines.push(`detail-node ${n.id} ${all(ts)}`);
}
lines.push(`detail ${total.tables} ${total.buildOuts} ${total.mouths} ${total.zigzags} ${total.texts} ${total.cycleCrossings}`);
// … and what this piece of the map has none of – raised tables, build-outs – and more zigzags and texts: made up
// on the first six two-way roads near the start place that are long enough
{
  const made = JSON.parse(JSON.stringify(chunk));
  const picked: number[] = [];
  for (const e of edges) if (picked.length < 6 && e.lanesF > 0 && e.lanesB > 0 && e.len - e.cutA - e.cutB > 70) picked.push(e.id);
  const feats2: any[] = [];
  picked.forEach((id, k) => {
    const j = made.edges.find((entry: any) => entry[0] === id)[1];
    const len = world.edges[id].len;
    const m = Math.round(len * 50) / 100;
    j.cm = [m, 1, 6, 0.1];
    j.zz = (k % 3) + 1;
    j.zs = [m - 20, m - 8, 1, m + 9, m + 30, 2];
    j.rt = [['BUS 30', Math.round(len * 30) / 100, 1], ['Schule Straße', Math.round(len * 70) / 100, -1]];
    const r = (v: number): number => Math.round(v * 100) / 100;
    j.bo = k % 3 === 0 ? [r(m - 18), -1, 5, 0, 3, r(m - 18), 1, 5, 0, 3] : k % 3 === 1 ? [r(m - 22), -1, 6, 0, 0, r(m - 12.4), 1, 6, 0, 8] : [r(m + 16), 1, 4, 1.2, 4, r(m + 24), -1, 7, 0, 2];
    const f: any[] = [];
    for (let i = 0; i + BO_STRIDE <= j.bo.length; i += BO_STRIDE) {
      const [s, side, l, want, flags] = j.bo.slice(i, i + BO_STRIDE);
      const tags: Record<string, string> = { traffic_calming: 'choker', length: String(l) };
      if (want > 0) tags['traffic_calming:depth'] = String(want);
      if (flags & BO.BEACON) tags.beacon = 'yes';
      if (flags & BO.BARE) tags.planted = 'no';
      if (flags & BO.NO_TREE) tags.tree = 'no';
      if (flags & BO.PAIRED) i += BO_STRIDE;
      else tags.side = side > 0 ? 'left' : 'right';
      f.push({ kind: 'bump', s, tags });
    }
    if (JSON.stringify(buildOutEntries(f)) !== JSON.stringify(j.bo)) throw new Error(`made-up road ${id}: its build-outs cannot be told as nodes`);
    feats2[id] = f;
  });
  const world2 = new World({ version: index.version, meta: index.meta, nodes: [], edges: [], banned: [], signals: [], crossings: [], places: [], spawns: [], tiles: [] });
  world2.add(made);
  for (const [id, e] of made.edges) world2.json.edges[id] = e;
  const sum = { tables: 0, buildOuts: 0, mouths: 0, zigzags: 0, texts: 0, cycleCrossings: 0 };
  for (const id of picked) {
    const e = world2.edges[id];
    const ts = chunkSet();
    const st = addStreetDetail(world2, ts, feats2, { edge: (x: any) => x === e, node: () => false });
    for (const k of Object.keys(sum)) (sum as any)[k] += (st as any)[k];
    lines.push(`made-edge ${id} ${all(ts)} ${trees(ts)}`);
    // (the road itself over its table)
    const ts2 = chunkSet();
    (new RoadMesher(world2, ts2, options) as any).edge(e);
    lines.push(`made-road ${id} ${all(ts2)}`);
  }
  lines.push(`made ${sum.tables} ${sum.buildOuts} ${sum.mouths} ${sum.zigzags} ${sum.texts} ${sum.cycleCrossings}`);
}
// the medians of the dual roads of the chunk (mapgen/median.ts): by tile – without the cars parked in them, which the
// port leaves to the tiles' lists (and so their collision walls)
{
  const ts = chunkSet();
  const st = addMedians(world, ts);
  lines.push(`medians ${f(st.km)} ${st.trees} ${f(st.hedgeKm)}`);
  const tiles = [...ts.tiles.values()].sort((a: any, b: any) => a.ix - b.ix || a.iz - b.iz);
  for (const t of tiles) {
    const one = { tiles: new Map([['t', t]]) };
    if (t.ground.idx.length + t.struct.idx.length + t.trees.length) lines.push(`median-tile ${t.ix} ${t.iz} ${all(one)} ${trees(one)}`);
  }
}
// all of it into the tiles, in the order of `build`
{
  const ts = tileSet();
  const mesher = new RoadMesher(world, ts, options) as any;
  for (const e of world.edges) if (edgeIn(e)) mesher.edge(e);
  for (const n of world.nodes) if (nodeIn(n)) mesher.junction(n);
  for (const e of world.edges) if (edgeIn(e)) mesher.markings(e);
  mesher.crossings();
  addStreetDetail(world, ts, features, options.only);
  lines.push(`stats ${mesher.stats.edges} ${mesher.stats.junctions} ${mesher.stats.paintQuads} ${mesher.stats.bridges}`);
  const tiles = [...ts.tiles.values()].sort((a: any, b: any) => a.ix - b.ix || a.iz - b.iz);
  for (const t of tiles) {
    const one = { tiles: new Map([['t', t]]) };
    let si = 0;
    for (const name of ['ground', 'mark', 'struct']) for (let i = 0; i < t[name].idx.length; i++) si += t[name].idx[i] * ((i % 13) + 1);
    lines.push(`tile ${t.ix} ${t.iz} ${all(one)} idx ${si} coll ${t.collSeg.length}`);
  }
}
console.log(lines.join('\n'));
