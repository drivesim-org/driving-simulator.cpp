#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fetch real OpenStreetMap road, rail, building, water, and place data via Overpass API
 * for the European Russia flagship hubs of DriveSim 3.0.0 shard `world-ru-west`:
 *   1. Smolensk (M1 Belarus Highway entrance & Dnieper city core)
 *   2. Moscow (Kremlin Embankment, Tverskaya, Kutuzovsky Prospekt, Moscow-City, TTK)
 *   3. Nizhny Novgorod (M7 Volga / Oka confluence, Strelka & Kremlin hill)
 *   4. Kazan (Kazan Kremlin, Kazanka, Millennium Bridge & M7/M12 approach)
 *
 * Output is cached locally under `/home/user/.gemini/antigravity/scratch/eurasia_packs/osm_cache_ru_west/`.
 * Strict EN/DE source rule: zero literal Cyrillic characters in source code.
 */
import { existsSync, mkdirSync, writeFileSync, statSync } from 'node:fs';
import { join } from 'node:path';

const CACHE_DIR = '/home/user/.gemini/antigravity/scratch/eurasia_packs/osm_cache_ru_west';

const OVERPASS_ENDPOINTS = [
  'https://overpass-api.de/api/interpreter',
  'https://overpass.kumi.systems/api/interpreter',
  'https://maps.mail.ru/osm/tools/overpass/api/interpreter',
];

/**
 * Flagship European Russia hubs (strictly real coordinates, all within world-ru-west lon < 55 deg E).
 * Each hub specifies a main road/rail/water/place bbox and one or more focused urban building bboxes
 * so Overpass queries stay fast, complete, and resilient.
 */
export const RU_WEST_HUBS = [
  {
    id: 'smolensk_m1',
    name: 'Smolensk (M1 Belarus Highway)',
    baseElevation: 192.0,
    riverElevation: 168.0,
    // Historic Dnieper crossing & Smolensk center + M1 Belarus northern entrance
    roadBboxes: [
      [54.772, 32.015, 54.804, 32.075], // Smolensk center & Dnieper bridge
      [54.868, 32.005, 54.904, 32.095], // M1 Belarus Highway Smolensk entrance & interchange
    ],
    buildingBboxes: [
      [54.776, 32.025, 54.796, 32.062],
    ],
    spawns: [
      { name: 'Smolensk M1 Belarus Entrance', lat: 54.8878, lon: 32.0492, yawDeg: -82, kind: 'street' },
      { name: 'Smolensk Dnieper Embankment', lat: 54.7892, lon: 32.0472, yawDeg: 18, kind: 'street' },
    ],
    places: [
      { name: 'Smolensk', kind: 'city', lat: 54.7818, lon: 32.0401 },
    ],
  },
  {
    id: 'moscow_center_city',
    name: 'Moscow (Kremlin, Tverskaya, Kutuzovsky, Moscow-City, TTK)',
    baseElevation: 136.0,
    riverElevation: 120.0,
    roadBboxes: [
      [55.736, 37.522, 55.768, 37.638], // Continuous corridor: Moscow-City/TTK -> Kutuzovsky -> Kremlin/Tverskaya
    ],
    buildingBboxes: [
      [55.744, 37.530, 55.756, 37.556], // Moscow-City & Kutuzovsky Prospekt
      [55.746, 37.606, 55.762, 37.634], // Moscow Kremlin, Red Square, Tverskaya & Zaryadye
    ],
    spawns: [
      { name: 'Moscow Kremlin Embankment', lat: 55.7490, lon: 37.6215, yawDeg: -95, kind: 'street' },
      { name: 'Moscow Kutuzovsky Prospekt (Moscow-City)', lat: 55.7438, lon: 37.5435, yawDeg: -62, kind: 'street' },
      { name: 'Moscow Tverskaya Street', lat: 55.7592, lon: 37.6105, yawDeg: 36, kind: 'street' },
    ],
    places: [
      { name: 'Moscow', kind: 'city', lat: 55.7558, lon: 37.6173 },
      { name: 'Moscow-City', kind: 'town', lat: 55.7495, lon: 37.5378 },
    ],
  },
  {
    id: 'nizhny_novgorod_m7',
    name: 'Nizhny Novgorod (M7 Volga / Oka Confluence)',
    baseElevation: 108.0,
    riverElevation: 68.0,
    roadBboxes: [
      [56.308, 43.938, 56.342, 44.022], // Oka-Volga Strelka, Kanavinsky & Metro bridges, Kremlin
      [56.286, 43.820, 56.318, 43.905], // M7 Volga Highway western approach
    ],
    buildingBboxes: [
      [56.318, 43.968, 56.334, 44.012], // Oka confluence & Kremlin hill
    ],
    spawns: [
      { name: 'Nizhny Novgorod Oka Confluence (Kanavinsky Bridge)', lat: 56.3266, lon: 43.9808, yawDeg: -52, kind: 'street' },
      { name: 'Nizhny Novgorod M7 Volga Approach', lat: 56.3012, lon: 43.8625, yawDeg: -74, kind: 'street' },
    ],
    places: [
      { name: 'Nizhny Novgorod', kind: 'city', lat: 56.3269, lon: 44.0059 },
    ],
  },
  {
    id: 'kazan_kremlin_m7_m12',
    name: 'Kazan (Kremlin, Millennium Bridge, M7-M12)',
    baseElevation: 72.0,
    riverElevation: 53.0,
    roadBboxes: [
      [55.786, 49.092, 55.822, 49.156], // Kazan Kremlin, Kazanka River & Millennium Bridge
      [55.878, 49.085, 55.908, 49.165], // M7 Volga Kazan northern bypass interchange
    ],
    buildingBboxes: [
      [55.792, 49.100, 55.814, 49.146], // Kazan Kremlin & Millennium Bridge approaches
    ],
    spawns: [
      { name: 'Kazan Millennium Bridge', lat: 55.8058, lon: 49.1441, yawDeg: 8, kind: 'street' },
      { name: 'Kazan Kremlin Embankment', lat: 55.7982, lon: 49.1095, yawDeg: -82, kind: 'street' },
      { name: 'Kazan M7 Volga Highway', lat: 55.8935, lon: 49.1220, yawDeg: -86, kind: 'street' },
    ],
    places: [
      { name: 'Kazan', kind: 'city', lat: 55.7961, lon: 49.1064 },
    ],
  },
];

function buildRoadsQuery(bbox) {
  const b = bbox.join(',');
  return `[out:json][timeout:60];
(
  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link|secondary|secondary_link|tertiary|tertiary_link|unclassified|residential|living_street|service)$"](${b});
  way["railway"~"^(rail|tram|light_rail|subway)$"](${b});
  way["natural"="water"](${b});
  way["waterway"~"^(river|riverbank|canal)$"](${b});
  relation["natural"="water"](${b});
  way["landuse"~"^(forest|grass|meadow|residential|commercial|industrial|retail|railway)$"](${b});
  way["leisure"~"^(park|garden|pitch)$"](${b});
  node["highway"~"^(traffic_signals|bus_stop|crossing|motorway_junction)$"](${b});
  node["place"~"^(city|town|suburb|quarter)$"](${b});
);
out body;
>;
out skel qt;`;
}

function buildBuildingsQuery(bbox) {
  const b = bbox.join(',');
  return `[out:json][timeout:60];
(
  way["building"](${b});
);
out body;
>;
out skel qt;`;
}

async function queryOverpass(ql, label) {
  let lastErr = null;
  for (let attempt = 0; attempt < OVERPASS_ENDPOINTS.length * 2; attempt++) {
    const endpoint = OVERPASS_ENDPOINTS[attempt % OVERPASS_ENDPOINTS.length];
    try {
      const resp = await fetch(endpoint, {
        method: 'POST',
        headers: {
          'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8',
          'User-Agent': 'DriveSim300MapBuilder/1.0',
        },
        body: `data=${encodeURIComponent(ql)}`,
        signal: AbortSignal.timeout(70000),
      });
      if (!resp.ok) {
        const txt = (await resp.text()).slice(0, 160);
        throw new Error(`HTTP ${resp.status} from ${endpoint}: ${txt}`);
      }
      const data = await resp.json();
      if (!data || !Array.isArray(data.elements)) {
        throw new Error(`Invalid JSON elements from ${endpoint}`);
      }
      console.log(`  [OSM] ${label}: ${data.elements.length} elements via ${new URL(endpoint).host}`);
      return data;
    } catch (err) {
      lastErr = err;
      console.warn(`  [OSM-RETRY] ${label} (${attempt + 1}): ${err.message}`);
      await new Promise((r) => setTimeout(r, 2500 + attempt * 1500));
    }
  }
  throw new Error(`Overpass failed for ${label}: ${lastErr?.message}`);
}

export async function fetchAllHubs({ force = false } = {}) {
  mkdirSync(CACHE_DIR, { recursive: true });
  const results = [];
  for (const hub of RU_WEST_HUBS) {
    const outPath = join(CACHE_DIR, `${hub.id}.json`);
    if (!force && existsSync(outPath) && statSync(outPath).size > 2048) {
      console.log(`[OSM-CACHE] Using cached ${hub.id}.json (${(statSync(outPath).size / 1024).toFixed(1)} KB)`);
      results.push(outPath);
      continue;
    }
    console.log(`[OSM-FETCH] Fetching ${hub.name}...`);
    const nodeMap = new Map();
    const wayMap = new Map();
    const relMap = new Map();
    const ingest = (elList) => {
      for (const el of elList) {
        if (el.type === 'node') {
          const prev = nodeMap.get(el.id);
          if (!prev || (!prev.tags && el.tags)) nodeMap.set(el.id, el);
        } else if (el.type === 'way') {
          const prev = wayMap.get(el.id);
          if (!prev || (!prev.tags && el.tags)) wayMap.set(el.id, el);
        } else if (el.type === 'relation') {
          relMap.set(el.id, el);
        }
      }
    };

    for (let i = 0; i < hub.roadBboxes.length; i++) {
      const d = await queryOverpass(buildRoadsQuery(hub.roadBboxes[i]), `${hub.id}:roads[${i}]`);
      ingest(d.elements);
      await new Promise((r) => setTimeout(r, 1200));
    }
    for (let i = 0; i < hub.buildingBboxes.length; i++) {
      const d = await queryOverpass(buildBuildingsQuery(hub.buildingBboxes[i]), `${hub.id}:bldgs[${i}]`);
      ingest(d.elements);
      await new Promise((r) => setTimeout(r, 1200));
    }

    const merged = {
      hub,
      fetchedAt: new Date().toISOString(),
      elements: [...nodeMap.values(), ...wayMap.values(), ...relMap.values()],
    };
    writeFileSync(outPath, JSON.stringify(merged));
    const kb = (statSync(outPath).size / 1024).toFixed(1);
    console.log(`  [SAVED] ${hub.id}.json (${kb} KB, ${nodeMap.size} nodes, ${wayMap.size} ways, ${relMap.size} rels)`);
    results.push(outPath);
  }
  return results;
}

if (process.argv[1] && process.argv[1].endsWith('fetch-osm.mjs')) {
  const force = process.argv.includes('--force');
  fetchAllHubs({ force }).catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
