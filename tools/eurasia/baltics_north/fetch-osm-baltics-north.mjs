#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fetch real OpenStreetMap road, railway, building, water, landuse, and tree data
 * via Overpass API for Northern Baltics (Via Baltica E67: Riga LV + Tallinn EE)
 * on the DriveSim 3.0.0 pan-Eurasian `lcc_eurasia` projection.
 *
 * Output: cached raw Overpass JSON files in /home/user/.gemini/antigravity/scratch/eurasia_packs/_osm_cache_baltics_north
 */

import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

export const HUBS = [
  {
    id: 'riga_vansu_brivibas',
    name: 'Riga Daugava, Vansu Bridge, Old Town & Brivibas iela',
    country: 'LV',
    bbox: [56.938, 24.075, 56.968, 24.132],
    baseElev: 8.5,
    hills: [
      { lat: 56.9508, lon: 24.0942, r: 280, dh: -6.5 }, // Daugava river channel
      { lat: 56.9516, lon: 24.1133, r: 650, dh: 4.5 },  // Brivibas iela ridge
    ],
    spawns: [
      { name: 'Riga Vansu Bridge (Daugava)', lat: 56.9508, lon: 24.0942, yaw: -1.10, kind: 'street' },
      { name: 'Riga Brivibas iela & Old Town', lat: 56.9516, lon: 24.1133, yaw: -0.62, kind: 'street' },
    ],
    places: [
      { name: 'Riga', lat: 56.9496, lon: 24.1052, kind: 'city' },
    ],
  },
  {
    id: 'tallinn_viru_parnu_e67',
    name: 'Tallinn Viru Gate, Old Town Ring & Parnu mnt (Via Baltica E67)',
    country: 'EE',
    bbox: [59.420, 24.725, 59.448, 24.775],
    baseElev: 14.0,
    hills: [
      { lat: 59.4370, lon: 24.7395, r: 240, dh: 26.0 },  // Toompea limestone hill
      { lat: 59.4475, lon: 24.7600, r: 450, dh: -12.0 }, // Tallinn Bay harbor shore
    ],
    spawns: [
      { name: 'Tallinn Viru Gate & Old Town Ring', lat: 59.4366, lon: 24.7501, yaw: 1.48, kind: 'street' },
      { name: 'Tallinn Parnu mnt (Via Baltica E67)', lat: 59.4240, lon: 24.7420, yaw: 0.28, kind: 'street' },
    ],
    places: [
      { name: 'Tallinn', lat: 59.4370, lon: 24.7536, kind: 'city' },
    ],
  },
];

const OVERPASS_ENDPOINTS = [
  'https://maps.mail.ru/osm/tools/overpass/api/interpreter',
  'https://overpass.private.coffee/api/interpreter',
];

function buildQuery([s, w, n, e]) {
  const b = `${s},${w},${n},${e}`;
  return [
    '[out:json][timeout:60];',
    '(',
    `  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link|secondary|secondary_link|tertiary|tertiary_link|unclassified|residential|living_street|service|pedestrian)$"](${b});`,
    `  way["railway"~"^(rail|tram|light_rail)$"](${b});`,
    `  way["building"](${b});`,
    `  way["natural"~"^(water|wood|scrub|grassland|coastline)$"](${b});`,
    `  way["waterway"~"^(river|riverbank|canal)$"](${b});`,
    `  way["landuse"~"^(forest|meadow|farmland|grass|residential|commercial|industrial|cemetery|railway)$"](${b});`,
    `  way["leisure"~"^(park|pitch|garden)$"](${b});`,
    `  node["natural"="tree"](${b});`,
    `  node["highway"~"^(traffic_signals|bus_stop|crossing|street_lamp)$"](${b});`,
    ');',
    'out body;',
    '>;',
    'out skel qt;',
  ].join('\n');
}

async function fetchHub(hub, cacheDir, force) {
  const outPath = join(cacheDir, `${hub.id}.json`);
  if (!force && existsSync(outPath)) {
    const existing = JSON.parse(readFileSync(outPath, 'utf8'));
    if (Array.isArray(existing.elements) && existing.elements.length > 50) {
      console.log(`[CACHE] ${hub.id}: ${existing.elements.length} elements`);
      return outPath;
    }
  }
  const query = buildQuery(hub.bbox);
  let lastErr = null;
  for (const endpoint of OVERPASS_ENDPOINTS) {
    for (let attempt = 1; attempt <= 2; attempt++) {
      try {
        console.log(`[FETCH] ${hub.id} (${hub.country}) via ${endpoint} (attempt ${attempt})...`);
        const res = await fetch(endpoint, {
          method: 'POST',
          headers: {
            'Content-Type': 'application/x-www-form-urlencoded',
            'User-Agent': 'DriveSim300MapBuilder/1.0',
          },
          body: `data=${encodeURIComponent(query)}`,
          signal: AbortSignal.timeout(75000),
        });
        if (!res.ok) throw new Error(`HTTP ${res.status} ${res.statusText}`);
        const text = await res.text();
        const data = JSON.parse(text);
        if (!Array.isArray(data.elements) || data.elements.length < 20) {
          throw new Error(`Unexpectedly few elements (${data.elements?.length ?? 0})`);
        }
        writeFileSync(outPath, JSON.stringify({ hub, fetchedAt: new Date().toISOString(), elements: data.elements }));
        const ways = data.elements.filter((el) => el.type === 'way').length;
        const nodes = data.elements.filter((el) => el.type === 'node').length;
        console.log(`[OK]    ${hub.id}: ${ways} ways, ${nodes} nodes (${(text.length / (1024 * 1024)).toFixed(2)} MB)`);
        return outPath;
      } catch (err) {
        lastErr = err;
        console.warn(`[WARN]  ${hub.id} failed on ${endpoint}: ${err.message}`);
        await new Promise((r) => setTimeout(r, 1500));
      }
    }
  }
  throw new Error(`Failed to fetch OSM for ${hub.id}: ${lastErr?.message}`);
}

async function main() {
  const args = process.argv.slice(2);
  let cacheDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/_osm_cache_baltics_north';
  let force = false;
  for (let i = 0; i < args.length; i++) {
    if ((args[i] === '--cache' || args[i] === '--out') && i + 1 < args.length) cacheDir = args[++i];
    else if (args[i] === '--force') force = true;
  }
  cacheDir = resolve(cacheDir);
  mkdirSync(cacheDir, { recursive: true });
  for (const hub of HUBS) {
    await fetchHub(hub, cacheDir, force);
    await new Promise((r) => setTimeout(r, 700));
  }
  console.log(`[DONE] All ${HUBS.length} Northern Baltics OSM hubs cached in ${cacheDir}`);
}

if (import.meta.url === `file://${process.argv[1]}`) {
  main().catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
