#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fetch real OpenStreetMap road, railway, building, water, landuse, and tree data
 * via Overpass API for flagship Belarus, Baltics (Via Baltica), and Ukraine hubs
 * in the DriveSim 3.0.0 pan-Eurasian `lcc_eurasia` world-by-ua shard.
 *
 * Output: cached raw Overpass JSON files in <out-dir>/osm_cache/<hub>.json
 * Usage:
 *   node tools/eurasia/by_baltics_ua/fetch-osm.mjs [--out <dir>] [--force]
 */

import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

export const HUBS = [
  {
    id: 'brest_border_m1',
    name: 'Brest PL-BY M1/E30 Border & City',
    country: 'BY',
    // Covers Warszawski Most border checkpoint (52.0753, 23.6495) east into Brest & M1/E30
    bbox: [52.068, 23.635, 52.104, 23.748],
    baseElev: 136.0,
    hills: [
      { lat: 52.0753, lon: 23.6495, r: 900, dh: -3.5 }, // Bug river valley
    ],
    spawns: [
      { name: 'Brest PL-BY M1/E30 Border Gateway', lat: 52.0753, lon: 23.6495, yaw: -1.35, kind: 'street' },
      { name: 'Brest M1/E30 Masherova Ave', lat: 52.0885, lon: 23.6940, yaw: -1.42, kind: 'street' },
    ],
    places: [
      { name: 'Brest', lat: 52.0976, lon: 23.7341, kind: 'city' },
      { name: 'Brest Border (M1/E30)', lat: 52.0753, lon: 23.6495, kind: 'town' },
    ],
  },
  {
    id: 'minsk_center_gates',
    name: 'Minsk Gates, Privokzalnaya Sq & Prospekt Nezavisimosti',
    country: 'BY',
    bbox: [53.884, 27.536, 53.912, 27.584],
    baseElev: 212.0,
    hills: [
      { lat: 53.9045, lon: 27.5585, r: 600, dh: -12.0 }, // Svislach valley
      { lat: 53.9022, lon: 27.5618, r: 800, dh: 6.0 },   // Prospekt Nezavisimosti rise
    ],
    spawns: [
      { name: 'Minsk City Gates (Privokzalnaya Sq)', lat: 53.8914, lon: 27.5515, yaw: -0.58, kind: 'street' },
      { name: 'Minsk Prospekt Nezavisimosti', lat: 53.9022, lon: 27.5618, yaw: -0.82, kind: 'street' },
    ],
    places: [
      { name: 'Minsk', lat: 53.9006, lon: 27.5590, kind: 'city' },
    ],
  },
  {
    id: 'minsk_mkad_m1',
    name: 'Minsk MKAD West & Dzerzhinskogo M1 Approach',
    country: 'BY',
    bbox: [53.835, 27.420, 53.860, 27.470],
    baseElev: 218.0,
    hills: [
      { lat: 53.848, lon: 27.445, r: 1200, dh: 8.5 },
    ],
    spawns: [
      { name: 'Minsk MKAD West Interchange', lat: 53.8455, lon: 27.4460, yaw: 0.05, kind: 'street' },
    ],
    places: [
      { name: 'Minsk MKAD West', lat: 53.8455, lon: 27.4460, kind: 'town' },
    ],
  },
  {
    id: 'vilnius_neris_via_baltica',
    name: 'Vilnius Gediminas Hill, Mindaugas Bridge & Via Baltica',
    country: 'LT',
    bbox: [54.678, 25.252, 54.706, 25.305],
    baseElev: 102.0,
    hills: [
      { lat: 54.6867, lon: 25.2907, r: 155, dh: 42.0 },  // Gediminas Castle Hill!
      { lat: 54.6868, lon: 25.2975, r: 220, dh: 48.0 },  // Three Crosses Hill
      { lat: 54.6890, lon: 25.2845, r: 260, dh: -10.5 }, // Neris River channel
    ],
    spawns: [
      { name: 'Vilnius Mindaugas Bridge (Neris)', lat: 54.6887, lon: 25.2848, yaw: 0.12, kind: 'street' },
      { name: 'Vilnius Konstitucijos Ave (Via Baltica)', lat: 54.6962, lon: 25.2760, yaw: -1.15, kind: 'street' },
    ],
    places: [
      { name: 'Vilnius', lat: 54.6872, lon: 25.2797, kind: 'city' },
    ],
  },
  {
    id: 'lviv_m06_gateway',
    name: 'Lviv Historic Center & M06/E40 Approach',
    country: 'UA',
    bbox: [49.830, 24.005, 49.856, 24.052],
    baseElev: 288.0,
    hills: [
      { lat: 49.8483, lon: 24.0394, r: 340, dh: 76.0 }, // High Castle Hill
    ],
    spawns: [
      { name: 'Lviv Svobody Ave (M06/E40 Gateway)', lat: 49.8419, lon: 24.0268, yaw: 0.25, kind: 'street' },
    ],
    places: [
      { name: 'Lviv', lat: 49.8419, lon: 24.0315, kind: 'city' },
    ],
  },
  {
    id: 'kyiv_m06_gateway',
    name: 'Kyiv Beresteiskyi Ave (M06/E40) & Center',
    country: 'UA',
    bbox: [50.440, 30.460, 50.464, 30.532],
    baseElev: 162.0,
    hills: [
      { lat: 50.4530, lon: 30.5300, r: 500, dh: -56.0 }, // Dnipro right-bank slope
      { lat: 50.4501, lon: 30.5234, r: 450, dh: 12.0 },  // Pechersk/St Sophia ridge
    ],
    spawns: [
      { name: 'Kyiv Beresteiskyi Ave (M06/E40)', lat: 50.4518, lon: 30.4785, yaw: -1.48, kind: 'street' },
      { name: 'Kyiv Khreshchatyk & Maidan', lat: 50.4501, lon: 30.5234, yaw: -0.65, kind: 'street' },
    ],
    places: [
      { name: 'Kyiv', lat: 50.4501, lon: 30.5234, kind: 'city' },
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
    `  way["natural"~"^(water|wood|scrub|grassland)$"](${b});`,
    `  way["waterway"~"^(river|riverbank|canal)$"](${b});`,
    `  way["landuse"~"^(forest|meadow|farmland|grass|residential|commercial|industrial|cemetery|railway)$"](${b});`,
    `  way["leisure"~"^(park|pitch|garden)$"](${b});`,
    `  node["natural"="tree"](${b});`,
    `  node["highway"~"^(traffic_signals|bus_stop|crossing|street_lamp)$"](${b});`,
    `  node["barrier"~"^(border_control|toll_booth|lift_gate)$"](${b});`,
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
        if (!res.ok) {
          throw new Error(`HTTP ${res.status} ${res.statusText}`);
        }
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
  let cacheDir = '/home/user/.gemini/antigravity/scratch/eurasia_packs/_osm_cache_by_ua';
  let force = false;
  for (let i = 0; i < args.length; i++) {
    if ((args[i] === '--cache' || args[i] === '--out') && i + 1 < args.length) cacheDir = args[++i];
    else if (args[i] === '--force') force = true;
  }
  cacheDir = resolve(cacheDir);
  mkdirSync(cacheDir, { recursive: true });
  for (const hub of HUBS) {
    await fetchHub(hub, cacheDir, force);
    await new Promise((r) => setTimeout(r, 800));
  }
  console.log(`[DONE] All ${HUBS.length} OSM hubs cached in ${cacheDir}`);
}

if (import.meta.url === `file://${process.argv[1]}`) {
  main().catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
