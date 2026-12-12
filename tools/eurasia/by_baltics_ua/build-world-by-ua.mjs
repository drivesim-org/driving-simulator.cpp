#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build real-OSM DriveSim 3.0.0 pan-Eurasian (`lcc_eurasia`) playable map packs
 * for the Belarus, Baltics (Via Baltica), and Ukraine shard (`drivesim/world-by-ua`):
 *
 *   1. Projects real OpenStreetMap roads, railways, buildings, water, landuse,
 *      trees, signs, and street furniture via `lccEurasiaLatLonToWorld()`.
 *   2. Writes valid 500 m DriveSim `.fsb` tiles (`FSB1` binary containers).
 *   3. Writes 4 km playable road network chunks (`m/<mx>_<mz>/w/<cx>_<cz>.json.gz`).
 *   4. Builds Tier-1 highway routing backbone (`backbone.bbn`, `BBN1`) via
 *      `tools/germany/build-backbone.mjs`.
 *   5. Packs seamless 16 x 16 km macro-cells (`tiles.mti` MTI1 + `tiles.tar` ustar)
 *      and `world.json` via `tools/germany/pack-macro-cell.mjs`, stamping exact
 *      per-cell ISO-2 `countries` (`BY`, `LT`, `UA`).
 *
 * Usage:
 *   node tools/eurasia/by_baltics_ua/build-world-by-ua.mjs [--out <dir>]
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
import { HUBS } from './fetch-osm.mjs';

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

// Ground material IDs matching src/world/tilefmt.h
const GM_ASPHALT = 0;
const GM_CONCRETE = 1;
const GM_PAVING = 2;
const GM_SETT = 3;
const GM_GRAVEL = 4;
const GM_SIDEWALK = 7;
const GM_KERB = 8;
const GM_RAIL_BALLAST = 11;
const GM_PATH = 12;
const GM_PAINT_WHITE = 20;
const GM_PAINT_YELLOW = 21;

// Cover classes matching src/world/cover.h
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
const COVER_PAVED = 16;
const COVER_WATER = 17;

// Building face styles matching src/world/tilefmt.h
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

// Road classes matching src/world/types.h
const ROAD_CLASS_MAP = {
  motorway: { cls: 0, lanes: 4, lw: 3.75, speed: 120, flags: 64 | 128 | 1024 },
  motorway_link: { cls: 1, lanes: 2, lw: 3.5, speed: 60, flags: 8 | 64 | 128 },
  trunk: { cls: 2, lanes: 4, lw: 3.6, speed: 100, flags: 64 | 128 | 1024 },
  trunk_link: { cls: 3, lanes: 2, lw: 3.5, speed: 60, flags: 8 | 64 | 128 },
  primary: { cls: 4, lanes: 4, lw: 3.4, speed: 60, flags: 16 | 64 | 128 | 256 },
  primary_link: { cls: 5, lanes: 2, lw: 3.3, speed: 50, flags: 8 | 16 | 64 | 256 },
  secondary: { cls: 6, lanes: 2, lw: 3.3, speed: 60, flags: 16 | 64 | 256 },
  secondary_link: { cls: 7, lanes: 1, lw: 3.3, speed: 50, flags: 8 | 16 | 64 | 256 },
  tertiary: { cls: 8, lanes: 2, lw: 3.1, speed: 50, flags: 16 | 64 | 256 },
  tertiary_link: { cls: 9, lanes: 1, lw: 3.0, speed: 40, flags: 8 | 16 | 256 },
  unclassified: { cls: 10, lanes: 2, lw: 3.0, speed: 50, flags: 16 | 256 },
  residential: { cls: 11, lanes: 2, lw: 2.9, speed: 40, flags: 16 | 256 },
  living_street: { cls: 12, lanes: 1, lw: 4.0, speed: 20, flags: 16 | 256 },
  service: { cls: 13, lanes: 1, lw: 3.6, speed: 20, flags: 512 | 256 },
  pedestrian: { cls: 13, lanes: 1, lw: 4.5, speed: 10, flags: 512 | 256 },
};

// Pure ASCII transliteration map via Unicode code points (0 literal Cyrillic in source).
const CYR_MAP = new Map([
  [0x0410, 'A'], [0x0411, 'B'], [0x0412, 'V'], [0x0413, 'H'], [0x0414, 'D'], [0x0415, 'E'],
  [0x0401, 'Yo'], [0x0416, 'Zh'], [0x0417, 'Z'], [0x0418, 'I'], [0x0406, 'I'], [0x0407, 'Yi'],
  [0x0419, 'Y'], [0x041a, 'K'], [0x041b, 'L'], [0x041c, 'M'], [0x041d, 'N'], [0x041e, 'O'],
  [0x041f, 'P'], [0x0420, 'R'], [0x0421, 'S'], [0x0422, 'T'], [0x0423, 'U'], [0x040e, 'U'],
  [0x0424, 'F'], [0x0425, 'Kh'], [0x0426, 'Ts'], [0x0427, 'Ch'], [0x0428, 'Sh'], [0x0429, 'Shch'],
  [0x042b, 'Y'], [0x042d, 'E'], [0x0404, 'Ye'], [0x042e, 'Yu'], [0x042f, 'Ya'],
  [0x0430, 'a'], [0x0431, 'b'], [0x0432, 'v'], [0x0433, 'h'], [0x0434, 'd'], [0x0435, 'e'],
  [0x0451, 'yo'], [0x0436, 'zh'], [0x0437, 'z'], [0x0438, 'i'], [0x0456, 'i'], [0x0457, 'yi'],
  [0x0439, 'y'], [0x043a, 'k'], [0x043b, 'l'], [0x043c, 'm'], [0x043d, 'n'], [0x043e, 'o'],
  [0x043f, 'p'], [0x0440, 'r'], [0x0441, 's'], [0x0442, 't'], [0x0443, 'u'], [0x045e, 'u'],
  [0x0444, 'f'], [0x0445, 'kh'], [0x0446, 'ts'], [0x0447, 'ch'], [0x0448, 'sh'], [0x0449, 'shch'],
  [0x044b, 'y'], [0x044d, 'e'], [0x0454, 'ye'], [0x044e, 'yu'], [0x044f, 'ya'],
]);

function toAscii(str) {
  if (!str) return '';
  let out = '';
  for (let i = 0; i < str.length; i++) {
    const cp = str.charCodeAt(i);
    if (cp >= 0x20 && cp <= 0x7e) {
      out += str[i];
    } else if (CYR_MAP.has(cp)) {
      out += CYR_MAP.get(cp);
    } else {
      // Normalize Baltic/Latin diacritics to plain ASCII
      const norm = str[i].normalize('NFD').replace(/[\u0300-\u036f]/g, '');
      if (norm.length === 1 && norm.charCodeAt(0) >= 0x20 && norm.charCodeAt(0) <= 0x7e) {
        out += norm;
      }
    }
  }
  return out.replace(/\s+/g, ' ').trim();
}

function tileIndex(v) {
  return Math.floor((v + GRID_OFFSET) / TILE_SIZE);
}

function tileCenter(idx) {
  return idx * TILE_SIZE - GRID_OFFSET + TILE_SIZE * 0.5;
}

function chunkIndex(v) {
  return Math.floor((v + GRID_OFFSET) / CHUNK_SIZE);
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function clampI16(v) {
  const r = Math.round(v);
  return r < -32760 ? -32760 : r > 32760 ? 32760 : r;
}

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
    let y = hub.baseElev;
    // Gentle rolling East European plain undulation (continuous across tile edges)
    y += Math.sin(x * 0.0011) * Math.cos(z * 0.0009) * 2.2;
    y += Math.sin((x + z) * 0.0023) * 0.8;
    for (const hl of hills) {
      const dx = x - hl.x;
      const dz = z - hl.z;
      const d2 = dx * dx + dz * dz;
      if (d2 < hl.r2 * 4.5) {
        y += hl.dh * Math.exp(-d2 / hl.r2);
      }
    }
    return y;
  };
}

/** Pack a DriveSim 3.0.0 FSB1 tile buffer matching src/world/tilefmt.cpp byte-for-byte. */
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
  const fullHeader = { ...headerObj, sections: secMeta };
  let jsonStr = JSON.stringify(fullHeader);
  const pad = (4 - (Buffer.byteLength(jsonStr, 'utf8') & 3)) & 3;
  if (pad > 0) jsonStr += ' '.repeat(pad);
  const jsonBuf = Buffer.from(jsonStr, 'utf8');

  const out = Buffer.alloc(8 + jsonBuf.length + payloadLen, 0);
  out.write('FSB1', 0, 4, 'ascii');
  out.writeUInt32LE(jsonBuf.length, 4);
  jsonBuf.copy(out, 8);
  const base = 8 + jsonBuf.length;
  for (const p of payloads) {
    p.buf.copy(out, base + p.off);
  }
  return out;
}

function makeTypedBuf(type, arr) {
  const n = arr.length;
  if (n === 0) return { t: type, n: 0, buf: Buffer.alloc(0) };
  let buf;
  if (type === 'u8') {
    buf = Buffer.from(Uint8Array.from(arr));
  } else if (type === 'i16') {
    buf = Buffer.allocUnsafe(n * 2);
    for (let i = 0; i < n; i++) buf.writeInt16LE(arr[i], i * 2);
  } else if (type === 'u16') {
    buf = Buffer.allocUnsafe(n * 2);
    for (let i = 0; i < n; i++) buf.writeUInt16LE(arr[i], i * 2);
  } else if (type === 'u32') {
    buf = Buffer.allocUnsafe(n * 4);
    for (let i = 0; i < n; i++) buf.writeUInt32LE(arr[i], i * 4);
  } else {
    throw new Error(`Unsupported typed buffer: ${type}`);
  }
  return { t: type, n, buf };
}

function createTileAcc(ix, iz, hub, elevFn) {
  const cx = tileCenter(ix);
  const cz = tileCenter(iz);
  const x0 = cx - TILE_SIZE * 0.5;
  const z0 = cz - TILE_SIZE * 0.5;
  const step = TILE_SIZE / (TERRAIN_N - 1);

  const rawH = new Float64Array(TERRAIN_N * TERRAIN_N);
  let lo = Infinity;
  let hi = -Infinity;
  for (let j = 0; j < TERRAIN_N; j++) {
    for (let i = 0; i < TERRAIN_N; i++) {
      const y = elevFn(x0 + i * step, z0 + j * step);
      rawH[j * TERRAIN_N + i] = y;
      if (y < lo) lo = y;
      if (y > hi) hi = y;
    }
  }
  const minSteps = Math.floor((lo - 4.0) / TERRAIN_SCALE);
  const terrainMin = Math.round(minSteps * TERRAIN_SCALE * 100) / 100;
  const yBase = Math.round((lo + hi) * 0.5);

  const defaultCov = hub.id.includes('mkad') || hub.id.includes('brest') ? COVER_MEADOW : COVER_RESIDENTIAL;
  return {
    ix,
    iz,
    cx,
    cz,
    x0,
    z0,
    yBase,
    terrainMin,
    rawH,
    cov: new Uint8Array(COVER_N * COVER_N).fill(defaultCov),
    gPos: [],
    gIdx: [],
    gMat: [],
    mPos: [],
    mIdx: [],
    mMat: [],
    sPos: [],
    sIdx: [],
    sCol: [],
    bPos: [],
    bIdx: [],
    bA8: [],
    bA16: [],
    trees: [],
    signs: [],
    objects: [],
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

function addRibbonSegment(tile, p0, p1, halfW, yOff, mat, isMark = false) {
  const dx = p1.x - p0.x;
  const dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.25) return;
  const nx = -dz / len;
  const nz = dx / len;
  const a0 = [p0.x + nx * halfW, p0.y + yOff, p0.z + nz * halfW];
  const a1 = [p0.x - nx * halfW, p0.y + yOff, p0.z - nz * halfW];
  const b1 = [p1.x - nx * halfW, p1.y + yOff, p1.z - nz * halfW];
  const b0 = [p1.x + nx * halfW, p1.y + yOff, p1.z + nz * halfW];
  // Check winding (+Y up): (a1-a0) x (b1-a0) -> y = (a1z-a0z)*(b1x-a0x) - (a1x-a0x)*(b1z-a0z)
  // a1 - a0 = (-2*nx*hw, -2*nz*hw) = (2*dz/len*hw, -2*dx/len*hw)
  // b0 - a0 = (dx, dz) -> cross_y = (-2*nz*hw)*dx - (-2*nx*hw)*dz = 2*hw*(dx*dx+dz*dz)/len > 0!
  if (isMark) {
    if (addQuad(tile.mPos, tile.mIdx, tile, [a0, a1, b1, b0]) >= 0) {
      tile.mMat.push(mat, mat, mat, mat);
    }
  } else {
    if (addQuad(tile.gPos, tile.gIdx, tile, [a0, a1, b1, b0]) >= 0) {
      tile.gMat.push(mat, mat, mat, mat);
    }
  }
}

function addOffsetStrip(tile, p0, p1, offL, offR, yOff, mat, isMark = false) {
  const dx = p1.x - p0.x;
  const dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.25) return;
  const nx = -dz / len;
  const nz = dx / len;
  const a0 = [p0.x + nx * offR, p0.y + yOff, p0.z + nz * offR];
  const a1 = [p0.x + nx * offL, p0.y + yOff, p0.z + nz * offL];
  const b1 = [p1.x + nx * offL, p1.y + yOff, p1.z + nz * offL];
  const b0 = [p1.x + nx * offR, p1.y + yOff, p1.z + nz * offR];
  if (isMark) {
    if (addQuad(tile.mPos, tile.mIdx, tile, [a0, a1, b1, b0]) >= 0) {
      tile.mMat.push(mat, mat, mat, mat);
    }
  } else {
    if (addQuad(tile.gPos, tile.gIdx, tile, [a0, a1, b1, b0]) >= 0) {
      tile.gMat.push(mat, mat, mat, mat);
    }
  }
}

function addStructStrip(tile, p0, p1, offL, offR, yOff, rgb) {
  const dx = p1.x - p0.x;
  const dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.25) return;
  const nx = -dz / len;
  const nz = dx / len;
  const a0 = [p0.x + nx * offR, p0.y + yOff, p0.z + nz * offR];
  const a1 = [p0.x + nx * offL, p0.y + yOff, p0.z + nz * offL];
  const b1 = [p1.x + nx * offL, p1.y + yOff, p1.z + nz * offL];
  const b0 = [p1.x + nx * offR, p1.y + yOff, p1.z + nz * offR];
  if (addQuad(tile.sPos, tile.sIdx, tile, [a0, a1, b1, b0]) >= 0) {
    for (let k = 0; k < 4; k++) tile.sCol.push(rgb[0], rgb[1], rgb[2]);
  }
}

function pointInPoly(px, pz, ring) {
  let inside = false;
  for (let i = 0, j = ring.length - 1; i < ring.length; j = i++) {
    const xi = ring[i].x, zi = ring[i].z;
    const xj = ring[j].x, zj = ring[j].z;
    const intersect = (zi > pz) !== (zj > pz) && px < ((xj - xi) * (pz - zi)) / (zj - zi + 1e-12) + xi;
    if (intersect) inside = !inside;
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
      if (pointInPoly(px, pz, ring)) {
        tile.cov[j * COVER_N + i] = coverId;
      }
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
      const wx = a.x + (b.x - a.x) * t;
      const wz = a.z + (b.z - a.z) * t;
      const rCells = Math.max(1, Math.ceil(halfW / cell));
      const ci = Math.floor((wx - tile.x0) / cell);
      const cj = Math.floor((wz - tile.z0) / cell);
      for (let dj = -rCells; dj <= rCells; dj++) {
        const jj = cj + dj;
        if (jj < 0 || jj >= COVER_N) continue;
        for (let di = -rCells; di <= rCells; di++) {
          const ii = ci + di;
          if (ii < 0 || ii >= COVER_N) continue;
          if (di * di + dj * dj <= rCells * rCells + 1) {
            tile.cov[jj * COVER_N + ii] = COVER_WATER;
          }
        }
      }
    }
  }
}

function signedAreaXZ(ring) {
  let a = 0;
  for (let i = 0; i < ring.length; i++) {
    const p = ring[i];
    const q = ring[(i + 1) % ring.length];
    a += p.x * q.z - q.x * p.z;
  }
  return a * 0.5;
}

function pickBuildingPalette(tags, country, seed) {
  const bType = tags.building || 'yes';
  const h = hashU32(seed);
  let wallStyle = BS_WALL_HOUSE;
  let roofStyle = BS_ROOF_TILES;
  let wallRgb = [224, 214, 194];
  let roofRgb = [156, 74, 52];

  if (bType === 'church' || bType === 'cathedral' || bType === 'chapel') {
    wallStyle = BS_WALL_CHURCH;
    roofStyle = BS_ROOF_METAL;
    wallRgb = [235, 228, 214];
    roofRgb = [84, 118, 104];
  } else if (bType === 'industrial' || bType === 'warehouse') {
    wallStyle = BS_WALL_PLAIN;
    roofStyle = BS_ROOF_METAL;
    wallRgb = [178, 182, 188];
    roofRgb = [104, 112, 122];
  } else if (bType === 'commercial' || bType === 'retail' || bType === 'office' || bType === 'train_station') {
    wallStyle = BS_WALL_COMMERCIAL;
    roofStyle = BS_ROOF_FLAT;
    wallRgb = [212, 206, 196];
    roofRgb = [110, 114, 120];
  } else if (bType === 'public' || bType === 'university' || bType === 'civic' || bType === 'hospital' || bType === 'school') {
    wallStyle = BS_WALL_PUBLIC;
    roofStyle = BS_ROOF_METAL;
    wallRgb = [228, 216, 192];
    roofRgb = [112, 124, 118];
  } else if (bType === 'garage' || bType === 'garages' || bType === 'shed') {
    wallStyle = BS_WALL_GARAGE;
    roofStyle = BS_ROOF_FLAT;
    wallRgb = [184, 180, 174];
    roofRgb = [116, 116, 116];
  } else {
    // Regional European apartment / town palettes (BY, LT, UA)
    const palettes = {
      BY: [
        [232, 222, 202, BS_WALL_HOUSE, BS_ROOF_FLAT, 114, 116, 120],
        [226, 204, 178, BS_WALL_HOUSE, BS_ROOF_METAL, 118, 86, 72],
        [204, 198, 190, BS_WALL_COMMERCIAL, BS_ROOF_FLAT, 108, 112, 118],
        [192, 134, 112, BS_WALL_BRICK, BS_ROOF_TILES, 142, 74, 56],
      ],
      LT: [
        [234, 216, 176, BS_WALL_HOUSE, BS_ROOF_TILES, 176, 82, 52],
        [238, 232, 218, BS_WALL_HOUSE, BS_ROOF_TILES, 168, 76, 48],
        [214, 162, 132, BS_WALL_BRICK, BS_ROOF_TILES, 152, 68, 46],
        [208, 214, 218, BS_WALL_COMMERCIAL, BS_ROOF_FLAT, 102, 108, 116],
      ],
      UA: [
        [236, 222, 188, BS_WALL_HOUSE, BS_ROOF_TILES, 164, 78, 54],
        [226, 196, 168, BS_WALL_HOUSE, BS_ROOF_METAL, 102, 118, 108],
        [206, 198, 188, BS_WALL_COMMERCIAL, BS_ROOF_FLAT, 112, 114, 118],
        [196, 136, 114, BS_WALL_BRICK, BS_ROOF_TILES, 150, 72, 52],
      ],
    };
    const pal = palettes[country] || palettes.BY;
    const pick = pal[h % pal.length];
    wallRgb = [pick[0], pick[1], pick[2]];
    wallStyle = pick[3];
    roofStyle = pick[4];
    roofRgb = [pick[5], pick[6], pick[7]];
  }
  return { wallStyle, roofStyle, wallRgb, roofRgb };
}

function addBuildingToTile(tile, ring, tags, country, seed, elevFn) {
  if (ring.length < 3) return false;
  // Deduplicate closing vertex and limit overly dense curved footprints
  const pts = [];
  for (let i = 0; i < ring.length; i++) {
    const p = ring[i];
    if (pts.length > 0 && Math.hypot(p.x - pts[pts.length - 1].x, p.z - pts[pts.length - 1].z) < 0.4) continue;
    pts.push(p);
  }
  if (pts.length > 1 && Math.hypot(pts[0].x - pts[pts.length - 1].x, pts[0].z - pts[pts.length - 1].z) < 0.4) {
    pts.pop();
  }
  if (pts.length < 3) return false;

  // Ensure capacity in tile uint16 vertex budget
  const estVerts = pts.length * 4 + pts.length + 2;
  if (tile.bPos.length / 3 + estVerts >= 64500) return false;

  // Ensure CCW winding in XZ (signedAreaXZ < 0 means clockwise in +X/+Z -> outward wall normals!)
  const area = signedAreaXZ(pts);
  if (Math.abs(area) < 12.0 || Math.abs(area) > 65000.0) return false;
  const poly = area > 0 ? [...pts].reverse() : pts;

  // Compute centroid & ground base height
  let cx = 0, cz = 0;
  let minY = Infinity;
  for (const p of poly) {
    cx += p.x;
    cz += p.z;
    const py = elevFn(p.x, p.z);
    if (py < minY) minY = py;
  }
  cx /= poly.length;
  cz /= poly.length;

  // Determine real height from OSM tags
  let hM = 0;
  if (tags.height) {
    const parsed = parseFloat(String(tags.height).replace(',', '.'));
    if (Number.isFinite(parsed) && parsed >= 2.5 && parsed <= 120) hM = parsed;
  }
  if (hM <= 0 && tags['building:levels']) {
    const lv = parseFloat(String(tags['building:levels']).replace(',', '.'));
    if (Number.isFinite(lv) && lv >= 1 && lv <= 40) hM = lv * 3.15 + 1.4;
  }
  if (hM <= 0) {
    const bType = tags.building || 'yes';
    if (bType === 'apartments') hM = 15.5 + (hashU32(seed) % 4) * 3.1;
    else if (bType === 'commercial' || bType === 'office') hM = 12.0 + (hashU32(seed) % 3) * 3.2;
    else if (bType === 'garage' || bType === 'garages' || bType === 'shed') hM = 3.2;
    else if (bType === 'church' || bType === 'cathedral') hM = 18.0;
    else if (bType === 'house' || bType === 'detached') hM = 6.8 + (hashU32(seed) % 2) * 2.5;
    else hM = 9.5 + (hashU32(seed) % 4) * 2.8;
  }

  const yBot = minY - 0.8;
  const yTop = minY + hM;
  const { wallStyle, roofStyle, wallRgb, roofRgb } = pickBuildingPalette(tags, country, seed);

  const pushBldgQuad = (qPts, style, rgb, fw, fh) => {
    const base = addQuad(tile.bPos, tile.bIdx, tile, qPts);
    if (base < 0) return;
    const uv = [[0, fh], [fw, fh], [fw, 0], [0, 0]];
    for (let k = 0; k < 4; k++) {
      tile.bA8.push(style, rgb[0], rgb[1], rgb[2]);
      tile.bA16.push(
        clamp(Math.round(uv[k][0] * 16), 0, 65535),
        clamp(Math.round(uv[k][1] * 16), 0, 65535),
        clamp(Math.round(fw * 16), 0, 65535),
        clamp(Math.round(fh * 16), 0, 65535),
      );
    }
  };

  // Extrude outer walls
  for (let i = 0; i < poly.length; i++) {
    const p0 = poly[i];
    const p1 = poly[(i + 1) % poly.length];
    const fw = Math.hypot(p1.x - p0.x, p1.z - p0.z);
    if (fw < 0.3) continue;
    pushBldgQuad(
      [
        [p0.x, yTop, p0.z],
        [p1.x, yTop, p1.z],
        [p1.x, yBot, p1.z],
        [p0.x, yBot, p0.z],
      ],
      wallStyle,
      wallRgb,
      fw,
      hM,
    );
  }

  // Fan roof (slight pitch for tiled roofs, flat for commercial/modern)
  const ridgeLift = roofStyle === BS_ROOF_TILES ? Math.min(3.4, Math.sqrt(Math.abs(area)) * 0.14) : 0.25;
  const cIdx = tile.bPos.length / 3;
  if (cIdx + poly.length + 1 < 65500) {
    tile.bPos.push(
      clampI16((cx - tile.cx) / POS_XZ_SCALE),
      clampI16((yTop + ridgeLift - tile.yBase) / POS_Y_SCALE),
      clampI16((cz - tile.cz) / POS_XZ_SCALE),
    );
    tile.bA8.push(roofStyle, roofRgb[0], roofRgb[1], roofRgb[2]);
    tile.bA16.push(64, 64, 128, 128);
    for (let i = 0; i < poly.length; i++) {
      const p = poly[i];
      tile.bPos.push(
        clampI16((p.x - tile.cx) / POS_XZ_SCALE),
        clampI16((yTop - tile.yBase) / POS_Y_SCALE),
        clampI16((p.z - tile.cz) / POS_XZ_SCALE),
      );
      tile.bA8.push(roofStyle, roofRgb[0], roofRgb[1], roofRgb[2]);
      tile.bA16.push(0, 0, 128, 128);
    }
    for (let i = 0; i < poly.length; i++) {
      const a = cIdx + 1 + i;
      const b = cIdx + 1 + ((i + 1) % poly.length);
      tile.bIdx.push(cIdx, b, a);
    }
  }
  tile.stats.buildings++;
  return true;
}

function parseLanes(tags, defLanes, oneway) {
  const n = parseInt(tags.lanes, 10);
  const total = Number.isFinite(n) && n >= 1 && n <= 10 ? n : defLanes;
  if (oneway) return { lf: total, lb: 0 };
  const lf = Math.max(1, Math.ceil(total / 2));
  const lb = Math.max(1, total - lf);
  return { lf, lb };
}

function parseSpeed(tags, defSpd) {
  if (!tags.maxspeed) return defSpd;
  const n = parseInt(String(tags.maxspeed), 10);
  return Number.isFinite(n) && n >= 10 && n <= 140 ? n : defSpd;
}

function surfaceToGm(tags, cls) {
  const s = (tags.surface || '').toLowerCase();
  if (s.includes('cobble') || s === 'sett') return GM_SETT;
  if (s.includes('paving') || s === 'paved') return GM_PAVING;
  if (s.includes('concrete')) return GM_CONCRETE;
  if (s.includes('gravel') || s.includes('compacted')) return GM_GRAVEL;
  if (cls === 12) return GM_PAVING;
  return GM_ASPHALT;
}

function processHub(hub, cacheDir, tilesMap, chunksMap, backboneData, hubIdx) {
  const cachePath = join(cacheDir, `${hub.id}.json`);
  if (!existsSync(cachePath)) {
    throw new Error(`Missing cached OSM file ${cachePath}. Run fetch-osm.mjs first.`);
  }
  const raw = JSON.parse(readFileSync(cachePath, 'utf8'));
  const elevFn = makeElevFn(hub);

  const nodeCoords = new Map();
  const ways = [];
  const poiNodes = [];

  for (const el of raw.elements) {
    if (el.type === 'node') {
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      nodeCoords.set(el.id, { x: w.x, z: w.z, y: elevFn(w.x, w.z), lat: el.lat, lon: el.lon });
      if (el.tags) poiNodes.push({ id: el.id, x: w.x, z: w.z, y: elevFn(w.x, w.z), tags: el.tags });
    } else if (el.type === 'way') {
      ways.push(el);
    }
  }

  const getTile = (ix, iz) => {
    const key = `${ix}_${iz}`;
    let t = tilesMap.get(key);
    if (!t) {
      t = createTileAcc(ix, iz, hub, elevFn);
      t.country = hub.country;
      tilesMap.set(key, t);
    }
    return t;
  };

  // Compute hub bounding box in tile indices so stray long OSM ways don't spawn orphan distant tiles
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

  // Ensure full rectangular tile coverage for the hub bbox
  for (let iz = minIz; iz <= maxIz; iz++) {
    for (let ix = minIx; ix <= maxIx; ix++) {
      getTile(ix, iz);
    }
  }

  // Pass 1: Landuse & Water cover rasterization
  for (const w of ways) {
    const tags = w.tags || {};
    const pts = [];
    for (const nid of w.nodes || []) {
      const p = nodeCoords.get(nid);
      if (p) pts.push(p);
    }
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
        if (p.x < lx0) lx0 = p.x;
        if (p.x > lx1) lx1 = p.x;
        if (p.z < lz0) lz0 = p.z;
        if (p.z > lz1) lz1 = p.z;
      }
      const tx0 = Math.max(minIx, tileIndex(lx0));
      const tx1 = Math.min(maxIx, tileIndex(lx1));
      const tz0 = Math.max(minIz, tileIndex(lz0));
      const tz1 = Math.min(maxIz, tileIndex(lz1));
      for (let iz = tz0; iz <= tz1; iz++) {
        for (let ix = tx0; ix <= tx1; ix++) {
          const t = getTile(ix, iz);
          rasterizeCoverPoly(t, pts, covClass);
          if (covClass === COVER_WATER) t.stats.waterPolys++;
        }
      }
    } else if (tags.waterway === 'river' || tags.waterway === 'canal') {
      const halfW = tags.waterway === 'river' ? 28.0 : 12.0;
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

  // Pass 2: Roads (baked tile geometry + playable 4 km road network chunks + Tier-1 backbone)
  const osmNodeToChunkNode = new Map(); // `${cx}_${cz}:${osmId}` -> localNodeId
  const getChunk = (cx, cz) => {
    const key = `${cx}_${cz}`;
    let ch = chunksMap.get(key);
    if (!ch) {
      ch = {
        cx,
        cz,
        country: hub.country,
        nextNodeId: (hubIdx + 1) * 200000,
        nextEdgeId: (hubIdx + 1) * 400000,
        nodes: new Map(),
        edges: [],
      };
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
    const pts = [];
    const nids = [];
    for (const nid of w.nodes || []) {
      const p = nodeCoords.get(nid);
      if (p) {
        pts.push(p);
        nids.push(nid);
      }
    }
    if (pts.length < 2) continue;

    const oneway = tags.oneway === 'yes' || tags.oneway === '1' || hw === 'motorway' || hw === 'motorway_link';
    const { lf, lb } = parseLanes(tags, spec.lanes, oneway);
    const speed = parseSpeed(tags, spec.speed);
    const roadW = Math.max(3.2, (lf + lb) * spec.lw);
    const halfW = roadW * 0.5;
    const gm = hw === 'pedestrian' ? GM_PAVING : surfaceToGm(tags, spec.cls);
    const isBridge = tags.bridge === 'yes' || tags.bridge === 'viaduct';
    const yLift = isBridge ? 1.4 : 0.05 + Math.max(0, (14 - spec.cls) * 0.004);
    const hasSidewalk = spec.cls >= 4 && spec.cls <= 11;
    const hasCenterMark = spec.cls <= 8 && roadW >= 5.6;

    // Bake into 500 m tiles
    for (let s = 0; s + 1 < pts.length; s++) {
      const a = pts[s], b = pts[s + 1];
      const segLen = Math.hypot(b.x - a.x, b.z - a.z);
      const subs = Math.max(1, Math.ceil(segLen / 35.0));
      for (let k = 0; k < subs; k++) {
        const t0 = k / subs, t1 = (k + 1) / subs;
        const p0 = { x: a.x + (b.x - a.x) * t0, y: a.y + (b.y - a.y) * t0, z: a.z + (b.z - a.z) * t0 };
        const p1 = { x: a.x + (b.x - a.x) * t1, y: a.y + (b.y - a.y) * t1, z: a.z + (b.z - a.z) * t1 };
        const mx = (p0.x + p1.x) * 0.5;
        const mz = (p0.z + p1.z) * 0.5;
        const ix = tileIndex(mx);
        const iz = tileIndex(mz);
        if (!inHubTiles(ix, iz)) continue;
        const tile = getTile(ix, iz);
        addRibbonSegment(tile, p0, p1, halfW, yLift, gm, false);
        if (hasSidewalk) {
          addOffsetStrip(tile, p0, p1, halfW, halfW + 0.22, yLift + 0.07, GM_KERB, false);
          addOffsetStrip(tile, p0, p1, -(halfW + 0.22), -halfW, yLift + 0.07, GM_KERB, false);
          addOffsetStrip(tile, p0, p1, halfW + 0.22, halfW + 2.0, yLift + 0.09, GM_SIDEWALK, false);
          addOffsetStrip(tile, p0, p1, -(halfW + 2.0), -(halfW + 0.22), yLift + 0.09, GM_SIDEWALK, false);
        }
        if (hasCenterMark) {
          if (lf + lb >= 4) {
            addOffsetStrip(tile, p0, p1, 0.06, 0.20, yLift + 0.025, GM_PAINT_WHITE, true);
            addOffsetStrip(tile, p0, p1, -0.20, -0.06, yLift + 0.025, GM_PAINT_WHITE, true);
          } else if (k % 2 === 0) {
            addRibbonSegment(tile, p0, p1, 0.075, yLift + 0.025, GM_PAINT_WHITE, true);
          }
          if (spec.cls <= 4) {
            addOffsetStrip(tile, p0, p1, halfW - 0.26, halfW - 0.12, yLift + 0.025, GM_PAINT_WHITE, true);
            addOffsetStrip(tile, p0, p1, -(halfW - 0.12), -(halfW - 0.26), yLift + 0.025, GM_PAINT_WHITE, true);
          }
        }
        if (isBridge) {
          addStructStrip(tile, p0, p1, halfW + 0.15, halfW + 0.55, yLift + 0.45, [156, 162, 170]);
          addStructStrip(tile, p0, p1, -(halfW + 0.55), -(halfW + 0.15), yLift + 0.45, [156, 162, 170]);
        }
        tile.stats.roadSegs++;
      }
    }

    // Add to playable 4 km road network chunks (excluding pedestrian ways)
    if (hw !== 'pedestrian' && spec.cls <= 13) {
      const mid = pts[Math.floor(pts.length / 2)];
      const cx = chunkIndex(mid.x);
      const cz = chunkIndex(mid.z);
      const ch = getChunk(cx, cz);
      const ensureChunkNode = (idx) => {
        const oid = nids[idx];
        const ckKey = `${cx}_${cz}:${oid}`;
        let nid = osmNodeToChunkNode.get(ckKey);
        if (nid === undefined) {
          nid = ch.nextNodeId++;
          osmNodeToChunkNode.set(ckKey, nid);
          ch.nodes.set(nid, {
            x: Math.round(pts[idx].x * 100) / 100,
            y: Math.round(pts[idx].y * 100) / 100,
            z: Math.round(pts[idx].z * 100) / 100,
            t: 0,
            arms: [],
            sc: -1,
            o: oid,
          });
        }
        return nid;
      };
      const na = ensureChunkNode(0);
      const nb = ensureChunkNode(pts.length - 1);
      if (na !== nb) {
        const eid = ch.nextEdgeId++;
        const flatP = [];
        for (const p of pts) {
          flatP.push(
            Math.round(p.x * 100) / 100,
            Math.round((p.y + yLift) * 100) / 100,
            Math.round(p.z * 100) / 100,
          );
        }
        const edgeName = toAscii(tags['name:en'] || tags['int_name'] || tags.name || '');
        const edgeRef = toAscii(tags.ref || '');
        let eFlags = spec.flags;
        if (isBridge) eFlags |= 1;
        if (tags.tunnel === 'yes') eFlags |= 2;
        if (tags.junction === 'roundabout') eFlags |= 4;
        ch.edges.push([
          eid,
          {
            a: na,
            b: nb,
            c: spec.cls,
            n: edgeName,
            r: edgeRef,
            p: flatP,
            lf,
            lb,
            lw: spec.lw,
            w: Math.round(roadW * 100) / 100,
            mf: speed,
            mb: lb > 0 ? speed : 0,
            f: eFlags,
            s: gm === GM_SETT ? 3 : gm === GM_PAVING ? 2 : gm === GM_CONCRETE ? 1 : 0,
            sl: hasSidewalk ? 1.8 : 0,
            sr: hasSidewalk ? 1.8 : 0,
            o: w.id,
          },
        ]);
        const nodeA = ch.nodes.get(na);
        const nodeB = ch.nodes.get(nb);
        nodeA.arms.push({ e: eid, r: 0, g: -1, sl: 2.0 });
        nodeB.arms.push({ e: eid, r: 0, g: -1, sl: 2.0 });
      }
    }

    // Add Tier-1 highway classes (motorway..secondary_link, CLS <= 7) to backbone routes.json
    if (spec.cls <= 7) {
      const getBbNode = (idx) => {
        const oid = nids[idx];
        let id = osmNodeToBbNode.get(oid);
        if (id === undefined) {
          id = nextBbNode++;
          osmNodeToBbNode.set(oid, id);
          backboneData.nodes.push({
            id,
            x: Math.round(pts[idx].x * 100) / 100,
            z: Math.round(pts[idx].z * 100) / 100,
          });
        }
        return id;
      };
      for (let s = 0; s + 1 < pts.length; s++) {
        const a = getBbNode(s);
        const b = getBbNode(s + 1);
        if (a === b) continue;
        const len = Math.max(0.5, Math.hypot(pts[s + 1].x - pts[s].x, pts[s + 1].z - pts[s].z));
        backboneData.edges.push({
          id: backboneData.edges.length,
          a,
          b,
          c: spec.cls,
          lf,
          lb,
          mf: speed,
          mb: lb > 0 ? speed : 0,
          len: Math.round(len * 100) / 100,
        });
      }
    }
  }

  // Pass 3: Railways & Trams
  for (const w of ways) {
    const tags = w.tags || {};
    if (!tags.railway || !['rail', 'tram', 'light_rail'].includes(tags.railway)) continue;
    const pts = [];
    for (const nid of w.nodes || []) {
      const p = nodeCoords.get(nid);
      if (p) pts.push(p);
    }
    if (pts.length < 2) continue;
    for (let s = 0; s + 1 < pts.length; s++) {
      const a = pts[s], b = pts[s + 1];
      const segLen = Math.hypot(b.x - a.x, b.z - a.z);
      const subs = Math.max(1, Math.ceil(segLen / 40.0));
      for (let k = 0; k < subs; k++) {
        const t0 = k / subs, t1 = (k + 1) / subs;
        const p0 = { x: a.x + (b.x - a.x) * t0, y: a.y + (b.y - a.y) * t0, z: a.z + (b.z - a.z) * t0 };
        const p1 = { x: a.x + (b.x - a.x) * t1, y: a.y + (b.y - a.y) * t1, z: a.z + (b.z - a.z) * t1 };
        const ix = tileIndex((p0.x + p1.x) * 0.5);
        const iz = tileIndex((p0.z + p1.z) * 0.5);
        if (!inHubTiles(ix, iz)) continue;
        const tile = getTile(ix, iz);
        addRibbonSegment(tile, p0, p1, 1.9, 0.04, GM_RAIL_BALLAST, false);
        // Russian/Belarusian 1520 mm broad gauge rails (0.76 m half-gauge)
        addStructStrip(tile, p0, p1, 0.72, 0.80, 0.14, [112, 118, 124]);
        addStructStrip(tile, p0, p1, -0.80, -0.72, 0.14, [112, 118, 124]);
        tile.stats.railSegs++;
      }
    }
  }

  // Pass 4: Real OSM Buildings
  for (const w of ways) {
    const tags = w.tags || {};
    if (!tags.building) continue;
    const pts = [];
    for (const nid of w.nodes || []) {
      const p = nodeCoords.get(nid);
      if (p) pts.push(p);
    }
    if (pts.length < 3) continue;
    let cx = 0, cz = 0;
    for (const p of pts) { cx += p.x; cz += p.z; }
    cx /= pts.length;
    cz /= pts.length;
    const ix = tileIndex(cx);
    const iz = tileIndex(cz);
    if (!inHubTiles(ix, iz)) continue;
    const tile = getTile(ix, iz);
    addBuildingToTile(tile, pts, tags, hub.country, w.id, elevFn);
  }

  // Pass 5: Real OSM Trees, Bus Stops, Street Lamps, and Border/City Signs
  for (const n of poiNodes) {
    const ix = tileIndex(n.x), iz = tileIndex(n.z);
    if (!inHubTiles(ix, iz)) continue;
    const tile = getTile(ix, iz);
    if (n.tags.natural === 'tree') {
      if (tile.trees.length < 350) {
        const hM = 7.5 + (hashU32(n.id) % 55) * 0.12;
        const kind = hashU32(n.id ^ 0x9e37) % 3;
        tile.trees.push({ x: n.x, z: n.z, h: hM, kind });
      }
    } else if (n.tags.highway === 'bus_stop' && tile.objects.length < 180) {
      tile.objects.push({
        k: 'bus_stop',
        x: Math.round(n.x * 100) / 100,
        y: Math.round(n.y * 100) / 100,
        z: Math.round(n.z * 100) / 100,
        yaw: 0,
        p: toAscii(n.tags['name:en'] || n.tags.name || 'Transit Stop'),
      });
    } else if (n.tags.highway === 'street_lamp' && tile.objects.length < 180) {
      tile.objects.push({
        k: 'lamp',
        x: Math.round(n.x * 100) / 100,
        y: Math.round(n.y * 100) / 100,
        z: Math.round(n.z * 100) / 100,
        yaw: 0,
        p: '',
      });
    } else if (n.tags.barrier === 'border_control' || n.tags.barrier === 'toll_booth') {
      tile.signs.push({
        x: Math.round(n.x * 100) / 100,
        y: Math.round(n.y * 100) / 100,
        z: Math.round(n.z * 100) / 100,
        yaw: 0,
        s: ['250', '310:Border Control'],
        h: 2.3,
        big: 1,
      });
    }
  }

  // Add city-entry signs at hub spawn landmarks
  for (const sp of hub.spawns) {
    const p = lccEurasiaLatLonToWorld(sp.lat, sp.lon);
    const ix = tileIndex(p.x), iz = tileIndex(p.z);
    if (!inHubTiles(ix, iz)) continue;
    const tile = getTile(ix, iz);
    tile.signs.push({
      x: Math.round((p.x + 6.0) * 100) / 100,
      y: Math.round(elevFn(p.x + 6.0, p.z) * 100) / 100,
      z: Math.round(p.z * 100) / 100,
      yaw: sp.yaw,
      s: [`310:${toAscii(sp.name)}`],
      h: 2.3,
      big: 1,
    });
  }
}

function finalizeAndWriteTile(tile, rawTilesDir) {
  // Depress terrain slightly under water cells for realistic river channels
  const hgt = new Uint16Array(TERRAIN_N * TERRAIN_N);
  const step = TILE_SIZE / (TERRAIN_N - 1);
  for (let j = 0; j < TERRAIN_N; j++) {
    for (let i = 0; i < TERRAIN_N; i++) {
      const k = j * TERRAIN_N + i;
      let y = tile.rawH[k];
      const ci = clamp(Math.floor(((i * step) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
      const cj = clamp(Math.floor(((j * step) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
      if (tile.cov[cj * COVER_N + ci] === COVER_WATER) {
        y -= 1.8;
      }
      hgt[k] = clamp(Math.round((y - tile.terrainMin) / TERRAIN_SCALE), 0, 65535);
    }
  }

  const sections = [
    ['hgt', makeTypedBuf('u16', hgt)],
    ['cov', makeTypedBuf('u8', tile.cov)],
  ];
  if (tile.gPos.length > 0 && tile.gIdx.length > 0) {
    sections.push(['ground_pos', makeTypedBuf('i16', tile.gPos)]);
    sections.push(['ground_idx', makeTypedBuf('u16', tile.gIdx)]);
    sections.push(['ground_a8', makeTypedBuf('u8', tile.gMat)]);
  }
  if (tile.mPos.length > 0 && tile.mIdx.length > 0) {
    sections.push(['mark_pos', makeTypedBuf('i16', tile.mPos)]);
    sections.push(['mark_idx', makeTypedBuf('u16', tile.mIdx)]);
    sections.push(['mark_a8', makeTypedBuf('u8', tile.mMat)]);
  }
  if (tile.sPos.length > 0 && tile.sIdx.length > 0) {
    sections.push(['struct_pos', makeTypedBuf('i16', tile.sPos)]);
    sections.push(['struct_idx', makeTypedBuf('u16', tile.sIdx)]);
    sections.push(['struct_a8', makeTypedBuf('u8', tile.sCol)]);
  }
  if (tile.bPos.length > 0 && tile.bIdx.length > 0) {
    sections.push(['bldg_pos', makeTypedBuf('i16', tile.bPos)]);
    sections.push(['bldg_idx', makeTypedBuf('u16', tile.bIdx)]);
    sections.push(['bldg_a8', makeTypedBuf('u8', tile.bA8)]);
    sections.push(['bldg_a16', makeTypedBuf('u16', tile.bA16)]);
  }
  if (tile.trees.length > 0) {
    const xz = [];
    const hk = [];
    for (const tr of tile.trees) {
      xz.push(clampI16((tr.x - tile.cx) / TREE_SCALE));
      xz.push(clampI16((tr.z - tile.cz) / TREE_SCALE));
    }
    // Planar layout required by src/world/tilefmt.cpp: all heights first, then all kinds!
    for (const tr of tile.trees) {
      hk.push(clamp(Math.round(tr.h / TREE_HEIGHT_SCALE), 10, 200));
    }
    for (const tr of tile.trees) {
      hk.push(tr.kind & 0xff);
    }
    sections.push(['treeXZ', makeTypedBuf('i16', xz)]);
    sections.push(['treeHK', makeTypedBuf('u8', hk)]);
  }

  const header = {
    v: 2,
    ix: tile.ix,
    iz: tile.iz,
    cx: tile.cx,
    cz: tile.cz,
    yBase: tile.yBase,
    size: TILE_SIZE,
    terrainN: TERRAIN_N,
    terrainMin: tile.terrainMin,
    terrainScale: TERRAIN_SCALE,
    coverN: COVER_N,
    signs: tile.signs,
    objects: tile.objects,
    clr: 1,
  };

  const fsbBuf = packFsb1Tile(header, sections);
  writeFileSync(join(rawTilesDir, `${tile.ix}_${tile.iz}.fsb`), fsbBuf);
  return fsbBuf.length;
}

function main() {
  const args = process.argv.slice(2);
  let outDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/world-by-ua';
  let cacheDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/_osm_cache_by_ua';
  for (let i = 0; i < args.length; i++) {
    if (args[i] === '--out' && i + 1 < args.length) outDir = args[++i];
    else if (args[i] === '--cache' && i + 1 < args.length) cacheDir = args[++i];
  }
  outDir = resolve(outDir);
  cacheDir = resolve(cacheDir);
  const rawTilesDir = join(outDir, '_raw_tiles');
  const mapStubPath = join(outDir, '_hub_map.json');
  const routesPath = join(outDir, '_backbone_routes.json');

  // Clean previous outputs (preserving osm_cache)
  rmSync(rawTilesDir, { recursive: true, force: true });
  rmSync(join(outDir, 'm'), { recursive: true, force: true });
  rmSync(join(outDir, 'world.json'), { force: true });
  rmSync(join(outDir, 'backbone.bbn'), { force: true });
  mkdirSync(rawTilesDir, { recursive: true });

  const tilesMap = new Map();
  const chunksMap = new Map();
  const backboneData = { nodes: [], edges: [] };

  console.log(`[BUILD] Processing ${HUBS.length} real-OSM hubs on lcc_eurasia...`);
  for (let i = 0; i < HUBS.length; i++) {
    const hub = HUBS[i];
    const t0 = Date.now();
    processHub(hub, cacheDir, tilesMap, chunksMap, backboneData, i);
    console.log(`  - ${hub.id} (${hub.country}) processed in ${((Date.now() - t0) / 1000).toFixed(2)}s`);
  }

  // Write 500 m .fsb tiles & track macro-cell -> ISO-2 country
  const cellCountries = {};
  let totalRawBytes = 0;
  let totalRoadSegs = 0;
  let totalRailSegs = 0;
  let totalBuildings = 0;
  let totalTrees = 0;

  for (const tile of tilesMap.values()) {
    totalRawBytes += finalizeAndWriteTile(tile, rawTilesDir);
    const mx = Math.floor(tile.ix / MACRO_TILES);
    const mz = Math.floor(tile.iz / MACRO_TILES);
    cellCountries[`${mx}_${mz}`] = tile.country;
    totalRoadSegs += tile.stats.roadSegs;
    totalRailSegs += tile.stats.railSegs;
    totalBuildings += tile.stats.buildings;
    totalTrees += tile.trees.length;
  }

  console.log(
    `[TILES] Wrote ${tilesMap.size} real-OSM 500 m .fsb tiles (${(totalRawBytes / (1024 * 1024)).toFixed(2)} MB raw): ` +
      `${totalRoadSegs} road segs, ${totalRailSegs} rail segs, ${totalBuildings} buildings, ${totalTrees} trees`,
  );

  // Build map stub JSON with projected spawns & majorPlaces
  const allSpawns = [];
  const allPlaces = [];
  for (const hub of HUBS) {
    for (const sp of hub.spawns) {
      const p = lccEurasiaLatLonToWorld(sp.lat, sp.lon);
      allSpawns.push({
        name: toAscii(sp.name),
        x: Math.round(p.x * 100) / 100,
        z: Math.round(p.z * 100) / 100,
        yaw: sp.yaw,
        kind: sp.kind || 'street',
      });
    }
    for (const pl of hub.places) {
      const p = lccEurasiaLatLonToWorld(pl.lat, pl.lon);
      allPlaces.push({
        name: toAscii(pl.name),
        x: Math.round(p.x * 100) / 100,
        z: Math.round(p.z * 100) / 100,
        kind: pl.kind || 'city',
      });
    }
  }
  writeFileSync(mapStubPath, JSON.stringify({ places: allPlaces, spawns: allSpawns }, null, 2));

  // Pack macro-cells via official tools/germany/pack-macro-cell.mjs
  const shardBaseUrl = 'https://huggingface.co/datasets/drivesim/world-by-ua/resolve/main/';
  execFileSync(
    process.execPath,
    [
      PACK_MACRO_SCRIPT,
      '--in', rawTilesDir,
      '--out', outDir,
      '--map', mapStubPath,
      '--name', 'Belarus, Baltics & Ukraine (world-by-ua)',
      '--projection', 'lcc_eurasia',
      '--default-country', 'BY',
      '--country', 'BY',
      '--shard', 'world-by-ua',
      '--shard-base-url', shardBaseUrl,
      '--base-url', shardBaseUrl,
      '--backbone', 'backbone.bbn',
    ],
    { stdio: 'inherit' },
  );

  // Stamp exact per-cell ISO-2 country tags (BY, LT, UA) into world.json
  const worldJsonPath = join(outDir, 'world.json');
  const worldManifest = JSON.parse(readFileSync(worldJsonPath, 'utf8'));
  worldManifest.countries = Object.fromEntries(
    Object.entries(cellCountries).sort(([a], [b]) => a.localeCompare(b)),
  );
  writeFileSync(worldJsonPath, `${JSON.stringify(worldManifest, null, 2)}\n`);

  // Write playable 4 km road network chunks under each macro-cell's m/<mx>_<mz>/w/<cx>_<cz>.json.gz
  let chunkCount = 0;
  let chunkEdges = 0;
  let chunkNodes = 0;
  for (const ch of chunksMap.values()) {
    if (ch.edges.length === 0) continue;
    const mx = Math.floor(ch.cx / 4);
    const mz = Math.floor(ch.cz / 4);
    const cellKey = `${mx}_${mz}`;
    if (!cellCountries[cellKey]) continue;
    const wDir = join(outDir, 'm', cellKey, 'w');
    mkdirSync(wDir, { recursive: true });
    const chunkObj = {
      v: 2,
      nodes: [...ch.nodes.entries()],
      edges: ch.edges,
      signals: [],
    };
    const gz = gzipSync(Buffer.from(JSON.stringify(chunkObj)), { level: 9 });
    writeFileSync(join(wDir, `${ch.cx}_${ch.cz}.json.gz`), gz);
    chunkCount++;
    chunkNodes += ch.nodes.size;
    chunkEdges += ch.edges.length;
  }
  console.log(`[CHUNKS] Wrote ${chunkCount} playable 4 km road chunks (${chunkNodes} nodes, ${chunkEdges} edges)`);

  // Build Tier-1 highway backbone.bbn via official tools/germany/build-backbone.mjs
  writeFileSync(routesPath, JSON.stringify(backboneData));
  execFileSync(
    process.execPath,
    [
      BUILD_BACKBONE_SCRIPT,
      '--in', routesPath,
      '--out', join(outDir, 'backbone.bbn'),
      '--max-class', '7',
      '--portal-snap', '18',
    ],
    { stdio: 'inherit' },
  );

  // Clean temporary staging files inside outDir (keep osm_cache for reproducible rebuilds)
  rmSync(rawTilesDir, { recursive: true, force: true });
  rmSync(mapStubPath, { force: true });
  rmSync(routesPath, { force: true });

  // Print per-cell country summary
  const byCountry = {};
  for (const [ck, cc] of Object.entries(worldManifest.countries)) {
    (byCountry[cc] ??= []).push(ck);
  }
  console.log('[SUMMARY] Macro-cells by ISO-2 country:');
  for (const [cc, list] of Object.entries(byCountry).sort()) {
    console.log(`  ${cc}: ${list.length} cell(s) -> ${list.join(', ')}`);
  }
}

main();
