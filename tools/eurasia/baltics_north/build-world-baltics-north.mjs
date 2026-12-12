#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build real-OSM DriveSim 3.0.0 pan-Eurasian (`lcc_eurasia`) playable map pack
 * for the Northern Baltics (Via Baltica E67: Riga LV + Tallinn EE) shard
 * (`drivesim/world-baltics-north`):
 *
 *   1. Projects real OSM roads, railways, buildings, water, landuse, trees,
 *      signs & street furniture via `lccEurasiaLatLonToWorld()`.
 *   2. Packs 500 m DriveSim `.fsb` tiles (`FSB1`) into 16 x 16 km macro-cells
 *      (`tiles.mti` MTI1 + `tiles.tar` ustar) + `world.json` via
 *      `tools/germany/pack-macro-cell.mjs` with exact per-cell ISO-2 `countries` (`LV`, `EE`).
 *   3. Writes playable 4 km road network chunks (`m/<mx>_<mz>/w/<cx>_<cz>.json.gz`).
 *   4. Builds Tier-1 highway backbone (`backbone.bbn`, `BBN1`) via
 *      `tools/germany/build-backbone.mjs`.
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
} from '../../germany/projection.mjs';
import { HUBS } from './fetch-osm-baltics-north.mjs';

const THIS_DIR = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(THIS_DIR, '../../..');
const PACK_MACRO_SCRIPT = join(REPO_ROOT, 'tools/germany/pack-macro-cell.mjs');
const BUILD_BACKBONE_SCRIPT = join(REPO_ROOT, 'tools/germany/build-backbone.mjs');

const POS_XZ_SCALE = 0.02;
const POS_Y_SCALE = 0.01;
const TREE_SCALE = 0.1;
const TREE_HEIGHT_SCALE = 0.2;
const TERRAIN_N = 33;
const TERRAIN_SCALE = 0.04;
const COVER_N = 64;
const CHUNK_SIZE = 4000;

const GM_ASPHALT = 0;
const GM_CONCRETE = 1;
const GM_PAVING = 2;
const GM_SETT = 3;
const GM_GRAVEL = 4;
const GM_SIDEWALK = 7;
const GM_KERB = 8;
const GM_RAIL_BALLAST = 11;
const GM_PAINT_WHITE = 20;

const COVER_MEADOW = 0;
const COVER_FARMLAND = 1;
const COVER_GRASS = 2;
const COVER_FOREST = 3;
const COVER_SCRUB = 4;
const COVER_RESIDENTIAL = 5;
const COVER_COMMERCIAL = 6;
const COVER_INDUSTRIAL = 7;
const COVER_CEMETERY = 11;
const COVER_RAILWAY = 12;
const COVER_PITCH = 14;
const COVER_WATER = 17;

const BS_WALL_HOUSE = 0;
const BS_WALL_GARAGE = 1;
const BS_WALL_COMMERCIAL = 2;
const BS_WALL_PUBLIC = 3;
const BS_WALL_CHURCH = 4;
const BS_WALL_PLAIN = 5;
const BS_WALL_BRICK = 6;
const BS_ROOF_TILES = 8;
const BS_ROOF_FLAT = 9;
const BS_ROOF_METAL = 10;

const ROAD_CLASS_MAP = {
  motorway: { cls: 0, lanes: 4, lw: 3.75, speed: 110, flags: 64 | 128 | 1024 },
  motorway_link: { cls: 1, lanes: 2, lw: 3.5, speed: 60, flags: 8 | 64 | 128 },
  trunk: { cls: 2, lanes: 4, lw: 3.6, speed: 90, flags: 64 | 128 | 1024 },
  trunk_link: { cls: 3, lanes: 2, lw: 3.5, speed: 60, flags: 8 | 64 | 128 },
  primary: { cls: 4, lanes: 4, lw: 3.4, speed: 50, flags: 16 | 64 | 128 | 256 },
  primary_link: { cls: 5, lanes: 2, lw: 3.3, speed: 50, flags: 8 | 16 | 64 | 256 },
  secondary: { cls: 6, lanes: 2, lw: 3.3, speed: 50, flags: 16 | 64 | 256 },
  secondary_link: { cls: 7, lanes: 1, lw: 3.3, speed: 40, flags: 8 | 16 | 64 | 256 },
  tertiary: { cls: 8, lanes: 2, lw: 3.1, speed: 50, flags: 16 | 64 | 256 },
  tertiary_link: { cls: 9, lanes: 1, lw: 3.0, speed: 40, flags: 8 | 16 | 256 },
  unclassified: { cls: 10, lanes: 2, lw: 3.0, speed: 50, flags: 16 | 256 },
  residential: { cls: 11, lanes: 2, lw: 2.9, speed: 40, flags: 16 | 256 },
  living_street: { cls: 12, lanes: 1, lw: 4.0, speed: 20, flags: 16 | 256 },
  service: { cls: 13, lanes: 1, lw: 3.6, speed: 20, flags: 512 | 256 },
  pedestrian: { cls: 13, lanes: 1, lw: 4.5, speed: 10, flags: 512 | 256 },
};

function toAscii(str) {
  if (!str) return '';
  let out = '';
  const norm = str.normalize('NFD').replace(/[\u0300-\u036f]/g, '');
  for (let i = 0; i < norm.length; i++) {
    const cp = norm.charCodeAt(i);
    if (cp >= 0x20 && cp <= 0x7e) out += norm[i];
  }
  return out.replace(/\s+/g, ' ').trim();
}

function tileIndex(v) { return Math.floor((v + GRID_OFFSET) / TILE_SIZE); }
function tileCenter(idx) { return idx * TILE_SIZE - GRID_OFFSET + TILE_SIZE * 0.5; }
function chunkIndex(v) { return Math.floor((v + GRID_OFFSET) / CHUNK_SIZE); }
function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
function clampI16(v) { const r = Math.round(v); return r < -32760 ? -32760 : r > 32760 ? 32760 : r; }
function hashU32(x) {
  let h = (x | 0) * 374761393;
  h = ((h ^ (h >>> 13)) * 1274126177) >>> 0;
  return (h ^ (h >>> 16)) >>> 0;
}

function makeElevFn(hub) {
  const hills = (hub.hills || []).map((hl) => {
    const p = lccEurasiaLatLonToWorld(hl.lat, hl.lon);
    return { x: p.x, z: p.z, r2: hl.r * hl.r, dh: hl.dh };
  });
  return (x, z) => {
    let y = hub.baseElev + Math.sin(x * 0.0012) * Math.cos(z * 0.0010) * 1.4;
    for (const hl of hills) {
      const dx = x - hl.x, dz = z - hl.z;
      const d2 = dx * dx + dz * dz;
      if (d2 < hl.r2 * 4.5) y += hl.dh * Math.exp(-d2 / hl.r2);
    }
    return y;
  };
}

function packFsb1Tile(headerObj, sections) {
  const secMeta = {};
  const payloads = [];
  let off = 0;
  for (const [name, sec] of sections) {
    if (!sec || sec.n === 0) continue;
    off = (off + 3) & ~3;
    secMeta[name] = { off, n: sec.n, t: sec.t };
    payloads.push({ off, buf: sec.buf });
    off += sec.buf.length;
  }
  const payloadLen = (off + 3) & ~3;
  let jsonStr = JSON.stringify({ ...headerObj, sections: secMeta });
  const pad = (4 - (Buffer.byteLength(jsonStr, 'utf8') & 3)) & 3;
  if (pad > 0) jsonStr += ' '.repeat(pad);
  const jsonBuf = Buffer.from(jsonStr, 'utf8');
  const out = Buffer.alloc(8 + jsonBuf.length + payloadLen, 0);
  out.write('FSB1', 0, 4, 'ascii');
  out.writeUInt32LE(jsonBuf.length, 4);
  jsonBuf.copy(out, 8);
  const base = 8 + jsonBuf.length;
  for (const p of payloads) p.buf.copy(out, base + p.off);
  return out;
}

function makeTypedBuf(type, arr) {
  const n = arr.length;
  if (n === 0) return { t: type, n: 0, buf: Buffer.alloc(0) };
  let buf;
  if (type === 'u8') buf = Buffer.from(Uint8Array.from(arr));
  else if (type === 'i16') {
    buf = Buffer.allocUnsafe(n * 2);
    for (let i = 0; i < n; i++) buf.writeInt16LE(arr[i], i * 2);
  } else if (type === 'u16') {
    buf = Buffer.allocUnsafe(n * 2);
    for (let i = 0; i < n; i++) buf.writeUInt16LE(arr[i], i * 2);
  } else {
    throw new Error(`Unsupported typed buffer: ${type}`);
  }
  return { t: type, n, buf };
}

function createTileAcc(ix, iz, hub, elevFn) {
  const cx = tileCenter(ix), cz = tileCenter(iz);
  const x0 = cx - TILE_SIZE * 0.5, z0 = cz - TILE_SIZE * 0.5;
  const step = TILE_SIZE / (TERRAIN_N - 1);
  const rawH = new Float64Array(TERRAIN_N * TERRAIN_N);
  let lo = Infinity, hi = -Infinity;
  for (let j = 0; j < TERRAIN_N; j++) {
    for (let i = 0; i < TERRAIN_N; i++) {
      const y = elevFn(x0 + i * step, z0 + j * step);
      rawH[j * TERRAIN_N + i] = y;
      if (y < lo) lo = y;
      if (y > hi) hi = y;
    }
  }
  const minSteps = Math.floor((lo - 4.0) / TERRAIN_SCALE);
  return {
    ix, iz, cx, cz, x0, z0,
    yBase: Math.round((lo + hi) * 0.5),
    terrainMin: Math.round(minSteps * TERRAIN_SCALE * 100) / 100,
    rawH,
    cov: new Uint8Array(COVER_N * COVER_N).fill(COVER_RESIDENTIAL),
    gPos: [], gIdx: [], gMat: [],
    mPos: [], mIdx: [], mMat: [],
    sPos: [], sIdx: [], sCol: [],
    bPos: [], bIdx: [], bA8: [], bA16: [],
    trees: [], signs: [], objects: [],
    country: hub.country,
    stats: { roadSegs: 0, railSegs: 0, buildings: 0, waterPolys: 0 },
  };
}

function addQuad(posArr, idxArr, tile, pts) {
  const base = posArr.length / 3;
  if (base + 4 >= 65500) return -1;
  for (let k = 0; k < 4; k++) {
    posArr.push(
      clampI16((pts[k][0] - tile.cx) / POS_XZ_SCALE),
      clampI16((pts[k][1] - tile.yBase) / POS_Y_SCALE),
      clampI16((pts[k][2] - tile.cz) / POS_XZ_SCALE),
    );
  }
  idxArr.push(base, base + 1, base + 2, base, base + 2, base + 3);
  return base;
}

function addOffsetStrip(tile, p0, p1, offL, offR, yOff, mat, isMark = false) {
  const dx = p1.x - p0.x, dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.25) return;
  const nx = -dz / len, nz = dx / len;
  const q = [
    [p0.x + nx * offR, p0.y + yOff, p0.z + nz * offR],
    [p0.x + nx * offL, p0.y + yOff, p0.z + nz * offL],
    [p1.x + nx * offL, p1.y + yOff, p1.z + nz * offL],
    [p1.x + nx * offR, p1.y + yOff, p1.z + nz * offR],
  ];
  if (isMark) {
    if (addQuad(tile.mPos, tile.mIdx, tile, q) >= 0) tile.mMat.push(mat, mat, mat, mat);
  } else {
    if (addQuad(tile.gPos, tile.gIdx, tile, q) >= 0) tile.gMat.push(mat, mat, mat, mat);
  }
}

function addStructStrip(tile, p0, p1, offL, offR, yOff, rgb) {
  const dx = p1.x - p0.x, dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.25) return;
  const nx = -dz / len, nz = dx / len;
  const q = [
    [p0.x + nx * offR, p0.y + yOff, p0.z + nz * offR],
    [p0.x + nx * offL, p0.y + yOff, p0.z + nz * offL],
    [p1.x + nx * offL, p1.y + yOff, p1.z + nz * offL],
    [p1.x + nx * offR, p1.y + yOff, p1.z + nz * offR],
  ];
  if (addQuad(tile.sPos, tile.sIdx, tile, q) >= 0) {
    for (let k = 0; k < 4; k++) tile.sCol.push(rgb[0], rgb[1], rgb[2]);
  }
}

function pointInPoly(px, pz, ring) {
  let inside = false;
  for (let i = 0, j = ring.length - 1; i < ring.length; j = i++) {
    const xi = ring[i].x, zi = ring[i].z;
    const xj = ring[j].x, zj = ring[j].z;
    if ((zi > pz) !== (zj > pz) && px < ((xj - xi) * (pz - zi)) / (zj - zi + 1e-12) + xi) inside = !inside;
  }
  return inside;
}

function rasterizeCoverPoly(tile, ring, coverId) {
  if (ring.length < 3) return;
  let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
  for (const p of ring) {
    if (p.x < minX) minX = p.x;
    if (p.x > maxX) maxX = p.x;
    if (p.z < minZ) minZ = p.z;
    if (p.z > maxZ) maxZ = p.z;
  }
  const cell = TILE_SIZE / COVER_N;
  const i0 = clamp(Math.floor((minX - tile.x0) / cell), 0, COVER_N - 1);
  const i1 = clamp(Math.floor((maxX - tile.x0) / cell), 0, COVER_N - 1);
  const j0 = clamp(Math.floor((minZ - tile.z0) / cell), 0, COVER_N - 1);
  const j1 = clamp(Math.floor((maxZ - tile.z0) / cell), 0, COVER_N - 1);
  for (let j = j0; j <= j1; j++) {
    const pz = tile.z0 + (j + 0.5) * cell;
    for (let i = i0; i <= i1; i++) {
      const px = tile.x0 + (i + 0.5) * cell;
      if (pointInPoly(px, pz, ring)) tile.cov[j * COVER_N + i] = coverId;
    }
  }
}

function rasterizeWaterLine(tile, pts, halfW) {
  const cell = TILE_SIZE / COVER_N;
  for (let s = 0; s + 1 < pts.length; s++) {
    const a = pts[s], b = pts[s + 1];
    const len = Math.hypot(b.x - a.x, b.z - a.z);
    const steps = Math.max(1, Math.ceil(len / (cell * 0.6)));
    for (let k = 0; k <= steps; k++) {
      const t = k / steps;
      const wx = a.x + (b.x - a.x) * t, wz = a.z + (b.z - a.z) * t;
      const rCells = Math.max(1, Math.ceil(halfW / cell));
      const ci = Math.floor((wx - tile.x0) / cell), cj = Math.floor((wz - tile.z0) / cell);
      for (let dj = -rCells; dj <= rCells; dj++) {
        const jj = cj + dj;
        if (jj < 0 || jj >= COVER_N) continue;
        for (let di = -rCells; di <= rCells; di++) {
          const ii = ci + di;
          if (ii < 0 || ii >= COVER_N) continue;
          if (di * di + dj * dj <= rCells * rCells + 1) tile.cov[jj * COVER_N + ii] = COVER_WATER;
        }
      }
    }
  }
}

function signedAreaXZ(ring) {
  let a = 0;
  for (let i = 0; i < ring.length; i++) {
    const p = ring[i], q = ring[(i + 1) % ring.length];
    a += p.x * q.z - q.x * p.z;
  }
  return a * 0.5;
}

function pickBalticPalette(tags, country, seed) {
  const bType = tags.building || 'yes';
  const h = hashU32(seed);
  if (bType === 'church' || bType === 'cathedral') {
    return { wallStyle: BS_WALL_CHURCH, roofStyle: BS_ROOF_METAL, wallRgb: [228, 224, 214], roofRgb: [72, 114, 98] };
  }
  if (bType === 'commercial' || bType === 'office' || bType === 'retail') {
    return { wallStyle: BS_WALL_COMMERCIAL, roofStyle: BS_ROOF_FLAT, wallRgb: [214, 212, 206], roofRgb: [106, 112, 118] };
  }
  if (bType === 'industrial' || bType === 'warehouse') {
    return { wallStyle: BS_WALL_PLAIN, roofStyle: BS_ROOF_METAL, wallRgb: [182, 184, 188], roofRgb: [102, 110, 120] };
  }
  const pal = country === 'LV'
    ? [
        [232, 214, 182, BS_WALL_HOUSE, BS_ROOF_TILES, 174, 78, 52],
        [204, 122, 98, BS_WALL_BRICK, BS_ROOF_TILES, 152, 68, 46],
        [236, 232, 222, BS_WALL_PUBLIC, BS_ROOF_METAL, 96, 112, 108],
        [218, 204, 188, BS_WALL_HOUSE, BS_ROOF_TILES, 162, 74, 50],
      ]
    : [
        [224, 220, 208, BS_WALL_HOUSE, BS_ROOF_TILES, 178, 76, 48],
        [234, 218, 176, BS_WALL_HOUSE, BS_ROOF_TILES, 168, 72, 46],
        [208, 214, 204, BS_WALL_PUBLIC, BS_ROOF_METAL, 112, 134, 88],
        [194, 190, 182, BS_WALL_BRICK, BS_ROOF_TILES, 158, 72, 48],
      ];
  const p = pal[h % pal.length];
  return { wallStyle: p[3], roofStyle: p[4], wallRgb: [p[0], p[1], p[2]], roofRgb: [p[5], p[6], p[7]] };
}

function addBuildingToTile(tile, ring, tags, country, seed, elevFn) {
  const pts = [];
  for (const p of ring) {
    if (pts.length > 0 && Math.hypot(p.x - pts[pts.length - 1].x, p.z - pts[pts.length - 1].z) < 0.4) continue;
    pts.push(p);
  }
  if (pts.length > 1 && Math.hypot(pts[0].x - pts[pts.length - 1].x, pts[0].z - pts[pts.length - 1].z) < 0.4) pts.pop();
  if (pts.length < 3 || tile.bPos.length / 3 + pts.length * 5 + 2 >= 64500) return false;
  const area = signedAreaXZ(pts);
  if (Math.abs(area) < 12.0 || Math.abs(area) > 65000.0) return false;
  const poly = area > 0 ? [...pts].reverse() : pts;

  let cx = 0, cz = 0, minY = Infinity;
  for (const p of poly) {
    cx += p.x; cz += p.z;
    const py = elevFn(p.x, p.z);
    if (py < minY) minY = py;
  }
  cx /= poly.length; cz /= poly.length;

  let hM = 0;
  if (tags.height) {
    const parsed = parseFloat(String(tags.height).replace(',', '.'));
    if (Number.isFinite(parsed) && parsed >= 2.5 && parsed <= 130) hM = parsed;
  }
  if (hM <= 0 && tags['building:levels']) {
    const lv = parseFloat(String(tags['building:levels']).replace(',', '.'));
    if (Number.isFinite(lv) && lv >= 1 && lv <= 40) hM = lv * 3.2 + 1.5;
  }
  if (hM <= 0) hM = 11.5 + (hashU32(seed) % 4) * 3.0;

  const yBot = minY - 0.8, yTop = minY + hM;
  const { wallStyle, roofStyle, wallRgb, roofRgb } = pickBalticPalette(tags, country, seed);

  for (let i = 0; i < poly.length; i++) {
    const p0 = poly[i], p1 = poly[(i + 1) % poly.length];
    const fw = Math.hypot(p1.x - p0.x, p1.z - p0.z);
    if (fw < 0.3) continue;
    const base = addQuad(tile.bPos, tile.bIdx, tile, [
      [p0.x, yTop, p0.z], [p1.x, yTop, p1.z], [p1.x, yBot, p1.z], [p0.x, yBot, p0.z],
    ]);
    if (base < 0) continue;
    const uv = [[0, hM], [fw, hM], [fw, 0], [0, 0]];
    for (let k = 0; k < 4; k++) {
      tile.bA8.push(wallStyle, wallRgb[0], wallRgb[1], wallRgb[2]);
      tile.bA16.push(
        clamp(Math.round(uv[k][0] * 16), 0, 65535),
        clamp(Math.round(uv[k][1] * 16), 0, 65535),
        clamp(Math.round(fw * 16), 0, 65535),
        clamp(Math.round(hM * 16), 0, 65535),
      );
    }
  }
  const ridgeLift = roofStyle === BS_ROOF_TILES ? Math.min(3.8, Math.sqrt(Math.abs(area)) * 0.16) : 0.25;
  const cIdx = tile.bPos.length / 3;
  if (cIdx + poly.length + 1 < 65500) {
    tile.bPos.push(
      clampI16((cx - tile.cx) / POS_XZ_SCALE),
      clampI16((yTop + ridgeLift - tile.yBase) / POS_Y_SCALE),
      clampI16((cz - tile.cz) / POS_XZ_SCALE),
    );
    tile.bA8.push(roofStyle, roofRgb[0], roofRgb[1], roofRgb[2]);
    tile.bA16.push(64, 64, 128, 128);
    for (const p of poly) {
      tile.bPos.push(
        clampI16((p.x - tile.cx) / POS_XZ_SCALE),
        clampI16((yTop - tile.yBase) / POS_Y_SCALE),
        clampI16((p.z - tile.cz) / POS_XZ_SCALE),
      );
      tile.bA8.push(roofStyle, roofRgb[0], roofRgb[1], roofRgb[2]);
      tile.bA16.push(0, 0, 128, 128);
    }
    for (let i = 0; i < poly.length; i++) tile.bIdx.push(cIdx, cIdx + 1 + ((i + 1) % poly.length), cIdx + 1 + i);
  }
  tile.stats.buildings++;
  return true;
}

function surfaceToGm(tags, cls) {
  const s = (tags.surface || '').toLowerCase();
  if (s.includes('cobble') || s === 'sett') return GM_SETT;
  if (s.includes('paving') || s === 'paved') return GM_PAVING;
  if (s.includes('concrete')) return GM_CONCRETE;
  if (s.includes('gravel')) return GM_GRAVEL;
  return cls === 12 ? GM_SETT : GM_ASPHALT;
}

function processHub(hub, cacheDir, tilesMap, chunksMap, backboneData, hubIdx) {
  const raw = JSON.parse(readFileSync(join(cacheDir, `${hub.id}.json`), 'utf8'));
  const elevFn = makeElevFn(hub);
  const nodeCoords = new Map();
  const ways = [];
  const poiNodes = [];

  for (const el of raw.elements) {
    if (el.type === 'node') {
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      nodeCoords.set(el.id, { x: w.x, z: w.z, y: elevFn(w.x, w.z) });
      if (el.tags) poiNodes.push({ id: el.id, x: w.x, z: w.z, y: elevFn(w.x, w.z), tags: el.tags });
    } else if (el.type === 'way') {
      ways.push(el);
    }
  }

  const getTile = (ix, iz) => {
    const key = `${ix}_${iz}`;
    let t = tilesMap.get(key);
    if (!t) { t = createTileAcc(ix, iz, hub, elevFn); tilesMap.set(key, t); }
    return t;
  };

  const bbCorners = [
    lccEurasiaLatLonToWorld(hub.bbox[0], hub.bbox[1]),
    lccEurasiaLatLonToWorld(hub.bbox[0], hub.bbox[3]),
    lccEurasiaLatLonToWorld(hub.bbox[2], hub.bbox[1]),
    lccEurasiaLatLonToWorld(hub.bbox[2], hub.bbox[3]),
  ];
  const minIx = Math.min(...bbCorners.map((c) => tileIndex(c.x)));
  const maxIx = Math.max(...bbCorners.map((c) => tileIndex(c.x)));
  const minIz = Math.min(...bbCorners.map((c) => tileIndex(c.z)));
  const maxIz = Math.max(...bbCorners.map((c) => tileIndex(c.z)));
  const inHubTiles = (ix, iz) => ix >= minIx && ix <= maxIx && iz >= minIz && iz <= maxIz;

  for (let iz = minIz; iz <= maxIz; iz++) {
    for (let ix = minIx; ix <= maxIx; ix++) getTile(ix, iz);
  }

  // Pass 1: Landcover & Water
  for (const w of ways) {
    const tags = w.tags || {};
    const pts = (w.nodes || []).map((nid) => nodeCoords.get(nid)).filter(Boolean);
    if (pts.length < 2) continue;
    let covClass = -1;
    if (tags.natural === 'water' || tags.waterway === 'riverbank') covClass = COVER_WATER;
    else if (tags.natural === 'wood' || tags.landuse === 'forest') covClass = COVER_FOREST;
    else if (tags.natural === 'scrub') covClass = COVER_SCRUB;
    else if (tags.leisure === 'park' || tags.leisure === 'garden' || tags.landuse === 'grass' || tags.natural === 'grassland') covClass = COVER_GRASS;
    else if (tags.leisure === 'pitch') covClass = COVER_PITCH;
    else if (tags.landuse === 'farmland') covClass = COVER_FARMLAND;
    else if (tags.landuse === 'meadow') covClass = COVER_MEADOW;
    else if (tags.landuse === 'residential') covClass = COVER_RESIDENTIAL;
    else if (tags.landuse === 'commercial') covClass = COVER_COMMERCIAL;
    else if (tags.landuse === 'industrial') covClass = COVER_INDUSTRIAL;
    else if (tags.landuse === 'cemetery') covClass = COVER_CEMETERY;
    else if (tags.landuse === 'railway') covClass = COVER_RAILWAY;

    if (covClass >= 0 && pts.length >= 3 && w.nodes[0] === w.nodes[w.nodes.length - 1]) {
      let lx0 = Infinity, lx1 = -Infinity, lz0 = Infinity, lz1 = -Infinity;
      for (const p of pts) {
        if (p.x < lx0) lx0 = p.x; if (p.x > lx1) lx1 = p.x;
        if (p.z < lz0) lz0 = p.z; if (p.z > lz1) lz1 = p.z;
      }
      for (let iz = Math.max(minIz, tileIndex(lz0)); iz <= Math.min(maxIz, tileIndex(lz1)); iz++) {
        for (let ix = Math.max(minIx, tileIndex(lx0)); ix <= Math.min(maxIx, tileIndex(lx1)); ix++) {
          const t = getTile(ix, iz);
          rasterizeCoverPoly(t, pts, covClass);
          if (covClass === COVER_WATER) t.stats.waterPolys++;
        }
      }
    } else if (tags.waterway === 'river' || tags.waterway === 'canal') {
      const halfW = tags.waterway === 'river' ? 55.0 : 14.0;
      const touched = new Set();
      for (const p of pts) {
        const ix = tileIndex(p.x), iz = tileIndex(p.z);
        if (inHubTiles(ix, iz)) touched.add(`${ix}_${iz}`);
      }
      for (const tk of touched) {
        const [ix, iz] = tk.split('_').map(Number);
        const t = getTile(ix, iz);
        rasterizeWaterLine(t, pts, halfW);
        t.stats.waterPolys++;
      }
    }
  }

  // Pass 2: Roads -> tiles + 4 km chunks + backbone routes
  const osmNodeToChunkNode = new Map();
  const getChunk = (cx, cz) => {
    const key = `${cx}_${cz}`;
    let ch = chunksMap.get(key);
    if (!ch) {
      ch = { cx, cz, nextNodeId: (hubIdx + 1) * 200000, nextEdgeId: (hubIdx + 1) * 400000, nodes: new Map(), edges: [] };
      chunksMap.set(key, ch);
    }
    return ch;
  };
  let nextBbNode = backboneData.nodes.length;
  const osmNodeToBbNode = new Map();

  for (const w of ways) {
    const tags = w.tags || {};
    const hw = tags.highway;
    if (!hw || !(hw in ROAD_CLASS_MAP)) continue;
    const spec = ROAD_CLASS_MAP[hw];
    const pts = [], nids = [];
    for (const nid of w.nodes || []) {
      const p = nodeCoords.get(nid);
      if (p) { pts.push(p); nids.push(nid); }
    }
    if (pts.length < 2) continue;
    const oneway = tags.oneway === 'yes' || tags.oneway === '1' || hw === 'motorway' || hw === 'motorway_link';
    const rawLanes = parseInt(tags.lanes, 10);
    const totalLanes = Number.isFinite(rawLanes) && rawLanes >= 1 && rawLanes <= 10 ? rawLanes : spec.lanes;
    const lf = oneway ? totalLanes : Math.max(1, Math.ceil(totalLanes / 2));
    const lb = oneway ? 0 : Math.max(1, totalLanes - lf);
    const rawSpd = parseInt(String(tags.maxspeed || ''), 10);
    const speed = Number.isFinite(rawSpd) && rawSpd >= 10 && rawSpd <= 130 ? rawSpd : spec.speed;
    const roadW = Math.max(3.2, (lf + lb) * spec.lw);
    const halfW = roadW * 0.5;
    const gm = hw === 'pedestrian' ? GM_SETT : surfaceToGm(tags, spec.cls);
    const isBridge = tags.bridge === 'yes' || tags.bridge === 'viaduct';
    const yLift = isBridge ? 2.2 : 0.05 + Math.max(0, (14 - spec.cls) * 0.004);
    const hasSidewalk = spec.cls >= 4 && spec.cls <= 11;

    for (let s = 0; s + 1 < pts.length; s++) {
      const a = pts[s], b = pts[s + 1];
      const subs = Math.max(1, Math.ceil(Math.hypot(b.x - a.x, b.z - a.z) / 35.0));
      for (let k = 0; k < subs; k++) {
        const t0 = k / subs, t1 = (k + 1) / subs;
        const p0 = { x: a.x + (b.x - a.x) * t0, y: a.y + (b.y - a.y) * t0, z: a.z + (b.z - a.z) * t0 };
        const p1 = { x: a.x + (b.x - a.x) * t1, y: a.y + (b.y - a.y) * t1, z: a.z + (b.z - a.z) * t1 };
        const ix = tileIndex((p0.x + p1.x) * 0.5), iz = tileIndex((p0.z + p1.z) * 0.5);
        if (!inHubTiles(ix, iz)) continue;
        const tile = getTile(ix, iz);
        addOffsetStrip(tile, p0, p1, -halfW, halfW, yLift, gm, false);
        if (hasSidewalk) {
          addOffsetStrip(tile, p0, p1, halfW, halfW + 0.22, yLift + 0.07, GM_KERB, false);
          addOffsetStrip(tile, p0, p1, -(halfW + 0.22), -halfW, yLift + 0.07, GM_KERB, false);
          addOffsetStrip(tile, p0, p1, halfW + 0.22, halfW + 2.0, yLift + 0.09, GM_SIDEWALK, false);
          addOffsetStrip(tile, p0, p1, -(halfW + 2.0), -(halfW + 0.22), yLift + 0.09, GM_SIDEWALK, false);
        }
        if (spec.cls <= 8 && roadW >= 5.6) {
          if (lf + lb >= 4) {
            addOffsetStrip(tile, p0, p1, 0.06, 0.20, yLift + 0.025, GM_PAINT_WHITE, true);
            addOffsetStrip(tile, p0, p1, -0.20, -0.06, yLift + 0.025, GM_PAINT_WHITE, true);
          } else if (k % 2 === 0) {
            addOffsetStrip(tile, p0, p1, -0.075, 0.075, yLift + 0.025, GM_PAINT_WHITE, true);
          }
        }
        if (isBridge) {
          addStructStrip(tile, p0, p1, halfW + 0.15, halfW + 0.55, yLift + 0.45, [164, 170, 178]);
          addStructStrip(tile, p0, p1, -(halfW + 0.55), -(halfW + 0.15), yLift + 0.45, [164, 170, 178]);
        }
        tile.stats.roadSegs++;
      }
    }

    if (hw !== 'pedestrian' && spec.cls <= 13) {
      const mid = pts[Math.floor(pts.length / 2)];
      const cx = chunkIndex(mid.x), cz = chunkIndex(mid.z);
      const ch = getChunk(cx, cz);
      const ensureChunkNode = (idx) => {
        const oid = nids[idx], ckKey = `${cx}_${cz}:${oid}`;
        let nid = osmNodeToChunkNode.get(ckKey);
        if (nid === undefined) {
          nid = ch.nextNodeId++;
          osmNodeToChunkNode.set(ckKey, nid);
          ch.nodes.set(nid, {
            x: Math.round(pts[idx].x * 100) / 100, y: Math.round(pts[idx].y * 100) / 100,
            z: Math.round(pts[idx].z * 100) / 100, t: 0, arms: [], sc: -1, o: oid,
          });
        }
        return nid;
      };
      const na = ensureChunkNode(0), nb = ensureChunkNode(pts.length - 1);
      if (na !== nb) {
        const eid = ch.nextEdgeId++;
        const flatP = [];
        for (const p of pts) flatP.push(Math.round(p.x * 100) / 100, Math.round((p.y + yLift) * 100) / 100, Math.round(p.z * 100) / 100);
        let eFlags = spec.flags | (isBridge ? 1 : 0) | (tags.tunnel === 'yes' ? 2 : 0) | (tags.junction === 'roundabout' ? 4 : 0);
        ch.edges.push([eid, {
          a: na, b: nb, c: spec.cls,
          n: toAscii(tags['name:en'] || tags.name || ''), r: toAscii(tags.ref || ''),
          p: flatP, lf, lb, lw: spec.lw, w: Math.round(roadW * 100) / 100,
          mf: speed, mb: lb > 0 ? speed : 0, f: eFlags,
          s: gm === GM_SETT ? 3 : gm === GM_PAVING ? 2 : gm === GM_CONCRETE ? 1 : 0,
          sl: hasSidewalk ? 1.8 : 0, sr: hasSidewalk ? 1.8 : 0, o: w.id,
        }]);
        ch.nodes.get(na).arms.push({ e: eid, r: 0, g: -1, sl: 2.0 });
        ch.nodes.get(nb).arms.push({ e: eid, r: 0, g: -1, sl: 2.0 });
      }
    }

    if (spec.cls <= 7) {
      const getBbNode = (idx) => {
        const oid = nids[idx];
        let id = osmNodeToBbNode.get(oid);
        if (id === undefined) {
          id = nextBbNode++;
          osmNodeToBbNode.set(oid, id);
          backboneData.nodes.push({ id, x: Math.round(pts[idx].x * 100) / 100, z: Math.round(pts[idx].z * 100) / 100 });
        }
        return id;
      };
      for (let s = 0; s + 1 < pts.length; s++) {
        const a = getBbNode(s), b = getBbNode(s + 1);
        if (a === b) continue;
        backboneData.edges.push({
          id: backboneData.edges.length, a, b, c: spec.cls, lf, lb,
          mf: speed, mb: lb > 0 ? speed : 0,
          len: Math.round(Math.max(0.5, Math.hypot(pts[s + 1].x - pts[s].x, pts[s + 1].z - pts[s].z)) * 100) / 100,
        });
      }
    }
  }

  // Pass 3: Railways & Trams (Riga & Tallinn historic tram networks!)
  for (const w of ways) {
    const tags = w.tags || {};
    if (!['rail', 'tram', 'light_rail'].includes(tags.railway || '')) continue;
    const pts = (w.nodes || []).map((nid) => nodeCoords.get(nid)).filter(Boolean);
    if (pts.length < 2) continue;
    for (let s = 0; s + 1 < pts.length; s++) {
      const a = pts[s], b = pts[s + 1];
      const subs = Math.max(1, Math.ceil(Math.hypot(b.x - a.x, b.z - a.z) / 40.0));
      for (let k = 0; k < subs; k++) {
        const t0 = k / subs, t1 = (k + 1) / subs;
        const p0 = { x: a.x + (b.x - a.x) * t0, y: a.y + (b.y - a.y) * t0, z: a.z + (b.z - a.z) * t0 };
        const p1 = { x: a.x + (b.x - a.x) * t1, y: a.y + (b.y - a.y) * t1, z: a.z + (b.z - a.z) * t1 };
        const ix = tileIndex((p0.x + p1.x) * 0.5), iz = tileIndex((p0.z + p1.z) * 0.5);
        if (!inHubTiles(ix, iz)) continue;
        const tile = getTile(ix, iz);
        addOffsetStrip(tile, p0, p1, -1.8, 1.8, 0.04, GM_RAIL_BALLAST, false);
        addStructStrip(tile, p0, p1, 0.68, 0.76, 0.14, [112, 118, 124]);
        addStructStrip(tile, p0, p1, -0.76, -0.68, 0.14, [112, 118, 124]);
        tile.stats.railSegs++;
      }
    }
  }

  // Pass 4: Buildings
  for (const w of ways) {
    const tags = w.tags || {};
    if (!tags.building) continue;
    const pts = (w.nodes || []).map((nid) => nodeCoords.get(nid)).filter(Boolean);
    if (pts.length < 3) continue;
    let cx = 0, cz = 0;
    for (const p of pts) { cx += p.x; cz += p.z; }
    cx /= pts.length; cz /= pts.length;
    const ix = tileIndex(cx), iz = tileIndex(cz);
    if (!inHubTiles(ix, iz)) continue;
    addBuildingToTile(getTile(ix, iz), pts, tags, hub.country, w.id, elevFn);
  }

  // Pass 5: Trees & Street Objects
  for (const n of poiNodes) {
    const ix = tileIndex(n.x), iz = tileIndex(n.z);
    if (!inHubTiles(ix, iz)) continue;
    const tile = getTile(ix, iz);
    if (n.tags.natural === 'tree' && tile.trees.length < 350) {
      tile.trees.push({ x: n.x, z: n.z, h: 7.5 + (hashU32(n.id) % 55) * 0.12, kind: hashU32(n.id ^ 0x9e37) % 3 });
    } else if (n.tags.highway === 'bus_stop' && tile.objects.length < 180) {
      tile.objects.push({
        k: 'bus_stop', x: Math.round(n.x * 100) / 100, y: Math.round(n.y * 100) / 100,
        z: Math.round(n.z * 100) / 100, yaw: 0, p: toAscii(n.tags['name:en'] || n.tags.name || 'Transit Stop'),
      });
    } else if (n.tags.highway === 'street_lamp' && tile.objects.length < 180) {
      tile.objects.push({
        k: 'lamp', x: Math.round(n.x * 100) / 100, y: Math.round(n.y * 100) / 100,
        z: Math.round(n.z * 100) / 100, yaw: 0, p: '',
      });
    }
  }

  for (const sp of hub.spawns) {
    const p = lccEurasiaLatLonToWorld(sp.lat, sp.lon);
    const ix = tileIndex(p.x), iz = tileIndex(p.z);
    if (!inHubTiles(ix, iz)) continue;
    getTile(ix, iz).signs.push({
      x: Math.round((p.x + 6.0) * 100) / 100, y: Math.round(elevFn(p.x + 6.0, p.z) * 100) / 100,
      z: Math.round(p.z * 100) / 100, yaw: sp.yaw, s: [`310:${toAscii(sp.name)}`], h: 2.3, big: 1,
    });
  }
}

function finalizeTile(tile, rawTilesDir) {
  const hgt = new Uint16Array(TERRAIN_N * TERRAIN_N);
  const step = TILE_SIZE / (TERRAIN_N - 1);
  for (let j = 0; j < TERRAIN_N; j++) {
    for (let i = 0; i < TERRAIN_N; i++) {
      const k = j * TERRAIN_N + i;
      let y = tile.rawH[k];
      const ci = clamp(Math.floor(((i * step) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
      const cj = clamp(Math.floor(((j * step) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
      if (tile.cov[cj * COVER_N + ci] === COVER_WATER) y -= 1.8;
      hgt[k] = clamp(Math.round((y - tile.terrainMin) / TERRAIN_SCALE), 0, 65535);
    }
  }
  const sections = [
    ['hgt', makeTypedBuf('u16', hgt)],
    ['cov', makeTypedBuf('u8', tile.cov)],
  ];
  if (tile.gPos.length > 0) {
    sections.push(['ground_pos', makeTypedBuf('i16', tile.gPos)], ['ground_idx', makeTypedBuf('u16', tile.gIdx)], ['ground_a8', makeTypedBuf('u8', tile.gMat)]);
  }
  if (tile.mPos.length > 0) {
    sections.push(['mark_pos', makeTypedBuf('i16', tile.mPos)], ['mark_idx', makeTypedBuf('u16', tile.mIdx)], ['mark_a8', makeTypedBuf('u8', tile.mMat)]);
  }
  if (tile.sPos.length > 0) {
    sections.push(['struct_pos', makeTypedBuf('i16', tile.sPos)], ['struct_idx', makeTypedBuf('u16', tile.sIdx)], ['struct_a8', makeTypedBuf('u8', tile.sCol)]);
  }
  if (tile.bPos.length > 0) {
    sections.push(['bldg_pos', makeTypedBuf('i16', tile.bPos)], ['bldg_idx', makeTypedBuf('u16', tile.bIdx)], ['bldg_a8', makeTypedBuf('u8', tile.bA8)], ['bldg_a16', makeTypedBuf('u16', tile.bA16)]);
  }
  if (tile.trees.length > 0) {
    const xz = [], hk = [];
    for (const tr of tile.trees) xz.push(clampI16((tr.x - tile.cx) / TREE_SCALE), clampI16((tr.z - tile.cz) / TREE_SCALE));
    for (const tr of tile.trees) hk.push(clamp(Math.round(tr.h / TREE_HEIGHT_SCALE), 10, 200));
    for (const tr of tile.trees) hk.push(tr.kind & 0xff);
    sections.push(['treeXZ', makeTypedBuf('i16', xz)], ['treeHK', makeTypedBuf('u8', hk)]);
  }
  const header = {
    v: 2, ix: tile.ix, iz: tile.iz, cx: tile.cx, cz: tile.cz, yBase: tile.yBase,
    size: TILE_SIZE, terrainN: TERRAIN_N, terrainMin: tile.terrainMin, terrainScale: TERRAIN_SCALE,
    coverN: COVER_N, signs: tile.signs, objects: tile.objects, clr: 1,
  };
  const buf = packFsb1Tile(header, sections);
  writeFileSync(join(rawTilesDir, `${tile.ix}_${tile.iz}.fsb`), buf);
  return buf.length;
}

function main() {
  const outDir = resolve('/home/user/.gemini/antigravity/scratch/eurasia_packs/world-baltics-north');
  const cacheDir = resolve('/home/user/.gemini/antigravity/scratch/eurasia_packs/_osm_cache_baltics_north');
  const rawTilesDir = join(outDir, '_raw_tiles');
  const mapStubPath = join(outDir, '_hub_map.json');
  const routesPath = join(outDir, '_backbone_routes.json');

  rmSync(rawTilesDir, { recursive: true, force: true });
  rmSync(join(outDir, 'm'), { recursive: true, force: true });
  rmSync(join(outDir, 'world.json'), { force: true });
  rmSync(join(outDir, 'backbone.bbn'), { force: true });
  mkdirSync(rawTilesDir, { recursive: true });

  const tilesMap = new Map();
  const chunksMap = new Map();
  const backboneData = { nodes: [], edges: [] };

  for (let i = 0; i < HUBS.length; i++) {
    const t0 = Date.now();
    processHub(HUBS[i], cacheDir, tilesMap, chunksMap, backboneData, i);
    console.log(`  - ${HUBS[i].id} (${HUBS[i].country}) processed in ${((Date.now() - t0) / 1000).toFixed(2)}s`);
  }

  const cellCountries = {};
  let totalRaw = 0, totalRoad = 0, totalRail = 0, totalBldg = 0, totalTrees = 0;
  for (const tile of tilesMap.values()) {
    totalRaw += finalizeTile(tile, rawTilesDir);
    cellCountries[`${Math.floor(tile.ix / MACRO_TILES)}_${Math.floor(tile.iz / MACRO_TILES)}`] = tile.country;
    totalRoad += tile.stats.roadSegs; totalRail += tile.stats.railSegs;
    totalBldg += tile.stats.buildings; totalTrees += tile.trees.length;
  }
  console.log(`[TILES] Wrote ${tilesMap.size} real-OSM 500 m .fsb tiles (${(totalRaw / (1024 * 1024)).toFixed(2)} MB raw): ${totalRoad} road segs, ${totalRail} rail/tram segs, ${totalBldg} buildings, ${totalTrees} trees`);

  const allSpawns = [], allPlaces = [];
  for (const hub of HUBS) {
    for (const sp of hub.spawns) {
      const p = lccEurasiaLatLonToWorld(sp.lat, sp.lon);
      allSpawns.push({ name: toAscii(sp.name), x: Math.round(p.x * 100) / 100, z: Math.round(p.z * 100) / 100, yaw: sp.yaw, kind: sp.kind || 'street' });
    }
    for (const pl of hub.places) {
      const p = lccEurasiaLatLonToWorld(pl.lat, pl.lon);
      allPlaces.push({ name: toAscii(pl.name), x: Math.round(p.x * 100) / 100, z: Math.round(p.z * 100) / 100, kind: pl.kind || 'city' });
    }
  }
  writeFileSync(mapStubPath, JSON.stringify({ places: allPlaces, spawns: allSpawns }, null, 2));

  const shardBaseUrl = 'https://huggingface.co/datasets/drivesim/world-baltics-north/resolve/main/';
  execFileSync(process.execPath, [
    PACK_MACRO_SCRIPT,
    '--in', rawTilesDir, '--out', outDir, '--map', mapStubPath,
    '--name', 'Northern Baltics Via Baltica E67 (world-baltics-north)',
    '--projection', 'lcc_eurasia', '--default-country', 'LV', '--country', 'LV',
    '--shard', 'world-baltics-north', '--shard-base-url', shardBaseUrl, '--base-url', shardBaseUrl,
    '--backbone', 'backbone.bbn',
  ], { stdio: 'inherit' });

  const worldJsonPath = join(outDir, 'world.json');
  const manifest = JSON.parse(readFileSync(worldJsonPath, 'utf8'));
  manifest.countries = Object.fromEntries(Object.entries(cellCountries).sort(([a], [b]) => a.localeCompare(b)));
  writeFileSync(worldJsonPath, `${JSON.stringify(manifest, null, 2)}\n`);

  let chunkCount = 0, chunkNodes = 0, chunkEdges = 0;
  for (const ch of chunksMap.values()) {
    if (ch.edges.length === 0) continue;
    const ck = `${Math.floor(ch.cx / 4)}_${Math.floor(ch.cz / 4)}`;
    if (!cellCountries[ck]) continue;
    const wDir = join(outDir, 'm', ck, 'w');
    mkdirSync(wDir, { recursive: true });
    writeFileSync(join(wDir, `${ch.cx}_${ch.cz}.json.gz`), gzipSync(Buffer.from(JSON.stringify({ v: 2, nodes: [...ch.nodes.entries()], edges: ch.edges, signals: [] })), { level: 9 }));
    chunkCount++; chunkNodes += ch.nodes.size; chunkEdges += ch.edges.length;
  }
  console.log(`[CHUNKS] Wrote ${chunkCount} playable 4 km road chunks (${chunkNodes} nodes, ${chunkEdges} edges)`);

  writeFileSync(routesPath, JSON.stringify(backboneData));
  execFileSync(process.execPath, [BUILD_BACKBONE_SCRIPT, '--in', routesPath, '--out', join(outDir, 'backbone.bbn'), '--max-class', '7', '--portal-snap', '18'], { stdio: 'inherit' });

  rmSync(rawTilesDir, { recursive: true, force: true });
  rmSync(mapStubPath, { force: true });
  rmSync(routesPath, { force: true });

  console.log('[SUMMARY] Macro-cells by ISO-2 country:', manifest.countries);
}

main();
