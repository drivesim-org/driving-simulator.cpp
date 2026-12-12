#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fetch real OpenStreetMap data via Overpass API for the flagship Poland and
 * Czechia corridors (DE-PL Swiecko/Slubice A12/A2, Poznan A2/S11, Warsaw
 * Centrum & A2/S8, Prague D8/D1 Magistrala + national highway backbone).
 *
 * Usage:
 *   node tools/eurasia/poland_cz/fetch-osm.mjs [--cache-dir <dir>] [--force]
 */
import { existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const DEFAULT_CACHE = '/home/user/.gemini/antigravity/brain/3ff3d25e-54d7-4226-b466-0516791bc6d6/scratch/osm_cache';

const OVERPASS_ENDPOINTS = [
  'https://overpass-api.de/api/interpreter',
  'https://lz4.overpass-api.de/api/interpreter',
  'https://overpass.kumi.systems/api/interpreter',
];

/**
 * Flagship playable zones (south, west, north, east in WGS84 degrees).
 * Sized to capture full interchanges, river bridges, urban cores, and
 * surrounding tile coverage without overloading Overpass timeouts.
 */
export const ZONES = [
  {
    id: 'pl_swiecko_slubice',
    shard: 'world-pl',
    country: 'PL',
    name: 'Swiecko / Slubice (DE-PL A12/A2 Border)',
    // Covers A12/A2 Oder bridge, Swiecko border plaza, Slubice center & Oder river
    bbox: [52.305, 14.525, 52.365, 14.610],
    mode: 'full',
  },
  {
    id: 'pl_poznan_a2_s11',
    shard: 'world-pl',
    country: 'PL',
    name: 'Poznan A2 / S11 Interchange & South Approach',
    // Covers Poznan Zachod (A2/S11), Komorniki, Lubon A2 corridor
    bbox: [52.330, 16.770, 52.382, 16.895],
    mode: 'full',
  },
  {
    id: 'pl_warsaw_centrum',
    shard: 'world-pl',
    country: 'PL',
    name: 'Warsaw Centrum (PKiN, Marszalkowska, Al. Jerozolimskie, Wisla)',
    // Covers Palace of Culture & Science, Marszalkowska tram boulevard, Centrum, Poniatowski/Srednicowy
    bbox: [52.212, 20.975, 52.252, 21.045],
    mode: 'full',
  },
  {
    id: 'pl_warsaw_a2_s8',
    shard: 'world-pl',
    country: 'PL',
    name: 'Warsaw Konotopa A2 / S8 / S2 Motorway Hub',
    // Covers Konotopa A2-S8-S2 tri-expressway hub & approach into Warsaw
    bbox: [52.192, 20.825, 52.248, 20.930],
    mode: 'highway_plus',
  },
  {
    id: 'pl_a2_corridor_backbone',
    shard: 'world-pl',
    country: 'PL',
    name: 'Poland A2 / S8 / S11 Continental Highway Backbone',
    // Motorway & trunk spine from DE border (14.50 E) across Poznan & Lodz to Warsaw (21.25 E)
    bbox: [51.70, 14.50, 52.50, 21.25],
    mode: 'backbone',
  },
  {
    id: 'cz_prague_magistrala',
    shard: 'world-cz-sk',
    country: 'CZ',
    name: 'Prague D8 / D1 Magistrala, Nusle Bridge & Vysehrad',
    // Covers Nusle Bridge, Vysehrad, Karlovo namesti, Hlavni nadrazi, Pankrac, Vltava river
    bbox: [50.050, 14.405, 50.095, 14.460],
    mode: 'full',
  },
  {
    id: 'cz_prague_d8_d1_approaches',
    shard: 'world-cz-sk',
    country: 'CZ',
    name: 'Prague D8 North & D1 South Motorway Approaches',
    // Covers D8 north (Zdiby -> Troja -> Holesovice) and D1 south (Pankrac -> Chodov -> Pruhonice)
    bbox: [49.995, 14.370, 50.155, 14.555],
    mode: 'backbone',
  },
];

function buildQuery(zone) {
  const [s, w, n, e] = zone.bbox;
  const bb = `${s},${w},${n},${e}`;
  if (zone.mode === 'backbone') {
    return `[out:json][timeout:60];
(
  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link)$"](${bb});
  node["place"~"^(city|town)$"](${bb});
);
out body;
>;
out skel qt;`;
  }
  if (zone.mode === 'highway_plus') {
    return `[out:json][timeout:60];
(
  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link|secondary|secondary_link|tertiary|residential)$"](${bb});
  way["railway"~"^(rail|tram|light_rail)$"](${bb});
  way["waterway"~"^(river|canal)$"](${bb});
  way["natural"="water"](${bb});
  way["landuse"~"^(residential|commercial|industrial|forest|farmland|meadow|grass|railway)$"](${bb});
  way["building"](${bb});
  node["place"~"^(city|town|suburb|village)$"](${bb});
  node["highway"~"^(traffic_signals|motorway_junction)$"](${bb});
);
out body;
>;
out skel qt;`;
  }
  // mode === 'full': complete playable city/corridor dataset
  return `[out:json][timeout:75];
(
  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link|secondary|secondary_link|tertiary|tertiary_link|unclassified|residential|living_street|service)$"](${bb});
  way["railway"~"^(rail|tram|light_rail|subway)$"](${bb});
  way["building"](${bb});
  way["waterway"~"^(river|riverbank|canal|stream)$"](${bb});
  way["natural"~"^(water|wood|scrub|grassland)$"](${bb});
  way["landuse"~"^(residential|commercial|industrial|forest|farmland|meadow|grass|railway|recreation_ground|retail)$"](${bb});
  way["leisure"~"^(park|pitch)$"](${bb});
  node["place"~"^(city|town|suburb|village|quarter|neighbourhood)$"](${bb});
  node["highway"~"^(traffic_signals|crossing|bus_stop|motorway_junction|stop|give_way)$"](${bb});
  node["railway"~"^(tram_stop|station|halt)$"](${bb});
);
out body;
>;
out skel qt;`;
}

async function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function fetchOverpass(query, label) {
  let lastErr = null;
  for (let attempt = 0; attempt < 3; attempt++) {
    for (const endpoint of OVERPASS_ENDPOINTS) {
      try {
        const res = await fetch(endpoint, {
          method: 'POST',
          headers: {
            'Content-Type': 'application/x-www-form-urlencoded; charset=utf-8',
            'User-Agent': 'DriveSimEurasiaBuilder/3.0 (https://github.com/drivesim-org)',
          },
          body: `data=${encodeURIComponent(query)}`,
          signal: AbortSignal.timeout(85000),
        });
        if (!res.ok) {
          lastErr = new Error(`${endpoint} HTTP ${res.status}`);
          console.warn(`  [retry] ${label}: ${lastErr.message}`);
          await sleep(2500);
          continue;
        }
        const text = await res.text();
        if (!text.trim().startsWith('{')) {
          lastErr = new Error(`${endpoint} non-JSON response (${text.slice(0, 80)})`);
          console.warn(`  [retry] ${label}: ${lastErr.message}`);
          await sleep(2500);
          continue;
        }
        const data = JSON.parse(text);
        if (!Array.isArray(data.elements) || data.elements.length === 0) {
          lastErr = new Error(`${endpoint} returned 0 elements`);
          await sleep(2000);
          continue;
        }
        return data;
      } catch (err) {
        lastErr = err;
        console.warn(`  [retry] ${label} via ${endpoint}: ${err.message}`);
        await sleep(2500);
      }
    }
    await sleep(4000 * (attempt + 1));
  }
  throw new Error(`Failed to fetch ${label} from Overpass: ${lastErr?.message}`);
}

function parseArgs(argv) {
  const opts = { cacheDir: DEFAULT_CACHE, force: false };
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === '--cache-dir' && i + 1 < argv.length) opts.cacheDir = resolve(argv[++i]);
    else if (argv[i] === '--force') opts.force = true;
  }
  return opts;
}

export async function fetchAllZones({ cacheDir = DEFAULT_CACHE, force = false } = {}) {
  mkdirSync(cacheDir, { recursive: true });
  const results = {};
  for (const zone of ZONES) {
    const outPath = join(cacheDir, `${zone.id}.json`);
    if (!force && existsSync(outPath) && statSync(outPath).size > 2000) {
      const data = JSON.parse(readFileSync(outPath, 'utf8'));
      console.log(`[CACHED] ${zone.id.padEnd(28)} ${data.elements.length} elements (${(statSync(outPath).size / 1024).toFixed(0)} KB)`);
      results[zone.id] = outPath;
      continue;
    }
    console.log(`[FETCH]  ${zone.id} (${zone.name}) ...`);
    const q = buildQuery(zone);
    const data = await fetchOverpass(q, zone.id);
    const ways = data.elements.filter((e) => e.type === 'way').length;
    const nodes = data.elements.filter((e) => e.type === 'node').length;
    writeFileSync(outPath, JSON.stringify(data));
    console.log(`[OK]     ${zone.id.padEnd(28)} ${nodes} nodes, ${ways} ways (${(statSync(outPath).size / 1024).toFixed(0)} KB)`);
    results[zone.id] = outPath;
    await sleep(1800);
  }
  return results;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const opts = parseArgs(process.argv.slice(2));
  await fetchAllZones(opts);
}
