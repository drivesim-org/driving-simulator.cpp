#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fetch real OpenStreetMap roads, railways, buildings, water, landuse, and places
 * via Overpass API for the DriveSim 3.0.0 Ural & Western Siberia shard
 * (`drivesim/world-ru-ural-siberia`), strictly enforcing lon <= EURASIA_EAST_LIMIT_LON (82.5)
 * so Novosibirsk city (82.93 deg E) is never fetched or included.
 *
 * Usage:
 *   node tools/eurasia/ru_ural_siberia/fetch-osm.mjs \
 *     [--cache-dir /home/user/.gemini/antigravity/scratch/eurasia_packs/world-ru-ural-siberia/_cache]
 */

import { existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { EURASIA_EAST_LIMIT_LON, macroOfLatLon } from '../../germany/projection.mjs';

export const DEFAULT_CACHE_DIR =
  '/home/user/.gemini/antigravity/scratch/eurasia_packs/_work_ru_ural_siberia/cache';

const OVERPASS_ENDPOINTS = [
  'https://overpass-api.de/api/interpreter',
  'https://lz4.overpass-api.de/api/interpreter',
  'https://z.overpass-api.de/api/interpreter',
  'https://overpass.kumi.systems/api/interpreter',
];

/**
 * Flagship Ural & Western Siberia hubs (strictly <= 82.5 deg E, excluding Novosibirsk).
 */
export const HUBS = [
  {
    id: 'yekaterinburg_obelisk_p242',
    label: 'Europe-Asia Border Obelisk (P242 17 km)',
    city: 'Yekaterinburg West',
    highwayRef: 'R242',
    center: { lat: 56.8318, lon: 60.3536 },
    bbox: [56.820, 60.326, 56.844, 60.382], // [south, west, north, east]
    baseElevM: 332.0,
    reliefM: 28.0,
    riverElevM: 312.0,
  },
  {
    id: 'yekaterinburg_center_plotinka',
    label: 'Yekaterinburg Center (Plotinka / Iset Tower / Vysotsky)',
    city: 'Yekaterinburg',
    highwayRef: 'R242',
    center: { lat: 56.8389, lon: 60.6057 },
    bbox: [56.826, 60.578, 56.852, 60.634],
    baseElevM: 254.0,
    reliefM: 24.0,
    riverElevM: 238.0,
  },
  {
    id: 'tyumen_tura_embankment',
    label: 'Tyumen Center (P351 / Tura River Embankment)',
    city: 'Tyumen',
    highwayRef: 'R351',
    center: { lat: 57.1558, lon: 65.5315 },
    bbox: [57.143, 65.502, 57.169, 65.562],
    baseElevM: 84.0,
    reliefM: 16.0,
    riverElevM: 64.0,
  },
  {
    id: 'omsk_irtysh_metrobridge',
    label: 'Omsk Center (P402/P254 / Irtysh River & Metro Bridge)',
    city: 'Omsk',
    highwayRef: 'R254',
    center: { lat: 54.9885, lon: 73.3580 },
    bbox: [54.975, 73.324, 55.003, 73.392],
    baseElevM: 86.0,
    reliefM: 14.0,
    riverElevM: 69.0,
  },
  {
    id: 'barabinsk_p254_siberia',
    label: 'Barabinsk P254 West Siberia Checkpoint',
    city: 'Barabinsk',
    highwayRef: 'R254',
    center: { lat: 55.3514, lon: 78.3569 },
    bbox: [55.341, 78.334, 55.363, 78.382],
    baseElevM: 118.0,
    reliefM: 7.0,
    riverElevM: 111.0,
  },
];

export function assertWestOfNovosibirsk(lat, lon, ctx = 'point') {
  if (!Number.isFinite(lat) || !Number.isFinite(lon)) {
    throw new Error(`Invalid coordinates for ${ctx}: (${lat}, ${lon})`);
  }
  if (lon > EURASIA_EAST_LIMIT_LON) {
    throw new Error(
      `EAST LIMIT VIOLATION in ${ctx}: lon=${lon.toFixed(4)} > EURASIA_EAST_LIMIT_LON (${EURASIA_EAST_LIMIT_LON}); Novosibirsk must be excluded!`,
    );
  }
}

function buildOverpassQuery(bbox) {
  const [s, w, n, e] = bbox;
  const b = `${s.toFixed(5)},${w.toFixed(5)},${n.toFixed(5)},${e.toFixed(5)}`;
  return [
    '[out:json][timeout:60];',
    '(',
    `  way["highway"~"^(motorway|motorway_link|trunk|trunk_link|primary|primary_link|secondary|secondary_link|tertiary|tertiary_link|unclassified|residential|living_street|service)$"](${b});`,
    `  way["railway"~"^(rail|tram|light_rail)$"](${b});`,
    `  way["building"](${b});`,
    `  way["natural"~"^(water|wood|scrub|grassland)$"](${b});`,
    `  way["waterway"~"^(river|riverbank|canal|stream)$"](${b});`,
    `  way["landuse"~"^(forest|residential|commercial|industrial|retail|meadow|farmland|grass|recreation_ground|cemetery|railway)$"](${b});`,
    `  way["leisure"~"^(park|garden|pitch)$"](${b});`,
    `  node["highway"~"^(traffic_signals|bus_stop|crossing|street_lamp)$"](${b});`,
    `  node["railway"~"^(level_crossing|crossing|station|halt)$"](${b});`,
    `  node["place"~"^(city|town|village|suburb|quarter)$"](${b});`,
    ');',
    'out body;',
    '>;',
    'out skel qt;',
  ].join('\n');
}

async function fetchOverpass(query, label) {
  let lastErr = null;
  for (let attempt = 0; attempt < 6; attempt++) {
    const endpoint = OVERPASS_ENDPOINTS[attempt % OVERPASS_ENDPOINTS.length];
    try {
      const resp = await fetch(endpoint, {
        method: 'POST',
        headers: {
          'Content-Type': 'application/x-www-form-urlencoded; charset=UTF-8',
          'User-Agent': 'DriveSimEurasiaBuilder/3.0 (non-commercial map packer)',
        },
        body: `data=${encodeURIComponent(query)}`,
        signal: AbortSignal.timeout(70000),
      });
      if (!resp.ok) {
        const snippet = (await resp.text()).slice(0, 180).replace(/\s+/g, ' ');
        throw new Error(`HTTP ${resp.status} from ${endpoint}: ${snippet}`);
      }
      const text = await resp.text();
      if (!text.trim().startsWith('{')) {
        throw new Error(`Non-JSON payload from ${endpoint}: ${text.slice(0, 120)}`);
      }
      const data = JSON.parse(text);
      if (!Array.isArray(data.elements)) {
        throw new Error(`Missing elements array from ${endpoint}`);
      }
      return data;
    } catch (err) {
      lastErr = err;
      const waitMs = 2000 + attempt * 2000;
      console.warn(`[OSM RETRY ${attempt + 1}/6] ${label} via ${endpoint}: ${err.message} (wait ${waitMs} ms)`);
      await new Promise((r) => setTimeout(r, waitMs));
    }
  }
  throw new Error(`Failed Overpass fetch for ${label}: ${lastErr?.message ?? 'unknown error'}`);
}

export async function fetchAllHubs(cacheDir = DEFAULT_CACHE_DIR, force = false) {
  const dir = resolve(cacheDir);
  mkdirSync(dir, { recursive: true });
  const results = [];

  for (const hub of HUBS) {
    const [s, w, n, e] = hub.bbox;
    assertWestOfNovosibirsk(hub.center.lat, hub.center.lon, `${hub.id}.center`);
    assertWestOfNovosibirsk(n, e, `${hub.id}.bbox.NE`);
    assertWestOfNovosibirsk(s, w, `${hub.id}.bbox.SW`);
    const cell = macroOfLatLon(hub.center.lat, hub.center.lon, 'lcc_eurasia');

    const outPath = join(dir, `${hub.id}.osm.json`);
    if (!force && existsSync(outPath) && statSync(outPath).size > 2048) {
      const cached = JSON.parse(readFileSync(outPath, 'utf8'));
      console.log(
        `[OSM CACHED] ${hub.id.padEnd(32)} cell=${cell.key.padEnd(9)} elements=${cached.elements?.length ?? 0}`,
      );
      results.push({ hub, path: outPath, elements: cached.elements?.length ?? 0 });
      continue;
    }

    console.log(`[OSM FETCH]  ${hub.id} bbox=[${hub.bbox.join(',')}] cell=${cell.key} ...`);
    const query = buildOverpassQuery(hub.bbox);
    const data = await fetchOverpass(query, hub.id);
    writeFileSync(outPath, JSON.stringify(data));
    console.log(
      `[OSM OK]     ${hub.id.padEnd(32)} cell=${cell.key.padEnd(9)} elements=${data.elements.length} (${(statSync(outPath).size / 1024).toFixed(1)} KB)`,
    );
    results.push({ hub, path: outPath, elements: data.elements.length });
    await new Promise((r) => setTimeout(r, 1500));
  }
  return results;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  let cacheDir = DEFAULT_CACHE_DIR;
  let force = false;
  for (let i = 2; i < process.argv.length; i++) {
    if (process.argv[i] === '--cache-dir' && i + 1 < process.argv.length) cacheDir = process.argv[++i];
    else if (process.argv[i] === '--force') force = true;
  }
  await fetchAllHubs(cacheDir, force);
}
