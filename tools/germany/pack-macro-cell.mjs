#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pack 500 m DriveSim tiles (.fsb / .fsb.gz) into seamless 16 x 16 km macro-cells:
 *
 *   out/m/<mx>_<mz>/tiles.tar   Uncompressed POSIX ustar tar (512B headers, HTTP Range friendly)
 *   out/m/<mx>_<mz>/tiles.mti   Compact binary "MTI1" tile index (<= 10,248 bytes per cell)
 *   out/world.json              Merged MacroWorldManifest matching src/world/macroworld.cpp
 *
 * Usage:
 *   node tools/germany/pack-macro-cell.mjs --in <tiles-dir> --out <out-dir> \
 *     [--base-url https://huggingface.co/datasets/drivesim/map-assets/resolve/main/] \
 *     [--name "Germany Seamless"] [--projection utm32n|lcc_eurasia] \
 *     [--default-country DE] [--country PL] [--shard world-pl] [--shard-base-url <url>] \
 *     [--backbone backbone.bbn] [--cells 12_12,12_13] [--map path/to/map.json] [--no-gzip]
 */
import {
  closeSync,
  existsSync,
  mkdirSync,
  openSync,
  readdirSync,
  readFileSync,
  writeFileSync,
  writeSync,
} from 'node:fs';
import { join, resolve } from 'node:path';
import { gzipSync } from 'node:zlib';
import { EURASIA_EAST_LIMIT_LON, lccEurasiaWorldToLatLon } from './projection.mjs';

const GRID_OFFSET = 200000;
const TILE_SIZE = 500;
const MACRO_TILES = 32;
const MACRO_SIZE = TILE_SIZE * MACRO_TILES; // 16,000 m
const TAR_BLOCK = 512;
const DEFAULT_BASE_URL = 'https://huggingface.co/datasets/drivesim/map-assets/resolve/main/';

function parseArgs(argv) {
  const opts = {
    inDir: '',
    outDir: '',
    baseUrl: DEFAULT_BASE_URL,
    name: 'Germany Seamless',
    projection: '',
    defaultCountry: '',
    country: '',
    shardId: '',
    shardBaseUrl: '',
    backbone: 'backbone.bbn',
    backboneExplicit: false,
    mapJson: '',
    cells: null,
    gzip: true,
    maxLon: null,
    noEastLimit: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--in' && i + 1 < argv.length) opts.inDir = argv[++i];
    else if (a === '--out' && i + 1 < argv.length) opts.outDir = argv[++i];
    else if (a === '--base-url' && i + 1 < argv.length) opts.baseUrl = argv[++i];
    else if (a === '--name' && i + 1 < argv.length) opts.name = argv[++i];
    else if (a === '--projection' && i + 1 < argv.length) opts.projection = argv[++i];
    else if (a === '--default-country' && i + 1 < argv.length) opts.defaultCountry = argv[++i].toUpperCase();
    else if (a === '--country' && i + 1 < argv.length) opts.country = argv[++i].toUpperCase();
    else if (a === '--shard' && i + 1 < argv.length) opts.shardId = argv[++i];
    else if (a === '--shard-base-url' && i + 1 < argv.length) opts.shardBaseUrl = argv[++i];
    else if (a === '--backbone' && i + 1 < argv.length) {
      opts.backbone = argv[++i];
      opts.backboneExplicit = true;
    } else if (a === '--map' && i + 1 < argv.length) opts.mapJson = argv[++i];
    else if (a === '--max-lon' && i + 1 < argv.length) {
      opts.maxLon = Number(argv[++i]);
      if (!Number.isFinite(opts.maxLon)) throw new Error('--max-lon must be a finite longitude in degrees');
    } else if (a === '--no-east-limit') opts.noEastLimit = true;
    else if ((a === '--cell' || a === '--cells') && i + 1 < argv.length) {
      opts.cells = opts.cells ?? new Set();
      for (const c of argv[++i].split(',')) {
        const t = c.trim();
        if (t) opts.cells.add(t);
      }
    } else if (a === '--no-gzip') opts.gzip = false;
    else if (a === '--help' || a === '-h') {
      console.log(
        'Usage: node tools/germany/pack-macro-cell.mjs --in <tiles-dir> --out <out-dir> ' +
          '[--base-url <url>] [--name <name>] [--projection utm32n|lcc_eurasia] [--default-country DE] ' +
          '[--country ISO2] [--shard <id>] [--shard-base-url <url>] [--backbone <path>] [--cells mx_mz,...] ' +
          '[--max-lon 82.5 | --no-east-limit] [--map map.json] [--no-gzip]',
      );
      process.exit(0);
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }
  if (!opts.inDir || !opts.outDir) {
    throw new Error('Both --in <tiles-dir> and --out <out-dir> are required.');
  }
  if (opts.projection && opts.projection !== 'utm32n' && opts.projection !== 'lcc_eurasia') {
    throw new Error(`Unsupported --projection '${opts.projection}' (expected utm32n or lcc_eurasia).`);
  }
  opts.inDir = resolve(opts.inDir);
  opts.outDir = resolve(opts.outDir);
  opts.baseUrl = opts.baseUrl.replace(/\/*$/, '/');
  if (opts.shardBaseUrl) opts.shardBaseUrl = opts.shardBaseUrl.replace(/\/*$/, '/');
  return opts;
}

function isGzip(buf) {
  return buf.length >= 2 && buf[0] === 0x1f && buf[1] === 0x8b;
}

function writeOctal(header, offset, width, value) {
  const digits = value.toString(8).padStart(width - 1, '0');
  if (digits.length > width - 1) {
    throw new Error(`Octal value ${value} overflows tar field width ${width}`);
  }
  header.write(digits, offset, width - 1, 'ascii');
  header[offset + width - 1] = 0;
}

/** Build a 512-byte POSIX ustar tar header matching src/world/mappart.cpp writeTar(). */
function makeUstarHeader(name, size) {
  const h = Buffer.alloc(TAR_BLOCK, 0);
  if (Buffer.byteLength(name, 'utf8') > 99) {
    throw new Error(`Tar entry name exceeds 99 bytes: ${name}`);
  }
  h.write(name, 0, 100, 'utf8');
  writeOctal(h, 100, 8, 0o644);
  writeOctal(h, 108, 8, 0);
  writeOctal(h, 116, 8, 0);
  writeOctal(h, 124, 12, size);
  writeOctal(h, 136, 12, 0);
  h[156] = 0x30; // '0' regular file
  h.write('ustar\0', 257, 6, 'ascii');
  h.write('00', 263, 2, 'ascii');

  // Checksum: sum of all 512 unsigned bytes with checksum field (148..155) filled with spaces.
  h.fill(0x20, 148, 156);
  let sum = 0;
  for (let i = 0; i < TAR_BLOCK; i++) sum += h[i];
  writeOctal(h, 148, 7, sum);
  h[155] = 0x20;
  return h;
}

/**
 * Encode sorted MacroTileRecord list into exact "MTI1" binary format matching src/world/macroworld.cpp:
 *   4B magic "MTI1" + u16LE count + u16LE reserved(0) + count * { u16LE localIdx, u32LE offset, u32LE size }
 */
function encodeMti1(records) {
  const sorted = [...records].sort((a, b) => a.localIdx - b.localIdx);
  const buf = Buffer.allocUnsafe(8 + sorted.length * 10);
  buf.write('MTI1', 0, 4, 'ascii');
  buf.writeUInt16LE(sorted.length, 4);
  buf.writeUInt16LE(0, 6);
  for (let i = 0; i < sorted.length; i++) {
    const off = 8 + i * 10;
    const r = sorted[i];
    if (r.localIdx < 0 || r.localIdx >= MACRO_TILES * MACRO_TILES) {
      throw new Error(`Invalid localIdx ${r.localIdx}`);
    }
    if (r.offset > 0xffffffff || r.size > 0xffffffff) {
      throw new Error(`Tar offset/size exceeds uint32 range (${r.offset} + ${r.size})`);
    }
    buf.writeUInt16LE(r.localIdx, off);
    buf.writeUInt32LE(r.offset, off + 2);
    buf.writeUInt32LE(r.size, off + 6);
  }
  return buf;
}

/** Decode GridBits { x0, z0, w, h, bits } into a Set of "mx_mz" keys. */
function decodeGridBits(grid) {
  const set = new Set();
  if (!grid || typeof grid.w !== 'number' || typeof grid.h !== 'number' || grid.w <= 0 || grid.h <= 0) {
    return set;
  }
  const raw = grid.bits ? Buffer.from(grid.bits, 'base64') : Buffer.alloc(0);
  for (let j = 0; j < grid.h; j++) {
    for (let i = 0; i < grid.w; i++) {
      const k = j * grid.w + i;
      const byteIdx = k >> 3;
      if (byteIdx < raw.length && (raw[byteIdx] & (1 << (k & 7))) !== 0) {
        set.add(`${grid.x0 + i}_${grid.z0 + j}`);
      }
    }
  }
  return set;
}

/** Encode a Set of "mx_mz" keys into exact GridBits { x0, z0, w, h, bits } matching src/world/grid.cpp. */
function encodeGridBits(cellKeys) {
  if (cellKeys.size === 0) return { x0: 0, z0: 0, w: 0, h: 0, bits: '' };
  let x0 = Infinity;
  let z0 = Infinity;
  let x1 = -Infinity;
  let z1 = -Infinity;
  const coords = [];
  for (const key of cellKeys) {
    const [mx, mz] = key.split('_').map(Number);
    if (!Number.isInteger(mx) || !Number.isInteger(mz)) continue;
    coords.push([mx, mz]);
    if (mx < x0) x0 = mx;
    if (mx > x1) x1 = mx;
    if (mz < z0) z0 = mz;
    if (mz > z1) z1 = mz;
  }
  const w = x1 - x0 + 1;
  const h = z1 - z0 + 1;
  const bytes = Buffer.alloc(Math.ceil((w * h) / 8), 0);
  for (const [mx, mz] of coords) {
    const k = (mz - z0) * w + (mx - x0);
    bytes[k >> 3] |= 1 << (k & 7);
  }
  return { x0, z0, w, h, bits: bytes.toString('base64') };
}

function macroStart(m) {
  return m * MACRO_SIZE - GRID_OFFSET;
}

function mergeByName(existing, incoming) {
  const out = [];
  const seen = new Set();
  for (const item of [...(existing ?? []), ...(incoming ?? [])]) {
    if (!item || typeof item.name !== 'string' || !item.name) continue;
    if (seen.has(item.name)) continue;
    seen.add(item.name);
    out.push(item);
  }
  return out;
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const t0 = Date.now();

  const worldJsonPath = join(opts.outDir, 'world.json');
  let existing = null;
  if (existsSync(worldJsonPath)) {
    existing = JSON.parse(readFileSync(worldJsonPath, 'utf8'));
  }

  const resolvedProjection = opts.projection || existing?.projection || 'utm32n';
  const resolvedDefaultCountry = opts.defaultCountry || existing?.defaultCountry || 'DE';
  const eastLimitLon =
    !opts.noEastLimit && resolvedProjection === 'lcc_eurasia'
      ? (opts.maxLon ?? EURASIA_EAST_LIMIT_LON)
      : opts.maxLon;

  // Discover all <ix>_<iz>.fsb(.gz) tiles and group them into 16 x 16 km macro-cells.
  const entries = readdirSync(opts.inDir);
  const tilesByKey = new Map();
  const TILE_RE = /^(-?\d+)_(-?\d+)\.fsb(\.gz)?$/;
  for (const fname of entries) {
    const m = TILE_RE.exec(fname);
    if (!m) continue;
    const ix = Number(m[1]);
    const iz = Number(m[2]);
    const isGzName = Boolean(m[3]);
    const key = `${ix}_${iz}`;
    // If both .fsb and .fsb.gz exist for the same key, prefer .fsb.gz.
    const prev = tilesByKey.get(key);
    if (!prev || (isGzName && !prev.isGzName)) {
      tilesByKey.set(key, { ix, iz, fname, isGzName });
    }
  }

  const cells = new Map(); // "mx_mz" -> [{ ix, iz, tx, tz, localIdx, fname }]
  const excludedEastCells = new Set();
  for (const t of tilesByKey.values()) {
    const mx = Math.floor(t.ix / MACRO_TILES);
    const mz = Math.floor(t.iz / MACRO_TILES);
    const cellKey = `${mx}_${mz}`;
    if (opts.cells && !opts.cells.has(cellKey)) continue;
    if (eastLimitLon !== null && resolvedProjection === 'lcc_eurasia') {
      const centerX = (mx + 0.5) * MACRO_SIZE - GRID_OFFSET;
      const centerZ = (mz + 0.5) * MACRO_SIZE - GRID_OFFSET;
      const { lon } = lccEurasiaWorldToLatLon(centerX, centerZ);
      if (lon > eastLimitLon) {
        excludedEastCells.add(cellKey);
        continue;
      }
    }
    const tx = t.ix - mx * MACRO_TILES;
    const tz = t.iz - mz * MACRO_TILES;
    const localIdx = tz * MACRO_TILES + tx;
    let list = cells.get(cellKey);
    if (!list) {
      list = [];
      cells.set(cellKey, list);
    }
    list.push({ ...t, mx, mz, tx, tz, localIdx });
  }

  if (cells.size === 0) {
    const exclNote =
      excludedEastCells.size > 0
        ? ` (${excludedEastCells.size} cell(s) excluded by eastern cutoff <= ${eastLimitLon} deg E)`
        : '';
    throw new Error(`No matching .fsb/.fsb.gz tiles found in ${opts.inDir}${exclNote}`);
  }

  mkdirSync(join(opts.outDir, 'm'), { recursive: true });
  const zeroPad = Buffer.alloc(TAR_BLOCK, 0);
  const eofBlocks = Buffer.alloc(TAR_BLOCK * 2, 0);

  const sortedCellKeys = [...cells.keys()].sort((a, b) => {
    const [ax, az] = a.split('_').map(Number);
    const [bx, bz] = b.split('_').map(Number);
    return az !== bz ? az - bz : ax - bx;
  });

  let totalTiles = 0;
  let totalTarBytes = 0;
  let maxMtiBytes = 0;

  for (const cellKey of sortedCellKeys) {
    const tileList = cells.get(cellKey).sort((a, b) => a.localIdx - b.localIdx);
    const cellDir = join(opts.outDir, 'm', cellKey);
    mkdirSync(cellDir, { recursive: true });
    const tarPath = join(cellDir, 'tiles.tar');
    const mtiPath = join(cellDir, 'tiles.mti');

    const fd = openSync(tarPath, 'w');
    const records = [];
    let tarPos = 0;
    try {
      for (const tile of tileList) {
        let payload = readFileSync(join(opts.inDir, tile.fname));
        let gz = isGzip(payload);
        if (!gz && opts.gzip) {
          payload = gzipSync(payload, { level: 9 });
          gz = true;
        }
        const entryName = `${tile.ix}_${tile.iz}.fsb${gz ? '.gz' : ''}`;
        const header = makeUstarHeader(entryName, payload.length);
        writeSync(fd, header);
        tarPos += TAR_BLOCK;
        const payloadOffset = tarPos;
        writeSync(fd, payload);
        tarPos += payload.length;
        const rem = payload.length % TAR_BLOCK;
        if (rem !== 0) {
          const pad = TAR_BLOCK - rem;
          writeSync(fd, zeroPad, 0, pad);
          tarPos += pad;
        }
        records.push({ localIdx: tile.localIdx, offset: payloadOffset, size: payload.length });
      }
      writeSync(fd, eofBlocks);
      tarPos += eofBlocks.length;
    } finally {
      closeSync(fd);
    }

    const mtiBuf = encodeMti1(records);
    writeFileSync(mtiPath, mtiBuf);
    totalTiles += records.length;
    totalTarBytes += tarPos;
    if (mtiBuf.length > maxMtiBytes) maxMtiBytes = mtiBuf.length;
  }

  // Merge or create out/world.json matching parseMacroWorldManifest in src/world/macroworld.cpp.
  const allCellKeys = decodeGridBits(existing?.cells);
  for (const ck of sortedCellKeys) allCellKeys.add(ck);
  const mergedCells = encodeGridBits(allCellKeys);

  let mapPlaces = [];
  let mapSpawns = [];
  if (opts.mapJson && existsSync(opts.mapJson)) {
    const mj = JSON.parse(readFileSync(opts.mapJson, 'utf8'));
    if (Array.isArray(mj.places)) {
      mapPlaces = mj.places
        .filter((p) => p && typeof p.name === 'string' && p.name && (p.kind === 'city' || p.kind === 'town' || p.kind === 'village'))
        .slice(0, 128)
        .map((p) => ({ name: p.name, x: p.x ?? 0, z: p.z ?? 0, kind: p.kind ?? 'town' }));
    }
    if (Array.isArray(mj.spawns)) {
      mapSpawns = mj.spawns.slice(0, 64).map((s) => ({
        name: s.name ?? '',
        x: s.x ?? 0,
        z: s.z ?? 0,
        yaw: s.yaw ?? 0,
        kind: s.kind ?? 'street',
        ...(s.rough ? { rough: true } : {}),
      }));
    }
  }

  const mergedShards = Array.isArray(existing?.shards)
    ? existing.shards.map((s) => ({ ...s }))
    : [];
  let activeShardPrimaryCountry = '';
  if (opts.shardId) {
    // Keep shard cell ownership strictly disjoint when a cell is re-assigned to another shard.
    for (let i = 0; i < mergedShards.length; i++) {
      const sh = mergedShards[i];
      if (!sh || sh.id === opts.shardId || !sh.cells) continue;
      const otherCells = decodeGridBits(sh.cells);
      let changed = false;
      for (const ck of sortedCellKeys) {
        if (otherCells.delete(ck)) changed = true;
      }
      if (changed) mergedShards[i] = { ...sh, cells: encodeGridBits(otherCells) };
    }

    const idx = mergedShards.findIndex((s) => s && s.id === opts.shardId);
    const prevCells = idx >= 0 ? decodeGridBits(mergedShards[idx].cells) : new Set();
    for (const ck of sortedCellKeys) prevCells.add(ck);
    const primaryCountry = (idx >= 0 && mergedShards[idx].country) ? mergedShards[idx].country : opts.country;
    activeShardPrimaryCountry = primaryCountry || '';
    const shardObj = {
      id: opts.shardId,
      baseUrl: opts.shardBaseUrl || (idx >= 0 ? mergedShards[idx].baseUrl : '') || opts.baseUrl,
      ...(primaryCountry ? { country: primaryCountry } : {}),
      cells: encodeGridBits(prevCells),
    };
    if (idx >= 0) mergedShards[idx] = shardObj;
    else mergedShards.push(shardObj);
  }

  const mergedCountries =
    existing?.countries && typeof existing.countries === 'object' ? { ...existing.countries } : {};
  if (opts.country) {
    // On multi-country shards (e.g. world-by-ua with BY+UA, world-baltics with LT+LV+EE),
    // store explicit per-cell overrides whenever a cell's ISO-2 code differs from the shard's primary country.
    if (!opts.shardId || (activeShardPrimaryCountry && opts.country !== activeShardPrimaryCountry)) {
      for (const ck of sortedCellKeys) mergedCountries[ck] = opts.country;
    } else {
      for (const ck of sortedCellKeys) delete mergedCountries[ck];
    }
  }

  const requiredVersion = mergedShards.length > 0 || resolvedProjection === 'lcc_eurasia' ? 2 : 1;
  const resolvedVersion = Math.max(existing?.version ?? 1, requiredVersion);
  const resolvedBackbone = opts.backboneExplicit ? opts.backbone : (existing?.backbone ?? opts.backbone);

  const worldManifest = {
    version: resolvedVersion,
    name: opts.name || existing?.name || 'Germany Seamless',
    projection: resolvedProjection,
    defaultCountry: resolvedDefaultCountry,
    baseUrl: opts.baseUrl || existing?.baseUrl || DEFAULT_BASE_URL,
    tileIndex: 'tiles.mti',
    backbone: resolvedBackbone,
    cells: mergedCells,
    ...(mergedShards.length > 0 ? { shards: mergedShards } : {}),
    ...(Object.keys(mergedCountries).length > 0 ? { countries: mergedCountries } : {}),
    meta: {
      name: opts.name || existing?.meta?.name || 'Germany Seamless',
      generated: new Date().toISOString(),
      minX: macroStart(mergedCells.x0),
      maxX: macroStart(mergedCells.x0 + mergedCells.w),
      minZ: macroStart(mergedCells.z0),
      maxZ: macroStart(mergedCells.z0 + mergedCells.h),
      tileSize: TILE_SIZE,
      originE: 528000,
      originN: 5678000,
    },
    majorPlaces: mergeByName(existing?.majorPlaces, mapPlaces),
    spawns: mergeByName(existing?.spawns, mapSpawns),
  };

  writeFileSync(worldJsonPath, `${JSON.stringify(worldManifest, null, 2)}\n`);

  const elapsed = ((Date.now() - t0) / 1000).toFixed(2);
  const exclSummary =
    excludedEastCells.size > 0
      ? `, excludedEast(>${eastLimitLon}E)=${excludedEastCells.size}`
      : '';
  console.log(
    `pack-macro-cell: packed ${sortedCellKeys.length} macro-cell(s), ${totalTiles} tile(s), ` +
      `${(totalTarBytes / (1024 * 1024)).toFixed(2)} MB tar, max tiles.mti=${maxMtiBytes} B, ` +
      `world.json cells=${allCellKeys.size}${exclSummary} in ${elapsed} s`,
  );
}

main();
