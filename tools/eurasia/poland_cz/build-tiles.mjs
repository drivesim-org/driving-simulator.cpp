#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build playable DriveSim 500 m binary tiles (.fsb, FSB1 v2), 4 km road network
 * chunks (w/<cx>_<cz>.json.gz), map.json (spawns & places), and routes.json
 * (for tools/germany/build-backbone.mjs) from real OpenStreetMap Overpass dumps,
 * projected seamlessly onto the pan-Eurasian `lcc_eurasia` frame.
 *
 * Usage:
 *   node tools/eurasia/poland_cz/build-tiles.mjs --shard world-pl|world-cz-sk \
 *     --cache-dir <osm-cache> --work-dir <work-dir>
 */
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { gzipSync } from 'node:zlib';
import {
  GRID_OFFSET,
  MACRO_SIZE,
  MACRO_TILES,
  TILE_SIZE,
  lccEurasiaLatLonToWorld,
} from '../../germany/projection.mjs';

const CHUNK_SIZE = 4000;
const TERRAIN_N = 101;
const TERRAIN_SCALE = 0.04;
const COVER_N = 250;
const POS_XZ_SCALE = 0.02;
const POS_Y_SCALE = 0.01;
const UV_SCALE = 0.02;
const RING_SCALE = 0.02;
const TREE_SCALE = 0.1;
const TREE_HEIGHT_SCALE = 0.2;

// Ground surface material IDs matching src/world/tilefmt.h (GroundMat)
const GM_ASPHALT = 0;
const GM_CONCRETE = 1;
const GM_PAVING = 2;
const GM_SETT = 3;
const GM_GRAVEL = 4;
const GM_SIDEWALK = 7;
const GM_RAIL_BALLAST = 11;
const GM_PAINT_WHITE = 20;
const GM_PAINT_YELLOW = 21;

// Cover raster classes matching src/world/cover.h
const COVER_MEADOW = 0;
const COVER_FARMLAND = 1;
const COVER_GRASS = 2;
const COVER_FOREST = 3;
const COVER_SCRUB = 4;
const COVER_RESIDENTIAL = 5;
const COVER_COMMERCIAL = 6;
const COVER_INDUSTRIAL = 7;
const COVER_RAILWAY = 12;
const COVER_PITCH = 14;
const COVER_ASPHALT = 15;
const COVER_WATER = 17;

// Building wall/roof styles matching src/world/tilefmt.h (BuildingStyle)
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

// Road classes matching src/world/types.h (RoadClass)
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
  track: 14,
};

const SHARD_CONFIG = {
  'world-pl': {
    country: 'PL',
    name: 'Poland Seamless Corridor (Swiecko A2 - Poznan - Warsaw)',
    fullZones: ['pl_swiecko_slubice', 'pl_poznan_a2_s11', 'pl_warsaw_centrum', 'pl_warsaw_a2_s8'],
    backboneZones: ['pl_a2_corridor_backbone'],
    spawns: [
      { name: 'Swiecko DE-PL Border A12/A2', lat: 52.3238, lon: 14.5582, yaw: -1.38, kind: 'motorway' },
      { name: 'Slubice Town Center', lat: 52.3540, lon: 14.5608, yaw: 0.0, kind: 'street' },
      { name: 'Poznan Zachod A2/S11', lat: 52.3585, lon: 16.7945, yaw: -1.42, kind: 'motorway' },
      { name: 'Poznan Komorniki A2', lat: 52.3455, lon: 16.8695, yaw: -1.32, kind: 'motorway' },
      { name: 'Warsaw Centrum PKiN Marszalkowska', lat: 52.2319, lon: 21.0098, yaw: 0.25, kind: 'street' },
      { name: 'Warsaw Konotopa A2/S8 Hub', lat: 52.2125, lon: 20.8615, yaw: -1.45, kind: 'motorway' },
    ],
    places: [
      { name: 'Swiecko', lat: 52.3210, lon: 14.5735, kind: 'village' },
      { name: 'Slubice', lat: 52.3540, lon: 14.5608, kind: 'town' },
      { name: 'Poznan', lat: 52.4064, lon: 16.9252, kind: 'city' },
      { name: 'Warsaw', lat: 52.2297, lon: 21.0122, kind: 'city' },
    ],
  },
  'world-cz-sk': {
    country: 'CZ',
    name: 'Czechia Prague D8/D1 Magistrala & Nusle Gateway',
    fullZones: ['cz_prague_magistrala'],
    backboneZones: ['cz_prague_d8_d1_approaches'],
    spawns: [
      { name: 'Prague Nusle Bridge D1 Magistrala', lat: 50.0695, lon: 14.4302, yaw: 3.10, kind: 'motorway' },
      { name: 'Prague Vysehrad Congress Centre', lat: 50.0630, lon: 14.4292, yaw: 0.0, kind: 'street' },
      { name: 'Prague Hlavni Nadrazi Magistrala', lat: 50.0830, lon: 14.4345, yaw: 0.12, kind: 'street' },
      { name: 'Prague D1 Chodov Southbound', lat: 50.0325, lon: 14.4925, yaw: -2.42, kind: 'motorway' },
    ],
    places: [
      { name: 'Prague', lat: 50.0755, lon: 14.4378, kind: 'city' },
      { name: 'Vysehrad', lat: 50.0644, lon: 14.4197, kind: 'town' },
      { name: 'Nusle', lat: 50.0635, lon: 14.4385, kind: 'town' },
      { name: 'Pankrac', lat: 50.0510, lon: 14.4395, kind: 'town' },
    ],
  },
};

function gridIndex(v, size) {
  return Math.floor((v + GRID_OFFSET) / size);
}

function gridStart(i, size) {
  return i * size - GRID_OFFSET;
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function hash2i(ix, iz, seed = 1) {
  let h = (Math.imul(ix, 374761393) + Math.imul(iz, 668265263) + Math.imul(seed, 2246822519)) >>> 0;
  h = Math.imul(h ^ (h >>> 13), 1274126177) >>> 0;
  h = (h ^ (h >>> 16)) >>> 0;
  return (h & 0xffffff) / 0xffffff;
}

function smoothNoise(x, z, cell, seed = 1) {
  const fx = x / cell;
  const fz = z / cell;
  const i = Math.floor(fx);
  const j = Math.floor(fz);
  const tx = fx - i;
  const tz = fz - j;
  const sx = tx * tx * (3 - 2 * tx);
  const sz = tz * tz * (3 - 2 * tz);
  const a = hash2i(i, j, seed) * 2 - 1;
  const b = hash2i(i + 1, j, seed) * 2 - 1;
  const c = hash2i(i, j + 1, seed) * 2 - 1;
  const d = hash2i(i + 1, j + 1, seed) * 2 - 1;
  return a + (b - a) * sx + (c - a) * sz + (a - b - c + d) * sx * sz;
}

// Preprojected topographic anchors (in lcc_eurasia metres)
const TOPO = {
  swieckoOder: lccEurasiaLatLonToWorld(52.3238, 14.5582),
  warsawPkin: lccEurasiaLatLonToWorld(52.2319, 21.0067),
  warsawWisla: lccEurasiaLatLonToWorld(52.2390, 21.0365),
  pragueNusle: lccEurasiaLatLonToWorld(50.0695, 14.4302),
  pragueVltava: lccEurasiaLatLonToWorld(50.0720, 14.4145),
};

/**
 * Continuous analytical elevation model (m ASL) ensuring zero seams across
 * 500 m tile boundaries while capturing real river valleys and plateaus.
 */
export function sampleElevation(wx, wz, country) {
  const micro = smoothNoise(wx, wz, 420, 17) * 2.2 + smoothNoise(wx, wz, 140, 29) * 0.65;
  if (country === 'CZ') {
    // Prague topography: Karlov/Pankrac plateaus (~232 m), deep Nusle Valley (~190 m) under Nusle Bridge, Vltava river (~188 m)
    const base = 232.0 + smoothNoise(wx, wz, 1600, 41) * 8.0 + micro * 0.8;
    // Nusle Valley east-west trough centered at pragueNusle.z (~118369)
    const dzNusle = wz - TOPO.pragueNusle.z;
    const dxNusle = wx - TOPO.pragueNusle.x;
    const valleyDip = Math.exp(-(dzNusle * dzNusle) / (185.0 * 185.0)) * Math.exp(-(dxNusle * dxNusle) / (1800.0 * 1800.0)) * 42.0;
    // Vltava river trough to the west
    const dxVltava = wx - TOPO.pragueVltava.x;
    const vltavaDip = Math.exp(-(dxVltava * dxVltava) / (340.0 * 340.0)) * 43.0;
    return Math.max(186.0, base - Math.max(valleyDip, vltavaDip));
  }

  // Poland: Swiecko Oder valley (~22 m -> 56 m), Poznan plain (~78 m), Warsaw escarpment (~112 m -> Wisla 84 m)
  if (wx < 410000) {
    // Oder river valley at Swiecko/Slubice
    const dxOder = wx - TOPO.swieckoOder.x;
    const tPlateau = 1.0 / (1.0 + Math.exp(-(dxOder - 420.0) / 220.0));
    const riverDip = Math.exp(-(dxOder * dxOder) / (160.0 * 160.0)) * 11.0;
    return Math.max(18.0, 29.0 + tPlateau * 28.0 - riverDip + micro * 0.7);
  }
  if (wx < 650000) {
    // Greater Poland / Poznan rolling glacial plain
    return 78.0 + smoothNoise(wx, wz, 1400, 53) * 6.5 + micro * 0.85;
  }
  // Warsaw terrace (~112 m) stepping east down the Skarpa Warszawska to the Vistula (84 m)
  const dxWisla = wx - TOPO.warsawWisla.x;
  const wislaDip = Math.exp(-(dxWisla * dxWisla) / (620.0 * 620.0)) * 28.0;
  return Math.max(82.0, 112.0 - wislaDip + smoothNoise(wx, wz, 1500, 67) * 3.5 + micro * 0.55);
}

/** Simple indexed mesh accumulator with quantization into TileHeader local coordinates. */
class TileMesh {
  constructor(n8, n16 = 0) {
    this.n8 = n8;
    this.n16 = n16;
    this.pos = []; // flat [x,y,z,...] in world metres
    this.a8 = [];
    this.a16 = [];
    this.idx = [];
  }

  vert(x, y, z, a8Arr, a16Arr = null) {
    const id = this.pos.length / 3;
    this.pos.push(x, y, z);
    for (let i = 0; i < this.n8; i++) this.a8.push(a8Arr[i] ?? 0);
    if (this.n16 > 0 && a16Arr) {
      for (let i = 0; i < this.n16; i++) this.a16.push(a16Arr[i] ?? 0);
    }
    return id;
  }

  tri(a, b, c) {
    this.idx.push(a, b, c);
  }

  quad(a, b, c, d) {
    this.idx.push(a, b, c, a, c, d);
  }

  get vertCount() {
    return this.pos.length / 3;
  }
}

class TileBuilder {
  constructor(ix, iz, country) {
    this.ix = ix;
    this.iz = iz;
    this.country = country;
    this.minX = gridStart(ix, TILE_SIZE);
    this.minZ = gridStart(iz, TILE_SIZE);
    this.cx = this.minX + TILE_SIZE * 0.5;
    this.cz = this.minZ + TILE_SIZE * 0.5;
    this.ground = new TileMesh(1, 0);
    this.mark = new TileMesh(1, 0);
    this.struct = new TileMesh(3, 0);
    this.bldg = new TileMesh(4, 4);
    this.cov = new Uint8Array(COVER_N * COVER_N);
    this.cov.fill(COVER_MEADOW);
    this.signs = [];
    this.objects = [];
    this.collRings = [];
    this.trees = []; // { x, z, h, kind }
  }

  paintCoverDisk(wx, wz, radiusM, coverCls) {
    const cellM = TILE_SIZE / COVER_N;
    const rCells = Math.ceil(radiusM / cellM);
    const ci0 = Math.floor((wx - this.minX) / cellM);
    const cj0 = Math.floor((wz - this.minZ) / cellM);
    const r2 = rCells * rCells;
    for (let dj = -rCells; dj <= rCells; dj++) {
      const cj = cj0 + dj;
      if (cj < 0 || cj >= COVER_N) continue;
      for (let di = -rCells; di <= rCells; di++) {
        const ci = ci0 + di;
        if (ci < 0 || ci >= COVER_N) continue;
        if (di * di + dj * dj <= r2) {
          this.cov[cj * COVER_N + ci] = coverCls;
        }
      }
    }
  }

  paintCoverPoly(ring, coverCls) {
    if (ring.length < 3) return;
    const cellM = TILE_SIZE / COVER_N;
    let bminX = Infinity, bmaxX = -Infinity, bminZ = Infinity, bmaxZ = -Infinity;
    for (const p of ring) {
      if (p.x < bminX) bminX = p.x;
      if (p.x > bmaxX) bmaxX = p.x;
      if (p.z < bminZ) bminZ = p.z;
      if (p.z > bmaxZ) bmaxZ = p.z;
    }
    const i0 = Math.max(0, Math.floor((bminX - this.minX) / cellM));
    const i1 = Math.min(COVER_N - 1, Math.ceil((bmaxX - this.minX) / cellM));
    const j0 = Math.max(0, Math.floor((bminZ - this.minZ) / cellM));
    const j1 = Math.min(COVER_N - 1, Math.ceil((bmaxZ - this.minZ) / cellM));
    if (i0 > i1 || j0 > j1) return;
    const n = ring.length;
    for (let j = j0; j <= j1; j++) {
      const pz = this.minZ + (j + 0.5) * cellM;
      for (let i = i0; i <= i1; i++) {
        const px = this.minX + (i + 0.5) * cellM;
        let inside = false;
        for (let a = 0, b = n - 1; a < n; b = a++) {
          const za = ring[a].z, zb = ring[b].z;
          if ((za > pz) !== (zb > pz)) {
            const xInt = ring[a].x + ((pz - za) * (ring[b].x - ring[a].x)) / (zb - za);
            if (px < xInt) inside = !inside;
          }
        }
        if (inside) this.cov[j * COVER_N + i] = coverCls;
      }
    }
  }

  packFsb() {
    // 1. Continuous terrain elevation grid (101 x 101 u16, 5 m step)
    const step = TILE_SIZE / (TERRAIN_N - 1);
    const rawH = new Float64Array(TERRAIN_N * TERRAIN_N);
    let lo = Infinity;
    let hi = -Infinity;
    for (let j = 0; j < TERRAIN_N; j++) {
      const wz = this.minZ + j * step;
      for (let i = 0; i < TERRAIN_N; i++) {
        const wx = this.minX + i * step;
        const y = sampleElevation(wx, wz, this.country);
        rawH[j * TERRAIN_N + i] = y;
        if (y < lo) lo = y;
        if (y > hi) hi = y;
      }
    }
    const minSteps = Math.floor(lo / TERRAIN_SCALE);
    const terrainMin = Math.round(minSteps * TERRAIN_SCALE * 100) / 100;
    const yBase = Math.round((lo + hi) * 0.5);
    const hgt = new Uint16Array(TERRAIN_N * TERRAIN_N);
    for (let k = 0; k < rawH.length; k++) {
      hgt[k] = clamp(Math.round(rawH[k] / TERRAIN_SCALE) - minSteps, 0, 65535);
    }

    const sections = [
      ['hgt', 'u16', hgt],
      ['cov', 'u8', this.cov],
    ];

    const pushMesh = (prefix, m) => {
      if (m.idx.length === 0 || m.vertCount === 0) return;
      const vc = m.vertCount;
      const pos = new Int16Array(vc * 3);
      for (let i = 0; i < vc; i++) {
        pos[i * 3] = clamp(Math.round((m.pos[i * 3] - this.cx) / POS_XZ_SCALE), -32767, 32767);
        pos[i * 3 + 1] = clamp(Math.round((m.pos[i * 3 + 1] - yBase) / POS_Y_SCALE), -32767, 32767);
        pos[i * 3 + 2] = clamp(Math.round((m.pos[i * 3 + 2] - this.cz) / POS_XZ_SCALE), -32767, 32767);
      }
      const useU32 = vc > 65535;
      const idxArr = useU32 ? new Uint32Array(m.idx) : new Uint16Array(m.idx);
      const a8Arr = new Uint8Array(m.a8);
      sections.push([`${prefix}_pos`, 'i16', pos]);
      sections.push([`${prefix}_idx`, useU32 ? 'u32' : 'u16', idxArr]);
      sections.push([`${prefix}_a8`, 'u8', a8Arr]);
      if (m.n16 > 0 && m.a16.length > 0) {
        const a16Arr = new Int16Array(m.a16.length);
        for (let i = 0; i < m.a16.length; i++) {
          a16Arr[i] = clamp(Math.round(m.a16[i] / UV_SCALE), -32767, 32767);
        }
        sections.push([`${prefix}_a16`, 'i16', a16Arr]);
      }
    };

    pushMesh('ground', this.ground);
    pushMesh('mark', this.mark);
    pushMesh('struct', this.struct);
    pushMesh('bldg', this.bldg);

    // Collision rings (collQ + collCnt)
    if (this.collRings.length > 0) {
      let totalPts = 0;
      for (const ring of this.collRings) totalPts += ring.length;
      const collQ = new Int16Array(totalPts * 2);
      const collCnt = new Uint16Array(this.collRings.length);
      let p = 0;
      for (let r = 0; r < this.collRings.length; r++) {
        const ring = this.collRings[r];
        collCnt[r] = ring.length;
        for (const pt of ring) {
          collQ[p++] = clamp(Math.round((pt.x - this.cx) / RING_SCALE), -32767, 32767);
          collQ[p++] = clamp(Math.round((pt.z - this.cz) / RING_SCALE), -32767, 32767);
        }
      }
      sections.push(['collQ', 'i16', collQ]);
      sections.push(['collCnt', 'u16', collCnt]);
    }

    // Trees (treeXZ + treeHK)
    if (this.trees.length > 0) {
      const n = this.trees.length;
      const treeXZ = new Int16Array(n * 2);
      const treeHK = new Uint8Array(n * 2);
      for (let i = 0; i < n; i++) {
        const tr = this.trees[i];
        treeXZ[i * 2] = clamp(Math.round((tr.x - this.cx) / TREE_SCALE), -32767, 32767);
        treeXZ[i * 2 + 1] = clamp(Math.round((tr.z - this.cz) / TREE_SCALE), -32767, 32767);
        treeHK[i] = clamp(Math.round(tr.h / TREE_HEIGHT_SCALE), 1, 255);
        treeHK[n + i] = tr.kind & 0xff;
      }
      sections.push(['treeXZ', 'i16', treeXZ]);
      sections.push(['treeHK', 'u8', treeHK]);
    }

    // Assemble FSB1 container matching src/world/tilefmt.cpp byte-for-byte
    const secMeta = {};
    const secBufs = [];
    let off = 0;
    for (const [name, t, arr] of sections) {
      if (!arr || arr.length === 0) continue;
      off = (off + 3) & ~3;
      const bytes = Buffer.from(arr.buffer, arr.byteOffset, arr.byteLength);
      secMeta[name] = { off, n: arr.length, t };
      secBufs.push({ off, bytes });
      off += bytes.length;
    }
    const payloadLen = (off + 3) & ~3;

    const headerObj = {
      v: 2,
      ix: this.ix,
      iz: this.iz,
      cx: this.cx,
      cz: this.cz,
      yBase,
      size: TILE_SIZE,
      terrainN: TERRAIN_N,
      terrainMin,
      terrainScale: TERRAIN_SCALE,
      coverN: COVER_N,
      signs: this.signs.slice(0, 128),
      objects: this.objects.slice(0, 256),
      clr: 1,
      sections: secMeta,
    };

    let jsonStr = JSON.stringify(headerObj);
    const pad = (4 - (Buffer.byteLength(jsonStr, 'utf8') & 3)) & 3;
    if (pad > 0) jsonStr += ' '.repeat(pad);
    const jsonBuf = Buffer.from(jsonStr, 'utf8');

    const out = Buffer.alloc(8 + jsonBuf.length + payloadLen, 0);
    out.write('FSB1', 0, 4, 'ascii');
    out.writeUInt32LE(jsonBuf.length, 4);
    jsonBuf.copy(out, 8);
    const base = 8 + jsonBuf.length;
    for (const sb of secBufs) {
      sb.bytes.copy(out, base + sb.off);
    }
    return out;
  }
}

function parseSpeedKmh(raw, cls, country) {
  if (raw) {
    const m = /^(\d+)/.exec(String(raw).trim());
    if (m) return clamp(Number(m[1]), 10, 140);
  }
  // Authentic national speed limits: Poland motorway 140, expressway/trunk 120; Czechia motorway 130, trunk 110
  if (cls === 0) return country === 'PL' ? 140 : 130;
  if (cls === 1) return 60;
  if (cls === 2) return country === 'PL' ? 120 : 110;
  if (cls === 3) return 60;
  if (cls === 4) return 90;
  if (cls === 6) return 70;
  if (cls <= 9) return 50;
  if (cls === 11) return 30;
  if (cls === 12) return 20;
  return 30;
}

function roadParams(tags, cls, country) {
  const onewayTag = tags.oneway;
  const isOneway =
    onewayTag === 'yes' ||
    onewayTag === '1' ||
    onewayTag === 'true' ||
    cls === 0 ||
    cls === 1 ||
    tags.junction === 'roundabout';
  const totalLanes = Math.max(1, Math.min(6, parseInt(tags.lanes, 10) || (cls === 0 ? 2 : cls === 2 ? 2 : cls <= 6 ? 2 : 1)));
  let lf, lb;
  if (isOneway) {
    lf = totalLanes;
    lb = 0;
  } else {
    lf = Math.max(1, Math.ceil(totalLanes / 2));
    lb = Math.max(1, Math.floor(totalLanes / 2));
  }
  const lw = cls <= 3 ? 3.65 : cls <= 7 ? 3.35 : cls <= 10 ? 3.0 : 2.75;
  const shoulder = cls <= 2 ? 1.4 : cls <= 6 ? 0.5 : 0.25;
  const w = (lf + lb) * lw + shoulder * 2;
  const speed = parseSpeedKmh(tags.maxspeed, cls, country);
  const surfTag = (tags.surface || '').toLowerCase();
  const mat =
    surfTag.includes('concrete') ? GM_CONCRETE :
    surfTag.includes('cobble') || surfTag.includes('sett') ? GM_SETT :
    surfTag.includes('paving') ? GM_PAVING :
    surfTag.includes('gravel') || surfTag.includes('compacted') ? GM_GRAVEL :
    GM_ASPHALT;
  const isBridge = tags.bridge === 'yes' || tags.bridge === 'viaduct' || Number(tags.layer || 0) > 0;
  const isUrban = cls >= 4 && cls <= 12;
  return { lf, lb, lw, w, speed, mat, isBridge, isUrban, isOneway };
}

function addRibbonSegment(tile, layerMesh, p0, p1, halfW, yOff0, yOff1, matAttr, nx = 0, ny = 1, nz = 0) {
  const dx = p1.x - p0.x;
  const dz = p1.z - p0.z;
  const len = Math.hypot(dx, dz);
  if (len < 0.05) return;
  const rx = -dz / len;
  const rz = dx / len;
  const v0 = layerMesh.vert(p0.x - rx * halfW, p0.y + yOff0, p0.z - rz * halfW, matAttr);
  const v1 = layerMesh.vert(p0.x + rx * halfW, p0.y + yOff0, p0.z + rz * halfW, matAttr);
  const v2 = layerMesh.vert(p1.x + rx * halfW, p1.y + yOff1, p1.z + rz * halfW, matAttr);
  const v3 = layerMesh.vert(p1.x - rx * halfW, p1.y + yOff1, p1.z - rz * halfW, matAttr);
  // Upward-facing counter-clockwise winding in +Y up, +X east, +Z south right-handed coords
  layerMesh.quad(v0, v3, v2, v1);
}

function addWallQuad(mesh, x0, y0, z0, x1, y1, z1, x2, y2, z2, x3, y3, z3, a8, a16_0, a16_1, a16_2, a16_3) {
  const v0 = mesh.vert(x0, y0, z0, a8, a16_0);
  const v1 = mesh.vert(x1, y1, z1, a8, a16_1);
  const v2 = mesh.vert(x2, y2, z2, a8, a16_2);
  const v3 = mesh.vert(x3, y3, z3, a8, a16_3);
  mesh.quad(v0, v1, v2, v3);
}

function ringSignedArea(pts) {
  let a = 0;
  for (let i = 0; i < pts.length; i++) {
    const p = pts[i];
    const q = pts[(i + 1) % pts.length];
    a += p.x * q.z - q.x * p.z;
  }
  return a * 0.5;
}

/** Simple ear-clipping triangulator for 2D XZ building roofs (handles concave footprints cleanly). */
function triangulateXZ(pts) {
  const n = pts.length;
  if (n < 3) return [];
  if (n === 3) return [0, 1, 2];
  const idx = [];
  for (let i = 0; i < n; i++) idx.push(i);
  const tris = [];
  const ccw = ringSignedArea(pts) < 0; // in XZ (+X right, +Z down), signedArea < 0 is CCW
  const cross2 = (a, b, c) => (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
  const ptInTri = (p, a, b, c) => {
    const d1 = cross2(a, b, p), d2 = cross2(b, c, p), d3 = cross2(c, a, p);
    const hasNeg = d1 < 0 || d2 < 0 || d3 < 0;
    const hasPos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(hasNeg && hasPos);
  };
  let guard = n * n;
  while (idx.length > 3 && guard-- > 0) {
    let clipped = false;
    for (let i = 0; i < idx.length; i++) {
      const ia = idx[(i + idx.length - 1) % idx.length];
      const ib = idx[i];
      const ic = idx[(i + 1) % idx.length];
      const a = pts[ia], b = pts[ib], c = pts[ic];
      const cr = cross2(a, b, c);
      if (ccw ? cr >= -1e-6 : cr <= 1e-6) continue;
      let hasInside = false;
      for (let j = 0; j < idx.length; j++) {
        const id = idx[j];
        if (id === ia || id === ib || id === ic) continue;
        if (ptInTri(pts[id], a, b, c)) {
          hasInside = true;
          break;
        }
      }
      if (hasInside) continue;
      if (ccw) tris.push(ia, ib, ic);
      else tris.push(ia, ic, ib);
      idx.splice(i, 1);
      clipped = true;
      break;
    }
    if (!clipped) break;
  }
  if (idx.length === 3) {
    if (ccw) tris.push(idx[0], idx[1], idx[2]);
    else tris.push(idx[0], idx[2], idx[1]);
  }
  return tris;
}

const PL_WALL_PALETTE = [
  [234, 226, 210],
  [224, 214, 196],
  [238, 232, 220],
  [212, 196, 174],
  [226, 206, 182],
  [196, 152, 122],
  [216, 218, 214],
];

const CZ_WALL_PALETTE = [
  [236, 206, 146], // Classic Prague ochre
  [226, 176, 134], // Warm terracotta plaster
  [240, 228, 200], // Bohemian cream
  [218, 156, 128], // Rose-ochre Nusle facade
  [232, 216, 174], // Pale butter-yellow
  [224, 210, 192], // Sandstone stucco
];

const ROOF_TILE_PALETTE = [
  [158, 72, 48],
  [142, 64, 44],
  [172, 84, 54],
  [120, 58, 44],
];

function classifyBuilding(tags, area, country, seed) {
  const b = (tags.building || 'yes').toLowerCase();
  const levels = parseFloat(tags['building:levels']) || 0;
  const rawH = parseFloat(tags.height) || 0;
  let height = rawH > 0 ? rawH : levels > 0 ? levels * 3.2 + 1.2 : 0;
  let style = BS_WALL_HOUSE;
  let roofStyle = BS_ROOF_TILES;
  if (b === 'commercial' || b === 'retail' || b === 'office' || b === 'industrial' || b === 'warehouse') {
    style = BS_WALL_COMMERCIAL;
    roofStyle = BS_ROOF_FLAT;
    if (!height) height = b === 'office' ? 18.0 : 8.5;
  } else if (b === 'public' || b === 'civic' || b === 'school' || b === 'university' || b === 'hospital' || b === 'train_station') {
    style = BS_WALL_PUBLIC;
    roofStyle = BS_ROOF_FLAT;
    if (!height) height = 14.0;
  } else if (b === 'church' || b === 'cathedral') {
    style = BS_WALL_CHURCH;
    roofStyle = BS_ROOF_TILES;
    if (!height) height = 18.0;
  } else if (b === 'garage' || b === 'shed' || area < 35) {
    style = BS_WALL_GARAGE;
    roofStyle = BS_ROOF_FLAT;
    if (!height) height = 3.4;
  } else if (b === 'apartments' || area > 260) {
    style = BS_WALL_HOUSE;
    roofStyle = country === 'CZ' ? BS_ROOF_TILES : (seed > 0.55 ? BS_ROOF_FLAT : BS_ROOF_TILES);
    if (!height) height = country === 'CZ' ? 15.5 : 14.0;
  } else {
    if (!height) height = 7.5 + seed * 4.5;
  }
  height = clamp(height, 3.0, 95.0);
  const pal = country === 'CZ' ? CZ_WALL_PALETTE : PL_WALL_PALETTE;
  const wallCol = style === BS_WALL_COMMERCIAL
    ? [206, 210, 214]
    : pal[Math.floor(seed * pal.length) % pal.length];
  const roofCol = roofStyle === BS_ROOF_TILES
    ? ROOF_TILE_PALETTE[Math.floor(seed * 97) % ROOF_TILE_PALETTE.length]
    : [118, 120, 122];
  return { style, roofStyle, height, wallCol, roofCol };
}

function landuseToCover(tags) {
  if (tags.natural === 'water' || tags.waterway === 'riverbank' || tags.waterway === 'river' || tags.waterway === 'canal') {
    return COVER_WATER;
  }
  if (tags.natural === 'wood' || tags.landuse === 'forest') return COVER_FOREST;
  if (tags.natural === 'scrub') return COVER_SCRUB;
  if (tags.landuse === 'farmland') return COVER_FARMLAND;
  if (tags.landuse === 'meadow' || tags.natural === 'grassland') return COVER_MEADOW;
  if (tags.landuse === 'grass' || tags.leisure === 'park') return COVER_GRASS;
  if (tags.leisure === 'pitch') return COVER_PITCH;
  if (tags.landuse === 'residential') return COVER_RESIDENTIAL;
  if (tags.landuse === 'commercial' || tags.landuse === 'retail') return COVER_COMMERCIAL;
  if (tags.landuse === 'industrial') return COVER_INDUSTRIAL;
  if (tags.landuse === 'railway') return COVER_RAILWAY;
  return -1;
}

function parseArgs(argv) {
  const opts = {
    shard: 'world-pl',
    cacheDir: '/home/user/.gemini/antigravity/brain/3ff3d25e-54d7-4226-b466-0516791bc6d6/scratch/osm_cache',
    workDir: '',
  };
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === '--shard' && i + 1 < argv.length) opts.shard = argv[++i];
    else if (argv[i] === '--cache-dir' && i + 1 < argv.length) opts.cacheDir = resolve(argv[++i]);
    else if (argv[i] === '--work-dir' && i + 1 < argv.length) opts.workDir = resolve(argv[++i]);
  }
  if (!opts.workDir) {
    opts.workDir = resolve(`/home/user/.gemini/antigravity/brain/3ff3d25e-54d7-4226-b466-0516791bc6d6/scratch/work_${opts.shard}`);
  }
  return opts;
}

function buildShard(shardId, cacheDir, workDir) {
  const cfg = SHARD_CONFIG[shardId];
  if (!cfg) throw new Error(`Unknown shard: ${shardId}`);
  const t0 = Date.now();
  const tilesDir = join(workDir, 'tiles');
  const chunksDir = join(workDir, 'chunks');
  mkdirSync(tilesDir, { recursive: true });
  mkdirSync(chunksDir, { recursive: true });

  const tiles = new Map();
  const getTile = (ix, iz) => {
    const key = `${ix}_${iz}`;
    let t = tiles.get(key);
    if (!t) {
      t = new TileBuilder(ix, iz, cfg.country);
      tiles.set(key, t);
    }
    return t;
  };
  const tileForPoint = (wx, wz) => getTile(gridIndex(wx, TILE_SIZE), gridIndex(wz, TILE_SIZE));

  // Road network graph (for 4 km chunks and Tier-1 backbone)
  const osmNodeToNetId = new Map();
  const netNodes = []; // { id, x, y, z, o, arms: [], isSignal }
  const netEdges = []; // { id, a, b, c, p, lf, lb, lw, w, mf, mb, f, o, n, r, s, sl, sr, len }
  const seenRoadWays = new Set();
  const seenBuildings = new Set();
  const discoveredPlaces = [...cfg.places].map((p) => {
    const w = lccEurasiaLatLonToWorld(p.lat, p.lon);
    return { name: p.name, kind: p.kind, x: Math.round(w.x * 10) / 10, z: Math.round(w.z * 10) / 10 };
  });

  const getOrCreateNetNode = (osmId, wx, wz, wy, isSignal = false) => {
    let nid = osmNodeToNetId.get(osmId);
    if (nid === undefined) {
      nid = netNodes.length;
      osmNodeToNetId.set(osmId, nid);
      netNodes.push({ id: nid, x: wx, y: wy, z: wz, o: osmId, arms: [], isSignal });
    } else if (isSignal) {
      netNodes[nid].isSignal = true;
    }
    return nid;
  };

  let stats = { roads: 0, rails: 0, buildings: 0, waterWays: 0, landusePolys: 0, signs: 0, objects: 0 };

  // Process full playable zones first (generates 500 m .fsb tiles + road chunks + backbone)
  for (const zoneId of cfg.fullZones) {
    const p = join(cacheDir, `${zoneId}.json`);
    if (!existsSync(p)) throw new Error(`Missing OSM cache file: ${p}`);
    const doc = JSON.parse(readFileSync(p, 'utf8'));
    const nodePos = new Map();
    const signalNodes = new Set();
    const stopNodes = [];
    const crossingNodes = [];

    for (const el of doc.elements) {
      if (el.type !== 'node') continue;
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      const y = sampleElevation(w.x, w.z, cfg.country);
      nodePos.set(el.id, { x: w.x, y, z: w.z, tags: el.tags || null });
      const tags = el.tags;
      if (!tags) continue;
      if (tags.highway === 'traffic_signals') signalNodes.add(el.id);
      if (tags.highway === 'bus_stop' || tags.railway === 'tram_stop') {
        stopNodes.push({ x: w.x, y, z: w.z, name: tags.name || '' });
      }
      if (tags.highway === 'crossing') {
        crossingNodes.push({ x: w.x, y, z: w.z });
      }
      if (tags.place && tags.name && ['city', 'town', 'suburb', 'village'].includes(tags.place)) {
        discoveredPlaces.push({ name: tags.name, kind: tags.place === 'suburb' ? 'town' : tags.place, x: Math.round(w.x * 10) / 10, z: Math.round(w.z * 10) / 10 });
      }
    }

    const ways = doc.elements.filter((e) => e.type === 'way' && Array.isArray(e.nodes) && e.nodes.length >= 2);

    // Pass 1: Landuse & Water polygons onto 250x250 cover raster
    for (const w of ways) {
      const tags = w.tags || {};
      const cov = landuseToCover(tags);
      if (cov < 0) continue;
      const pts = [];
      for (const nid of w.nodes) {
        const np = nodePos.get(nid);
        if (np) pts.push(np);
      }
      if (pts.length < 2) continue;
      const isClosed = w.nodes[0] === w.nodes[w.nodes.length - 1] && pts.length >= 4;
      if (isClosed) {
        let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
        for (const pt of pts) {
          if (pt.x < minX) minX = pt.x;
          if (pt.x > maxX) maxX = pt.x;
          if (pt.z < minZ) minZ = pt.z;
          if (pt.z > maxZ) maxZ = pt.z;
        }
        const ix0 = gridIndex(minX, TILE_SIZE), ix1 = gridIndex(maxX, TILE_SIZE);
        const iz0 = gridIndex(minZ, TILE_SIZE), iz1 = gridIndex(maxZ, TILE_SIZE);
        if ((ix1 - ix0 + 1) * (iz1 - iz0 + 1) <= 64) {
          for (let iz = iz0; iz <= iz1; iz++) {
            for (let ix = ix0; ix <= ix1; ix++) {
              getTile(ix, iz).paintCoverPoly(pts, cov);
            }
          }
          stats.landusePolys++;
        }
      } else if (cov === COVER_WATER) {
        const radius = tags.waterway === 'river' ? 28.0 : tags.waterway === 'canal' ? 14.0 : 5.0;
        for (let i = 0; i + 1 < pts.length; i++) {
          const a = pts[i], b = pts[i + 1];
          const d = Math.hypot(b.x - a.x, b.z - a.z);
          const steps = Math.max(1, Math.ceil(d / 12.0));
          for (let s = 0; s <= steps; s++) {
            const t = s / steps;
            const px = a.x + (b.x - a.x) * t;
            const pz = a.z + (b.z - a.z) * t;
            tileForPoint(px, pz).paintCoverDisk(px, pz, radius, COVER_WATER);
          }
        }
        stats.waterWays++;
      }
    }

    // Pass 2: Railways & Tramways
    for (const w of ways) {
      const tags = w.tags || {};
      if (!tags.railway || !['rail', 'tram', 'light_rail'].includes(tags.railway)) continue;
      const pts = [];
      for (const nid of w.nodes) {
        const np = nodePos.get(nid);
        if (np) pts.push(np);
      }
      if (pts.length < 2) continue;
      const isTram = tags.railway === 'tram';
      const halfW = isTram ? 1.55 : 2.6;
      for (let i = 0; i + 1 < pts.length; i++) {
        const a = pts[i], b = pts[i + 1];
        const mx = 0.5 * (a.x + b.x), mz = 0.5 * (a.z + b.z);
        const tile = tileForPoint(mx, mz);
        const yOff = isTram ? 0.05 : 0.08;
        addRibbonSegment(tile, tile.ground, a, b, halfW, yOff, yOff, [isTram ? GM_PAVING : GM_RAIL_BALLAST]);
        // Twin steel rails in struct mesh
        const dx = b.x - a.x, dz = b.z - a.z;
        const len = Math.hypot(dx, dz);
        if (len > 0.2) {
          const rx = -dz / len, rz = dx / len;
          for (const gOff of [-0.718, 0.718]) {
            const ra = { x: a.x + rx * gOff, y: a.y, z: a.z + rz * gOff };
            const rb = { x: b.x + rx * gOff, y: b.y, z: b.z + rz * gOff };
            addRibbonSegment(tile, tile.struct, ra, rb, 0.06, yOff + 0.06, yOff + 0.06, [95, 100, 108]);
          }
        }
        tile.paintCoverDisk(mx, mz, halfW + 1.5, COVER_RAILWAY);
      }
      stats.rails++;
    }

    // Pass 3: Roads (tiles + road network chunks + backbone graph)
    for (const w of ways) {
      const tags = w.tags || {};
      if (!tags.highway || !(tags.highway in CLS_BY_HIGHWAY)) continue;
      if (seenRoadWays.has(w.id)) continue;
      seenRoadWays.add(w.id);

      const cls = CLS_BY_HIGHWAY[tags.highway];
      const rp = roadParams(tags, cls, cfg.country);
      const pts = [];
      const osmIds = [];
      for (const nid of w.nodes) {
        const np = nodePos.get(nid);
        if (np) {
          pts.push(np);
          osmIds.push(nid);
        }
      }
      if (pts.length < 2) continue;

      // Check if bridge deck sits high (e.g. Prague Nusle Bridge across Nusle Valley at ~232.5 m)
      const bridgeLift = (pt) => {
        if (!rp.isBridge) return 0.06;
        if (cfg.country === 'CZ') {
          const dNusle = Math.hypot(pt.x - TOPO.pragueNusle.x, pt.z - TOPO.pragueNusle.z);
          if (dNusle < 380.0 && pt.y < 228.0) {
            return Math.max(0.15, 232.5 - pt.y);
          }
        }
        if (cfg.country === 'PL') {
          const dOder = Math.hypot(pt.x - TOPO.swieckoOder.x, pt.z - TOPO.swieckoOder.z);
          if (dOder < 260.0) return Math.max(5.0, 32.0 - pt.y);
        }
        return 3.8;
      };

      const halfW = rp.w * 0.5;
      let totalLen = 0;
      const flatP = [];
      for (let i = 0; i < pts.length; i++) {
        const lift = bridgeLift(pts[i]);
        flatP.push(
          Math.round(pts[i].x * 100) / 100,
          Math.round((pts[i].y + lift) * 100) / 100,
          Math.round(pts[i].z * 100) / 100,
        );
      }

      for (let i = 0; i + 1 < pts.length; i++) {
        const a = pts[i], b = pts[i + 1];
        const segLen = Math.hypot(b.x - a.x, b.z - a.z);
        if (segLen < 0.05) continue;
        totalLen += segLen;
        const yOffA = bridgeLift(a);
        const yOffB = bridgeLift(b);
        const mx = 0.5 * (a.x + b.x), mz = 0.5 * (a.z + b.z);
        const tile = tileForPoint(mx, mz);

        // Carriageway ribbon
        addRibbonSegment(tile, tile.ground, a, b, halfW, yOffA, yOffB, [rp.mat]);
        tile.paintCoverDisk(mx, mz, halfW + 1.5, COVER_ASPHALT);

        // Urban sidewalks flanking carriageway
        if (rp.isUrban && !rp.isBridge) {
          const dx = b.x - a.x, dz = b.z - a.z;
          const rx = -dz / segLen, rz = dx / segLen;
          const swW = 1.8;
          for (const side of [-1, 1]) {
            const off = side * (halfW + swW * 0.5);
            const sa = { x: a.x + rx * off, y: a.y, z: a.z + rz * off };
            const sb = { x: b.x + rx * off, y: b.y, z: b.z + rz * off };
            addRibbonSegment(tile, tile.ground, sa, sb, swW * 0.5, 0.16, 0.16, [GM_SIDEWALK]);
          }
        }

        // White center/edge paint markings on motorway..tertiary
        if (cls <= 8) {
          addRibbonSegment(tile, tile.mark, a, b, 0.10, yOffA + 0.03, yOffB + 0.03, [GM_PAINT_WHITE]);
          if (cls <= 4) {
            const dx = b.x - a.x, dz = b.z - a.z;
            const rx = -dz / segLen, rz = dx / segLen;
            for (const side of [-1, 1]) {
              const off = side * (halfW - 0.35);
              const ea = { x: a.x + rx * off, y: a.y, z: a.z + rz * off };
              const eb = { x: b.x + rx * off, y: b.y, z: b.z + rz * off };
              addRibbonSegment(tile, tile.mark, ea, eb, 0.11, yOffA + 0.03, yOffB + 0.03, [GM_PAINT_WHITE]);
            }
          }
        }

        // Guardrails on motorways/bridges
        if (cls <= 2 || rp.isBridge) {
          const dx = b.x - a.x, dz = b.z - a.z;
          const rx = -dz / segLen, rz = dx / segLen;
          const col = rp.isBridge ? [168, 170, 174] : [182, 188, 194];
          for (const side of [-1, 1]) {
            const off = side * (halfW + 0.25);
            const ga = { x: a.x + rx * off, y: a.y, z: a.z + rz * off };
            const gb = { x: b.x + rx * off, y: b.y, z: b.z + rz * off };
            addRibbonSegment(tile, tile.struct, ga, gb, 0.18, yOffA + 0.85, yOffB + 0.85, col);
          }
        }
      }

      // Periodically place roadside speed signs & street lamps
      if (pts.length >= 2 && totalLen > 45.0) {
        const p0 = pts[0], p1 = pts[1];
        const yaw = Math.atan2(p1.x - p0.x, -(p1.z - p0.z));
        const t0Tile = tileForPoint(p0.x, p0.z);
        if (cls === 0 || cls === 2) {
          if (t0Tile.signs.length < 48) {
            t0Tile.signs.push({
              x: Math.round(p0.x * 100) / 100,
              y: Math.round(p0.y * 100) / 100,
              z: Math.round(p0.z * 100) / 100,
              yaw: Math.round(yaw * 1000) / 1000,
              s: [cls === 0 ? '330.1' : `274-${rp.speed}`],
              h: 2.2,
              big: 1,
            });
            stats.signs++;
          }
        } else if (rp.isUrban && t0Tile.objects.length < 96 && (w.id % 3 === 0)) {
          const dx = p1.x - p0.x, dz = p1.z - p0.z;
          const l = Math.hypot(dx, dz) || 1;
          t0Tile.objects.push({
            k: 'lamp',
            x: Math.round((p0.x - (dz / l) * (halfW + 1.2)) * 100) / 100,
            y: Math.round(p0.y * 100) / 100,
            z: Math.round((p0.z + (dx / l) * (halfW + 1.2)) * 100) / 100,
            yaw: Math.round(yaw * 1000) / 1000,
          });
          stats.objects++;
        }
      }

      // Register in DriveSim road network graph
      const aNode = getOrCreateNetNode(osmIds[0], pts[0].x, pts[0].z, pts[0].y + bridgeLift(pts[0]), signalNodes.has(osmIds[0]));
      const bNode = getOrCreateNetNode(
        osmIds[osmIds.length - 1],
        pts[pts.length - 1].x,
        pts[pts.length - 1].z,
        pts[pts.length - 1].y + bridgeLift(pts[pts.length - 1]),
        signalNodes.has(osmIds[osmIds.length - 1]),
      );
      if (aNode !== bNode && totalLen >= 0.5) {
        const eid = netEdges.length;
        let flags = 64; // EF_MARKED
        if (rp.isBridge) flags |= 1;
        if (tags.tunnel === 'yes') flags |= 2;
        if (tags.junction === 'roundabout') flags |= 4;
        if (cls % 2 === 1 && cls <= 9) flags |= 8;
        if (rp.isUrban) flags |= 16 | 256;
        if (cls <= 4) flags |= 128;
        if (cls <= 2) flags |= 1024;
        netEdges.push({
          id: eid,
          a: aNode,
          b: bNode,
          c: cls,
          p: flatP,
          lf: rp.lf,
          lb: rp.lb,
          lw: rp.lw,
          w: Math.round(rp.w * 100) / 100,
          mf: rp.speed,
          mb: rp.lb > 0 ? rp.speed : 0,
          f: flags,
          o: w.id,
          n: tags.name || '',
          r: tags.ref || '',
          s: rp.mat <= 6 ? rp.mat : 0,
          sl: rp.isUrban ? 1.8 : 0,
          sr: rp.isUrban ? 1.8 : 0,
          len: totalLen,
        });
        netNodes[aNode].arms.push({ e: eid, r: cls <= 4 ? 0 : 1, g: -1, sl: 0 });
        netNodes[bNode].arms.push({ e: eid, r: cls <= 4 ? 0 : 1, g: -1, sl: 0 });
      }
      stats.roads++;
    }

    // Pass 4: Real OSM Buildings (extruded walls + triangulated roofs + collision rings)
    for (const w of ways) {
      const tags = w.tags || {};
      if (!tags.building || seenBuildings.has(w.id)) continue;
      seenBuildings.add(w.id);

      const rawPts = [];
      for (const nid of w.nodes) {
        const np = nodePos.get(nid);
        if (np) rawPts.push(np);
      }
      if (rawPts.length < 4) continue;
      // Drop closing duplicate vertex
      if (rawPts[0].x === rawPts[rawPts.length - 1].x && rawPts[0].z === rawPts[rawPts.length - 1].z) {
        rawPts.pop();
      }
      if (rawPts.length < 3) continue;
      // Cap ultra-complex footprints to 40 vertices
      const pts = rawPts.length > 40 ? rawPts.filter((_, i) => i % Math.ceil(rawPts.length / 32) === 0) : rawPts;
      if (pts.length < 3) continue;

      const area = Math.abs(ringSignedArea(pts));
      if (area < 9.0) continue;

      let cx = 0, cz = 0, minY = Infinity;
      for (const pt of pts) {
        cx += pt.x;
        cz += pt.z;
        if (pt.y < minY) minY = pt.y;
      }
      cx /= pts.length;
      cz /= pts.length;
      const tile = tileForPoint(cx, cz);

      // Avoid overflowing u16 vertex budget per tile
      if (tile.bldg.vertCount > 52000) continue;

      const seed = hash2i(Math.round(cx), Math.round(cz), 101);
      const { style, roofStyle, height, wallCol, roofCol } = classifyBuilding(tags, area, cfg.country, seed);
      const yBot = minY - 1.4;
      const yTop = minY + height;

      // Ensure counter-clockwise orientation in XZ for outward-facing wall normals
      const ring = ringSignedArea(pts) < 0 ? pts : [...pts].reverse();

      for (let i = 0; i < ring.length; i++) {
        const p0 = ring[i];
        const p1 = ring[(i + 1) % ring.length];
        const segL = Math.hypot(p1.x - p0.x, p1.z - p0.z);
        if (segL < 0.3) continue;
        const shadeF = 0.92 + 0.08 * Math.abs((p1.z - p0.z) / segL);
        const a8 = [
          style,
          Math.min(255, Math.round(wallCol[0] * shadeF)),
          Math.min(255, Math.round(wallCol[1] * shadeF)),
          Math.min(255, Math.round(wallCol[2] * shadeF)),
        ];
        addWallQuad(
          tile.bldg,
          p0.x, yBot, p0.z,
          p1.x, yBot, p1.z,
          p1.x, yTop, p1.z,
          p0.x, yTop, p0.z,
          a8,
          [0, 0, segL, height],
          [segL, 0, segL, height],
          [segL, height, segL, height],
          [0, height, segL, height],
        );
      }

      // Roof polygon
      const tris = triangulateXZ(ring);
      if (tris.length >= 3) {
        const rA8 = [roofStyle, roofCol[0], roofCol[1], roofCol[2]];
        const baseV = tile.bldg.vertCount;
        for (const pt of ring) {
          tile.bldg.vert(pt.x, yTop, pt.z, rA8, [pt.x - cx, pt.z - cz, 0, 0]);
        }
        for (let t = 0; t + 2 < tris.length; t += 3) {
          tile.bldg.tri(baseV + tris[t], baseV + tris[t + 1], baseV + tris[t + 2]);
        }
      }

      if (tile.collRings.length < 400) {
        tile.collRings.push(ring.map((pt) => ({ x: pt.x, z: pt.z })));
      }
      stats.buildings++;
    }

    // Pass 5: Bus/Tram stops & pedestrian crossing signs
    for (const st of stopNodes) {
      const tile = tileForPoint(st.x, st.z);
      if (tile.objects.length < 200) {
        tile.objects.push({
          k: 'bus_stop',
          x: Math.round(st.x * 100) / 100,
          y: Math.round(st.y * 100) / 100,
          z: Math.round(st.z * 100) / 100,
          p: st.name.slice(0, 48),
        });
        stats.objects++;
      }
    }
    for (const cr of crossingNodes) {
      const tile = tileForPoint(cr.x, cr.z);
      if (tile.signs.length < 110) {
        tile.signs.push({
          x: Math.round(cr.x * 100) / 100,
          y: Math.round(cr.y * 100) / 100,
          z: Math.round(cr.z * 100) / 100,
          yaw: 0,
          s: ['350'],
          h: 2.1,
          big: 0,
        });
        stats.signs++;
      }
    }
  }

  // Process corridor backbone-only OSM zones (adds highway routing graph across full A2 / D8-D1 corridor)
  for (const zoneId of cfg.backboneZones) {
    const p = join(cacheDir, `${zoneId}.json`);
    if (!existsSync(p)) continue;
    const doc = JSON.parse(readFileSync(p, 'utf8'));
    const nodePos = new Map();
    for (const el of doc.elements) {
      if (el.type !== 'node') continue;
      const w = lccEurasiaLatLonToWorld(el.lat, el.lon);
      nodePos.set(el.id, { x: w.x, y: sampleElevation(w.x, w.z, cfg.country), z: w.z });
      if (el.tags?.place && el.tags?.name && ['city', 'town'].includes(el.tags.place)) {
        discoveredPlaces.push({ name: el.tags.name, kind: el.tags.place, x: Math.round(w.x * 10) / 10, z: Math.round(w.z * 10) / 10 });
      }
    }
    for (const w of doc.elements) {
      if (w.type !== 'way' || !w.tags?.highway || !(w.tags.highway in CLS_BY_HIGHWAY)) continue;
      if (seenRoadWays.has(w.id)) continue;
      const cls = CLS_BY_HIGHWAY[w.tags.highway];
      if (cls > 7) continue;
      seenRoadWays.add(w.id);
      const pts = [];
      const osmIds = [];
      for (const nid of w.nodes) {
        const np = nodePos.get(nid);
        if (np) {
          pts.push(np);
          osmIds.push(nid);
        }
      }
      if (pts.length < 2) continue;
      const rp = roadParams(w.tags, cls, cfg.country);
      let len = 0;
      const flatP = [];
      for (let i = 0; i < pts.length; i++) {
        flatP.push(Math.round(pts[i].x * 100) / 100, Math.round(pts[i].y * 100) / 100, Math.round(pts[i].z * 100) / 100);
        if (i > 0) len += Math.hypot(pts[i].x - pts[i - 1].x, pts[i].z - pts[i - 1].z);
      }
      if (len < 0.5) continue;
      const aNode = getOrCreateNetNode(osmIds[0], pts[0].x, pts[0].z, pts[0].y, false);
      const bNode = getOrCreateNetNode(osmIds[osmIds.length - 1], pts[pts.length - 1].x, pts[pts.length - 1].z, pts[pts.length - 1].y, false);
      if (aNode === bNode) continue;
      const eid = netEdges.length;
      netEdges.push({
        id: eid,
        a: aNode,
        b: bNode,
        c: cls,
        p: flatP,
        lf: rp.lf,
        lb: rp.lb,
        lw: rp.lw,
        w: Math.round(rp.w * 100) / 100,
        mf: rp.speed,
        mb: rp.lb > 0 ? rp.speed : 0,
        f: 64 | 128 | (cls <= 2 ? 1024 : 0),
        o: w.id,
        n: w.tags.name || '',
        r: w.tags.ref || '',
        s: 0,
        sl: 0,
        sr: 0,
        len,
      });
      netNodes[aNode].arms.push({ e: eid, r: 0, g: -1, sl: 0 });
      netNodes[bNode].arms.push({ e: eid, r: 0, g: -1, sl: 0 });
    }
  }

  // Write all 500 m .fsb tiles (compressed .fsb.gz)
  let tileCount = 0;
  let totalFsbBytes = 0;
  const macroCellsTouched = new Set();
  for (const tile of tiles.values()) {
    // Scatter deterministic forest trees on COVER_FOREST cells (lightweight runtime instancing, NOT baked GLB)
    for (let j = 4; j < COVER_N; j += 14) {
      for (let i = 4; i < COVER_N; i += 14) {
        if (tile.cov[j * COVER_N + i] === COVER_FOREST && tile.trees.length < 180) {
          const tx = tile.minX + (i + 0.5) * (TILE_SIZE / COVER_N);
          const tz = tile.minZ + (j + 0.5) * (TILE_SIZE / COVER_N);
          const r = hash2i(tile.ix * 31 + i, tile.iz * 37 + j, 77);
          tile.trees.push({ x: tx, z: tz, h: 10.0 + r * 10.0, kind: Math.floor(r * 4) });
        }
      }
    }
    const rawFsb = tile.packFsb();
    const gzFsb = gzipSync(rawFsb, { level: 6 });
    writeFileSync(join(tilesDir, `${tile.ix}_${tile.iz}.fsb.gz`), gzFsb);
    totalFsbBytes += gzFsb.length;
    tileCount++;
    const mx = Math.floor(tile.ix / MACRO_TILES);
    const mz = Math.floor(tile.iz / MACRO_TILES);
    macroCellsTouched.add(`${mx}_${mz}`);
  }

  // Partition road network into 4 km chunks (w/<cx>_<cz>.json.gz) for active macro-cells
  const chunks = new Map();
  const getChunk = (cx, cz) => {
    const key = `${cx}_${cz}`;
    let ch = chunks.get(key);
    if (!ch) {
      ch = { cx, cz, nodeIds: new Set(), edgeIds: new Set() };
      chunks.set(key, ch);
    }
    return ch;
  };
  for (const e of netEdges) {
    const na = netNodes[e.a];
    const nb = netNodes[e.b];
    const cxA = gridIndex(na.x, CHUNK_SIZE), czA = gridIndex(na.z, CHUNK_SIZE);
    const cxB = gridIndex(nb.x, CHUNK_SIZE), czB = gridIndex(nb.z, CHUNK_SIZE);
    const mxA = Math.floor(cxA / 4), mzA = Math.floor(czA / 4);
    const mxB = Math.floor(cxB / 4), mzB = Math.floor(czB / 4);
    if (macroCellsTouched.has(`${mxA}_${mzA}`)) {
      const ch = getChunk(cxA, czA);
      ch.edgeIds.add(e.id);
      ch.nodeIds.add(e.a);
      ch.nodeIds.add(e.b);
    }
    if ((cxB !== cxA || czB !== czA) && macroCellsTouched.has(`${mxB}_${mzB}`)) {
      const ch = getChunk(cxB, czB);
      ch.edgeIds.add(e.id);
      ch.nodeIds.add(e.a);
      ch.nodeIds.add(e.b);
    }
  }

  let chunkCount = 0;
  for (const ch of chunks.values()) {
    const nodesArr = [];
    for (const nid of ch.nodeIds) {
      const nd = netNodes[nid];
      nodesArr.push([
        nd.id,
        {
          x: Math.round(nd.x * 100) / 100,
          y: Math.round(nd.y * 100) / 100,
          z: Math.round(nd.z * 100) / 100,
          t: nd.isSignal ? 3 : nd.arms.length > 2 ? 2 : 0,
          arms: nd.arms,
          o: nd.o,
          gx: 0,
          gz: 0,
          fr: nd.arms.map(() => 0),
        },
      ]);
    }
    const edgesArr = [];
    for (const eid of ch.edgeIds) {
      const e = netEdges[eid];
      edgesArr.push([
        e.id,
        {
          a: e.a,
          b: e.b,
          c: e.c,
          p: e.p,
          lf: e.lf,
          lb: e.lb,
          lw: e.lw,
          w: e.w,
          mf: e.mf,
          mb: e.mb,
          f: e.f,
          ca: 0,
          cb: 0,
          o: e.o,
          n: e.n,
          r: e.r,
          s: e.s,
          sl: e.sl,
          sr: e.sr,
        },
      ]);
    }
    const chunkObj = { v: 1, nodes: nodesArr, edges: edgesArr, signals: [] };
    writeFileSync(join(chunksDir, `${ch.cx}_${ch.cz}.json.gz`), gzipSync(Buffer.from(JSON.stringify(chunkObj)), { level: 6 }));
    chunkCount++;
  }

  // Write routes.json (Format C) for tools/germany/build-backbone.mjs
  const bbNodes = [];
  const bbNodeUsed = new Set();
  const bbEdges = [];
  for (const e of netEdges) {
    if (e.c > 7) continue;
    bbNodeUsed.add(e.a);
    bbNodeUsed.add(e.b);
    bbEdges.push({
      id: e.id,
      a: e.a,
      b: e.b,
      cls: e.c,
      lf: e.lf,
      lb: e.lb,
      mf: e.mf,
      mb: e.mb,
      len: Math.round(e.len * 10) / 10,
    });
  }
  for (const nid of bbNodeUsed) {
    const nd = netNodes[nid];
    bbNodes.push({ id: nd.id, x: Math.round(nd.x * 100) / 100, z: Math.round(nd.z * 100) / 100 });
  }
  writeFileSync(join(workDir, 'routes.json'), JSON.stringify({ nodes: bbNodes, edges: bbEdges }));

  // Write map.json (places + spawns) for pack-macro-cell.mjs
  const spawnsProjected = cfg.spawns.map((s) => {
    const w = lccEurasiaLatLonToWorld(s.lat, s.lon);
    return {
      name: s.name,
      x: Math.round(w.x * 10) / 10,
      z: Math.round(w.z * 10) / 10,
      yaw: s.yaw,
      kind: s.kind,
    };
  });
  writeFileSync(
    join(workDir, 'map.json'),
    JSON.stringify({ name: cfg.name, places: discoveredPlaces, spawns: spawnsProjected }, null, 2),
  );

  const elapsed = ((Date.now() - t0) / 1000).toFixed(2);
  console.log(
    `[BUILD ${shardId}] ${tileCount} tiles (${(totalFsbBytes / (1024 * 1024)).toFixed(2)} MB .fsb.gz), ` +
      `${macroCellsTouched.size} macro-cells (${[...macroCellsTouched].sort().join(', ')}), ` +
      `${chunkCount} 4km road chunks, ${bbEdges.length} backbone edges, ` +
      `roads=${stats.roads}, rails=${stats.rails}, bldgs=${stats.buildings}, signs=${stats.signs}, objects=${stats.objects} in ${elapsed} s`,
  );
}

const opts = parseArgs(process.argv.slice(2));
buildShard(opts.shard, opts.cacheDir, opts.workDir);
