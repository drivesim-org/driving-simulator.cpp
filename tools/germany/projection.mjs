#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pan-Eurasian coordinate projections & Trans-Eurasian corridor planner matching
 * src/geo/proj.{h,cpp} and src/world/macroworld.{h,cpp}:
 *
 *   - "lcc_eurasia": WGS84 Lambert Conformal Conic (2SP)
 *       phi1 = 47.0 deg N, phi2 = 60.0 deg N, origin (51.2535 deg N, 9.4000 deg E)
 *       Maintains < 1.2% scale error across 5,500+ km from Western Europe through
 *       Germany, Poland, Belarus, Ukraine, Moscow, Kazan, Yekaterinburg, and Omsk
 *       up to the western approach of Novosibirsk (<= 82.5 deg E, excluding the city).
 *   - "utm32n": Legacy ETRS89 / UTM zone 32N anchored at Baunatal/Kassel (E 528000, N 5678000).
 *
 * Usage:
 *   node tools/germany/projection.mjs --check        # Run round-trip & distortion self-checks
 *   node tools/germany/projection.mjs --corridor     # Print Trans-Eurasian highway macro-cells
 *   node tools/germany/projection.mjs --json-parity  # Emit reference points for C++ parity tests
 */

import { pathToFileURL } from 'node:url';

export const DEG2RAD = Math.PI / 180.0;
export const RAD2DEG = 180.0 / Math.PI;

export const WGS84_A = 6378137.0;
export const WGS84_F = 1.0 / 298.257223563;
export const WGS84_E2 = WGS84_F * (2.0 - WGS84_F);

export const WORLD_ORIGIN_E = 528000.0;
export const WORLD_ORIGIN_N = 5678000.0;
export const GRID_OFFSET = 200000.0;
export const TILE_SIZE = 500.0;
export const MACRO_TILES = 32;
export const MACRO_SIZE = TILE_SIZE * MACRO_TILES; // 16,000 m
export const MACRO_ID_BIAS = 256;
export const MACRO_ID_STRIDE = 512;

export const LCC_EURASIA_PHI1_DEG = 47.0;
export const LCC_EURASIA_PHI2_DEG = 60.0;
export const LCC_EURASIA_PHI0_DEG = 51.2535;
export const LCC_EURASIA_LAM0_DEG = 9.4000;

/** Strict pan-Eurasian corridor longitude bounds: Western Germany (5.0 deg E) through west of Novosibirsk (<= 82.5 deg E, excluding Novosibirsk city at 82.93 deg E). */
export const EURASIA_WEST_LIMIT_LON = 5.0;
export const EURASIA_EAST_LIMIT_LON = 82.5;

export function isWithinEurasiaBounds(latDeg, lonDeg, maxLon = EURASIA_EAST_LIMIT_LON) {
  return latDeg >= 35.0 && latDeg <= 72.0 && lonDeg >= -12.0 && lonDeg <= maxLon;
}

const LCC = (() => {
  const e = Math.sqrt(WGS84_E2);
  const mOf = (phi) => {
    const s = Math.sin(phi);
    return Math.cos(phi) / Math.sqrt(1.0 - WGS84_E2 * s * s);
  };
  const tOf = (phi) => {
    const es = e * Math.sin(phi);
    return Math.tan(Math.PI * 0.25 - phi * 0.5) / Math.pow((1.0 - es) / (1.0 + es), e * 0.5);
  };
  const phi1 = LCC_EURASIA_PHI1_DEG * DEG2RAD;
  const phi2 = LCC_EURASIA_PHI2_DEG * DEG2RAD;
  const phi0 = LCC_EURASIA_PHI0_DEG * DEG2RAD;
  const lam0 = LCC_EURASIA_LAM0_DEG * DEG2RAD;
  const m1 = mOf(phi1);
  const m2 = mOf(phi2);
  const t1 = tOf(phi1);
  const t2 = tOf(phi2);
  const t0 = tOf(phi0);
  const n = (Math.log(m1) - Math.log(m2)) / (Math.log(t1) - Math.log(t2));
  const F = m1 / (n * Math.pow(t1, n));
  const rho0 = WGS84_A * F * Math.pow(t0, n);
  return { e, n, F, rho0, lam0, mOf, tOf };
})();

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function wrapDeltaLonRad(dLam) {
  while (dLam > Math.PI) dLam -= 2.0 * Math.PI;
  while (dLam < -Math.PI) dLam += 2.0 * Math.PI;
  return dLam;
}

export function lccEurasiaLatLonToWorld(latDeg, lonDeg) {
  const phi = clamp(latDeg, -85.0, 89.5) * DEG2RAD;
  const dLam = wrapDeltaLonRad(lonDeg * DEG2RAD - LCC.lam0);
  const rho = WGS84_A * LCC.F * Math.pow(LCC.tOf(phi), LCC.n);
  const theta = LCC.n * dLam;
  const x = rho * Math.sin(theta);
  const north = LCC.rho0 - rho * Math.cos(theta);
  return { x, z: -north };
}

export function lccEurasiaWorldToLatLon(x, z) {
  const north = -z;
  const dy = LCC.rho0 - north;
  const rho = Math.hypot(x, dy);
  if (rho < 1e-9) return { lat: 90.0, lon: LCC_EURASIA_LAM0_DEG };
  const theta = Math.atan2(x, dy);
  const lam = LCC.lam0 + theta / LCC.n;
  const t = Math.pow(rho / (WGS84_A * LCC.F), 1.0 / LCC.n);
  let phi = Math.PI * 0.5 - 2.0 * Math.atan(t);
  for (let iter = 0; iter < 8; iter++) {
    const es = LCC.e * Math.sin(phi);
    const next = Math.PI * 0.5 - 2.0 * Math.atan(t * Math.pow((1.0 - es) / (1.0 + es), LCC.e * 0.5));
    if (Math.abs(next - phi) < 1e-14) {
      phi = next;
      break;
    }
    phi = next;
  }
  let lon = lam * RAD2DEG;
  while (lon > 180.0) lon -= 360.0;
  while (lon < -180.0) lon += 360.0;
  return { lat: phi * RAD2DEG, lon };
}

export function lccEurasiaConvergenceRad(lonDeg) {
  return LCC.n * wrapDeltaLonRad(lonDeg * DEG2RAD - LCC.lam0);
}

export function lccEurasiaScaleFactor(latDeg) {
  const phi = clamp(latDeg, -85.0, 89.5) * DEG2RAD;
  const m = LCC.mOf(phi);
  if (m < 1e-12) return 1.0;
  const rho = WGS84_A * LCC.F * Math.pow(LCC.tOf(phi), LCC.n);
  return (rho * LCC.n) / (WGS84_A * m);
}

export function latLonToUtm32(latDeg, lonDeg) {
  const k0 = 0.9996;
  const e2 = WGS84_E2;
  const ep2 = e2 / (1.0 - e2);
  const phi = latDeg * DEG2RAD;
  const lam = lonDeg * DEG2RAD;
  const lam0 = 9.0 * DEG2RAD;
  const sinP = Math.sin(phi);
  const cosP = Math.cos(phi);
  const tanP = Math.tan(phi);
  const N = WGS84_A / Math.sqrt(1.0 - e2 * sinP * sinP);
  const T = tanP * tanP;
  const C = ep2 * cosP * cosP;
  const A = cosP * (lam - lam0);
  const M =
    WGS84_A *
    ((1.0 - e2 / 4.0 - (3.0 * e2 * e2) / 64.0 - (5.0 * e2 * e2 * e2) / 256.0) * phi -
      ((3.0 * e2) / 8.0 + (3.0 * e2 * e2) / 32.0 + (45.0 * e2 * e2 * e2) / 1024.0) * Math.sin(2.0 * phi) +
      ((15.0 * e2 * e2) / 256.0 + (45.0 * e2 * e2 * e2) / 1024.0) * Math.sin(4.0 * phi) -
      ((35.0 * e2 * e2 * e2) / 3072.0) * Math.sin(6.0 * phi));
  const A2 = A * A;
  const A3 = A2 * A;
  const A4 = A2 * A2;
  const A5 = A4 * A;
  const A6 = A4 * A2;
  const east =
    500000.0 +
    k0 * N * (A + ((1.0 - T + C) * A3) / 6.0 + ((5.0 - 18.0 * T + T * T + 72.0 * C - 58.0 * ep2) * A5) / 120.0);
  const north =
    k0 *
    (M +
      N *
        tanP *
        (A2 / 2.0 +
          ((5.0 - T + 9.0 * C + 4.0 * C * C) * A4) / 24.0 +
          ((61.0 - 58.0 * T + T * T + 600.0 * C - 330.0 * ep2) * A6) / 720.0));
  return { east, north };
}

export function latLonToWorld(latDeg, lonDeg, projection = 'lcc_eurasia', originE = WORLD_ORIGIN_E, originN = WORLD_ORIGIN_N) {
  if (projection === 'lcc_eurasia' || projection === 'eurasia' || projection === 'lcc') {
    return lccEurasiaLatLonToWorld(latDeg, lonDeg);
  }
  const { east, north } = latLonToUtm32(latDeg, lonDeg);
  return { x: east - originE, z: -(north - originN) };
}

export function macroIndex(v) {
  return Math.floor((v + GRID_OFFSET) / MACRO_SIZE);
}

export function macroOfLatLon(latDeg, lonDeg, projection = 'lcc_eurasia') {
  const { x, z } = latLonToWorld(latDeg, lonDeg, projection);
  const mx = macroIndex(x);
  const mz = macroIndex(z);
  return { mx, mz, key: `${mx}_${mz}`, x, z };
}

/** Canonical multi-repo Hugging Face Datasets shards for pan-Eurasian rollout. */
export const EURASIA_SHARDS = [
  {
    id: 'world-de',
    country: 'DE',
    baseUrl: 'https://huggingface.co/datasets/drivesim/map-assets/resolve/main/',
    description: 'Germany (Wave 1 full nationwide coverage)',
  },
  {
    id: 'world-pl',
    country: 'PL',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-pl/resolve/main/',
    description: 'Poland (A2/E30 Berlin-Warsaw-Terespol corridor & country fill)',
  },
  {
    id: 'world-cz-sk',
    country: 'CZ',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-cz-sk/resolve/main/',
    description: 'Czechia & Slovakia',
  },
  {
    id: 'world-baltics',
    country: 'LT',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-baltics/resolve/main/',
    description: 'Baltics (Lithuania, Latvia, Estonia: Via Baltica E67 corridor)',
  },
  {
    id: 'world-by-ua',
    country: 'BY',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-by-ua/resolve/main/',
    description: 'Belarus (M1/E30 Brest-Minsk-Orsha) & Ukraine',
  },
  {
    id: 'world-ru-west',
    country: 'RU',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-ru-west/resolve/main/',
    description: 'European Russia (M1 Smolensk-Moscow, M10/M11 Saint Petersburg, M7/M12 Nizhny Novgorod-Kazan-Ufa)',
  },
  {
    id: 'world-ru-ural-siberia',
    country: 'RU',
    baseUrl: 'https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/',
    description: 'Ural & West Siberia (Yekaterinburg-Tyumen-Omsk-Barabinsk <= 82.5 deg E, excluding Novosibirsk)',
  },
];

export function shardIdForPoint(country, lonDeg) {
  if (country === 'DE') return 'world-de';
  if (country === 'PL') return 'world-pl';
  if (country === 'CZ' || country === 'SK') return 'world-cz-sk';
  if (country === 'LT' || country === 'LV' || country === 'EE') return 'world-baltics';
  if (country === 'BY' || country === 'UA') return 'world-by-ua';
  if (country === 'RU') return lonDeg < 55.0 ? 'world-ru-west' : 'world-ru-ural-siberia';
  return 'world-de';
}

/**
 * Wave 2 Trans-Eurasian Highway Corridor spine:
 * Baunatal -> Hannover -> Berlin -> Warsaw -> Brest -> Minsk -> Smolensk -> Moscow ->
 * Nizhny Novgorod -> Kazan -> Ufa -> Yekaterinburg -> Tyumen -> Omsk -> Barabinsk ->
 * Kochenevo west approach (82.2 deg E, strictly < 82.5 deg E, excluding Novosibirsk).
 */
export const EURASIA_CORRIDOR_WAYPOINTS = [
  { name: 'Baunatal', lat: 51.2535, lon: 9.4000, country: 'DE' },
  { name: 'Hannover', lat: 52.3759, lon: 9.7320, country: 'DE' },
  { name: 'Magdeburg', lat: 52.1205, lon: 11.6276, country: 'DE' },
  { name: 'Berlin', lat: 52.5200, lon: 13.4050, country: 'DE' },
  { name: 'Frankfurt (Oder)', lat: 52.3471, lon: 14.5506, country: 'DE' },
  { name: 'Poznan', lat: 52.4064, lon: 16.9252, country: 'PL' },
  { name: 'Lodz', lat: 51.7592, lon: 19.4560, country: 'PL' },
  { name: 'Warsaw', lat: 52.2297, lon: 21.0122, country: 'PL' },
  { name: 'Brest', lat: 52.0976, lon: 23.7341, country: 'BY' },
  { name: 'Baranovichi', lat: 53.1327, lon: 26.0139, country: 'BY' },
  { name: 'Minsk', lat: 53.9006, lon: 27.5590, country: 'BY' },
  { name: 'Orsha', lat: 54.5081, lon: 30.4172, country: 'BY' },
  { name: 'Smolensk', lat: 54.7818, lon: 32.0401, country: 'RU' },
  { name: 'Vyazma', lat: 55.2104, lon: 34.2951, country: 'RU' },
  { name: 'Moscow', lat: 55.7558, lon: 37.6173, country: 'RU' },
  { name: 'Vladimir', lat: 56.1291, lon: 40.4066, country: 'RU' },
  { name: 'Nizhny Novgorod', lat: 56.3269, lon: 44.0059, country: 'RU' },
  { name: 'Cheboksary', lat: 56.1439, lon: 47.2489, country: 'RU' },
  { name: 'Kazan', lat: 55.7961, lon: 49.1064, country: 'RU' },
  { name: 'Naberezhnye Chelny', lat: 55.7436, lon: 52.3958, country: 'RU' },
  { name: 'Ufa', lat: 54.7388, lon: 55.9721, country: 'RU' },
  { name: 'Yekaterinburg', lat: 56.8389, lon: 60.6057, country: 'RU' },
  { name: 'Tyumen', lat: 57.1522, lon: 65.5272, country: 'RU' },
  { name: 'Ishim', lat: 56.1128, lon: 69.4902, country: 'RU' },
  { name: 'Omsk', lat: 54.9885, lon: 73.3242, country: 'RU' },
  { name: 'Tatarsk', lat: 55.2194, lon: 75.9685, country: 'RU' },
  { name: 'Barabinsk', lat: 55.3514, lon: 78.3569, country: 'RU' },
  { name: 'Chulym', lat: 55.0974, lon: 80.9617, country: 'RU' },
  { name: 'Kochenevo Approach', lat: 55.0200, lon: 82.2000, country: 'RU' },
];

/** Northern Baltic corridor branch (Via Baltica E67 -> Saint Petersburg -> Moscow). */
export const EURASIA_BALTIC_CORRIDOR_WAYPOINTS = [
  { name: 'Warsaw', lat: 52.2297, lon: 21.0122, country: 'PL' },
  { name: 'Bialystok', lat: 53.1325, lon: 23.1688, country: 'PL' },
  { name: 'Kaunas', lat: 54.8985, lon: 23.9036, country: 'LT' },
  { name: 'Vilnius', lat: 54.6872, lon: 25.2797, country: 'LT' },
  { name: 'Riga', lat: 56.9496, lon: 24.1052, country: 'LV' },
  { name: 'Tallinn', lat: 59.4370, lon: 24.7536, country: 'EE' },
  { name: 'Narva', lat: 59.3772, lon: 28.1903, country: 'EE' },
  { name: 'Saint Petersburg', lat: 59.9311, lon: 30.3609, country: 'RU' },
  { name: 'Tver', lat: 56.8587, lon: 35.9176, country: 'RU' },
  { name: 'Moscow', lat: 55.7558, lon: 37.6173, country: 'RU' },
];

/**
 * Sample corridor polyline waypoints every ~6 km and collect the covering
 * 16 x 16 km macro-cells (expanded by `padCells` in each direction), strictly
 * clamping to `lon <= maxLon` so Novosibirsk (82.93 deg E) is never included.
 */
export function buildCorridorCells({
  padCells = 0,
  maxLon = EURASIA_EAST_LIMIT_LON,
  waypoints = EURASIA_CORRIDOR_WAYPOINTS,
} = {}) {
  const map = new Map();
  for (let i = 0; i + 1 < waypoints.length; i++) {
    const a = waypoints[i];
    const b = waypoints[i + 1];
    const pa = lccEurasiaLatLonToWorld(a.lat, a.lon);
    const pb = lccEurasiaLatLonToWorld(b.lat, b.lon);
    const dist = Math.hypot(pb.x - pa.x, pb.z - pa.z);
    const steps = Math.max(1, Math.ceil(dist / 6000.0));
    for (let s = 0; s <= steps; s++) {
      const t = s / steps;
      const lat = a.lat + (b.lat - a.lat) * t;
      const lon = a.lon + (b.lon - a.lon) * t;
      if (lon > maxLon) continue;
      const country = t < 0.5 ? a.country : b.country;
      const shardId = shardIdForPoint(country, lon);
      const { mx, mz } = macroOfLatLon(lat, lon, 'lcc_eurasia');
      for (let dz = -padCells; dz <= padCells; dz++) {
        for (let dx = -padCells; dx <= padCells; dx++) {
          const cx = mx + dx;
          const cz = mz + dz;
          const centerX = (cx + 0.5) * MACRO_SIZE - GRID_OFFSET;
          const centerZ = (cz + 0.5) * MACRO_SIZE - GRID_OFFSET;
          const centerLL = lccEurasiaWorldToLatLon(centerX, centerZ);
          if (centerLL.lon > maxLon) continue;
          const key = `${cx}_${cz}`;
          if (!map.has(key)) {
            map.set(key, { mx: cx, mz: cz, key, country, shardId });
          }
        }
      }
    }
  }
  return [...map.values()].sort((u, v) => (u.mz !== v.mz ? u.mz - v.mz : u.mx - v.mx));
}

export const PARITY_CITIES = [
  { name: 'Lisbon', lat: 38.7223, lon: -9.1393 },
  { name: 'WestDE_5E', lat: 51.0000, lon: 5.0000 },
  { name: 'Aachen', lat: 50.7753, lon: 6.0839 },
  { name: 'Baunatal', lat: 51.2535, lon: 9.4000 },
  { name: 'Berlin', lat: 52.5200, lon: 13.4050 },
  { name: 'Munich', lat: 48.1351, lon: 11.5820 },
  { name: 'Warsaw', lat: 52.2297, lon: 21.0122 },
  { name: 'Vilnius', lat: 54.6872, lon: 25.2797 },
  { name: 'Riga', lat: 56.9496, lon: 24.1052 },
  { name: 'Tallinn', lat: 59.4370, lon: 24.7536 },
  { name: 'Minsk', lat: 53.9006, lon: 27.5590 },
  { name: 'Kyiv', lat: 50.4501, lon: 30.5234 },
  { name: 'SaintPetersburg', lat: 59.9311, lon: 30.3609 },
  { name: 'Moscow', lat: 55.7558, lon: 37.6173 },
  { name: 'Kazan', lat: 55.7961, lon: 49.1064 },
  { name: 'Yekaterinburg', lat: 56.8389, lon: 60.6057 },
  { name: 'Omsk', lat: 54.9885, lon: 73.3242 },
  { name: 'Barabinsk', lat: 55.3514, lon: 78.3569 },
  { name: 'KochenevoWest', lat: 55.0200, lon: 82.2000 },
];

function runCli() {
  const args = new Set(process.argv.slice(2));
  if (args.has('--json-parity')) {
    const out = PARITY_CITIES.map((c) => {
      const w = lccEurasiaLatLonToWorld(c.lat, c.lon);
      const cell = macroOfLatLon(c.lat, c.lon, 'lcc_eurasia');
      return {
        name: c.name,
        lat: c.lat,
        lon: c.lon,
        x: w.x,
        z: w.z,
        mx: cell.mx,
        mz: cell.mz,
        convRad: lccEurasiaConvergenceRad(c.lon),
        scale: lccEurasiaScaleFactor(c.lat),
      };
    });
    console.log(JSON.stringify(out, null, 2));
    return;
  }

  if (args.has('--corridor')) {
    const cells = buildCorridorCells({ padCells: 0 });
    const byShard = new Map();
    for (const c of cells) {
      byShard.set(c.shardId, (byShard.get(c.shardId) ?? 0) + 1);
    }
    console.log(`Trans-Eurasian Highway Corridor (<= ${EURASIA_EAST_LIMIT_LON} deg E, excl. Novosibirsk): ${cells.length} spine macro-cells`);
    for (const [sid, count] of byShard.entries()) {
      console.log(`  ${sid.padEnd(22)} ${count} cells`);
    }
    return;
  }

  // Default / --check: verify round-trip accuracy, scale distortion, and 512x512 frame fit.
  let maxErrM = 0;
  let maxScaleErrPct = 0;
  for (const c of PARITY_CITIES) {
    const { x, z } = lccEurasiaLatLonToWorld(c.lat, c.lon);
    const inv = lccEurasiaWorldToLatLon(x, z);
    const back = lccEurasiaLatLonToWorld(inv.lat, inv.lon);
    const errM = Math.hypot(back.x - x, back.z - z);
    maxErrM = Math.max(maxErrM, errM);
    const k = lccEurasiaScaleFactor(c.lat);
    const scaleErrPct = Math.abs(k - 1.0) * 100.0;
    if (c.lat >= 46.5 && c.lat <= 60.5) maxScaleErrPct = Math.max(maxScaleErrPct, scaleErrPct);
    const mx = macroIndex(x);
    const mz = macroIndex(z);
    if (mx < -MACRO_ID_BIAS || mx >= MACRO_ID_STRIDE - MACRO_ID_BIAS || mz < -MACRO_ID_BIAS || mz >= MACRO_ID_STRIDE - MACRO_ID_BIAS) {
      throw new Error(`${c.name} cell (${mx}, ${mz}) outside primary 512x512 Eurasia frame`);
    }
    if (errM > 1e-6) {
      throw new Error(`${c.name} LCC round-trip error ${errM} m exceeds 1e-6 m`);
    }
    console.log(
      `${c.name.padEnd(15)} lat=${c.lat.toFixed(4).padStart(7)} lon=${c.lon.toFixed(4).padStart(8)} ` +
        `x=${(x / 1000).toFixed(1).padStart(8)} km z=${(z / 1000).toFixed(1).padStart(8)} km ` +
        `cell=(${String(mx).padStart(4)},${String(mz).padStart(4)}) k=${k.toFixed(5)} err=${errM.toExponential(1)} m`,
    );
  }
  const nsk = macroOfLatLon(55.0084, 82.9357, 'lcc_eurasia');
  const corridor = buildCorridorCells({ padCells: 0 });
  if (corridor.some((c) => c.key === nsk.key)) {
    throw new Error(`Novosibirsk city cell ${nsk.key} must be excluded from corridor`);
  }
  console.log(
    `projection.mjs: OK (maxRoundTripErr=${maxErrM.toExponential(2)} m, maxCorridorScaleErr=${maxScaleErrPct.toFixed(3)}%, ` +
      `corridorCells=${corridor.length}, Novosibirsk ${nsk.key} excluded)`,
  );
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  runCli();
}
