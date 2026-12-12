#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build DriveSim 3.0.0 engine-native 500 m `.fsb` binary tiles, 4 km road network chunks
 * (`w/<cx>_<cz>.json.gz`), regional `routes.json.gz`, and `map.json` from real OpenStreetMap
 * Overpass extracts across Ural & Western Siberia (`drivesim/world-ru-ural-siberia`),
 * projected seamlessly via `lcc_eurasia` (`tools/germany/projection.mjs`) and strictly
 * bounded to lon <= EURASIA_EAST_LIMIT_LON (82.5 deg E, excluding Novosibirsk city).
 */

import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { gzipSync } from 'node:zlib';
import {
  EURASIA_EAST_LIMIT_LON,
  GRID_OFFSET,
  MACRO_SIZE,
  MACRO_TILES,
  TILE_SIZE,
  lccEurasiaLatLonToWorld,
  lccEurasiaWorldToLatLon,
  macroIndex,
  macroOfLatLon,
} from '../../germany/projection.mjs';
import { DEFAULT_CACHE_DIR, HUBS, assertWestOfNovosibirsk } from './fetch-osm.mjs';

const POS_XZ_SCALE = 0.02;
const POS_Y_SCALE = 0.01;
const UV_SCALE = 0.02;
const TERRAIN_N = 101;
const TERRAIN_SCALE = 0.04;
const COVER_N = 250;
const CHUNK_SIZE = 4000;
const MACRO_CHUNKS = 4;

// GroundMat enum matching src/world/tilefmt.h
const GM_ASPHALT = 0;
const GM_CONCRETE = 1;
const GM_GRAVEL = 4;
const GM_SIDEWALK = 7;
const GM_RAIL_BALLAST = 11;
const GM_PAINT_WHITE = 20;
const GM_PAINT_YELLOW = 21;

// Cover enum matching src/world/cover.h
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
const COVER_ASPHALT = 15;
const COVER_WATER = 17;

// BuildingStyle enum matching src/world/tilefmt.h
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

const ROAD_CLASS_META = {
  motorway: { cls: 0, lanes: 4, lw: 3.75, speed: 110, mat: GM_ASPHALT, mark: true, sw: 0.0 },
  motorway_link: { cls: 1, lanes: 2, lw: 3.5, speed: 60, mat: GM_ASPHALT, mark: true, sw: 0.0 },
  trunk: { cls: 2, lanes: 4, lw: 3.6, speed: 90, mat: GM_ASPHALT, mark: true, sw: 1.4 },
  trunk_link: { cls: 3, lanes: 2, lw: 3.4, speed: 60, mat: GM_ASPHALT, mark: true, sw: 0.0 },
  primary: { cls: 4, lanes: 4, lw: 3.4, speed: 60, mat: GM_ASPHALT, mark: true, sw: 2.0 },
  primary_link: { cls: 5, lanes: 2, lw: 3.3, speed: 50, mat: GM_ASPHALT, mark: true, sw: 1.5 },
  secondary: { cls: 6, lanes: 2, lw: 3.3, speed: 60, mat: GM_ASPHALT, mark: true, sw: 1.8 },
  secondary_link: { cls: 7, lanes: 2, lw: 3.2, speed: 50, mat: GM_ASPHALT, mark: true, sw: 1.4 },
  tertiary: { cls: 8, lanes: 2, lw: 3.1, speed: 50, mat: GM_ASPHALT, mark: true, sw: 1.6 },
  tertiary_link: { cls: 9, lanes: 1, lw: 3.1, speed: 40, mat: GM_ASPHALT, mark: false, sw: 1.2 },
  unclassified: { cls: 10, lanes: 2, lw: 2.9, speed: 50, mat: GM_ASPHALT, mark: false, sw: 1.0 },
  residential: { cls: 11, lanes: 2, lw: 2.8, speed: 40, mat: GM_ASPHALT, mark: false, sw: 1.4 },
  living_street: { cls: 12, lanes: 1, lw: 3.6, speed: 20, mat: GM_CONCRETE, mark: false, sw: 0.0 },
  service: { cls: 13, lanes: 1, lw: 3.2, speed: 20, mat: GM_GRAVEL, mark: false, sw: 0.0 },
};

// Pure-ASCII transliteration map from Cyrillic Unicode codepoints (zero literal Cyrillic in source!)
const CYR_MAP = {
  0x0410: 'A', 0x0411: 'B', 0x0412: 'V', 0x0413: 'G', 0x0414: 'D', 0x0415: 'E', 0x0401: 'Yo',
  0x0416: 'Zh', 0x0417: 'Z', 0x0418: 'I', 0x0419: 'Y', 0x041a: 'K', 0x041b: 'L', 0x041c: 'M',
  0x041d: 'N', 0x041e: 'O', 0x041f: 'P', 0x0420: 'R', 0x0421: 'S', 0x0422: 'T', 0x0423: 'U',
  0x0424: 'F', 0x0425: 'Kh', 0x0426: 'Ts', 0x0427: 'Ch', 0x0428: 'Sh', 0x0429: 'Shch',
  0x042a: '', 0x042b: 'Y', 0x042c: '', 0x042d: 'E', 0x042e: 'Yu', 0x042f: 'Ya',
  0x0430: 'a', 0x0431: 'b', 0x0432: 'v', 0x0433: 'g', 0x0434: 'd', 0x0435: 'e', 0x0451: 'yo',
  0x0436: 'zh', 0x0437: 'z', 0x0438: 'i', 0x0439: 'y', 0x043a: 'k', 0x043b: 'l', 0x043c: 'm',
  0x043d: 'n', 0x043e: 'o', 0x043f: 'p', 0x0440: 'r', 0x0441: 's', 0x0442: 't', 0x0443: 'u',
  0x0444: 'f', 0x0445: 'kh', 0x0446: 'ts', 0x0447: 'ch', 0x0448: 'sh', 0x0449: 'shch',
  0x044a: '', 0x044b: 'y', 0x044c: '', 0x044d: 'e', 0x044e: 'yu', 0x044f: 'ya',
};

function toAsciiLabel(raw) {
  if (!raw || typeof raw !== 'string') return '';
  let out = '';
  for (let i = 0; i < raw.length; i++) {
    const cp = raw.charCodeAt(i);
    if (cp in CYR_MAP) out += CYR_MAP[cp];
    else if (cp >= 32 && cp <= 126) out += raw[i];
    else if (cp === 0x00ab || cp === 0x00bb) out += '"';
    else if (cp === 0x2013 || cp === 0x2014) out += '-';
    else if (cp === 0x2116) out += 'No.';
  }
  return out.replace(/\s+/g, ' ').trim();
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function hash01(x, z, seed = 1) {
  let h = (Math.imul(Math.floor(x * 13.7), 374761393) ^ Math.imul(Math.floor(z * 17.3), 668265263) ^ Math.imul(seed, 2246822519)) >>> 0;
  h = Math.imul(h ^ (h >>> 13), 1274126177) >>> 0;
  h ^= h >>> 16;
  return (h >>> 0) / 4294967296.0;
}

function smoothNoise(x, z, cell, seed) {
  const fx = x / cell;
  const fz = z / cell;
  const ix = Math.floor(fx);
  const iz = Math.floor(fz);
  const tx = fx - ix;
  const tz = fz - iz;
  const sx = tx * tx * (3 - 2 * tx);
  const sz = tz * tz * (3 - 2 * tz);
  const lat = (i, j) => {
    let h = (Math.imul(i, 374761393) + Math.imul(j, 668265263) + Math.imul(seed, 2246822519)) >>> 0;
    h = Math.imul(h ^ (h >>> 13), 1274126177) >>> 0;
    h ^= h >>> 16;
    return ((h & 0xffffff) / 0x7fffff) - 1.0;
  };
  const a = lat(ix, iz);
  const b = lat(ix + 1, iz);
  const c = lat(ix, iz + 1);
  const d = lat(ix + 1, iz + 1);
  return a + (b - a) * sx + (c - a) * sz + (a - b - c + d) * sx * sz;
}

function tileIdxOf(v) {
  return Math.floor((v + GRID_OFFSET) / TILE_SIZE);
}

function tileCenterOf(i) {
  return i * TILE_SIZE - GRID_OFFSET + TILE_SIZE * 0.5;
}

function chunkIdxOf(v) {
  return Math.floor((v + GRID_OFFSET) / CHUNK_SIZE);
}

function macroFloorDiv(v, d) {
  return Math.floor(v / d);
}

/** Simple Mesh accumulator matching DriveSim's i16/u8/i16 FSB1 sections. */
class TileMeshAcc {
  constructor(n8, n16 = 0) {
    this.n8 = n8;
    this.n16 = n16;
    this.pos = [];
    this.a8 = [];
    this.a16 = [];
    this.idx = [];
  }
  vert(x, y, z, cx, cz, yBase, bytes8, shorts16 = null) {
    const vi = this.pos.length / 3;
    const qx = clamp(Math.round((x - cx) / POS_XZ_SCALE), -32767, 32767);
    const qy = clamp(Math.round((y - yBase) / POS_Y_SCALE), -32767, 32767);
    const qz = clamp(Math.round((z - cz) / POS_XZ_SCALE), -32767, 32767);
    this.pos.push(qx, qy, qz);
    for (let k = 0; k < this.n8; k++) this.a8.push(clamp(Math.round(bytes8[k] ?? 0), 0, 255));
    for (let k = 0; k < this.n16; k++) {
      this.a16.push(clamp(Math.round((shorts16?.[k] ?? 0) / UV_SCALE), -32767, 32767));
    }
    return vi;
  }
  tri(a, b, c) {
    this.idx.push(a, b, c);
  }
  quad(a, b, c, d) {
    this.idx.push(a, b, c, a, c, d);
  }
}

/** Pack an FSB1 binary tile buffer matching src/world/tilefmt.cpp byte-for-byte. */
function packFsbTile(headerBase, sectionPairs) {
  const secInfos = {};
  const secBuffers = [];
  let off = 0;
  for (const [name, type, typedArr] of sectionPairs) {
    if (!typedArr || typedArr.length === 0) continue;
    off = (off + 3) & ~3;
    secInfos[name] = { off, n: typedArr.length, t: type };
    const buf = Buffer.from(typedArr.buffer, typedArr.byteOffset, typedArr.byteLength);
    secBuffers.push({ off, buf });
    off += buf.length;
  }
  const payloadLen = (off + 3) & ~3;
  const headerObj = { ...headerBase, sections: secInfos };
  let jsonStr = JSON.stringify(headerObj);
  const pad = (4 - (Buffer.byteLength(jsonStr, 'utf8') & 3)) & 3;
  if (pad > 0) jsonStr += ' '.repeat(pad);
  const jsonBuf = Buffer.from(jsonStr, 'utf8');
  const out = Buffer.alloc(8 + jsonBuf.length + payloadLen, 0);
  out.write('FSB1', 0, 4, 'ascii');
  out.writeUInt32LE(jsonBuf.length, 4);
  jsonBuf.copy(out, 8);
  const base = 8 + jsonBuf.length;
  for (const s of secBuffers) s.buf.copy(out, base + s.off);
  return out;
}

function pointInPoly(px, pz, pts) {
  let inside = false;
  for (let i = 0, j = pts.length - 1; i < pts.length; j = i++) {
    const xi = pts[i][0];
    const zi = pts[i][1];
    const xj = pts[j][0];
    const zj = pts[j][1];
    const inter = (zi > pz) !== (zj > pz) && px < ((xj - xi) * (pz - zi)) / (zj - zi + 1e-12) + xi;
    if (inter) inside = !inside;
  }
  return inside;
}

function polyArea(pts) {
  let a = 0;
  for (let i = 0; i < pts.length; i++) {
    const j = (i + 1) % pts.length;
    a += pts[i][0] * pts[j][1] - pts[j][0] * pts[i][1];
  }
  return a * 0.5;
}

/** Simple ear-clipping triangulation for arbitrary simple 2D polygons (CCW). */
function triangulateSimplePoly(pts) {
  const n = pts.length;
  if (n < 3) return [];
  if (n === 3) return [0, 1, 2];
  const idx = [];
  for (let i = 0; i < n; i++) idx.push(i);
  const out = [];
  let guard = 0;
  const cross2 = (a, b, c) => (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
  const ptInTri = (p, a, b, c) => {
    const c1 = cross2(a, b, p);
    const c2 = cross2(b, c, p);
    const c3 = cross2(c, a, p);
    return c1 >= -1e-6 && c2 >= -1e-6 && c3 >= -1e-6;
  };
  while (idx.length > 3 && guard++ < n * n + 16) {
    let clipped = false;
    for (let i = 0; i < idx.length; i++) {
      const i0 = idx[(i + idx.length - 1) % idx.length];
      const i1 = idx[i];
      const i2 = idx[(i + 1) % idx.length];
      const a = pts[i0];
      const b = pts[i1];
      const c = pts[i2];
      if (cross2(a, b, c) <= 1e-6) continue;
      let hasInside = false;
      for (let k = 0; k < idx.length; k++) {
        const ik = idx[k];
        if (ik === i0 || ik === i1 || ik === i2) continue;
        if (ptInTri(pts[ik], a, b, c)) {
          hasInside = true;
          break;
        }
      }
      if (hasInside) continue;
      out.push(i0, i1, i2);
      idx.splice(i, 1);
      clipped = true;
      break;
    }
    if (!clipped) break;
  }
  if (idx.length === 3) out.push(idx[0], idx[1], idx[2]);
  return out;
}

function parseOsmHub(osmPath, hub) {
  const raw = JSON.parse(readFileSync(osmPath, 'utf8'));
  const nodeMap = new Map();
  const ways = [];
  const poiNodes = [];

  for (const el of raw.elements ?? []) {
    if (el.type === 'node') {
      assertWestOfNovosibirsk(el.lat, el.lon, `${hub.id}:node:${el.id}`);
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      nodeMap.set(el.id, { id: el.id, lat: el.lat, lon: el.lon, x: w.x, z: w.z, tags: el.tags ?? null });
      if (el.tags) poiNodes.push(nodeMap.get(el.id));
    } else if (el.type === 'way') {
      ways.push(el);
    }
  }

  const roads = [];
  const rails = [];
  const buildings = [];
  const waterPolys = [];
  const waterLines = [];
  const landPolys = [];

  for (const way of ways) {
    const tags = way.tags ?? {};
    const pts = [];
    const nids = [];
    for (const nid of way.nodes ?? []) {
      const nd = nodeMap.get(nid);
      if (!nd) continue;
      pts.push([nd.x, nd.z]);
      nids.push(nid);
    }
    if (pts.length < 2) continue;
    const closed = way.nodes.length >= 4 && way.nodes[0] === way.nodes[way.nodes.length - 1];

    if (tags.highway && tags.highway in ROAD_CLASS_META) {
      const meta = ROAD_CLASS_META[tags.highway];
      const lanesTag = Number(tags.lanes);
      const lanes = Number.isFinite(lanesTag) && lanesTag >= 1 && lanesTag <= 8 ? Math.round(lanesTag) : meta.lanes;
      const oneway = tags.oneway === 'yes' || tags.oneway === '1' || tags.junction === 'roundabout';
      const maxspeed = Number(String(tags.maxspeed ?? '').replace(/[^\d]/g, ''));
      roads.push({
        id: way.id,
        highway: tags.highway,
        cls: meta.cls,
        lanes,
        lf: oneway ? lanes : Math.max(1, Math.ceil(lanes / 2)),
        lb: oneway ? 0 : Math.max(1, Math.floor(lanes / 2)),
        lw: meta.lw,
        width: Math.max(3.2, lanes * meta.lw),
        speed: Number.isFinite(maxspeed) && maxspeed >= 10 && maxspeed <= 130 ? maxspeed : meta.speed,
        mat: meta.mat,
        mark: meta.mark,
        sw: meta.sw,
        bridge: tags.bridge === 'yes' || tags.bridge === 'viaduct',
        tunnel: tags.tunnel === 'yes',
        name: toAsciiLabel(tags['name:en'] || tags.int_name || tags.name || ''),
        ref: toAsciiLabel(tags.ref || ''),
        pts,
        nids,
      });
    } else if (tags.railway && (tags.railway === 'rail' || tags.railway === 'tram' || tags.railway === 'light_rail')) {
      rails.push({
        id: way.id,
        kind: tags.railway,
        bridge: tags.bridge === 'yes',
        pts,
      });
    } else if (tags.building && tags.building !== 'no' && closed && pts.length >= 4) {
      const ring = pts.slice(0, -1);
      const area = Math.abs(polyArea(ring));
      if (area >= 12.0 && area <= 60000.0) {
        if (polyArea(ring) < 0) ring.reverse();
        const lvls = Number(tags['building:levels']);
        const hTag = Number(String(tags.height ?? '').replace(/[^\d.]/g, ''));
        const btype = tags.building;
        let wallH = 9.2;
        let style = BS_WALL_HOUSE;
        let ridge = 0.0;
        if (btype === 'apartments' || btype === 'residential') {
          wallH = Number.isFinite(lvls) && lvls > 0 ? lvls * 3.0 + 0.6 : 15.6;
          style = wallH >= 20 ? BS_WALL_BRICK : BS_WALL_HOUSE;
        } else if (btype === 'commercial' || btype === 'office' || btype === 'retail') {
          wallH = Number.isFinite(lvls) && lvls > 0 ? lvls * 3.5 + 0.8 : 12.0;
          style = BS_WALL_COMMERCIAL;
        } else if (btype === 'industrial' || btype === 'warehouse') {
          wallH = 7.5;
          style = BS_WALL_PLAIN;
        } else if (btype === 'church' || btype === 'cathedral') {
          wallH = 18.0;
          style = BS_WALL_CHURCH;
        } else if (btype === 'public' || btype === 'school' || btype === 'university' || btype === 'civic') {
          wallH = Number.isFinite(lvls) && lvls > 0 ? lvls * 3.4 + 0.6 : 13.5;
          style = BS_WALL_PUBLIC;
        } else if (btype === 'garage' || btype === 'garages' || area < 55) {
          wallH = 3.2;
          style = BS_WALL_GARAGE;
        } else {
          wallH = Number.isFinite(lvls) && lvls > 0 ? lvls * 3.0 + 0.5 : area > 220 ? 14.5 : 6.4;
          ridge = area < 180 && wallH < 9.5 ? 2.4 : 0.0;
        }
        if (Number.isFinite(hTag) && hTag >= 2.5 && hTag <= 230.0) wallH = hTag;
        buildings.push({ id: way.id, ring, area, wallH, ridge, style, btype });
      }
    } else if ((tags.natural === 'water' || tags.waterway === 'riverbank') && closed && pts.length >= 4) {
      waterPolys.push(pts.slice(0, -1));
    } else if (tags.waterway === 'river' || tags.waterway === 'canal' || tags.waterway === 'stream') {
      const halfW = tags.waterway === 'river' ? 55.0 : tags.waterway === 'canal' ? 14.0 : 5.0;
      waterLines.push({ pts, halfW });
    } else if (closed && pts.length >= 4) {
      let cov = -1;
      if (tags.landuse === 'forest' || tags.natural === 'wood') cov = COVER_FOREST;
      else if (tags.natural === 'scrub') cov = COVER_SCRUB;
      else if (tags.landuse === 'residential') cov = COVER_RESIDENTIAL;
      else if (tags.landuse === 'commercial' || tags.landuse === 'retail') cov = COVER_COMMERCIAL;
      else if (tags.landuse === 'industrial') cov = COVER_INDUSTRIAL;
      else if (tags.landuse === 'farmland') cov = COVER_FARMLAND;
      else if (tags.landuse === 'meadow' || tags.natural === 'grassland') cov = COVER_MEADOW;
      else if (tags.landuse === 'grass' || tags.leisure === 'park' || tags.leisure === 'garden') cov = COVER_GRASS;
      else if (tags.leisure === 'pitch') cov = COVER_PITCH;
      else if (tags.landuse === 'cemetery') cov = COVER_CEMETERY;
      else if (tags.landuse === 'railway') cov = COVER_RAILWAY;
      if (cov >= 0) landPolys.push({ cov, pts: pts.slice(0, -1) });
    }
  }

  return { nodeMap, roads, rails, buildings, waterPolys, waterLines, landPolys, poiNodes };
}

function makeTerrainSampler(hub, waterPolys, waterLines) {
  const seed = [...hub.id].reduce((acc, ch) => (acc * 31 + ch.charCodeAt(0)) >>> 0, 17);
  // Precompute bounding boxes for water features to keep terrain evaluation fast
  const waterBoxes = waterPolys.map((pts) => {
    let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
    for (const [x, z] of pts) {
      if (x < minX) minX = x;
      if (x > maxX) maxX = x;
      if (z < minZ) minZ = z;
      if (z > maxZ) maxZ = z;
    }
    return { pts, minX, maxX, minZ, maxZ };
  });

  const distSqSeg = (px, pz, ax, az, bx, bz) => {
    const dx = bx - ax;
    const dz = bz - az;
    const l2 = dx * dx + dz * dz;
    let t = l2 > 1e-6 ? ((px - ax) * dx + (pz - az) * dz) / l2 : 0;
    t = clamp(t, 0, 1);
    const ex = px - (ax + dx * t);
    const ez = pz - (az + dz * t);
    return ex * ex + ez * ez;
  };

  return function sampleHeight(x, z) {
    const n1 = smoothNoise(x, z, 950.0, seed);
    const n2 = smoothNoise(x + 413.0, z - 277.0, 280.0, seed + 3);
    let h = hub.baseElevM + (n1 * 0.68 + n2 * 0.32) * hub.reliefM * 0.5;
    for (const wb of waterBoxes) {
      if (x < wb.minX - 24 || x > wb.maxX + 24 || z < wb.minZ - 24 || z > wb.maxZ + 24) continue;
      if (pointInPoly(x, z, wb.pts)) return hub.riverElevM;
    }
    for (const wl of waterLines) {
      const bank = wl.halfW + 30.0;
      const bank2 = bank * bank;
      let minD2 = Infinity;
      for (let i = 0; i + 1 < wl.pts.length; i++) {
        const d2 = distSqSeg(x, z, wl.pts[i][0], wl.pts[i][1], wl.pts[i + 1][0], wl.pts[i + 1][1]);
        if (d2 < minD2) minD2 = d2;
      }
      if (minD2 < bank2) {
        const d = Math.sqrt(minD2);
        if (d <= wl.halfW) return hub.riverElevM;
        const t = (d - wl.halfW) / 30.0;
        const s = t * t * (3 - 2 * t);
        h = hub.riverElevM + (h - hub.riverElevM) * s;
      }
    }
    return h;
  };
}

/** Add a ribbon strip along a polyline into a TileMeshAcc. */
function addPolylineRibbon(acc, pts, halfLeft, halfRight, yFn, yOff, cx, cz, yBase, bytes8) {
  if (pts.length < 2) return;
  let prevL = -1;
  let prevR = -1;
  for (let i = 0; i < pts.length; i++) {
    const p = pts[i];
    const pPrev = pts[Math.max(0, i - 1)];
    const pNext = pts[Math.min(pts.length - 1, i + 1)];
    let tx = pNext[0] - pPrev[0];
    let tz = pNext[1] - pPrev[1];
    const tl = Math.hypot(tx, tz);
    if (tl < 1e-4) continue;
    tx /= tl;
    tz /= tl;
    const nx = -tz;
    const nz = tx;
    const lx = p[0] + nx * halfLeft;
    const lz = p[1] + nz * halfLeft;
    const rx = p[0] - nx * halfRight;
    const rz = p[1] - nz * halfRight;
    const yc = yFn(p[0], p[1]) + yOff;
    const vL = acc.vert(lx, yc, lz, cx, cz, yBase, bytes8);
    const vR = acc.vert(rx, yc, rz, cx, cz, yBase, bytes8);
    if (prevL >= 0) acc.quad(prevL, prevR, vR, vL);
    prevL = vL;
    prevR = vR;
  }
}

function rasterizePolyToCover(covGrid, pts, covVal, x0, z0) {
  let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
  for (const [x, z] of pts) {
    if (x < minX) minX = x;
    if (x > maxX) maxX = x;
    if (z < minZ) minZ = z;
    if (z > maxZ) maxZ = z;
  }
  const cell = TILE_SIZE / COVER_N;
  const i0 = clamp(Math.floor((minX - x0) / cell), 0, COVER_N - 1);
  const i1 = clamp(Math.ceil((maxX - x0) / cell), 0, COVER_N - 1);
  const j0 = clamp(Math.floor((minZ - z0) / cell), 0, COVER_N - 1);
  const j1 = clamp(Math.ceil((maxZ - z0) / cell), 0, COVER_N - 1);
  if (i0 > i1 || j0 > j1) return;
  for (let j = j0; j <= j1; j++) {
    const pz = z0 + (j + 0.5) * cell;
    for (let i = i0; i <= i1; i++) {
      const px = x0 + (i + 0.5) * cell;
      if (pointInPoly(px, pz, pts)) covGrid[j * COVER_N + i] = covVal;
    }
  }
}

function rasterizeLineToCover(covGrid, pts, halfW, covVal, x0, z0) {
  const cell = TILE_SIZE / COVER_N;
  const pad = Math.max(halfW, cell);
  for (let s = 0; s + 1 < pts.length; s++) {
    const ax = pts[s][0];
    const az = pts[s][1];
    const bx = pts[s + 1][0];
    const bz = pts[s + 1][1];
    const minX = Math.min(ax, bx) - pad;
    const maxX = Math.max(ax, bx) + pad;
    const minZ = Math.min(az, bz) - pad;
    const maxZ = Math.max(az, bz) + pad;
    if (maxX < x0 || minX > x0 + TILE_SIZE || maxZ < z0 || minZ > z0 + TILE_SIZE) continue;
    const i0 = clamp(Math.floor((minX - x0) / cell), 0, COVER_N - 1);
    const i1 = clamp(Math.ceil((maxX - x0) / cell), 0, COVER_N - 1);
    const j0 = clamp(Math.floor((minZ - z0) / cell), 0, COVER_N - 1);
    const j1 = clamp(Math.ceil((maxZ - z0) / cell), 0, COVER_N - 1);
    const dx = bx - ax;
    const dz = bz - az;
    const l2 = dx * dx + dz * dz;
    const hw2 = halfW * halfW;
    for (let j = j0; j <= j1; j++) {
      const pz = z0 + (j + 0.5) * cell;
      for (let i = i0; i <= i1; i++) {
        const px = x0 + (i + 0.5) * cell;
        const t = l2 > 1e-6 ? clamp(((px - ax) * dx + (pz - az) * dz) / l2, 0, 1) : 0;
        const ex = px - (ax + dx * t);
        const ez = pz - (az + dz * t);
        if (ex * ex + ez * ez <= hw2) covGrid[j * COVER_N + i] = covVal;
      }
    }
  }
}

// Regional Ural/Siberia facade wall palettes (Soviet panel greys, warm ochre plaster, red brick, modern glass)
const RU_WALL_PALETTE = {
  [BS_WALL_HOUSE]: [[216, 214, 208], [228, 214, 186], [204, 198, 190], [214, 204, 188], [198, 206, 202]],
  [BS_WALL_BRICK]: [[184, 102, 74], [198, 118, 82], [176, 86, 64], [216, 174, 134]],
  [BS_WALL_COMMERCIAL]: [[186, 198, 208], [164, 182, 196], [206, 210, 214]],
  [BS_WALL_PUBLIC]: [[234, 224, 200], [222, 206, 176], [238, 232, 216]],
  [BS_WALL_CHURCH]: [[244, 240, 232], [236, 228, 214]],
  [BS_WALL_GARAGE]: [[188, 186, 180], [170, 172, 168]],
  [BS_WALL_PLAIN]: [[180, 182, 184], [194, 190, 182]],
};

function pickWallRgb(style, seed) {
  const arr = RU_WALL_PALETTE[style] ?? RU_WALL_PALETTE[BS_WALL_HOUSE];
  return arr[Math.floor(seed * arr.length) % arr.length];
}

function buildHubTilesAndNetwork(hub, osmData, tilesOutDir, chunkStore, routeGraph, stats) {
  const { roads, rails, buildings, waterPolys, waterLines, landPolys, poiNodes } = osmData;
  const sampleHeight = makeTerrainSampler(hub, waterPolys, waterLines);

  // Determine exact 500 m tile grid covering this hub's OSM bounding box
  const [s, w, n, e] = hub.bbox;
  const corners = [
    lccEurasiaLatLonToWorld(s, w),
    lccEurasiaLatLonToWorld(s, e),
    lccEurasiaLatLonToWorld(n, w),
    lccEurasiaLatLonToWorld(n, e),
  ];
  let minIx = Infinity, maxIx = -Infinity, minIz = Infinity, maxIz = -Infinity;
  for (const c of corners) {
    const ix = tileIdxOf(c.x);
    const iz = tileIdxOf(c.z);
    if (ix < minIx) minIx = ix;
    if (ix > maxIx) maxIx = ix;
    if (iz < minIz) minIz = iz;
    if (iz > maxIz) maxIz = iz;
  }

  // Index OSM features into tile buckets
  const tileBuckets = new Map();
  const ensureTile = (ix, iz) => {
    const cx = tileCenterOf(ix);
    const cz = tileCenterOf(iz);
    const ll = lccEurasiaWorldToLatLon(cx, cz);
    assertWestOfNovosibirsk(ll.lat, ll.lon, `${hub.id}:tile:${ix}_${iz}`);
    const mx = macroFloorDiv(ix, MACRO_TILES);
    const mz = macroFloorDiv(iz, MACRO_TILES);
    if (mx === 255 && mz === -152) {
      throw new Error('Forbidden Novosibirsk macro-cell 255_-152 encountered!');
    }
    const key = `${ix}_${iz}`;
    let b = tileBuckets.get(key);
    if (!b) {
      b = { ix, iz, cx, cz, roads: [], rails: [], buildings: [], waterPolys: [], waterLines: [], landPolys: [], pois: [] };
      tileBuckets.set(key, b);
    }
    return b;
  };

  for (let iz = minIz; iz <= maxIz; iz++) {
    for (let ix = minIx; ix <= maxIx; ix++) ensureTile(ix, iz);
  }

  const addByBbox = (pts, field, item, pad = 25) => {
    let x0 = Infinity, x1 = -Infinity, z0 = Infinity, z1 = -Infinity;
    for (const [x, z] of pts) {
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (z < z0) z0 = z;
      if (z > z1) z1 = z;
    }
    const ix0 = Math.max(minIx, tileIdxOf(x0 - pad));
    const ix1 = Math.min(maxIx, tileIdxOf(x1 + pad));
    const iz0 = Math.max(minIz, tileIdxOf(z0 - pad));
    const iz1 = Math.min(maxIz, tileIdxOf(z1 + pad));
    for (let iz = iz0; iz <= iz1; iz++) {
      for (let ix = ix0; ix <= ix1; ix++) {
        tileBuckets.get(`${ix}_${iz}`)?.[field].push(item);
      }
    }
  };

  for (const r of roads) addByBbox(r.pts, 'roads', r, 24);
  for (const rl of rails) addByBbox(rl.pts, 'rails', rl, 12);
  for (const wp of waterPolys) addByBbox(wp, 'waterPolys', wp, 20);
  for (const wl of waterLines) addByBbox(wl.pts, 'waterLines', wl, wl.halfW + 25);
  for (const lp of landPolys) addByBbox(lp.pts, 'landPolys', lp, 10);
  for (const bd of buildings) {
    let bx = 0, bz = 0;
    for (const [x, z] of bd.ring) {
      bx += x;
      bz += z;
    }
    bx /= bd.ring.length;
    bz /= bd.ring.length;
    const key = `${tileIdxOf(bx)}_${tileIdxOf(bz)}`;
    tileBuckets.get(key)?.buildings.push(bd);
  }
  for (const p of poiNodes) {
    const key = `${tileIdxOf(p.x)}_${tileIdxOf(p.z)}`;
    tileBuckets.get(key)?.pois.push(p);
  }

  // Emit each 500 m .fsb.gz tile
  for (const b of tileBuckets.values()) {
    const x0 = b.cx - TILE_SIZE * 0.5;
    const z0 = b.cz - TILE_SIZE * 0.5;
    const hStep = TILE_SIZE / (TERRAIN_N - 1);
    const rawH = new Float64Array(TERRAIN_N * TERRAIN_N);
    let loH = Infinity, hiH = -Infinity;
    for (let j = 0; j < TERRAIN_N; j++) {
      const wz = z0 + j * hStep;
      for (let i = 0; i < TERRAIN_N; i++) {
        const wx = x0 + i * hStep;
        const h = sampleHeight(wx, wz);
        rawH[j * TERRAIN_N + i] = h;
        if (h < loH) loH = h;
        if (h > hiH) hiH = h;
      }
    }
    const minSteps = Math.floor(loH / TERRAIN_SCALE);
    const terrainMin = Math.round(minSteps * TERRAIN_SCALE * 100) / 100;
    const yBase = Math.round((loH + hiH) * 0.5);
    const hgt = new Uint16Array(TERRAIN_N * TERRAIN_N);
    for (let k = 0; k < rawH.length; k++) {
      hgt[k] = clamp(Math.round(rawH[k] / TERRAIN_SCALE) - minSteps, 0, 65535);
    }

    // Cover raster: Ural taiga/meadow base + OSM landuse + water + roads + rails
    const defaultCov = hub.id.includes('obelisk') ? COVER_FOREST : COVER_MEADOW;
    const cov = new Uint8Array(COVER_N * COVER_N).fill(defaultCov);
    for (const lp of b.landPolys) rasterizePolyToCover(cov, lp.pts, lp.cov, x0, z0);
    for (const wp of b.waterPolys) rasterizePolyToCover(cov, wp, COVER_WATER, x0, z0);
    for (const wl of b.waterLines) rasterizeLineToCover(cov, wl.pts, wl.halfW, COVER_WATER, x0, z0);
    for (const rl of b.rails) rasterizeLineToCover(cov, rl.pts, 3.5, COVER_RAILWAY, x0, z0);
    for (const rd of b.roads) rasterizeLineToCover(cov, rd.pts, rd.width * 0.5 + rd.sw + 1.0, COVER_ASPHALT, x0, z0);

    const ground = new TileMeshAcc(1, 0);
    const mark = new TileMeshAcc(1, 0);
    const strct = new TileMeshAcc(3, 0);
    const bldg = new TileMeshAcc(4, 4);
    const collPts = [];
    const collCnt = [];
    const signs = [];
    const objects = [];

    // Roads -> ground + lane paint markings + bridges
    for (const rd of b.roads) {
      const hw = rd.width * 0.5;
      const yLift = rd.bridge ? 1.85 : 0.04;
      addPolylineRibbon(ground, rd.pts, hw, hw, sampleHeight, yLift, b.cx, b.cz, yBase, [rd.mat]);
      if (rd.sw > 0 && !rd.bridge) {
        addPolylineRibbon(ground, rd.pts, hw + rd.sw, -hw, sampleHeight, 0.14, b.cx, b.cz, yBase, [GM_SIDEWALK]);
        addPolylineRibbon(ground, rd.pts, -hw, hw + rd.sw, sampleHeight, 0.14, b.cx, b.cz, yBase, [GM_SIDEWALK]);
      }
      if (rd.mark) {
        const markMat = rd.cls <= 2 ? GM_PAINT_WHITE : GM_PAINT_WHITE;
        addPolylineRibbon(mark, rd.pts, 0.09, 0.09, sampleHeight, yLift + 0.025, b.cx, b.cz, yBase, [markMat]);
        // Edge lines on trunk/primary highways
        if (rd.cls <= 4) {
          addPolylineRibbon(mark, rd.pts, hw - 0.15, -(hw - 0.30), sampleHeight, yLift + 0.025, b.cx, b.cz, yBase, [GM_PAINT_WHITE]);
          addPolylineRibbon(mark, rd.pts, -(hw - 0.30), hw - 0.15, sampleHeight, yLift + 0.025, b.cx, b.cz, yBase, [GM_PAINT_WHITE]);
        }
      }
      if (rd.bridge) {
        // Bridge parapet decks in struct mesh
        addPolylineRibbon(strct, rd.pts, hw + 0.45, -hw, sampleHeight, yLift + 0.9, b.cx, b.cz, yBase, [175, 178, 182]);
        addPolylineRibbon(strct, rd.pts, -hw, hw + 0.45, sampleHeight, yLift + 0.9, b.cx, b.cz, yBase, [175, 178, 182]);
      }
    }

    // Railways -> ballast + steel track rails
    for (const rl of b.rails) {
      const yLift = rl.bridge ? 2.1 : 0.05;
      addPolylineRibbon(ground, rl.pts, 2.2, 2.2, sampleHeight, yLift, b.cx, b.cz, yBase, [GM_RAIL_BALLAST]);
      addPolylineRibbon(strct, rl.pts, 0.85, -0.68, sampleHeight, yLift + 0.14, b.cx, b.cz, yBase, [120, 114, 108]);
      addPolylineRibbon(strct, rl.pts, -0.68, 0.85, sampleHeight, yLift + 0.14, b.cx, b.cz, yBase, [120, 114, 108]);
    }

    // Buildings -> extruded facade walls + flat/gable roofs + collision rings
    for (const bd of b.buildings) {
      const ring = bd.ring;
      const nPts = ring.length;
      let base = Infinity;
      let mcx = 0, mcz = 0;
      for (const [x, z] of ring) {
        const h = sampleHeight(x, z);
        if (h < base) base = h;
        mcx += x;
        mcz += z;
      }
      mcx /= nPts;
      mcz /= nPts;
      const seed = hash01(mcx, mcz, 11);
      const wallRgb = pickWallRgb(bd.style, seed);
      const roofStyle = bd.style === BS_WALL_COMMERCIAL ? BS_ROOF_METAL : bd.ridge > 0 ? BS_ROOF_TILES : BS_ROOF_FLAT;
      const roofRgb = roofStyle === BS_ROOF_TILES ? [136, 72, 54] : roofStyle === BS_ROOF_METAL ? [126, 134, 140] : [116, 116, 114];
      const yTop = base + bd.wallH;

      for (let i = 0; i < nPts; i++) {
        const j = (i + 1) % nPts;
        const [ax, az] = ring[i];
        const [bx, bz] = ring[j];
        const L = Math.hypot(bx - ax, bz - az);
        if (L < 0.2) continue;
        const nx = -(bz - az) / L;
        const shadeF = 0.92 + 0.08 * Math.abs(nx);
        const col = [bd.style, wallRgb[0] * shadeF, wallRgb[1] * shadeF, wallRgb[2] * shadeF];
        const v0 = bldg.vert(ax, base - 1.6, az, b.cx, b.cz, yBase, col, [0, 0, L, bd.wallH]);
        const v1 = bldg.vert(bx, base - 1.6, bz, b.cx, b.cz, yBase, col, [L, 0, L, bd.wallH]);
        const v2 = bldg.vert(bx, yTop, bz, b.cx, b.cz, yBase, col, [L, bd.wallH, L, bd.wallH]);
        const v3 = bldg.vert(ax, yTop, az, b.cx, b.cz, yBase, col, [0, bd.wallH, L, bd.wallH]);
        bldg.quad(v0, v1, v2, v3);
      }

      const tris = triangulateSimplePoly(ring);
      if (tris.length >= 3) {
        const roofVerts = ring.map(([x, z]) =>
          bldg.vert(x, yTop, z, b.cx, b.cz, yBase, [roofStyle, roofRgb[0], roofRgb[1], roofRgb[2]], [x - mcx, z - mcz, 0, 0]),
        );
        for (let t = 0; t + 2 < tris.length; t += 3) {
          bldg.tri(roofVerts[tris[t]], roofVerts[tris[t + 1]], roofVerts[tris[t + 2]]);
        }
      }

      collCnt.push(nPts);
      for (const [x, z] of ring) collPts.push(x, z);
    }

    // Instanced engine trees (taiga pine & birch placed ONLY on forest/park cells away from roads/water/buildings)
    const trees = [];
    const treeStep = 24.0;
    for (let tz = z0 + 12.0; tz < z0 + TILE_SIZE - 8.0; tz += treeStep) {
      for (let tx = x0 + 12.0; tx < x0 + TILE_SIZE - 8.0; tx += treeStep) {
        const jx = tx + (hash01(tx, tz, 31) - 0.5) * 14.0;
        const jz = tz + (hash01(tx, tz, 37) - 0.5) * 14.0;
        const ci = clamp(Math.floor(((jx - x0) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
        const cj = clamp(Math.floor(((jz - z0) / TILE_SIZE) * COVER_N), 0, COVER_N - 1);
        const cv = cov[cj * COVER_N + ci];
        if (cv !== COVER_FOREST && cv !== COVER_GRASS && cv !== COVER_SCRUB) continue;
        // Require a 2-cell clearance from asphalt/water/railway
        let blocked = false;
        for (let dj = -2; dj <= 2 && !blocked; dj++) {
          const nj = clamp(cj + dj, 0, COVER_N - 1);
          for (let di = -2; di <= 2; di++) {
            const ni = clamp(ci + di, 0, COVER_N - 1);
            const nc = cov[nj * COVER_N + ni];
            if (nc === COVER_ASPHALT || nc === COVER_WATER || nc === COVER_RAILWAY) {
              blocked = true;
              break;
            }
          }
        }
        if (blocked) continue;
        if (cv === COVER_GRASS && hash01(jx, jz, 43) > 0.25) continue;
        if (cv === COVER_FOREST && hash01(jx, jz, 47) > 0.55) continue;
        const ty = sampleHeight(jx, jz);
        const hTree = 9.0 + hash01(jx, jz, 53) * 11.0;
        const kind = hash01(jx, jz, 59) < 0.62 ? 1 : 0; // Siberian pine + birch mix
        trees.push(jx, ty, jz, hTree, kind);
      }
    }

    // Signs and roadside objects from real OSM POIs (bus stops, crossings, level crossings, street lamps)
    for (const p of b.pois) {
      const py = sampleHeight(p.x, p.z);
      const t = p.tags ?? {};
      if (t.highway === 'bus_stop') {
        objects.push({ k: 'bus_stop', x: p.x, y: py, z: p.z, yaw: 0, p: toAsciiLabel(t.name || hub.city) });
        signs.push({ x: p.x + 1.2, y: py, z: p.z, yaw: 0, s: ['224'], h: 2.1, big: 0 });
      } else if (t.highway === 'crossing') {
        signs.push({ x: p.x, y: py, z: p.z, yaw: 0, s: ['350'], h: 2.2, big: 0 });
      } else if (t.railway === 'level_crossing') {
        signs.push({ x: p.x, y: py, z: p.z, yaw: 0, s: ['201'], h: 2.2, big: 1 });
      } else if (t.highway === 'street_lamp' && objects.length < 48) {
        objects.push({ k: 'lamp', x: p.x, y: py, z: p.z, yaw: 0, p: '' });
      }
    }

    // Highway route shield sign on trunk/primary tiles
    if (b.roads.length > 0 && signs.length < 32) {
      const trunkRoad = b.roads.find((r) => r.cls <= 4 && r.pts.length >= 2);
      if (trunkRoad) {
        const mid = trunkRoad.pts[Math.floor(trunkRoad.pts.length / 2)];
        if (Math.abs(mid[0] - b.cx) < 230 && Math.abs(mid[1] - b.cz) < 230) {
          const refLabel = trunkRoad.ref || hub.highwayRef;
          signs.push({
            x: mid[0] + 6.5,
            y: sampleHeight(mid[0] + 6.5, mid[1]),
            z: mid[1],
            yaw: 0,
            s: [trunkRoad.cls <= 2 ? '330' : '310:' + (hub.city + ' ' + refLabel)],
            h: 2.4,
            big: trunkRoad.cls <= 2 ? 1 : 0,
          });
        }
      }
    }

    const toIdxArr = (acc) => (acc.pos.length / 3 <= 65535 ? ['u16', new Uint16Array(acc.idx)] : ['u32', new Uint32Array(acc.idx)]);
    const sections = [
      ['hgt', 'u16', hgt],
      ['cov', 'u8', cov],
    ];
    if (ground.idx.length > 0) {
      const [it, ia] = toIdxArr(ground);
      sections.push(['ground_pos', 'i16', new Int16Array(ground.pos)]);
      sections.push(['ground_idx', it, ia]);
      sections.push(['ground_a8', 'u8', new Uint8Array(ground.a8)]);
    }
    if (mark.idx.length > 0) {
      const [it, ia] = toIdxArr(mark);
      sections.push(['mark_pos', 'i16', new Int16Array(mark.pos)]);
      sections.push(['mark_idx', it, ia]);
      sections.push(['mark_a8', 'u8', new Uint8Array(mark.a8)]);
    }
    if (strct.idx.length > 0) {
      const [it, ia] = toIdxArr(strct);
      sections.push(['struct_pos', 'i16', new Int16Array(strct.pos)]);
      sections.push(['struct_idx', it, ia]);
      sections.push(['struct_a8', 'u8', new Uint8Array(strct.a8)]);
    }
    if (bldg.idx.length > 0) {
      const [it, ia] = toIdxArr(bldg);
      sections.push(['bldg_pos', 'i16', new Int16Array(bldg.pos)]);
      sections.push(['bldg_idx', it, ia]);
      sections.push(['bldg_a8', 'u8', new Uint8Array(bldg.a8)]);
      sections.push(['bldg_a16', 'i16', new Int16Array(bldg.a16)]);
    }
    if (collCnt.length > 0) {
      sections.push(['collPts', 'f32', new Float32Array(collPts)]);
      sections.push(['collCnt', 'u16', new Uint16Array(collCnt)]);
    }
    if (trees.length > 0) {
      sections.push(['trees', 'f32', new Float32Array(trees)]);
    }

    const headerBase = {
      v: 2,
      ix: b.ix,
      iz: b.iz,
      cx: b.cx,
      cz: b.cz,
      yBase,
      size: TILE_SIZE,
      terrainN: TERRAIN_N,
      terrainMin,
      terrainScale: TERRAIN_SCALE,
      coverN: COVER_N,
      signs: signs.slice(0, 64),
      objects: objects.slice(0, 64),
      clr: 1,
    };

    const rawFsb = packFsbTile(headerBase, sections);
    const gzFsb = gzipSync(rawFsb, { level: 9 });
    writeFileSync(join(tilesOutDir, `${b.ix}_${b.iz}.fsb.gz`), gzFsb);

    stats.tiles++;
    stats.buildings += b.buildings.length;
    stats.trees += trees.length / 5;
    stats.signs += signs.length;
  }

  // Build 4 km WorldChunkJson road network chunks AND Tier-1 RouteGraph (Format C for build-backbone.mjs)
  const localNodeId = new Map();
  const getNodeId = (osmNid, x, z) => {
    let id = localNodeId.get(osmNid);
    if (id === undefined) {
      id = routeGraph.nextNodeId++;
      localNodeId.set(osmNid, id);
      routeGraph.nodes.push({ id, x: Math.round(x * 100) / 100, z: Math.round(z * 100) / 100 });
    }
    return id;
  };

  for (const rd of roads) {
    if (rd.pts.length < 2) continue;
    const pA = rd.pts[0];
    const pB = rd.pts[rd.pts.length - 1];
    const idA = getNodeId(rd.nids[0], pA[0], pA[1]);
    const idB = getNodeId(rd.nids[rd.nids.length - 1], pB[0], pB[1]);
    if (idA === idB) continue;
    let totalLen = 0;
    const flatP = [];
    for (let i = 0; i < rd.pts.length; i++) {
      const [px, pz] = rd.pts[i];
      const py = sampleHeight(px, pz) + (rd.bridge ? 1.85 : 0.04);
      flatP.push(Math.round(px * 100) / 100, Math.round(py * 100) / 100, Math.round(pz * 100) / 100);
      if (i > 0) totalLen += Math.hypot(px - rd.pts[i - 1][0], pz - rd.pts[i - 1][1]);
    }
    if (totalLen < 1.0) continue;
    const eid = routeGraph.nextEdgeId++;
    if (rd.cls <= 7) {
      routeGraph.edges.push({
        id: eid,
        a: idA,
        b: idB,
        c: rd.cls,
        lf: rd.lf,
        lb: rd.lb,
        mf: rd.speed,
        mb: rd.speed,
        len: Math.round(totalLen * 10) / 10,
      });
    }

    // Assign road edge + endpoints into 4 km chunk(s)
    const midPt = rd.pts[Math.floor(rd.pts.length / 2)];
    const cxIdx = chunkIdxOf(midPt[0]);
    const czIdx = chunkIdxOf(midPt[1]);
    const cKey = `${cxIdx}_${czIdx}`;
    let ch = chunkStore.get(cKey);
    if (!ch) {
      ch = { cx: cxIdx, cz: czIdx, nodes: new Map(), edges: [] };
      chunkStore.set(cKey, ch);
    }
    if (!ch.nodes.has(idA)) {
      ch.nodes.set(idA, {
        x: Math.round(pA[0] * 100) / 100,
        y: Math.round(sampleHeight(pA[0], pA[1]) * 100) / 100,
        z: Math.round(pA[1] * 100) / 100,
        t: 0,
        arms: [],
        o: rd.nids[0],
      });
    }
    if (!ch.nodes.has(idB)) {
      ch.nodes.set(idB, {
        x: Math.round(pB[0] * 100) / 100,
        y: Math.round(sampleHeight(pB[0], pB[1]) * 100) / 100,
        z: Math.round(pB[1] * 100) / 100,
        t: 0,
        arms: [],
        o: rd.nids[rd.nids.length - 1],
      });
    }
    ch.edges.push([
      eid,
      {
        a: idA,
        b: idB,
        c: rd.cls,
        n: rd.name,
        r: rd.ref || hub.highwayRef,
        p: flatP,
        lf: rd.lf,
        lb: rd.lb,
        lw: rd.lw,
        w: rd.width,
        mf: rd.speed,
        mb: rd.speed,
        f: (rd.bridge ? 1 : 0) | (rd.mark ? 64 : 0) | 256,
      },
    ]);
    stats.roads++;
  }
}

/** Add continuous Trans-Ural / Western Siberia federal trunk spine (P242 -> P351 -> P402 -> P254 <= 82.20 deg E) to backbone graph. */
function appendTransSiberianSpine(routeGraph) {
  const spineWaypoints = [
    { name: 'Europe-Asia Obelisk P242', lat: 56.8318, lon: 60.3536, cls: 2, spd: 90 },
    { name: 'Yekaterinburg Center', lat: 56.8389, lon: 60.6057, cls: 2, spd: 90 },
    { name: 'Beloyarsky P351', lat: 56.7644, lon: 61.4044, cls: 2, spd: 90 },
    { name: 'Bogdanovich P351', lat: 56.7830, lon: 62.0522, cls: 2, spd: 90 },
    { name: 'Kamyshlov P351', lat: 56.8470, lon: 62.7115, cls: 2, spd: 90 },
    { name: 'Tugulym P351', lat: 57.0586, lon: 64.6335, cls: 2, spd: 90 },
    { name: 'Tyumen Center P351', lat: 57.1558, lon: 65.5315, cls: 2, spd: 90 },
    { name: 'Yalutorovsk P402', lat: 56.6536, lon: 66.3006, cls: 2, spd: 90 },
    { name: 'Zavodoukovsk P402', lat: 56.5036, lon: 66.5517, cls: 2, spd: 90 },
    { name: 'Omutinskoye P402', lat: 56.4790, lon: 67.6610, cls: 2, spd: 90 },
    { name: 'Ishim P402', lat: 56.1128, lon: 69.4902, cls: 2, spd: 90 },
    { name: 'Abatskoye P402', lat: 56.2869, lon: 70.4561, cls: 2, spd: 90 },
    { name: 'Tyukalinsk P402', lat: 55.8732, lon: 72.1967, cls: 2, spd: 90 },
    { name: 'Omsk Irtysh Metro Bridge', lat: 54.9885, lon: 73.3580, cls: 2, spd: 90 },
    { name: 'Kalachinsk P254', lat: 55.0529, lon: 74.5751, cls: 2, spd: 90 },
    { name: 'Tatarsk P254', lat: 55.2194, lon: 75.9685, cls: 2, spd: 90 },
    { name: 'Barabinsk P254', lat: 55.3514, lon: 78.3569, cls: 2, spd: 90 },
    { name: 'Kargat P254', lat: 55.1958, lon: 80.2811, cls: 2, spd: 90 },
    { name: 'Chulym P254', lat: 55.0974, lon: 80.9617, cls: 2, spd: 90 },
    { name: 'Kochenevo West Approach P254', lat: 55.0200, lon: 82.2000, cls: 2, spd: 90 },
  ];

  let prevId = -1;
  let prevPos = null;
  for (const wp of spineWaypoints) {
    assertWestOfNovosibirsk(wp.lat, wp.lon, `spine:${wp.name}`);
    const p = lccEurasiaLatLonToWorld(wp.lat, wp.lon);
    const nid = routeGraph.nextNodeId++;
    routeGraph.nodes.push({ id: nid, x: Math.round(p.x * 100) / 100, z: Math.round(p.z * 100) / 100 });
    if (prevId >= 0) {
      const dist = Math.hypot(p.x - prevPos.x, p.z - prevPos.z);
      routeGraph.edges.push({
        id: routeGraph.nextEdgeId++,
        a: prevId,
        b: nid,
        c: wp.cls,
        lf: 2,
        lb: 2,
        mf: wp.spd,
        mb: wp.spd,
        len: Math.round(dist * 10) / 10,
      });
    }
    prevId = nid;
    prevPos = p;
  }
}

export function buildAllTiles({
  cacheDir = DEFAULT_CACHE_DIR,
  workDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/_work_ru_ural_siberia/work',
} = {}) {
  const tilesDir = join(workDir, 'tiles');
  const chunksDir = join(workDir, 'chunks');
  mkdirSync(tilesDir, { recursive: true });
  mkdirSync(chunksDir, { recursive: true });

  const chunkStore = new Map();
  const routeGraph = { nextNodeId: 1, nextEdgeId: 1, nodes: [], edges: [] };
  const stats = { tiles: 0, roads: 0, buildings: 0, trees: 0, signs: 0, chunks: 0 };

  const places = [];
  const spawns = [];

  for (const hub of HUBS) {
    const osmPath = join(cacheDir, `${hub.id}.osm.json`);
    if (!existsSync(osmPath)) {
      throw new Error(`Missing cached OSM extract ${osmPath}; run fetch-osm.mjs first.`);
    }
    const osmData = parseOsmHub(osmPath, hub);
    buildHubTilesAndNetwork(hub, osmData, tilesDir, chunkStore, routeGraph, stats);

    const wc = lccEurasiaLatLonToWorld(hub.center.lat, hub.center.lon);
    places.push({
      name: hub.city,
      x: Math.round(wc.x * 100) / 100,
      z: Math.round(wc.z * 100) / 100,
      kind: hub.city === 'Barabinsk' || hub.city === 'Yekaterinburg West' ? 'town' : 'city',
    });
    spawns.push({
      name: hub.label,
      x: Math.round(wc.x * 100) / 100,
      z: Math.round(wc.z * 100) / 100,
      yaw: 1.57,
      kind: hub.id.includes('obelisk') || hub.id.includes('barabinsk') ? 'highway' : 'street',
    });
    console.log(
      `[TILES] ${hub.id.padEnd(32)} roads=${osmData.roads.length} rails=${osmData.rails.length} bldgs=${osmData.buildings.length}`,
    );
  }

  // Add easternmost western-approach place west of Novosibirsk (strictly <= 82.5 deg E)
  assertWestOfNovosibirsk(55.0200, 82.2000, 'Kochenevo West Approach');
  const kw = lccEurasiaLatLonToWorld(55.0200, 82.2000);
  places.push({ name: 'Kochenevo West Approach', x: Math.round(kw.x * 100) / 100, z: Math.round(kw.z * 100) / 100, kind: 'town' });

  appendTransSiberianSpine(routeGraph);

  // Write 4 km WorldChunkJson files grouped by macro-cell
  const chunkManifest = [];
  for (const ch of chunkStore.values()) {
    const mx = macroFloorDiv(ch.cx, MACRO_CHUNKS);
    const mz = macroFloorDiv(ch.cz, MACRO_CHUNKS);
    const cellKey = `${mx}_${mz}`;
    const cellWDir = join(chunksDir, cellKey, 'w');
    mkdirSync(cellWDir, { recursive: true });
    const payload = {
      v: 1,
      nodes: [...ch.nodes.entries()],
      edges: ch.edges,
      signals: [],
    };
    const gz = gzipSync(Buffer.from(JSON.stringify(payload), 'utf8'), { level: 9 });
    const outChunk = join(cellWDir, `${ch.cx}_${ch.cz}.json.gz`);
    writeFileSync(outChunk, gz);
    chunkManifest.push({ cellKey, cx: ch.cx, cz: ch.cz, path: outChunk });
    stats.chunks++;
  }

  // Write map.json for pack-macro-cell.mjs (--map)
  const mapJsonPath = join(workDir, 'map.json');
  writeFileSync(mapJsonPath, JSON.stringify({ places, spawns }, null, 2) + '\n');

  // Write routes.json.gz for build-backbone.mjs
  const routesGzPath = join(workDir, 'routes.json.gz');
  writeFileSync(
    routesGzPath,
    gzipSync(Buffer.from(JSON.stringify({ nodes: routeGraph.nodes, edges: routeGraph.edges }), 'utf8'), { level: 9 }),
  );

  console.log(
    `[BUILD-TILES OK] tiles=${stats.tiles}, chunks=${stats.chunks}, roads=${stats.roads}, ` +
      `buildings=${stats.buildings}, trees=${stats.trees}, signs=${stats.signs}, ` +
      `routeNodes=${routeGraph.nodes.length}, routeEdges=${routeGraph.edges.length}`,
  );
  return { tilesDir, chunksDir, mapJsonPath, routesGzPath, stats, chunkManifest };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  let cacheDir = DEFAULT_CACHE_DIR;
  let workDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/world-ru-ural-siberia/_work';
  for (let i = 2; i < process.argv.length; i++) {
    if (process.argv[i] === '--cache-dir' && i + 1 < process.argv.length) cacheDir = resolve(process.argv[++i]);
    else if (process.argv[i] === '--work-dir' && i + 1 < process.argv.length) workDir = resolve(process.argv[++i]);
  }
  buildAllTiles({ cacheDir, workDir });
}
