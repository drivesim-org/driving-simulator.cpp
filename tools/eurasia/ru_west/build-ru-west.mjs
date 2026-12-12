#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build playable DriveSim 3.0.0 500 m FSB1 tiles, 4 km road network chunks,
 * Hugging Face macro-cell archives (tiles.tar + tiles.mti + world.json), and
 * Tier-1 highway backbone (backbone.bbn) for European Russia (`world-ru-west`):
 *   Smolensk (M1) -> Moscow (Kremlin / Tverskaya / Kutuzovsky / Moscow-City / TTK)
 *   -> Nizhny Novgorod (M7 / Oka) -> Kazan (Kremlin / Millennium Bridge / M7-M12).
 *
 * Uses exact pan-Eurasian `lcc_eurasia` projection from `tools/germany/projection.mjs`
 * and packs via `tools/germany/pack-macro-cell.mjs` + `tools/germany/build-backbone.mjs`.
 * Strict EN/DE source rule: zero literal Cyrillic characters in code or JSON output.
 */
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gzipSync } from 'node:zlib';

import {
  GRID_OFFSET,
  MACRO_TILES,
  TILE_SIZE,
  lccEurasiaLatLonToWorld,
  macroIndex,
} from '../../germany/projection.mjs';
import { RU_WEST_HUBS } from './fetch-osm.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(HERE, '../../..');
const GERMANY_DIR = join(REPO_ROOT, 'tools/germany');
const CACHE_DIR = '/home/user/.gemini/antigravity/scratch/eurasia_packs/osm_cache_ru_west';
const WORK_DIR = '/home/user/.gemini/antigravity/scratch/eurasia_packs/work_ru_west';
const OUT_DIR = '/home/user/.gemini/antigravity/scratch/eurasia_packs/world-ru-west';

const POS_XZ_SCALE = 0.02;
const POS_Y_SCALE = 0.01;
const UV_SCALE = 0.02;
const TREE_SCALE = 0.1;
const TREE_H_SCALE = 0.2;
const RING_SCALE = 0.02;
const TERRAIN_N = 101;
const TERRAIN_SCALE = 0.04;
const COVER_N = 250;
const CHUNK_SIZE = 4000;

// Ground material IDs matching src/world/tilefmt.h
const GM_ASPHALT = 0;
const GM_PAVING = 2;
const GM_SETT = 3;
const GM_SIDEWALK = 7;
const GM_KERB = 8;
const GM_RAIL_BALLAST = 11;
const GM_PAINT_WHITE = 20;
const GM_PAINT_YELLOW = 21;

// Cover classes matching src/world/cover.h
const COVER_MEADOW = 0;
const COVER_GRASS = 2;
const COVER_FOREST = 3;
const COVER_RESIDENTIAL = 5;
const COVER_COMMERCIAL = 6;
const COVER_INDUSTRIAL = 7;
const COVER_RAILWAY = 12;
const COVER_ASPHALT = 15;
const COVER_WATER = 17;

// Building styles matching src/world/tilefmt.h
const BS_WALL_HOUSE = 0;
const BS_WALL_COMMERCIAL = 2;
const BS_WALL_PUBLIC = 3;
const BS_WALL_CHURCH = 4;
const BS_WALL_BRICK = 6;
const BS_ROOF_TILES = 8;
const BS_ROOF_FLAT = 9;
const BS_ROOF_METAL = 10;

// Road classes matching src/world/types.h
const CLS_BY_HIGHWAY = {
  motorway: 0,
  motorway_link: 1,
  trunk: 2,
  trunk_link: 3,
  primary: 4,
  primary_link: 5,
  secondary: 6,
  secondary_link: 7,
  tertiary: 8,
  tertiary_link: 9,
  unclassified: 10,
  residential: 11,
  living_street: 12,
  service: 13,
};

const DEFAULT_LANES = [4, 2, 4, 2, 4, 2, 2, 1, 2, 1, 2, 2, 1, 1];
const DEFAULT_LANE_W = [3.75, 3.5, 3.6, 3.5, 3.5, 3.25, 3.25, 3.0, 3.1, 3.0, 3.0, 2.8, 2.7, 2.6];
const DEFAULT_SPEED_RU = [110, 60, 90, 60, 60, 50, 60, 40, 60, 40, 50, 40, 20, 20];

// Pure ASCII code-point transliteration (GOST/BGN-style) with ZERO literal Cyrillic in source code.
const CYR_MAP = new Map([
  [0x0410, 'A'], [0x0411, 'B'], [0x0412, 'V'], [0x0413, 'G'], [0x0414, 'D'], [0x0415, 'E'],
  [0x0401, 'Yo'], [0x0416, 'Zh'], [0x0417, 'Z'], [0x0418, 'I'], [0x0419, 'Y'], [0x041a, 'K'],
  [0x041b, 'L'], [0x041c, 'M'], [0x041d, 'N'], [0x041e, 'O'], [0x041f, 'P'], [0x0420, 'R'],
  [0x0421, 'S'], [0x0422, 'T'], [0x0423, 'U'], [0x0424, 'F'], [0x0425, 'Kh'], [0x0426, 'Ts'],
  [0x0427, 'Ch'], [0x0428, 'Sh'], [0x0429, 'Shch'], [0x042a, ''], [0x042b, 'Y'], [0x042c, ''],
  [0x042d, 'E'], [0x042e, 'Yu'], [0x042f, 'Ya'],
  [0x0430, 'a'], [0x0431, 'b'], [0x0432, 'v'], [0x0433, 'g'], [0x0434, 'd'], [0x0435, 'e'],
  [0x0451, 'yo'], [0x0436, 'zh'], [0x0437, 'z'], [0x0438, 'i'], [0x0439, 'y'], [0x043a, 'k'],
  [0x043b, 'l'], [0x043c, 'm'], [0x043d, 'n'], [0x043e, 'o'], [0x043f, 'p'], [0x0440, 'r'],
  [0x0441, 's'], [0x0442, 't'], [0x0443, 'u'], [0x0444, 'f'], [0x0445, 'kh'], [0x0446, 'ts'],
  [0x0447, 'ch'], [0x0448, 'sh'], [0x0449, 'shch'], [0x044a, ''], [0x044b, 'y'], [0x044c, ''],
  [0x044d, 'e'], [0x044e, 'yu'], [0x044f, 'ya'],
]);

function toAsciiLabel(str) {
  if (!str) return '';
  let out = '';
  for (let i = 0; i < str.length; i++) {
    const code = str.charCodeAt(i);
    if (CYR_MAP.has(code)) {
      out += CYR_MAP.get(code);
    } else if (code >= 0x0400 && code <= 0x04ff) {
      // Drop any remaining regional Cyrillic extensions cleanly
    } else if (code >= 32 && code <= 126) {
      out += str[i];
    } else if (code === 0x00ab || code === 0x00bb) {
      out += '"';
    } else if (code === 0x2013 || code === 0x2014) {
      out += '-';
    }
  }
  return out.replace(/\s+/g, ' ').trim();
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function clampI16(v) {
  return clamp(Math.round(v), -32767, 32767);
}

function tileIdx(v) {
  return Math.floor((v + GRID_OFFSET) / TILE_SIZE);
}

function tileCenter(idx) {
  return idx * TILE_SIZE - GRID_OFFSET + TILE_SIZE * 0.5;
}

function chunkIdx(v) {
  return Math.floor((v + GRID_OFFSET) / CHUNK_SIZE);
}

function hash01(seed) {
  const x = Math.sin(seed * 12.9898 + 78.233) * 43758.5453;
  return x - Math.floor(x);
}

/** Deterministic smooth value noise for natural terrain hills & river valleys. */
function smoothNoise(x, z, cell, seed) {
  const fx = x / cell;
  const fz = z / cell;
  const ix = Math.floor(fx);
  const iz = Math.floor(fz);
  const tx = fx - ix;
  const tz = fz - iz;
  const sx = tx * tx * (3 - 2 * tx);
  const sz = tz * tz * (3 - 2 * tz);
  const lat = (a, b) => {
    let h = Math.imul(a, 374761393) + Math.imul(b, 668265263) + Math.imul(seed, 2246822519);
    h = Math.imul(h ^ (h >>> 13), 1274126177);
    h = h ^ (h >>> 16);
    return ((h >>> 0) & 0xffffff) / 0x7fffff - 1.0;
  };
  const a = lat(ix, iz);
  const b = lat(ix + 1, iz);
  const c = lat(ix, iz + 1);
  const d = lat(ix + 1, iz + 1);
  return a + (b - a) * sx + (c - a) * sz + (a - b - c + d) * sx * sz;
}

/** Simple robust 2D polygon triangulation (ear clipping for convex/concave building footprints). */
function triangulatePoly2D(pts) {
  const n = pts.length;
  if (n < 3) return [];
  // Ensure CCW winding
  let area2 = 0;
  for (let i = 0; i < n; i++) {
    const a = pts[i];
    const b = pts[(i + 1) % n];
    area2 += a[0] * b[1] - b[0] * a[1];
  }
  const indices = [];
  if (area2 >= 0) {
    for (let i = 0; i < n; i++) indices.push(i);
  } else {
    for (let i = n - 1; i >= 0; i--) indices.push(i);
  }
  const cross = (a, b, c) => (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
  const ptInTri = (p, a, b, c) => {
    const c1 = cross(a, b, p);
    const c2 = cross(b, c, p);
    const c3 = cross(c, a, p);
    return c1 >= -1e-6 && c2 >= -1e-6 && c3 >= -1e-6;
  };
  const tris = [];
  let guard = n * n + 8;
  while (indices.length > 3 && guard-- > 0) {
    let earFound = false;
    const m = indices.length;
    for (let i = 0; i < m; i++) {
      const iPrev = indices[(i + m - 1) % m];
      const iCurr = indices[i];
      const iNext = indices[(i + 1) % m];
      const a = pts[iPrev];
      const b = pts[iCurr];
      const c = pts[iNext];
      if (cross(a, b, c) <= 1e-6) continue;
      let contains = false;
      for (let j = 0; j < m; j++) {
        const idx = indices[j];
        if (idx === iPrev || idx === iCurr || idx === iNext) continue;
        if (ptInTri(pts[idx], a, b, c)) {
          contains = true;
          break;
        }
      }
      if (!contains) {
        tris.push(iPrev, iCurr, iNext);
        indices.splice(i, 1);
        earFound = true;
        break;
      }
    }
    if (!earFound) break;
  }
  if (indices.length === 3) {
    tris.push(indices[0], indices[1], indices[2]);
  } else if (indices.length > 3) {
    for (let i = 1; i + 1 < indices.length; i++) {
      tris.push(indices[0], indices[i], indices[i + 1]);
    }
  }
  return tris;
}

/** Point-in-polygon test for 2D rasterization. */
function pointInPoly(px, pz, ring) {
  let inside = false;
  for (let i = 0, j = ring.length - 1; i < ring.length; j = i++) {
    const xi = ring[i][0], zi = ring[i][1];
    const xj = ring[j][0], zj = ring[j][1];
    const intersect = (zi > pz) !== (zj > pz) && px < ((xj - xi) * (pz - zi)) / (zj - zi + 1e-12) + xi;
    if (intersect) inside = !inside;
  }
  return inside;
}

/** Mesh accumulator matching DriveSim FSB1 tile conventions. */
class TileMesh {
  constructor(n8, n16 = 0) {
    this.n8 = n8;
    this.n16 = n16;
    this.pos = []; // [x, y, z] in world metres
    this.a8 = [];
    this.a16 = [];
    this.idx = [];
  }
  vert(x, y, z, a8Arr, a16Arr = null) {
    const id = this.pos.length / 3;
    this.pos.push(x, y, z);
    for (let i = 0; i < this.n8; i++) this.a8.push(a8Arr ? a8Arr[i] ?? 0 : 0);
    for (let i = 0; i < this.n16; i++) this.a16.push(a16Arr ? a16Arr[i] ?? 0 : 0);
    return id;
  }
  tri(a, b, c, nx = 0, ny = 1, nz = 0) {
    const ax = this.pos[a * 3], ay = this.pos[a * 3 + 1], az = this.pos[a * 3 + 2];
    const bx = this.pos[b * 3], by = this.pos[b * 3 + 1], bz = this.pos[b * 3 + 2];
    const cx = this.pos[c * 3], cy = this.pos[c * 3 + 1], cz = this.pos[c * 3 + 2];
    const ux = bx - ax, uy = by - ay, uz = bz - az;
    const vx = cx - ax, vy = cy - ay, vz = cz - az;
    const fx = uy * vz - uz * vy;
    const fy = uz * vx - ux * vz;
    const fz = ux * vy - uy * vx;
    if (fx * nx + fy * ny + fz * nz >= 0) {
      this.idx.push(a, b, c);
    } else {
      this.idx.push(a, c, b);
    }
  }
  quad(a, b, c, d, nx = 0, ny = 1, nz = 0) {
    this.tri(a, b, c, nx, ny, nz);
    this.tri(a, c, d, nx, ny, nz);
  }
}

/** Pack FSB1 binary tile buffer matching src/world/tilefmt.cpp byte-for-byte. */
function packFsb1(headerObj, sectionsList) {
  const secInfos = {};
  const payloadParts = [];
  let off = 0;
  for (const { name, type, arr } of sectionsList) {
    if (!arr || arr.length === 0) continue;
    off = (off + 3) & ~3;
    const bytesPerElem = type === 'u8' || type === 'i8' ? 1 : type === 'u16' || type === 'i16' ? 2 : 4;
    const buf = Buffer.allocUnsafe(arr.length * bytesPerElem);
    if (type === 'u8') {
      for (let i = 0; i < arr.length; i++) buf[i] = arr[i] & 0xff;
    } else if (type === 'i8') {
      for (let i = 0; i < arr.length; i++) buf.writeInt8(clamp(Math.round(arr[i]), -128, 127), i);
    } else if (type === 'u16') {
      for (let i = 0; i < arr.length; i++) buf.writeUInt16LE(clamp(Math.round(arr[i]), 0, 65535), i * 2);
    } else if (type === 'i16') {
      for (let i = 0; i < arr.length; i++) buf.writeInt16LE(clampI16(arr[i]), i * 2);
    } else if (type === 'u32') {
      for (let i = 0; i < arr.length; i++) buf.writeUInt32LE(arr[i] >>> 0, i * 4);
    } else if (type === 'i32') {
      for (let i = 0; i < arr.length; i++) buf.writeInt32LE(arr[i] | 0, i * 4);
    } else {
      for (let i = 0; i < arr.length; i++) buf.writeFloatLE(arr[i], i * 4);
    }
    secInfos[name] = { off, n: arr.length, t: type };
    payloadParts.push({ off, buf });
    off += buf.length;
  }
  const payloadLen = (off + 3) & ~3;
  const hdrWithSec = { ...headerObj, sections: secInfos };
  let jsonStr = JSON.stringify(hdrWithSec);
  const pad = (4 - (Buffer.byteLength(jsonStr, 'utf8') & 3)) & 3;
  if (pad > 0) jsonStr += ' '.repeat(pad);
  const jsonBuf = Buffer.from(jsonStr, 'utf8');
  const out = Buffer.alloc(8 + jsonBuf.length + payloadLen, 0);
  out.write('FSB1', 0, 4, 'ascii');
  out.writeUInt32LE(jsonBuf.length, 4);
  jsonBuf.copy(out, 8);
  const base = 8 + jsonBuf.length;
  for (const part of payloadParts) {
    part.buf.copy(out, base + part.off);
  }
  return out;
}

class TileBucket {
  constructor(ix, iz, hub) {
    this.ix = ix;
    this.iz = iz;
    this.cx = tileCenter(ix);
    this.cz = tileCenter(iz);
    this.minX = this.cx - TILE_SIZE * 0.5;
    this.minZ = this.cz - TILE_SIZE * 0.5;
    this.hub = hub;
    this.ground = new TileMesh(1, 0);
    this.mark = new TileMesh(1, 0);
    this.struct = new TileMesh(3, 0);
    this.bldg = new TileMesh(4, 4);
    this.collCnt = [];
    this.collPts = [];
    this.signs = [];
    this.objects = [];
    this.trees = []; // [x, z, h, kind]
    this.waterPolys = [];
    this.coverPolys = []; // { cls, ring }
    this.roadPolylines = []; // { pts, halfW, isRail }
  }
}

function addRibbonQuad(mesh, p0, p1, halfW, yOff, attr8, nx = 0, ny = 1, nz = 0) {
  const dx = p1[0] - p0[0];
  const dz = p1[2] - p0[2];
  const L = Math.hypot(dx, dz);
  if (L < 0.05) return;
  const rx = -dz / L;
  const rz = dx / L;
  const v0 = mesh.vert(p0[0] - rx * halfW, p0[1] + yOff, p0[2] - rz * halfW, attr8);
  const v1 = mesh.vert(p0[0] + rx * halfW, p0[1] + yOff, p0[2] + rz * halfW, attr8);
  const v2 = mesh.vert(p1[0] + rx * halfW, p1[1] + yOff, p1[2] + rz * halfW, attr8);
  const v3 = mesh.vert(p1[0] - rx * halfW, p1[1] + yOff, p1[2] - rz * halfW, attr8);
  mesh.quad(v0, v1, v2, v3, nx, ny, nz);
}

function addStripOffset(mesh, p0, p1, offA, offB, yA, yB, attr8) {
  const dx = p1[0] - p0[0];
  const dz = p1[2] - p0[2];
  const L = Math.hypot(dx, dz);
  if (L < 0.05) return;
  const rx = -dz / L;
  const rz = dx / L;
  const v0 = mesh.vert(p0[0] + rx * offA, p0[1] + yA, p0[2] + rz * offA, attr8);
  const v1 = mesh.vert(p0[0] + rx * offB, p0[1] + yB, p0[2] + rz * offB, attr8);
  const v2 = mesh.vert(p1[0] + rx * offB, p1[1] + yB, p1[2] + rz * offB, attr8);
  const v3 = mesh.vert(p1[0] + rx * offA, p1[1] + yA, p1[2] + rz * offA, attr8);
  mesh.quad(v0, v1, v2, v3, 0, 1, 0);
}

function addVerticalWall(mesh, p0, p1, off, yBot, yTop, attr8) {
  const dx = p1[0] - p0[0];
  const dz = p1[2] - p0[2];
  const L = Math.hypot(dx, dz);
  if (L < 0.05) return;
  const rx = -dz / L;
  const rz = dx / L;
  const v0 = mesh.vert(p0[0] + rx * off, p0[1] + yBot, p0[2] + rz * off, attr8);
  const v1 = mesh.vert(p1[0] + rx * off, p1[1] + yBot, p1[2] + rz * off, attr8);
  const v2 = mesh.vert(p1[0] + rx * off, p1[1] + yTop, p1[2] + rz * off, attr8);
  const v3 = mesh.vert(p0[0] + rx * off, p0[1] + yTop, p0[2] + rz * off, attr8);
  mesh.quad(v0, v1, v2, v3, rx, 0, rz);
  mesh.quad(v1, v0, v3, v2, -rx, 0, -rz);
}

function hubGroundHeight(hub, wx, wz) {
  const seed = hub.id.length * 131 + hub.id.charCodeAt(0) * 17;
  const hills =
    smoothNoise(wx, wz, 950, seed) * 5.2 +
    smoothNoise(wx + 410, wz - 720, 320, seed + 5) * 1.9 +
    smoothNoise(wx - 220, wz + 510, 110, seed + 11) * 0.45;
  return hub.baseElevation + hills;
}

function rasterizeDisc(cov, tx0, tz0, wx, wz, rad, cls) {
  const step = TILE_SIZE / COVER_N;
  const ci = Math.floor((wx - tx0) / step);
  const cj = Math.floor((wz - tz0) / step);
  const rCells = Math.max(1, Math.ceil(rad / step));
  const i0 = Math.max(0, ci - rCells);
  const i1 = Math.min(COVER_N - 1, ci + rCells);
  const j0 = Math.max(0, cj - rCells);
  const j1 = Math.min(COVER_N - 1, cj + rCells);
  for (let j = j0; j <= j1; j++) {
    for (let i = i0; i <= i1; i++) {
      cov[j * COVER_N + i] = cls;
    }
  }
}

function rasterizeSegment(cov, tx0, tz0, x0, z0, x1, z1, halfW, cls) {
  const dist = Math.hypot(x1 - x0, z1 - z0);
  const steps = Math.max(1, Math.ceil(dist / 2.2));
  for (let s = 0; s <= steps; s++) {
    const t = s / steps;
    rasterizeDisc(cov, tx0, tz0, x0 + (x1 - x0) * t, z0 + (z1 - z0) * t, halfW, cls);
  }
}

function rasterizePoly(cov, tx0, tz0, ring, cls) {
  if (ring.length < 3) return;
  let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
  for (const p of ring) {
    if (p[0] < minX) minX = p[0];
    if (p[0] > maxX) maxX = p[0];
    if (p[1] < minZ) minZ = p[1];
    if (p[1] > maxZ) maxZ = p[1];
  }
  const step = TILE_SIZE / COVER_N;
  const i0 = clamp(Math.floor((minX - tx0) / step), 0, COVER_N - 1);
  const i1 = clamp(Math.ceil((maxX - tx0) / step), 0, COVER_N - 1);
  const j0 = clamp(Math.floor((minZ - tz0) / step), 0, COVER_N - 1);
  const j1 = clamp(Math.ceil((maxZ - tz0) / step), 0, COVER_N - 1);
  if (i1 < i0 || j1 < j0) return;
  for (let j = j0; j <= j1; j++) {
    const pz = tz0 + (j + 0.5) * step;
    for (let i = i0; i <= i1; i++) {
      const px = tx0 + (i + 0.5) * step;
      if (pointInPoly(px, pz, ring)) {
        cov[j * COVER_N + i] = cls;
      }
    }
  }
}

const RUSSIAN_WALL_PALETTE = [
  [234, 224, 202], // warm Moscow neoclassical cream
  [224, 198, 152], // St. Petersburg / Moscow ochre plaster
  [232, 232, 226], // Kazan white limestone / plaster
  [208, 168, 146], // terracotta stucco
  [184, 114, 96],  // historic Russian red brick
  [204, 210, 214], // modern panel/office light grey
  [188, 198, 206], // commercial curtain-wall neutral
];

const RUSSIAN_ROOF_PALETTE = [
  [78, 108, 92],   // traditional Russian copper-green metal roof
  [136, 68, 54],   // terracotta / oxide-red roof
  [92, 96, 102],   // slate grey flat roof
  [114, 118, 122], // modern metal roof
];

function classifyBuilding(tags) {
  const b = (tags.building || 'yes').toLowerCase();
  const levels = parseFloat(tags['building:levels']);
  const hTag = parseFloat(tags.height);
  let style = BS_WALL_HOUSE;
  let wallH = 12.0;
  if (['church', 'cathedral', 'mosque', 'chapel'].includes(b)) {
    style = BS_WALL_CHURCH;
    wallH = 16.0;
  } else if (['commercial', 'office', 'retail', 'hotel', 'supermarket', 'industrial', 'warehouse'].includes(b)) {
    style = BS_WALL_COMMERCIAL;
    wallH = 16.0;
  } else if (['public', 'civic', 'university', 'school', 'hospital', 'government', 'museum', 'train_station'].includes(b)) {
    style = BS_WALL_PUBLIC;
    wallH = 14.0;
  } else if (['apartments', 'residential'].includes(b)) {
    style = BS_WALL_HOUSE;
    wallH = 18.0;
  } else if (['garage', 'garages', 'shed', 'kiosk', 'service'].includes(b)) {
    style = BS_WALL_HOUSE;
    wallH = 3.5;
  }
  if (Number.isFinite(levels) && levels > 0) {
    wallH = clamp(levels * 3.1 + 0.6, 3.0, 220.0);
  }
  if (Number.isFinite(hTag) && hTag > 1.5) {
    wallH = clamp(hTag, 3.0, 320.0);
  }
  return { style, wallH };
}

function processHub(hub, rawDoc, tileMap, chunksMap, routeWays, routeNodes, idCounters, placesOut, spawnsOut) {
  const nodesByOsm = new Map();
  const ways = [];
  for (const el of rawDoc.elements) {
    if (el.type === 'node' && typeof el.lat === 'number' && typeof el.lon === 'number') {
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      nodesByOsm.set(el.id, { id: el.id, lat: el.lat, lon: el.lon, x: w.x, z: w.z, tags: el.tags || null });
    } else if (el.type === 'way' && Array.isArray(el.nodes) && el.nodes.length >= 2) {
      ways.push(el);
    }
  }

  const getTile = (wx, wz) => {
    const ix = tileIdx(wx);
    const iz = tileIdx(wz);
    const key = `${ix}_${iz}`;
    let tb = tileMap.get(key);
    if (!tb) {
      tb = new TileBucket(ix, iz, hub);
      tileMap.set(key, tb);
    }
    return tb;
  };

  // 1. Collect water & landcover polygons first (so terrain carves river channels!)
  let waterCount = 0;
  let coverCount = 0;
  for (const w of ways) {
    const t = w.tags || {};
    const isClosed = w.nodes[0] === w.nodes[w.nodes.length - 1] && w.nodes.length >= 4;
    if (!isClosed) continue;
    let coverCls = -1;
    let isWater = false;
    if (t.natural === 'water' || t.waterway === 'riverbank') {
      coverCls = COVER_WATER;
      isWater = true;
    } else if (t.landuse === 'forest' || t.leisure === 'park' || t.leisure === 'garden') {
      coverCls = t.landuse === 'forest' ? COVER_FOREST : COVER_GRASS;
    } else if (t.landuse === 'grass' || t.landuse === 'meadow' || t.leisure === 'pitch') {
      coverCls = COVER_GRASS;
    } else if (t.landuse === 'residential') {
      coverCls = COVER_RESIDENTIAL;
    } else if (t.landuse === 'commercial' || t.landuse === 'retail') {
      coverCls = COVER_COMMERCIAL;
    } else if (t.landuse === 'industrial') {
      coverCls = COVER_INDUSTRIAL;
    } else if (t.landuse === 'railway') {
      coverCls = COVER_RAILWAY;
    }
    if (coverCls < 0) continue;

    const ring = [];
    let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
    for (let i = 0; i < w.nodes.length - 1; i++) {
      const nd = nodesByOsm.get(w.nodes[i]);
      if (!nd) continue;
      ring.push([nd.x, nd.z]);
      if (nd.x < minX) minX = nd.x;
      if (nd.x > maxX) maxX = nd.x;
      if (nd.z < minZ) minZ = nd.z;
      if (nd.z > maxZ) maxZ = nd.z;
    }
    if (ring.length < 3) continue;
    const tx0 = tileIdx(minX), tx1 = tileIdx(maxX);
    const tz0 = tileIdx(minZ), tz1 = tileIdx(maxZ);
    if ((tx1 - tx0 + 1) * (tz1 - tz0 + 1) > 120) continue; // skip huge regional multipolygon outer boundaries
    for (let tz = tz0; tz <= tz1; tz++) {
      for (let tx = tx0; tx <= tx1; tx++) {
        const key = `${tx}_${tz}`;
        let tb = tileMap.get(key);
        if (!tb) {
          tb = new TileBucket(tx, tz, hub);
          tileMap.set(key, tb);
        }
        if (isWater) tb.waterPolys.push(ring);
        tb.coverPolys.push({ cls: coverCls, ring });
      }
    }
    if (isWater) waterCount++;
    else coverCount++;
  }

  // 2. Process roads & railways -> tile geometry, 4 km road network chunks, and backbone routes
  const osmNodeToChunkNode = new Map(); // osmId -> { id, x, y, z, arms: [], osm }
  let roadSegCount = 0;
  let railSegCount = 0;

  const ensureChunkNode = (nd, elev) => {
    let rec = osmNodeToChunkNode.get(nd.id);
    if (!rec) {
      rec = {
        id: idCounters.node++,
        x: Math.round(nd.x * 100) / 100,
        y: Math.round(elev * 100) / 100,
        z: Math.round(nd.z * 100) / 100,
        osm: nd.id,
        arms: [],
        signal: nd.tags?.highway === 'traffic_signals',
      };
      osmNodeToChunkNode.set(nd.id, rec);
    }
    return rec;
  };

  for (const w of ways) {
    const t = w.tags || {};
    const hw = t.highway;
    const rw = t.railway;

    if (hw && hw in CLS_BY_HIGHWAY) {
      const cls = CLS_BY_HIGHWAY[hw];
      const oneway = t.oneway === 'yes' || t.oneway === '1' || t.junction === 'roundabout' || cls === 0 || cls === 1;
      const lanesParsed = parseInt(t.lanes || '', 10);
      const totalLanes = Number.isFinite(lanesParsed) && lanesParsed > 0 ? clamp(lanesParsed, 1, 8) : DEFAULT_LANES[cls];
      const lf = oneway ? totalLanes : Math.max(1, Math.ceil(totalLanes / 2));
      const lb = oneway ? 0 : Math.max(1, Math.floor(totalLanes / 2));
      const lw = DEFAULT_LANE_W[cls];
      const roadW = (lf + lb) * lw;
      const halfW = roadW * 0.5;
      const isBridge = t.bridge === 'yes' || t.bridge === 'viaduct' || t.bridge === 'cantilever' || parseInt(t.layer || '0', 10) > 0;
      const isCobble = t.surface === 'cobblestone' || t.surface === 'sett' || t.surface === 'paving_stones';
      const roadMat = isCobble ? GM_SETT : GM_ASPHALT;
      const maxSpeed = parseInt(t.maxspeed || '', 10);
      const speedKmh = Number.isFinite(maxSpeed) && maxSpeed > 0 ? clamp(maxSpeed, 10, 130) : DEFAULT_SPEED_RU[cls];
      const roadName = toAsciiLabel(t['name:en'] || t.name || '');
      const roadRef = toAsciiLabel(t.ref || '');

      const pts = [];
      for (const nid of w.nodes) {
        const nd = nodesByOsm.get(nid);
        if (!nd) continue;
        const gH = hubGroundHeight(hub, nd.x, nd.z);
        const y = isBridge ? gH + 3.2 : gH + 0.04;
        pts.push({ nd, x: nd.x, y, z: nd.z });
      }
      if (pts.length < 2) continue;

      // Subdivide long segments slightly & emit road/sidewalk/markings/guardrail meshes per tile
      const edgePolyline = [];
      let totalLen = 0;
      for (let i = 0; i < pts.length; i++) {
        edgePolyline.push(Math.round(pts[i].x * 100) / 100, Math.round(pts[i].y * 100) / 100, Math.round(pts[i].z * 100) / 100);
        if (i + 1 >= pts.length) continue;
        const a = pts[i];
        const b = pts[i + 1];
        const segLen = Math.hypot(b.x - a.x, b.z - a.z);
        if (segLen < 0.25) continue;
        totalLen += segLen;
        const mx = (a.x + b.x) * 0.5;
        const mz = (a.z + b.z) * 0.5;
        const tb = getTile(mx, mz);
        const p0 = [a.x, a.y, a.z];
        const p1 = [b.x, b.y, b.z];

        // Carriageway surface
        addRibbonQuad(tb.ground, p0, p1, halfW, 0.0, [roadMat]);
        // Urban kerbs & sidewalks for non-motorway roads
        if (cls >= 4 && cls <= 12) {
          addStripOffset(tb.ground, p0, p1, -halfW - 0.18, -halfW, 0.12, 0.0, [GM_KERB]);
          addStripOffset(tb.ground, p0, p1, halfW, halfW + 0.18, 0.0, 0.12, [GM_KERB]);
          addStripOffset(tb.ground, p0, p1, -halfW - 2.1, -halfW - 0.18, 0.12, 0.12, [GM_SIDEWALK]);
          addStripOffset(tb.ground, p0, p1, halfW + 0.18, halfW + 2.1, 0.12, 0.12, [GM_SIDEWALK]);
        }
        // White road markings (edge lines + centerline / lane dividers)
        if (cls <= 8) {
          addStripOffset(tb.mark, p0, p1, -halfW + 0.15, -halfW + 0.30, 0.025, 0.025, [GM_PAINT_WHITE]);
          addStripOffset(tb.mark, p0, p1, halfW - 0.30, halfW - 0.15, 0.025, 0.025, [GM_PAINT_WHITE]);
          if (!oneway && lf + lb >= 4) {
            // Russian GOST double solid centerline
            addStripOffset(tb.mark, p0, p1, -0.18, -0.05, 0.028, 0.028, [GM_PAINT_WHITE]);
            addStripOffset(tb.mark, p0, p1, 0.05, 0.18, 0.028, 0.028, [GM_PAINT_WHITE]);
          } else if (!oneway) {
            addStripOffset(tb.mark, p0, p1, -0.08, 0.08, 0.026, 0.026, [GM_PAINT_WHITE]);
          }
          // Dashed lane lines for multi-lane roads
          if (lf + lb >= 3 && segLen >= 6.0) {
            const laneCount = lf + lb;
            for (let li = 1; li < laneCount; li++) {
              const off = -halfW + li * lw;
              if (Math.abs(off) < 0.35) continue;
              addStripOffset(tb.mark, p0, p1, off - 0.06, off + 0.06, 0.025, 0.025, [GM_PAINT_WHITE]);
            }
          }
        }
        // Bridge concrete parapets & motorway metal crash barriers
        if (isBridge) {
          addVerticalWall(tb.struct, p0, p1, -halfW - 0.35, -0.8, 1.05, [196, 188, 178]);
          addVerticalWall(tb.struct, p0, p1, halfW + 0.35, -0.8, 1.05, [196, 188, 178]);
        } else if (cls <= 3) {
          addVerticalWall(tb.struct, p0, p1, -halfW - 0.55, 0.25, 0.80, [168, 174, 180]);
          addVerticalWall(tb.struct, p0, p1, halfW + 0.55, 0.25, 0.80, [168, 174, 180]);
        }

        tb.roadPolylines.push({ x0: a.x, z0: a.z, x1: b.x, z1: b.z, halfW: halfW + 1.5, isRail: false });

        // Occasional street lamps & GOST speed signs along primary/trunk/motorway roads
        if (cls <= 6 && segLen >= 28.0 && tb.objects.length < 48) {
          const yaw = Math.atan2(b.x - a.x, -(b.z - a.z));
          const dx = (b.x - a.x) / segLen;
          const dz = (b.z - a.z) / segLen;
          const rx = -dz;
          const rz = dx;
          tb.objects.push({
            k: 'lamp',
            x: Math.round((mx + rx * (halfW + 1.6)) * 100) / 100,
            y: Math.round(((a.y + b.y) * 0.5) * 100) / 100,
            z: Math.round((mz + rz * (halfW + 1.6)) * 100) / 100,
            yaw: Math.round(yaw * 1000) / 1000,
            p: '',
          });
          if (cls <= 4 && tb.signs.length < 18 && (roadSegCount % 7 === 0)) {
            const signCode = cls <= 1 ? '274-110' : cls <= 3 ? '274-90' : '274-60';
            tb.signs.push({
              x: Math.round((mx + rx * (halfW + 1.4)) * 100) / 100,
              y: Math.round(((a.y + b.y) * 0.5) * 100) / 100,
              z: Math.round((mz + rz * (halfW + 1.4)) * 100) / 100,
              yaw: Math.round(yaw * 1000) / 1000,
              s: [signCode],
              h: 2.2,
              big: cls <= 2 ? 1 : 0,
            });
          }
        }
        roadSegCount++;
      }

      // Register edge in 4 km road network chunks
      const nA = ensureChunkNode(pts[0].nd, pts[0].y);
      const nB = ensureChunkNode(pts[pts.length - 1].nd, pts[pts.length - 1].y);
      if (nA.id !== nB.id && totalLen >= 1.0) {
        const eid = idCounters.edge++;
        const edgeObj = {
          a: nA.id,
          b: nB.id,
          c: cls,
          n: roadName,
          r: roadRef,
          p: edgePolyline,
          lf,
          lb,
          lw,
          w: Math.round(roadW * 100) / 100,
          mf: speedKmh,
          mb: lb > 0 ? speedKmh : 0,
          s: isCobble ? 3 : 0,
          sl: cls >= 4 ? 1.8 : 0,
          sr: cls >= 4 ? 1.8 : 0,
          f: (isBridge ? 1 : 0) | 16 | 64 | 128 | (cls >= 4 ? 256 : 0),
          ly: isBridge ? 1 : 0,
          o: w.id,
        };
        nA.arms.push({ e: eid, r: 0, g: -1, sl: 0 });
        nB.arms.push({ e: eid, r: 0, g: -1, sl: 0 });

        const cA = `${chunkIdx(nA.x)}_${chunkIdx(nA.z)}`;
        const cB = `${chunkIdx(nB.x)}_${chunkIdx(nB.z)}`;
        for (const ck of new Set([cA, cB])) {
          let ch = chunksMap.get(ck);
          if (!ch) {
            ch = { nodes: new Map(), edges: new Map(), signals: new Map() };
            chunksMap.set(ck, ch);
          }
          ch.nodes.set(nA.id, nA);
          ch.nodes.set(nB.id, nB);
          ch.edges.set(eid, edgeObj);
        }

        // Feed Tier-1 roads (CLS <= 7: motorway..secondary_link) into backbone routes graph
        if (cls <= 7) {
          routeNodes.set(nA.id, { id: nA.id, x: nA.x, z: nA.z });
          routeNodes.set(nB.id, { id: nB.id, x: nB.x, z: nB.z });
          routeWays.push({
            id: eid,
            a: nA.id,
            b: nB.id,
            cls,
            lf,
            lb,
            mf: speedKmh,
            mb: lb > 0 ? speedKmh : 0,
            len: Math.round(totalLen * 100) / 100,
          });
        }
      }
    } else if (rw && ['rail', 'tram', 'light_rail'].includes(rw)) {
      const pts = [];
      for (const nid of w.nodes) {
        const nd = nodesByOsm.get(nid);
        if (!nd) continue;
        pts.push({ x: nd.x, y: hubGroundHeight(hub, nd.x, nd.z) + 0.06, z: nd.z });
      }
      for (let i = 0; i + 1 < pts.length; i++) {
        const a = pts[i], b = pts[i + 1];
        if (Math.hypot(b.x - a.x, b.z - a.z) < 0.3) continue;
        const tb = getTile((a.x + b.x) * 0.5, (a.z + b.z) * 0.5);
        const p0 = [a.x, a.y, a.z], p1 = [b.x, b.y, b.z];
        addRibbonQuad(tb.ground, p0, p1, 2.2, 0.0, [GM_RAIL_BALLAST]);
        // Russian broad gauge 1520 mm twin steel rails (+/- 0.76 m)
        addStripOffset(tb.struct, p0, p1, -0.82, -0.70, 0.14, 0.14, [132, 138, 144]);
        addStripOffset(tb.struct, p0, p1, 0.70, 0.82, 0.14, 0.14, [132, 138, 144]);
        tb.roadPolylines.push({ x0: a.x, z0: a.z, x1: b.x, z1: b.z, halfW: 2.6, isRail: true });
        railSegCount++;
      }
    }
  }

  // 3. Extrude real OSM buildings into bldg mesh + collision footprints
  let bldgCount = 0;
  for (const w of ways) {
    const t = w.tags || {};
    if (!t.building) continue;
    const isClosed = w.nodes[0] === w.nodes[w.nodes.length - 1] && w.nodes.length >= 4;
    if (!isClosed) continue;
    const ring = [];
    let cx = 0, cz = 0;
    for (let i = 0; i < w.nodes.length - 1; i++) {
      const nd = nodesByOsm.get(w.nodes[i]);
      if (!nd) continue;
      ring.push([nd.x, nd.z]);
      cx += nd.x;
      cz += nd.z;
    }
    if (ring.length < 3 || ring.length > 48) continue;
    cx /= ring.length;
    cz /= ring.length;

    // Ensure CCW winding in XZ (north-up -> signed area in (x, z))
    let area2 = 0;
    for (let i = 0; i < ring.length; i++) {
      const a = ring[i];
      const b = ring[(i + 1) % ring.length];
      area2 += a[0] * b[1] - b[0] * a[1];
    }
    if (Math.abs(area2) < 16.0) continue; // skip tiny sheds < 8 m^2
    if (area2 < 0) ring.reverse();

    const tb = getTile(cx, cz);
    const { style, wallH } = classifyBuilding(t);
    const baseY = hubGroundHeight(hub, cx, cz);
    const yTop = baseY + wallH;
    const seed = cx * 0.13 + cz * 0.17 + w.id * 0.01;
    const wallCol = RUSSIAN_WALL_PALETTE[Math.floor(hash01(seed) * RUSSIAN_WALL_PALETTE.length)];
    const roofCol = RUSSIAN_ROOF_PALETTE[Math.floor(hash01(seed + 7.1) * RUSSIAN_ROOF_PALETTE.length)];
    const roofStyle = style === BS_WALL_COMMERCIAL ? BS_ROOF_METAL : wallH > 15 ? BS_ROOF_FLAT : BS_ROOF_TILES;

    for (let i = 0; i < ring.length; i++) {
      const a = ring[i];
      const b = ring[(i + 1) % ring.length];
      const L = Math.hypot(b[0] - a[0], b[1] - a[1]);
      if (L < 0.2) continue;
      const nx = -(b[1] - a[1]) / L;
      const nz = (b[0] - a[0]) / L;
      const shade = 0.92 + 0.08 * Math.abs(nx);
      const a8 = [
        style,
        clamp(Math.round(wallCol[0] * shade), 0, 255),
        clamp(Math.round(wallCol[1] * shade), 0, 255),
        clamp(Math.round(wallCol[2] * shade), 0, 255),
      ];
      const v0 = tb.bldg.vert(a[0], baseY - 1.6, a[1], a8, [0, 0, L, wallH]);
      const v1 = tb.bldg.vert(b[0], baseY - 1.6, b[1], a8, [L, 0, L, wallH]);
      const v2 = tb.bldg.vert(b[0], yTop, b[1], a8, [L, wallH, L, wallH]);
      const v3 = tb.bldg.vert(a[0], yTop, a[1], a8, [0, wallH, L, wallH]);
      tb.bldg.quad(v0, v1, v2, v3, nx, 0, nz);
    }

    const roofTris = triangulatePoly2D(ring);
    if (roofTris.length >= 3) {
      const a8Roof = [roofStyle, roofCol[0], roofCol[1], roofCol[2]];
      const rVerts = ring.map((p) => tb.bldg.vert(p[0], yTop, p[1], a8Roof, [p[0] - cx, p[1] - cz, 0, 0]));
      for (let k = 0; k + 2 < roofTris.length; k += 3) {
        tb.bldg.tri(rVerts[roofTris[k]], rVerts[roofTris[k + 1]], rVerts[roofTris[k + 2]], 0, 1, 0);
      }
    }

    tb.collCnt.push(ring.length);
    for (const p of ring) tb.collPts.push(p[0], p[1]);
    bldgCount++;
  }

  // 4. Add OSM bus stops & pedestrian crossings (GOST 5.19.1)
  for (const nd of nodesByOsm.values()) {
    if (!nd.tags) continue;
    if (nd.tags.highway === 'bus_stop') {
      const tb = getTile(nd.x, nd.z);
      if (tb.objects.length < 64) {
        tb.objects.push({
          k: 'bus_stop',
          x: Math.round(nd.x * 100) / 100,
          y: Math.round(hubGroundHeight(hub, nd.x, nd.z) * 100) / 100,
          z: Math.round(nd.z * 100) / 100,
          yaw: 0,
          p: toAsciiLabel(nd.tags['name:en'] || nd.tags.name || 'Bus Stop'),
        });
      }
    } else if (nd.tags.highway === 'crossing') {
      const tb = getTile(nd.x, nd.z);
      if (tb.signs.length < 28) {
        tb.signs.push({
          x: Math.round(nd.x * 100) / 100,
          y: Math.round(hubGroundHeight(hub, nd.x, nd.z) * 100) / 100,
          z: Math.round(nd.z * 100) / 100,
          yaw: 0,
          s: ['350'],
          h: 2.2,
          big: 0,
        });
      }
    }
  }

  // 5. Register places & spawns for world.json
  for (const pl of hub.places) {
    const w = lccEurasiaLatLonToWorld(pl.lat, pl.lon);
    placesOut.push({ name: pl.name, kind: pl.kind, x: Math.round(w.x * 100) / 100, z: Math.round(w.z * 100) / 100 });
  }
  for (const sp of hub.spawns) {
    const w = lccEurasiaLatLonToWorld(sp.lat, sp.lon);
    spawnsOut.push({
      name: sp.name,
      x: Math.round(w.x * 100) / 100,
      z: Math.round(w.z * 100) / 100,
      yaw: Math.round((sp.yawDeg * Math.PI) / 180 * 1000) / 1000,
      kind: sp.kind,
      rough: true,
    });
  }

  console.log(
    `[HUB] ${hub.id.padEnd(22)} nodes=${nodesByOsm.size} roadSegs=${roadSegCount} ` +
      `railSegs=${railSegCount} bldgs=${bldgCount} water=${waterCount} cover=${coverCount}`,
  );
}

/** Add Russian M1 Belarus & M7/M12 Volga-Vostok inter-city backbone spine connecting all 4 hubs. */
function appendIntercityBackboneSpine(routeWays, routeNodes, idCounters) {
  const spineWaypoints = [
    { name: 'Smolensk_M1', lat: 54.8878, lon: 32.0492, cls: 2, spd: 90 },
    { name: 'Yartsevo_M1', lat: 55.0705, lon: 32.6950, cls: 2, spd: 90 },
    { name: 'Safonovo_M1', lat: 55.1180, lon: 33.2490, cls: 2, spd: 90 },
    { name: 'Vyazma_M1', lat: 55.2104, lon: 34.2951, cls: 2, spd: 90 },
    { name: 'Gagarin_M1', lat: 55.5520, lon: 34.9960, cls: 0, spd: 110 },
    { name: 'Mozhaysk_M1', lat: 55.5020, lon: 36.0280, cls: 0, spd: 110 },
    { name: 'Odintsovo_M1', lat: 55.6780, lon: 37.2720, cls: 0, spd: 110 },
    { name: 'Moscow_Kutuzovsky', lat: 55.7438, lon: 37.5435, cls: 2, spd: 80 },
    { name: 'Moscow_Kremlin', lat: 55.7490, lon: 37.6215, cls: 4, spd: 60 },
    { name: 'Balashikha_M7', lat: 55.7960, lon: 37.9580, cls: 2, spd: 90 },
    { name: 'Noginsk_M12', lat: 55.8540, lon: 38.4420, cls: 0, spd: 110 },
    { name: 'Pokrov_M7', lat: 55.9200, lon: 39.1740, cls: 2, spd: 90 },
    { name: 'Vladimir_M7', lat: 56.1291, lon: 40.4066, cls: 0, spd: 110 },
    { name: 'Vyazniki_M7', lat: 56.2410, lon: 42.1600, cls: 2, spd: 90 },
    { name: 'Gorokhovets_M7', lat: 56.2020, lon: 42.6880, cls: 2, spd: 90 },
    { name: 'Nizhny_M7_West', lat: 56.3012, lon: 43.8625, cls: 2, spd: 90 },
    { name: 'Nizhny_Oka', lat: 56.3266, lon: 43.9808, cls: 4, spd: 60 },
    { name: 'Kstovo_M7', lat: 56.1510, lon: 44.1960, cls: 2, spd: 90 },
    { name: 'Lyskovo_M7', lat: 56.0130, lon: 45.0250, cls: 2, spd: 90 },
    { name: 'Cheboksary_M7', lat: 56.1439, lon: 47.2489, cls: 2, spd: 90 },
    { name: 'Zelenodolsk_M7', lat: 55.8510, lon: 48.5180, cls: 0, spd: 110 },
    { name: 'Kazan_M7_North', lat: 55.8935, lon: 49.1220, cls: 0, spd: 110 },
    { name: 'Kazan_Millennium', lat: 55.8058, lon: 49.1441, cls: 4, spd: 60 },
  ];

  const wpNodes = [];
  for (const wp of spineWaypoints) {
    const p = lccEurasiaLatLonToWorld(wp.lat, wp.lon);
    const nid = idCounters.node++;
    routeNodes.set(nid, { id: nid, x: Math.round(p.x * 100) / 100, z: Math.round(p.z * 100) / 100 });
    wpNodes.push({ nid, x: p.x, z: p.z, cls: wp.cls, spd: wp.spd });
  }
  for (let i = 0; i + 1 < wpNodes.length; i++) {
    const a = wpNodes[i], b = wpNodes[i + 1];
    const dist = Math.hypot(b.x - a.x, b.z - a.z);
    const subSteps = Math.max(1, Math.ceil(dist / 8000.0));
    let prevId = a.nid;
    let prevX = a.x, prevZ = a.z;
    for (let s = 1; s <= subSteps; s++) {
      const t = s / subSteps;
      let curId = b.nid;
      let curX = b.x, curZ = b.z;
      if (s < subSteps) {
        curX = a.x + (b.x - a.x) * t;
        curZ = a.z + (b.z - a.z) * t;
        curId = idCounters.node++;
        routeNodes.set(curId, { id: curId, x: Math.round(curX * 100) / 100, z: Math.round(curZ * 100) / 100 });
      }
      const segLen = Math.hypot(curX - prevX, curZ - prevZ);
      routeWays.push({
        id: idCounters.edge++,
        a: prevId,
        b: curId,
        cls: Math.min(a.cls, b.cls),
        lf: 2,
        lb: 2,
        mf: Math.max(a.spd, b.spd),
        mb: Math.max(a.spd, b.spd),
        len: Math.round(segLen * 100) / 100,
      });
      prevId = curId;
      prevX = curX;
      prevZ = curZ;
    }
  }
}

function finalizeAndWriteTile(tb, tilesDir) {
  const { ix, iz, cx, cz, minX, minZ, hub } = tb;

  // 1. Rasterize landcover (250 x 250 = 2 m cells)
  const cov = new Uint8Array(COVER_N * COVER_N);
  cov.fill(COVER_MEADOW);
  // First landuse/urban polygons, then water polygons, then roads/rails on top
  for (const cp of tb.coverPolys) {
    if (cp.cls !== COVER_WATER) rasterizePoly(cov, minX, minZ, cp.ring, cp.cls);
  }
  for (const wp of tb.waterPolys) {
    rasterizePoly(cov, minX, minZ, wp, COVER_WATER);
  }
  for (const rp of tb.roadPolylines) {
    rasterizeSegment(cov, minX, minZ, rp.x0, rp.z0, rp.x1, rp.z1, rp.halfW, rp.isRail ? COVER_RAILWAY : COVER_ASPHALT);
  }

  // 2. Build 101 x 101 terrain height grid (with carved river channels where cov == COVER_WATER)
  const rawH = new Float64Array(TERRAIN_N * TERRAIN_N);
  const step = TILE_SIZE / (TERRAIN_N - 1);
  let lo = Infinity, hi = -Infinity;
  for (let j = 0; j < TERRAIN_N; j++) {
    const wz = minZ + j * step;
    const cj = clamp(Math.floor((j / (TERRAIN_N - 1)) * (COVER_N - 1)), 0, COVER_N - 1);
    for (let i = 0; i < TERRAIN_N; i++) {
      const wx = minX + i * step;
      const ci = clamp(Math.floor((i / (TERRAIN_N - 1)) * (COVER_N - 1)), 0, COVER_N - 1);
      let h = hubGroundHeight(hub, wx, wz);
      if (cov[cj * COVER_N + ci] === COVER_WATER) {
        h = Math.min(h - 3.5, hub.riverElevation);
      }
      rawH[j * TERRAIN_N + i] = h;
      if (h < lo) lo = h;
      if (h > hi) hi = h;
    }
  }
  const minSteps = Math.floor(lo / TERRAIN_SCALE);
  const terrainMin = Math.round(minSteps * TERRAIN_SCALE * 100) / 100;
  const yBase = Math.round((lo + hi) * 0.5);
  const hgt = new Uint16Array(TERRAIN_N * TERRAIN_N);
  for (let k = 0; k < rawH.length; k++) {
    hgt[k] = clamp(Math.round(rawH[k] / TERRAIN_SCALE) - minSteps, 0, 65535);
  }

  // 3. Populate procedural native tile trees strictly on forest/grass cells away from roads & water
  for (let t = 0; t < 44; t++) {
    const s = ix * 92837 + iz * 19381 + t * 173;
    const rx = hash01(s) * TILE_SIZE;
    const rz = hash01(s + 31) * TILE_SIZE;
    const ci = clamp(Math.floor((rx / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
    const cj = clamp(Math.floor((rz / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
    const cVal = cov[cj * COVER_N + ci];
    if (cVal === COVER_FOREST || cVal === COVER_GRASS || cVal === COVER_MEADOW) {
      tb.trees.push([
        minX + rx,
        minZ + rz,
        6.5 + hash01(s + 71) * 11.0,
        cVal === COVER_FOREST ? Math.floor(hash01(s + 97) * 4) : 1, // birch/broadleaf/conifer mix
      ]);
    }
  }

  // 4. Quantize mesh sections relative to (cx, yBase, cz)
  const sections = [
    { name: 'hgt', type: 'u16', arr: hgt },
    { name: 'cov', type: 'u8', arr: cov },
  ];

  const pushMesh = (prefix, m, hasA16 = false) => {
    if (m.pos.length === 0 || m.idx.length === 0) return;
    const nVerts = m.pos.length / 3;
    const qPos = new Int16Array(m.pos.length);
    for (let i = 0; i < nVerts; i++) {
      qPos[i * 3] = clampI16((m.pos[i * 3] - cx) / POS_XZ_SCALE);
      qPos[i * 3 + 1] = clampI16((m.pos[i * 3 + 1] - yBase) / POS_Y_SCALE);
      qPos[i * 3 + 2] = clampI16((m.pos[i * 3 + 2] - cz) / POS_XZ_SCALE);
    }
    const idxType = nVerts <= 65535 ? 'u16' : 'u32';
    sections.push({ name: `${prefix}_pos`, type: 'i16', arr: qPos });
    sections.push({ name: `${prefix}_idx`, type: idxType, arr: m.idx });
    if (m.a8.length > 0) sections.push({ name: `${prefix}_a8`, type: 'u8', arr: m.a8 });
    if (hasA16 && m.a16.length > 0) {
      const q16 = new Int16Array(m.a16.length);
      for (let i = 0; i < m.a16.length; i++) q16[i] = clampI16(m.a16[i] / UV_SCALE);
      sections.push({ name: `${prefix}_a16`, type: 'i16', arr: q16 });
    }
  };

  pushMesh('ground', tb.ground, false);
  pushMesh('mark', tb.mark, false);
  pushMesh('struct', tb.struct, false);
  pushMesh('bldg', tb.bldg, true);

  if (tb.collCnt.length > 0 && tb.collPts.length > 0) {
    const qColl = new Int16Array(tb.collPts.length);
    for (let i = 0; i < tb.collPts.length; i += 2) {
      qColl[i] = clampI16((tb.collPts[i] - cx) / RING_SCALE);
      qColl[i + 1] = clampI16((tb.collPts[i + 1] - cz) / RING_SCALE);
    }
    sections.push({ name: 'collCnt', type: 'u16', arr: tb.collCnt });
    sections.push({ name: 'collQ', type: 'i16', arr: qColl });
  }

  if (tb.trees.length > 0) {
    const nt = tb.trees.length;
    const tXZ = new Int16Array(nt * 2);
    const tHK = new Uint8Array(nt * 2);
    for (let i = 0; i < nt; i++) {
      tXZ[i * 2] = clampI16((tb.trees[i][0] - cx) / TREE_SCALE);
      tXZ[i * 2 + 1] = clampI16((tb.trees[i][1] - cz) / TREE_SCALE);
      tHK[i] = clamp(Math.round(tb.trees[i][2] / TREE_H_SCALE), 1, 255);
      tHK[nt + i] = tb.trees[i][3] & 0xff;
    }
    sections.push({ name: 'treeXZ', type: 'i16', arr: tXZ });
    sections.push({ name: 'treeHK', type: 'u8', arr: tHK });
  }

  const header = {
    v: 2,
    ix,
    iz,
    cx,
    cz,
    yBase,
    size: TILE_SIZE,
    terrainN: TERRAIN_N,
    terrainMin,
    terrainScale: TERRAIN_SCALE,
    coverN: COVER_N,
    signs: tb.signs,
    objects: tb.objects,
    clr: 1,
  };

  const fsbBuf = packFsb1(header, sections);
  const gzBuf = gzipSync(fsbBuf, { level: 9 });
  writeFileSync(join(tilesDir, `${ix}_${iz}.fsb.gz`), gzBuf);
  return { rawBytes: fsbBuf.length, gzBytes: gzBuf.length };
}

function main() {
  const t0 = Date.now();
  rmSync(WORK_DIR, { recursive: true, force: true });
  rmSync(OUT_DIR, { recursive: true, force: true });
  const tilesDir = join(WORK_DIR, 'tiles');
  mkdirSync(tilesDir, { recursive: true });
  mkdirSync(OUT_DIR, { recursive: true });

  const tileMap = new Map();
  const chunksMap = new Map();
  const routeWays = [];
  const routeNodes = new Map();
  const idCounters = { node: 1, edge: 1 };
  const placesOut = [];
  const spawnsOut = [];

  for (const hub of RU_WEST_HUBS) {
    const cachePath = join(CACHE_DIR, `${hub.id}.json`);
    if (!existsSync(cachePath)) {
      throw new Error(`Missing cached OSM file: ${cachePath}. Run fetch-osm.mjs first.`);
    }
    const rawDoc = JSON.parse(readFileSync(cachePath, 'utf8'));
    processHub(hub, rawDoc, tileMap, chunksMap, routeWays, routeNodes, idCounters, placesOut, spawnsOut);
  }

  // Append inter-city M1 Belarus + M7/M12 Volga-Vostok backbone spine
  appendIntercityBackboneSpine(routeWays, routeNodes, idCounters);

  // Write all 500 m FSB1 tiles
  let totalRaw = 0, totalGz = 0;
  const macroCellsSet = new Set();
  for (const tb of tileMap.values()) {
    const st = finalizeAndWriteTile(tb, tilesDir);
    totalRaw += st.rawBytes;
    totalGz += st.gzBytes;
    const mx = Math.floor(tb.ix / MACRO_TILES);
    const mz = Math.floor(tb.iz / MACRO_TILES);
    macroCellsSet.add(`${mx}_${mz}`);
  }
  console.log(
    `[FSB1] Generated ${tileMap.size} tiles across ${macroCellsSet.size} macro-cells ` +
      `(raw=${(totalRaw / (1024 * 1024)).toFixed(2)} MB, gz=${(totalGz / (1024 * 1024)).toFixed(2)} MB)`,
  );

  // Write map.json metadata for pack-macro-cell.mjs
  const mapJsonPath = join(WORK_DIR, 'map.json');
  writeFileSync(mapJsonPath, JSON.stringify({ places: placesOut, spawns: spawnsOut }, null, 2));

  // Write regional routes.json for build-backbone.mjs (Format C: nodes + edges)
  const routesJsonPath = join(WORK_DIR, 'routes.json');
  writeFileSync(
    routesJsonPath,
    JSON.stringify({
      nodes: [...routeNodes.values()],
      edges: routeWays,
    }),
  );

  // 1. Pack 500 m FSB1 tiles into Hugging Face macro-cell archives (tiles.tar + tiles.mti + world.json)
  console.log('[PACK] Running tools/germany/pack-macro-cell.mjs...');
  execFileSync(
    'node',
    [
      join(GERMANY_DIR, 'pack-macro-cell.mjs'),
      '--in', tilesDir,
      '--out', OUT_DIR,
      '--map', mapJsonPath,
      '--name', 'DriveSim Eurasia - European Russia (world-ru-west)',
      '--projection', 'lcc_eurasia',
      '--default-country', 'RU',
      '--country', 'RU',
      '--shard', 'world-ru-west',
      '--shard-base-url', 'https://huggingface.co/datasets/drivesim/world-ru-west/resolve/main/',
      '--base-url', 'https://huggingface.co/datasets/drivesim/world-ru-west/resolve/main/',
      '--backbone', 'backbone.bbn',
    ],
    { stdio: 'inherit' },
  );

  // 2. Write 4 km road network chunks into m/<mx>_<mz>/w/<cx>_<cz>.json.gz
  let chunkCount = 0;
  for (const [ck, ch] of chunksMap.entries()) {
    const [cx, cz] = ck.split('_').map(Number);
    const mx = Math.floor(cx / 4);
    const mz = Math.floor(cz / 4);
    const cellKey = `${mx}_${mz}`;
    if (!macroCellsSet.has(cellKey)) continue;
    const wDir = join(OUT_DIR, 'm', cellKey, 'w');
    mkdirSync(wDir, { recursive: true });
    const nodesArr = [];
    for (const [nid, nd] of ch.nodes.entries()) {
      nodesArr.push([
        nid,
        {
          x: nd.x,
          y: nd.y,
          z: nd.z,
          gx: 0,
          gz: 0,
          t: nd.signal ? 3 : nd.arms.length > 2 ? 2 : 0,
          arms: nd.arms,
          sc: -1,
          fr: nd.arms.map(() => 6.0),
          tc: 0,
          o: nd.osm,
        },
      ]);
    }
    const edgesArr = [...ch.edges.entries()];
    const chunkPayload = gzipSync(
      Buffer.from(JSON.stringify({ v: 1, nodes: nodesArr, edges: edgesArr, signals: [] }), 'utf8'),
      { level: 9 },
    );
    writeFileSync(join(wDir, `${ck}.json.gz`), chunkPayload);
    chunkCount++;
  }
  console.log(`[CHUNKS] Wrote ${chunkCount} 4 km road network chunks (m/<mx>_<mz>/w/<cx>_<cz>.json.gz)`);

  // 3. Build Tier-1 highway backbone.bbn via tools/germany/build-backbone.mjs
  console.log('[BACKBONE] Running tools/germany/build-backbone.mjs...');
  execFileSync(
    'node',
    [
      join(GERMANY_DIR, 'build-backbone.mjs'),
      '--in', routesJsonPath,
      '--out', join(OUT_DIR, 'backbone.bbn'),
      '--max-class', '7',
      '--portal-snap', '45',
    ],
    { stdio: 'inherit' },
  );

  // 4. Dry-run validate with tools/germany/upload-hf.py (NEVER --push!)
  console.log('[VALIDATE] Running tools/germany/upload-hf.py --dry-run...');
  execFileSync(
    'python3',
    [
      join(GERMANY_DIR, 'upload-hf.py'),
      '--dir', OUT_DIR,
      '--repo', 'drivesim/world-ru-west',
      '--shard', 'world-ru-west',
      '--dry-run',
    ],
    { stdio: 'inherit' },
  );

  // Save concise summary stats for reporting
  const summary = {
    shard: 'world-ru-west',
    projection: 'lcc_eurasia',
    country: 'RU',
    macroCells: [...macroCellsSet].sort(),
    tiles: tileMap.size,
    chunks4km: chunkCount,
    backboneInputWays: routeWays.length,
    places: placesOut,
    spawns: spawnsOut,
    elapsedSec: Number(((Date.now() - t0) / 1000).toFixed(2)),
  };
  writeFileSync(join(WORK_DIR, 'summary.json'), `${JSON.stringify(summary, null, 2)}\n`);
  console.log(`[DONE] European Russia pack built & validated in ${summary.elapsedSec} s!`);
}

main();
