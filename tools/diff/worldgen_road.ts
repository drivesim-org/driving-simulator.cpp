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
 * Not the street detail of mapgen/streetpaint.ts (the port's later stage).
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
// all of it into the tiles, in the order of `build`
{
  const ts = tileSet();
  const mesher = new RoadMesher(world, ts, options) as any;
  for (const e of world.edges) if (edgeIn(e)) mesher.edge(e);
  for (const n of world.nodes) if (nodeIn(n)) mesher.junction(n);
  for (const e of world.edges) if (edgeIn(e)) mesher.markings(e);
  mesher.crossings();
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
