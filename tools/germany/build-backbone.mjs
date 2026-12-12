#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Build the nationwide Tier-1 highway backbone ("BBN1" binary format matching
 * src/world/backbone.cpp byte-for-byte) from one or more regional road network
 * files:
 *   - regional `net.bin` / `net.bin.gz` (FSB1 kind:"net" binary containers),
 *   - regional `routes.json` / `routes.json.gz` (RouteGraph JSON or nodes/edges JSON), and/or
 *   - geographic pan-Eurasian highway corridors JSON (`{ corridors: [{ name, cls, speed, points: [{ lat, lon }] }] }`).
 *
 * Filters to motorway, trunk, primary, and secondary road classes (CLS <= 7 by
 * default), enforces optional eastern longitude cutoff (<= 82.5 deg E in lcc_eurasia,
 * excluding Novosibirsk), deduplicates overlapping ways across adjacent regions,
 * and stitches boundary portals across regions into one connected routing graph.
 *
 * Usage:
 *   node tools/germany/build-backbone.mjs --in <file-or-dir> [--in <file2> ...] \
 *     --out <out/backbone.bbn> [--projection utm32n|lcc_eurasia] [--max-lon 82.5] \
 *     [--max-class 7] [--portal-snap 18] [--max-seg-m 8000] [--no-global-ids]
 */
import { existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { gunzipSync } from 'node:zlib';
import { EURASIA_EAST_LIMIT_LON, latLonToWorld, lccEurasiaWorldToLatLon } from './projection.mjs';

const CLS_BY_NAME = {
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

const DEFAULT_SPEED_KMH = [130, 60, 100, 60, 80, 50, 70, 50, 60, 50, 50, 30, 10, 20, 20];

const TURN_STRAIGHT = 0;
const TURN_LEFT = 1;
const TURN_RIGHT = 2;
const TURN_UTURN = 3;

const RG_NO_ENTRY = 2;

function parseArgs(argv) {
  const opts = {
    inputs: [],
    outFile: 'out/backbone.bbn',
    projection: '',
    maxLon: null,
    noEastLimit: false,
    maxSegM: 8000.0,
    maxClass: 7, // motorway(0) .. secondary_link(7)
    portalSnap: 18.0, // metres for cross-region portal stitching
    includeGlobalIds: true,
    quiet: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--in' && i + 1 < argv.length) {
      for (const p of argv[++i].split(',')) {
        const t = p.trim();
        if (t) opts.inputs.push(t);
      }
    } else if (a === '--out' && i + 1 < argv.length) opts.outFile = argv[++i];
    else if (a === '--projection' && i + 1 < argv.length) opts.projection = argv[++i];
    else if (a === '--max-lon' && i + 1 < argv.length) {
      opts.maxLon = Number(argv[++i]);
      if (!Number.isFinite(opts.maxLon)) throw new Error('--max-lon must be a finite longitude in degrees');
    } else if (a === '--no-east-limit') opts.noEastLimit = true;
    else if (a === '--max-seg-m' && i + 1 < argv.length) opts.maxSegM = Math.max(100.0, Number(argv[++i]));
    else if (a === '--max-class' && i + 1 < argv.length) opts.maxClass = Number(argv[++i]);
    else if (a === '--portal-snap' && i + 1 < argv.length) opts.portalSnap = Number(argv[++i]);
    else if (a === '--no-global-ids') opts.includeGlobalIds = false;
    else if (a === '--quiet') opts.quiet = true;
    else if (a === '--help' || a === '-h') {
      console.log(
        'Usage: node tools/germany/build-backbone.mjs --in <net.bin.gz|routes.json.gz|corridors.json|dir> [--in ...] ' +
          '--out <backbone.bbn> [--projection utm32n|lcc_eurasia] [--max-lon 82.5 | --no-east-limit] ' +
          '[--max-seg-m 8000] [--max-class 7] [--portal-snap 18] [--no-global-ids]',
      );
      process.exit(0);
    } else if (!a.startsWith('-')) {
      opts.inputs.push(a);
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }
  if (opts.inputs.length === 0) {
    throw new Error('At least one --in <net.bin.gz|routes.json.gz|corridors.json|dir> input is required.');
  }
  if (opts.projection && opts.projection !== 'utm32n' && opts.projection !== 'lcc_eurasia') {
    throw new Error(`Unsupported --projection '${opts.projection}' (expected utm32n or lcc_eurasia).`);
  }
  opts.outFile = resolve(opts.outFile);
  return opts;
}

function expandInputs(inputs) {
  const files = [];
  for (const raw of inputs) {
    const p = resolve(raw);
    if (!existsSync(p)) throw new Error(`Input not found: ${p}`);
    const st = statSync(p);
    if (st.isDirectory()) {
      for (const name of readdirSync(p).sort()) {
        if (/^(net\.bin|routes\.json)(\.gz)?$/i.test(name) || /\.routes\.json(\.gz)?$/i.test(name)) {
          files.push(join(p, name));
        }
      }
    } else {
      files.push(p);
    }
  }
  if (files.length === 0) throw new Error('No net.bin(.gz) or routes.json(.gz) files found in inputs.');
  return files;
}

function maybeGunzip(buf) {
  if (buf.length >= 2 && buf[0] === 0x1f && buf[1] === 0x8b) return gunzipSync(buf);
  return buf;
}

function parseClass(val) {
  if (typeof val === 'number' && Number.isFinite(val)) return Math.max(0, Math.min(14, val | 0));
  if (typeof val === 'string') {
    const k = val.toLowerCase().trim();
    if (k in CLS_BY_NAME) return CLS_BY_NAME[k];
  }
  return 11; // residential
}

function computeSecs(len, speedKmh, cls) {
  const spd = speedKmh > 0 ? speedKmh : DEFAULT_SPEED_KMH[cls] ?? 50;
  const mps = Math.max(2.0, Math.min(spd / 3.6, 36.0));
  return Math.max(0.5, len) / mps;
}

function readFsbSection(raw, base, sec) {
  const { off, n, t, c = 0, s = 1 } = sec;
  const start = base + off;
  const bytesPerElem = t === 'u8' || t === 'i8' ? 1 : t === 'u16' || t === 'i16' ? 2 : 4;
  let bytes;
  if (c === 0) {
    bytes = raw.subarray(start, start + n * bytesPerElem);
  } else if (c === 1 || c === 2) {
    // CODING_PLANES / CODING_DELTA (matching src/world/tilefmt.cpp decodeSection)
    const count = n;
    const planeSize = count * bytesPerElem;
    const src = raw.subarray(start, start + planeSize);
    bytes = Buffer.allocUnsafe(planeSize);
    const stride = Math.max(1, s | 0);
    const groups = Math.floor(count / stride);
    let pos = 0;
    for (let comp = 0; comp < stride; comp++) {
      const vals = new Uint32Array(groups);
      for (let b = 0; b < bytesPerElem; b++) {
        for (let g = 0; g < groups; g++) {
          vals[g] |= src[pos++] << (b * 8);
        }
      }
      if (c === 2) {
        let acc = 0;
        for (let g = 0; g < groups; g++) {
          acc = (acc + vals[g]) >>> 0;
          vals[g] = acc;
        }
      }
      for (let g = 0; g < groups; g++) {
        const idx = (g * stride + comp) * bytesPerElem;
        const v = vals[g];
        for (let b = 0; b < bytesPerElem; b++) bytes[idx + b] = (v >>> (b * 8)) & 0xff;
      }
    }
  } else {
    throw new Error(`Unsupported FSB1 section coding ${c} in net.bin`);
  }

  const copy = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
  switch (t) {
    case 'u8':
      return new Uint8Array(copy);
    case 'i8':
      return new Int8Array(copy);
    case 'u16':
      return new Uint16Array(copy);
    case 'i16':
      return new Int16Array(copy);
    case 'u32':
      return new Uint32Array(copy);
    case 'i32':
      return new Int32Array(copy);
    case 'f32':
    default:
      return new Float32Array(copy);
  }
}

/** Extract filtered highway ways & turns from an FSB1 kind:"net" binary buffer. */
function loadNetBinary(raw, maxClass, regionIdx) {
  const jlen = raw.readUInt32LE(4);
  const header = JSON.parse(raw.subarray(8, 8 + jlen).toString('utf8'));
  if (header.kind !== 'net') throw new Error(`Expected FSB1 kind="net", got "${header.kind}"`);
  const base = 8 + jlen;
  const secs = header.sections ?? {};
  if (!secs.edgeA || header.edges === 0) return { ways: [], turns: [] };

  const nodeX = readFsbSection(raw, base, secs.nodeX);
  const nodeZ = readFsbSection(raw, base, secs.nodeZ);
  const edgeA = readFsbSection(raw, base, secs.edgeA);
  const edgeB = readFsbSection(raw, base, secs.edgeB);
  const edgeLen = readFsbSection(raw, base, secs.edgeLen);
  const edgeCls = readFsbSection(raw, base, secs.edgeCls);
  const wayKind = readFsbSection(raw, base, secs.wayKind);
  const waySpeed = readFsbSection(raw, base, secs.waySpeed);
  const first = readFsbSection(raw, base, secs.first);
  const to = secs.to ? readFsbSection(raw, base, secs.to) : new Uint32Array(0);
  const turn = secs.turn ? readFsbSection(raw, base, secs.turn) : new Uint8Array(0);
  const across = secs.across ? readFsbSection(raw, base, secs.across) : new Uint16Array(0);

  const E = edgeA.length;
  const localToOut = new Int32Array(E * 2).fill(-1);
  const ways = [];

  for (let e = 0; e < E; e++) {
    const cls = edgeCls[e];
    if (cls > maxClass) continue;
    for (let dir = 0; dir < 2; dir++) {
      const w = e * 2 + dir;
      const spd = waySpeed[w];
      if (spd === 0) continue;
      if ((wayKind[w] & RG_NO_ENTRY) !== 0) continue;
      const a = dir === 0 ? edgeA[e] : edgeB[e];
      const b = dir === 0 ? edgeB[e] : edgeA[e];
      const len = Math.max(0.5, edgeLen[e]);
      const secsVal = computeSecs(len, spd, cls);
      localToOut[w] = ways.length;
      ways.push({
        len,
        secs: secsVal,
        kind: wayKind[w],
        cls,
        x0: nodeX[a],
        z0: nodeZ[a],
        x1: nodeX[b],
        z1: nodeZ[b],
        globalEdgeId: (regionIdx << 20) | (e & 0xfffff),
        regionIdx,
      });
    }
  }

  const turns = [];
  for (let w = 0; w < E * 2; w++) {
    const src = localToOut[w];
    if (src < 0) continue;
    const k0 = first[w];
    const k1 = first[w + 1];
    for (let k = k0; k < k1; k++) {
      const dst = localToOut[to[k]];
      if (dst < 0) continue;
      turns.push({
        from: src,
        to: dst,
        turn: turn[k] ?? TURN_STRAIGHT,
        across: (across[k] ?? 0) / 10.0,
      });
    }
  }
  return { ways, turns };
}

/** Extract filtered highway ways & turns from a routes.json(.gz) or geographic corridors JSON file. */
function loadRoutesJson(text, maxClass, regionIdx, opts = {}) {
  const doc = JSON.parse(text);
  const ways = [];
  const turns = [];

  // Format D: Geographic corridors { projection?, corridors: [{ name?, cls?, highway?, speed?, oneway?, points: [{lat, lon} | [lat, lon]] }] }
  if (Array.isArray(doc.corridors)) {
    const proj = opts.projection || doc.projection || 'lcc_eurasia';
    const maxLon =
      !opts.noEastLimit && proj === 'lcc_eurasia'
        ? (opts.maxLon ?? EURASIA_EAST_LIMIT_LON)
        : opts.maxLon;
    const maxSegM = opts.maxSegM ?? 8000.0;
    let edgeSeq = 0;

    for (let corrIdx = 0; corrIdx < doc.corridors.length; corrIdx++) {
      const corr = doc.corridors[corrIdx];
      if (!corr || !Array.isArray(corr.points) || corr.points.length < 2) continue;
      const cls = parseClass(corr.cls ?? corr.highway ?? 'motorway');
      if (cls > maxClass) continue;
      const speed = Number(corr.speed ?? corr.maxspeed ?? DEFAULT_SPEED_KMH[cls] ?? 110);
      const oneway = Boolean(corr.oneway);
      const stitchGroup = regionIdx * 10000 + corrIdx;

      const pts = [];
      for (const rawPt of corr.points) {
        const lat = Array.isArray(rawPt) ? Number(rawPt[0]) : Number(rawPt.lat);
        const lon = Array.isArray(rawPt) ? Number(rawPt[1]) : Number(rawPt.lon);
        if (!Number.isFinite(lat) || !Number.isFinite(lon)) continue;
        if (maxLon !== null && lon > maxLon) continue;
        const w = latLonToWorld(lat, lon, proj);
        pts.push({ lat, lon, x: w.x, z: w.z });
      }
      if (pts.length < 2) continue;

      const fwdChain = [];
      const bwdChain = [];
      for (let i = 0; i + 1 < pts.length; i++) {
        const a = pts[i];
        const b = pts[i + 1];
        const legDist = Math.hypot(b.x - a.x, b.z - a.z);
        if (!(legDist > 1.0)) continue;
        const steps = Math.max(1, Math.ceil(legDist / maxSegM));
        for (let s = 0; s < steps; s++) {
          const t0 = s / steps;
          const t1 = (s + 1) / steps;
          const x0 = a.x + (b.x - a.x) * t0;
          const z0 = a.z + (b.z - a.z) * t0;
          const x1 = a.x + (b.x - a.x) * t1;
          const z1 = a.z + (b.z - a.z) * t1;
          const len = Math.max(0.5, Math.hypot(x1 - x0, z1 - z0));
          const secs = computeSecs(len, speed, cls);
          const eid = edgeSeq++;

          const fIdx = ways.length;
          ways.push({
            len,
            secs,
            kind: 0,
            cls,
            x0,
            z0,
            x1,
            z1,
            globalEdgeId: (regionIdx << 20) | (eid & 0xfffff),
            regionIdx,
            stitchGroup,
          });
          fwdChain.push(fIdx);

          if (!oneway) {
            const bIdx = ways.length;
            ways.push({
              len,
              secs,
              kind: 0,
              cls,
              x0: x1,
              z0: z1,
              x1: x0,
              z1: z0,
              globalEdgeId: (regionIdx << 20) | (eid & 0xfffff),
              regionIdx,
              stitchGroup,
            });
            bwdChain.push(bIdx);
          }
        }
      }

      for (let i = 0; i + 1 < fwdChain.length; i++) {
        const u = fwdChain[i];
        const v = fwdChain[i + 1];
        turns.push({ from: u, to: v, turn: classifyTurn(ways[u], ways[v]), across: 0.0 });
      }
      for (let i = bwdChain.length - 1; i > 0; i--) {
        const u = bwdChain[i];
        const v = bwdChain[i - 1];
        turns.push({ from: u, to: v, turn: classifyTurn(ways[u], ways[v]), across: 0.0 });
      }
    }
    return { ways, turns };
  }

  // Format A: RouteGraph parallel arrays { len, secs, kind, cls, x0, z0, x1, z1, first, to, turn, across }
  if (Array.isArray(doc.x0) && Array.isArray(doc.x1) && Array.isArray(doc.cls)) {
    const n = doc.x0.length;
    const mapIdx = new Int32Array(n).fill(-1);
    for (let i = 0; i < n; i++) {
      const cls = parseClass(doc.cls[i]);
      if (cls > maxClass) continue;
      const len = Math.max(0.5, Number(doc.len?.[i] ?? Math.hypot(doc.x1[i] - doc.x0[i], doc.z1[i] - doc.z0[i])));
      if (!(len > 0)) continue;
      const kind = Number(doc.kind?.[i] ?? 0) & 0xff;
      if ((kind & RG_NO_ENTRY) !== 0) continue;
      const secs = Number(doc.secs?.[i] ?? computeSecs(len, doc.speed?.[i] ?? 0, cls));
      mapIdx[i] = ways.length;
      ways.push({
        len,
        secs,
        kind,
        cls,
        x0: Number(doc.x0[i]),
        z0: Number(doc.z0[i]),
        x1: Number(doc.x1[i]),
        z1: Number(doc.z1[i]),
        globalEdgeId: Number(doc.globalEdgeId?.[i] ?? ((regionIdx << 20) | (i & 0xfffff))),
        regionIdx,
      });
    }
    if (Array.isArray(doc.first) && Array.isArray(doc.to)) {
      for (let i = 0; i < n; i++) {
        const src = mapIdx[i];
        if (src < 0) continue;
        for (let k = doc.first[i]; k < doc.first[i + 1]; k++) {
          const dst = mapIdx[doc.to[k]];
          if (dst < 0) continue;
          turns.push({
            from: src,
            to: dst,
            turn: Number(doc.turn?.[k] ?? TURN_STRAIGHT) & 0xff,
            across: Number(doc.across?.[k] ?? 0),
          });
        }
      }
    }
    return { ways, turns };
  }

  // Format B: { ways: [{ id?, x0, z0, x1, z1, len?, secs?, speed?, cls, kind?, turns?: [{ to, turn, across }] }] }
  if (Array.isArray(doc.ways)) {
    const idToOut = new Map();
    for (let i = 0; i < doc.ways.length; i++) {
      const w = doc.ways[i];
      const cls = parseClass(w.cls ?? w.highway ?? w.class);
      if (cls > maxClass) continue;
      const kind = Number(w.kind ?? 0) & 0xff;
      if ((kind & RG_NO_ENTRY) !== 0) continue;
      const x0 = Number(w.x0);
      const z0 = Number(w.z0);
      const x1 = Number(w.x1);
      const z1 = Number(w.z1);
      const len = Math.max(0.5, Number(w.len ?? Math.hypot(x1 - x0, z1 - z0)));
      const secs = Number(w.secs ?? computeSecs(len, Number(w.speed ?? w.maxspeed ?? 0), cls));
      const outIdx = ways.length;
      idToOut.set(w.id ?? i, outIdx);
      ways.push({
        len,
        secs,
        kind,
        cls,
        x0,
        z0,
        x1,
        z1,
        globalEdgeId: Number(w.globalEdgeId ?? ((regionIdx << 20) | (i & 0xfffff))),
        regionIdx,
      });
    }
    for (let i = 0; i < doc.ways.length; i++) {
      const w = doc.ways[i];
      const src = idToOut.get(w.id ?? i);
      if (src === undefined || !Array.isArray(w.turns)) continue;
      for (const tr of w.turns) {
        const dst = idToOut.get(typeof tr === 'number' ? tr : tr.to);
        if (dst === undefined) continue;
        turns.push({
          from: src,
          to: dst,
          turn: Number(typeof tr === 'object' ? tr.turn ?? TURN_STRAIGHT : TURN_STRAIGHT) & 0xff,
          across: Number(typeof tr === 'object' ? tr.across ?? 0 : 0),
        });
      }
    }
    return { ways, turns };
  }

  // Format C: { nodes: [{ id?, x, z } | [id, {x,z}]], edges: [{ a, b, c|cls, lf?, lb?, mf?, mb?, len? }] }
  if (Array.isArray(doc.nodes) && Array.isArray(doc.edges)) {
    const nodePos = new Map();
    for (let i = 0; i < doc.nodes.length; i++) {
      const entry = doc.nodes[i];
      if (Array.isArray(entry)) nodePos.set(entry[0], entry[1]);
      else nodePos.set(entry.id ?? i, entry);
    }
    const outByNode = new Map();
    const edgeRecs = [];
    for (let i = 0; i < doc.edges.length; i++) {
      const rawEdge = doc.edges[i];
      const eid = Array.isArray(rawEdge) ? rawEdge[0] : rawEdge.id ?? i;
      const e = Array.isArray(rawEdge) ? rawEdge[1] : rawEdge;
      const cls = parseClass(e.c ?? e.cls ?? e.highway);
      if (cls > maxClass) continue;
      const na = nodePos.get(e.a);
      const nb = nodePos.get(e.b);
      if (!na || !nb) continue;
      const len = Math.max(0.5, Number(e.len ?? Math.hypot(nb.x - na.x, nb.z - na.z)));
      const lf = e.lf ?? 1;
      const lb = e.lb ?? (e.oneway ? 0 : 1);
      if (lf > 0) {
        const idx = ways.length;
        ways.push({
          len,
          secs: computeSecs(len, Number(e.mf ?? e.speed ?? 0), cls),
          kind: 0,
          cls,
          x0: na.x,
          z0: na.z,
          x1: nb.x,
          z1: nb.z,
          globalEdgeId: (regionIdx << 20) | (eid & 0xfffff),
          regionIdx,
        });
        edgeRecs.push({ idx, fromNode: e.a, toNode: e.b });
        if (!outByNode.has(e.a)) outByNode.set(e.a, []);
        outByNode.get(e.a).push({ idx, fromNode: e.a, toNode: e.b });
      }
      if (lb > 0) {
        const idx = ways.length;
        ways.push({
          len,
          secs: computeSecs(len, Number(e.mb ?? e.speed ?? 0), cls),
          kind: 0,
          cls,
          x0: nb.x,
          z0: nb.z,
          x1: na.x,
          z1: na.z,
          globalEdgeId: (regionIdx << 20) | (eid & 0xfffff),
          regionIdx,
        });
        edgeRecs.push({ idx, fromNode: e.b, toNode: e.a });
        if (!outByNode.has(e.b)) outByNode.set(e.b, []);
        outByNode.get(e.b).push({ idx, fromNode: e.b, toNode: e.a });
      }
    }
    for (const r of edgeRecs) {
      const w0 = ways[r.idx];
      const nexts = outByNode.get(r.toNode) ?? [];
      for (const nx of nexts) {
        if (nx.toNode === r.fromNode) continue; // skip immediate U-turn
        const w1 = ways[nx.idx];
        turns.push({
          from: r.idx,
          to: nx.idx,
          turn: classifyTurn(w0, w1),
          across: 8.0,
        });
      }
    }
    return { ways, turns };
  }

  throw new Error('Unrecognized JSON schema in routes input.');
}

function classifyTurn(w0, w1) {
  const dx0 = w0.x1 - w0.x0;
  const dz0 = w0.z1 - w0.z0;
  const dx1 = w1.x1 - w1.x0;
  const dz1 = w1.z1 - w1.z0;
  const l0 = Math.hypot(dx0, dz0);
  const l1 = Math.hypot(dx1, dz1);
  if (!(l0 > 1e-3) || !(l1 > 1e-3)) return TURN_STRAIGHT;
  const dot = (dx0 * dx1 + dz0 * dz1) / (l0 * l1);
  const cross = (dx0 * dz1 - dz0 * dx1) / (l0 * l1);
  if (dot < -0.75) return TURN_UTURN;
  if (dot > 0.7) return TURN_STRAIGHT;
  return cross > 0 ? TURN_RIGHT : TURN_LEFT;
}

function isReversePair(a, b, tol = 2.0) {
  return (
    Math.hypot(a.x0 - b.x1, a.z0 - b.z1) <= tol &&
    Math.hypot(a.x1 - b.x0, a.z1 - b.z0) <= tol
  );
}

/**
 * Merge regional highway graphs:
 *   1. Deduplicate overlapping ways via quantized endpoint + class signature.
 *   2. Remap & deduplicate intra-region turns.
 *   3. Stitch cross-region boundary portals within `portalSnap` metres.
 */
function mergeBackboneGraphs(parts, portalSnap) {
  const wayKeyMap = new Map();
  const ways = [];
  const adj = []; // array of Map<dst, { turn, across }>

  const addTurn = (src, dst, turn, across) => {
    if (src === dst || src < 0 || dst < 0) return false;
    const m = adj[src];
    if (m.has(dst)) return false;
    m.set(dst, { turn, across });
    return true;
  };

  let rawWays = 0;
  let dedupedWays = 0;

  for (const part of parts) {
    rawWays += part.ways.length;
    const remap = new Int32Array(part.ways.length);
    for (let i = 0; i < part.ways.length; i++) {
      const w = part.ways[i];
      const q = (v) => Math.round(v * 2); // 0.5 m quantization
      const sig = `${q(w.x0)},${q(w.z0)}>${q(w.x1)},${q(w.z1)}:${w.cls}`;
      let id = wayKeyMap.get(sig);
      if (id === undefined) {
        id = ways.length;
        wayKeyMap.set(sig, id);
        ways.push(w);
        adj.push(new Map());
      } else {
        dedupedWays++;
      }
      remap[i] = id;
    }
    for (const t of part.turns) {
      addTurn(remap[t.from], remap[t.to], t.turn, t.across);
    }
  }

  // Spatial portal stitching across regions (and connecting disconnected boundary stubs).
  let stitchedTurns = 0;
  if (portalSnap > 0 && ways.length > 1) {
    const cellSize = Math.max(20.0, portalSnap);
    const startGrid = new Map();
    const cellKey = (cx, cz) => `${cx},${cz}`;
    for (let i = 0; i < ways.length; i++) {
      const cx = Math.floor(ways[i].x0 / cellSize);
      const cz = Math.floor(ways[i].z0 / cellSize);
      const k = cellKey(cx, cz);
      let bucket = startGrid.get(k);
      if (!bucket) {
        bucket = [];
        startGrid.set(k, bucket);
      }
      bucket.push(i);
    }

    const snap2 = portalSnap * portalSnap;
    for (let i = 0; i < ways.length; i++) {
      const w0 = ways[i];
      const hasAnyOut = adj[i].size > 0;
      const cx0 = Math.floor(w0.x1 / cellSize);
      const cz0 = Math.floor(w0.z1 / cellSize);
      for (let dz = -1; dz <= 1; dz++) {
        for (let dx = -1; dx <= 1; dx++) {
          const bucket = startGrid.get(cellKey(cx0 + dx, cz0 + dz));
          if (!bucket) continue;
          for (const j of bucket) {
            if (j === i) continue;
            const w1 = ways[j];
            // Stitch whenever regions/corridors differ OR when a boundary stub has no outgoing turns yet.
            const g0 = w0.stitchGroup ?? w0.regionIdx;
            const g1 = w1.stitchGroup ?? w1.regionIdx;
            if (g0 === g1 && hasAnyOut) continue;
            const ddx = w1.x0 - w0.x1;
            const ddz = w1.z0 - w0.z1;
            const d2 = ddx * ddx + ddz * ddz;
            if (d2 > snap2) continue;
            if (isReversePair(w0, w1, Math.max(2.0, portalSnap * 0.5))) continue;
            const tKind = classifyTurn(w0, w1);
            if (tKind === TURN_UTURN) continue;
            if (addTurn(i, j, tKind, Math.sqrt(d2))) stitchedTurns++;
          }
        }
      }
    }
  }

  return { ways, adj, rawWays, dedupedWays, stitchedTurns };
}

/**
 * Encode BackboneGraph into exact "BBN1" binary buffer matching src/world/backbone.cpp byte-for-byte:
 *   20B header: "BBN1", u32 flags (bit 0 = globalEdgeId), u32 n, u32 m, u32 reserved(0)
 *   Ways: len[n] f32, secs[n] f32, kind[n] u8, cls[n] u8,
 *         x0[n] f32, z0[n] f32, x1[n] f32, z1[n] f32,
 *         first[n+1] u32, optional globalEdgeId[n] i32
 *   Turns: to[m] u32, turn[m] u8, across[m] f32
 */
function encodeBbn1(ways, adj, includeGlobalIds) {
  const n = ways.length;
  const first = new Uint32Array(n + 1);
  let m = 0;
  for (let i = 0; i < n; i++) {
    first[i] = m;
    m += adj[i].size;
  }
  first[n] = m;

  const hasGlobal = includeGlobalIds && n > 0;
  const flags = hasGlobal ? 1 : 0;
  const totalBytes = 20 + n * (30 + (hasGlobal ? 4 : 0)) + 4 + m * 9;
  const buf = Buffer.allocUnsafe(totalBytes);
  let off = 0;

  buf.write('BBN1', off, 4, 'ascii');
  off += 4;
  buf.writeUInt32LE(flags, off);
  off += 4;
  buf.writeUInt32LE(n, off);
  off += 4;
  buf.writeUInt32LE(m, off);
  off += 4;
  buf.writeUInt32LE(0, off);
  off += 4;

  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].len, off);
  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].secs, off);
  for (let i = 0; i < n; i++, off += 1) buf[off] = ways[i].kind & 0xff;
  for (let i = 0; i < n; i++, off += 1) buf[off] = ways[i].cls & 0xff;
  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].x0, off);
  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].z0, off);
  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].x1, off);
  for (let i = 0; i < n; i++, off += 4) buf.writeFloatLE(ways[i].z1, off);
  for (let i = 0; i <= n; i++, off += 4) buf.writeUInt32LE(first[i], off);
  if (hasGlobal) {
    for (let i = 0; i < n; i++, off += 4) buf.writeInt32LE(ways[i].globalEdgeId | 0, off);
  }

  // Turn arrays: flatten deterministically sorted by destination way ID per source way.
  const flatTo = new Uint32Array(m);
  const flatTurn = new Uint8Array(m);
  const flatAcross = new Float32Array(m);
  let k = 0;
  for (let i = 0; i < n; i++) {
    const sortedEntries = [...adj[i].entries()].sort((a, b) => a[0] - b[0]);
    for (const [dst, info] of sortedEntries) {
      flatTo[k] = dst;
      flatTurn[k] = info.turn & 0xff;
      flatAcross[k] = info.across;
      k++;
    }
  }
  for (let i = 0; i < m; i++, off += 4) buf.writeUInt32LE(flatTo[i], off);
  for (let i = 0; i < m; i++, off += 1) buf[off] = flatTurn[i];
  for (let i = 0; i < m; i++, off += 4) buf.writeFloatLE(flatAcross[i], off);

  if (off !== totalBytes) {
    throw new Error(`Internal BBN1 byte count mismatch: wrote ${off}, expected ${totalBytes}`);
  }
  return { buf, n, m };
}

function filterPartByEastLimit(part, maxLon) {
  if (maxLon === null) return { part, dropped: 0 };
  const remap = new Int32Array(part.ways.length).fill(-1);
  const ways = [];
  let dropped = 0;
  for (let i = 0; i < part.ways.length; i++) {
    const w = part.ways[i];
    const p0 = lccEurasiaWorldToLatLon(w.x0, w.z0);
    const p1 = lccEurasiaWorldToLatLon(w.x1, w.z1);
    if (p0.lon > maxLon || p1.lon > maxLon) {
      dropped++;
      continue;
    }
    remap[i] = ways.length;
    ways.push(w);
  }
  const turns = [];
  for (const t of part.turns) {
    const src = remap[t.from];
    const dst = remap[t.to];
    if (src >= 0 && dst >= 0) turns.push({ from: src, to: dst, turn: t.turn, across: t.across });
  }
  return { part: { ways, turns }, dropped };
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const t0 = Date.now();
  const files = expandInputs(opts.inputs);
  const eastLimitLon =
    !opts.noEastLimit && opts.projection === 'lcc_eurasia'
      ? (opts.maxLon ?? EURASIA_EAST_LIMIT_LON)
      : opts.maxLon;

  const parts = [];
  let droppedEastWays = 0;
  for (let idx = 0; idx < files.length; idx++) {
    const f = files[idx];
    const raw = maybeGunzip(readFileSync(f));
    let part;
    if (raw.length >= 8 && raw.subarray(0, 4).toString('ascii') === 'FSB1') {
      part = loadNetBinary(raw, opts.maxClass, idx);
    } else {
      part = loadRoutesJson(raw.toString('utf8'), opts.maxClass, idx, opts);
    }
    if (eastLimitLon !== null && opts.projection === 'lcc_eurasia') {
      const filtered = filterPartByEastLimit(part, eastLimitLon);
      part = filtered.part;
      droppedEastWays += filtered.dropped;
    }
    parts.push(part);
  }

  const merged = mergeBackboneGraphs(parts, opts.portalSnap);
  const { buf, n, m } = encodeBbn1(merged.ways, merged.adj, opts.includeGlobalIds);
  mkdirSync(dirname(opts.outFile), { recursive: true });
  writeFileSync(opts.outFile, buf);

  if (!opts.quiet) {
    const elapsed = ((Date.now() - t0) / 1000).toFixed(2);
    const eastNote = droppedEastWays > 0 ? `, droppedEast(>${eastLimitLon}E)=${droppedEastWays}` : '';
    console.log(
      `build-backbone: ${files.length} input(s) -> ${n} ways (${merged.dedupedWays} deduped${eastNote}), ` +
        `${m} turns (${merged.stitchedTurns} stitched), ${(buf.length / 1024).toFixed(1)} KB BBN1 ` +
        `written to ${opts.outFile} in ${elapsed} s`,
    );
  }
}

main();
