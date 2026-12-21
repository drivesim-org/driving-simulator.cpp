#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane c): checks the WebM writer of src/platform/web/library_movie.js in Node – the file it makes of some
 * made-up chunks is read back element by element: the header says "webm", the track has the codec and the size,
 * every chunk is a SimpleBlock with its time and its bytes, a cluster begins at each key frame, the cues point at
 * the clusters, the sizes add up.
 *
 *   node tools/dev/webm-check.mjs      exit 1 if anything is wrong
 */
import { readFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
let lib = null;
globalThis.addToLibrary = (o) => { lib = o; };
const src = readFileSync(join(ROOT, 'external/progressive-engine/src/platform/web/library_movie.js'), 'utf8');
globalThis.FSMOVIE = null;
new Function(src)();
globalThis.FSMOVIE = lib.$FSMOVIE;
const M = lib.$FSMOVIE;
let bad = 0;
const check = (ok, what) => { if (!ok) { console.error('FAIL ' + what); bad++; } };

// sizes and numbers
check(M.size(5).join() === [0x85].join(), 'size 5');
check(M.size(127).join() === [0x40, 127].join(), 'size 127 takes two bytes (0x7f is "unknown")');
check(M.size(300).join() === [0x41, 0x2c].join(), 'size 300');
check(M.uint(1000000).join() === [0x0f, 0x42, 0x40].join(), 'uint 1000000');
check(M.id(0x1A45DFA3).join() === [0x1a, 0x45, 0xdf, 0xa3].join(), 'id of four bytes');
check(M.id(0xA3).join() === [0xa3].join(), 'id of one byte');

// a movie of 7 pictures at 30 a second, key frames at 0 and 4
const chunks = [];
for (let i = 0; i < 7; i++) chunks.push({ data: new Uint8Array(20 + i).fill(i + 1), ms: i * 1000 / 30, key: i === 0 || i === 4 });
const parts = M.webm(chunks, 'V_VP9', 640, 360, 7000 / 30);
const file = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
let at = 0;
for (const p of parts) { file.set(p, at); at += p.length; }

const MASTERS = new Set([0x1A45DFA3, 0x18538067, 0x1549A966, 0x1654AE6B, 0xAE, 0xE0, 0x1F43B675, 0x1C53BB6B, 0xBB, 0xB7]);
const read = (from, to, depth, out) => {
  let p = from;
  while (p < to) {
    let b = file[p], idLen = 1;
    while (idLen < 4 && !(b & (0x80 >> (idLen - 1)))) idLen++;
    let id = 0;
    for (let i = 0; i < idLen; i++) id = id * 256 + file[p + i];
    p += idLen;
    b = file[p];
    let len = 1;
    while (len < 8 && !(b & (0x80 >> (len - 1)))) len++;
    let size = b & (0xff >> len);
    for (let i = 1; i < len; i++) size = size * 256 + file[p + i];
    p += len;
    const el = { id, at: p, size, depth, kids: [] };
    out.push(el);
    if (MASTERS.has(id)) read(p, p + size, depth + 1, el.kids);
    p += size;
  }
  check(p === to, `elements end at ${p}, their parent at ${to}`);
};
const top = [];
read(0, file.length, 0, top);
const num = (el) => { let v = 0; for (let i = 0; i < el.size; i++) v = v * 256 + file[el.at + i]; return v; };
const str = (el) => String.fromCharCode(...file.slice(el.at, el.at + el.size));
const kid = (el, id) => el.kids.find((k) => k.id === id);
check(top.length === 2 && top[0].id === 0x1A45DFA3 && top[1].id === 0x18538067, 'a header and a segment');
check(str(kid(top[0], 0x4282)) === 'webm', 'the document type is webm');
const seg = top[1];
const info = kid(seg, 0x1549A966), tracks = kid(seg, 0x1654AE6B);
check(info && num(kid(info, 0x2AD7B1)) === 1000000, 'time stamps in milliseconds');
check(Math.abs(new DataView(file.buffer, kid(info, 0x4489).at, 8).getFloat64(0) - 7000 / 30) < 1e-9, 'the duration');
const entry = kid(tracks, 0xAE), video = kid(entry, 0xE0);
check(str(kid(entry, 0x86)) === 'V_VP9' && num(kid(entry, 0x83)) === 1, 'a video track of VP9');
check(num(kid(video, 0xB0)) === 640 && num(kid(video, 0xBA)) === 360, 'its size');
const clusters = seg.kids.filter((k) => k.id === 0x1F43B675);
check(clusters.length === 2, `a cluster at each key frame (${clusters.length})`);
let n = 0;
const starts = [];
for (const cl of clusters) {
  // (cluster kids were not read as elements of a master: read them now)
  const kids = [];
  read(cl.at, cl.at + cl.size, 2, kids);
  const base = num(kids[0]);
  starts.push(base);
  check(kids[0].id === 0xE7, 'a cluster begins with its time');
  for (const b of kids.slice(1)) {
    check(b.id === 0xA3, 'a SimpleBlock');
    const rel = (file[b.at + 1] << 8) | file[b.at + 2];
    const want = chunks[n];
    check(file[b.at] === 0x81, 'track 1');
    check(base + rel === Math.round(want.ms), `picture ${n} at ${base + rel} ms, not ${Math.round(want.ms)}`);
    check((file[b.at + 3] === 0x80) === want.key, `picture ${n}: key frame flag`);
    check(b.size === 4 + want.data.length && file[b.at + 4] === n + 1 && file[b.at + b.size - 1] === n + 1, `picture ${n}: its bytes`);
    n++;
  }
}
check(n === 7, `${n} pictures in the file`);
check(starts.join() === [0, 133].join(), `the clusters begin at ${starts.join()} ms`);
const cues = kid(seg, 0x1C53BB6B);
check(cues && cues.kids.length === 2, 'two cue points');
for (let i = 0; cues && i < cues.kids.length; i++) {
  const pos = num(kid(kid(cues.kids[i], 0xB7), 0xF1));
  // (from the segment's first byte of content to the cluster's id: 4 bytes of id and its size's bytes before `at`)
  const idAt = seg.at + pos;
  check(file[idAt] === 0x1f && file[idAt + 1] === 0x43 && file[idAt + 2] === 0xb6 && file[idAt + 3] === 0x75, `cue ${i} points at a cluster`);
  check(num(kid(cues.kids[i], 0xB3)) === starts[i], `cue ${i}: its time`);
}
if (bad) process.exit(1);
console.log(`webm-check: ok (${file.length} bytes, ${n} pictures, ${clusters.length} clusters)`);
