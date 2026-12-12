#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * End-to-end local pack builder for DriveSim 3.0.0 shard `drivesim/world-ru-ural-siberia`
 * (Ural & Western Siberia, strictly lon <= 82.5 deg E, EXCLUDING Novosibirsk city).
 *
 * Stages:
 *   1. Fetch/reuse real OSM Overpass data (fetch-osm.mjs)
 *   2. Project via lcc_eurasia and build engine-native 500 m .fsb.gz tiles + 4 km road chunks (build-tiles.mjs)
 *   3. Pack 16 x 16 km macro-cells (tiles.mti + tiles.tar + world.json) via tools/germany/pack-macro-cell.mjs
 *   4. Copy 4 km w/<cx>_<cz>.json.gz chunks into each packed macro-cell
 *   5. Build Tier-1 backbone.bbn via tools/germany/build-backbone.mjs
 *   6. Verify all coordinates & cells <= 82.5 deg E (Novosibirsk 255_-152 strictly absent)
 *   7. Run python3 tools/germany/upload-hf.py --dir <out> --shard world-ru-ural-siberia --dry-run (NEVER pushes!)
 */

import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readFileSync, rmSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  EURASIA_EAST_LIMIT_LON,
  GRID_OFFSET,
  MACRO_SIZE,
  lccEurasiaWorldToLatLon,
  macroOfLatLon,
} from '../../germany/projection.mjs';
import { DEFAULT_CACHE_DIR, fetchAllHubs } from './fetch-osm.mjs';
import { buildAllTiles } from './build-tiles.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(HERE, '../../..');
const DEFAULT_OUT_DIR = '/home/user/.gemini/antigravity/scratch/eurasia_packs/world-ru-ural-siberia';

function decodeGridBits(grid) {
  const out = [];
  const raw = grid.bits ? Buffer.from(grid.bits, 'base64') : Buffer.alloc(0);
  for (let j = 0; j < grid.h; j++) {
    for (let i = 0; i < grid.w; i++) {
      const k = j * grid.w + i;
      if ((k >> 3) < raw.length && (raw[k >> 3] & (1 << (k & 7))) !== 0) {
        out.push([grid.x0 + i, grid.z0 + j]);
      }
    }
  }
  return out;
}

async function main() {
  let outDir = DEFAULT_OUT_DIR;
  let cacheDir = DEFAULT_CACHE_DIR;
  let skipFetch = false;
  for (let i = 2; i < process.argv.length; i++) {
    const a = process.argv[i];
    if (a === '--out' && i + 1 < process.argv.length) outDir = resolve(process.argv[++i]);
    else if (a === '--cache-dir' && i + 1 < process.argv.length) cacheDir = resolve(process.argv[++i]);
    else if (a === '--skip-fetch') skipFetch = true;
  }

  const workDir = resolve(outDir, '../_work_ru_ural_siberia/work');
  const packDir = outDir;
  mkdirSync(packDir, { recursive: true });

  // Clean old pack artifacts so world.json reflects a clean deterministic build
  if (existsSync(join(packDir, 'm'))) rmSync(join(packDir, 'm'), { recursive: true, force: true });
  if (existsSync(join(packDir, 'world.json'))) rmSync(join(packDir, 'world.json'), { force: true });
  if (existsSync(join(packDir, 'backbone.bbn'))) rmSync(join(packDir, 'backbone.bbn'), { force: true });

  if (!skipFetch) {
    await fetchAllHubs(cacheDir, false);
  }

  const built = buildAllTiles({ cacheDir, workDir });

  // Pack 500 m .fsb.gz tiles into 16 x 16 km macro-cells
  const packScript = join(REPO_ROOT, 'tools/germany/pack-macro-cell.mjs');
  execFileSync(
    process.execPath,
    [
      packScript,
      '--in', built.tilesDir,
      '--out', packDir,
      '--map', built.mapJsonPath,
      '--name', 'Ural & Western Siberia (DriveSim 3.0.0)',
      '--projection', 'lcc_eurasia',
      '--default-country', 'RU',
      '--country', 'RU',
      '--shard', 'world-ru-ural-siberia',
      '--shard-base-url', 'https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/',
      '--base-url', 'https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/',
      '--backbone', 'backbone.bbn',
    ],
    { stdio: 'inherit' },
  );

  // Copy 4 km road network chunks into each packed macro-cell m/<mx>_<mz>/w/
  let copiedChunks = 0;
  for (const cm of built.chunkManifest) {
    const cellDir = join(packDir, 'm', cm.cellKey);
    if (!existsSync(cellDir)) continue;
    const dstW = join(cellDir, 'w');
    mkdirSync(dstW, { recursive: true });
    copyFileSync(cm.path, join(dstW, `${cm.cx}_${cm.cz}.json.gz`));
    copiedChunks++;
  }
  console.log(`[PACK] Copied ${copiedChunks} 4 km road network chunks into packed macro-cells.`);

  // Build Tier-1 Ural & Western Siberia highway backbone (backbone.bbn)
  const bbScript = join(REPO_ROOT, 'tools/germany/build-backbone.mjs');
  execFileSync(
    process.execPath,
    [bbScript, '--in', built.routesGzPath, '--out', join(packDir, 'backbone.bbn'), '--max-class', '7'],
    { stdio: 'inherit' },
  );

  // Strict East-Limit & Novosibirsk Exclusion Audit on packed world.json
  const worldJson = JSON.parse(readFileSync(join(packDir, 'world.json'), 'utf8'));
  const cells = decodeGridBits(worldJson.cells);
  const nskCell = macroOfLatLon(55.0084, 82.9357, 'lcc_eurasia');
  let maxLon = -180;
  for (const [mx, mz] of cells) {
    const cx = (mx + 0.5) * MACRO_SIZE - GRID_OFFSET;
    const cz = (mz + 0.5) * MACRO_SIZE - GRID_OFFSET;
    const ll = lccEurasiaWorldToLatLon(cx, cz);
    if (ll.lon > maxLon) maxLon = ll.lon;
    if (ll.lon > EURASIA_EAST_LIMIT_LON || `${mx}_${mz}` === nskCell.key) {
      throw new Error(`FAIL: cell ${mx}_${mz} (lon=${ll.lon.toFixed(3)}) violates <= ${EURASIA_EAST_LIMIT_LON} deg E or hits Novosibirsk ${nskCell.key}!`);
    }
  }
  console.log(
    `[EAST-LIMIT AUDIT OK] ${cells.length} macro-cell(s), maxCellCenterLon=${maxLon.toFixed(4)} deg E <= ${EURASIA_EAST_LIMIT_LON} deg E (Novosibirsk ${nskCell.key} strictly excluded)`,
  );

  // Validate packed macro-cells + tiles.mti + tiles.tar + backbone.bbn via upload-hf.py --dry-run (NEVER --push!)
  const uploadScript = join(REPO_ROOT, 'tools/germany/upload-hf.py');
  execFileSync(
    'python3',
    [
      uploadScript,
      '--dir', packDir,
      '--repo', 'drivesim/world-ru-ural-siberia',
      '--shard', 'world-ru-ural-siberia',
      '--dry-run',
    ],
    { stdio: 'inherit' },
  );
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
