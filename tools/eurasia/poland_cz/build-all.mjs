#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * End-to-end builder for the Poland (`drivesim/world-pl`) and Czechia-Slovakia
 * (`drivesim/world-cz-sk`) seamless pan-Eurasian (`lcc_eurasia`) map shards:
 *   1. Fetches real OSM data via Overpass API (cached locally)
 *   2. Generates 500 m FSB1 tiles, 4 km road network chunks, routes.json & map.json
 *   3. Packs macro-cells via tools/germany/pack-macro-cell.mjs
 *   4. Places 4 km road chunks into m/<mx>_<mz>/w/<cx>_<cz>.json.gz
 *   5. Builds Tier-1 highway backbone.bbn via tools/germany/build-backbone.mjs
 *   6. Validates every output strictly via tools/germany/upload-hf.py --dry-run
 *      (NEVER pushes to Hugging Face).
 *
 * Usage:
 *   node tools/eurasia/poland_cz/build-all.mjs [--out-root /home/user/.gemini/antigravity/scratch/eurasia_packs]
 */
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readdirSync, rmSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(HERE, '../../..');
const SCRATCH_BASE = '/home/user/.gemini/antigravity/brain/3ff3d25e-54d7-4226-b466-0516791bc6d6/scratch';
const CACHE_DIR = join(SCRATCH_BASE, 'osm_cache');
const OUT_ROOT = '/home/user/.gemini/antigravity/scratch/eurasia_packs';

const SHARDS = [
  {
    id: 'world-pl',
    country: 'PL',
    name: 'Poland Seamless (Swiecko A2 - Poznan S11 - Warsaw Centrum/S8)',
    repo: 'drivesim/world-pl',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-pl/resolve/main/',
  },
  {
    id: 'world-cz-sk',
    country: 'CZ',
    name: 'Czechia Seamless (Prague D8/D1 Magistrala & Nusle Gateway)',
    repo: 'drivesim/world-cz-sk',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-cz-sk/resolve/main/',
  },
];

function run(cmd, args, label) {
  console.log(`\n=== ${label} ===`);
  execFileSync(cmd, args, { cwd: REPO_ROOT, stdio: 'inherit' });
}

function main() {
  // Step 1: Ensure real OSM data is cached
  run('node', [join(HERE, 'fetch-osm.mjs'), '--cache-dir', CACHE_DIR], 'Fetch real OSM data');

  for (const sh of SHARDS) {
    const workDir = join(SCRATCH_BASE, `work_${sh.id}`);
    const outDir = join(OUT_ROOT, sh.id);
    if (existsSync(workDir)) rmSync(workDir, { recursive: true, force: true });
    if (existsSync(outDir)) rmSync(outDir, { recursive: true, force: true });
    mkdirSync(workDir, { recursive: true });
    mkdirSync(outDir, { recursive: true });

    // Step 2: Generate FSB1 tiles + 4 km chunks + routes.json + map.json
    run(
      'node',
      [join(HERE, 'build-tiles.mjs'), '--shard', sh.id, '--cache-dir', CACHE_DIR, '--work-dir', workDir],
      `Build ${sh.id} FSB1 tiles & road network`,
    );

    // Step 3: Pack macro-cells (tiles.mti + tiles.tar + world.json)
    run(
      'node',
      [
        join(REPO_ROOT, 'tools/germany/pack-macro-cell.mjs'),
        '--in', join(workDir, 'tiles'),
        '--out', outDir,
        '--map', join(workDir, 'map.json'),
        '--name', sh.name,
        '--projection', 'lcc_eurasia',
        '--default-country', sh.country,
        '--country', sh.country,
        '--shard', sh.id,
        '--shard-base-url', sh.baseUrl,
        '--base-url', sh.baseUrl,
        '--backbone', 'backbone.bbn',
      ],
      `Pack macro-cells for ${sh.id}`,
    );

    // Step 4: Copy 4 km road network chunks into m/<mx>_<mz>/w/<cx>_<cz>.json.gz
    const chunksDir = join(workDir, 'chunks');
    let copiedChunks = 0;
    if (existsSync(chunksDir)) {
      for (const fname of readdirSync(chunksDir)) {
        const m = /^(-?\d+)_(-?\d+)\.json\.gz$/.exec(fname);
        if (!m) continue;
        const cx = Number(m[1]);
        const cz = Number(m[2]);
        const mx = Math.floor(cx / 4);
        const mz = Math.floor(cz / 4);
        const cellDir = join(outDir, 'm', `${mx}_${mz}`);
        if (!existsSync(cellDir)) continue;
        const wDir = join(cellDir, 'w');
        mkdirSync(wDir, { recursive: true });
        copyFileSync(join(chunksDir, fname), join(wDir, fname));
        copiedChunks++;
      }
    }
    console.log(`[CHUNKS ${sh.id}] Installed ${copiedChunks} 4 km road network chunk(s) into m/<mx>_<mz>/w/`);

    // Step 5: Build Tier-1 continental highway backbone.bbn
    run(
      'node',
      [
        join(REPO_ROOT, 'tools/germany/build-backbone.mjs'),
        '--in', join(workDir, 'routes.json'),
        '--out', join(outDir, 'backbone.bbn'),
        '--max-class', '7',
        '--portal-snap', '20',
      ],
      `Build BBN1 backbone for ${sh.id}`,
    );

    // Step 6: Validate strictly via upload-hf.py --dry-run (NEVER push)
    run(
      'python3',
      [
        join(REPO_ROOT, 'tools/germany/upload-hf.py'),
        '--dir', outDir,
        '--repo', sh.repo,
        '--shard', sh.id,
        '--dry-run',
      ],
      `Validate ${sh.id} via upload-hf.py --dry-run`,
    );
  }
}

main();
