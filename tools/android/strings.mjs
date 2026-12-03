#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The app's name for Android, in every language of the game: android/res/values/strings.xml
 * (English, for every other phone) and android/res/values-<language>/strings.xml, out of the
 * game's own texts (i18n-extra/<code>.json: name.sub – "DriveSim: " and what follows it there).
 *
 *   node tools/android/strings.mjs            write them
 *   node tools/android/strings.mjs --check    write nothing: exit 1 if any would change
 *
 * Run it again when a name.sub changes, and commit what it writes (tools/android/apk.sh compiles
 * android/res as it is).
 */
import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const CHECK = process.argv.includes('--check');
/** Android's own codes where they differ from the game's (Indonesian is "in" in resource folders) */
const FOLDER = { id: 'in' };

/** a text as a string resource: XML's and aapt2's own characters escaped */
const xml = (s) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/\\/g, '\\\\').replace(/'/g, "\\'").replace(/"/g, '\\"').replace(/^([@?])/, '\\$1');

let stale = 0;
for (const file of readdirSync(join(ROOT, 'i18n-extra')).sort()) {
  const code = file.replace(/\.json$/, '');
  const sub = JSON.parse(readFileSync(join(ROOT, 'i18n-extra', file), 'utf8'))['name.sub'];
  if (!sub) {
    console.error(`strings.mjs: i18n-extra/${file} has no name.sub`);
    process.exit(1);
  }
  const text =
    `<?xml version="1.0" encoding="utf-8"?>\n<!-- SPDX-License-Identifier: AGPL-3.0-only – written by tools/android/strings.mjs from i18n-extra/${file} -->\n` +
    `<resources>\n    <string name="app_name">${xml(`DriveSim: ${sub}`)}</string>\n</resources>\n`;
  for (const folder of code === 'en' ? ['values', 'values-en'] : [`values-${FOLDER[code] ?? code}`]) {
    const path = join(ROOT, 'android/res', folder, 'strings.xml');
    if (existsSync(path) && readFileSync(path, 'utf8') === text) continue;
    stale++;
    if (CHECK) console.error(`strings.mjs: ${folder}/strings.xml would change`);
    else {
      mkdirSync(dirname(path), { recursive: true });
      writeFileSync(path, text);
    }
  }
}
if (CHECK && stale) process.exit(1);
console.log(CHECK ? 'strings.mjs: nothing to write' : `strings.mjs: ${stale} files written`);
