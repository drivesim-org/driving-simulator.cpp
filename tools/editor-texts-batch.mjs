#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Adds a batch of the world editor's texts to every language file at once (docs/EDITOR.md 5.10):
 *
 *   node tools/editor-texts-batch.mjs batch.json
 *
 * batch.json: { "after": "<an existing key the new ones follow>",          (missing: at the end)
 *               "keys":  ["ed.x.one", "ed.x.two", …],
 *               "texts": { "en": ["One", "Two", …], "de": […], … }         one list per language, in the order of "keys"
 *               "set":   { "ed.count": { "en": "Changes: {n}", … } } }      (optional) texts that exist and get other words
 *
 * Every language of web/lang/index.json must be there with as many texts as there are keys.  A key that exists
 * already keeps its place and gets the new words.  Afterwards: node tools/editor-texts.mjs (checks, writes English).
 */
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dir = join(ROOT, 'web', 'lang', 'editor');
const batch = JSON.parse(readFileSync(process.argv[2], 'utf8'));
const langs = JSON.parse(readFileSync(join(ROOT, 'web', 'lang', 'index.json'), 'utf8')).langs.map((l) => l.code);
const keys = batch.keys ?? [];
let bad = 0;
for (const code of langs) {
  const list = (batch.texts ?? {})[code];
  if (keys.length && (!Array.isArray(list) || list.length !== keys.length)) {
    console.error(`${code}: ${Array.isArray(list) ? list.length : 'no'} texts for ${keys.length} keys`);
    bad++;
  }

}
if (bad) process.exit(1);
for (const code of langs) {
  const file = join(dir, `${code}.json`);
  const have = JSON.parse(readFileSync(file, 'utf8'));
  for (const [k, by] of Object.entries(batch.set ?? {})) {
    if (!(k in have)) { console.error(`${code}: ${k} does not exist`); process.exit(1); }
    if (typeof by[code] === "string") have[k] = by[code];
  }
  const fresh = [];
  keys.forEach((k, i) => {
    if (k in have) have[k] = batch.texts[code][i];
    else fresh.push([k, batch.texts[code][i]]);
  });
  let entries = Object.entries(have);
  if (fresh.length) {
    const at = batch.after ? entries.findIndex(([k]) => k === batch.after) : -1;
    if (batch.after && at < 0) { console.error(`${code}: no key ${batch.after}`); process.exit(1); }
    if (at < 0) entries = entries.concat(fresh);
    else entries.splice(at + 1, 0, ...fresh);
  }
  writeFileSync(file, '{\n' + entries.map(([k, v]) => `${JSON.stringify(k)}:${JSON.stringify(v)}`).join(',\n') + '\n}\n');
}
console.log(`${keys.length} new or changed keys, ${Object.keys(batch.set ?? {}).length} set, ${langs.length} languages`);
